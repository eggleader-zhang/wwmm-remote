#include "internet_access.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPointer>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QUdpSocket>
#include <QUrl>
#include <QUuid>
#include <QtConcurrentRun>
#include <QtEndian>
#include <algorithm>
#include <iterator>

namespace wwmm {
QString accessModeToString(AccessMode mode)
{
    switch (mode) {
    case AccessMode::FixedPassword:
        return QStringLiteral("fixed_password");
    case AccessMode::OneTimePassword:
        return QStringLiteral("one_time_password");
    case AccessMode::Direct:
    default:
        return QStringLiteral("direct");
    }
}

AccessMode accessModeFromString(const QString &value)
{
    if (value == QStringLiteral("fixed_password"))
        return AccessMode::FixedPassword;
    if (value == QStringLiteral("one_time_password"))
        return AccessMode::OneTimePassword;
    return AccessMode::Direct;
}

namespace {
QString encoded(const QByteArray &key) { return QString::fromLatin1(key.toBase64()); }
QByteArray decoded(const QJsonValue &v) { return QByteArray::fromBase64(v.toString().toLatin1(), QByteArray::AbortOnBase64DecodingErrors); }
QString hex(const QByteArray &sid) { return QString::fromLatin1(sid.toHex()); }
bool validId(const QString &s)
{
    static const QRegularExpression re(QStringLiteral("^[0-9]{12}\\z"));
    return re.match(s).hasMatch();
}
QString sixDigitCode()
{
    return QStringLiteral("%1").arg(QRandomGenerator::system()->bounded(1000000u), 6, 10, QChar('0'));
}
DesktopOS deviceOs(int os)
{
    if (os == int(DesktopOS::windows))
        return DesktopOS::windows;
    if (os == int(DesktopOS::android))
        return DesktopOS::android;
    if (os == int(DesktopOS::ios))
        return DesktopOS::ios;
    return DesktopOS::macOS;
}
QJsonArray deviceArray(const QJsonValue &value)
{
    if (value.isArray())
        return value.toArray();
    if (value.isString()) {
        const auto parsed = QJsonDocument::fromJson(value.toString().toUtf8());
        if (parsed.isArray())
            return parsed.array();
        if (parsed.isObject())
            return parsed.object().value("devices").toArray();
    }
    if (value.isObject()) {
        const auto object = value.toObject();
        if (object.value("devices").isArray())
            return object.value("devices").toArray();
        if (object.value("data").isArray())
            return object.value("data").toArray();
    }
    return {};
}
qint64 jsonInt64(const QJsonValue &value)
{
    return value.toVariant().toLongLong();
}

// 从 profile 的 directPort 对象解析固定端口配置；缺失字段按未配置处理。
DirectPortConfig directPortFromProfile(const QJsonObject &profile)
{
    DirectPortConfig config;
    const auto object = profile.value("directPort").toObject();
    config.enabled = object.value("enabled").toBool();
    const int publicPort = object.value("publicPort").toInt();
    const int localPort = object.value("localPort").toInt();
    config.publicPort = (publicPort >= 0 && publicPort <= 65535) ? quint16(publicPort) : 0;
    config.localPort = (localPort >= 0 && localPort <= 65535) ? quint16(localPort) : 0;
    config.publicHost = object.value("publicHost").toString().trimmed();
    return config;
}

// 将固定端口配置写入管道命令；未启用或仅用中继时显式清零，确保 Go 侧 settings 可清除旧值。
void applyDirectPortFields(QJsonObject &command, const DirectPortConfig &config, bool relay)
{
    if (!relay && config.enabled && config.publicPort >= 1024) {
        command["PublicPort"] = int(config.publicPort);
        if (config.localPort != 0)
            command["LocalPort"] = int(config.localPort);
        if (!config.publicHost.isEmpty())
            command["PublicHost"] = config.publicHost;
        return;
    }
    command["PublicPort"] = 0;
    command["LocalPort"] = 0;
    command["PublicHost"] = QString();
}
} // namespace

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
    : QObject(parent), store_(store), desktop_(desktop), desktopGuard_(&desktop)
{
    const QDir bin(QCoreApplication::applicationDirPath());
#ifdef Q_OS_MACOS
    helper_ = bin.filePath(bin.dirName() == "MacOS" ? "../Helpers/wwmm-network" : "wwmm-network");
#else
    helper_ = bin.filePath("wwmm-network.exe");
#endif
    // 定期按系统时间核对有效期，避免长会话或休眠后仍使用过期令牌。
    accountRefreshTimer_.setInterval(30000);
    connect(&accountRefreshTimer_, &QTimer::timeout, this, &InternetAccess::checkAccountRefresh);
    oneTimeTimer_.setInterval(1000);
    connect(&oneTimeTimer_, &QTimer::timeout, this, [this] {
        if (accessMode() != AccessMode::OneTimePassword) {
            syncOneTimePasswordMode();
            return;
        }
        if (oneTimeDeadline_.remainingTime() <= 0) {
            refreshOneTimePassword();
            return;
        }
        emit changed();
    });
    expireTimer_.setSingleShot(true);
    expireTimer_.setTimerType(Qt::PreciseTimer);
    connect(&expireTimer_, &QTimer::timeout, this, &InternetAccess::cancelPair);
    connect(&store_, &DeviceStore::changed, this, [this] {
        absorbPrimaryCall();
        const auto sids = calls_.keys();
        for (const auto &sid : sids) {
            const auto it = calls_.constFind(sid);
            if (it == calls_.cend())
                continue;
            const auto &req = it->request;
            if (!req.peerKey.isEmpty() && it->kind != "pair" && it->kind != "finishing" &&
                !store_.peers().contains(req.peerKey) && !(req.account && isAccountPeer(req.peerKey)))
                stopCall(sid, true);
        }
        if (online_ || (accountOnline_ && !syncingProfile_ && !updatingDevices_))
            settings();
        syncOneTimePasswordMode();
        emit changed();
    });
    watchSession(desktop_);
    QPointer<InternetAccess> self(this);
    desktop_.setAccountAccessPolicy(
        [self]() -> QString {
            if (!self)
                return QStringLiteral("direct");
            return accessModeToString(self->accessMode());
        },
        [self](const QString &mode, const QString &secret) -> bool {
            return self && self->verifyAccountSecret(mode, secret);
        });
    connect(&store_, &DeviceStore::openFinished, this, [this](const QString &err) {
        if (err.isEmpty())
            startIfEnabled();
    });
    QTimer::singleShot(0, this, &InternetAccess::startIfEnabled);
}
InternetAccess::~InternetAccess()
{
    for (const auto &guard : watchedSessions_) {
        if (guard)
            guard->setAccountPeerResolver({});
    }
    if (desktopGuard_) {
        desktopGuard_->setAccountPeerResolver({});
        desktopGuard_->setAccountAccessPolicy({}, {});
    }
    oneTimeTimer_.stop();
    for (auto *p : findChildren<QProcess *>(QString(), Qt::FindDirectChildrenOnly)) {
        p->disconnect(this);
        if (p->state() != QProcess::NotRunning) {
            p->kill();
            p->waitForFinished(1000);
        }
    }
}
void InternetAccess::watchSession(DesktopSession &session)
{
    QPointer<DesktopSession> guard(&session);
    if (!watchedSessions_.contains(guard))
        watchedSessions_.append(guard);
    connect(&session, &QObject::destroyed, this, [this, guard] {
        watchedSessions_.removeAll(guard);
    });
    QPointer<InternetAccess> self(this);
    session.setAccountPeerResolver([self](const QByteArray &key) -> std::optional<QString> {
        if (!self || !self->loggedIn())
            return std::nullopt;
        if (const auto device = self->accountDevice(key))
            return device->name;
        return std::nullopt;
    });
    connect(&session, &DesktopSession::retryInternet, this, [this, guard] {
        if (guard && guard->state() == DesktopSession::Interrupted && guard->internet() &&
            !dial(*guard, guard->peerKey(), guard->interactive()))
            emit notice(tr("尚未连接公网服务，请先检查网络或服务器设置。"));
    });
    connect(&session, &DesktopSession::internetEnded, this,
            [this, guard](const QByteArray &sid, bool recover, bool lost, bool takeover) {
                absorbPrimaryCall();
                if (calls_.contains(sid))
                    stopCall(sid, true, lost, takeover);
                if (recover && guard)
                    waitForRelayRecovery(guard.data(), sid);
            });
}
bool InternetAccess::pairing() const
{
    if (kind_ == "pair")
        return true;
    for (const auto &call : calls_)
        if (call.kind == "pair")
            return true;
    return false;
}
bool InternetAccess::negotiating() const
{
    for (const auto &call : calls_)
        if (!call.transport && call.kind != "finishing")
            return true;
    return false;
}
void InternetAccess::syncPrimaryCall()
{
    const Call *picked = nullptr;
    for (auto it = calls_.cbegin(); it != calls_.cend(); ++it) {
        if (it->request.host || it->kind == "pair" || it->kind == "finishing" || it->session == &desktop_) {
            picked = &it.value();
            break;
        }
        if (!picked)
            picked = &it.value();
    }
    if (picked) {
        request_ = picked->request;
        kind_ = picked->kind;
        transport_ = picked->transport;
    } else {
        request_ = {};
        kind_.clear();
        transport_.clear();
    }
}
void InternetAccess::absorbPrimaryCall()
{
    // 兼容单元测试直接写入 request_/kind_ 注入模拟呼叫的场景。
    if (!kind_.isEmpty() && !request_.sessionId.isEmpty() && !calls_.contains(request_.sessionId))
        calls_.insert(request_.sessionId, Call{request_, kind_, transport_, desktopGuard_});
}
QByteArray InternetAccess::hostOrPairCallSid() const
{
    for (auto it = calls_.cbegin(); it != calls_.cend(); ++it)
        if (it->request.host || it->kind == "pair" || it->kind == "finishing")
            return it.key();
    return {};
}
QByteArray InternetAccess::pairCallSid() const
{
    for (auto it = calls_.cbegin(); it != calls_.cend(); ++it)
        if (it->kind == "pair" || it->kind == "finishing")
            return it.key();
    return {};
}
bool InternetAccess::hasOutboundCallToPeer(const QByteArray &key) const
{
    if (key.isEmpty())
        return false;
    for (const auto &call : calls_)
        if (!call.request.host && call.kind != "pair" && call.kind != "finishing" && call.request.peerKey == key)
            return true;
    return false;
}
bool InternetAccess::enabled() const { return store_.internetProfile()["enabled"].toBool(); }
bool InternetAccess::receiving() const
{
    if (enabled())
        return store_.internetProfile()["receive"].toBool();
    if (loggedIn())
        return accountReceiving();
    return false;
}
bool InternetAccess::relayOnly() const
{
    if (enabled() || !loggedIn())
        return store_.internetProfile()["relay"].toBool();
    return accountRelay();
}
QString InternetAccess::id() const
{
    const auto legacy = store_.internetProfile()["id"].toString();
    if (!legacy.isEmpty())
        return legacy;
    return loggedIn() ? accountDeviceId() : QString{};
}
QString InternetAccess::server() const { return store_.internetProfile()["url"].toString(); }
QString InternetAccess::peerId(const QByteArray &key) const
{
    const auto legacy = store_.internetProfile()["peers"].toObject().value(hex(key)).toString();
    if (!legacy.isEmpty())
        return legacy;
    if (const auto device = accountDevice(key))
        return device->id;
    return {};
}
bool InternetAccess::available(const QByteArray &key) const
{
    const auto legacy = store_.internetProfile()["peers"].toObject().value(hex(key)).toString();
    return online_ && store_.peers().contains(key) && !legacy.isEmpty() && reachable_.contains(legacy);
}

// ---- 账号状态与策略 ----
bool InternetAccess::loggedIn() const
{
    const auto profile = store_.accountProfile();
    return profile["loggedIn"].toBool() && !profile["accessToken"].toString().isEmpty() &&
           validId(profile["deviceId"].toString());
}
QString InternetAccess::accountEmail() const { return store_.accountProfile()["email"].toString(); }
QString InternetAccess::accountNickname() const { return store_.accountProfile()["nickname"].toString(); }
QString InternetAccess::accountDeviceId() const { return store_.accountProfile()["deviceId"].toString(); }
AccessMode InternetAccess::accessMode() const
{
    return accessModeFromString(store_.accountProfile()["accessMode"].toString());
}
bool InternetAccess::hasFixedPassword() const
{
    const auto stored = store_.accountProfile()["fixedPassword"].toObject();
    return !stored["salt"].toString().isEmpty() && !stored["hash"].toString().isEmpty();
}
bool InternetAccess::accountReceiving() const
{
    const auto profile = store_.accountProfile();
    return profile.contains("receiving") ? profile["receiving"].toBool() : false;
}
bool InternetAccess::accountRelay() const { return store_.accountProfile()["relay"].toBool(); }
QString InternetAccess::accountAccessToken() const { return store_.accountProfile()["accessToken"].toString(); }
QString InternetAccess::accountRefreshToken() const { return store_.accountProfile()["refreshToken"].toString(); }
qint64 InternetAccess::accountAccessExpires() const
{
    return jsonInt64(store_.accountProfile()["accessExpires"]);
}
QList<AccountDevice> InternetAccess::accountDevices() const
{
    QList<AccountDevice> result;
    const auto local = store_.publicKey();
    for (const auto &device : accountDevices_) {
        if (!local.isEmpty() && device.key == local)
            continue;
        result.append(device);
    }
    return result;
}
std::optional<AccountDevice> InternetAccess::accountDevice(const QByteArray &key) const
{
    if (key.size() != 32)
        return std::nullopt;
    for (const auto &device : accountDevices_)
        if (device.key == key)
            return device;
    return std::nullopt;
}
bool InternetAccess::isAccountPeer(const QByteArray &key) const
{
    return loggedIn() && accountDevice(key).has_value();
}
bool InternetAccess::canDialInternet(const QByteArray &key) const
{
    if (available(key))
        return true;
    if (!loggedIn() || !accountOnline_)
        return false;
    const auto device = accountDevice(key);
    return device && device->online && device->receiving && !device->self;
}
int InternetAccess::oneTimePasswordSecondsLeft() const
{
    if (oneTimePassword_.isEmpty())
        return 0;
    const auto remaining = oneTimeDeadline_.remainingTime();
    if (remaining <= 0)
        return 0;
    return qBound(0, int((remaining + 999) / 1000), 300);
}
void InternetAccess::refreshOneTimePassword()
{
    // 立即换码必须保证新旧动态码不同，避免极小概率生成相同 6 位数字导致旧码仍可用。
    const auto previous = oneTimePassword_;
    QString next;
    do {
        next = sixDigitCode();
    } while (next == previous);
    oneTimePassword_ = next;
    oneTimeDeadline_ = QDeadlineTimer(300000, Qt::PreciseTimer);
    if (accessMode() == AccessMode::OneTimePassword) {
        if (!oneTimeTimer_.isActive())
            oneTimeTimer_.start();
    } else {
        oneTimeTimer_.stop();
    }
    emit changed();
}
void InternetAccess::syncOneTimePasswordMode()
{
    if (accessMode() == AccessMode::OneTimePassword) {
        if (oneTimePassword_.isEmpty() || oneTimeDeadline_.remainingTime() <= 0) {
            oneTimePassword_ = sixDigitCode();
            oneTimeDeadline_ = QDeadlineTimer(300000, Qt::PreciseTimer);
        }
        if (!oneTimeTimer_.isActive())
            oneTimeTimer_.start();
    } else {
        oneTimeTimer_.stop();
        oneTimePassword_.clear();
        oneTimeDeadline_ = QDeadlineTimer();
    }
}
bool InternetAccess::verifyAccountSecret(const QString &mode, const QString &secret)
{
    if (mode == QStringLiteral("fixed_password")) {
        const auto stored = store_.accountProfile()["fixedPassword"].toObject();
        return DeviceStore::verifyLocalSecret(stored, secret);
    }
    if (mode == QStringLiteral("one_time_password")) {
        if (oneTimePassword_.isEmpty() || oneTimePasswordSecondsLeft() <= 0)
            return false;
        const auto supplied = secret.toUtf8();
        const auto expected = oneTimePassword_.toUtf8();
        bool matched = supplied.size() == expected.size();
        quint8 diff = 0;
        const auto n = qMin(supplied.size(), expected.size());
        for (qsizetype i = 0; i < n; ++i)
            diff |= quint8(supplied[i] ^ expected[i]);
        matched = matched && diff == 0;
        if (matched)
            refreshOneTimePassword();
        return matched;
    }
    return false;
}

// ---- 账号异步操作 ----
QString InternetAccess::requestId()
{
    return QStringLiteral("req-%1-%2")
        .arg(++requestCounter_)
        .arg(QUuid::createUuid().toString(QUuid::WithoutBraces));
}
void InternetAccess::sendEmailCode(const QString &email, const QString &purpose)
{
    loggingOut_ = false;
    if (!ensureProcess()) {
        emit accountActionFinished(QStringLiteral("account.sendCode"), false, QStringLiteral("not_configured"),
                                   tr("未配置账号服务"));
        return;
    }
    const auto id = requestId();
    pending_.insert(id, {QStringLiteral("account.sendCode"), QStringLiteral("sendCode"), {}});
    if (!send({{"Op", "account.sendCode"}, {"Email", email}, {"Purpose", purpose}, {"ReqID", id}})) {
        pending_.remove(id);
        emit accountActionFinished(QStringLiteral("account.sendCode"), false, QStringLiteral("network_error"),
                                   tr("无法连接账号服务，请检查网络"));
    }
}
void InternetAccess::registerAccount(const QString &email, const QString &password, const QString &code,
                                     const QString &nickname)
{
    loggingOut_ = false;
    if (!ensureProcess()) {
        emit accountActionFinished(QStringLiteral("account.register"), false, QStringLiteral("not_configured"),
                                   tr("未配置账号服务"));
        return;
    }
    const auto id = requestId();
    pending_.insert(id, {QStringLiteral("account.register"), QStringLiteral("register"), {}});
    const QJsonObject cmd{{"Op", "account.register"}, {"Email", email}, {"Password", password}, {"Code", code},
                          {"Nickname", nickname}, {"Name", localDeviceName()},
                          {"Platform", int(localOS())}, {"Key", encoded(store_.publicKey())}, {"ReqID", id}};
    if (!send(cmd)) {
        pending_.remove(id);
        emit accountActionFinished(QStringLiteral("account.register"), false, QStringLiteral("network_error"),
                                   tr("无法连接账号服务，请检查网络"));
    }
}
void InternetAccess::loginAccount(const QString &email, const QString &password)
{
    loggingOut_ = false;
    if (!ensureProcess()) {
        emit accountActionFinished(QStringLiteral("account.login"), false, QStringLiteral("not_configured"),
                                   tr("未配置账号服务"));
        return;
    }
    const auto id = requestId();
    pending_.insert(id, {QStringLiteral("account.login"), QStringLiteral("login"), {}});
    const QJsonObject cmd{{"Op", "account.login"}, {"Email", email}, {"Password", password},
                          {"Name", localDeviceName()}, {"Platform", int(localOS())},
                          {"Key", encoded(store_.publicKey())}, {"ReqID", id}};
    if (!send(cmd)) {
        pending_.remove(id);
        emit accountActionFinished(QStringLiteral("account.login"), false, QStringLiteral("network_error"),
                                   tr("无法连接账号服务，请检查网络"));
    }
}
void InternetAccess::resetPassword(const QString &email, const QString &code, const QString &newPassword)
{
    loggingOut_ = false;
    if (!ensureProcess()) {
        emit accountActionFinished(QStringLiteral("account.resetPassword"), false, QStringLiteral("not_configured"),
                                   tr("未配置账号服务"));
        return;
    }
    const auto id = requestId();
    pending_.insert(id, {QStringLiteral("account.resetPassword"), QStringLiteral("reset"), {}});
    const QJsonObject cmd{{"Op", "account.resetPassword"}, {"Email", email}, {"Code", code},
                          {"NewPassword", newPassword}, {"ReqID", id}};
    if (!send(cmd)) {
        pending_.remove(id);
        emit accountActionFinished(QStringLiteral("account.resetPassword"), false, QStringLiteral("network_error"),
                                   tr("无法连接账号服务，请检查网络"));
    }
}
void InternetAccess::logoutAccount()
{
    const auto token = accountAccessToken();
    const bool canRequest = process_ && process_->state() != QProcess::NotRunning && !token.isEmpty();
    loggingOut_ = canRequest;
    clearAccountSession(false, tr("账号已退出登录。"));
    if (!canRequest) {
        loggingOut_ = false;
        if (process_ && process_->state() != QProcess::NotRunning)
            send({{"Op", "disconnect"}});
        emit accountActionFinished(QStringLiteral("account.logout"), true, {}, {});
        return;
    }
    const auto id = requestId();
    pending_.insert(id, {QStringLiteral("account.logout"), QStringLiteral("logout"), {}});
    if (!send({{"Op", "account.logout"}, {"AccessToken", token}, {"ReqID", id}})) {
        pending_.remove(id);
        loggingOut_ = false;
        send({{"Op", "disconnect"}});
        emit accountActionFinished(QStringLiteral("account.logout"), false, QStringLiteral("network_error"),
                                   tr("无法连接账号服务，请检查网络"));
    }
}
void InternetAccess::deleteAccount(const QString &password)
{
    if (!loggedIn()) {
        emit accountActionFinished(QStringLiteral("account.deleteAccount"), false, QStringLiteral("invalid_token"),
                                   tr("请先登录账号"));
        return;
    }
    if (password.isEmpty()) {
        emit accountActionFinished(QStringLiteral("account.deleteAccount"), false, QStringLiteral("invalid_request"),
                                   tr("请输入当前账号密码"));
        return;
    }
    if (!ensureProcess()) {
        emit accountActionFinished(QStringLiteral("account.deleteAccount"), false, QStringLiteral("not_configured"),
                                   tr("未配置账号服务"));
        return;
    }
    // 永久注销必须等待服务端验证密码并完成删除后，才能清理本机账号凭据。
    const auto id = requestId();
    pending_.insert(id, {QStringLiteral("account.deleteAccount"), QStringLiteral("delete"), {}});
    if (!send({{"Op", "account.deleteAccount"}, {"Password", password},
               {"AccessToken", accountAccessToken()}, {"ReqID", id}})) {
        pending_.remove(id);
        emit accountActionFinished(QStringLiteral("account.deleteAccount"), false, QStringLiteral("network_error"),
                                   tr("无法连接账号服务，请检查网络"));
    }
}
void InternetAccess::refreshAccountDevices()
{
    if (!loggedIn()) {
        emit accountActionFinished(QStringLiteral("account.devices"), false, QStringLiteral("invalid_token"),
                                   tr("请先登录账号"));
        return;
    }
    if (!ensureProcess()) {
        emit accountActionFinished(QStringLiteral("account.devices"), false, QStringLiteral("not_configured"),
                                   tr("未配置账号服务"));
        return;
    }
    const auto id = requestId();
    pending_.insert(id, {QStringLiteral("account.devices"), QStringLiteral("devices"), {}});
    if (!send({{"Op", "account.devices"}, {"AccessToken", accountAccessToken()}, {"ReqID", id}})) {
        pending_.remove(id);
        emit accountActionFinished(QStringLiteral("account.devices"), false, QStringLiteral("network_error"),
                                   tr("无法连接账号服务，请检查网络"));
    }
}
void InternetAccess::renameAccountDevice(const QString &deviceId, const QString &newName)
{
    if (!loggedIn() || !validId(deviceId)) {
        emit accountActionFinished(QStringLiteral("account.patchDevice"), false, QStringLiteral("invalid_request"),
                                   tr("设备身份无效。"));
        return;
    }
    if (!ensureProcess()) {
        emit accountActionFinished(QStringLiteral("account.patchDevice"), false, QStringLiteral("not_configured"),
                                   tr("未配置账号服务"));
        return;
    }
    const auto id = requestId();
    pending_.insert(id, {QStringLiteral("account.patchDevice"), QStringLiteral("rename"), deviceId});
    if (!send({{"Op", "account.patchDevice"}, {"DeviceID", deviceId}, {"Name", newName},
               {"AccessToken", accountAccessToken()}, {"ReqID", id}})) {
        pending_.remove(id);
        emit accountActionFinished(QStringLiteral("account.patchDevice"), false, QStringLiteral("network_error"),
                                   tr("无法连接账号服务，请检查网络"));
    }
}
void InternetAccess::unbindAccountDevice(const QString &deviceId)
{
    if (!loggedIn() || !validId(deviceId)) {
        emit accountActionFinished(QStringLiteral("account.deleteDevice"), false, QStringLiteral("invalid_request"),
                                   tr("设备身份无效。"));
        return;
    }
    if (!ensureProcess()) {
        emit accountActionFinished(QStringLiteral("account.deleteDevice"), false, QStringLiteral("not_configured"),
                                   tr("未配置账号服务"));
        return;
    }
    const auto id = requestId();
    pending_.insert(id, {QStringLiteral("account.deleteDevice"), QStringLiteral("unbind"), deviceId});
    if (!send({{"Op", "account.deleteDevice"}, {"DeviceID", deviceId},
               {"AccessToken", accountAccessToken()}, {"ReqID", id}})) {
        pending_.remove(id);
        emit accountActionFinished(QStringLiteral("account.deleteDevice"), false, QStringLiteral("network_error"),
                                   tr("无法连接账号服务，请检查网络"));
    }
}
void InternetAccess::setAccountAccessPolicy(bool receive, AccessMode mode,
                                            const std::optional<QString> &newFixedPassword)
{
    auto profile = store_.accountProfile();
    profile["receiving"] = receive;
    profile["accessMode"] = accessModeToString(mode);
    if (mode == AccessMode::FixedPassword && newFixedPassword && !newFixedPassword->isEmpty()) {
        const auto hashed = DeviceStore::hashLocalSecret(*newFixedPassword);
        if (hashed.isEmpty()) {
            emit notice(tr("访问密码无效。"));
            return;
        }
        profile["fixedPassword"] = hashed;
    }
    if (!saveAccount(profile))
        return;
    syncOneTimePasswordMode();
    for (auto &device : accountDevices_) {
        if (device.key == store_.publicKey() || device.id == accountDeviceId()) {
            device.receiving = receive;
            device.accessMode = mode;
            device.self = true;
        }
    }
    const auto modeText = accessModeToString(mode);
    if (accountActive_ && process_ && process_->state() != QProcess::NotRunning)
        settings();
    if (loggedIn() && validId(accountDeviceId()) && ensureProcess()) {
        const auto id = requestId();
        pending_.insert(id, {QStringLiteral("account.patchDevice"), QStringLiteral("policy"), accountDeviceId()});
        if (!send({{"Op", "account.patchDevice"}, {"DeviceID", accountDeviceId()}, {"Receiving", receive},
                   {"AccessMode", modeText}, {"AccessToken", accountAccessToken()}, {"ReqID", id}})) {
            pending_.remove(id);
            emit notice(tr("无法同步访问策略。"));
        }
    }
    emit changed();
}
void InternetAccess::setAccountRelayOnly(bool relay)
{
    auto profile = store_.accountProfile();
    profile["relay"] = relay;
    if (!saveAccount(profile))
        return;
    if (accountActive_ && process_ && process_->state() != QProcess::NotRunning)
        settings();
    emit changed();
}

DirectPortConfig InternetAccess::directPortConfig() const
{
    const auto &account = store_.accountProfile();
    const auto &internet = store_.internetProfile();
    const auto hasConfig = [](const QJsonObject &profile) {
        const auto it = profile.constFind("directPort");
        return it != profile.constEnd() && it->isObject();
    };
    const bool accountHas = hasConfig(account);
    const bool internetHas = hasConfig(internet);
    // 旧版自建公网模式（internet 已启用）沿用 internet profile；
    // 若迁移过程中仅账号 profile 保存过配置，则仍可回退读取，避免配置丢失。
    const bool legacySelfHosted = internet.value("enabled").toBool();
    if (legacySelfHosted && internetHas)
        return directPortFromProfile(internet);
    if (accountHas)
        return directPortFromProfile(account);
    if (internetHas)
        return directPortFromProfile(internet);
    return {};
}

bool InternetAccess::setDirectPortConfig(const DirectPortConfig &config)
{
    DirectPortConfig cleaned = config;
    cleaned.publicHost = config.publicHost.trimmed();
    const auto reject = [this](const QString &message) {
        emit notice(message);
        return false;
    };
    if (cleaned.enabled && (cleaned.publicPort < 1024))
        return reject(tr("启用本机固定公网直连端口时，公网 UDP 端口需在 1024–65535 之间。"));
    if (cleaned.publicPort != 0 && cleaned.publicPort < 1024)
        return reject(tr("公网 UDP 端口需在 1024–65535 之间。"));
    if (cleaned.localPort != 0 && cleaned.localPort < 1024)
        return reject(tr("本地监听 UDP 端口需在 1024–65535 之间。"));
    if (!cleaned.publicHost.isEmpty()) {
        if (cleaned.publicHost.size() > 253 || cleaned.publicHost.toUtf8().size() > 253)
            return reject(tr("自定义公网地址过长（最多 253 个字符）。"));
        for (const QChar c : cleaned.publicHost) {
            if (c.isSpace() || c.unicode() < 0x20 || c.unicode() == 0x7f)
                return reject(tr("自定义公网地址不能包含空白或控制字符。"));
        }
    }
    const QJsonObject directPort{{"enabled", cleaned.enabled},
                                 {"publicPort", int(cleaned.publicPort)},
                                 {"localPort", int(cleaned.localPort)},
                                 {"publicHost", cleaned.publicHost}};
    const bool logged = loggedIn();
    const bool accountExists = !store_.accountProfile().isEmpty();
    const bool legacyEnabled = enabled();
    const bool internetExists = !store_.internetProfile().isEmpty();
    // 已登录或账号 profile 存在时写入账号 profile；自建公网启用或 internet profile 存在时同步写入。
    // 两者都为空（如未登录的单元测试）时写入 account profile，保证后续读取路径一致。
    if (logged || accountExists || (!legacyEnabled && !internetExists)) {
        auto profile = store_.accountProfile();
        profile["directPort"] = directPort;
        if (!saveAccount(profile))
            return false;
    }
    if (legacyEnabled || internetExists) {
        auto profile = store_.internetProfile();
        profile["directPort"] = directPort;
        if (!save(profile))
            return false;
    }
    if (process_ && process_->state() != QProcess::NotRunning)
        settings();
    emit changed();
    return true;
}

bool InternetAccess::testLocalUdpPort(quint16 port, QString *errorMessage)
{
    const auto fail = [errorMessage](const QString &message) {
        if (errorMessage)
            *errorMessage = message;
        return false;
    };
    if (port < 1024) {
        return fail(tr("端口需在 1024–65535 之间。"));
    }
    QUdpSocket socket;
    if (!socket.bind(QHostAddress::Any, port, QAbstractSocket::DontShareAddress)) {
        if (socket.error() == QAbstractSocket::AddressInUseError)
            return fail(tr("本地 UDP 端口 %1 已被占用。").arg(port));
        if (socket.error() == QAbstractSocket::SocketAccessError)
            return fail(tr("权限不足，无法监听本地 UDP 端口 %1。").arg(port));
        return fail(tr("无法监听本地 UDP 端口 %1：%2").arg(port).arg(socket.errorString()));
    }
    // 探测后立即释放，空闲时本机不常驻监听该端口。
    socket.close();
    if (errorMessage)
        errorMessage->clear();
    return true;
}

// ---- 辅助进程与启动 ----
bool InternetAccess::ensureProcess()
{
    if (process_ && process_->state() != QProcess::NotRunning)
        return true;
    if (process_) {
        process_->disconnect(this);
        process_->deleteLater();
        process_ = nullptr;
    }
    return startProcess() != nullptr;
}
QProcess *InternetAccess::startProcess()
{
    auto *p = process_ = new QProcess(this);
    p->setProgram(helper_);
    p->setStandardErrorFile(QProcess::nullDevice());
    buffer_.clear();
    connect(p, &QProcess::readyReadStandardOutput, this, &InternetAccess::receive);
    const auto failed = [this, p] {
        if (p != process_)
            return;
        const bool account = loggedIn() && accountActive_;
        shutdown();
        emit notice(account ? tr("账号网络组件无法运行，请检查安装文件。")
                            : tr("公网连接组件无法运行，请检查安装文件。"));
    };
    connect(p, &QProcess::errorOccurred, this, [failed](QProcess::ProcessError) { failed(); });
    connect(p, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this, [failed] { failed(); });
    p->start();
    const auto id = requestId();
    pending_.insert(id, {QStringLiteral("cloud.status"), QStringLiteral("cloud"), {}});
    if (!send({{"Op", "cloud.status"}, {"ReqID", id}}))
        pending_.remove(id);
    return p;
}
void InternetAccess::startIfEnabled()
{
    if (process_)
        return;
    if (store_.publicKey().size() != 32)
        return;
    if (loggedIn()) {
        const auto profile = store_.accountProfile();
        if (validId(accountDeviceId()) && profile["hub"].toString().size() == 32 &&
            !accountAccessToken().isEmpty()) {
            ensureProcess();
            startAccountConnection();
            return;
        }
    }
    if (!enabled() || !validId(id()) || origin(server()).isEmpty() ||
        store_.internetProfile()["hub"].toString().size() != 32)
        return;
    launch(server());
}
void InternetAccess::startAccountConnection()
{
    if (!loggedIn() || accountAccessToken().isEmpty())
        return;
    if (!ensureProcess())
        return;
    if (refreshInFlight_)
        return;
    const auto expires = accountAccessExpires();
    const auto now = QDateTime::currentSecsSinceEpoch();
    if (!accountRefreshToken().isEmpty() && (expires <= 0 || expires - now < 600)) {
        requestRefresh(QStringLiteral("start"));
        return;
    }
    sendStartAccount(store_.accountProfile());
}
void InternetAccess::checkAccountRefresh()
{
    if (!loggedIn() || loggingOut_ || refreshInFlight_)
        return;
    const auto expires = accountAccessExpires();
    if (refreshRetryPending_ || (expires > 0 && expires - QDateTime::currentSecsSinceEpoch() < 600))
        requestRefresh(accountActive_ ? QStringLiteral("timer") : QStringLiteral("start"));
}

void InternetAccess::invalidateAccountRequests()
{
    // 退出或切换账号后废弃旧请求编号，避免迟到的刷新回包恢复登录或旧登出回包切断新连接。
    accountRefreshTimer_.stop();
    refreshInFlight_ = refreshRetryPending_ = revokedRetryUsed_ = false;
    for (auto it = pending_.begin(); it != pending_.end();) {
        if (it->op.startsWith(QStringLiteral("account.")))
            it = pending_.erase(it);
        else
            ++it;
    }
}

void InternetAccess::requestRefresh(const QString &kind)
{
    if (refreshInFlight_ || !loggedIn() || loggingOut_)
        return;
    const auto token = accountRefreshToken();
    if (token.isEmpty()) {
        clearAccountSession(true);
        emit accountSessionExpired(tr("账号登录已失效，请重新登录"));
        return;
    }
    accountRefreshTimer_.start();
    refreshInFlight_ = true;
    refreshRetryPending_ = false;
    const auto id = requestId();
    pending_.insert(id, {QStringLiteral("account.refresh"), kind, {}});
    if (!ensureProcess() || !send({{"Op", "account.refresh"}, {"RefreshToken", token}, {"ReqID", id}})) {
        if (!pending_.remove(id))
            return;
        refreshInFlight_ = false;
        refreshRetryPending_ = true;
        emit accountActionFinished(QStringLiteral("account.refresh"), false, QStringLiteral("network_error"),
                                   tr("无法连接账号服务，请检查网络"));
    }
}
void InternetAccess::sendStartAccount(const QJsonObject &profile)
{
    if (!ensureProcess())
        return;
    QJsonObject cmd{{"Op", "start"},
                    {"ID", accountDeviceId()},
                    {"Hub", profile["hub"]},
                    {"Key", encoded(store_.publicKey())},
                    {"Platform", int(localOS())},
                    {"AccessToken", profile["accessToken"]},
                    {"Receive", profile["receiving"].toBool()},
                    {"Relay", profile["relay"].toBool()},
                    {"AccessMode", accessModeToString(accessMode())}};
    applyDirectPortFields(cmd, directPortConfig(), profile["relay"].toBool());
    loggingOut_ = false;
    if (!accountRefreshToken().isEmpty())
        accountRefreshTimer_.start();
    accountActive_ = true;
    starting_ = true;
    accountOnline_ = false;
    if (!send(cmd)) {
        accountActive_ = false;
        starting_ = false;
        emit notice(tr("无法连接账号服务，请检查网络"));
    }
    emit changed();
}
bool InternetAccess::save(const QJsonObject &profile)
{
    QString error;
    if (store_.saveInternetProfile(profile, error))
        return true;
    emit notice(error);
    return false;
}
bool InternetAccess::saveAccount(const QJsonObject &profile)
{
    QString error;
    syncingProfile_ = true;
    const bool ok = store_.saveAccountProfile(profile, error);
    syncingProfile_ = false;
    if (!ok)
        emit notice(error);
    return ok;
}
void InternetAccess::enroll(QString address, QString code)
{
    const auto url = origin(address);
    absorbPrimaryCall();
    if (url.isEmpty() || store_.publicKey().size() != 32 || !calls_.isEmpty() || starting_)
        return emit notice(tr("请检查服务器地址和设备状态。"));
    if (code.isEmpty() && server() == url && validId(store_.internetProfile()["id"].toString())) {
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
    starting_ = true;
    online_ = false;
    auto *p = startProcess();
    QJsonObject cmd{{"Op", "start"}, {"URL", url}, {"Platform", int(localOS())},
                    {"Key", encoded(store_.publicKey())}, {"Relay", relayOnly()}};
    if (code.isEmpty()) {
        cmd["ID"] = id();
        cmd["Hub"] = store_.internetProfile()["hub"];
        cmd["Receive"] = receiving();
    } else {
        cmd["Code"] = code;
    }
    applyDirectPortFields(cmd, directPortConfig(), relayOnly());
    if (!p || !send(cmd)) {
        if (p && p == process_) {
            shutdown();
            emit notice(tr("公网连接组件无法运行，请检查安装文件。"));
        }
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
        stopAllCalls(true, false, true);
    }
    emit changed();
}
void InternetAccess::disable()
{
    auto profile = store_.internetProfile();
    const auto legacyId = profile["id"].toString();
    profile["enabled"] = false;
    profile["receive"] = false;
    if (loggedIn()) {
        save(profile);
        emit changed();
        return;
    }
    shutdown();
    if (!legacyId.isEmpty())
        save(profile);
    emit changed();
}
void InternetAccess::shutdown()
{
    online_ = starting_ = false;
    accountOnline_ = false;
    accountActive_ = false;
    loggingOut_ = false;
    accountRefreshTimer_.stop();
    refreshInFlight_ = refreshRetryPending_ = revokedRetryUsed_ = false;
    // 先取走本进程的请求，结束通知触发重试时不能清掉新进程的请求。
    const auto interrupted = std::exchange(pending_, {});
    reachable_.clear();
    clearOffer();
    stopAllCalls(false);
    for (const auto &guard : watchedSessions_) {
        if (guard && guard->internet() && guard->state() != DesktopSession::Idle)
            guard->stop();
    }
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
    for (const auto &request : interrupted) {
        if (request.op.startsWith(QStringLiteral("account.")))
            emit accountActionFinished(request.op, false, QStringLiteral("network_error"),
                                       tr("无法连接账号服务，请检查网络"));
    }
    emit changed();
}
void InternetAccess::settings()
{
    QJsonObject peers;
    const auto &trusted = store_.peers();
    for (auto i = trusted.cbegin(); i != trusted.cend(); ++i) {
        const auto value = peerId(i.key());
        if (validId(value))
            peers[value] = encoded(i.key());
    }
    const bool account = loggedIn() && (accountActive_ || accountOnline_);
    if (account) {
        QJsonObject cmd{{"Op", "settings"}, {"Peers", peers}, {"Receive", accountReceiving()},
                        {"Relay", accountRelay()}, {"AccessMode", accessModeToString(accessMode())}};
        applyDirectPortFields(cmd, directPortConfig(), accountRelay());
        send(cmd);
    } else {
        QJsonObject cmd{{"Op", "settings"}, {"Peers", peers}, {"Receive", receiving()},
                        {"Relay", relayOnly()}};
        applyDirectPortFields(cmd, directPortConfig(), relayOnly());
        send(cmd);
    }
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
        else if (payload.size() > 16) {
            const auto sid = payload.left(16);
            if (const auto it = calls_.constFind(sid); it != calls_.cend() && it->transport)
                it->transport->deliver(type, payload.sliced(16));
        }
    }
}
void InternetAccess::finishAccountAction(const Pending &pending, bool ok, const QString &code,
                                         const QString &message)
{
    emit accountActionFinished(pending.op, ok, code, message);
    emit changed();
}
void InternetAccess::handleResponse(const QJsonObject &message)
{
    const auto reqId = message["ReqID"].toString();
    if (!pending_.contains(reqId))
        return;
    const auto pending = pending_.take(reqId);
    const bool ok = message["OK"].toBool();
    const auto code = message["Code"].toString();
    const auto text = message["Message"].toString();
    const auto data = message["Data"];
    if (pending.op == QStringLiteral("cloud.status")) {
        cloudConfigured_ = ok && data.toObject().value("configured").toBool();
        emit changed();
        return;
    }
    if (pending.op == QStringLiteral("account.refresh")) {
        refreshInFlight_ = false;
        if (!ok) {
            // 只有服务端明确拒绝刷新令牌时才清理登录，断网或临时故障等下一轮重试。
            if (code == QStringLiteral("session_revoked") || code == QStringLiteral("invalid_token") ||
                code == QStringLiteral("unauthorized")) {
                clearAccountSession(true);
                emit accountSessionExpired(tr("账号登录已失效，请重新登录"));
            } else {
                refreshRetryPending_ = true;
            }
            emit accountActionFinished(pending.op, false, code, text);
            return;
        }
        cloudConfigured_ = true;
        const auto refreshed = data.toObject();
        if (!applyAuthResponse(refreshed)) {
            accountActionFinished(QStringLiteral("account.refresh"), false, QStringLiteral("server_error"),
                                  tr("账号服务响应异常"));
            clearAccountSession(true);
            emit accountSessionExpired(tr("账号登录已失效，请重新登录"));
            return;
        }
        if (pending.kind == QStringLiteral("start")) {
            sendStartAccount(store_.accountProfile());
        } else {
            // 续期只替换辅助进程的凭据，不重建正在传输桌面数据的连接。
            send({{"Op", "token.update"}, {"AccessToken", accountAccessToken()}});
            if (pending.kind == QStringLiteral("revoked") && accountActive_)
                settings();
        }
        emit accountActionFinished(pending.op, true, {}, {});
        return;
    }
    if (!ok) {
        if (pending.op == QStringLiteral("account.logout")) {
            accountActionFinished(pending.op, false, code, text);
            if (process_ && process_->state() != QProcess::NotRunning)
                send({{"Op", "disconnect"}});
            return;
        }
        if (code == QStringLiteral("session_revoked")) {
            accountActionFinished(pending.op, false, code, text);
            clearAccountSession(true);
            emit accountSessionExpired(tr("账号登录已失效，请重新登录"));
            return;
        }
        accountActionFinished(pending.op, false, code, text);
        return;
    }
    cloudConfigured_ = true;
    if (pending.op == QStringLiteral("account.register") || pending.op == QStringLiteral("account.login")) {
        const auto auth = data.toObject();
        if (!applyAuthResponse(auth)) {
            accountActionFinished(pending.op, false, QStringLiteral("server_error"),
                                  tr("账号服务响应异常"));
            return;
        }
        invalidateAccountRequests();
        loggingOut_ = false;
        if (process_ && process_->state() != QProcess::NotRunning)
            send({{"Op", "disconnect"}});
        accountActionFinished(pending.op, true, {}, {});
        startAccountConnection();
        emit changed();
        return;
    }
    if (pending.op == QStringLiteral("account.logout")) {
        accountActionFinished(pending.op, true, {}, {});
        if (process_ && process_->state() != QProcess::NotRunning)
            send({{"Op", "disconnect"}});
        emit changed();
        return;
    }
    if (pending.op == QStringLiteral("account.deleteAccount")) {
        clearAccountSession(true, tr("账号已永久注销。"));
        emit accountActionFinished(pending.op, true, {}, {});
        emit changed();
        return;
    }
    if (pending.op == QStringLiteral("account.devices")) {
        handleDevices(data);
        accountActionFinished(pending.op, true, {}, {});
        emit changed();
        return;
    }
    if (pending.op == QStringLiteral("account.patchDevice")) {
        const auto summary = data.toObject();
        if (!summary.isEmpty()) {
            const auto id = summary["id"].toString();
            for (auto &device : accountDevices_) {
                if (device.id != id)
                    continue;
                if (summary.contains("name"))
                    device.name = summary["name"].toString();
                if (summary.contains("receiving"))
                    device.receiving = summary["receiving"].toBool();
                if (summary.contains("access_mode"))
                    device.accessMode = accessModeFromString(summary["access_mode"].toString());
                if (summary.contains("online"))
                    device.online = summary["online"].toBool();
            }
            if (id == accountDeviceId()) {
                auto profile = store_.accountProfile();
                if (summary.contains("name"))
                    profile["deviceName"] = summary["name"].toString();
                if (summary.contains("receiving"))
                    profile["receiving"] = summary["receiving"].toBool();
                if (summary.contains("access_mode"))
                    profile["accessMode"] = summary["access_mode"].toString();
                saveAccount(profile);
            }
        }
        accountActionFinished(pending.op, true, {}, {});
        emit changed();
        return;
    }
    if (pending.op == QStringLiteral("account.deleteDevice")) {
        const auto id = pending.deviceId;
        accountDevices_.erase(std::remove_if(accountDevices_.begin(), accountDevices_.end(),
                                             [&id](const AccountDevice &device) { return device.id == id; }),
                              accountDevices_.end());
        auto profile = store_.accountProfile();
        auto known = profile["knownDeviceKeys"].toObject();
        if (known.contains(id)) {
            known.remove(id);
            profile["knownDeviceKeys"] = known;
            saveAccount(profile);
        }
        accountActionFinished(pending.op, true, {}, {});
        emit changed();
        return;
    }
    if (pending.op == QStringLiteral("account.sendCode") || pending.op == QStringLiteral("account.resetPassword")) {
        accountActionFinished(pending.op, true, {}, {});
        return;
    }
    accountActionFinished(pending.op, true, {}, {});
    emit changed();
}
bool InternetAccess::applyAuthResponse(const QJsonObject &data)
{
    const auto user = data["user"].toObject();
    const auto device = data["device"].toObject();
    const auto accessToken = data["access_token"].toString();
    const auto refreshToken = data["refresh_token"].toString();
    if (accessToken.isEmpty() || refreshToken.isEmpty())
        return false;
    auto profile = store_.accountProfile();
    profile["loggedIn"] = true;
    profile["hub"] = data["hub"].toString();
    profile["accessToken"] = accessToken;
    profile["accessExpires"] = double(jsonInt64(data["access_expires"]));
    profile["refreshToken"] = refreshToken;
    profile["refreshExpires"] = double(jsonInt64(data["refresh_expires"]));
    if (!user.isEmpty()) {
        profile["userId"] = user["id"].toString();
        profile["email"] = user["email"].toString();
        profile["nickname"] = user["nickname"].toString();
    }
    if (!device.isEmpty()) {
        profile["deviceId"] = device["id"].toString();
        profile["deviceName"] = device["name"].toString();
        if (device.contains("receiving"))
            profile["receiving"] = device["receiving"].toBool();
        if (device.contains("access_mode"))
            profile["accessMode"] = device["access_mode"].toString();
        profile["selfOs"] = device["os"].toInt();
    }
    if (!saveAccount(profile))
        return false;
    syncOneTimePasswordMode();
    return true;
}
void InternetAccess::handleDevices(const QJsonValue &data)
{
    if (!loggedIn())
        return;
    updatingDevices_ = true;
    struct Guard {
        bool &flag;
        ~Guard() { flag = false; }
    } guard{updatingDevices_};
    const auto array = deviceArray(data);
    auto profile = store_.accountProfile();
    auto known = profile["knownDeviceKeys"].toObject();
    bool knownChanged = false;
    QStringList warnings;
    QList<AccountDevice> next;
    for (const auto &value : array) {
        const auto object = value.toObject();
        AccountDevice device;
        device.id = object["id"].toString();
        device.key = decoded(object["pub"]);
        device.name = object["name"].toString().trimmed();
        device.os = deviceOs(object["os"].toInt());
        device.online = object["online"].toBool();
        device.receiving = object.contains("receiving") ? object["receiving"].toBool() : true;
        device.accessMode = accessModeFromString(object["access_mode"].toString());
        device.lastSeen = jsonInt64(object["last_seen"]);
        if (!validId(device.id) || device.key.size() != 32)
            continue;
        if (device.name.isEmpty())
            device.name = device.id;
        const bool localKey = device.key == store_.publicKey();
        const bool localId = device.id == accountDeviceId();
        if (localId && !localKey) {
            warnings.append(tr("本机设备公钥与账号记录不一致，已忽略该设备。"));
            continue;
        }
        device.self = localKey || localId;
        const auto keyHex = QString::fromLatin1(device.key.toHex());
        const auto recorded = known.value(device.id).toString();
        if (!recorded.isEmpty() && recorded != keyHex) {
            warnings.append(tr("设备 %1 的公钥与已记录不一致，已拒绝静默连接。")
                                .arg(device.name.isEmpty() ? device.id : device.name));
            continue;
        }
        if (recorded.isEmpty()) {
            known.insert(device.id, keyHex);
            knownChanged = true;
        }
        next.append(device);
    }
    accountDevices_ = next;
    bool selfChanged = false;
    for (const auto &device : next) {
        if (!device.self)
            continue;
        if (profile.value("receiving").toBool() != device.receiving) {
            profile["receiving"] = device.receiving;
            selfChanged = true;
        }
        if (profile.value("accessMode").toString() != accessModeToString(device.accessMode)) {
            profile["accessMode"] = accessModeToString(device.accessMode);
            selfChanged = true;
        }
    }
    if (knownChanged) {
        profile["knownDeviceKeys"] = known;
        saveAccount(profile);
    } else if (selfChanged) {
        saveAccount(profile);
    }
    syncOneTimePasswordMode();
    for (const auto &warning : warnings)
        emit accountSecurityWarning(warning);
    emit changed();
}
void InternetAccess::clearAccountSession(bool disconnectProcess, const QString &reason)
{
    accountOnline_ = false;
    starting_ = false;
    accountActive_ = false;
    invalidateAccountRequests();
    accountDevices_.clear();
    stopAllCalls(false, true, false);
    const auto stopReason = reason.isEmpty() ? tr("账号登录已失效，请重新登录") : reason;
    for (const auto &guard : watchedSessions_) {
        if (guard && guard->internet() && guard->state() != DesktopSession::Idle)
            guard->stop(stopReason);
    }
    auto profile = store_.accountProfile();
    profile["loggedIn"] = false;
    for (const auto *key : {"accessToken", "refreshToken", "accessExpires", "refreshExpires",
                            "hub", "deviceId", "userId", "email", "nickname", "deviceName", "selfOs"})
        profile.remove(QString::fromLatin1(key));
    saveAccount(profile);
    syncOneTimePasswordMode();
    if (disconnectProcess && process_ && process_->state() != QProcess::NotRunning)
        send({{"Op", "disconnect"}});
    emit changed();
}
void InternetAccess::handleRevoked()
{
    if (!loggedIn())
        return;
    if (refreshInFlight_ || refreshRetryPending_)
        return;
    if (revokedRetryUsed_) {
        clearAccountSession(true);
        emit accountSessionExpired(tr("账号登录已失效，请重新登录"));
        return;
    }
    revokedRetryUsed_ = true;
    requestRefresh(QStringLiteral("revoked"));
}
void InternetAccess::eventMessage(const QJsonObject &m)
{
    const auto op = m["Op"].toString(), remote = m["ID"].toString();
    auto reason = m["Message"].toString();
    if (reason.isEmpty())
        reason = m["Reason"].toString();
    const auto sid = QByteArray::fromHex(m["SID"].toString().toLatin1());
    if (op == "sign") {
        const auto digest = decoded(m["Digest"]);
        if (digest.size() == 32)
            send({{"Op", "signed"}, {"Digest", encoded(digest)},
                  {"Signature", encoded(store_.sign("WWMM/wan/1/" + digest))}});
        return;
    }
    if (op == "response") {
        handleResponse(m);
        return;
    }
    if (op == "devices") {
        if (loggedIn())
            handleDevices(m["Data"]);
        return;
    }
    if (op == "registered") {
        if (!validId(remote) || m["Hub"].toString().size() != 32 ||
            !save({{"id", remote}, {"hub", m["Hub"]}, {"url", url_}, {"receive", false},
                   {"relay", relayOnly()}, {"enabled", true}}))
            return shutdown();
    } else if (op == "online") {
        if (loggedIn() && accountActive_ && remote == accountDeviceId()) {
            if (m["Hub"].toString() != store_.accountProfile()["hub"].toString())
                return shutdown();
            accountOnline_ = true;
            starting_ = false;
            revokedRetryUsed_ = false;
            settings();
            emit changed();
            return;
        }
        if (id() != remote || !enabled() || store_.internetProfile()["hub"] != m["Hub"])
            return shutdown();
        online_ = true;
        starting_ = false;
        settings();
    } else if (op == "offline" || op == "error") {
        if (loggingOut_) {
            emit changed();
            return;
        }
        const bool account = loggedIn() && accountActive_;
        if (op == "error" && reason == "revoked" && account) {
            handleRevoked();
            emit changed();
            return;
        }
        if (account) {
            accountOnline_ = false;
            starting_ = false;
            if (op == "error") {
                shutdown();
                emit notice(tr("账号服务请求失败，请检查网络。"));
                return;
            }
            emit notice(reason == "clock_skew" ? tr("设备系统时间与服务器偏差过大，请同步本机系统时间后重试。")
                        : reason == "certificate" ? tr("无法验证服务器证书。请检查网络或联系管理员更新证书。")
                        : tr("账号服务连接失败，请检查网络。"));
            emit changed();
            return;
        }
        starting_ = online_ = false;
        reachable_.clear();
        clearOffer();
        if (op == "error" || !enabled() || pairing())
            shutdown();
        emit notice(reason == "clock_skew" ? tr("设备系统时间与服务器偏差过大，请同步本机系统时间后重试。")
                    : reason == "certificate" ? tr("无法验证服务器证书。请检查地址或联系管理员更新证书。")
                    : reason == "enroll" ? tr("无法接入服务器，请检查一次性接入码。")
                    : reason == "revoked" ? tr("服务器已撤销本机的接入权限。")
                                          : tr("公网服务连接失败，请检查服务器地址和网络。"));
    } else if (op == "presence" && validId(remote)) {
        const bool isOnline = m["Online"].toBool();
        if (isOnline)
            reachable_.insert(remote);
        else
            reachable_.remove(remote);
        if (loggedIn()) {
            bool altered = false;
            for (auto &device : accountDevices_) {
                // 旧辅助进程的 presence 只表示可以接收连接，关闭接收的设备以目录快照为准。
                if (device.id == remote && device.receiving && device.online != isOnline) {
                    device.online = isOnline;
                    altered = true;
                }
            }
            if (altered)
                emit changed();
        }
    } else if (op == "invite" && sid.size() == 16) {
        return invite(m, sid);
    } else {
        absorbPrimaryCall();
        if (const auto it = calls_.find(sid); it != calls_.end()) {
            if (op == "connected")
                connected(m, sid);
            else if (op == "dataLost" && it->transport)
                it->transport->disableData();
            else if (op == "ended") {
                if (it->kind == "pair" || it->kind == "finishing")
                    completePair(sid, false, tr("配对未通过，请核对设备 ID 和临时配对码。"));
                else if (reason == "busy" || reason.startsWith("busy:") || reason == "preempted") {
                    // 先摘除旧请求，防止桌面结束信号再次向代理发送停止命令。
                    const auto old = calls_.take(sid);
                    syncPrimaryCall();
                    const bool taken = reason == "preempted";
                    const auto message = taken ? tr("当前连接已被其他设备强制接管并断开。") : tr("目标设备已被连接。");
                    if (old.session && old.session->route().sessionId == sid)
                        old.session->stop(message);
                    if (old.transport) {
                        old.transport->finish(false);
                        old.transport->deleteLater();
                    }
                    if (taken)
                        emit preempted(message);
                    else {
                        auto holder = m["Holder"].toString();
                        if (holder.isEmpty())
                            holder = reason.mid(5);
                        emit peerBusy(old.request.peerKey, old.request.peerName, holder, old.request.control);
                    }
                } else
                    stopCall(sid, false, reason == "transport" || reason == "timeout" || reason == "offline" ||
                                         reason == "unavailable");
            }
        }
    }
    emit changed();
}
void InternetAccess::invite(const QJsonObject &m, const QByteArray &sid)
{
    absorbPrimaryCall();
    const auto remote = m["ID"].toString(), kind = m["Kind"].toString();
    const auto key = decoded(m["Key"]);
    const bool force = m["Force"].toBool();
    const auto existingHostSid = hostOrPairCallSid();
    const bool busy = !existingHostSid.isEmpty() || desktop_.state() != DesktopSession::Idle;
    auto deny = [this, sid](const QString &reason = {}) {
        send({{"Op", "deny"}, {"SID", hex(sid)}, {"Reason", reason}});
    };
    const auto selfId = loggedIn() ? accountDeviceId() : id();
    if (!receiving() || !(online_ || accountOnline_) || pairing() || desktop_.isInstalling() ||
        !validId(remote) || remote == selfId || remote == id() || key.size() != 32 ||
        (kind == "pair" && (busy || !calls_.isEmpty())) || calls_.contains(sid))
        return deny();
    ConnectionInfo info;
    info.route = ConnectionRoute::Negotiating;
    info.service = server();
    info.peerId = remote;
    info.peerKey = key;
    info.sessionId = sid;
    info.host = true;
    info.control = kind == "control";
    info.platform = m["Platform"].toInt();
    if (kind == "pair") {
        if (secondsLeft() <= 0 || attempts_ < 1 || (!peerId(key).isEmpty() && peerId(key) != remote))
            return deny();
        --attempts_;
    } else if (kind == "control" || kind == "view") {
        const auto device = accountDevice(key);
        if (loggedIn() && accountOnline_ && device && device->id == remote && !device->self) {
            info.account = true;
            info.peerName = device->name;
            info.service = QStringLiteral("account");
            if (info.platform != int(DesktopOS::macOS) && info.platform != int(DesktopOS::windows) &&
                info.platform != int(DesktopOS::android) && info.platform != int(DesktopOS::ios))
                info.platform = int(device->os);
        } else if (store_.peers().contains(key) && peerId(key) == remote) {
            info.peerName = store_.peers().value(key);
        } else {
            return deny();
        }
        // 仅向身份已确认的设备披露占用者。旧会话结束信号同步清理对应的公网请求。
        if (busy) {
            if (!force)
                return deny("busy:" + desktop_.peerName());
            if (!existingHostSid.isEmpty() && (desktop_.state() == DesktopSession::Idle ||
                                               existingHostSid != desktop_.route().sessionId))
                stopCall(existingHostSid, true, false, true);
            desktop_.stopForTakeover(info.peerName);
        }
        if (!desktop_.beginInternet(info, force))
            return deny();
    } else {
        return deny();
    }
    calls_.insert(sid, Call{info, kind, nullptr, desktopGuard_});
    syncPrimaryCall();
    if (!send({{"Op", "allow"}, {"SID", hex(sid)}}))
        stopCall(sid, true);
    emit changed();
}
void InternetAccess::connected(const QJsonObject &m, const QByteArray &sid)
{
    auto it = calls_.find(sid);
    if (it == calls_.end())
        return;
    auto &call = it.value();
    const bool isPair = call.kind == "pair";
    const auto key = decoded(m["Key"]), binding = decoded(m["Digest"]);
    const auto path = m["Route"].toString();
    const bool routeAllowed = path == "relay" ||
                              ((path == "direct" || path == "direct_port") && !isPair);
    if (call.transport || binding.size() != 32 || key.size() != 32 || m["ID"] != call.request.peerId ||
        m["Host"].toBool() != call.request.host || m["Kind"] != call.kind ||
        (!call.request.peerKey.isEmpty() && key != call.request.peerKey) ||
        !routeAllowed ||
        (call.request.host && !receiving()))
        return stopCall(sid, true);
    const auto accountDeviceMatch = accountDevice(key);
    if (!isPair) {
        const bool peerOk = call.request.account
            ? (accountDeviceMatch && accountDeviceMatch->id == call.request.peerId && !accountDeviceMatch->self)
            : (store_.peers().contains(key) && peerId(key) == call.request.peerId);
        if (!peerOk)
            return stopCall(sid, true);
    }
    call.request.route = path == "relay" ? ConnectionRoute::Relay
                       : path == "direct_port" ? ConnectionRoute::DirectPort
                                               : ConnectionRoute::Direct;
    call.request.peerKey = key;
    call.request.binding = binding;
    call.request.platform = m["Platform"].toInt();
    if (call.request.peerName.isEmpty()) {
        if (call.request.account && accountDeviceMatch)
            call.request.peerName = accountDeviceMatch->name;
        else
            call.request.peerName = store_.peers().value(key);
    }
    auto *t = new SessionTransport(call.request, [this, sid](quint8 type, const QByteArray &wire) {
        return calls_.contains(sid) && write(type, sid + wire);
    }, this);
    call.transport = t;
    syncPrimaryCall();
    if (isPair)
        startPair(t);
    else if (!call.session || !call.session->attachInternet(t))
        stopCall(sid, true);
}
void InternetAccess::waitForRelayRecovery(DesktopSession *session, const QByteArray &sid, int attempt)
{
    // 控制链路断开时信令也可能在重连。仅等待就绪，整个窗口只真正发起一次中继呼叫。
    constexpr int delays[] = {500, 1000, 2000, 4000, 4000, 4000};
    const bool last = attempt + 1 == int(std::size(delays));
    QPointer<DesktopSession> guard(session);
    QTimer::singleShot(delays[attempt], this, [this, guard, sid, attempt, last] {
        if (!guard || guard->state() != DesktopSession::Interrupted ||
            guard->route().sessionId != sid || !guard->recoveryPending())
            return;
        const auto key = guard->peerKey();
        const auto &route = guard->route();
        const auto device = accountDevice(key);
        const bool trusted = route.account ? loggedIn() && device && !device->self && device->id == route.peerId
                                           : enabled() && store_.peers().contains(key) && peerId(key) == route.peerId;
        const bool ready = trusted && (route.account ? accountOnline_ && device->online && device->receiving
                                                     : available(key));
        const bool canDial = !pairing() && !negotiating() && !hasOutboundCallToPeer(key);
        if (canDial && ready) {
            if (dial(*guard, key, guard->interactive(), true))
                return;
        } else if (!pairing() && trusted && !last) {
            waitForRelayRecovery(guard.data(), sid, attempt + 1);
            return;
        }
        if (guard->route().sessionId == sid)
            guard->pauseInternetRecovery();
    });
}

bool InternetAccess::dial(const QByteArray &key, bool control, bool relay, bool force)
{
    return dial(desktop_, key, control, relay, force);
}

bool InternetAccess::dial(DesktopSession &session, const QByteArray &key, bool control, bool relay, bool force)
{
    absorbPrimaryCall();
    if (pairing() || negotiating() || hasOutboundCallToPeer(key))
        return false;
    const auto device = accountDevice(key);
    if (loggedIn() && accountOnline_ && device && device->online && device->receiving && !device->self) {
        ConnectionInfo info;
        info.route = ConnectionRoute::Negotiating;
        info.service = QStringLiteral("account");
        info.peerId = device->id;
        info.peerKey = device->key;
        info.sessionId = QUuid::createUuid().toRfc4122();
        info.control = control;
        info.platform = int(device->os);
        info.account = true;
        info.peerName = device->name;
        if (!session.beginInternet(info, force))
            return false;
        const auto kind = control ? QStringLiteral("control") : QStringLiteral("view");
        calls_.insert(info.sessionId, Call{info, kind, nullptr, &session});
        syncPrimaryCall();
        if (!send({{"Op", "dial"}, {"Kind", kind}, {"ID", device->id}, {"Relay", relay}, {"Force", force},
                   {"SID", hex(info.sessionId)}})) {
            stopCall(info.sessionId, true);
            return false;
        }
        return true;
    }
    const auto remote = peerId(key);
    if (!online_ || !validId(remote) || !store_.peers().contains(key))
        return false;
    ConnectionInfo info;
    info.route = ConnectionRoute::Negotiating;
    info.service = server();
    info.peerId = remote;
    info.peerKey = key;
    info.sessionId = QUuid::createUuid().toRfc4122();
    info.control = control;
    info.peerName = store_.peers().value(key);
    if (!session.beginInternet(info, force))
        return false;
    const auto kind = control ? QStringLiteral("control") : QStringLiteral("view");
    calls_.insert(info.sessionId, Call{info, kind, nullptr, &session});
    syncPrimaryCall();
    if (!send({{"Op", "dial"}, {"Kind", kind}, {"ID", remote}, {"Relay", relay}, {"Force", force},
               {"SID", hex(info.sessionId)}})) {
        stopCall(info.sessionId, true);
        return false;
    }
    return true;
}
void InternetAccess::stopCall(const QByteArray &sid, bool notify, bool lost, bool takeover)
{
    absorbPrimaryCall();
    if (!calls_.contains(sid))
        return;
    const auto call = calls_.take(sid);
    if (call.kind == "pair" || call.kind == "finishing")
        dialCode_.clear();
    syncPrimaryCall();
    if (notify && takeover)
        send({{"Op", "stop"}, {"SID", hex(sid)}, {"Reason", "preempted"}});
    else if (notify)
        send({{"Op", "stop"}, {"SID", hex(sid)}, {"TransportLost", lost}});
    if (auto *t = call.transport.data()) {
        t->finish(lost);
        t->deleteLater();
    }
    if (call.session && call.session->route().sessionId == sid && call.session->state() == DesktopSession::Connecting) {
        if (lost)
            call.session->interrupt(tr("两条公网路径均不可用。"));
        else
            call.session->stop(tr("公网连接已取消。"));
    }
    emit changed();
}
void InternetAccess::stopAllCalls(bool notify, bool onlyAccount, bool onlyHost)
{
    absorbPrimaryCall();
    const auto sids = calls_.keys();
    for (const auto &sid : sids) {
        const auto it = calls_.constFind(sid);
        if (it == calls_.cend())
            continue;
        if (onlyAccount && !it->request.account)
            continue;
        if (onlyHost && !it->request.host)
            continue;
        stopCall(sid, notify);
    }
}
int InternetAccess::secondsLeft() const
{
    return code_.isEmpty() ? 0 : int((expiry_.remainingTime() + 999) / 1000);
}
void InternetAccess::clearOffer()
{
    expireTimer_.stop();
    if (online_ && !code_.isEmpty())
        send({{"Op", "window"}, {"Open", false}});
    code_.clear();
    attempts_ = 0;
}
void InternetAccess::cancelPair()
{
    clearOffer();
    if (const auto sid = pairCallSid(); !sid.isEmpty())
        stopCall(sid, true);
    emit changed();
}
void InternetAccess::offer()
{
    absorbPrimaryCall();
    if (!receiving() || !(online_ || accountOnline_) || desktop_.state() != DesktopSession::Idle || !calls_.isEmpty())
        return emit notice(tr("请先打开公网接收并结束当前桌面会话。"));
    cancelPair();
    code_ = QStringLiteral("%1").arg(QRandomGenerator::system()->bounded(100000000u), 8, 10, QChar('0'));
    expiry_ = QDeadlineTimer(120000, Qt::PreciseTimer);
    expireTimer_.start(120000);
    attempts_ = 5;
    if (!send({{"Op", "window"}, {"Open", true}}))
        clearOffer();
    emit changed();
}
void InternetAccess::pair(const QString &peer, const QString &code)
{
    absorbPrimaryCall();
    const auto target = digits(peer), pass = digits(code);
    if (!(online_ || accountOnline_) || !calls_.isEmpty() || !validId(target) || target == id() ||
        !validPairCode(pass) || desktop_.state() != DesktopSession::Idle)
        return emit pairFinished(false, tr("请核对对方设备 ID 和 8 位配对码。"));
    clearOffer();
    dialCode_ = pass;
    ConnectionInfo info;
    info.route = ConnectionRoute::Negotiating;
    info.service = server();
    info.peerId = target;
    info.sessionId = QUuid::createUuid().toRfc4122();
    calls_.insert(info.sessionId, Call{info, QStringLiteral("pair"), nullptr, desktopGuard_});
    syncPrimaryCall();
    if (!send({{"Op", "dial"}, {"Kind", "pair"}, {"ID", target}, {"SID", hex(info.sessionId)}}))
        completePair(info.sessionId, false, tr("公网连接失败。"));
    emit changed();
}
void InternetAccess::startPair(SessionTransport *t)
{
    const auto info = t->info();
    const auto sid = info.sessionId;
    auto *stream = t->openControl();
    if (!stream || (info.host && !secondsLeft()))
        return completePair(sid, false, tr("配对码已过期。"));
    const auto pass = info.host ? code_ : dialCode_;
    const auto serverKey = info.host ? store_.publicKey() : info.peerKey;
    auto *job = new QFutureWatcher<PairContext>(t);
    connect(job, &QFutureWatcherBase::finished, t, [this, t, sid, job, stream, info] {
        const auto ctx = job->result();
        job->deleteLater();
        const auto it = calls_.constFind(sid);
        if (it == calls_.cend() || it->transport != t || it->kind != "pair")
            return;
        if (!ctx || (info.host && !secondsLeft()))
            return completePair(sid, false, tr("无法验证配对码。"));
        auto save = [this, info](bool pending) {
            return [this, info, pending](const QByteArray &key, const QString &name, QString &error) {
                return calls_.contains(info.sessionId) && (!info.host || secondsLeft() > 0) &&
                       store_.rememberInternet(key, name, info.peerId, pending, error);
            };
        };
        auto *pair = new PairSession(stream, ctx, store_, localDeviceName(), info.peerKey, save(true), t);
        pair->setConfirmation(save(false));
        connect(pair, &PairSession::finished, t, [this, t, sid](bool ok, const QString &text) {
            const auto current = calls_.constFind(sid);
            if (current != calls_.cend() && current->transport == t)
                completePair(sid, ok, text);
        });
        pair->start();
    });
    job->setFuture(QtConcurrent::run([pass, serverKey, info] {
        return pairingContext(pass, serverKey, info.host, info.binding);
    }));
}
void InternetAccess::completePair(const QByteArray &sid, bool ok, const QString &text)
{
    const auto it = calls_.find(sid);
    const bool isHost = it != calls_.end() && it->request.host;
    if (ok || !attempts_)
        clearOffer();
    // 服务端的最后一帧必须先到达主控，提前关掉中继会截断双向确认。
    if (ok && isHost && it != calls_.end()) {
        it->kind = QStringLiteral("finishing");
        syncPrimaryCall();
        QTimer::singleShot(1500, this, [this, sid] {
            if (calls_.contains(sid))
                stopCall(sid, true);
        });
    } else {
        stopCall(sid, true);
    }
    emit pairFinished(ok, text);
    emit changed();
}
} // namespace wwmm
