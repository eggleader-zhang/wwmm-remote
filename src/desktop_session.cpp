#include "desktop_session.h"
#include "video_link.h"
#include "video_packets.h"
#include <algorithm>
#include <utility>
#include <QThread>
#include <QUuid>
#include <QMutex>
#include <QtConcurrentRun>
#include <QtEndian>
#include <atomic>
#include <cstdint>
#include <openssl/mem.h>

namespace wwmm {
namespace {
constexpr int stillFrameMs = 140;
constexpr int pendingSendLimit = 3;
constexpr int screenTransitionMs = 15000;
// 显示器列表只传输 ID，Windows 锁屏使用保留的 lockDisplayId。
constexpr quint64 signInDisplayId = UINT64_MAX;

QByteArray portMessage(char op, quint16 port)
{
    QByteArray msg(3, op);
    qToBigEndian(port, msg.data() + 1);
    return msg;
}

int desktopVersion(const NearbyDevice &peer)
{
    if (peer.stopReason)
        return 23;
    if (peer.initialMediaPrefs)
        return 22;
    if (peer.capsLockState)
        return 21;
    if (peer.cursorShape)
        return 20;
    if (!peer.extendedDesktop)
        return 0;
    if (!peer.richMedia)
        return 12;
    if (!peer.adaptiveVideo)
        return 13;
    if (!peer.cursorVisibility)
        return peer.macKeyboard ? 15 : 14;
    if (!peer.rttProbe)
        return 16;
    if (!peer.frameRateControl)
        return 17;
    return peer.codecNegotiation || peer.hevc ? 19 : 18;
}
} // namespace

struct DesktopSession::Network {
    struct Frames {
        QMutex mutex;
        DesktopSession *const session;
        VideoLink *const link;
        bool active = true;
        quint64 generation = 0;
        int pendingSend = 0;
        bool sendNeedsIdr = false, idrNoticePending = false, stillFramePending = false;
        quint32 lastSent = 0;
        qint64 lastSentAtUs = 0;

        Frames(DesktopSession *session, VideoLink *link) : session(session), link(link) {}

        bool isCurrent(std::optional<quint64> expected) const
        {
            return active && (!expected || *expected == generation);
        }

        // 锁内只更新状态和投递事件，返回值表示是否因积压需要请求关键帧。
        static bool enqueue(const std::shared_ptr<Frames> &frames, std::optional<quint64> generation,
                            VideoCodec codec, QByteArray frame, quint32 stamp, bool key)
        {
            QMutexLocker guard(&frames->mutex);
            if (!frames->isCurrent(generation))
                return false;

            // 保留最后一个编码时间戳，包括被背压丢弃的尾帧，供接收端发现缺帧。
            frames->lastSent = stamp;
            frames->lastSentAtUs = videoClockUs();
            auto *session = frames->session;
            if (!generation) {
                frames->stillFramePending = true;
            } else if (!frames->stillFramePending) {
                frames->stillFramePending = QMetaObject::invokeMethod(session, [session, frames] {
                    if (session->network_ && session->network_->frames == frames && !session->stillFrame_.isActive())
                        session->checkStillFrame();
                }, Qt::QueuedConnection);
            }
            if (frames->pendingSend >= pendingSendLimit) {
                frames->sendNeedsIdr = true;
                if (generation && !frames->idrNoticePending) {
                    frames->idrNoticePending = QMetaObject::invokeMethod(session, [session, frames, generation] {
                        {
                            QMutexLocker lock(&frames->mutex);
                            if (!frames->isCurrent(generation))
                                return;
                            frames->idrNoticePending = false;
                        }
                        emit session->keyframeNeeded();
                    }, Qt::QueuedConnection);
                }
                return true;
            }
            if (frames->sendNeedsIdr && !key)
                return false;

            ++frames->pendingSend;
            auto *link = frames->link;
            // 网络线程停止处理事件后才销毁 link，停用时也会先持锁阻止新的投递。
            if (QMetaObject::invokeMethod(link, [frames, link, generation, frame = std::move(frame), stamp, codec] {
                    {
                        QMutexLocker lock(&frames->mutex);
                        --frames->pendingSend;
                        if (!frames->isCurrent(generation))
                            return;
                    }
                    link->submit(frame, stamp, codec);
                }, Qt::QueuedConnection))
                frames->sendNeedsIdr = false;
            else
                --frames->pendingSend;
            return false;
        }
    };

    QThread thread;
    QObject *worker = new QObject;
    VideoLink *link = nullptr;
    quint16 port = 0;
    std::shared_ptr<Frames> frames;
    std::atomic_int pendingReceive{0};
    bool receiveNeedsIdr = false;
    QMutex pointerMutex;
    QByteArray pendingPointer;

    bool replacePointer(const QByteArray &value)
    {
        QMutexLocker guard(&pointerMutex);
        const bool first = pendingPointer.isEmpty();
        pendingPointer = value;
        return first;
    }

    QByteArray takePointer()
    {
        QMutexLocker guard(&pointerMutex);
        return std::exchange(pendingPointer, {});
    }

    Network(DesktopSession *session, bool host, const LanAddress &local, NetworkScope scope, const MediaFactory &create)
    {
        worker->moveToThread(&thread);
        QObject::connect(&thread, &QThread::finished, worker, &QObject::deleteLater);
        thread.setObjectName(QStringLiteral("wwmm-video-net"));
        thread.start(QThread::HighPriority);
        QMetaObject::invokeMethod(
            worker,
            [&] {
                link = create ? create(host, worker) : new VideoLink(host, worker);
                if (session->internet())
                    link->useSessionTransport();
                else
                    port = link->bind(local, scope);
            },
            Qt::BlockingQueuedConnection);
        frames = std::make_shared<Frames>(session, link);
    }

    void deactivateFrames()
    {
        QMutexLocker guard(&frames->mutex);
        frames->active = false;
    }

    void restartFrames(bool displayChanged)
    {
        QMutexLocker guard(&frames->mutex);
        ++frames->generation;
        frames->idrNoticePending = false;
        if (displayChanged)
            frames->stillFramePending = false;
    }

