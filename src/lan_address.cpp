#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#endif

#include "lan_address.h"

#include <QNetworkProxy>
#include <QTcpSocket>
#include <algorithm>
#include <limits>
#include <tuple>

#ifndef Q_OS_WIN
#include <netinet/in.h>
#include <sys/socket.h>
#endif

namespace wwmm {
namespace {

bool isV4(const QHostAddress &address)
{
    return address.protocol() == QAbstractSocket::IPv4Protocol;
}

QHostAddress unscoped(QHostAddress address)
{
    address.setScopeId({});
    return address;
}

bool isUnicast(const QHostAddress &address)
{
    if (isV4(address)) {
        const quint32 first = address.toIPv4Address() >> 24;
        return first > 0 && first < 224;
    }
    if (address.protocol() != QAbstractSocket::IPv6Protocol
        || address == QHostAddress::AnyIPv6 || address.isMulticast())
        return false;
    const auto bytes = address.toIPv6Address();
    const bool mapped = std::all_of(bytes.c, bytes.c + 10, [](quint8 b) { return b == 0; })
                        && bytes.c[10] == 0xff && bytes.c[11] == 0xff;
    return !mapped;
}

enum class PrivateRange { None, Rfc1918_10, Rfc1918_172, Rfc1918_192, Cgnat, Ula, LinkLocal };

PrivateRange privateRange(const QHostAddress &address)
{
    if (isV4(address)) {
        const quint32 ip = address.toIPv4Address();
        const auto first = ip >> 24, second = (ip >> 16) & 255u;
        if (first == 10)
            return PrivateRange::Rfc1918_10;
        if (first == 172 && second >= 16 && second <= 31)
            return PrivateRange::Rfc1918_172;
        if (first == 192 && second == 168)
            return PrivateRange::Rfc1918_192;
        if (first == 100 && second >= 64 && second <= 127)
            return PrivateRange::Cgnat;
        if (first == 169 && second == 254)
            return PrivateRange::LinkLocal;
    } else if (address.protocol() == QAbstractSocket::IPv6Protocol) {
        const auto ip = address.toIPv6Address();
        if ((ip[0] & 0xfe) == 0xfc)
            return PrivateRange::Ula;
        if (ip[0] == 0xfe && (ip[1] & 0xc0) == 0x80)
            return PrivateRange::LinkLocal;
    }
    return PrivateRange::None;
}

bool matchesInterface(const QString &zone, const LanAddress &link)
{
    return zone.isEmpty() || zone == link.interfaceName || zone == QString::number(link.interfaceIndex);
}

bool isInLinkSubnet(const QHostAddress &peer, const LanAddress &link)
{
    const int bits = isV4(link.address) ? 32 : 128;
    return peer.protocol() == link.address.protocol() && link.prefixLength > 0 && link.prefixLength <= bits
           && unscoped(peer).isInSubnet(unscoped(link.address), link.prefixLength);
}

std::tuple<int, LanMedium, int> routePreference(const QHostAddress &peer, PrivateRange target, const LanAddress &link)
{
    const auto local = privateRange(link.address);
    if (target == PrivateRange::Cgnat)
        return {(local == target ? 2 : 0) + int(link.pointToPoint), link.medium, 0};
    if (target == PrivateRange::Ula) {
        // ULA 的 /48 标识站点，也能区分组网隧道与本地 ULA。
        return {(peer.isInSubnet(link.address, 48) ? 2 : 0) + int(link.pointToPoint), link.medium, 0};
    }
    if (local == PrivateRange::Cgnat)
        return {0, link.medium, 0};
    return {1, link.medium, (link.pointToPoint ? 0 : 2) + int(local == target)};
}

std::optional<quint16> parsePort(QStringView text)
{
    if (text.isEmpty() || text.size() > 5)
        return {};
    for (QChar c : text)
        if (c < u'0' || c > u'9')
            return {};
    bool ok = false;
    const auto port = text.toUShort(&ok);
    if (!ok || port == 0)
        return {};
    return port;
}

} // namespace

bool isPrivateAddress(const QHostAddress &address)
{
    return privateRange(address) != PrivateRange::None;
}

bool isAllowedBindAddress(const QHostAddress &address, NetworkScope scope)
{
    if (scope == NetworkScope::PrivateRouted && !address.isLoopback())
        return isPrivateAddress(address);
    return isUnicast(address);
}

bool preferLanAddress(const LanAddress &a, const LanAddress &b)
{
    if (isV4(a.address) != isV4(b.address))
        return isV4(a.address);
    if (a.medium != b.medium)
        return a.medium > b.medium;
    if (a.interfaceIndex != b.interfaceIndex)
        return a.interfaceIndex < b.interfaceIndex;
    return a.address.toString() < b.address.toString();
}

bool isTunnelInterface(QNetworkInterface::InterfaceFlags flags, QNetworkInterface::InterfaceType type,
                       const QString &name, const QString &label)
{
    return flags.testFlag(QNetworkInterface::IsPointToPoint) || type == QNetworkInterface::Ppp
           || type == QNetworkInterface::Slip || name.startsWith("utun", Qt::CaseInsensitive)
           || name.startsWith("tun", Qt::CaseInsensitive) || name.startsWith("wg", Qt::CaseInsensitive)
           || name.startsWith("et_", Qt::CaseInsensitive) || name.startsWith("easytier", Qt::CaseInsensitive)
           || name.startsWith("zt", Qt::CaseInsensitive) || name.startsWith("tap", Qt::CaseInsensitive)
           || label.contains("WireGuard", Qt::CaseInsensitive) || label.contains("Tailscale", Qt::CaseInsensitive)
           || label.contains("EasyTier", Qt::CaseInsensitive) || label.contains("Wintun", Qt::CaseInsensitive)
           || label.contains("ZeroTier", Qt::CaseInsensitive) || label.contains("OpenVPN", Qt::CaseInsensitive);
}

QList<LanAddress> systemLanAddresses(NetworkScope scope)
{
    QList<LanAddress> result;
    for (const auto &iface : QNetworkInterface::allInterfaces()) {
        const auto flags = iface.flags();
        const auto type = iface.type();
        const int index = iface.index();
        if (index <= 0 || !flags.testFlag(QNetworkInterface::IsUp) || !flags.testFlag(QNetworkInterface::IsRunning)
            || flags.testFlag(QNetworkInterface::IsLoopBack) || type == QNetworkInterface::Loopback)
            continue;
        const bool physical = type == QNetworkInterface::Ethernet || type == QNetworkInterface::Wifi;
        if (scope == NetworkScope::DirectLinkOnly && (!physical || flags.testFlag(QNetworkInterface::IsPointToPoint)))
            continue;
        const auto name = iface.name();
        const bool tunnel = isTunnelInterface(flags, type, name, iface.humanReadableName());
        if (!physical && !tunnel && type != QNetworkInterface::Virtual && type != QNetworkInterface::Unknown)
            continue;
        const auto medium = tunnel ? LanMedium::Tunnel
                            : type == QNetworkInterface::Ethernet ? LanMedium::Ethernet
                            : type == QNetworkInterface::Wifi ? LanMedium::Wifi
                            : LanMedium::Unknown;
        for (const auto &entry : iface.addressEntries()) {
            const auto address = unscoped(entry.ip());
            if (!isAllowedBindAddress(address, scope) || address.isLoopback()
                || entry.prefixLength() <= 0 || entry.prefixLength() > (isV4(address) ? 32 : 128))
                continue;
            LanAddress link{address, entry.prefixLength(), static_cast<unsigned int>(index), name, tunnel, medium};
            if (!result.contains(link))
                result.append(link);
        }
    }
    std::sort(result.begin(), result.end(), preferLanAddress);
    return result;
}

std::optional<Endpoint> parseEndpoint(QString text)
{
    text = text.trimmed();
    if (text.isEmpty() || text.size() > 160)
        return {};
    QString literal = text;
    std::optional<quint16> port = defaultProbePort;
    const bool bracketed = text.startsWith(u'[');
    if (bracketed) {
        const auto close = text.indexOf(u']');
        if (close < 0)
            return {};
        literal = text.mid(1, close - 1);
        if (close + 1 < text.size()) {
            if (text[close + 1] != u':')
                return {};
            port = parsePort(QStringView(text).sliced(close + 2));
        }
    } else if (text.count(u':') == 1) {
        const auto colon = text.indexOf(u':');
        literal = text.left(colon);
        port = parsePort(QStringView(text).sliced(colon + 1));
    }
    QHostAddress address;
    if (!port || !address.setAddress(literal) || !isUnicast(address))
        return {};
    // Accept canonical dotted decimal only. QHostAddress also accepts legacy IPv4 shorthand.
    if (isV4(address) && (bracketed || address.toString() != literal))
        return {};
    return Endpoint{address, *port};
}

QString formatEndpoint(const Endpoint &endpoint)
{
    const auto host = endpoint.address.toString();
    return isV4(endpoint.address) ? QStringLiteral("%1:%2").arg(host).arg(endpoint.port)
                                  : QStringLiteral("[%1]:%2").arg(host).arg(endpoint.port);
}

bool isOnLink(const QHostAddress &peer, const LanAddress &link)
{
    if (!isUnicast(peer) || peer.isLoopback() != link.address.isLoopback()
        || !matchesInterface(peer.scopeId(), link) || !isInLinkSubnet(peer, link))
        return false;
    if (isV4(peer) && link.prefixLength < 31) {
        const quint32 hostMask = std::numeric_limits<quint32>::max() >> link.prefixLength;
        const quint32 host = peer.toIPv4Address() & hostMask;
        if (host == 0 || host == hostMask)
            return false;
    }
    return true;
}

bool isAllowedPeer(const QHostAddress &peer, const LanAddress &link, NetworkScope scope)
{
    if (scope == NetworkScope::PrivateRouted && isSystemRouteLink(link))
        return peer.protocol() == link.address.protocol() && isPrivateAddress(peer)
               && !peer.isLinkLocal() && peer.scopeId().isEmpty();
    if (isOnLink(peer, link))
        return true;
    if (scope != NetworkScope::PrivateRouted || peer.protocol() != link.address.protocol()
        || link.prefixLength <= 0 || link.prefixLength > (isV4(peer) ? 32 : 128)
        || !matchesInterface(peer.scopeId(), link) || !matchesInterface(link.address.scopeId(), link))
        return false;
    const auto target = privateRange(peer), local = privateRange(link.address);
    // 同一子网内被拒的网络地址和广播地址不能借跨网段规则放行。
    return target != PrivateRange::None && target != PrivateRange::LinkLocal
           && local != PrivateRange::None && local != PrivateRange::LinkLocal
           && !unscoped(peer).isInSubnet(unscoped(link.address), link.prefixLength);
}

std::optional<LanAddress> selectLink(const QHostAddress &peer, const QList<LanAddress> &links, NetworkScope scope)
{
    std::optional<LanAddress> best;
    bool ambiguous = false;
    for (const auto &link : links) {
        if (!isOnLink(peer, link))
            continue;
        if (!best || link.prefixLength > best->prefixLength ||
            (link.prefixLength == best->prefixLength && link.medium > best->medium)) {
            best = link;
            ambiguous = false;
        } else if (best->prefixLength == link.prefixLength && best->medium == link.medium &&
                   best->interfaceIndex != link.interfaceIndex) {
            ambiguous = true;
        }
    }
    if (best)
        return ambiguous ? std::nullopt : best;
    const auto target = privateRange(peer);
    if (scope != NetworkScope::PrivateRouted || target == PrivateRange::None || target == PrivateRange::LinkLocal)
        return {};
    auto bestRank = std::tuple{-1, LanMedium::Unknown, 0};
    for (const auto &link : links) {
        if (isSystemRouteLink(link) || !isAllowedPeer(peer, link, scope)) {
            if (isV4(peer) && isV4(link.address) && link.prefixLength > 0
                && peer.isInSubnet(link.address, link.prefixLength))
                return {};
            continue;
        }
        const auto rank = routePreference(peer, target, link);
        if (rank > bestRank) {
            bestRank = rank;
            best = link;
            ambiguous = false;
        } else if (rank == bestRank) {
            if (link.interfaceIndex != best->interfaceIndex)
                ambiguous = true;
            else if (link.address.toString() < best->address.toString())
                best = link;
        }
    }
    return ambiguous ? std::nullopt : best;
}

LanAddress systemRouteLink(QAbstractSocket::NetworkLayerProtocol protocol)
{
    return {QHostAddress(protocol == QAbstractSocket::IPv6Protocol ? QHostAddress::AnyIPv6 : QHostAddress::AnyIPv4),
            0, 0, QStringLiteral("route"), false, LanMedium::Unknown};
}

bool isSystemRouteLink(const LanAddress &link)
{
    return link.interfaceIndex == 0 && (link.address == QHostAddress::AnyIPv4 || link.address == QHostAddress::AnyIPv6);
}

std::optional<LanAddress> selectOutboundLink(const QHostAddress &peer, const QList<LanAddress> &links,
                                             NetworkScope scope)
{
    bool matchedIPv4Subnet = false;
    for (const auto &link : links) {
        if (isOnLink(peer, link))
            return selectLink(peer, links, NetworkScope::DirectLinkOnly);
        if (isV4(peer) && isInLinkSubnet(peer, link))
            matchedIPv4Subnet = true;
    }
    // 拒绝直连 IPv4 子网中的网络地址和广播地址，避免交给系统路由。
    if (matchedIPv4Subnet)
        return {};
    if (!peer.scopeId().isEmpty())
        return selectLink(peer, links, scope);
    if (scope != NetworkScope::PrivateRouted)
        return {};
    const auto protocol = peer.protocol();
    const auto route = systemRouteLink(protocol);
    if (!isAllowedPeer(peer, route, scope))
        return {};
    const bool hasLocalLink = std::any_of(links.cbegin(), links.cend(), [protocol](const LanAddress &link) {
        return link.address.protocol() == protocol && !link.address.isLinkLocal() && !isSystemRouteLink(link);
    });
    return hasLocalLink ? std::optional(route) : std::nullopt;
}

QHostAddress socketAddress(QHostAddress address, const LanAddress &link)
{
    if (address.protocol() == QAbstractSocket::IPv6Protocol && address.isLinkLocal())
        address.setScopeId(QString::number(link.interfaceIndex));
    return address;
}

bool pinToLink(qintptr descriptor, const LanAddress &link, NetworkScope scope)
{
    const bool systemRoute = scope == NetworkScope::PrivateRouted && isSystemRouteLink(link);
    if (!systemRoute && !isAllowedBindAddress(link.address, scope))
        return false;
    const bool v4 = isV4(link.address);
#ifdef Q_OS_WIN
    const auto fd = static_cast<SOCKET>(descriptor);
#else
    const auto fd = static_cast<int>(descriptor);
#endif
    const int level = v4 ? IPPROTO_IP : IPPROTO_IPV6;
    const int hops = scope == NetworkScope::PrivateRouted ? 32 : 1;
    if (::setsockopt(fd, level, v4 ? IP_TTL : IPV6_UNICAST_HOPS,
                     reinterpret_cast<const char *>(&hops), sizeof(hops)) != 0)
        return false;
    if (systemRoute)
        return true;
#ifdef Q_OS_MACOS
    const unsigned int index = link.interfaceIndex;
    const int option = v4 ? IP_BOUND_IF : IPV6_BOUND_IF;
#elif defined(Q_OS_WIN)
    // Winsock expects the IPv4 interface index in network byte order and IPv6 in host byte order.
    const unsigned int index = v4 ? htonl(link.interfaceIndex) : link.interfaceIndex;
    const int option = v4 ? IP_UNICAST_IF : IPV6_UNICAST_IF;
#else
#error A unicast interface binding is required on this platform
#endif
    if (::setsockopt(fd, level, option, reinterpret_cast<const char *>(&index), sizeof(index)) == 0)
        return true;
    if (scope != NetworkScope::PrivateRouted)
        return false;
    if (link.pointToPoint)
        return true;
    // 部分虚拟适配器不支持接口选项。仅在套接字已绑定选定源地址时回退。
    sockaddr_storage local{};
#ifdef Q_OS_WIN
    int size = sizeof(local);
#else
    socklen_t size = sizeof(local);
#endif
    auto *address = reinterpret_cast<sockaddr *>(&local);
    if (::getsockname(fd, address, &size) != 0 || unscoped(QHostAddress(address)) != unscoped(link.address))
        return false;
    if (local.ss_family == AF_INET6 && link.address.isLinkLocal())
        return reinterpret_cast<const sockaddr_in6 *>(&local)->sin6_scope_id == link.interfaceIndex;
    return true;
}

bool bindLanClient(QTcpSocket &socket, const LanAddress &link, NetworkScope scope)
{
    socket.setProxy(QNetworkProxy::NoProxy);
    const bool systemRoute = scope == NetworkScope::PrivateRouted && isSystemRouteLink(link);
    if ((!systemRoute && !isAllowedBindAddress(link.address, scope)) || !socket.bind(socketAddress(link.address, link), 0))
        return false;
    if (pinToLink(socket.socketDescriptor(), link, scope))
        return true;
    socket.abort();
    return false;
}
} // namespace wwmm
