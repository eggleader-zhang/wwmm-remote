#include "desktop_session.h"
#include "clipboard_images.h"
#include "desktop_controls.h"
#include "desktop_viewer.h"
#include "input_window.h"
#include <QMimeData>
#include <cmath>
#include "native_desktop.h"
#include "software_video_frame.h"
#include "windows_session_policy.h"
#include "../platform/macos/presentation.h"
#include "../platform/windows/console_bridge.h"
#include "../platform/windows/console_session.h"
#include "../platform/windows/wheel_source.h"
#include <QLocalServer>
#include "video_packets.h"
#include "video_link.h"
#include "virtual_display.h"
#ifdef Q_OS_MACOS
#include "../platform/macos/video_encoder.h"
#include "../platform/macos/video_decoder.h"
#endif
#include <QApplication>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QMenu>
#include <QCheckBox>
#include <QWheelEvent>
#include <QNetworkDatagram>
#include <QPalette>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QSaveFile>
#include <QScopeGuard>
#include <QSemaphore>
#include <QTcpServer>
#include <QUdpSocket>
#include <QtEndian>
#include <QFile>
#include <QNetworkInterface>
#include <QSettings>
#include <QSignalSpy>
#include <QSet>
#include <QTemporaryDir>
#include <QTest>
#include <QUuid>
#include <algorithm>
#include <array>
#include <atomic>
#include <filesystem>
#include <limits>
#include <map>
#include <random>
#include <thread>
#ifdef Q_OS_UNIX
#include <QSocketNotifier>
#include <sys/socket.h>
#include <unistd.h>
#endif

using namespace wwmm;
namespace
{
QList<LanAddress> loop(bool ipv6 = false)
{
    for (const auto &iface : QNetworkInterface::allInterfaces())
        if (iface.flags().testFlag(QNetworkInterface::IsLoopBack)) {
            const QHostAddress address = ipv6 ? QHostAddress::LocalHostIPv6 : QHostAddress::LocalHost;
            for (const auto &entry : iface.addressEntries())
                if (entry.ip() == address)
                    return {{address, entry.prefixLength(), unsigned(iface.index()), iface.name()}};
        }
    return {};
}
struct Node {
    QTemporaryDir dir;
    QByteArray vault;
    DeviceStore store{dir.path(),
                      {[this](QByteArray &v, QString &) {
                           v = vault;
                           return true;
                       },
                       [this](const QByteArray &v, QString &) {
                           vault = v;
                           return true;
                       }}};
    LanProbe probe;
    bool inputAllowed = true;
    DesktopSession session;
    explicit Node(const QList<LanAddress> &links = loop(),
                  std::function<VideoCodecCapabilities()> capabilities = [] { return VideoCodecCapabilities{}; },
                  DesktopOS platform = localOS())
        : probe([links] { return links; }, 0), session(probe, store, [this](QString &reason) {
              if (!inputAllowed)
                  reason = "Input permission denied";
              return inputAllowed;
          }, nullptr, std::move(capabilities), platform)
    {
        QString e;
        if (!store.open(e))
            qFatal("test identity");
        probe.setReceiving(true);
    }
    void trust(Node &other)
    {
        QString e;
        QVERIFY(store.remember(other.store.publicKey(), "Peer", e));
    }
    NearbyDevice target(bool allowSocketPair = false)
    {
        auto endpoints = probe.endpoints();
#ifdef Q_OS_UNIX
        if (allowSocketPair && endpoints.isEmpty()) {
            const auto links = probe.links();
            QTcpServer listener;
            // 独立确认系统无法监听回环端口后，才交给本地套接字对传输。
            if (!links.isEmpty() && !listener.listen(links.first().address))
                endpoints.append({links.first(), 0});
        }
#else
        Q_UNUSED(allowSocketPair);
#endif
        if (endpoints.isEmpty()) {
            QTest::qFail(qPrintable(probe.listenIssue()), __FILE__, __LINE__);
            return {};
        }
        const auto &ep = endpoints.first();
        return {store.publicKey(), "Peer", localOS(), {ep.link.address, ep.port}, ep.link};
    }
};

QByteArray transferBytes()
{
    QByteArray data(256 * 1024, Qt::Uninitialized);
    for (qsizetype i = 0; i < data.size(); ++i)
        data[i] = char((31 * i + i / 257) & 0xff);
    return data;
}

CursorShape testCursorShape(QByteArray png)
{
    CursorShape shape;
    shape.width = 32;
    shape.height = 24;
    shape.hotX = 3;
    shape.hotY = 4;
    shape.scaleMilli = 1500;
    shape.png = std::move(png);
    shape.hash = computeCursorShapeHash(shape);
    return shape;
}

QList<QByteArray> cursorFrames(const QSignalSpy &spy)
{
    QList<QByteArray> frames;
    for (const auto &entry : spy) {
        const auto frame = entry.first().toByteArray();
        if (isCursorShapeFrame(frame))
            frames.append(frame);
    }
    return frames;
}

bool writeFile(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.flush();
}

QByteArray readFile(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}

bool makeTestLink(const QString &source, const QString &link, bool directory)
{
    std::error_code error;
    const auto from = QFileInfo(source).filesystemFilePath(), to = QFileInfo(link).filesystemFilePath();
    if (directory)
        std::filesystem::create_directory_symlink(from, to, error);
    else
        std::filesystem::create_symlink(from, to, error);
    return !error;
}

template <typename T> QByteArray transferNumber(T value)
{
    QByteArray bytes(sizeof(T), Qt::Uninitialized);
    qToBigEndian(value, bytes.data());
    return bytes;
}

class RecordingSink final : public InputSink {
  public:
    QList<int> keys;
    QString inserted;
    QList<InputKind> mouse;

    bool key(quint8 usage, bool down, bool) override
    {
        keys.append(down ? int(usage) : -int(usage));
        return true;
    }

    quint8 letterKey(quint8 letter) override { return quint8(4 + letter - 'A'); }

    bool text(const QString &value) override
    {
        inserted += value;
        return true;
    }

    bool pointer(ScreenPoint, MouseButton, InputKind kind) override
    {
        mouse.append(kind);
        return true;
    }

    bool wheel(ScreenPoint, qint16, qint16, bool) override { return true; }
};

InputEvent keyEvent(InputKind kind, quint8 key, quint8 mods, quint8 letter = 0)
{
    InputEvent event;
    event.kind = kind;
    event.key = key;
    event.mods = mods;
    event.letter = letter;
    return event;
}
QByteArray fixture()
{
    QFile f(QFINDTESTDATA("fixtures/test-pattern-idr.h264"));
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return f.readAll();
}
QByteArray hevcKeyframe()
{
    // x265 编出的 128×96 Main IDR，附合法填充 NAL 以稳定覆盖跨 MTU 分片。
    return QByteArray::fromHex(
        "0000000140010c01ffff01600000030090000003000003001eba0240"
        "0000000142010101600000030090000003000003001ea010206165ba4a4c2f016808000003000800000300f040"
        "000000014401c073c089"
        "000000012801ac218024cbffaf27d9313e340f50c6236cad60"
        "000000014c01") + QByteArray(3500, char(0xff)) + char(0x80);
}

QList<QByteArray> weakNetworkGop(VideoCodec codec)
{
    // 两组真实的 128×96 编码样本各含一个 IDR 和四个连续 P 帧。
    const bool hevc = codec == VideoCodec::HEVC;
    const QList<QByteArray> slices = hevc ? QList<QByteArray>{
        "0000000140010c01ffff01600000030090000003000003001eba0240"
        "0000000142010101600000030090000003000003001ea010206165ba4a4c2f016808000003000800000300f040"
        "000000014401c0718112000000012801ade0c7a7ff86abffbae29775b23ef0f23eb8476e45",
        "000000010201d00978811c958027a0", "000000010201d011fe2045958027a0",
        "000000010201d019fe204d93001030", "000000010201d021fe204f93001030"
    } : QList<QByteArray>{
        "000000016742c00ada0836c044000003000400000300f23c489a800000000168ce0fc8"
        "000000016588843a118a000218f1c00040f63800087949c9c9c9c9c9c9d75d75d75d75d75d75d75d75d75d75d75d75d75d75d75d75d75d75d75d75e0",
        "00000001419a202e818c", "00000001419a4032818c", "00000001419a6032818c", "00000001419a8032818c"
    };
    const auto filler = QByteArray::fromHex(hevc ? "000000014c01" : "000000010c") +
                        QByteArray(3500, char(0xff)) + char(0x80);
    QList<QByteArray> gop;
    for (const auto &slice : slices)
        gop.append(QByteArray::fromHex(slice) + filler);
    return gop;
}

QByteArray largeH264Frame(const QByteArray &frame)
{
    return frame + QByteArray::fromHex("000000010c") + QByteArray(128 * 1024, char(0xff)) + char(0x80);
}

int servePeer(QCoreApplication &app, const QString &path)
{
    QFile file(path + "/viewer");
    if (!file.open(QIODevice::ReadOnly))
        return 2;
    const auto key = file.readAll();
    auto links = systemLanAddresses();
    if (key.size() != 32 || links.isEmpty())
        return 2;
    Node node({links.first()});
    QString error;
    if (!node.store.remember(key, "QA viewer", error) || node.probe.endpoints().isEmpty())
        return 3;
    QSaveFile host(path + "/host");
    if (!host.open(QIODevice::WriteOnly))
        return 4;
    auto ep = node.probe.endpoints().first();
    host.write(node.store.publicKey().toHex() + " " + QByteArray::number(ep.port));
    if (!host.commit())
        return 4;
    bool shared = false;
    QObject::connect(&node.session, &DesktopSession::changed, &app, [&] {
        if (node.session.state() == DesktopSession::Requested)
            node.session.accept();
        if (node.session.state() == DesktopSession::Sharing) {
            shared = true;
            QTimer::singleShot(100, &node.session, [&] { node.session.sendFrame(fixture(), 90000, true); });
        }
        if (shared && node.session.state() == DesktopSession::Idle)
            app.quit();
    });
    QTimer::singleShot(10000, &app, [&] { app.exit(6); });
    return app.exec();
}

} // namespace

namespace wwmm {
struct TestDesktopPlayer final : DesktopPlayer {
    explicit TestDesktopPlayer(PresentedFrame presented) : presented(std::move(presented)) {}

    PresentedFrame presented;
    quint32 stamp = 0;
    int received = 0, redraws = 0, formatChanges = 0;
    bool occluded = false;

    void push(const QByteArray &, quint32 timestamp) override
    {
        stamp = timestamp;
        ++received;
    }
    void setViewport(VideoViewport) override { ++redraws; }
    bool presentationOccluded() const override { return occluded; }
    bool setVideoFormat(VideoCodec, VideoChroma) override
    {
        ++formatChanges;
        return true;
    }
};

struct DesktopTransportTest final : VideoLink {
    static std::unique_ptr<ConsoleBridge> makeBridge(const QString &endpoint,
                                                     std::function<bool(qintptr, QString *)> verify,
                                                     std::function<void()> changed)
    {
        return std::unique_ptr<ConsoleBridge>(new ConsoleBridge(DesktopOS::macOS, true, VirtualDisplayMode::AutoWhenEmpty,
            {1920,1080}, std::move(changed), endpoint, std::move(verify)));
    }

#ifdef Q_OS_UNIX
    static bool connectLocalBridge(ConsoleBridge &client, QLocalSocket &server)
    {
        SocketPair stream;
        if (::socketpair(AF_UNIX, SOCK_STREAM, 0, stream.fd) != 0) return false;
        if (!server.setSocketDescriptor(stream.fd[0])) return false;
        stream.fd[0] = -1;
        if (!client.socket_.setSocketDescriptor(stream.fd[1])) return false;
        stream.fd[1] = -1;
        // 接管已连接的套接字只会通知状态变化，这里触发桥接层的连接校验。
        emit client.socket_.connected();
        return true;
    }
#endif

    static std::unique_ptr<ConsoleBridge> mockBridge(std::unique_ptr<QLocalSocket> &server,
                                                     std::function<bool(qintptr, QString *)> verify,
                                                     std::function<void()> changed)
    {
        const auto endpoint = QStringLiteral("wwmm-test-%1").arg(QUuid::createUuid().toString(QUuid::WithoutBraces));
        auto client = makeBridge(endpoint, std::move(verify), std::move(changed));
#ifdef Q_OS_UNIX
        server = std::make_unique<QLocalSocket>();
        if (!connectLocalBridge(*client, *server)) return {};
#else
        QLocalServer local;
        if (!local.listen(endpoint)) return {};
        client->poll();
        if (!QTest::qWaitFor([&] { return local.hasPendingConnections(); })) return {};
        server.reset(local.nextPendingConnection());
        server->setParent(nullptr);
#endif
        return client;
    }
    DesktopTransportTest(bool sender, QObject *parent = nullptr)
        : VideoLink(sender, parent, 65530), port(sender ? 10001 : 10002) {}

    quint16 port;
    std::function<bool(const QByteArray &)> send;
    const qint64 *clock = nullptr;
    Endpoint destination{};
    using VideoLink::bufferUsage;
    using VideoLink::onRtp;
    using VideoLink::sampleReception;
    using VideoLink::sendFeedback;
    using VideoLink::tick;
    bool acceptWire(QByteArray wire)
    {
        return receiveDatagram(wire.data(), int(wire.size()));
    }
    void acceptWireFrom(QByteArray wire, const Endpoint &source)
    {
        receiveFrom(wire.data(), int(wire.size()), source);
    }

    static void factory(DesktopSession &session, DesktopSession::MediaFactory make)
    {
        session.mediaFactory_ = std::move(make);
    }

    static bool stopped(const DesktopSession &s)
    {
        return s.state_ == DesktopSession::Idle && !s.network_ && !s.control_ && !s.timer_.isActive() &&
               !s.stillFrame_.isActive() && !s.pasteTimer_.isActive() && !s.settlePointer_.isActive() &&
               !s.rttTimer_.isActive() && !s.firstVideoFrame_.isActive() && !s.retryVideo_.isActive() &&
               !s.cursorSendTimer_.isActive();
    }

    static TrustedChannel *control(const DesktopSession &s) { return s.control_; }
    static int firstVideoFrameInterval(const DesktopSession &s) { return s.firstVideoFrame_.interval(); }
    static bool stillFrameActive(const DesktopSession &s) { return s.stillFrame_.isActive(); }
    static bool displayReady(const DesktopSession &s) { return s.displayReady_; }
    static bool macKeyboardProtocol(const DesktopSession &s) { return s.macKeyboardProtocol_; }
    static bool signInDisplay(const DesktopSession &s) { return s.signInDisplay_; }
    static QElapsedTimer &screenTransition(DesktopSession &s) { return s.screenTransition_; }
    static VideoQuality hardwareLimit(const DesktopSession &s) { return s.hardwareLimit_; }

    static void startTestPlayer(DesktopControls &controls)
    {
        // 由测试向实际的超时处理函数传入经过时间，避免真实定时器同时运行。
        controls.frameTimer_.setInterval(60000);
        controls.startPlayer([](quintptr, PresentedFrame presented, MediaError, VideoCodec, VideoChroma)
                                 -> std::unique_ptr<DesktopPlayer> {
            return std::make_unique<TestDesktopPlayer>(std::move(presented));
        });
    }

    static TestDesktopPlayer *testPlayer(const DesktopControls &controls)
    {
        return static_cast<TestDesktopPlayer *>(controls.player_.get());
    }

    static void checkPresentation(DesktopControls &controls, qint64 stalledMs)
    {
        controls.checkPresentation(stalledMs);
    }

    static bool offscreenShareHasNoNativeResources(const DesktopControls &controls)
    {
#ifdef Q_OS_MACOS
        if (controls.displayWakeWait_.isActive() || controls.displayWakeWaitAttempts_ ||
            controls.macVirtualDisplayRetry_.isActive() || controls.macVirtualDisplayRetries_)
            return false;
#endif
        return !controls.sleepGuard_ && !controls.virtualDisplay_ && !controls.virtualDisplayAttempted_ &&
               !controls.virtualDisplayWait_.isActive() && !controls.lidPoll_.isActive() &&
               !controls.lastLidClosed_.has_value() && !controls.capture_;
    }

#ifdef Q_OS_UNIX
    struct SocketPair {
        int fd[2]{-1, -1};
        bool openDatagrams()
        {
            if (::socketpair(AF_UNIX, SOCK_DGRAM, 0, fd) != 0)
                return false;
            // 放大本地套接字对的接收缓冲，以容纳视频发送器的一批 RTP 包。
            const int receiveBuffer = 64 * 1024;
            for (const auto socket : fd)
                if (::setsockopt(socket, SOL_SOCKET, SO_RCVBUF, &receiveBuffer, sizeof(receiveBuffer)) != 0)
                    return false;
            return true;
        }
        ~SocketPair()
        {
            for (int socket : fd)
                if (socket >= 0)
                    ::close(socket);
        }
    };
    struct LocalSocket : QTcpSocket {
        using QTcpSocket::QTcpSocket;
        bool adopt(int &fd)
        {
            if (!setSocketDescriptor(fd))
                return false;
            fd = -1;
            setLocalAddress(QHostAddress::LocalHost);
            setPeerAddress(QHostAddress::LocalHost);
            return true;
        }
    };
    static void startLocalViewer(DesktopSession &s, QTcpSocket *socket, const LanAddress &link, const QByteArray &peer,
                                 int version = 19, bool withInput = true, DesktopOS peerOS = localOS())
    {
        s.setPeerProtocol(peerOS, version, withInput);
        s.attach(socket, link, peer, withInput);
        s.startControl();
    }

    void useLocalDatagrams(int fd)
    {
        send = [fd](const QByteArray &wire) {
            return ::send(fd, wire.constData(), size_t(wire.size()), MSG_DONTWAIT) == wire.size();
        };
        auto *notifier = new QSocketNotifier(fd, QSocketNotifier::Read, this);
        connect(notifier, &QSocketNotifier::activated, this, [this, fd] {
            alignas(4) std::array<char, 1600> wire;
            for (;;) {
                const auto n = ::recv(fd, wire.data(), wire.size(), MSG_DONTWAIT);
                if (n <= 0)
                    break;
                receiveDatagram(wire.data(), int(n));
            }
        });
    }
#endif

    static bool tcpPair(std::unique_ptr<QTcpSocket> &client, std::unique_ptr<QTcpSocket> &server)
    {
        QTcpServer listener;
        if (listener.listen(QHostAddress::LocalHost, 0)) {
            client = std::make_unique<QTcpSocket>();
            client->connectToHost(QHostAddress::LocalHost, listener.serverPort());
            if (!QTest::qWaitFor([&] {
                    return client->state() == QAbstractSocket::ConnectedState && listener.hasPendingConnections();
                }))
                return false;
            server.reset(listener.nextPendingConnection());
            server->setParent(nullptr);
            return true;
        }
#ifdef Q_OS_UNIX
        // 回环监听受限时使用已连接的本地套接字，TLS 握手仍走生产代码。
        SocketPair stream;
        if (::socketpair(AF_UNIX, SOCK_STREAM, 0, stream.fd) != 0)
            return false;
        auto sender = std::make_unique<LocalSocket>();
        auto receiver = std::make_unique<LocalSocket>();
        if (!sender->adopt(stream.fd[0]) || !receiver->adopt(stream.fd[1]))
            return false;
        client = std::move(sender);
        server = std::move(receiver);
        return true;
#else
        return false;
#endif
    }

    static bool startViewer(Node &viewer, Node &host, const NearbyDevice &peer, int version, bool withInput,
                            bool exchangeVideo = false, bool force = false, bool fallback = false)
    {
#ifdef Q_OS_UNIX
        if (host.probe.endpoints().isEmpty()) {
            // 回环监听受限时仍在本地套接字对上验证实际的 TLS 控制帧。
            SocketPair stream;
            if (::socketpair(AF_UNIX, SOCK_STREAM, 0, stream.fd) != 0)
                return false;
            auto *server = new LocalSocket(&host.session);
            auto *client = new LocalSocket(&viewer.session);
            if (!server->adopt(stream.fd[0]) || !client->adopt(stream.fd[1]))
                return false;
            auto datagrams = std::make_shared<SocketPair>();
            if (exchangeVideo && !datagrams->openDatagrams())
                return false;
            const auto media = [datagrams](bool sending, QObject *parent) {
                auto *link = new DesktopTransportTest(sending, parent);
                if (datagrams->fd[0] >= 0)
                    link->useLocalDatagrams(datagrams->fd[sending ? 0 : 1]);
                else
                    link->send = [](const QByteArray &) { return true; };
                return link;
            };
            factory(viewer.session, media);
            factory(host.session, media);
            // 套接字对绕过拨号函数，显式模拟拨号参数。
            viewer.session.forceTakeover_ = force;
            startLocalViewer(viewer.session, client, peer.link, peer.key, version, withInput, peer.os);
            if (!QTest::qWaitFor([&] { return server->bytesAvailable() >= 4; }) || server->read(4) != "WMV3")
                return false;
            emit host.probe.desktopRequested(server, peer.link);
            return true;
        }
#else
        Q_UNUSED(version);
        Q_UNUSED(host);
        Q_UNUSED(exchangeVideo);
#endif
        viewer.session.view(peer, withInput, fallback, force);
        return true;
    }

  private:
    quint16 openSocket(const LanAddress &, NetworkScope) override { return port; }
    bool writeDatagram(const QByteArray &wire, const Endpoint &peer) override
    {
        destination = peer;
        return send(wire);
    }
    qint64 nowMs() const override { return clock ? *clock : VideoLink::nowMs(); }
};

struct SessionDataTestLink {
    SessionData sender, receiver;

    SessionDataTestLink(Node &a, Node &b) : sender(a.store, nullptr), receiver(b.store, nullptr) {}

    static bool stopped(const SessionData &s)
    {
        return !s.ready() && !s.channel_ && !s.server_ && !s.diskThread_.isRunning() &&
               !s.pump_.isActive() && !s.bindTimer_.isActive() && s.fileState() == SessionData::NoFile;
    }

    static QByteArray transferId(const SessionData &s) { return s.id_; }
    static void deliver(SessionData &s, const QByteArray &frame) { s.handle(frame); }
#ifdef Q_OS_UNIX
    static bool openLocal(SessionData &client, SessionData &host, bool enhanced, bool rich = false)
    {
        int sockets[2];
        if (::socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) != 0)
            return false;
        const auto token = QUuid::createUuid().toRfc4122();
        auto attach = [&](SessionData &side, SessionData &peer, int fd, bool server) {
            auto *socket = new QTcpSocket(&side);
            if (!socket->setSocketDescriptor(fd)) {
                ::close(fd);
                delete socket;
                return false;
            }
            side.host_ = server;
            side.rich_ = rich;
            side.enhanced_ = enhanced;
            side.peer_ = peer.store_.publicKey();
            side.token_ = token;
            side.attach(socket, server);
            side.channel_->start();
            return true;
        };
        const bool hostOk = attach(host, client, sockets[0], true);
        const bool clientOk = attach(client, host, sockets[1], false);
        return hostOk && clientOk && QTest::qWaitFor([&] { return client.ready() && host.ready(); }, 5000);
    }
#endif

    bool open(bool enhanced = true)
    {
#ifdef Q_OS_UNIX
        // 禁止绑定回环端口的沙箱也能通过本地套接字对验证真正的 TLS 帧、断链和磁盘线程。
        QTcpServer probe;
        if (!probe.listen(QHostAddress::LocalHost, 0))
            return openLocal(sender, receiver, enhanced);
        probe.close();
#endif
        const auto links = loop();
        if (links.isEmpty())
            return false;
        const auto &link = links.first();
        const auto scope = NetworkScope::DirectLinkOnly;
        const auto offer = receiver.listen(link, link.address, sender.store_.publicKey(), false, scope, enhanced);
        if (offer.isEmpty())
            return false;
        sender.join(link, link.address, receiver.store_.publicKey(), offer, false, scope, enhanced);
        return QTest::qWaitFor([&] { return sender.ready() && receiver.ready(); }, 5000);
    }
};
} // wwmm 命名空间

namespace {
struct PresentationTestSession {
    static VideoCodecCapabilities capabilities() { return {true, true}; }

    QList<LanAddress> links = loop();
    Node viewer{links, capabilities}, host{links, capabilities};
    DesktopSession &view = viewer.session, &share = host.session;
    Discovery discovery{viewer.probe, {}, QStringLiteral("查看端")};
    QWidget window;
    QMenu settings{&window};
    DesktopControls controls{view, discovery, &settings, &window};

    bool open(VideoCodec codec)
    {
        if (links.isEmpty())
            return false;
        viewer.trust(host);
        host.trust(viewer);
        const auto listener = host.probe.endpoints().value(0, {links.first(), 3511});
        NearbyDevice peer{host.store.publicKey(), "Peer", localOS(), {listener.link.address, listener.port}, listener.link};
        peer.initialMediaPrefs = true;
        QSettings preferences;
        preferences.beginGroup(peerViewSettings(peer.key));
        preferences.setValue("quality", "1440p");
        preferences.setValue("frameRate", 30);
        preferences.setValue("videoFormat", codec == VideoCodec::HEVC ? "hevc" : "h264");
        if (!DesktopTransportTest::startViewer(viewer, host, peer, 22, false, true) ||
            !QTest::qWaitFor([&] { return share.state() == DesktopSession::Requested; }))
            return false;
        share.accept();
        share.updateHostDisplays({{1, "Main", {2560, 1440}, true, "main"}});
        if (!QTest::qWaitFor([&] { return view.displayId() == 1 && controls.viewer(); }))
            return false;
        DesktopTransportTest::startTestPlayer(controls);
        return player() != nullptr;
    }

    TestDesktopPlayer *player() const { return DesktopTransportTest::testPlayer(controls); }

    bool deliver(const QByteArray &frame)
    {
        if (!player())
            return false;
        const int before = player()->received;
        share.sendFrame(frame, rtpTime(videoClockUs()), true);
        return QTest::qWaitFor([&] {
            const auto *active = player();
            return active && active->received == before + 1;
        });
    }

    void checkPresentation(qint64 stalledMs) { DesktopTransportTest::checkPresentation(controls, stalledMs); }
};
} // 命名空间

class DesktopTest final : public QObject
{
    Q_OBJECT
  private slots:
    void naturalScrollMatrix()
    {
        const QPoint delta(120, -37);
        for (auto local : {DesktopOS::macOS, DesktopOS::windows, DesktopOS::android})
            for (auto peer : {DesktopOS::macOS, DesktopOS::windows, DesktopOS::android})
                for (bool inverted : {false, true})
                    for (bool touch : {false, true})
                        for (bool enabled : {false, true}) {
                            const bool flip = peer == DesktopOS::macOS &&
                                ((local == DesktopOS::macOS && inverted != enabled) ||
                                 (local == DesktopOS::windows && (touch || inverted) != enabled));
                            QCOMPARE(adjustWheelDelta(delta, inverted, touch, local, peer, enabled), flip ? -delta : delta);
                        }
    }

    void windowsWheelDirection()
    {
        // 重现 Windows 后端把两种设备都交给 Qt 默认鼠标、且 inverted 为假的情况。
        WheelMessages messages;
        for (const QPoint native : {QPoint(0, -30), QPoint(0, 120), QPoint(1, 0), QPoint(-120, 0)}) {
            const QPoint angle = native.x() ? -native : native;
            QWheelEvent event({50, 50}, {50, 50}, {}, angle, Qt::NoButton, Qt::NoModifier,
                              Qt::NoScrollPhase, false);
            event.setTimestamp(123);
            // 刻意让鼠标与触摸板使用完全相同的时间和增量，包含高精度鼠标和整格手势。
            messages.recordWheel(123, native, WheelDevice::TouchPad, false, false);
            messages.recordWheel(123, native, WheelDevice::Mouse, false, false);
            for (bool pad : {true, false}) {
                const auto device = messages.take(event.timestamp(), event.angleDelta());
                QCOMPARE(isTouchPad(device, false), pad);
                QCOMPARE(isTouchPad(device, true), pad);
                for (bool reversed : {false, true}) {
                    for (bool enabled : {false, true}) {
                        auto scroll = [&](DesktopOS local, DesktopOS peer) {
                            return adjustWheelDelta(event.angleDelta(), event.inverted(), isTouchPad(device, false),
                                                    local, peer, enabled, reversed);
                        };
                        const QPoint expected = pad && !reversed ? angle : -angle;
                        QCOMPARE(scroll(DesktopOS::windows, DesktopOS::macOS), enabled ? expected : -expected);
                        QCOMPARE(scroll(DesktopOS::windows, DesktopOS::windows), angle);
                        QCOMPARE(scroll(DesktopOS::macOS, DesktopOS::macOS), enabled ? -angle : angle);
                        QCOMPARE(scroll(DesktopOS::android, DesktopOS::macOS), angle);
                    }
                }
            }
            QCOMPARE(messages.take(123, angle), WheelDevice::Unknown);
        }
    }

    void windowsWheelFallback()
    {
        WheelMessages messages;
        const QPoint vertical(0, -15), horizontal(-15, 0);
        // 旧系统有原始滚轮信息时精确配对。没有证据时保持原有 Qt 判断。
        messages.recordRaw(10, vertical, false);
        messages.recordRaw(10, horizontal, true);
        messages.recordWheel(10, horizontal, WheelDevice::Unknown, false, false);
        messages.recordWheel(10, vertical, WheelDevice::Unknown, true, false);
        QCOMPARE(messages.take(10, -horizontal), WheelDevice::Mouse);
        QCOMPARE(messages.take(10, horizontal), WheelDevice::TouchPad);
        messages.recordRaw(11, vertical, false);
        messages.recordWheel(12, vertical, WheelDevice::Unknown, false, false);
        QCOMPARE(messages.take(12, vertical), WheelDevice::Unknown);
        messages.recordRaw(13, vertical, false);
        messages.recordWheel(13, vertical, WheelDevice::Unknown, false, true);
        QCOMPARE(messages.take(13, vertical), WheelDevice::Unknown);
        messages.recordWheel(13, vertical, WheelDevice::Unknown, false, false);
        QCOMPARE(messages.take(13, vertical), WheelDevice::Unknown);
        QVERIFY(!isTouchPad(WheelDevice::Unknown, false));
        QVERIFY(isTouchPad(WheelDevice::Unknown, true));
    }

    void naturalScrollControls()
    {
        // 隔离持久化设置，验证全局开关不受 Windows 会话影响。
        QSettings settings;
        const QString key = "viewer/naturalScroll";
        const auto old = settings.value(key);
        const auto restore = qScopeGuard([&] {
            if (old.isValid())
                settings.setValue(key, old);
            else
                settings.remove(key);
        });
        settings.remove(key);
        Node node;
        Discovery discovery(node.probe, {}, QStringLiteral("本机"));
        QWidget window;
        QMenu menu;
        DesktopControls controls(node.session, discovery, &menu, &window);
        auto *action = controls.findChild<QAction *>("naturalScrollDirection");
        QVERIFY(action && action->isChecked());
        DesktopViewer viewer(nullptr, true, false, {}, nullptr, nullptr, action);
        auto *sw = viewer.findChild<QCheckBox *>("naturalScrollSwitch");
        QVERIFY(sw);
        viewer.setPeerOS(DesktopOS::windows);
        QVERIFY(!sw->isEnabled() && action->isEnabled());
        action->trigger();
        QVERIFY(!settings.value(key, true).toBool());
        QVERIFY(!sw->isEnabled() && !viewer.inputSurface()->naturalScroll());
        viewer.setPeerOS(DesktopOS::macOS);
        QVERIFY(sw->isEnabled());
        sw->click();
        QVERIFY(action->isChecked() && viewer.inputSurface()->naturalScroll());
        DesktopViewer readonly(nullptr, false, false, {}, nullptr, nullptr, action);
        QVERIFY(readonly.findChild<QCheckBox *>("naturalScrollSwitch")->isHidden());

        InputWindow surface(true);
        surface.resize(200, 200);
        surface.setPictureSize({200, 200});
        surface.presented();
        QFocusEvent focus(QEvent::FocusIn);
        QApplication::sendEvent(&surface, &focus);
        QList<InputEvent> events;
        connect(&surface, &InputWindow::input, &surface, [&](const InputEvent &event) { events.append(event); });
        for (auto peer : {DesktopOS::macOS, DesktopOS::windows}) {
            surface.setPeerOS(peer);
            QWheelEvent wheel({50, 50}, {50, 50}, {40000, -120}, {}, Qt::NoButton, Qt::NoModifier,
                              Qt::NoScrollPhase, false);
            QApplication::sendEvent(&surface, &wheel);
            QVERIFY(!events.isEmpty());
            QCOMPARE(events.last().dx, peer == DesktopOS::macOS ? -32767 : 32767);
            QCOMPARE(events.last().dy, peer == DesktopOS::macOS ? 120 : -120);
            events.clear();
        }
    }

    void lanTakeover_data()
    {
        QTest::addColumn<bool>("viewing");
        QTest::addColumn<bool>("password");
        QTest::newRow("sharing") << false << false;
        QTest::newRow("viewing") << true << false;
        QTest::newRow("password") << false << true;
    }

