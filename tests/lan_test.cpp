#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#endif

#include "main_window.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QNetworkInterface>
#include <QNetworkProxy>
#include <QPushButton>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>
#include <algorithm>
#ifndef Q_OS_WIN
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

using namespace wwmm;

namespace {
LanAddress testLink(QHostAddress address = QHostAddress::LocalHost)
{
    for (const auto &iface : QNetworkInterface::allInterfaces()) {
        for (const auto &entry : iface.addressEntries()) {
            if (entry.ip() == address && iface.flags().testFlag(QNetworkInterface::IsLoopBack))
                return {address, entry.prefixLength(), static_cast<unsigned>(iface.index()), iface.name()};
        }
    }
    return {address, 0, 0, {}};
}

QList<LanAddress> loopback()
{
    return {testLink()};
}

QString target(const LanProbe &probe)
{
    const auto endpoint = probe.endpoints().first();
    return formatEndpoint({endpoint.link.address, endpoint.port});
}

int socketHopLimit(qintptr descriptor, bool v4)
{
    int hops = -1;
#ifdef Q_OS_WIN
    const auto fd = static_cast<SOCKET>(descriptor);
    int size = sizeof(hops);
#else
    const auto fd = static_cast<int>(descriptor);
    socklen_t size = sizeof(hops);
#endif
    if (::getsockopt(fd, v4 ? IPPROTO_IP : IPPROTO_IPV6, v4 ? IP_TTL : IPV6_UNICAST_HOPS,
                     reinterpret_cast<char *>(&hops), &size) != 0)
        return -1;
    return hops;
}
}

class LanTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QVERIFY(testLink().interfaceIndex > 0);
    }

    void endpoints_data()
    {
        QTest::addColumn<QString>("input");
        QTest::addColumn<QString>("expected");
        QTest::newRow("v4 default") << " 192.168.8.1 " << "192.168.8.1:52183";
        QTest::newRow("v4 explicit") << "10.0.1.2:65535" << "10.0.1.2:65535";
        QTest::newRow("v6 default") << "fd00::1" << "[fd00::1]:52183";
        QTest::newRow("v6 explicit") << "[fe80::a%4]:51001" << "[fe80::a%4]:51001";
        for (const char *bad : {"", "device.local", "https://10.0.0.10", "10.1", "0177.0.0.1",
                                "0.0.0.0", "224.0.0.1", "255.255.255.255", "::", "ff02::1",
                                "::ffff:10.0.0.1", "10.0.0.1:0", "10.0.0.1:65536", "10.0.0.1:+2",
                                "10.0.0.1:", "[10.0.0.1]:1", "[fd00::1]x", "[fd00::1"})
            QTest::newRow(*bad ? bad : "empty") << QString::fromLatin1(bad) << QString{};
    }

    void endpoints()
    {
        QFETCH(QString, input);
        QFETCH(QString, expected);
        const auto ep = parseEndpoint(input);
        QCOMPARE(ep ? formatEndpoint(*ep) : QString{}, expected);
    }

    void routePolicy()
    {
        const LanAddress a{QHostAddress("192.168.1.20"), 24, 4, "en0"};
        for (const char *bad : {"8.8.8.8", "192.168.2.1", "192.168.1.0", "192.168.1.255",
                                "127.0.0.1", "::ffff:192.168.1.1"})
            QVERIFY(!selectLink(QHostAddress(bad), {a}));
        const auto host = QHostAddress("192.168.1.42");
        QVERIFY(isOnLink(host, a));
        auto overlapping = a;
        overlapping.interfaceIndex = 8;
        QVERIFY(!selectLink(host, {a, overlapping}));
        overlapping.prefixLength = 25;
        QCOMPARE(selectLink(host, {a, overlapping})->interfaceIndex, 8u);
        const LanAddress pair{QHostAddress("10.0.0.0"), 31, 7, "pair"};
        QVERIFY(isOnLink(QHostAddress("10.0.0.1"), pair));
        const LanAddress global{QHostAddress("2001:db8:1::1"), 64, 4, "en0"};
        QVERIFY(isOnLink(QHostAddress("2001:db8:1::9"), global));
        QVERIFY(!isOnLink(QHostAddress("2001:db8:2::9"), global));
        const LanAddress v6a{QHostAddress("fe80::1"), 64, 4, "en0"};
        const LanAddress v6b{QHostAddress("fe80::2"), 64, 5, "en1"};
        QVERIFY(!selectLink(QHostAddress("fe80::10"), {v6a, v6b}));
        QCOMPARE(selectLink(QHostAddress("fe80::10%en1"), {v6a, v6b})->interfaceIndex, 5u);
        QCOMPARE(socketAddress(QHostAddress("fe80::10"), v6b).scopeId(), "5");
        QVERIFY(!selectLink(QHostAddress("fe80::10%99"), {v6a, v6b}));
        for (const auto &link : systemLanAddresses()) {
            QVERIFY(!link.address.isLoopback());
            QVERIFY(link.prefixLength > 0);
            QVERIFY(link.interfaceIndex > 0);
        }
    }

    void directLinkMediumPreference()
    {
        const LanAddress wifi{QHostAddress("192.168.0.20"), 23, 4, "en0", false, LanMedium::Wifi};
        const LanAddress ethernet{QHostAddress("192.168.1.20"), 23, 14, "en14", false, LanMedium::Ethernet};
        const LanAddress tunnel{QHostAddress("192.168.0.21"), 23, 2, "utun1", true, LanMedium::Tunnel};
        const QHostAddress peer("192.168.1.42");
        QCOMPARE(selectLink(peer, {wifi, ethernet, tunnel}), std::optional(ethernet));
        QCOMPARE(selectLink(peer, {ethernet, wifi}), std::optional(ethernet));
        QCOMPARE(selectLink(peer, {tunnel, wifi}), std::optional(wifi));

        auto secondWifi = wifi;
        secondWifi.interfaceIndex = 7;
        QVERIFY(!selectLink(peer, {wifi, secondWifi}));
        QCOMPARE(selectLink(peer, {wifi, secondWifi, ethernet}), std::optional(ethernet));
        auto secondEthernet = ethernet;
        secondEthernet.interfaceIndex = 15;
        QVERIFY(!selectLink(peer, {ethernet, wifi, secondEthernet}));

        auto narrower = wifi;
        narrower.address = QHostAddress("192.168.1.30");
        narrower.prefixLength = 24;
        QCOMPARE(selectLink(peer, {ethernet, narrower}), std::optional(narrower));
    }

    void lanAddressOrdering()
    {
        const LanAddress firstEth{QHostAddress("192.168.1.20"), 24, 5, "en5", false, LanMedium::Ethernet};
        const LanAddress secondEth{QHostAddress("192.168.1.3"), 24, 5, "en5", false, LanMedium::Ethernet};
        const LanAddress thirdEth{QHostAddress("192.168.1.2"), 24, 14, "en14", false, LanMedium::Ethernet};
        const LanAddress wifi{QHostAddress("192.168.1.4"), 24, 4, "en0", false, LanMedium::Wifi};
        const LanAddress tunnel{QHostAddress("100.64.1.8"), 32, 3, "utun1", true, LanMedium::Tunnel};
        const LanAddress unknown{QHostAddress("10.0.1.15"), 24, 2, "virtual"};
        const LanAddress ipv6{QHostAddress("fd00::20"), 64, 5, "en5", false, LanMedium::Ethernet};
        QList<LanAddress> links{ipv6, tunnel, thirdEth, unknown, secondEth, wifi, firstEth};
        std::sort(links.begin(), links.end(), preferLanAddress);
        QCOMPARE(links, (QList{firstEth, secondEth, thirdEth, wifi, tunnel, unknown, ipv6}));
        for (auto scope : {NetworkScope::DirectLinkOnly, NetworkScope::PrivateRouted}) {
            const auto current = systemLanAddresses(scope);
            QVERIFY(std::is_sorted(current.cbegin(), current.cend(), preferLanAddress));
        }
    }

    void wireFormat()
    {
        const QByteArray nonce = QByteArray::fromHex("00112233445566778899aabbccddeeff");
        const auto request = probeRequest(nonce);
        QCOMPARE(request.toHex(), "57574d4d0101000000112233445566778899aabbccddeeff");
        const auto reply = probeReply(request, DesktopOS::windows);
        QCOMPARE(reply.toHex(), "57574d4d0102020000112233445566778899aabbccddeeff");
        QCOMPARE(readProbeReply(reply, nonce).value(), DesktopOS::windows);
        QVERIFY(probeRequest("short").isEmpty());
        QVERIFY(probeReply(request + 'x', DesktopOS::macOS).isEmpty());
        QVERIFY(probeReply(reply, DesktopOS::macOS).isEmpty());
        QVERIFY(!readProbeReply(reply, QByteArray(probeNonceSize, 'x')));
        QVERIFY(!readProbeReply(reply.chopped(1), nonce));
        for (int offset : {0, 4, 5, 6, 7}) {
            auto changed = reply;
            changed[offset] = '\x7f';
            QVERIFY(!readProbeReply(changed, nonce));
        }
    }

    void endpointNegotiationWire()
    {
        const auto request = endpointProbeRequest();
        const auto nonce = request.last(probeNonceSize);
        QCOMPARE(request.size(), probeMessageSize);
        const EndpointInfo offer{DesktopOS::windows, 19, QByteArray(32, 'k')};
        const auto plain = probeRequest(QByteArray(probeNonceSize, 'x'));
        QCOMPARE(endpointProbeReply(plain, offer), probeReply(plain, offer.os));
        const auto legacy = readEndpointInfo(probeReply(request, offer.os), nonce);
        QVERIFY(legacy && legacy->desktopVersion == 0 && legacy->pairingIdentity.isEmpty());
        QCOMPARE(legacy->os, offer.os);
        const auto wire = endpointProbeReply(request, offer);
        const auto modern = readEndpointInfo(wire, nonce);
        QVERIFY(modern);
        QCOMPARE(modern->os, offer.os);
        QCOMPARE(modern->desktopVersion, offer.desktopVersion);
        QCOMPARE(modern->pairingIdentity, offer.pairingIdentity);
        const auto closed = readEndpointInfo(endpointProbeReply(request, {offer.os, 19, {}}), nonce);
        QVERIFY(closed && closed->desktopVersion == 19 && closed->pairingIdentity.isEmpty());
        auto wrongNonce = nonce;
        wrongNonce.back() ^= 1;
        QVERIFY(!readEndpointInfo(wire, wrongNonce));
        QVERIFY(!readEndpointInfo(wire.chopped(1), nonce));
        QVERIFY(!readEndpointInfo(wire + 'x', nonce));
        auto bad = wire;
        bad[7] = 2;
        QVERIFY(!readEndpointInfo(bad.first(probeMessageSize + 2), nonce));
    }

    void tunnelInterfaces()
    {
        using Interface = QNetworkInterface;
        for (const char *name : {"et_0", "easytier0", "EASYTIER1", "ET_1", "ZT0", "TAP0", "utun2", "tun0", "wg0"})
            QVERIFY2(isTunnelInterface({}, Interface::Ethernet, QString::fromLatin1(name), {}), name);
        for (const char *label : {"EasyTier Adapter", "wintun Userspace Tunnel", "ZeroTier One", "TAILSCALE Tunnel",
                                  "WWMM WireGuard", "OpenVPN TAP Adapter"})
            QVERIFY2(isTunnelInterface({}, Interface::Unknown, QStringLiteral("adapter"), QString::fromLatin1(label)), label);
        QVERIFY(isTunnelInterface(Interface::IsPointToPoint, Interface::Unknown, {}, {}));
        QVERIFY(isTunnelInterface({}, Interface::Ppp, {}, {}));
        QVERIFY(isTunnelInterface({}, Interface::Slip, {}, {}));
        QVERIFY(!isTunnelInterface(Interface::IsUp, Interface::Ethernet, "en0", "Ethernet"));
        QVERIFY(!isTunnelInterface(Interface::IsRunning, Interface::Wifi, "wlan0", "Wi-Fi"));
    }

    void privateRoutedPolicy()
    {
        const auto routed = NetworkScope::PrivateRouted;
        for (const char *ip : {"10.0.0.1", "10.255.255.254", "172.16.0.1", "172.31.255.254",
                               "192.168.0.1", "192.168.255.254", "100.64.0.1", "100.127.255.254",
                               "169.254.1.2", "fc00::1", "fdff::1", "fe80::1", "febf::1"})
            QVERIFY2(isPrivateAddress(QHostAddress(ip)), ip);
        for (const char *ip : {"8.8.8.8", "203.0.113.1", "172.15.255.255", "172.32.0.1", "100.63.255.255",
                               "100.128.0.1", "192.169.0.1", "169.255.0.1", "224.0.0.1", "255.255.255.255",
                               "127.0.0.1", "0.0.0.0", "::", "::1", "2001:db8::1", "fec0::1", "ff02::1",
                               "::ffff:192.168.1.1", "::ffff:100.64.0.1", "::ffff:127.0.0.1"})
            QVERIFY2(!isPrivateAddress(QHostAddress(ip)), ip);
        QVERIFY(!isPrivateAddress({}));
        const LanAddress lan{QHostAddress("192.168.1.20"), 24, 4, "en0"};
        const LanAddress vpn{QHostAddress("100.100.2.8"), 32, 8, "utun2", true};
        const LanAddress wireguard{QHostAddress("10.10.10.1"), 32, 9, "wg0", true};
        const LanAddress autoIp{QHostAddress("169.254.20.4"), 24, 4, "en0"};
        for (const char *ip : {"10.0.2.30", "100.64.1.2"}) {
            const QHostAddress peer(ip);
            QVERIFY(!isAllowedPeer(peer, lan));
            QVERIFY(!selectLink(peer, {lan}));
            QVERIFY(isAllowedPeer(peer, lan, routed));
            QCOMPARE(selectLink(peer, {lan}, routed), std::optional(lan));
            QVERIFY(!isAllowedPeer(peer, autoIp, routed));
        }
        for (const char *ip : {"8.8.8.8", "203.0.113.9", "169.254.30.4", "192.168.1.0", "192.168.1.255",
                               "127.0.0.1", "::ffff:192.168.1.1", "fd00::2"}) {
            QVERIFY2(!isAllowedPeer(QHostAddress(ip), lan, routed), ip);
            QVERIFY2(!selectLink(QHostAddress(ip), {lan, vpn}, routed), ip);
        }
        QVERIFY(isAllowedPeer(QHostAddress("169.254.20.9"), autoIp, routed));
        QVERIFY(!isAllowedPeer(QHostAddress("169.254.30.9"), autoIp, routed));
        QCOMPARE(selectLink(QHostAddress("100.64.1.2"), {lan, wireguard, vpn}, routed), std::optional(vpn));
        QCOMPARE(selectLink(QHostAddress("100.64.1.2"), {lan, wireguard}, routed), std::optional(wireguard));
        QCOMPARE(selectLink(QHostAddress("10.0.2.30"), {wireguard, vpn, lan}, routed), std::optional(lan));
        const LanAddress direct{QHostAddress("100.64.1.1"), 24, 3, "en1"};
        QCOMPARE(selectLink(QHostAddress("100.64.1.2"), {vpn, direct}, routed), std::optional(direct));
        auto other = lan;
        other.interfaceIndex = 5;
        QVERIFY(!selectLink(QHostAddress("192.168.1.42"), {lan, other, vpn}, routed));
        QVERIFY(!selectLink(QHostAddress("10.0.2.30"), {lan, other}, routed));
        QVERIFY(!selectLink(QHostAddress("10.0.2.30"), {other, lan}, routed));

        auto ethernet = lan;
        ethernet.medium = LanMedium::Ethernet;
        const LanAddress wifi{QHostAddress("10.0.1.20"), 24, 2, "en1", false, LanMedium::Wifi};
        const QHostAddress routedPeer("10.0.2.30");
        QVERIFY(!selectLink(routedPeer, {wifi, ethernet}));
        QCOMPARE(selectLink(routedPeer, {wifi, ethernet}, routed), std::optional(ethernet));
        QCOMPARE(selectLink(routedPeer, {ethernet, wifi}, routed), std::optional(ethernet));
        auto tunnel = vpn;
        tunnel.medium = LanMedium::Tunnel;
        QCOMPARE(selectLink(QHostAddress("100.64.1.2"), {ethernet, wifi, tunnel}, routed), std::optional(tunnel));

        const LanAddress ula{QHostAddress("fd11:22::1"), 64, 4, "en0"};
        const LanAddress tail{QHostAddress("fd7a:115c:a1e0::5"), 128, 8, "utun2", true};
        const LanAddress local6{QHostAddress("fe80::1"), 64, 4, "en0"};
        const QHostAddress target6("fd7a:115c:a1e0:4::9");
        QVERIFY(!isAllowedPeer(target6, ula));
        QVERIFY(isAllowedPeer(target6, ula, routed));
        QVERIFY(!isAllowedPeer(target6, local6, routed));
        QVERIFY(!isAllowedPeer(QHostAddress("fe80::2"), ula, routed));
        QVERIFY(!isAllowedPeer(QHostAddress("fe80:1::9"), local6, routed));
        QVERIFY(isAllowedPeer(QHostAddress("fe80::2%en0"), local6, routed));
        QCOMPARE(selectLink(target6, {ula, local6, tail}, routed), std::optional(tail));
        QCOMPARE(selectLink(QHostAddress("fd11:22::2"), {tail, ula}, routed), std::optional(ula));
        QVERIFY(!isAllowedPeer(QHostAddress("fd11:33::2%en1"), ula, routed));
        auto scoped = ula;
        scoped.address.setScopeId("en0");
        QVERIFY(isAllowedPeer(QHostAddress("fd11:33::2%en0"), scoped, routed));
        QVERIFY(!isAllowedPeer(QHostAddress("fd11:33::2%utun2"), scoped, routed));
        for (const auto &link : systemLanAddresses(routed))
            QVERIFY(isPrivateAddress(link.address));
        LanProbe probe([lan, vpn] { return QList<LanAddress>{lan, vpn, {QHostAddress("203.0.113.1"), 24, 6, "en3"}}; });
        QSignalSpy changes(&probe, &LanProbe::scopeChanged), refreshes(&probe, &LanProbe::networkRefreshed);
        QCOMPARE(probe.scope(), NetworkScope::DirectLinkOnly);
        probe.setScope(routed);
        probe.setScope(routed);
        QCOMPARE(probe.links(), QList<LanAddress>({lan, vpn}));
        QCOMPARE(changes.size(), 1);
        QCOMPARE(refreshes.size(), 1);
    }

    void outboundLinkPolicy()
    {
        constexpr auto routed = NetworkScope::PrivateRouted;
        const LanAddress ethernet{QHostAddress("192.168.1.10"), 24, 4, "en0", false, LanMedium::Ethernet};
        const LanAddress wifi{QHostAddress("192.168.1.20"), 24, 5, "en1", false, LanMedium::Wifi};
        const LanAddress secondEthernet{QHostAddress("192.168.1.30"), 24, 6, "en2", false, LanMedium::Ethernet};
        const LanAddress otherSubnet{QHostAddress("10.0.0.10"), 24, 7, "en3", false, LanMedium::Ethernet};
        const QHostAddress directPeer("192.168.1.42"), routedPeer("10.1.0.42");
        const auto route4 = systemRouteLink(QAbstractSocket::IPv4Protocol);
        const auto route6 = systemRouteLink(QAbstractSocket::IPv6Protocol);

        QCOMPARE(selectOutboundLink(directPeer, {wifi, ethernet}), std::optional(ethernet));
        QCOMPARE(selectOutboundLink(directPeer, {wifi, ethernet}, routed), std::optional(ethernet));
        QVERIFY(!selectOutboundLink(directPeer, {ethernet, secondEthernet, otherSubnet}, routed));
        for (const char *ip : {"192.168.1.0", "192.168.1.255"})
            QVERIFY(!selectOutboundLink(QHostAddress(ip), {otherSubnet, ethernet}, routed));
        const LanAddress pointToPoint{QHostAddress("10.0.1.0"), 31, 8, "utun2", true, LanMedium::Tunnel};
        QCOMPARE(selectOutboundLink(QHostAddress("10.0.1.1"), {pointToPoint}, routed), std::optional(pointToPoint));

        QVERIFY(!selectOutboundLink(routedPeer, {wifi, ethernet}));
        QCOMPARE(selectOutboundLink(routedPeer, {wifi, ethernet, secondEthernet, otherSubnet}, routed), std::optional(route4));
        QVERIFY(!selectOutboundLink(routedPeer, {}, routed));
        QVERIFY(!selectOutboundLink(routedPeer, {route4}, routed));
        QVERIFY(!selectLink(routedPeer, {route4}, routed));
        const LanAddress autoIp{QHostAddress("169.254.10.10"), 24, 4, "en0"};
        QVERIFY(!selectOutboundLink(routedPeer, {autoIp}, routed));
        for (const char *ip : {"8.8.8.8", "169.254.1.2", "127.0.0.1", "::ffff:10.1.0.42"}) {
            QVERIFY2(!selectOutboundLink(QHostAddress(ip), {ethernet, otherSubnet}, routed), ip);
            QVERIFY2(!isAllowedPeer(QHostAddress(ip), route4, routed), ip);
        }
        QVERIFY(isAllowedPeer(routedPeer, route4, routed));
        QVERIFY(!isAllowedPeer(routedPeer, route4));

        const LanAddress ula{QHostAddress("fd11:22::1"), 64, 4, "en0"};
        const LanAddress otherUla{QHostAddress("fd11:33::1"), 64, 5, "en1"};
        const LanAddress linkLocal{QHostAddress("fe80::1"), 64, 4, "en0"};
        const QHostAddress routedPeer6("fd11:33::2"), scopedPeer6("fd11:33::2%en0");
        QCOMPARE(selectOutboundLink(routedPeer6, {ula, linkLocal}, routed), std::optional(route6));
        QCOMPARE(selectOutboundLink(scopedPeer6, {otherUla, ula}, routed), std::optional(ula));
        QVERIFY(!selectOutboundLink(scopedPeer6, {otherUla}, routed));
        QVERIFY(!selectOutboundLink(routedPeer6, {linkLocal, ethernet}, routed));
        QVERIFY(!selectOutboundLink(QHostAddress("fe80:1::2"), {ula, linkLocal}, routed));
        QVERIFY(isAllowedPeer(routedPeer6, route6, routed));
        for (const char *ip : {"fd11:33::2%en0", "fe80::2", "2001:db8::1", "::1", "::ffff:10.1.0.42"})
            QVERIFY2(!isAllowedPeer(QHostAddress(ip), route6, routed), ip);
    }

    void systemRouteAvailability()
    {
        const auto v4 = systemRouteLink(QAbstractSocket::IPv4Protocol);
        const auto v6 = systemRouteLink(QAbstractSocket::IPv6Protocol);
        QCOMPARE(v4.address, QHostAddress(QHostAddress::AnyIPv4));
        QCOMPARE(v6.address, QHostAddress(QHostAddress::AnyIPv6));
        const LanAddress lan{QHostAddress("192.168.1.10"), 24, 4, "en0"};
        const LanAddress ula{QHostAddress("fd11:33::1"), 64, 4, "en0"};
        const LanAddress linkLocal{QHostAddress("fe80::1"), 64, 4, "en0"};
        QList<LanAddress> links{lan, ula, linkLocal, v4, v6};
        LanProbe probe([&links] { return links; });
        for (const auto &link : {v4, v6}) {
            QVERIFY(isSystemRouteLink(link));
            QVERIFY(!isAllowedBindAddress(link.address, NetworkScope::PrivateRouted));
            QVERIFY(!probe.hasLink(link));
        }
        QVERIFY(!isSystemRouteLink(lan));
        probe.setScope(NetworkScope::PrivateRouted);
        QCOMPARE(probe.links(), QList<LanAddress>({lan, ula, linkLocal}));
        QVERIFY(probe.hasLink(lan));
        QVERIFY(probe.hasLink(v4));
        QVERIFY(probe.hasLink(v6));
        links = {linkLocal, v4, v6};
        QVERIFY(!probe.hasLink(lan));
        QVERIFY(!probe.hasLink(v4));
        QVERIFY(!probe.hasLink(v6));
    }

    void directions_data()
    {
        QTest::addColumn<DesktopOS>("from");
        QTest::addColumn<DesktopOS>("to");
        QTest::newRow("mac-win") << DesktopOS::macOS << DesktopOS::windows;
        QTest::newRow("win-mac") << DesktopOS::windows << DesktopOS::macOS;
        QTest::newRow("mac-mac") << DesktopOS::macOS << DesktopOS::macOS;
        QTest::newRow("win-win") << DesktopOS::windows << DesktopOS::windows;
    }

    void unicastHopLimits_data()
    {
        QTest::addColumn<bool>("v4");
        QTest::newRow("IPv4") << true;
        QTest::newRow("IPv6") << false;
    }

    void unicastHopLimits()
    {
        QFETCH(bool, v4);
        const auto link = testLink(v4 ? QHostAddress::LocalHost : QHostAddress::LocalHostIPv6);
        if (!link.interfaceIndex)
            QSKIP("本机未启用该协议族的回环接口");
#ifdef Q_OS_WIN
        WSADATA data{};
        QCOMPARE(WSAStartup(MAKEWORD(2, 2), &data), 0);
        const auto cleanup = qScopeGuard([] { WSACleanup(); });
#endif
        const auto fd = ::socket(v4 ? AF_INET : AF_INET6, SOCK_STREAM, IPPROTO_TCP);
#ifdef Q_OS_WIN
        QVERIFY(fd != INVALID_SOCKET);
        const auto closeSocket = qScopeGuard([fd] { closesocket(fd); });
#else
        QVERIFY(fd >= 0);
        const auto closeSocket = qScopeGuard([fd] { ::close(fd); });
#endif
        for (auto scope : {NetworkScope::DirectLinkOnly, NetworkScope::PrivateRouted, NetworkScope::DirectLinkOnly}) {
            QVERIFY(pinToLink(static_cast<qintptr>(fd), link, scope));
            int hops = 0;
#ifdef Q_OS_WIN
            int size = sizeof(hops);
#else
            socklen_t size = sizeof(hops);
#endif
            QCOMPARE(::getsockopt(fd, v4 ? IPPROTO_IP : IPPROTO_IPV6, v4 ? IP_TTL : IPV6_UNICAST_HOPS,
                                  reinterpret_cast<char *>(&hops), &size), 0);
            QCOMPARE(hops, scope == NetworkScope::PrivateRouted ? 32 : 1);
        }
    }

    void systemRouteHopLimit_data() { unicastHopLimits_data(); }

    void systemRouteHopLimit()
    {
        QFETCH(bool, v4);
        if (!testLink(v4 ? QHostAddress::LocalHost : QHostAddress::LocalHostIPv6).interfaceIndex)
            QSKIP("本机未启用该协议族的回环接口");
#ifdef Q_OS_WIN
        WSADATA data{};
        QCOMPARE(WSAStartup(MAKEWORD(2, 2), &data), 0);
        const auto cleanup = qScopeGuard([] { WSACleanup(); });
#endif
        const auto fd = ::socket(v4 ? AF_INET : AF_INET6, SOCK_STREAM, IPPROTO_TCP);
#ifdef Q_OS_WIN
        QVERIFY(fd != INVALID_SOCKET);
        const auto closeSocket = qScopeGuard([fd] { closesocket(fd); });
#else
        QVERIFY(fd >= 0);
        const auto closeSocket = qScopeGuard([fd] { ::close(fd); });
#endif
        const auto route = systemRouteLink(v4 ? QAbstractSocket::IPv4Protocol : QAbstractSocket::IPv6Protocol);
        QVERIFY(!pinToLink(static_cast<qintptr>(fd), route));
        QVERIFY(pinToLink(static_cast<qintptr>(fd), route, NetworkScope::PrivateRouted));
        QCOMPARE(socketHopLimit(static_cast<qintptr>(fd), v4), 32);
    }

    void systemRouteClientConnection_data() { unicastHopLimits_data(); }

    void systemRouteClientConnection()
    {
        QFETCH(bool, v4);
        const QHostAddress loop(v4 ? QHostAddress::LocalHost : QHostAddress::LocalHostIPv6);
        if (!testLink(loop).interfaceIndex)
            QSKIP("本机未启用该协议族的回环接口");
        const auto route = systemRouteLink(loop.protocol());
        QTcpServer server;
        server.setProxy(QNetworkProxy::NoProxy);
        QVERIFY2(server.listen(loop, 0), qPrintable(server.errorString()));
        QTcpSocket socket;
        QVERIFY(!bindLanClient(socket, route));
        QVERIFY2(bindLanClient(socket, route, NetworkScope::PrivateRouted), qPrintable(socket.errorString()));
        QCOMPARE(socket.localAddress(), route.address);
        QCOMPARE(socket.proxy().type(), QNetworkProxy::NoProxy);
        QCOMPARE(socketHopLimit(socket.socketDescriptor(), v4), 32);
        socket.connectToHost(loop, server.serverPort());
        QVERIFY2(socket.waitForConnected(1000), qPrintable(socket.errorString()));
        QTRY_VERIFY(server.hasPendingConnections());
        QCOMPARE(socket.localAddress(), loop);
        QCOMPARE(socketHopLimit(socket.socketDescriptor(), v4), 32);
    }

    void directions()
    {
        QFETCH(DesktopOS, from);
        QFETCH(DesktopOS, to);
        LanProbe first(loopback, 0, from), second(loopback, 0, to);
        first.setReceiving(true);
        second.setReceiving(true);
        QCOMPARE(first.endpoints().size(), 1);
        QCOMPARE(second.endpoints().size(), 1);
        QSignalSpy result(&first, &LanProbe::checkSucceeded), received(&second, &LanProbe::received);
        QSignalSpy reverse(&second, &LanProbe::checkSucceeded);
        first.check(target(second));
        second.check(target(first));
        QTRY_COMPARE(result.size(), 1);
        QTRY_COMPARE(reverse.size(), 1);
        QCOMPARE(received.size(), 1);
        QCOMPARE(result.first()[0].value<DesktopOS>(), to);
        QCOMPARE(reverse.first()[0].value<DesktopOS>(), from);
        QVERIFY(result.first()[1].toLongLong() >= 0);
        QVERIFY(!first.busy());
    }

    void ipv6Socket()
    {
        const auto v6 = testLink(QHostAddress::LocalHostIPv6);
        if (!v6.interfaceIndex)
            QSKIP("System has no IPv6 loopback address");
        auto networks = [v6] { return QList<LanAddress>{v6}; };
        LanProbe server(networks, 0), client(networks, 0);
        server.setReceiving(true);
        QCOMPARE(server.endpoints().size(), 1);
        QSignalSpy success(&client, &LanProbe::checkSucceeded);
        client.check(target(server));
        QTRY_COMPARE(success.size(), 1);
    }

    void listenersAndFragments()
    {
        LanProbe service(loopback, 0), client(loopback, 0);
        service.setReceiving(true);
        QCOMPARE(service.endpoints().size(), 1);
        const auto dest = target(service);
        const auto ep = parseEndpoint(dest).value();
        LanProbe second(loopback, ep.port);
        second.setReceiving(true);
        QCOMPARE(second.endpoints().size(), 1);
        QVERIFY(target(second) != dest);
        QSignalSpy received(&service, &LanProbe::received);
        QTcpSocket raw;
        raw.setProxy(QNetworkProxy::NoProxy);
        raw.connectToHost(ep.address, ep.port);
        QTRY_COMPARE(raw.state(), QAbstractSocket::ConnectedState);
        const auto nonce = QByteArray(probeNonceSize, 'f');
        const auto packet = probeRequest(nonce);
        raw.write(packet.first(6));
        raw.flush();
        QTest::qWait(20);
        QCOMPARE(received.size(), 0);
        raw.write(packet.sliced(6));
        QTRY_VERIFY(raw.bytesAvailable() >= probeMessageSize);
        QVERIFY(readProbeReply(raw.readAll(), nonce));
        QCOMPARE(received.size(), 1);

        QTcpSocket invalid;
        invalid.setProxy(QNetworkProxy::NoProxy);
        invalid.connectToHost(ep.address, ep.port);
        QTRY_COMPARE(invalid.state(), QAbstractSocket::ConnectedState);
        invalid.write(QByteArray(probeMessageSize, 'x'));
        QTRY_COMPARE(invalid.state(), QAbstractSocket::UnconnectedState);
        QCOMPARE(invalid.bytesAvailable(), 0);
        QCOMPARE(received.size(), 1);

        service.setReceiving(false);
        QVERIFY(service.endpoints().isEmpty());
        QSignalSpy failed(&client, &LanProbe::checkFailed), success(&service, &LanProbe::checkSucceeded);
        client.check(dest);
        QTRY_COMPARE(failed.size(), 1);
        service.check(target(second));
        QTRY_COMPARE(success.size(), 1);
    }

    void failedAttemptsAndRetry()
    {
        auto links = loopback();
        LanProbe client([&links] { return links; }, 0);
        QTcpServer fake;
        fake.setProxy(QNetworkProxy::NoProxy);
        QVERIFY(fake.listen(QHostAddress::LocalHost, 0));
        const auto dest = formatEndpoint({QHostAddress::LocalHost, fake.serverPort()});
        QSignalSpy failed(&client, &LanProbe::checkFailed), success(&client, &LanProbe::checkSucceeded);
        client.check("outside.example");
        client.check("192.0.2.1:12345");
        QCOMPARE(failed.size(), 2);
        QVERIFY(!fake.hasPendingConnections());
        client.check(dest);
        QTRY_VERIFY(fake.hasPendingConnections());
        auto *wrong = fake.nextPendingConnection();
        QTRY_VERIFY(wrong->bytesAvailable() == probeMessageSize);
        auto replay = probeReply(wrong->readAll(), localOS());
        replay[8] ^= 1;
        wrong->write(replay);
        QTRY_COMPARE(failed.size(), 3);
        QCOMPARE(success.size(), 0);

        client.check(dest);
        QTRY_VERIFY(fake.hasPendingConnections());
        auto *cancelled = fake.nextPendingConnection();
        QTRY_VERIFY(cancelled->bytesAvailable() == probeMessageSize);
        client.cancel();
        QCOMPARE(failed.size(), 4);
        client.check(dest);
        QTRY_VERIFY(fake.hasPendingConnections());
        fake.nextPendingConnection();
        QTRY_COMPARE_WITH_TIMEOUT(failed.size(), 5, 5000);
        QVERIFY(failed.last().first().toString().contains("超时"));
        client.check(dest);
        links.clear();
        client.refresh();
        QCOMPARE(failed.size(), 6);
        QVERIFY(!client.busy());
        links = loopback();
        LanProbe healthy(loopback, 0);
        healthy.setReceiving(true);
        QVERIFY(!healthy.endpoints().isEmpty());
        client.check(target(healthy));
        QTRY_COMPARE(success.size(), 1);
        QCOMPARE(failed.size(), 6);
    }

    void replyInFragments()
    {
        QTcpServer server;
        server.setProxy(QNetworkProxy::NoProxy);
        QVERIFY(server.listen(QHostAddress::LocalHost, 0));
        LanProbe client(loopback, 0);
        QSignalSpy result(&client, &LanProbe::checkSucceeded);
        client.check(formatEndpoint({QHostAddress::LocalHost, server.serverPort()}));
        QTRY_VERIFY(server.hasPendingConnections());
        auto *socket = server.nextPendingConnection();
        QTRY_COMPARE(socket->bytesAvailable(), probeMessageSize);
        const auto reply = probeReply(socket->readAll(), DesktopOS::windows);
        socket->write(reply.first(8));
        socket->flush();
        QTest::qWait(20);
        QVERIFY(client.busy());
        QVERIFY(result.isEmpty());
        socket->write(reply.sliced(8));
        QTRY_COMPARE(result.size(), 1);
        QVERIFY(!client.busy());
    }

    void networkChangeClosesListenerAndPartialRequest()
    {
        auto links = loopback();
        LanProbe service([&links] { return links; }, 0);
        service.setReceiving(true);
        QCOMPARE(service.endpoints().size(), 1);
        const auto ep = parseEndpoint(target(service)).value();
        QSignalSpy received(&service, &LanProbe::received);
        QTcpSocket socket;
        socket.setProxy(QNetworkProxy::NoProxy);
        socket.connectToHost(ep.address, ep.port);
        QTRY_COMPARE(socket.state(), QAbstractSocket::ConnectedState);
        socket.write("WWMM");
        socket.flush();
        QTest::qWait(20);
        links.clear();
        service.refresh();
        QTRY_COMPARE(socket.state(), QAbstractSocket::UnconnectedState);
        QVERIFY(service.endpoints().isEmpty());
        QVERIFY(received.isEmpty());
        links = loopback();
        service.refresh();
        QCOMPARE(service.endpoints().size(), 1);
    }

    void sharedWindow()
    {
        LanProbe remote(loopback, 0, DesktopOS::windows), local(loopback, 0, DesktopOS::macOS);
        remote.setReceiving(true);
        local.setReceiving(true);
        MainWindow a(local), b(remote);
        a.show();
        b.show();
        auto *toggle = b.findChild<QCheckBox *>("receiveToggle");
        auto *address = b.findChild<QComboBox *>();
        auto *copy = b.findChild<QPushButton *>("copyAddress");
        auto *peer = a.findChild<QLineEdit *>("peerAddress");
        auto *button = a.findChild<QPushButton *>("checkButton");
        auto *status = a.findChild<QLabel *>("status");
        QVERIFY(toggle && address && copy && peer && button && status);
        QCOMPARE(address->count(), 1);
        QVERIFY(!button->isEnabled());
        QTest::mouseClick(copy, Qt::LeftButton);
        peer->paste();
        QCOMPARE(peer->text(), target(remote));
        QTest::keyClick(peer, Qt::Key_Return);
        QTRY_VERIFY(status->text().contains("Windows"));
        QTest::mouseClick(toggle, Qt::LeftButton, Qt::NoModifier, QPoint(8, toggle->height() / 2));
        QVERIFY(!remote.receiving());
        QCOMPARE(address->count(), 0);
        QVERIFY(!copy->isEnabled());
        QTest::mouseClick(button, Qt::LeftButton);
        const auto failed = [&] {
#ifdef Q_OS_WIN
            // Windows 可能在检测截止后才报告关闭端口的连接拒绝。
            if (status->text() == QStringLiteral("检测超时，请检查对方是否在线以及系统是否允许局域网连接。"))
                return true;
#endif
            return status->text().contains("拒绝") || status->text().contains("失败");
        };
        QTRY_VERIFY2(failed(), qPrintable(status->text()));
    }
};

QTEST_MAIN(LanTest)
#include "lan_test.moc"
