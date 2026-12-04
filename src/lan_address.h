#pragma once

#include <QAbstractSocket>
#include <QHostAddress>
#include <QList>
#include <QNetworkInterface>
#include <QString>
#include <optional>

class QTcpSocket;
namespace wwmm {

inline constexpr quint16 defaultProbePort = 52183;

enum class NetworkScope : quint8 { DirectLinkOnly = 0, PrivateRouted = 1 };
enum class LanMedium : quint8 { Unknown = 0, Tunnel = 1, Wifi = 2, Ethernet = 3 };

struct LanAddress {
    QHostAddress address;
    int prefixLength;
    unsigned int interfaceIndex;
    QString interfaceName;
    bool pointToPoint = false;
    LanMedium medium = LanMedium::Unknown;

    bool operator==(const LanAddress &) const = default;
};

struct Endpoint {
    QHostAddress address;
    quint16 port;

    bool operator==(const Endpoint &) const = default;
};

bool isTunnelInterface(QNetworkInterface::InterfaceFlags flags, QNetworkInterface::InterfaceType type,
                       const QString &name, const QString &label);
QList<LanAddress> systemLanAddresses(NetworkScope scope = NetworkScope::DirectLinkOnly);
bool preferLanAddress(const LanAddress &a, const LanAddress &b);
std::optional<Endpoint> parseEndpoint(QString text);
QString formatEndpoint(const Endpoint &endpoint);
bool isPrivateAddress(const QHostAddress &address);
bool isAllowedBindAddress(const QHostAddress &address, NetworkScope scope);
bool isOnLink(const QHostAddress &peer, const LanAddress &link);
bool isAllowedPeer(const QHostAddress &peer, const LanAddress &link,
                   NetworkScope scope = NetworkScope::DirectLinkOnly);
std::optional<LanAddress> selectLink(const QHostAddress &peer, const QList<LanAddress> &links,
                                     NetworkScope scope = NetworkScope::DirectLinkOnly);
LanAddress systemRouteLink(QAbstractSocket::NetworkLayerProtocol protocol);
bool isSystemRouteLink(const LanAddress &link);
std::optional<LanAddress> selectOutboundLink(const QHostAddress &peer, const QList<LanAddress> &links,
                                             NetworkScope scope = NetworkScope::DirectLinkOnly);
QHostAddress socketAddress(QHostAddress address, const LanAddress &link);
bool pinToLink(qintptr descriptor, const LanAddress &link, NetworkScope scope = NetworkScope::DirectLinkOnly);
bool bindLanClient(QTcpSocket &socket, const LanAddress &link, NetworkScope scope = NetworkScope::DirectLinkOnly);

} // namespace wwmm
