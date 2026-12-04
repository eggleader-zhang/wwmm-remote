#pragma once

#include "lan_address.h"
#include "probe_message.h"
#include <QElapsedTimer>
#include <QHash>
#include <QObject>
#include <functional>
#include <variant>

class QTcpServer;
class QTcpSocket;

namespace wwmm {

struct LocalEndpoint {
    LanAddress link;
    quint16 port;
    bool operator==(const LocalEndpoint &) const = default;
};

struct EndpointInfo {
    DesktopOS os;
    quint8 desktopVersion;
    QByteArray pairingIdentity;
};

enum class EndpointQueryError { Refused, Timeout, NetworkError, InvalidReply };

struct EndpointQueryFailure {
    EndpointQueryError error;
    QString detail{};
    QString message() const;
};

using EndpointQueryResult = std::variant<EndpointInfo, EndpointQueryFailure>;

QByteArray endpointProbeRequest();
QByteArray endpointProbeReply(const QByteArray &request, const EndpointInfo &info);
std::optional<EndpointInfo> readEndpointInfo(const QByteArray &reply, const QByteArray &nonce);

class LanProbe final : public QObject {
    Q_OBJECT
public:
    using NetworkProvider = std::function<QList<LanAddress>()>;
    explicit LanProbe(NetworkProvider networks = {}, quint16 port = defaultProbePort,
                      DesktopOS os = localOS(), QObject *parent = nullptr);
    ~LanProbe() override;
    QList<LocalEndpoint> endpoints() const;
    QList<LanAddress> links() const;
    bool hasLink(const LanAddress &link) const;
    NetworkScope scope() const { return scope_; }
    void setScope(NetworkScope scope);
    QString listenIssue() const { return listenIssue_; }
    bool receiving() const { return receiving_; }
    bool busy() const { return outgoing_ != nullptr; }
    void setReceiving(bool enabled);
    void refresh();
    void check(const QString &destination);
    void cancel();
    void setPairingIdentity(const QByteArray &key) { pairingIdentity_ = key; }
    // 接管调用方新建的套接字，完成查询后安排销毁。
    void queryEndpoint(QTcpSocket *socket, const Endpoint &endpoint, const LanAddress &link,
                       std::function<void(EndpointQueryResult)> finished);

signals:
    void scopeChanged(wwmm::NetworkScope scope);
    void networkRefreshed(const QList<wwmm::LanAddress> &links);
    void endpointsChanged();
    void receivingChanged(bool enabled);
    void busyChanged(bool busy);
    void checkSucceeded(wwmm::DesktopOS os, qint64 elapsedMs);
    void checkFailed(const QString &reason);
    void received(const QHostAddress &peer);
    void pairingRequested(QTcpSocket *socket, const wwmm::LanAddress &link);
    void desktopRequested(QTcpSocket *socket, const wwmm::LanAddress &link);

private:
    struct Listener {
        LanAddress link;
        QTcpServer *server;
    };
    void acceptConnections(const Listener &listener);
    void closeInbound(QTcpSocket *socket);
    void clearOutgoing();
    void fail(const QString &reason);

    NetworkProvider networks_;
    NetworkScope scope_ = NetworkScope::DirectLinkOnly;
    QByteArray pairingIdentity_;
    quint16 preferredPort_;
    DesktopOS os_;
    bool receiving_ = false;
    QList<Listener> listeners_;
    QString listenIssue_;
    QHash<QTcpSocket *, LanAddress> inbound_;
    QTcpSocket *outgoing_ = nullptr;
    std::optional<LanAddress> outgoingLink_;
    QElapsedTimer clock_;
};

} // namespace wwmm