    void lanTakeover()
    {
        QFETCH(bool, viewing);
        QFETCH(bool, password);
        Node a, b, c;
        a.trust(b);
        b.trust(a);
        c.trust(b);
        if (password) {
            b.session.setAccountPeerResolver([&](const QByteArray &key) -> std::optional<QString> {
                if (key == c.store.publicKey())
                    return QStringLiteral("新设备");
                return {};
            });
            b.session.setAccountAccessPolicy([] { return QStringLiteral("fixed_password"); },
                [](const QString &, const QString &secret) { return secret == "123456"; });
        } else {
            b.trust(c);
        }
        auto &host = viewing ? a : b;
        auto &viewer = viewing ? b : a;
        auto target = host.target(true);
        target.stopReason = true;
        QVERIFY(DesktopTransportTest::startViewer(viewer, host, target, 23, false));
        QTRY_COMPARE(host.session.state(), DesktopSession::Requested);
        host.session.accept();
        QTRY_COMPARE(viewer.session.state(), DesktopSession::Viewing);
        auto peer = b.target(true);
        peer.stopReason = true;
        QSignalSpy busy(&c.session, &DesktopSession::peerBusy);
        QSignalSpy taken(&a.session, &DesktopSession::preempted);
        bool interrupted = false;
        connect(&a.session, &DesktopSession::changed, &a.session, [&] {
            interrupted |= a.session.state() == DesktopSession::Interrupted;
        });
        QSignalSpy auth(&c.session, &DesktopSession::accessPasswordRequired);
        QSignalSpy fallback(&c.session, &DesktopSession::localUnreachable);
        QVERIFY(DesktopTransportTest::startViewer(c, b, peer, 23, true, false, false, true));
        QTRY_COMPARE(busy.size(), 1);
        QCOMPARE(busy.first()[2].toString(), QStringLiteral("Peer"));
        QVERIFY(fallback.isEmpty());
        QCOMPARE(c.session.state(), DesktopSession::Idle);
        QCOMPARE(viewer.session.state(), DesktopSession::Viewing);
        QCOMPARE(host.session.state(), DesktopSession::Sharing);
        QVERIFY(DesktopTransportTest::startViewer(c, b, peer, 23, true, false, true));
        if (password) {
            QTRY_COMPARE(auth.size(), 1);
            // 前四次重试必须携带原验证模式，第五次仅结束候选连接。
            QSignalSpy frames(DesktopTransportTest::control(c.session), &TrustedChannel::message);
            for (int attempt = 1; attempt <= 4; ++attempt) {
                c.session.submitAccessPassword("wrong");
                QTRY_COMPARE(auth.size(), attempt + 1);
                QCOMPARE(auth.last().at(2).toString(), QStringLiteral("fixed_password"));
                QVERIFY(auth.last().last().toBool());
                // 等待期间可能穿插心跳，只统计本轮验证错误帧。
                QCOMPARE(std::count_if(frames.cbegin(), frames.cend(), [](const auto &frame) {
                    return frame.first().toByteArray() == "auth/err:fixed_password";
                }), attempt);
                QCOMPARE(a.session.state(), DesktopSession::Viewing);
                QVERIFY(taken.isEmpty());
            }
            c.session.submitAccessPassword("wrong");
            QTRY_COMPARE(c.session.state(), DesktopSession::Idle);
            QCOMPARE(frames.last().first().toByteArray(), QByteArray("X访问密码错误次数过多，连接已断开。"));
            QCOMPARE(auth.size(), 5);
            QCOMPARE(a.session.state(), DesktopSession::Viewing);
            QCOMPARE(b.session.state(), DesktopSession::Sharing);
            QVERIFY(taken.isEmpty());

            // 新请求验证通过后直接进入媒体协商，无需额外的验密成功帧。
            auth.clear();
            QVERIFY(DesktopTransportTest::startViewer(c, b, peer, 23, true, false, true));
            QTRY_COMPARE(auth.size(), 1);
            QVERIFY(!auth.first().last().toBool());
            c.session.submitAccessPassword("123456");
        } else {
            QTRY_COMPARE(b.session.state(), DesktopSession::Requested);
            b.session.accept();
        }
        QTRY_COMPARE(taken.size(), 1);
        QVERIFY(taken.first().first().toString().contains("强制接管"));
        QCOMPARE(a.session.state(), DesktopSession::Idle);
        QVERIFY(!interrupted);
        QTRY_COMPARE(c.session.state(), DesktopSession::Viewing);
        QCOMPARE(b.session.peerKey(), c.store.publicKey());
        if (password) {
            // 空白名称必须使用匿名提示，主控端仍应识别为接管。
            QSignalSpy anonymous(&c.session, &DesktopSession::preempted);
            b.session.stopForTakeover(QStringLiteral("  "));
            QTRY_COMPARE(anonymous.size(), 1);
            QCOMPARE(anonymous.first().first().toString(), QStringLiteral("当前连接已被其他设备强制接管并断开。"));
            QCOMPARE(c.session.state(), DesktopSession::Idle);
        } else {
            c.session.stop();
        }
        QTRY_COMPARE(b.session.state(), DesktopSession::Idle);
    }

    void heartbeatTimeout_data()
    {
        QTest::addColumn<bool>("interactive");
        QTest::addColumn<int>("scope");
        QTest::addColumn<bool>("screenTransition");
        QTest::addColumn<qint64>("expectedMs");
        const int direct = int(NetworkScope::DirectLinkOnly), routed = int(NetworkScope::PrivateRouted);
        QTest::newRow("direct-interactive") << true << direct << false << qint64(4500);
        QTest::newRow("routed-interactive") << true << routed << false << qint64(14000);
        QTest::newRow("read-only") << false << direct << false << qint64(14000);
        QTest::newRow("screen-transition") << true << direct << true << qint64(14000);
    }

    void heartbeatTimeout()
    {
        QFETCH(bool, interactive);
        QFETCH(int, scope);
        QFETCH(bool, screenTransition);
        QFETCH(qint64, expectedMs);
        QCOMPARE(DesktopSession::heartbeatTimeoutMs(interactive, NetworkScope(scope), screenTransition), expectedMs);
    }

    void internetDirectPortRoute()
    {
        // DirectPort 与 Direct 都属于直连路径，供超时检测与中断恢复统一使用。
        ConnectionInfo directInfo;
        directInfo.route = ConnectionRoute::Direct;
        ConnectionInfo directPortInfo;
        directPortInfo.route = ConnectionRoute::DirectPort;
        ConnectionInfo relayInfo;
        relayInfo.route = ConnectionRoute::Relay;
        QVERIFY(directInfo.isDirect());
        QVERIFY(directPortInfo.isDirect());
        QVERIFY(!relayInfo.isDirect());
        QVERIFY(!ConnectionInfo{}.isDirect());

        Node viewer, host;
        viewer.trust(host);
        ConnectionInfo info;
        info.route = ConnectionRoute::Negotiating;
        info.service = QStringLiteral("test");
        info.peerId = QStringLiteral("100000000001");
        info.peerKey = host.store.publicKey();
        info.sessionId = QByteArray(16, 's');
        info.control = false;
        QVERIFY(viewer.session.beginInternet(info));

        ConnectionInfo attached = info;
        attached.route = ConnectionRoute::DirectPort;
        attached.binding = QByteArray(32, 'b');
        attached.platform = int(localOS());
        auto *transport = new SessionTransport(
            attached, [](quint8, const QByteArray &) { return true; }, &viewer.session);
        QVERIFY(viewer.session.attachInternet(transport));
        QCOMPARE(viewer.session.route().route, ConnectionRoute::DirectPort);
        QVERIFY(viewer.session.route().isDirect());
        QVERIFY(viewer.session.internet());
        viewer.session.stop();
        QTRY_COMPARE(viewer.session.state(), DesktopSession::Idle);
    }

    void trustedChannelHandshakeDisconnect_data()
    {
        QTest::addColumn<bool>("closeNotify");
        QTest::newRow("tcp-eof") << false;
        QTest::newRow("tls-close-notify") << true;
    }

    void trustedChannelHandshakeDisconnect()
    {
        QFETCH(bool, closeNotify);
        Node node(QList<LanAddress>{});
        std::unique_ptr<QTcpSocket> peer, socket;
        QVERIFY(DesktopTransportTest::tcpPair(peer, socket));
        TrustedChannel channel(socket.release(), node.store, {}, nullptr, TrustedChannel::Mode::DataServer);
        QSignalSpy closed(&channel, &TrustedChannel::closed);
        QSignalSpy authenticated(&channel, &TrustedChannel::authenticated);
        channel.start();
        if (closeNotify) {
            // 对端在握手尚未完成时发送 TLS close_notify。
            const auto alert = QByteArray::fromHex("15030300020100");
            QCOMPARE(peer->write(alert), qint64(alert.size()));
        } else {
            peer->disconnectFromHost();
        }
        QTRY_COMPARE(closed.size(), 1);
        QCOMPARE(closed.first().at(0).toString(), TrustedChannel::tr("桌面连接已断开。"));
        QVERIFY(closed.first().at(1).toBool());
        QVERIFY(authenticated.isEmpty());
    }

    void trustedChannelRejectsUntrustedKey_data()
    {
        QTest::addColumn<bool>("serverTrustsClient");
        QTest::newRow("client-rejects-server") << true;
        QTest::newRow("server-rejects-client") << false;
    }

    void trustedChannelRejectsUntrustedKey()
    {
        QFETCH(bool, serverTrustsClient);
        Node viewer(QList<LanAddress>{}), host(QList<LanAddress>{});
        if (serverTrustsClient)
            host.trust(viewer);
        else
            viewer.trust(host);
        std::unique_ptr<QTcpSocket> client, server;
        QVERIFY(DesktopTransportTest::tcpPair(client, server));
        TrustedChannel sender(client.release(), viewer.store, host.store.publicKey(), nullptr, TrustedChannel::Mode::DataClient);
        TrustedChannel receiver(server.release(), host.store, {}, nullptr, TrustedChannel::Mode::DataServer);
        QSignalSpy senderClosed(&sender, &TrustedChannel::closed), receiverClosed(&receiver, &TrustedChannel::closed);
        receiver.start();
        sender.start();
        for (const auto *closed : {&senderClosed, &receiverClosed}) {
            QTRY_COMPARE(closed->size(), 1);
            QCOMPARE(closed->first().at(0).toString(), TrustedChannel::tr("双方设备身份验证失败，请检查配对记录。"));
            QVERIFY(!closed->first().at(1).toBool());
        }
    }

    void windowsConsoleHandoff_data()
    {
        QTest::addColumn<int>("source");
        QTest::addColumn<int>("physicalCount");
        for (auto os : {DesktopOS::macOS, DesktopOS::windows})
            for (int screens = 0; screens <= 2; ++screens)
                QTest::newRow(qPrintable(QStringLiteral("%1-%2-screens")
                    .arg(os == DesktopOS::macOS ? "macOS" : "Windows").arg(screens))) << int(os) << screens;
    }

    void windowsConsoleHandoff()
    {
        QFETCH(int, source);
        QFETCH(int, physicalCount);
        const auto links = loop();
        QVERIFY(!links.isEmpty());
        const auto mockCodecs = [] { return VideoCodecCapabilities{}; };
        Node viewer(links, mockCodecs, DesktopOS(source)), host(links, mockCodecs, DesktopOS::windows);
        viewer.trust(host);
        host.trust(viewer);
        QString error;
        QVERIFY(host.store.setDirectAccess(viewer.store.publicKey(), true, error));
        auto peer = host.target(true);
        peer.os = DesktopOS::windows;
        peer.desktop = DesktopAccess::Control;
        peer.initialMediaPrefs = true;
        QVERIFY(DesktopTransportTest::startViewer(viewer, host, peer, 22, true, true));
        QTRY_COMPARE(host.session.state(), DesktopSession::Sharing);
        QTRY_COMPARE(viewer.session.state(), DesktopSession::Viewing);
        QCOMPARE(host.session.peerOS(), DesktopOS(source));
        QCOMPARE(viewer.session.peerOS(), DesktopOS::windows);
        QVERIFY(host.session.authorizedForLockScreen());

        // 用模拟显示器和键鼠验证已配对设备在锁屏切换时的会话行为。
        QList<DesktopDisplay> outputs{{41, "UU", {1600,900}, true, "uu", DisplayOutput::OtherVirtual},
                                     {42, "WinDisc", {1024,768}, false, "rdp", DisplayOutput::Remote}};
        for (int i = 0; i < physicalCount; ++i)
            outputs.append({quint64(i + 1), "Monitor", {1920,1080}, i == 0, QString::number(i + 1)});
        auto plan = windowsDisplayPlan(outputs, VirtualDisplayMode::AutoWhenEmpty);
        QCOMPARE(plan.attach, physicalCount == 0);
        if (plan.attach) {
            outputs.append({33, "WWMM", {1920,1080}, false, "WWM0001", DisplayOutput::WwmmVirtual});
            plan = windowsDisplayPlan(outputs, VirtualDisplayMode::AutoWhenEmpty);
        }
        QCOMPARE(plan.screens.size(), qMax(physicalCount, 1));
        const auto initial = plan.screens.first().id;
        host.session.updateHostDisplays(plan.screens);
        QTRY_COMPARE(viewer.session.displayId(), initial);
        auto &hostTransition = DesktopTransportTest::screenTransition(host.session);
        auto &viewerTransition = DesktopTransportTest::screenTransition(viewer.session);
        QVERIFY(!hostTransition.isValid());
        QVERIFY(!viewerTransition.isValid());
        const auto picture = fixture();
        QVERIFY(!picture.isEmpty());
        QSignalSpy frames(&viewer.session, &DesktopSession::frame);
        auto present = [&] {
            const auto before = frames.size();
            host.session.sendFrame(picture, rtpTime(videoClockUs()), true);
            QTRY_VERIFY(frames.size() > before);
            viewer.session.picturePresented();
            QTRY_VERIFY(DesktopTransportTest::displayReady(host.session));
        };
        present();
        if (physicalCount == 2) {
            viewer.session.chooseDisplay(2);
            QTRY_COMPARE(viewer.session.displayId(), quint64(2));
            present();
        }
        const auto selected = viewer.session.displayId();
        QCOMPARE(hostDesktop(WindowsSessionState::Disconnected), HostDesktop::Lock);
        host.session.setHostScreenLocked(true);
        QVERIFY(hostTransition.isValid());
        QVERIFY(!host.session.dataLink().ready());
        host.session.updateHostDisplays({{UINT64_MAX, "Windows lock", {1280,720}, true, {}, DisplayOutput::SignIn}});
        QTRY_COMPARE(viewer.session.displayId(), UINT64_MAX);
        QVERIFY(DesktopTransportTest::signInDisplay(viewer.session));
        QVERIFY(viewerTransition.isValid());
        present();
        QSignalSpy input(&host.session, &DesktopSession::inputReceived);
        viewer.session.sendInput(keyEvent(InputKind::KeyDown, 4, 0, 'A'));
        QTRY_VERIFY(!input.isEmpty());
        QCOMPARE(hostDesktop(WindowsSessionState::Unlocked), HostDesktop::User);
        hostTransition.invalidate();
        viewerTransition.invalidate();
        QSignalSpy controlFrames(DesktopTransportTest::control(viewer.session), &TrustedChannel::message);
        host.session.setHostScreenLocked(false);
        QVERIFY(hostTransition.isValid());
        host.session.updateHostDisplays(plan.screens);
        QTRY_COMPARE(viewer.session.displayId(), selected);
        QVERIFY(!DesktopTransportTest::signInDisplay(viewer.session));
        QVERIFY(viewerTransition.isValid());
        QVERIFY(viewer.session.inScreenTransition());
        QVERIFY(DesktopTransportTest::firstVideoFrameInterval(viewer.session) == 3500 ||
                viewer.session.codec() != VideoCodec::HEVC);
        QVERIFY(std::any_of(controlFrames.cbegin(), controlFrames.cend(), [](const auto &args) {
            return args.first().toByteArray() == "K";
        }));
        QCOMPARE(viewer.session.state(), DesktopSession::Viewing);
        present();
        QVERIFY(host.store.setDirectAccess(viewer.store.publicKey(), false, error));
        QVERIFY(!host.session.authorizedForLockScreen());
    }

    void windowsConsoleIsolation()
    {
        using S = WindowsSessionState;
        QVERIFY(mayShowConsoleLock(S::Locked, true, false, false, true));
        QVERIFY(mayShowConsoleLock(S::Disconnected, true, false, true, true));
        QVERIFY(mayShowConsoleLock(S::Disconnected, false, true, true, true));
        QVERIFY(!mayShowConsoleLock(S::Disconnected, false, true, false, true));
        QVERIFY(!mayShowConsoleLock(S::Disconnected, false, false, true, true));
        QVERIFY(!mayShowConsoleLock(S::Locked, false, true, true, true));
        QVERIFY(!mayShowConsoleLock(S::Locked, true, false, false, false));
        QVERIFY(!mayShowConsoleLock(S::Unlocked, true, false, false, true));
        QVERIFY(!mayShowConsoleLock(S::Unknown, true, true, true, true));
        QCOMPARE(hostDesktop(S::Unknown), HostDesktop::Wait);
    }

    void windowsConsolePipe()
    {
#ifdef Q_OS_WIN
        QString invalidPipeDetail = QStringLiteral("旧诊断");
        QVERIFY(!authenticConsoleWorker(-1, &invalidPipeDetail));
        QCOMPARE(invalidPipeDetail, QStringLiteral("pipe:invalid"));
#endif
        std::unique_ptr<QLocalSocket> server;
        int changes = 0;
        auto client = DesktopTransportTest::mockBridge(server, [](qintptr, QString *) { return true; },
                                                       [&] { ++changes; });
        QVERIFY(client);
        QTRY_VERIFY(server->bytesAvailable() >= 12);
        QCOMPARE(server->readAll()[4], 'H');
        server->write(consolePacket('V'));
        QTRY_VERIFY(client->needsVirtualDisplay());
        client->input(InputEvent{}); // The viewer resets its modifiers when changing displays.
        int images = 0;
        auto capture = client->capture([&](QByteArray bytes, quint32 timestamp, bool key) {
            QCOMPARE(bytes, QByteArray("mock IDR"));
            QCOMPARE(timestamp, 42u);
            QVERIFY(key);
            ++images;
        }, VideoQuality::FullHD, VideoCodec::H264, VideoChroma::YUV420);
        QByteArray size(4, 0);
        qToBigEndian(quint16(1920), size.data());
        qToBigEndian(quint16(1080), size.data() + 2);
        const auto packet = consolePacket('D', size);
        server->write(packet.left(3));
        server->write(packet.mid(3));
        QTRY_COMPARE(client->size(), QSize(1920,1080));
        QVERIFY(!client->needsVirtualDisplay());
        QTRY_VERIFY(server->bytesAvailable() >= 12);
        const auto config = server->readAll();
        QCOMPARE(config[4], 'C');
        QByteArray frame(9, '\0');
        qToBigEndian(42u, frame.data() + 4);
        frame[8] = 1;
        frame += "mock IDR";
        server->write(consolePacket('F', frame)); // Delayed frame from an older capture generation.
        frame.replace(0, 4, config.mid(5,4));
        server->write(consolePacket('F', frame));
        QTRY_COMPARE(images, 1);
        const auto event = keyEvent(InputKind::KeyDown, 4, 0, 'A');
        client->input(event);
        QTRY_VERIFY(server->bytesAvailable() > 4);
        QCOMPARE(server->readAll(), consolePacket('I', packInput(event)));
        QCOMPARE(changes, 2);
        const auto reason = QStringLiteral("Windows 锁屏无法注入远程输入（error:5）。");
        const auto errorPacket = consolePacket('E', reason.toUtf8());
        server->write(errorPacket + errorPacket);
        QTRY_COMPARE(client->error(), reason);
        QCOMPARE(changes, 3);
        server.reset();
        QTRY_VERIFY(!client->size().isValid());
        client->poll();
        QCOMPARE(client->error(), reason);
        QCOMPARE(changes, 3);
        client.reset();
        int rejections = 0;
        auto rejected = DesktopTransportTest::mockBridge(server, [](qintptr, QString *detail) {
            *detail = QStringLiteral("owner:5");
            return false;
        }, [&] { ++rejections; });
        QVERIFY(rejected);
        QTRY_COMPARE(rejected->error(), QStringLiteral("Windows 会话服务身份校验失败（owner:5）。"));
        QCOMPARE(rejections, 1);
        QCOMPARE(server->bytesAvailable(), 0);
        auto unspecified = DesktopTransportTest::mockBridge(server, [](qintptr, QString *) { return false; }, {});
        QVERIFY(unspecified);
        QTRY_COMPARE(unspecified->error(), QStringLiteral("Windows 会话服务身份校验失败。"));
    }

    void windowsConsoleBitrate_data()
    {
        QTest::addColumn<bool>("supported");
        QTest::newRow("legacy") << false;
        QTest::newRow("bitrate") << true;
    }

    void windowsConsoleBitrate()
    {
        QFETCH(bool, supported);
        std::unique_ptr<QLocalSocket> server;
        auto client = DesktopTransportTest::mockBridge(server, [](qintptr, QString *) { return true; }, [] {});
        QVERIFY(client);
        QTRY_COMPARE(server->bytesAvailable(), 12);
        QCOMPARE(server->readAll()[4], 'H');
        auto capture = client->capture({}, VideoQuality::HD, VideoCodec::HEVC, VideoChroma::YUV420, 4000000);
        const auto dimensions = consolePacket('D', QByteArray::fromHex("07800438"));
        if (supported)
            server->write(consolePacket('B'));
        server->write(dimensions);
        auto config = QByteArray::fromHex("00000001ff0100");
        if (supported)
            config.append(QByteArray::fromHex("003d0900"));
        QTRY_COMPARE(server->bytesAvailable(), consolePacket('C', config).size());
        QCOMPARE(server->readAll(), consolePacket('C', config));

        // 旧进程必须仍然只收到原来的启动和刷新命令。新进程再次报告屏幕时沿用最新目标。
        capture->setBitrate(30000000);
        capture->refresh();
        const auto rate = QByteArray::fromHex("01c9c380");
        const auto update = (supported ? consolePacket('B', rate) : QByteArray{}) + consolePacket('R');
        QTRY_COMPARE(server->bytesAvailable(), update.size());
        QCOMPARE(server->readAll(), update);
        server->write(dimensions);
        if (supported)
            config.replace(7, 4, rate);
        QTRY_COMPARE(server->bytesAvailable(), consolePacket('C', config).size());
        QCOMPARE(server->readAll(), consolePacket('C', config));
    }

    void windowsConsolePipeRetriesTransientVerifyErrors_data()
    {
        QTest::addColumn<QString>("detail");
        QTest::newRow("invalid-pipe") << QStringLiteral("pipe:invalid");
        QTest::newRow("invalid-handle") << QStringLiteral("pipe:6");
        QTest::newRow("broken-pipe") << QStringLiteral("pipe:109");
        QTest::newRow("not-connected") << QStringLiteral("pipe:233");
        QTest::newRow("no-data") << QStringLiteral("pipe:232");
        QTest::newRow("owner-no-data") << QStringLiteral("owner:232");
        QTest::newRow("owner-not-connected") << QStringLiteral("owner:233");
        QTest::newRow("worker-exited") << QStringLiteral("open:87");
        QTest::newRow("image-partial-copy") << QStringLiteral("image:299");
    }

    void windowsConsolePipeRetriesTransientVerifyErrors()
    {
        QFETCH(QString, detail);
        QLocalServer server;
        const auto endpoint = QStringLiteral("wwmm-test-%1").arg(QUuid::createUuid().toString(QUuid::WithoutBraces));
        const bool listening = server.listen(endpoint);
#ifndef Q_OS_UNIX
        QVERIFY2(listening, qPrintable(server.errorString()));
#endif
        int attempts = 0, changes = 0;
        auto bridge = DesktopTransportTest::makeBridge(endpoint, [&](qintptr, QString *reason) {
            if (++attempts != 1)
                return true;
            *reason = detail;
            return false;
        }, [&] { ++changes; });
        const auto connectBridge = [&]() -> std::unique_ptr<QLocalSocket> {
            bridge->poll();
#ifdef Q_OS_UNIX
            if (!listening) {
                // 无法监听本地套接字的沙箱仍可把新连接交给桥接层验证。
                auto socket = std::make_unique<QLocalSocket>();
                if (!DesktopTransportTest::connectLocalBridge(*bridge, *socket)) return {};
                return socket;
            }
#endif
            if (!QTest::qWaitFor([&] { return server.hasPendingConnections(); })) return {};
            return std::unique_ptr<QLocalSocket>(server.nextPendingConnection());
        };

        auto first = connectBridge();
        QVERIFY(first);
        QTRY_COMPARE(attempts, 1);
        QTRY_COMPARE(first->state(), QLocalSocket::UnconnectedState);
        QCOMPARE(first->bytesAvailable(), 0);
        QVERIFY(bridge->error().isEmpty());
        QCOMPARE(changes, 0);

        auto second = connectBridge();
        QVERIFY(second);
        QTRY_COMPARE(attempts, 2);
        QTRY_COMPARE(second->bytesAvailable(), 12);
        QCOMPARE(second->readAll()[4], 'H');
        QByteArray dimensions(4, '\0');
        qToBigEndian(quint16(1280), dimensions.data());
        qToBigEndian(quint16(720), dimensions.data() + 2);
        second->write(consolePacket('D', dimensions));
        QTRY_COMPARE(bridge->size(), QSize(1280, 720));
        QCOMPARE(changes, 1);
        bridge->send('R');
        const auto refresh = consolePacket('R');
        QTRY_COMPARE(second->bytesAvailable(), refresh.size());
        QCOMPARE(second->readAll(), refresh);
        QVERIFY(bridge->error().isEmpty());
    }

    void windowsMonitorHotplug()
    {
        const DesktopDisplay own{33, "WWMM", {1920,1080}, true, "WWM0001", DisplayOutput::WwmmVirtual};
        const DesktopDisplay real{7, "USB-C Monitor", {2560,1440}, true, "dock-monitor"};
        const DesktopDisplay other{9, "GameViewer", {1920,1080}, false, "uu", DisplayOutput::OtherVirtual};
        const auto automatic = VirtualDisplayMode::AutoWhenEmpty;
        QCOMPARE(windowsDisplayPlan({other, own}, automatic).screens, QList{own});
        QCOMPARE(windowsDisplayPlan({real, own, other}, automatic).screens, QList{real});
        QCOMPARE(windowsDisplayPlan({real, own}, automatic, own.id).screens, (QList{real, own}));
        QVERIFY(windowsDisplayPlan({other}, automatic).attach);
        QVERIFY(windowsDisplayPlan({own}, automatic).retain);
        QVERIFY(!windowsDisplayPlan({}, VirtualDisplayMode::Disabled).attach);
        QVERIFY(windowsDisplayPlan({real}, VirtualDisplayMode::AlwaysOnShare).attach);
    }

    void virtualDisplaySettings()
    {
        QSettings settings;
        QCOMPARE(virtualDisplayMode(), VirtualDisplayMode::AutoWhenEmpty);
        QCOMPARE(virtualDisplayPreferredSize(), QSize(1920, 1080));
        QVERIFY(!virtualDisplayHiDPI());

        constexpr auto hiDpiKey = "desktop/virtualDisplayHiDPI";
        for (const bool enabled : {true, false}) {
            setVirtualDisplayHiDPI(enabled);
            QCOMPARE(virtualDisplayHiDPI(), enabled);
            QVERIFY(settings.contains(hiDpiKey));
            QCOMPARE(settings.value(hiDpiKey).toBool(), enabled);
        }
        settings.remove(hiDpiKey);

        for (const auto mode : {VirtualDisplayMode::AlwaysOnShare, VirtualDisplayMode::Disabled,
                                VirtualDisplayMode::AutoWhenEmpty}) {
            setVirtualDisplayMode(mode);
            QCOMPARE(virtualDisplayMode(), mode);
            QCOMPARE(settings.value("desktop/virtualDisplayMode").toInt(), int(mode));
        }
        settings.setValue("desktop/virtualDisplayMode", -1);
        QCOMPARE(virtualDisplayMode(), VirtualDisplayMode::AutoWhenEmpty);
        settings.remove("desktop/virtualDisplayMode");

        for (const auto size : {QSize(1280, 720), QSize(2560, 1440), QSize(3840, 2160),
                                QSize(1440, 900), QSize(1680, 1050), QSize(1920, 1200),
                                QSize(3840, 2400), QSize(1600, 1200), QSize(2048, 1536),
                                QSize(2752, 2064), QSize(3200, 2400)}) {
            setVirtualDisplayPreferredSize(size);
            settings.sync();
            QCOMPARE(virtualDisplayPreferredSize(), size);
            QCOMPARE(settings.value("desktop/virtualDisplayPreferredSize").toSize(), size);
        }
        settings.remove("desktop/virtualDisplayPreferredSize");
    }

    void virtualDisplayHiDPISupport_data()
    {
        QTest::addColumn<QSize>("size");
        QTest::addColumn<bool>("supported");
        QTest::newRow("hd") << QSize(1920, 1080) << true;
        QTest::newRow("1600x900") << QSize(1600, 900) << true;
        QTest::newRow("1440x900") << QSize(1440, 900) << true;
        QTest::newRow("1680x1050") << QSize(1680, 1050) << true;
        QTest::newRow("qhd") << QSize(2560, 1440) << false;
        QTest::newRow("1920x1200") << QSize(1920, 1200) << true;
        QTest::newRow("4k-16x9") << QSize(3840, 2160) << false;
        QTest::newRow("4k-16x10") << QSize(3840, 2400) << false;
        QTest::newRow("1600x1200") << QSize(1600, 1200) << true;
        QTest::newRow("2048x1536") << QSize(2048, 1536) << false;
        QTest::newRow("2752x2064") << QSize(2752, 2064) << false;
        QTest::newRow("3200x2400") << QSize(3200, 2400) << false;
        QTest::newRow("over-wide") << QSize(1921, 1080) << false;
        QTest::newRow("over-tall") << QSize(1920, 1201) << false;
        QTest::newRow("zero-width") << QSize(0, 1080) << false;
        QTest::newRow("zero-height") << QSize(1920, 0) << false;
        QTest::newRow("negative") << QSize(1920, -1) << false;
        QTest::newRow("invalid") << QSize{} << false;
        QTest::newRow("maximum-width") << QSize(std::numeric_limits<int>::max(), 1080) << false;
    }

    void virtualDisplayHiDPISupport()
    {
        QFETCH(QSize, size);
        QFETCH(bool, supported);
        QCOMPARE(virtualDisplaySupportsHiDPI(size), supported);
        QCOMPARE(effectiveVirtualDisplayHiDPI(size, true), supported);
        QVERIFY(!effectiveVirtualDisplayHiDPI(size, false));
    }

    void virtualDisplayInvalidSize_data()
    {
        QTest::addColumn<QSize>("size");
        QTest::newRow("small-width") << QSize(1279, 1080);
        QTest::newRow("small-height") << QSize(1920, 719);
        QTest::newRow("large-width") << QSize(3841, 2160);
        QTest::newRow("large-height") << QSize(3840, 2401);
        QTest::newRow("negative") << QSize(-1920, 1080);
        QTest::newRow("invalid") << QSize();
    }

    void virtualDisplayInvalidSize()
    {
        QFETCH(QSize, size);
        constexpr QSize defaultSize(1920, 1080);
        QSettings settings;
        constexpr auto key = "desktop/virtualDisplayPreferredSize";
        settings.setValue(key, size);
        QCOMPARE(virtualDisplayPreferredSize(), defaultSize);
        setVirtualDisplayPreferredSize(size);
        QCOMPARE(settings.value(key).toSize(), defaultSize);
        QCOMPARE(virtualDisplayPreferredSize(), defaultSize);
        settings.remove(key);
    }

    void virtualDisplayPlan_data()
    {
        QTest::addColumn<bool>("hasPhysicalDisplays");
        QTest::addColumn<bool>("lidClosed");
        QTest::addColumn<bool>("hasExternalPhysical");
        QTest::addColumn<VirtualDisplayPlan>("automatic");
        QTest::addColumn<VirtualDisplayPlan>("always");
        constexpr VirtualDisplayPlan disabled;
        constexpr VirtualDisplayPlan virtualOnly{true, false, true};
        constexpr VirtualDisplayPlan mirrored{true, true, true};
        QTest::newRow("headless-open-internal") << false << false << false << virtualOnly << virtualOnly;
        QTest::newRow("headless-open-external") << false << false << true << virtualOnly << virtualOnly;
        QTest::newRow("headless-closed-internal") << false << true << false << virtualOnly << mirrored;
        QTest::newRow("headless-closed-external") << false << true << true << virtualOnly << virtualOnly;
        QTest::newRow("physical-open-internal") << true << false << false << disabled << virtualOnly;
        QTest::newRow("physical-open-external") << true << false << true << disabled << virtualOnly;
        QTest::newRow("physical-closed-internal") << true << true << false << mirrored << mirrored;
        QTest::newRow("physical-closed-external") << true << true << true << disabled << virtualOnly;
    }

    void virtualDisplayPlan()
    {
        QFETCH(bool, hasPhysicalDisplays);
        QFETCH(bool, lidClosed);
        QFETCH(bool, hasExternalPhysical);
        QFETCH(VirtualDisplayPlan, automatic);
        QFETCH(VirtualDisplayPlan, always);
        QCOMPARE(planVirtualDisplay(VirtualDisplayMode::Disabled, hasPhysicalDisplays, lidClosed, hasExternalPhysical),
                 VirtualDisplayPlan{});
        QCOMPARE(planVirtualDisplay(VirtualDisplayMode::AutoWhenEmpty, hasPhysicalDisplays, lidClosed, hasExternalPhysical),
                 automatic);
        QCOMPARE(planVirtualDisplay(VirtualDisplayMode::AlwaysOnShare, hasPhysicalDisplays, lidClosed, hasExternalPhysical),
                 always);
    }

    void macDisplayPlan()
    {
        const DesktopDisplay builtIn{1, "内置屏", {1920, 1200}, true, "internal"};
        const DesktopDisplay external{2, "外接屏", {2560, 1440}, false, "external"};
        const DesktopDisplay own{3, "WWMM Virtual Display", {1920, 1080}, false, "wwmm", DisplayOutput::WwmmVirtual};
        const DesktopDisplay uu{4, "UU Remote", {1920, 1080}, true, "uu", DisplayOutput::OtherVirtual};
        const auto automatic = VirtualDisplayMode::AutoWhenEmpty;
        const auto always = VirtualDisplayMode::AlwaysOnShare;
        const auto disabled = VirtualDisplayMode::Disabled;
        const auto check = [](const MacDisplayPlan &plan, const QList<DesktopDisplay> &screens,
                              bool needVirtual, bool attach, bool mirror) {
            QCOMPARE(plan.screens, screens);
            QCOMPARE(plan.needVirtualDisplay, needVirtual);
            QCOMPARE(plan.attach, attach);
            QCOMPARE(plan.preferVirtualDisplay, needVirtual);
            QCOMPARE(plan.mirrorBuiltIn, mirror);
        };
        check(wwmm::macDisplayPlan({builtIn}, automatic, false, false), {builtIn}, false, false, false);
        check(wwmm::macDisplayPlan({uu, builtIn, own, external}, automatic, false, true),
              {builtIn, external}, false, false, false);
        check(wwmm::macDisplayPlan({external, own, uu}, automatic, true, true, false, own.id),
              {external, own}, false, false, false);
        check(wwmm::macDisplayPlan({uu}, automatic, false, false), {}, true, true, false);
        check(wwmm::macDisplayPlan({uu, own}, automatic, false, false), {own}, true, false, false);
        check(wwmm::macDisplayPlan({builtIn, uu}, automatic, true, false), {}, true, true, true);
        check(wwmm::macDisplayPlan({builtIn, uu, own}, automatic, true, false), {own}, true, false, true);
        check(wwmm::macDisplayPlan({}, automatic, true, false), {}, true, true, true);
        // 开盖时内置屏可能仍在镜像组中，此时保留正在采集的虚拟屏并解除镜像。
        check(wwmm::macDisplayPlan({own}, automatic, false, false, true, own.id), {own}, false, false, false);
        check(wwmm::macDisplayPlan({external, uu}, always, false, true), {external}, true, true, false);
        check(wwmm::macDisplayPlan({builtIn, own, uu}, always, true, false), {builtIn, own}, true, false, true);
        check(wwmm::macDisplayPlan({uu, own, external}, disabled, false, true, false, own.id),
              {external}, false, false, false);
        check(wwmm::macDisplayPlan({uu, own}, disabled, true, false), {}, false, false, false);
    }

#ifdef Q_OS_MACOS
    void macVirtualDisplayDriverStatus()
    {
        const auto status = virtualDisplayDriverStatus();
        QVERIFY2(status.supported && status.installed && !status.requiresInstall, qPrintable(status.detail));
        QVERIFY(!status.detail.isEmpty());
    }

