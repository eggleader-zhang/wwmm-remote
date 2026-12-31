#include "video_packets.h"
#include <QtEndian>
#include <algorithm>
#include "common_video/h264/h264_common.h"
#include "common_video/h264/sps_parser.h"
#include "common_video/h265/h265_pps_parser.h"
#include "common_video/h265/h265_sps_parser.h"
#include "common_video/h265/h265_vps_parser.h"
#include "modules/rtp_rtcp/source/rtp_format_h264.h"
#include "modules/rtp_rtcp/source/rtp_packetizer_h265.h"
#include "modules/rtp_rtcp/source/rtp_packet_to_send.h"
#include "rtc_base/bitstream_reader.h"

namespace wwmm
{
namespace
{
webrtc::ArrayView<const uint8_t> bytes(QByteArrayView data)
{
    return {reinterpret_cast<const uint8_t *>(data.data()), size_t(data.size())};
}
constexpr char start[] = {0, 0, 0, 1};
} // namespace

bool validFrameRate(int fps)
{
    return fps == 30 || fps == 60 || fps == 120;
}

bool validBitrateLimitMbps(int mbps)
{
    // 0 表示自动；其余档位与旧版 v3.2.0 / protocol v23 的扩展约定保持一致。
    return mbps == 0 || mbps == 4 || mbps == 8 || mbps == 15 || mbps == 30;
}

int effectiveBitrateCeiling(VideoQuality quality, int fps, VideoCodec codec, VideoChroma chroma,
                            int manualLimitMbps)
{
    // 自动档或非法值必须完全走原查表逻辑，避免改变既有会话的码率行为。
    if (!manualLimitMbps || !validBitrateLimitMbps(manualLimitMbps))
        return qualityBitrate(quality, fps, codec, chroma);
    return manualLimitMbps * 1000000;
}

int qualityBitrate(VideoQuality quality, int fps, VideoCodec codec, VideoChroma chroma)
{
    // 每行依次为 720p、1080p、1440p 和 4K 的码率上限。
    constexpr int rates[][4] = {
        {6000000, 13000000, 21000000, 32000000},
        {9000000, videoBitrate, 32000000, 50000000},
        {14000000, 30000000, 48000000, 70000000},
    };
    if (quality < VideoQuality::HD || quality > VideoQuality::UHD)
        quality = VideoQuality::FullHD;
    const int base = rates[fps == 30 ? 0 : fps == 120 ? 2 : 1][int(quality) - int(VideoQuality::HD)];
    return codec == VideoCodec::HEVC ? base / 100 * (chroma == VideoChroma::YUV444 ? 115 : 72) : base;
}

VideoQuality AdaptiveResolution::observe(VideoQuality current, VideoQuality limit, qint64 now,
                                         int loss256, int jitterMs, bool queued)
{
    // Count contiguous active RTCP reporting intervals. Silence is no evidence of spare bandwidth.
    const bool strained = queued || loss256 >= 7 || jitterMs >= 25;
    const bool clear = !queued && loss256 <= 1 && jitterMs <= 10;
    int direction = 0;
    if (strained && current > VideoQuality::HD)
        direction = -1;
    else if (clear && current < limit)
        direction = 1;
    if (direction != direction_ || last_ < 0 || now - last_ > 1500)
        since_ = now;
    direction_ = direction;
    last_ = now;
    if (!direction || now - since_ < (direction < 0 ? 1500 : 8000))
        return current;
    since_ = now;
    return VideoQuality(int(current) + direction);
}

static bool supportedPicture(quint32 w, quint32 h)
{
    // 放宽短边上限至 2400，允许横屏 3840×2400（16:10 4K）与竖屏 2400×3840 帧通过校验。
    return qMin(w, h) >= 2 && qMax(w, h) <= 3840 && qMin(w, h) <= 2400;
}

QSize desktopSize(QSize source, VideoQuality quality)
{
    if (source.width() < 2 || source.height() < 2)
        return {};
    const bool landscape = source.width() >= source.height();
    // 各画质档位横屏统一适配 16:9、16:10 与 4:3 上限盒，竖屏保持既有上限。
    // 4K 档位短边上限为 2400，4:3 最高支持 3200×2400（覆盖 13 寸 iPad Pro 2752×2064）。
    QSize limit = quality == VideoQuality::UHD   ? QSize(3840, landscape ? 2400 : 2160)
                  : quality == VideoQuality::QHD ? QSize(2560, landscape ? 1920 : 1440)
                  : quality == VideoQuality::HD  ? QSize(1280, landscape ? 960 : 720)
                                                 : QSize(1920, landscape ? 1440 : 1080);
    if (quality > VideoQuality::FullHD && !landscape)
        limit.transpose();
    if (source.width() > limit.width() || source.height() > limit.height())
        source.scale(limit, Qt::KeepAspectRatio);
    const QSize aligned(source.width() & ~1, source.height() & ~1);
    return supportedPicture(quint32(aligned.width()), quint32(aligned.height())) ? aligned : QSize{};
}

QList<QByteArrayView> nalUnits(const QByteArray &data)
{
    QList<QByteArrayView> units;
    if (data.isEmpty() || data.size() > maxAccessUnit)
        return units;
    const QByteArrayView stream(data), prefix(start + 1, 3);
    auto marker = stream.indexOf(prefix);
    if (marker < 0 || std::any_of(stream.begin(), stream.begin() + marker, [](char c) { return c != 0; }))
        return {};
    // 边扫描边检查单元数量，避免先为整个输入分配索引表。
    while (marker >= 0) {
        const auto begin = marker + prefix.size();
        marker = stream.indexOf(prefix, begin);
        auto end = marker < 0 ? stream.size() : marker;
        if (marker >= 0 && end > begin && stream[end - 1] == 0)
            --end;
        if (end <= begin || units.size() >= 256)
            return {};
        units.append(stream.sliced(begin, end - begin));
    }
    return units;
}

QList<QByteArrayView> h264Units(const QByteArray &annexB)
{
    return nalUnits(annexB);
}

static int hevcType(QByteArrayView nal)
{
    if (nal.size() < 2 || (quint8(nal[0]) & 0x80) || !(quint8(nal[1]) & 7))
        return -1;
    return (quint8(nal[0]) >> 1) & 63;
}

static int h264Type(QByteArrayView nal)
{
    return nal.isEmpty() || (quint8(nal[0]) & 0x80) ? -1 : quint8(nal[0]) & 31;
}

static bool validNal(QByteArrayView nal, VideoCodec codec)
{
    if (codec == VideoCodec::HEVC) {
        const int type = hevcType(nal);
        return type >= 0 && type < 48 && (nal.size() > 2 || type == 36 || type == 37);
    }
    const int type = h264Type(nal);
    return type > 0 && type < 24 && (nal.size() > 1 || type == 10 || type == 11);
}

bool appendLengthPrefixedNals(QByteArray &annexB, QByteArrayView sample, int lengthSize)
{
    if (lengthSize < 1 || lengthSize > 4 || sample.isEmpty() || sample.size() > maxAccessUnit)
        return false;
    const auto initial = annexB.size();
    for (qsizetype pos = 0; sample.size() - pos >= lengthSize;) {
        quint32 len = 0;
        for (int i = 0; i < lengthSize; ++i)
            len = (len << 8) | quint8(sample[pos++]);
        if (!len || len > sample.size() - pos || annexB.size() + 4 + len > maxAccessUnit)
            break;
        annexB.append(start, 4).append(sample.sliced(pos, len));
        pos += len;
        if (pos == sample.size())
            return true;
    }
    annexB.truncate(initial);
    return false;
}

QByteArray videoParameterSets(QByteArrayView data, VideoCodec codec, int &lengthSize)
{
    if (data.size() < 4 || data.size() > 65536)
        return {};
    const bool hevc = codec == VideoCodec::HEVC;
    if (hevc && data.size() >= 8 && data.sliced(4, 4) == "hvcC") {
        if (qFromBigEndian<quint32>(data.data()) != data.size())
            return {};
        data = data.sliced(8);
    }
    if (data.startsWith(QByteArrayView(start, 4)) || data.startsWith(QByteArrayView(start + 1, 3))) {
        lengthSize = 0;
        return data.toByteArray();
    }
    QByteArray out;
    if (data.isEmpty() || quint8(data[0]) != 1)
        return appendLengthPrefixedNals(out, data, lengthSize ? lengthSize : 4) ? out : QByteArray{};
    if (data.size() < (hevc ? 23 : 7))
        return {};
    qsizetype pos = hevc ? 23 : 6;
    const int groups = hevc ? quint8(data[22]) : 2;
    for (int group = 0; group < groups; ++group) {
        int count, type = 0;
        if (hevc) {
            if (data.size() - pos < 3)
                return {};
            type = quint8(data[pos++]) & 63;
            count = qFromBigEndian<quint16>(data.data() + pos);
            pos += 2;
        } else if (group == 0)
            count = quint8(data[5]) & 31;
        else {
            if (pos == data.size())
                return {};
            count = quint8(data[pos++]);
        }
        for (int i = 0; i < count; ++i) {
            if (data.size() - pos < 2)
                return {};
            const auto len = qFromBigEndian<quint16>(data.data() + pos);
            pos += 2;
            if (!len || len > data.size() - pos)
                return {};
            const auto nal = data.sliced(pos, len);
            if (!validNal(nal, codec) || (hevc ? hevcType(nal) != type : h264Type(nal) != 7 + group))
                return {};
            if (!hevc || (type >= 32 && type <= 34))
                out.append(start, 4).append(nal);
            pos += len;
        }
    }
    if (hevc && pos != data.size())
        return {};
    lengthSize = (quint8(data[hevc ? 21 : 4]) & 3) + 1;
    return out;
}

static QSize spsSize(QByteArrayView nal, VideoCodec codec, std::optional<VideoChroma> chroma = {})
{
    if (codec == VideoCodec::HEVC) {
        auto s = webrtc::H265SpsParser::ParseSps(bytes(nal.sliced(2)));
        if (s && supportedPicture(s->width, s->height) &&
            (!chroma || s->chroma_format_idc == (*chroma == VideoChroma::YUV444 ? 3u : 1u)))
            return {int(s->width), int(s->height)};
    } else {
        auto s = webrtc::SpsParser::ParseSps(bytes(nal.sliced(1)));
        if (s && supportedPicture(s->width, s->height))
            return {int(s->width), int(s->height)};
    }
    return {};
}

QSize videoPictureSize(const QByteArray &annexB, VideoCodec codec)
{
    for (auto nal : nalUnits(annexB)) {
        if (codec == VideoCodec::HEVC ? hevcType(nal) == 33 : h264Type(nal) == 7) {
            const auto size = spsSize(nal, codec);
            if (size.isValid())
                return size;
        }
    }
    return {};
}

QSize h264PictureSize(const QByteArray &annexB)
{
    return videoPictureSize(annexB, VideoCodec::H264);
}

bool validAccessUnit(const QByteArray &annexB, bool &keyframe, VideoCodec codec,
                     std::optional<VideoChroma> expectedChroma)
{
    const bool hevc = codec == VideoCodec::HEVC;
    bool vcl = false, vps = !hevc, sps = false, pps = false;
    keyframe = false;
    for (auto nal : nalUnits(annexB)) {
        if (!validNal(nal, codec))
            return false;
        const int type = hevc ? hevcType(nal) : h264Type(nal);
        if (hevc && type == 32) {
            if (!webrtc::H265VpsParser::ParseVps(bytes(nal.sliced(2))))
                return false;
            vps = true;
        }
        if (type == (hevc ? 33 : 7)) {
            if (!spsSize(nal, codec, expectedChroma).isValid())
                return false;
            sps = true;
        }
        if (type == (hevc ? 34 : 8)) {
            uint32_t ppsId, spsId;
            if (hevc && !webrtc::H265PpsParser::ParsePpsIds(bytes(nal.sliced(2)), &ppsId, &spsId))
                return false;
            if (!hevc) {
                const auto rbsp = webrtc::H264::ParseRbsp(bytes(nal.sliced(1)));
                webrtc::BitstreamReader reader(rbsp);
                ppsId = reader.ReadExponentialGolomb();
                spsId = reader.ReadExponentialGolomb();
                if (!reader.Ok() || ppsId > 255 || spsId > 31)
                    return false;
            }
            pps = true;
        }
        keyframe |= hevc ? type >= 19 && type <= 21 : type == 5;
        vcl |= hevc ? type <= 31 : type == 1 || type == 5;
    }
    return vcl && (!keyframe || (vps && sps && pps));
}

QList<QByteArray> packetizeVideo(const QByteArray &annexB, bool keyframe, quint16 &sequence,
                                 quint32 timestamp, quint8 trailerBytes, VideoCodec codec)
{
    const auto units = nalUnits(annexB);
    if (units.isEmpty() || !std::all_of(units.begin(), units.end(), [codec](auto nal) { return validNal(nal, codec); }))
        return {};
    webrtc::RtpPacketizer::PayloadSizeLimits limits;
    limits.max_payload_len = 1150;
    std::unique_ptr<webrtc::RtpPacketizer> split;
    if (codec == VideoCodec::HEVC)
        split = std::make_unique<webrtc::RtpPacketizerH265>(bytes(annexB), limits);
    else
        split = std::make_unique<webrtc::RtpPacketizerH264>(bytes(annexB), limits,
                                                            webrtc::H264PacketizationMode::NonInterleaved);
    const auto count = split->NumPackets();
    if (!count || count > maxFragments)
        return {};
    QList<QByteArray> packets;
    packets.reserve(count);
    webrtc::RtpPacketToSend packet(nullptr, 1200);
    for (size_t i = 0; i < count; ++i) {
        packet.SetPayloadSize(0);
        if (!split->NextPacket(&packet))
            return {};
        const auto payload = packet.payload();
        const auto size = 20 + qsizetype(payload.size());
        QByteArray out(size + trailerBytes, Qt::Uninitialized);
        out.resize(size);
        out[0] = char(0x90); // RTP v2, one RFC 8285 extension.
        out[1] = char((codec == VideoCodec::HEVC ? 97 : 96) | (packet.Marker() ? 0x80 : 0));
        qToBigEndian<quint16>(sequence++, out.data() + 2);
        qToBigEndian(timestamp, out.data() + 4);
        qToBigEndian(videoSsrc, out.data() + 8);
        qToBigEndian<quint16>(0xbede, out.data() + 12);
        qToBigEndian<quint16>(1, out.data() + 14);
        out[16] = 0x10; // RFC 9626 frame marking, negotiated extension ID 1.
        out[17] = char((i == 0 ? 0x80 : 0) | (packet.Marker() ? 0x40 : 0) | (keyframe ? 0x20 : 0));
        out[18] = out[19] = 0;
        memcpy(out.data() + 20, payload.data(), payload.size());
        packets.append(std::move(out));
    }
    return packets;
}

static QByteArray assembleHevc(const QList<QByteArray> &payloads)
{
    QByteArray out;
    int fragment = -1;
    for (QByteArrayView p : payloads) {
        const int type = hevcType(p);
        if (type < 0 || type > 49 || p.size() > maxAccessUnit)
            return {};
        if (type == 49) {
            if (p.size() <= 3)
                return {};
            const int flags = quint8(p[2]), fuType = flags & 63;
            const bool begin = flags & 0x80, end = flags & 0x40;
            const int header = ((quint8(p[0]) & 1) << 8) | (fuType << 9) | quint8(p[1]);
            if (fuType >= 48 || (begin && end) || (begin ? fragment >= 0 : fragment != header) ||
                out.size() + (begin ? 6 : 0) + p.size() - 3 > maxAccessUnit)
                return {};
            if (begin) {
                fragment = header;
                out.append(start, 4).append(char(header >> 8)).append(char(header & 255));
            }
            out.append(p.sliced(3));
            if (end)
                fragment = -1;
        } else if (fragment >= 0) {
            return {};
        } else if (type == 48) {
            int count = 0, minLayer = 63, minTemporal = 7;
            for (qsizetype pos = 2; pos < p.size(); ++count) {
                if (p.size() - pos < 2)
                    return {};
                const auto len = qFromBigEndian<quint16>(p.data() + pos);
                pos += 2;
                if (len < 2 || len > p.size() - pos || out.size() + 4 + len > maxAccessUnit)
                    return {};
                const auto unit = p.sliced(pos, len);
                if (!validNal(unit, VideoCodec::HEVC))
                    return {};
                minLayer = qMin(minLayer, ((quint8(unit[0]) & 1) << 5) | (quint8(unit[1]) >> 3));
                minTemporal = qMin(minTemporal, quint8(unit[1]) & 7);
                out.append(start, 4).append(unit);
                pos += len;
            }
            if (count < 2 || minLayer != (((quint8(p[0]) & 1) << 5) | (quint8(p[1]) >> 3)) ||
                minTemporal != (quint8(p[1]) & 7))
                return {};
        } else {
            if (!validNal(p, VideoCodec::HEVC) || out.size() + 4 + p.size() > maxAccessUnit)
                return {};
            out.append(start, 4).append(p);
        }
    }
    return fragment < 0 ? out : QByteArray{};
}

QByteArray assembleVideo(const QList<QByteArray> &payloads, VideoCodec codec)
{
    if (payloads.size() > maxFragments)
        return {};
    if (codec == VideoCodec::HEVC)
        return assembleHevc(payloads);
    QByteArray out;
    // Most fragments form one NAL. Reserve the input size once and retain the individual output bounds below.
    qsizetype size = 0;
    for (const auto &p : payloads) {
        if (p.size() > maxAccessUnit)
            return {};
        size += p.size() + 4;
        if (size >= maxAccessUnit)
            break;
    }
    out.reserve(qMin<qsizetype>(size, maxAccessUnit));
    int fragmentHeader = -1;
    for (const auto &p : payloads) {
        if (p.size() > maxAccessUnit)
            return {};
        const int type = h264Type(p);
        if (type == 28) {
            if (p.size() < 3)
                return {};
            const int flags = quint8(p[1]), header = (quint8(p[0]) & 0xe0) | (flags & 31);
            if ((flags & 0x20) || !(flags & 31) || (flags & 31) >= 24 || (flags & 0xc0) == 0xc0 ||
                out.size() + (flags & 0x80 ? 5 : 0) + p.size() - 2 > maxAccessUnit)
                return {};
            if (flags & 0x80) {
                if (fragmentHeader >= 0)
                    return {};
                out.append(start, 4).append(char(header));
                fragmentHeader = header;
            } else if (fragmentHeader != header)
                return {};
            out.append(p.constData() + 2, p.size() - 2);
            if (flags & 0x40)
                fragmentHeader = -1;
        } else if (fragmentHeader >= 0)
            return {};
        else if (type == 24) {
            if (p.size() == 1)
                return {};
            qsizetype offset = 1;
            while (offset < p.size()) {
                if (offset + 2 > p.size())
                    return {};
                auto len = qFromBigEndian<quint16>(p.constData() + offset);
                offset += 2;
                if (!len || offset + len > p.size() ||
                    !validNal(QByteArrayView(p).sliced(offset, len), VideoCodec::H264) ||
                    out.size() + len + 4 > maxAccessUnit)
                    return {};
                out.append(start, 4).append(p.constData() + offset, len);
                offset += len;
            }
        } else if (validNal(p, codec) && out.size() + 4 + p.size() <= maxAccessUnit)
            out.append(start, 4).append(p);
        else
            return {};
    }
    return fragmentHeader < 0 ? out : QByteArray{};
}
} // namespace wwmm
