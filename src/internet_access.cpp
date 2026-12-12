#include "internet_access.h"
#include <QCoreApplication>
#include <QDir>
#include <QJsonDocument>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QUrl>
#include <QUuid>
#include <QtConcurrentRun>
#include <QtEndian>

namespace wwmm {
namespace {
QString encoded(const QByteArray &key) { return QString::fromLatin1(key.toBase64()); }
QByteArray decoded(const QJsonValue &v) { return QByteArray::fromBase64(v.toString().toLatin1(), QByteArray::AbortOnBase64DecodingErrors); }
QString hex(const QByteArray &sid) { return QString::fromLatin1(sid.toHex()); }
bool validId(const QString &s)
{
    static const QRegularExpression re(QStringLiteral("^[0-9]{12}\\z"));
    return re.match(s).hasMatch();
}
}
QString InternetAccess::digits(QString v)
{
    return v.remove(u' ');
}
QString InternetAccess::formatId(const QString &id)
{
    if (!validId(id))
        return {};
    return id.left(3) + u' ' + id.mid(3, 3) + u' ' + id.mid(6, 3) + u' ' + id.mid(9);
}
QString InternetAccess::origin(const QString &server)
{
    QUrl u(server.trimmed(), QUrl::StrictMode);
    if (!u.isValid() || u.scheme() != "https" || u.host().isEmpty() || !u.userInfo().isEmpty() ||
        u.authority().contains(u'@') || u.hasQuery() || u.hasFragment() || u.port() == 0 ||
        (!u.path().isEmpty() && u.path() != "/"))
        return {};
    if (u.port() == 443)
        u.setPort(-1);
    u.setPath({});
    return u.toString(QUrl::FullyEncoded);
}
InternetAccess::InternetAccess(DeviceStore &store, DesktopSession &desktop, QObject *parent)
    : QObject(parent), store_(store), desktop_(desktop)
{
    const QDir bin(QCoreApplication::applicationDirPath());
#ifdef Q_OS_MACOS
    helper_ = bin.filePath(bin.dirName() == "MacOS" ? "../Helpers/wwmm-network" : "wwmm-network");
#else
    helper_ = bin.filePath("wwmm-network.exe");
#endif
    expireTimer_.setSingleShot(true);
    expireTimer_.setTimerType(Qt::PreciseTimer);
    connect(&expireTimer_, &QTimer::timeout, this, &InternetAccess::cancelPair);
    connect(&store_, &DeviceStore::changed, this, [this] {
        if (!request_.peerKey.isEmpty() && !pairing() && !store_.peers().contains(request_.peerKey))
            stopCall(true);
        if (online_)
            settings();
        emit changed();
    });
    connect(&desktop_, &DesktopSession::retryInternet, this, [this] {
        if (desktop_.state() == DesktopSession::Interrupted && desktop_.internet() &&
            !dial(desktop_.peerKey(), desktop_.interactive()))
            emit notice(tr("尚未连接公网服务，请先检查网络或服务器设置。"));
    });
    connect(&desktop_, &DesktopSession::internetEnded, this, [this](const QByteArray &sid, bool recover, bool lost) {
        if (request_.sessionId == sid)
            stopCall(true, lost);
        if (!recover)
            return;
        // 只允许从已建立的直连恢复一次。用户取消或其他会话接管后，旧回调失效。
        QTimer::singleShot(500, this, [this, sid] {
            if (desktop_.state() == DesktopSession::Interrupted && desktop_.route().sessionId == sid &&
                desktop_.recoveryPending() && !dial(desktop_.peerKey(), desktop_.interactive(), true))
                desktop_.pauseInternetRecovery();
        });
    });
    connect(&store_, &DeviceStore::openFinished, this, [this](const QString &err) {
        if (err.isEmpty())
            startIfEnabled();
    });
    QTimer::singleShot(0, this, &InternetAccess::startIfEnabled);
}
InternetAccess::~InternetAccess()
{
    for (auto *p : findChildren<QProcess *>(QString(), Qt::FindDirectChildrenOnly)) {
        p->disconnect(this);
        if (p->state() != QProcess::NotRunning) {
            p->kill();
            p->waitForFinished(1000);
        }
    }
}
bool InternetAccess::enabled() const { return store_.internetProfile()["enabled"].toBool(); }
bool InternetAccess::receiving() const { return enabled() && store_.internetProfile()["receive"].toBool(); }
bool InternetAccess::relayOnly() const { return store_.internetProfile()["relay"].toBool(); }
QString InternetAccess::id() const { return store_.internetProfile()["id"].toString(); }
QString InternetAccess::server() const { return store_.internetProfile()["url"].toString(); }
QString InternetAccess::peerId(const QByteArray &key) const
{
    return store_.internetProfile()["peers"].toObject().value(hex(key)).toString();
}
bool InternetAccess::available(const QByteArray &key) const
{
    return online_ && store_.peers().contains(key) && reachable_.contains(peerId(key));
}
void InternetAccess::startIfEnabled()
{
    if (process_ || !enabled() || store_.publicKey().size() != 32 || !validId(id()) ||
        origin(server()).isEmpty() || store_.internetProfile()["hub"].toString().size() != 32)
        return;
    launch(server());
}
bool InternetAccess::save(const QJsonObject &profile)
{
    QString error;
    if (store_.saveInternetProfile(profile, error))
        return true;
    emit notice(error);
    return false;
}
void InternetAccess::enroll(QString address, QString code)
{
    const auto url = origin(address);
    if (url.isEmpty() || store_.publicKey().size() != 32 || !kind_.isEmpty() || starting_)
        return emit notice(tr("请检查服务器地址和设备状态。"));
    if (code.isEmpty() && server() == url && validId(id())) {
        auto profile = store_.internetProfile();
        profile["enabled"] = true;
        if (save(profile))
            startIfEnabled();
        return;
    }
    static const QRegularExpression token(QStringLiteral("^[0-9a-f]{32}\\z"));
    code = code.trimmed();
    if (!token.match(code).hasMatch())
        return emit notice(tr("请输入管理员签发的一次性接入码。"));
    shutdown();
    launch(url, code);
}
void InternetAccess::launch(const QString &url, const QString &code)
{
    url_ = url;
    auto *p = process_ = new QProcess(this);
    p->setProgram(helper_);
    p->setStandardErrorFile(QProcess::nullDevice());
    starting_ = true;
    online_ = false;
    buffer_.clear();
    connect(p, &QProcess::readyReadStandardOutput, this, &InternetAccess::receive);
    const auto failed = [this, p] {
        if (p != process_)
            return;
        shutdown();
        emit notice(tr("公网连接组件无法运行，请检查安装文件。"));
    };
    connect(p, &QProcess::errorOccurred, this, [failed](QProcess::ProcessError) { failed(); });
    connect(p, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this, [failed] { failed(); });
    p->start();
    QJsonObject cmd{{"Op", "start"}, {"URL", url}, {"Platform", int(localOS())},
                    {"Key", encoded(store_.publicKey())}, {"Relay", relayOnly()}};
    if (code.isEmpty()) {
        cmd["ID"] = id();
        cmd["Hub"] = store_.internetProfile()["hub"];
        cmd["Receive"] = receiving();
    } else {
        cmd["Code"] = code;
    }
    if (!send(cmd)) {
        failed();
        return;
    }
    emit changed();
}
void InternetAccess::setPolicy(bool receive, bool relay)
{
    if (!enabled())
        return;
    auto profile = store_.internetProfile();
    profile["receive"] = receive;
    profile["relay"] = relay;
    if (!save(profile))
        return;
    if (!receive) {
        clearOffer();
        if (request_.host)
            stopCall(true);
    }
    emit changed();
}
void InternetAccess::disable()
{
    auto profile = store_.internetProfile();
    profile["enabled"] = false;
    profile["receive"] = false;
    shutdown();
    if (!id().isEmpty())
        save(profile);
    emit changed();
}
void InternetAccess::shutdown()
{
    online_ = starting_ = false;
    reachable_.clear();
    clearOffer();
    stopCall(false);
    if (desktop_.internet() && desktop_.state() != DesktopSession::Idle)
        desktop_.stop();
    if (auto *p = std::exchange(process_, nullptr)) {
        p->disconnect(this);
        if (p->state() == QProcess::NotRunning) {
            p->deleteLater();
        } else {
            connect(p, &QProcess::finished, p, &QObject::deleteLater);
            p->kill();
        }
    }
    buffer_.clear();
    emit changed();
}
void InternetAccess::settings()
{
    QJsonObject peers;
    for (auto i = store_.peers().cbegin(); i != store_.peers().cend(); ++i) {
        const auto value = peerId(i.key());
        if (validId(value))
            peers[value] = encoded(i.key());
    }
    send({{"Op","settings"}, {"Peers", peers}, {"Receive", receiving()}, {"Relay", relayOnly()}});
}
bool InternetAccess::send(const QJsonObject &cmd)
{
    return write(0, QJsonDocument(cmd).toJson(QJsonDocument::Compact));
}
bool InternetAccess::write(quint8 type, const QByteArray &body)
{
    if (!process_ || process_->state() == QProcess::NotRunning || body.size() > 65536 ||
        process_->bytesToWrite() > (type == 3 ? 256 * 1024 : 512 * 1024))
        return false;
    QByteArray packet(5, char(type));
    qToBigEndian(quint32(1 + body.size()), packet.data());
    packet += body;
    return process_->write(packet) == packet.size();
}
void InternetAccess::receive()
{
    auto *p = process_;
    if (!p)
        return;
    buffer_ += p->readAllStandardOutput();
    while (p == process_ && buffer_.size() >= 4) {
        const auto len = qFromBigEndian<quint32>(buffer_.constData());
        if (len < 2 || len > 65536)
            return shutdown();
        if (buffer_.size() < len + 4)
            break;
        const quint8 type = quint8(buffer_[4]);
        const auto payload = buffer_.mid(5, len - 1);
        buffer_.remove(0, 4 + len);
        if (type == 0)
            eventMessage(QJsonDocument::fromJson(payload).object());
        else if (transport_ && payload.size() > 16 && payload.startsWith(transport_->info().sessionId))
            transport_->deliver(type, payload.sliced(16));
    }
}
void InternetAccess::eventMessage(const QJsonObject &m)
{
    const auto op = m["Op"].toString(), remote = m["ID"].toString(), reason = m["Message"].toString();
    const auto sid = QByteArray::fromHex(m["SID"].toString().toLatin1());
    if (op == "sign") {
        const auto digest = decoded(m["Digest"]);
        if (digest.size() == 32)
            send({{"Op", "signed"}, {"Digest", encoded(digest)},
                  {"Signature", encoded(store_.sign("WWMM/wan/1/" + digest))}});
        return;
    }
    if (op == "registered") {
        if (!validId(remote) || m["Hub"].toString().size() != 32 ||
            !save({{"id", remote}, {"hub", m["Hub"]}, {"url", url_}, {"receive", false},
                   {"relay", relayOnly()}, {"enabled", true}}))
            return shutdown();
    } else if (op == "online") {
        if (id() != remote || !enabled() || store_.internetProfile()["hub"] != m["Hub"])
            return shutdown();
        online_ = true;
        starting_ = false;
        settings();
    } else if (op == "offline" || op == "error") {
        starting_ = online_ = false;
        reachable_.clear();
        clearOffer();
        if (op == "error" || !enabled() || pairing())
            shutdown();
        emit notice(reason == "certificate" ? tr("无法验证服务器证书。请检查地址或联系管理员更新证书。")
                    : reason == "enroll" ? tr("无法接入服务器，请检查一次性接入码。")
                    : reason == "revoked" ? tr("服务器已撤销本机的接入权限。")
                                          : tr("公网服务连接失败，请检查服务器地址和网络。"));
    } else if (op == "presence" && validId(remote)) {
        if (m["Online"].toBool())
            reachable_.insert(remote);
        else
            reachable_.remove(remote);
    } else if (op == "invite" && sid.size() == 16) {
        return invite(m, sid);
    } else if (!kind_.isEmpty() && sid == request_.sessionId) {
        if (op == "connected")
            connected(m);
        else if (op == "dataLost" && transport_)
            transport_->disableData();
        else if (op == "ended") {
            if (pairing())
                completePair(false, tr("配对未通过，请核对设备 ID 和临时配对码。"));
            else
                stopCall(false, reason == "transport" || reason == "timeout" || reason == "offline" ||
                                reason == "unavailable");
        }
    }
    emit changed();
}
void InternetAccess::invite(const QJsonObject &m, const QByteArray &sid)
{
    const auto remote = m["ID"].toString(), kind = m["Kind"].toString();
    const auto key = decoded(m["Key"]);
    auto deny = [this, sid] { send({{"Op", "stop"}, {"SID", hex(sid)}}); };
    if (!receiving() || !online_ || !kind_.isEmpty() || !validId(remote) || remote == id() ||
        key.size() != 32 || desktop_.state() != DesktopSession::Idle)
        return deny();
    ConnectionInfo info{ConnectionRoute::Negotiating, server(), remote, key, sid, {}, true, kind == "control"};
    if (kind == "pair") {
        if (secondsLeft() <= 0 || attempts_ < 1 || (!peerId(key).isEmpty() && peerId(key) != remote))
            return deny();
        --attempts_;
    } else if ((kind != "control" && kind != "view") || peerId(key) != remote || !desktop_.beginInternet(info)) {
        return deny();
    }
    request_ = info;
    kind_ = kind;
    if (!send({{"Op", "allow"}, {"SID", hex(sid)}}))
        stopCall(true);
    emit changed();
}
void InternetAccess::connected(const QJsonObject &m)
{
    const auto key = decoded(m["Key"]), binding = decoded(m["Digest"]);
    const auto path = m["Route"].toString();
    if (transport_ || binding.size() != 32 || key.size() != 32 || m["ID"] != request_.peerId ||
        m["Host"].toBool() != request_.host || m["Kind"] != kind_ ||
        (!request_.peerKey.isEmpty() && key != request_.peerKey) ||
        (path != "relay" && (path != "direct" || pairing())) ||
        (request_.host && !receiving()))
        return stopCall(true);
    request_.route = path == "direct" ? ConnectionRoute::Direct : ConnectionRoute::Relay;
    request_.peerKey = key;
    request_.binding = binding;
    request_.platform = m["Platform"].toInt();
    auto *t = new SessionTransport(request_, [this, sid = request_.sessionId](quint8 type, const QByteArray &wire) {
        return request_.sessionId == sid && write(type, sid + wire);
    }, this);
    transport_ = t;
    if (pairing())
        startPair(t);
    else if (peerId(key) != request_.peerId || !desktop_.attachInternet(t))
        stopCall(true);
}
bool InternetAccess::dial(const QByteArray &key, bool control, bool relay)
{
    const auto remote = peerId(key);
    if (!online_ || !kind_.isEmpty() || !validId(remote) || !store_.peers().contains(key))
        return false;
    ConnectionInfo info{ConnectionRoute::Negotiating, server(), remote, key, QUuid::createUuid().toRfc4122(),
                        {}, false, control};
    if (!desktop_.beginInternet(info))
        return false;
    request_ = info;
    kind_ = control ? "control" : "view";
    if (!send({{"Op","dial"}, {"Kind",kind_}, {"ID",remote}, {"Relay",relay}, {"SID",hex(info.sessionId)}})) {
        stopCall(true);
        return false;
    }
    return true;
}
void InternetAccess::stopCall(bool notify, bool lost)
{
    if (kind_.isEmpty())
        return;
    const auto sid = request_.sessionId;
    kind_.clear();
    request_ = {};
    dialCode_.clear();
    if (notify)
        send({{"Op","stop"}, {"SID",hex(sid)}, {"TransportLost",lost}});
    if (auto *t = transport_.data()) {
        transport_.clear();
        t->finish(lost);
        t->deleteLater();
    }
    if (desktop_.route().sessionId == sid && desktop_.state() == DesktopSession::Connecting) {
        if (lost)
            desktop_.interrupt(tr("两条公网路径均不可用。"));
        else
            desktop_.stop(tr("公网连接已取消。"));
    }
    emit changed();
}
int InternetAccess::secondsLeft() const
{
    return code_.isEmpty() ? 0 : int((expiry_.remainingTime() + 999) / 1000);
}
void InternetAccess::clearOffer()
{
    expireTimer_.stop();
    if (online_ && !code_.isEmpty())
        send({{"Op","window"}, {"Open",false}});
    code_.clear();
    attempts_ = 0;
}
void InternetAccess::cancelPair()
{
    clearOffer();
    if (pairing())
        stopCall(true);
    emit changed();
}
void InternetAccess::offer()
{
    if (!receiving() || !online_ || desktop_.state() != DesktopSession::Idle)
        return emit notice(tr("请先打开公网接收并结束当前桌面会话。"));
    cancelPair();
    code_ = QStringLiteral("%1").arg(QRandomGenerator::system()->bounded(100000000u), 8, 10, QChar('0'));
    expiry_ = QDeadlineTimer(120000, Qt::PreciseTimer);
    expireTimer_.start(120000);
    attempts_ = 5;
    if (!send({{"Op","window"}, {"Open",true}}))
        clearOffer();
    emit changed();
}
void InternetAccess::pair(const QString &peer, const QString &code)
{
    const auto target = digits(peer), pass = digits(code);
    if (!online_ || !kind_.isEmpty() || !validId(target) || target == id() || !validPairCode(pass) ||
        desktop_.state() != DesktopSession::Idle)
        return emit pairFinished(false, tr("请核对对方设备 ID 和 8 位配对码。"));
    clearOffer();
    dialCode_ = pass;
    kind_ = "pair";
    request_ = {ConnectionRoute::Negotiating, server(), target, {}, QUuid::createUuid().toRfc4122()};
    if (!send({{"Op","dial"}, {"Kind",kind_}, {"ID",target}, {"SID",hex(request_.sessionId)}}))
        completePair(false, tr("公网连接失败。"));
    emit changed();
}
void InternetAccess::startPair(SessionTransport *t)
{
    const auto info = t->info();
    auto *stream = t->openControl();
    if (!stream || (info.host && !secondsLeft()))
        return completePair(false, tr("配对码已过期。"));
    const auto pass = info.host ? code_ : dialCode_;
    const auto serverKey = info.host ? store_.publicKey() : info.peerKey;
    auto *job = new QFutureWatcher<PairContext>(t);
    connect(job, &QFutureWatcherBase::finished, t, [this, t, job, stream, info] {
        const auto ctx = job->result();
        job->deleteLater();
        if (transport_ != t || !pairing())
            return;
        if (!ctx || (info.host && !secondsLeft()))
            return completePair(false, tr("无法验证配对码。"));
        auto save = [this, info](bool pending) {
            return [this, info, pending](const QByteArray &key, const QString &name, QString &error) {
                return request_.sessionId == info.sessionId && (!info.host || secondsLeft() > 0) &&
                       store_.rememberInternet(key, name, info.peerId, pending, error);
            };
        };
        auto *pair = new PairSession(stream, ctx, store_, localDeviceName(), info.peerKey, save(true), t);
        pair->setConfirmation(save(false));
        connect(pair, &PairSession::finished, t, [this, t](bool ok, const QString &text) {
            if (transport_ == t)
                completePair(ok, text);
        });
        pair->start();
    });
    job->setFuture(QtConcurrent::run([pass, serverKey, info] {
        return pairingContext(pass, serverKey, info.host, info.binding);
    }));
}
void InternetAccess::completePair(bool ok, const QString &text)
{
    const auto sid = request_.sessionId;
    if (ok || !attempts_)
        clearOffer();
    // 服务端的最后一帧必须先到达主控，提前关掉中继会截断双向确认。
    if (ok && request_.host) {
        kind_ = "finishing";
        QTimer::singleShot(1500, this, [this, sid] {
            if (request_.sessionId == sid)
                stopCall(true);
        });
    } else {
        stopCall(true);
    }
    emit pairFinished(ok, text);
    emit changed();
}
} // namespace wwmm