    void macDisplayDetection()
    {
        // 返回值取决于测试机器，只验证合盖和外接屏查询可安全完成。
        isLidClosed();
        hasExternalPhysicalDisplay();
    }
#endif

#ifdef Q_OS_WIN
    void windowsVirtualDisplayFirstFrame()
    {
        if (!qEnvironmentVariableIsSet("WWMM_TEST_WINDOWS_VIRTUAL_CAPTURE"))
            QSKIP("Requires an interactive Windows desktop and the installed WWMM virtual display driver.");
        auto monitor = createVirtualDisplayController();
        QString error;
        QVERIFY2(monitor->create({1280, 720, 60, false}, &error), qPrintable(error));
        QTRY_VERIFY_WITH_TIMEOUT(monitor->displayId(), 6000);
        const auto id = monitor->displayId();
        const auto displays = desktopDisplays();
        const auto screen = std::find_if(displays.begin(), displays.end(), [id](const auto &d) { return d.id == id; });
        QVERIFY(screen != displays.end());
        const auto expected = desktopSize(screen->pixels);

        struct CaptureResult {
            QSemaphore ready;
            std::atomic_bool reported{false};
            QSize picture;
            QString error;
        };
        // 每次用新的采集线程重新打开 WGC，模拟查看端重连。
        for (bool cursor : {true, false, false}) {
            auto result = std::make_shared<CaptureResult>();
            auto capture = captureDesktop([result](QByteArray frame, quint32, bool key) {
                if (key && !result->reported.exchange(true)) {
                    result->picture = videoPictureSize(frame, VideoCodec::H264);
                    result->ready.release();
                }
            }, [result](QString failure) {
                if (!result->reported.exchange(true)) {
                    result->error = std::move(failure);
                    result->ready.release();
                }
            },
                id, VideoQuality::FullHD, cursor, {}, 30);
            QElapsedTimer deadline;
            deadline.start();
            bool completed;
            while (!(completed = result->ready.tryAcquire(1, 100)) && !deadline.hasExpired(5000))
                capture->refresh();
            capture.reset();
            QVERIFY(completed);
            QVERIFY2(result->error.isEmpty(), qPrintable(result->error));
            QCOMPARE(result->picture, expected);
        }
    }
#endif

    void offscreenShareSkipsVirtualDisplay()
    {
        if (QGuiApplication::platformName() != QStringLiteral("offscreen"))
            QSKIP("此测试需要 Qt 离屏平台。");
        setVirtualDisplayMode(VirtualDisplayMode::AlwaysOnShare);
        const auto links = loop();
        QVERIFY(!links.isEmpty());
        const auto capabilities = [] { return VideoCodecCapabilities{}; };
        Node viewer(links, capabilities), host(links, capabilities);
        viewer.trust(host);
        host.trust(viewer);
        Discovery discovery(host.probe, {}, QStringLiteral("共享端"));
        QWidget window;
        QMenu settings(&window);
        DesktopControls controls(host.session, discovery, &settings, &window);
        const auto listener = host.probe.endpoints().value(0, {links.first(), 3511});
        NearbyDevice peer{host.store.publicKey(), "Peer", localOS(), {listener.link.address, listener.port}, listener.link};
        QVERIFY(DesktopTransportTest::startViewer(viewer, host, peer, 20, false));
        QTRY_COMPARE(host.session.state(), DesktopSession::Requested);
        host.session.accept();
        QTRY_COMPARE(viewer.session.state(), DesktopSession::Viewing);
        QCOMPARE(host.session.state(), DesktopSession::Sharing);
        QVERIFY(host.session.displays().isEmpty());
        QVERIFY(DesktopTransportTest::offscreenShareHasNoNativeResources(controls));
        viewer.session.stop();
        QTRY_COMPARE(host.session.state(), DesktopSession::Idle);
        QVERIFY(DesktopTransportTest::offscreenShareHasNoNativeResources(controls));
        QSettings().remove("desktop/virtualDisplayMode");
    }

    void metalPresentationFeedback()
    {
        for (bool visible : {false, true}) {
            QVERIFY(!confirmsMetalPresentation(false, visible, 0, true));
            QVERIFY(!confirmsMetalPresentation(false, visible, -1, false));
            QVERIFY(confirmsMetalPresentation(false, visible, 1, false));
        }
        QVERIFY(!confirmsMetalPresentation(true, true, 0, false));
        QVERIFY(confirmsMetalPresentation(true, true, 0, true));
        QVERIFY(confirmsMetalPresentation(true, true, 1, false));
        QVERIFY(!confirmsMetalPresentation(true, false, 0, true));
        QVERIFY(!confirmsMetalPresentation(true, false, 1, false));
    }

    void softwareDisplayAperture()
    {
        const QSize coded{1920, 1088}, picture{1920, 1080};
        const QRect full(QPoint{}, coded), visible(QPoint{}, picture), offset(0, 8, 1920, 1080);
        QCOMPARE(softwareDisplayArea(coded, picture, offset, full), offset);
        QCOMPARE(softwareDisplayArea(coded, picture, {0, 9, 1920, 1080}, offset), offset);
        QCOMPARE(softwareDisplayArea(coded, picture, full, {}), visible);
        QCOMPARE(softwareDisplayArea(coded, picture, {}, {}), visible);
    }

    void softwareYuvFrame_data()
    {
        QTest::addColumn<bool>("planar");
        QTest::addColumn<bool>("bottomUp");
        QTest::newRow("nv12") << false << false;
        QTest::newRow("iyuv") << true << false;
        QTest::newRow("nv12-negative-stride") << false << true;
        QTest::newRow("iyuv-negative-stride") << true << true;
    }

    void softwareYuvFrame()
    {
        QFETCH(bool, planar);
        QFETCH(bool, bottomUp);
        QByteArray data;
        auto plane = [&](QByteArray hex, int pitch) {
            const auto rows = QByteArray::fromHex(hex);
            for (qsizetype pos = 0; pos < rows.size(); pos += pitch)
                data.append(rows.constData() + (bottomUp ? rows.size() - pitch - pos : pos), pitch);
        };
        // 可见区域从奇数行列起步，跨越四个色度块；行尾和最后一行都不应上屏。
        plane("10101010eeeeeeee" "10103f3feeeeeeee" "ebeb2020eeeeeeee" "51515151eeeeeeee", 8);
        if (planar) {
            plane("8066eeee" "80f0eeee", 4);
            plane("80f0eeee" "8076eeee", 4);
        } else {
            plane("808066f0eeeeeeee" "8080f076eeeeeeee", 8);
        }
        SoftwareVideoFrame frame{planar ? SoftwarePixelFormat::IYUV : SoftwarePixelFormat::NV12,
                                 {4, 4}, {1, 1, 3, 2}, bottomUp ? -8 : 8};
        std::array<quint8, 24> output{};
        const std::span bytes(reinterpret_cast<const quint8 *>(data.constData()), size_t(data.size()));
        QVERIFY(frame.copyBgra(bytes, output));
        const auto expected = QByteArray::fromHex("000000ff 0001ffff 0001ffff ffffffff ff0001ff ff0001ff");
        QCOMPARE(QByteArrayView(reinterpret_cast<const char *>(output.data()), output.size()), expected);
        const auto used = bytes.size() - (planar ? 2 : 4);
        QVERIFY(frame.copyBgra(bytes.first(used), output));
        QVERIFY(!frame.copyBgra(bytes.first(used - 1), output));
        QVERIFY(!frame.copyBgra(bytes, std::span(output).first(23)));
        frame.visible = {3, 0, 2, 2};
        QVERIFY(!frame.copyBgra(bytes, output));
    }

    void softwareRgbFrame()
    {
        SoftwareVideoFrame frame{SoftwarePixelFormat::RGB32, {2, 2}, {1, 0, 1, 2}, -12};
        const std::array<quint8, 24> bytes{0, 0, 0, 0, 1, 2, 3, 255, 9, 9, 9, 9,
                                           0, 0, 0, 0, 4, 5, 6, 255, 9, 9, 9, 9};
        std::array<quint8, 8> output{};
        const std::array<quint8, 8> expected{4, 5, 6, 255, 1, 2, 3, 255};
        QVERIFY(frame.copyBgra(bytes, output));
        QCOMPARE(output, expected);
        frame.stride = -4;
        QVERIFY(!frame.copyBgra(bytes, output));
        frame.visible = {};
        QVERIFY(!frame.copyBgra({}, output));
    }

    void presentationOcclusion_data()
    {
        QTest::addColumn<QWindow::Visibility>("visibility");
        QTest::addColumn<VideoCodec>("codec");
        QTest::newRow("hevc-minimized") << QWindow::Minimized << VideoCodec::HEVC;
        QTest::newRow("hevc-hidden") << QWindow::Hidden << VideoCodec::HEVC;
        QTest::newRow("hevc-occluded") << QWindow::Windowed << VideoCodec::HEVC;
        QTest::newRow("h264-occluded") << QWindow::Windowed << VideoCodec::H264;
    }

    void presentationOcclusion()
    {
        if (QGuiApplication::platformName() != QStringLiteral("offscreen"))
            QSKIP("此测试需要 Qt 离屏平台。");
        QFETCH(QWindow::Visibility, visibility);
        QFETCH(VideoCodec, codec);
        PresentationTestSession session;
        QVERIFY(session.open(codec));
        auto *viewer = session.controls.viewer();
        QVERIFY(viewer->isVisible());
        QSignalSpy notices(&session.view, &DesktopSession::notice);
        const auto frame = codec == VideoCodec::HEVC ? hevcKeyframe() : fixture();
        const auto hardwareLimit = DesktopTransportTest::hardwareLimit(session.share);

        QVERIFY(session.deliver(frame));
        session.checkPresentation(0);
        if (visibility == QWindow::Minimized) {
            viewer->showMinimized();
            QVERIFY(viewer->isMinimized());
        } else if (visibility == QWindow::Hidden) {
            viewer->hide();
            QVERIFY(!viewer->isVisible());
        } else {
            session.player()->occluded = true;
        }

        for (int elapsed : {1000, 7000, 14000}) {
            QVERIFY(session.deliver(frame));
            const int redraws = session.player()->redraws;
            session.checkPresentation(elapsed);
            QVERIFY(notices.isEmpty());
            QCOMPARE(session.player()->redraws - redraws, visibility == QWindow::Windowed ? 1 : 0);
        }
        for (auto *peer : {&session.view, &session.share}) {
            QCOMPARE(peer->codec(), codec);
            QCOMPARE(peer->quality(), VideoQuality::QHD);
            QCOMPARE(peer->qualityLimit(), VideoQuality::QHD);
            QCOMPARE(peer->frameRate(), 30);
        }
        QCOMPARE(DesktopTransportTest::hardwareLimit(session.share), hardwareLimit);

        viewer->showNormal();
        QVERIFY(viewer->isVisible() && !viewer->isMinimized());
        session.player()->occluded = false;
        session.checkPresentation(14000);
        QVERIFY(notices.isEmpty());
    }

    void hevcPresentationTimeout_data()
    {
        QTest::addColumn<bool>("firstPresented");
        QTest::addColumn<bool>("switchFormat");
        QTest::newRow("first-frame") << false << false;
        QTest::newRow("after-first-frame") << true << false;
        QTest::newRow("after-format-switch") << true << true;
    }

    void hevcPresentationTimeout()
    {
        if (QGuiApplication::platformName() != QStringLiteral("offscreen"))
            QSKIP("此测试需要 Qt 离屏平台。");
        QFETCH(bool, firstPresented);
        QFETCH(bool, switchFormat);
        PresentationTestSession session;
        const auto startingCodec = switchFormat ? VideoCodec::H264 : VideoCodec::HEVC;
        QVERIFY(session.open(startingCodec));
        const auto hevcFrame = hevcKeyframe();
        if (firstPresented) {
            QVERIFY(session.deliver(switchFormat ? fixture() : hevcFrame));
            auto *player = session.player();
            player->presented(player->stamp);
            QTRY_VERIFY(DesktopTransportTest::displayReady(session.share));
            session.checkPresentation(0);
        }
        if (switchFormat) {
            session.view.chooseVideoFormat(VideoCodec::HEVC, VideoChroma::YUV420);
            QTRY_VERIFY(session.player() && session.player()->formatChanges == 1);
        }
        QVERIFY(session.controls.viewer()->isVisible());
        QCOMPARE(session.view.codec(), VideoCodec::HEVC);
        QVERIFY(session.deliver(hevcFrame));

        QSignalSpy notices(&session.view, &DesktopSession::notice);
        const int timeout = firstPresented && !switchFormat ? 6500 : 900;
        session.checkPresentation(0);
        session.checkPresentation(timeout);
        QVERIFY(notices.isEmpty());
        QCOMPARE(session.view.codec(), VideoCodec::HEVC);
        QCOMPARE(session.view.quality(), VideoQuality::QHD);

        session.checkPresentation(timeout + 1);
        QCOMPARE(notices.size(), 1);
        QTRY_COMPARE(session.view.codec(), VideoCodec::H264);
        QCOMPARE(session.view.quality(), VideoQuality::QHD);
    }

    void viewerRedrawsAfterRestore()
    {
        DesktopViewer viewer;
        const auto *video = viewer.findChild<QWidget *>("videoContainer");
        QVERIFY(video && video->parentWidget());
        const auto *picturePage = video->parentWidget();
        QVERIFY(picturePage->autoFillBackground());
        QCOMPARE(picturePage->palette().color(QPalette::Window), QColor(Qt::black));
        viewer.show();
        QTRY_VERIFY(viewer.inputSurface()->isExposed());
        const QSize original = viewer.size();
        viewer.showMinimized();
        QVERIFY(viewer.isMinimized());
        QCOMPARE(viewer.size(), original);

        QSignalSpy viewport(&viewer, &DesktopViewer::viewportChanged);
        viewer.showNormal();
        QVERIFY(!viewer.isMinimized());
        QCOMPARE(viewer.size(), original);
        QVERIFY(!viewport.isEmpty());
    }

    void shortcutMapping_data()
    {
        QTest::addColumn<bool>("macSource");
        QTest::addColumn<bool>("cross");
        QTest::addColumn<bool>("terminal");
        QTest::addColumn<int>("mods");
        QTest::addColumn<int>("letter");
        QTest::addColumn<QList<int>>("expected");
        QTest::newRow("mac-to-windows-copy") << true << true << false << 8 << int('C') << QList<int>{224, 6};
        QTest::newRow("windows-to-mac-copy") << false << true << false << 1 << int('C') << QList<int>{227, 6};
        QTest::newRow("mac-to-windows-bold") << true << true << false << 8 << int('B') << QList<int>{224, 5};
        QTest::newRow("mac-to-windows-redo")
            << true << true << false << 10 << int('Z') << QList<int>{224, 28};
        QTest::newRow("windows-to-mac-redo")
            << false << true << false << 1 << int('Y') << QList<int>{225, 227, 29};
        QTest::newRow("mac-terminal-copy")
            << true << true << true << 8 << int('C') << QList<int>{224, 225, 6};
        QTest::newRow("windows-terminal-copy")
            << false << true << true << 3 << int('C') << QList<int>{227, 6};
        QTest::newRow("terminal-interrupt") << false << true << true << 1 << int('C') << QList<int>{224, 6};
        QTest::newRow("mac-to-mac") << true << false << false << 8 << int('C') << QList<int>{227, 6};
        QTest::newRow("windows-to-windows") << false << false << false << 1 << int('C') << QList<int>{224, 6};
    }

    void shortcutMapping()
    {
        QFETCH(bool, macSource);
        QFETCH(bool, cross);
        QFETCH(bool, terminal);
        QFETCH(int, mods);
        QFETCH(int, letter);
        QFETCH(QList<int>, expected);
        const auto source = macSource ? DesktopOS::macOS : DesktopOS::windows;
        const auto target = macSource != cross ? DesktopOS::macOS : DesktopOS::windows;
        RecordingSink sink;
        HostInput host(source, target, sink);
        host.setFocus(terminal ? InputFocus::Terminal : InputFocus::Text);
        quint8 held = 0;
        for (int i = 0; i < 8; ++i) {
            if (!(mods & (1 << i)))
                continue;
            held |= quint8(1 << i);
            QVERIFY(host.apply(keyEvent(InputKind::KeyDown, quint8(224 + i), held)));
        }
        QVERIFY(sink.keys.isEmpty());
        auto key = quint8(4 + letter - 'A');
        QVERIFY(host.apply(keyEvent(InputKind::KeyDown, key, held, quint8(letter))));
        QCOMPARE(sink.keys, expected);
        // Release must follow the original binding even after the foreground app changed.
        host.setFocus(InputFocus::Raw);
        QVERIFY(host.apply(keyEvent(InputKind::KeyUp, key, held)));
        for (int i = 0; i < 8; ++i) {
            if (!(mods & (1 << i)))
                continue;
            held &= ~quint8(1 << i);
            QVERIFY(host.apply(keyEvent(InputKind::KeyUp, quint8(224 + i), held)));
        }
        QCOMPARE(sink.keys.size(), 2 * expected.size());
        for (auto usage : expected)
            QVERIFY(sink.keys.contains(-usage));
    }

    void mappedMacKeyboard()
    {
        RecordingSink sink;
        HostInput host(DesktopOS::windows, DesktopOS::macOS, sink);
        host.setFocus(InputFocus::Text);
        auto send = [&](InputKind kind, quint8 usage, quint8 mods) {
            auto key = keyEvent(kind, usage, mods);
            key.macKeyboard = true;
            auto packet = readInput(packInput(key));
            return packet && packet->macKeyboard && host.apply(*packet);
        };
        using enum InputKind;
        QVERIFY(send(KeyDown, 226, 4));     // Left Alt immediately presses Command.
        QVERIFY(send(KeyDown, 43, 4));
        QVERIFY(send(KeyUp, 43, 4));
        QCOMPARE(sink.keys, QList<int>({227, 43, -43}));
        QVERIFY(send(KeyDown, 225, 6));     // Reverse direction during the same switch.
        QVERIFY(send(KeyDown, 43, 6));
        QVERIFY(send(KeyUp, 43, 6));
        QVERIFY(send(KeyUp, 225, 4));
        QVERIFY(send(KeyUp, 226, 0));
        QCOMPARE(sink.keys, QList<int>({227, 43, -43, 225, 43, -43, -225, -227}));
        sink.keys.clear();
        QVERIFY(send(KeyDown, 230, 0x40));
        QVERIFY(send(KeyDown, 231, 0xc0)); // Right Alt + right Win + K, no action lookup.
        QVERIFY(send(KeyDown, 14, 0xc0));
        QVERIFY(host.apply(InputEvent{}));
        QCOMPARE(sink.keys, QList<int>({231, 230, 14, -14, -230, -231}));
        sink.keys.clear();
        QVERIFY(send(KeyDown, 224, 1));
        QVERIFY(send(KeyDown, 6, 1));      // Control+C in a text field remains Control+C.
        QVERIFY(send(KeyUp, 6, 1));
        QVERIFY(send(KeyUp, 224, 0));
        QCOMPARE(sink.keys, QList<int>({224, 6, -6, -224}));
        sink.keys.clear();
        QVERIFY(host.apply(keyEvent(KeyDown, 6, 1, 'C'))); // Toggle back to office mode.
        QCOMPARE(sink.keys, QList<int>({227, 6}));

        auto paste = keyEvent(KeyDown, 25, 4, 'V');
        paste.macKeyboard = true;
        QVERIFY(paste.isPasteShortcut(DesktopOS::windows));
        paste.mods = 1;
        QVERIFY(!paste.isPasteShortcut(DesktopOS::windows));
        paste.mods = 12;
        QVERIFY(!paste.isPasteShortcut(DesktopOS::windows));
    }

    void windowsKeyMapping()
    {
        QCOMPARE(hidKey(DesktopOS::windows, 0x136), quint8(229));
        QCOMPARE(hidKey(DesktopOS::windows, 0x145), quint8(83));
        QCOMPARE(nativeKeyCode(DesktopOS::windows, 229), 0x36);
        QCOMPARE(nativeKeyCode(DesktopOS::windows, 57), 0x3a);
        QCOMPARE(nativeKeyCode(DesktopOS::windows, 83), 0x45);

        constexpr std::array<quint32, 8> virtualKeys{0xa2, 0xa0, 0xa4, 0x5b, 0xa3, 0xa1, 0xa5, 0x5c};
        for (std::size_t i = 0; i < virtualKeys.size(); ++i) {
            const auto vk = virtualKeys[i];
            QCOMPARE(windowsKeyUsage(vk, 0, false), quint8(224 + i));
            QCOMPARE(windowsKeyUsage(vk, 0x1e, true), quint8(224 + i));
        }
        QCOMPARE(windowsKeyUsage(0x13, 0, false), quint8(72));
        QCOMPARE(windowsKeyUsage(0x90, 0, false), quint8(83));
        QCOMPARE(windowsKeyUsage(0xa1, 0x36, true), quint8(229));
        QCOMPARE(windowsKeyUsage(0x90, 0x45, true), quint8(83));
        QCOMPARE(windowsKeyUsage(0xa2, 0x21d, false), quint8(0));
        QCOMPARE(windowsKeyUsage(0x41, 0x1e, false), quint8(4));
        QCOMPARE(windowsKeyUsage(0x10, 0x36, true), quint8(229));
        QCOMPARE(windowsKeyUsage(0x00, 0x45, true), quint8(83));
        QCOMPARE(windowsKeyUsage(0x27, 0xe04d, true), quint8(79));
        QCOMPARE(windowsKeyUsage(0x66, 0x4d, false), quint8(94));
        QCOMPARE(windowsKeyUsage(0x41, 0, false), quint8(0));
    }

    void windowsRightShiftCombinations_data()
    {
        QTest::addColumn<bool>("macTarget");
        QTest::addColumn<bool>("macKeyboard");
        QTest::newRow("Windows") << false << false;
        QTest::newRow("Mac") << true << false;
        QTest::newRow("Mac-mapped") << true << true;
    }

    void windowsRightShiftCombinations()
    {
        QFETCH(bool, macTarget);
        QFETCH(bool, macKeyboard);
        const auto target = macTarget ? DesktopOS::macOS : DesktopOS::windows;
        RecordingSink sink;
        HostInput host(DesktopOS::windows, target, sink);
        host.setFocus(InputFocus::Text);
        auto send = [&](InputKind kind, quint8 usage, quint8 mods, quint8 letter = 0) {
            auto event = keyEvent(kind, usage, mods, letter);
            event.macKeyboard = macKeyboard;
            const auto packet = readInput(packInput(event));
            return packet && host.apply(*packet);
        };
        using enum InputKind;
        const auto shift = windowsKeyUsage(0xa1, 0x36, true);
        const auto shiftBit = modifierBit(shift);
        for (const auto usage : {windowsKeyUsage(0x41, 0x1e, false), windowsKeyUsage(0x31, 0x02, false),
                                 windowsKeyUsage(0x27, 0x4d, true)}) {
            QVERIFY(send(KeyDown, shift, shiftBit));
            QVERIFY(send(KeyDown, usage, shiftBit));
            QVERIFY(send(KeyUp, usage, shiftBit));
            QVERIFY(send(KeyUp, shift, 0));
            QCOMPARE(sink.keys, QList<int>({229, usage, -int(usage), -229}));
            sink.keys.clear();
        }

        constexpr quint8 control = 224;
        const auto controlBit = modifierBit(control);
        const auto shortcutMods = quint8(controlBit | shiftBit);
        const int targetControl = macTarget && !macKeyboard ? 227 : control;
        QVERIFY(send(KeyDown, control, controlBit));
        QVERIFY(send(KeyDown, shift, shortcutMods));
        QVERIFY(send(KeyDown, 6, shortcutMods, 'C'));
        QVERIFY(send(KeyUp, 6, shortcutMods, 'C'));
        QVERIFY(send(KeyUp, control, shiftBit));
        QVERIFY(send(KeyUp, shift, 0));
        QCOMPARE(sink.keys, QList<int>({targetControl, 229, 6, -6, -targetControl, -229}));
    }

    void cursorVisibilityAfterTyping()
    {
        CursorVisibilityState cursor;
        cursor.keyboardInput(true, 1.0);
        QVERIFY(cursor.observeSystemVisibility(true, 1.05));
        QVERIFY(!cursor.observeSystemVisibility(false, 1.1));
        QVERIFY(!cursor.observeSystemVisibility(false, 3.0));
        cursor.pointerActivity(false);
        QVERIFY(cursor.observeSystemVisibility(false, 3.1));

        cursor.keyboardInput(false, 3.2);
        QVERIFY(!cursor.observeSystemVisibility(false, 3.3));
        cursor.pointerActivity(false);
        QVERIFY(cursor.observeSystemVisibility(false, 3.4));
        QVERIFY(cursor.observeSystemVisibility(true, 3.5));
        QVERIFY(!cursor.observeSystemVisibility(false, 3.6));
        cursor.pointerActivity(false);
        QVERIFY(!cursor.observeSystemVisibility(false, 3.7));

        cursor.keyboardInput(true, 4.0);
        QVERIFY(!cursor.observeSystemVisibility(false, 4.1));
        cursor.pointerActivity(true);
        QVERIFY(cursor.observeSystemVisibility(true, 4.2));
        QVERIFY(!cursor.observeSystemVisibility(false, 4.3));
    }

    void cursorVisibilityWithoutRecentInput()
    {
        CursorVisibilityState cursor;
        QVERIFY(!cursor.observeSystemVisibility(false, 1.0));
        cursor.pointerActivity(false);
        QVERIFY(!cursor.observeSystemVisibility(false, 1.1));
        cursor.keyboardInput(false, 1.2);
        QVERIFY(!cursor.observeSystemVisibility(false, 1.3));
        cursor.pointerActivity(false);
        QVERIFY(!cursor.observeSystemVisibility(false, 1.4));

        cursor.keyboardInput(true, 2.0);
        QVERIFY(!cursor.observeSystemVisibility(false, 3.0));
        cursor.pointerActivity(false);
        QVERIFY(!cursor.observeSystemVisibility(false, 3.1));

        cursor.keyboardInput(true, 4.0);
        QVERIFY(!cursor.observeSystemVisibility(false, 4.1));
        cursor.pointerActivity(false);
        QVERIFY(cursor.observeSystemVisibility(false, 4.2));
        cursor = {};
        QVERIFY(!cursor.observeSystemVisibility(false, 4.3));
        cursor.pointerActivity(false);
        QVERIFY(!cursor.observeSystemVisibility(false, 4.4));
    }

    void remoteSystemShortcuts_data()
    {
        QTest::addColumn<bool>("macSource");
        QTest::addColumn<bool>("macTarget");
        QTest::newRow("mac-to-mac") << true << true;
        QTest::newRow("windows-to-windows") << false << false;
        QTest::newRow("windows-to-mac") << false << true;
        QTest::newRow("mac-to-windows") << true << false;
    }

    void remoteSystemShortcuts()
    {
        QFETCH(bool, macSource);
        QFETCH(bool, macTarget);
        const auto source = macSource ? DesktopOS::macOS : DesktopOS::windows;
        const auto target = macTarget ? DesktopOS::macOS : DesktopOS::windows;
        using enum RemoteShortcut;
        const QList<QPair<RemoteShortcut, QList<int>>> shortcuts{
            {SwitchApp, {macTarget ? 227 : 226, 43, -43, macTarget ? -227 : -226}},
            {LockScreen, macTarget ? QList<int>{224, 227, 20, -20, -224, -227} : QList<int>{227, 15, -15, -227}},
            {Search, macTarget ? QList<int>{227, 44, -44, -227} : QList<int>{227, 22, -22, -227}},
            {Overview, macTarget ? QList<int>{224, 82, -82, -224} : QList<int>{227, 43, -43, -227}},
            {ShowDesktop, macTarget ? QList<int>{68, -68} : QList<int>{227, 7, -7, -227}}};
        RecordingSink sink;
        HostInput host(source, target, sink);
        host.setFocus(InputFocus::Text);
        for (const auto &[shortcut, expected] : shortcuts) {
            if (!macSource && macTarget) {
                auto mapped = keyEvent(InputKind::KeyUp, 226, 0);
                mapped.macKeyboard = true;
                QVERIFY(host.apply(mapped));
            }
            for (const auto &event : remoteShortcutEvents(shortcut, target)) {
                const auto packet = readInput(packInput(event));
                QVERIFY(packet && !packet->macKeyboard);
                QVERIFY(applyRemoteInput(host, sink, *packet, macSource && !macTarget));
            }
            QCOMPARE(sink.keys, expected);
            for (const int usage : sink.keys)
                QVERIFY(nativeKeyCode(target, quint8(qAbs(usage))) >= 0);
            host.release();
            QCOMPARE(sink.keys, expected);
            sink.keys.clear();
        }
        if (macSource && !macTarget) {
            for (const auto &event : remoteShortcutEvents(Overview, target))
                QVERIFY(applyRemoteInput(host, sink, event, false));
            QCOMPARE(sink.keys, QList<int>({226, 43, -43, -226}));
        }
    }

    void textAndRelease()
    {
        RecordingSink sink;
        HostInput host(DesktopOS::macOS, DesktopOS::windows, sink);
        host.setFocus(InputFocus::Text);
        const QString value = QString(59, u'文') + QStringLiteral("😀确认中文");
        InputEvent event;
        event.kind = InputKind::Text;
        for (const auto &chunk : inputTextChunks(value)) {
            event.text = chunk;
            auto parsed = readInput(packInput(event));
            QVERIFY(parsed);
            QVERIFY(host.apply(*parsed));
        }
        QCOMPARE(sink.inserted, value);
        QVERIFY(host.apply(keyEvent(InputKind::KeyDown, 225, 2)));
        QVERIFY(host.apply(keyEvent(InputKind::KeyDown, 79, 2)));
        event.kind = InputKind::ButtonDown;
        event.mods = 2;
        QVERIFY(host.apply(event));
        QVERIFY(host.apply(InputEvent{}));
        QCOMPARE(sink.keys, QList<int>({225, 79, -79, -225}));
        QCOMPARE(sink.mouse, QList<InputKind>({InputKind::ButtonDown, InputKind::ButtonUp}));
        sink.keys.clear();
        QVERIFY(host.apply(keyEvent(InputKind::KeyDown, 80, 8)));
        QVERIFY(host.apply(keyEvent(InputKind::KeyUp, 80, 8)));
        QCOMPARE(sink.keys, QList<int>({74, -74})); // Command+Left to Home.
        QVERIFY(!screenPoint({100, 2}, {201, 201}, {201, 101}, false));
        auto p = screenPoint({100, 100}, {201, 201}, {201, 101}, false);
        QVERIFY(p);
        QCOMPARE(p->x, 32768);
        QCOMPARE(p->y, 32768);
        p = screenPoint({210, 9}, {201, 201}, {201, 101}, true);
        QVERIFY(p);
        QCOMPARE(p->x, 65535);
        const VideoViewport panned{true, {100, 40}};
        auto edge = screenPoint({99, 59}, {100, 60}, {200, 100}, false, panned);
        QVERIFY(edge && edge->x == 65535 && edge->y == 65535);
        QCOMPARE(p->y, 0);
    }
    void rtpRoundTrip()
    {
        auto input = fixture();
        bool idr = false;
        QVERIFY(validAccessUnit(input, idr));
        QVERIFY(idr);
        quint16 seq = 65534;
        auto packets = packetizeVideo(input, true, seq, 42);
        QVERIFY(packets.size() > 2);
        QList<QByteArray> payloads;
        for (const auto &p : packets) {
            QVERIFY(p.size() <= 1200);
            payloads << p.mid(20);
        }
        const auto decoded = assembleVideo(payloads);
        QCOMPARE(h264Units(decoded), h264Units(input));
        QCOMPARE(desktopSize({3840, 2160}), QSize(1920, 1080));
        QCOMPARE(desktopSize({1080, 1920}), QSize(606, 1080));
    }
    void hevc420Probe()
    {
        constexpr auto hevc = VideoCodec::HEVC;
        const auto probe = hevc420ProbeFrame();
        bool key = false;
        QVERIFY(validAccessUnit(probe, key, hevc, VideoChroma::YUV420));
        QVERIFY(key);
        QCOMPARE(videoPictureSize(probe, hevc), QSize(256, 192));
        QVERIFY(!validAccessUnit(probe, key, hevc, VideoChroma::YUV444));
        const auto units = nalUnits(probe);
        QCOMPARE(units.size(), 4);
        QCOMPARE((quint8(units[0][0]) >> 1) & 63, 32);
        QCOMPARE((quint8(units[1][0]) >> 1) & 63, 33);
        QCOMPARE((quint8(units[2][0]) >> 1) & 63, 34);
        QCOMPARE((quint8(units[3][0]) >> 1) & 63, 20);
    }
    void hevcRtpAndParser()
    {
        constexpr auto hevc = VideoCodec::HEVC;
        const auto idr = hevcKeyframe();
        const auto delta = QByteArray::fromHex("000000010201d00978810c96dfc0");
        bool key = false;
        QVERIFY(validAccessUnit(idr, key, hevc, VideoChroma::YUV420) && key);
        QCOMPARE(videoPictureSize(idr, hevc), QSize(128, 96));
        QVERIFY(!validAccessUnit(idr, key, hevc, VideoChroma::YUV444));
        QVERIFY(validAccessUnit(hevc444ProbeFrame(), key, hevc, VideoChroma::YUV444) && key);
        QVERIFY(validAccessUnit(delta, key, hevc) && !key);
        QVERIFY(!videoPictureSize(delta, hevc).isValid());
        const auto units = nalUnits(idr);
        QCOMPARE(units.size(), 5);
        const auto prefix = QByteArray::fromHex("00000001");
        QByteArray configuration(23, '\0'), parameterSets;
        configuration[0] = 1;
        configuration[21] = 3;
        configuration[22] = 3;
        for (int i = 0; i < 3; ++i) {
            const auto nal = units[i];
            configuration.append(char(0x80 | (32 + i))).append(QByteArray::fromHex("0001"));
            char length[2];
            qToBigEndian(quint16(nal.size()), length);
            configuration.append(length, 2).append(nal);
            parameterSets.append(prefix).append(nal);
        }
        int lengthSize = 0;
        QCOMPARE(videoParameterSets(configuration, hevc, lengthSize), parameterSets);
        QCOMPARE(lengthSize, 4);
        QByteArray box(4, '\0');
        box.append("hvcC").append(configuration);
        qToBigEndian(quint32(box.size()), box.data());
        QCOMPARE(videoParameterSets(box, hevc, lengthSize), parameterSets);
        QVERIFY(videoParameterSets(configuration.chopped(1), hevc, lengthSize).isEmpty());
        QVERIFY(videoParameterSets(box.chopped(1), hevc, lengthSize).isEmpty());
        QCOMPARE(videoParameterSets(parameterSets, hevc, lengthSize), parameterSets);
        QCOMPARE(lengthSize, 0);
        auto sample = prefix;
        qToBigEndian(quint32(units[3].size()), sample.data());
        sample.append(units[3]);
        auto combined = parameterSets;
        QVERIFY(appendLengthPrefixedNals(combined, sample, 4));
        QCOMPARE(nalUnits(combined), units.first(4));
        QVERIFY(!appendLengthPrefixedNals(combined, sample + '\0', 4));
        QCOMPARE(nalUnits(combined), units.first(4));
        for (int missing = 0; missing < 3; ++missing) {
            QByteArray without;
            for (qsizetype i = 0; i < units.size(); ++i)
                if (i != missing)
                    without.append(prefix).append(units[i]);
            QVERIFY(!validAccessUnit(without, key, hevc));
        }
        for (auto hex : {"02", "8201ae", "0200ae", "6001ae", "6201ae", "420100"})
            QVERIFY(!validAccessUnit(prefix + QByteArray::fromHex(hex) + delta, key, hevc));
        QCOMPARE(qualityBitrate(VideoQuality::FullHD, 60, hevc), 14400000);
        QCOMPARE(qualityBitrate(VideoQuality::UHD, 120, hevc, VideoChroma::YUV444), 80500000);

        quint16 seq = 65534;
        const auto single = packetizeVideo(delta, false, seq, 9000, hevc);
        QCOMPARE(single.size(), 1);
        QCOMPARE(assembleVideo({single.first().mid(20)}, hevc), delta);
        QList<QByteArray> payloads, fragments;
        const auto packets = packetizeVideo(idr, true, seq, 12000, 16, hevc);
        for (qsizetype i = 0; i < packets.size(); ++i) {
            const auto &p = packets[i];
            QCOMPARE(quint8(p[1]) & 127, 97);
            QCOMPARE(qFromBigEndian<quint16>(p.constData() + 2), quint16(65535 + i));
            QCOMPARE(qFromBigEndian<quint32>(p.constData() + 4), 12000u);
            QCOMPARE(quint8(p[17]), 0x20 | (i == 0 ? 0x80 : 0) | (i + 1 == packets.size() ? 0x40 : 0));
            payloads.append(p.mid(20));
            if (((quint8(p[20]) >> 1) & 63) == 49)
                fragments.append(payloads.last());
        }
        QVERIFY(!payloads.isEmpty() && ((quint8(payloads.first()[0]) >> 1) & 63) == 48);
        QVERIFY(fragments.size() >= 3);
        QCOMPARE(assembleVideo(payloads, hevc), idr);
        const auto begin = fragments.first(), mid = fragments[1], end = fragments.last();
        auto bad = begin;
        bad[2] |= char(0x40);
        auto wrongType = mid, wrongLayer = end;
        wrongType[2] ^= 1;
        wrongLayer[1] ^= 8;
        const QList<QList<QByteArray>> malformed{
            {end}, {begin}, {begin, begin, end}, {bad}, {begin, wrongType, end},
            {begin, wrongLayer}, {begin, single.first().mid(20), end}, {begin.left(3), end},
            {QByteArray::fromHex("6201b001")}, {QByteArray::fromHex("6001")},
            {QByteArray::fromHex("6001000000020201")}, {QByteArray::fromHex("600100056001")},
            {QByteArray::fromHex("60010002600100020201")}, {QByteArray::fromHex("600100020201")}};
        for (const auto &parts : malformed)
            QVERIFY(assembleVideo(parts, hevc).isEmpty());
        auto large = QByteArray(maxAccessUnit - 4, 'x');
        large[0] = 2;
        large[1] = 1;
        QCOMPARE(assembleVideo({large}, hevc).size(), maxAccessUnit);
        QVERIFY(assembleVideo({large, large}, hevc).isEmpty());
        QVERIFY(assembleVideo({begin, mid + large, end}, hevc).isEmpty());
        QVERIFY(assembleVideo(QList<QByteArray>(maxFragments + 1, delta.mid(4)), hevc).isEmpty());
    }

