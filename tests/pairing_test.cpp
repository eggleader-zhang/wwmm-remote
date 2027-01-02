#include "auto_start.h"
#include "devices_panel.h"
#include "desktop_controls.h"
#include "desktop_session.h"
#include "desktop_update.h"
#include "desktop_viewer.h"
#include "desktop_tray.h"
#include "dialog_kit.h"
#include "input_window.h"
#include "main_window.h"
#include "release_version.h"
#include "transfer_bar.h"
#include "video_link.h"
#include "virtual_display.h"
#include <QApplication>
#include <QAction>
#include <QActionGroup>
#include <QBuffer>
#include <QClipboard>
#include <QCloseEvent>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QCryptographicHash>
#include <QCursor>
#include <QDialog>
#include <QDir>
#include <QDragEnterEvent>
#include <QScrollArea>
#include <QScrollBar>
#include <QCheckBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFocusEvent>
#include <QHash>
#include <QIcon>
#include <QImage>
#include <QInputMethodEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QMenu>
#include <QMenuBar>
#include <QMetaType>
#include <QMimeData>
#include <QMouseEvent>
#include <QNetworkInterface>
#include <QNetworkProxy>
#include <QPalette>
#include <QPointer>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QSaveFile>
#include <QScopeGuard>
#include <QScreen>
#include <QSemaphore>
#include <QSettings>
#include <QSignalBlocker>
#include <QSignalSpy>
#include <QStyleHints>
#include <QSysInfo>
#include <QTabBar>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QTextEdit>
#include <QtTest/qtestspontaneevent.h>
#include <QTimer>
#include <QUuid>
#include <QUrl>
#include <QVBoxLayout>
#include <QXmlStreamReader>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <memory>
#ifdef Q_OS_MACOS
#include <Security/Security.h>
#elif defined(Q_OS_WIN)
#include <qt_windows.h>
#undef near
#endif

using namespace wwmm;
namespace
{
QList<LanAddress> loopback()
{
    for (const auto &iface : QNetworkInterface::allInterfaces())
        for (const auto &entry : iface.addressEntries())
            if (iface.flags().testFlag(QNetworkInterface::IsLoopBack) &&
                entry.ip() == QHostAddress::LocalHost)
                return {{entry.ip(), entry.prefixLength(), unsigned(iface.index()), iface.name()}};
    return {};
}
struct MemoryVault {
    QByteArray record;
    bool writable = true;
    VaultIO io()
    {
        return {[this](QByteArray &out, QString &) {
                    out = record;
                    return true;
                },
                [this](const QByteArray &in, QString &error) {
                    if (!writable) {
                        error = "write failed";
                        return false;
                    }
                    record = in;
                    return true;
                }};
    }
};

// 用内存字节流单独验证真实的 TLS、SPAKE2+ 和双方签名，无需分配监听端口。
class PairTestSocket final : public QTcpSocket
{
  public:
    explicit PairTestSocket(const QHostAddress &address = {}, QByteArray prefix = "WMP2")
        : prefix_(std::move(prefix))
    {
        setLocalAddress(address);
        setPeerAddress(address);
        QIODevice::open(ReadWrite | Unbuffered);
    }
    PairTestSocket *other = nullptr;
    qint64 bytesAvailable() const override { return incoming_.size(); }

  protected:
    qint64 readData(char *data, qint64 size) override
    {
        const auto count = qMin<qint64>(size, incoming_.size());
        std::copy_n(incoming_.constData(), count, data);
        incoming_.remove(0, count);
        return count;
    }

    qint64 writeData(const char *data, qint64 size) override
    {
        const QByteArray packet(data, size);
        if (packet != prefix_) {
            QTimer::singleShot(0, other, [peer = other, packet] {
                peer->incoming_.append(packet);
                emit peer->readyRead();
            });
        }
        return size;
    }

  private:
    QByteArray incoming_, prefix_;
};
class FakeDns final : public DnsSdBackend
{
  public:
    using DnsSdBackend::DnsSdBackend;
    QList<Advertisement> advertisements;
    void start(const QList<unsigned> &, const QList<Advertisement> &a) override { advertisements = a; }
};
struct Node {
    QTemporaryDir dir;
    MemoryVault vault;
    DeviceStore store{dir.path(), vault.io()};
    QList<LanAddress> links = loopback();
    LanProbe probe{[this] { return links; }, 0};
    Pairing pairing;
    QString name;
    explicit Node(QString name, int ms = 120000) : pairing(probe, store, name, ms), name(std::move(name)) {}
    bool open()
    {
        QString err;
        if (!store.open(err))
            return false;
        probe.setReceiving(true);
        return !probe.endpoints().isEmpty();
    }
    NearbyDevice target() const
    {
        auto ep = probe.endpoints().first();
        return {store.publicKey(), name, localOS(), {ep.link.address, ep.port}, ep.link};
    }
};

class IsolatedViewerSettings {
  public:
    IsolatedViewerSettings()
    {
        if (directory_.isValid()) {
            QSettings::setDefaultFormat(QSettings::IniFormat);
            QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory_.path());
            QCoreApplication::setOrganizationName("WWMM Session UI Tests");
        }
    }

    ~IsolatedViewerSettings()
    {
        if (directory_.isValid()) {
            QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, path_);
            QSettings::setDefaultFormat(format_);
            QCoreApplication::setOrganizationName(organization_);
        }
    }

    bool isValid() const { return directory_.isValid(); }

  private:
    const QTemporaryDir directory_;
    const QSettings::Format format_ = QSettings::defaultFormat();
    const QString path_ = QFileInfo(QSettings(QSettings::IniFormat, QSettings::UserScope,
                                             "wwmm-settings-path").fileName()).absolutePath();
    const QString organization_ = QCoreApplication::organizationName();
};

enum class TestDeviceAction { More, View, Control };

QPoint deviceActionPosition(QListWidget &list, QListWidgetItem *item, bool compact, TestDeviceAction action)
{
    const auto row = list.visualItemRect(item);
    const auto card = row.adjusted(1, 2, -1, -2);
    constexpr int buttonHeight = 28;
    const int y = compact ? card.y() + (card.height() - buttonHeight) / 2
                          : card.y() + card.height() - buttonHeight - 8;
    const int right = card.x() + card.width() - 12;
    const QRect more(right - 30, y, 30, buttonHeight);
    const QRect control(more.x() - 6 - 48, y, 48, buttonHeight);
    const QRect view(control.x() - 6 - 48, y, 48, buttonHeight);
    if (action == TestDeviceAction::More)
        return more.center();
    if (action == TestDeviceAction::View)
        return compact ? control.center() : view.center();
    return control.center();
}

QPoint deviceButtonPosition(QListWidget &list, QListWidgetItem *item, bool compact, bool gear)
{
    return deviceActionPosition(list, item, compact,
                                gear ? TestDeviceAction::More : TestDeviceAction::Control);
}

constexpr auto releaseApiPath = "/repos/eggleader-zhang/wwmm-remote/releases/latest";
#ifdef Q_OS_MACOS
constexpr auto releaseInstaller = "WWMM-Remote.dmg";
#else
constexpr auto releaseInstaller = "WWMM-Remote-Setup.exe";
#endif

QJsonObject releaseJson(const QUrl &releases, const QString &tag, const QString &assetName,
                        qint64 size, const QByteArray &digest)
{
    const auto uploads = QStringLiteral("download/") + tag + '/';
    QJsonObject asset{{"name", assetName}, {"size", size},
                      {"browser_download_url", releases.resolved(QUrl(uploads + assetName)).toString()}};
    if (!digest.isEmpty()) asset["digest"] = QString::fromLatin1(digest);
    QJsonObject sums{{"name", "SHA256SUMS.txt"},
                     {"browser_download_url", releases.resolved(QUrl(uploads + "SHA256SUMS.txt")).toString()}};
    return {{"tag_name", tag}, {"html_url", releases.resolved(QUrl(QStringLiteral("tag/") + tag)).toString()},
            {"body", "**修复连接问题。**"}, {"assets", QJsonArray{asset, sums}}};
}

class ReleaseHttpServer {
public:
    struct Response {
        QByteArray body;
        QByteArray status = "200 OK";
        QByteArray headers{};
        bool streamed = false;
    };

    ReleaseHttpServer()
    {
        server_.setProxy(QNetworkProxy::NoProxy);
        QObject::connect(&server_, &QTcpServer::newConnection, &server_, [this] {
            while (auto *socket = server_.nextPendingConnection()) {
                QObject::connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
                QObject::connect(socket, &QTcpSocket::readyRead, socket,
                                 [this, socket, request = QByteArray{}]() mutable {
                    request += socket->readAll();
                    if (!request.contains("\r\n\r\n")) return;
                    const auto path = request.split(' ').value(1);
                    paths.append(path);
                    requests.append(request);
                    const auto response = responses.value(path, {{}, "404 Not Found"});
                    socket->write("HTTP/1.1 " + response.status + "\r\nConnection: close\r\n" +
                                  response.headers + "Content-Length: " + QByteArray::number(response.body.size()) +
                                  "\r\n\r\n");
                    if (response.streamed) {
                        // 保留后一半，直到测试观察到中途进度。
                        const auto middle = response.body.size() / 2;
                        stream_ = socket;
                        remaining_ = response.body.sliced(middle);
                        socket->write(response.body.first(middle));
                    } else {
                        socket->write(response.body);
                        socket->disconnectFromHost();
                    }
                });
            }
        });
    }

    bool listen() { return server_.listen(QHostAddress::LocalHost); }
    QString errorString() const { return server_.errorString(); }
    QUrl origin() const { return QUrl(QStringLiteral("http://127.0.0.1:%1").arg(server_.serverPort())); }
    void finishStream()
    {
        if (!stream_) return;
        stream_->write(remaining_);
        stream_->disconnectFromHost();
    }

    QHash<QByteArray, Response> responses;
    QList<QByteArray> paths;
    QList<QByteArray> requests;

private:
    QTcpServer server_;
    QPointer<QTcpSocket> stream_;
    QByteArray remaining_;
};

MessageDialog *visibleUpdateMessage(QWidget &window, const char *name)
{
    const auto dialogs = window.findChildren<MessageDialog *>(QString::fromLatin1(name));
    for (auto *dialog : dialogs)
        if (dialog->isVisible()) return dialog;
    return nullptr;
}

void verifyFixedDialogSize(const QWidget &dialog, int width)
{
    QCOMPARE(dialog.width(), width);
    QCOMPARE(dialog.minimumSize(), dialog.size());
    QCOMPARE(dialog.maximumSize(), dialog.size());
#ifdef Q_OS_WIN
    QVERIFY(dialog.windowFlags().testFlag(Qt::MSWindowsFixedSizeDialogHint));
#endif
}

void verifySecondaryDialogButton(const QPushButton &button)
{
    QCOMPARE(button.height(), 32);
    QCOMPARE(button.font().pixelSize(), 13);
    QCOMPARE(button.property("dialogButton").toString(), QStringLiteral("secondary"));
}

CursorShape testViewerCursor()
{
    CursorShape shape;
    shape.width = 32;
    shape.height = 24;
    shape.hotX = 7;
    shape.hotY = 5;
    shape.scaleMilli = 2000;
    QImage image(shape.width, shape.height, QImage::Format_ARGB32_Premultiplied);
    image.fill(QColor(30, 90, 140, 192));
    QBuffer buffer(&shape.png);
    if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "PNG"))
        qFatal("无法生成光标测试图片");
    shape.hash = computeCursorShapeHash(shape);
    return shape;
}

bool connectSessionData(Node &sender, SessionData &outgoing, Node &receiver, SessionData &incoming, bool enhanced = false)
{
    QString error;
    if (!sender.store.remember(receiver.store.publicKey(), receiver.name, error) ||
        !receiver.store.remember(sender.store.publicKey(), sender.name, error))
        return false;
    const auto link = sender.links.first();
    const auto offer = outgoing.listen(link, link.address, receiver.store.publicKey(), true,
                                       NetworkScope::DirectLinkOnly, enhanced);
    if (offer.isEmpty())
        return false;
    incoming.join(link, link.address, sender.store.publicKey(), offer, true, NetworkScope::DirectLinkOnly, enhanced);
    return true;
}

int serveTestPeer(QApplication &app, const QString &directory)
{
    auto physical = systemLanAddresses();
    if (physical.isEmpty())
        return 2;
    Node host("跨进程测试设备");
    host.links = {physical.first()};
    if (!host.open())
        return 3;
    Discovery discovery(host.probe, host.store.publicKey(), host.name);
    bool provided = false;
    QObject::connect(&host.pairing, &Pairing::stateChanged, &app, [&] {
        if (provided || host.pairing.code().isEmpty())
            return;
        // The private temporary directory simulates reading the other screen.
        QSaveFile out(QDir(directory).filePath("invitation.json"));
        QJsonObject invitation{{"key", QString::fromLatin1(host.store.publicKey().toHex())},
                               {"code", host.pairing.code()}};
        auto data = QJsonDocument(invitation).toJson();
        if (!out.open(QIODevice::WriteOnly) || out.write(data) != data.size() || !out.commit()) {
            app.exit(4);
            return;
        }
        provided = true;
    });
    QObject::connect(&host.store, &DeviceStore::changed, &app, [&] {
        if (host.store.peers().size() == 1)
            QTimer::singleShot(200, &app, &QCoreApplication::quit);
    });
    host.pairing.offer();
    QTimer::singleShot(25000, &app, [&] { app.exit(5); });
    return app.exec();
}

#ifdef Q_OS_WIN
void runKeyboardTestChild(const QString &name = {})
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto report = directory.filePath("keyboard.txt");
    QProcess child;
    auto env = QProcessEnvironment::systemEnvironment();
    env.insert("QT_QPA_PLATFORM", "windows");
    auto wideName = name.toStdWString();
    if (!name.isEmpty()) {
        env.insert("WWMM_TEST_INPUT_DESKTOP", name);
        child.setCreateProcessArgumentsModifier([&](QProcess::CreateProcessArguments *args) {
            args->startupInfo->lpDesktop = wideName.data();
        });
    }
    child.setProcessEnvironment(env);
    child.start(QCoreApplication::applicationFilePath(), {"foregroundMacShortcuts", "-o", report + ",txt"});
    QVERIFY2(child.waitForFinished(60000), qPrintable(child.errorString()));
    QFile results(report);
    QVERIFY(results.open(QIODevice::ReadOnly));
    const auto output = results.readAll();
    QVERIFY2(child.exitStatus() == QProcess::NormalExit && child.exitCode() == 0 &&
             output.contains("PASS   : PairTest::foregroundMacShortcuts()"), output.constData());
}

void runKeyboardTestOnOwnDesktop()
{
    // Hosted Windows 11 can cover every window with its first-run setup.
    // Give only this test process an empty, ordinary desktop for its input.
    const auto original = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS | DESKTOP_SWITCHDESKTOP);
    QVERIFY(original);
    auto closeOriginal = qScopeGuard([&] { CloseDesktop(original); });
    wchar_t originalName[128]{};
    QVERIFY(GetUserObjectInformationW(original, UOI_NAME, originalName, sizeof(originalName), nullptr));
    QCOMPARE(QString::fromWCharArray(originalName).toLower(), QStringLiteral("default"));
    const QString name = "WWMM-test-" + QUuid::createUuid().toString(QUuid::WithoutBraces);
    auto wideName = name.toStdWString();
    const auto own = CreateDesktopW(wideName.data(), nullptr, nullptr, 0, GENERIC_ALL, nullptr);
    QVERIFY(own);
    auto closeOwn = qScopeGuard([&] { CloseDesktop(own); });
    QVERIFY(SwitchDesktop(own));
    auto restore = qScopeGuard([&] { SwitchDesktop(original); });

    runKeyboardTestChild(name);
}
#endif
} // namespace

namespace wwmm {
struct DiscoveryTestAccess {
    static QList<Advertisement> advertisements(Discovery &discovery, const LocalEndpoint &local)
    {
        discovery.listening_ = {local};
        return discovery.advertisements();
    }

    static void resolve(Discovery &discovery, const Advertisement &ad)
    {
        discovery.links_ = {ad.local.link};
        discovery.resolved(ad.local.link.interfaceIndex, ad.instance, ad.local.port, ad.fields);
    }
};

struct DesktopTransportTest {
    static void startUiSession(DesktopSession &view, DesktopSession &share, const LanAddress &link,
                               const QByteArray &peer, bool interactive = true, int controlVersion = 20)
    {
        // 使用内存字节流建立真实的控制会话，独立验证界面联动。
        class TestVideoLink final : public VideoLink {
          public:
            using VideoLink::VideoLink;

          private:
            quint16 openSocket(const LanAddress &, NetworkScope) override { return 3511; }
            bool writeDatagram(const QByteArray &, const Endpoint &) override { return true; }
        };
        const auto media = [](bool sender, QObject *parent) { return new TestVideoLink(sender, parent); };
        share.mediaFactory_ = view.mediaFactory_ = media;
        auto *server = new PairTestSocket(link.address, "WMV3");
        auto *client = new PairTestSocket(link.address, "WMV3");
        server->other = client;
        client->other = server;
        share.attach(server, link, {});
        share.startControl();
        view.setPeerProtocol(localOS(), interactive ? controlVersion : 3, interactive);
        view.attach(client, link, peer, interactive);
        view.startControl();
    }

    static void allowUiInput(DesktopSession &view, DesktopSession &share)
    {
        // 离屏测试模拟双方已确认首帧，避免创建原生播放器。
        view.displayReady_ = share.displayReady_ = true;
    }

    static TrustedChannel *control(const DesktopSession &session) { return session.control_; }
};
} // wwmm 命名空间

namespace {
struct HostPrivacyBarSession {
    const IsolatedViewerSettings settings;
    Node viewer{"查看工作站"}, host{"共享工作站"};
    const bool ready = settings.isValid() && prepare();
    DesktopSession receive{viewer.probe, viewer.store, {}};
    DesktopSession share{host.probe, host.store, [](QString &) { return true; }};
    Discovery discovery{host.probe, host.store.publicKey(), host.name,
                        [](QObject *parent) { return new FakeDns(parent); }};
    QWidget window;
    QMenu menu;
    DesktopControls controls{share, discovery, &menu, &window};

    void request(bool interactive = true)
    {
        DesktopTransportTest::startUiSession(receive, share, host.links.first(), host.store.publicKey(), interactive);
    }

    bool start(bool interactive = true)
    {
        request(interactive);
        if (!QTest::qWaitFor([this] { return share.state() == DesktopSession::Requested; }))
            return false;
        share.accept();
        return QTest::qWaitFor([this] {
            return share.state() == DesktopSession::Sharing && receive.state() == DesktopSession::Viewing;
        });
    }

  private:
    bool prepare()
    {
        QString error;
        if (host.links.isEmpty() || !viewer.store.open(error) || !host.store.open(error))
            return false;
        host.probe.setReceiving(true);
        return viewer.store.remember(host.store.publicKey(), host.name, error) &&
               host.store.remember(viewer.store.publicKey(), viewer.name, error);
    }
};

QWidget *findHostPrivacyBar()
{
    for (auto *widget : QApplication::topLevelWidgets())
        if (widget->objectName() == "hostPrivacyBar")
            return widget;
    return nullptr;
}

void sendPrivacyMouse(QWidget &widget, QEvent::Type type, QPoint global, Qt::MouseButton button, Qt::MouseButtons buttons)
{
    QMouseEvent event(type, QPointF(widget.mapFromGlobal(global)), QPointF(global), button, buttons, Qt::NoModifier);
    QCoreApplication::sendEvent(&widget, &event);
}

void dragPrivacyBarTo(QWidget &bar, QPoint position)
{
    // 从胶囊状态点处抓起，使用全局坐标，避免窗口移动后改变测试事件的落点。
    const QPoint grip(14, bar.height() / 2);
    sendPrivacyMouse(bar, QEvent::MouseButtonPress, bar.mapToGlobal(grip), Qt::LeftButton, Qt::LeftButton);
    sendPrivacyMouse(bar, QEvent::MouseMove, position + grip, Qt::NoButton, Qt::LeftButton);
    sendPrivacyMouse(bar, QEvent::MouseButtonRelease, position + grip, Qt::LeftButton, Qt::NoButton);
}

void enterPrivacyBar(QWidget &bar)
{
    const auto local = bar.rect().center();
    QEnterEvent event{QPointF(local), QPointF(local), QPointF(bar.mapToGlobal(local))};
    QCoreApplication::sendEvent(&bar, &event);
}

void leavePrivacyBar(QWidget &bar)
{
    QEvent event(QEvent::Leave);
    QCoreApplication::sendEvent(&bar, &event);
}
} // 匿名命名空间

class PairTest : public QObject
{
    Q_OBJECT
  private slots:
    void windowWhileVaultWaits()
    {
        struct DelayedVault {
            MemoryVault memory;
            QSemaphore release;
            std::atomic<int> reads = 0;
        };
        const auto vault = std::make_shared<DelayedVault>();
        auto io = vault->memory.io();
        io.read = [vault](QByteArray &out, QString &error) {
            if (vault->reads.fetch_add(1) == 0) {
                vault->release.tryAcquire(1, 5000);
                error = QStringLiteral("系统未允许读取设备身份。");
                return false;
            }
            out = vault->memory.record;
            return true;
        };
        QTemporaryDir dir;
        DeviceStore store(dir.path(), io);
        LanProbe probe([] { return QList<LanAddress>{}; }, 0);
        QSignalSpy finished(&store, &DeviceStore::openFinished);
        std::unique_ptr<QWidget> devices(createDevicesPage(probe, store));
        devices->show();
        QTRY_COMPARE(vault->reads.load(), 1);
        store.openAsync(); // Repeated requests share the pending system prompt.
        QCOMPARE(finished.size(), 0);
        QVERIFY(devices->findChild<QLabel *>("identityStatus")->isVisible());
        QVERIFY(!devices->findChild<MainWindow *>());
        devices->findChild<QPushButton *>("openDiagnostics")->click();
        auto *diagnostics = devices->findChild<MainWindow *>();
        QVERIFY(diagnostics && diagnostics->isVisible());
        auto *receive = diagnostics->findChild<QCheckBox *>("receiveToggle");
        receive->click();
        QCOMPARE(probe.receiving(), receive->isChecked());
        diagnostics->close();
        auto *retry = devices->findChild<QPushButton *>("retryIdentity");
        QVERIFY(retry->isHidden());
        vault->release.release();
        QTRY_COMPARE(finished.size(), 1);
        QVERIFY(!finished.last()[0].toString().isEmpty());
        QCOMPARE(vault->reads.load(), 1);
        QVERIFY(retry->isVisible());
        retry->click();
        QTRY_VERIFY(devices->findChild<QListWidget *>("deviceList"));
        QCOMPARE(finished.size(), 2);
        QVERIFY(finished.last()[0].toString().isEmpty());
        QVERIFY(DeviceStore::verify(store.publicKey(), "ready", store.sign("ready")));
    }

    void refreshPreservesNewerRevocation()
    {
        Node saved("A"), peer("B");
        QVERIFY(saved.open() && peer.open());
        QString error;
        QVERIFY(saved.store.remember(peer.store.publicKey(), peer.name, error));
        auto io = saved.vault.io();
        QSemaphore read;
        io.read = [&](QByteArray &out, QString &) {
            out = saved.vault.record;
            read.release();
            return true;
        };
        DeviceStore store(saved.dir.path(), io);
        QVERIFY(store.open(error));
        QVERIFY(read.tryAcquire());
        QSignalSpy finished(&store, &DeviceStore::openFinished);
        store.openAsync();
        QVERIFY(read.tryAcquire(1, 2000));
        // Commit before the GUI consumes the earlier snapshot.
        QVERIFY(store.forget(peer.store.publicKey(), error));
        QTRY_COMPARE(finished.size(), 1);
        QVERIFY(store.peers().isEmpty());
        QCOMPARE(store.publicKey(), saved.store.publicKey());
    }

    void storeAndRevocation()
    {
        Node a("A"), b("B"), c("C");
        QVERIFY(a.open() && b.open() && c.open());
        QString error;
        const auto pub = a.store.publicKey();
        auto sig = a.store.sign("message");
        QVERIFY(DeviceStore::verify(pub, "message", sig));
        QVERIFY(!DeviceStore::verify(pub, "different", sig));
        QVERIFY(!DeviceStore::verify(b.store.publicKey(), "message", sig));
        DeviceStore reopened(a.dir.path(), a.vault.io());
        QVERIFY(reopened.open(error));
        QCOMPARE(reopened.publicKey(), pub);
        QVERIFY(a.store.remember(b.store.publicKey(), "同名电脑", error));
        QVERIFY(!a.store.setDirectAccess(c.store.publicKey(), true, error));
        a.vault.writable = false;
        QVERIFY(!a.store.setDirectAccess(b.store.publicKey(), true, error));
        QVERIFY(!a.store.allowsDirectAccess(b.store.publicKey()));
        a.vault.writable = true;
        QVERIFY(a.store.setDirectAccess(b.store.publicKey(), true, error));
        QVERIFY(reopened.remember(c.store.publicKey(), "同名电脑", error));
        QCOMPARE(reopened.peers().size(), 2);
        QVERIFY(reopened.allowsDirectAccess(b.store.publicKey()));
        QVERIFY(!reopened.allowsDirectAccess(c.store.publicKey()));
        QVERIFY(a.store.forget(b.store.publicKey(), error));
        QCOMPARE(a.store.peers().size(), 1);
        QVERIFY(reopened.open(error));
        QCOMPARE(reopened.peers(), a.store.peers());
        QVERIFY(!reopened.allowsDirectAccess(b.store.publicKey()));
        QVERIFY(reopened.remember(b.store.publicKey(), "同名电脑", error));
        QVERIFY(!reopened.allowsDirectAccess(b.store.publicKey()));
        a.vault.writable = false;
        QVERIFY(!a.store.forget(c.store.publicKey(), error));
        QCOMPARE(a.store.peers().size(), 1);
        a.vault.writable = true;
        a.vault.record = "invalid";
        QVERIFY(!reopened.open(error));
        QCOMPARE(a.vault.record, "invalid");
    }

    void discoveryFilters()
    {
        Node a("A"), b("乙");
        QVERIFY(a.open() && b.open());
        FakeDns *bus = nullptr;
        Discovery find(a.probe, a.store.publicKey(), a.name,
                       [&](QObject *p) { return bus = new FakeDns(p); });
        QCOMPARE(bus->advertisements.size(), 1);
        auto ad = bus->advertisements.first();
        auto fields = ad.fields;
        QCOMPARE(fields.value("rtt"), QStringLiteral("1"));
        QCOMPARE(fields.value("fps"), QStringLiteral("1"));
        QCOMPARE(fields.value("cshape"), QStringLiteral("1"));
        const auto index = ad.local.link.interfaceIndex;
        emit bus->resolved(index, "ours", ad.local.port, fields);
        QVERIFY(find.devices().isEmpty());
        fields["pk"] = QString::fromLatin1(b.store.publicKey().toHex());
        emit bus->resolved(index + 1, "wrong-link", ad.local.port, fields);
        QVERIFY(find.devices().isEmpty());
        fields["addr"] = "203.0.113.15";
        emit bus->resolved(index, "routed", ad.local.port, fields);
        QVERIFY(find.devices().isEmpty());
        fields["addr"] = "127.0.0.1";
        const quint16 otherPort = ad.local.port == 1 ? 2 : ad.local.port - 1;
        auto legacy = fields;
        legacy.remove("rtt");
        legacy.remove("fps");
        legacy.remove("cshape");
        legacy.remove("capslock");
        legacy.remove("qinit");
        emit bus->resolved(index, "one", otherPort, legacy);
        QCOMPARE(find.devices().size(), 1);
        QVERIFY(!find.devices().first().rttProbe);
        QVERIFY(!find.devices().first().frameRateControl);
        QVERIFY(!find.devices().first().cursorShape);
        emit bus->resolved(index, "two", ad.local.port, fields);
        QCOMPARE(find.devices().size(), 1);
        QVERIFY(find.devices().first().rttProbe);
        QVERIFY(find.devices().first().cursorShape);
        legacy["rtt"] = "1";
        emit bus->resolved(index, "one", otherPort, legacy);
        QVERIFY(find.devices().first().frameRateControl);
        QCOMPARE(find.devices().first().endpoint.port, ad.local.port);
        legacy["fps"] = "1";
        emit bus->resolved(index, "one", otherPort, legacy);
        QVERIFY(find.devices().first().cursorShape);
        QCOMPARE(find.devices().first().endpoint.port, ad.local.port);
        auto partial = fields;
        partial.remove("desk");
        partial.remove("input");
        emit bus->resolved(index, "one", otherPort, partial);
        QCOMPARE(find.devices().first().desktop, DesktopAccess::Control);
        QCOMPARE(find.devices().first().endpoint.port, ad.local.port);
        emit bus->removed(index, "two");
        QCOMPARE(find.devices().first().desktop, DesktopAccess::Unspecified);
        QCOMPARE(find.devices().first().endpoint.port, otherPort);
        emit bus->resolved(index, "two", ad.local.port, fields);
        emit bus->removed(index, "one");
        QCOMPARE(find.devices().size(), 1);
        fields["v"] = "3";
        emit bus->resolved(index, "two", ad.local.port, fields);
        QVERIFY(find.devices().isEmpty());
        a.probe.setReceiving(false);
        QVERIFY(bus->advertisements.isEmpty());
    }

    void discoveryCapsLockHint()
    {
        const LanAddress link{QHostAddress("192.168.1.20"), 24, 4, "test"};
        LanProbe probe([link] { return QList{link}; }, 0);
        FakeDns *bus = nullptr;
        Discovery discovery(probe, QByteArray(32, 'a'), "本机", [&](QObject *parent) {
            return bus = new FakeDns(parent);
        });
        QVERIFY(bus);
        const auto ads = DiscoveryTestAccess::advertisements(discovery, {link, defaultProbePort});
        QCOMPARE(ads.size(), 1);
        const auto key = QByteArray(32, 'b');
        auto fields = ads.first().fields;
        QCOMPARE(fields.value("capslock"), QStringLiteral("1"));
        fields.remove("qinit");
        fields["pk"] = QString::fromLatin1(key.toHex());
        auto v20 = fields;
        v20.remove("capslock");
        emit bus->resolved(link.interfaceIndex, "one", defaultProbePort, v20);
        QVERIFY(discovery.devicesByKey().contains(key));
        QVERIFY(!discovery.devicesByKey().value(key).capsLockState);
        emit bus->resolved(link.interfaceIndex, "two", defaultProbePort + 1, fields);
        QVERIFY(discovery.devicesByKey().value(key).capsLockState);
        QCOMPARE(discovery.devicesByKey().value(key).endpoint.port, defaultProbePort + 1);
        fields["capslock"] = "2";
        emit bus->resolved(link.interfaceIndex, "two", defaultProbePort + 1, fields);
        QVERIFY(!discovery.devicesByKey().value(key).capsLockState);
        QCOMPARE(discovery.devicesByKey().value(key).endpoint.port, defaultProbePort);
    }

    void discoveryInitialMediaPrefsHint()
    {
        const LanAddress link{QHostAddress("192.168.1.20"), 24, 4, "test"};
        LanProbe probe([link] { return QList{link}; }, 0);
        Discovery discovery(probe, QByteArray(32, 'a'), "本机", [](QObject *parent) { return new FakeDns(parent); });
        const auto ads = DiscoveryTestAccess::advertisements(discovery, {link, defaultProbePort});
        QCOMPARE(ads.size(), 1);
        const auto key = QByteArray(32, 'b');
        auto v22 = ads.first();
        QCOMPARE(v22.fields.value("qinit"), QStringLiteral("1"));
        v22.fields["pk"] = QString::fromLatin1(key.toHex());
        v22.instance = "two";
        ++v22.local.port;
        auto v21 = v22;
        v21.instance = "one";
        v21.local.port = defaultProbePort;
        v21.fields.remove("qinit");
        const auto peer = [&] { return discovery.devicesByKey().value(key); };
        DiscoveryTestAccess::resolve(discovery, v21);
        QCOMPARE(peer().key, key);
        QVERIFY(peer().capsLockState && !peer().initialMediaPrefs);
        DiscoveryTestAccess::resolve(discovery, v22);
        QVERIFY(peer().initialMediaPrefs);
        QCOMPARE(peer().endpoint.port, v22.local.port);
        v22.fields["qinit"] = "2";
        DiscoveryTestAccess::resolve(discovery, v22);
        QVERIFY(!peer().initialMediaPrefs);
        QCOMPARE(peer().endpoint.port, v21.local.port);
    }

    void discoveryLinkAdvertisements_data()
    {
        QTest::addColumn<LanMedium>("medium");
        QTest::addColumn<QString>("hint");
        QTest::newRow("ethernet") << LanMedium::Ethernet << QStringLiteral("eth");
        QTest::newRow("wifi") << LanMedium::Wifi << QStringLiteral("wifi");
        QTest::newRow("tunnel") << LanMedium::Tunnel << QStringLiteral("tun");
        QTest::newRow("unknown") << LanMedium::Unknown << QString{};
    }

    void discoveryLinkAdvertisements()
    {
        QFETCH(LanMedium, medium);
        QFETCH(QString, hint);
        const LanAddress link{QHostAddress("192.168.1.20"), 24, 4, "test", medium == LanMedium::Tunnel, medium};
        LanProbe probe([link] { return QList{link}; }, 0);
        Discovery discovery(probe, QByteArray(32, 'a'), "本机", [](QObject *p) { return new FakeDns(p); });
        const auto ads = DiscoveryTestAccess::advertisements(discovery, {link, defaultProbePort});
        QCOMPARE(ads.size(), 1);
        const auto &fields = ads.first().fields;
        QCOMPARE(fields.contains("link"), !hint.isEmpty());
        QCOMPARE(fields.value("link"), hint);
    }

    void discoveryLinkPreference()
    {
        const LanAddress wifi{QHostAddress("192.168.0.20"), 23, 4, "en0", false, LanMedium::Wifi};
        const LanAddress ethernet{QHostAddress("192.168.1.20"), 23, 14, "en14", false, LanMedium::Ethernet};
        LanProbe probe([&] { return QList{wifi, ethernet}; }, 0);
        FakeDns *bus = nullptr;
        Discovery discovery(probe, QByteArray(32, 'a'), "本机", [&](QObject *p) { return bus = new FakeDns(p); });
        const QByteArray key(32, 'b');
        auto publish = [&](const LanAddress &link, const QString &instance, const QString &address,
                           const QString &hint) {
            ServiceFields fields{{"v", "2"}, {"pk", QString::fromLatin1(key.toHex())}, {"name", "UGVlcg"},
                                 {"os", "Windows"}, {"addr", address}, {"desk", "3"}, {"input", "1"}};
            if (!hint.isEmpty())
                fields.insert("link", hint);
            emit bus->resolved(link.interfaceIndex, instance, defaultProbePort, fields);
        };
        publish(wifi, "a-wifi", "192.168.0.30", "wifi");
        QCOMPARE(discovery.devicesByKey().value(key).peerMedium, LanMedium::Wifi);
        publish(wifi, "z-eth", "192.168.1.30", "eth");
        QCOMPARE(discovery.devicesByKey().size(), 1);
        QCOMPARE(discovery.devicesByKey().value(key).peerMedium, LanMedium::Ethernet);
        QCOMPARE(discovery.devicesByKey().value(key).endpoint.address, QHostAddress("192.168.1.30"));

        publish(ethernet, "wired", "192.168.1.31", "tun");
        QCOMPARE(discovery.devicesByKey().value(key).link, wifi);
        publish(ethernet, "wired", "192.168.1.31", "eth");
        QCOMPARE(discovery.devicesByKey().value(key).link, ethernet);

        emit bus->removed(wifi.interfaceIndex, "z-eth");
        publish(wifi, "a-wifi", "192.168.0.30", {});
        publish(ethernet, "wired", "192.168.1.31", {});
        QCOMPARE(discovery.devicesByKey().value(key).peerMedium, LanMedium::Unknown);
        QCOMPARE(discovery.devicesByKey().value(key).link, ethernet);
    }

    void pairAndRetry()
    {
        Node a("主控"), b("接收方");
        QVERIFY(a.open() && b.open());
        QSignalSpy notices(&a.pairing, &Pairing::notice);
        QSignalSpy hostFinished(&b.pairing, &Pairing::notice);
        b.pairing.offer();
        QTRY_COMPARE(b.pairing.code().size(), 8);
        const auto code = b.pairing.code();
        auto wrong = code;
        wrong[0] = code[0] == '1' ? '2' : '1';
        a.pairing.pair(b.target(), wrong);
        QTRY_VERIFY(!a.pairing.busy());
        QTRY_COMPARE(hostFinished.size(), 1);
        QVERIFY(a.store.peers().isEmpty() && b.store.peers().isEmpty());
        QCOMPARE(b.pairing.attemptsLeft(), 4);
        a.pairing.pair(b.target(), code);
        QTRY_VERIFY2_WITH_TIMEOUT(!a.pairing.busy(), "Pairing did not finish", 6000);
        QVERIFY2(a.store.peers().contains(b.store.publicKey()), qPrintable(notices.last()[0].toString()));
        QCOMPARE(a.store.peers().value(b.store.publicKey()), b.name);
        QCOMPARE(b.store.peers().value(a.store.publicKey()), a.name);
        QVERIFY(b.pairing.code().isEmpty());
        QString error;
        QVERIFY(a.store.forget(b.store.publicKey(), error));
        QVERIFY(b.store.forget(a.store.publicKey(), error));
        a.pairing.pair(b.target(), code);
        QTRY_VERIFY(!a.pairing.busy());
        QVERIFY(a.store.peers().isEmpty() && b.store.peers().isEmpty());
        a.pairing.offer();
        QTRY_COMPARE(a.pairing.code().size(), 8);
        b.pairing.pair(a.target(), a.pairing.code());
        QTRY_VERIFY(!b.pairing.busy());
        QCOMPARE(a.store.peers().size(), 1);
        QCOMPARE(b.store.peers().size(), 1);
    }

    void limitsAndChangedIdentity()
    {
        Node client("A"), host("B"), other("C");
        QVERIFY(client.open() && host.open() && other.open());
        QSignalSpy hostFinished(&host.pairing, &Pairing::notice);
        host.pairing.offer();
        QTRY_COMPARE(host.pairing.code().size(), 8);
        const auto code = host.pairing.code();
        auto wrong = host.target();
        wrong.key = other.store.publicKey();
        client.pairing.pair(wrong, code);
        QTRY_VERIFY(!client.pairing.busy());
        QTRY_COMPARE(hostFinished.size(), 1);
        for (int i = 0; i < 4; ++i) {
            const auto bad = code == "00000000" ? QString("11111111") : QString("00000000");
            client.pairing.pair(host.target(), bad);
            QTRY_VERIFY(!client.pairing.busy());
            QTRY_COMPARE(hostFinished.size(), i + 2);
        }
        QVERIFY(host.pairing.code().isEmpty());
        QCOMPARE(host.pairing.attemptsLeft(), 0);
        client.pairing.pair(host.target(), code);
        QTRY_VERIFY(!client.pairing.busy());
        QVERIFY(client.store.peers().isEmpty() && host.store.peers().isEmpty());
    }

    void directEndpointPairingAndSavedAddress()
    {
        Node client("手动连接端"), host("接收端");
        QVERIFY(client.open() && host.open());
        client.probe.setReceiving(false);
        client.probe.setScope(NetworkScope::PrivateRouted);
        host.probe.setScope(NetworkScope::PrivateRouted);
        const auto listener = host.probe.endpoints().first();
        const Endpoint endpoint{listener.link.address, listener.port};
        QSignalSpy paired(&client.pairing, &Pairing::pairedWithEndpoint);
        host.pairing.offer();
        QTRY_COMPARE(host.pairing.code().size(), 8);
        const auto code = host.pairing.code();
        client.pairing.pairEndpoint(endpoint, "0123456x");
        client.pairing.pairEndpoint({endpoint.address, 0}, code);
        client.pairing.pairEndpoint({QHostAddress("203.0.113.9"), endpoint.port}, code);
        QVERIFY(!client.pairing.busy());
        QCOMPARE(host.pairing.attemptsLeft(), 5);

        const auto wrong = code == "00000000" ? QStringLiteral("11111111") : QStringLiteral("00000000");
        client.pairing.pairEndpoint(endpoint, wrong);
        QTRY_VERIFY(!client.pairing.busy());
        QCOMPARE(host.pairing.attemptsLeft(), 4);
        QVERIFY(paired.isEmpty() && client.store.peers().isEmpty() && host.store.peers().isEmpty());
        QVERIFY(!client.store.savedEndpoint(host.store.publicKey()));
        client.pairing.pairEndpoint(endpoint, code);
        QTRY_COMPARE(paired.size(), 1);
        const auto key = paired.first()[0].toByteArray();
        QCOMPARE(key, host.store.publicKey());
        QCOMPARE(paired.first()[1].value<Endpoint>(), endpoint);
        QCOMPARE(client.store.peers().value(key), host.name);
        QCOMPARE(host.store.peers().value(client.store.publicKey()), client.name);
        QCOMPARE(client.store.savedEndpoint(key), std::optional(endpoint));
        QVERIFY(host.pairing.code().isEmpty());
        QVERIFY(!host.store.savedEndpoint(client.store.publicKey()));
        QString error;
        DeviceStore reopened(client.dir.path(), client.vault.io());
        QVERIFY(reopened.open(error));
        QCOMPARE(reopened.savedEndpoint(key), std::optional(endpoint));
        QVERIFY(reopened.forget(key, error));
        QVERIFY(!reopened.savedEndpoint(key));
        QVERIFY(reopened.remember(key, host.name, error));
        QVERIFY(!reopened.savedEndpoint(key));
    }

    void manualEndpointProbeNotices()
    {
        Node client("手动连接端"), host("接收端");
        QString error;
        QVERIFY2(client.store.open(error), qPrintable(error));
        QVERIFY(!client.links.isEmpty());
        const auto local = client.links.first().address;
        QSignalSpy notices(&client.pairing, &Pairing::notice);
        const auto code = QStringLiteral("12345678");
        QTcpServer listener;
        listener.setProxy(QNetworkProxy::NoProxy);
        QVERIFY2(listener.listen(local, 0), qPrintable(listener.errorString()));
        const auto closedPort = listener.serverPort();
        listener.close();
        client.pairing.pairEndpoint({local, closedPort}, code);
        QTRY_COMPARE(notices.size(), 1);
        const auto message = notices.takeFirst().first().toString();
        const auto refused = QStringLiteral("对方拒绝连接，请核对地址和端口，并确认对方已开启接收。");
        QCOMPARE(EndpointQueryFailure{EndpointQueryError::Refused}.message(), refused);
#ifdef Q_OS_WIN
        // Windows 关闭端口重试有时长于探测时限，两种错误必须各自保留对应的操作提示。
        const auto timeout = QStringLiteral("连接或等待对方响应超时，请确认对方在线并检查网络。");
        QCOMPARE(EndpointQueryFailure{EndpointQueryError::Timeout}.message(), timeout);
        QVERIFY2(message == refused || message == timeout, qPrintable(message));
#else
        QCOMPARE(message, refused);
#endif
        QVERIFY(!client.pairing.busy());

        QVERIFY(host.open());
        client.pairing.pairEndpoint(host.target().endpoint, code);
        QTRY_COMPARE(notices.size(), 1);
        QCOMPARE(notices.takeFirst().first().toString(), QStringLiteral("对方未开启配对码，请让对方生成后重试。"));
        QVERIFY(!client.pairing.busy());
        QVERIFY(client.store.peers().isEmpty());
    }

    void endpointSettingsFollowTrust()
    {
        Node a("甲"), b("乙");
        QString error;
        QVERIFY(a.store.open(error) && b.store.open(error));
        for (const auto &invalid : {QByteArray(31, 'x'), QByteArray(32, '\0'), QByteArray(32, char(0xff)),
                                    QByteArray::fromHex("26e8958fc2b227b045c3f489f2ef98f0d5dfac05d3c63339b13802886d53fc05")})
            QVERIFY(!a.store.remember(invalid, b.name, error));
        const auto key = b.store.publicKey();
        const Endpoint endpoint{QHostAddress("fe80::2%en4"), 52002};
        a.store.saveEndpoint(key, endpoint);
        QVERIFY(!a.store.savedEndpoint(key));
        QVERIFY(a.store.remember(key, b.name, error));
        const auto record = a.vault.record;
        a.store.saveEndpoint(key, endpoint);
        QCOMPARE(a.vault.record, record);
        QCOMPARE(formatEndpoint(a.store.savedEndpoint(key).value()), formatEndpoint(endpoint));
        DeviceStore isolated(b.dir.path(), a.vault.io());
        QVERIFY(isolated.open(error));
        QVERIFY(!isolated.savedEndpoint(key));
        a.vault.writable = false;
        QVERIFY(!a.store.forget(key, error));
        QCOMPARE(a.store.savedEndpoint(key), std::optional(endpoint));
        a.store.saveEndpoint(key, {});
        QVERIFY(!a.store.savedEndpoint(key));
        a.store.saveEndpoint(key, Endpoint{QHostAddress("::ffff:10.0.0.1"), 80});
        QVERIFY(!a.store.savedEndpoint(key));
    }

    void pairingIdentityProof_data()
    {
        QTest::addColumn<bool>("wrongPin");
        QTest::addColumn<bool>("self");
        QTest::newRow("unknown-server-key") << false << false;
        QTest::newRow("mismatched-pin") << true << false;
        QTest::newRow("own-key") << false << true;
    }

    void pairingIdentityProof()
    {
        QFETCH(bool, wrongPin);
        QFETCH(bool, self);
        Node a("甲"), b("乙");
        QString error;
        QVERIFY(a.store.open(error) && b.store.open(error));
        auto &host = self ? a.store : b.store;
        const auto id = host.publicKey();
        const auto server = pairingContext("01234567", id, true);
        const auto client = pairingContext("01234567", id, false);
        QVERIFY(server && client);
        auto save = [](DeviceStore &store) {
            return [&store](const QByteArray &key, const QString &name, QString &issue) {
                return store.remember(key, name, issue);
            };
        };
        QObject owner;
        auto *left = new PairTestSocket, *right = new PairTestSocket;
        left->other = right;
        right->other = left;
        auto *listener = new PairSession(right, server, host, b.name, {}, save(host), &owner);
        auto *caller = new PairSession(left, client, a.store, a.name, wrongPin ? a.store.publicKey() : QByteArray{},
                                       save(a.store), &owner);
        QSignalSpy accepted(listener, &PairSession::finished), dialed(caller, &PairSession::finished);
        listener->start();
        caller->start();
        if (self || wrongPin) {
            auto &failure = self ? accepted : dialed;
            QTRY_COMPARE(failure.size(), 1);
            QVERIFY(!failure.first()[0].toBool());
            QVERIFY(a.store.peers().isEmpty() && host.peers().isEmpty());
        } else {
            QTRY_COMPARE(dialed.size(), 1);
            QCOMPARE(accepted.size(), 1);
            QVERIFY(dialed.first()[0].toBool() && accepted.first()[0].toBool());
            QCOMPARE(a.store.peers().value(id), b.name);
            QCOMPARE(host.peers().value(a.store.publicKey()), a.name);
        }
    }

    void invitationLifetimeAndNetwork()
    {
        Node a("A", 350);
        QVERIFY(a.open());
        a.pairing.offer();
        a.pairing.cancelOffer();
        QTRY_VERIFY(!a.pairing.preparing());
        QVERIFY(a.pairing.code().isEmpty());
        a.pairing.offer();
        QTRY_VERIFY(!a.pairing.code().isEmpty());
        QTRY_VERIFY(a.pairing.code().isEmpty());
        a.pairing.offer();
        QTRY_VERIFY(!a.pairing.code().isEmpty());
        a.probe.setReceiving(false);
        QVERIFY(a.pairing.code().isEmpty());
        a.probe.setReceiving(true);
        a.pairing.offer();
        QTRY_VERIFY(!a.pairing.code().isEmpty());
        a.links.clear();
        a.probe.refresh();
        QVERIFY(a.pairing.code().isEmpty());
    }

    void persistenceFailure()
    {
        Node a("A"), b("B");
        QVERIFY(a.open() && b.open());
        b.vault.writable = false;
        b.pairing.offer();
        QTRY_VERIFY(!b.pairing.code().isEmpty());
        a.pairing.pair(b.target(), b.pairing.code());
        QTRY_VERIFY(!a.pairing.busy());
        QVERIFY(a.store.peers().isEmpty() && b.store.peers().isEmpty());
        b.vault.writable = true;
        a.pairing.pair(b.target(), b.pairing.code());
        QTRY_VERIFY(!a.pairing.busy());
        QCOMPARE(a.store.peers().size(), 1);
        QCOMPARE(b.store.peers().size(), 1);
    }

    void oneWinner()
    {
        Node host("H"), first("A"), second("B");
        QVERIFY(host.open() && first.open() && second.open());
        host.pairing.offer();
        QTRY_COMPARE(host.pairing.code().size(), 8);
        const auto code = host.pairing.code();
        first.pairing.pair(host.target(), code);
        second.pairing.pair(host.target(), code);
        QTRY_VERIFY(!first.pairing.busy() && !second.pairing.busy());
        QCOMPARE(host.store.peers().size(), 1);
        QCOMPARE(first.store.peers().size() + second.store.peers().size(), 1);
        QVERIFY(host.pairing.code().isEmpty());
    }

    void nativeVault()
    {
        if (!qEnvironmentVariableIsSet("WWMM_TEST_SYSTEM_VAULT"))
            QSKIP("Opt-in test of an isolated OS credential");
        QTemporaryDir dir;
        const QString account = "qa-" + QUuid::createUuid().toString(QUuid::WithoutBraces);
#ifdef Q_OS_MACOS
        const auto cleanup = qScopeGuard([&] {
            const auto name = account.toCFString();
            const void *keys[]{kSecClass, kSecAttrService, kSecAttrAccount};
            const void *values[]{kSecClassGenericPassword, CFSTR("dev.wwmm.remote.pairing.v1"), name};
            auto item = CFDictionaryCreate(nullptr, keys, values, 3, &kCFTypeDictionaryKeyCallBacks,
                                           &kCFTypeDictionaryValueCallBacks);
            SecItemDelete(item);
            CFRelease(item);
            CFRelease(name);
        });
#endif
        Node other("B");
        QVERIFY(other.open());
        QByteArray pub;
        QString error;
        {
            DeviceStore first(dir.path(), systemVault(dir.path(), account));
            QVERIFY2(first.open(error), qPrintable(error));
            pub = first.publicKey();
            QVERIFY2(first.remember(other.store.publicKey(), other.name, error), qPrintable(error));
        }
        DeviceStore second(dir.path(), systemVault(dir.path(), account));
        QVERIFY2(second.open(error), qPrintable(error));
        QCOMPARE(second.publicKey(), pub);
        QCOMPARE(second.peers().value(other.store.publicKey()), other.name);
        QVERIFY(DeviceStore::verify(pub, "restart", second.sign("restart")));
        QVERIFY(second.forget(other.store.publicKey(), error));
        DeviceStore third(dir.path(), systemVault(dir.path(), account));
        QVERIFY(third.open(error));
        QVERIFY(third.peers().isEmpty());
    }

    void devicesWindow()
    {
        Node a("A"), b("乙的电脑");
        QVERIFY(a.open() && b.open());
        FakeDns *one = nullptr, *two = nullptr;
        Discovery da(a.probe, a.store.publicKey(), a.name, [&](QObject *p) { return one = new FakeDns(p); });
        Discovery db(b.probe, b.store.publicKey(), b.name, [&](QObject *p) { return two = new FakeDns(p); });
        DevicesPanel left(a.probe, da, a.pairing, a.store), right(b.probe, db, b.pairing, b.store);
        left.show();
        right.show();
        const auto ad = two->advertisements.first();
        emit one->resolved(ad.local.link.interfaceIndex, ad.instance, ad.local.port, ad.fields);
        auto *near = left.findChild<QListWidget *>("deviceList");
        QTRY_COMPARE(near->count(), 1);
        QVERIFY(near->item(0)->text().contains(b.name));
        auto *original = near->currentItem();
        QSignalSpy resets(near->model(), &QAbstractItemModel::modelReset);
        auto *offerAction = right.findChild<QAction *>("offerCodeAction");
        QVERIFY(offerAction);
        offerAction->trigger();
        QTRY_VERIFY(!b.pairing.code().isEmpty());
        QVERIFY(right.findChild<QLabel *>("localPairCode")->text().contains(b.pairing.code()));
        auto *entry = left.findChild<QLineEdit *>("peerCode");
        QTest::keyClicks(entry, b.pairing.code());
        QTest::keyClick(entry, Qt::Key_Return);
        QTRY_VERIFY(near->item(0)->data(Qt::AccessibleTextRole).toString().contains("已配对"));
        QCOMPARE(near->count(), 1);
        QCOMPARE(near->currentItem(), original);
        auto *other = right.findChild<QListWidget *>("deviceList");
        QTRY_COMPARE(other->count(), 1);
        QVERIFY(other->item(0)->data(Qt::AccessibleTextRole).toString().contains("离线"));
        emit one->removed(ad.local.link.interfaceIndex, ad.instance);
        QTRY_VERIFY(near->item(0)->data(Qt::AccessibleTextRole).toString().contains("离线"));
        QCOMPARE(near->currentItem(), original);
        left.findChild<QAction *>("forgetDevice")->trigger();
        QTRY_COMPARE(near->count(), 0);
        QCOMPARE(resets.size(), 0);
        QVERIFY(a.store.peers().isEmpty());
    }

    void deviceListDoubleClickAndPairCodeCleanup()
    {
        IsolatedViewerSettings settings;
        QVERIFY(settings.isValid());
        QSettings().setValue("desktop/autoConnect", false);
        Node a("发起端"), b("共享端");
        QVERIFY(a.open() && b.open());
        FakeDns *one = nullptr, *two = nullptr;
        Discovery da(a.probe, a.store.publicKey(), a.name, [&](QObject *p) { return one = new FakeDns(p); });
        Discovery db(b.probe, b.store.publicKey(), b.name, [&](QObject *p) { return two = new FakeDns(p); });
        DesktopSession host(b.probe, b.store, {});
        DevicesPanel panel(a.probe, da, a.pairing, a.store);
        panel.show();
        const auto ad = two->advertisements.first();
        emit one->resolved(ad.local.link.interfaceIndex, ad.instance, ad.local.port, ad.fields);
        auto *list = panel.findChild<QListWidget *>("deviceList");
        auto *entry = panel.findChild<QLineEdit *>("peerCode");
        QVERIFY(list && entry);
        QTRY_COMPARE(list->count(), 1);
        QVERIFY(entry->isVisible());

        QTest::keyClicks(entry, "1234 5678");
        QCOMPARE(entry->text(), QStringLiteral("12345678"));
        entry->clear();
        auto *clipboard = QApplication::clipboard();
        clipboard->setText(QStringLiteral("1234-5678 90"));
        entry->paste();
        QCOMPARE(entry->text(), QStringLiteral("12345678"));
        entry->setCursorPosition(4);
        QTest::keyClicks(entry, "-");
        QCOMPARE(entry->text(), QStringLiteral("12345678"));
        QCOMPARE(entry->cursorPosition(), 4);

        b.pairing.offer();
        QTRY_COMPARE(b.pairing.code().size(), 8);
        const auto invitation = b.pairing.code();
        clipboard->setText(invitation.left(4) + u'-' + invitation.mid(4));
        entry->selectAll();
        entry->paste();
        QCOMPARE(entry->text(), invitation);
        QTest::keyClick(entry, Qt::Key_Return);
        QTRY_VERIFY(list->item(0)->data(Qt::AccessibleTextRole).toString().contains("已配对"));

        int requests = 0;
        auto &viewer = panel.desktopSession();
        connect(&viewer, &DesktopSession::changed, &panel, [&] {
            if (viewer.state() == DesktopSession::Connecting)
                ++requests;
        });
        const auto position = list->visualItemRect(list->item(0)).center();
        QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, position);
        QCOMPARE(viewer.state(), DesktopSession::Idle);
        QTest::mouseDClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, position);
        QTest::mouseRelease(list->viewport(), Qt::LeftButton, Qt::NoModifier, position);
        QTRY_COMPARE(host.state(), DesktopSession::Requested);
        QCOMPARE(requests, 1);
        QVERIFY(host.interactive());
        host.stop();
        QTRY_COMPARE(viewer.state(), DesktopSession::Idle);

        list->setFocus();
        QTRY_VERIFY(list->hasFocus());
        QTest::keyClick(list, Qt::Key_Return);
        QTRY_COMPARE(host.state(), DesktopSession::Requested);
        QCOMPARE(requests, 2);
        host.stop();
        QTRY_COMPARE(viewer.state(), DesktopSession::Idle);

        auto *offer = panel.findChild<QAction *>("offerCodeAction");
        auto *card = panel.findChild<QWidget *>("pairCodeCard");
        QVERIFY(offer && card && card->isHidden());
        QCOMPARE(offer->toolTip(), QStringLiteral("生成本机配对码"));
        QVERIFY(!offer->isChecked());
        offer->trigger();
        QTRY_VERIFY(card->isVisible());
        QVERIFY(offer->isChecked());
        QCOMPARE(offer->toolTip(), QStringLiteral("取消配对码"));
        auto *localCode = card->findChild<QLabel *>("localPairCode");
        auto *copy = card->findChild<QPushButton *>("copyPairCode");
        auto *bar = card->findChild<QProgressBar *>("pairCountdownBar");
        QVERIFY(localCode && copy && bar && bar->isVisible());
        const auto code = a.pairing.code();
        QCOMPARE(code.size(), 8);
        QVERIFY(localCode->text().contains(code));
        QCOMPARE(bar->minimum(), 0);
        QCOMPARE(bar->maximum(), 120);
        const int initial = bar->value();
        QVERIFY(initial > 0 && initial <= 120);
        list->setFocus();
        QTest::keyClick(list, Qt::Key_Return);
        QCOMPARE(viewer.state(), DesktopSession::Idle);
        QCOMPARE(requests, 2);
        QTest::mouseClick(copy, Qt::LeftButton);
        QCOMPARE(clipboard->text(), code);
        QCOMPARE(copy->text(), QStringLiteral("已复制"));
        QTRY_VERIFY(bar->value() < initial);
        QTRY_COMPARE(copy->text(), QStringLiteral("复制配对码"));
        offer->trigger();
        QVERIFY(card->isHidden());
        QVERIFY(!offer->isChecked());
        a.probe.setReceiving(false);
        QCOMPARE(offer->toolTip(), QStringLiteral("在「设置」菜单中开启局域网发现"));
        QVERIFY(!offer->isEnabled());
        a.probe.setReceiving(true);

        auto *autoClipboard = panel.findChild<QAction *>("autoClipboardSetting");
        QVERIFY(autoClipboard && autoClipboard->isCheckable() && !autoClipboard->isChecked());
        auto *settingsMenu = qobject_cast<QMenu *>(autoClipboard->parent());
        QVERIFY(settingsMenu);
        TransferBar::setAutoClipboardSync(true);
        emit settingsMenu->aboutToShow();
        QVERIFY(autoClipboard->isChecked());
        autoClipboard->trigger();
        QVERIFY(!TransferBar::autoClipboardSync());
    }

    void permissionsDialog()
    {
        const IsolatedViewerSettings settings;
        QVERIFY(settings.isValid());
        Node node("权限检查");
        QString error;
        QVERIFY(node.store.open(error));
        Discovery discovery(node.probe, node.store.publicKey(), node.name, [](QObject *parent) { return new FakeDns(parent); });
        DevicesPanel panel(node.probe, discovery, node.pairing, node.store);
        panel.show();
        auto *permissions = panel.findChild<QAction *>("openPermissions");
        QVERIFY(permissions);
        permissions->trigger();
        QPointer<UnifiedDialog> dialog(panel.findChild<UnifiedDialog *>("permissionsDialog"));
        QVERIFY(dialog && dialog->isVisible() && !dialog->isModal());
        verifyFixedDialogSize(*dialog, 480);
        const auto size = dialog->size();
        QCOMPARE(dialog->headerIcon(), UnifiedDialog::Icon::None);
        permissions->trigger();
        QCOMPARE(panel.findChildren<UnifiedDialog *>("permissionsDialog"), QList<UnifiedDialog *>{dialog.data()});
        using PermissionRow = std::pair<const char *, QString>;
        const auto rows = {
            PermissionRow{"screenRecordingPermission", QStringLiteral("屏幕录制")},
            PermissionRow{"accessibilityPermission", QStringLiteral("辅助功能")},
            PermissionRow{"localNetworkPermission", QStringLiteral("本地网络")},
        };
        for (const auto &[objectName, title] : rows) {
            auto *row = dialog->findChild<QWidget *>(objectName);
            QVERIFY(row && row->isVisible());
            auto *name = row->findChild<QLabel *>("permissionName");
            auto *detail = row->findChild<QLabel *>("permissionDescription");
            auto *badge = row->findChild<QLabel *>("permissionStatus");
            QVERIFY(name && detail && name->isVisible() && detail->isVisible());
            QCOMPARE(name->text(), title);
            QVERIFY(!detail->text().isEmpty());
            QCOMPARE(detail->x(), name->x());
            QVERIFY(detail->y() > name->geometry().bottom());
            QVERIFY(detail->height() >= detail->heightForWidth(detail->width()));
            if (title == QStringLiteral("本地网络")) {
                QVERIFY(!badge);
#ifdef Q_OS_MACOS
                QVERIFY(detail->text().contains(QStringLiteral("隐私与安全性 → 本地网络")));
#else
                QVERIFY(detail->text().contains(QStringLiteral("Windows 防火墙")));
#endif
            } else {
                QVERIFY(badge && badge->isVisible());
                QVERIFY(badge->x() > name->geometry().right());
                QVERIFY(qAbs(badge->geometry().center().y() - name->geometry().center().y()) <= 1);
#ifdef Q_OS_MACOS
                QVERIFY(badge->text() == QStringLiteral("已授权") || badge->text() == QStringLiteral("未授权"));
                QCOMPARE(detail->text(), title == QStringLiteral("屏幕录制") ? QStringLiteral("允许捕获并共享本机屏幕画面")
                                                                         : QStringLiteral("允许接收远端键盘与鼠标控制"));
#else
                QVERIFY(badge->text() == QStringLiteral("可用") || badge->text() == QStringLiteral("不可用"));
#endif
            }
            auto *open = row->findChild<QPushButton *>();
#ifdef Q_OS_MACOS
            QVERIFY(open && open->isVisible());
            QCOMPARE(open->accessibleName(), QStringLiteral("打开「%1」系统设置").arg(title));
            QCOMPARE(open->height(), 28);
            QCOMPARE(open->font().pixelSize(), 12);
            QCOMPARE(open->property("dialogButton").toString(), QStringLiteral("subtle"));
#else
            QVERIFY(!open);
#endif
        }
        auto *refresh = dialog->findChild<QPushButton *>("refreshPermissions");
        QVERIFY(refresh && refresh->isEnabled());
        verifySecondaryDialogButton(*refresh);
        QSignalSpy refreshed(refresh, &QPushButton::clicked);
        QTest::mouseClick(refresh, Qt::LeftButton);
        QCOMPARE(refreshed.size(), 1);
        QVERIFY(dialog->isVisible());
        QCoreApplication::processEvents();
        QCOMPARE(dialog->size(), size);
        dialog->close();
        QTRY_VERIFY(dialog.isNull());
    }

    void macAutoStartPlistRoundTrip()
    {
        const auto executable = QStringLiteral("/Applications/远程 & <测试>/WWMM Remote.app/Contents/MacOS/WWMM Remote");
        const auto plist = macAutoStartPlist(executable);
        QVERIFY(isValidMacAutoStartPlist(plist));
        QVERIFY(plist.contains("<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\""));
        QVERIFY(plist.contains("&amp; &lt;"));
        QVERIFY(plist.contains("&gt;"));

        QXmlStreamReader xml(plist);
        QVERIFY(xml.readNextStartElement());
        QCOMPARE(xml.name(), QStringView(u"plist"));
        QCOMPARE(xml.attributes().value(u"version"), QStringView(u"1.0"));
        QVERIFY(xml.readNextStartElement());
        QCOMPARE(xml.name(), QStringView(u"dict"));
        QHash<QString, QStringList> fields;
        while (xml.readNextStartElement()) {
            QCOMPARE(xml.name(), QStringView(u"key"));
            const auto key = xml.readElementText();
            QVERIFY(xml.readNextStartElement());
            QStringList values;
            if (xml.name() == u"array") {
                while (xml.readNextStartElement()) {
                    QCOMPARE(xml.name(), QStringView(u"string"));
                    values.append(xml.readElementText());
                }
            } else if (xml.name() == u"true") {
                QVERIFY(xml.readElementText().isEmpty());
                values.append(QStringLiteral("true"));
            } else {
                QCOMPARE(xml.name(), QStringView(u"string"));
                values.append(xml.readElementText());
            }
            fields.insert(key, values);
        }
        const QHash<QString, QStringList> expected{
            {"Label", {"dev.wwmm.remote"}},
            {"AssociatedBundleIdentifiers", {"dev.wwmm.remote"}},
            {"ProgramArguments", {executable, "--background"}},
            {"RunAtLoad", {"true"}},
            {"ProcessType", {"Interactive"}},
            {"LimitLoadToSessionType", {"Aqua"}},
        };
        QCOMPARE(fields, expected);
    }

    void macAutoStartRejectsInvalidPlists_data()
    {
        QTest::addColumn<QByteArray>("plist");
        const QByteArray start = "<plist version=\"1.0\"><dict>", end = "</dict></plist>";
        const QByteArray label = "<key>Label</key><string>dev.wwmm.remote</string>";
        const QByteArray args = "<key>ProgramArguments</key><array><string>/WWMM Remote</string></array>";
        const QByteArray run = "<key>RunAtLoad</key><true/>";
        QTest::newRow("truncated") << (start + label + args + run);
        QTest::newRow("trailing-content") << (start + label + args + run + end + "<plist/>");
        QTest::newRow("unexpected-text") << (start + label + "unexpected text" + args + run + end);
        QTest::newRow("missing-label") << (start + args + run + end);
        QTest::newRow("wrong-label") << (start + "<key>Label</key><string>other</string>" + args + run + end);
        QTest::newRow("missing-run-at-load") << (start + label + args + end);
        QTest::newRow("false-run-at-load") << (start + label + args + "<key>RunAtLoad</key><false/>" + end);
        QTest::newRow("string-run-at-load") << (start + label + args + "<key>RunAtLoad</key><string>true</string>" + end);
        QTest::newRow("missing-program-arguments") << (start + label + run + end);
        QTest::newRow("empty-program-arguments") << (start + label + run + "<key>ProgramArguments</key><array/>" + end);
        QTest::newRow("empty-executable") << (start + label + run +
            "<key>ProgramArguments</key><array><string/><string>--background</string></array>" + end);
    }

    void macAutoStartRejectsInvalidPlists()
    {
        QFETCH(QByteArray, plist);
        QVERIFY(!isValidMacAutoStartPlist(plist));
    }

    void macAutoStartPlistFile()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto plistPath = dir.filePath("Library/LaunchAgents/dev.wwmm.remote.plist");
        const auto executable = dir.filePath(QStringLiteral("远程 & <测试>/WWMM Remote"));
        QString error;
        QVERIFY(!readMacAutoStartPlistAt(plistPath));
        QVERIFY2(setMacAutoStartPlistAt(plistPath, {}, false, &error), qPrintable(error));
        QVERIFY(!QFileInfo::exists(dir.filePath("Library")));
        QVERIFY2(setMacAutoStartPlistAt(plistPath, executable, true, &error), qPrintable(error));
        QVERIFY(readMacAutoStartPlistAt(plistPath));

        QFile file(plistPath);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), macAutoStartPlist(executable));
        file.close();
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        const QByteArray damaged = "<plist><dict>";
        QCOMPARE(file.write(damaged), damaged.size());
        file.close();
        QVERIFY(!readMacAutoStartPlistAt(plistPath));
        QVERIFY2(setMacAutoStartPlistAt(plistPath, executable, true, &error), qPrintable(error));
        QVERIFY2(setMacAutoStartPlistAt(plistPath, executable, true, &error), qPrintable(error));
        QVERIFY(readMacAutoStartPlistAt(plistPath));

        QVERIFY(!setMacAutoStartPlistAt({}, executable, true, &error));
        QVERIFY(error.contains(QStringLiteral("配置文件路径")));
        QVERIFY(!setMacAutoStartPlistAt(plistPath, {}, true, &error));
        QVERIFY(error.contains(QStringLiteral("程序路径")));
        QVERIFY(readMacAutoStartPlistAt(plistPath));
        QVERIFY(!setMacAutoStartPlistAt(plistPath + "/nested.plist", executable, true, &error));
        QVERIFY(error.contains(QStringLiteral("配置目录")));
        QVERIFY(!setMacAutoStartPlistAt(dir.path(), {}, false, &error));
        QVERIFY(error.contains(QStringLiteral("无法删除")));

        QVERIFY2(setMacAutoStartPlistAt(plistPath, {}, false, &error), qPrintable(error));
        QVERIFY(!QFileInfo::exists(plistPath));
        QVERIFY(!readMacAutoStartPlistAt(plistPath));
        QVERIFY2(setMacAutoStartPlistAt(plistPath, {}, false, &error), qPrintable(error));
    }

    void windowsAutoStartCommands()
    {
        const auto executable = QStringLiteral("C:/Program Files/应用/WWMM Remote.exe");
        const auto command = QStringLiteral("\"C:\\Program Files\\应用\\WWMM Remote.exe\" --background");
        QCOMPARE(windowsAutoStartCommand(executable), command);
        QCOMPARE(windowsAutoStartCommand(QStringLiteral("  \"\"%1\"\"  ").arg(executable)), command);
        QCOMPARE(windowsAutoStartCommand(QStringLiteral("//server/share/WWMM Remote.exe")),
                 QStringLiteral("\"\\\\server\\share\\WWMM Remote.exe\" --background"));
        QVERIFY(windowsAutoStartMatches(command, executable));
        QVERIFY(windowsAutoStartMatches(QStringLiteral(" \"c:/program FILES/应用/wwmm remote.EXE\"\t--background "),
                                        executable));
        QVERIFY(windowsAutoStartMatches("C:\\WWMM\\Remote.exe --background", "c:/wwmm/remote.exe"));
        QVERIFY(!windowsAutoStartMatches(executable + " --background", executable));
        QVERIFY(!windowsAutoStartMatches(QStringLiteral("\"D:/Other/WWMM Remote.exe\" --background"), executable));
        QVERIFY(!windowsAutoStartMatches(QStringLiteral("\"%1\"").arg(executable), executable));
        QVERIFY(!windowsAutoStartMatches(command + " --other", executable));
        QVERIFY(!windowsAutoStartMatches({}, executable));
        QVERIFY(windowsAutoStartCommand({}).isEmpty());
    }

    void releaseTagsAndTrustedUrls()
    {
        const ReleaseVersion base{1, 7, 5};
        const ReleaseVersion revised{1, 7, 5, 2};
        const ReleaseVersion latest{1, 7, 10};
        QCOMPARE(parseReleaseTag("v1.7.5"), std::optional(base));
        QCOMPARE(parseReleaseTag("1.7.5"), std::optional(base));
        QCOMPARE(parseReleaseTag("v1.7.5-r2"), std::optional(revised));
        QCOMPARE(parseReleaseTag("v1.7.10"), std::optional(latest));
        for (const auto *tag : {"v1.7", "v1.7.5-r", "v1.7.5-beta", "v1.7.5\n", "v-1.7.5",
                                "v2147483648.7.5", "v1.7.5-r2147483648"})
            QVERIFY2(!parseReleaseTag(QString::fromLatin1(tag)), tag);
        QVERIFY(isNewerRelease("v1.7.5-r2", "1.7.5"));
        QVERIFY(isNewerRelease("v1.7.10", "1.7.5-r2"));
        QVERIFY(isNewerRelease("v1.7.10", "1.7.9"));
        QVERIFY(!isNewerRelease("v1.7.9", "1.7.10"));
        QVERIFY(!isNewerRelease("v1.7.5", "1.7.5"));
        QVERIFY(!isNewerRelease("v1.7.5-r1", "1.7.5-r2"));
        QVERIFY(!isNewerRelease("v1.7.4", "1.7.5"));
        QVERIFY(!isNewerRelease("latest", "1.7.5"));
        QVERIFY(!isNewerRelease("v1.7.5", "latest"));

        for (const auto *url : {"https://github.com/eggleader-zhang/wwmm-remote", "https://api.github.com/repos",
                                "https://objects.githubusercontent.com/download"})
            QVERIFY2(isTrustedReleaseUrl(QUrl(QString::fromLatin1(url))), url);
        for (const auto *url : {"http://github.com/releases", "https://github.com.example.org",
                                "https://evilgithub.com", "https://githubusercontent.com",
                                "https://github.com@evil.example", "https://user@github.com",
                                "https://third-party.example", "http://127.0.0.1:12345/releases/latest"})
            QVERIFY2(!isTrustedReleaseUrl(QUrl(QString::fromLatin1(url))), url);

        const auto expected = std::optional(QStringLiteral("v1.7.5-r2"));
        QCOMPARE(parseReleaseRedirectTag(QUrl("https://github.com/eggleader-zhang/wwmm-remote/releases/tag/v1.7.5-r2")),
                 expected);
        QCOMPARE(parseReleaseRedirectTag(QUrl("http://127.0.0.1:12345/releases/tag/v1.7.5-r2")), expected);
        QVERIFY(!parseReleaseRedirectTag(QUrl("https://github.com/other/project/releases/tag/v1.7.5")));
        QVERIFY(!parseReleaseRedirectTag(QUrl("http://github.com/eggleader-zhang/wwmm-remote/releases/tag/v1.7.5")));
        QVERIFY(!parseReleaseRedirectTag(QUrl("http://127.0.0.1:12345/releases/tag/v1.7.5/extra")));
        QVERIFY(!parseReleaseRedirectTag(QUrl("http://127.0.0.1:12345/releases/tag/v1.7.5-beta")));
    }

    void releaseJsonAndChecksums()
    {
        const QUrl root("https://github.com/eggleader-zhang/wwmm-remote/releases/");
        const auto name = QString::fromLatin1(releaseInstaller);
        const QByteArray upper(64, 'A');
        const auto lower = QString::fromLatin1(upper.toLower());
        const auto json = [&](const QByteArray &digest) {
            return releaseJson(root, QStringLiteral("v1.7.5-r2"), name, 3000000000LL, digest);
        };
        const auto parse = [&](const QJsonObject &object) {
            return parseGitHubReleaseJson(QJsonDocument(object).toJson(), name);
        };
        const auto release = parse(json("sha256:" + upper));
        QVERIFY(release);
        QCOMPARE(release->tag, QStringLiteral("v1.7.5-r2"));
        QCOMPARE(release->version, QStringLiteral("1.7.5-r2"));
        QCOMPARE(release->notes, QStringLiteral("**修复连接问题。**"));
        QCOMPARE(release->pageUrl, root.resolved(QUrl("tag/v1.7.5-r2")));
        QCOMPARE(release->assetUrl, root.resolved(QUrl(QStringLiteral("download/v1.7.5-r2/") + name)));
        QCOMPARE(release->assetSize, 3000000000LL);
        QCOMPARE(release->sha256, lower);
        QCOMPARE(release->sumsUrl, root.resolved(QUrl("download/v1.7.5-r2/SHA256SUMS.txt")));

        auto object = json("sha256:" + upper);
        const auto assets = object["assets"].toArray();
        object["assets"] = QJsonArray{assets.at(1)};
        QVERIFY(!parse(object));
        object["assets"] = QJsonArray{assets.at(0)};
        QVERIFY(parse(object));
        auto invalidAsset = assets.at(0).toObject();
        invalidAsset["browser_download_url"] = "http://github.com/not-https";
        object["assets"] = QJsonArray{invalidAsset, assets.at(1)};
        QVERIFY(!parse(object));
        QVERIFY(!parseGitHubReleaseJson("{", name));

        const auto invalidDigest = parse(json("sha256:abc"));
        QVERIFY(invalidDigest && invalidDigest->sha256.isEmpty() && !invalidDigest->sumsUrl.isEmpty());
        object = json("sha256:abc");
        object["assets"] = QJsonArray{object["assets"].toArray().at(0)};
        QVERIFY(!parse(object));

        const auto file = name.toUtf8();
        const auto expected = std::optional(lower);
        QCOMPARE(parseSha256Sums(upper + "  other-file\r\n" + upper + " \t *" + file + "\r\n", name), expected);
        QCOMPARE(parseSha256Sums(upper + " " + file, name), expected);
        QCOMPARE(parseSha256Sums(upper + "  " + file + "\n", name), expected);
        QVERIFY(!parseSha256Sums(upper + "  " + file + ".bak\n", name));
        QVERIFY(!parseSha256Sums(upper + "  " + file.toLower() + "\n", name));
        QVERIFY(!parseSha256Sums(upper.first(63) + "  " + file, name));
        QVERIFY(!parseSha256Sums(upper + "a  " + file, name));
        QVERIFY(!parseSha256Sums(QByteArray(64, 'g') + "  " + file, name));
        QVERIFY(!parseSha256Sums(upper + "  " + file + '\n' + QByteArray(64, 'b') + " *" + file, name));
    }

    void onlineReleaseDownload_data()
    {
        QTest::addColumn<QString>("mode");
        for (const auto *mode : {"api", "portable", "portable-fallback", "portable-missing-proof",
                                 "api-without-digest", "rate-limited", "invalid-json", "tampered",
                                 "invalid-checksums", "untrusted-redirect", "cancel", "cancel-escape", "cancel-close"})
            QTest::newRow(mode) << QString::fromLatin1(mode);
    }

    void onlineReleaseDownload()
    {
        QFETCH(QString, mode);
        ReleaseHttpServer server;
        QVERIFY2(server.listen(), qPrintable(server.errorString()));
        ReleaseHttpServer otherServer;
        const bool untrustedRedirect = mode == "untrusted-redirect";
        if (untrustedRedirect) QVERIFY2(otherServer.listen(), qPrintable(otherServer.errorString()));
        QTemporaryDir files;
        QVERIFY(files.isValid());

        const auto tag = QStringLiteral("v" WWMM_VERSION_STRING "-r2");
        const QByteArray base = "/releases/download/" + tag.toLatin1() + '/';
        const auto sumsPath = base + "SHA256SUMS.txt";
        const bool portable = mode.startsWith("portable");
        const bool noProof = mode == "portable-missing-proof";
        const auto asset = portable ? "WWMM-Remote-Portable.exe" : releaseInstaller;
        const auto packagePath = base + asset;
        const auto proofPath = base + "WWMM-Remote-Portable.update.json";
        if (portable && !noProof)
            server.responses[proofPath] = {"proof"};
        const QByteArray finalPath = "/objects/installer";
        const QByteArray package(768 * 1024, 'w');
        const auto checksum = QCryptographicHash::hash(package, QCryptographicHash::Sha256).toHex();
        const bool fallback = mode == "portable-fallback" || mode == "rate-limited" || mode == "invalid-json";
        const bool badSums = mode == "invalid-checksums";
        const bool needsSums = fallback || badSums || mode == "api-without-digest";
        if (fallback) {
            server.responses[releaseApiPath] = mode == "rate-limited"
                ? ReleaseHttpServer::Response{"rate limited", "403 Forbidden"}
                : ReleaseHttpServer::Response{"{"};
            server.responses["/releases/latest"] = {{}, "302 Found", "Location: /releases/tag/" + tag.toLatin1() + "\r\n"};
        } else {
            const auto root = server.origin().resolved(QUrl("/releases/"));
            auto json = releaseJson(root, tag, QString::fromLatin1(asset), package.size(),
                                          needsSums ? QByteArray{} : "sha256:" + checksum);
            if (portable) {
                auto assets = json["assets"].toArray();
                const auto setup = releaseJson(root, tag, "WWMM-Remote-Setup.exe", 1, {});
                assets.prepend(setup["assets"].toArray().first());
                json["assets"] = assets;
            }
            server.responses[releaseApiPath] = {QJsonDocument(json).toJson()};
        }
        if (needsSums)
            server.responses[sumsPath] = {(badSums ? QByteArray("invalid") : checksum) + "  " + asset + "\n"};
        const auto redirect = untrustedRedirect ? otherServer.origin().resolved(QUrl(finalPath)).toEncoded() : finalPath;
        server.responses[packagePath] = {"redirect", "302 Found", "Location: " + redirect + "\r\n"};
        auto payload = package;
        if (mode == "tampered") payload[payload.size() - 1] = 'x';
        server.responses[finalPath] = {payload, "200 OK", {}, true};
        const auto downloads = QDir(files.filePath("Downloads"));
        const QFileInfo installer{QString::fromLatin1(asset)};
        const auto baseName = installer.completeBaseName() + '-' + tag;
        const auto suffix = u'.' + installer.suffix();
        const auto firstName = baseName + suffix;
        if (mode == "api") {
            QVERIFY(QDir().mkpath(downloads.path()));
            QFile existing(downloads.filePath(firstName));
            QVERIFY(existing.open(QIODevice::WriteOnly));
            QCOMPARE(existing.write("existing"), 8);
        }

        QWidget window;
        QMenu menu;
        DesktopUpdate updater(menu, window, &window, DesktopUpdate::TestConfig{server.origin(), files.path(), portable});
        auto *action = menu.findChild<QAction *>("checkForUpdates");
        QVERIFY(action);
        QCOMPARE(action->text(), QStringLiteral("检查更新…"));
        action->trigger();
        updater.checkForUpdates();
        const auto confirmation = [&] { return visibleUpdateMessage(window, "updateReleaseDialog"); };
        QTRY_VERIFY_WITH_TIMEOUT(confirmation(), 3000);
        verifyFixedDialogSize(*confirmation(), 440);
        QCOMPARE(confirmation()->windowModality(), Qt::WindowModal);
        QCOMPARE(confirmation()->headerIcon(), UnifiedDialog::Icon::App);
        auto *icon = confirmation()->findChild<QWidget *>("dialogHeaderIcon");
        QVERIFY(icon && icon->isVisible() && !QIcon(":/icons/wwmm.png").pixmap(40).isNull());
        auto *download = confirmation()->findChild<QPushButton *>("downloadUpdate");
        auto *cancelRelease = confirmation()->findChild<QPushButton *>("messageCancelButton");
        QVERIFY(download && download->isDefault());
        QVERIFY(cancelRelease);
        QCOMPARE(download->text(), QStringLiteral("下载并更新"));
        QCOMPARE(cancelRelease->text(), QStringLiteral("取消"));
        auto *badge = confirmation()->findChild<QLabel *>("dialogHeaderBadge");
        QVERIFY(badge && badge->isVisible());
        QCOMPARE(badge->text(), tag);
        QVERIFY(confirmation()->text().contains(QStringLiteral("当前版本：v" WWMM_VERSION_STRING)));
        if (!fallback) {
            QVERIFY(confirmation()->text().contains(QStringLiteral("安装包大小")));
            QVERIFY(confirmation()->text().contains(QStringLiteral("修复连接问题。")));
            QVERIFY(!confirmation()->text().contains("**"));
        }
        const auto buttons = confirmation()->findChildren<QPushButton *>();
        QCOMPARE(buttons.size(), 3);
        const auto page = std::find_if(buttons.cbegin(), buttons.cend(), [](const auto *button) {
            return button->text() == QStringLiteral("打开发布页");
        });
        QVERIFY(page != buttons.cend());
        verifySecondaryDialogButton(**page);
        const auto headers = server.requests.first().toLower();
        QVERIFY(headers.contains("\r\nuser-agent: wwmm-remote/" WWMM_VERSION_STRING "\r\n"));
        QVERIFY(headers.contains("\r\naccept: application/vnd.github+json\r\n"));
        download->click();

        QPointer<ProgressDialog> progress(window.findChild<ProgressDialog *>("updateProgressDialog"));
        QVERIFY(progress && progress->isVisible() && !progress->isModal());
        QCOMPARE(progress->size(), QSize(400, 226));
        QCOMPARE(progress->minimumSize(), progress->maximumSize());
        QCOMPARE(progress->value(), 0);
        QCOMPARE(progress->maximum(), (needsSums || portable) ? 0 : 100);
        QVERIFY(progress->statusText().contains((needsSums || portable) ? "SHA-256" : "下载安装包"));
        QSignalSpy canceled(progress, &ProgressDialog::canceled);
        const bool cancelDownload = mode.startsWith("cancel");
        QList<QByteArray> expectedPaths{releaseApiPath};
        if (fallback) expectedPaths.append("/releases/latest");
        if (needsSums) expectedPaths.append(sumsPath);
        if (portable) expectedPaths.append(proofPath);
        if (!badSums && !noProof) expectedPaths.append(packagePath);
        if (!untrustedRedirect && !badSums && !noProof) {
            expectedPaths.append(finalPath);
            QTRY_VERIFY_WITH_TIMEOUT(progress && progress->value() == 50, 3000);
            QCOMPARE(progress->size(), QSize(400, 226));
            QCOMPARE(progress->minimumSize(), progress->maximumSize());
            auto *percent = progress->findChild<QLabel *>("updateProgressPercent");
            QVERIFY(percent && percent->isVisible());
            QCOMPARE(percent->text(), QStringLiteral("50%"));
            QVERIFY(progress->detailText().contains(QStringLiteral("MB / ")));
            QCOMPARE(downloads.entryList(QDir::Files), mode == "api" ? QStringList{firstName} : QStringList{});
            if (cancelDownload) {
                if (mode == "cancel-escape") {
                    QTest::keyClick(progress, Qt::Key_Escape);
                } else if (mode == "cancel-close") {
                    QCloseEvent event;
                    QSpontaneKeyEvent::setSpontaneous(&event);
                    qApp->notify(progress, &event);
                    QVERIFY(event.isAccepted());
                } else {
                    auto *cancel = progress->findChild<QPushButton *>("cancelUpdateDownload");
                    QVERIFY(cancel && cancel->text() == QStringLiteral("取消"));
                    cancel->click();
                }
                QTRY_VERIFY(!progress);
            } else {
                server.finishStream();
            }
        }

        const auto error = [&] { return visibleUpdateMessage(window, "updateErrorDialog"); };
        const auto saved = [&] { return visibleUpdateMessage(window, "updateSavedDialog"); };
        if (mode == "tampered" || untrustedRedirect || badSums || noProof) {
            QTRY_VERIFY_WITH_TIMEOUT(error(), 3000);
            verifyFixedDialogSize(*error(), 400);
            QCOMPARE(error()->headerIcon(), UnifiedDialog::Icon::Error);
            const auto detail = noProof ? QStringLiteral("无法检查更新")
                : mode == "tampered" ? QStringLiteral("SHA-256 校验失败")
                : untrustedRedirect ? QStringLiteral("重定向地址不受信任") : QStringLiteral("缺少有效的安装包摘要");
            QVERIFY(error()->text().contains(detail));
            auto *ok = error()->findChild<QPushButton *>("messageAcceptButton");
            QVERIFY(ok);
            ok->click();
            QVERIFY(downloads.entryList(QDir::Files).isEmpty());
        } else if (cancelDownload) {
            QVERIFY(!error() && !saved());
            QVERIFY(downloads.entryList(QDir::Files).isEmpty());
        } else {
            QTRY_VERIFY_WITH_TIMEOUT(saved(), 3000);
            verifyFixedDialogSize(*saved(), 400);
            QCOMPARE(saved()->headerIcon(), UnifiedDialog::Icon::Success);
            const auto name = mode == "api" ? baseName + " (1)" + suffix : firstName;
            QFile output(downloads.filePath(name));
            QVERIFY(output.open(QIODevice::ReadOnly));
            QCOMPARE(output.readAll(), package);
            if (mode == "api") {
                QFile existing(downloads.filePath(firstName));
                QVERIFY(existing.open(QIODevice::ReadOnly));
                QCOMPARE(existing.readAll(), QByteArray("existing"));
            }
            QCOMPARE(saved()->text(), QDir::toNativeSeparators(downloads.filePath(name)));
            auto *subtitle = saved()->findChild<QLabel *>("dialogHeaderSubtitle");
            QVERIFY(subtitle && subtitle->text().contains(QStringLiteral("已通过 SHA-256 校验")));
            auto *open = saved()->findChild<QPushButton *>("messageAcceptButton");
            QVERIFY(open && open->text() == QStringLiteral("立即打开安装包"));
            auto *cancel = saved()->findChild<QPushButton *>("messageCancelButton");
            QVERIFY(cancel && cancel->text() == QStringLiteral("取消"));
            QTest::keyClick(saved(), Qt::Key_Escape);
            QVERIFY(!saved());
        }
        QCOMPARE(canceled.size(), cancelDownload ? 1 : 0);
        QCOMPARE(server.paths, expectedPaths);
        QVERIFY(otherServer.paths.isEmpty());
        QVERIFY(QDir(files.filePath("updates")).entryList(QDir::Dirs | QDir::NoDotAndDotDot).isEmpty());
        QVERIFY(action->isEnabled());
        QCOMPARE(action->text(), QStringLiteral("检查更新…"));
    }

    void updateProgressDialogKeepsFixedSize()
    {
        ProgressDialog dialog(nullptr, QStringLiteral("12345.67890.12345-r1234567890"));
        dialog.show();
        auto *percent = dialog.findChild<QLabel *>("updateProgressPercent");
        auto *bar = dialog.findChild<QProgressBar *>();
        QVERIFY(percent && percent->isVisible() && bar && bar->isVisible());
        const auto verifySize = [&] {
            QCOMPARE(dialog.size(), QSize(400, 226));
            QCOMPARE(dialog.minimumSize(), QSize(400, 226));
            QCOMPARE(dialog.minimumSize(), dialog.maximumSize());
        };
        verifySize();
        QCOMPARE(dialog.headerIcon(), UnifiedDialog::Icon::Download);
        QCOMPARE(dialog.maximum(), 0);
        QCOMPARE(dialog.value(), 0);
        QCOMPARE(dialog.statusText(), QStringLiteral("正在获取 SHA-256 校验清单…"));
        QCOMPARE(dialog.detailText(), QStringLiteral("正在连接 GitHub 发布校验清单…"));
        QCOMPARE(percent->text(), QStringLiteral("校验中"));
        QCOMPARE(percent->font().weight(), QFont::DemiBold);
        QCOMPARE(bar->height(), 8);

        const QStringList details{QStringLiteral("已下载 0.0 MB"),
                                  QStringLiteral("已下载 99999.9 MB / 999999999.9 MB ").repeated(20)};
        for (const int value : {0, 50, 100}) {
            for (const auto &detail : details) {
                dialog.setDownloadProgress(detail, value);
                QCoreApplication::processEvents();
                verifySize();
                QCOMPARE(dialog.maximum(), 100);
                QCOMPARE(dialog.value(), value);
                QCOMPARE(dialog.detailText(), detail);
                QCOMPARE(percent->text(), QStringLiteral("%1%").arg(value));
            }
        }
        QCOMPARE(dialog.statusText(), QStringLiteral("正在下载安装包…"));
        dialog.setDownloadProgress(details.last());
        QCoreApplication::processEvents();
        QCOMPARE(dialog.maximum(), 0);
        QCOMPARE(percent->text(), QStringLiteral("下载中"));
        verifySize();
    }

    void progressDialogCancelSources_data()
    {
        QTest::addColumn<QString>("trigger");
        QTest::addColumn<int>("expected");
        QTest::newRow("button") << QStringLiteral("取消按钮") << 1;
        QTest::newRow("escape") << QStringLiteral("Esc") << 1;
        QTest::newRow("window-close") << QStringLiteral("标题栏") << 1;
        QTest::newRow("programmatic-close") << QStringLiteral("close") << 0;
        QTest::newRow("accept") << QStringLiteral("accept") << 0;
    }

    void progressDialogCancelSources()
    {
        QFETCH(QString, trigger);
        QFETCH(int, expected);
        ProgressDialog dialog(nullptr, QStringLiteral(WWMM_VERSION_STRING));
        dialog.show();
        QSignalSpy canceled(&dialog, &ProgressDialog::canceled);
        if (trigger == "取消按钮") {
            auto *cancel = dialog.findChild<QPushButton *>("cancelUpdateDownload");
            QVERIFY(cancel);
            QTest::mouseClick(cancel, Qt::LeftButton);
        } else if (trigger == "Esc") {
            QTest::keyClick(&dialog, Qt::Key_Escape);
        } else if (trigger == "标题栏") {
            QCloseEvent event;
            QSpontaneKeyEvent::setSpontaneous(&event);
            qApp->notify(&dialog, &event);
            QVERIFY(event.isAccepted());
        } else if (trigger == "close") {
            QVERIFY(dialog.close());
        } else {
            dialog.accept();
        }
        QVERIFY(!dialog.isVisible());
        QCOMPARE(canceled.size(), expected);
    }

    void releaseMessageKeepsFixedSize()
    {
        const auto notes = QStringLiteral("修复连接问题并调整设备发现。\n").repeated(30).trimmed();
        MessageDialog dialog(nullptr, QStringLiteral("发现新版本"), notes, UnifiedDialog::Icon::App,
                             UnifiedDialog::Width::Standard, {}, QStringLiteral("v2.7.5"));
        auto *page = dialog.addFooterButton(QStringLiteral("打开发布页"), UnifiedDialog::ButtonRole::Secondary,
                                            UnifiedDialog::Side::Left);
        dialog.addCancelButton(QStringLiteral("取消"));
        auto *download = dialog.addAcceptButton(QStringLiteral("下载并更新"));
        dialog.open();
        verifyFixedDialogSize(dialog, 440);
        verifySecondaryDialogButton(*page);
        QCOMPARE(download->font().pixelSize(), 13);
        QCOMPARE(download->font().weight(), QFont::DemiBold);
        QCOMPARE(dialog.text(), notes);
        auto *body = dialog.findChild<QTextEdit *>("dialogMessageText");
        QVERIFY(body && body->isVisible());
        QTRY_VERIFY(body->verticalScrollBar()->maximum() > 0);

        const auto size = dialog.size();
        dialog.resize(size.width(), size.height() + 100);
        QCOMPARE(dialog.size(), size);
    }

    void unifiedDialogFollowsTheme()
    {
        auto *hints = QGuiApplication::styleHints();
        const auto scheme = hints->colorScheme();
        const auto original = QApplication::palette();
        const auto restore = qScopeGuard([&] {
            if (scheme != Qt::ColorScheme::Unknown)
                hints->unsetColorScheme();
            QApplication::setPalette(original);
        });
        auto light = original, dark = original;
        light.setColor(QPalette::Window, QColor("#ECEEF2"));
        dark.setColor(QPalette::Window, QColor("#1E222A"));
        if (scheme != Qt::ColorScheme::Unknown) {
            hints->setColorScheme(Qt::ColorScheme::Light);
            if (hints->colorScheme() != Qt::ColorScheme::Light)
                QSKIP("当前窗口平台不支持测试时覆盖系统主题");
        }
        QApplication::setPalette(light);
        ProgressDialog dialog(nullptr, QStringLiteral(WWMM_VERSION_STRING));
        dialog.setDownloadProgress(QStringLiteral("已下载 1.0 MB / 2.0 MB"), 50);
        dialog.show();
        auto *icon = dialog.findChild<QWidget *>("dialogHeaderIcon");
        auto *bar = dialog.findChild<QProgressBar *>();
        auto *subtitle = dialog.findChild<QLabel *>("dialogHeaderSubtitle");
        auto *status = dialog.findChild<QLabel *>("updateProgressStatus");
        auto *detail = dialog.findChild<QLabel *>("updateProgressDetail");
        auto *percent = dialog.findChild<QLabel *>("updateProgressPercent");
        QVERIFY(icon && bar && subtitle && status && detail && percent);
        // 用实心字形抽样，避免细笔画的抗锯齿影响前景色断言。
        for (auto *label : {subtitle, status, detail, percent})
            label->setText(QStringLiteral("██"));
        const auto overrideTextPalette = [subtitle, status, detail] {
            for (auto *label : {subtitle, status, detail}) {
                auto palette = label->palette();
                palette.setColor(QPalette::WindowText, QColor("#FF00FF"));
                label->setPalette(palette);
            }
        };
        overrideTextPalette();
        const auto sample = [](QWidget &widget, const QPoint &point) {
            const auto image = widget.grab().toImage();
            return image.pixelColor((QPointF(point) * image.devicePixelRatio()).toPoint());
        };
        const auto hasColor = [](QWidget &widget, const QColor &color) {
            const auto image = widget.grab().toImage().convertToFormat(QImage::Format_RGB32);
            for (int y = 0; y < image.height(); ++y) {
                const auto *pixels = reinterpret_cast<const QRgb *>(image.constScanLine(y));
                if (std::find(pixels, pixels + image.width(), color.rgb()) != pixels + image.width())
                    return true;
            }
            return false;
        };
        QCOMPARE(sample(dialog, {3, 3}), QColor("#EFF3F9"));
        QCOMPARE(sample(*icon, {10, 10}), QColor("#E4EFFF"));
        QCOMPARE(sample(*bar, {20, 4}), QColor("#205BCD"));
        QCOMPARE(sample(*bar, {bar->width() - 20, 4}), QColor("#DFE7F3"));
        QVERIFY(hasColor(*subtitle, QColor("#4E6079")));
        QVERIFY(hasColor(*status, QColor("#182842")));
        QVERIFY(hasColor(*detail, QColor("#4E6079")));
        QVERIFY(hasColor(*percent, QColor("#205BCD")));
        if (scheme == Qt::ColorScheme::Unknown) {
            QApplication::setPalette(dark);
        } else {
            hints->setColorScheme(Qt::ColorScheme::Dark);
            if (hints->colorScheme() != Qt::ColorScheme::Dark)
                QSKIP("当前窗口平台不支持测试时覆盖系统主题");
        }
        QTRY_COMPARE(sample(dialog, {3, 3}), QColor("#141E2F"));
        QCOMPARE(sample(*icon, {10, 10}), QColor("#293F62"));
        QCOMPARE(sample(*bar, {20, 4}), QColor("#74ABFF"));
        QCOMPARE(sample(*bar, {bar->width() - 20, 4}), QColor("#32425A"));
        overrideTextPalette();
        QVERIFY(hasColor(*subtitle, QColor("#B3C2D8")));
        QVERIFY(hasColor(*status, QColor("#EAF1FC")));
        QVERIFY(hasColor(*detail, QColor("#B3C2D8")));
        QVERIFY(hasColor(*percent, QColor("#96C4FF")));
        QCOMPARE(dialog.size(), QSize(400, 226));
        if (scheme == Qt::ColorScheme::Unknown)
            dialog.setPalette(light);
        else
            hints->setColorScheme(Qt::ColorScheme::Light);
        QTRY_COMPARE(sample(dialog, {3, 3}), QColor("#EFF3F9"));
    }

    void alreadyCurrentRelease()
    {
        ReleaseHttpServer server;
        QVERIFY2(server.listen(), qPrintable(server.errorString()));
        QTemporaryDir files;
        QVERIFY(files.isValid());
        const auto releases = server.origin().resolved(QUrl("/releases/"));
        const auto json = releaseJson(releases, QStringLiteral("v" WWMM_VERSION_STRING),
                                      QString::fromLatin1(releaseInstaller), 1, {});
        server.responses[releaseApiPath] = {QJsonDocument(json).toJson()};
        QWidget window;
        QMenu menu;
        DesktopUpdate updater(menu, window, &window, DesktopUpdate::TestConfig{server.origin(), files.path()});
        QString notice;
        Qt::WindowModality modality = Qt::NonModal;
        UnifiedDialog::Icon icon = UnifiedDialog::Icon::None;
        int width = 0;
        bool wasActive = false, enterClosed = false;
        QTimer dismissNotice;
        connect(&dismissNotice, &QTimer::timeout, &window, [&] {
            if (auto *dialog = visibleUpdateMessage(window, "updateCurrentDialog")) {
                notice = dialog->text();
                modality = dialog->windowModality();
                icon = dialog->headerIcon();
                width = dialog->width();
                wasActive = QApplication::activeModalWidget() == dialog;
                verifyFixedDialogSize(*dialog, 400);
                dismissNotice.stop();
                QPointer<MessageDialog> noticeDialog(dialog);
                QTest::keyClick(dialog, Qt::Key_Return);
                enterClosed = !noticeDialog || !noticeDialog->isVisible();
                if (!enterClosed)
                    noticeDialog->reject();
            }
        });
        dismissNotice.start(10);
        updater.checkForUpdates();
        QTRY_VERIFY_WITH_TIMEOUT(!notice.isEmpty(), 3000);
        QCOMPARE(notice, QStringLiteral("当前已是最新版本（WWMM Remote v" WWMM_VERSION_STRING "）。"));
        QCOMPARE(modality, Qt::ApplicationModal);
        QCOMPARE(icon, UnifiedDialog::Icon::Info);
        QCOMPARE(width, 400);
        QVERIFY(wasActive && enterClosed);
        QCOMPARE(server.paths, QList<QByteArray>{releaseApiPath});
        QVERIFY(menu.findChild<QAction *>("checkForUpdates")->isEnabled());
    }

    void macDynamicDockPolicy()
    {
        QFile plist(QFINDTESTDATA("platform/macos/Info.plist.in"));
        QVERIFY2(plist.open(QIODevice::ReadOnly), qPrintable(plist.errorString()));
        QVERIFY(plist.readAll().contains("<key>LSUIElement</key><true/>"));

        QTRY_VERIFY(!hasVisibleAppWindow());
        QVERIFY(shouldShowDevicesOnActivate());
        QWidget window;
        window.show();
        QTRY_VERIFY(hasVisibleAppWindow());
        QVERIFY(!shouldShowDevicesOnActivate());
        window.showMinimized();
        QTRY_VERIFY(window.isMinimized());
        QVERIFY(hasVisibleAppWindow());
        window.hide();
        QTRY_VERIFY(!hasVisibleAppWindow());

        QWidget tool(nullptr, Qt::Tool);
        tool.show();
        QTRY_VERIFY(tool.isVisible());
        QVERIFY(!hasVisibleAppWindow());
        QVERIFY(shouldShowDevicesOnActivate());

        QDialog dialog;
        dialog.show();
        QTRY_VERIFY(hasVisibleAppWindow());
        QVERIFY(dialog.close());
        QTRY_VERIFY(!hasVisibleAppWindow());
    }

    void quitShortcutFollowsActiveWindow()
    {
        QWidget controlCenter;
        QWidget controlChild(&controlCenter);
        QDialog settings(&controlCenter);
        DesktopViewer viewer;
        QWidget videoChild(&viewer);
        QDialog viewerDialog(&viewer);

        QVERIFY(shouldAllowQuitShortcut(nullptr));
        QVERIFY(shouldAllowQuitShortcut(&controlCenter));
        QVERIFY(shouldAllowQuitShortcut(&controlChild));
        QVERIFY(shouldAllowQuitShortcut(&settings));
        QVERIFY(shouldAllowQuitShortcut(&viewerDialog));
        QVERIFY(!shouldAllowQuitShortcut(&viewer));
        QVERIFY(!shouldAllowQuitShortcut(&videoChild));
    }

    void deviceVersionAndAbout()
    {
        Node node("版本测试");
        QString error;
        QVERIFY2(node.store.open(error), qPrintable(error));
        Discovery discovery(node.probe, node.store.publicKey(), node.name, [](QObject *p) { return new FakeDns(p); });
        QWidget window;
        QVBoxLayout layout(&window);
        DevicesPanel panel(node.probe, discovery, node.pairing, node.store, &window);
        layout.addWidget(&panel);
        window.show();

        const auto version = QStringLiteral(WWMM_VERSION_STRING);
        const auto architecture = QSysInfo::buildCpuArchitecture();
        QVERIFY(!panel.findChild<QLabel *>("appVersionBadge"));
        for (auto *button : panel.findChildren<QPushButton *>())
            QVERIFY(button->text() != QStringLiteral("本机"));
        auto *settingsMenu = panel.settingsMenu();
        auto *aboutMenu = panel.aboutMenu();
        QCOMPARE(settingsMenu, panel.findChild<QMenu *>("settingsMenu"));
        QCOMPARE(aboutMenu, panel.findChild<QMenu *>("aboutMenu"));
        QCOMPARE(settingsMenu->parentWidget(), &panel);
        QCOMPARE(aboutMenu->parentWidget(), &panel);
        QCOMPARE(settingsMenu->title(), QStringLiteral("设置"));
        QCOMPARE(aboutMenu->title(), QStringLiteral("关于"));
        QVERIFY(settingsMenu->toolTipsVisible());
        const auto *settingsButton = panel.findChild<QPushButton *>("settingsMenuButton");
        const auto *aboutButton = panel.findChild<QPushButton *>("aboutMenuButton");
        QVERIFY(settingsButton && settingsButton->isVisible());
        QCOMPARE(settingsButton->text(), QStringLiteral("设置"));
        QVERIFY(!settingsButton->menu());
        QVERIFY(!aboutButton);
        QStringList expectedSettings{
            localDeviceName(), "允许局域网发现本机", "允许跨网段和虚拟组网连接", {},
            "登录账号…", "按地址配对…", "开机自动启动", "自动连接上次的设备",
            "连接时自动开启剪贴板同步", "虚拟显示器",
        };
#ifdef Q_OS_WIN
        expectedSettings.append(QStringLiteral("自动映射 Mac 按键关系"));
        QVERIFY(settingsMenu->findChild<QAction *>("autoMapMacKeys"));
#endif
        expectedSettings.append({{}, "是否显示本机鼠标", "是否显示远程鼠标", "动态同步远端光标",
                                 "始终透传物理按键", "按照自然滚动方向", {}, "权限检查…", "连接检测…"});
        // 菜单也可以引用由桌面控制组件持有的共享动作。
        auto *naturalScroll = settingsMenu->findChild<QAction *>("naturalScrollDirection");
        if (!naturalScroll)
            naturalScroll = panel.findChild<QAction *>("naturalScrollDirection");
        QVERIFY(naturalScroll && naturalScroll->isCheckable());
        QVERIFY(settingsMenu->actions().contains(naturalScroll));
        QStringList actualSettings;
        for (const auto *action : settingsMenu->actions())
            actualSettings << action->text();
        QCOMPARE(actualSettings, expectedSettings);
        QVERIFY(!settingsMenu->actions().first()->isEnabled());
        auto *discoveryToggle = settingsMenu->actions().at(1);
        QVERIFY(discoveryToggle->isCheckable() && discoveryToggle->isChecked() == node.probe.receiving());
        for (const auto *name : {"privateRoutedSetting", "autoStartSetting", "autoConnectSetting", "autoClipboardSetting"}) {
            auto *action = settingsMenu->findChild<QAction *>(name);
            QVERIFY(action && action->isCheckable());
        }
        QVERIFY(settingsMenu->findChild<QAction *>("internetSettings"));
        QVERIFY(settingsMenu->actions().at(expectedSettings.indexOf("虚拟显示器"))->menu());
        QVERIFY(settingsMenu->findChild<QAction *>("openPermissions"));
        QVERIFY(settingsMenu->findChild<QAction *>("openDiagnosticsAction"));
        QList<const QMenu *> menus{settingsMenu, aboutMenu};
        while (!menus.isEmpty()) {
            const auto *menu = menus.takeLast();
            QCOMPARE(menu->menuAction()->menuRole(), QAction::NoRole);
            for (const auto *action : menu->actions()) {
                QCOMPARE(action->menuRole(), QAction::NoRole);
                if (action->menu())
                    menus.append(action->menu());
            }
        }

        auto *localVersion = aboutMenu->findChild<QAction *>("localMenuVersion");
        QVERIFY(localVersion && !localVersion->isEnabled());
        QCOMPARE(localVersion->text(), QStringLiteral("当前版本：v%1 (%2)").arg(version, architecture));

        auto *about = aboutMenu->findChild<QAction *>("openAboutDialog");
        QVERIFY(about && about->isEnabled());
        QCOMPARE(about->text(), QStringLiteral("关于 WWMM Remote…"));
        auto *localCheck = aboutMenu->findChild<QAction *>("localMenuCheckUpdate");
        QVERIFY(localCheck);
        QCOMPARE(localCheck->text(), QStringLiteral("检查更新…"));
        QCOMPARE(aboutMenu->actions(), (QList<QAction *>{localVersion, localCheck, about}));
        localCheck->trigger();
        QVERIFY(!triggerCheckForUpdates(&panel));

        about->trigger();
        QPointer<UnifiedDialog> dialog(panel.findChild<UnifiedDialog *>("aboutDialog"));
        QVERIFY(dialog && dialog->isVisible() && !dialog->isModal());
        verifyFixedDialogSize(*dialog, 440);
        const auto size = dialog->size();
        about->trigger();
        QCOMPARE(panel.findChildren<UnifiedDialog *>("aboutDialog"), QList<UnifiedDialog *>{dialog.data()});

        auto *info = dialog->findChild<QWidget *>("aboutVersionInfo");
        QVERIFY(info && info->isVisible());
        auto *versionLabel = info->findChild<QLabel *>("aboutVersion");
        auto *cpuLabel = info->findChild<QLabel *>("aboutArchitecture");
        auto *osLabel = info->findChild<QLabel *>("aboutOperatingSystem");
        auto *licenseLabel = info->findChild<QLabel *>("aboutLicense");
        QVERIFY(versionLabel && cpuLabel && osLabel && licenseLabel);
        QVERIFY(versionLabel->isVisible() && cpuLabel->isVisible() && osLabel->isVisible() && licenseLabel->isVisible());
        auto versionInfo = QStringLiteral("v%1").arg(version);
        if constexpr (WWMM_BUILD_NUMBER > 0)
            versionInfo += QStringLiteral("（构建 %1）").arg(WWMM_BUILD_NUMBER);
        QCOMPARE(versionLabel->text(), versionInfo);
        QCOMPARE(cpuLabel->text(), architecture);
        QCOMPARE(osLabel->text(), QSysInfo::prettyProductName());
        QCOMPARE(licenseLabel->text(), QStringLiteral("MITNC-1.0"));
        for (auto *value : {versionLabel, cpuLabel, osLabel, licenseLabel})
            QCOMPARE(value->alignment(), Qt::AlignRight | Qt::AlignVCenter);
        for (auto *value : {versionLabel, cpuLabel})
            QCOMPARE(value->fontMetrics().horizontalAdvance(u'i'), value->fontMetrics().horizontalAdvance(u'W'));

        auto *aboutMotto = dialog->findChild<QLabel *>("aboutMotto");
        QVERIFY(aboutMotto && aboutMotto->isVisible());
        QCOMPARE(aboutMotto->text(), QStringLiteral("知识属于全人类"));
        QVERIFY(aboutMotto->alignment() & Qt::AlignHCenter);
        QCOMPARE(aboutMotto->property("dialogText").toString(), QStringLiteral("muted"));

        auto *aboutCheck = dialog->findChild<QPushButton *>("aboutCheckUpdates");
        QVERIFY(aboutCheck && aboutCheck->isVisible());
        QCOMPARE(aboutCheck->text(), QStringLiteral("检查更新"));
        verifySecondaryDialogButton(*aboutCheck);
        aboutCheck->click();
        QVERIFY(!triggerCheckForUpdates(dialog));

        QMenu trayMenu;
        // 用拒绝的测试地址验证界面联动，点按时无需建立网络连接。
        DesktopUpdate updater(trayMenu, window, &window, DesktopUpdate::TestConfig{QUrl(), {}});
        const auto updateError = [&] { return visibleUpdateMessage(window, "updateErrorDialog"); };
        localCheck->trigger();
        QTRY_VERIFY(updateError());
        verifyFixedDialogSize(*updateError(), 400);
        QCOMPARE(updateError()->text(), QStringLiteral("更新地址不受信任。"));
        auto *ok = updateError()->findChild<QPushButton *>("messageAcceptButton");
        QVERIFY(ok);
        ok->click();
        aboutCheck->click();
        QTRY_VERIFY(updateError());
        QCOMPARE(updateError()->text(), QStringLiteral("更新地址不受信任。"));
        ok = updateError()->findChild<QPushButton *>("messageAcceptButton");
        QVERIFY(ok);
        ok->click();

        auto *copy = dialog->findChild<QPushButton *>("copyVersionInfo");
        QVERIFY(copy && copy->isVisible());
        verifySecondaryDialogButton(*copy);
        const auto copyText = copy->text();
        QTest::mouseClick(copy, Qt::LeftButton);
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("WWMM Remote\n版本：%1\nCPU 架构：%2\n操作系统：%3\n许可协议：MITNC-1.0")
                     .arg(versionInfo, architecture, QSysInfo::prettyProductName()));
        QCOMPARE(copy->text(), QStringLiteral("已复制"));
        QCoreApplication::processEvents();
        QCOMPARE(dialog->size(), size);
        QTRY_COMPARE(copy->text(), copyText);
        QCOMPARE(dialog->size(), size);

        auto *close = dialog->findChild<QPushButton *>("closeAboutDialog");
        QVERIFY(close && close->isVisible());
        QTest::mouseClick(copy, Qt::LeftButton);
        QTest::mouseClick(close, Qt::LeftButton);
        QTRY_VERIFY(dialog.isNull());
    }

#ifdef Q_OS_MACOS
    void macControlCenterMenus()
    {
        QTemporaryDir directory;
        MemoryVault vault;
        DeviceStore store(directory.path(), vault.io());
        LanProbe probe([] { return QList<LanAddress>{}; }, 0);
        QMenuBar menuBar;
        auto *appMenu = menuBar.addMenu(QStringLiteral("WWMM Remote"));
        appMenu->addAction(QStringLiteral("控制中心"))->setMenuRole(QAction::ApplicationSpecificRole);
        std::unique_ptr<QWidget> page(createDevicesPage(probe, store, &menuBar));
        QCOMPARE(menuBar.actions(), QList<QAction *>{appMenu->menuAction()});
        QTRY_VERIFY(page->findChild<DevicesPanel *>());
        auto *panel = page->findChild<DevicesPanel *>();
        QPointer<QAction> settings(panel->settingsMenu()->menuAction());
        QPointer<QAction> about(panel->aboutMenu()->menuAction());
        QCOMPARE(menuBar.actions(), (QList<QAction *>{appMenu->menuAction(), settings}));
        QCOMPARE(settings->text(), QStringLiteral("设置"));
        QCOMPARE(about->text(), QStringLiteral("关于"));
        page.reset();
        QVERIFY(settings.isNull() && about.isNull());
        QCOMPARE(menuBar.actions(), QList<QAction *>{appMenu->menuAction()});

        auto shortLivedMenuBar = std::make_unique<QMenuBar>();
        page.reset(createDevicesPage(probe, store, shortLivedMenuBar.get()));
        shortLivedMenuBar.reset();
        QTRY_VERIFY(page->findChild<DevicesPanel *>());
    }

    void macVirtualDisplayHiDPIMenu()
    {
        const IsolatedViewerSettings settings;
        QVERIFY(settings.isValid());
        Node node("控制中心");
        QString error;
        QVERIFY(node.store.open(error));
        Discovery discovery(node.probe, node.store.publicKey(), node.name, [](QObject *p) { return new FakeDns(p); });
        DevicesPanel panel(node.probe, discovery, node.pairing, node.store);
        auto *hiDPI = panel.settingsMenu()->findChild<QAction *>("virtualDisplayHiDPI");
        QVERIFY(hiDPI && hiDPI->isCheckable() && hiDPI->isVisible());
        QCOMPARE(hiDPI->text(), QStringLiteral("启用 HiDPI（Retina 清晰文字）"));
        QCOMPARE(hiDPI->menuRole(), QAction::NoRole);
        auto *menu = qobject_cast<QMenu *>(hiDPI->parent());
        QVERIFY(menu && menu->toolTipsVisible());
        auto *hint = menu->findChild<QAction *>("virtualDisplayHiDPIInfo");
        QVERIFY(hint && hint->isVisible() && !hint->isEnabled());
        const auto actions = menu->actions();
        const auto index = actions.indexOf(hiDPI);
        QVERIFY(index > 0);
        auto *resolution = actions.at(index - 1)->menu();
        QVERIFY(resolution);
        QCOMPARE(resolution->title(), QStringLiteral("虚拟屏分辨率"));
        const auto selectSize = [resolution](QSize size) {
            for (auto *action : resolution->actions()) {
                if (action->data().toSize() == size) {
                    action->trigger();
                    return true;
                }
            }
            return false;
        };

        emit menu->aboutToShow();
        QVERIFY(hiDPI->isEnabled() && !hiDPI->isChecked());
        QCOMPARE(hiDPI->toolTip(), QStringLiteral("当前将创建 3840 × 2160 (2×) Retina 虚拟屏"));
        QCOMPARE(hint->text(), hiDPI->toolTip());
        hiDPI->trigger();
        QVERIFY(hiDPI->isChecked() && virtualDisplayHiDPI());
        QVERIFY(QSettings().value("desktop/virtualDisplayHiDPI").toBool());
        QVERIFY(selectSize({1920, 1200}));
        QCOMPARE(virtualDisplayPreferredSize(), QSize(1920, 1200));
        QVERIFY(hiDPI->isEnabled() && hiDPI->isChecked());
        QCOMPARE(hiDPI->toolTip(), QStringLiteral("当前将创建 3840 × 2400 (2×) Retina 虚拟屏"));
        QCOMPARE(hint->text(), hiDPI->toolTip());
        QVERIFY(selectSize({1600, 1200}));
        QCOMPARE(virtualDisplayPreferredSize(), QSize(1600, 1200));
        QVERIFY(hiDPI->isEnabled() && hiDPI->isChecked());
        QCOMPARE(hiDPI->toolTip(), QStringLiteral("当前将创建 3200 × 2400 (2×) Retina 虚拟屏"));
        QCOMPARE(hint->text(), hiDPI->toolTip());
        for (const auto size : {QSize(2560, 1440), QSize(3840, 2160), QSize(3840, 2400),
                                QSize(2048, 1536), QSize(2752, 2064), QSize(3200, 2400)}) {
            QVERIFY(selectSize(size));
            QCOMPARE(virtualDisplayPreferredSize(), size);
            QVERIFY(hiDPI->isVisible() && !hiDPI->isEnabled() && hiDPI->isChecked());
            QCOMPARE(hiDPI->toolTip(), QStringLiteral("仅支持 ≤ 1920 × 1200 的分辨率（当前自动使用 1×）"));
            QCOMPARE(hint->text(), hiDPI->toolTip());
            QVERIFY(virtualDisplayHiDPI());
        }
        QVERIFY(selectSize({1680, 1050}));
        QVERIFY(hiDPI->isEnabled() && hiDPI->isChecked());
        QCOMPARE(hiDPI->toolTip(), QStringLiteral("当前将创建 3360 × 2100 (2×) Retina 虚拟屏"));
        QCOMPARE(hint->text(), hiDPI->toolTip());

        setVirtualDisplayHiDPI(false);
        emit menu->aboutToShow();
        QVERIFY(hiDPI->isEnabled() && !hiDPI->isChecked());
    }
#endif

    void controlCenterViewMode()
    {
        const IsolatedViewerSettings settings;
        QVERIFY(settings.isValid());
        constexpr auto key = "ui/controlCenterViewMode";
        Node node("控制中心"), first("设备甲"), second("设备乙");
        QString error;
        QVERIFY(node.store.open(error) && first.store.open(error) && second.store.open(error));
        QVERIFY(node.store.remember(first.store.publicKey(), first.name, error));
        QVERIFY(node.store.remember(second.store.publicKey(), second.name, error));
        Discovery discovery(node.probe, node.store.publicKey(), node.name, [](QObject *p) { return new FakeDns(p); });
        {
            DevicesPanel panel(node.probe, discovery, node.pairing, node.store);
            panel.resize(560, 380);
            panel.show();
            auto *devices = panel.findChild<QListWidget *>("deviceList");
            auto *cards = panel.findChild<QPushButton *>("cardViewButton");
            auto *list = panel.findChild<QPushButton *>("listViewButton");
            QVERIFY(devices && cards && list && devices->hasMouseTracking());
            QVERIFY(cards->isChecked() && !list->isChecked());
            QCOMPARE(devices->count(), 2);
            const auto rowHeight = [&] { return devices->visualItemRect(devices->item(0)).height(); };
            QVERIFY(rowHeight() >= 86 && rowHeight() <= 96);
            auto *selected = devices->item(1);
            devices->setCurrentItem(selected);
            QTest::mouseClick(list, Qt::LeftButton);
            QVERIFY(!cards->isChecked() && list->isChecked());
            QCOMPARE(QSettings().value(key).toString(), QStringLiteral("list"));
            QTRY_VERIFY(rowHeight() >= 44 && rowHeight() <= 54);
            QCOMPARE(devices->currentItem(), selected);
            panel.resize(420, 260);
            QTRY_COMPARE(devices->visualItemRect(devices->item(0)).width(), devices->viewport()->width());
            QTest::keyClick(devices, Qt::Key_Up);
            QCOMPARE(devices->currentRow(), 0);
        }
        {
            DevicesPanel panel(node.probe, discovery, node.pairing, node.store);
            auto *cards = panel.findChild<QPushButton *>("cardViewButton");
            auto *list = panel.findChild<QPushButton *>("listViewButton");
            QVERIFY(cards && list && !cards->isChecked() && list->isChecked());
            cards->click();
            QVERIFY(cards->isChecked() && !list->isChecked());
            QCOMPARE(QSettings().value(key).toString(), QStringLiteral("card"));
        }
        DevicesPanel panel(node.probe, discovery, node.pairing, node.store);
        QVERIFY(panel.findChild<QPushButton *>("cardViewButton")->isChecked());
    }

    void devicesAutoStartSetting()
    {
        const IsolatedViewerSettings settings;
        QVERIFY(settings.isValid());
        Node node("自启动测试");
        QString error;
        QVERIFY2(node.store.open(error), qPrintable(error));
        Discovery discovery(node.probe, node.store.publicKey(), node.name, [](QObject *p) { return new FakeDns(p); });
        DevicesPanel panel(node.probe, discovery, node.pairing, node.store);
        auto *autoConnect = panel.findChild<QAction *>("autoConnectSetting");
        QVERIFY(autoConnect && autoConnect->isCheckable());
        QVERIFY(!autoConnect->isChecked());
        auto *autoStart = panel.findChild<QAction *>("autoStartSetting");
        QVERIFY(autoStart && autoStart->isCheckable());
        QCOMPARE(autoStart->text(), QStringLiteral("开机自动启动"));
        QCOMPARE(autoStart->toolTip(), QStringLiteral("登录系统后自动在后台启动 WWMM Remote"));
        auto *menu = qobject_cast<QMenu *>(autoStart->parent());
        QVERIFY(menu && menu->title() == QStringLiteral("设置"));
        const auto enabled = isAutoStartEnabled();
        QCOMPARE(autoStart->isChecked(), enabled);
        {
            const QSignalBlocker block(autoStart);
            autoStart->setChecked(!enabled);
        }
        QSignalSpy toggled(autoStart, &QAction::toggled);
        emit menu->aboutToShow();
        QCOMPARE(autoStart->isChecked(), enabled);
        QCOMPARE(toggled.size(), 0);
    }

    void privateRoutedSettingSync()
    {
        const IsolatedViewerSettings settings;
        QVERIFY(settings.isValid());
        QSettings().setValue(QStringLiteral("network/allowPrivateRouted"), false);
        Node node("网络范围");
        QString error;
        QVERIFY(node.store.open(error));
        node.probe.setScope(NetworkScope::PrivateRouted);
        Discovery discovery(node.probe, node.store.publicKey(), node.name, [](QObject *p) { return new FakeDns(p); });
        DevicesPanel panel(node.probe, discovery, node.pairing, node.store);
        auto *scope = panel.settingsMenu()->findChild<QAction *>("privateRoutedSetting");
        QVERIFY(scope && scope->isCheckable() && scope->isChecked());
        QCOMPARE(scope->menuRole(), QAction::NoRole);
        QCOMPARE(node.probe.scope(), NetworkScope::PrivateRouted);
        QSignalSpy changes(&node.probe, &LanProbe::scopeChanged), toggles(scope, &QAction::toggled);
        scope->trigger();
        QCOMPARE(node.probe.scope(), NetworkScope::DirectLinkOnly);
        QVERIFY(!scope->isChecked());
        node.probe.setScope(NetworkScope::PrivateRouted);
        QVERIFY(scope->isChecked());
        QCOMPARE(changes.size(), 2);
        QCOMPARE(toggles.size(), 1);
    }

    void pairOfferEndpoints()
    {
        const IsolatedViewerSettings settings;
        QVERIFY(settings.isValid());
        Node node("本机地址");
        QVERIFY(node.open());
        auto tunnel = node.links.first();
        tunnel.interfaceName = "et_0";
        tunnel.medium = LanMedium::Tunnel;
        tunnel.pointToPoint = true;
        node.links.append(tunnel);
        node.probe.refresh();
        Discovery discovery(node.probe, node.store.publicKey(), node.name, [](QObject *p) { return new FakeDns(p); });
        DevicesPanel panel(node.probe, discovery, node.pairing, node.store);
        panel.show();
        auto *offer = panel.findChild<QAction *>("offerCodeAction");
        auto *addresses = panel.findChild<QComboBox *>("localPairEndpoints");
        auto *copy = panel.findChild<QPushButton *>("copyPairEndpoint");
        QVERIFY(offer && addresses && copy && offer->isEnabled());
        QCOMPARE(addresses->currentIndex(), 0);
        node.probe.setScope(NetworkScope::PrivateRouted);
        const auto endpoints = node.probe.endpoints();
        QCOMPARE(endpoints.size(), 2);
        QCOMPARE(addresses->count(), endpoints.size());
        for (int i = 0; i < addresses->count(); ++i) {
            const auto &ep = endpoints[i];
            const auto address = formatEndpoint({ep.link.address, ep.port});
            QCOMPARE(addresses->itemText(i), QStringLiteral("%1  (%2)").arg(address, ep.link.interfaceName));
            QCOMPARE(addresses->itemData(i).toString(), address);
        }
        QCOMPARE(endpoints.at(addresses->currentIndex()).link.medium, LanMedium::Tunnel);
        offer->trigger();
        QTRY_VERIFY(addresses->isVisible() && copy->isVisible());
        QVERIFY(copy->isEnabled());
        copy->click();
        QCOMPARE(QApplication::clipboard()->text(), addresses->currentData().toString());
        QCOMPARE(copy->text(), QStringLiteral("已复制"));
        QTRY_COMPARE(copy->text(), QStringLiteral("复制地址"));

        addresses->setCurrentIndex(0);
        emit addresses->activated(0);
        node.probe.setScope(NetworkScope::DirectLinkOnly);
        node.probe.setScope(NetworkScope::PrivateRouted);
        QCOMPARE(addresses->currentIndex(), 0);
        node.probe.setReceiving(false);
        QCOMPARE(addresses->count(), 0);
        QVERIFY(!addresses->isEnabled() && !copy->isEnabled());
    }

    void manualPairDialogValidation()
    {
        const IsolatedViewerSettings settings;
        QVERIFY(settings.isValid());
        Node node("地址配对");
        QString error;
        QVERIFY(node.store.open(error));
        QVERIFY(!node.links.isEmpty());
        Discovery discovery(node.probe, node.store.publicKey(), node.name, [](QObject *p) { return new FakeDns(p); });
        DevicesPanel panel(node.probe, discovery, node.pairing, node.store);
        panel.show();
        auto *manual = panel.settingsMenu()->findChild<QAction *>("manualPairAction");
        auto *scope = panel.settingsMenu()->findChild<QAction *>("privateRoutedSetting");
        QVERIFY(manual && scope);
        manual->trigger();
        QPointer<UnifiedDialog> dialog(panel.findChild<UnifiedDialog *>("manualPairDialog"));
        QVERIFY(dialog && dialog->isVisible() && !dialog->isModal());
        verifyFixedDialogSize(*dialog, 440);
        QCOMPARE(dialog->headerIcon(), UnifiedDialog::Icon::None);
        const auto size = dialog->size();
        manual->trigger();
        QCOMPARE(panel.findChildren<UnifiedDialog *>("manualPairDialog"), QList<UnifiedDialog *>{dialog.data()});
        auto *address = dialog->findChild<QLineEdit *>("manualAddressInput");
        auto *code = dialog->findChild<QLineEdit *>("manualCodeInput");
        auto *allowRouted = dialog->findChild<QCheckBox *>("manualPrivateRoutedCheck");
        auto *hint = dialog->findChild<QLabel *>("manualPairHint");
        auto *confirm = dialog->findChild<QPushButton *>("manualPairConfirm");
        QVERIFY(address && code && allowRouted && hint && confirm);
        QCOMPARE(address->height(), 34);
        QCOMPARE(code->height(), 34);
        QVERIFY(!allowRouted->isChecked() && !confirm->isEnabled());
        code->setText("a1234 56789");
        QCOMPARE(code->text(), QStringLiteral("12345678"));
        address->setText("10.126.126.2:0");
        QVERIFY(!confirm->isEnabled() && hint->text().contains("端口无效"));
        address->setText("10.126.126.2");
        QVERIFY(!confirm->isEnabled() && hint->text().contains("不在直连局域网内"));
        QCoreApplication::processEvents();
        QCOMPARE(dialog->size(), size);
        QVERIFY(hint->height() >= hint->heightForWidth(hint->width()));
        allowRouted->click();
        QCOMPARE(node.probe.scope(), NetworkScope::PrivateRouted);
        QVERIFY(scope->isChecked() && confirm->isEnabled() && hint->text().isEmpty());
        scope->trigger();
        QCOMPARE(node.probe.scope(), NetworkScope::DirectLinkOnly);
        QVERIFY(!allowRouted->isChecked());
        address->setText(node.links.first().address.toString());
        QVERIFY(confirm->isEnabled());
        node.links.clear();
        node.probe.refresh();
        QVERIFY(!confirm->isEnabled() && hint->text().contains("虚拟网卡"));
        QCoreApplication::processEvents();
        QCOMPARE(dialog->size(), size);
        QTest::keyClick(address, Qt::Key_Escape);
        QTRY_VERIFY(!dialog);
    }

    void manualPairDialogPairsAndAutoConnects()
    {
        const IsolatedViewerSettings settings;
        QVERIFY(settings.isValid());
        QSettings().setValue("desktop/autoConnect", true);
        Node client("主控"), host("手动配对设备"), previous("已配对设备");
        QVERIFY(host.open());
        QString error;
        QVERIFY(client.store.open(error) && previous.store.open(error));
        QVERIFY(client.store.remember(previous.store.publicKey(), previous.name, error));
        const auto endpoint = host.target().endpoint;
        const auto key = host.store.publicKey();
        DesktopSession hostDesktop(host.probe, host.store, [](QString &) { return true; });
        Discovery discovery(client.probe, client.store.publicKey(), client.name, [](QObject *p) { return new FakeDns(p); });
        DevicesPanel panel(client.probe, discovery, client.pairing, client.store);
        panel.show();
        auto *manual = panel.settingsMenu()->findChild<QAction *>("manualPairAction");
        auto *devices = panel.findChild<QListWidget *>("deviceList");
        QVERIFY(manual && devices && devices->currentItem());
        QCOMPARE(devices->currentItem()->data(Qt::UserRole).toByteArray(), previous.store.publicKey());
        manual->trigger();
        QPointer<UnifiedDialog> dialog(panel.findChild<UnifiedDialog *>("manualPairDialog"));
        QVERIFY(dialog && dialog->isVisible());
        auto *address = dialog->findChild<QLineEdit *>("manualAddressInput");
        auto *code = dialog->findChild<QLineEdit *>("manualCodeInput");
        auto *hint = dialog->findChild<QLabel *>("manualPairHint");
        auto *confirm = dialog->findChild<QPushButton *>("manualPairConfirm");
        QVERIFY(address && code && hint && confirm);
        address->setText(formatEndpoint(endpoint));
        code->setText("12345678");
        QVERIFY(confirm->isEnabled());
        confirm->click();
        QCOMPARE(confirm->text(), QStringLiteral("取消配对"));
        QTRY_VERIFY(!client.pairing.busy());
        QCOMPARE(hint->text(), QStringLiteral("对方未开启配对码，请让对方生成后重试。"));
        client.probe.refresh();
        QCOMPARE(hint->text(), QStringLiteral("对方未开启配对码，请让对方生成后重试。"));

        QSignalSpy paired(&client.pairing, &Pairing::pairedWithEndpoint);
        host.pairing.offer();
        QTRY_COMPARE(host.pairing.code().size(), 8);
        code->setText(host.pairing.code());
        confirm->click();
        QTRY_COMPARE(paired.size(), 1);
        QTRY_VERIFY(dialog.isNull());
        QVERIFY(discovery.devicesByKey().isEmpty());
        QCOMPARE(client.store.savedEndpoint(key), std::optional(endpoint));
        QCOMPARE(devices->count(), 2);
        QVERIFY(devices->currentItem());
        QCOMPARE(devices->currentItem()->data(Qt::UserRole).toByteArray(), key);
        QTRY_COMPARE(hostDesktop.state(), DesktopSession::Requested);
        QVERIFY(hostDesktop.interactive());
        hostDesktop.stop();
        QTRY_COMPARE(panel.desktopSession().state(), DesktopSession::Idle);

        panel.settingsMenu()->findChild<QAction *>("autoConnectSetting")->setChecked(false);
        auto *repair = panel.findChild<QAction *>("repairDevice");
        auto *repairCode = panel.findChild<QLineEdit *>("peerCode");
        auto *pair = panel.findChild<QPushButton *>("pairButton");
        QVERIFY(repair && repairCode && pair && repair->isVisible() && repair->isEnabled());
        host.pairing.offer();
        QTRY_COMPARE(host.pairing.code().size(), 8);
        repair->trigger();
        QVERIFY(repairCode->isVisible());
        repairCode->setText(host.pairing.code());
        QVERIFY(pair->isEnabled());
        pair->click();
        QTRY_COMPARE(paired.size(), 2);
        QCOMPARE(client.store.savedEndpoint(key), std::optional(endpoint));
    }

    void savedEndpointReachability()
    {
        const IsolatedViewerSettings settings;
        QVERIFY(settings.isValid());
        Node client("主控"), host("手动地址设备");
        client.links = {{QHostAddress("192.168.47.2"), 24, 12, "test", false, LanMedium::Ethernet}};
        const Endpoint routed{QHostAddress("10.126.126.2"), 54321};
        QString error;
        QVERIFY(client.store.open(error) && host.store.open(error));
        const auto key = host.store.publicKey();
        QVERIFY(client.store.remember(key, host.name, error));
        client.store.saveEndpoint(key, routed);
        Discovery discovery(client.probe, client.store.publicKey(), client.name, [](QObject *p) { return new FakeDns(p); });
        DevicesPanel panel(client.probe, discovery, client.pairing, client.store);
        panel.show();
        auto *devices = panel.findChild<QListWidget *>("deviceList");
        auto *view = panel.findChild<QAction *>("viewDesktop");
        auto *control = panel.findChild<QAction *>("controlDesktop");
        auto *hint = panel.findChild<QLabel *>("connectionHint");
        QVERIFY(devices && devices->currentItem() && view && control && hint);
        auto *device = devices->currentItem();
        QVERIFY(!view->isEnabled() && !control->isEnabled());
        QCOMPARE(hint->text(), QStringLiteral("已保存地址 %1，请在「设置」中开启「允许跨网段和虚拟组网连接」后连接。")
                                   .arg(formatEndpoint(routed)));
        client.probe.setScope(NetworkScope::PrivateRouted);
        QTRY_VERIFY(view->isEnabled() && control->isEnabled());
        QVERIFY(device->data(Qt::AccessibleTextRole).toString().contains("手动地址"));
        QVERIFY(device->toolTip().contains(fingerprint(key)) && device->toolTip().contains(formatEndpoint(routed)));
        QVERIFY(!hint->isVisible());

        client.links.clear();
        client.probe.refresh();
        QTRY_VERIFY(!view->isEnabled());
        QCOMPARE(hint->text(), QStringLiteral("已保存地址 %1 当前不可达，请检查对应虚拟网卡或网络连接。")
                                   .arg(formatEndpoint(routed)));
    }

    void savedEndpointConnectsWithPreferredMode()
    {
        const IsolatedViewerSettings settings;
        QVERIFY(settings.isValid());
        Node client("主控"), host("手动地址设备");
        QVERIFY(host.open());
        QString error;
        QVERIFY(client.store.open(error));
        client.probe.setScope(NetworkScope::PrivateRouted);
        const auto endpoint = host.target().endpoint;
        const auto key = host.store.publicKey();
        QVERIFY(client.store.remember(key, host.name, error));
        QVERIFY(host.store.remember(client.store.publicKey(), client.name, error));
        client.store.saveEndpoint(key, endpoint);
        QSettings().setValue(QStringLiteral("desktop/recent/") + client.store.publicKey().toHex(),
                            QStringList{QStringLiteral("v") + key.toHex()});
        DesktopSession hostDesktop(host.probe, host.store, [](QString &) { return true; });
        Discovery discovery(client.probe, client.store.publicKey(), client.name, [](QObject *p) { return new FakeDns(p); });
        DevicesPanel panel(client.probe, discovery, client.pairing, client.store);
        panel.resize(560, 380);
        panel.show();
        auto *devices = panel.findChild<QListWidget *>("deviceList");
        QVERIFY(devices && devices->currentItem());
        QTest::mouseClick(devices->viewport(), Qt::LeftButton, Qt::NoModifier,
                          deviceActionPosition(*devices, devices->currentItem(), false, TestDeviceAction::View));
        QTRY_COMPARE(hostDesktop.state(), DesktopSession::Requested);
        QVERIFY(!hostDesktop.interactive());
        QCOMPARE(panel.desktopSession().peerKey(), key);
        hostDesktop.stop();
        QTRY_COMPARE(panel.desktopSession().state(), DesktopSession::Idle);
    }

    void editSavedEndpoint()
    {
        const IsolatedViewerSettings settings;
        QVERIFY(settings.isValid());
        Node node("地址管理"), peer("已配对设备");
        QString error;
        QVERIFY(node.store.open(error) && peer.store.open(error));
        const auto key = peer.store.publicKey();
        QVERIFY(node.store.remember(key, peer.name, error));
        const Endpoint original{QHostAddress("10.126.126.2"), 54321};
        node.store.saveEndpoint(key, original);
        Discovery discovery(node.probe, node.store.publicKey(), node.name, [](QObject *p) { return new FakeDns(p); });
        DevicesPanel panel(node.probe, discovery, node.pairing, node.store);
        panel.show();
        auto *edit = panel.findChild<QAction *>("editEndpoint");
        auto *devices = panel.findChild<QListWidget *>("deviceList");
        QVERIFY(edit && edit->isEnabled() && devices && devices->currentItem());
        edit->trigger();
        QPointer<UnifiedDialog> dialog(panel.findChild<UnifiedDialog *>("editEndpointDialog"));
        QVERIFY(dialog && dialog->isVisible());
        verifyFixedDialogSize(*dialog, 400);
        QCOMPARE(dialog->headerIcon(), UnifiedDialog::Icon::None);
        auto *subtitle = dialog->findChild<QLabel *>("dialogHeaderSubtitle");
        QVERIFY(subtitle && subtitle->isVisible());
        QCOMPARE(subtitle->text(), QStringLiteral("为已配对设备指定固定 IP 或端口，留空则清除"));
        QCOMPARE(dialog->windowModality(), Qt::WindowModal);
        const auto size = dialog->size();
        auto *input = dialog->findChild<QLineEdit *>("editEndpointInput");
        auto *save = dialog->findChild<QPushButton *>("saveEndpointButton");
        QVERIFY(input && save && save->isEnabled());
        QCOMPARE(input->accessibleName(), QStringLiteral("连接地址"));
        QCOMPARE(input->text(), formatEndpoint(original));
        for (const auto *invalid : {"8.8.8.8", "10.1.2.3:0", "peer.local"}) {
            input->setText(QString::fromLatin1(invalid));
            QVERIFY(!save->isEnabled());
        }
        QCoreApplication::processEvents();
        QCOMPARE(dialog->size(), size);
        input->setText("fd00::2");
        QVERIFY(save->isEnabled());
        QTest::keyClick(input, Qt::Key_Return);
        QTRY_VERIFY(dialog.isNull());
        const Endpoint updated{QHostAddress("fd00::2"), defaultProbePort};
        QCOMPARE(node.store.savedEndpoint(key), std::optional(updated));
        QVERIFY(devices->currentItem()->toolTip().contains(formatEndpoint(updated)));

        edit->trigger();
        dialog = panel.findChild<UnifiedDialog *>("editEndpointDialog");
        QVERIFY(dialog && dialog->isVisible());
        input = dialog->findChild<QLineEdit *>("editEndpointInput");
        QVERIFY(input);
        QCOMPARE(input->text(), formatEndpoint(updated));
        input->clear();
        save = dialog->findChild<QPushButton *>("saveEndpointButton");
        QVERIFY(save);
        save->click();
        QTRY_VERIFY(dialog.isNull());
        QVERIFY(!node.store.savedEndpoint(key));
        QCOMPARE(devices->currentItem()->toolTip(), fingerprint(key));
    }

    void trayLifecycle()
    {
        QProcess child;
        child.start(QCoreApplication::applicationFilePath(), {"--qa-tray"});
        QVERIFY(child.waitForFinished(10000));
        QCOMPARE(child.exitStatus(), QProcess::NormalExit);
        QCOMPARE(child.exitCode(), 0);
    }

    void readOnlyRequestButtons_data()
    {
        QTest::addColumn<bool>("compact");
        QTest::newRow("cards") << false;
        QTest::newRow("list") << true;
    }

    void readOnlyRequestButtons()
    {
        QFETCH(bool, compact);
        const IsolatedViewerSettings settings;
        QVERIFY(settings.isValid());
        QSettings().setValue("ui/controlCenterViewMode", compact ? QStringLiteral("list") : QStringLiteral("card"));

        Node a("查看端"), b("共享端"), spare("另一台设备");
        QVERIFY(a.open() && b.open());
        QString error;
        QVERIFY(spare.store.open(error));
        QVERIFY(a.store.remember(b.store.publicKey(), b.name, error));
        QVERIFY(a.store.remember(spare.store.publicKey(), spare.name, error));
        QVERIFY(b.store.remember(a.store.publicKey(), a.name, error));
        FakeDns *one = nullptr, *two = nullptr;
        Discovery da(a.probe, a.store.publicKey(), a.name, [&](QObject *p) { return one = new FakeDns(p); });
        Discovery db(b.probe, b.store.publicKey(), b.name, [&](QObject *p) { return two = new FakeDns(p); });
        DevicesPanel left(a.probe, da, a.pairing, a.store), right(b.probe, db, b.pairing, b.store);
        left.resize(560, 380);
        right.resize(560, 380);
        left.show();
        right.show();
        const auto ad = two->advertisements.first();
        auto *list = left.findChild<QListWidget *>("deviceList");
        auto *menu = left.findChild<QMenu *>("deviceActionsMenu");
        QVERIFY(list && menu && list->viewport()->hasMouseTracking());
        QVERIFY(!left.findChild<QPushButton *>("connectDesktop"));
        auto *view = menu->findChild<QAction *>("viewDesktop");
        auto *control = menu->findChild<QAction *>("controlDesktop");
        auto *permission = menu->findChild<QAction *>("directAccess");
        auto *repair = menu->findChild<QAction *>("repairDevice");
        auto *allow = right.findChild<QPushButton *>("allowDesktop");
        auto *decline = right.findChild<QPushButton *>("endDesktop");
        auto *remember = right.findChild<QPushButton *>("rememberAccess");
        auto *hint = left.findChild<QLabel *>("connectionHint");
        auto *entry = left.findChild<QLineEdit *>("peerCode");
        QVERIFY(view && control && permission && repair && allow && decline && remember && hint && entry);
        const auto hosts = list->findItems(b.name, Qt::MatchExactly);
        const auto others = list->findItems(spare.name, Qt::MatchExactly);
        QCOMPARE(hosts.size(), 1);
        QCOMPARE(others.size(), 1);
        auto *device = hosts.first();
        auto *other = others.first();
        const auto clickAction = [&](TestDeviceAction action) {
            QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier,
                              deviceActionPosition(*list, device, compact, action));
        };
        const auto clickButton = [&](bool gear) {
            clickAction(gear ? TestDeviceAction::More : TestDeviceAction::Control);
        };

        list->setCurrentItem(other);
        clickButton(true);
        QTRY_VERIFY(menu->isVisible());
        QCOMPARE(list->currentItem(), device);
        QVERIFY(!view->isEnabled() && !control->isEnabled() && !repair->isVisible());
        QVERIFY(permission->isEnabled() && !permission->isChecked());
        permission->trigger();
        QVERIFY(a.store.allowsDirectAccess(b.store.publicKey()));
        permission->trigger();
        QVERIFY(!a.store.allowsDirectAccess(b.store.publicKey()));
        menu->hide();
        QVERIFY(entry->isHidden());
        QVERIFY(hint->isVisible() && hint->text().contains("离线"));
        clickButton(false);
        QCOMPARE(left.desktopSession().state(), DesktopSession::Idle);

        auto legacy = ad.fields;
        legacy["desk"] = "99";
        emit one->resolved(ad.local.link.interfaceIndex, ad.instance, ad.local.port, legacy);
        QTRY_VERIFY(hint->text().contains("不兼容"));
        QVERIFY(!view->isEnabled() && !control->isEnabled());
        clickButton(false);
        QCOMPARE(left.desktopSession().state(), DesktopSession::Idle);

        legacy["os"] = "macOS";
        for (const auto *key : {"desk", "input", "office", "media", "adapt"})
            legacy.remove(key);
        emit one->resolved(ad.local.link.interfaceIndex, ad.instance, ad.local.port, legacy);
        QTRY_VERIFY(view->isEnabled() && control->isEnabled());
        QVERIFY(hint->text().contains(QStringLiteral("如果对方收不到连接请求")));
        right.close();
        QVERIFY(!right.isVisible());
        list->setCurrentItem(other);
        clickButton(false);
        QCOMPARE(list->currentItem(), device);
        QTRY_VERIFY(allow->isVisible());
        QVERIFY(remember->isVisible());
        QCOMPARE(remember->text(), QStringLiteral("允许并记住"));
        QCOMPARE(allow->text(), QStringLiteral("允许本次控制"));
        QTest::mouseClick(decline, Qt::LeftButton);
        QVERIFY(!b.store.allowsDirectAccess(a.store.publicKey()));
        QTRY_VERIFY(view->isEnabled());

        legacy = ad.fields;
        legacy.remove("input");
        emit one->resolved(ad.local.link.interfaceIndex, ad.instance, ad.local.port, legacy);
        QTRY_VERIFY(view->isEnabled() && !control->isEnabled());
        QVERIFY(hint->isHidden());
        clickAction(TestDeviceAction::View);
        QTRY_VERIFY(allow->isVisible());
        QCOMPARE(allow->text(), QStringLiteral("允许本次查看"));
        QVERIFY(!remember->isVisible());
        QTest::mouseClick(decline, Qt::LeftButton);
        QTRY_VERIFY(view->isEnabled());

        emit one->resolved(ad.local.link.interfaceIndex, ad.instance, ad.local.port, ad.fields);
        QTRY_VERIFY(view->isEnabled() && control->isEnabled());
        list->setCurrentItem(other);
        const auto position = list->visualItemRect(device).center();
        QContextMenuEvent context(QContextMenuEvent::Mouse, position, list->viewport()->mapToGlobal(position));
        QCoreApplication::sendEvent(list->viewport(), &context);
        QTRY_VERIFY(menu->isVisible());
        QCOMPARE(list->currentItem(), device);
        QVERIFY(repair->isVisible() && repair->isEnabled());
        repair->trigger();
        QCOMPARE(repair->text(), QStringLiteral("取消重新配对"));
        QVERIFY(entry->isVisible() && !view->isEnabled() && !control->isEnabled());
        repair->trigger();
        QVERIFY(entry->isHidden());
        menu->hide();

        view->trigger();
        QTRY_VERIFY(allow->isVisible());
        QCOMPARE(allow->text(), QStringLiteral("允许本次查看"));
        QVERIFY(!remember->isVisible());
        QCOMPARE(decline->text(), QStringLiteral("拒绝"));
        QTest::mouseClick(decline, Qt::LeftButton);
        QTRY_VERIFY(left.findChild<QLabel *>("pairStatus")->text().contains("拒绝"));
        QVERIFY(!allow->isVisible());
        QTRY_VERIFY(control->isEnabled());
        control->trigger();
        QTRY_VERIFY(allow->isVisible());
        QCOMPARE(allow->text(), QStringLiteral("允许本次控制"));
        QTest::mouseClick(decline, Qt::LeftButton);
        QTRY_VERIFY(control->isEnabled());
    }

    void deviceCardActions()
    {
        const IsolatedViewerSettings settings;
        QVERIFY(settings.isValid());
        Node node("控制中心"), peer("在线设备"), other("离线设备");
        QString error;
        QVERIFY(node.store.open(error) && peer.store.open(error) && other.store.open(error));
        QVERIFY(node.store.remember(peer.store.publicKey(), peer.name, error));
        QVERIFY(node.store.remember(other.store.publicKey(), other.name, error));
        const auto fakeDns = [](QObject *parent) { return new FakeDns(parent); };
        Discovery discovery(node.probe, node.store.publicKey(), node.name, fakeDns);
        Discovery peerDiscovery(peer.probe, peer.store.publicKey(), peer.name, fakeDns);
        const LocalEndpoint expired{{QHostAddress("10.84.11.2"), 24, 12, "test"}, 3511};
        const auto ads = DiscoveryTestAccess::advertisements(peerDiscovery, expired);
        QCOMPARE(ads.size(), 1);
        DiscoveryTestAccess::resolve(discovery, ads.first());

        DevicesPanel panel(node.probe, discovery, node.pairing, node.store);
        panel.resize(560, 380);
        panel.show();
        auto *devices = panel.findChild<QListWidget *>("deviceList");
        auto *menu = panel.findChild<QMenu *>("deviceActionsMenu");
        auto *listButton = panel.findChild<QPushButton *>("listViewButton");
        QVERIFY(devices && menu && listButton);
        QCOMPARE(devices->count(), 2);
        auto *target = devices->item(0);
        QCOMPARE(target->text(), peer.name);
        QSignalSpy notices(&panel.desktopSession(), &DesktopSession::notice);
        auto *viewport = devices->viewport();
        const auto movePointer = [viewport](const QPoint &position) {
            QMouseEvent event(QEvent::MouseMove, QPointF(position), QPointF(viewport->mapToGlobal(position)),
                              Qt::NoButton, Qt::NoButton, Qt::NoModifier);
            QCoreApplication::sendEvent(viewport, &event);
        };
        const auto colorAt = [viewport](const QPoint &position) {
            const auto snapshot = viewport->grab();
            return snapshot.toImage().pixelColor((QPointF(position) * snapshot.devicePixelRatio()).toPoint());
        };
        for (const bool compact : {false, true}) {
            auto theme = panel.palette();
            theme.setColor(QPalette::Window, QColor(compact ? "#202124" : "#F0F2F4"));
            theme.setColor(QPalette::WindowText, QColor(compact ? "#F4F6FB" : "#242933"));
            panel.setPalette(theme);
            if (compact)
                listButton->click();
            devices->setCurrentRow(1);
            const auto gear = deviceButtonPosition(*devices, target, compact, true);
            const auto sample = gear + QPoint(10, -8);
            const auto center = devices->visualItemRect(target).center();
            movePointer(center);
            const auto initial = colorAt(sample);
            movePointer(gear);
            QVERIFY(colorAt(sample) != initial);
            QTest::mouseClick(viewport, Qt::LeftButton, Qt::NoModifier, gear);
            QTRY_VERIFY(menu->isVisible());
            QCOMPARE(devices->currentItem(), target);
            menu->hide();

            devices->setCurrentRow(1);
            const auto contextPoint = devices->visualItemRect(target).center();
            QContextMenuEvent context(QContextMenuEvent::Mouse, contextPoint, viewport->mapToGlobal(contextPoint));
            QCoreApplication::sendEvent(viewport, &context);
            QTRY_VERIFY(menu->isVisible());
            QCOMPARE(devices->currentItem(), target);
            menu->hide();

            notices.clear();
            devices->setCurrentRow(1);
            QTest::mouseClick(viewport, Qt::LeftButton, Qt::NoModifier, deviceButtonPosition(*devices, target, compact, false));
            QCOMPARE(devices->currentItem(), target);
            // 在线记录来自模拟发现，连接发起后应由会话拒绝已失效的接口地址。
            QCOMPARE(notices.size(), 1);
            QVERIFY(notices.first().first().toString().contains(QStringLiteral("地址已失效")));
        }
    }

    void pairMenuDropdownAndPairCodeCard()
    {
        const IsolatedViewerSettings settings;
        QVERIFY(settings.isValid());
        Node node("配对菜单");
        QVERIFY(node.open());
        Discovery discovery(node.probe, node.store.publicKey(), node.name, [](QObject *parent) { return new FakeDns(parent); });
        DevicesPanel panel(node.probe, discovery, node.pairing, node.store);
        panel.resize(560, 380);
        panel.show();

        auto *pairButton = panel.findChild<QPushButton *>("pairMenuButton");
        auto *pairMenu = panel.findChild<QMenu *>("pairMenu");
        QVERIFY(pairButton && pairMenu);
        QCOMPARE(pairButton->text(), QStringLiteral("+ 配对 ▾"));
        QVERIFY(!panel.findChild<QPushButton *>("offerCode"));
        const auto actionInMenu = [pairMenu](const char *name) -> QAction * {
            for (auto *action : pairMenu->actions())
                if (action->objectName() == QLatin1StringView(name))
                    return action;
            return nullptr;
        };
        auto *offerAction = actionInMenu("offerCodeAction");
        auto *manualAction = actionInMenu("manualPairAction");
        auto *hint = actionInMenu("pairMenuHint");
        QVERIFY(offerAction && manualAction && hint);
        QCOMPARE(offerAction->text(), QStringLiteral("生成本机配对码"));
        QCOMPARE(manualAction->text(), QStringLiteral("按地址配对…"));
        QVERIFY(!hint->isEnabled());
        QVERIFY(hint->text().contains(QStringLiteral("登录同一账号")));
        QVERIFY(pairMenu->actions().contains(offerAction));
        QVERIFY(pairMenu->actions().contains(manualAction));

        QTest::mouseClick(pairButton, Qt::LeftButton);
        QTRY_VERIFY(pairMenu->isVisible());
        pairMenu->hide();

        offerAction->trigger();
        auto *card = panel.findChild<QWidget *>("pairCodeCard");
        QVERIFY(card);
        QTRY_VERIFY(card->isVisible());
        auto *close = card->findChild<QPushButton *>("closePairCode");
        QVERIFY(close && close->isVisible());
        QCOMPARE(close->text(), QStringLiteral("关闭"));
        close->click();
        QTRY_VERIFY(!card->isVisible());

        manualAction->trigger();
        auto *manualDialog = panel.findChild<QDialog *>("manualPairDialog");
        QVERIFY(manualDialog);
        QTRY_VERIFY(manualDialog->isVisible());
        manualDialog->close();
    }

    void settingsCenterNavigationAndSync()
    {
        const IsolatedViewerSettings settings;
        QVERIFY(settings.isValid());
        Node node("设置中心");
        QVERIFY(node.open());
        node.probe.setReceiving(true);
        Discovery discovery(node.probe, node.store.publicKey(), node.name,
                            [](QObject *parent) { return new FakeDns(parent); });
        DevicesPanel panel(node.probe, discovery, node.pairing, node.store);
        panel.resize(560, 380);
        panel.show();

        auto *settingsButton = panel.findChild<QPushButton *>("settingsMenuButton");
        QVERIFY(settingsButton && settingsButton->isVisible());
        settingsButton->click();
        auto *dialog = panel.findChild<SettingsDialog *>("settingsCenterDialog");
        QVERIFY(dialog);
        QTRY_VERIFY(dialog->isVisible());
        QCOMPARE(dialog->objectName(), QStringLiteral("settingsCenterDialog"));
        QCOMPARE(dialog->size(), QSize(680, 496));
        auto *sidebar = dialog->findChild<QWidget *>("settingsNavSidebar");
        QVERIFY(sidebar);
        QCOMPARE(sidebar->width(), 172);

        const std::array<std::pair<const char *, SettingsSection>, 5> sections{{
            {"settingsNavGeneral", SettingsSection::General},
            {"settingsNavAccount", SettingsSection::Account},
            {"settingsNavDisplay", SettingsSection::Display},
            {"settingsNavPermissions", SettingsSection::Permissions},
            {"settingsNavAbout", SettingsSection::About},
        }};
        for (const auto &[name, section] : sections) {
            auto *nav = dialog->findChild<QPushButton *>(QLatin1StringView(name));
            QVERIFY2(nav && nav->isVisible(), name);
            nav->click();
            QTRY_COMPARE(dialog->currentSection(), section);
            QVERIFY(nav->isChecked());
        }
        panel.openSettingsCenter(SettingsSection::Account);
        QCOMPARE(panel.findChildren<SettingsDialog *>("settingsCenterDialog").size(), 1);
        QCOMPARE(dialog, panel.findChild<SettingsDialog *>("settingsCenterDialog"));
        QCOMPARE(dialog->currentSection(), SettingsSection::Account);

        // 常规与网络：验证与 settingsMenu() 动作及底层业务状态双向同步。
        dialog->selectSection(SettingsSection::General);
        auto *autoConnectSwitch = dialog->findChild<QCheckBox *>("settingsAutoConnectSwitch");
        auto *autoConnectAction = panel.findChild<QAction *>("autoConnectSetting");
        QVERIFY(autoConnectSwitch && autoConnectAction);
        const bool autoConnectInitial = autoConnectAction->isChecked();
        autoConnectSwitch->click();
        QTRY_COMPARE(autoConnectAction->isChecked(), !autoConnectInitial);
        QCOMPARE(QSettings().value("desktop/autoConnect").toBool(), !autoConnectInitial);
        autoConnectAction->setChecked(autoConnectInitial);
        QTRY_COMPARE(autoConnectSwitch->isChecked(), autoConnectInitial);

        auto *autoClipboardSwitch = dialog->findChild<QCheckBox *>("settingsAutoClipboardSwitch");
        auto *autoClipboardAction = panel.findChild<QAction *>("autoClipboardSetting");
        QVERIFY(autoClipboardSwitch && autoClipboardAction);
        const bool clipboardInitial = TransferBar::autoClipboardSync();
        autoClipboardSwitch->click();
        QTRY_COMPARE(TransferBar::autoClipboardSync(), !clipboardInitial);
        QVERIFY(autoClipboardAction->isChecked() == !clipboardInitial);
        TransferBar::setAutoClipboardSync(clipboardInitial);
        emit panel.settingsMenu()->aboutToShow();
        QTRY_COMPARE(autoClipboardSwitch->isChecked(), clipboardInitial);

        auto *autoStartSwitch = dialog->findChild<QCheckBox *>("settingsAutoStartSwitch");
        auto *autoStartAction = panel.findChild<QAction *>("autoStartSetting");
        QVERIFY(autoStartSwitch && autoStartAction);
        QCOMPARE(autoStartSwitch->isChecked(), isAutoStartEnabled());
        QCOMPARE(autoStartAction->isChecked(), isAutoStartEnabled());

        auto *lanSwitch = dialog->findChild<QCheckBox *>("settingsLanDiscoverySwitch");
        auto *lanAction = panel.findChild<QAction *>("lanDiscoverySetting");
        QVERIFY(lanSwitch && lanAction);
        const bool receivingInitial = node.probe.receiving();
        lanSwitch->click();
        QTRY_COMPARE(node.probe.receiving(), !receivingInitial);
        QCOMPARE(lanAction->isChecked(), !receivingInitial);
        node.probe.setReceiving(receivingInitial);
        QTRY_COMPARE(lanSwitch->isChecked(), receivingInitial);

        auto *routedSwitch = dialog->findChild<QCheckBox *>("settingsPrivateRoutedSwitch");
        auto *routedAction = panel.findChild<QAction *>("privateRoutedSetting");
        QVERIFY(routedSwitch && routedAction);
        node.probe.setScope(NetworkScope::DirectLinkOnly);
        routedSwitch->click();
        QTRY_COMPARE(node.probe.scope(), NetworkScope::PrivateRouted);
        QVERIFY(routedAction->isChecked());
        routedAction->trigger();
        QTRY_COMPARE(node.probe.scope(), NetworkScope::DirectLinkOnly);
        QTRY_VERIFY(!routedSwitch->isChecked());

        // 显示与控制：虚拟显示器动作与动态注入的键盘/鼠标动作双向联动。
        dialog->selectSection(SettingsSection::Display);
        auto *displayPage = dialog->findChild<QWidget *>("settingsPageDisplay");
        QVERIFY(displayPage && displayPage->isVisible());
        const auto oldMode = virtualDisplayMode();
        const auto oldSize = virtualDisplayPreferredSize();
        auto *alwaysButton = dialog->findChild<QPushButton *>("settingsVirtualDisplayAlways");
        auto *offButton = dialog->findChild<QPushButton *>("settingsVirtualDisplayOff");
        auto *alwaysAction = panel.findChild<QAction *>("virtualDisplayModeAlways");
        auto *offAction = panel.findChild<QAction *>("virtualDisplayModeDisabled");
        QVERIFY(alwaysButton && offButton && alwaysAction && offAction);
        alwaysButton->click();
        QTRY_COMPARE(virtualDisplayMode(), VirtualDisplayMode::AlwaysOnShare);
        QVERIFY(alwaysAction->isChecked());
        offAction->trigger();
        QTRY_COMPARE(virtualDisplayMode(), VirtualDisplayMode::Disabled);
        QTRY_VERIFY(offButton->isChecked());

        auto *resolution = dialog->findChild<QComboBox *>("settingsVirtualDisplayResolution");
        QVERIFY(resolution && resolution->count() >= 12);
        for (const auto size : {QSize(2560, 1440), QSize(3840, 2160), QSize(3840, 2400),
                                QSize(1600, 1200), QSize(2752, 2064), QSize(3200, 2400)}) {
            const int customIndex = resolution->findData(size);
            QVERIFY(customIndex >= 0);
            resolution->setCurrentIndex(customIndex);
            emit resolution->activated(customIndex);
            QTRY_COMPARE(virtualDisplayPreferredSize(), size);
        }
#ifdef Q_OS_MACOS
        const bool oldHiDPI = virtualDisplayHiDPI();
        auto *hiDPIHint = dialog->findChild<QLabel *>("settingsVirtualDisplayHiDPIHint");
        auto *hiDPISwitch = dialog->findChild<QCheckBox *>("settingsVirtualDisplayHiDPISwitch");
        QVERIFY(hiDPIHint && hiDPISwitch);
        const int idx1920x1200 = resolution->findData(QSize(1920, 1200));
        const int idx1600x1200 = resolution->findData(QSize(1600, 1200));
        const int idx3840x2400 = resolution->findData(QSize(3840, 2400));
        QVERIFY(idx1920x1200 >= 0 && idx1600x1200 >= 0 && idx3840x2400 >= 0);
        resolution->setCurrentIndex(idx1920x1200);
        emit resolution->activated(idx1920x1200);
        QTRY_VERIFY(hiDPISwitch->isEnabled());
        QTRY_COMPARE(hiDPIHint->text(), QStringLiteral("当前将创建 3840 × 2400 (2×) Retina 虚拟屏"));
        resolution->setCurrentIndex(idx1600x1200);
        emit resolution->activated(idx1600x1200);
        QTRY_VERIFY(hiDPISwitch->isEnabled());
        QTRY_COMPARE(hiDPIHint->text(), QStringLiteral("当前将创建 3200 × 2400 (2×) Retina 虚拟屏"));
        resolution->setCurrentIndex(idx3840x2400);
        emit resolution->activated(idx3840x2400);
        QTRY_VERIFY(!hiDPISwitch->isEnabled());
        QTRY_COMPARE(hiDPIHint->text(), QStringLiteral("仅支持 ≤ 1920 × 1200 的分辨率（当前自动使用 1×）"));
        setVirtualDisplayHiDPI(oldHiDPI);
#endif
        auto *resolutionMenu = panel.settingsMenu()->findChild<QMenu *>("virtualDisplayResolutionMenu");
        QVERIFY(resolutionMenu);
        for (auto *action : resolutionMenu->actions()) {
            if (action->isCheckable() && action->data().toSize() == oldSize) {
                action->trigger();
                break;
            }
        }
        QTRY_COMPARE(virtualDisplayPreferredSize(), oldSize);
        QTRY_COMPARE(resolution->currentData().toSize(), oldSize);
        for (auto *action : panel.findChild<QMenu *>("virtualDisplayMenu")->actions()) {
            if (action->isCheckable() && action->data().toInt() == int(oldMode) &&
                action->data().typeId() == QMetaType::Int) {
                action->trigger();
                break;
            }
        }
        QTRY_COMPARE(virtualDisplayMode(), oldMode);

        auto *dynamicAction = panel.findChild<QAction *>("dynamicCursor");
        auto *dynamicSwitch = dialog->findChild<QCheckBox *>("settingsAction_dynamicCursor");
        QVERIFY(dynamicAction && dynamicSwitch);
        const bool dynamicInitial = dynamicAction->isChecked();
        dynamicSwitch->click();
        QTRY_COMPARE(dynamicAction->isChecked(), !dynamicInitial);
        dynamicAction->trigger();
        QTRY_COMPARE(dynamicSwitch->isChecked(), dynamicInitial);
        QVERIFY(dialog->findChild<QCheckBox *>("settingsAction_localCursorVisible"));
        QVERIFY(dialog->findChild<QCheckBox *>("settingsAction_remoteCursorVisible"));
        QVERIFY(dialog->findChild<QCheckBox *>("settingsAction_physicalKeyPassthrough"));
#ifdef Q_OS_WIN
        QVERIFY(dialog->findChild<QCheckBox *>("settingsAction_autoMapMacKeys"));
#endif

        // 在设置中心创建后动态注入的新动作，切换/刷新页面时应自动镜像。
        auto *injected = new QAction(QStringLiteral("动态注入选项"), panel.settingsMenu());
        injected->setObjectName("dynamicInjectedSetting");
        injected->setCheckable(true);
        panel.settingsMenu()->addAction(injected);
        QCoreApplication::processEvents();
        auto *injectedSwitch = dialog->findChild<QCheckBox *>("settingsAction_dynamicInjectedSetting");
        QVERIFY(injectedSwitch);
        injectedSwitch->click();
        QTRY_VERIFY(injected->isChecked());
        panel.settingsMenu()->removeAction(injected);
        injected->deleteLater();

        // 权限与诊断页保留独立诊断入口与内嵌局域网检测控件。
        dialog->selectSection(SettingsSection::Permissions);
        auto *permissionsPage = dialog->findChild<QWidget *>("settingsPagePermissions");
        QVERIFY(permissionsPage && permissionsPage->isVisible());
        QVERIFY(dialog->findChild<QPushButton *>("settingsRefreshPermissions"));
        QVERIFY(dialog->findChild<QWidget *>("settingsPermissionScreenRecording"));
        QVERIFY(dialog->findChild<QWidget *>("settingsPermissionAccessibility"));
        QVERIFY(dialog->findChild<QWidget *>("settingsPermissionLocalNetwork"));
        QVERIFY(dialog->findChild<QComboBox *>("settingsLanAddresses"));
        QVERIFY(dialog->findChild<QPushButton *>("settingsLanCopyAddress"));
        QVERIFY(dialog->findChild<QPushButton *>("settingsLanRefresh"));
        QVERIFY(dialog->findChild<QLineEdit *>("settingsLanPeerAddress"));
        QVERIFY(dialog->findChild<QPushButton *>("settingsLanCheckButton"));
        QVERIFY(dialog->findChild<QLabel *>("settingsLanStatus"));
        auto *independent = dialog->findChild<QPushButton *>("settingsLanOpenDiagnostics");
        QVERIFY(independent);
        independent->click();
        auto *diagnostics = panel.findChild<MainWindow *>();
        QVERIFY(diagnostics && diagnostics->isVisible());
        diagnostics->close();

        // 关于与更新页展示版本、架构、许可与复制反馈。
        dialog->selectSection(SettingsSection::About);
        auto *aboutPage = dialog->findChild<QWidget *>("settingsPageAbout");
        QVERIFY(aboutPage && aboutPage->isVisible());
        QCOMPARE(dialog->findChild<QLabel *>("settingsAboutVersion")->text(),
                 [&] {
                     auto version = QStringLiteral("v%1").arg(QStringLiteral(WWMM_VERSION_STRING));
                     if constexpr (WWMM_BUILD_NUMBER > 0)
                         version = QStringLiteral("%1（构建 %2）").arg(version).arg(WWMM_BUILD_NUMBER);
                     return version;
                 }());
        QCOMPARE(dialog->findChild<QLabel *>("settingsAboutArchitecture")->text(), QSysInfo::buildCpuArchitecture());
        QCOMPARE(dialog->findChild<QLabel *>("settingsAboutLicense")->text(), QStringLiteral("MITNC-1.0"));
        QCOMPARE(dialog->findChild<QLabel *>("settingsAboutMotto")->text(), QStringLiteral("知识属于全人类"));
        auto *copy = dialog->findChild<QPushButton *>("settingsAboutCopyVersionButton");
        QVERIFY(copy);
        copy->click();
        QVERIFY(QApplication::clipboard()->text().contains(QStringLiteral("WWMM Remote")));
        QVERIFY(QApplication::clipboard()->text().contains(QStringLiteral("许可协议：MITNC-1.0")));
        QCOMPARE(copy->text(), QStringLiteral("已复制"));

        // 主题切换即时刷新设置中心样式表。
        auto palette = dialog->palette();
        auto *root = dialog->findChild<QWidget *>("settingsCenterRoot");
        QVERIFY(root);
        palette.setColor(QPalette::Window, QColor(QStringLiteral("#141E2F")));
        dialog->setPalette(palette);
        QCoreApplication::processEvents();
        QVERIFY(root->styleSheet().contains(QStringLiteral("#101928")));
        palette.setColor(QPalette::Window, QColor(QStringLiteral("#EFF3F9")));
        dialog->setPalette(palette);
        QCoreApplication::processEvents();
        QVERIFY(root->styleSheet().contains(QStringLiteral("#E9EFF7")));
        dialog->close();
    }

#ifdef Q_OS_MACOS
    void macPreferencesMenuOpensSettingsCenter()
    {
        const IsolatedViewerSettings settings;
        QVERIFY(settings.isValid());
        Node node("偏好设置菜单");
        QVERIFY(node.open());
        Discovery discovery(node.probe, node.store.publicKey(), node.name,
                            [](QObject *parent) { return new FakeDns(parent); });
        DevicesPanel panel(node.probe, discovery, node.pairing, node.store);
        panel.show();
        QMenuBar menuBar;
        auto *appMenu = menuBar.addMenu(QStringLiteral("WWMM Remote"));
        auto *preferences = appMenu->addAction(QStringLiteral("设置…"));
        preferences->setMenuRole(QAction::PreferencesRole);
        preferences->setShortcut(QKeySequence::Preferences);
        QCOMPARE(preferences->menuRole(), QAction::PreferencesRole);
        QCOMPARE(preferences->shortcut(), QKeySequence(QKeySequence::Preferences));
        QObject::connect(preferences, &QAction::triggered, &panel, [&panel] {
            panel.openSettingsCenter();
        });
        preferences->trigger();
        auto *dialog = panel.findChild<SettingsDialog *>("settingsCenterDialog");
        QVERIFY(dialog);
        QTRY_VERIFY(dialog->isVisible());
        QCOMPARE(dialog->currentSection(), SettingsSection::General);
    }
#endif

#ifdef Q_OS_WIN
    void viewerWindowsPhysicalKeys()
    {
        QList<InputEvent> keys;
        InputWindow surface(true);
        connect(&surface, &InputWindow::input, &surface, [&](const InputEvent &event) { keys.append(event); });
        QFocusEvent focus(QEvent::FocusIn);
        QCoreApplication::sendEvent(&surface, &focus);
        surface.presented();
        auto send = [&surface](QEvent::Type type, Qt::Key key, Qt::KeyboardModifiers mods,
                               quint32 scan, quint32 vk, quint32 flags = 0) {
            QKeyEvent event(type, key, mods, scan, vk, flags);
            QCoreApplication::sendEvent(&surface, &event);
        };
        using enum QEvent::Type;
        for (const bool mapped : {false, true}) {
            surface.setMacKeyboard(mapped);
            QVERIFY(!surface.keyboardGrabbed());
            send(KeyPress, Qt::Key_Shift, Qt::ShiftModifier, 0, VK_RSHIFT);
            send(KeyPress, Qt::Key_A, Qt::ShiftModifier, 0x1e, 'A');
            send(KeyRelease, Qt::Key_A, Qt::ShiftModifier, 0x1e, 'A');
            send(KeyPress, Qt::Key_Exclam, Qt::ShiftModifier, 0x02, '1');
            send(KeyRelease, Qt::Key_Exclam, Qt::ShiftModifier, 0x02, '1');
            send(KeyPress, Qt::Key_Right, Qt::ShiftModifier, 0xe04d, VK_RIGHT);
            send(KeyRelease, Qt::Key_Right, Qt::ShiftModifier, 0x14d, VK_RIGHT);
            send(KeyRelease, Qt::Key_Shift, Qt::NoModifier, 0x36, VK_SHIFT, 0x01000000);
            const QList<int> expected{229, 4, -4, 30, -30, 79, -79, -229};
            QCOMPARE(keys.size(), expected.size());
            for (qsizetype i = 0; i < keys.size(); ++i) {
                const auto &key = keys.at(i);
                QCOMPARE(key.kind, expected.at(i) > 0 ? InputKind::KeyDown : InputKind::KeyUp);
                QCOMPARE(key.key, quint8(qAbs(expected.at(i))));
                QCOMPARE(key.mods, i == keys.size() - 1 ? quint8(0) : quint8(0x20));
            }
            keys.clear();
        }

        send(KeyPress, Qt::Key_Control, Qt::ControlModifier, 0x21d, VK_LCONTROL);
        send(KeyPress, Qt::Key_AltGr, Qt::GroupSwitchModifier, 0, 0);
        send(KeyRelease, Qt::Key_AltGr, Qt::NoModifier, 0, 0);
        send(KeyPress, Qt::Key_Pause, Qt::NoModifier, 0, VK_PAUSE);
        send(KeyRelease, Qt::Key_Pause, Qt::NoModifier, 0, VK_PAUSE);
        send(KeyPress, Qt::Key_NumLock, Qt::NoModifier, 0, VK_NUMLOCK);
        send(KeyRelease, Qt::Key_NumLock, Qt::NoModifier, 0, VK_NUMLOCK);
        send(KeyPress, Qt::Key_B, Qt::NoModifier, 0xff, 'B');
        send(KeyRelease, Qt::Key_B, Qt::NoModifier, 0xff, 'B');
        const QList<int> expected{230, -230, 72, -72, 83, -83, 5, -5};
        QList<int> actual;
        for (const auto &key : keys)
            actual << (key.kind == InputKind::KeyDown ? int(key.key) : -int(key.key));
        QCOMPARE(actual, expected);
    }

    void macKeyPreferences()
    {
        const auto org = QCoreApplication::organizationName();
        const auto app = QCoreApplication::applicationName();
        QCoreApplication::setOrganizationName("WWMM Tests");
        QCoreApplication::setApplicationName(QUuid::createUuid().toString(QUuid::WithoutBraces));
        auto restore = qScopeGuard([&] {
            QSettings().clear();
            QCoreApplication::setOrganizationName(org);
            QCoreApplication::setApplicationName(app);
        });
        Node node("Windows");
        QVERIFY(node.open());
        Discovery discovery(node.probe, node.store.publicKey(), node.name, [](QObject *p) { return new FakeDns(p); });
        for (bool expected : {true, false, true}) {
            DevicesPanel panel(node.probe, discovery, node.pairing, node.store);
            auto *toggle = panel.findChild<QAction *>("autoMapMacKeys");
            QVERIFY(toggle && toggle->isCheckable());
            QCOMPARE(toggle->text(), QStringLiteral("自动映射 Mac 按键关系"));
            QCOMPARE(toggle->isChecked(), expected);
            toggle->trigger();
        }
    }

    void foregroundMacShortcuts()
    {
        if (qgetenv("GITHUB_ACTIONS") != "true" || qgetenv("RUNNER_ENVIRONMENT") != "github-hosted")
            QSKIP("Native keyboard input is exercised only on a disposable hosted Windows runner");
        // 离屏平台没有真实 HWND，只有这一项使用宿主的原生窗口和输入队列。
        if (QGuiApplication::platformName() == "offscreen") {
            QVERIFY(qgetenv("QT_QPA_PLATFORM") != "windows");
            return runKeyboardTestChild();
        }
        QCOMPARE(QGuiApplication::platformName(), QStringLiteral("windows"));
        DesktopViewer view(nullptr, true, false);
        auto *surface = view.inputSurface();
        QList<InputEvent> sent;
        connect(surface, &InputWindow::input, &view, [&](const InputEvent &e) {
            if (e.kind == InputKind::KeyDown || e.kind == InputKind::KeyUp)
                sent << e;
        });
        view.setWindowFlag(Qt::WindowStaysOnTopHint);
        view.show();
        QTRY_VERIFY(view.windowHandle()->isExposed());
        const auto target = reinterpret_cast<HWND>(surface->winId());
        const auto window = GetAncestor(target, GA_ROOT);
        // Windows may decline programmatic foreground activation. Exercise the same
        // click into the viewer as a user, only after verifying the hit is our window.
        RECT bounds{};
        QVERIFY(GetClientRect(target, &bounds) && bounds.right > 0 && bounds.bottom > 0);
        POINT point{bounds.right / 2, bounds.bottom / 2};
        QVERIFY(ClientToScreen(target, &point));
        if (!qEnvironmentVariableIsSet("WWMM_TEST_INPUT_DESKTOP") &&
            !QTest::qWaitFor([&] { return GetAncestor(WindowFromPoint(point), GA_ROOT) == window; }, 1000)) {
            view.hide();
            return runKeyboardTestOnOwnDesktop();
        }
        QTRY_COMPARE(GetAncestor(WindowFromPoint(point), GA_ROOT), window);
        QVERIFY(SetCursorPos(point.x, point.y));
        POINT cursor{};
        QVERIFY(GetCursorPos(&cursor));
        QCOMPARE(GetAncestor(WindowFromPoint(cursor), GA_ROOT), window);
        INPUT click[2]{};
        click[0].type = click[1].type = INPUT_MOUSE;
        click[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
        click[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
        QCOMPARE(SendInput(2, click, sizeof(INPUT)), 2u);
        QTRY_COMPARE(GetForegroundWindow(), window);
        view.focusVideo();
        QTRY_VERIFY(GetFocus() == target || IsChild(target, GetFocus()));
        surface->setMacKeyboard(true);
        surface->setInputFocus(InputFocus::Text);
        surface->presented();
        QTRY_COMPARE(QGuiApplication::focusObject(), surface);
        QTRY_VERIFY(surface->keyboardGrabbed());
        auto press = [&](WORD scan, bool down) {
            if (GetForegroundWindow() != window || (GetFocus() != target && !IsChild(target, GetFocus())))
                return false;
            INPUT in{};
            in.type = INPUT_KEYBOARD;
            in.ki.wScan = scan;
            in.ki.dwFlags = KEYEVENTF_SCANCODE | (down ? 0 : KEYEVENTF_KEYUP);
            return SendInput(1, &in, sizeof(in)) == 1;
        };
        sent.clear();
        QVERIFY(press(0x38, true));
        auto releaseAlt = qScopeGuard([] {
            INPUT up{};
            up.type = INPUT_KEYBOARD;
            up.ki.wScan = 0x38;
            up.ki.dwFlags = KEYEVENTF_SCANCODE | KEYEVENTF_KEYUP;
            SendInput(1, &up, sizeof(up));
        });
        QTRY_COMPARE(sent.size(), 1);
        QCOMPARE(sent[0].key, quint8(226));
        for (int i = 0; i < 2; ++i) {
            QVERIFY(press(0x0f, true));
            QVERIFY(press(0x0f, false));
            QTRY_COMPARE(sent.size(), 3 + 2 * i);
            QCOMPARE(sent.last().key, quint8(43));
            QCOMPARE(sent.last().mods, quint8(4));
            QCOMPARE(sent.last().kind, InputKind::KeyUp);
        }
        QVERIFY(press(0x38, false));
        releaseAlt.dismiss();
        QTRY_COMPARE(sent.size(), 6);
        QCOMPARE(sent.last().mods, quint8(0));
        QCOMPARE(GetForegroundWindow(), window);
        surface->setMacKeyboard(false);
        QVERIFY(!surface->keyboardGrabbed());
        surface->setMacKeyboard(true);
        QTRY_VERIFY(surface->keyboardGrabbed());
        view.hide();
        QTRY_VERIFY(!surface->keyboardGrabbed());
    }
#endif

    void inputWindowPhysicalKeyPassthrough()
    {
        QList<InputEvent> sent;
        InputWindow surface(true);
        connect(&surface, &InputWindow::input, &surface, [&](const InputEvent &event) { sent << event; });
        QSignalSpy preedit(&surface, &InputWindow::preeditChanged);
        auto imeEnabled = [&] {
            QInputMethodQueryEvent query(Qt::ImEnabled);
            QCoreApplication::sendEvent(&surface, &query);
            return query.value(Qt::ImEnabled).toBool();
        };
        QFocusEvent in(QEvent::FocusIn);
        QCoreApplication::sendEvent(&surface, &in);
        surface.setInputFocus(InputFocus::Text);
        surface.presented();
        QVERIFY(!surface.physicalKeyPassthrough());
        QVERIFY(imeEnabled());

        QInputMethodEvent composing(QStringLiteral("zhong"), {});
        QCoreApplication::sendEvent(&surface, &composing);
        QCOMPARE(preedit.size(), 1);
        QCOMPARE(preedit.last().first().toString(), QStringLiteral("zhong"));
        QVERIFY(sent.isEmpty());

        surface.setPhysicalKeyPassthrough(true);
        QVERIFY(surface.physicalKeyPassthrough());
        QVERIFY(!imeEnabled());
        QCOMPARE(preedit.size(), 2);
        QVERIFY(preedit.last().first().toString().isEmpty());
        QVERIFY(sent.isEmpty());

        QKeyEvent press(QEvent::KeyPress, Qt::Key_A, Qt::NoModifier, QStringLiteral("a"));
        QKeyEvent release(QEvent::KeyRelease, Qt::Key_A, Qt::NoModifier, QStringLiteral("a"));
        QCoreApplication::sendEvent(&surface, &press);
        QCoreApplication::sendEvent(&surface, &release);
        QCOMPARE(sent.size(), 2);
        QCOMPARE(sent.first().kind, InputKind::KeyDown);
        QCOMPARE(sent.first().key, quint8(4));
        QCOMPARE(sent.last().kind, InputKind::KeyUp);
        QCOMPARE(sent.last().key, quint8(4));

        QInputMethodEvent confirm;
        confirm.setCommitString(QStringLiteral("中文"));
        QCoreApplication::sendEvent(&surface, &composing);
        QCoreApplication::sendEvent(&surface, &confirm);
        QCOMPARE(sent.size(), 2);
        QCOMPARE(preedit.size(), 2);

        surface.setPhysicalKeyPassthrough(false);
        QVERIFY(!surface.physicalKeyPassthrough());
        QVERIFY(imeEnabled());
        sent.clear();
        QCoreApplication::sendEvent(&surface, &press);
        QCoreApplication::sendEvent(&surface, &release);
        QCOMPARE(sent.size(), 1);
        QCOMPARE(sent.first().kind, InputKind::Text);
        QCOMPARE(sent.first().text, QStringLiteral("a"));
        QCoreApplication::sendEvent(&surface, &composing);
        QCOMPARE(preedit.size(), 3);
        QCOMPARE(preedit.last().first().toString(), QStringLiteral("zhong"));
        QCoreApplication::sendEvent(&surface, &confirm);
        QCOMPARE(sent.size(), 2);
        QCOMPARE(sent.last().kind, InputKind::Text);
        QCOMPARE(sent.last().text, QStringLiteral("中文"));
    }

    void viewerComposition()
    {
        QList<InputEvent> sent;
        DesktopViewer dialog(nullptr, true);
        dialog.show();
        auto *surface = dialog.inputSurface();
        if (QGuiApplication::platformName() == "offscreen") {
            QFocusEvent in(QEvent::FocusIn);
            QCoreApplication::sendEvent(surface, &in);
        } else {
            dialog.activateWindow();
            dialog.focusVideo();
            QTRY_COMPARE(QGuiApplication::focusObject(), surface);
        }
        connect(surface, &InputWindow::input, this, [&](const InputEvent &e) { sent << e; });
        QSignalSpy preedit(surface, &InputWindow::preeditChanged);
        surface->setPictureSize({1920, 1080});
        surface->setInputFocus(InputFocus::Text);
        surface->presented();
        QInputMethodQueryEvent query(Qt::ImEnabled | Qt::ImCursorRectangle);
        QCoreApplication::sendEvent(surface, &query);
        QVERIFY(query.value(Qt::ImEnabled).toBool());
        QVERIFY(query.value(Qt::ImCursorRectangle).toRectF().isValid());
        QInputMethodEvent composing(QStringLiteral("zhong"), {});
        QCoreApplication::sendEvent(surface, &composing);
        QCOMPARE(preedit.last().first().toString(), QStringLiteral("zhong"));
        auto *status = dialog.findChild<QLabel *>("viewerStatus");
        QVERIFY(status && status->isVisible());
        QTRY_COMPARE(status->text(), QStringLiteral("zhong"));
        QVERIFY(sent.isEmpty());
        QInputMethodEvent confirm;
        confirm.setCommitString(QStringLiteral("中文😀"));
        QCoreApplication::sendEvent(surface, &confirm);
        QVERIFY(status->isHidden());
        QCOMPARE(sent.size(), 1);
        QCOMPARE(sent.first().text, QStringLiteral("中文😀"));
        QFocusEvent out(QEvent::FocusOut);
        QCoreApplication::sendEvent(surface, &out);
        QCOMPARE(sent.last().kind, InputKind::Reset);
        const auto before = sent.size();
        QCoreApplication::sendEvent(surface, &confirm);
        QCOMPARE(sent.size(), before);
        auto *original = dialog.findChild<QAction *>("originalPixels");
        auto *pan = dialog.findChild<QScrollBar *>("horizontalPan");
        auto *full = dialog.findChild<QAction *>("toggleFullScreen");
        QVERIFY(original && pan && full);
        surface->setPictureSize({3840, 2160});
        original->trigger();
        QVERIFY(surface->viewport().originalPixels);
        pan->setValue(160);
        QCOMPARE(surface->viewport().offset.x(), 160);
        full->trigger();
        QVERIFY(dialog.isFullScreen());
        full->trigger();
        QVERIFY(!dialog.isFullScreen());
        dialog.showDesktop(true);
        auto *monitors = dialog.findChild<QMenu *>("displayMenu");
        auto *quality = dialog.findChild<QMenu *>("qualityMenu");
        auto *sound = dialog.findChild<QAction *>("remoteSound");
        QVERIFY(monitors && quality && sound);
        QVERIFY(!monitors->menuAction()->isVisible());
        dialog.setDisplays({{10, "A", {1920, 1080}, true, {}}, {20, "B", {2560, 1440}, false, {}}}, 10);
        QVERIFY(monitors->menuAction()->isVisible() && monitors->actions().first()->isChecked());
        QSignalSpy displayRequest(&dialog, &DesktopViewer::displayRequested);
        monitors->actions().last()->trigger();
        QCOMPARE(displayRequest.last().first().toULongLong(), quint64(20));
        dialog.showQuality(VideoQuality::QHD, VideoQuality::FullHD);
        QVERIFY(quality->actions().at(1)->text().contains("1080P"));
        QSignalSpy soundRequest(&dialog, &DesktopViewer::soundRequested);
        dialog.showSound(true, false);
        QVERIFY(sound->isChecked() && soundRequest.isEmpty());
        sound->trigger();
        QCOMPARE(soundRequest.last().first().toBool(), false);
    }

    void viewerDisplayTabs()
    {
        DesktopViewer dialog;
        dialog.setPeerName(QStringLiteral("远端工作站"));
        dialog.show();
        auto *tabs = dialog.findChild<QTabBar *>("displayTabs");
        auto *name = dialog.findChild<QLabel *>("peerName");
        auto *monitors = dialog.findChild<QMenu *>("displayMenu");
        QVERIFY(tabs && name && monitors);
        QTRY_COMPARE(name->text(), QStringLiteral("远端工作站"));
        QVERIFY(tabs->isVisible() && tabs->usesScrollButtons());
        QCOMPARE(tabs->count(), 1);
        QCOMPARE(tabs->tabText(0), QStringLiteral("显示屏 1"));

        const DesktopDisplay first{10, "Studio Display", {1920, 1080}, true, {}};
        const DesktopDisplay second{20, "显示屏 2 (副屏)", {2560, 1440}, false, {}};
        dialog.setDisplays({first}, first.id);
        QCOMPARE(tabs->count(), 1);
        QCOMPARE(tabs->tabText(0), QStringLiteral("显示屏 1 (Studio Display)"));
        dialog.setDisplays({first, second}, first.id);
        QCOMPARE(tabs->count(), 2);
        QCOMPARE(tabs->tabText(1), second.name);
        QCOMPARE(tabs->currentIndex(), 0);
        QVERIFY(!tabs->tabIcon(0).isNull());
        QSignalSpy requested(&dialog, &DesktopViewer::displayRequested);
        QTest::mouseClick(tabs, Qt::LeftButton, Qt::NoModifier, tabs->tabRect(1).center());
        QCOMPARE(requested.count(), 1);
        QCOMPARE(requested.first().first().toULongLong(), second.id);
        dialog.setDisplays({first, second}, second.id);
        QCOMPARE(tabs->currentIndex(), 1);
        QVERIFY(monitors->actions().last()->isChecked());
        monitors->actions().first()->trigger();
        QCOMPARE(requested.count(), 2);
        QCOMPARE(requested.last().first().toULongLong(), first.id);
        dialog.setDisplays({first, second}, first.id);
        QCOMPARE(tabs->currentIndex(), 0);
        QVERIFY(monitors->actions().first()->isChecked() && !monitors->actions().last()->isChecked());

        QList<DesktopDisplay> many;
        for (quint64 id = 1; id <= 12; ++id)
            many.append({id, "宽屏显示器", {1920, 1080}, id == 1, {}});
        dialog.setDisplays(many, 1);
        dialog.resize(360, 400);
        QTRY_COMPARE(dialog.width(), 360);
        QCOMPARE(tabs->count(), 12);
        auto *header = dialog.findChild<QWidget *>("viewerHeader");
        auto *full = dialog.findChild<QPushButton *>("headerFullScreenButton");
        auto *center = dialog.findChild<QPushButton *>("controlCenterButton");
        QVERIFY(header && full && center);
        QTRY_VERIFY(header->rect().contains(center->geometry()));
        QVERIFY(header->rect().contains(full->geometry()));
        QVERIFY(!full->geometry().intersects(center->geometry()));
    }

    void viewerStatsOverlay()
    {
        const QTemporaryDir settingsDirectory;
        QVERIFY(settingsDirectory.isValid());
        const auto settingsFormat = QSettings::defaultFormat();
        const auto settingsPath = QFileInfo(QSettings(QSettings::IniFormat, QSettings::UserScope,
                                                      "wwmm-settings-path").fileName()).absolutePath();
        const auto organization = QCoreApplication::organizationName();
        const QLocale locale;
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDirectory.path());
        QCoreApplication::setOrganizationName("WWMM Viewer Tests");
        QLocale::setDefault(QLocale::c());
        const auto restore = qScopeGuard([&] {
            QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsPath);
            QSettings::setDefaultFormat(settingsFormat);
            QCoreApplication::setOrganizationName(organization);
            QLocale::setDefault(locale);
        });

        DesktopViewer dialog(nullptr, true, true);
        auto *button = dialog.findChild<QPushButton *>("controlCenterButton");
        auto *toggle = dialog.findChild<QAction *>("toggleStatsOverlay");
        auto *overlay = dialog.findChild<QWidget *>("statsOverlay");
        auto *video = dialog.findChild<QWidget *>("videoContainer");
        auto *duration = dialog.findChild<QLabel *>("sessionDuration");
        auto *networkSignal = dialog.findChild<QLabel *>("networkSignal");
        QVERIFY(button && toggle && overlay && video && duration && networkSignal);
        QVERIFY(!button->menu() && dialog.sessionMenu());
        QVERIFY(toggle->isCheckable() && !toggle->isChecked());
        QVERIFY(overlay->isWindow() && overlay->testAttribute(Qt::WA_TranslucentBackground));
        QVERIFY(overlay->windowFlags().testFlag(Qt::WindowTransparentForInput));
        QVERIFY(overlay->windowFlags().testFlag(Qt::WindowDoesNotAcceptFocus));
        dialog.show();
        QVERIFY(!overlay->isVisible());
        toggle->trigger();
        QTRY_VERIFY(overlay->isVisible());
        QVERIFY(overlay->width() > 0 && overlay->width() <= 380 && overlay->height() > 100);
        QCOMPARE(overlay->pos(), video->mapToGlobal(QPoint(14, 14)));
        dialog.move(dialog.pos() + QPoint(26, 32));
        QTRY_COMPARE(overlay->pos(), video->mapToGlobal(QPoint(14, 14)));
        const auto waitingSignal = networkSignal->toolTip();
        const auto waitingIcon = networkSignal->pixmap().toImage();

        ConnectionStats stats;
        stats.tlsVersion = "TLS 1.3";
        stats.cipherSuite = "TLS_AES_128_GCM_SHA256";
        stats.peer = {QHostAddress("192.168.1.42"), 52183};
        stats.mediaBytesPerSecond = 1420000;
        stats.videoBitsPerSecond = 11400000;
        stats.quality = VideoQuality::QHD;
        stats.framesPerSecond = 60;
        stats.frameSize = {1920, 1080};
        stats.tcpConnectMs = 2.3;
        stats.peerOS = DesktopOS::windows;
        stats.audioEnabled = true;
        dialog.setConnectionStats(stats);
        const auto tcpSignal = networkSignal->toolTip();
        QVERIFY(tcpSignal != waitingSignal);
        QVERIFY(networkSignal->pixmap().toImage() != waitingIcon);

        stats.jitterMs = 38.0;
        stats.lossPercent = 0.25;
        const auto measuredStats = stats;
        dialog.setConnectionStats(stats);
        const auto measuredSignal = networkSignal->toolTip();
        const auto measuredIcon = networkSignal->pixmap().toImage();
        QVERIFY(measuredSignal != tcpSignal && measuredSignal != waitingSignal);
        auto overlayText = [overlay] {
            QStringList values;
            for (auto *label : overlay->findChildren<QLabel *>())
                values.append(label->text());
            return values.join(u'\n');
        };
        const auto text = overlayText();
        for (const QString &value : {QStringLiteral("TLS 1.3 + SRTP/UDP · 局域网 IPv4"),
                                     QStringLiteral("192.168.1.42:52183"), stats.cipherSuite,
                                     QStringLiteral("1.42 MB/s"), QStringLiteral("11.4 Mbps · 2K"),
                                     QStringLiteral("60 fps / 60 fps · 1920 × 1080"),
                                     QStringLiteral("2.3 ms / 38.0 ms / 0.25%"),
                                     QStringLiteral("H.264 硬编 (Media Foundation)"),
                                     QStringLiteral("Opus 48kHz (SRTP)")})
            QVERIFY2(text.contains(value), qPrintable(value));
        QVERIFY(text.contains(localOS() == DesktopOS::macOS ? "H.264 硬解 (VideoToolbox · Metal)"
                                                            : "H.264 硬解 (Media Foundation · D3D11)"));
        auto live = measuredStats;
        live.rttMs = 125.4;
        live.adaptiveReduced = true;
        dialog.setConnectionStats(live);
        QVERIFY(overlayText().contains("延迟 / 抖动 / 丢包"));
        QVERIFY(overlayText().contains("125.4 ms / 38.0 ms / 0.25%"));
        QVERIFY(overlayText().contains("11.4 Mbps · 2K · 自适应降档"));
        QVERIFY(networkSignal->toolTip().contains("125.4 ms"));
        QVERIFY(networkSignal->toolTip().contains("自适应降档"));
        QVERIFY(networkSignal->pixmap().toImage() != measuredIcon);
        dialog.setConnectionStats(stats);
        dialog.resize(360, dialog.height());
        QTRY_VERIFY(overlay->width() <= video->width() - 28);
        const int narrowHeight = overlay->height();
        stats.cipherSuite = QString(80, u'A');
        dialog.setConnectionStats(stats);
        QVERIFY(overlay->height() > narrowHeight);
        QVERIFY(overlay->width() <= video->width() - 28);
        stats.cipherSuite = measuredStats.cipherSuite;

        dialog.pictureShown();
        stats.framesPerSecond = 0;
        stats.mediaBytesPerSecond = 0;
        stats.videoBitsPerSecond = 0;
        stats.jitterMs.reset();
        stats.lossPercent.reset();
        stats.peerOS = DesktopOS::macOS;
        stats.audioEnabled = false;
        dialog.setConnectionStats(stats);
        QVERIFY(overlayText().contains("0 fps（静止保持）"));
        QVERIFY(overlayText().contains("H.264 硬编 (VideoToolbox)"));
        QVERIFY(overlayText().contains("未开启"));
        QVERIFY(overlayText().contains("2.3 ms / 38.0 ms / 0.25%"));
        QCOMPARE(networkSignal->toolTip(), measuredSignal);
        QCOMPARE(networkSignal->pixmap().toImage(), measuredIcon);

        QTRY_VERIFY(duration->text() != "00:00:00");
        dialog.showInterrupted(QStringLiteral("等待重连"), true);
        QVERIFY(toggle->isChecked() && !overlay->isVisible());
        QVERIFY(overlayText().contains("— / — / —"));
        QCOMPARE(networkSignal->toolTip(), QStringLiteral("桌面连接已中断"));
        dialog.showDesktop(true);
        QCOMPARE(duration->text(), QStringLiteral("00:00:00"));
        QTRY_VERIFY(overlay->isVisible());
        QCOMPARE(networkSignal->toolTip(), waitingSignal);
        dialog.setConnectionStats(stats);
        QVERIFY(overlayText().contains("2.3 ms / — / —"));
        QCOMPARE(networkSignal->toolTip(), tcpSignal);
        dialog.setConnectionStats(measuredStats);
        dialog.showDesktop(true);
        QVERIFY(overlayText().contains("— / — / —"));
        QCOMPARE(networkSignal->toolTip(), waitingSignal);
        dialog.showMinimized();
        QTRY_VERIFY(!overlay->isVisible());
        dialog.showNormal();
        QTRY_VERIFY(overlay->isVisible());
        dialog.hide();
        QVERIFY(!overlay->isVisible());
        dialog.show();
        QTRY_VERIFY(overlay->isVisible());
        QVERIFY(DesktopViewer().findChild<QAction *>("toggleStatsOverlay")->isChecked());
        toggle->trigger();
        QVERIFY(!toggle->isChecked() && !overlay->isVisible());
    }

    void viewerTransferMenuOrder()
    {
        Node node("传输测试");
        SessionData data(node.store, nullptr);
        DesktopViewer dialog(nullptr, true, true);
        auto *menu = dialog.sessionMenu();
        auto *stats = dialog.findChild<QAction *>("toggleStatsOverlay");
        auto *sound = dialog.findChild<QAction *>("remoteSound");
        QVERIFY(stats && sound);
        const auto original = menu->actions();
        QCOMPARE(original.last()->text(), QStringLiteral("结束控制"));
        {
            TransferBar transfer(data, &dialog, &dialog);
            const auto actions = menu->actions();
            const auto clipboard = actions.indexOf(sound) + 1;
            QVERIFY(actions.at(clipboard)->text().startsWith("同步"));
            QCOMPARE(actions.at(clipboard + 1)->text(), QStringLiteral("发送文件…"));
            QVERIFY(clipboard + 1 < actions.indexOf(stats));
            QCOMPARE(actions.last(), original.last());
        }
        QCOMPARE(menu->actions(), original);
    }

    void viewerShortcutMenu()
    {
        DesktopViewer dialog(nullptr, true);
        auto *menu = dialog.findChild<QMenu *>("remoteShortcutsMenu");
        QVERIFY(menu && !menu->isEnabled());
        QCOMPARE(menu->actions().size(), 5);
        dialog.pictureShown();
        QVERIFY(menu->isEnabled());
        QSignalSpy shortcuts(&dialog, &DesktopViewer::remoteShortcutRequested);
        QSignalSpy switchApp(&dialog, &DesktopViewer::switchRequested);
        for (auto *action : menu->actions())
            action->trigger();
        QCOMPARE(shortcuts.size(), 5);
        QCOMPARE(switchApp.size(), 1);
        using enum RemoteShortcut;
        const QList<RemoteShortcut> expected{SwitchApp, LockScreen, Search, Overview, ShowDesktop};
        for (qsizetype i = 0; i < expected.size(); ++i)
            QCOMPARE(shortcuts.at(i).first().value<RemoteShortcut>(), expected.at(i));
        dialog.showInterrupted("等待重连", true);
        QVERIFY(!menu->isEnabled());
        QVERIFY(!DesktopViewer().findChild<QMenu *>("remoteShortcutsMenu"));
    }

    void viewerControlCenterPopup()
    {
        const IsolatedViewerSettings settings;
        QVERIFY(settings.isValid());
        QAction localCursor, remoteCursor, dynamicCursor(QStringLiteral("动态同步远端光标")), macKeys;
        for (auto *action : {&localCursor, &remoteCursor, &dynamicCursor, &macKeys})
            action->setCheckable(true);
        dynamicCursor.setChecked(true);
        DesktopViewer dialog(nullptr, true, true, {&localCursor, &remoteCursor, &dynamicCursor}, &macKeys);
        auto *quickButton = dialog.findChild<QPushButton *>("quickActionsButton");
        auto *headerFull = dialog.findChild<QPushButton *>("headerFullScreenButton");
        auto *center = dialog.findChild<QPushButton *>("controlCenterButton");
        auto *popup = dialog.findChild<QWidget *>("controlCenterPopup");
        auto *quickPopup = dialog.findChild<QWidget *>("quickActionsPopup");
        auto *quality = dialog.findChild<QMenu *>("qualityMenu");
        auto *original = dialog.findChild<QAction *>("originalPixels");
        auto *sound = dialog.findChild<QAction *>("remoteSound");
        auto *stats = dialog.findChild<QAction *>("toggleStatsOverlay");
        auto *ballAction = dialog.findChild<QAction *>("toggleFullscreenBall");
        QVERIFY(quickButton && headerFull && center && popup && quickPopup && quality && original && sound && stats &&
                ballAction);
        QVERIFY(!center->menu() && dialog.sessionMenu()->actions().contains(original));
        QVERIFY(dialog.sessionMenu()->actions().contains(&macKeys));
        QVERIFY(popup->windowType() == Qt::Popup && popup->testAttribute(Qt::WA_TranslucentBackground));
        QVERIFY(popup->windowFlags().testFlag(Qt::FramelessWindowHint));
        QVERIFY(popup->windowFlags().testFlag(Qt::NoDropShadowWindowHint));
        QVERIFY(quickPopup->windowType() == Qt::Popup && quickPopup->testAttribute(Qt::WA_TranslucentBackground));
        QVERIFY(quickPopup->windowFlags().testFlag(Qt::FramelessWindowHint));
        QVERIFY(quickPopup->windowFlags().testFlag(Qt::NoDropShadowWindowHint));
        // 快捷操作已移出控制中心，改为顶部独立下拉弹窗。
        QVERIFY(!popup->findChild<QPushButton *>("sendFileButton"));
        QVERIFY(!popup->findChild<QPushButton *>("quickShortcutSwitchApp"));
        auto *fullHd = popup->findChild<QPushButton *>("quality1080p");
        auto *quadHd = popup->findChild<QPushButton *>("quality1440p");
        auto *fourK = popup->findChild<QPushButton *>("quality4K");
        auto *adaptive = popup->findChild<QLabel *>("adaptiveQualityNotice");
        auto *fitButton = popup->findChild<QPushButton *>("fitWindowButton");
        auto *originalButton = popup->findChild<QPushButton *>("originalPixelsButton");
        auto *soundSwitch = popup->findChild<QCheckBox *>("remoteSoundSwitch");
        auto *ballSwitch = popup->findChild<QCheckBox *>("fullscreenBallSwitch");
        auto *statsSwitch = popup->findChild<QCheckBox *>("statsOverlaySwitch");
        auto *dynamicSwitch = popup->findChild<QCheckBox *>("dynamicCursorSwitch");
        auto *localSwitch = popup->findChild<QCheckBox *>("localCursorSwitch");
        auto *remoteSwitch = popup->findChild<QCheckBox *>("remoteCursorSwitch");
        auto *macSwitch = popup->findChild<QCheckBox *>("macKeysSwitch");
        auto *clipboard = popup->findChild<QCheckBox *>("sessionClipboardSyncSwitch");
        auto *automatic = popup->findChild<QCheckBox *>("autoClipboardSyncSwitch");
        auto *send = quickPopup->findChild<QPushButton *>("sendFileButton");
        auto *switchApp = quickPopup->findChild<QPushButton *>("quickShortcutSwitchApp");
        auto *overview = quickPopup->findChild<QPushButton *>("quickShortcutOverview");
        QVERIFY(fullHd && quadHd && fourK && adaptive && fitButton && originalButton && soundSwitch && ballSwitch &&
                statsSwitch);
        QVERIFY(dynamicSwitch && localSwitch && remoteSwitch && macSwitch && clipboard && automatic && send &&
                switchApp && overview);
        QVERIFY(ballAction->isChecked() && ballSwitch->isChecked());

        const QRect screen = dialog.screen()->availableGeometry();
        dialog.resize(qMin(720, screen.width() - 40), 440);
        dialog.move(screen.topLeft() + QPoint(12, 12));
        dialog.setDisplays({{10, "显示屏 1", {1920, 1080}, true, {}}}, 10);
        dialog.pictureShown();
        dialog.show();
        QTRY_VERIFY(quickButton->x() < headerFull->x() && headerFull->x() < center->x());
        QTest::mouseClick(center, Qt::LeftButton);
        QTRY_VERIFY(popup->isVisible());
        const auto anchor = center->mapToGlobal(QPoint(center->width(), center->height()));
        QCOMPARE(popup->x() + popup->width(), anchor.x());
        QCOMPARE(popup->y(), anchor.y() + 4);
        QVERIFY(fullHd->isChecked() && fitButton->isChecked() && adaptive->isHidden());
        QVERIFY(clipboard->isHidden() && automatic->isHidden() && send->isHidden());
        QCOMPARE(dynamicSwitch->text(), dynamicCursor.text());
        QVERIFY(dynamicSwitch->isVisible() && dynamicSwitch->isEnabled() && dynamicSwitch->isChecked());
        QVERIFY(dynamicSwitch->y() < localSwitch->y());
        QTest::mouseClick(dynamicSwitch, Qt::LeftButton);
        QVERIFY(!dynamicCursor.isChecked() && !dynamicSwitch->isChecked());
        dynamicCursor.setEnabled(false);
        QVERIFY(!dynamicSwitch->isEnabled());
        dynamicCursor.setVisible(false);
        QVERIFY(dynamicSwitch->isHidden());

        QSignalSpy qualityRequests(&dialog, &DesktopViewer::qualityRequested);
        quality->actions().at(3)->trigger();
        QVERIFY(fourK->isChecked() && !fullHd->isChecked());
        QTest::mouseClick(quadHd, Qt::LeftButton);
        QCOMPARE(qualityRequests.size(), 2);
        QCOMPARE(qualityRequests.last().first().value<VideoQuality>(), VideoQuality::QHD);
        QVERIFY(quality->actions().at(2)->isChecked() && !fourK->isChecked());
        dialog.showQuality(VideoQuality::QHD, VideoQuality::HD);
        QVERIFY(adaptive->isVisible());
        QCOMPARE(adaptive->text(), QStringLiteral("当前自适应 720P"));

        original->trigger();
        QVERIFY(originalButton->isChecked() && !fitButton->isChecked());
        QTest::mouseClick(fitButton, Qt::LeftButton);
        QVERIFY(!original->isChecked() && !dialog.inputSurface()->viewport().originalPixels);
        QTest::mouseClick(originalButton, Qt::LeftButton);
        QVERIFY(original->isChecked() && dialog.inputSurface()->viewport().originalPixels);

        QSignalSpy soundRequests(&dialog, &DesktopViewer::soundRequested);
        dialog.showSound(true, false);
        QVERIFY(soundSwitch->isChecked());
        QCOMPARE(soundSwitch->text(), QStringLiteral("等待共享端开启声音"));
        QTest::mouseClick(soundSwitch, Qt::LeftButton);
        QVERIFY(!sound->isChecked() && popup->isVisible());
        QCOMPARE(soundRequests.last().first().toBool(), false);
        QTest::mouseClick(ballSwitch, Qt::LeftButton);
        QVERIFY(!ballAction->isChecked() && !QSettings().value("viewer/fullscreenFloatingBall", true).toBool() &&
                popup->isVisible());
        QTest::mouseClick(ballSwitch, Qt::LeftButton);
        QVERIFY(ballAction->isChecked() && QSettings().value("viewer/fullscreenFloatingBall", false).toBool() &&
                popup->isVisible());
        stats->trigger();
        QVERIFY(statsSwitch->isChecked() && popup->isVisible());
        QTest::mouseClick(statsSwitch, Qt::LeftButton);
        QVERIFY(!stats->isChecked() && popup->isVisible());
        localCursor.setChecked(true);
        remoteCursor.setEnabled(false);
        QVERIFY(localSwitch->isChecked() && !remoteSwitch->isEnabled());
        QTest::mouseClick(localSwitch, Qt::LeftButton);
        QTest::mouseClick(macSwitch, Qt::LeftButton);
        QVERIFY(!localCursor.isChecked() && macKeys.isChecked() && popup->isVisible());

        // 验证独立快捷操作弹窗的双行展示（名称 + 快捷键）以及跨平台快捷键适配。
        dialog.setPeerOS(DesktopOS::macOS);
        QCOMPARE(switchApp->text(), QStringLiteral("切换应用"));
        QCOMPARE(switchApp->property("shortcutText").toString(), QStringLiteral("⌘ Tab"));
        QCOMPARE(overview->text(), QStringLiteral("调度中心"));
        QCOMPARE(overview->property("shortcutText").toString(), QStringLiteral("⌃ ↑"));
        dialog.setPeerOS(DesktopOS::windows);
        QCOMPARE(switchApp->property("shortcutText").toString(), QStringLiteral("Alt + Tab"));
        QCOMPARE(overview->text(), QStringLiteral("任务视图"));
        QCOMPARE(overview->property("shortcutText").toString(), QStringLiteral("Win + Tab"));

        Node node("传输动作");
        SessionData data(node.store, nullptr);
        {
            TransferBar transfer(data, &dialog, &dialog);
            auto *clipboardAction = transfer.findChild<QAction *>("sessionClipboardSync");
            auto *autoAction = transfer.findChild<QAction *>("autoClipboardSync");
            auto *sendAction = transfer.findChild<QAction *>("sessionSendFile");
            QVERIFY(clipboardAction && autoAction && sendAction && dialog.sessionMenu()->actions().contains(sendAction));
            QTRY_VERIFY(clipboard->isVisible() && automatic->isVisible());
            QVERIFY(!clipboard->isEnabled());
            clipboardAction->setEnabled(true);
            clipboardAction->setChecked(true);
            QVERIFY(clipboard->isEnabled() && clipboard->isChecked());
            QTest::mouseClick(clipboard, Qt::LeftButton);
            QVERIFY(!clipboardAction->isChecked() && popup->isVisible());
            autoAction->trigger();
            QVERIFY(automatic->isChecked() && TransferBar::autoClipboardSync());
            QTest::mouseClick(automatic, Qt::LeftButton);
            QVERIFY(!autoAction->isChecked() && !TransferBar::autoClipboardSync() && popup->isVisible());
            popup->hide();

            // 点击顶栏快捷操作按钮弹出快捷命令面板，验证发送文件按钮。
            QTest::mouseClick(quickButton, Qt::LeftButton);
            QTRY_VERIFY(quickPopup->isVisible() && send->isVisible());
            QVERIFY(!send->isEnabled());
            sendAction->setEnabled(true);
            QCOMPARE(send->text(), QStringLiteral("发送文件"));
            QCOMPARE(send->property("shortcutText").toString(), QStringLiteral("选择文件"));
            QSignalSpy sendRequests(sendAction, &QAction::triggered);
            QTest::mouseClick(send, Qt::LeftButton);
            QVERIFY(!quickPopup->isVisible());
            QCOMPARE(sendRequests.size(), 1);
            TransferBar::setAutoClipboardSync(true);
            QTest::mouseClick(center, Qt::LeftButton);
            QTRY_VERIFY(popup->isVisible());
            QVERIFY(automatic->isChecked() && autoAction->isChecked());
            popup->hide();
        }
        QTRY_VERIFY(clipboard->isHidden() && automatic->isHidden() && send->isHidden());

        QTest::mouseClick(quickButton, Qt::LeftButton);
        QTRY_VERIFY(quickPopup->isVisible());
        const auto quickAnchor = quickButton->mapToGlobal(QPoint(quickButton->width(), quickButton->height()));
        QCOMPARE(quickPopup->y(), quickAnchor.y() + 4);
        QSignalSpy shortcuts(&dialog, &DesktopViewer::remoteShortcutRequested);
        QTest::mouseClick(switchApp, Qt::LeftButton);
        QVERIFY(!quickPopup->isVisible());
        QCOMPARE(shortcuts.last().first().value<RemoteShortcut>(), RemoteShortcut::SwitchApp);
        QTest::mouseClick(center, Qt::LeftButton);
        auto *end = popup->findChild<QPushButton *>("endSessionButton");
        QVERIFY(end && end->isVisible());
        QSignalSpy accepted(&dialog, &QDialog::accepted);
        QTest::mouseClick(end, Qt::LeftButton);
        QCOMPARE(accepted.size(), 1);
    }

    void viewerQualityResolutionInfo()
    {
        const IsolatedViewerSettings settings;
        QVERIFY(settings.isValid());
        DesktopViewer dialog(nullptr, false, true);
        auto *center = dialog.findChild<QPushButton *>("controlCenterButton");
        auto *popup = dialog.findChild<QWidget *>("controlCenterPopup");
        QVERIFY(center && popup);
        auto *info = popup->findChild<QLabel *>("qualityResolutionInfo");
        auto *fourK = popup->findChild<QPushButton *>("quality4K");
        QVERIFY(info && fourK && info->isHidden());
        QCOMPARE(fourK->toolTip(), QStringLiteral("原画（最高 4K）"));
        QList<DesktopDisplay> displays{{1, "主屏", {1920, 1200}, true, {}}, {2, "副屏", {2560, 1600}, false, {}}};
        dialog.setDisplays(displays, 1);
        QVERIFY(info->isHidden());
        dialog.inputSurface()->setPictureSize({1920, 1200});
        dialog.show();
        center->click();
        QTRY_VERIFY(info->isVisible());
        QCOMPARE(info->text(), QStringLiteral("1920 × 1200 · 原画"));

        dialog.setDisplays(displays, 2);
        QCOMPARE(info->text(), QStringLiteral("1920 × 1200（源 2560 × 1600）"));
        ConnectionStats stats;
        stats.frameSize = {2558, 1598};
        dialog.setConnectionStats(stats);
        QCOMPARE(info->text(), QStringLiteral("2558 × 1598 · 原画"));
        stats.frameSize.setHeight(1597);
        dialog.setConnectionStats(stats);
        QCOMPARE(info->text(), QStringLiteral("2558 × 1597（源 2560 × 1600）"));

        displays[1].pixels = {2560, 1440};
        dialog.setDisplays(displays, 2);
        QCOMPARE(info->text(), QStringLiteral("2558 × 1597（源 2560 × 1440）"));
        dialog.inputSurface()->setPictureSize({2560, 1440});
        QCOMPARE(info->text(), QStringLiteral("2560 × 1440 · 原画"));
        dialog.setDisplays({}, 0);
        QCOMPARE(info->text(), QStringLiteral("2560 × 1440"));
        dialog.inputSurface()->changeDisplay();
        QVERIFY(info->isHidden() && info->text().isEmpty());
    }

    void viewerRemoteCursorShape()
    {
        const IsolatedViewerSettings settings;
        QVERIFY(settings.isValid());
        DesktopViewer viewer(nullptr, true, true);
        auto *video = viewer.findChild<QWidget *>("videoContainer");
        QVERIFY(video);
        auto *surface = viewer.inputSurface();
        const auto shape = testViewerCursor();
        viewer.setRemoteCursorShape(shape);
        QCOMPARE(video->cursor().shape(), Qt::BitmapCursor);
        QCOMPARE(surface->cursor().shape(), Qt::BitmapCursor);
        const qreal viewerDpr = qBound(1.0, surface->devicePixelRatio(), 4.0);
        const auto pixmap = surface->cursor().pixmap();
        QCOMPARE(pixmap.size(), QSize(qRound(16 * viewerDpr), qRound(12 * viewerDpr)));
        QCOMPARE(pixmap.devicePixelRatio(), viewerDpr);
        QCOMPARE(surface->cursor().hotSpot(), QPoint(4, 3));
        const auto bitmap = pixmap.cacheKey();

        CursorShape hidden;
        hidden.visible = false;
        viewer.setRemoteCursorShape(hidden);
        QCOMPARE(video->cursor().shape(), Qt::BlankCursor);
        QCOMPARE(surface->cursor().shape(), Qt::BlankCursor);
        viewer.setRemoteCursorShape(shape);
        QCOMPARE(surface->cursor().pixmap().cacheKey(), bitmap);
        viewer.setLocalCursorVisible(false);
        QCOMPARE(surface->cursor().shape(), Qt::BitmapCursor);
        viewer.clearRemoteCursorShape();
        QCOMPARE(surface->cursor().shape(), Qt::BlankCursor);
        viewer.setLocalCursorVisible(true);
        QCOMPARE(video->cursor().shape(), Qt::ArrowCursor);

        auto invalid = shape;
        invalid.png = "invalid";
        invalid.hash = computeCursorShapeHash(invalid);
        viewer.setRemoteCursorShape(shape);
        viewer.setRemoteCursorShape(invalid);
        QCOMPARE(video->cursor().shape(), Qt::ArrowCursor);
        QCOMPARE(surface->cursor().shape(), Qt::ArrowCursor);

        auto wrongSize = shape;
        --wrongSize.width;
        wrongSize.hash = computeCursorShapeHash(wrongSize);
        viewer.setRemoteCursorShape(shape);
        viewer.setRemoteCursorShape(wrongSize);
        QCOMPARE(surface->cursor().shape(), Qt::ArrowCursor);

        viewer.setRemoteCursorShape(shape);
        viewer.showInterrupted("中断", true);
        QCOMPARE(surface->cursor().shape(), Qt::ArrowCursor);
        viewer.setRemoteCursorShape(hidden);
        viewer.showDesktop(true);
        QCOMPARE(surface->cursor().shape(), Qt::ArrowCursor);
    }

    void independentDesktopViewer()
    {
        const IsolatedViewerSettings settings;
        QVERIFY(settings.isValid());
        Node viewer("查看端"), host("共享端");
        QVERIFY(!host.links.isEmpty());
        QString error;
        QVERIFY(viewer.store.open(error) && host.store.open(error));
        host.probe.setReceiving(true);
        QVERIFY(viewer.store.remember(host.store.publicKey(), host.name, error));
        QVERIFY(host.store.remember(viewer.store.publicKey(), viewer.name, error));
        Discovery discovery(viewer.probe, viewer.store.publicKey(), viewer.name,
                            [](QObject *parent) { return new FakeDns(parent); });
        const auto capabilities = [] { return VideoCodecCapabilities{}; };

        for (const bool closeViewer : {true, false}) {
            DesktopSession view(viewer.probe, viewer.store, {}, nullptr, capabilities);
            DesktopSession share(host.probe, host.store, [](QString &) { return true; }, nullptr, capabilities);
            QWidget controlCenter;
            QVBoxLayout layout(&controlCenter);
            QMenu settingsMenu;
            auto controls = std::make_unique<DesktopControls>(view, discovery, &settingsMenu, &controlCenter);
            layout.addWidget(controls.get());
            controlCenter.show();
            QVERIFY(controlCenter.isVisible());
            DesktopTransportTest::startUiSession(view, share, host.links.first(), host.store.publicKey());
            QTRY_COMPARE(share.state(), DesktopSession::Requested);
            share.accept();
            QTRY_COMPARE(view.state(), DesktopSession::Viewing);
            QPointer<DesktopViewer> dialog(controls->viewer());
            QVERIFY(dialog && dialog->isVisible() && dialog->isWindow());
            QCOMPARE(dialog->parentWidget(), nullptr);
            const auto flags = dialog->windowFlags();
            QVERIFY(flags.testFlag(Qt::Window) && flags.testFlag(Qt::WindowMinMaxButtonsHint) &&
                    flags.testFlag(Qt::WindowCloseButtonHint));
            QVERIFY(!dialog->windowIcon().isNull());

            controlCenter.hide();
            QVERIFY(controlCenter.isHidden() && dialog->isVisible());
            QCOMPARE(view.state(), DesktopSession::Viewing);
            QVERIFY(hasVisibleAppWindow() && !shouldShowDevicesOnActivate());
            controlCenter.show();
            QVERIFY(controlCenter.close());
            QVERIFY(controlCenter.isHidden() && dialog->isVisible());
            QCOMPARE(view.state(), DesktopSession::Viewing);
            QVERIFY(hasVisibleAppWindow() && !shouldShowDevicesOnActivate());
            if (closeViewer) {
                controlCenter.show();
                QVERIFY(dialog->close());
                QTRY_COMPARE(view.state(), DesktopSession::Idle);
                QVERIFY(!controls->viewer());
                QTRY_VERIFY(dialog.isNull());
                QVERIFY(controlCenter.isVisible());
            } else {
                controls.reset();
                QVERIFY(dialog.isNull());
                view.stop();
            }
            QTRY_COMPARE(share.state(), DesktopSession::Idle);
        }
    }

    void viewerPhysicalKeyPassthroughControls()
    {
        const IsolatedViewerSettings settings;
        QVERIFY(settings.isValid());
        const auto key = QStringLiteral("viewer/passthroughPhysicalKeys");
        QVERIFY(!QSettings().contains(key));
        Node viewer("查看端"), host("共享端");
        QVERIFY(!host.links.isEmpty());
        QString error;
        QVERIFY(viewer.store.open(error) && host.store.open(error));
        host.probe.setReceiving(true);
        QVERIFY(viewer.store.remember(host.store.publicKey(), host.name, error));
        QVERIFY(host.store.remember(viewer.store.publicKey(), viewer.name, error));
        const auto capabilities = [] { return VideoCodecCapabilities{}; };
        DesktopSession view(viewer.probe, viewer.store, {}, nullptr, capabilities);
        DesktopSession share(host.probe, host.store, [](QString &) { return true; }, nullptr, capabilities);
        Discovery discovery(viewer.probe, viewer.store.publicKey(), viewer.name,
                            [](QObject *parent) { return new FakeDns(parent); });
        QWidget window;
        QMenu menu;
        auto controls = std::make_unique<DesktopControls>(view, discovery, &menu, &window);
        auto *action = controls->findChild<QAction *>("physicalKeyPassthrough");
        QVERIFY(action && menu.actions().contains(action) && action->isCheckable());
        QVERIFY(action->isChecked());
        QCOMPARE(action->text(), QStringLiteral("始终透传物理按键"));
        QCOMPARE(action->toolTip(), QStringLiteral("由被控端输入法处理打字和中文组词，避免切换软件时输入法失效"));

        DesktopTransportTest::startUiSession(view, share, host.links.first(), host.store.publicKey());
        QTRY_COMPARE(share.state(), DesktopSession::Requested);
        share.accept();
        QTRY_COMPARE(view.state(), DesktopSession::Viewing);
        const QPointer<DesktopViewer> dialog(controls->viewer());
        QVERIFY(dialog);
        const auto sessionActions = dialog->sessionMenu()->actions();
        const auto actionIndex = sessionActions.indexOf(action);
        QVERIFY(actionIndex >= 0);
        auto *surface = dialog->inputSurface();
        QVERIFY(surface->physicalKeyPassthrough());

        auto *center = dialog->findChild<QPushButton *>("controlCenterButton");
        auto *popup = dialog->findChild<QWidget *>("controlCenterPopup");
        QVERIFY(center && popup);
        auto *physicalKeys = popup->findChild<QCheckBox *>("physicalKeysSwitch");
        QVERIFY(physicalKeys);
        center->click();
        QTRY_VERIFY(popup->isVisible());
        QVERIFY(physicalKeys->isVisible() && physicalKeys->isEnabled() && physicalKeys->isChecked());
        QCOMPARE(physicalKeys->text(), action->text());
        QCOMPARE(physicalKeys->toolTip(), action->toolTip());

        action->setChecked(false);
        QVERIFY(!physicalKeys->isChecked() && !surface->physicalKeyPassthrough());
        QVERIFY(!QSettings().value(key, true).toBool());

        sessionActions.at(actionIndex)->trigger();
        QVERIFY(action->isChecked() && physicalKeys->isChecked() && surface->physicalKeyPassthrough());
        QVERIFY(QSettings().value(key, false).toBool());

        physicalKeys->click();
        QVERIFY(!action->isChecked() && !physicalKeys->isChecked() && !surface->physicalKeyPassthrough());
        QVERIFY(!QSettings().value(key, true).toBool());

        popup->hide();
        view.stop();
        QTRY_COMPARE(share.state(), DesktopSession::Idle);
        QTRY_VERIFY(dialog.isNull());
        controls.reset();
        DesktopControls restored(view, discovery, &menu, &window);
        auto *saved = restored.findChild<QAction *>("physicalKeyPassthrough");
        QVERIFY(saved && !saved->isChecked());
    }

    void viewerDynamicCursorControls()
    {
        const IsolatedViewerSettings settings;
        QVERIFY(settings.isValid());
        QSettings().setValue("viewer/showLocalCursor", false);
        Node viewer("查看端"), host("共享端");
        QVERIFY(!host.links.isEmpty());
        QString error;
        QVERIFY(viewer.store.open(error) && host.store.open(error));
        host.probe.setReceiving(true);
        QVERIFY(viewer.store.remember(host.store.publicKey(), host.name, error));
        QVERIFY(host.store.remember(viewer.store.publicKey(), viewer.name, error));
        const auto capabilities = [] { return VideoCodecCapabilities{}; };
        DesktopSession view(viewer.probe, viewer.store, {}, nullptr, capabilities);
        DesktopSession share(host.probe, host.store, [](QString &) { return true; }, nullptr, capabilities);
        Discovery discovery(viewer.probe, viewer.store.publicKey(), viewer.name,
                            [](QObject *parent) { return new FakeDns(parent); });
        QWidget window;
        QMenu menu;
        DesktopControls controls(view, discovery, &menu, &window);
        auto *action = controls.findChild<QAction *>("dynamicCursor");
        QVERIFY(action && menu.actions().contains(action) && action->isChecked());
        QCOMPARE(view.state(), DesktopSession::Idle);
        QAction *localCursorAction = nullptr;
        QAction *remoteCursorAction = nullptr;
        for (auto *menuAction : menu.actions()) {
            if (menuAction->text() == QStringLiteral("是否显示本机鼠标"))
                localCursorAction = menuAction;
            else if (menuAction->text() == QStringLiteral("是否显示远程鼠标"))
                remoteCursorAction = menuAction;
        }
        QVERIFY(localCursorAction && remoteCursorAction);
        QVERIFY(!localCursorAction->isEnabled() && !remoteCursorAction->isEnabled());
        QVERIFY(localCursorAction->toolTip().contains(QStringLiteral("动态同步远端光标")));
        QVERIFY(remoteCursorAction->toolTip().contains(QStringLiteral("动态同步远端光标")));
        action->trigger();
        QVERIFY(!action->isChecked());
        QVERIFY(localCursorAction->isEnabled() && remoteCursorAction->isEnabled());
        action->trigger();
        QVERIFY(action->isChecked());
        QVERIFY(!localCursorAction->isEnabled() && !remoteCursorAction->isEnabled());

        DesktopTransportTest::startUiSession(view, share, host.links.first(), host.store.publicKey());
        QTRY_COMPARE(share.state(), DesktopSession::Requested);
        share.accept();
        QTRY_COMPARE(view.state(), DesktopSession::Viewing);
        QTRY_VERIFY(!share.captureCursorVisible());
        QVERIFY(view.prefersRemoteCursor());

        auto *dialog = controls.viewer();
        QVERIFY(dialog && dialog->isWindow() && dialog->windowFlags().testFlag(Qt::Window));
        QCOMPARE(dialog->parentWidget(), nullptr);
        auto *center = dialog->findChild<QPushButton *>("controlCenterButton");
        auto *popup = dialog->findChild<QWidget *>("controlCenterPopup");
        QVERIFY(center && popup);
        auto *dynamic = popup->findChild<QCheckBox *>("dynamicCursorSwitch");
        auto *local = popup->findChild<QCheckBox *>("localCursorSwitch");
        auto *remote = popup->findChild<QCheckBox *>("remoteCursorSwitch");
        QVERIFY(dynamic && local && remote);
        center->click();
        QTRY_VERIFY(popup->isVisible());
        QCOMPARE(dynamic->text(), action->text());
        QVERIFY(dynamic->isVisible() && dynamic->isEnabled() && dynamic->isChecked());
        QVERIFY(dynamic->y() < local->y());
        QVERIFY(!local->isEnabled() && !remote->isEnabled());
        QVERIFY(local->toolTip().contains(action->text()) && remote->toolTip().contains(action->text()));
        QVERIFY(!local->isChecked() && remote->isChecked());

        const auto shape = testViewerCursor();
        share.sendCursorShape(shape);
        QTRY_COMPARE(dialog->inputSurface()->cursor().shape(), Qt::BitmapCursor);
        dynamic->click();
        QVERIFY(!action->isChecked() && !QSettings().value("viewer/dynamicCursor", true).toBool());
        QVERIFY(local->isEnabled() && remote->isEnabled());
        QTRY_VERIFY(share.captureCursorVisible());
        QCOMPARE(dialog->inputSurface()->cursor().shape(), Qt::BlankCursor);

        remote->click();
        QTRY_VERIFY(!share.captureCursorVisible());
        QVERIFY(!view.prefersRemoteCursor());
        QSignalSpy received(&view, &DesktopSession::cursorShapeReceived);
        share.sendCursorShape(shape);
        QTRY_COMPARE(received.size(), 1);
        QCOMPARE(dialog->inputSurface()->cursor().shape(), Qt::BlankCursor);
        dynamic->click();
        QVERIFY(action->isChecked() && QSettings().value("viewer/dynamicCursor", false).toBool());
        QCOMPARE(dialog->inputSurface()->cursor().shape(), Qt::BitmapCursor);

        share.reportCursorUnavailable();
        QTRY_VERIFY(!dynamic->isEnabled());
        QVERIFY(dynamic->isVisible() && dynamic->isChecked());
        QVERIFY(local->isEnabled() && !remote->isEnabled());
        QVERIFY(!view.prefersRemoteCursor() && view.captureCursorVisible());
        QCOMPARE(dialog->inputSurface()->cursor().shape(), Qt::BlankCursor);
        action->setVisible(false);
        QVERIFY(dynamic->isHidden());
    }

    void viewerCapsLockButton()
    {
        const IsolatedViewerSettings settings;
        QVERIFY(settings.isValid());
        DesktopViewer dialog(nullptr, true);
        auto *capsLock = dialog.findChild<QPushButton *>("headerCapsLockButton");
        auto *fullScreen = dialog.findChild<QPushButton *>("headerFullScreenButton");
        auto *quickActions = dialog.findChild<QPushButton *>("quickActionsButton");
        QVERIFY(capsLock && fullScreen && quickActions);
        dialog.show();
        QTRY_VERIFY(capsLock->isVisible());
        QVERIFY(quickActions->geometry().right() < capsLock->x());
        QVERIFY(capsLock->geometry().right() < fullScreen->x());
        QCOMPARE(capsLock->text(), QStringLiteral("大写"));
        QVERIFY(!capsLock->icon().isNull());

        const auto verifyState = [&](std::optional<bool> enabled, const QString &state, const QString &tip,
                                     const QString &name) {
            dialog.setRemoteCapsLock(enabled);
            QCOMPARE(capsLock->property("capsLockState").toString(), state);
            QCOMPARE(capsLock->toolTip(), tip);
            QCOMPARE(capsLock->accessibleName(), name);
        };
        verifyState(std::nullopt, QStringLiteral("unknown"), QStringLiteral("点击切换远端大写锁定"),
                    QStringLiteral("切换远端大写锁定"));
        verifyState(false, QStringLiteral("off"), QStringLiteral("远端大写锁定已关闭（点击开启）"),
                    QStringLiteral("远端大写锁定已关闭"));
        verifyState(true, QStringLiteral("on"), QStringLiteral("远端大写锁定已开启（点击关闭）"),
                    QStringLiteral("远端大写锁定已开启"));

        DesktopViewer readOnly;
        readOnly.show();
        QVERIFY(!readOnly.findChild<QPushButton *>("headerCapsLockButton"));
    }

    void viewerCapsLockSession_data()
    {
        QTest::addColumn<int>("version");
        QTest::newRow("v21-control") << 21;
        QTest::newRow("v20-control") << 20;
    }

    void viewerCapsLockSession()
    {
        QFETCH(int, version);
        const IsolatedViewerSettings settings;
        QVERIFY(settings.isValid());
        Node viewer("查看端"), host("共享端");
        QVERIFY(!host.links.isEmpty());
        QString error;
        QVERIFY(viewer.store.open(error) && host.store.open(error));
        host.probe.setReceiving(true);
        QVERIFY(viewer.store.remember(host.store.publicKey(), host.name, error));
        QVERIFY(host.store.remember(viewer.store.publicKey(), viewer.name, error));
        const auto capabilities = [] { return VideoCodecCapabilities{}; };
        DesktopSession view(viewer.probe, viewer.store, {}, nullptr, capabilities);
        DesktopSession share(host.probe, host.store, [](QString &) { return true; }, nullptr, capabilities);
        Discovery discovery(viewer.probe, viewer.store.publicKey(), viewer.name,
                            [](QObject *parent) { return new FakeDns(parent); });
        QWidget window;
        QMenu menu;
        DesktopControls controls(view, discovery, &menu, &window);
        DesktopTransportTest::startUiSession(view, share, host.links.first(), host.store.publicKey(), true, version);
        QTRY_COMPARE(share.state(), DesktopSession::Requested);
        share.accept();
        QTRY_COMPARE(view.state(), DesktopSession::Viewing);
        auto *dialog = controls.viewer();
        QVERIFY(dialog);
        auto *capsLock = dialog->findChild<QPushButton *>("headerCapsLockButton");
        QVERIFY(capsLock && capsLock->isVisible() && capsLock->isEnabled());
        const auto state = [capsLock] { return capsLock->property("capsLockState").toString(); };
        QCOMPARE(state(), QStringLiteral("unknown"));

        DesktopTransportTest::allowUiInput(view, share);
        QList<InputEvent> keys;
        connect(&share, &DesktopSession::inputReceived, &share, [&](const InputEvent &event) {
            if (event.kind == InputKind::KeyDown || event.kind == InputKind::KeyUp)
                keys.append(event);
        });
        QSignalSpy toggle(dialog, &DesktopViewer::capsLockToggleRequested);
        QTest::mouseClick(capsLock, Qt::LeftButton);
        QCOMPARE(toggle.size(), 1);
        QTRY_COMPARE(keys.size(), 2);
        QCOMPARE(keys.at(0).kind, InputKind::KeyDown);
        QCOMPARE(keys.at(1).kind, InputKind::KeyUp);
        for (const auto &event : keys) {
            QCOMPARE(event.key, 57);
            QCOMPARE(event.mods, 0);
            QVERIFY(!event.macKeyboard);
        }
        QCOMPARE(state(), QStringLiteral("unknown"));

        if (version == 21) {
            share.reportCapsLock(false);
            QTRY_COMPARE(state(), QStringLiteral("off"));
            share.reportCapsLock(true);
            QTRY_COMPARE(state(), QStringLiteral("on"));
        }
        share.interrupt(QStringLiteral("测试中断"));
        QTRY_COMPARE(view.state(), DesktopSession::Interrupted);
        QCOMPARE(controls.viewer(), dialog);
        QCOMPARE(state(), QStringLiteral("unknown"));
    }

    void viewerFrameRateControls()
    {
        const IsolatedViewerSettings settings;
        QVERIFY(settings.isValid());
        DesktopViewer dialog(nullptr, false, true);
        auto *menu = dialog.sessionMenu()->findChild<QMenu *>("frameRateMenu");
        auto *center = dialog.findChild<QPushButton *>("controlCenterButton");
        auto *popup = dialog.findChild<QWidget *>("controlCenterPopup");
        auto *overlay = dialog.findChild<QWidget *>("statsOverlay");
        auto *toggle = dialog.findChild<QAction *>("toggleStatsOverlay");
        QVERIFY(menu && center && popup && overlay && toggle);
        QCOMPARE(menu->title(), QStringLiteral("帧率上限"));
        auto *row = popup->findChild<QWidget *>("frameRateSection");
        auto *notice = popup->findChild<QLabel *>("frameRateFallbackNotice");
        QVERIFY(row && notice);
        QVERIFY(!menu->menuAction()->isVisible() && row->isHidden());
        dialog.showDesktop(true, true);
        dialog.pictureShown();
        dialog.show();
        toggle->setChecked(true);
        QTest::mouseClick(center, Qt::LeftButton);
        QTRY_VERIFY(popup->isVisible() && row->isVisible());
        QVERIFY(menu->menuAction()->isVisible() && notice->isHidden());
        QCOMPARE(menu->actions().size(), 3);
        QSignalSpy requests(&dialog, &DesktopViewer::frameRateRequested);
        int index = 0;
        for (int fps : {30, 60, 120}) {
            auto *action = menu->actions().at(index++);
            auto *button = row->findChild<QPushButton *>(QStringLiteral("frameRate%1").arg(fps));
            QVERIFY(button && button->isCheckable() && action->isCheckable());
            QCOMPARE(action->data().toInt(), fps);
            QCOMPARE(button->text(), QStringLiteral("%1 fps").arg(fps));
            if (fps == 60)
                action->trigger();
            else
                QTest::mouseClick(button, Qt::LeftButton);
            QVERIFY(button->isChecked() && action->isChecked());
            QCOMPARE(requests.size(), index);
            QCOMPARE(requests.last().first().toInt(), fps);
            for (auto *other : row->findChildren<QPushButton *>())
                QCOMPARE(other->isChecked(), other == button);
        }

        ConnectionStats stats;
        stats.frameSize = {1920, 1080};
        stats.framesPerSecond = 118;
        stats.targetFrameRate = stats.frameRateLimit = 120;
        auto shows = [overlay](const QString &text) {
            for (auto *label : overlay->findChildren<QLabel *>())
                if (label->text() == text)
                    return true;
            return false;
        };
        dialog.setConnectionStats(stats);
        QVERIFY(shows(QStringLiteral("118 fps / 120 fps · 1920 × 1080")));
        dialog.showFrameRate(120, 60, true);
        QCOMPARE(menu->actions().last()->text(), QStringLiteral("120 fps（当前 60 fps）"));
        QVERIFY(menu->actions().last()->isChecked());
        QVERIFY(notice->isVisible());
        QCOMPARE(notice->text(), QStringLiteral("已自动回退至 60 fps"));
        stats.framesPerSecond = 59;
        stats.targetFrameRate = 60;
        dialog.setConnectionStats(stats);
        QVERIFY(shows(QStringLiteral("59 fps / 60 fps · 上限 120 fps · 1920 × 1080")));
        stats.frameRateLimit = 60;
        stats.framesPerSecond = 0;
        dialog.setConnectionStats(stats);
        QVERIFY(shows(QStringLiteral("0 fps（静止保持） · 上限 60 fps · 1920 × 1080")));
        dialog.showFrameRate(60, 60, false);
        QVERIFY(row->isHidden() && notice->isHidden() && !menu->menuAction()->isVisible());
        QCOMPARE(requests.size(), 3);
    }

    void viewerVideoFormatControls()
    {
        const IsolatedViewerSettings settings;
        QVERIFY(settings.isValid());
        DesktopViewer dialog(nullptr, false, true);
        auto *menu = dialog.sessionMenu()->findChild<QMenu *>("videoFormatMenu");
        auto *center = dialog.findChild<QPushButton *>("controlCenterButton");
        auto *popup = dialog.findChild<QWidget *>("controlCenterPopup");
        QVERIFY(menu && center && popup);
        auto *row = popup->findChild<QWidget *>("videoFormatSection");
        auto *frameRate = popup->findChild<QWidget *>("frameRateSection");
        auto *fit = popup->findChild<QPushButton *>("fitWindowButton");
        auto *notice = popup->findChild<QLabel *>("videoFormatFallbackNotice");
        auto *scroll = popup->findChild<QScrollArea *>();
        auto *end = popup->findChild<QPushButton *>("endSessionButton");
        QVERIFY(row && frameRate && fit && notice && scroll && end);
        QCOMPARE(menu->title(), QStringLiteral("视频编码"));
        QVERIFY(!menu->menuAction()->isVisible() && row->isHidden() && notice->isHidden());
        const auto *layout = row->parentWidget()->layout();
        const int index = layout->indexOf(row);
        QVERIFY(index > 0);
        QCOMPARE(layout->itemAt(index - 1)->widget(), frameRate);
        QVERIFY(layout->itemAt(index + 1)->widget()->isAncestorOf(fit));

        constexpr auto h264 = VideoCodec::H264, hevc = VideoCodec::HEVC;
        constexpr auto yuv420 = VideoChroma::YUV420, yuv444 = VideoChroma::YUV444;
        dialog.showDesktop(true, true);
        dialog.showVideoFormat(hevc, yuv420, hevc, yuv420, true, true, true);
        dialog.pictureShown();
        const auto screen = dialog.screen()->availableGeometry();
        dialog.resize(qMin(720, screen.width()), qMin(440, screen.height()));
        dialog.move(screen.left(), screen.bottom() + 1 - dialog.height());
        dialog.show();
        center->click();
        QTRY_VERIFY(popup->isVisible() && row->isVisible());
        QVERIFY(menu->menuAction()->isVisible() && notice->isHidden() && menu->toolTipsVisible());
        QTRY_VERIFY(screen.contains(popup->frameGeometry()));
        const auto actions = menu->actions();
        QCOMPARE(actions.size(), 3);
        const QList<QPushButton *> buttons{row->findChild<QPushButton *>("videoFormatH264"),
                                           row->findChild<QPushButton *>("videoFormatHevc"),
                                           row->findChild<QPushButton *>("videoFormatHevc444")};
        const QStringList labels{"H.264", "H.265", "H.265 4:4:4"};
        QVERIFY(actions.at(1)->isChecked());
        QSignalSpy requests(&dialog, &DesktopViewer::videoFormatRequested);
        for (qsizetype i = 0; i < actions.size(); ++i) {
            auto *button = buttons.at(i);
            auto *action = actions.at(i);
            QVERIFY(button && button->isVisible() && button->isEnabled() && button->isCheckable());
            QCOMPARE(button->text(), labels.at(i));
            QCOMPARE(action->text(), labels.at(i));
            if (i == 1)
                action->trigger();
            else
                QTest::mouseClick(button, Qt::LeftButton);
            QCOMPARE(requests.size(), i + 1);
            QCOMPARE(requests.last().at(0).value<VideoCodec>(), i == 0 ? h264 : hevc);
            QCOMPARE(requests.last().at(1).value<VideoChroma>(), i == 2 ? yuv444 : yuv420);
            for (qsizetype j = 0; j < actions.size(); ++j) {
                QCOMPARE(actions.at(j)->isChecked(), i == j);
                QCOMPARE(buttons.at(j)->isChecked(), i == j);
            }
        }

        dialog.showVideoFormat(hevc, yuv444, hevc, yuv420, true, true, false);
        QVERIFY(buttons.at(1)->isEnabled() && buttons.at(2)->isChecked() && !buttons.at(2)->isEnabled());
        QVERIFY(!actions.at(2)->isEnabled() && actions.at(2)->isChecked());
        QCOMPARE(buttons.at(2)->toolTip(), QStringLiteral("当前设备或对端硬件不支持 H.265 4:4:4"));
        QVERIFY(notice->isVisible());
        QCOMPARE(notice->text(), QStringLiteral("已自动回退至 H.265"));
        dialog.showVideoFormat(hevc, yuv444, h264, yuv420, true, false, false);
        QVERIFY(buttons.at(0)->isEnabled());
        for (qsizetype i = 1; i < actions.size(); ++i) {
            QVERIFY(!buttons.at(i)->isEnabled() && !actions.at(i)->isEnabled());
            QCOMPARE(actions.at(i)->toolTip(), QStringLiteral("当前设备或对端硬件不支持 H.265"));
            QCOMPARE(buttons.at(i)->toolTip(), actions.at(i)->toolTip());
            buttons.at(i)->click();
        }
        QCOMPARE(requests.size(), 3);
        QCOMPARE(notice->text(), QStringLiteral("已自动回退至 H.264"));
        QTRY_VERIFY(screen.contains(popup->frameGeometry()));
        const auto endIsReachable = [&] {
            scroll->ensureWidgetVisible(end);
            return scroll->viewport()->rect().contains(QRect(end->mapTo(scroll->viewport(), QPoint{}), end->size()));
        };
        QTRY_VERIFY(endIsReachable());

        dialog.showVideoFormat(h264, yuv420, hevc, yuv420, true, true, true);
        QVERIFY(buttons.at(2)->isEnabled() && buttons.at(0)->isChecked() && notice->isHidden());
        QVERIFY(!buttons.at(2)->toolTip().contains(QStringLiteral("不支持")));
        dialog.showVideoFormat(hevc, yuv420, h264, yuv420, false, false, false);
        QVERIFY(row->isHidden() && notice->isHidden() && !menu->menuAction()->isVisible());
        dialog.showVideoFormat(hevc, yuv420, hevc, yuv420, true, true, true);
        dialog.showInterrupted(QStringLiteral("会话已中断"), true);
        QVERIFY(row->isHidden() && !menu->menuAction()->isVisible());
    }

    void viewerVideoFormatPreference()
    {
        const IsolatedViewerSettings settings;
        QVERIFY(settings.isValid());
        constexpr auto legacyKey = "desktop/videoFormat";
        QSettings().setValue(legacyKey, QStringLiteral("h264"));
        Node viewer("查看端"), host("共享端");
        QVERIFY(!host.links.isEmpty());
        QString error;
        QVERIFY(viewer.store.open(error) && host.store.open(error));
        host.probe.setReceiving(true);
        const auto peer = host.store.publicKey();
        const auto key = QStringLiteral("viewer/peers/%1/videoFormat").arg(QString::fromLatin1(peer.toHex()));
        QVERIFY(viewer.store.remember(peer, host.name, error));
        QVERIFY(host.store.remember(viewer.store.publicKey(), viewer.name, error));
        Discovery discovery(viewer.probe, viewer.store.publicKey(), viewer.name,
                            [](QObject *parent) { return new FakeDns(parent); });
        const auto full = [] { return VideoCodecCapabilities{true, true, true, true}; };

        for (const bool reload : {false, true}) {
            DesktopSession view(viewer.probe, viewer.store, {}, nullptr, full);
            DesktopSession share(host.probe, host.store, [](QString &) { return true; }, nullptr, [reload] {
                return VideoCodecCapabilities{true, true, !reload, !reload};
            });
            QWidget window;
            QMenu settingsMenu;
            DesktopControls controls(view, discovery, &settingsMenu, &window);
            DesktopTransportTest::startUiSession(view, share, host.links.first(), peer);
            QTRY_COMPARE(share.state(), DesktopSession::Requested);
            // 对端在接受请求前就应收到旧全局值或该设备的独立偏好。
            const auto expectedCodec = reload ? VideoCodec::HEVC : VideoCodec::H264;
            QCOMPARE(share.codec(), expectedCodec);
            share.accept();
            QTRY_COMPARE(view.state(), DesktopSession::Viewing);
            QCOMPARE(view.codec(), expectedCodec);
            QCOMPARE(view.chroma(), VideoChroma::YUV420);

            auto *dialog = controls.viewer();
            QVERIFY(dialog && dialog->isWindow() && dialog->windowFlags().testFlag(Qt::Window));
            QCOMPARE(dialog->parentWidget(), nullptr);
            auto *menu = dialog->sessionMenu()->findChild<QMenu *>("videoFormatMenu");
            auto *notice = dialog->findChild<QLabel *>("videoFormatFallbackNotice");
            QVERIFY(menu && notice && menu->menuAction()->isVisible());
            const auto actions = menu->actions();
            QCOMPARE(actions.size(), 3);
            if (reload) {
                QVERIFY(!view.supportsChroma444());
                QCOMPARE(view.preferredChroma(), VideoChroma::YUV444);
                QVERIFY(actions.at(2)->isChecked() && !actions.at(2)->isEnabled());
                QCOMPARE(notice->text(), QStringLiteral("已自动回退至 H.265"));
            } else {
                QVERIFY(!QSettings().contains(key) && actions.at(0)->isChecked());
                const QStringList values{"h264", "hevc", "hevc444"};
                for (qsizetype i = 0; i < actions.size(); ++i) {
                    actions.at(i)->trigger();
                    QCOMPARE(QSettings().value(key).toString(), values.at(i));
                    QTRY_COMPARE(view.codec(), i == 0 ? VideoCodec::H264 : VideoCodec::HEVC);
                    QTRY_COMPARE(view.chroma(), i == 2 ? VideoChroma::YUV444 : VideoChroma::YUV420);
                }
                QVERIFY(share.reduceVideoFormat());
                QTRY_COMPARE(view.chroma(), VideoChroma::YUV420);
                QVERIFY(actions.at(2)->isChecked());
                QCOMPARE(notice->text(), QStringLiteral("已自动回退至 H.265"));
                QCOMPARE(QSettings().value(key).toString(), QStringLiteral("hevc444"));
            }
            QCOMPARE(QSettings().value(legacyKey).toString(), QStringLiteral("h264"));
            view.stop();
            QTRY_COMPARE(share.state(), DesktopSession::Idle);
        }
    }

    void viewerPeerPreferences()
    {
        const IsolatedViewerSettings settings;
        QVERIFY(settings.isValid());
        Node viewer("查看端"), first("设备 A"), second("设备 B");
        QVERIFY(!first.links.isEmpty() && !second.links.isEmpty());
        QString error;
        QVERIFY(viewer.store.open(error));
        for (auto *host : {&first, &second}) {
            QVERIFY(host->store.open(error));
            host->probe.setReceiving(true);
            QVERIFY(viewer.store.remember(host->store.publicKey(), host->name, error));
            QVERIFY(host->store.remember(viewer.store.publicKey(), viewer.name, error));
        }
        const auto codecs = [] { return VideoCodecCapabilities{true, true, true, true}; };
        const auto allowInput = [](QString &) { return true; };
        DesktopSession view(viewer.probe, viewer.store, {}, nullptr, codecs);
        DesktopSession shareFirst(first.probe, first.store, allowInput, nullptr, codecs);
        DesktopSession shareSecond(second.probe, second.store, allowInput, nullptr, codecs);
        Discovery discovery(viewer.probe, viewer.store.publicKey(), viewer.name,
                            [](QObject *parent) { return new FakeDns(parent); });
        QWidget window;
        QMenu menu;
        DesktopControls controls(view, discovery, &menu, &window);
        const DesktopDisplay display{1, "主屏", {3840, 2160}, true, "main"};
        QRect firstGeometry, secondGeometry;
        const struct {
            bool firstPeer, configure;
        } visits[] = {{true, true}, {true, false}, {false, true}, {false, false}, {true, false}};

        for (const auto [firstPeer, configure] : visits) {
            auto &host = firstPeer ? first : second;
            auto &share = firstPeer ? shareFirst : shareSecond;
            auto &windowed = firstPeer ? firstGeometry : secondGeometry;
            const auto peer = host.store.publicKey();
            const auto group = QStringLiteral("viewer/peers/%1/").arg(QString::fromLatin1(peer.toHex()));
            const auto quality = firstPeer ? VideoQuality::QHD : VideoQuality::UHD;
            const int fps = firstPeer ? 120 : 30;
            const auto codec = firstPeer ? VideoCodec::H264 : VideoCodec::HEVC;
            const auto chroma = firstPeer ? VideoChroma::YUV420 : VideoChroma::YUV444;
            DesktopTransportTest::startUiSession(view, share, host.links.first(), peer, true, 21);
            QTRY_COMPARE(share.state(), DesktopSession::Requested);
            QCOMPARE(share.codec(), configure ? VideoCodec::HEVC : codec);
            QCOMPARE(share.chroma(), configure ? VideoChroma::YUV420 : chroma);
            share.accept();
            QTRY_COMPARE(view.state(), DesktopSession::Viewing);
            QCOMPARE(view.peerKey(), peer);
            QPointer<DesktopViewer> dialog(controls.viewer());
            QVERIFY(dialog && dialog->isVisible());
            auto *original = dialog->findChild<QAction *>("originalPixels");
            auto *fullscreen = dialog->findChild<QAction *>("toggleFullScreen");
            QVERIFY(original && fullscreen);
            const bool restoreOriginalAndFullScreen = !configure && firstPeer;
            QCOMPARE(dialog->inputSurface()->viewport().originalPixels, restoreOriginalAndFullScreen);
            QTRY_COMPARE(dialog->isFullScreen(), restoreOriginalAndFullScreen);

            // 帧率在建连后即可恢复，画质等到远端公布首个显示器再恢复。
            QTRY_COMPARE(view.frameRate(), configure ? videoFps : fps);
            QCOMPARE(view.displayId(), 0u);
            QCOMPARE(view.qualityLimit(), VideoQuality::FullHD);
            share.updateHostDisplays({display});
            QTRY_COMPARE(view.displayId(), display.id);
            if (configure) {
                auto *qualities = dialog->sessionMenu()->findChild<QMenu *>("qualityMenu");
                auto *rates = dialog->sessionMenu()->findChild<QMenu *>("frameRateMenu");
                auto *formats = dialog->sessionMenu()->findChild<QMenu *>("videoFormatMenu");
                QVERIFY(qualities && rates && formats);
                qualities->actions().at(int(quality) - int(VideoQuality::HD))->trigger();
                rates->actions().at(firstPeer ? 2 : 0)->trigger();
                formats->actions().at(firstPeer ? 0 : 2)->trigger();
                dialog->resize(firstPeer ? QSize(600, 420) : QSize(560, 390));
                dialog->move(dialog->screen()->availableGeometry().topLeft() +
                             (firstPeer ? QPoint(42, 48) : QPoint(61, 65)));
                windowed = dialog->geometry();
                original->trigger();
                fullscreen->trigger();
                QTRY_VERIFY(dialog->isFullScreen());
                if (!firstPeer) {
                    original->actionGroup()->actions().first()->trigger();
                    fullscreen->trigger();
                    QTRY_VERIFY(!dialog->isFullScreen());
                }
            } else if (firstPeer) {
                fullscreen->trigger();
                QTRY_VERIFY(!dialog->isFullScreen());
                QTRY_COMPARE(dialog->geometry(), windowed);
                fullscreen->trigger();
                QTRY_VERIFY(dialog->isFullScreen());
            } else {
                QTRY_COMPARE(dialog->geometry(), windowed);
            }

            QTRY_COMPARE(view.quality(), quality);
            QTRY_COMPARE(view.frameRate(), fps);
            QTRY_COMPARE(view.codec(), codec);
            QTRY_COMPARE(view.chroma(), chroma);
            QCOMPARE(dialog->inputSurface()->viewport().originalPixels, firstPeer);
            QCOMPARE(dialog->isFullScreen(), firstPeer);
            if (configure && firstPeer) {
                QVERIFY(view.reduceQuality());
                QTRY_COMPARE(view.quality(), VideoQuality::FullHD);
                QVERIFY(view.reduceFrameRate());
                QTRY_COMPARE(view.frameRate(), videoFps);
            } else if (configure) {
                QVERIFY(view.reduceVideoFormat());
                QTRY_COMPARE(view.chroma(), VideoChroma::YUV420);
            }

            QVERIFY(dialog->close());
            QTRY_COMPARE(view.state(), DesktopSession::Idle);
            QTRY_COMPARE(share.state(), DesktopSession::Idle);
            QTRY_VERIFY(dialog.isNull());
            QSettings saved;
            QCOMPARE(saved.value(group + "quality").toString(), firstPeer ? "1440p" : "4k");
            QCOMPARE(saved.value(group + "frameRate").toInt(), fps);
            QCOMPARE(saved.value(group + "videoFormat").toString(), firstPeer ? "h264" : "hevc444");
            QCOMPARE(saved.value(group + "originalPixels").toBool(), firstPeer);
            QCOMPARE(saved.value(group + "fullScreen").toBool(), firstPeer);
        }

        // 首个显示器就绪前手动选择画质，应取消本次连接待恢复的旧值。
        const auto peer = first.store.publicKey();
        DesktopTransportTest::startUiSession(view, shareFirst, first.links.first(), peer, true, 21);
        QTRY_COMPARE(shareFirst.state(), DesktopSession::Requested);
        shareFirst.accept();
        QTRY_COMPARE(view.state(), DesktopSession::Viewing);
        QTRY_COMPARE(view.frameRate(), 120);
        QCOMPARE(view.displayId(), 0u);
        QVERIFY(controls.viewer());
        emit controls.viewer()->qualityRequested(VideoQuality::FullHD);
        QSignalSpy qualityChanges(&view, &DesktopSession::qualityChanged);
        shareFirst.updateHostDisplays({display});
        QTRY_COMPARE(view.displayId(), display.id);
        // 等待后发的帧率请求得到应答，确保先前的画质请求也已处理。
        view.chooseFrameRate(videoFps);
        QTRY_COMPARE(view.frameRate(), videoFps);
        QVERIFY(qualityChanges.isEmpty());
        QCOMPARE(view.qualityLimit(), VideoQuality::FullHD);
        const auto key = QStringLiteral("viewer/peers/%1/quality").arg(QString::fromLatin1(peer.toHex()));
        QCOMPARE(QSettings().value(key).toString(), QStringLiteral("1080p"));
        view.stop();
        QTRY_COMPARE(shareFirst.state(), DesktopSession::Idle);
    }

    // 验证控制中心浮窗的 720p 按钮能请求 HD 档位并保存每设备偏好。
    void viewerQuality720pPreference()
    {
        const IsolatedViewerSettings settings;
        QVERIFY(settings.isValid());
        Node viewer("查看端"), host("共享端");
        QVERIFY(!host.links.isEmpty());
        QString error;
        QVERIFY(viewer.store.open(error) && host.store.open(error));
        host.probe.setReceiving(true);
        const auto peer = host.store.publicKey();
        QVERIFY(viewer.store.remember(peer, host.name, error));
        QVERIFY(host.store.remember(viewer.store.publicKey(), viewer.name, error));
        const auto codecs = [] { return VideoCodecCapabilities{true, true, true, true}; };
        DesktopSession view(viewer.probe, viewer.store, {}, nullptr, codecs);
        DesktopSession share(host.probe, host.store, [](QString &) { return true; }, nullptr, codecs);
        Discovery discovery(viewer.probe, viewer.store.publicKey(), viewer.name,
                            [](QObject *parent) { return new FakeDns(parent); });
        QWidget window;
        QMenu menu;
        DesktopControls controls(view, discovery, &menu, &window);
        const DesktopDisplay display{1, "主屏", {1920, 1080}, true, "main"};
        DesktopTransportTest::startUiSession(view, share, host.links.first(), peer, true, 22);
        QTRY_COMPARE(share.state(), DesktopSession::Requested);
        share.accept();
        share.updateHostDisplays({display});
        QTRY_COMPARE(view.state(), DesktopSession::Viewing);
        QTRY_COMPARE(view.displayId(), display.id);

        auto *dialog = controls.viewer();
        QVERIFY(dialog && dialog->isVisible());
        auto *popup = dialog->findChild<QWidget *>("controlCenterPopup");
        auto *center = dialog->findChild<QPushButton *>("controlCenterButton");
        auto *quality720p = popup ? popup->findChild<QPushButton *>("quality720p") : nullptr;
        auto *adaptive = popup ? popup->findChild<QLabel *>("adaptiveQualityNotice") : nullptr;
        QVERIFY(popup && center && quality720p && adaptive);
        dialog->show();
        QTest::mouseClick(center, Qt::LeftButton);
        QTRY_VERIFY(popup->isVisible());
        QVERIFY(quality720p->isVisible());

        QSignalSpy requests(dialog, &DesktopViewer::qualityRequested);
        QTest::mouseClick(quality720p, Qt::LeftButton);
        QCOMPARE(requests.size(), 1);
        QCOMPARE(requests.first().first().value<VideoQuality>(), VideoQuality::HD);
        QTRY_COMPARE(view.quality(), VideoQuality::HD);
        QTRY_COMPARE(view.qualityLimit(), VideoQuality::HD);
        QTRY_VERIFY(quality720p->isChecked());
        QVERIFY(adaptive->isHidden());
        const auto key = QStringLiteral("viewer/peers/%1/quality").arg(QString::fromLatin1(peer.toHex()));
        QCOMPARE(QSettings().value(key).toString(), QStringLiteral("720p"));

        view.stop();
        QTRY_COMPARE(share.state(), DesktopSession::Idle);
    }

    void viewerInitialMediaPrefsReconnect()
    {
        const IsolatedViewerSettings settings;
        QVERIFY(settings.isValid());
        QList<QByteArray> reconnectRequests;
        Node viewer("查看端"), host("共享端");
        QVERIFY(!host.links.isEmpty());
        QString error;
        QVERIFY(viewer.store.open(error) && host.store.open(error));
        host.probe.setReceiving(true);
        const auto peer = host.store.publicKey();
        QVERIFY(viewer.store.remember(peer, host.name, error));
        QVERIFY(host.store.remember(viewer.store.publicKey(), viewer.name, error));
        const auto codecs = [] { return VideoCodecCapabilities{true, true, true, true}; };
        DesktopSession view(viewer.probe, viewer.store, {}, nullptr, codecs);
        DesktopSession share(host.probe, host.store, [](QString &) { return true; }, nullptr, codecs);
        Discovery discovery(viewer.probe, viewer.store.publicKey(), viewer.name,
                            [](QObject *parent) { return new FakeDns(parent); });
        QWidget window;
        QMenu menu;
        DesktopControls controls(view, discovery, &menu, &window);
        const DesktopDisplay display{1, "主屏", {2560, 1600}, true, "main"};
        const auto connectPeer = [&] {
            DesktopTransportTest::startUiSession(view, share, host.links.first(), peer, true, 22);
        };

        connectPeer();
        QTRY_COMPARE(share.state(), DesktopSession::Requested);
        QVERIFY(share.supportsInitialMediaPrefs());
        QCOMPARE(share.quality(), VideoQuality::FullHD);
        QCOMPARE(share.frameRate(), videoFps);
        QCOMPARE(share.codec(), VideoCodec::HEVC);
        QCOMPARE(share.chroma(), VideoChroma::YUV420);
        share.accept();
        share.updateHostDisplays({display});
        QTRY_COMPARE(view.displayId(), display.id);
        QPointer<DesktopViewer> dialog(controls.viewer());
        QVERIFY(dialog);
        auto *qualities = dialog->sessionMenu()->findChild<QMenu *>("qualityMenu");
        auto *rates = dialog->sessionMenu()->findChild<QMenu *>("frameRateMenu");
        auto *formats = dialog->sessionMenu()->findChild<QMenu *>("videoFormatMenu");
        QVERIFY(qualities && rates && formats);
        formats->actions().first()->trigger();
        qualities->actions().at(2)->trigger();
        rates->actions().last()->trigger();
        QTRY_COMPARE(view.codec(), VideoCodec::H264);
        QTRY_COMPARE(view.quality(), VideoQuality::QHD);
        QTRY_COMPARE(view.frameRate(), 120);
        QSettings saved;
        saved.beginGroup(peerViewSettings(peer));
        QCOMPARE(saved.value("quality").toString(), QStringLiteral("1440p"));
        QCOMPARE(saved.value("frameRate").toInt(), 120);
        QCOMPARE(saved.value("videoFormat").toString(), QStringLiteral("h264"));

        share.interrupt(QStringLiteral("测试中断"));
        QTRY_COMPARE(view.state(), DesktopSession::Interrupted);
        QVERIFY(!view.supportsInitialMediaPrefs());
        QCOMPARE(controls.viewer(), dialog.data());
        connect(&share, &DesktopSession::changed, this, [&] {
            if (share.state() == DesktopSession::Connecting)
                connect(DesktopTransportTest::control(share), &TrustedChannel::message, &share,
                        [&](const QByteArray &message) { reconnectRequests.append(message); });
        });
        QSignalSpy captureStarts(&share, &DesktopSession::displaySwitched);
        QSignalSpy qualityChanges(&view, &DesktopSession::qualityChanged);
        connectPeer();
        QTRY_COMPARE(share.state(), DesktopSession::Requested);
        QCOMPARE(share.quality(), VideoQuality::QHD);
        QCOMPARE(share.frameRate(), 120);
        QCOMPARE(share.codec(), VideoCodec::H264);
        share.accept();
        QCOMPARE(share.state(), DesktopSession::Sharing);
        share.updateHostDisplays({display});
        QTRY_COMPARE(view.state(), DesktopSession::Viewing);
        QTRY_COMPARE(view.displayId(), display.id);
        QCOMPARE(controls.viewer(), dialog.data());
        QVERIFY(view.supportsInitialMediaPrefs());
        QCOMPARE(view.quality(), VideoQuality::QHD);
        QCOMPARE(view.qualityLimit(), VideoQuality::QHD);
        QCOMPARE(view.frameRate(), 120);
        QCOMPARE(view.frameRateLimit(), 120);
        QCOMPARE(view.codec(), VideoCodec::H264);
        QVERIFY(qualities->actions().at(2)->isChecked() && rates->actions().last()->isChecked() &&
                formats->actions().first()->isChecked());

        // 确认同一 TLS 通道前面的媒体请求都已处理。
        view.enableSound(true);
        QTRY_VERIFY(share.peerSound());
        QVERIFY(!reconnectRequests.isEmpty());
        for (const auto &message : reconnectRequests)
            QVERIFY(!message.startsWith('Q') && !message.startsWith('G') && !message.startsWith('E'));
        QCOMPARE(captureStarts.size(), 1);
        QVERIFY(qualityChanges.isEmpty());
        view.stop();
        QTRY_COMPARE(share.state(), DesktopSession::Idle);
    }

    void viewerSavedEndpointReconnectAvailability()
    {
        const IsolatedViewerSettings settings;
        QVERIFY(settings.isValid());
        Node viewer("查看端"), host("共享端");
        QVERIFY(!host.links.isEmpty());
        QString error;
        QVERIFY(viewer.store.open(error) && host.store.open(error));
        host.probe.setReceiving(true);
        const auto peer = host.store.publicKey();
        QVERIFY(viewer.store.remember(peer, host.name, error));
        QVERIFY(host.store.remember(viewer.store.publicKey(), viewer.name, error));
        const Endpoint saved{QHostAddress("10.126.126.2"), defaultProbePort};
        viewer.store.saveEndpoint(peer, saved);
        DesktopSession view(viewer.probe, viewer.store, {});
        DesktopSession share(host.probe, host.store, [](QString &) { return true; });
        Discovery discovery(viewer.probe, viewer.store.publicKey(), viewer.name,
                            [](QObject *parent) { return new FakeDns(parent); });
        QWidget window;
        QMenu menu;
        DesktopControls controls(view, discovery, &menu, &window);
        DesktopTransportTest::startUiSession(view, share, host.links.first(), peer);
        QTRY_COMPARE(share.state(), DesktopSession::Requested);
        share.accept();
        share.updateHostDisplays({{1, "主屏", {1920, 1080}, true, "main"}});
        QTRY_COMPARE(view.state(), DesktopSession::Viewing);
        QVERIFY(controls.viewer());
        share.interrupt(QStringLiteral("测试中断"));
        QTRY_COMPARE(view.state(), DesktopSession::Interrupted);
        QPushButton *retry = nullptr;
        for (auto *button : controls.viewer()->findChildren<QPushButton *>())
            if (button->text() == QStringLiteral("重新连接")) {
                retry = button;
                break;
            }
        QVERIFY(retry && !retry->isEnabled());
        QVERIFY(!view.reconnectEndpoint());

        viewer.links = {{QHostAddress("192.168.47.2"), 24, 12, "test", false, LanMedium::Ethernet}};
        viewer.probe.setScope(NetworkScope::PrivateRouted);
        QCOMPARE(view.reconnectEndpoint(), std::optional(saved));
        QVERIFY(retry->isEnabled());
        viewer.links.clear();
        viewer.probe.refresh();
        QVERIFY(!view.reconnectEndpoint() && !retry->isEnabled());
    }

    void viewerStatsCornersAndTrend()
    {
        const IsolatedViewerSettings settings;
        QVERIFY(settings.isValid());
        DesktopViewer dialog;
        auto *center = dialog.findChild<QPushButton *>("controlCenterButton");
        auto *popup = dialog.findChild<QWidget *>("controlCenterPopup");
        auto *toggle = dialog.findChild<QAction *>("toggleStatsOverlay");
        auto *video = dialog.findChild<QWidget *>("videoContainer");
        auto *overlay = dialog.findChild<QWidget *>("statsOverlay");
        auto *trend = dialog.findChild<QWidget *>("statsTrend");
        QVERIFY(center && popup && toggle && video && overlay && trend);
        QCOMPARE(dialog.statsCorner(), StatsCorner::TopLeft);
        dialog.resize(600, 430);
        dialog.show();
        toggle->trigger();
        QTRY_VERIFY(overlay->isVisible() && trend->isVisible());
        QCOMPARE(trend->height(), 38);

        auto expectedPosition = [video, overlay](StatsCorner corner) {
            const int x = corner == StatsCorner::TopRight || corner == StatsCorner::BottomRight
                              ? video->width() - 14 - overlay->width() : 14;
            const int y = corner == StatsCorner::BottomLeft || corner == StatsCorner::BottomRight
                              ? video->height() - 14 - overlay->height() : 14;
            return video->mapToGlobal(QPoint(x, y));
        };
        QTest::mouseClick(center, Qt::LeftButton);
        QTRY_VERIFY(popup->isVisible());
        const QList<QPair<StatsCorner, QByteArray>> corners{
            {StatsCorner::TopLeft, "statsCornerTopLeft"}, {StatsCorner::TopRight, "statsCornerTopRight"},
            {StatsCorner::BottomLeft, "statsCornerBottomLeft"}, {StatsCorner::BottomRight, "statsCornerBottomRight"}};
        for (const auto &[corner, name] : corners) {
            auto *button = popup->findChild<QPushButton *>(name);
            QVERIFY(button && button->isVisible());
            QTest::mouseClick(button, Qt::LeftButton);
            QVERIFY(button->isChecked() && popup->isVisible());
            QCOMPARE(dialog.statsCorner(), corner);
            QCOMPARE(QSettings().value("viewer/statsCorner", -1).toInt(), int(corner));
            QTRY_COMPARE(overlay->pos(), expectedPosition(corner));
        }
        popup->hide();
        dialog.move(dialog.pos() + QPoint(21, 16));
        dialog.resize(440, 380);
        QTRY_COMPARE(overlay->pos(), expectedPosition(StatsCorner::BottomRight));
        dialog.showFullScreen();
        QTRY_COMPARE(overlay->pos(), expectedPosition(StatsCorner::BottomRight));
        dialog.showNormal();

        ConnectionStats stats;
        stats.videoBitsPerSecond = 99000000;
        stats.rttMs = 500;
        dialog.setConnectionStats(stats);
        const QLocale locale;
        const auto expiredPeak = locale.toString(99.0, 'f', 1) + QStringLiteral(" Mbps");
        QVERIFY(trend->accessibleDescription().contains(expiredPeak));
        for (int i = 1; i <= 30; ++i) {
            stats.videoBitsPerSecond = qint64(i) * 1000000;
            stats.rttMs = double(i) * 2;
            dialog.setConnectionStats(stats);
        }
        const auto peaks = trend->accessibleDescription();
        QVERIFY(!peaks.contains(expiredPeak));
        QVERIFY(peaks.contains(locale.toString(30.0, 'f', 1) + QStringLiteral(" Mbps")));
        QVERIFY(peaks.contains(locale.toString(60.0, 'f', 1) + QStringLiteral(" ms")));

        dialog.hide();
        DesktopViewer reopened;
        QCOMPARE(reopened.statsCorner(), StatsCorner::BottomRight);
        auto *selected = reopened.findChild<QPushButton *>("statsCornerBottomRight");
        QVERIFY(selected && selected->isChecked());
    }

    void viewerFullscreenHeaderAndPeerPreferences()
    {
        const IsolatedViewerSettings settings;
        QVERIFY(settings.isValid());
        const QByteArray firstKey(32, 'a'), secondKey(32, 'b');
        const auto macShortcut = QStringLiteral("⌘⇧F");
        const auto windowsShortcut = QStringLiteral("Ctrl+Shift+F");
        QCOMPARE(toggleFullScreenShortcutText(DesktopOS::macOS), macShortcut);
        QCOMPARE(toggleFullScreenShortcutText(DesktopOS::windows), windowsShortcut);
        const bool localMac = localOS() == DesktopOS::macOS;
        const auto shortcut = localMac ? macShortcut : windowsShortcut;
        QCOMPARE(toggleFullScreenShortcutText(), shortcut);

        auto *hints = QGuiApplication::styleHints();
        const bool useColorScheme = hints->colorScheme() != Qt::ColorScheme::Unknown;
        const auto restoreScheme = qScopeGuard([&] {
            if (useColorScheme)
                hints->unsetColorScheme();
        });
        QList<quint8> sentKeys;
        DesktopViewer dialog(nullptr, true);
        dialog.setPeerIdentity(firstKey);
        dialog.setPeerOS(localMac ? DesktopOS::windows : DesktopOS::macOS);
        auto *surface = dialog.inputSurface();
        connect(surface, &InputWindow::input, &dialog, [&](const InputEvent &event) {
            if (event.kind == InputKind::KeyDown || event.kind == InputKind::KeyUp)
                sentKeys.append(event.key);
        });
        auto *header = dialog.findChild<QWidget *>("viewerHeader");
        auto *video = dialog.findChild<QWidget *>("videoContainer");
        auto *headerFull = dialog.findChild<QPushButton *>("headerFullScreenButton");
        auto *ball = dialog.findChild<QWidget *>("fullscreenBall");
        auto *center = dialog.findChild<QPushButton *>("controlCenterButton");
        auto *popup = dialog.findChild<QWidget *>("controlCenterPopup");
        auto *quick = dialog.findChild<QPushButton *>("quickActionsButton");
        auto *quickPopup = dialog.findChild<QWidget *>("quickActionsPopup");
        auto *full = dialog.findChild<QAction *>("toggleFullScreen");
        auto *original = dialog.findChild<QAction *>("originalPixels");
        QVERIFY(header && video && headerFull && ball && center && popup && quick && quickPopup && full && original);
        auto *ballSwitch = popup->findChild<QCheckBox *>("fullscreenBallSwitch");
        auto *popupFull = popup->findChild<QPushButton *>("fullScreenButton");
        auto *switchApp = quickPopup->findChild<QPushButton *>("quickShortcutSwitchApp");
        QVERIFY(ballSwitch && popupFull && switchApp);
        QVERIFY(!dialog.findChild<QWidget *>("fullscreenHandle"));
        QVERIFY(!dialog.findChild<QPushButton *>("pinHeaderButton"));
        QCOMPARE(ball->size(), QSize(44, 44));
        QVERIFY(ball->isWindow() && ball->windowFlags().testFlag(Qt::WindowDoesNotAcceptFocus));
        QVERIFY(ball->testAttribute(Qt::WA_TranslucentBackground));
        QVERIFY(ballSwitch->isChecked() && !original->isChecked());
        QVERIFY(ball->toolTip().contains(shortcut));

        const auto verifyButton = [&](const QString &text) {
            const auto tooltip = QStringLiteral("%1 (%2)").arg(text, shortcut);
            QCOMPARE(headerFull->text(), text);
            QCOMPARE(headerFull->property("shortcutText").toString(), shortcut);
            QCOMPARE(headerFull->toolTip(), tooltip);
            QCOMPARE(headerFull->accessibleName(), tooltip);
            QCOMPARE(full->toolTip(), tooltip);
            QCOMPARE(popupFull->toolTip(), tooltip);
            QCOMPARE(headerFull->iconSize(), QSize(16, 16));
            QVERIFY(!headerFull->icon().isNull());
            const auto hint = headerFull->sizeHint();
            const auto metrics = headerFull->fontMetrics();
            QVERIFY(hint.width() >= 16 + metrics.horizontalAdvance(text) + metrics.horizontalAdvance(shortcut) + 20);
            QCOMPARE(headerFull->minimumSizeHint(), hint);
            if (headerFull->isVisible()) {
                QTRY_VERIFY(headerFull->width() >= hint.width());
                QVERIFY(header->rect().contains(headerFull->geometry()));
                QCOMPARE(headerFull->height(), quick->height());
                QCOMPARE(headerFull->height(), center->height());
            }
        };
        const auto setTheme = [&](bool dark) {
            if (useColorScheme) {
                hints->setColorScheme(dark ? Qt::ColorScheme::Dark : Qt::ColorScheme::Light);
            } else {
                auto palette = dialog.palette();
                palette.setColor(QPalette::Window, QColor(dark ? "#16181B" : "#F5F6F7"));
                dialog.setPalette(palette);
            }
            QTRY_VERIFY(header->styleSheet().contains(dark ? "#141E2F" : "#EFF3F9"));
        };

        setTheme(false);
        dialog.setPeerName(QStringLiteral("远程工作站的长设备名称"));
        dialog.setDisplays({{1, "工作站主屏幕", {3840, 2160}, true, {}},
                            {2, "工作站副屏幕", {2560, 1440}, false, {}}}, 1);
        dialog.resize(600, 420);
        dialog.move(dialog.screen()->availableGeometry().topLeft() + QPoint(52, 48));
        dialog.show();
        QTRY_VERIFY(header->isVisible() && ball->isHidden());
        surface->presented();
        QCOMPARE(dialog.width(), 600);
        verifyButton(QStringLiteral("全屏"));
        const QRect windowed = dialog.geometry();
        QEvent deactivate(QEvent::WindowDeactivate);
        QCoreApplication::sendEvent(&dialog, &deactivate);
        QSettings saved;
        saved.beginGroup(QStringLiteral("viewer/peers/") + QString::fromLatin1(firstKey.toHex()));
        const auto savedGeometry = saved.value("geometry").toByteArray();
        QVERIFY(!savedGeometry.isEmpty());

        // 点击顶部全屏按钮进入全屏：顶部栏隐藏，全屏悬浮球显示，且移至顶部边缘不再弹出顶部栏。
        QTest::mouseClick(headerFull, Qt::LeftButton);
        QTRY_VERIFY(dialog.isFullScreen() && header->isHidden() && ball->isVisible());
        QVERIFY(saved.value("fullScreen").toBool());
        QCOMPARE(saved.value("geometry").toByteArray(), savedGeometry);
        verifyButton(QStringLiteral("退出全屏"));
        QTRY_COMPARE(video->geometry().size(), dialog.size());
        setTheme(true);
        verifyButton(QStringLiteral("退出全屏"));

        const QPoint edge(12, 1);
        QMouseEvent move(QEvent::MouseMove, QPointF(edge), QPointF(video->mapToGlobal(edge)),
                         Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(dialog.inputSurface(), &move);
        QTest::qWait(50);
        QVERIFY(header->isHidden());

        // 点击全屏悬浮球弹出完整控制中心，且可关闭/重新开启悬浮球。
        QTest::mouseClick(ball, Qt::LeftButton);
        QTRY_VERIFY(popup->isVisible());
        QTest::mouseClick(ballSwitch, Qt::LeftButton);
        QTRY_VERIFY(ball->isHidden() && popup->isVisible());
        QTest::mouseClick(ballSwitch, Qt::LeftButton);
        QTRY_VERIFY(ball->isVisible() && popup->isVisible());

        constexpr auto modifiers = Qt::ControlModifier | Qt::ShiftModifier;
        ballSwitch->setFocus();
        QTest::keyClick(ballSwitch, Qt::Key_F, modifiers);
        QTRY_VERIFY(!dialog.isFullScreen() && popup->isHidden() && header->isVisible() && ball->isHidden());
        QTRY_COMPARE(dialog.geometry(), windowed);
        QCOMPARE(saved.value("fullScreen", true).toBool(), false);
        verifyButton(QStringLiteral("全屏"));

        // 验证交互视频表面只在本地处理全屏快捷键，旧快捷键仍交给远端。
        if (QGuiApplication::platformName() == "offscreen") {
            QFocusEvent focus(QEvent::FocusIn);
            QCoreApplication::sendEvent(surface, &focus);
        } else {
            dialog.focusVideo();
            QTRY_COMPARE(QGuiApplication::focusObject(), surface);
        }
        const auto sendVideoKey = [&](Qt::Key key) {
            for (const auto type : {QEvent::KeyPress, QEvent::KeyRelease}) {
                QKeyEvent event(type, key, modifiers);
                QCoreApplication::sendEvent(surface, &event);
            }
        };
        sentKeys.clear();
        sendVideoKey(Qt::Key_G);
        QVERIFY(!dialog.isFullScreen());
        QCOMPARE(sentKeys, (QList<quint8>{10, 10}));
        sentKeys.clear();
        sendVideoKey(Qt::Key_F);
        QTRY_VERIFY(dialog.isFullScreen() && header->isHidden() && ball->isVisible());
        QVERIFY(sentKeys.isEmpty());
        verifyButton(QStringLiteral("退出全屏"));
        sendVideoKey(Qt::Key_G);
        QVERIFY(dialog.isFullScreen());
        sentKeys.clear();
        sendVideoKey(Qt::Key_F);
        QTRY_VERIFY(!dialog.isFullScreen() && header->isVisible() && ball->isHidden());
        QTRY_COMPARE(dialog.geometry(), windowed);
        QVERIFY(sentKeys.isEmpty());
        verifyButton(QStringLiteral("全屏"));

        QTest::mouseClick(quick, Qt::LeftButton);
        QTRY_VERIFY(switchApp->isVisible() && switchApp->isEnabled());
        switchApp->setFocus();
        QTest::keyClick(switchApp, Qt::Key_F, modifiers);
        QTRY_VERIFY(dialog.isFullScreen() && quickPopup->isHidden() && ball->isVisible());
        sendVideoKey(Qt::Key_F);
        QTRY_VERIFY(!dialog.isFullScreen() && header->isVisible() && ball->isHidden());
        QTRY_COMPARE(dialog.geometry(), windowed);

        original->trigger();
        QVERIFY(dialog.inputSurface()->viewport().originalPixels);
        dialog.close();
        QCOMPARE(saved.value("fullScreen", true).toBool(), false);
        DesktopViewer reopened;
        reopened.setPeerIdentity(firstKey);
        reopened.show();
        QTRY_COMPARE(reopened.geometry(), windowed);
        QVERIFY(!reopened.isFullScreen() && reopened.inputSurface()->viewport().originalPixels);
        reopened.setPeerIdentity(secondKey);
        QVERIFY(!reopened.inputSurface()->viewport().originalPixels);
        reopened.setPeerIdentity(firstKey);
        QVERIFY(reopened.inputSurface()->viewport().originalPixels);

        // 隐藏时的全屏切换同样保存，尚未显示就关闭时保留待恢复状态。
        reopened.hide();
        auto *reopenedFull = reopened.findChild<QAction *>("toggleFullScreen");
        QVERIFY(reopenedFull);
        reopenedFull->trigger();
        QVERIFY(reopened.isHidden() && saved.value("fullScreen").toBool());
        reopened.setPeerIdentity(secondKey);
        {
            DesktopViewer pending;
            pending.setPeerIdentity(firstKey);
            QVERIFY(pending.close());
        }
        QVERIFY(saved.value("fullScreen").toBool());

        // 隐藏或可见时切换设备均应用该设备的全屏状态。
        reopened.setPeerIdentity(firstKey);
        reopened.setPeerIdentity(secondKey);
        reopened.show();
        QVERIFY(!reopened.isFullScreen());
        reopened.setPeerIdentity(firstKey);
        QTRY_VERIFY(reopened.isFullScreen());
        reopened.setPeerIdentity(secondKey);
        QTRY_VERIFY(!reopened.isFullScreen());

        // 首次显示前手动退出全屏会取消待恢复的状态。
        reopened.hide();
        reopened.setPeerIdentity(firstKey);
        reopenedFull->trigger();
        QVERIFY(reopened.isHidden() && !saved.value("fullScreen").toBool());
        reopened.show();
        QVERIFY(!reopened.isFullScreen());
        QTRY_COMPARE(reopened.geometry(), windowed);

        // 外部窗口状态变化退出全屏后，仍可保存随后调整的位置和大小。
        reopenedFull->trigger();
        QTRY_VERIFY(reopened.isFullScreen());
        reopened.showNormal();
        QTRY_COMPARE(reopened.geometry(), windowed);
        QTRY_COMPARE(saved.value("fullScreen", true).toBool(), false);
        const QRect adjusted(windowed.topLeft() + QPoint(12, 12), QSize(620, 440));
        reopened.setGeometry(adjusted);
        reopened.hide();
        DesktopViewer adjustedWindow;
        adjustedWindow.setPeerIdentity(firstKey);
        adjustedWindow.show();
        QTRY_COMPARE(adjustedWindow.geometry(), adjusted);
    }

    void viewerDisplaySwitchLoadingAndShortcuts()
    {
        DesktopViewer dialog(nullptr, true);
        const DesktopDisplay first{10, "显示屏 1", {1920, 1080}, true, {}};
        const DesktopDisplay second{20, "显示屏 2", {2560, 1440}, false, {}};
        dialog.setDisplays({first, second}, first.id);
        dialog.pictureShown();
        dialog.show();
        auto *tabs = dialog.findChild<QTabBar *>("displayTabs");
        auto *status = dialog.findChild<QLabel *>("viewerStatus");
        auto *ball = dialog.findChild<QWidget *>("fullscreenBall");
        auto *center = dialog.findChild<QPushButton *>("controlCenterButton");
        auto *popup = dialog.findChild<QWidget *>("controlCenterPopup");
        QVERIFY(tabs && status && ball && center && popup);

        QSignalSpy requested(&dialog, &DesktopViewer::displayRequested);
        QTest::keyClick(dialog.inputSurface(), Qt::Key_PageDown, Qt::ControlModifier);
        QCOMPARE(requested.size(), 1);
        QCOMPARE(requested.last().first().toULongLong(), second.id);
        dialog.setDisplays({first, second}, second.id);
        const auto monitorIcon = tabs->tabIcon(1).pixmap(16).toImage();
        dialog.waitForPicture(QStringLiteral("正在切换显示器…"));
        QCOMPARE(tabs->currentIndex(), 1);
        QVERIFY(status->isVisible());
        QCOMPARE(status->accessibleName(), QStringLiteral("正在切换显示器…"));
        QVERIFY(tabs->tabIcon(1).pixmap(16).toImage() != monitorIcon);
        dialog.pictureShown();
        QVERIFY(status->isHidden());
        QCOMPARE(tabs->tabIcon(1).pixmap(16).toImage(), monitorIcon);

        dialog.showFullScreen();
        QTRY_VERIFY(ball->isVisible());
        QTest::keyClick(dialog.inputSurface(), Qt::Key_PageUp, Qt::ControlModifier);
        QCOMPARE(requested.size(), 1);
        QTest::mouseClick(ball, Qt::LeftButton);
        QTRY_VERIFY(popup->isVisible());
        auto *fit = popup->findChild<QPushButton *>("fitWindowButton");
        QVERIFY(fit && fit->isVisible());
        fit->setFocus();
        QTest::keyClick(fit, Qt::Key_PageUp, Qt::ControlModifier);
        QCOMPARE(requested.size(), 2);
        QCOMPARE(requested.last().first().toULongLong(), first.id);
    }

    void viewerThemeFollowsPalette()
    {
        const auto original = QApplication::palette();
        auto *hints = QGuiApplication::styleHints();
        const auto scheme = hints->colorScheme();
        const auto restore = qScopeGuard([&] {
            if (scheme != Qt::ColorScheme::Unknown)
                hints->unsetColorScheme();
            QApplication::setPalette(original);
        });
        auto light = original, dark = original;
        light.setColor(QPalette::Window, QColor("#F5F6F7"));
        dark.setColor(QPalette::Window, QColor("#16181B"));
        if (scheme != Qt::ColorScheme::Unknown) {
            hints->setColorScheme(Qt::ColorScheme::Light);
            if (hints->colorScheme() != Qt::ColorScheme::Light)
                QSKIP("当前窗口平台不支持测试时覆盖系统主题");
        }
        QApplication::setPalette(light);
        DesktopViewer dialog(nullptr, true, true);
        dialog.show();
        auto *header = dialog.findChild<QWidget *>("viewerHeader");
        auto *tabs = dialog.findChild<QTabBar *>("displayTabs");
        auto *center = dialog.findChild<QPushButton *>("controlCenterButton");
        auto *network = dialog.findChild<QLabel *>("networkSignal");
        auto *popup = dialog.findChild<QWidget *>("controlCenterPopup");
        QVERIFY(header && tabs && center && network && popup);
        QTest::mouseClick(center, Qt::LeftButton);
        QTRY_VERIFY(popup->isVisible());
        QVERIFY(header->styleSheet().contains("#EFF3F9") && popup->styleSheet().contains("#182842"));
        const auto lightControl = center->icon().pixmap(16).toImage();
        const auto lightSignal = network->pixmap().toImage();
        const auto lightTab = tabs->tabIcon(0).pixmap(16).toImage();
        if (scheme == Qt::ColorScheme::Unknown) {
            QApplication::setPalette(dark);
        } else {
            hints->setColorScheme(Qt::ColorScheme::Dark);
            if (hints->colorScheme() != Qt::ColorScheme::Dark)
                QSKIP("当前窗口平台不支持测试时覆盖系统主题");
        }
        QTRY_VERIFY(header->styleSheet().contains("#141E2F") && popup->styleSheet().contains("#EAF1FC"));
        QVERIFY(popup->isVisible());
        QVERIFY(center->icon().pixmap(16).toImage() != lightControl);
        QVERIFY(network->pixmap().toImage() != lightSignal);
        QVERIFY(tabs->tabIcon(0).pixmap(16).toImage() != lightTab);

        if (scheme == Qt::ColorScheme::Unknown)
            dialog.setPalette(light);
        else
            hints->setColorScheme(Qt::ColorScheme::Light);
        QTRY_VERIFY(header->styleSheet().contains("#EFF3F9") && popup->styleSheet().contains("#182842"));
    }

    void sessionStatusThemeChange()
    {
        if (QGuiApplication::platformName() != QStringLiteral("offscreen"))
            QSKIP("仅使用离屏会话，避免调用系统采集。");
        const auto original = QApplication::palette();
        const auto restore = qScopeGuard([&] { QApplication::setPalette(original); });
        const auto switchPalette = [&](bool dark) {
            auto colors = original;
            colors.setColor(QPalette::Window, QColor(dark ? "#1E222A" : "#ECEEF2"));
            colors.setColor(QPalette::Midlight, QColor(dark ? "#1F1F1F" : "#D9DFE7"));
            for (auto role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText})
                colors.setColor(role, QColor(dark ? "#FFFFFF" : "#000000"));
            for (auto role : {QPalette::Base, QPalette::Button})
                colors.setColor(role, QColor(dark ? "#171717" : "#FFFFFF"));
            QApplication::setPalette(colors);
            QCoreApplication::processEvents();
        };
        switchPalette(true);
        HostPrivacyBarSession session;
        QVERIFY(session.ready);
        QVBoxLayout layout(&session.window);
        layout.setContentsMargins(12, 12, 12, 12);
        layout.addWidget(&session.controls);
        layout.addStretch();
        session.window.resize(420, 260);
        session.window.show();
        auto &card = session.controls;
        auto *allow = card.findChild<QPushButton *>("allowDesktop");
        auto *remember = card.findChild<QPushButton *>("rememberAccess");
        auto *stop = card.findChild<QPushButton *>("endDesktop");
        QVERIFY(allow && remember && stop);
        session.request();
        QTRY_COMPARE(session.share.state(), DesktopSession::Requested);
        // 申请过程中切换主题不能触发授权，也不能遗漏隐藏的按钮。
        for (const bool dark : {true, false, true}) {
            switchPalette(dark);
            QCOMPARE(session.share.state(), DesktopSession::Requested);
            QVERIFY(allow->isVisible() && remember->isVisible() && stop->isVisible());
            QVERIFY(remember->styleSheet().contains(dark ? "#3163CA" : "#205BCD"));
            QVERIFY(allow->styleSheet().contains(dark ? "#27374F" : "#F8FAFE"));
            QVERIFY(stop->styleSheet().contains(dark ? "#4A2637" : "#FFE9ED"));
        }
        allow->click();
        QTRY_COMPARE(session.share.state(), DesktopSession::Sharing);
        QTRY_COMPARE(session.receive.state(), DesktopSession::Viewing);
        session.window.resize(560, 380);
        auto *transfer = card.findChild<QLabel *>("transferStatus");
        auto *file = card.findChild<QPushButton *>("chooseTransferFile");
        QLabel *status = nullptr;
        for (auto *label : card.findChildren<QLabel *>(Qt::FindDirectChildrenOnly))
            if (label->isVisible() && !label->text().isEmpty())
                status = label;
        QVERIFY(status && transfer && transfer->isVisible() && file && file->isVisible());
        QTRY_VERIFY(session.share.dataLink().ready() && session.receive.dataLink().ready());
        auto *clipboard = transfer->parentWidget()->findChild<QCheckBox *>();
        QVERIFY(clipboard && clipboard->isEnabled());
        session.receive.dataLink().enableClipboard(true);
        if (!clipboard->isChecked())
            clipboard->click();
        QTRY_VERIFY(session.share.dataLink().clipboardEnabled() && session.receive.dataLink().clipboardEnabled());

        const auto luminance = [](QColor c) {
            const auto linear = [](double x) {
                return x <= 0.04045 ? x / 12.92 : std::pow((x + 0.055) / 1.055, 2.4);
            };
            return 0.2126 * linear(c.redF()) + 0.7152 * linear(c.greenF()) + 0.0722 * linear(c.blueF());
        };
        QStringList failures;
        for (const bool dark : {true, false, true}) {
            switchPalette(dark);
            QVERIFY(file->styleSheet().contains(dark ? "#27374F" : "#F8FAFE"));
            QVERIFY(stop->styleSheet().contains(dark ? "#4A2637" : "#FFE9ED"));
            // 离屏后端不会对带样式表的整棵子树广播系统换肤事件，补发通知以模拟平台更新。
            // 保留控件自己的调色板和样式表，让真实绘制结果反映二者是否匹配。
            QEvent changed(QEvent::ApplicationPaletteChange);
            QCoreApplication::sendEvent(&card, &changed);
            for (auto *child : card.findChildren<QWidget *>()) {
                QEvent notification(QEvent::ApplicationPaletteChange);
                QCoreApplication::sendEvent(child, &notification);
            }
            QCoreApplication::processEvents();
            QCOMPARE(session.share.state(), DesktopSession::Sharing);
            QVERIFY(file->isEnabled() && clipboard->isEnabled() && clipboard->isChecked());
            // 从同一张实际渲染图读取卡片留白和字形，避免调色板正常但样式表仍沿用旧底色。
            const auto image = card.grab().toImage();
            const auto scale = image.devicePixelRatio();
            for (auto *label : {status, transfer}) {
                const auto box = QRectF(label->mapTo(&card, QPoint{}), label->size());
                const auto pixels = QRectF(box.topLeft() * scale, box.size() * scale).toRect();
                QVERIFY(!pixels.isEmpty() && image.rect().contains(pixels));
                const auto bg = image.pixelColor(qRound(5 * scale), pixels.center().y());
                const double background = luminance(bg) + 0.05;
                double contrast = 1;
                QColor ink = bg;
                for (int y = pixels.top(); y <= pixels.bottom(); ++y) {
                    for (int x = pixels.left(); x <= pixels.right(); ++x) {
                        const auto color = image.pixelColor(x, y);
                        const double foreground = luminance(color) + 0.05;
                        const auto ratio = qMax(background, foreground) / qMin(background, foreground);
                        if (ratio > contrast) {
                            contrast = ratio;
                            ink = color;
                        }
                    }
                }
                const auto details = QStringLiteral("%1 %2 底色 %3 前景 %4 对比度 %5")
                    .arg(dark ? "深色" : "浅色", label == status ? "会话" : "传输", bg.name(), ink.name())
                    .arg(contrast, 0, 'f', 2);
                if (contrast < 4.5 || bg != QColor(dark ? "#202C40" : "#FFFFFF"))
                    failures << details;
            }
        }
        // 窗口隐藏时只靠应用本身的调色板传播，重新打开应直接显示浅色主题。
        session.window.hide();
        switchPalette(false);
        session.window.show();
        QTRY_VERIFY(card.isVisible() && transfer->isVisible());
        QCOMPARE(session.share.state(), DesktopSession::Sharing);
        QVERIFY(file->isEnabled() && clipboard->isChecked() && session.share.dataLink().clipboardEnabled());
        const auto reopened = card.grab().toImage();
        QCOMPARE(reopened.pixelColor(qRound(5 * reopened.devicePixelRatio()), reopened.height() / 2), QColor("#FFFFFF"));
        QVERIFY(transfer->styleSheet().contains("#4E6079"));
        QVERIFY(file->styleSheet().contains("#F8FAFE"));
        session.receive.stop();
        QTRY_COMPARE(session.share.state(), DesktopSession::Idle);
        QVERIFY2(failures.isEmpty(), qPrintable(failures.join(u'\n')));
    }

    void hostPrivacyBarSharingLifecycle()
    {
        HostPrivacyBarSession session;
        QVERIFY(session.ready);
        auto &share = session.share;
        auto &receive = session.receive;

        for (const bool interactive : {false, true}) {
            session.request(interactive);
            QTRY_COMPARE(share.state(), DesktopSession::Requested);
            QVERIFY(!findHostPrivacyBar());
            share.accept();
            QTRY_COMPARE(share.state(), DesktopSession::Sharing);
            QTRY_COMPARE(receive.state(), DesktopSession::Viewing);
            const QPointer<QWidget> bar(findHostPrivacyBar());
            QVERIFY(bar && bar->isVisible() && bar->windowType() == Qt::Tool);
            QVERIFY(bar->testAttribute(Qt::WA_TranslucentBackground));
            QVERIFY(bar->testAttribute(Qt::WA_ShowWithoutActivating));
            QVERIFY(bar->windowFlags().testFlag(Qt::WindowStaysOnTopHint));
            QVERIFY(bar->windowFlags().testFlag(Qt::WindowDoesNotAcceptFocus));
#ifdef Q_OS_MACOS
            QVERIFY(bar->testAttribute(Qt::WA_MacAlwaysShowToolWindow));
            if (QGuiApplication::platformName() != QStringLiteral("offscreen"))
                QVERIFY(isMacNonActivatingPanel(bar->windowHandle()));
#endif
            session.window.hide();
            QTRY_VERIFY(!hasVisibleAppWindow());
            QVERIFY(shouldShowDevicesOnActivate());
            auto *status = bar->findChild<QLabel *>("hostPrivacyStatus");
            auto *sound = bar->findChild<QPushButton *>("hostPrivacySound");
            auto *collapse = bar->findChild<QPushButton *>("hostPrivacyCollapse");
            auto *stop = bar->findChild<QPushButton *>("hostPrivacyStop");
            QVERIFY(status && sound && collapse && stop);
            QCOMPARE(bar->cursor().shape(), Qt::OpenHandCursor);
            for (const auto *button : {sound, collapse, stop})
                QCOMPARE(button->cursor().shape(), Qt::PointingHandCursor);
            const auto message = (interactive ? QStringLiteral("正在被 %1 控制") : QStringLiteral("正在向 %1 共享"))
                                     .arg(session.viewer.name);
            QCOMPARE(status->text(), message);
            QCOMPARE(bar->accessibleName(), message);
            QCOMPARE(sound->isVisible(), interactive);
            const auto area = bar->screen()->availableGeometry();
            QTRY_COMPARE(bar->pos(), QPoint(area.x() + (area.width() - bar->width()) / 2, area.y() + 8));
            const int expandedWidth = bar->width();
            QTest::mousePress(collapse, Qt::LeftButton);
            QVERIFY(bar->property("wwmmToolInteracting").toBool());
            QVERIFY(!shouldShowDevicesOnActivate());
            QTest::mouseRelease(collapse, Qt::LeftButton);
            QTRY_VERIFY(bar->width() < expandedWidth && !stop->isVisible());
            QVERIFY(shouldShowDevicesOnActivate());
            QTest::mouseClick(collapse, Qt::LeftButton);
            QTRY_VERIFY(stop->isVisible());
            QCOMPARE(status->text(), message);

            if (interactive) {
                QTest::mouseClick(sound, Qt::LeftButton);
                QVERIFY(share.localSound() && sound->isChecked());
                QTRY_VERIFY(receive.peerSound());
                share.enableSound(false);
                QVERIFY(!sound->isChecked());

                const auto initial = bar->pos();
                const QPoint local(14, bar->height() / 2);
                const auto global = bar->mapToGlobal(local);
                sendPrivacyMouse(*bar, QEvent::MouseButtonPress, global, Qt::LeftButton, Qt::LeftButton);
                QVERIFY(!shouldShowDevicesOnActivate());
                QCOMPARE(bar->cursor().shape(), Qt::ClosedHandCursor);
                const auto destination = global + QPoint(34, 12);
                sendPrivacyMouse(*bar, QEvent::MouseMove, destination, Qt::NoButton, Qt::LeftButton);
                QVERIFY(!shouldShowDevicesOnActivate());
                sendPrivacyMouse(*bar, QEvent::MouseButtonRelease, destination, Qt::LeftButton, Qt::NoButton);
                QCOMPARE(bar->pos(), initial + QPoint(34, 12));
                QCOMPARE(bar->cursor().shape(), Qt::OpenHandCursor);
                QVERIFY(shouldShowDevicesOnActivate());
#ifdef Q_OS_MACOS
                if (QGuiApplication::platformName() != QStringLiteral("offscreen"))
                    QVERIFY(isMacNonActivatingPanel(bar->windowHandle()));
#endif
                QTest::mouseClick(stop, Qt::LeftButton);
                QCOMPARE(share.state(), DesktopSession::Idle);
                QVERIFY(!bar || !bar->isVisible());
            } else {
                receive.stop();
            }
            QTRY_COMPARE(share.state(), DesktopSession::Idle);
            QTRY_COMPARE(receive.state(), DesktopSession::Idle);
            QTRY_VERIFY(!bar && !findHostPrivacyBar());
        }
    }

    void hostPrivacyBarPositionMemory()
    {
        HostPrivacyBarSession session;
        QVERIFY(session.ready && session.start());
        QPointer<QWidget> bar(findHostPrivacyBar());
        QVERIFY(bar && bar->isVisible());
        const auto area = bar->screen()->availableGeometry();
        const auto defaultPosition = QPoint(area.left() + (area.width() - bar->width()) / 2, area.top() + 8);
        QCOMPARE(bar->pos(), defaultPosition);
        QCOMPARE(bar->property("wwmmPrivacyEdge").toString(), QStringLiteral("none"));
        const auto origin = bar->mapToGlobal(QPoint(14, bar->height() / 2));
        const auto jitter = origin - QPoint(0, 2);
        sendPrivacyMouse(*bar, QEvent::MouseButtonPress, origin, Qt::LeftButton, Qt::LeftButton);
        sendPrivacyMouse(*bar, QEvent::MouseMove, jitter, Qt::NoButton, Qt::LeftButton);
        QCOMPARE(bar->pos(), defaultPosition);
        sendPrivacyMouse(*bar, QEvent::MouseButtonRelease, jitter, Qt::LeftButton, Qt::NoButton);
        leavePrivacyBar(*bar);
        QTest::qWait(450);
        QVERIFY(!bar->property("wwmmPrivacyHidden").toBool());
        QCOMPARE(bar->pos(), defaultPosition);
        QCOMPARE(bar->property("wwmmPrivacyEdge").toString(), QStringLiteral("none"));
        QVERIFY(!QSettings().childGroups().contains(QStringLiteral("hostPrivacyBar")));

        // 达到阈值后沿原抓取点移动，向上拖 8 像素即可从默认位置吸附。
        enterPrivacyBar(*bar);
        sendPrivacyMouse(*bar, QEvent::MouseButtonPress, origin, Qt::LeftButton, Qt::LeftButton);
        const QPoint threshold(1, -3);
        sendPrivacyMouse(*bar, QEvent::MouseMove, origin + threshold, Qt::NoButton, Qt::LeftButton);
        QCOMPARE(bar->pos(), defaultPosition + threshold);
        const auto atTop = origin - QPoint(0, 8);
        sendPrivacyMouse(*bar, QEvent::MouseMove, atTop, Qt::NoButton, Qt::LeftButton);
        QCOMPARE(bar->y(), area.top());
        sendPrivacyMouse(*bar, QEvent::MouseButtonRelease, atTop, Qt::LeftButton, Qt::NoButton);
        QVERIFY(bar->property("wwmmPrivacyHidden").toBool());
        QCOMPARE(bar->property("wwmmPrivacyEdge").toString(), QStringLiteral("top"));

        // 拖动吸附时没有收到离开事件，直接点击把手后仍应能自动缩回。
        const auto handleCenter = bar->mapToGlobal(bar->rect().center());
        sendPrivacyMouse(*bar, QEvent::MouseButtonPress, handleCenter, Qt::LeftButton, Qt::LeftButton);
        QVERIFY(!bar->property("wwmmPrivacyHidden").toBool());
        sendPrivacyMouse(*bar, QEvent::MouseButtonRelease, handleCenter, Qt::LeftButton, Qt::NoButton);
        QTRY_VERIFY_WITH_TIMEOUT(bar->property("wwmmPrivacyHidden").toBool(), 1000);
        enterPrivacyBar(*bar);
        QCOMPARE(bar->pos(), defaultPosition);

        const auto expanded = bar->size();
        const auto destination = area.topLeft() + QPoint((area.width() - expanded.width()) * 3 / 5,
                                                         (area.height() - expanded.height()) / 2);
        const auto center = destination + QPoint(expanded.width() / 2, expanded.height() / 2);
        dragPrivacyBarTo(*bar, destination);
        QCOMPARE(bar->pos(), destination);
        QSettings saved;
        QCOMPARE(saved.value("hostPrivacyBar/posX").toDouble(), double(center.x() - area.left()) / area.width());
        QCOMPARE(saved.value("hostPrivacyBar/posY").toDouble(), double(center.y() - area.top()) / area.height());
        QCOMPARE(saved.value("hostPrivacyBar/edge").toString(), QStringLiteral("none"));

        auto *collapse = bar->findChild<QPushButton *>("hostPrivacyCollapse");
        auto *status = bar->findChild<QLabel *>("hostPrivacyStatus");
        QVERIFY(collapse && status);
        QTest::mouseClick(collapse, Qt::LeftButton);
        QCOMPARE(collapse->text(), QStringLiteral("▾"));
        QCOMPARE(status->text(), QStringLiteral("控制中"));
        QVERIFY(bar->width() < expanded.width());
        QCOMPARE(bar->pos() + QPoint(bar->width() / 2, bar->height() / 2), center);
        session.share.stop();
        QTRY_COMPARE(session.receive.state(), DesktopSession::Idle);
        QTRY_VERIFY(!bar);

        QVERIFY(session.start());
        bar = findHostPrivacyBar();
        QVERIFY(bar && bar->isVisible());
        QCOMPARE(bar->size(), expanded);
        QCOMPARE(bar->pos(), destination);
        collapse = bar->findChild<QPushButton *>("hostPrivacyCollapse");
        QVERIFY(collapse && !collapse->isChecked());
        QCOMPARE(collapse->text(), QStringLiteral("▴"));

        // 底边仅限制拖动范围，松手后维持完整胶囊。
        dragPrivacyBarTo(*bar, QPoint(destination.x(), area.bottom() + 24));
        QCOMPARE(bar->geometry().bottom(), area.bottom());
        QCOMPARE(bar->x(), destination.x());
        QCOMPARE(bar->property("wwmmPrivacyEdge").toString(), QStringLiteral("none"));
        leavePrivacyBar(*bar);
        QTest::qWait(450);
        QVERIFY(!bar->property("wwmmPrivacyHidden").toBool());
        QCOMPARE(bar->size(), expanded);
    }

    void hostPrivacyBarEdgeHiding_data()
    {
        QTest::addColumn<QString>("edge");
        QTest::newRow("top") << QStringLiteral("top");
        QTest::newRow("left") << QStringLiteral("left");
        QTest::newRow("right") << QStringLiteral("right");
    }

    void hostPrivacyBarEdgeHiding()
    {
        QFETCH(QString, edge);
        const bool top = edge == QStringLiteral("top");
        const bool left = edge == QStringLiteral("left");
        HostPrivacyBarSession session;
        QVERIFY(session.ready && session.start(!left));
        auto *bar = findHostPrivacyBar();
        QVERIFY(bar && bar->isVisible());
        auto *status = bar->findChild<QLabel *>("hostPrivacyStatus");
        auto *collapse = bar->findChild<QPushButton *>("hostPrivacyCollapse");
        auto *sound = bar->findChild<QPushButton *>("hostPrivacySound");
        auto *stop = bar->findChild<QPushButton *>("hostPrivacyStop");
        QVERIFY(status && collapse && sound && stop);
        const auto area = bar->screen()->availableGeometry();
        const auto expanded = bar->size();
        const auto freePosition = area.center() - QPoint(expanded.width() / 2, expanded.height() / 2);
        const int rightmost = area.right() + 1 - expanded.width();
        const auto hidden = [bar] { return bar->property("wwmmPrivacyHidden").toBool(); };
        const auto gap = [&] {
            if (top)
                return bar->y() - area.top();
            return left ? bar->x() - area.left() : area.right() - bar->geometry().right();
        };
        const auto anchor = [&] { return top ? bar->x() + bar->width() / 2 : bar->y() + bar->height() / 2; };
        const QSize handleSize = top ? QSize(68, 6) : QSize(6, 68);

        // 顶边用例同时距左边 12 像素，验证临界吸附和等距优先级。
        const QPoint drop(left || top ? area.left() + 12 : rightmost - 12,
                          top ? area.top() + 12 : freePosition.y());
        const int expectedAnchor = top ? drop.x() + expanded.width() / 2 : drop.y() + expanded.height() / 2;
        dragPrivacyBarTo(*bar, drop);
        QVERIFY(hidden());
        QCOMPARE(bar->property("wwmmPrivacyEdge").toString(), edge);
        QCOMPARE(QSettings().value("hostPrivacyBar/edge").toString(), edge);
        QCOMPARE(bar->size(), handleSize);
        QCOMPARE(gap(), 0);
        QCOMPARE(anchor(), expectedAnchor);
        QVERIFY(!status->isVisible() && !collapse->isVisible() && !sound->isVisible() && !stop->isVisible());
        QCOMPARE(bar->findChild<QPushButton *>("hostPrivacyStop"), stop);

        // 统一按顶边方向取样，核对贴屏直角、向内圆弧、描边和两种状态微光。
        const auto rendered = bar->grab().toImage();
        const auto pixel = [&](int x, int y) {
            const QPoint point = top ? QPoint(x, y) : left ? QPoint(y, 67 - x) : QPoint(5 - y, x);
            const auto scale = rendered.devicePixelRatio();
            return rendered.pixelColor(int((point.x() + 0.5) * scale), int((point.y() + 0.5) * scale));
        };
        const auto fill = pixel(11, 2);
        QCOMPARE(fill.alpha(), 238);
        QVERIFY(qAbs(fill.red() - 30) <= 1 && qAbs(fill.green() - 34) <= 1 && qAbs(fill.blue() - 42) <= 1);
        QVERIFY(pixel(0, 0).alpha() > 200 && pixel(0, 5).alpha() == 0);
        QVERIFY(pixel(11, 0).red() > fill.red());
        const auto light = pixel(34, 2);
        QVERIFY(left ? light.green() > light.red() : light.red() > light.green());
        QVERIFY(pixel(34, 1).green() > fill.green());

        enterPrivacyBar(*bar);
        QVERIFY(!hidden() && stop->isVisible());
        QCOMPARE(bar->size(), expanded);
        QCOMPARE(gap(), 8);
        QCOMPARE(anchor(), expectedAnchor);
        if (top) {
            leavePrivacyBar(*bar);
            QTest::qWait(150);
            enterPrivacyBar(*bar);
            QTest::qWait(450);
            QVERIFY(!hidden());

            // 拖出按钮的按压外观会提前消失，窗口仍需维持交互状态直至松手。
            QTest::mousePress(collapse, Qt::LeftButton);
            const auto outside = collapse->mapToGlobal(collapse->rect().bottomRight() + QPoint(10, 10));
            sendPrivacyMouse(*collapse, QEvent::MouseMove, outside, Qt::NoButton, Qt::LeftButton);
            QVERIFY(!collapse->isDown() && bar->property("wwmmToolInteracting").toBool());
            leavePrivacyBar(*bar);
            QTest::qWait(450);
            QVERIFY(!hidden());
            sendPrivacyMouse(*collapse, QEvent::MouseButtonRelease, outside, Qt::LeftButton, Qt::NoButton);
            QVERIFY(!bar->property("wwmmToolInteracting").toBool());
        }
        enterPrivacyBar(*bar);
        QTest::mouseClick(collapse, Qt::LeftButton);
        QVERIFY(collapse->isChecked() && bar->width() < expanded.width());
        const auto collapsed = bar->size();
        QCOMPARE(gap(), 8);
        QCOMPARE(anchor(), expectedAnchor);

        QElapsedTimer delay;
        delay.start();
        leavePrivacyBar(*bar);
        QTest::qWait(200);
        QVERIFY(!hidden());
        QTRY_VERIFY_WITH_TIMEOUT(hidden(), 1000);
        QVERIFY(delay.elapsed() >= 400);
        QCOMPARE(bar->size(), handleSize);
        QCOMPARE(gap(), 0);
        QCOMPARE(anchor(), expectedAnchor);

        if (top) {
            const auto handleCenter = bar->mapToGlobal(bar->rect().center());
            sendPrivacyMouse(*bar, QEvent::MouseButtonPress, handleCenter, Qt::LeftButton, Qt::LeftButton);
            QVERIFY(bar->property("wwmmToolInteracting").toBool());
            sendPrivacyMouse(*bar, QEvent::MouseButtonRelease, handleCenter, Qt::LeftButton, Qt::NoButton);
            QVERIFY(!bar->property("wwmmToolInteracting").toBool());
        } else {
            enterPrivacyBar(*bar);
        }
        QVERIFY(!hidden() && collapse->isVisible() && collapse->isChecked() && !stop->isVisible());
        QCOMPARE(collapse->text(), QStringLiteral("▾"));
        QCOMPARE(bar->size(), collapsed);
        QCOMPARE(gap(), 8);
        QCOMPARE(anchor(), expectedAnchor);
        QTest::mouseClick(collapse, Qt::LeftButton);
        QVERIFY(!collapse->isChecked() && stop->isVisible());
        QCOMPARE(bar->size(), expanded);
        QCOMPARE(gap(), 8);
        QCOMPARE(anchor(), expectedAnchor);

        const QPoint detached(top ? freePosition.x() : left ? area.left() + 13 : rightmost - 13,
                              top ? area.top() + 13 : freePosition.y());
        dragPrivacyBarTo(*bar, detached);
        QCOMPARE(bar->pos(), detached);
        QCOMPARE(bar->property("wwmmPrivacyEdge").toString(), QStringLiteral("none"));
        QCOMPARE(QSettings().value("hostPrivacyBar/edge").toString(), QStringLiteral("none"));
        QVERIFY(!hidden());
    }

    void hostPrivacyBarEdgeReconnectReminder()
    {
        HostPrivacyBarSession session;
        QVERIFY(session.ready && session.start());
        QPointer<QWidget> bar(findHostPrivacyBar());
        QVERIFY(bar);
        const auto area = bar->screen()->availableGeometry();
        const auto expanded = bar->size();
        auto *collapse = bar->findChild<QPushButton *>("hostPrivacyCollapse");
        QVERIFY(collapse);
        QTest::mouseClick(collapse, Qt::LeftButton);
        QVERIFY(collapse->isChecked());
        const int centerY = area.center().y();
        dragPrivacyBarTo(*bar, QPoint(area.right() + 1 - bar->width(), centerY - bar->height() / 2));
        QVERIFY(bar->property("wwmmPrivacyHidden").toBool());
        session.share.stop();
        QTRY_COMPARE(session.receive.state(), DesktopSession::Idle);
        QTRY_VERIFY(!bar);

        for (const bool hovering : {false, true}) {
            session.request();
            QTRY_COMPARE(session.share.state(), DesktopSession::Requested);
            QElapsedTimer reminder;
            reminder.start();
            session.share.accept();
            QTRY_COMPARE(session.receive.state(), DesktopSession::Viewing);
            bar = findHostPrivacyBar();
            QVERIFY(bar && bar->isVisible());
            collapse = bar->findChild<QPushButton *>("hostPrivacyCollapse");
            QVERIFY(collapse && !collapse->isChecked());
            QCOMPARE(bar->property("wwmmPrivacyEdge").toString(), QStringLiteral("right"));
            QCOMPARE(bar->size(), expanded);
            QCOMPARE(bar->geometry().right(), area.right() - 8);
            QCOMPARE(bar->y() + bar->height() / 2, centerY);
            leavePrivacyBar(*bar);
            if (hovering)
                enterPrivacyBar(*bar);
            QTest::qWait(2000);
            QVERIFY(!bar->property("wwmmPrivacyHidden").toBool());
            if (hovering) {
                QTest::qWait(650);
                QVERIFY(!bar->property("wwmmPrivacyHidden").toBool());
                leavePrivacyBar(*bar);
                QTest::qWait(200);
                QVERIFY(!bar->property("wwmmPrivacyHidden").toBool());
            }
            QTRY_VERIFY_WITH_TIMEOUT(bar->property("wwmmPrivacyHidden").toBool(), 1300);
            QVERIFY(reminder.elapsed() >= 2500);
            QCOMPARE(bar->size(), QSize(6, 68));
            QCOMPARE(bar->geometry().right(), area.right());
            QCOMPARE(bar->y() + bar->height() / 2, centerY);
            session.share.stop();
            QTRY_COMPARE(session.receive.state(), DesktopSession::Idle);
            QTRY_VERIFY(!bar);
        }
    }

    void viewerFileDrops()
    {
        QTemporaryDir files;
        QVERIFY(files.isValid());
        const QStringList paths{files.filePath("first.txt"), files.filePath("第二个.txt")};
        for (const auto &path : paths) {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
        }
        QMimeData mime;
        mime.setUrls({QUrl("https://example.com/file.txt"), QUrl::fromLocalFile(paths.first()),
                      QUrl::fromLocalFile(files.path()), QUrl::fromLocalFile(files.filePath("missing.txt")),
                      QUrl::fromLocalFile(paths.last())});
        QVERIFY(droppedFiles(nullptr).isEmpty());
        QCOMPARE(droppedFiles(&mime), paths);
        QCOMPARE(droppedFile(&mime), paths.first());

        DesktopViewer viewer(nullptr, true);
        viewer.allowFileDrops(true);
        QSignalSpy all(&viewer, &DesktopViewer::filesDropped);
        QSignalSpy first(&viewer, &DesktopViewer::fileDropped);
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
        const QPointF position(10, 10);
#else
        const QPoint position(10, 10);
#endif
        for (auto *target : {static_cast<QObject *>(&viewer), static_cast<QObject *>(viewer.inputSurface())}) {
            QDragEnterEvent enter(position, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
            QCoreApplication::sendEvent(target, &enter);
            QVERIFY(enter.isAccepted());
            QDropEvent drop(QPointF(position), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
            QCoreApplication::sendEvent(target, &drop);
            QVERIFY(drop.isAccepted());
            QCOMPARE(all.last().first().toStringList(), paths);
            QCOMPARE(first.last().first().toString(), paths.first());
        }
        QCOMPARE(all.size(), 2);
        QCOMPARE(first.size(), 2);
    }

    void downloadPathConflicts()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QCOMPARE(uniqueDownloadPath(dir.path(), "report.pdf"), dir.filePath("report.pdf"));
        for (const auto &name : {"report.pdf", "report (1).pdf", ".hidden", "README"}) {
            QFile file(dir.filePath(name));
            QVERIFY(file.open(QIODevice::WriteOnly));
        }
        QCOMPARE(uniqueDownloadPath(dir.path(), "report.pdf"), dir.filePath("report (2).pdf"));
        QCOMPARE(uniqueDownloadPath(dir.path(), ".hidden"), dir.filePath(".hidden (1)"));
        QCOMPARE(uniqueDownloadPath(dir.path(), "README"), dir.filePath("README (1)"));
        QVERIFY(QDir(dir.path()).mkdir("archive.zip"));
        QCOMPARE(uniqueDownloadPath(dir.path(), "archive.zip"), dir.filePath("archive (1).zip"));
    }

    void transferQueueContinuesAfterRejectedName()
    {
        Node sender("发送端"), receiver("接收端");
        QVERIFY(sender.open() && receiver.open());
        SessionData outgoing(sender.store, nullptr), incoming(receiver.store, nullptr);
        TransferBar sending(outgoing, nullptr);
        QVERIFY(connectSessionData(sender, outgoing, receiver, incoming, true));
        QTRY_VERIFY(outgoing.ready() && incoming.ready());
        // 两个平台都能创建含零宽空格的文件，增强协议会在进入传输状态前直接拒绝它。
        const auto rejected = sender.dir.filePath(QStringLiteral("a\u200bb.txt"));
        const auto valid = sender.dir.filePath("next.txt");
        for (const auto &path : {rejected, valid}) {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
        }
        QSignalSpy notices(&outgoing, &SessionData::notice);
        sending.sendFiles({rejected, valid});
        QTRY_COMPARE(notices.size(), 1);
        QVERIFY(notices.first().first().toString().contains(QStringLiteral("文件名")));
        QTRY_COMPARE(incoming.fileState(), SessionData::Offered);
        QCOMPARE(incoming.fileName(), QStringLiteral("next.txt"));
        incoming.cancelFile();
        QTRY_COMPARE(outgoing.fileState(), SessionData::NoFile);
        // 最后一项被拒时也应清空旧批次，下一次发送的进度重新从第一项开始。
        notices.clear();
        sending.sendFile(rejected);
        QTRY_COMPARE(notices.size(), 1);
        sending.sendFile(valid);
        QTRY_COMPARE(incoming.fileState(), SessionData::Offered);
        auto *status = sending.findChild<QLabel *>("transferStatus");
        QVERIFY(status && status->text().startsWith("(1/1)"));
        incoming.cancelFile();
        QTRY_COMPARE(outgoing.fileState(), SessionData::NoFile);
    }

    void transferOfferFitsNarrowHost()
    {
        Node sender("发送端"), receiver("接收端");
        QVERIFY(sender.open() && receiver.open());
        SessionData outgoing(sender.store, nullptr), incoming(receiver.store, nullptr);
        TransferBar receiving(incoming, nullptr);
        // 420 像素主窗扣除两侧各 12 像素外边距与 9 像素卡片内边距。
        constexpr int narrowWidth = 420 - 2 * (12 + 9);
        receiving.resize(narrowWidth, 100);
        receiving.show();
        QVERIFY(connectSessionData(sender, outgoing, receiver, incoming, true));
        QTRY_VERIFY(outgoing.ready() && incoming.ready());
        const auto name = QStringLiteral("release-notes-with-a-very-long-application-version-number.pdf");
        QFile file(sender.dir.filePath(name));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.close();
        outgoing.offerFile(file.fileName());
        QTRY_COMPARE(incoming.fileState(), SessionData::Offered);
        auto *status = receiving.findChild<QLabel *>("transferStatus");
        QVERIFY(status);
        QTRY_VERIFY(receiving.minimumSizeHint().width() <= narrowWidth);
        QVERIFY(!status->text().contains(name));
        const auto narrowText = status->text();
        receiving.resize(518, 100);
        QTRY_VERIFY(status->text().size() > narrowText.size());
        QCOMPARE(incoming.fileName(), name);
        incoming.cancelFile();
        QTRY_COMPARE(outgoing.fileState(), SessionData::NoFile);
    }

    void transferQueueAndCompletion()
    {
        Node sender("发送端"), receiver("接收端");
        QVERIFY(sender.open() && receiver.open());
        const bool nativeDialogs = !QCoreApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
        QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
        const auto restore = qScopeGuard([nativeDialogs] {
            QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs, !nativeDialogs);
        });
        SessionData outgoing(sender.store, nullptr), incoming(receiver.store, nullptr);
        TransferBar sending(outgoing, nullptr);
        DesktopViewer viewer(nullptr, true, true);
        TransferBar receiving(incoming, &viewer, &viewer);
        viewer.addTools(&receiving);
        auto *sendStatus = sending.findChild<QLabel *>("transferStatus");
        auto *receiveStatus = receiving.findChild<QLabel *>("transferStatus");
        auto *choose = receiving.findChild<QPushButton *>("chooseTransferFile");
        auto *download = receiving.findChild<QPushButton *>("saveToDownloads");
        auto *reveal = receiving.findChild<QPushButton *>("revealSavedFile");
        auto *close = receiving.findChild<QPushButton *>("closeSavedFile");
        QVERIFY(sendStatus && receiveStatus && choose && download && reveal && close);
        QVERIFY(connectSessionData(sender, outgoing, receiver, incoming));
        QTRY_VERIFY(outgoing.ready() && incoming.ready());
        const QStringList names{"report.pdf", "notes.txt", "empty.txt"};
        const QList<QByteArray> contents{QByteArray(1024 * 1024, 'a'), QByteArray("second"), QByteArray{}};
        QStringList paths;
        for (qsizetype i = 0; i < names.size(); ++i) {
            paths.append(sender.dir.filePath(names.at(i)));
            QFile file(paths.last());
            QVERIFY(file.open(QIODevice::WriteOnly));
            QCOMPARE(file.write(contents.at(i)), contents.at(i).size());
        }
        sending.sendFiles(paths);
        for (qsizetype i = 0; i < names.size(); ++i) {
            QTRY_COMPARE(incoming.fileState(), SessionData::Offered);
            QCOMPARE(incoming.fileName(), names.at(i));
            QVERIFY(sendStatus->text().contains(QStringLiteral("(%1/3)").arg(i + 1)));
            QVERIFY(!download->isHidden() && download->isEnabled());
            QVERIFY(reveal->isHidden());
            choose->click();
            auto *dialog = receiving.findChild<QFileDialog *>();
            QVERIFY(dialog);
            const auto saved = receiver.dir.filePath("saved-" + names.at(i));
            dialog->setDirectory(receiver.dir.path());
            dialog->selectFile(saved);
            static_cast<QDialog *>(dialog)->accept();
            if (i == 0) {
                QTRY_VERIFY(sendStatus->text().contains("/s") && sendStatus->text().contains("约"));
                QTRY_VERIFY(receiveStatus->text().contains("/s") && receiveStatus->text().contains("约"));
            }
            // 离屏 CI 上首个文件需跨越 64 轮写盘与确认，允许较慢的虚拟化文件系统。
            QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(saved), 20000);
            QFile result(saved);
            QVERIFY(result.open(QIODevice::ReadOnly));
            QCOMPARE(result.readAll(), contents.at(i));
        }
        QTRY_COMPARE(outgoing.fileState(), SessionData::NoFile);
        QTRY_VERIFY(!reveal->isHidden() && !close->isHidden());
        QCOMPARE(receiveStatus->text(), QStringLiteral("已保存 saved-empty.txt"));
        close->click();
        QVERIFY(receiving.isHidden());
        QVERIFY(reveal->isHidden() && close->isHidden());

        receiving.sendFile(receiver.dir.filePath("saved-notes.txt"));
        QTRY_COMPARE(outgoing.fileState(), SessionData::Offered);
        QCOMPARE(outgoing.fileName(), QStringLiteral("saved-notes.txt"));
        outgoing.cancelFile();
        QTRY_COMPARE(incoming.fileState(), SessionData::NoFile);
        QVERIFY(reveal->isHidden());
    }

    void clipboardAutoSyncPreference()
    {
        QTemporaryDir settingsDir;
        QVERIFY(settingsDir.isValid());
        const auto format = QSettings::defaultFormat();
        const auto path = QFileInfo(QSettings(QSettings::IniFormat, QSettings::UserScope,
                                             "wwmm-settings-path").fileName()).absolutePath();
        const auto organization = QCoreApplication::organizationName();
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir.path());
        QCoreApplication::setOrganizationName("WWMM Clipboard Tests");
        const auto restore = qScopeGuard([&] {
            QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, path);
            QSettings::setDefaultFormat(format);
            QCoreApplication::setOrganizationName(organization);
        });
        Node sender("发送端"), receiver("接收端");
        QVERIFY(sender.open() && receiver.open());
        SessionData outgoing(sender.store, nullptr), incoming(receiver.store, nullptr);
        DesktopViewer viewer(nullptr, true, true);
        TransferBar bar(incoming, &viewer, &viewer);
        auto *autoSync = bar.findChild<QAction *>("autoClipboardSync");
        auto *clipboard = bar.findChild<QAction *>("sessionClipboardSync");
        QVERIFY(autoSync && clipboard && autoSync->isCheckable());
        QVERIFY(!autoSync->isChecked() && !TransferBar::autoClipboardSync());
        QVERIFY(connectSessionData(sender, outgoing, receiver, incoming));
        QTRY_VERIFY(outgoing.ready() && incoming.ready());
        QVERIFY(!incoming.localClipboard());
        autoSync->trigger();
        QVERIFY(TransferBar::autoClipboardSync() && !incoming.localClipboard());

        incoming.reset();
        QVERIFY(connectSessionData(sender, outgoing, receiver, incoming));
        QTRY_VERIFY(incoming.ready() && incoming.localClipboard());
        outgoing.enableClipboard(true);
        QTRY_VERIFY(outgoing.clipboardEnabled() && incoming.clipboardEnabled());
        QSignalSpy synced(&bar, &TransferBar::clipboardSynced);
        const auto text = QStringLiteral("远端文字😀");
        outgoing.copyText(text);
        QTRY_COMPARE(synced.size(), 1);
        QCOMPARE(synced.first().first().toString(), QStringLiteral("已同步远端文字"));
        QCOMPARE(QApplication::clipboard()->text(), text);
        QTRY_VERIFY(!outgoing.clipboardPending());

        QImage image(8, 8, QImage::Format_RGB32);
        image.fill(QColor(42, 81, 108));
        QBuffer encoded;
        QVERIFY(encoded.open(QIODevice::WriteOnly));
        QVERIFY(image.save(&encoded, "PNG"));
        const auto revision = outgoing.beginImage();
        QVERIFY(revision);
        outgoing.encodedImage(revision, encoded.data());
        QTRY_COMPARE(synced.size(), 2);
        QCOMPARE(synced.last().first().toString(), QStringLiteral("已同步远端截图"));
        const auto installed = QApplication::clipboard()->image();
        QCOMPARE(installed.size(), image.size());
        QCOMPARE(installed.pixelColor(0, 0), image.pixelColor(0, 0));

        clipboard->trigger();
        QVERIFY(!incoming.localClipboard());
        QTRY_VERIFY(!outgoing.clipboardEnabled());
        QSignalSpy changes(&incoming, &SessionData::changed);
        outgoing.enableClipboard(false);
        outgoing.enableClipboard(true);
        QTRY_COMPARE(changes.size(), 2);
        QVERIFY(!incoming.localClipboard());
        QCOMPARE(synced.size(), 2);
        incoming.reset();
        QVERIFY(connectSessionData(sender, outgoing, receiver, incoming));
        QTRY_VERIFY(incoming.ready() && incoming.localClipboard());
    }

    void viewerReceivesConnectionStats()
    {
        Node viewer("查看端"), host("共享工作站");
        QVERIFY(viewer.open() && host.open());
        QString error;
        QVERIFY(viewer.store.remember(host.store.publicKey(), "已配对名称", error));
        QVERIFY(host.store.remember(viewer.store.publicKey(), viewer.name, error));
        DesktopSession receive(viewer.probe, viewer.store, {});
        DesktopSession share(host.probe, host.store, {});
        auto peer = host.target();
        peer.os = localOS() == DesktopOS::macOS ? DesktopOS::windows : DesktopOS::macOS;
        receive.view(peer);
        QTRY_COMPARE(share.state(), DesktopSession::Requested);
        share.accept();
        QTRY_COMPARE(receive.state(), DesktopSession::Viewing);
        QCOMPARE(receive.peerName(), peer.name);
        QCOMPARE(receive.peerOS(), peer.os);
        const auto connection = receive.connectionStats();
        QCOMPARE(connection.tlsVersion, QStringLiteral("TLS 1.3"));
        QVERIFY(connection.cipherSuite.startsWith("TLS_"));
        QCOMPARE(connection.peer.address, peer.endpoint.address);
        QCOMPARE(connection.peer.port, peer.endpoint.port);
        QVERIFY(connection.tcpConnectMs && *connection.tcpConnectMs >= 0.0);

        ConnectionStats active;
        connect(&receive, &DesktopSession::connectionStatsChanged, this, [&] {
            const auto sample = receive.connectionStats();
            if (sample.videoBitsPerSecond > 0)
                active = sample;
        });
        QFile picture(QFINDTESTDATA("fixtures/test-pattern-idr.h264"));
        QVERIFY(picture.open(QIODevice::ReadOnly));
        QSignalSpy frames(&receive, &DesktopSession::frame);
        share.sendFrame(picture.readAll(), 90000, true);
        QTRY_COMPARE(frames.count(), 1);
        QTRY_VERIFY(active.videoBitsPerSecond > 0);
        QVERIFY(active.mediaBytesPerSecond > 0 && active.jitterMs && active.lossPercent);
        QCOMPARE(*active.lossPercent, 0.0);
        QTRY_COMPARE(receive.connectionStats().mediaBytesPerSecond, 0);
        QVERIFY(!receive.connectionStats().lossPercent);
    }

    void nativeDnsSd()
    {
        if (!qEnvironmentVariableIsSet("WWMM_TEST_NATIVE_DNSSD"))
            QSKIP("Opt-in test on an active LAN interface");
        auto physical = systemLanAddresses();
        QVERIFY(!physical.isEmpty());
        Node a("WWMM QA 甲"), b("WWMM QA 乙");
        a.links = {physical.first()};
        b.links = a.links;
        QVERIFY(a.open() && b.open());
        Discovery da(a.probe, a.store.publicKey(), a.name), db(b.probe, b.store.publicKey(), b.name);
        auto peer = [&]() -> std::optional<NearbyDevice> {
            for (const auto &v : da.devices())
                if (v.key == b.store.publicKey())
                    return v;
            return {};
        };
        QTRY_VERIFY2_WITH_TIMEOUT(peer().has_value(), qPrintable(da.issue() + " " + db.issue()), 15000);
        QCOMPARE(peer()->name, b.name);
        QCOMPARE(peer()->desktop, DesktopAccess::Control);
        QCOMPARE(peer()->endpoint.port, b.probe.endpoints().first().port);
        b.pairing.offer();
        QTRY_VERIFY(!b.pairing.code().isEmpty());
        a.pairing.pair(*peer(), b.pairing.code());
        QTRY_VERIFY(!a.pairing.busy());
        QCOMPARE(a.store.peers().size(), 1);
        QCOMPARE(b.store.peers().size(), 1);
        b.probe.setReceiving(false);
        QTRY_VERIFY_WITH_TIMEOUT(!peer().has_value(), 8000);
    }

    void nativeProcessDiscovery()
    {
        if (!qEnvironmentVariableIsSet("WWMM_TEST_NATIVE_DNSSD"))
            QSKIP("Opt-in cross-process LAN test");
        auto physical = systemLanAddresses();
        QVERIFY(!physical.isEmpty());
        Node client("测试客户端");
        client.links = {physical.first()};
        QVERIFY(client.open());
        client.probe.setReceiving(false);
        Discovery discovery(client.probe, client.store.publicKey(), client.name);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QProcess child;
        child.start(QCoreApplication::applicationFilePath(), {"--qa-lan-peer", dir.path()});
        QVERIFY(child.waitForStarted(3000));
        QFile file(dir.filePath("invitation.json"));
        QTRY_VERIFY_WITH_TIMEOUT(file.exists(), 6000);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto invite = QJsonDocument::fromJson(file.readAll()).object();
        file.close();
        const auto key = QByteArray::fromHex(invite["key"].toString().toLatin1());
        QCOMPARE(key.size(), 32);
        auto target = [&]() -> std::optional<NearbyDevice> {
            for (const auto &p : discovery.devices())
                if (p.key == key)
                    return p;
            return {};
        };
        QTRY_VERIFY2_WITH_TIMEOUT(target().has_value(), qPrintable(discovery.issue()), 12000);
        client.pairing.pair(*target(), invite["code"].toString());
        QTRY_VERIFY(!client.pairing.busy());
        QCOMPARE(client.store.peers().value(key), "跨进程测试设备");
        QTRY_COMPARE(child.state(), QProcess::NotRunning);
        QCOMPARE(child.exitCode(), 0);
        QTRY_VERIFY_WITH_TIMEOUT(!target().has_value(), 8000);
    }

    void multiDesktopSessions()
    {
        const IsolatedViewerSettings settings;
        QVERIFY(settings.isValid());
        Node controller("主控"), host1("被控甲"), host2("被控乙");
        QVERIFY(controller.open() && host1.open() && host2.open());
        QString error;
        QVERIFY(controller.store.remember(host1.store.publicKey(), host1.name, error));
        QVERIFY(controller.store.remember(host2.store.publicKey(), host2.name, error));
        QVERIFY(host1.store.remember(controller.store.publicKey(), controller.name, error));
        QVERIFY(host2.store.remember(controller.store.publicKey(), controller.name, error));
        QVERIFY(host1.store.setDirectAccess(controller.store.publicKey(), true, error));
        QVERIFY(host2.store.setDirectAccess(controller.store.publicKey(), true, error));
        controller.probe.setScope(NetworkScope::PrivateRouted);
        controller.store.saveEndpoint(host1.store.publicKey(), host1.target().endpoint);
        controller.store.saveEndpoint(host2.store.publicKey(), host2.target().endpoint);

        DesktopSession share1(host1.probe, host1.store, [](QString &) { return true; });
        DesktopSession share2(host2.probe, host2.store, [](QString &) { return true; });
        Discovery discovery(controller.probe, controller.store.publicKey(), controller.name,
                            [](QObject *parent) { return new FakeDns(parent); });
        DevicesPanel panel(controller.probe, discovery, controller.pairing, controller.store);
        panel.show();
        auto *list = panel.findChild<QListWidget *>("deviceList");
        auto *control = panel.findChild<QAction *>("controlDesktop");
        QVERIFY(list && control);
        const auto selectPeer = [&](const QByteArray &key) {
            for (int row = 0; row < list->count(); ++row) {
                if (list->item(row)->data(Qt::UserRole).toByteArray() == key) {
                    list->setCurrentRow(row);
                    return true;
                }
            }
            return false;
        };

        QTRY_VERIFY(selectPeer(host1.store.publicKey()));
        QTRY_VERIFY(control->isEnabled());
        control->trigger();
        QTRY_COMPARE(share1.state(), DesktopSession::Sharing);
        QTRY_COMPARE(panel.desktopSession().state(), DesktopSession::Viewing);
        QCOMPARE(panel.activeViewerSessions().size(), 1);

        // 已控制第一台后，应可同时打开第二台电脑的独立控制窗口。
        QVERIFY(selectPeer(host2.store.publicKey()));
        QTRY_VERIFY(control->isEnabled());
        control->trigger();
        QTRY_COMPARE(share2.state(), DesktopSession::Sharing);
        QTRY_COMPARE(panel.activeViewerSessions().size(), 2);
        auto sessions = panel.activeViewerSessions();
        QCOMPARE(sessions.at(0)->peerKey(), host1.store.publicKey());
        QCOMPARE(sessions.at(1)->peerKey(), host2.store.publicKey());
        QTRY_COMPARE(sessions.at(1)->state(), DesktopSession::Viewing);
        QVERIFY(!panel.allSessionsIdle());

        // 再次点击已连接设备不会重复创建第三条会话。
        control->trigger();
        QCOMPARE(panel.activeViewerSessions().size(), 2);

        // 结束附加会话后应自动回收，不影响第一台连接。
        sessions.at(1)->stop();
        QTRY_COMPARE(panel.activeViewerSessions().size(), 1);
        QCOMPARE(panel.desktopSession().state(), DesktopSession::Viewing);

        panel.desktopSession().stop();
        QTRY_VERIFY(panel.allSessionsIdle());
    }
};
int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    if (app.arguments().contains("--qa-tray")) {
        QWidget home;
        if (!qApp->windowIcon().isNull())
            return 9;
        DesktopTray tray(home);
#ifdef Q_OS_MACOS
        if (!qApp->windowIcon().isNull())
            return 9;
#elif defined(Q_OS_WIN)
        if (qApp->windowIcon().isNull())
            return 9;
#endif
        home.show();
        auto *icon = home.findChild<QSystemTrayIcon *>();
        if (!icon || icon->icon().isNull() || !icon->isVisible() || !icon->contextMenu())
            return 2;
        const auto version = QStringLiteral(WWMM_VERSION_STRING);
        auto *trayMenu = icon->contextMenu();
        if (icon->toolTip() != QStringLiteral("%1 v%2").arg(app.applicationName(), version))
            return 5;
        if (trayMenu->findChild<QAction *>("trayVersionInfo") ||
            trayMenu->findChild<QAction *>("trayAutoStartSetting") ||
            trayMenu->findChild<QAction *>("trayOpenAboutDialog"))
            return 10;
        auto *update = trayMenu->findChild<QAction *>("checkForUpdates");
        if (!update || !update->isEnabled() || update->text() != QStringLiteral("检查更新…") ||
            !home.findChild<DesktopUpdate *>())
            return 8;
        const auto actions = trayMenu->actions();
        auto *controlCenter = trayMenu->findChild<QAction *>("trayOpenControlCenter");
        auto *settings = trayMenu->findChild<QAction *>("trayOpenSettingsCenter");
        if (!controlCenter || !settings ||
            actions.first() != controlCenter ||
            controlCenter->text() != QStringLiteral("打开控制中心") ||
            controlCenter->menuRole() != QAction::NoRole ||
            settings->text() != QStringLiteral("设置中心…") ||
            settings->menuRole() != QAction::NoRole)
            return 12;
        if (actions.size() != 7 || actions.at(1)->isSeparator() || actions.at(1)->isVisible() ||
            actions.at(1)->text() != QStringLiteral("停止共享") ||
            !actions.at(2)->isSeparator() || actions.at(3) != settings ||
            actions.at(4) != update || !actions.at(5)->isSeparator() ||
            actions.at(6)->text() != QStringLiteral("退出 WWMM Remote") ||
            actions.at(6)->menuRole() != QAction::NoRole)
            return 13;
        bool reopened = false;
        QTimer::singleShot(0, &home, &QWidget::close);
        QTimer::singleShot(100, &home, [&] {
            if (home.isHidden()) {
                controlCenter->trigger();
                reopened = home.isVisible();
            }
            actions.last()->trigger();
        });
        QTimer::singleShot(3000, [] { QCoreApplication::exit(3); });
        const int code = app.exec();
        return reopened ? code : 4;
    }
    if (app.arguments().size() == 3 && app.arguments()[1] == "--qa-lan-peer")
        return serveTestPeer(app, app.arguments()[2]);
    PairTest test;
    return QTest::qExec(&test, argc, argv);
}
#include "pairing_test.moc"