    ~Network()
    {
        deactivateFrames();
        thread.quit();
        thread.wait();
    }
};

DesktopSession::DesktopSession(LanProbe &probe, DeviceStore &store, std::function<bool(QString &)> allowInput,
                               QObject *parent, std::function<VideoCodecCapabilities()> probeCodecs, DesktopOS platform,
                               bool acceptInbound)
    : QObject(parent), platform_(platform), probe_(probe), store_(store), allowInput_(std::move(allowInput)), data_(store, this)
{
    capabilityProbe_.setFuture(QtConcurrent::run(std::move(probeCodecs)));
    if (acceptInbound) {
        connect(&probe, &LanProbe::desktopRequested, this, [this](QTcpSocket *socket, const LanAddress &link) {
            if (installing_ || (store_.peers().isEmpty() && !accountPeerResolver_) ||
                !probe_.receiving() || !probe_.links().contains(link) ||
                !isAllowedPeer(socket->peerAddress(), link, probe_.scope())) {
                socket->abort();
                socket->deleteLater();
                return;
            }
            if (state_ != Idle)
                return acceptPending(socket, link);
            attach(socket, link, {});
            startControl();
        });
    }
    pasteTimer_.setSingleShot(true);
    pasteTimer_.setInterval(3000);
    connect(&pasteTimer_, &QTimer::timeout, this, [this] {
        if (!afterPaste_.isEmpty()) {
            sendInput(InputEvent{});
            emit notice(tr("剪贴板尚未同步，本次粘贴已取消。"));
        }
    });
    connect(&data_, &SessionData::clipboardRejected, this, [this] {
        imagePaste_.reset();
        if (!afterPaste_.isEmpty())
            sendInput(InputEvent{});
    });
    connect(&data_, &SessionData::clipboardSettled, this, &DesktopSession::drainPaste);
    connect(&data_, &SessionData::notice, this, &DesktopSession::notice);
    connect(&store, &DeviceStore::changed, this, &DesktopSession::check);
    connect(&probe, &LanProbe::endpointsChanged, this, &DesktopSession::check);
    connect(&probe, &LanProbe::receivingChanged, this, &DesktopSession::check);
    connect(&probe, &LanProbe::networkRefreshed, this, &DesktopSession::reconnectAvailabilityChanged);
    connect(&probe, &LanProbe::scopeChanged, this, [this] {
        if (control_ && !internet())
            stop(tr("网络范围已改变，请重新连接桌面。"));
        emit reconnectAvailabilityChanged();
    });
    cursorSendTimer_.setSingleShot(true);
    cursorSendTimer_.setInterval(5);
    connect(&cursorSendTimer_, &QTimer::timeout, this, &DesktopSession::flushCursorShape);
    connect(this, &DesktopSession::displaySwitched, this, [this](bool formatOnly) {
        const bool signIn = state_ == Viewing ? display_ == signInDisplayId
            : std::any_of(displays_.cbegin(), displays_.cend(), [this](const DesktopDisplay &d) {
                return d.id == display_ && d.output == DisplayOutput::SignIn;
            });
        if (signInDisplay_ != signIn) {
            signInDisplay_ = signIn;
            screenTransition_.start();
        }
        if (state_ == Sharing && network_)
            network_->restartFrames(true);
        if (!formatOnly)
            resetCursorShapes();
        retryDisplayFrameRate(formatOnly);
    });
    connect(this, &DesktopSession::captureCursorChanged, this, [this] {
        if (network_)
            network_->restartFrames(false);
    });
    firstVideoFrame_.setSingleShot(true);
    firstVideoFrame_.setInterval(900);
    retryVideo_.setSingleShot(true);
    connect(&retryVideo_, &QTimer::timeout, this, [this] {
        if (!codecProtocol_ || !display_ || format_ != Avc420 || frameRate_ > videoFps || quality_ != VideoQuality::HD)
            return;
        if (state_ == Sharing)
            startDisplay(display_);
        else if (state_ == Viewing) {
            QByteArray request(5, 'z');
            qToBigEndian(boundary_, request.data() + 1);
            if (!control_->send(request))
                interrupt(tr("视频重试连接已断开。"));
        }
    });
    connect(this, &DesktopSession::displaySwitched, this, [this] {
        retryVideo_.stop();
        awaitFormatBoundary_ = false;
        if (state_ == Viewing && codec() == VideoCodec::HEVC) {
            // 锁屏/解锁过渡期显卡与编码器重建较慢，放宽首帧等待避免误触发连续降级风暴。
            firstVideoFrame_.start(inScreenTransition() ? 3500 : 900);
        } else {
            firstVideoFrame_.stop();
        }
    });
    connect(&firstVideoFrame_, &QTimer::timeout, this, [this] {
        if (state_ == Viewing && !received_)
            recoverVideo();
    });
    stillFrame_.setSingleShot(true);
    stillFrame_.setTimerType(Qt::PreciseTimer);
    connect(&stillFrame_, &QTimer::timeout, this, &DesktopSession::checkStillFrame);
    timer_.setInterval(1000);
    connect(&timer_, &QTimer::timeout, this, &DesktopSession::check);
    connect(&rttTimer_, &QTimer::timeout, this, [this] {
        if (rttTimer_.interval() != 2000)
            rttTimer_.setInterval(2000);
        probeRtt();
    });
    settlePointer_.setSingleShot(true);
    settlePointer_.setInterval(35);
    connect(&settlePointer_, &QTimer::timeout, this, [this] {
        if (state_ == Viewing && interactive_ && latestPosition_ &&
            !control_->send(packInput(*latestPosition_)))
            interrupt(tr("输入连接已断开。"));
    });
}

DesktopSession::~DesktopSession()
{
    // 先摘除临时通道并断开回调，避免基类析构子对象时访问已销毁的会话成员。
    const auto channels = std::exchange(pendingInbound_, {});
    for (auto *channel : channels) {
        channel->disconnect();
        for (auto *timer : channel->findChildren<QTimer *>(Qt::FindDirectChildrenOnly)) {
            timer->stop();
            timer->disconnect();
        }
        delete channel;
    }
    if (network_)
        network_->deactivateFrames();
    data_.disconnect();
    data_.reset();
    if (control_)
        control_->disconnect(this);
    network_.reset();
}

QString DesktopSession::peerName() const
{
    if (!peerName_.isEmpty())
        return peerName_;
    return trustedPeerName(selected_);
}
void DesktopSession::setAccountPeerResolver(std::function<std::optional<QString>(const QByteArray &key)> fn)
{
    accountPeerResolver_ = std::move(fn);
    store_.setPeerTrustResolver(accountPeerResolver_);
}
void DesktopSession::setAccountAccessPolicy(std::function<QString()> modeFn,
                                            std::function<bool(const QString &mode, const QString &secret)> verifyFn)
{
    accountMode_ = std::move(modeFn);
    accountVerify_ = std::move(verifyFn);
}
bool DesktopSession::isTrustedPeer(const QByteArray &key) const
{
    if (key.size() != 32)
        return false;
    if (store_.peers().contains(key))
        return true;
    return accountPeerResolver_ && accountPeerResolver_(key).has_value();
}
bool DesktopSession::isAccountPeer(const QByteArray &key) const
{
    if (route_.account)
        return true;
    return key.size() == 32 && accountPeerResolver_ && accountPeerResolver_(key).has_value();
}
QString DesktopSession::trustedPeerName(const QByteArray &key) const
{
    if (key.isEmpty())
        return {};
    const auto stored = store_.peers().value(key);
    if (!stored.isEmpty())
        return stored;
    if (accountPeerResolver_) {
        if (const auto name = accountPeerResolver_(key); name && !name->isEmpty())
            return *name;
    }
    return {};
}
void DesktopSession::submitAccessPassword(const QString &secret)
{
    if (!control_ || host_ || state_ != Waiting)
        return;
    if (secret.toUtf8().size() > 200 || secret.contains(u'\r') || secret.contains(u'\n'))
        return;
    if (!control_->send("auth/resp:" + secret.toUtf8()))
        interrupt(tr("桌面连接已断开。"));
}

ConnectionStats DesktopSession::connectionStats() const
{
    auto stats = stats_;
    stats.quality = quality_;
    stats.codec = codec();
    stats.chroma = chroma();
    stats.targetFrameRate = frameRate_;
    stats.frameRateLimit = frameRateLimit_;
    stats.bitrateLimitMbps = bitrateLimitMbps_;
    stats.adaptiveReduced = quality_ < qualityLimit_;
    if (state_ == Viewing) {
        stats.peerOS = peerOS();
        stats.audioEnabled = bool(sound_);
    }
    return stats;
}

void DesktopSession::setState(State s)
{
    state_ = s;
    stateClock_.start();
    if (s == Viewing) {
        // 接管标记与验密状态只在建立连接时有效。
        forceTakeover_ = false;
        pendingAuthMode_.clear();
        setRemoteCursorVisible(preferCursor_);
        if (state_ != Viewing)
            return;
        if (rttProtocol_)
            rttTimer_.start(400);
    }
    emit changed();
    if (frameRateProtocol_ && (s == Sharing || s == Viewing))
        emit frameRateChanged();
}

void DesktopSession::view(const NearbyDevice &peer, bool withInput, bool fallback, bool force)
{
    requestView(peer, withInput, false, fallback, force);
}

void DesktopSession::viewEndpoint(const QByteArray &peerKey, const Endpoint &endpoint, bool withInput, bool fallback, bool force)
{
    const auto link = selectOutboundLink(endpoint.address, probe_.links(), probe_.scope());
    if (!endpoint.port || !link) {
        emit notice(tr("在当前网络范围内无法确定桌面地址或接口。"));
        return;
    }
    requestView({peerKey, store_.peers().value(peerKey), platform_, endpoint, *link}, withInput, true, fallback, force);
}

std::optional<Endpoint> DesktopSession::reconnectEndpoint() const
{
    if (selected_.isEmpty() || !isTrustedPeer(selected_))
        return {};
    const auto endpoint = store_.savedEndpoint(selected_);
    if (endpoint && selectOutboundLink(endpoint->address, probe_.links(), probe_.scope()))
        return endpoint;
    return {};
}

void DesktopSession::setPeerProtocol(DesktopOS os, int version, bool withInput)
{
    peerOS_ = os;
    extended_ = version >= 12;
    rich_ = version >= 13;
    adaptive_ = version >= 14;
    cursorProtocol_ = version >= 16;
    rttProtocol_ = version >= 17;
    frameRateProtocol_ = version >= 18;
    codecProtocol_ = version >= 19;
    cursorShapeProtocol_ = version >= 20;
    capsLockProtocol_ = version >= 21;
    initialMediaPrefsProtocol_ = version >= 22;
    stopReasonProtocol_ = version >= 23;
    captureCursor_ = !cursorProtocol_ || preferCursor_;
    macKeyboardProtocol_ = version >= 15 && withInput && platform_ == DesktopOS::windows && os == DesktopOS::macOS;
}

void DesktopSession::requestView(const NearbyDevice &peer, bool withInput, bool queryEndpoint, bool fallback, bool force)
{
    if (installing_ || control_ || internet() || (state_ == Interrupted && (peer.key != selected_ || withInput != interactive_)))
        return;
    if (!peer.canRequestDesktop(withInput)) {
        emit notice(tr("对方不支持所选的桌面模式。"));
        return;
    }
    if (!isTrustedPeer(peer.key)) {
        emit notice(tr("设备的配对记录已改变。请重新选中设备。"));
        return;
    }
    if (!peer.endpoint.port || !probe_.hasLink(peer.link) || !isAllowedPeer(peer.endpoint.address, peer.link, probe_.scope())) {
        emit notice(tr("对方的局域网地址已失效。设备重新上线后请再连接。"));
        return;
    }
    auto *socket = new QTcpSocket(this);
    if (!bindLanClient(*socket, peer.link, probe_.scope())) {
        socket->deleteLater();
        emit notice(tr("无法在选定的局域网接口请求桌面。"));
        return;
    }
    peerName_ = peer.name.isEmpty() ? trustedPeerName(peer.key) : peer.name;
    setPeerProtocol(peer.os, desktopVersion(peer), withInput);
    retrying_ = state_ == Interrupted;
    forceTakeover_ = force;
    attach(socket, peer.link, peer.key, withInput);
    auto *channel = control_;
    if (!channel || socket->parent() != channel)
        return;
    // 只有用户显式选择了同时具备公网身份的设备，且尚未开始认证，才允许改走公网。
    localFallback_ = fallback && !retrying_;
    if (localFallback_) {
        QTimer::singleShot(1200, channel, [this, channel] {
            if (control_ == channel && localFallback_)
                interrupt(tr("本地连接超时。"));
        });
    }
    remote_.address = peer.endpoint.address;
    auto dial = [this, channel, socket, peer] {
        QElapsedTimer tcpConnect;
        tcpConnect.start();
        connect(socket, &QTcpSocket::connected, channel, [this, channel, tcpConnect] {
            if (control_ == channel) {
                localFallback_ = false;
                stats_.tcpConnectMs = double(tcpConnect.nsecsElapsed()) / 1000000.0;
                startControl();
            }
        });
        socket->connectToHost(socketAddress(peer.endpoint.address, peer.link), peer.endpoint.port);
    };
    if (!queryEndpoint)
        return dial();
    probe_.queryEndpoint(new QTcpSocket(channel), peer.endpoint, peer.link,
                         [this, channel, withInput, dial](const EndpointQueryResult &result) {
        if (control_ != channel)
            return;
        if (const auto *failure = std::get_if<EndpointQueryFailure>(&result)) {
            if (failure->error == EndpointQueryError::InvalidReply || failure->error == EndpointQueryError::Refused)
                localFallback_ = false;
            return interrupt(failure->message());
        }
        const auto &info = std::get<EndpointInfo>(result);
        setPeerProtocol(info.os, info.desktopVersion, withInput);
        dial();
    });
}

void DesktopSession::stopForTakeover(const QString &newPeerName)
{
    if (state_ == Idle || installing_)
        return;
    // 给完整的结束原因预留空间，避免长设备名截断接管标识。
    auto name = newPeerName.toUtf8().left(160);
    while (!name.isValidUtf8())
        name.chop(1);
    takingOver_ = true;
    recoverCancelled_ = false;
    stop(newPeerName.trimmed().isEmpty() ? tr("当前连接已被其他设备强制接管并断开。")
                                        : tr("当前连接已被「%1」强制接管并断开。").arg(QString::fromUtf8(name)));
}

void DesktopSession::acceptPending(QTcpSocket *socket, const LanAddress &link)
{
    if (pendingInbound_.size() >= 4) {
        socket->abort();
        socket->deleteLater();
        return;
    }
    // 临时通道独立持有计时器和验证状态，晋升时先解除全部临时回调。
    struct PendingInbound : QTimer {
        bool forceTakeover = false;
        int authFailures = 0;
        QString authMode;
        QByteArray savedRequest;
    };
    auto *channel = new TrustedChannel(socket, store_, {}, this, TrustedChannel::Mode::Control, {}, true);
    auto *pending = new PendingInbound;
    pending->setParent(channel);
    pending->setSingleShot(true);
    pendingInbound_.insert(channel);
    auto release = [this, channel, pending] {
        pendingInbound_.remove(channel);
        channel->disconnect(pending);
        pending->stop();
        pending->deleteLater();
    };
    auto reject = [release, channel] {
        release();
        channel->deleteLater();
    };
    auto allowed = [this, channel, socket, link] {
        return !installing_ && probe_.receiving() && probe_.hasLink(link) && isTrustedPeer(channel->peerKey()) &&
               isAllowedPeer(socket->peerAddress(), link, probe_.scope());
    };
    connect(pending, &QTimer::timeout, pending, reject);
    connect(channel, &TrustedChannel::closed, pending, reject);
    connect(channel, &TrustedChannel::authenticated, pending, [allowed, reject] {
        if (!allowed())
            reject();
    });
    connect(channel, &TrustedChannel::message, pending,
            [this, pending, channel, socket, link, allowed, release, reject](const QByteArray &data) {
        if (!allowed())
            return reject();
        if (data == "K")
            return;
        const auto key = channel->peerKey();
        // 只有保存过请求且本次密码校验成功，晋升后才跳过重复验证。
        const bool verifiedRequest = !pending->savedRequest.isEmpty();
        if (verifiedRequest) {
            if (!data.startsWith("auth/resp:"))
                return reject();
            const auto raw = data.mid(10);
            if (!accountPeerResolver_ || !accountPeerResolver_(key) || !accountMode_ ||
                accountMode_() != pending->authMode || !accountVerify_)
                return reject();
            if (raw.size() > 200 || raw.contains('\r') || raw.contains('\n') ||
                !accountVerify_(pending->authMode, QString::fromUtf8(raw))) {
                if (++pending->authFailures >= 5) {
                    release();
                    return channel->finish(QByteArray("X") + tr("访问密码错误次数过多，连接已断开。").toUtf8());
                }
                // 与常规连接及 Android 共用带验证模式的重试帧。
                if (!channel->send("auth/err:" + pending->authMode.toUtf8()))
                    reject();
                return;
            }
        } else {
            if (data == "takeover/req") {
                pending->forceTakeover = true;
                return;
            }
            // 在停止旧连接之前检查端口、平台和各代媒体协商字段。
            if (data.size() < 3 || !QByteArray("VvCc").contains(data.front()) ||
                !qFromBigEndian<quint16>(data.constData() + 1))
                return reject();
            const bool control = data.front() == 'C' || data.front() == 'c';
            const int base = control ? 4 : 3;
            // 允许 macOS(1) / Windows(2) / Android(3) / iOS(4) 全平台在并发占用与强制接管路径接入。
            if (control && (data.size() < base || quint8(data[3]) < 1 || quint8(data[3]) > quint8(DesktopOS::ios)))
                return reject();
            if (data.size() > base) {
                const auto options = data.mid(base);
                const int version = quint8(options.front());
                if ((data.front() != 'v' && data.front() != 'c') || version < 13 || version > 23 ||
                    options.size() != (version < 16 ? 1 : version < 19 ? 2 : version < 22 ? 4 : 6) ||
                    (version >= 16 && quint8(options[1]) > 1) ||
                    (version >= 19 && (quint8(options[2]) > Hevc444 || quint8(options[3]) > quint8(options[2]))) ||
                    (version >= 22 && (VideoQuality(qint8(options[4])) < VideoQuality::HD ||
                                       VideoQuality(qint8(options[4])) > VideoQuality::UHD ||
                                       !validFrameRate(quint8(options[5])))))
                    return reject();
            }
            if (state_ != Idle && !pending->forceTakeover) {
                auto holder = peerName().toUtf8().left(250);
                while (!holder.isValidUtf8())
                    holder.chop(1);
                release();
                return channel->finish("busy:" + holder);
            }
            // 旧公网会话的账号标记不能用于判断新局域网设备的身份。
            if (state_ != Idle && accountPeerResolver_ && accountPeerResolver_(key) && accountMode_) {
                const auto mode = accountMode_();
                if (mode == "fixed_password" || mode == "one_time_password") {
                    pending->authMode = mode;
                    pending->savedRequest = data;
                    pending->start(60000);
                    if (!channel->send("auth/req:" + mode.toUtf8()))
                        reject();
                    return;
                }
            }
        }
        const auto request = verifiedRequest ? pending->savedRequest : data;
        release();
        stopForTakeover(trustedPeerName(key));
        if (state_ != Idle || !allowed())
            return channel->deleteLater();
        route_ = {};
        attachStream(socket, &link, {}, false, channel);
        if (control_ == channel)
            handleFrame(request, verifiedRequest);
    });
    // 密码框可能停留较久，等待期间维持主控端心跳。
    auto *heartbeat = new QTimer(pending);
    connect(heartbeat, &QTimer::timeout, pending, [channel, pending] {
        if (pending->isActive() && !pending->savedRequest.isEmpty())
            channel->send("K");
    });
    heartbeat->start(900);
    pending->start(8000);
    channel->start();
}

void DesktopSession::startControl()
{
    if ((!host_ && !codecProtocol_) || capabilityProbe_.isFinished()) {
        control_->start();
        return;
    }
    auto start = [this, channel = control_] {
        if (control_ == channel)
            channel->start();
    };
    connect(&capabilityProbe_, &QFutureWatcherBase::finished, control_, start, Qt::SingleShotConnection);
    // 冷启动时允许驱动短暂探测，超时后仍按基础格式建立连接。
    QTimer::singleShot(450, control_, start);
}

void DesktopSession::attach(QTcpSocket *socket, const LanAddress &local, QByteArray expected, bool withInput)
{
    route_ = {};
    attachStream(socket, &local, std::move(expected), withInput);
}

bool DesktopSession::beginInternet(const ConnectionInfo &info, bool force)
{
    if (installing_ || control_ || info.route != ConnectionRoute::Negotiating ||
        info.sessionId.size() != 16 || !(info.account || isTrustedPeer(info.peerKey)) ||
        (state_ != Idle && !(state_ == Interrupted && !info.host && internet() &&
                             info.peerKey == selected_ && info.control == interactive_)))
        return false;
    retrying_ = state_ == Interrupted;
    recoverPending_ = recoverCancelled_ = false;
    forceTakeover_ = force;
    selected_ = info.peerKey;
    peerName_ = info.peerName.isEmpty() ? trustedPeerName(selected_) : info.peerName;
    interactive_ = info.control;
    host_ = info.host;
    route_ = info;
    setState(Connecting);
    return route_.sessionId == info.sessionId && state_ == Connecting;
}

bool DesktopSession::attachInternet(SessionTransport *transport)
{
    if (!transport || state_ != Connecting || control_ || route_.route != ConnectionRoute::Negotiating)
        return false;
    const auto &info = transport->info();
    if (info.sessionId != route_.sessionId || info.peerKey != selected_ || info.control != interactive_ ||
        info.host != host_ || info.peerId != route_.peerId || info.service != route_.service ||
        (info.platform < int(DesktopOS::macOS) || info.platform > int(DesktopOS::ios)) ||
        info.binding.size() != 32 ||
        (!info.isDirect() && info.route != ConnectionRoute::Relay))
        return false;
    auto *stream = transport->openControl();
    if (!stream)
        return false;
    if (!host_)
        setPeerProtocol(DesktopOS(info.platform), 23, interactive_);
    route_ = info;
    transport_ = transport;
    connect(transport, &SessionTransport::finished, this, [this, transport](bool lost) {
        if (transport_ == transport)
            finishSession(tr("公网连接已断开。"), lost);
    });
    attachStream(stream, nullptr, selected_, interactive_);
    if (control_)
        startControl();
    return control_ != nullptr;
}

void DesktopSession::attachStream(QIODevice *socket, const LanAddress *local, QByteArray expected, bool withInput,
                                  TrustedChannel *authenticated)
{
    ++epoch_;
    resetCursorShapes();
    remoteCapsLock_.reset();
    const bool hadBitrateLimit = bitrateLimitMbps_ != 0 || bitrateControlSupported_;
    bitrateLimitMbps_ = 0;
    targetBitrate_ = 0;
    bitrateControlSupported_ = false;
    host_ = internet() ? route_.host : expected.isEmpty();
    interactive_ = withInput;
    format_ = preferredFormat_ = formatLimit_ = Avc420;
    if (host_) {
        codecProtocol_ = false;
        frameRateProtocol_ = false;
        rttProtocol_ = cursorProtocol_ = cursorShapeProtocol_ = false;
        capsLockProtocol_ = initialMediaPrefsProtocol_ = stopReasonProtocol_ = false;
        macKeyboardProtocol_ = adaptive_ = rich_ = extended_ = false;
        captureCursor_ = true;
    }
    cursorUnavailable_ = false;
    awaitingAccessAuth_ = false;
    hostAuthMode_.clear();
    authFailures_ = 0;
    stats_ = {};
    pointerSequence_ = pointerFence_ = lastPosition_ = 0;
    latestPosition_.reset();
    selected_ = expected;
    if (local)
        link_ = *local;
    remote_ = {};
    received_ = false;
    lastSent_.reset();
    lastReceived_.reset();
    wanted_.reset();
    control_ = authenticated ? authenticated : new TrustedChannel(socket, store_, std::move(expected), this, TrustedChannel::Mode::Control,
                                  route_.binding, host_);
    connect(control_, &TrustedChannel::closed, this, &DesktopSession::finishSession);
    auto onAuthenticated = [this, socket] {
        selected_ = control_->peerKey();
        if (!isTrustedPeer(selected_))
            return stop(tr("设备信任已撤销。"));
        if (!internet()) {
            auto *tcp = qobject_cast<QTcpSocket *>(socket);
            if (!tcp || !probe_.hasLink(link_) || !isAllowedPeer(tcp->peerAddress(), link_, probe_.scope()))
                return stop(tr("对方已离开局域网或信任已撤销。"));
            remote_.address = tcp->peerAddress();
            stats_.peer = {remote_.address, tcp->peerPort()};
        } else {
            stats_.route = route_;
        }
        if (!host_) {
            stats_.tlsVersion = control_->tlsVersion();
            stats_.cipherSuite = control_->cipherSuite();
            if (!prepareNetwork())
                return stop(internet() ? tr("无法准备公网视频接收。") : tr("无法准备局域网视频接收。"));
            const char op = interactive_ ? (extended_ ? 'c' : 'C') : (extended_ ? 'v' : 'V');
            auto request = internet() ? QByteArray(1, op) : portMessage(op, network_->port);
            if (interactive_)
                request.append(char(platform_));
            if (codecProtocol_) {
                formatLimit_ = localFormatLimit(false);
                preferredFormat_ = qMin(initialFormat_.value_or(Hevc420), formatLimit_);
            }
            if (initialMediaPrefsProtocol_) {
                qualityLimit_ = quality_ = initialQuality_.value_or(VideoQuality::FullHD);
                frameRateLimit_ = frameRate_ = initialFrameRate_.value_or(videoFps);
            }
            appendMediaOptions(request);
            if ((!internet() && forceTakeover_ && !control_->send("takeover/req")) || !control_->send(request))
                return stop(internet() ? tr("无法准备公网视频接收。") : tr("无法准备局域网视频接收。"));
            setState(Waiting);
        }
    };
    connect(control_, &TrustedChannel::authenticated, this, onAuthenticated);
    connect(control_, &TrustedChannel::message, this, &DesktopSession::handle);
    lastSeen_.start();
    keepalive_.start();
    timer_.start();
    setState(Connecting);
    if (authenticated && control_ == authenticated)
        onAuthenticated();
    if (hadBitrateLimit)
        emit bitrateLimitChanged();
}

bool DesktopSession::prepareNetwork()
{
    if (internet() ? !transport_ : (!probe_.hasLink(link_) || !isAllowedPeer(remote_.address, link_, probe_.scope())))
        return false;
    network_ = std::make_unique<Network>(this, host_, link_, probe_.scope(), mediaFactory_);
    if (internet()) {
        // 在跨线程投递之前限制双向媒体队列，避免界面繁忙时积压过期的 SRTP 数据包。
        const auto forwardMedia = [](auto *from, auto signal, auto *to, auto method) {
            auto pending = std::make_shared<std::atomic_int>(0);
            QObject::connect(from, signal, to, [pending, to, method](const QByteArray &wire) {
                if (pending->load() >= 256)
                    return;
                ++*pending;
                if (!QMetaObject::invokeMethod(to, [pending, to, method, wire] {
                    --*pending;
                    (to->*method)(wire);
                }, Qt::QueuedConnection))
                    --*pending;
            }, Qt::DirectConnection);
        };
        forwardMedia(network_->link, &VideoLink::mediaToSend, transport_.data(), &SessionTransport::sendMedia);
        forwardMedia(transport_.data(), &SessionTransport::mediaReceived, network_->link, &VideoLink::receiveMedia);
    } else if (!network_->port) {
        return false;
    }
    auto *n = network_.get();
    auto e = epoch_;
    if (!host_)
        connect(n->link, &VideoLink::receptionStats, this, [this, e](const VideoReceptionStats &sample) {
            if (epoch_ != e || state_ != Viewing)
                return;
            stats_.mediaBytesPerSecond = sample.mediaBytesPerSecond;
            stats_.videoBitsPerSecond = sample.videoBitsPerSecond;
            stats_.jitterMs = sample.jitterMs;
            stats_.lossPercent = sample.lossPercent;
            emit connectionStatsChanged();
        }, Qt::QueuedConnection);
    if (host_ && adaptive_)
        connect(n->link, &VideoLink::receptionSample, this,
                [this, e](qint64 now, int loss, int jitter, bool queued) {
                    if (epoch_ != e || state_ != Sharing || !displayReady_)
                        return;
                    const auto next = resolution_.observe(quality_, qMin(qualityLimit_, hardwareLimit_),
                                                          now, loss, jitter, queued);
                    if (next != quality_)
                        applyQuality(next, true);
                }, Qt::QueuedConnection);
    if (host_ && interactive_)
        connect(n->link, &VideoLink::pointerReceived, n->link, [this, n, e](const QByteArray &wire) {
            if (!n->replacePointer(wire))
                return;
            QMetaObject::invokeMethod(
                this,
                [this, e] {
                    if (epoch_ != e || !network_)
                        return;
                    const auto input = readInput(network_->takePointer());
                    if (input && input->kind == InputKind::Move)
                        receiveInput(*input);
                },
                Qt::QueuedConnection);
        });
    connect(
        n->link, &VideoLink::bitrateChanged, this,
        [this, e](int rate) {
            if (epoch_ == e) {
                // 切屏、帧率调整或锁屏交接都会重建采集器，此时链路不一定再次通知码率。
                targetBitrate_ = rate;
                emit bitrateChanged(captureBitrate());
            }
        },
        Qt::QueuedConnection);
    connect(
        n->link, &VideoLink::keyframeNeeded, this,
        [this, e] {
            if (epoch_ == e)
                emit keyframeNeeded();
        },
        Qt::QueuedConnection);
    connect(
        n->link, &VideoLink::failed, this,
        [this, e](const QString &error, quint32 stamp) {
            if (epoch_ != e)
                return;
            if (frameRateProtocol_ && ((display_ && qint32(stamp - boundary_) < 0) || recoverVideo(error)))
                return;
            stop(error);
        },
        Qt::QueuedConnection);
    connect(n->link, &VideoLink::transportLost, this, [this, e](const QString &reason) {
        if (epoch_ == e)
            interrupt(reason);
    }, Qt::QueuedConnection);
    // Keep at most three compressed pictures in flight to the UI/decoder.
    connect(n->link, &VideoLink::frameReady, n->link, [this, n, e](const QByteArray &frame, quint32 stamp, VideoCodec codec) {
        if (n->pendingReceive.load() >= 3) {
            n->receiveNeedsIdr = true;
            n->link->requestKeyframe();
            return;
        }
        if (n->receiveNeedsIdr) {
            bool idr = false;
            if (!validAccessUnit(frame, idr, codec) || !idr)
                return;
            n->receiveNeedsIdr = false;
        }
        ++n->pendingReceive;
        QMetaObject::invokeMethod(
            this,
            [this, e, frame, stamp, codec] {
                if (epoch_ != e || !network_)
                    return;
                --network_->pendingReceive;
                if (state_ != Viewing || codec != this->codec() || awaitFormatBoundary_)
                    return;
                if (extended_ && (!display_ || needDisplayIdr_)) {
                    bool idr = false;
                    if (!display_ || qint32(stamp - boundary_) < 0 || !validAccessUnit(frame, idr, codec, chroma()) || !idr)
                        return;
                    needDisplayIdr_ = false;
                }
                received_ = true;
                firstVideoFrame_.stop();
                lastReceived_ = stamp;
                if (wanted_ && qint32(stamp - *wanted_) >= 0)
                    wanted_.reset();
                emit this->frame(frame, stamp);
            },
            Qt::QueuedConnection);
    });
    return true;
}

bool DesktopSession::startNetwork()
{
    auto keys = control_->mediaKeys();
    if (keys.size() != 60)
        return false;
    auto audioKey = rich_ ? control_->mediaKeys(true) : QByteArray{};
    bool ok = false;
    if (!rich_ || audioKey.size() == 30)
        QMetaObject::invokeMethod(
            network_->worker, [&] { ok = network_->link->connectPeer(remote_, keys, audioKey); },
            Qt::BlockingQueuedConnection);
    OPENSSL_cleanse(keys.data(), keys.size());
    if (!audioKey.isEmpty())
        OPENSSL_cleanse(audioKey.data(), audioKey.size());
    return ok;
}

void DesktopSession::handle(const QByteArray &data)
{
    handleFrame(data, false);
}

void DesktopSession::handleFrame(const QByteArray &data, bool verified)
{
    lastSeen_.restart();
    if (data.isEmpty() || data == "K")
        return;
    // 确认弹窗期间旧会话可能已结束，空闲端按正常请求处理。
    if (data == "takeover/req")
        return;
    if (!host_ && state_ == Waiting && data.startsWith("busy:")) {
        const auto key = selected_;
        const auto name = peerName();
        const bool control = interactive_;
        localFallback_ = recoverCancelled_ = false;
        stop(tr("目标设备已被连接。"));
        emit peerBusy(key, name, QString::fromUtf8(data.mid(5)), control, false);
        return;
    }
    if (data.startsWith("auth/req:") || data.startsWith("auth/err:")) {
        if (host_ || state_ != Waiting)
            return;
        const bool retry = data.startsWith("auth/err:");
        const auto mode = QString::fromUtf8(data.mid(9));
        if (mode != QStringLiteral("fixed_password") && mode != QStringLiteral("one_time_password"))
            return;
        if (pendingAuthMode_.isEmpty())
            stateClock_.restart();
        pendingAuthMode_ = mode;
        emit accessPasswordRequired(selected_, peerName(), mode, retry);
        return;
    }
    if (data.startsWith("auth/resp:")) {
        if (!host_ || state_ != Connecting || !awaitingAccessAuth_)
            return;
        const auto raw = data.mid(10);
        const bool valid = raw.size() <= 200 && !raw.contains('\r') && !raw.contains('\n');
        const auto secret = valid ? QString::fromUtf8(raw) : QString{};
        if (valid && accountVerify_ && accountVerify_(hostAuthMode_, secret)) {
            awaitingAccessAuth_ = false;
            hostAuthMode_.clear();
            authFailures_ = 0;
            usingDirectAccess_ = true;
            startSharing(false);
        } else {
            ++authFailures_;
            if (authFailures_ >= 5) {
                awaitingAccessAuth_ = false;
                hostAuthMode_.clear();
                return stop(tr("访问密码错误次数过多，连接已断开。"));
            }
            if (!control_ || !control_->send("auth/err:" + hostAuthMode_.toUtf8()))
                return stop(tr("访问密码验证失败。"));
        }
        return;
    }
    const char op = data[0];
    if (op == 'O') {
        if (capsLockProtocol_ && state_ == Viewing && interactive_ && data.size() == 2 && quint8(data[1]) <= 1) {
            remoteCapsLock_ = data[1] != 0;
            emit capsLockReceived(*remoteCapsLock_);
        }
        // 3 字节 O 扩展子指令与 2 字节 CapsLock 帧严格区分，绝不能误触发 capsLockReceived。
        if (initialMediaPrefsProtocol_ && data.size() == 3) {
            const int mbps = quint8(data[2]);
            if (state_ == Sharing && data[1] == 'M') {
                // 被控端收到主控端码率档位请求：校验后立即应用并回发确认，保持与旧版兼容。
                if (validBitrateLimitMbps(mbps)) {
                    bitrateLimitMbps_ = mbps;
                    updateVideoBitrate(false);
                    if (!control_ || !control_->send(QByteArray("Om") + char(mbps)))
                        return interrupt(tr("码率设置连接已断开。"));
                    emit bitrateLimitChanged();
                    emit connectionStatsChanged();
                }
            } else if (state_ == Viewing && data[1] == 'm') {
                // 查看端收到被控端能力通告或档位确认。
                if (validBitrateLimitMbps(mbps)) {
                    const bool first = !bitrateControlSupported_;
                    bitrateControlSupported_ = true;
                    bitrateLimitMbps_ = mbps;
                    emit bitrateLimitChanged();
                    emit connectionStatsChanged();
                    // 首次确认对端支持后，自动下发本机为该设备记忆的偏好档位。
                    if (first && initialBitrateLimitMbps_ && validBitrateLimitMbps(*initialBitrateLimitMbps_) &&
                        *initialBitrateLimitMbps_ != mbps)
                        chooseBitrateLimitMbps(*initialBitrateLimitMbps_);
                }
            }
        }
        return;
    }
    if (extended_ && (state_ == Sharing || state_ == Viewing)) {
        if (rich_ && mediaMessage(data))
            return;
        if (internet() && state_ == Viewing && interactive_ && transport_ && op == 'B' && data.size() == 17) {
            data_.bindInternet(*transport_, data.sliced(1));
            return;
        }
        if (internet() && data == "wan/lock" && state_ == Viewing) {
            data_.reset();
            return;
        }
        if (!internet() && state_ == Viewing && interactive_ && data.size() == 19 && data[0] == 'B') {
            data_.join(link_, remote_.address, selected_, data, rich_, probe_.scope(), codecProtocol_);
            return;
        }
        if (displayMessage(data)) {
            if (state_ == Sharing && data.startsWith('R') && displayReady_)
                retryVideoDelay_ = 350;
            return;
        }
    }
    if (state_ == Viewing && data.size() == 5 && data[0] == 'F') {
        const auto stamp = qFromBigEndian<quint32>(data.constData() + 1);
        if (!lastReceived_ || qint32(stamp - *lastReceived_) > 0) {
            if (!wanted_)
                missingSince_.start();
            wanted_ = stamp;
            refreshVideo();
        }
        return;
    }
    if (data == "X")
        return stop(tr("对方已结束本次桌面会话。"));
    if (op == 'X' && data.startsWith("X当前连接已被") && data.endsWith("强制接管并断开。")) {
        const auto reason = QString::fromUtf8(data.mid(1));
        recoverCancelled_ = false;
        stop(reason);
        emit preempted(reason);
        return;
    }
    if (stopReasonProtocol_ && op == 'X' && data.size() > 1)
        return stop(QString::fromUtf8(QByteArrayView(data).sliced(1)));
    if (data == "D" && adaptive_ && (state_ == Viewing || state_ == Sharing || state_ == Waiting))
        return interrupt(internet() ? tr("对方的公网连接已中断。") : tr("对方的局域网连接已中断。"));
    if (data == "N")
        return stop(tr("对方拒绝了本次桌面请求。"));
    if (state_ == Sharing && interactive_ && data.startsWith('I')) {
        auto input = readInput(data);
        if (!input || (input->macKeyboard && !macKeyboardProtocol_))
            return stop(tr("对方发送了无效的输入事件。"));
        return receiveInput(*input);
    }
    if (state_ == Viewing && interactive_ && data.size() == 2 && data[0] == 'J' &&
        quint8(data[1]) <= quint8(InputFocus::Office)) {
        emit focusReceived(InputFocus(quint8(data[1])));
        return;
    }
    const bool modern = op == 'v' || op == 'y' || op == 'c' || op == 'a';
    const bool controlOffer = op == 'C' || op == 'A' || op == 'c' || op == 'a';
    // 公网控制帧由已绑定的媒体通道代替 UDP 端口，不能向局域网分支注入地址。
    const int osOffset = internet() ? 1 : 3;
    const int baseSize = osOffset + int(controlOffer);
    const bool cursorOptions = modern && data.size() == baseSize + 2 && quint8(data.back()) <= 1;
    const bool initialMediaPrefsOffer = modern && data.size() == baseSize + 6 &&
                                        (data[baseSize] == 22 || data[baseSize] == 23);
    const bool stopReasonOffer = initialMediaPrefsOffer && data[baseSize] == 23;
    const bool legacyCodecOffer = modern && data.size() == baseSize + 4 &&
                                  data[baseSize] >= 19 && data[baseSize] <= 21;
    const bool codecOffer = (initialMediaPrefsOffer || legacyCodecOffer) &&
                            quint8(data[baseSize + 1]) <= 1 && quint8(data[baseSize + 2]) <= Hevc444 &&
                            quint8(data[baseSize + 3]) <= quint8(data[baseSize + 2]);
    const bool cursorShapeOffer = codecOffer && data[baseSize] >= 20;
    const bool capsLockOffer = codecOffer && data[baseSize] >= 21;
    const bool frameRateOffer = codecOffer || (cursorOptions && data[baseSize] == 18);
    const bool rttOffer = frameRateOffer || (cursorOptions && data[baseSize] == 17);
    const bool cursorOffer = rttOffer || (cursorOptions && data[baseSize] == 16);
    const bool v15 = modern && data.size() == baseSize + 1 && data.back() == 15;
    // macOS 共享端遇到 Android 或 iOS 主控端时同样启用 Mac 键位映射协议。
    const bool macKeysOffer = (cursorOffer || v15) && controlOffer &&
        ((host_ && platform_ == DesktopOS::macOS &&
          (quint8(data[osOffset]) == quint8(DesktopOS::windows) ||
           isMobileControllerOS(DesktopOS(quint8(data[osOffset]))))) ||
         (!host_ && platform_ == DesktopOS::windows && quint8(data[osOffset]) == quint8(DesktopOS::macOS)));
    const bool adaptiveOffer = cursorOffer || macKeysOffer || (modern && data.size() == baseSize + 1 && quint8(data.back()) == 14);
    const bool richOffer = adaptiveOffer || (modern && data.size() == baseSize + 1 && quint8(data.back()) == 13);
    const auto requestedQuality = initialMediaPrefsOffer ? VideoQuality(qint8(data[baseSize + 4])) : VideoQuality::FullHD;
    const int requestedFps = initialMediaPrefsOffer ? quint8(data[baseSize + 5]) : videoFps;
    if (data.size() < baseSize || (!richOffer && data.size() != baseSize) ||
        (initialMediaPrefsOffer && (requestedQuality < VideoQuality::HD || requestedQuality > VideoQuality::UHD ||
                                   !validFrameRate(requestedFps))) ||
        (controlOffer && quint8(data[osOffset]) != quint8(DesktopOS::macOS) &&
         quint8(data[osOffset]) != quint8(DesktopOS::windows) &&
         !isMobileControllerOS(DesktopOS(quint8(data[osOffset])))))
        return stop(tr("对方发送了无效的桌面消息。"));
    if (!isTrustedPeer(selected_))
        return stop(tr("设备信任已撤销。"));
    if (internet()) {
        if (!stopReasonOffer || controlOffer != route_.control ||
            (controlOffer && quint8(data[osOffset]) != route_.platform))
            return stop(tr("公网请求与已验证的访问模式不符。"));
    } else {
        remote_.port = qFromBigEndian<quint16>(data.constData() + 1);
        if (!remote_.port || !isAllowedPeer(remote_.address, link_, probe_.scope()))
            return stop(tr("桌面端口或设备身份无效。"));
    }
    if (host_ && state_ == Connecting &&
        (op == 'V' || op == 'v' || (controlOffer && (op == 'C' || op == 'c')))) {
        extended_ = modern;
        rich_ = richOffer;
        adaptive_ = adaptiveOffer;
        macKeyboardProtocol_ = macKeysOffer;
        cursorProtocol_ = cursorOffer;
        cursorShapeProtocol_ = cursorShapeOffer;
        capsLockProtocol_ = capsLockOffer;
        rttProtocol_ = rttOffer;
        frameRateProtocol_ = frameRateOffer;
        codecProtocol_ = codecOffer;
        initialMediaPrefsProtocol_ = initialMediaPrefsOffer;
        stopReasonProtocol_ = stopReasonOffer;
        if (codecOffer) {
            formatLimit_ = qMin(localFormatLimit(true), Format(quint8(data[baseSize + 2])));
            format_ = preferredFormat_ = qMin(formatLimit_, Format(quint8(data[baseSize + 3])));
        }
        if (initialMediaPrefsOffer) {
            // 首次创建虚拟屏和启动采集时直接使用协商值。
            qualityLimit_ = quality_ = requestedQuality;
            frameRateLimit_ = frameRate_ = requestedFps;
        }
        captureCursor_ = !cursorOffer || data[baseSize + 1] != 0;
        interactive_ = controlOffer;
        if (interactive_)
            peerOS_ = DesktopOS(quint8(data[osOffset]));
        if (verified) {
            usingDirectAccess_ = true;
            startSharing(false);
        } else if (isAccountPeer(selected_)) {
            const auto mode = accountMode_ ? accountMode_() : QStringLiteral("direct");
            if (mode.isEmpty() || mode == QStringLiteral("direct")) {
                usingDirectAccess_ = true;
                startSharing(false);
            } else if (mode == QStringLiteral("fixed_password") || mode == QStringLiteral("one_time_password")) {
                hostAuthMode_ = mode;
                awaitingAccessAuth_ = true;
                stateClock_.restart();
                if (!control_ || !control_->send("auth/req:" + mode.toUtf8()))
                    return stop(tr("无法发起访问验证。"));
            } else {
                setState(Requested);
            }
        } else if (!internet() && store_.allowsDirectAccess(selected_)) {
            usingDirectAccess_ = true;
            startSharing(false);
        } else {
            setState(Requested);
        }
    } else if (!host_ && state_ == Waiting && modern == extended_ && richOffer == rich_ && adaptiveOffer == adaptive_ &&
               macKeysOffer == macKeyboardProtocol_ && cursorOffer == cursorProtocol_ && rttOffer == rttProtocol_ &&
               frameRateOffer == frameRateProtocol_ && codecOffer == codecProtocol_ &&
               cursorShapeOffer == cursorShapeProtocol_ && capsLockOffer == capsLockProtocol_ &&
               initialMediaPrefsOffer == initialMediaPrefsProtocol_ && (!stopReasonOffer || stopReasonProtocol_) &&
               (!cursorOffer || (data[baseSize + 1] != 0) == captureCursor_) &&
               ((!interactive_ && (op == 'Y' || op == 'y')) ||
                (interactive_ && controlOffer && (op == 'A' || op == 'a')))) {
        stopReasonProtocol_ = stopReasonOffer;
        if (interactive_)
            peerOS_ = DesktopOS(quint8(data[osOffset]));
        if (codecOffer) {
            const auto limit = Format(quint8(data[baseSize + 2]));
            const auto preferred = Format(quint8(data[baseSize + 3]));
            if (limit > formatLimit_ || preferred != qMin(limit, preferredFormat_))
                return stop(tr("对方确认了未协商的视频格式。"));
            formatLimit_ = limit;
            format_ = preferredFormat_ = preferred;
        }
        if (initialMediaPrefsOffer && (requestedQuality != qualityLimit_ || requestedFps != frameRateLimit_))
            return stop(tr("对方确认了未协商的画质或帧率。"));
        if (!startNetwork())
            return stop(tr("无法启动加密视频接收。"));
        retrying_ = false;
        setState(Viewing);
    } else
        stop(tr("桌面请求状态已改变。"));
}

void DesktopSession::accept(bool rememberDevice)
{
    if (state_ == Requested)
        startSharing(!internet() && rememberDevice && interactive_);
}

void DesktopSession::startSharing(bool rememberDevice)
{
    if (!isTrustedPeer(selected_) || (internet() ? !transport_ :
        (!probe_.receiving() || !probe_.hasLink(link_) || !isAllowedPeer(remote_.address, link_, probe_.scope()))))
        return stop(tr("无法在当前局域网共享桌面。"));
    QString reason;
    if (interactive_ && !allowInput_(reason))
        return stop(reason);
    if (!prepareNetwork() || !startNetwork())
        return stop(tr("无法在当前局域网共享桌面。"));
    if (rememberDevice) {
        if (!store_.setDirectAccess(selected_, true, reason))
            return stop(reason);
        usingDirectAccess_ = true;
    }
    const char op = interactive_ ? (extended_ ? 'a' : 'A') : (extended_ ? 'y' : 'Y');
    auto reply = internet() ? QByteArray(1, op) : portMessage(op, network_->port);
    if (interactive_)
        reply.append(char(platform_));
    appendMediaOptions(reply);
    if (!control_->send(reply))
        return stop(tr("无法在当前局域网共享桌面。"));
    if (codecProtocol_)
        updateVideoBitrate();
    setState(Sharing);
    // 只向 v22 及以上通告扩展。更早的客户端可能将未知 O 帧当作非法握手并断开。
    if (initialMediaPrefsProtocol_ && control_ &&
        !control_->send(QByteArray("Om") + char(bitrateLimitMbps_)))
        return stop(tr("码率设置连接已断开。"));
    offerHostData();
}

void DesktopSession::setHostScreenLocked(bool locked)
{
    if (state_ != Sharing || hostScreenLocked_ == locked) return;
    hostScreenLocked_ = locked;
    screenTransition_.start();
    if (locked) {
        data_.reset();
        if (internet() && control_ && !control_->send("wan/lock"))
            return interrupt(tr("公网连接已断开。"));
        afterPaste_.clear();
        imagePaste_.reset();
    } else {
        if (control_) {
            if (!control_->send("K"))
                return interrupt(tr("桌面连接已断开。"));
            keepalive_.restart();
        }
        offerHostData();
    }
}

void DesktopSession::offerHostData()
{
    if (state_ == Sharing && !hostScreenLocked_ && extended_ && interactive_ && !data_.ready()) {
        if (internet()) {
            const auto token = QUuid::createUuid().toRfc4122();
            if (transport_ && data_.bindInternet(*transport_, token) && !control_->send("B" + token))
                interrupt(tr("公网连接已断开。"));
            return;
        }
        const auto offer = data_.listen(link_, remote_.address, selected_, rich_, probe_.scope(), codecProtocol_);
        if (!offer.isEmpty() && !control_->send(offer))
            interrupt(tr("桌面连接已断开。"));
    }
}

void DesktopSession::setAutoMacKeys(bool enabled)
{
    if (autoMacKeys_ == enabled)
        return;
    if (state_ == Viewing && macKeyboardProtocol_)
        sendInput(InputEvent{});
    autoMacKeys_ = enabled;
    emit macKeyboardChanged(usesMacKeyboard());
}

void DesktopSession::sendInput(InputEvent input, bool useMacKeyboard)
{
    if (state_ != Viewing || !interactive_ || !network_ ||
        (extended_ && !displayReady_ && input.kind != InputKind::Reset))
        return;
    data_.noteActivity();
    input.macKeyboard = useMacKeyboard && usesMacKeyboard() && input.carriesModifiers();
    if (input.kind == InputKind::Reset) {
        imagePaste_.reset();
        pasteTimer_.stop();
        afterPaste_.clear();
    } else {
        const bool paste = input.isPasteShortcut(platform_);
        if (paste)
            emit beforePaste();
        if (paste && data_.imagePending()) {
            if (!imagePaste_)
                sendInput(InputEvent{});
            if (!control_)
                return;
            imagePaste_ = input;
            imagePasteHeldMods_ = input.mods;
            pasteRevision_ = data_.clipboardRevisionId();
            return;
        }
        // Keep typing and pointer traffic live while a large screenshot is in flight.
        // An action that changes the insertion target cancels a deferred paste.
        if (imagePaste_ && input.kind != InputKind::Move) {
            if (input.kind == InputKind::KeyUp && (input.key == imagePaste_->key || modifierBit(input.key)))
                imagePasteHeldMods_ = input.mods;
            else
                imagePaste_.reset();
        }
        if ((paste && data_.clipboardPending()) || !afterPaste_.isEmpty()) {
            if (input.kind == InputKind::Move)
                return;
            if (afterPaste_.size() < 128) {
                if (afterPaste_.isEmpty())
                    pasteTimer_.start();
                afterPaste_.append(input);
                return;
            }
            return sendInput(InputEvent{});
        }
    }
    if (input.kind == InputKind::Move) {
        input.sequence = ++pointerSequence_;
        input.fence = pointerFence_;
        latestPosition_ = input;
        settlePointer_.start();
        auto *n = network_.get();
        if (n->replacePointer(packInput(input)))
            QMetaObject::invokeMethod(
                n->link, [n] { n->link->sendPointer(n->takePointer()); }, Qt::QueuedConnection);
        return;
    }
    if (input.kind == InputKind::Reset || input.kind == InputKind::ButtonDown ||
        input.kind == InputKind::ButtonUp || input.kind == InputKind::Wheel) {
        input.sequence = pointerFence_ = ++pointerSequence_;
        settlePointer_.stop();
        latestPosition_.reset();
    }
    if (input.kind == InputKind::Text) {
        for (const auto &part : inputTextChunks(input.text)) {
            input.text = part;
            if (!control_->send(packInput(input)))
                return interrupt(tr("文字输入连接已断开。"));
        }
    } else if (!control_->send(packInput(input)))
        interrupt(tr("输入连接已断开。"));
}

void DesktopSession::receiveInput(const InputEvent &input)
{
    if (state_ != Sharing || !interactive_ || (extended_ && !displayReady_ && input.kind != InputKind::Reset))
        return;
    data_.noteActivity();
    if (input.kind == InputKind::Move) {
        if (input.fence != pointerFence_ || !newerInput(input.sequence, lastPosition_))
            return;
        lastPosition_ = input.sequence;
    } else if (input.kind == InputKind::ButtonDown || input.kind == InputKind::ButtonUp ||
               input.kind == InputKind::Wheel || input.kind == InputKind::Reset) {
        if (!newerInput(input.sequence, pointerFence_))
            return;
        pointerFence_ = lastPosition_ = input.sequence;
    }
    emit inputReceived(input);
}

void DesktopSession::drainPaste()
{
    if (data_.clipboardPending())
        return;
    pasteTimer_.stop();
    const auto imagePaste = std::exchange(imagePaste_, {});
    if (imagePaste && data_.clipboardEnabled() && pasteRevision_ == data_.clipboardRevisionId() &&
        state_ == Viewing && displayReady_) {
        auto release = *imagePaste;
        release.kind = InputKind::KeyUp;
        release.mods = imagePaste->macKeyboard ? imagePasteHeldMods_ : 0;
        if (!control_->send(packInput(*imagePaste)) || !control_->send(packInput(release)))
            return interrupt(tr("截图粘贴连接已断开。"));
    }
    const auto pending = std::exchange(afterPaste_, {});
    if (!pending.isEmpty() && !data_.clipboardEnabled())
        return sendInput(InputEvent{});
    for (const auto &event : pending)
        sendInput(event);
}

void DesktopSession::reportFocus(InputFocus focus)
{
    if (state_ == Sharing && interactive_ && !control_->send(QByteArray("J", 1).append(char(focus))))
        interrupt(tr("输入连接已断开。"));
}

void DesktopSession::reportCapsLock(bool on)
{
    if (state_ == Sharing && interactive_ && capsLockProtocol_ &&
        !control_->send(QByteArray("O", 1).append(char(on ? 1 : 0))))
        interrupt(tr("输入连接已断开。"));
}

void DesktopSession::sendFrame(QByteArray frame, quint32 stamp, bool key)
{
    if (state_ != Sharing || !network_ || !control_)
        return;
    lastSent_ = stamp;
    stillFrame_.start(stillFrameMs);
    if (Network::Frames::enqueue(network_->frames, std::nullopt, codec(), std::move(frame), stamp, key))
        emit keyframeNeeded();
}

EncodedFrame DesktopSession::directFrameSender()
{
    if (state_ != Sharing || !network_ || !control_)
        return {};
    const auto &frames = network_->frames;
    QMutexLocker guard(&frames->mutex);
    return [weak = std::weak_ptr(frames), generation = frames->generation, codec = codec()]
           (QByteArray frame, quint32 stamp, bool key) {
        if (auto frames = weak.lock())
            Network::Frames::enqueue(frames, generation, codec, std::move(frame), stamp, key);
    };
}

void DesktopSession::checkStillFrame()
{
    if (state_ != Sharing || !network_ || !control_)
        return;
    qint64 remaining;
    {
        auto &frames = *network_->frames;
        QMutexLocker guard(&frames.mutex);
        if (!frames.active || !frames.stillFramePending)
            return;
        remaining = stillFrameMs - (videoClockUs() - frames.lastSentAtUs) / 1000;
        if (remaining <= 0) {
            lastSent_ = frames.lastSent;
            frames.stillFramePending = false;
        }
    }
    if (remaining > 0) {
        stillFrame_.start(int(remaining));
        return;
    }
    QByteArray frame(5, 'F');
    qToBigEndian(*lastSent_, frame.data() + 1);
    if (!control_->send(frame))
        interrupt(tr("桌面连接已断开。"));
}

void DesktopSession::attachSound()
{
    if (!network_)
        return;
    auto *link = network_->link;
    QMetaObject::invokeMethod(
        link, [link, stream = sound_] { link->setAudio(stream); }, Qt::QueuedConnection);
}

void DesktopSession::applyQuality(VideoQuality quality, bool keepEstimate)
{
    if (state_ != Sharing || !rich_ || !display_ || !network_)
        return;
    const bool changed = quality != quality_;
    quality_ = quality;
    auto message = QByteArray("q") + char(quality);
    if (adaptive_)
        message.append(char(qualityLimit_));
    if (!control_->send(message))
        return interrupt(tr("画质连接已断开。"));
    emit qualityChanged();
    if (changed || !adaptive_) {
        updateVideoBitrate(keepEstimate);
        startDisplay(display_, adaptive_ && displayReady_);
    }
    emit connectionStatsChanged();
}

int DesktopSession::captureBitrate() const
{
    // 网络线程可能尚未回报新档位。先按当前设置收紧，避免首帧沿用切换前的高码率。
    const int ceiling = effectiveBitrateCeiling(quality_, frameRate_, codec(), chroma(), bitrateLimitMbps_);
    return targetBitrate_ > 0 ? qMin(targetBitrate_, ceiling) : ceiling;
}

void DesktopSession::updateVideoBitrate(bool keepEstimate)
{
    if (!network_)
        return;
    auto *link = network_->link;
    QMetaObject::invokeMethod(link, [link, quality = quality_, fps = frameRate_, keepEstimate,
                                     codec = codec(), chroma = chroma(), bitrate = bitrateLimitMbps_] {
        link->setQuality(quality, keepEstimate, fps, codec, chroma, bitrate);
    }, Qt::QueuedConnection);
}

void DesktopSession::retryDisplayFrameRate(bool formatOnly)
{
    if (state_ != Sharing || !frameRateProtocol_ || formatOnly)
        return;
    const auto screen = std::find_if(displays_.cbegin(), displays_.cend(),
                                     [this](const auto &d) { return d.id == display_; });
    if (screen == displays_.cend() ||
        (screen->id == frameRateDisplay_.id && screen->persistentId == frameRateDisplay_.persistentId))
        return;
    // 切屏已经触发采集启动，在新屏幕上重试用户上限时只需同步参数。
    frameRateDisplay_ = *screen;
    hardwareFrameRateLimit_ = 120;
    if (frameRate_ != frameRateLimit_)
        applyFrameRate(frameRateLimit_, false);
}

void DesktopSession::refreshVideo()
{
    if (state_ == Viewing && network_)
        QMetaObject::invokeMethod(network_->link, &VideoLink::requestKeyframe, Qt::QueuedConnection);
}

bool DesktopSession::inScreenTransition() const
{
    return hostScreenLocked_ || signInDisplay_ ||
           (screenTransition_.isValid() && screenTransition_.elapsed() < screenTransitionMs);
}

qint64 DesktopSession::heartbeatTimeoutMs(bool interactive, NetworkScope scope, bool screenTransition)
{
    return interactive && scope == NetworkScope::DirectLinkOnly && !screenTransition ? 4500 : 14000;
}

void DesktopSession::check()
{
    if (usingDirectAccess_ && !store_.allowsDirectAccess(selected_) && !isAccountPeer(selected_))
        return stop(tr("已撤销此设备的免确认访问，本次共享已结束。"));
    if ((!selected_.isEmpty() && !isTrustedPeer(selected_)) || (host_ && !internet() && !probe_.receiving()))
        return stop(tr("设备信任或接收开关已改变。"));
    if (!control_)
        return;
    if (!internet() && (!probe_.hasLink(link_) || (!remote_.address.isNull() && !isAllowedPeer(remote_.address, link_, probe_.scope()))))
        return interrupt(tr("本机局域网接口已改变。"));
    if (state_ == Connecting && stateClock_.elapsed() > (awaitingAccessAuth_ ? 60000 : 7000))
        return interrupt(tr("桌面连接超时。"));
    if ((state_ == Waiting || state_ == Requested) &&
        stateClock_.elapsed() > (pendingAuthMode_.isEmpty() ? 45000 : 60000))
        return stop(tr("本次桌面请求已超时。"));
    if (state_ == Connecting) {
        if (awaitingAccessAuth_ && keepalive_.elapsed() >= 900) {
            if (!control_->send("K"))
                return interrupt(tr("桌面连接已断开。"));
            keepalive_.restart();
        }
        return;
    }
    const bool screenTransition = inScreenTransition();
    const bool checkDirect = route_.isDirect() && !screenTransition &&
                             (state_ == Viewing || state_ == Sharing);
    if (lastSeen_.elapsed() > (checkDirect ? 3000 : heartbeatTimeoutMs(interactive_, probe_.scope(), screenTransition)))
        return interrupt(internet() ? tr("公网桌面连接已超时。") : tr("局域网桌面连接已超时。"));
    if (keepalive_.elapsed() >= (interactive_ || checkDirect ? 900 : 2500)) {
        if (!control_->send("K"))
            return interrupt(tr("桌面连接已断开。"));
        keepalive_.restart();
    }
    if (state_ == Viewing && wanted_ && received_) {
        refreshVideo();
        if (missingSince_.elapsed() > (checkDirect ? 3000 : 12000))
            return interrupt(internet() ? tr("公网画面更新超时。") : tr("无法更新桌面，请检查局域网 UDP 连接。"));
    }
    if (state_ == Viewing && !received_) {
        refreshVideo();
        if (stateClock_.elapsed() > 6500 && (codecProtocol_ ? recoverVideo() :
                ((!frameRateFallbackPending_ && reduceFrameRate()) || reduceQuality()))) {
            stateClock_.restart();
            return;
        }
        if (stateClock_.elapsed() > 15000)
            stop(tr("未收到桌面画面，请检查共享端的录屏权限和局域网 UDP。"));
    }
}

void DesktopSession::pauseInternetRecovery()
{
    if (internet() && state_ == Interrupted && recoverPending_) {
        recoverPending_ = false;
        emit changed();
    }
}

void DesktopSession::cancelInternetRecovery()
{
    if (!internet() || !retrying_ || host_ || (state_ != Interrupted && state_ != Waiting && state_ != Connecting))
        return;
    recoverPending_ = false;
    recoverCancelled_ = true;
    if (state_ == Interrupted)
        emit changed();
    else
        finishSession(tr("已取消重连。"), false);
}

void DesktopSession::stop(const QString &reason)
{
    finishSession(reason, false);
}

void DesktopSession::interrupt(const QString &reason)
{
    finishSession(reason, true);
}

void DesktopSession::finishSession(const QString &reason, bool transportLost)
{
    if (!control_ && !(internet() && state_ == Connecting) && (state_ != Interrupted || transportLost))
        return;
    if (network_)
        network_->deactivateFrames();
    stillFrame_.stop();
    const bool resume = (transportLost || (recoverCancelled_ && state_ != Interrupted)) && !host_ && (state_ == Viewing || retrying_) &&
                        isTrustedPeer(selected_);
    const bool targetUnreachable = transportLost && !host_ && !internet() && state_ == Connecting;
    const auto fallbackKey = targetUnreachable && localFallback_ ? selected_ : QByteArray{};
    const bool fallbackControl = interactive_;
    const bool force = std::exchange(forceTakeover_, false);
    pendingAuthMode_.clear();
    const bool takeover = std::exchange(takingOver_, false);
    localFallback_ = false;
    const auto closingRoute = route_;
    const bool recover = resume && state_ == Viewing && route_.isDirect();
    const auto noticeText = reason.isEmpty() ? tr("本次桌面会话已结束。") : reason;
    QByteArray last = transportLost && adaptive_ ? "D" : (state_ == Requested && reason.isEmpty() ? "N" : "X");
    auto *channel = std::exchange(control_, nullptr);
    if (channel) {
        if (!transportLost && (stopReasonProtocol_ || takeover) && last == "X" && !reason.isEmpty()) {
            // 控制帧最多 255 字节，操作码占一字节，末尾只保留完整字符。
            auto detail = reason.toUtf8().left(254);
            while (!detail.isValidUtf8())
                detail.chop(1);
            last += detail;
        }
        channel->disconnect(this);
        channel->finish(last);
    }
    ++epoch_;
    usingDirectAccess_ = false;
    timer_.stop();
    pasteTimer_.stop();
    firstVideoFrame_.stop();
    retryVideo_.stop();
    retryVideoDelay_ = 350;
    settlePointer_.stop();
    rttTimer_.stop();
    pendingRttToken_.reset();
    rttClock_.invalidate();
    latestPosition_.reset();
    imagePaste_.reset();
    afterPaste_.clear();
    awaitingAccessAuth_ = false;
    hostAuthMode_.clear();
    authFailures_ = 0;
    resetCursorShapes();
    hostScreenLocked_ = signInDisplay_ = false;
    screenTransition_.invalidate();
    data_.reset();
    displays_.clear();
    announced_.clear();
    display_ = 0;
    rememberOnPresent_.clear();
    const bool hadFrameRateControl = frameRateProtocol_;
    const bool hadBitrateLimit = bitrateLimitMbps_ != 0 || bitrateControlSupported_;
    frameRateProtocol_ = frameRateFallbackPending_ = false;
    bitrateLimitMbps_ = 0;
    targetBitrate_ = 0;
    bitrateControlSupported_ = false;
    codecProtocol_ = formatFallbackPending_ = awaitFormatBoundary_ = false;
    format_ = preferredFormat_ = formatLimit_ = Avc420;
    frameRate_ = frameRateLimit_ = videoFps;
    hardwareFrameRateLimit_ = 120;
    frameRateDisplay_ = {};
    rttProtocol_ = cursorProtocol_ = cursorShapeProtocol_ = cursorUnavailable_ = false;
    capsLockProtocol_ = initialMediaPrefsProtocol_ = stopReasonProtocol_ = false;
    remoteCapsLock_.reset();
    macKeyboardProtocol_ = adaptive_ = rich_ = extended_ = false;
    displayReady_ = needDisplayIdr_ = listing_ = false;
    captureCursor_ = true;
    qualityLimit_ = quality_ = VideoQuality::FullHD;
    hardwareLimit_ = VideoQuality::UHD;
    resolution_ = {};
    localSound_ = peerSound_ = 0;
    sound_.reset();
    network_.reset();
    stats_ = {};
    transport_ = nullptr;
    if (!resume) {
        route_ = {};
        initialQuality_.reset();
        initialFrameRate_.reset();
        initialBitrateLimitMbps_.reset();
        selected_.clear();
        peerName_.clear();
        interactive_ = false;
    }
    recoverPending_ = recover;
    if (!resume)
        recoverCancelled_ = false;
    retrying_ = resume;
    setState(resume ? Interrupted : Idle);
    if (closingRoute.internet())
        emit internetEnded(closingRoute.sessionId, recover, transportLost, takeover);
    if (hadFrameRateControl)
        emit frameRateChanged();
    if (hadBitrateLimit)
        emit bitrateLimitChanged();
    if (!resume)
        emit ended(targetUnreachable);
    emit notice(noticeText);
    if (!fallbackKey.isEmpty() && state_ == Idle)
        emit localUnreachable(fallbackKey, fallbackControl, force);
}
} // namespace wwmm