    void malformedProtocolFuzzBoundaries()
    {
        const auto prefix = QByteArray::fromHex("00000001");
        const auto good = QByteArray::fromHex("419a202e818c");
        const auto nonce = QByteArray(probeNonceSize, 'n');
        const auto reply = probeReply(probeRequest(nonce), localOS());
        InputEvent move;
        move.kind = InputKind::Move;
        move.point = {123, 456};
        const auto input = packInput(move);
        QVERIFY(readInput(input) && readProbeReply(reply, nonce));
        for (qsizetype n = 0; n < input.size(); ++n)
            QVERIFY(!readInput(input.left(n)));
        for (qsizetype n = 0; n < reply.size(); ++n)
            QVERIFY(!readProbeReply(reply.left(n), nonce));
        for (int byte : {0, 5, 6, 7, 12}) {
            auto bad = reply;
            bad[byte] = char(0xff);
            QVERIFY(!readProbeReply(bad, nonce));
        }
        const QList<QByteArray> brokenStreams{{}, "abc", prefix, "x" + prefix + good,
            prefix + good + prefix, prefix + prefix + good, (prefix + good).repeated(257),
            prefix + QByteArray(maxAccessUnit, 'a')};
        for (const auto &stream : brokenStreams) {
            QVERIFY(h264Units(stream).isEmpty());
            QVERIFY(nalUnits(stream).isEmpty());
            for (auto codec : {VideoCodec::H264, VideoCodec::HEVC}) {
                bool key = false;
                QVERIFY(!validAccessUnit(stream, key, codec));
                QVERIFY(!videoPictureSize(stream, codec).isValid());
            }
        }
        for (auto codec : {VideoCodec::H264, VideoCodec::HEVC}) {
            const bool hevc = codec == VideoCodec::HEVC;
            const auto single = hevc ? QByteArray::fromHex("0201d00978811c958027a0") : good;
            QCOMPARE(assembleVideo({single}, codec), prefix + single);
            const auto fu = QByteArray::fromHex(hevc ? "6201" : "5c");
            const auto begin = fu + char(0x81) + 'a', mid = fu + char(1) + 'b', end = fu + char(0x41) + 'c';
            const auto ap = QByteArray::fromHex(hevc ? "6001" : "58");
            const auto member = transferNumber(quint16(single.size())) + single;
            QCOMPARE(assembleVideo({ap + member + member}, codec), (prefix + single).repeated(2));
            QVERIFY(!assembleVideo({begin, mid, end}, codec).isEmpty());
            const QList<QList<QByteArray>> invalid{
                {{}}, {single.left(hevc ? 2 : 1)}, {ap}, {single, ap}, {ap + member + char(0)},
                {ap + QByteArray::fromHex("0000") + member}, {ap + member.chopped(1)},
                {begin}, {mid}, {end}, {begin, begin, end}, {begin, single, end}, {begin, ap + member, end},
                {fu + char(0xc1) + 'a'}, {begin, fu + char(0x42) + 'b'}, {begin.chopped(1), end}};
            for (const auto &parts : invalid)
                QVERIFY(assembleVideo(parts, codec).isEmpty());
            const auto large = single + QByteArray(maxAccessUnit - 4 - single.size(), char(0xee));
            QCOMPARE(assembleVideo({large}, codec).size(), maxAccessUnit);
            QVERIFY(assembleVideo({large + 'a'}, codec).isEmpty());
            QVERIFY(assembleVideo(QList<QByteArray>(maxFragments + 1, single), codec).isEmpty());
        }
        const auto pathLimit = QString(512, u'a');
        QVERIFY(sanitizeRelativeTransferPath(pathLimit));
        QVERIFY(!sanitizeRelativeTransferPath(pathLimit + u'a'));
        std::mt19937 random(0x195eed);
        for (int i = 0; i < 512; ++i) {
            QByteArray noise(int(random() % 260), Qt::Uninitialized);
            for (auto &c : noise)
                c = char(random() & 255u);
            // 固定破坏一个结构条件，随机化其余字节，让每条拒绝断言都有明确依据。
            const auto garbage = 'x' + noise;
            QVERIFY(!readInput(garbage));
            QVERIFY(!readProbeReply(garbage, nonce));
            QVERIFY(nalUnits(garbage).isEmpty() && h264Units(garbage).isEmpty());
            QVERIFY(!sanitizeRelativeTransferPath(QString::fromUtf8(noise) + u"/../entry"));
            auto badInput = input;
            badInput[1] = char(0x7f);
            badInput.replace(2, input.size() - 2, noise);
            QVERIFY(!readInput(badInput));
            for (auto codec : {VideoCodec::H264, VideoCodec::HEVC}) {
                const auto nal = QByteArray::fromHex(codec == VideoCodec::H264 ? "e7" : "c201") + noise;
                bool key = false;
                QVERIFY(!validAccessUnit(prefix + nal, key, codec));
                QVERIFY(!videoPictureSize(prefix + nal, codec).isValid());
                QVERIFY(assembleVideo({nal}, codec).isEmpty());
                const auto ap = QByteArray::fromHex(codec == VideoCodec::H264 ? "78" : "6001");
                QVERIFY(assembleVideo({ap + transferNumber(quint16(noise.size() + 1)) + noise}, codec).isEmpty());
            }
        }

        Node a, b;
        a.trust(b);
        b.trust(a);
        SessionDataTestLink link(a, b);
        QVERIFY(link.open());
        auto &side = link.receiver;
        const auto id = QByteArray(16, 'i');
        const auto offer = 'O' + id + transferNumber(quint64(3)) + "a.bin";
        auto feed = [&](const QByteArray &f) { SessionDataTestLink::deliver(side, f); };
        for (int n = 17; n <= 25; ++n) {
            feed(offer.left(n));
            QVERIFY(side.ready() && side.fileState() == SessionData::NoFile);
        }
        for (const auto &invalid : QList<QByteArray>{
                 'O' + id + transferNumber(quint64(-1)) + "a.bin",
                 'F' + id + transferNumber(quint64(1)) + transferNumber(quint32(0)) + "dir",
                 'F' + id + transferNumber(quint64(0)) + transferNumber(quint32(20001)) + "dir",
                 'O' + id + transferNumber(quint64(1)) + QByteArray::fromHex("c0af")}) {
            feed(invalid);
            QCOMPARE(side.fileState(), SessionData::NoFile);
        }
        for (int i = 0; i < 40; ++i) {
            feed(offer);
            QCOMPARE(side.fileState(), SessionData::Offered);
            feed("D" + QByteArray(16, 'j') + "old");
            QCOMPARE(side.fileState(), SessionData::Offered);
            QByteArray payload(int(random() % 96), 'x');
            for (auto &c : payload)
                c = char(random() & 255u);
            const char opcode = QByteArrayView("DPZrmhY")[i % 7];
            feed(opcode + id + payload);
            QVERIFY(side.ready() && side.fileState() == SessionData::NoFile);
            QCOMPARE(side.progress(), 0);
        }
        // 接收端逐级拒绝符号链接；macOS 的临时目录可能经由 /var 访问。
        const auto destinationPath = QFileInfo(b.dir.path()).canonicalFilePath();
        QVERIFY(!destinationPath.isEmpty());
        const QDir destination(destinationPath);
        const auto target = destination.filePath("received.bin");
        feed(offer);
        QCOMPARE(side.fileState(), SessionData::Offered);
        side.acceptFile(target);
        QVERIFY(QTest::qWaitFor([&] { return side.fileState() == SessionData::Receiving; }, 3000));
        feed('D' + id + "four");
        QCOMPARE(side.fileState(), SessionData::NoFile);
        QVERIFY(!QFileInfo::exists(target));
        feed('F' + id + transferNumber(quint64(2)) + transferNumber(quint32(1)) + "dir");
        QCOMPARE(side.fileState(), SessionData::Offered);
        side.acceptDirectory(destination.filePath("receive"));
        QVERIFY(QTest::qWaitFor([&] { return side.fileState() == SessionData::Receiving; }, 3000));
        feed('N' + id + transferNumber(quint64(-1)) + "entry");
        QCOMPARE(side.fileState(), SessionData::NoFile);
        const auto source = a.dir.filePath("source.bin");
        QVERIFY(writeFile(source, "abc"));
        link.sender.offerFile(source);
        QVERIFY(QTest::qWaitFor([&] { return side.fileState() == SessionData::Offered; }, 3000));
        const auto active = SessionDataTestLink::transferId(link.sender);
        SessionDataTestLink::deliver(link.sender, 'R' + active + transferNumber(quint64(-1)) + QByteArray(32, 'x'));
        QCOMPARE(link.sender.fileState(), SessionData::NoFile);
        QVERIFY(QTest::qWaitFor([&] { return side.fileState() == SessionData::NoFile; }, 3000));
        feed({});
        QVERIFY(SessionDataTestLink::stopped(side));
        QVERIFY(!QFileInfo::exists(target + ".wwmm-part"));
    }

    void repeatedSessionLifecycleStress()
    {
        const auto links = loop();
        QVERIFY(!links.isEmpty());
        const auto capabilities = [] { return VideoCodecCapabilities{true, true, false, false}; };
        std::atomic_int workers{0}, finished{0};
        Node viewer(links, capabilities), host(links, capabilities);
        viewer.trust(host);
        host.trust(viewer);
        auto &view = viewer.session;
        auto &share = host.session;
        const auto avc = fixture(), hevc = hevcKeyframe();
        const auto path = host.dir.filePath("round.bin");
        QVERIFY(writeFile(path, QByteArray(4096, 'x')));
        QSignalSpy frames(&view, &DesktopSession::frame);
        QSignalSpy inputs(&share, &DesktopSession::inputReceived);
        QSignalSpy requests(&view, &DesktopSession::keyframeNeeded);
        QSignalSpy hostNotices(&share, &DesktopSession::notice), viewerNotices(&view, &DesktopSession::notice);
        const auto wait = [](auto pred) { return QTest::qWaitFor(pred, 3000); };
        QTcpServer portProbe;
        const bool loopback = portProbe.listen(QHostAddress::LocalHost, 0);
        portProbe.close();
        for (int round = 0; round < 25; ++round) {
            VideoLink *viewerLink = nullptr;
#ifdef Q_OS_UNIX
            auto localMedia = std::make_shared<DesktopTransportTest::SocketPair>();
            if (!loopback) {
                QVERIFY(localMedia->openDatagrams());
                const int capacity = 256 * 1024;
                for (int fd : localMedia->fd)
                    QVERIFY(::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &capacity, sizeof(capacity)) == 0);
            }
            auto factory = [&, localMedia](bool sending, QObject *parent) -> VideoLink * {
#else
            QVERIFY(loopback);
            auto factory = [&](bool sending, QObject *parent) -> VideoLink * {
#endif
                ++workers;
                connect(QThread::currentThread(), &QThread::finished, parent, [&] { ++finished; }, Qt::DirectConnection);
                VideoLink *link;
#ifdef Q_OS_UNIX
                if (!loopback) {
                    auto *media = new DesktopTransportTest(sending, parent);
                    media->useLocalDatagrams(localMedia->fd[sending ? 0 : 1]);
                    link = media;
                } else
#endif
                    link = new VideoLink(sending, parent);
                if (!sending)
                    viewerLink = link;
                return link;
            };
            DesktopTransportTest::factory(view, factory);
            DesktopTransportTest::factory(share, factory);
            if (loopback) {
                auto peer = host.target();
                peer.extendedDesktop = peer.richMedia = peer.adaptiveVideo = peer.cursorVisibility = true;
                peer.rttProbe = peer.frameRateControl = peer.codecNegotiation = true;
                view.view(peer, true);
            }
#ifdef Q_OS_UNIX
            else {
                // 系统禁止监听 IP 端口时，在本地套接字对上传输相同的 TLS 记录和 SRTP 数据报。
                DesktopTransportTest::SocketPair stream;
                QVERIFY(::socketpair(AF_UNIX, SOCK_STREAM, 0, stream.fd) == 0);
                auto *server = new DesktopTransportTest::LocalSocket(&share);
                auto *client = new DesktopTransportTest::LocalSocket(&view);
                QVERIFY(server->adopt(stream.fd[0]) && client->adopt(stream.fd[1]));
                DesktopTransportTest::startLocalViewer(view, client, links.first(), host.store.publicKey());
                QVERIFY(wait([&] { return server->bytesAvailable() >= 4; }));
                QCOMPARE(server->read(4), QByteArray("WMV3"));
                emit host.probe.desktopRequested(server, links.first());
            }
#endif
            QVERIFY(wait([&] { return share.state() == DesktopSession::Requested; }));
            auto *client = DesktopTransportTest::control(view);
            auto *server = DesktopTransportTest::control(share);
            QVERIFY(client && server);
            QCOMPARE(client->tlsVersion(), QStringLiteral("TLS 1.3"));
            QCOMPARE(server->tlsVersion(), client->tlsVersion());
            QCOMPARE(client->peerKey(), host.store.publicKey());
            QCOMPARE(server->peerKey(), viewer.store.publicKey());
            share.accept();
            const quint64 display = quint64(round + 1);
            share.updateHostDisplays({{display, "Main", {2560, 1440}, true, "panel"}});
            QVERIFY(wait([&] { return view.state() == DesktopSession::Viewing && view.displayId() == display; }));
            QVERIFY(view.codecProtocol() && share.codecProtocol());
            QCOMPARE(view.codec(), VideoCodec::HEVC);
            auto deliver = [&](const QByteArray &frame) {
                const auto count = frames.size();
                const auto stamp = rtpTime(videoClockUs());
                share.sendFrame(frame, stamp, true);
                if (!wait([&] { return frames.size() == count + 1; }) || frames.last()[1].toUInt() != stamp ||
                    nalUnits(frames.last()[0].toByteArray()) != nalUnits(frame))
                    return false;
                view.picturePresented();
                return true;
            };
            auto diagnostics = [&] {
                return QStringLiteral("第 %1 轮，已收 %2 帧，共享端 %3，查看端 %4")
                    .arg(round + 1).arg(frames.size())
                    .arg(hostNotices.isEmpty() ? QString{} : hostNotices.last()[0].toString(),
                         viewerNotices.isEmpty() ? QString{} : viewerNotices.last()[0].toString());
            };
            QVERIFY2(deliver(hevc), qPrintable(diagnostics()));
            view.chooseQuality(VideoQuality::QHD);
            view.chooseFrameRate(30);
            view.chooseVideoFormat(VideoCodec::H264, VideoChroma::YUV420);
            QVERIFY(wait([&] { return view.quality() == VideoQuality::QHD && view.frameRate() == 30 &&
                                       view.codec() == VideoCodec::H264; }));
            QVERIFY2(deliver(avc), qPrintable(diagnostics()));
            view.chooseVideoFormat(VideoCodec::HEVC, VideoChroma::YUV420);
            QVERIFY(wait([&] { return view.codec() == VideoCodec::HEVC && share.codec() == VideoCodec::HEVC; }));
            QVERIFY2(deliver(hevc), qPrintable(diagnostics()));
            view.enableSound(true);
            share.enableSound(true);
            QVERIFY(wait([&] { return view.sound() && share.sound(); }));
            std::array<float, 3 * AudioStream::frames> tone;
            for (size_t i = 0; i < tone.size(); ++i)
                tone[i] = float(0.4 * std::sin(double(i) * 0.1));
            share.sound()->capture(tone.data(), tone.data(), 1, int(tone.size()));
            QVERIFY(wait([&] {
                std::array<float, AudioStream::frames * 2> pcm{};
                view.sound()->render(pcm.data(), AudioStream::frames);
                return std::any_of(pcm.begin(), pcm.end(), [](float v) { return std::abs(v) > 0.01f; });
            }));
            inputs.clear();
            view.sendInput(keyEvent(InputKind::KeyDown, 4, 0, 'A'));
            view.sendInput(keyEvent(InputKind::KeyUp, 4, 0, 'A'));
            InputEvent pointer;
            pointer.kind = InputKind::Move;
            pointer.point = {quint16(round), 1234};
            view.sendInput(pointer);
            // TLS 保证按键顺序，UDP 指针移动可能穿插其中，也可能重复到达。
            const auto hasInput = [&](InputKind kind) {
                return std::any_of(inputs.cbegin(), inputs.cend(), [&](const QVariantList &args) {
                    const auto event = args.first().value<InputEvent>();
                    return event.kind == kind && (kind != InputKind::Move || event.point == pointer.point);
                });
            };
            QVERIFY(wait([&] {
                return hasInput(InputKind::KeyDown) && hasInput(InputKind::KeyUp) && hasInput(InputKind::Move);
            }));
            QList<InputKind> keyKinds;
            for (const auto &args : inputs) {
                const auto event = args.first().value<InputEvent>();
                if (event.kind == InputKind::KeyDown || event.kind == InputKind::KeyUp) {
                    keyKinds.append(event.kind);
                    QCOMPARE(event.key, quint8(4));
                    QCOMPARE(event.letter, quint8('A'));
                }
            }
            QCOMPARE(keyKinds, (QList{InputKind::KeyDown, InputKind::KeyUp}));
#ifdef Q_OS_UNIX
            if (!loopback)
                QVERIFY(SessionDataTestLink::openLocal(view.dataLink(), share.dataLink(), true, true));
#endif
            QVERIFY(wait([&] { return view.dataLink().ready() && share.dataLink().ready(); }));
            share.dataLink().offerFile(path);
            QVERIFY(wait([&] { return view.dataLink().fileState() == SessionData::Offered; }));
            // 把旧代媒体通知留在主线程队列中，再关闭连接。
            const auto before = frames.size(), oldRequests = requests.size();
            QVERIFY(viewerLink);
            QVERIFY(QMetaObject::invokeMethod(viewerLink, [&] {
                emit viewerLink->frameReady(hevc, rtpTime(videoClockUs()), VideoCodec::HEVC);
                emit viewerLink->keyframeNeeded();
            }, Qt::BlockingQueuedConnection));
            if (round % 2 == 0) {
                view.stop();
            } else {
                auto *socket = client->findChild<QTcpSocket *>();
                QVERIFY(socket);
                socket->abort();
                QVERIFY(wait([&] { return view.state() == DesktopSession::Interrupted; }));
                view.stop();
            }
            QVERIFY(wait([&] { return share.state() == DesktopSession::Idle; }));
            QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            QCOMPARE(frames.size(), before);
            QCOMPARE(requests.size(), oldRequests);
            QCOMPARE(frames.size(), 3 * (round + 1));
            QCOMPARE(workers.load(), 2 * (round + 1));
            QCOMPARE(finished.load(), workers.load());
            for (auto *session : {&view, &share}) {
                QVERIFY(DesktopTransportTest::stopped(*session));
                QVERIFY(SessionDataTestLink::stopped(session->dataLink()));
                QVERIFY(!session->sound());
                DesktopTransportTest::factory(*session, {});
            }
        }
    }

    void directFrameSender()
    {
        const auto links = loop();
        QVERIFY(!links.isEmpty());
        QSemaphore written, paused, resume;
        QList<quint32> stamps;
        const auto capabilities = [] { return VideoCodecCapabilities{}; };
        Node viewer(links, capabilities);
        auto host = std::make_unique<Node>(links, capabilities);
        viewer.trust(*host);
        host->trust(viewer);
        auto &share = host->session;
        auto &view = viewer.session;
        const auto listener = host->probe.endpoints().value(0, {links.first(), 3511});
        NearbyDevice peer{host->store.publicKey(), "Peer", localOS(), {listener.link.address, listener.port}, listener.link};
        peer.extendedDesktop = true;
        QVERIFY(!share.directFrameSender());
        QVERIFY(DesktopTransportTest::startViewer(viewer, *host, peer, 12, false));
        DesktopTransportTest *link = nullptr;
        DesktopTransportTest::factory(share, [&](bool sending, QObject *parent) {
            link = new DesktopTransportTest(sending, parent);
            link->send = [&](const QByteArray &wire) {
                if (wire.size() >= 12 && quint8(wire[1]) == (0x80 | 96)) {
                    stamps << qFromBigEndian<quint32>(wire.constData() + 4);
                    written.release();
                }
                return true;
            };
            return link;
        });
        QTRY_COMPARE(share.state(), DesktopSession::Requested);
        share.accept();
        share.updateHostDisplays({{1, "主屏", {1920, 1080}, true, "main"}});
        QTRY_COMPARE(view.displayId(), 1u);
        QVERIFY(link);
        QPointer<VideoLink> media(link);
        QCOMPARE(link->thread()->objectName(), QStringLiteral("wwmm-video-net"));
        QSignalSpy requests(&share, &DesktopSession::keyframeNeeded);
        QSignalSpy controlFrames(DesktopTransportTest::control(view), &TrustedChannel::message);
        const auto key = fixture();
        QVERIFY(!key.isEmpty());
        const auto delta = QByteArray::fromHex("00000001419a202e818c");
        const auto send = share.directFrameSender();
        QVERIFY(send);
        const auto stamp = rtpTime(videoClockUs());
        auto sentStamps = [&] {
            QList<quint32> snapshot;
            QMetaObject::invokeMethod(link, [&] { snapshot = stamps; }, Qt::BlockingQueuedConnection);
            return snapshot;
        };

        // 等到网络线程实际发包，期间主线程不处理任何 Qt 事件。
        std::thread([&] { send(key, stamp, true); }).join();
        QVERIFY(written.tryAcquire(1, 3000));
        QTRY_VERIFY(DesktopTransportTest::stillFrameActive(share));

        {
            const auto unblock = qScopeGuard([&] { resume.release(); });
            QVERIFY(QMetaObject::invokeMethod(link, [&] {
                paused.release();
                resume.acquire();
            }, Qt::QueuedConnection));
            QVERIFY(paused.tryAcquire(1, 3000));
            std::thread([&] {
                for (quint32 offset = 1; offset <= 5; ++offset)
                    send(delta, stamp + offset, false);
            }).join();
            QCOMPARE(requests.size(), 0);
        }
        QVERIFY(written.tryAcquire(3, 3000));
        QTRY_COMPARE(requests.size(), 1);
        QCOMPARE(sentStamps(), (QList{stamp, stamp + 1, stamp + 2, stamp + 3}));

        QByteArray still(5, 'F');
        qToBigEndian(stamp + 5, still.data() + 1);
        QTRY_VERIFY(std::any_of(controlFrames.cbegin(), controlFrames.cend(), [&](const auto &args) {
            return args.first().toByteArray() == still;
        }));
        QVERIFY(!DesktopTransportTest::stillFrameActive(share));
        std::thread([&] {
            send(delta, stamp + 6, false);
            send(key, stamp + 7, true);
        }).join();
        QVERIFY(written.tryAcquire(1, 3000));
        QCOMPARE(sentStamps(), (QList{stamp, stamp + 1, stamp + 2, stamp + 3, stamp + 7}));

        QCoreApplication::sendPostedEvents(&share, QEvent::MetaCall);
        QVERIFY(DesktopTransportTest::stillFrameActive(share));
        share.updateHostDisplays({{2, "副屏", {1680, 1050}, true, "side"}});
        QVERIFY(!DesktopTransportTest::stillFrameActive(share));
        std::thread([&] { send(key, stamp + 8, true); }).join();
        QVERIFY(!written.tryAcquire(1, 50));
        QCoreApplication::sendPostedEvents(&share, QEvent::MetaCall);
        QVERIFY(!DesktopTransportTest::stillFrameActive(share));

        const auto nextSender = share.directFrameSender();
        QVERIFY(nextSender);
        std::thread([&] { nextSender(key, stamp + 9, true); }).join();
        QVERIFY(written.tryAcquire(1, 3000));
        QCOMPARE(sentStamps().last(), stamp + 9);
        // 关闭时仍有静止帧通知排在主线程队列中，旧回调仍可由编码线程持有。
        share.stop();
        std::thread([&] { nextSender(key, stamp + 10, true); }).join();
        QTRY_COMPARE(view.state(), DesktopSession::Idle);
        QVERIFY(DesktopTransportTest::stopped(share));
        QVERIFY(media.isNull());
        QCOMPARE(requests.size(), 1);
        host.reset();
        std::thread([&] { nextSender(key, stamp + 11, true); }).join();
        QVERIFY(!written.tryAcquire());
    }

    void videoBacklogKeepsRtpSequence_data()
    {
        QTest::addColumn<bool>("keyAtOverflow");
        QTest::newRow("discard-delta") << false;
        QTest::newRow("keep-new-keyframe") << true;
    }

    void videoBacklogKeepsRtpSequence()
    {
        QFETCH(bool, keyAtOverflow);
        DesktopTransportTest sender(true), receiver(false);
        qint64 now = 0;
        sender.clock = receiver.clock = &now;
        const LanAddress local{QHostAddress::LocalHost, 8, 1, "test"};
        const QByteArray keys(60, 'k');
        QVERIFY(sender.bind(local) && receiver.bind(local));
        QVERIFY(sender.connectPeer({local.address, receiver.port}, keys));
        QVERIFY(receiver.connectPeer({local.address, sender.port}, keys));
        sender.setQuality(VideoQuality::HD, false, 30);
        QList<QByteArray> media, feedback;
        sender.send = [&](const QByteArray &wire) { media.append(wire); return true; };
        receiver.send = [&](const QByteArray &wire) { feedback.append(wire); return true; };
        qsizetype forwarded = 0;
        auto forward = [&] {
            while (forwarded < media.size())
                receiver.acceptWire(media.at(forwarded++));
            receiver.tick();
        };
        QSignalSpy frames(&receiver, &VideoLink::frameReady);
        QSignalSpy reports(&sender, &VideoLink::receptionSample);
        QSignalSpy refreshes(&sender, &VideoLink::keyframeNeeded);
        const auto gop = weakNetworkGop(VideoCodec::H264);
        const auto delta = largeH264Frame(gop.at(1));
        sender.submit(gop.first(), 1500);
        forward();
        QCOMPARE(frames.size(), 1);

        ++now;
        const auto sentBeforeDelta = media.size();
        sender.submit(delta, 3000);
        QVERIFY(media.size() > sentBeforeDelta);
        const auto inFlight = sender.bufferUsage().pending;
        QVERIFY(inFlight > 0);
        sender.submit(delta, 4500);
        sender.submit(delta, 6000);
        const auto queued = sender.bufferUsage().pending;
        QVERIFY(queued > 250);
        sender.submit(keyAtOverflow ? gop.first() : delta, 7500);
        if (keyAtOverflow) {
            QVERIFY(sender.bufferUsage().pending > inFlight);
            QVERIFY(sender.bufferUsage().pending < queued);
        } else {
            QCOMPARE(sender.bufferUsage().pending, inFlight);
        }
        for (; now < 200 && sender.bufferUsage().pending; ++now) {
            sender.tick();
            forward();
        }
        QCOMPARE(sender.bufferUsage().pending, size_t(0));
        QCOMPARE(refreshes.size(), keyAtOverflow ? 0 : 1);

        now = 500;
        sender.submit(gop.first(), 9000);
        forward();
        QList<quint32> delivered;
        for (const auto &frame : frames)
            delivered.append(frame.at(1).toUInt());
        QCOMPARE(delivered, (keyAtOverflow ? QList<quint32>{1500, 3000, 7500, 9000}
                                          : QList<quint32>{1500, 3000, 9000}));
        for (qsizetype i = 0; i < media.size(); ++i)
            QCOMPARE(qFromBigEndian<quint16>(media.at(i).constData() + 2), quint16(65530 + i));
        QCOMPARE(feedback.size(), 1);
        QCOMPARE(quint8(feedback.first()[1]), quint8(201));
        sender.acceptWire(feedback.first());
        QCOMPARE(reports.size(), 1);
        QCOMPARE(reports.first().at(1).toInt(), 0);
        QVERIFY(reports.first().at(3).toBool());
    }

    void videoRetransmitUsesPacingBudget()
    {
        DesktopTransportTest sender(true), receiver(false);
        qint64 now = 0;
        sender.clock = receiver.clock = &now;
        const LanAddress local{QHostAddress::LocalHost, 8, 1, "test"};
        const QByteArray keys(60, 'r');
        QVERIFY(sender.bind(local) && receiver.bind(local));
        QVERIFY(sender.connectPeer({local.address, receiver.port}, keys));
        QVERIFY(receiver.connectPeer({local.address, sender.port}, keys));
        QList<QByteArray> media;
        qsizetype sentBytes = 0;
        sender.send = [&](const QByteArray &wire) {
            media.append(wire);
            sentBytes += wire.size();
            return true;
        };
        receiver.send = [&](const QByteArray &wire) { sender.acceptWire(wire); return true; };
        const auto gop = weakNetworkGop(VideoCodec::H264);
        sender.submit(largeH264Frame(gop.first()), 3000);
        sender.submit(gop.at(1), 6000);
        const auto initialCount = media.size(), initialBytes = sentBytes;
        const auto initialPending = sender.bufferUsage().pending;
        QVERIFY(initialCount >= 2 && initialPending > 0);
        // 默认 20 Mbps 对应 50 Mbps 的发包速率，首次计入 4 毫秒预算。
        constexpr qsizetype bytesPerMs = 6250;
        QVERIFY(initialBytes >= 4 * bytesPerMs);
        QVERIFY(initialBytes - media.last().size() < 4 * bytesPerMs);
        const auto first = media.at(0), second = media.at(1);
        const auto seq = qFromBigEndian<quint16>(first.constData() + 2);
        receiver.sendFeedback(false, seq, 1);
        receiver.sendFeedback(false, seq, 1);
        QCOMPARE(media.size(), initialCount);
        QCOMPARE(sender.bufferUsage().pending, initialPending + 2);

        ++now;
        sender.tick();
        QVERIFY(media.size() > initialCount + 2);
        QCOMPARE(media.at(initialCount), first);
        QCOMPARE(media.at(initialCount + 1), second);
        QCOMPARE(qFromBigEndian<quint16>(media.at(initialCount + 2).constData() + 2), quint16(seq + initialCount));
        const auto available = 5 * bytesPerMs - initialBytes;
        QVERIFY(sentBytes - initialBytes >= available);
        QVERIFY(sentBytes - initialBytes - media.last().size() < available);

        const auto remaining = sender.bufferUsage().pending;
        QVERIFY(remaining > 0);
        receiver.sendFeedback(false, seq);
        QCOMPARE(sender.bufferUsage().pending, remaining + 1);
        const auto sentBeforeSwitch = media.size();
        sender.setQuality(VideoQuality::HD, false, 30, VideoCodec::HEVC);
        QCOMPARE(sender.bufferUsage().pending, size_t(0));
        QCOMPARE(sender.bufferUsage().history, size_t(0));
        ++now;
        sender.tick();
        QCOMPARE(media.size(), sentBeforeSwitch);
    }

    void completeFrameWaitsForPredecessor_data()
    {
        QTest::addColumn<VideoCodec>("codec");
        QTest::addColumn<bool>("fillsGap");
        QTest::newRow("H264-arrives") << VideoCodec::H264 << true;
        QTest::newRow("H264-times-out") << VideoCodec::H264 << false;
        QTest::newRow("HEVC-arrives") << VideoCodec::HEVC << true;
        QTest::newRow("HEVC-times-out") << VideoCodec::HEVC << false;
    }

