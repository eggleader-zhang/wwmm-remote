#include "video_link.h"
#include "video_packets.h"
#include <QElapsedTimer>
#include <QMap>
#include <QNetworkProxy>
#include <QRandomGenerator>
#include <QTimer>
#include <QUdpSocket>
#include <QtEndian>
#include <array>
#include <deque>
#include <utility>
#include <srtp.h>
#include "modules/pacing/interval_budget.h"
#include "modules/remote_bitrate_estimator/aimd_rate_control.h"

namespace wwmm
{
namespace
{
struct DefaultTrials : webrtc::FieldTrialsView {
    std::string Lookup(absl::string_view) const override
    {
        return {};
    }
};

constexpr quint32 audioSsrc = 0x57415531;
constexpr int historyMs = 100;
constexpr size_t maxHistory = 1536;
struct CachedPacket {
    quint16 seq;
    qint64 sent;
    QByteArray wire;
};
struct Assembly {
    quint32 timestamp;
    VideoCodec codec;
    qint64 arrived, lastNack = -100;
    std::optional<quint16> first, last;
    QHash<quint16, QByteArray> parts;
    qsizetype size = 0;
    qint64 lastPart = 0;
    bool keyframe = false, mixed = false;
};
bool configure(srtp_t &ctx, const char *key, quint32 ssrc)
{
    srtp_policy_t policy{};
    srtp_crypto_policy_set_rtp_default(&policy.rtp);
    srtp_crypto_policy_set_rtcp_default(&policy.rtcp);
    policy.ssrc.type = ssrc_specific;
    policy.ssrc.value = ssrc;
    policy.key = reinterpret_cast<unsigned char *>(const_cast<char *>(key));
    policy.window_size = 1024;
    return srtp_create(&ctx, &policy) == srtp_err_status_ok;
}
bool seal(srtp_t ctx, QByteArray &packet, bool rtcp)
{
    int len = int(packet.size());
    packet.resize(len + SRTP_MAX_TRAILER_LEN + 4);
    const auto err =
        rtcp ? srtp_protect_rtcp(ctx, packet.data(), &len) : srtp_protect(ctx, packet.data(), &len);
    packet.resize(len);
    return err == srtp_err_status_ok;
}
} // namespace
struct VideoLink::Impl {
    explicit Impl(bool sending) : sending(sending)
    {
        clock.start();
        rate.SetStartBitrate(webrtc::DataRate::BitsPerSec(videoBitrate));
        rate.SetMinBitrate(webrtc::DataRate::KilobitsPerSec(3000));
    }
    bool sending;
    QUdpSocket udp;
    QTimer timer, audioTimer;
    QTimer historyExpiry, statsTimer;
    std::shared_ptr<AudioStream> audio;
    srtp_t audioContext = nullptr;
    quint16 audioSequence = quint16(QRandomGenerator::global()->generate());
    QElapsedTimer clock;
    LanAddress link{};
    quint16 localPort = 0;
    NetworkScope scope = NetworkScope::DirectLinkOnly;
    Endpoint peer;
    srtp_t outbound = nullptr, inbound = nullptr;
    DefaultTrials trials;
    webrtc::AimdRateControl rate{trials, true};
    int bitrate = videoBitrate, ceiling = videoBitrate;
    VideoCodec codec = VideoCodec::H264, deliveredCodec = VideoCodec::H264;
    VideoChroma chroma = VideoChroma::YUV420;
    bool backlogged = false;
    qint64 sentBytes = 0, reportTime = 0;
    std::optional<quint32> highest, lastTransit;
    quint32 base = 0, previousExpected = 0, previousCount = 0, receivedCount = 0;
    double jitter = 0;
    QElapsedTimer statsClock;
    qint64 mediaBytes = 0, videoBytes = 0;
    quint32 statsExpected = 0, statsReceived = 0;
    webrtc::IntervalBudget budget{140000, false};
    quint16 sequence = 0;
    std::deque<QByteArray> pending;
    std::deque<CachedPacket> history;
    QList<Assembly> frames;
    std::optional<quint32> delivered;
    std::optional<quint16> nextSeq;
    bool needIdr = true, refreshAfterDrain = false;
    std::optional<quint32> pendingIdr;
    qint64 lastTick = -4, lastPli = -200, lastRefresh = -200;
    void wake()
    {
        if (!timer.isActive())
            timer.start();
    }
    ~Impl()
    {
        if (audioContext)
            srtp_dealloc(audioContext);
        if (outbound)
            srtp_dealloc(outbound);
        if (inbound)
            srtp_dealloc(inbound);
    }
};

VideoLink::VideoLink(bool sender, QObject *parent)
    : VideoLink(sender, parent, quint16(QRandomGenerator::system()->generate())) {}

VideoLink::VideoLink(bool sender, QObject *parent, quint16 initialSequence)
    : QObject(parent), p_(std::make_unique<Impl>(sender))
{
    p_->sequence = initialSequence;
    p_->historyExpiry.setSingleShot(true);
    connect(&p_->historyExpiry, &QTimer::timeout, this, [this] {
        if (p_->history.empty())
            return;
        const auto age = nowMs() - p_->history.back().sent;
        if (age >= historyMs)
            p_->history.clear();
        else if (!p_->timer.isActive())
            p_->historyExpiry.start(int(historyMs + 1 - age));
    });
    p_->audioTimer.setTimerType(Qt::PreciseTimer);
    p_->audioTimer.setInterval(10);
    connect(&p_->audioTimer, &QTimer::timeout, this, &VideoLink::pumpAudio);
    p_->timer.setTimerType(Qt::PreciseTimer);
    p_->timer.setInterval(2);
    connect(&p_->timer, &QTimer::timeout, this, &VideoLink::tick);
    p_->statsTimer.setInterval(1000);
    connect(&p_->statsTimer, &QTimer::timeout, this, &VideoLink::sampleReception);
    connect(&p_->udp, &QUdpSocket::readyRead, this, &VideoLink::receive);
}
VideoLink::~VideoLink() = default;
qint64 VideoLink::nowMs() const
{
    return p_->clock.elapsed();
}

bool VideoLink::writeDatagram(const QByteArray &wire)
{
    return p_->udp.writeDatagram(wire, p_->peer.address, p_->peer.port) == wire.size();
}

VideoLink::BufferUsage VideoLink::bufferUsage() const
{
    BufferUsage usage{p_->pending.size(), p_->history.size(), p_->frames.size(), 0, 0};
    for (const auto &frame : std::as_const(p_->frames)) {
        usage.fragments += frame.parts.size();
        usage.bytes += frame.size;
    }
    return usage;
}

quint16 VideoLink::bind(const LanAddress &link, NetworkScope scope)
{
    if (p_->localPort || !isAllowedBindAddress(link.address, scope))
        return 0;
    p_->localPort = openSocket(link, scope);
    p_->link = link;
    p_->scope = scope;
    return p_->localPort;
}

quint16 VideoLink::openSocket(const LanAddress &link, NetworkScope scope)
{
    p_->udp.setProxy(QNetworkProxy::NoProxy);
    if (!p_->udp.bind(socketAddress(link.address, link), 0, QUdpSocket::DontShareAddress) ||
        !pinToLink(p_->udp.socketDescriptor(), link, scope)) {
        p_->udp.close();
        return 0;
    }
    p_->udp.setSocketOption(QAbstractSocket::ReceiveBufferSizeSocketOption, 2 * 1024 * 1024);
    p_->udp.setSocketOption(QAbstractSocket::SendBufferSizeSocketOption, 512 * 1024);
    return p_->udp.localPort();
}

bool VideoLink::connectPeer(const Endpoint &peer, const QByteArray &keys, const QByteArray &audioKey)
{
    static const auto initialized = srtp_init();
    if (initialized != srtp_err_status_ok || keys.size() != 60 || (!audioKey.isEmpty() && audioKey.size() != 30) ||
        !peer.port || !p_->localPort || !isAllowedPeer(peer.address, p_->link, p_->scope) || p_->outbound || p_->inbound)
        return false;
    const auto *senderKey = keys.constData(), *viewerKey = senderKey + 30;
    if (!configure(p_->outbound, p_->sending ? senderKey : viewerKey, p_->sending ? videoSsrc : viewerSsrc) ||
        !configure(p_->inbound, p_->sending ? viewerKey : senderKey, p_->sending ? viewerSsrc : videoSsrc) ||
        (!audioKey.isEmpty() && !configure(p_->audioContext, audioKey.constData(), audioSsrc))) {
        for (auto *ctx : {&p_->outbound, &p_->inbound, &p_->audioContext})
            if (*ctx)
                srtp_dealloc(std::exchange(*ctx, nullptr));
        return false;
    }
    p_->peer = {socketAddress(peer.address, p_->link), peer.port};
    if (!p_->sending) {
        p_->statsClock.start();
        p_->statsTimer.start();
    }
    return true;
}

void VideoLink::setQuality(VideoQuality quality, bool keepEstimate, int fps, VideoCodec codec, VideoChroma chroma)
{
    const auto ceiling = qualityBitrate(quality, fps, codec, chroma);
    if (ceiling == p_->ceiling && codec == p_->codec && chroma == p_->chroma)
        return;
    if (codec != p_->codec || chroma != p_->chroma)
        p_->history.clear();
    p_->codec = codec;
    p_->chroma = chroma;
    p_->ceiling = ceiling;
    p_->bitrate = keepEstimate ? std::min(p_->bitrate, ceiling) : ceiling;
    p_->rate.SetEstimate(webrtc::DataRate::BitsPerSec(p_->bitrate),
                         webrtc::Timestamp::Millis(nowMs()));
    p_->budget.set_target_rate_kbps(std::max(40000, p_->bitrate * 7 / 1000));
    p_->pending.clear();
    p_->pendingIdr.reset();
    p_->refreshAfterDrain = false;
    p_->needIdr = true;
    p_->backlogged = false;
    emit bitrateChanged(p_->bitrate);
}

void VideoLink::setAudio(std::shared_ptr<AudioStream> stream)
{
    p_->audio = std::move(stream);
    if (p_->audio && p_->audioContext && p_->sending)
        p_->audioTimer.start();
    else
        p_->audioTimer.stop();
}

void VideoLink::pumpAudio()
{
    if (!p_->audio || !p_->audioContext)
        return;
    // An old sound packet can be concealed on playback. It must not delay fresh screen data.
    const bool congested = p_->pending.size() * 1200u > size_t(p_->bitrate / 400);
    for (int i = 0; i < 3; ++i) {
        auto next = p_->audio->take();
        if (!next)
            return;
        if (congested)
            continue;
        QByteArray packet(20, '\0');
        packet[0] = char(0x80);
        packet[1] = 111;
        qToBigEndian(p_->audioSequence++, packet.data() + 2);
        qToBigEndian(next->stamp, packet.data() + 4);
        qToBigEndian(audioSsrc, packet.data() + 8);
        qToBigEndian(p_->audio->generation(), packet.data() + 12);
        packet += next->payload;
        if (seal(p_->audioContext, packet, false))
            writeDatagram(packet);
    }
}

void VideoLink::submit(const QByteArray &annexB, quint32 timestamp, VideoCodec codec)
{
    if (!p_->sending || !p_->outbound)
        return;
    bool key = false;
    if (!validAccessUnit(annexB, key, codec, codec == p_->codec ? std::optional(p_->chroma) : std::nullopt)) {
        emit failed(tr("硬件编码器返回的画面与协商的视频格式不符。"), timestamp);
        return;
    }
    // Limit queued motion to a short burst. Complete an in-flight reference picture before
    // abandoning dependent pictures, otherwise a large 4K keyframe could be starved forever.
    const size_t backlog = size_t(std::clamp(p_->bitrate / 24000, 80, 700));
    if (p_->pending.size() > backlog) {
        p_->backlogged = true;
        p_->needIdr = true;
        if (p_->pendingIdr) {
            p_->refreshAfterDrain = true;
            p_->wake();
            return;
        }
        p_->pending.clear();
    }
    if (p_->needIdr && !key) {
        p_->refreshAfterDrain = true;
        p_->wake();
        return;
    }
    auto packets = packetizeVideo(annexB, key, p_->sequence, timestamp, SRTP_MAX_TRAILER_LEN + 4, codec);
    if (packets.isEmpty()) {
        p_->needIdr = true;
        emit keyframeNeeded();
        return;
    }
    p_->needIdr = false;
    p_->refreshAfterDrain = false;
    if (key)
        p_->pendingIdr = timestamp;
    for (auto &packet : packets)
        p_->pending.push_back(std::move(packet));
    p_->wake();
    tick();
}

void VideoLink::tick()
{
    const auto now = nowMs();
    if (!p_->sending) {
        deliver();
        if (p_->frames.isEmpty())
            p_->timer.stop();
        return;
    }
    const auto delta = std::clamp<qint64>(now - p_->lastTick, 0, 4);
    p_->lastTick = now;
    p_->budget.IncreaseBudget(delta);
    while (!p_->pending.empty() && p_->budget.bytes_remaining() > 0) {
        auto packet = std::move(p_->pending.front());
        p_->pending.pop_front();
        if (p_->pendingIdr && (quint8(packet[1]) & 0x80) &&
            qFromBigEndian<quint32>(packet.constData() + 4) == *p_->pendingIdr)
            p_->pendingIdr.reset();
        if (!seal(p_->outbound, packet, false) || !writeDatagram(packet)) {
            emit transportLost(tr("无法发送局域网视频。"));
            return;
        }
        p_->budget.UseBudget(size_t(packet.size()));
        p_->sentBytes += packet.size();
        if (p_->history.size() == maxHistory)
            p_->history.pop_front();
        p_->history.push_back({qFromBigEndian<quint16>(packet.constData() + 2), now, std::move(packet)});
    }
    while (!p_->history.empty() && now - p_->history.front().sent > historyMs)
        p_->history.pop_front();
    if (p_->refreshAfterDrain && !p_->pendingIdr && now - p_->lastRefresh >= 100) {
        p_->lastRefresh = now;
        p_->refreshAfterDrain = false;
        emit keyframeNeeded();
    }
    if (p_->pending.empty() && !p_->refreshAfterDrain) {
        p_->timer.stop();
        if (!p_->history.empty() && !p_->historyExpiry.isActive())
            p_->historyExpiry.start(historyMs + 1);
    }
}

void VideoLink::receive()
{
    alignas(4) std::array<char, 1600> wire;
    QHostAddress source;
    quint16 port = 0;
    for (int i = 0; i < 256 && p_->udp.hasPendingDatagrams(); ++i) {
        const int wireSize = int(p_->udp.readDatagram(wire.data(), wire.size(), &source, &port));
        if (port == p_->peer.port && source.isEqual(p_->peer.address, p_->scope == NetworkScope::PrivateRouted
                ? QHostAddress::StrictConversion : QHostAddress::ConvertV4MappedToIPv4))
            receiveDatagram(wire.data(), wireSize);
    }
    if (p_->udp.hasPendingDatagrams())
        QTimer::singleShot(0, this, &VideoLink::receive);
}

void VideoLink::receiveDatagram(char *wire, int wireSize)
{
    if (!p_->inbound || wireSize < 14 || wireSize > 1350)
        return;
    int len = wireSize;
    if (!p_->sending && quint8(wire[0]) == 0x80 && quint8(wire[1]) == 111) {
        if (p_->audio && p_->audioContext && len > 20 &&
            qFromBigEndian<quint32>(wire + 8) == audioSsrc &&
            srtp_unprotect(p_->audioContext, wire, &len) == srtp_err_status_ok && len > 20 &&
            qFromBigEndian<quint64>(wire + 12) == p_->audio->generation()) {
            p_->mediaBytes += wireSize;
            p_->audio->receive(qFromBigEndian<quint32>(wire + 4), QByteArray(wire + 20, len - 20));
        }
        return;
    }
    auto status = p_->sending ? srtp_unprotect_rtcp(p_->inbound, wire, &len)
                              : srtp_unprotect(p_->inbound, wire, &len);
    if (status != srtp_err_status_ok)
        return;
    const QByteArrayView data(wire, len);
    if (p_->sending)
        onFeedback(data);
    else
        onRtp(data, wireSize);
}

void VideoLink::onRtp(QByteArrayView data, int wireSize)
{
    if (data.size() <= 20 || quint8(data[0]) != 0x90 ||
        qFromBigEndian<quint32>(data.constData() + 8) != videoSsrc ||
        qFromBigEndian<quint32>(data.constData() + 12) != 0xbede0001 || data[16] != 0x10)
        return;
    const int pt = quint8(data[1]) & 127;
    if (pt != 96 && pt != 97)
        return;
    const auto codec = pt == 97 ? VideoCodec::HEVC : VideoCodec::H264;
    const auto timestamp = qFromBigEndian<quint32>(data.constData() + 4);
    const auto seq = qFromBigEndian<quint16>(data.constData() + 2);
    const int flags = quint8(data[17]);
    if (bool(flags & 0x40) != bool(quint8(data[1]) & 0x80))
        return;
    p_->mediaBytes += wireSize;
    p_->videoBytes += data.size() - 20;
    reportReception(seq, timestamp);
    if (p_->delivered && qint32(timestamp - *p_->delivered) <= 0)
        return;
    auto f = std::find_if(p_->frames.begin(), p_->frames.end(),
                          [timestamp](const Assembly &a) { return a.timestamp == timestamp; });
    if (f == p_->frames.end()) {
        if (p_->frames.size() >= 4) {
            if (qint32(timestamp - p_->frames.first().timestamp) < 0)
                return;
            p_->delivered = p_->frames.first().timestamp;
            p_->frames.removeFirst();
            requestKeyframe();
        }
        f = p_->frames.insert(
            std::find_if(p_->frames.begin(), p_->frames.end(),
                         [timestamp](const Assembly &a) { return qint32(timestamp - a.timestamp) < 0; }),
            Assembly{timestamp, codec, nowMs(), -100, {}, {}, {}, 0});
    }
    if (f->parts.contains(seq))
        return;
    // 分片的传输头也占接收缓冲，实际重组后的字节数在 assembleVideo 中单独限制。
    const auto limit = maxAccessUnit + (codec == VideoCodec::HEVC ? 3 : 2) * maxFragments;
    if (f->codec != codec || f->mixed || (!f->parts.isEmpty() && f->keyframe != bool(flags & 0x20)) ||
        ((flags & 0x80) && f->first) || ((flags & 0x40) && f->last) ||
        f->parts.size() >= maxFragments || f->size + data.size() - 20 > limit) {
        f->mixed = true;
        deliver();
        return;
    }
    if (flags & 0x80)
        f->first = seq;
    if (flags & 0x40)
        f->last = seq;
    f->parts.insert(seq, data.sliced(20).toByteArray());
    f->size += data.size() - 20;
    f->lastPart = nowMs();
    f->keyframe = (flags & 0x20) != 0;
    p_->wake();
    if (f->first && f->last) {
        const int count = int(quint16(*f->last - *f->first)) + 1;
        f->mixed = count > maxFragments || f->parts.size() > count;
        if (f->mixed || f->parts.size() == count)
            deliver();
    }
}

void VideoLink::deliver()
{
    const auto now = nowMs();
    while (!p_->frames.isEmpty()) {
        auto &f = p_->frames.first();
        if (f.mixed) {
            p_->delivered = f.timestamp;
            p_->frames.removeFirst();
            requestKeyframe();
            continue;
        }
        int count = f.first && f.last ? int(quint16(*f.last - *f.first)) + 1 : 0;
        if (count && count <= maxFragments && f.parts.size() == count) {
            QList<QByteArray> parts;
            parts.reserve(count);
            for (int i = 0; i < count; ++i) {
                auto p = f.parts.constFind(quint16(*f.first + i));
                if (p == f.parts.cend())
                    break;
                parts.append(*p);
            }
            bool key = false;
            const auto codec = f.codec;
            auto frame = assembleVideo(parts, codec);
            bool valid = parts.size() == count && validAccessUnit(frame, key, codec);
            bool gap = p_->nextSeq && *p_->nextSeq != *f.first;
            auto ts = f.timestamp;
            if (gap && !key && now - f.arrived < 12)
                break;
            p_->nextSeq = quint16(*f.last + 1);
            p_->delivered = ts;
            p_->frames.removeFirst();
            if (!valid || (!key && (gap || p_->needIdr || codec != p_->deliveredCodec))) {
                requestKeyframe();
                continue;
            }
            p_->needIdr = false;
            p_->deliveredCodec = codec;
            emit frameReady(frame, ts, codec);
            continue;
        }
        const auto fresh = std::find_if(p_->frames.crbegin(), p_->frames.crend(), [](const Assembly &a) {
            return a.keyframe && a.first && a.last && a.parts.size() == int(quint16(*a.last - *a.first)) + 1;
        });
        if (fresh != p_->frames.crend() && fresh->timestamp != f.timestamp) {
            const auto stamp = fresh->timestamp;
            while (p_->frames.first().timestamp != stamp)
                p_->frames.removeFirst();
            continue;
        }
        // 反馈和重传各要经过一次链路，给一次带抖动的往返留出时间。
        if (now - f.lastPart >= 65 || now - f.arrived >= 180) {
            p_->delivered = f.timestamp;
            p_->frames.removeFirst();
            requestKeyframe();
            continue;
        }
        auto first = f.first ? f.first : p_->nextSeq;
        if (first && now - f.arrived >= 3 && now - f.lastNack >= 7) {
            int extent = 0;
            if (!f.last && p_->frames.size() > 1 && p_->frames[1].first) {
                const int span = quint16(*p_->frames[1].first - *first);
                if (span > 0 && span <= maxFragments)
                    extent = span - 1;
            }
            for (auto it = f.parts.keyBegin(); it != f.parts.keyEnd(); ++it) {
                const int distance = quint16(*it - *first);
                if (distance < maxFragments)
                    extent = qMax(extent, distance);
            }
            for (int i = 0; i <= extent; ++i) {
                if (f.parts.contains(quint16(*first + i)))
                    continue;
                quint16 mask = 0;
                for (int j = 1; j <= 16 && i + j <= extent; ++j)
                    if (!f.parts.contains(quint16(*first + i + j)))
                        mask |= quint16(1u << (j - 1));
                sendFeedback(false, quint16(*first + i), mask);
                i += 16;
            }
            f.lastNack = now;
        }
        break;
    }
}

void VideoLink::requestKeyframe()
{
    p_->needIdr = true;
    if (p_->sending || !p_->outbound || nowMs() - p_->lastPli < 100)
        return;
    p_->lastPli = nowMs();
    sendFeedback(true);
}
void VideoLink::sendFeedback(bool pli, quint16 seq, quint16 mask)
{
    QByteArray msg(pli ? 12 : 16, '\0');
    msg[0] = char(0x81);
    msg[1] = char(pli ? 206 : 205);
    qToBigEndian<quint16>(quint16(msg.size() / 4 - 1), msg.data() + 2);
    qToBigEndian(viewerSsrc, msg.data() + 4);
    qToBigEndian(videoSsrc, msg.data() + 8);
    if (!pli) {
        qToBigEndian(seq, msg.data() + 12);
        qToBigEndian(mask, msg.data() + 14);
    }
    if (seal(p_->outbound, msg, true))
        writeDatagram(msg);
}
void VideoLink::reportReception(quint16 seq, quint32 stamp)
{
    const auto now = nowMs();
    if (!p_->highest) {
        p_->base = seq;
        p_->highest = seq;
    } else {
        const qint16 delta = qint16(seq - quint16(*p_->highest));
        if (delta > 0)
            *p_->highest += quint16(delta);
    }
    ++p_->receivedCount;
    quint32 transit = quint32(now * 90) - stamp;
    if (p_->lastTransit)
        p_->jitter += (std::abs(double(qint32(transit - *p_->lastTransit))) - p_->jitter) / 16.0;
    p_->lastTransit = transit;
    if (now - p_->reportTime < 500)
        return;
    auto expected = *p_->highest - p_->base + 1, interval = expected - p_->previousExpected;
    qint64 lost = qint64(interval) - (p_->receivedCount - p_->previousCount);
    QByteArray rr(32, 0);
    rr[0] = char(0x81);
    rr[1] = char(201);
    qToBigEndian<quint16>(7, rr.data() + 2);
    qToBigEndian(viewerSsrc, rr.data() + 4);
    qToBigEndian(videoSsrc, rr.data() + 8);
    int fraction = interval ? int(std::clamp<qint64>(lost * 256 / interval, 0, 255)) : 0;
    auto totalLost = quint32(std::clamp<qint64>(qint64(expected) - p_->receivedCount, 0, 0x7fffff));
    qToBigEndian((quint32(fraction) << 24) | totalLost, rr.data() + 12);
    qToBigEndian(*p_->highest, rr.data() + 16);
    qToBigEndian(quint32(p_->jitter), rr.data() + 20);
    if (seal(p_->outbound, rr, true))
        writeDatagram(rr);
    p_->previousCount = p_->receivedCount;
    p_->previousExpected = expected;
    p_->reportTime = now;
}

void VideoLink::sampleReception()
{
    const auto elapsed = qMax<qint64>(1, p_->statsClock.restart());
    VideoReceptionStats stats;
    stats.mediaBytesPerSecond = p_->mediaBytes * 1000 / elapsed;
    stats.videoBitsPerSecond = p_->videoBytes * 8000 / elapsed;
    p_->mediaBytes = p_->videoBytes = 0;

    // 复用 RTCP 接收计数与抖动估算，界面的采样窗口独立于线上的接收报告。
    const quint32 expected = p_->highest ? *p_->highest - p_->base + 1 : 0;
    const auto interval = expected - p_->statsExpected;
    const auto received = p_->receivedCount - p_->statsReceived;
    if (interval)
        stats.lossPercent = 100.0 * (interval - qMin(interval, received)) / interval;
    if (received && p_->receivedCount > 1)
        stats.jitterMs = p_->jitter / 90.0;
    p_->statsExpected = expected;
    p_->statsReceived = p_->receivedCount;
    emit receptionStats(stats);
}

// A reduced-size RTCP APP packet shares the authenticated viewer-to-host media socket.
void VideoLink::sendPointer(const QByteArray &input)
{
    if (p_->sending || !p_->outbound || input.size() != 14)
        return;
    QByteArray packet(28, '\0');
    packet[0] = char(0x80);
    packet[1] = char(204);
    qToBigEndian<quint16>(6, packet.data() + 2);
    qToBigEndian(viewerSsrc, packet.data() + 4);
    memcpy(packet.data() + 8, "WMI4", 4);
    memcpy(packet.data() + 12, input.constData(), 14);
    if (seal(p_->outbound, packet, true))
        writeDatagram(packet);
}
void VideoLink::onFeedback(QByteArrayView data)
{
    if (data.size() == 28 && quint8(data[0]) == 0x80 && quint8(data[1]) == 204 &&
        qFromBigEndian<quint16>(data.constData()+2) == 6 &&
        qFromBigEndian<quint32>(data.constData()+4) == viewerSsrc &&
        data.sliced(8,4) == "WMI4") {
        emit pointerReceived(data.sliced(12,14).toByteArray());
        return;
    }
    if (data.size() < 12 || quint8(data[0]) != 0x81 ||
        qFromBigEndian<quint32>(data.constData() + 4) != viewerSsrc ||
        qFromBigEndian<quint32>(data.constData() + 8) != videoSsrc ||
        (qFromBigEndian<quint16>(data.constData() + 2) + 1) * 4 != data.size())
        return;
    const auto now = nowMs();
    if (quint8(data[1]) == 201 && data.size() == 32) {
        auto elapsed = now - p_->reportTime;
        if (elapsed < 250)
            return;
        int fraction = quint8(data[12]);
        const bool backlog = p_->backlogged;
        p_->backlogged = false;
        if (elapsed <= 1500 && p_->sentBytes >= 8192)
            emit receptionSample(now, fraction, int(qFromBigEndian<quint32>(data.constData() + 20) / 90), backlog);
        const auto estimated = webrtc::DataRate::BitsPerSec(
            std::max<qint64>(1, p_->sentBytes * 8000 / elapsed * (256 - fraction) / 256));
        p_->sentBytes = 0;
        p_->reportTime = now;
        const bool overuse = fraction >= 7;
        if (!overuse && estimated.bps() < p_->bitrate / 2)
            return;
        auto at = webrtc::Timestamp::Millis(now);
        const auto usage = overuse ? webrtc::BandwidthUsage::kBwOverusing : webrtc::BandwidthUsage::kBwNormal;
        const auto target = p_->rate.Update(webrtc::RateControlInput(usage, estimated), at);
        const int next = int(std::clamp<int64_t>(target.bps(), 3000000, p_->ceiling));
        if (target.bps() != next)
            p_->rate.SetEstimate(webrtc::DataRate::BitsPerSec(next), at);
        if (std::abs(next - p_->bitrate) >= 250000) {
            p_->bitrate = next;
            p_->budget.set_target_rate_kbps(std::max(40000, next * 7 / 1000));
            emit bitrateChanged(next);
        }
    } else if (quint8(data[1]) == 206 && data.size() == 12) {
        if (now - p_->lastRefresh >= 100) {
            p_->lastRefresh = now;
            emit keyframeNeeded();
        }
    } else if (quint8(data[1]) == 205 && data.size() == 16) {
        const auto base = qFromBigEndian<quint16>(data.constData() + 12),
                   mask = qFromBigEndian<quint16>(data.constData() + 14);
        for (const auto &entry : p_->history) {
            const int offset = quint16(entry.seq - base);
            if (now - entry.sent <= historyMs && (offset == 0 || (offset <= 16 && (mask & (1u << (offset - 1))))))
                writeDatagram(entry.wire);
        }
    }
}
} // namespace wwmm
