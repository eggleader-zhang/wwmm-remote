#pragma once
#include "desktop_session.h"
#include "pair_session.h"
#include <QDeadlineTimer>
#include <QHash>
#include <QMap>
#include <QPointer>
#include <QProcess>
#include <QSet>
#include <functional>
#include <optional>

namespace wwmm {
// 访问验证模式与线协议字符串保持一致。
enum class AccessMode { Direct, FixedPassword, OneTimePassword };
QString accessModeToString(AccessMode mode);
AccessMode accessModeFromString(const QString &value);

// 账号设备目录中的单个设备摘要。
struct AccountDevice {
    QString id;
    QByteArray key;
    QString name;
    DesktopOS os = DesktopOS::macOS;
    bool online = false;
    bool receiving = true;
    AccessMode accessMode = AccessMode::Direct;
    qint64 lastSeen = 0;
    bool self = false;
};

// 本机固定公网 UDP 端口配置；仅保存在本机，绝不上传服务器。
struct DirectPortConfig {
    bool enabled = false;
    quint16 publicPort = 0;
    quint16 localPort = 0;
    QString publicHost;
    bool operator==(const DirectPortConfig &) const = default;
};

// 每个设备身份只对应一个公网服务。辅助进程管理连接，配对、信任与授权由本进程决定。
class InternetAccess final : public QObject {
    Q_OBJECT
  public:
    InternetAccess(DeviceStore &store, DesktopSession &desktop, QObject *parent = nullptr);
    ~InternetAccess() override;
    bool enabled() const;
    bool online() const { return online_ || accountOnline_; }
    bool receiving() const;
    bool relayOnly() const;
    bool starting() const { return starting_; }
    bool pairing() const;
    bool negotiating() const;
    QString server() const;
    QString id() const;
    QString peerId(const QByteArray &key) const;
    bool available(const QByteArray &key) const;
    QString code() const { return code_; }
    int secondsLeft() const;
    int attemptsLeft() const { return attempts_; }
    void enroll(QString server, QString code);
    void setPolicy(bool receive, bool relay);
    void disable();
    void offer();
    void cancelPair();
    void pair(const QString &peerId, const QString &code);
    void watchSession(DesktopSession &session);
    bool dial(const QByteArray &key, bool control, bool relay = false, bool force = false);
    bool dial(DesktopSession &session, const QByteArray &key, bool control, bool relay = false, bool force = false);
    static QString formatId(const QString &id);
    static QString digits(QString input);
    static QString origin(const QString &server);
    static QString accessModeToString(AccessMode mode) { return wwmm::accessModeToString(mode); }
    static AccessMode accessModeFromString(const QString &value) { return wwmm::accessModeFromString(value); }

    // 账号与云端状态查询。
    bool cloudConfigured() const { return cloudConfigured_; }
    bool loggedIn() const;
    bool accountOnline() const { return accountOnline_; }
    QString accountEmail() const;
    QString accountNickname() const;
    QString accountDeviceId() const;
    AccessMode accessMode() const;
    bool hasFixedPassword() const;
    QList<AccountDevice> accountDevices() const;
    QList<AccountDevice> allAccountDevices() const { return accountDevices_; }
    std::optional<AccountDevice> accountDevice(const QByteArray &key) const;
    bool isAccountPeer(const QByteArray &key) const;
    bool canDialInternet(const QByteArray &key) const;

    // 一次性动态密码仅在本机生成和校验，绝不上传服务器。
    QString oneTimePassword() const { return oneTimePassword_; }
    int oneTimePasswordSecondsLeft() const;
    void refreshOneTimePassword();

    // 账号异步操作。
    void sendEmailCode(const QString &email, const QString &purpose);
    void registerAccount(const QString &email, const QString &password, const QString &code, const QString &nickname);
    void loginAccount(const QString &email, const QString &password);
    void resetPassword(const QString &email, const QString &code, const QString &newPassword);
    void logoutAccount();
    void deleteAccount(const QString &password);
    void refreshAccountDevices();
    void renameAccountDevice(const QString &deviceId, const QString &newName);
    void unbindAccountDevice(const QString &deviceId);
    void setAccountAccessPolicy(bool receiving, AccessMode mode,
                                const std::optional<QString> &newFixedPassword = std::nullopt);
    void setAccountRelayOnly(bool relayOnly);
    // 本机固定公网直连端口配置读写与本地端口可用性探测。
    DirectPortConfig directPortConfig() const;
    bool setDirectPortConfig(const DirectPortConfig &config);
    static bool testLocalUdpPort(quint16 port, QString *errorMessage = nullptr);