    void completeFrameWaitsForPredecessor()
    {
        QFETCH(VideoCodec, codec);
        QFETCH(bool, fillsGap);
        const auto gop = weakNetworkGop(codec);
        quint16 sequence = 65530;
        const auto first = packetizeVideo(gop[0], true, sequence, 1500, codec);
        const auto missing = packetizeVideo(gop[1], false, sequence, 3000, codec);
        const auto later = packetizeVideo(gop[2], false, sequence, 4500, codec);
        QVERIFY(later.size() > 1);
        DesktopTransportTest receiver(false);
        qint64 now = 0;
        receiver.clock = &now;
        QSignalSpy frames(&receiver, &VideoLink::frameReady);
        auto receive = [&](const QList<QByteArray> &packets) {
            for (const auto &packet : packets)
                receiver.onRtp(packet, packet.size());
        };
        receive(first);
        receive(later);
        for (int tick = 2; tick < 12; tick += 2) {
            now = tick;
            receiver.onRtp(later.first(), later.first().size());
            receiver.tick();
            QCOMPARE(frames.size(), 1);
        }
        if (fillsGap) {
            now = 11;
            receive(missing);
            QCOMPARE(frames.size(), 3);
            QCOMPARE(frames[1][0].toByteArray(), gop[1]);
            QCOMPARE(frames[1][1].toUInt(), 3000u);
            QCOMPARE(frames[2][0].toByteArray(), gop[2]);
            QCOMPARE(frames[2][1].toUInt(), 4500u);
        } else {
            now = 12;
            receiver.tick();
            receive(missing);
            QCOMPARE(frames.size(), 1);
            receive(packetizeVideo(gop[0], true, sequence, 6000, codec));
            QCOMPARE(frames.size(), 2);
            QCOMPARE(frames.last()[1].toUInt(), 6000u);
        }
        QCOMPARE(receiver.bufferUsage().frames, 0);
    }

    void weakNetworkImpairmentRecovery_data()
    {
        QTest::addColumn<VideoCodec>("codec");
        QTest::newRow("H264-PT96") << VideoCodec::H264;
        QTest::newRow("HEVC-PT97") << VideoCodec::HEVC;
    }

    void weakNetworkImpairmentRecovery()
    {
        QFETCH(VideoCodec, codec);
        const auto gop = weakNetworkGop(codec);
        quint16 sequence = 0;
        for (int i = 0; i < gop.size(); ++i)
            QCOMPARE(packetizeVideo(gop[i], i == 0, sequence, 42, codec).size(), 5);
        DesktopTransportTest sender(true), receiver(false);
        qint64 now = 0;
        sender.clock = receiver.clock = &now;
        const LanAddress local{QHostAddress::LocalHost, 8, 1, "test"};
        const QByteArray keys(60, 'k');
        QVERIFY(sender.bind(local) && receiver.bind(local));
        QVERIFY(sender.connectPeer({local.address, receiver.port}, keys));
        QVERIFY(receiver.connectPeer({local.address, sender.port}, keys));
        sender.setQuality(VideoQuality::FullHD, false, 30, codec);
        std::mt19937 random(0x57564d33);
        struct Datagram { QByteArray bytes; bool feedback, damaged; };
        std::multimap<qint64, Datagram> arrivals;
        auto enqueue = [&](const QByteArray &wire, bool feedback, bool damaged = false) {
            arrivals.emplace(now + 10 + int(random() % 16), Datagram{wire, feedback, damaged});
        };
        QSet<int> drop, seen, repaired;
        for (int frame : {0, 5, 11, 16})
            drop.insert(5 * frame + 1 + int(random() % 3));
        int dropped = 0, duplicates = 0, damaged = 0, nacks = 0, plis = 0;
        sender.send = [&](const QByteArray &wire) {
            const int index = quint16(qFromBigEndian<quint16>(wire.constData() + 2) - 65530);
            const bool original = !seen.contains(index);
            seen.insert(index);
            if (original && index % 7 == 0) {
                auto invalid = wire;
                invalid.back() ^= 1;
                enqueue(invalid, false, true);
            }
            if (drop.contains(index)) {
                if (original)
                    ++dropped;
                if (original || index / 5 == 5)
                    return true;
                repaired.insert(index);
            }
            enqueue(wire, false);
            if (original && index % 11 == 0) {
                enqueue(wire, false);
                ++duplicates;
            }
            return true;
        };
        receiver.send = [&](const QByteArray &wire) {
            nacks += quint8(wire[1]) == 205;
            plis += quint8(wire[1]) == 206;
            enqueue(wire, true);
            return true;
        };
        bool forceKey = false, reordered = false;
        int highest = -1, gopIndex = 0;
        qsizetype peakFrames = 0;
        QSet<quint32> requestedIdrs;
        connect(&sender, &VideoLink::keyframeNeeded, this, [&] { forceKey = true; });
        QSignalSpy frames(&receiver, &VideoLink::frameReady);
        QMap<quint32, QByteArray> expected;
        for (; now <= 1000; ++now) {
            if (now % 33 == 0 && expected.size() < 20) {
                const auto stamp = quint32((expected.size() + 1) * 3000);
                if (forceKey) {
                    requestedIdrs.insert(stamp);
                    forceKey = false;
                    gopIndex = 0;
                }
                expected.insert(stamp, gop[gopIndex]);
                sender.submit(gop[gopIndex], stamp, codec);
                gopIndex = (gopIndex + 1) % 5;
            }
            while (!arrivals.empty() && arrivals.begin()->first == now) {
                auto packet = std::move(arrivals.extract(arrivals.begin()).mapped());
                if (packet.feedback) {
                    sender.acceptWire(std::move(packet.bytes));
                    continue;
                }
                QCOMPARE(quint8(packet.bytes[1]) & 127, codec == VideoCodec::HEVC ? 97 : 96);
                const int index = quint16(qFromBigEndian<quint16>(packet.bytes.constData() + 2) - 65530);
                const auto before = receiver.bufferUsage();
                const auto delivered = frames.size();
                receiver.acceptWire(std::move(packet.bytes));
                const auto after = receiver.bufferUsage();
                if (packet.damaged) {
                    ++damaged;
                    QCOMPARE(after.fragments, before.fragments);
                    QCOMPARE(after.bytes, before.bytes);
                    QCOMPARE(frames.size(), delivered);
                } else {
                    reordered |= index < highest;
                    highest = std::max(highest, index);
                }
                peakFrames = std::max(peakFrames, after.frames);
                QVERIFY(after.frames <= 4 && after.fragments <= 4 * maxFragments &&
                        after.bytes <= 4 * (maxAccessUnit + 3 * maxFragments));
            }
            sender.tick();
            receiver.tick();
            const auto usage = sender.bufferUsage();
            QVERIFY(usage.pending <= maxFragments + 700 && usage.history <= 1536);
        }
        QCOMPARE(seen.size(), 100);
        QCOMPARE(dropped, 4);
        QCOMPARE(repaired.size(), 3);
        QVERIFY(reordered && duplicates > 0 && damaged > 0 && nacks > 0 && plis > 0 && peakFrames > 1);
        QVERIFY(arrivals.empty() && !requestedIdrs.isEmpty());
        QSet<quint32> delivered;
        bool recovered = false;
        quint32 previous = 0;
        for (const auto &frame : frames) {
            const auto stamp = frame[1].toUInt();
            QVERIFY(stamp > previous && expected.contains(stamp));
            previous = stamp;
            QCOMPARE(frame[0].toByteArray(), expected.value(stamp));
            QCOMPARE(frame[2].value<VideoCodec>(), codec);
            recovered |= requestedIdrs.contains(stamp);
            delivered.insert(stamp);
        }
        QVERIFY(recovered);
        for (int i : {0, 1, 2, 3, 4, 11, 16, 19})
            QVERIFY2(delivered.contains(quint32((i + 1) * 3000)),
                     qPrintable(QStringLiteral("第 %1 帧缺失，已交付 %2").arg(i).arg(QDebug::toString(delivered.values()))));
        QVERIFY(!delivered.contains(18000));
        QCOMPARE(sender.bufferUsage().history, size_t(0));
        QCOMPARE(sender.bufferUsage().pending, size_t(0));
        QCOMPARE(receiver.bufferUsage().frames, 0);
    }

    void udpReorderAndFeedback_data()
    {
        QTest::addColumn<VideoCodec>("codec");
        QTest::newRow("H264-PT96") << VideoCodec::H264;
        QTest::newRow("HEVC-PT97") << VideoCodec::HEVC;
    }

    void udpReorderAndFeedback()
    {
        QFETCH(VideoCodec, codec);
        auto links = loop();
        QVERIFY(!links.isEmpty());
        auto link = links.first();
        VideoLink host(true), viewer(false);
        const auto h = host.bind(link), v = viewer.bind(link);
        QVERIFY(h && v);
        QUdpSocket relay;
        QVERIFY(relay.bind(QHostAddress::LocalHost, 0));
        Endpoint endpoint{QHostAddress::LocalHost, relay.localPort()};
        const QByteArray keys(60, 'z');
        QVERIFY(host.connectPeer(endpoint, keys));
        QVERIFY(viewer.connectPeer(endpoint, keys));
        int n = 0, nacks = 0;
        QByteArray held, replay;
        connect(&relay, &QUdpSocket::readyRead, this, [&] {
            while (relay.hasPendingDatagrams()) {
                auto datagram = relay.receiveDatagram();
                auto wire = datagram.data();
                if (datagram.senderPort() == v) {
                    if (quint8(wire[1]) == 205)
                        ++nacks;
                    relay.writeDatagram(wire, QHostAddress::LocalHost, h);
                    continue;
                }
                if (datagram.senderPort() != h)
                    continue;
                if (qFromBigEndian<quint32>(wire.constData() + 4) == 8000 && (quint8(wire[1]) & 0x80))
                    continue; // 尾包和它的重传均丢失。
                if (qFromBigEndian<quint32>(wire.constData() + 4) == 11000 && quint8(wire[1]) == (0x80 | 97))
                    continue;
                ++n;
                if (n == 1) {
                    held = wire;
                    continue;
                }
                if (n == 2)
                    continue; // Lost until the authenticated NACK triggers retransmission.
                if (n == 3) {
                    auto damaged = wire;
                    damaged[damaged.size() - 1] ^= 1;
                    relay.writeDatagram(damaged, QHostAddress::LocalHost, v);
                    replay = wire;
                    relay.writeDatagram(wire, QHostAddress::LocalHost, v);
                    relay.writeDatagram(held, QHostAddress::LocalHost, v);
                    continue;
                }
                relay.writeDatagram(wire, QHostAddress::LocalHost, v);
            }
        });
        QSignalSpy frames(&viewer, &VideoLink::frameReady);
        QSignalSpy pointer(&host, &VideoLink::pointerReceived);
        InputEvent move; move.kind = InputKind::Move; move.point = {23,3400};
        auto motion = packInput(move);
        viewer.sendPointer(motion);
        QVERIFY(!pointer.isEmpty() || pointer.wait(1000));
        QCOMPARE(pointer.first().first().toByteArray(), motion);
        auto source = codec == VideoCodec::HEVC ? hevcKeyframe() : fixture();
        host.submit(source, 4000, codec);
        QVERIFY2(!frames.isEmpty() || frames.wait(1000),
                 qPrintable(QString("relayed %1 media packets and %2 NACKs").arg(n).arg(nacks)));
        QCOMPARE(frames.size(), 1);
        QVERIFY(nacks > 0);
        const auto restored = frames.first().at(0).toByteArray();
        QCOMPARE(nalUnits(restored), nalUnits(source));
        QCOMPARE(frames.first().at(2).value<VideoCodec>(), codec);
        relay.writeDatagram(replay, QHostAddress::LocalHost, v);
        QTest::qWait(40);
        QCOMPARE(frames.size(), 1);
        QSignalSpy pli(&host, &VideoLink::keyframeNeeded);
        host.submit(source, 8000, codec);
        QVERIFY(!pli.isEmpty() || pli.wait(500));
        QCOMPARE(frames.size(), 1);
        host.submit(source, 9500, codec);
        QVERIFY(frames.size() == 2 || frames.wait(1000));
        QCOMPARE(frames.last().at(1).toUInt(), 9500u);
        if (codec == VideoCodec::HEVC) {
            // 相同时间戳先到 HEVC 片段、再到完整 H.264，整帧都要丢弃。
            host.submit(source, 11000, codec);
            host.submit(fixture(), 11000, VideoCodec::H264);
            host.submit(fixture(), 13000, VideoCodec::H264);
            QTRY_COMPARE(frames.size(), 3);
            QCOMPARE(frames.last().at(1).toUInt(), 13000u);
            QCOMPARE(frames.last().at(2).value<VideoCodec>(), VideoCodec::H264);
        }
    }
    void mismatchedMediaKeys()
    {
        auto link = loop().first();
        VideoLink host(true), viewer(false);
        auto hp = host.bind(link), vp = viewer.bind(link);
        QCOMPARE(host.connectPeer({QHostAddress("203.0.113.9"), vp}, QByteArray(60, 'a')), false);
        QVERIFY(host.connectPeer({QHostAddress::LocalHost, vp}, QByteArray(60, 'a')));
        QVERIFY(viewer.connectPeer({QHostAddress::LocalHost, hp}, QByteArray(60, 'b')));
        QSignalSpy frames(&viewer, &VideoLink::frameReady);
        host.submit(fixture(), 100);
        QTest::qWait(100);
        QVERIFY(frames.isEmpty());
    }

    void routedVideoStartupFeedback()
    {
        constexpr auto scope = NetworkScope::PrivateRouted;
        const auto route = systemRouteLink(QAbstractSocket::IPv4Protocol);
        const QByteArray keys(60, 'r');
        DesktopTransportTest host(true), viewer(false);
        QList<QByteArray> feedback;
        viewer.send = [&feedback](const QByteArray &wire) {
            feedback.append(wire);
            return true;
        };
        QCOMPARE(viewer.bind(route), quint16(0));
        QVERIFY(host.bind(route, scope) && viewer.bind(route, scope));
        QVERIFY(host.connectPeer({QHostAddress("10.0.0.2"), viewer.port}, keys));
        QVERIFY(viewer.connectPeer({QHostAddress("10.0.1.2"), host.port}, keys));
        QCOMPARE(feedback.size(), 1);
        QVERIFY(feedback.first().size() > 12);
        QCOMPARE(quint8(feedback.first().at(1)), quint8(206));

        auto forged = feedback.first();
        forged.back() ^= 1;
        QVERIFY(!host.acceptWire(forged));
        QVERIFY(host.acceptWire(feedback.first()));
        QVERIFY(!host.acceptWire(feedback.first()));
        for (int i = 0; i < 10; ++i)
            viewer.sampleReception();
        QCOMPARE(feedback.size(), 11);
        viewer.sampleReception();
        QCOMPARE(feedback.size(), 11);
        QVERIFY(host.acceptWire(feedback.last()));
    }

    void routedVideoLearnsAuthenticatedUdpPort()
    {
        constexpr auto scope = NetworkScope::PrivateRouted;
        const auto route = systemRouteLink(QAbstractSocket::IPv4Protocol);
        DesktopTransportTest host(true), viewer(false);
        QVERIFY(host.bind(route, scope) && viewer.bind(route, scope));
        const Endpoint original{QHostAddress("10.0.0.2"), viewer.port};
        const Endpoint mapped{original.address, quint16(viewer.port + 1)};
        const Endpoint publicSource{QHostAddress("203.0.113.9"), mapped.port};
        const QByteArray keys(60, 'r');
        QByteArray feedback;
        viewer.send = [&feedback](const QByteArray &wire) {
            feedback = wire;
            return true;
        };
        host.send = [&viewer](const QByteArray &wire) { return viewer.acceptWire(wire); };
        QVERIFY(host.connectPeer(original, keys));
        QVERIFY(viewer.connectPeer({QHostAddress("10.0.1.2"), host.port}, keys));
        const auto authenticatedPli = feedback;
        QVERIFY(!authenticatedPli.isEmpty());

        QSignalSpy requests(&host, &VideoLink::keyframeNeeded), frames(&viewer, &VideoLink::frameReady);
        auto forged = authenticatedPli;
        forged.back() ^= 1;
        host.acceptWireFrom(forged, mapped);
        host.acceptWireFrom(authenticatedPli, publicSource);
        QVERIFY(requests.isEmpty());
        const auto picture = fixture();
        QVERIFY(!picture.isEmpty());
        host.submit(picture, 9000);
        QTRY_COMPARE(frames.size(), 1);
        QCOMPARE(frames.first()[1].toUInt(), 9000u);
        QCOMPARE(host.destination, original);

        host.acceptWireFrom(authenticatedPli, mapped);
        QCOMPARE(requests.size(), 1);
        host.acceptWireFrom(authenticatedPli, original);
        QCOMPARE(requests.size(), 1);
        host.submit(picture, 18000);
        QTRY_COMPARE(frames.size(), 2);
        QCOMPARE(frames.last()[1].toUInt(), 18000u);
        QCOMPARE(nalUnits(frames.last()[0].toByteArray()), nalUnits(picture));
        QCOMPARE(host.destination, mapped);
    }

    void twoProcessesOnLan()
    {
        if (!qEnvironmentVariableIsSet("WWMM_TEST_DESKTOP_LAN"))
            QSKIP("Opt-in on an active LAN interface");
        const auto links = systemLanAddresses();
        QVERIFY(!links.isEmpty());
        const auto link = links.first();
        Node viewer({link});
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile pub(dir.filePath("viewer"));
        QVERIFY(pub.open(QIODevice::WriteOnly));
        pub.write(viewer.store.publicKey());
        pub.close();
        QProcess host;
        host.start(QCoreApplication::applicationFilePath(), {"--serve-fixture", dir.path()});
        QVERIFY(host.waitForStarted(3000));
        QFile offered(dir.filePath("host"));
        QTRY_VERIFY(offered.exists());
        QVERIFY(offered.open(QIODevice::ReadOnly));
        auto data = offered.readAll().split(' ');
        QCOMPARE(data.size(), 2);
        auto key = QByteArray::fromHex(data[0]);
        QString error;
        QVERIFY(viewer.store.remember(key, "QA host", error));
        QSignalSpy frames(&viewer.session, &DesktopSession::frame);
        viewer.session.view({key, "QA host", localOS(), {link.address, data[1].toUShort()}, link, DesktopAccess::ViewOnly});
        QTRY_COMPARE(frames.size(), 1);
        auto received = frames.first().first().toByteArray(), sent = fixture();
        QCOMPARE(h264Units(received), h264Units(sent));
        viewer.session.stop();
        QTRY_COMPARE(host.state(), QProcess::NotRunning);
        QCOMPARE(host.exitCode(), 0);
    }
    void consentThenUdp_data()
    {
        QTest::addColumn<bool>("ipv6");
        QTest::newRow("ipv4") << false;
        QTest::newRow("ipv6") << true;
    }
    void consentThenUdp()
    {
        QFETCH(bool, ipv6);
        auto links = loop(ipv6);
        if (ipv6 && links.isEmpty())
            QSKIP("IPv6 loopback is disabled");
        QVERIFY(!links.isEmpty());
        Node a(links), b(links);
        QVERIFY(!a.probe.endpoints().isEmpty() && !b.probe.endpoints().isEmpty());
        a.trust(b);
        b.trust(a);
        QSignalSpy notices(&a.session, &DesktopSession::notice);
        QSignalSpy frames(&a.session, &DesktopSession::frame);
        QSignalSpy hostErrors(&b.session, &DesktopSession::notice);
        QSignalSpy inputs(&b.session, &DesktopSession::inputReceived);
        a.session.view(b.target());
        QTRY_VERIFY_WITH_TIMEOUT(b.session.state() == DesktopSession::Requested || notices.size(), 5000);
        QVERIFY2(b.session.state() == DesktopSession::Requested,
                 qPrintable((notices.isEmpty() ? QString() : notices.last().first().toString()) +
                            (hostErrors.isEmpty() ? QString() : hostErrors.last().first().toString())));
        b.session.sendFrame(fixture(), 100, true);
        QCOMPARE(frames.size(), 0);
        b.session.accept();
        QTRY_COMPARE(a.session.state(), DesktopSession::Viewing);
        a.session.sendInput(keyEvent(InputKind::KeyDown,6,1,'C'));
        b.session.sendFrame(fixture(), 90000, true);
        QTRY_COMPARE(frames.size(), 1);
        QVERIFY(inputs.isEmpty());
        QCOMPARE(frames.first().at(1).toUInt(), 90000u);
        QString e;
        QVERIFY(b.store.forget(a.store.publicKey(), e));
        QTRY_COMPARE(b.session.state(), DesktopSession::Idle);
        QTRY_COMPARE(a.session.state(), DesktopSession::Idle);
    }

    void controlConsentAndDelivery_data()
    {
        QTest::addColumn<bool>("advertised");
        QTest::newRow("advertised") << true;
        QTest::newRow("missing-desktop-fields") << false;
    }

    void controlConsentAndDelivery()
    {
        QFETCH(bool, advertised);
        Node viewer, host;
        viewer.trust(host);
        host.trust(viewer);
        auto device = host.target(true);
        device.desktop = DesktopAccess::ViewOnly;
        QSignalSpy denied(&viewer.session, &DesktopSession::notice);
        viewer.session.view(device, true);
        QCOMPARE(viewer.session.state(), DesktopSession::Idle);
        QCOMPARE(denied.size(), 1);
        QCOMPARE(denied.first().first().toString(), DesktopSession::tr("对方不支持所选的桌面模式。"));
        device.desktop = advertised ? DesktopAccess::Control : DesktopAccess::Unspecified;
        QVERIFY(device.canRequestDesktop(true));
        QList<InputEvent> received;
        connect(&host.session, &DesktopSession::inputReceived, this,
                [&](const InputEvent &e) { received << e; });
        QVERIFY(DesktopTransportTest::startViewer(viewer, host, device, 0, true, true));
        QTRY_COMPARE(host.session.state(), DesktopSession::Requested);
        QVERIFY(host.session.interactive());
        auto key = keyEvent(InputKind::KeyDown, 6, 1, 'C');
        viewer.session.sendInput(key);
        QSignalSpy focus(&viewer.session, &DesktopSession::focusReceived);
        QSignalSpy frames(&viewer.session, &DesktopSession::frame);
        const auto picture = fixture();
        QVERIFY(!picture.isEmpty());
        host.session.sendFrame(picture, 100, true);
        host.session.accept();
        QTRY_COMPARE(viewer.session.state(), DesktopSession::Viewing);
        QVERIFY(viewer.session.interactive());
        QVERIFY(frames.isEmpty());
        host.session.sendFrame(picture, 90000, true);
        QTRY_COMPARE(frames.size(), 1);
        const auto receivedPicture = frames.first().first().toByteArray();
        QCOMPARE(h264Units(receivedPicture), h264Units(picture));
        host.session.reportFocus(InputFocus::Text);
        QTRY_COMPARE(focus.size(), 1);
        QCOMPARE(focus.first().first().value<InputFocus>(), InputFocus::Text);
        QVERIFY(received.isEmpty());
        viewer.session.sendInput(key);
        InputEvent text;
        text.kind = InputKind::Text;
        text.text = QStringLiteral("一份中文文档😀");
        viewer.session.sendInput(text);
        InputEvent click;
        click.kind = InputKind::ButtonDown;
        click.point = {300, 600};
        viewer.session.sendInput(click);
        InputEvent move;
        move.kind = InputKind::Move;
        move.point = {301, 602};
        viewer.session.sendInput(move);
        QTRY_COMPARE(received.size(), 4);
        QCOMPARE(received[0].key, key.key);
        QCOMPARE(received[1].text, text.text);
        QVERIFY(received[2].point == click.point && received[3].point == move.point);
        QCOMPARE(received[3].fence, received[2].sequence);
        viewer.session.sendInput(InputEvent{});
        QTRY_COMPARE(received.size(), 5);
        QCOMPARE(received.last().kind, InputKind::Reset);
        QString error;
        QVERIFY(host.store.forget(viewer.store.publicKey(), error));
        QTRY_COMPARE(viewer.session.state(), DesktopSession::Idle);
        viewer.session.sendInput(key);
        QCOMPARE(received.size(), 5);
    }

    void updateWaitsForIdle()
    {
        Node host, viewer;
        host.trust(viewer);
        viewer.trust(host);
        viewer.session.view(host.target());
        QTRY_COMPARE(host.session.state(), DesktopSession::Requested);
        QVERIFY(!host.session.reserveUpdate());
        host.session.accept();
        QTRY_COMPARE(viewer.session.state(), DesktopSession::Viewing);
        QVERIFY(!host.session.reserveUpdate());
        QVERIFY(!viewer.session.reserveUpdate());
        host.session.stop();
        QTRY_COMPARE(viewer.session.state(), DesktopSession::Idle);
        QVERIFY(host.session.reserveUpdate());
        viewer.session.view(host.target());
        QTRY_COMPARE(viewer.session.state(), DesktopSession::Idle);
        QCOMPARE(host.session.state(), DesktopSession::Idle);
        host.session.releaseUpdate();
        viewer.session.view(host.target());
        QTRY_COMPARE(host.session.state(), DesktopSession::Requested);
        host.session.stop();
        QTRY_COMPARE(viewer.session.state(), DesktopSession::Idle);
    }

    void rememberedAccess()
    {
        Node viewer, host, other;
        viewer.trust(host);
        host.trust(viewer);
        other.trust(host);
        host.trust(other);
        auto device = host.target();
        device.desktop = DesktopAccess::Control;
        const auto key = viewer.store.publicKey();
        QString error;
        QVERIFY(!host.store.allowsDirectAccess(key));
        viewer.session.view(device, true);
        QTRY_COMPARE(host.session.state(), DesktopSession::Requested);
        host.session.accept(true);
        QTRY_COMPARE(viewer.session.state(), DesktopSession::Viewing);
        QVERIFY(host.store.allowsDirectAccess(key));
        QVERIFY(!viewer.store.allowsDirectAccess(host.store.publicKey()));
        host.session.stop();
        QTRY_COMPARE(viewer.session.state(), DesktopSession::Idle);

        other.session.view(device, true);
        QTRY_COMPARE(host.session.state(), DesktopSession::Requested);
        host.session.stop();
        QTRY_COMPARE(other.session.state(), DesktopSession::Idle);
        host.inputAllowed = false;
        viewer.session.view(device, true);
        QTRY_COMPARE(viewer.session.state(), DesktopSession::Idle);
        QCOMPARE(host.session.state(), DesktopSession::Idle);
        host.inputAllowed = true;
        for (bool control : {false, true}) {
            viewer.session.view(device, control);
            QTRY_COMPARE(viewer.session.state(), DesktopSession::Viewing);
            QCOMPARE(host.session.interactive(), control);
            if (control)
                QVERIFY(host.store.setDirectAccess(key, false, error));
            else
                host.session.stop();
            QTRY_COMPARE(viewer.session.state(), DesktopSession::Idle);
        }
        viewer.session.view(device, true);
        QTRY_COMPARE(host.session.state(), DesktopSession::Requested);
        host.session.stop();
        QTRY_COMPARE(viewer.session.state(), DesktopSession::Idle);
    }

    void adaptiveResolution()
    {
        AdaptiveResolution policy;
        auto tier = VideoQuality::FullHD;
        for (int ms = 0; ms <= 1500; ms += 500)
            tier = policy.observe(tier, VideoQuality::FullHD, ms, 12, 3, false);
        QCOMPARE(tier, VideoQuality::HD);
        QCOMPARE(desktopSize({2560, 1440}, tier), QSize(1280, 720));
        QCOMPARE(policy.observe(tier, VideoQuality::FullHD, 30000, 0, 3, false), tier);
        for (int ms = 30500; ms <= 50000; ms += 500)
            tier = policy.observe(tier, VideoQuality::FullHD, ms, 0, 3, false);
        QCOMPARE(tier, VideoQuality::FullHD);
    }

    void desktopSizeTiers()
    {
        QCOMPARE(desktopSize({1920, 1200}, VideoQuality::HD), QSize(1280, 800));
        QCOMPARE(desktopSize({1920, 1200}, VideoQuality::FullHD), QSize(1920, 1200));
        QCOMPARE(desktopSize({2560, 1600}, VideoQuality::QHD), QSize(2560, 1600));
        QCOMPARE(desktopSize({3840, 2160}, VideoQuality::QHD), QSize(2560, 1440));
        QCOMPARE(desktopSize({2160, 3840}, VideoQuality::QHD), QSize(1440, 2560));
        QCOMPARE(desktopSize({3840, 2160}, VideoQuality::UHD), QSize(3840, 2160));
        QCOMPARE(desktopSize({3840, 2400}, VideoQuality::UHD), QSize(3840, 2400));
        QCOMPARE(desktopSize({3840, 2880}, VideoQuality::UHD), QSize(3200, 2400));
        QCOMPARE(desktopSize({3200, 2400}, VideoQuality::HD), QSize(1280, 960));
        QCOMPARE(desktopSize({3200, 2400}, VideoQuality::FullHD), QSize(1920, 1440));
        QCOMPARE(desktopSize({3200, 2400}, VideoQuality::QHD), QSize(2560, 1920));
        QCOMPARE(desktopSize({3200, 2400}, VideoQuality::UHD), QSize(3200, 2400));
        QCOMPARE(desktopSize({2752, 2064}, VideoQuality::UHD), QSize(2752, 2064));
        QCOMPARE(desktopSize({2752, 2064}, VideoQuality::QHD), QSize(2560, 1920));
        QCOMPARE(desktopSize({2160, 3840}, VideoQuality::UHD), QSize(2160, 3840));
        QCOMPARE(desktopSize({1919, 1199}, VideoQuality::FullHD), QSize(1918, 1198));
        QVERIFY(desktopSize({0, 1200}, VideoQuality::FullHD).isEmpty());
    }

    void frameRateBitrates()
    {
        for (int fps : {-1, 0, 24, 59, 90, 121, 240})
            QVERIFY(!validFrameRate(fps));
        for (int fps : {30, 60, 120})
            QVERIFY(validFrameRate(fps));
        struct Caps {
            VideoQuality quality;
            int at30, at60, at120;
        };
        const Caps caps[] = {{VideoQuality::HD, 6000000, 9000000, 14000000},
                             {VideoQuality::FullHD, 13000000, 20000000, 30000000},
                             {VideoQuality::QHD, 21000000, 32000000, 48000000},
                             {VideoQuality::UHD, 32000000, 50000000, 70000000}};
        VideoLink link(true);
        QSignalSpy bitrates(&link, &VideoLink::bitrateChanged);
        for (const auto &cap : caps) {
            QCOMPARE(qualityBitrate(cap.quality, 30), cap.at30);
            QCOMPARE(qualityBitrate(cap.quality, 60), cap.at60);
            QCOMPARE(qualityBitrate(cap.quality), cap.at60);
            QCOMPARE(qualityBitrate(cap.quality, 90), cap.at60);
            QCOMPARE(qualityBitrate(cap.quality, 120), cap.at120);
            bitrates.clear();
            link.setQuality(cap.quality, false, 120);
            link.setQuality(cap.quality, true, 30);
            link.setQuality(cap.quality, true, 60);
            QCOMPARE(bitrates.size(), 3);
            QCOMPARE(bitrates.at(0).first().toInt(), cap.at120);
            QCOMPARE(bitrates.at(1).first().toInt(), cap.at30);
            QCOMPARE(bitrates.at(2).first().toInt(), cap.at30);
        }
    }

    void bitrateLimitCeiling()
    {
        for (int mbps : {0, 4, 8, 15, 30})
            QVERIFY(validBitrateLimitMbps(mbps));
        for (int mbps : {-30, -1, 1, 2, 3, 5, 7, 10, 16, 20, 29, 31, 60})
            QVERIFY(!validBitrateLimitMbps(mbps));
        const QList<VideoQuality> qualities{VideoQuality::HD, VideoQuality::FullHD, VideoQuality::QHD,
                                            VideoQuality::UHD};
        for (auto quality : qualities) {
            for (int fps : {30, 60, 120}) {
                for (auto codec : {VideoCodec::H264, VideoCodec::HEVC}) {
                    for (auto chroma : {VideoChroma::YUV420, VideoChroma::YUV444}) {
                        const int original = qualityBitrate(quality, fps, codec, chroma);
                        // 自动档与非法档位必须完全保持原查表结果。
                        QCOMPARE(effectiveBitrateCeiling(quality, fps, codec, chroma, 0), original);
                        QCOMPARE(effectiveBitrateCeiling(quality, fps, codec, chroma, 7), original);
                        QCOMPARE(effectiveBitrateCeiling(quality, fps, codec, chroma, -4), original);
                        for (int limit : {4, 8, 15, 30})
                            QCOMPARE(effectiveBitrateCeiling(quality, fps, codec, chroma, limit),
                                     limit * 1000000);
                    }
                }
            }
        }
    }

    void videoLinkBitrateLimit()
    {
        VideoLink link(true);
        QSignalSpy bitrates(&link, &VideoLink::bitrateChanged);
        link.setQuality(VideoQuality::FullHD, false, 60, VideoCodec::H264, VideoChroma::YUV420, 8);
        QCOMPARE(bitrates.size(), 1);
        QCOMPARE(bitrates.last().first().toInt(), 8000000);
        link.setQuality(VideoQuality::FullHD, false, 60, VideoCodec::H264, VideoChroma::YUV420, 15);
        QCOMPARE(bitrates.last().first().toInt(), 15000000);
        // 保留估计时切换低档位立即收紧；切回高档位不会无端抬高当前估计。
        link.setQuality(VideoQuality::FullHD, true, 60, VideoCodec::H264, VideoChroma::YUV420, 4);
        QCOMPARE(bitrates.last().first().toInt(), 4000000);
        link.setQuality(VideoQuality::FullHD, true, 60, VideoCodec::H264, VideoChroma::YUV420, 30);
        QCOMPARE(bitrates.last().first().toInt(), 4000000);
        link.setQuality(VideoQuality::FullHD, false, 60, VideoCodec::H264, VideoChroma::YUV420, 0);
        QCOMPARE(bitrates.last().first().toInt(),
                 qualityBitrate(VideoQuality::FullHD, 60, VideoCodec::H264, VideoChroma::YUV420));
    }

