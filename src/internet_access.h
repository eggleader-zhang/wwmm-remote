#pragma once
#include "desktop_session.h"
#include "pair_session.h"
#include <QDeadlineTimer>
#include <QProcess>
#include <QSet>

namespace wwmm {
// 每个设备身份只对应一个公网服务。辅助进程管理连接，配对、信任与授权由本进程决定。
class InternetAccess final : public QObject {
    Q_OBJECT
public:
    InternetAccess(DeviceStore &store, DesktopSession &desktop, QObject *parent = nullptr);
    ~InternetAccess() override;
    bool enabled() const;
    bool online() const { return online_; }
    bool receiving() const;
    bool relayOnly() const;
    bool starting() const { return starting_; }
    bool pairing() const { return kind_ == "pair"; }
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
    bool dial(const QByteArray &key, bool control, bool relay = false);
    static QString formatId(const QString &id);
    static QString digits(QString input);
    static QString origin(const QString &server);

signals:
    void changed();
    void notice(const QString &message);
    void pairFinished(bool success, const QString &message);

private:
    friend class InternetTest;
    void launch(const QString &url, const QString &code = {});
    void shutdown();
    void settings();
    void eventMessage(const QJsonObject &message);
    void receive();
    bool send(const QJsonObject &command);
    bool write(quint8 type, const QByteArray &body);
    void stopCall(bool notify, bool lost = false);
    void startPair(SessionTransport *t);
    void completePair(bool ok, const QString &text);
    void clearOffer();
    bool save(const QJsonObject &profile);
    void invite(const QJsonObject &message, const QByteArray &sid);
    void connected(const QJsonObject &message);
    void startIfEnabled();
    DeviceStore &store_;
    DesktopSession &desktop_;
    QProcess *process_ = nullptr;
    QPointer<SessionTransport> transport_;
    ConnectionInfo request_;
    QString kind_, url_, code_, dialCode_, helper_;
    QByteArray buffer_;
    QSet<QString> reachable_;
    QDeadlineTimer expiry_;
    QTimer expireTimer_;
    int attempts_ = 0;
    bool online_ = false, starting_ = false;
};
} // namespace wwmm