  signals:
    void changed();
    void notice(const QString &message);
    void peerBusy(const QByteArray &peerKey, const QString &peerName, const QString &currentHolder, bool control);
    void preempted(const QString &message);
    void pairFinished(bool success, const QString &message);
    void accountActionFinished(const QString &action, bool ok, const QString &code, const QString &message);
    void accountSessionExpired(const QString &message);
    void accountSecurityWarning(const QString &message);

  private:
    friend class InternetTest;
    struct Pending {
        QString op;
        QString kind;
        QString deviceId;
    };
    struct Call {
        ConnectionInfo request;
        QString kind;
        QPointer<SessionTransport> transport;
        QPointer<DesktopSession> session;
    };
    void launch(const QString &url, const QString &code = {});
    QProcess *startProcess();
    bool ensureProcess();
    void shutdown();
    void settings();
    void eventMessage(const QJsonObject &message);
    void receive();
    bool send(const QJsonObject &command);
    bool write(quint8 type, const QByteArray &body);
    void syncPrimaryCall();
    void absorbPrimaryCall();
    QByteArray hostOrPairCallSid() const;
    QByteArray pairCallSid() const;
    bool hasOutboundCallToPeer(const QByteArray &key) const;
    void stopCall(const QByteArray &sid, bool notify, bool lost = false, bool takeover = false);
    void stopAllCalls(bool notify, bool onlyAccount = false, bool onlyHost = false);
    void waitForRelayRecovery(DesktopSession *session, const QByteArray &sid, int attempt = 0);
    void startPair(SessionTransport *t);
    void completePair(const QByteArray &sid, bool ok, const QString &text);
    void clearOffer();
    bool save(const QJsonObject &profile);
    bool saveAccount(const QJsonObject &profile);
    void invite(const QJsonObject &message, const QByteArray &sid);
    void connected(const QJsonObject &message, const QByteArray &sid);
    void startIfEnabled();
    void startAccountConnection();
    void sendStartAccount(const QJsonObject &profile);
    void checkAccountRefresh();
    void invalidateAccountRequests();
    void requestRefresh(const QString &kind);
    void handleResponse(const QJsonObject &message);
    void handleDevices(const QJsonValue &data);
    bool applyAuthResponse(const QJsonObject &data);
    void clearAccountSession(bool disconnectProcess, const QString &reason = {});
    void handleRevoked();
    void persistDevicesProfile(const QString &deviceId, const QString &keyHex);
    bool updateKnownDeviceKey(const QString &deviceId, const QByteArray &key, const QString &name);
    bool verifyAccountSecret(const QString &mode, const QString &secret);
    void syncOneTimePasswordMode();
    bool accountReceiving() const;
    bool accountRelay() const;
    QString accountAccessToken() const;
    QString accountRefreshToken() const;
    qint64 accountAccessExpires() const;
    QString requestId();
    void finishAccountAction(const Pending &pending, bool ok, const QString &code, const QString &message);
    DeviceStore &store_;
    DesktopSession &desktop_;
    QPointer<DesktopSession> desktopGuard_;
    QList<QPointer<DesktopSession>> watchedSessions_;
    QProcess *process_ = nullptr;
    QHash<QByteArray, Call> calls_;
    QPointer<SessionTransport> transport_;
    ConnectionInfo request_;
    QString kind_, url_, code_, dialCode_, helper_;
    QByteArray buffer_;
    QSet<QString> reachable_;
    QDeadlineTimer expiry_;
    QTimer expireTimer_;
    int attempts_ = 0;
    bool online_ = false, starting_ = false;

    // 账号状态与辅助进程请求跟踪。
    QMap<QString, Pending> pending_;
    QList<AccountDevice> accountDevices_;
    QString oneTimePassword_;
    QDeadlineTimer oneTimeDeadline_;
    QTimer oneTimeTimer_, accountRefreshTimer_;
    bool cloudConfigured_ = false;
    bool accountOnline_ = false;
    bool accountActive_ = false;
    bool loggingOut_ = false;
    bool refreshInFlight_ = false;
    bool refreshRetryPending_ = false;
    bool revokedRetryUsed_ = false;
    bool syncingProfile_ = false;
    bool updatingDevices_ = false;
    quint64 requestCounter_ = 0;
};
} // namespace wwmm