    void desktopBitrateControl()
    {
        Node viewer, host;
        viewer.trust(host);
        host.trust(viewer);
        auto peer = host.target();
        peer.extendedDesktop = peer.richMedia = peer.adaptiveVideo = peer.cursorVisibility = true;
        peer.rttProbe = peer.frameRateControl = peer.codecNegotiation = true;
        peer.capsLockState = peer.initialMediaPrefs = peer.stopReason = true;
        auto &view = viewer.session;
        auto &share = host.session;
        QVERIFY(DesktopTransportTest::startViewer(viewer, host, peer, 23, true));
        QTRY_COMPARE(share.state(), DesktopSession::Requested);
        share.accept();
        QTRY_COMPARE(view.state(), DesktopSession::Viewing);
        QTRY_VERIFY(view.supportsBitrateControl());
        QCOMPARE(view.bitrateLimitMbps(), 0);
        QCOMPARE(view.connectionStats().bitrateLimitMbps, 0);
        QSignalSpy viewChanges(&view, &DesktopSession::bitrateLimitChanged);
        QSignalSpy hostChanges(&share, &DesktopSession::bitrateLimitChanged);
        QSignalSpy hostBitrates(&share, &DesktopSession::bitrateChanged);
        view.chooseBitrateLimitMbps(8);
        QTRY_COMPARE(view.bitrateLimitMbps(), 8);
        QTRY_COMPARE(share.bitrateLimitMbps(), 8);
        QCOMPARE(view.connectionStats().bitrateLimitMbps, 8);
        QCOMPARE(share.connectionStats().bitrateLimitMbps, 8);
        QVERIFY(!viewChanges.isEmpty());
        QVERIFY(!hostChanges.isEmpty());
        QTRY_VERIFY(hostBitrates.contains({8000000}));
        // 非法档位必须被忽略，不改变当前生效值。
        view.chooseBitrateLimitMbps(7);
        QTest::qWait(50);
        QCOMPARE(view.bitrateLimitMbps(), 8);
        QCOMPARE(share.bitrateLimitMbps(), 8);
        view.chooseBitrateLimitMbps(0);
        QTRY_COMPARE(view.bitrateLimitMbps(), 0);
        QTRY_COMPARE(share.bitrateLimitMbps(), 0);
        QTRY_VERIFY(hostBitrates.contains({20000000}));

        // 3 字节 O 扩展帧不能误触发原有 CapsLock 信号，2 字节 CapsLock 仍保持兼容。
        QSignalSpy capsView(&view, &DesktopSession::capsLockReceived);
        QSignalSpy capsShare(&share, &DesktopSession::capsLockReceived);
        QVERIFY(DesktopTransportTest::control(share)->send(QByteArray("Om") + char(0)));
        QVERIFY(DesktopTransportTest::control(view)->send(QByteArray("OM") + char(8)));
        QTRY_COMPARE(share.bitrateLimitMbps(), 8);
        QTRY_COMPARE(view.bitrateLimitMbps(), 8);
        QTest::qWait(50);
        QVERIFY(capsView.isEmpty());
        QVERIFY(capsShare.isEmpty());
        QVERIFY(!view.remoteCapsLock());
        QVERIFY(!share.remoteCapsLock());
        share.reportCapsLock(true);
        QTRY_COMPARE(capsView.size(), 1);
        QCOMPARE(capsView.first().first().toBool(), true);
        QVERIFY(capsShare.isEmpty());

        view.stop();
        QTRY_COMPARE(share.state(), DesktopSession::Idle);
        QVERIFY(!view.supportsBitrateControl());
        QCOMPARE(view.bitrateLimitMbps(), 0);
        QCOMPARE(share.bitrateLimitMbps(), 0);
    }

    void bitrateAfterCaptureRestart()
    {
        QList<int> captureRates;
        const auto capabilities = [] { return VideoCodecCapabilities{true, true, false, false}; };
        Node viewer(loop(), capabilities), host(loop(), capabilities);
        viewer.trust(host);
        host.trust(viewer);
        auto peer = host.target(true);
        peer.stopReason = true;
        auto &view = viewer.session;
        auto &share = host.session;
        view.chooseVideoFormat(VideoCodec::H264, VideoChroma::YUV420);
        view.setInitialBitrateLimitMbps(4);
        connect(&share, &DesktopSession::displaySwitched, &share,
                [&] { captureRates.append(share.captureBitrate()); });
        QVERIFY(DesktopTransportTest::startViewer(viewer, host, peer, 23, false));
        QTRY_COMPARE(share.state(), DesktopSession::Requested);
        share.accept();
        QTRY_COMPARE(view.bitrateLimitMbps(), 4);
        QTRY_COMPARE(share.captureBitrate(), 4000000);
        share.updateHostDisplays({{1, "Main", {1920, 1080}, true, "main"}});
        QTRY_COMPARE(view.displayId(), 1u);
        // 仅改帧率时手动上限保持不变，链路不会重发 bitrateChanged。
        view.chooseFrameRate(30);
        QTRY_COMPARE(view.frameRate(), 30);
        QCOMPARE(captureRates, QList<int>({4000000, 4000000}));
        view.chooseBitrateLimitMbps(30);
        QTRY_COMPARE(share.captureBitrate(), 30000000);
        view.chooseVideoFormat(VideoCodec::HEVC, VideoChroma::YUV420);
        QTRY_COMPARE(view.codec(), VideoCodec::HEVC);
        QCOMPARE(captureRates.last(), 30000000);
        view.chooseBitrateLimitMbps(0);
        QTRY_COMPARE(view.bitrateLimitMbps(), 0);
        QTRY_COMPARE(share.captureBitrate(), qualityBitrate(VideoQuality::FullHD, 30, VideoCodec::HEVC));
        view.stop();
        QTRY_COMPARE(share.state(), DesktopSession::Idle);
        QCOMPARE(share.captureBitrate(), videoBitrate);
    }

    void initialBitrateLimitAutoApply()
    {
        Node viewer, host;
        viewer.trust(host);
        host.trust(viewer);
        auto peer = host.target();
        peer.extendedDesktop = peer.richMedia = peer.adaptiveVideo = peer.cursorVisibility = true;
        peer.rttProbe = peer.frameRateControl = peer.codecNegotiation = true;
        peer.capsLockState = peer.initialMediaPrefs = peer.stopReason = true;
        auto &view = viewer.session;
        auto &share = host.session;
        view.setInitialBitrateLimitMbps(8);
        QVERIFY(DesktopTransportTest::startViewer(viewer, host, peer, 23, true));
        QTRY_COMPARE(share.state(), DesktopSession::Requested);
        share.accept();
        QTRY_COMPARE(view.state(), DesktopSession::Viewing);
        QTRY_VERIFY(view.supportsBitrateControl());
        QTRY_COMPARE(share.bitrateLimitMbps(), 8);
        QTRY_COMPARE(view.bitrateLimitMbps(), 8);
        QCOMPARE(view.connectionStats().bitrateLimitMbps, 8);
        view.stop();
        QTRY_COMPARE(share.state(), DesktopSession::Idle);
    }

    void bitrateLimitControlCenter()
    {
        DesktopViewer viewer;
        auto *autoButton = viewer.findChild<QPushButton *>("videoBitrateAuto");
        auto *button4 = viewer.findChild<QPushButton *>("videoBitrate4M");
        auto *button8 = viewer.findChild<QPushButton *>("videoBitrate8M");
        auto *button15 = viewer.findChild<QPushButton *>("videoBitrate15M");
        auto *button30 = viewer.findChild<QPushButton *>("videoBitrate30M");
        QVERIFY(autoButton && button4 && button8 && button15 && button30);
        QCOMPARE(autoButton->text(), QStringLiteral("自动"));
        QCOMPARE(button4->text(), QStringLiteral("4M"));
        QCOMPARE(button8->text(), QStringLiteral("8M"));
        QCOMPARE(button15->text(), QStringLiteral("15M"));
        QCOMPARE(button30->text(), QStringLiteral("30M"));
        const QList<QPushButton *> buttons{autoButton, button4, button8, button15, button30};
        for (auto *button : buttons)
            QVERIFY(button->isCheckable());

        const QString unsupportedTooltip = QStringLiteral("对端版本暂不支持手动调节码率上限");
        viewer.showBitrateLimit(8, false);
        for (auto *button : buttons) {
            QVERIFY(!button->isEnabled());
            QCOMPARE(button->toolTip(), unsupportedTooltip);
        }
        QVERIFY(autoButton->isChecked());
        for (auto *button : {button4, button8, button15, button30})
            QVERIFY(!button->isChecked());

        QSignalSpy requested(&viewer, &DesktopViewer::bitrateLimitRequested);
        button8->click();
        QVERIFY(requested.isEmpty());

        viewer.showBitrateLimit(8, true);
        for (auto *button : buttons) {
            QVERIFY(button->isEnabled());
            QVERIFY(button->toolTip().isEmpty());
        }
        QVERIFY(button8->isChecked());
        QVERIFY(!autoButton->isChecked());
        button15->click();
        QCOMPARE(requested.size(), 1);
        QCOMPARE(requested.last().first().toInt(), 15);
        QVERIFY(button15->isChecked());
        QVERIFY(!button8->isChecked());
        button30->click();
        QCOMPARE(requested.last().first().toInt(), 30);
        button4->click();
        QCOMPARE(requested.last().first().toInt(), 4);
        autoButton->click();
        QCOMPARE(requested.last().first().toInt(), 0);
        // 非合法档位应回退高亮「自动」。
        viewer.showBitrateLimit(7, true);
        QVERIFY(autoButton->isChecked());
        for (auto *button : {button4, button8, button15, button30})
            QVERIFY(!button->isChecked());
        // 从已选档位切回不支持状态时也必须选中「自动」。
        viewer.showBitrateLimit(4, false);
        QVERIFY(autoButton->isChecked());
        QVERIFY(!button4->isChecked());
    }

    void hevcDiscoveryHints()
    {
        class Browser final : public DnsSdBackend {
          public:
            using DnsSdBackend::DnsSdBackend;
            void start(const QList<unsigned> &, const QList<Advertisement> &) override {}
        };
        const LanAddress link{QHostAddress("192.0.2.1"), 24, 1, "test"};
        const QByteArray peerKey(32, 'b');
        LanProbe probe([link] { return QList<LanAddress>{link}; }, 0);
        Browser *browser = nullptr;
        Discovery discovery(probe, QByteArray(32, 'a'), "Local", [&](QObject *parent) {
            return browser = new Browser(parent);
        });
        ServiceFields fields{{"v", "2"}, {"pk", QString::fromLatin1(peerKey.toHex())}, {"name", "UGVlcg"},
                             {"addr", "192.0.2.2"}, {"os", "Windows"}};
        auto resolve = [&] {
            emit browser->resolved(link.interfaceIndex, "peer", 3511, fields);
            return discovery.devicesByKey().value(peerKey);
        };
        auto peer = resolve();
        QCOMPARE(peer.key, peerKey);
        QVERIFY(!peer.codecNegotiation && !peer.hevc && !peer.hevc444);
        fields["hevc"] = "0";
        fields["yuv444"] = "1";
        peer = resolve();
        QVERIFY(peer.codecNegotiation && !peer.hevc && !peer.hevc444);
        fields["hevc"] = "1";
        peer = resolve();
        QVERIFY(peer.codecNegotiation && peer.hevc && peer.hevc444);
        fields.remove("yuv444");
        peer = resolve();
        QVERIFY(peer.hevc && !peer.hevc444);
    }

    void cursorShapeWireAndLru()
    {
        const auto shape = testCursorShape(QByteArray(600, 'p'));
        QVERIFY(shape.isValid());
        QCOMPARE(shape.hash, quint64(0x49c03a4e29e11da5));
        const auto frames = encodeCursorShape(shape);
        QCOMPARE(frames.size(), 5);
        QCOMPARE(frames.first(), QByteArray::fromHex("6d49c03a4e29e11da5002000180003000405dc0258"));
        QCOMPARE(frames.at(1).size(), 255);
        QCOMPARE(frames.at(2).size(), 255);
        QCOMPARE(frames.at(3).size(), 123);
        QCOMPARE(qFromBigEndian<quint16>(frames.at(2).constData() + 9), 244u);
        QCOMPARE(frames.last(), QByteArray::fromHex("4d0149c03a4e29e11da5"));

        CursorShapeReceiver receiver;
        for (const auto &frame : frames.sliced(0, frames.size() - 1))
            QVERIFY(!receiver.receive(frame));
        QVERIFY(receiver.receive(frames.last()) == shape);
        QCOMPARE(encodeCursorShape(shape, true), QList<QByteArray>{frames.last()});
        CursorShape hidden;
        hidden.visible = false;
        const auto hiddenFrames = encodeCursorShape(hidden);
        QCOMPARE(hiddenFrames, QList<QByteArray>{QByteArray("M\0", 2)});
        QVERIFY(receiver.receive(hiddenFrames.first()) == hidden);

        const auto first = testCursorShape("first");
        for (const auto &frame : encodeCursorShape(first))
            receiver.receive(frame);
        for (int i = 0; i < cursorShapeCacheLimit - 2; ++i) {
            const auto next = testCursorShape(QByteArray::number(i));
            for (const auto &frame : encodeCursorShape(next))
                receiver.receive(frame);
        }
        QVERIFY(receiver.receive(frames.last()) == shape);
        for (const auto &frame : encodeCursorShape(testCursorShape("new")))
            receiver.receive(frame);
        QVERIFY(!receiver.receive(encodeCursorShape(first, true).first()));
        QVERIFY(receiver.receive(frames.last()) == shape);
        receiver.clear();
        QVERIFY(!receiver.receive(frames.last()));
    }

    void cursorShapeRejectsMalformedFrames()
    {
        const auto shape = testCursorShape(QByteArray(300, 'p'));
        const auto frames = encodeCursorShape(shape);
        QCOMPARE(frames.size(), 4);
        const auto &definition = frames[0], &first = frames[1], &last = frames[2], &activate = frames[3];
        CursorShapeReceiver receiver;
        auto rejected = [&receiver](const QList<QByteArray> &wire) {
            for (const auto &frame : wire)
                if (receiver.receive(frame))
                    return false;
            return true;
        };
        QVERIFY(rejected({{}, "m", "n", "M", QByteArray("M\x02", 2), first, last, activate}));
        QVERIFY(rejected({definition.chopped(1), first, last, activate}));
        QVERIFY(rejected({definition, first.chopped(244), last, activate}));
        QVERIFY(rejected({definition, first + 'x', last, activate}));
        QVERIFY(rejected({definition, last, first, activate}));
        QVERIFY(rejected({definition, first, first, last, activate}));
        QVERIFY(rejected({definition, first, activate, last, activate}));
        QVERIFY(rejected({definition, first, last + 'x', activate}));
        auto corrupt = last;
        corrupt[1] ^= 1;
        QVERIFY(rejected({definition, first, corrupt, activate}));
        corrupt = last;
        corrupt.back() ^= 1;
        QVERIFY(rejected({definition, first, corrupt, activate}));

        const std::pair<int, quint16> invalidFields[] = {
            {9, 129}, {11, 0}, {13, shape.width}, {15, shape.height}, {17, 499}, {17, 4001}, {19, 0}, {19, 32769}};
        for (const auto &[offset, value] : invalidFields) {
            auto bad = definition;
            qToBigEndian(value, bad.data() + offset);
            QVERIFY(rejected({bad, first, last, activate}));
        }
        QVERIFY(encodeCursorShape(testCursorShape(QByteArray(cursorShapeMaxPngBytes + 1, 'x'))).isEmpty());
        QVERIFY(encodeCursorShape(testCursorShape({})).isEmpty());
        QVERIFY(rejected({definition, first}));
        receiver.clear();
        QVERIFY(rejected({last, activate}));
        QVERIFY(rejected({definition, first, last}));
        QVERIFY(receiver.receive(activate) == shape);
    }

    void cursorShapeNegotiation_data()
    {
        QTest::addColumn<int>("version");
        QTest::addColumn<bool>("withInput");
        QTest::newRow("v20-control") << 20 << true;
        QTest::newRow("v20-view-only") << 20 << false;
        QTest::newRow("v19-control") << 19 << true;
        QTest::newRow("v18-control") << 18 << true;
        QTest::newRow("v17-control") << 17 << true;
    }

    void cursorShapeNegotiation()
    {
        QFETCH(int, version);
        QFETCH(bool, withInput);
        const bool withHint = version == 20;
        class Browser final : public DnsSdBackend {
          public:
            using DnsSdBackend::DnsSdBackend;
            void start(const QList<unsigned> &, const QList<Advertisement> &) override {}
        };
        const auto capabilities = [] { return VideoCodecCapabilities{}; };
        const auto links = loop();
        QVERIFY(!links.isEmpty());
        Node viewer(links, capabilities), host(links, capabilities);
        viewer.trust(host);
        host.trust(viewer);
        const auto listener = host.probe.endpoints().value(0, {links.first(), 3511});
        const auto key = host.store.publicKey();
        Browser *browser = nullptr;
        Discovery discovery(viewer.probe, viewer.store.publicKey(), "Local", [&](QObject *parent) {
            return browser = new Browser(parent);
        });
        QVERIFY(browser);
        ServiceFields fields{{"v", "2"}, {"pk", QString::fromLatin1(key.toHex())}, {"name", "UGVlcg"},
                             {"addr", listener.link.address.toString()}, {"os", osName(localOS())},
                             {"desk", "3"}, {"input", "1"}, {"office", "1"}, {"media", "13"}, {"adapt", "1"},
                             {"cursor", "1"}, {"rtt", "1"}};
        if (version >= 18)
            fields.insert("fps", "1");
        if (version >= 19)
            fields.insert("hevc", "0");
        if (withHint)
            fields.insert("cshape", "1");
        emit browser->resolved(listener.link.interfaceIndex, "peer", listener.port, fields);
        QVERIFY(discovery.devicesByKey().contains(key));
        const auto peer = discovery.devicesByKey().value(key);
        QCOMPARE(peer.cursorShape, withHint);

        auto &view = viewer.session, &share = host.session;
        QVERIFY(DesktopTransportTest::startViewer(viewer, host, peer, version, withInput));
        QTRY_COMPARE(share.state(), DesktopSession::Requested);
        QSignalSpy wire(DesktopTransportTest::control(view), &TrustedChannel::message);
        QSignalSpy received(&view, &DesktopSession::cursorShapeReceived);
        share.accept();
        QTRY_COMPARE(view.state(), DesktopSession::Viewing);
        for (auto *session : {&share, &view}) {
            QCOMPARE(session->supportsCursorShape(), withHint);
            QCOMPARE(session->canSyncCursorShape(), withHint);
            QCOMPARE(session->interactive(), withInput);
            QCOMPARE(session->codecProtocol(), version >= 19);
            QCOMPARE(session->frameRateProtocol(), version >= 18);
            QVERIFY(session->supportsRttProbe());
        }
        QVERIFY(!wire.isEmpty());
        const auto reply = wire.first().first().toByteArray();
        const int options = version >= 19 ? 4 : 2;
        QCOMPARE(reply.size(), (withInput ? 4 : 3) + options);
        QCOMPARE(reply[reply.size() - options], char(version));
        const auto shape = testCursorShape("cursor");
        share.sendCursorShape(shape);
        share.enableSound(true);
        QTRY_VERIFY(view.peerSound());
        // v17–v20 的真实客户端不认识 O，收到额外帧可能直接断开，必须检查线上帧序列。
        QVERIFY(!wire.contains({QByteArray("Om") + char(0)}));
        QVERIFY(!view.supportsBitrateControl());
        const auto request = QByteArray("OM") + char(8);
        QSignalSpy requests(DesktopTransportTest::control(share), &TrustedChannel::message);
        QVERIFY(DesktopTransportTest::control(view)->send(request));
        QTRY_VERIFY(requests.contains({request}));
        QCOMPARE(share.bitrateLimitMbps(), 0);
        if (withHint && withInput) {
            QCOMPARE(received.size(), 1);
            QCOMPARE(cursorFrames(wire), encodeCursorShape(shape));
        } else {
            QVERIFY(received.isEmpty());
            QVERIFY(cursorFrames(wire).isEmpty());
            if (withHint) {
                auto *channel = DesktopTransportTest::control(share);
                for (const auto &frame : encodeCursorShape(shape))
                    QVERIFY(channel->send(frame));
                share.enableSound(false);
                QTRY_VERIFY(!view.peerSound());
                QVERIFY(received.isEmpty());
                QCOMPARE(view.state(), DesktopSession::Viewing);
            }
        }
    }

    void cursorShapeTransport()
    {
        const auto capabilities = [] { return VideoCodecCapabilities{}; };
        const auto links = loop();
        QVERIFY(!links.isEmpty());
        Node viewer(links, capabilities), host(links, capabilities);
        viewer.trust(host);
        host.trust(viewer);
        const auto listener = host.probe.endpoints().value(0, {links.first(), 3511});
        NearbyDevice peer{host.store.publicKey(), "Peer", localOS(), {listener.link.address, listener.port}, listener.link};
        peer.cursorShape = true;
        auto &view = viewer.session, &share = host.session;
        view.setRemoteCursorVisible(false);
        QVERIFY(DesktopTransportTest::startViewer(viewer, host, peer, 20, true));
        QTRY_COMPARE(share.state(), DesktopSession::Requested);
        QSignalSpy wire(DesktopTransportTest::control(view), &TrustedChannel::message);
        QSignalSpy received(&view, &DesktopSession::cursorShapeReceived);
        share.accept();
        QTRY_COMPARE(view.state(), DesktopSession::Viewing);
        QVERIFY(!share.captureCursorVisible());

        auto send = [&](const CursorShape &shape) {
            wire.clear();
            const auto count = received.size();
            share.sendCursorShape(shape);
            return QTest::qWaitFor([&] { return received.size() > count; });
        };
        const auto shape = testCursorShape(QByteArray(cursorShapeMaxPngBytes, 'p'));
        QVERIFY(send(shape));
        QCOMPARE(cursorFrames(wire), encodeCursorShape(shape));
        QCOMPARE(received.last().first().value<CursorShape>(), shape);
        QVERIFY(send(shape));
        QCOMPARE(cursorFrames(wire), encodeCursorShape(shape, true));
        QCOMPARE(cursorFrames(wire).first().size(), 10);

        for (int i = 0; i < cursorShapeCacheLimit - 1; ++i)
            QVERIFY(send(testCursorShape(QByteArray::number(i))));
        QVERIFY(send(shape));
        QCOMPARE(cursorFrames(wire), encodeCursorShape(shape, true));
        QVERIFY(send(testCursorShape("extra")));
        const auto evicted = testCursorShape("0");
        QVERIFY(send(evicted));
        QCOMPARE(cursorFrames(wire), encodeCursorShape(evicted));

        CursorShape hidden;
        hidden.visible = false;
        QVERIFY(send(hidden));
        QCOMPARE(cursorFrames(wire), encodeCursorShape(hidden));
        QCOMPARE(received.last().first().value<CursorShape>(), hidden);

        share.updateHostDisplays({{1, "Main", {1920, 1080}, true, "primary"}});
        QTRY_COMPARE(view.displayId(), 1u);
        QVERIFY(send(evicted));
        QCOMPARE(cursorFrames(wire), encodeCursorShape(evicted));

        QSignalSpy unavailable(&view, &DesktopSession::remoteCursorUnavailable);
        share.reportCursorUnavailable();
        QTRY_COMPARE(unavailable.size(), 1);
        for (auto *session : {&share, &view}) {
            QVERIFY(session->supportsCursorShape());
            QVERIFY(!session->canSyncCursorShape());
            QVERIFY(session->captureCursorVisible());
        }
        QVERIFY(!view.prefersRemoteCursor());
        wire.clear();
        const auto count = received.size();
        share.sendCursorShape(shape);
        share.enableSound(true);
        QTRY_VERIFY(view.peerSound());
        QCOMPARE(received.size(), count);
        QVERIFY(cursorFrames(wire).isEmpty());
    }

    void capsLockNegotiation_data()
    {
        QTest::addColumn<int>("version");
        QTest::addColumn<bool>("withInput");
        QTest::newRow("v21-control") << 21 << true;
        QTest::newRow("v21-view-only") << 21 << false;
        QTest::newRow("v20-control") << 20 << true;
    }

    void capsLockNegotiation()
    {
        QFETCH(int, version);
        QFETCH(bool, withInput);
        const auto links = loop();
        QVERIFY(!links.isEmpty());
        const auto capabilities = [] { return VideoCodecCapabilities{}; };
        Node viewer(links, capabilities), host(links, capabilities);
        viewer.trust(host);
        host.trust(viewer);
        const auto listener = host.probe.endpoints().value(0, {links.first(), 3511});
        NearbyDevice peer{host.store.publicKey(), "Peer", localOS(), {listener.link.address, listener.port}, listener.link};
        peer.cursorShape = true;
        peer.capsLockState = version == 21;
        auto &view = viewer.session, &share = host.session;
        QVERIFY(DesktopTransportTest::startViewer(viewer, host, peer, version, withInput));
        QTRY_COMPARE(share.state(), DesktopSession::Requested);
        auto *viewChannel = DesktopTransportTest::control(view);
        auto *shareChannel = DesktopTransportTest::control(share);
        QSignalSpy viewWire(viewChannel, &TrustedChannel::message);
        QSignalSpy shareWire(shareChannel, &TrustedChannel::message);
        QSignalSpy received(&view, &DesktopSession::capsLockReceived);
        QSignalSpy receivedByShare(&share, &DesktopSession::capsLockReceived);
        share.accept();
        QTRY_COMPARE(view.state(), DesktopSession::Viewing);
        QCOMPARE(share.state(), DesktopSession::Sharing);
        QVERIFY(!viewWire.isEmpty());
        const auto reply = viewWire.first().first().toByteArray();
        const int baseSize = withInput ? 4 : 3;
        QCOMPARE(reply.size(), baseSize + 4);
        QCOMPARE(reply[baseSize], char(version));
        for (auto *session : {&share, &view}) {
            QCOMPARE(session->supportsCapsLockState(), version == 21);
            QVERIFY(session->supportsCursorShape());
            QVERIFY(!session->remoteCapsLock().has_value());
        }

        const auto onMessage = QByteArray("O", 1).append(char(1));
        const auto offMessage = QByteArray("O", 1).append(char(0));
        if (version == 21 && withInput) {
            share.reportCapsLock(true);
            QTRY_COMPARE(received.size(), 1);
            QCOMPARE(received.at(0).at(0).toBool(), true);
            QCOMPARE(view.remoteCapsLock(), std::optional(true));
            share.reportCapsLock(false);
            QTRY_COMPARE(received.size(), 2);
            QCOMPARE(received.at(1).at(0).toBool(), false);
            QCOMPARE(view.remoteCapsLock(), std::optional(false));
            QList<QByteArray> reports;
            for (const auto &entry : viewWire) {
                const auto message = entry.first().toByteArray();
                if (message.startsWith('O'))
                    reports.append(message);
            }
            QCOMPARE(reports, (QList<QByteArray>{onMessage, offMessage}));

            // 验证长度、取值和消息方向，随后用同一通道的有效消息确认处理完毕。
            for (const auto &message : {QByteArray("O"), QByteArray("O", 1).append(char(2)), onMessage + char(0)})
                QVERIFY(shareChannel->send(message));
            QSignalSpy focus(&view, &DesktopSession::focusReceived);
            share.reportFocus(InputFocus::Text);
            QTRY_COMPARE(focus.size(), 1);
            QCOMPARE(received.size(), 2);
            QCOMPARE(view.remoteCapsLock(), std::optional(false));

            QVERIFY(viewChannel->send(onMessage));
            QTRY_VERIFY(std::any_of(shareWire.cbegin(), shareWire.cend(), [&](const auto &entry) {
                return entry.first().toByteArray() == onMessage;
            }));
            QVERIFY(receivedByShare.isEmpty());
            QVERIFY(!share.remoteCapsLock().has_value());
        } else {
            share.reportCapsLock(true);
            share.reportCapsLock(false);
            view.reportCapsLock(true);
            share.enableSound(true);
            QTRY_VERIFY(view.peerSound());
            for (const auto &entry : viewWire)
                QVERIFY(!entry.first().toByteArray().startsWith('O'));

            // 未协商能力或只读时，忽略对端主动发送的状态。
            QVERIFY(shareChannel->send(onMessage));
            share.enableSound(false);
            QTRY_VERIFY(!view.peerSound());
            QVERIFY(received.isEmpty());
            QVERIFY(!view.remoteCapsLock().has_value());
        }
        QCOMPARE(view.state(), DesktopSession::Viewing);
        QCOMPARE(share.state(), DesktopSession::Sharing);
        share.interrupt(QStringLiteral("测试中断"));
        QTRY_COMPARE(view.state(), DesktopSession::Interrupted);
        for (auto *session : {&share, &view}) {
            QVERIFY(!session->supportsCapsLockState());
            QVERIFY(!session->remoteCapsLock().has_value());
        }
    }

    void initialMediaPrefsNegotiation_data()
    {
        QTest::addColumn<int>("version");
        QTest::addColumn<bool>("withInput");
        QTest::addColumn<VideoQuality>("requestedQuality");
        QTest::addColumn<int>("requestedFps");
        QTest::newRow("v23-control") << 23 << true << VideoQuality::QHD << 120;
        QTest::newRow("v23-view-only") << 23 << false << VideoQuality::UHD << 30;
        QTest::newRow("v23-control-720p") << 23 << true << VideoQuality::HD << 120;
        QTest::newRow("v22-control") << 22 << true << VideoQuality::QHD << 120;
        QTest::newRow("v22-view-only") << 22 << false << VideoQuality::UHD << 30;
        QTest::newRow("v22-explicit-defaults") << 22 << true << VideoQuality::FullHD << videoFps;
        QTest::newRow("v21-fallback") << 21 << true << VideoQuality::QHD << 120;
    }

    void initialMediaPrefsNegotiation()
    {
        QFETCH(int, version);
        QFETCH(bool, withInput);
        QFETCH(VideoQuality, requestedQuality);
        QFETCH(int, requestedFps);
        const auto links = loop();
        QVERIFY(!links.isEmpty());
        const bool negotiated = version >= 22;
        const auto quality = negotiated ? requestedQuality : VideoQuality::FullHD;
        const int fps = negotiated ? requestedFps : videoFps;
        const auto capabilities = [] { return VideoCodecCapabilities{}; };
        QList<QByteArray> requests;
        Node viewer(links, capabilities), host(links, capabilities);
        viewer.trust(host);
        host.trust(viewer);
        const auto listener = host.probe.endpoints().value(0, {links.first(), 3511});
        NearbyDevice peer{host.store.publicKey(), "Peer", localOS(), {listener.link.address, listener.port}, listener.link};
        peer.capsLockState = true;
        peer.initialMediaPrefs = negotiated;
        peer.stopReason = version == 23;
        auto &view = viewer.session, &share = host.session;
        connect(&share, &DesktopSession::changed, this, [&] {
            if (share.state() == DesktopSession::Connecting)
                connect(DesktopTransportTest::control(share), &TrustedChannel::message, &share,
                        [&](const QByteArray &message) { requests.append(message); });
        });

        if (requestedQuality == VideoQuality::FullHD) {
            view.chooseQuality(VideoQuality::QHD);
            view.chooseFrameRate(120);
            connect(&view, &DesktopSession::changed, this, [&] {
                if (view.state() == DesktopSession::Connecting) {
                    view.chooseQuality(requestedQuality);
                    view.chooseFrameRate(requestedFps);
                }
            });
        } else {
            view.chooseQuality(requestedQuality);
            view.chooseFrameRate(requestedFps);
        }
        // 低于 720p 与高于 4K 的档位都应在建连前被忽略。
        view.chooseQuality(VideoQuality(qint8(-2)));
        view.chooseQuality(VideoQuality(3));
        view.chooseFrameRate(90);

        QVERIFY(DesktopTransportTest::startViewer(viewer, host, peer, version, withInput, true));
        QTRY_COMPARE(share.state(), DesktopSession::Requested);
        QVERIFY(!requests.isEmpty());
        const int baseSize = withInput ? 4 : 3;
        QByteArray options(4, '\0');
        options[0] = char(version);
        options[1] = 1;
        if (negotiated)
            options.append(char(quality)).append(char(fps));
        QCOMPARE(requests.first().at(0), withInput ? 'c' : 'v');
        QCOMPARE(requests.first().mid(baseSize), options);
        QCOMPARE(share.quality(), quality);
        QCOMPARE(share.frameRate(), fps);

        QSignalSpy replies(DesktopTransportTest::control(view), &TrustedChannel::message);
        QSignalSpy displays(&share, &DesktopSession::displaySwitched);
        QSignalSpy bitrates(&share, &DesktopSession::bitrateChanged);
        share.accept();
        QCOMPARE(share.state(), DesktopSession::Sharing);
        QCOMPARE(share.quality(), quality);
        QCOMPARE(share.frameRate(), fps);
        share.updateHostDisplays({{1, "Main", {3840, 2160}, true, "main"}});
        QTRY_COMPARE(view.state(), DesktopSession::Viewing);
        QTRY_COMPARE(view.displayId(), 1u);
        QVERIFY(!replies.isEmpty());
        const auto reply = replies.first().first().toByteArray();
        QCOMPARE(reply.at(0), withInput ? 'a' : 'y');
        QCOMPARE(reply.mid(baseSize), options);
        QCOMPARE(view.supportsBitrateControl(), negotiated);
        QCOMPARE(replies.contains({QByteArray("Om") + char(0)}), negotiated);
        for (auto *session : {&view, &share}) {
            QCOMPARE(session->supportsInitialMediaPrefs(), negotiated);
            QVERIFY(session->supportsCapsLockState() && session->supportsCursorShape());
            QCOMPARE(session->quality(), quality);
            QCOMPARE(session->qualityLimit(), quality);
            QCOMPARE(session->frameRate(), fps);
            QCOMPARE(session->frameRateLimit(), fps);
        }
        if (quality != VideoQuality::FullHD || fps != videoFps) {
            QTRY_COMPARE(bitrates.size(), 1);
            QCOMPARE(bitrates.first().first().toInt(), qualityBitrate(quality, fps));
        }

        QSignalSpy frames(&view, &DesktopSession::frame);
        const auto picture = fixture();
        share.sendFrame(picture, rtpTime(videoClockUs()), true);
        QTRY_COMPARE(frames.size(), 1);
        QCOMPARE(nalUnits(frames.first().first().toByteArray()), nalUnits(picture));
        view.picturePresented();
        // 等待同一通道后发的声音消息，确认首帧前后的请求都已收到。
        view.enableSound(true);
        QTRY_VERIFY(share.peerSound());
        QCOMPARE(displays.size(), 1);
        for (const auto &message : requests)
            QVERIFY(!message.startsWith('Q') && !message.startsWith('G'));

        view.stop();
        QTRY_COMPARE(share.state(), DesktopSession::Idle);
        QVERIFY(!share.supportsInitialMediaPrefs() && !view.supportsInitialMediaPrefs());
    }

