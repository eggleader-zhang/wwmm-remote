#include "lan_probe.h"

#include <QNetworkProxy>
#include <QMetaMethod>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QUuid>
#include <algorithm>
#include <utility>

namespace wwmm {
namespace {
constexpr int timeoutMs = 3000;
constexpr int maxInbound = 16;
// 第七字节的高四位不是 UUID v4 的版本号，普通检测生成的随机数不会带上此标记。
constexpr QByteArrayView endpointTag("WWMMep01");
constexpr quint8 desktopVersion = 23;
constexpr int maxInfoSize = probeMessageSize + 1 + 32;

bool isEndpointExtensionSize(int size)
{
    return size == 0 || size == 1 || size == maxInfoSize - probeMessageSize;
}
}

QByteArray endpointProbeRequest()
{
    auto nonce = QUuid::createUuid().toRfc4122();
    std::copy(endpointTag.begin(), endpointTag.end(), nonce.begin());
    return probeRequest(nonce);
}

QByteArray endpointProbeReply(const QByteArray &request, const EndpointInfo &info)
{
    auto reply = probeReply(request, info.os);
    if (reply.isEmpty() || !QByteArrayView(request).last(probeNonceSize).startsWith(endpointTag))
        return reply;
    // 只有显式查询才扩展响应。旧服务端回送原随机数和零长度扩展。
    reply.append(char(info.desktopVersion));
    if (info.pairingIdentity.size() == 32)
        reply.append(info.pairingIdentity);
    reply[7] = char(reply.size() - probeMessageSize);
    return reply;
}

std::optional<EndpointInfo> readEndpointInfo(const QByteArray &reply, const QByteArray &nonce)
{
    if (reply.size() < probeMessageSize || !QByteArrayView(nonce).startsWith(endpointTag))
        return {};
    const int extra = quint8(reply[7]);
    if (reply.size() != probeMessageSize + extra || !isEndpointExtensionSize(extra))
        return {};
    auto header = reply.first(probeMessageSize);
    header[7] = 0;
    const auto os = readProbeReply(header, nonce);
    if (!os)
        return {};
    const auto version = extra ? quint8(reply[probeMessageSize]) : quint8(0);
    return EndpointInfo{*os, version, extra == 33 ? reply.last(32) : QByteArray{}};
}

QString EndpointQueryFailure::message() const
{
    switch (error) {
    case EndpointQueryError::Refused:
        return LanProbe::tr("对方拒绝连接，请核对地址和端口，并确认对方已开启接收。");
    case EndpointQueryError::Timeout:
        return LanProbe::tr("连接或等待对方响应超时，请确认对方在线并检查网络。");
    case EndpointQueryError::NetworkError:
        return LanProbe::tr("探测连接失败（%1）。").arg(detail);
    case EndpointQueryError::InvalidReply:
        return LanProbe::tr("对方未返回有效的 WWMM Remote 响应，请核对地址和端口。");
    }
    return {};
}

LanProbe::LanProbe(NetworkProvider networks, quint16 port, DesktopOS os, QObject *parent)
    : QObject(parent), networks_(std::move(networks)), preferredPort_(port), os_(os)
{
    auto *watch = new QTimer(this);
    watch->setInterval(5000);
    watch->setTimerType(Qt::VeryCoarseTimer);
    connect(watch, &QTimer::timeout, this, &LanProbe::refresh);
    watch->start();
}

LanProbe::~LanProbe()
{
    if (outgoing_) {
        outgoing_->disconnect(this);
        outgoing_->abort();
    }
    for (auto *socket : inbound_.keys())
        closeInbound(socket);
    for (const auto &listener : std::as_const(listeners_))
        listener.server->close();
}

QList<LocalEndpoint> LanProbe::endpoints() const
{
    QList<LocalEndpoint> result;
    for (const auto &listener : listeners_)
        result.append({listener.link, listener.server->serverPort()});
    return result;
}

QList<LanAddress> LanProbe::links() const
{
    if (!networks_)
        return systemLanAddresses(scope_);
    auto result = networks_();
    result.removeIf([this](const LanAddress &link) { return !isAllowedBindAddress(link.address, scope_); });
    return result;
}

bool LanProbe::hasLink(const LanAddress &link) const
{
    if (!isSystemRouteLink(link))
        return links().contains(link);
    if (scope_ != NetworkScope::PrivateRouted)
        return false;
    const auto current = links();
    return std::any_of(current.cbegin(), current.cend(), [protocol = link.address.protocol()](const LanAddress &local) {
        return local.address.protocol() == protocol && !local.address.isLinkLocal();
    });
}

void LanProbe::setScope(NetworkScope scope)
{
    if (scope == scope_)
        return;
    scope_ = scope;
    if (busy())
        fail(tr("网络范围已改变，请重新检测。"));
    for (auto *socket : inbound_.keys())
        closeInbound(socket);
    refresh();
    emit scopeChanged(scope);
}

void LanProbe::setReceiving(bool enabled)
{
    if (receiving_ == enabled)
        return;
    receiving_ = enabled;
    refresh();
    emit receivingChanged(enabled);
}

void LanProbe::refresh()
{
    if (!receiving_ && listeners_.isEmpty() && listenIssue_.isEmpty() && !busy() &&
        !isSignalConnected(QMetaMethod::fromSignal(&LanProbe::networkRefreshed)))
        return;
    const auto links = this->links();
    if (outgoingLink_ && !hasLink(*outgoingLink_))
        fail(tr("本机网络已改变，请重新检测。"));
    const auto previous = endpoints();
    const auto previousIssue = listenIssue_;
    for (auto *socket : inbound_.keys()) {
        if (!receiving_ || !links.contains(inbound_.value(socket))
            || !isAllowedPeer(socket->peerAddress(), inbound_.value(socket), scope_))
            closeInbound(socket);
    }
    listeners_.removeIf([&](const Listener &entry) {
        if (receiving_ && links.contains(entry.link) && pinToLink(entry.server->socketDescriptor(), entry.link, scope_))
            return false;
        entry.server->close();
        entry.server->deleteLater();
        return true;
    });

    listenIssue_.clear();
    if (receiving_) {
        if (links.isEmpty())
            listenIssue_ = scope_ == NetworkScope::DirectLinkOnly ? tr("未找到已连接的有线或 Wi-Fi 接口。")
                                                                   : tr("当前网络范围内没有可用接口。");
        for (const auto &link : links) {
            if (std::any_of(listeners_.cbegin(), listeners_.cend(),
                            [&](const Listener &entry) { return entry.link == link; }))
                continue;
            auto *server = new QTcpServer(this);
            server->setProxy(QNetworkProxy::NoProxy);
            server->setMaxPendingConnections(maxInbound);
            const auto local = socketAddress(link.address, link);
            bool listening = server->listen(local, preferredPort_);
            if (!listening && preferredPort_ && server->serverError() == QAbstractSocket::AddressInUseError)
                listening = server->listen(local, 0);
            if (!listening || !pinToLink(server->socketDescriptor(), link, scope_)) {
                listenIssue_ = tr("无法在 %1 上接收检测。").arg(link.interfaceName);
                delete server;
                continue;
            }
            const Listener entry{link, server};
            listeners_.append(entry);
            connect(server, &QTcpServer::newConnection, this, [this, entry] { acceptConnections(entry); });
        }
    }
    if (endpoints() != previous || listenIssue_ != previousIssue)
        emit endpointsChanged();
    emit networkRefreshed(links);
}

void LanProbe::acceptConnections(const Listener &listener)
{
    while (auto *socket = listener.server->nextPendingConnection()) {
        socket->setParent(this);
        const auto link = listener.link;
        if (!receiving_ || inbound_.size() >= maxInbound || !isAllowedPeer(socket->peerAddress(), link, scope_)
            || !pinToLink(socket->socketDescriptor(), link, scope_)) {
            socket->abort();
            socket->deleteLater();
            continue;
        }
        inbound_.insert(socket, link);
        socket->setReadBufferSize(probeMessageSize + 1);
        connect(socket, &QTcpSocket::disconnected, this, [this, socket] { closeInbound(socket); });
        auto *deadline = new QTimer(socket);
        deadline->setSingleShot(true);
        connect(deadline, &QTimer::timeout, this, [this, socket] { closeInbound(socket); });
        deadline->start(timeoutMs);
        auto readRequest = [this, socket, link, deadline] {
            const auto prefix = socket->peek(4);
            if (prefix == "WMP2" || prefix == "WMV3") {
                const auto receiver = prefix == "WMP2" ? &LanProbe::pairingRequested : &LanProbe::desktopRequested;
                if (!receiving_ || !links().contains(link) || !isAllowedPeer(socket->peerAddress(), link, scope_)
                    || !isSignalConnected(QMetaMethod::fromSignal(receiver))) {
                    closeInbound(socket);
                    return;
                }
                socket->read(4);
                inbound_.remove(socket);
                delete deadline;
                socket->disconnect(this);
                socket->setReadBufferSize(65536);
                (this->*receiver)(socket, link);
                return;
            }
            if (socket->bytesAvailable() < probeMessageSize)
                return;
            const bool desktop = isSignalConnected(QMetaMethod::fromSignal(&LanProbe::desktopRequested));
            const auto reply = endpointProbeReply(socket->readAll(), {os_, desktop ? desktopVersion : quint8(0), pairingIdentity_});
            if (reply.isEmpty() || !receiving_ || !links().contains(link)
                || !isAllowedPeer(socket->peerAddress(), link, scope_)) {
                closeInbound(socket);
                return;
            }
            const auto peer = socket->peerAddress();
            disconnect(socket, &QTcpSocket::readyRead, this, nullptr);
            if (socket->write(reply) != reply.size()) {
                closeInbound(socket);
                return;
            }
            socket->disconnectFromHost();
            if (reply.size() == probeMessageSize)
                emit received(peer);
        };
        connect(socket, &QTcpSocket::readyRead, this, readRequest);
        readRequest();
    }
}

void LanProbe::closeInbound(QTcpSocket *socket)
{
    if (!inbound_.remove(socket))
        return;
    socket->disconnect(this);
    socket->abort();
    socket->deleteLater();
}

void LanProbe::queryEndpoint(QTcpSocket *socket, const Endpoint &endpoint, const LanAddress &link,
                             std::function<void(EndpointQueryResult)> finished)
{
    auto *timer = new QTimer(socket);
    timer->start(timeoutMs);
    auto finish = [this, socket, timer, finished = std::move(finished)](EndpointQueryResult result) {
        // 写入也可能同步触发套接字错误，只有第一个结果能完成查询。
        if (!timer->isActive())
            return;
        timer->stop();
        disconnect(this, &LanProbe::scopeChanged, timer, nullptr);
        socket->disconnect(timer);
        socket->abort();
        socket->deleteLater();
        finished(std::move(result));
    };
    const auto networkChanged = EndpointQueryFailure{EndpointQueryError::NetworkError, tr("本机网络或目标地址已改变")};
    const auto invalidReply = EndpointQueryFailure{EndpointQueryError::InvalidReply};
    const auto timeout = EndpointQueryFailure{EndpointQueryError::Timeout};
    const auto socketFailure = [socket, finish] {
        finish(EndpointQueryFailure{EndpointQueryError::NetworkError, socket->errorString()});
    };
    if (!endpoint.port || !hasLink(link) || !isAllowedPeer(endpoint.address, link, scope_))
        return finish(networkChanged);
    if (!bindLanClient(*socket, link, scope_))
        return socketFailure();
    const auto request = endpointProbeRequest();
    socket->setReadBufferSize(maxInfoSize + 1);
    connect(socket, &QTcpSocket::connected, timer, [socket, request, socketFailure] {
        if (socket->write(request) != probeMessageSize)
            socketFailure();
    });
    connect(socket, &QTcpSocket::readyRead, timer,
            [this, socket, link, nonce = request.last(probeNonceSize), finish, invalidReply, networkChanged] {
        auto header = socket->peek(probeMessageSize);
        if (header.size() != probeMessageSize)
            return;
        const int extra = quint8(header[7]);
        const int size = probeMessageSize + extra;
        if (!isEndpointExtensionSize(extra) || socket->bytesAvailable() > size)
            return finish(invalidReply);
        if (!hasLink(link) || !isAllowedPeer(socket->peerAddress(), link, scope_))
            return finish(networkChanged);
        if (socket->bytesAvailable() < size) {
            header[7] = '\0';
            if (!readProbeReply(header, nonce))
                finish(invalidReply);
            return;
        }
        if (auto info = readEndpointInfo(socket->readAll(), nonce))
            finish(std::move(*info));
        else
            finish(invalidReply);
    });
    connect(socket, &QTcpSocket::errorOccurred, timer,
            [finish, socketFailure, timeout, invalidReply](QAbstractSocket::SocketError error) {
        switch (error) {
        case QAbstractSocket::ConnectionRefusedError:
            return finish(EndpointQueryFailure{EndpointQueryError::Refused});
        case QAbstractSocket::SocketTimeoutError:
            return finish(timeout);
        case QAbstractSocket::RemoteHostClosedError:
            return finish(invalidReply);
        default:
            return socketFailure();
        }
    });
    connect(this, &LanProbe::scopeChanged, timer, [finish, networkChanged] { finish(networkChanged); });
    connect(timer, &QTimer::timeout, timer, [finish, timeout] { finish(timeout); });
    socket->connectToHost(socketAddress(endpoint.address, link), endpoint.port);
}

void LanProbe::check(const QString &destination)
{
    if (busy())
        return;
    const auto endpoint = parseEndpoint(destination);
    if (!endpoint) {
        emit checkFailed(tr("请输入有效的 IPv4 或 IPv6 地址。端口范围为 1–65535。"));
        return;
    }
    const auto link = selectOutboundLink(endpoint->address, links(), scope_);
    if (!link) {
        emit checkFailed(scope_ == NetworkScope::DirectLinkOnly
                             ? tr("目标须在本机直连网段内。多个接口重叠时，IPv6 可用 %接口 指定本机接口。")
                             : tr("在当前网络范围内无法确定目标接口。IPv6 可用 %接口 指定本机接口。"));
        return;
    }
    auto *socket = new QTcpSocket(this);
    socket->setReadBufferSize(probeMessageSize + 1);
    if (!bindLanClient(*socket, *link, scope_)) {
        socket->deleteLater();
        emit checkFailed(tr("无法使用选定的局域网接口，请刷新本机地址。"));
        return;
    }
    const auto nonce = QUuid::createUuid().toRfc4122();
    outgoing_ = socket;
    outgoingLink_ = link;
    connect(socket, &QTcpSocket::connected, this, [this, socket, nonce] {
        socket->setSocketOption(QAbstractSocket::LowDelayOption, 1);
        if (socket->write(probeRequest(nonce)) != probeMessageSize)
            fail(tr("无法发送检测请求。"));
    });
    connect(socket, &QTcpSocket::readyRead, this, [this, socket, nonce] {
        if (socket->bytesAvailable() < probeMessageSize)
            return;
        const auto remote = readProbeReply(socket->readAll(), nonce);
        const auto elapsed = clock_.elapsed();
        if (!remote) {
            fail(tr("对方未返回有效的 WWMM Remote 检测响应。"));
            return;
        }
        if (!hasLink(*outgoingLink_) || !isAllowedPeer(socket->peerAddress(), *outgoingLink_, scope_)) {
            fail(tr("本机网络已改变，请重新检测。"));
            return;
        }
        clearOutgoing();
        emit checkSucceeded(*remote, elapsed);
    });
    connect(socket, &QTcpSocket::errorOccurred, this, [this, socket](QAbstractSocket::SocketError error) {
        if (error == QAbstractSocket::ConnectionRefusedError)
            fail(tr("对方拒绝连接，请核对地址、端口和接收开关。"));
        else
            fail(tr("连接失败：%1").arg(socket->errorString()));
    });
    QTimer::singleShot(timeoutMs, socket, [this, socket] {
        if (outgoing_ == socket)
            fail(tr("检测超时，请检查对方是否在线以及系统是否允许局域网连接。"));
    });
    clock_.start();
    emit busyChanged(true);
    if (outgoing_ == socket)
        socket->connectToHost(socketAddress(endpoint->address, *link), endpoint->port);
}

void LanProbe::clearOutgoing()
{
    auto *socket = std::exchange(outgoing_, nullptr);
    outgoingLink_.reset();
    socket->disconnect(this);
    socket->abort();
    socket->deleteLater();
    emit busyChanged(false);
}

void LanProbe::fail(const QString &reason)
{
    clearOutgoing();
    emit checkFailed(reason);
}

void LanProbe::cancel()
{
    if (busy()) {
        clearOutgoing();
        emit checkFailed(tr("已取消检测。"));
    }
}

} // namespace wwmm