    // 验证查看端可在运行期手动切换到 720p（HD）并由共享端同步画质上限。
    void manual720pQualitySwitch()
    {
        const auto links = loop();
        QVERIFY(!links.isEmpty());
        const auto capabilities = [] { return VideoCodecCapabilities{}; };
        Node viewer(links, capabilities), host(links, capabilities);
        viewer.trust(host);
        host.trust(viewer);
        const auto listener = host.probe.endpoints().value(0, {links.first(), 3511});
        NearbyDevice peer{host.store.publicKey(), "Peer", localOS(), {listener.link.address, listener.port}, listener.link};
        peer.initialMediaPrefs = true;
        auto &view = viewer.session, &share = host.session;
        QVERIFY(DesktopTransportTest::startViewer(viewer, host, peer, 22, true));
        QTRY_COMPARE(share.state(), DesktopSession::Requested);
        share.accept();
        share.updateHostDisplays({{1, "Main", {1920, 1080}, true, "main"}});
        QTRY_COMPARE(view.state(), DesktopSession::Viewing);
        QTRY_COMPARE(view.displayId(), 1u);
        QCOMPARE(view.quality(), VideoQuality::FullHD);

        view.chooseQuality(VideoQuality::HD);
        QTRY_COMPARE(view.quality(), VideoQuality::HD);
        QTRY_COMPARE(view.qualityLimit(), VideoQuality::HD);
        QTRY_COMPARE(share.quality(), VideoQuality::HD);
        QTRY_COMPARE(share.qualityLimit(), VideoQuality::HD);
        QVERIFY(!view.connectionStats().adaptiveReduced);
        QVERIFY(!share.connectionStats().adaptiveReduced);

        view.stop();
        QTRY_COMPARE(share.state(), DesktopSession::Idle);
    }

    // 验证共享端握手接受 Android（平台号 3）作为控制端，并在 macOS 上启用 Mac 键位映射。
    void androidControllerHandshake()
    {
        const auto links = loop();
        QVERIFY(!links.isEmpty());
        const auto capabilities = [] { return VideoCodecCapabilities{}; };
        Node androidViewer(links, capabilities, DesktopOS::android), host(links, capabilities);
        androidViewer.trust(host);
        host.trust(androidViewer);
        const auto listener = host.probe.endpoints().value(0, {links.first(), 3511});
        NearbyDevice peer{host.store.publicKey(), "Peer", localOS(), {listener.link.address, listener.port}, listener.link};
        peer.desktop = DesktopAccess::Control;
        peer.initialMediaPrefs = true;
        auto &view = androidViewer.session, &share = host.session;
        QVERIFY(DesktopTransportTest::startViewer(androidViewer, host, peer, 22, true));
        QTRY_COMPARE(share.state(), DesktopSession::Requested);
        QCOMPARE(share.peerOS(), DesktopOS::android);
        if (localOS() == DesktopOS::macOS)
            QVERIFY(DesktopTransportTest::macKeyboardProtocol(share));
        share.accept();
        QTRY_COMPARE(share.state(), DesktopSession::Sharing);
        QTRY_COMPARE(view.state(), DesktopSession::Viewing);
        QCOMPARE(share.peerOS(), DesktopOS::android);
        QCOMPARE(view.peerOS(), localOS());

        view.stop();
        QTRY_COMPARE(share.state(), DesktopSession::Idle);
    }

    // 验证共享端握手接受 iOS（平台号 4）作为控制端，并在 macOS 上启用 Mac 键位映射。
    void iosControllerHandshake()
    {
        const auto links = loop();
        QVERIFY(!links.isEmpty());
        const auto capabilities = [] { return VideoCodecCapabilities{}; };
        Node iosViewer(links, capabilities, DesktopOS::ios), host(links, capabilities);
        iosViewer.trust(host);
        host.trust(iosViewer);
        const auto listener = host.probe.endpoints().value(0, {links.first(), 3512});
        NearbyDevice peer{host.store.publicKey(), "Peer", localOS(), {listener.link.address, listener.port}, listener.link};
        peer.desktop = DesktopAccess::Control;
        peer.initialMediaPrefs = true;
        auto &view = iosViewer.session, &share = host.session;
        QVERIFY(DesktopTransportTest::startViewer(iosViewer, host, peer, 22, true));
        QTRY_COMPARE(share.state(), DesktopSession::Requested);
        QCOMPARE(share.peerOS(), DesktopOS::ios);
        if (localOS() == DesktopOS::macOS)
            QVERIFY(DesktopTransportTest::macKeyboardProtocol(share));
        share.accept();
        QTRY_COMPARE(share.state(), DesktopSession::Sharing);
        QTRY_COMPARE(view.state(), DesktopSession::Viewing);
        QCOMPARE(share.peerOS(), DesktopOS::ios);
        QCOMPARE(view.peerOS(), localOS());

        view.stop();
        QTRY_COMPARE(share.state(), DesktopSession::Idle);
    }

    void stopReasonPropagatesToViewer_data()
    {
        QTest::addColumn<int>("version");
        QTest::addColumn<bool>("withInput");
        QTest::addColumn<QString>("reason");
        QTest::addColumn<QString>("wireReason");
        const auto failure = QStringLiteral("无法创建 macOS 虚拟显示器（已重试），请检查显示状态后重试。");
        const auto prefix = QString(84, u'屏');
        const auto exact = QString(250, u'A') + QStringLiteral("😀");
        QTest::newRow("v23-chinese") << 23 << true << failure << failure;
        QTest::newRow("v23-split-chinese") << 23 << false << (prefix + failure) << prefix;
        QTest::newRow("v23-split-emoji") << 23 << true << (prefix + QStringLiteral("😀")) << prefix;
        QTest::newRow("v23-full-frame") << 23 << false << (exact + failure) << exact;
        QTest::newRow("v23-normal-stop") << 23 << true << QString{} << QString{};
        QTest::newRow("v22-single-byte") << 22 << true << failure << QString{};
    }

    void stopReasonPropagatesToViewer()
    {
        QFETCH(int, version);
        QFETCH(bool, withInput);
        QFETCH(QString, reason);
        QFETCH(QString, wireReason);
        const auto links = loop();
        QVERIFY(!links.isEmpty());
        Node viewer(links), host(links);
        viewer.trust(host);
        host.trust(viewer);
        const auto listener = host.probe.endpoints().value(0, {links.first(), 3511});
        NearbyDevice peer{host.store.publicKey(), "Peer", localOS(), {listener.link.address, listener.port}, listener.link};
        peer.initialMediaPrefs = true;
        peer.stopReason = version == 23;
        auto &view = viewer.session, &share = host.session;
        QVERIFY(DesktopTransportTest::startViewer(viewer, host, peer, version, withInput));
        QTRY_COMPARE(share.state(), DesktopSession::Requested);
        QSignalSpy wire(DesktopTransportTest::control(view), &TrustedChannel::message);
        share.accept();
        QTRY_COMPARE(view.state(), DesktopSession::Viewing);
        QSignalSpy hostNotices(&share, &DesktopSession::notice);
        QSignalSpy viewerNotices(&view, &DesktopSession::notice);
        share.stop(reason);
        QTRY_COMPARE(view.state(), DesktopSession::Idle);
        QCOMPARE(share.state(), DesktopSession::Idle);
        QCOMPARE(hostNotices.size(), 1);
        QCOMPARE(hostNotices.first().first().toString(), reason.isEmpty() ? QStringLiteral("本次桌面会话已结束。") : reason);
        QCOMPARE(viewerNotices.size(), 1);
        QCOMPARE(viewerNotices.first().first().toString(),
                 wireReason.isEmpty() ? QStringLiteral("对方已结束本次桌面会话。") : wireReason);
        QVERIFY(!wire.isEmpty());
        QCOMPARE(wire.last().first().toByteArray(), QByteArray("X") + wireReason.toUtf8());
    }

    void rejectsInvalidInitialMediaPrefsReply_data()
    {
        QTest::addColumn<QByteArray>("options");
        QTest::addColumn<QString>("reason");
        const auto invalid = QStringLiteral("对方发送了无效的桌面消息。");
        const auto unnegotiated = QStringLiteral("对方确认了未协商的画质或帧率。");
        QTest::newRow("missing-fps") << QByteArray::fromHex("1601000001") << invalid;
        QTest::newRow("below-720p") << QByteArray::fromHex("16010000fe78") << invalid;
        QTest::newRow("over-4k") << QByteArray::fromHex("160100000378") << invalid;
        QTest::newRow("invalid-fps") << QByteArray::fromHex("16010000015a") << invalid;
        QTest::newRow("invalid-format") << QByteArray::fromHex("160100010178") << invalid;
        QTest::newRow("different-quality") << QByteArray::fromHex("160100000278") << unnegotiated;
        QTest::newRow("different-fps") << QByteArray::fromHex("16010000013c") << unnegotiated;
        QTest::newRow("unexpected-v21") << QByteArray::fromHex("15010000") << QStringLiteral("桌面请求状态已改变。");
    }

    void rejectsInvalidInitialMediaPrefsReply()
    {
        QFETCH(QByteArray, options);
        QFETCH(QString, reason);
        const auto links = loop();
        QVERIFY(!links.isEmpty());
        const auto capabilities = [] { return VideoCodecCapabilities{}; };
        Node viewer(links, capabilities), host(links, capabilities);
        viewer.trust(host);
        host.trust(viewer);
        const auto listener = host.probe.endpoints().value(0, {links.first(), 3511});
        NearbyDevice peer{host.store.publicKey(), "Peer", localOS(), {listener.link.address, listener.port}, listener.link};
        peer.initialMediaPrefs = true;
        auto &view = viewer.session, &share = host.session;
        view.chooseQuality(VideoQuality::QHD);
        view.chooseFrameRate(120);
        QSignalSpy notices(&view, &DesktopSession::notice);
        QVERIFY(DesktopTransportTest::startViewer(viewer, host, peer, 22, false));
        QTRY_COMPARE(share.state(), DesktopSession::Requested);
        const auto reply = QByteArray::fromHex("790dab") + options;
        QVERIFY(DesktopTransportTest::control(share)->send(reply));
        QTRY_COMPARE(view.state(), DesktopSession::Idle);
        QVERIFY(!notices.isEmpty());
        QCOMPARE(notices.last().first().toString(), reason);
        QVERIFY(!view.supportsInitialMediaPrefs());
    }

    void videoFormatPreferenceSurvivesReconnect()
    {
        const auto capabilities = [] { return VideoCodecCapabilities{true, true, true, true}; };
        const auto links = loop();
        QVERIFY(!links.isEmpty());
        Node viewer(links, capabilities), host(links, capabilities);
        viewer.trust(host);
        host.trust(viewer);
        const auto listener = host.probe.endpoints().value(0, {links.first(), 3511});
        NearbyDevice peer{host.store.publicKey(), "Peer", localOS(), {listener.link.address, listener.port}, listener.link};
        peer.extendedDesktop = peer.richMedia = peer.adaptiveVideo = peer.cursorVisibility = peer.rttProbe = true;
        peer.frameRateControl = peer.codecNegotiation = peer.hevc = peer.hevc444 = true;
        auto &view = viewer.session, &share = host.session;
        for (const bool reconnect : {false, true}) {
            QVERIFY(DesktopTransportTest::startViewer(viewer, host, peer, 19, false));
            QTRY_COMPARE(share.state(), DesktopSession::Requested);
            share.accept();
            QTRY_COMPARE(view.state(), DesktopSession::Viewing);
            QCOMPARE(view.codec(), reconnect ? VideoCodec::H264 : VideoCodec::HEVC);
            QCOMPARE(share.codec(), view.codec());
            if (!reconnect) {
                view.chooseVideoFormat(VideoCodec::H264, VideoChroma::YUV420);
                QTRY_COMPARE(view.codec(), VideoCodec::H264);
                QCOMPARE(share.codec(), VideoCodec::H264);
            }
            view.stop();
            QTRY_COMPARE(share.state(), DesktopSession::Idle);
        }
    }

    void hevcNegotiationAndFallback_data()
    {
        QTest::addColumn<int>("version");
        QTest::addColumn<int>("encodeLimit");
        QTest::addColumn<int>("decodeLimit");
        QTest::newRow("v19-full") << 19 << 2 << 2;
        QTest::newRow("v19-main-encoder") << 19 << 1 << 2;
        QTest::newRow("v19-main-decoder") << 19 << 2 << 1;
        QTest::newRow("v19-no-encoder") << 19 << 0 << 2;
        QTest::newRow("v19-no-decoder") << 19 << 2 << 0;
        QTest::newRow("v18") << 18 << 2 << 2;
        QTest::newRow("v17") << 17 << 2 << 2;
    }

    void hevcNegotiationAndFallback()
    {
        QFETCH(int, version);
        QFETCH(int, encodeLimit);
        QFETCH(int, decodeLimit);
        Node host(loop(), [=] { return VideoCodecCapabilities{encodeLimit > 0, false, encodeLimit == 2, false}; });
        Node viewer(loop(), [=] { return VideoCodecCapabilities{false, decodeLimit > 0, false, decodeLimit == 2}; });
        QVERIFY(!host.probe.endpoints().isEmpty() && !viewer.probe.endpoints().isEmpty());
        viewer.trust(host);
        host.trust(viewer);
        auto peer = host.target();
        peer.extendedDesktop = peer.richMedia = peer.adaptiveVideo = peer.cursorVisibility = peer.rttProbe = true;
        peer.frameRateControl = version >= 18;
        peer.codecNegotiation = version == 19;
        peer.hevc = version == 19 && encodeLimit > 0;
        peer.hevc444 = peer.hevc && encodeLimit == 2;
        auto &view = viewer.session, &share = host.session;
        view.view(peer, true);
        QTRY_COMPARE(share.state(), DesktopSession::Requested);
        QSignalSpy replies(view.findChild<TrustedChannel *>(), &TrustedChannel::message);
        share.accept();
        share.updateHostDisplays({{1, "Main", {1920, 1080}, true, "main"}});
        QTRY_COMPARE(view.displayId(), 1u);
        QCOMPARE(quint8(replies.first().first().toByteArray()[4]), version);
        const bool hevc = version == 19 && qMin(encodeLimit, decodeLimit) > 0;
        const bool full = version == 19 && qMin(encodeLimit, decodeLimit) == 2;
        for (auto *session : {&share, &view}) {
            QCOMPARE(session->codecProtocol(), version == 19);
            QTRY_COMPARE(session->dataLink().supportsEnhancedTransfer(), version == 19);
            QCOMPARE(session->supportsHevc(), hevc);
            QCOMPARE(session->supportsChroma444(), full);
            QCOMPARE(session->codec(), hevc ? VideoCodec::HEVC : VideoCodec::H264);
            QCOMPARE(session->preferredCodec(), session->codec());
            QCOMPARE(session->chroma(), VideoChroma::YUV420);
        }

        QSignalSpy frames(&view, &DesktopSession::frame);
        auto deliver = [&](const QByteArray &data) {
            const auto before = frames.size();
            share.sendFrame(data, rtpTime(videoClockUs()), true);
            QTRY_COMPARE(frames.size(), before + 1);
            view.picturePresented();
        };
        deliver(hevc ? hevcKeyframe() : fixture());
        QSignalSpy boundaries(&view, &DesktopSession::displaySwitched);
        view.chooseVideoFormat(VideoCodec::HEVC, VideoChroma::YUV444);
        if (full) {
            QTRY_COMPARE(view.chroma(), VideoChroma::YUV444);
            QTRY_COMPARE(boundaries.size(), 1);
            QCOMPARE(share.preferredChroma(), VideoChroma::YUV444);
            QCOMPARE(view.connectionStats().chroma, VideoChroma::YUV444);
            deliver(hevc444ProbeFrame());
            view.chooseFrameRate(120);
            QTRY_COMPARE(view.frameRate(), 120);
            QTRY_COMPARE(boundaries.size(), 2);
            share.sendFrame("invalid", rtpTime(videoClockUs()), true);
            QTRY_COMPARE(view.frameRate(), 60);
            QTRY_COMPARE(boundaries.size(), 3);
            QCOMPARE(view.chroma(), VideoChroma::YUV444);
            QVERIFY(view.reduceVideoFormat());
            QVERIFY(view.reduceVideoFormat());
            QTRY_COMPARE(view.chroma(), VideoChroma::YUV420);
            QTRY_COMPARE(boundaries.size(), 4);
            QCOMPARE(view.preferredChroma(), VideoChroma::YUV444);
            QCOMPARE(view.codec(), VideoCodec::HEVC);
            deliver(hevcKeyframe());
        }
        if (hevc) {
            const auto before = boundaries.size();
            QVERIFY(share.reduceVideoFormat());
            QTRY_COMPARE(view.codec(), VideoCodec::H264);
            QTRY_COMPARE(boundaries.size(), before + 1);
            QCOMPARE(view.preferredCodec(), VideoCodec::HEVC);
            QCOMPARE(view.preferredChroma(), full ? VideoChroma::YUV444 : VideoChroma::YUV420);
        }
        QVERIFY(!view.reduceVideoFormat() && !share.reduceVideoFormat());
        QCOMPARE(view.chroma(), VideoChroma::YUV420);
        QCOMPARE(view.connectionStats().codec, VideoCodec::H264);
        deliver(fixture());
        if (full) {
            const auto beforeChoice = boundaries.size();
            view.chooseVideoFormat(VideoCodec::HEVC, VideoChroma::YUV420);
            QTRY_COMPARE(view.codec(), VideoCodec::HEVC);
            QTRY_COMPARE(boundaries.size(), beforeChoice + 1);
            deliver(hevcKeyframe());
            view.chooseVideoFormat(VideoCodec::H264, VideoChroma::YUV420);
            QTRY_COMPARE(view.codec(), VideoCodec::H264);
            QTRY_COMPARE(boundaries.size(), beforeChoice + 2);
            deliver(fixture());
            const auto beforeTimeout = boundaries.size();
            view.chooseVideoFormat(VideoCodec::HEVC, VideoChroma::YUV420);
            QTRY_COMPARE(view.codec(), VideoCodec::HEVC);
            // 新格式静默时由首帧定时器降级，显式选择的偏好保持不变。
            QTRY_COMPARE_WITH_TIMEOUT(view.codec(), VideoCodec::H264, 3000);
            QTRY_COMPARE(boundaries.size(), beforeTimeout + 2);
            QCOMPARE(view.quality(), VideoQuality::FullHD);
            QCOMPARE(view.preferredCodec(), VideoCodec::HEVC);
            deliver(fixture());
            view.chooseVideoFormat(VideoCodec::H264, VideoChroma::YUV420);
            QTRY_COMPARE(view.preferredCodec(), VideoCodec::H264);
            const auto beforeQuality = boundaries.size();
            QVERIFY(share.recoverVideo());
            QTRY_COMPARE(view.quality(), VideoQuality::HD);
            QTRY_COMPARE(boundaries.size(), beforeQuality + 1);
            const auto before = boundaries.size();
            QVERIFY(share.recoverVideo());
            QTRY_VERIFY_WITH_TIMEOUT(boundaries.size() > before, 2000);
            deliver(fixture());
        }
        QCOMPARE(share.state(), DesktopSession::Sharing);
        QCOMPARE(view.state(), DesktopSession::Viewing);
        view.stop();
        QTRY_COMPARE(share.state(), DesktopSession::Idle);
        QVERIFY(!view.codecProtocol() && !share.supportsHevc());
    }

#ifdef Q_OS_MACOS
    void macHevc420ProbeDecode()
    {
        if (!VTIsHardwareDecodeSupported(kCMVideoCodecType_HEVC))
            QSKIP("当前环境未提供 HEVC 硬件解码");
        constexpr auto hevc = VideoCodec::HEVC;
        constexpr quint32 stamp = 90000;
        QSize picture;
        quint32 decodedStamp = 0;
        OSType pixel = 0;
        auto decode = [&](const QByteArray &data) {
            QString error;
            {
                MacVideoDecoder decoder([&](CVPixelBufferRef frame, quint32 time) {
                    picture = {int(CVPixelBufferGetWidth(frame)), int(CVPixelBufferGetHeight(frame))};
                    decodedStamp = time;
                    pixel = CVPixelBufferGetPixelFormatType(frame);
                }, [&](QString reason) { error = reason; }, hevc, VideoChroma::YUV420);
                decoder.push(data, stamp);
            }
            return error;
        };
        const auto error = decode(hevc420ProbeFrame());
        // 用已有的 HEVC Main 码流确认当前环境能启动解码会话。
        if (!error.isEmpty() && decode(weakNetworkGop(hevc).first()) == error)
            QSKIP(qPrintable(error));
        QVERIFY2(error.isEmpty(), qPrintable(error));
        QCOMPARE(picture, QSize(256, 192));
        QCOMPARE(decodedStamp, stamp);
        QCOMPARE(pixel, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange);
    }

    void macHevcHardwareLoopback_data()
    {
        QTest::addColumn<VideoChroma>("chroma");
        QTest::newRow("Main") << VideoChroma::YUV420;
        QTest::newRow("Main444") << VideoChroma::YUV444;
    }

    void macHevcHardwareLoopback()
    {
        QFETCH(VideoChroma, chroma);
        const auto caps = localVideoCapabilities();
        if (!caps.hevcEncode || !caps.hevcDecode)
            QSKIP("当前环境未提供 HEVC 硬件编码和解码");
        const bool full = chroma == VideoChroma::YUV444;
        if (full && (!caps.hevc444Encode || !caps.hevc444Decode))
            QSKIP("当前硬件未提供 Main 4:4:4 编解码");
        constexpr auto hevc = VideoCodec::HEVC;
        const QSize size(640, 360);
        const OSType pixel = full ? kCVPixelFormatType_32BGRA : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
        const auto surface = CFDictionaryCreate(nullptr, nullptr, nullptr, 0,
                                                &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        const void *keys[]{kCVPixelBufferIOSurfacePropertiesKey};
        const void *values[]{surface};
        const auto attrs = CFDictionaryCreate(nullptr, keys, values, 1,
                                              &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        CFRelease(surface);
        CVPixelBufferRef image = nullptr;
        const auto status = CVPixelBufferCreate(nullptr, size.width(), size.height(), pixel, attrs, &image);
        CFRelease(attrs);
        QCOMPARE(status, kCVReturnSuccess);
        auto release = qScopeGuard([&] { CVPixelBufferRelease(image); });
        QCOMPARE(CVPixelBufferLockBaseAddress(image, 0), kCVReturnSuccess);
        if (full)
            memset(CVPixelBufferGetBaseAddress(image), 0x88, CVPixelBufferGetBytesPerRow(image) * CVPixelBufferGetHeight(image));
        else
            for (size_t plane = 0; plane < 2; ++plane)
                memset(CVPixelBufferGetBaseAddressOfPlane(image, plane), plane ? 128 : 80,
                       CVPixelBufferGetBytesPerRowOfPlane(image, plane) * CVPixelBufferGetHeightOfPlane(image, plane));
        QCOMPARE(CVPixelBufferUnlockBaseAddress(image, 0), kCVReturnSuccess);
        QString error;
        QByteArray encoded;
        quint32 stamp = 0;
        bool idr = false;
        {
            MacVideoEncoder encoder([&](QByteArray data, quint32 time, bool key) {
                encoded = std::move(data);
                stamp = time;
                idr = key;
            }, [&](QString reason) { error = reason; }, hevc, chroma);
            QVERIFY2(encoder.open(size, 2000000, 30), qPrintable(error));
            QVERIFY2(encoder.encode(image, 1000000, true), qPrintable(error));
        }
        QVERIFY2(error.isEmpty() && idr, qPrintable(error));
        QVERIFY(validAccessUnit(encoded, idr, hevc, chroma) && idr);
        QCOMPARE(stamp, 90000u);
        QCOMPARE(videoPictureSize(encoded, hevc), size);
        quint16 sequence = 0;
        QList<QByteArray> parts;
        for (const auto &packet : packetizeVideo(encoded, true, sequence, stamp, 0, hevc))
            parts.append(packet.mid(20));
        const auto restored = assembleVideo(parts, hevc);
        QCOMPARE(nalUnits(restored), nalUnits(encoded));
        QSize presented;
        OSType output = 0;
        quint32 decodedStamp = 0;
        {
            MacVideoDecoder decoder([&](CVPixelBufferRef frame, quint32 time) {
                presented = {int(CVPixelBufferGetWidth(frame)), int(CVPixelBufferGetHeight(frame))};
                decodedStamp = time;
                output = CVPixelBufferGetPixelFormatType(frame);
            }, [&](QString reason) { error = reason; }, hevc, chroma);
            decoder.push(restored, stamp);
        }
        QVERIFY2(error.isEmpty(), qPrintable(error));
        QCOMPARE(presented, size);
        QCOMPARE(decodedStamp, stamp);
        QVERIFY(full ? output == kCVPixelFormatType_444YpCbCr8BiPlanarVideoRange || output == kCVPixelFormatType_32BGRA
                     : output == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange);
    }
#endif

    void frameRateNegotiationAndFallback_data()
    {
        QTest::addColumn<bool>("withInput");
        QTest::addColumn<bool>("supportsFps");
        QTest::newRow("v18-view") << false << true;
        QTest::newRow("v18-control") << true << true;
        QTest::newRow("v17-view") << false << false;
        QTest::newRow("v17-control") << true << false;
    }

    void frameRateNegotiationAndFallback()
    {
        QFETCH(bool, withInput);
        QFETCH(bool, supportsFps);
        Node viewer, host;
        QVERIFY(!viewer.probe.endpoints().isEmpty() && !host.probe.endpoints().isEmpty());
        viewer.trust(host);
        host.trust(viewer);
        auto peer = host.target();
        peer.extendedDesktop = peer.richMedia = peer.adaptiveVideo = peer.cursorVisibility = peer.rttProbe = true;
        peer.frameRateControl = supportsFps;
        auto &view = viewer.session;
        auto &share = host.session;
        view.setRemoteCursorVisible(false);
        view.view(peer, withInput);
        QTRY_COMPARE(share.state(), DesktopSession::Requested);
        auto *viewerChannel = view.findChild<TrustedChannel *>();
        auto *hostChannel = share.findChild<TrustedChannel *>();
        QVERIFY(viewerChannel && hostChannel);
        QSignalSpy replies(viewerChannel, &TrustedChannel::message);
        QSignalSpy requests(hostChannel, &TrustedChannel::message);
        share.accept();
        const QList<DesktopDisplay> screens{{1, "Main", {1920, 1080}, true, "screen-a"},
                                            {2, "Side", {2560, 1440}, false, "screen-b"}};
        share.updateHostDisplays(screens);
        QTRY_COMPARE(view.displayId(), 1u);
        QCOMPARE(view.state(), DesktopSession::Viewing);
        QCOMPARE(share.frameRateProtocol(), supportsFps);
        QCOMPARE(view.frameRateProtocol(), supportsFps);
        QVERIFY(view.supportsRttProbe() && share.supportsRttProbe());
        QVERIFY(view.canSetRemoteCursor() && !share.captureCursorVisible());
        QVERIFY(!replies.isEmpty());
        const auto reply = replies.first().first().toByteArray();
        QCOMPARE(reply.size(), withInput ? 6 : 5);
        QCOMPARE(reply.front(), withInput ? 'a' : 'y');
        QCOMPARE(reply[reply.size() - 2], char(supportsFps ? 18 : 17));
        QCOMPARE(reply.back(), char(0));
        QCOMPARE(view.frameRate(), videoFps);
        QCOMPARE(view.frameRateLimit(), videoFps);
        QVERIFY(!share.reduceFrameRate() && !view.reduceFrameRate());
        QSignalSpy frames(&view, &DesktopSession::frame);
        const auto idr = fixture();
        share.sendFrame(idr, rtpTime(videoClockUs()), true);
        QTRY_COMPARE(frames.size(), 1);
        view.picturePresented();

        if (supportsFps) {
            QSignalSpy restarts(&share, &DesktopSession::displaySwitched);
            QSignalSpy hostNotices(&share, &DesktopSession::notice);
            QSignalSpy viewerNotices(&view, &DesktopSession::notice);
            view.chooseFrameRate(90);
            view.chooseFrameRate(30);
            QTRY_COMPARE(view.frameRate(), 30);
            QCOMPARE(share.frameRateLimit(), 30);
            QCOMPARE(view.connectionStats().targetFrameRate, 30);
            QCOMPARE(restarts.size(), 1);
            QVERIFY(restarts.last().first().toBool());
            QCOMPARE(requests.count({QByteArray("G") + char(90)}), 0);
            QCOMPARE(requests.count({QByteArray("G") + char(30)}), 1);

            QSignalSpy bitrates(&share, &DesktopSession::bitrateChanged);
            view.chooseQuality(VideoQuality::QHD);
            QTRY_COMPARE(view.quality(), VideoQuality::QHD);
            QTRY_VERIFY(bitrates.contains({21000000}));
            view.chooseQuality(VideoQuality::FullHD);
            QTRY_COMPARE(view.quality(), VideoQuality::FullHD);
            QTRY_VERIFY(bitrates.contains({13000000}));
            view.chooseFrameRate(120);
            QTRY_COMPARE(view.frameRate(), 120);
            if (withInput) {
                share.sendFrame("invalid", rtpTime(videoClockUs()), true);
                QTRY_COMPARE(share.frameRate(), 60);
            } else
                QVERIFY(share.reduceFrameRate());
            QVERIFY(!share.reduceFrameRate());
            QTRY_COMPARE(view.frameRate(), 60);
            QCOMPARE(view.frameRateLimit(), 120);
            QCOMPARE(share.connectionStats().targetFrameRate, 60);
            QCOMPARE(view.connectionStats().frameRateLimit, 120);
            QCOMPARE(replies.count({QByteArray("g") + char(60) + char(120)}), 1);
            QCOMPARE(hostNotices.size(), 1);

            view.chooseFrameRate(120);
            QTRY_COMPARE(view.frameRate(), 120);
            viewerNotices.clear();
            QVERIFY(view.reduceFrameRate());
            QVERIFY(view.reduceFrameRate());
            QTRY_COMPARE(view.frameRate(), 60);
            QCOMPARE(requests.count({QByteArray("h") + char(120)}), 1);
            QCOMPARE(viewerNotices.size(), 1);
            QCOMPARE(share.frameRate(), 60);
            QCOMPARE(share.frameRateLimit(), 120);
            view.chooseFrameRate(60);
            QTRY_COMPARE(view.frameRateLimit(), 60);

            view.chooseFrameRate(120);
            QTRY_COMPARE(view.frameRate(), 120);
            const auto before = restarts.size();
            const auto reason = QStringLiteral("当前显示器刷新率为 75 Hz，已自动回退至 60 fps。");
            share.reportFrameRateFallback(60, reason);
            share.reportFrameRateFallback(60, reason);
            QTRY_COMPARE(view.frameRate(), 60);
            QCOMPARE(restarts.size(), before);
            QCOMPARE(share.frameRateLimit(), 120);
            QCOMPARE(hostNotices.count({reason}), 1);

            view.chooseDisplay(2);
            QTRY_COMPARE(view.displayId(), 2u);
            QTRY_COMPARE(view.frameRate(), 120);
            QCOMPARE(restarts.size(), before + 1);
            share.reportFrameRateFallback(60, reason);
            QTRY_COMPARE(view.frameRate(), 60);
            share.updateHostDisplays({screens.first()});
            QTRY_COMPARE(view.displayId(), 1u);
            QTRY_COMPARE(view.frameRate(), 120);
            if (!withInput) {
                QTRY_COMPARE_WITH_TIMEOUT(view.frameRate(), 60, 9500);
                QCOMPARE(view.frameRateLimit(), 120);
                QCOMPARE(view.quality(), VideoQuality::FullHD);
            }
            share.sendFrame(idr, rtpTime(videoClockUs()), true);
            QTRY_COMPARE(frames.size(), 2);
        } else {
            view.chooseFrameRate(120);
            share.reportFrameRateFallback(30);
            view.chooseQuality(VideoQuality::QHD);
            QTRY_COMPARE(view.quality(), VideoQuality::QHD);
            QCOMPARE(requests.count({QByteArray("G") + char(120)}), 0);
            QCOMPARE(view.frameRate(), videoFps);
            QCOMPARE(share.frameRate(), videoFps);
        }
        QCOMPARE(share.state(), DesktopSession::Sharing);
        QCOMPARE(view.state(), DesktopSession::Viewing);
        QSignalSpy reset(&view, &DesktopSession::frameRateChanged);
        view.stop();
        QTRY_COMPARE(share.state(), DesktopSession::Idle);
        QCOMPARE(reset.size(), supportsFps ? 1 : 0);
        QVERIFY(!view.frameRateProtocol() && !share.frameRateProtocol());
        QCOMPARE(view.frameRateLimit(), videoFps);
        QCOMPARE(share.frameRate(), videoFps);
    }

    void desktopRttUpdates_data()
    {
        QTest::addColumn<bool>("rttProbe");
        QTest::newRow("v17-live-rtt") << true;
        QTest::newRow("v16-no-rtt") << false;
    }

    void desktopRttUpdates()
    {
        QFETCH(bool, rttProbe);
        Node viewer, host;
        QVERIFY(!viewer.probe.endpoints().isEmpty() && !host.probe.endpoints().isEmpty());
        viewer.trust(host);
        host.trust(viewer);
        auto peer = host.target();
        peer.extendedDesktop = peer.richMedia = peer.adaptiveVideo = peer.cursorVisibility = true;
        peer.rttProbe = rttProbe;
        viewer.session.setRemoteCursorVisible(false);
        viewer.session.view(peer);
        QTRY_COMPARE(host.session.state(), DesktopSession::Requested);
        host.session.accept();
        host.session.updateHostDisplays({{1, "Main", {1920, 1080}, true, "primary"}});
        QTRY_COMPARE(viewer.session.displayId(), 1u);
        QCOMPARE(viewer.session.state(), DesktopSession::Viewing);
        QVERIFY(viewer.session.canSetRemoteCursor());
        QVERIFY(!host.session.captureCursorVisible());
        QCOMPARE(viewer.session.supportsRttProbe(), rttProbe);
        QCOMPARE(host.session.supportsRttProbe(), rttProbe);
        QVERIFY(viewer.session.connectionStats().tcpConnectMs);
        QVERIFY(!viewer.session.connectionStats().adaptiveReduced);
        QSignalSpy samples(&viewer.session, &DesktopSession::connectionStatsChanged);
        QVERIFY(host.session.reduceQuality());
        QTRY_COMPARE(viewer.session.quality(), VideoQuality::HD);
        QVERIFY(host.session.connectionStats().adaptiveReduced);
        QVERIFY(viewer.session.connectionStats().adaptiveReduced);
        QVERIFY(!samples.isEmpty());
        host.session.sendFrame(fixture(), rtpTime(videoClockUs()), true);
        QTRY_VERIFY(viewer.session.connectionStats().videoBitsPerSecond > 0);
        QVERIFY(viewer.session.connectionStats().adaptiveReduced);
        viewer.session.chooseQuality(VideoQuality::QHD);
        QTRY_COMPARE(viewer.session.qualityLimit(), VideoQuality::QHD);
        QVERIFY(!viewer.session.connectionStats().adaptiveReduced);

        if (rttProbe) {
            QTRY_VERIFY_WITH_TIMEOUT(viewer.session.connectionStats().rttMs, 1500);
            const auto first = *viewer.session.connectionStats().rttMs;
            QVERIFY(first >= 0.0);
            QTRY_VERIFY_WITH_TIMEOUT(viewer.session.connectionStats().rttMs != first, 3500);
        } else {
            QTest::qWait(2200);
            QVERIFY(!viewer.session.connectionStats().rttMs);
        }
        QCOMPARE(viewer.session.state(), DesktopSession::Viewing);
        viewer.session.stop();
        QTRY_COMPARE(host.session.state(), DesktopSession::Idle);
        QVERIFY(!viewer.session.supportsRttProbe() && !host.session.supportsRttProbe());
        const auto reset = viewer.session.connectionStats();
        QVERIFY(!reset.rttMs && !reset.tcpConnectMs && !reset.adaptiveReduced);
    }

    void transferPathSanitization()
    {
        const QStringList invalid{
            "", "../x", "a/../../b", "/etc/passwd", "\\windows\\system32", "C:\\a", "a//b", "a/./b",
            "dir/", "a/b ", "a/b.", "a./x", "a /x", "CON", "con", "con.a.b", "dir/NUL.txt", "COM1",
            "LPT9.log", "aux", "prn.bin", "a<b>c", "a|b", "a?b", "a*b", "a\"b", "a:b",
            QStringLiteral("a\0b"), QStringLiteral("a\u001fb"), QStringLiteral("a\u007fb"),
            QStringLiteral("a\u0085b"), QStringLiteral("a\u202eb"), QStringLiteral("a\U000e0001b"),
            QStringList(33, QStringLiteral("x")).join(u'/'), QString(171, u'中')};
        for (const auto &path : invalid)
            QVERIFY2(!sanitizeRelativeTransferPath(path), qPrintable(path.toUtf8().toHex()));
        const QStringList valid{"x", ".hidden", "COM10.txt", "a/b/c", QStringLiteral("项目/会议 记录.txt"),
                                QStringList(32, QStringLiteral("x")).join(u'/'), QString(512, u'x')};
        for (const auto &path : valid) {
            const auto clean = sanitizeRelativeTransferPath(path);
            QVERIFY(clean);
            QCOMPARE(*clean, path);
        }
        const auto normalized = sanitizeRelativeTransferPath(QStringLiteral("子目录\\测试 文件.txt"));
        QVERIFY(normalized);
        QCOMPARE(*normalized, QStringLiteral("子目录/测试 文件.txt"));
    }

    void fileTransferResumeAndMismatch()
    {
        const auto noMedia = [] { return VideoCodecCapabilities{}; };
        Node a({}, noMedia), b({}, noMedia);
        a.trust(b);
        b.trust(a);
        const auto source = a.dir.filePath("source.bin");
        const auto target = QDir(QDir(b.dir.path()).canonicalPath()).filePath("saved.bin");
        const auto part = target + ".wwmm-part";
        const auto bytes = transferBytes();
        QVERIFY(writeFile(source, bytes));
        qint64 interrupted = 0;
        {
            SessionDataTestLink link(a, b);
            QVERIFY(link.open());
            QVERIFY(link.sender.supportsEnhancedTransfer() && link.receiver.supportsEnhancedTransfer());
            qsizetype firstChunk = 0;
            auto *channel = link.receiver.findChild<TrustedChannel *>();
            QVERIFY(channel);
            connect(channel, &TrustedChannel::message, &link.receiver, [&](const QByteArray &f) {
                if (!firstChunk && f.startsWith('D'))
                    firstChunk = f.size() - 17;
            });
            connect(&link.receiver, &SessionData::progressChanged, &link.sender, [&] {
                if (!interrupted && link.receiver.progress() >= 48 * 1024) {
                    interrupted = link.receiver.progress();
                    link.sender.reset();
                }
            });
            link.sender.offerFile(source);
            QTRY_COMPARE(link.receiver.fileState(), SessionData::Offered);
            link.sender.noteActivity();
            link.receiver.acceptFile(target);
            QTRY_VERIFY(interrupted > 0 && !link.receiver.ready());
            QCOMPARE(firstChunk, 4 * 1024);
        }
        QCOMPARE(QFileInfo(part).size(), interrupted);
        QVERIFY(interrupted < bytes.size());
        QCOMPARE(readFile(part), bytes.left(interrupted));
        QVERIFY(!QFileInfo::exists(target));

        SessionDataTestLink resumed(a, b);
        QVERIFY(resumed.open());
        qint64 transmitted = 0;
        auto *channel = resumed.receiver.findChild<TrustedChannel *>();
        QVERIFY(channel);
        connect(channel, &TrustedChannel::message, &resumed.receiver, [&](const QByteArray &f) {
            if (f.startsWith('D'))
                transmitted += f.size() - 17;
        });
        for (const bool mismatch : {false, true}) {
            if (mismatch) {
                auto damaged = bytes.left(interrupted);
                damaged[1] ^= 7;
                damaged[damaged.size() / 2] ^= 3;
                QVERIFY(writeFile(part, damaged));
                QVERIFY(writeFile(target, "existing destination"));
            }
            transmitted = 0;
            resumed.sender.offerFile(source);
            QTRY_COMPARE(resumed.receiver.fileState(), SessionData::Offered);
            QVERIFY(!resumed.receiver.isDirectoryTransfer());
            QCOMPARE(resumed.receiver.fileSize(), bytes.size());
            QCOMPARE(resumed.sender.resumedBytes(), 0);
            QCOMPARE(resumed.receiver.resumedBytes(), 0);
            resumed.receiver.acceptFile(target);
            QTRY_COMPARE(resumed.sender.fileState(), SessionData::NoFile);
            QCOMPARE(resumed.receiver.fileState(), SessionData::NoFile);
            const qint64 skipped = mismatch ? 0 : interrupted;
            QCOMPARE(resumed.sender.resumedBytes(), skipped);
            QCOMPARE(resumed.receiver.resumedBytes(), skipped);
            QCOMPARE(transmitted, bytes.size() - skipped);
            const auto saved = readFile(target);
            QCOMPARE(saved, bytes);
            QCOMPARE(QCryptographicHash::hash(saved, QCryptographicHash::Sha256),
                     QCryptographicHash::hash(bytes, QCryptographicHash::Sha256));
            QVERIFY(!QFileInfo::exists(part));
        }

        const QByteArray original("keep the previous file");
        QVERIFY(writeFile(target, original));
        for (const bool cancelAtSender : {false, true}) {
            SessionDataTestLink link(a, b);
            QVERIFY(link.open());
            bool cancelled = false;
            connect(&link.receiver, &SessionData::progressChanged, &link.receiver, [&] {
                if (!cancelled && link.receiver.progress() > 0) {
                    cancelled = true;
                    (cancelAtSender ? link.sender : link.receiver).cancelFile();
                }
            });
            link.sender.offerFile(source);
            QTRY_COMPARE(link.receiver.fileState(), SessionData::Offered);
            link.receiver.acceptFile(target);
            QTRY_VERIFY(cancelled && link.sender.fileState() == SessionData::NoFile &&
                        link.receiver.fileState() == SessionData::NoFile);
            QTRY_VERIFY(!QFileInfo::exists(part));
            QCOMPARE(readFile(target), original);
        }

        auto *peer = resumed.sender.findChild<TrustedChannel *>();
        QVERIFY(peer);
        QSignalSpy replies(peer, &TrustedChannel::message);
        for (const bool invalidOffset : {true, false}) {
            replies.clear();
            const auto id = QUuid::createUuid().toRfc4122();
            const auto prefix = QByteArray("x");
            QVERIFY(writeFile(part, prefix));
            QVERIFY(peer->send("O" + id + transferNumber(quint64(3)) + "test.bin"));
            QTRY_COMPARE(resumed.receiver.fileState(), SessionData::Offered);
            resumed.receiver.acceptFile(target);
            const auto request = "R" + id + transferNumber(quint64(1)) +
                                 QCryptographicHash::hash(prefix, QCryptographicHash::Sha256);
            QTRY_VERIFY(replies.contains({request}));
            QVERIFY(peer->send("r" + id + transferNumber(quint64(invalidOffset ? 2 : 0))));
            if (!invalidOffset) {
                // 回退确认和首块连续发送，再用错误的整文件摘要检验清理与原目标保护。
                QVERIFY(peer->send("D" + id + "abc"));
                QTRY_VERIFY(replies.contains({"P" + id + transferNumber(quint64(3))}));
                QVERIFY(peer->send("Z" + id + QByteArray(32, '\0')));
            }
            QTRY_VERIFY(replies.contains({QByteArray("X") + id}));
            QCOMPARE(resumed.receiver.fileState(), SessionData::NoFile);
            QTRY_VERIFY(!QFileInfo::exists(part));
            QCOMPARE(readFile(target), original);
        }

        SessionDataTestLink legacy(a, b);
        QVERIFY(legacy.open(false));
        QVERIFY(!legacy.sender.supportsEnhancedTransfer() && !legacy.receiver.supportsEnhancedTransfer());
        QSignalSpy unsupported(&legacy.sender, &SessionData::notice);
        legacy.sender.offerDirectory(a.dir.path());
        QVERIFY(!unsupported.isEmpty());
        QCOMPARE(legacy.sender.fileState(), SessionData::NoFile);
        QVERIFY(writeFile(part, original));
        legacy.sender.offerFile(source);
        QTRY_COMPARE(legacy.receiver.fileState(), SessionData::Offered);
        legacy.receiver.acceptFile(target);
        QTRY_COMPARE(legacy.sender.fileState(), SessionData::NoFile);
        QCOMPARE(readFile(target), bytes);
        QCOMPARE(readFile(part), original);
        QSignalSpy copies(&legacy.receiver, &SessionData::clipboardText);
        legacy.receiver.enableClipboard(true);
        legacy.sender.enableClipboard(true);
        QTRY_VERIFY(legacy.sender.clipboardEnabled() && legacy.receiver.clipboardEnabled());
        const auto text = QStringLiteral("旧协议剪贴板");
        legacy.sender.copyText(text);
        QTRY_COMPARE(copies.size(), 1);
        QCOMPARE(copies.first().first().toString(), text);
        QTRY_VERIFY(!legacy.sender.clipboardPending());
    }

    void directoryRecursiveTransfer()
    {
        const auto noMedia = [] { return VideoCodecCapabilities{}; };
        Node a({}, noMedia), b({}, noMedia);
        a.trust(b);
        b.trust(a);
        const QDir src(QDir(a.dir.path()).canonicalPath() + QStringLiteral("/资料"));
        const QDir local(QDir(b.dir.path()).canonicalPath());
        const QDir dst(local.filePath("received"));
        const QString textName = QStringLiteral("a/层/说明.txt"), zeroName = QStringLiteral("a/零.txt");
        const QString largeName = QStringLiteral("z-large.bin");
        const auto large = transferBytes();
        const auto text = QStringLiteral("项目资料\n").toUtf8();
        const QByteArray splitName("two segments");
        const auto precedingBytes = text.size() + splitName.size();
        QVERIFY(src.mkpath(QStringLiteral("a/层")) && src.mkpath("empty"));
        QVERIFY(writeFile(src.filePath(textName), text));
        QVERIFY(writeFile(src.filePath(zeroName), {}));
        QVERIFY(writeFile(src.filePath(largeName), large));
        QVERIFY(writeFile(src.filePath("a\\wire.txt"), splitName));
        const QDir outside(local.filePath("outside"));
        QVERIFY(outside.mkpath("."));
        const auto secret = outside.filePath("private.txt");
        QVERIFY(writeFile(secret, "private"));
        const bool fileLink = makeTestLink(secret, src.filePath("file-link"), false);
        const bool dirLink = makeTestLink(outside.path(), src.filePath("dir-link"), true);
#ifndef Q_OS_WIN
        QVERIFY(fileLink && dirLink);
#else
        // 无创建符号链接权限的 Windows 仍覆盖 Qt 所识别的文件和目录快捷方式。
        QVERIFY(fileLink || QFile::link(secret, src.filePath("file-link.lnk")));
        QVERIFY(dirLink || QFile::link(outside.path(), src.filePath("dir-link.lnk")));
#endif
        const auto finalLarge = dst.filePath(largeName), part = finalLarge + ".wwmm-part";
        qint64 interrupted = 0;
        constexpr int items = 7;
        // 先完整复制，再在覆盖既有目标时断链，最后从同一个子文件的前缀恢复。
        for (int pass = 0; pass < 3; ++pass) {
            SessionDataTestLink link(a, b);
            QVERIFY(link.open());
            if (pass == 1) {
                QVERIFY(writeFile(finalLarge, "previous version"));
                connect(&link.receiver, &SessionData::progressChanged, &link.receiver, [&] {
                    if (!interrupted && link.receiver.currentEntryPath() == largeName &&
                        link.receiver.progress() >= precedingBytes + 48 * 1024) {
                        interrupted = link.receiver.progress() - precedingBytes;
                        link.sender.reset();
                    }
                });
            }
            link.sender.offerDirectory(src.path());
            QTRY_COMPARE(link.receiver.fileState(), SessionData::Offered);
            QVERIFY(link.sender.isDirectoryTransfer() && link.receiver.isDirectoryTransfer());
            QCOMPARE(link.receiver.fileName(), QStringLiteral("资料"));
            QCOMPARE(link.receiver.fileSize(), large.size() + precedingBytes);
            QCOMPARE(link.receiver.directoryItemCount(), items);
            QCOMPARE(link.receiver.completedItemCount(), 0);
            link.receiver.acceptDirectory(dst.path());
            if (pass == 1) {
                QTRY_VERIFY(interrupted > 0 && !link.receiver.ready());
                QCOMPARE(QFileInfo(part).size(), interrupted);
                QVERIFY(interrupted < large.size());
                QCOMPARE(readFile(finalLarge), QByteArray("previous version"));
                continue;
            }
            QTRY_COMPARE(link.sender.fileState(), SessionData::NoFile);
            for (auto *side : {&link.receiver, &link.sender}) {
                QCOMPARE(side->fileState(), SessionData::NoFile);
                QCOMPARE(side->directoryItemCount(), items);
                QCOMPARE(side->completedItemCount(), side->directoryItemCount());
                QCOMPARE(side->resumedBytes(), pass == 2 ? interrupted : 0);
            }
            QCOMPARE(readFile(finalLarge), large);
            QCOMPARE(readFile(dst.filePath(textName)), text);
            QCOMPARE(readFile(dst.filePath("a/wire.txt")), splitName);
            QVERIFY(QFileInfo(dst.filePath(zeroName)).isFile());
            QCOMPARE(QFileInfo(dst.filePath(zeroName)).size(), 0);
            QVERIFY(QFileInfo(dst.filePath("empty")).isDir() && QDir(dst.filePath("empty")).isEmpty());
            QVERIFY(!QFileInfo::exists(part));
            for (auto name : {"dir-link", "file-link", "dir-link.lnk", "file-link.lnk", "private.txt"})
                QVERIFY(!QFileInfo::exists(dst.filePath(name)) && !QFileInfo(dst.filePath(name)).isSymLink());
        }

        SessionDataTestLink link(a, b);
        QVERIFY(link.open());
        const auto emptyRoot = local.filePath("empty-root");
        link.sender.offerDirectory(src.filePath("empty"));
        QTRY_COMPARE(link.receiver.fileState(), SessionData::Offered);
        QCOMPARE(link.receiver.directoryItemCount(), 0);
        link.receiver.acceptDirectory(emptyRoot);
        QTRY_COMPARE(link.sender.fileState(), SessionData::NoFile);
        QVERIFY(QFileInfo(emptyRoot).isDir() && QDir(emptyRoot).isEmpty());

        auto *peer = link.sender.findChild<TrustedChannel *>();
        QVERIFY(peer);
        QSignalSpy notices(&link.receiver, &SessionData::notice);
        QSignalSpy replies(peer, &TrustedChannel::message);
        const auto id = QUuid::createUuid().toRfc4122();
        const auto offer = "F" + id + transferNumber(quint64(0)) + transferNumber(quint32(1));
        QVERIFY(peer->send(offer + "../bad-root"));
        QTRY_VERIFY(replies.contains({QByteArray("X") + id}));
        QCOMPARE(link.receiver.fileState(), SessionData::NoFile);
        QVERIFY(!notices.isEmpty());

        const auto escaped = local.filePath("escape.txt");
        const auto absolute = outside.filePath("absolute");
        const auto zero = transferNumber(quint64(0));
        QList<QByteArray> entries{"N" + id + zero + "../escape.txt", "M" + id + absolute.toUtf8()};
        if (dirLink) {
            QVERIFY(makeTestLink(outside.path(), dst.filePath("redirect"), true));
            entries << "M" + id + "redirect/new-dir" << "N" + id + zero + "redirect/file";
        }
        if (fileLink) {
            QVERIFY(makeTestLink(secret, dst.filePath("existing"), false));
            QVERIFY(makeTestLink(secret, dst.filePath("partial.wwmm-part"), false));
            entries << "N" + id + zero + "existing" << "N" + id + zero + "partial";
        }
        for (const auto &frame : entries) {
            notices.clear();
            replies.clear();
            QVERIFY(peer->send(offer + "root"));
            QTRY_COMPARE(link.receiver.fileState(), SessionData::Offered);
            link.receiver.acceptDirectory(dst.path());
            QTRY_VERIFY(replies.contains({QByteArray("A") + id}));
            QVERIFY(peer->send(frame));
            QTRY_VERIFY(replies.contains({QByteArray("X") + id}));
            QCOMPARE(link.receiver.fileState(), SessionData::NoFile);
            QVERIFY(!notices.isEmpty());
            QVERIFY(!QFileInfo::exists(escaped) && !QFileInfo::exists(escaped + ".wwmm-part"));
            QCOMPARE(outside.entryList(QDir::AllEntries | QDir::NoDotAndDotDot), QStringList{"private.txt"});
            QCOMPARE(readFile(secret), QByteArray("private"));
        }
        if (dirLink) {
            replies.clear();
            QVERIFY(peer->send(offer + "root"));
            QTRY_COMPARE(link.receiver.fileState(), SessionData::Offered);
            link.receiver.acceptDirectory(dst.filePath("redirect/nested"));
            QTRY_VERIFY(replies.contains({QByteArray("X") + id}));
            QCOMPARE(link.receiver.fileState(), SessionData::NoFile);
            QVERIFY(!QFileInfo::exists(outside.filePath("nested")));
        }
    }

    void officeSession()
    {
        Node viewer, host;
        host.trust(viewer);
        viewer.trust(host);
        auto peer = host.target();
        peer.desktop = DesktopAccess::Control;
        peer.extendedDesktop = peer.richMedia = peer.adaptiveVideo = true;
        viewer.session.view(peer, true);
        QTRY_COMPARE(host.session.state(), DesktopSession::Requested);
        auto &sender = viewer.session.dataLink();
        auto &receiver = host.session.dataLink();
        QVERIFY(!receiver.ready());
        host.session.accept();
        host.session.updateHostDisplays({{1, "Main", {1920, 1080}, true, "panel-a"},
                                         {2, "Side", {1080, 1920}, false, "panel-b"}});
        QTRY_VERIFY(sender.ready() && receiver.ready());
        QTRY_COMPARE(viewer.session.displayId(), 1u);
        QSignalSpy frames(&viewer.session, &DesktopSession::frame);
        host.session.sendFrame(fixture(), rtpTime(videoClockUs()), true);
        QTRY_COMPARE(frames.size(), 1);
        viewer.session.picturePresented();
        viewer.session.chooseDisplay(2);
        QTRY_COMPARE(viewer.session.displayId(), 2u);
        host.session.sendFrame(fixture(), rtpTime(videoClockUs()), true);
        QTRY_COMPARE(frames.size(), 2);
        viewer.session.picturePresented();
        QSignalSpy keys(&host.session, &DesktopSession::inputReceived);
        viewer.session.chooseQuality(VideoQuality::QHD);
        QTRY_COMPARE(viewer.session.quality(), VideoQuality::QHD);
        viewer.session.sendInput(keyEvent(InputKind::KeyDown, 4, 0, 'A'));
        QTRY_COMPARE(keys.size(), 1);
        QCOMPARE(desktopSize({3840, 2160}, viewer.session.quality()), QSize(2560, 1440));
        viewer.session.chooseQuality(VideoQuality::UHD);
        QTRY_COMPARE(viewer.session.quality(), VideoQuality::UHD);
        QCOMPARE(desktopSize({3840, 2160}, host.session.quality()), QSize(3840, 2160));

        viewer.session.enableSound(true);
        QVERIFY(!viewer.session.sound());
        host.session.enableSound(true);
        QTRY_VERIFY(host.session.sound() && viewer.session.sound());
        std::array<float, 3 * AudioStream::frames> tone{};
        for (size_t i = 0; i < tone.size(); ++i)
            tone[i] = float(std::sin(i * 0.1) * 0.5);
        host.session.sound()->capture(tone.data(), tone.data(), 1, int(tone.size()));
        bool heard = false;
        auto audible = [&] {
            if (heard)
                return true;
            std::array<float, 2 * AudioStream::frames> output{};
            viewer.session.sound()->render(output.data(), AudioStream::frames);
            heard = std::any_of(output.cbegin(), output.cend(), [](float v) { return std::abs(v) > 0.01f; });
            return heard;
        };
        QTRY_VERIFY(audible());
        host.session.enableSound(false);
        QTRY_VERIFY(!viewer.session.sound());

        QSignalSpy copies(&host.session.dataLink(), &SessionData::clipboardText);
        sender.enableClipboard(true);
        QVERIFY(!sender.clipboardEnabled());
        receiver.enableClipboard(true);
        QTRY_VERIFY(sender.clipboardEnabled() && receiver.clipboardEnabled());
        const auto cells = QStringLiteral("项目\t负责人\n入账\t陈").repeated(1800);
        sender.copyText(cells);
        QTRY_COMPARE(copies.size(), 1);
        QCOMPARE(copies.first().first().toString(), cells);
        QTRY_VERIFY(!sender.clipboardPending());

        QImage copied(8, 8, QImage::Format_ARGB32), received;
        copied.fill(QColor(40, 90, 160, 180));
        ClipboardImages sending(sender, {}, this);
        ClipboardImages receiving(
            receiver,
            [&](quint64, const QImage &image) {
                received = image;
                return true;
            },
            this);
        QMimeData mime;
        mime.setImageData(copied);
        sending.copy(mime);
        QTRY_VERIFY(!sender.clipboardPending());
        QCOMPARE(received.pixelColor(0, 0), copied.pixelColor(0, 0));

        const auto path = viewer.dir.filePath("meeting.txt");
        QFile source(path);
        const auto bytes = cells.toUtf8();
        QVERIFY(source.open(QIODevice::WriteOnly));
        QCOMPARE(source.write(bytes), bytes.size());
        source.close();
        sender.offerFile(path);
        QTRY_COMPARE(receiver.fileState(), SessionData::Offered);
        const auto saved = host.dir.filePath("received.txt");
        receiver.acceptFile(saved);
        QTRY_COMPARE(sender.fileState(), SessionData::NoFile);
        QFile result(saved);
        QVERIFY(result.open(QIODevice::ReadOnly));
        QCOMPARE(result.readAll(), bytes);
        host.session.interrupt(QStringLiteral("network changed"));
        QTRY_COMPARE(viewer.session.state(), DesktopSession::Interrupted);
        QVERIFY(!sender.ready() && !viewer.session.localSound() && !sender.clipboardEnabled());
        viewer.session.view(peer, false);
        QCOMPARE(viewer.session.state(), DesktopSession::Interrupted);
        viewer.session.view(peer, true);
        QTRY_COMPARE(host.session.state(), DesktopSession::Requested);
        QVERIFY(!receiver.ready());
        host.session.accept();
        // The OS assigned new handles to the same two monitors between connections.
        host.session.updateHostDisplays({{8, "Main", {1920, 1080}, true, "panel-a"},
                                         {9, "Side", {1080, 1920}, false, "panel-b"}});
        QTRY_COMPARE(viewer.session.displayId(), 9u);
        host.session.updateHostDisplays({{8, "Main", {1920, 1080}, true, "panel-a"}});
        QTRY_COMPARE(viewer.session.displayId(), 8u);
        QCOMPARE(host.store.preferredDisplay(viewer.store.publicKey()), QStringLiteral("panel-b"));
        host.session.stop();
        QTRY_COMPARE(viewer.session.state(), DesktopSession::Idle);
    }

    void directEndpointSessionAndPrivateScope()
    {
        const auto capabilities = [] { return VideoCodecCapabilities{true, true, true, true}; };
        Node viewer(loop(), capabilities), host(loop(), capabilities);
        viewer.probe.setReceiving(false);
        viewer.probe.setScope(NetworkScope::PrivateRouted);
        host.probe.setScope(NetworkScope::PrivateRouted);
        QVERIFY(!host.probe.endpoints().isEmpty());
        const auto listener = host.probe.endpoints().first();
        const Endpoint endpoint{listener.link.address, listener.port};
        const auto hostKey = host.store.publicKey();
        auto &view = viewer.session, &share = host.session;
        view.viewEndpoint(hostKey, endpoint, true);
        QCOMPARE(view.state(), DesktopSession::Idle);
        viewer.trust(host);
        host.trust(viewer);
        for (auto scope : {NetworkScope::DirectLinkOnly, NetworkScope::PrivateRouted}) {
            viewer.probe.setScope(scope);
            view.viewEndpoint(hostKey, {QHostAddress("8.8.8.8"), endpoint.port}, true);
            view.viewEndpoint(hostKey, {QHostAddress("::ffff:127.0.0.1"), endpoint.port}, true);
            QCOMPARE(view.state(), DesktopSession::Idle);
        }
        view.setRemoteCursorVisible(false);
        std::optional<EndpointQueryResult> queryResult;
        viewer.probe.queryEndpoint(new QTcpSocket(&viewer.probe), endpoint, listener.link,
                                   [&](EndpointQueryResult result) { queryResult = std::move(result); });
        QTRY_VERIFY(queryResult.has_value());
        QVERIFY(std::holds_alternative<EndpointInfo>(*queryResult));
        QCOMPARE(std::get<EndpointInfo>(*queryResult).desktopVersion, 23u);
        view.viewEndpoint(hostKey, endpoint, true);
        QTRY_COMPARE(share.state(), DesktopSession::Requested);
        QVERIFY(share.interactive() && !share.dataLink().ready());
        share.accept();
        share.updateHostDisplays({{1, "主屏", {1920, 1080}, true, "main"}, {2, "副屏", {1080, 1920}, false, "side"}});
        QTRY_COMPARE(view.displayId(), 1u);
        QCOMPARE(view.state(), DesktopSession::Viewing);
        QCOMPARE(view.peerKey(), hostKey);
        QCOMPARE(view.connectionStats().tlsVersion, QStringLiteral("TLS 1.3"));
        QCOMPARE(view.connectionStats().peer, endpoint);
        QCOMPARE(view.displays().size(), 2);
        for (auto *session : {&view, &share}) {
            QVERIFY(session->extended() && session->richMedia() && session->canSetRemoteCursor());
            QVERIFY(session->supportsRttProbe() && session->frameRateProtocol() && session->codecProtocol());
            QVERIFY(session->supportsCursorShape() && session->canSyncCursorShape());
            QVERIFY(session->supportsCapsLockState());
            QVERIFY(session->supportsInitialMediaPrefs());
            QVERIFY(session->supportsHevc() && session->supportsChroma444());
            QCOMPARE(session->codec(), VideoCodec::HEVC);
        }
        QVERIFY(!share.captureCursorVisible());
        QSignalSpy frames(&view, &DesktopSession::frame);
        const auto picture = hevcKeyframe();
        const auto stamp = rtpTime(videoClockUs());
        share.sendFrame(picture, stamp, true);
        QTRY_COMPARE(frames.size(), 1);
        QCOMPARE(frames.first()[1].toUInt(), stamp);
        const auto received = frames.first()[0].toByteArray();
        QCOMPARE(nalUnits(received), nalUnits(picture));
        view.picturePresented();
        QSignalSpy keys(&share, &DesktopSession::inputReceived);
        const auto key = keyEvent(InputKind::KeyDown, 4, 0, 'A');
        view.sendInput(key);
        QTRY_VERIFY(!keys.isEmpty() && keys.last()[0].value<InputEvent>().kind == InputKind::KeyDown);
        QCOMPARE(keys.last()[0].value<InputEvent>().key, key.key);

        auto &sender = view.dataLink(), &receiver = share.dataLink();
        QTRY_VERIFY(sender.ready() && receiver.ready());
        QVERIFY(sender.supportsImages());
        sender.enableClipboard(true);
        receiver.enableClipboard(true);
        QTRY_VERIFY(sender.clipboardEnabled() && receiver.clipboardEnabled());
        QSignalSpy copies(&receiver, &SessionData::clipboardText);
        const auto text = QStringLiteral("手动地址直连");
        sender.copyText(text);
        QTRY_COMPARE(copies.size(), 1);
        QCOMPARE(copies.first()[0].toString(), text);
        view.enableSound(true);
        share.enableSound(true);
        QTRY_VERIFY(view.sound() && share.sound());
        QTRY_VERIFY(view.connectionStats().rttMs);
        view.chooseFrameRate(120);
        QTRY_COMPARE(view.frameRate(), 120);
        QVERIFY(share.reduceQuality());
        QTRY_VERIFY(view.connectionStats().adaptiveReduced);
        viewer.probe.setScope(NetworkScope::DirectLinkOnly);
        QCOMPARE(view.state(), DesktopSession::Idle);
        QTRY_COMPARE(share.state(), DesktopSession::Idle);
        QVERIFY(!sender.ready() && !receiver.ready());
    }

    void routedTransportBoundaries()
    {
        auto links = systemLanAddresses();
        links.removeIf([](const LanAddress &link) { return !isPrivateAddress(link.address) || link.address.isLinkLocal(); });
        if (links.isEmpty())
            QSKIP("没有可绑定的私网单播接口");
        auto link = links.first();
        const bool v4 = link.address.protocol() == QAbstractSocket::IPv4Protocol;
        link.prefixLength = v4 ? 32 : 128;
        Endpoint remote{QHostAddress(v4 ? "100.64.13.7" : "fd21:ab::7"), 52183};
        if (remote.address == link.address)
            remote.address = QHostAddress(v4 ? "10.20.3.7" : "fd21:af::7");
        const Endpoint publicPeer{QHostAddress(v4 ? "203.0.113.9" : "2001:db8::9"), remote.port};
        Node viewer({link}), host;
        viewer.trust(host);
        int connections = 0;
        connect(&viewer.session, &DesktopSession::changed, this, [&] {
            // 路由通过后立即取消，测试不向真实网络中的目标发送请求。
            if (viewer.session.state() == DesktopSession::Connecting) {
                ++connections;
                viewer.session.stop();
            }
        });
        for (auto scope : {NetworkScope::DirectLinkOnly, NetworkScope::PrivateRouted}) {
            const bool routed = scope == NetworkScope::PrivateRouted;
            viewer.probe.setScope(scope);
            VideoLink video(true);
            QVERIFY(video.bind(link, scope));
            const QByteArray keys(60, 'k');
            QVERIFY(!video.connectPeer(publicPeer, keys));
            QCOMPARE(video.connectPeer(remote, keys), routed);
            SessionData data(viewer.store, nullptr);
            QVERIFY(data.listen(link, publicPeer.address, host.store.publicKey(), true, scope).isEmpty());
            QCOMPARE(!data.listen(link, remote.address, host.store.publicKey(), true, scope).isEmpty(), routed);
            viewer.session.viewEndpoint(host.store.publicKey(), publicPeer, true);
            QCOMPARE(connections, 0);
            viewer.session.viewEndpoint(host.store.publicKey(), remote, true);
            QCOMPARE(connections, routed ? 1 : 0);
            QCOMPARE(viewer.session.state(), DesktopSession::Idle);
        }
    }

    void legacyEndpointSession()
    {
        Node viewer, host;
        viewer.trust(host);
        host.trust(viewer);
        const auto link = loop().first();
        QTcpServer legacy;
        QVERIFY(legacy.listen(link.address, 0));
        connect(&legacy, &QTcpServer::newConnection, this, [&] {
            auto *socket = legacy.nextPendingConnection();
            auto read = [&, socket] {
                if (socket->peek(4) == "WMV3") {
                    socket->read(4);
                    socket->disconnect(&legacy);
                    emit host.probe.desktopRequested(socket, link);
                } else if (socket->bytesAvailable() >= probeMessageSize) {
                    socket->write(probeReply(socket->readAll(), localOS()));
                    socket->disconnectFromHost();
                }
            };
            connect(socket, &QTcpSocket::readyRead, &legacy, read);
            read();
        });
        viewer.session.viewEndpoint(host.store.publicKey(), {link.address, legacy.serverPort()}, true);
        QTRY_COMPARE(host.session.state(), DesktopSession::Requested);
        QVERIFY(!host.session.extended());
        host.session.accept();
        QTRY_COMPARE(viewer.session.state(), DesktopSession::Viewing);
        QVERIFY(viewer.session.interactive() && !viewer.session.extended());
        QSignalSpy frames(&viewer.session, &DesktopSession::frame);
        host.session.sendFrame(fixture(), 90000, true);
        QTRY_COMPARE(frames.size(), 1);
        viewer.session.stop();
        QTRY_COMPARE(host.session.state(), DesktopSession::Idle);
    }

    void noTrustNoScreen()
    {
        Node a, b, c;
        a.trust(b);
        b.trust(c);
        QSignalSpy closed(&a.session, &DesktopSession::notice);
        const auto peerB = b.target(true);
        QVERIFY(DesktopTransportTest::startViewer(a, b, peerB, 0, false));
        QTRY_VERIFY(!closed.isEmpty());
        QTRY_COMPARE(b.session.state(), DesktopSession::Idle);
        b.trust(a);
        QVERIFY(DesktopTransportTest::startViewer(a, b, peerB, 0, false));
        QTRY_COMPARE(b.session.state(), DesktopSession::Requested);
        b.session.stop();
        QTRY_COMPARE(a.session.state(), DesktopSession::Idle);
        QVERIFY(DesktopTransportTest::startViewer(b, a, a.target(true), 0, false));
        QTRY_COMPARE(a.session.state(), DesktopSession::Requested);
        a.session.accept();
        QTRY_COMPARE(b.session.state(), DesktopSession::Viewing);
        a.probe.setReceiving(false);
        QTRY_COMPARE(b.session.state(), DesktopSession::Idle);
    }
};
int main(int argc, char **argv)
{
    if (argc == 3 && QByteArrayView(argv[1]) == "--serve-fixture") {
        QCoreApplication app(argc, argv);
        return servePeer(app, app.arguments()[2]);
    }
    QApplication app(argc, argv);
    QTemporaryDir settings;
    if (!settings.isValid())
        return 2;
    app.setOrganizationName(QStringLiteral("WWMM Desktop Tests"));
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
    QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, settings.path());
    DesktopTest tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "desktop_test.moc"
