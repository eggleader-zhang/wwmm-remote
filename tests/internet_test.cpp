#include "internet_access.h"
#include "video_packets.h"
#include "desktop_viewer.h"
#include "desktop_controls.h"
#include "internet_dialogs.h"
#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QDateTime>
#include <QDialog>
#include <QFont>
#include <QFrame>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QNetworkInterface>
#include <QHostAddress>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QStackedWidget>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>
#include <QUdpSocket>
#include <QVBoxLayout>
#include <QtTest>
#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <algorithm>
#include <array>
#include <cmath>
#include "devices_panel.h"

namespace wwmm {
namespace {

// 测试辅助进程同时提供旧版 --hub 与新版 --account-hub 两种内存服务端模式。
QString networkTestHelper()
{
    auto helper = QCoreApplication::applicationDirPath() + "/wwmm-network-test";
#ifdef Q_OS_WIN
    helper += ".exe";
#endif
    return helper;
}

LanAddress loopbackLink()
{
    for (const auto &iface : QNetworkInterface::allInterfaces()) {
        if (!iface.flags().testFlag(QNetworkInterface::IsLoopBack))
            continue;
        for (const auto &entry : iface.addressEntries()) {
            if (entry.ip().protocol() != QAbstractSocket::IPv4Protocol)
                continue;
            QHostAddress address = entry.ip();
            address.setScopeId({});
            return {address, entry.prefixLength(), static_cast<unsigned>(iface.index()), iface.name()};
        }
    }
    return {QHostAddress(QHostAddress::LocalHost), 8, 1, QStringLiteral("lo")};
}

QList<LanAddress> loopbackLinks()
{
    return {loopbackLink()};
}

// 通过系统分配一个当前空闲的 UDP 端口，供固定端口用例探测与端到端联调使用。
quint16 freeUdpPort()
{
    for (int attempt = 0; attempt < 8; ++attempt) {
        QUdpSocket probe;
        if (!probe.bind(QHostAddress::Any, 0, QAbstractSocket::DontShareAddress))
            continue;
        const quint16 port = probe.localPort();
        probe.close();
        if (port >= 1024)
            return port;
    }
    return 0;
}

// 内存 mDNS 后端，仅用于把局域网发现结果注入控制中心列表。
class InternetFakeDns final : public DnsSdBackend
{
  public:
    using DnsSdBackend::DnsSdBackend;
    QList<Advertisement> advertisements;
    void start(const QList<unsigned> &, const QList<Advertisement> &ads) override { advertisements = ads; }
};

void resolveLanPeer(Discovery &discovery, InternetFakeDns *bus, const LanAddress &link, const QByteArray &key,
                    const QString &name, DesktopOS os = DesktopOS::macOS, quint16 port = defaultProbePort)
{
    if (!bus)
        return;
    const auto encodedName = QString::fromLatin1(name.toUtf8().toBase64(
        QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
    const ServiceFields fields{
        {"v", "2"}, {"desk", "3"}, {"input", "1"}, {"office", "1"}, {"media", "13"}, {"adapt", "1"},
        {"mackeys", "1"}, {"cursor", "1"}, {"cshape", "1"}, {"capslock", "1"}, {"qinit", "1"},
        {"stopr", "1"}, {"rtt", "1"}, {"fps", "1"}, {"hevc", "0"},
        {"pk", QString::fromLatin1(key.toHex())}, {"addr", link.address.toString()},
        {"name", encodedName}, {"os", os == DesktopOS::windows ? QStringLiteral("Windows") : QStringLiteral("macOS")}};
    emit bus->resolved(link.interfaceIndex, QStringLiteral("peer-one"), port, fields);
}

// 新版账号界面禁止出现服务器地址、IP 或 URL 文本及输入控件。
bool containsAddressLike(const QWidget &root)
{
    static const QRegularExpression forbidden(QStringLiteral(
        "(https?://|wss?://|\\b\\d{1,3}(?:\\.\\d{1,3}){3}\\b|服务器地址|IP ?地址|服务器端口)"));
    QStringList texts;
    for (auto *label : root.findChildren<QLabel *>()) {
        texts << label->text() << label->accessibleName() << label->toolTip();
    }
    for (auto *button : root.findChildren<QAbstractButton *>()) {
        texts << button->text() << button->accessibleName() << button->toolTip();
    }
    for (auto *input : root.findChildren<QLineEdit *>()) {
        texts << input->text() << input->placeholderText() << input->accessibleName() << input->toolTip();
    }
    return std::any_of(texts.cbegin(), texts.cend(), [&](const QString &text) {
        return !text.isEmpty() && forbidden.match(text).hasMatch();
    });
}

// 共享同一临时目录与内存保险库的测试设备，用于验证固定端口配置跨实例持久化。
struct ReloadableDevice {
    QTemporaryDir &dir;
    QByteArray &vault;
    DeviceStore store;
    LanProbe probe;
    DesktopSession desktop;
    InternetAccess internet;
    ReloadableDevice(QTemporaryDir &directory, QByteArray &storage)
        : dir(directory), vault(storage),
          store(directory.path(), {
              [this](QByteArray &value, QString &) {
                  value = vault;
                  return true;
              },
              [this](const QByteArray &value, QString &) {
                  vault = value;
                  return true;
              }}),
          probe([] { return QList<LanAddress>{}; }, 0),
          desktop(probe, store, [](QString &) { return true; }, nullptr,
                  [] { return VideoCodecCapabilities{}; }),
          internet(store, desktop)
    {
        QString error;
        if (!store.open(error))
            qFatal("本地设备创建失败");
        QObject::connect(&internet, &InternetAccess::notice, &internet,
                         [](const QString &s) { qInfo() << s; });
    }
};


// 使用项目自带的 BoringSSL 完成最小 HTTPS GET，按测试根 CA 与 IP 校验真实 TLS 1.3。
bool httpsGet(const QUrl &url, const QByteArray &caDer, QByteArray &body, int &status, QString &error)
{
    const auto host = url.host();
    const quint16 port = url.port(443);
    const auto path = url.path(QUrl::FullyEncoded) +
                      (url.hasQuery() ? QStringLiteral("?") + url.query(QUrl::FullyEncoded) : QString{});
    QTcpSocket socket;
    socket.connectToHost(host, port);
    if (!socket.waitForConnected(5000)) {
        error = QStringLiteral("TCP 连接失败：%1").arg(socket.errorString());
        return false;
    }
    SSL_CTX *ctx = SSL_CTX_new(TLS_method());
    if (!ctx) {
        error = QStringLiteral("创建 TLS 上下文失败");
        return false;
    }
    const auto freeCtx = qScopeGuard([&] { SSL_CTX_free(ctx); });
    if (SSL_CTX_set_min_proto_version(ctx, TLS1_3_VERSION) != 1) {
        error = QStringLiteral("设置 TLS 1.3 失败");
        return false;
    }
    SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, nullptr);
    const unsigned char *der = reinterpret_cast<const unsigned char *>(caDer.constData());
    X509 *ca = d2i_X509(nullptr, &der, caDer.size());
    if (!ca) {
        error = QStringLiteral("解析测试根证书失败");
        return false;
    }
    const auto freeCa = qScopeGuard([&] { X509_free(ca); });
    if (X509_STORE_add_cert(SSL_CTX_get_cert_store(ctx), ca) != 1) {
        error = QStringLiteral("加载测试根证书失败");
        return false;
    }
    SSL *ssl = SSL_new(ctx);
    if (!ssl) {
        error = QStringLiteral("创建 TLS 会话失败");
        return false;
    }
    const auto freeSsl = qScopeGuard([&] { SSL_free(ssl); });
    X509_VERIFY_PARAM *param = SSL_get0_param(ssl);
    if (!param || X509_VERIFY_PARAM_set1_ip_asc(param, host.toLatin1().constData()) != 1) {
        error = QStringLiteral("设置证书校验地址失败");
        return false;
    }
    BIO *rbio = BIO_new(BIO_s_mem());
    BIO *wbio = BIO_new(BIO_s_mem());
    if (!rbio || !wbio) {
        if (rbio)
            BIO_free(rbio);
        if (wbio)
            BIO_free(wbio);
        error = QStringLiteral("创建 TLS 缓冲失败");
        return false;
    }
    SSL_set_bio(ssl, rbio, wbio);
    SSL_set_connect_state(ssl);
    auto formatError = [&](int result) {
        const int code = SSL_get_error(ssl, result);
        char text[256]{};
        const unsigned long errorCode = ERR_get_error();
        if (errorCode)
            ERR_error_string_n(errorCode, text, sizeof(text));
        error = QStringLiteral("TLS 错误 %1 %2").arg(code).arg(QString::fromLatin1(text));
        return code;
    };
    auto flush = [&] {
        int pending = BIO_pending(wbio);
        while (pending > 0) {
            char buffer[4096];
            const int n = BIO_read(wbio, buffer, int(qMin<qsizetype>(pending, sizeof(buffer))));
            if (n <= 0)
                return false;
            if (socket.write(buffer, n) != n)
                return false;
            pending -= n;
        }
        if (socket.bytesToWrite() > 0 && !socket.waitForBytesWritten(5000))
            return false;
        return true;
    };
    bool handshake = false, sent = false, closed = false;
    QByteArray plain;
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 10000) {
        const auto wire = socket.readAll();
        if (!wire.isEmpty() && BIO_write(rbio, wire.constData(), wire.size()) != wire.size()) {
            error = QStringLiteral("写入 TLS 读缓冲失败");
            return false;
        }
        if (!handshake) {
            const int result = SSL_do_handshake(ssl);
            if (result == 1) {
                handshake = true;
            } else {
                const int code = formatError(result);
                if (code != SSL_ERROR_WANT_READ && code != SSL_ERROR_WANT_WRITE)
                    return false;
            }
        }
        if (handshake && !sent) {
            const auto hostHeader = port == 443 ? host : host + u':' + QString::number(port);
            const QByteArray request = "GET " + path.toUtf8() + " HTTP/1.1\r\nHost: " + hostHeader.toLatin1() +
                                       "\r\nConnection: close\r\n\r\n";
            const int result = SSL_write(ssl, request.constData(), request.size());
            if (result != request.size()) {
                formatError(result);
                return false;
            }
            sent = true;
        }
        if (!flush()) {
            error = QStringLiteral("发送 TLS 数据失败");
            return false;
        }
        if (handshake && sent) {
            for (;;) {
                char buffer[4096];
                const int result = SSL_read(ssl, buffer, sizeof(buffer));
                if (result > 0) {
                    plain.append(buffer, result);
                    continue;
                }
                const int code = SSL_get_error(ssl, result);
                if (code == SSL_ERROR_WANT_READ || code == SSL_ERROR_WANT_WRITE)
                    break;
                if (code == SSL_ERROR_ZERO_RETURN || result == 0 ||
                    (code == SSL_ERROR_SYSCALL && !plain.isEmpty())) {
                    closed = true;
                    break;
                }
                formatError(result);
                return false;
            }
        }
        if (closed)
            break;
        if (socket.state() != QAbstractSocket::ConnectedState) {
            if (!plain.isEmpty())
                break;
            error = QStringLiteral("连接提前关闭：%1").arg(socket.errorString());
            return false;
        }
        if (socket.bytesAvailable() == 0)
            socket.waitForReadyRead(20);
    }
    if (!closed && plain.isEmpty()) {
        error = QStringLiteral("读取 HTTPS 响应超时");
        return false;
    }
    const int headerEnd = plain.indexOf("\r\n\r\n");
    if (headerEnd < 0) {
        error = QStringLiteral("HTTPS 响应头无效");
        return false;
    }
    const auto lines = plain.left(headerEnd).split('\n');
    bool ok = false;
    status = lines.isEmpty() ? 0 : lines.first().trimmed().split(' ').value(1).toInt(&ok);
    if (!ok) {
        error = QStringLiteral("HTTPS 状态行无效");
        return false;
    }
    body = plain.mid(headerEnd + 4);
    return true;
}

} // 匿名命名空间

class InternetTest : public QObject {
    Q_OBJECT
    struct Device {
        QTemporaryDir dir;
        QByteArray vault;
        QList<LanAddress> links;
        DeviceStore store{dir.path(), {
            [this](QByteArray &value, QString &) { value = vault; return true; },
            [this](const QByteArray &value, QString &) { vault = value; return true; }}};
        LanProbe probe{[this] { return links; }, 0};
        DesktopSession desktop{probe, store, [](QString &) { return true; }, nullptr,
                               [] { return VideoCodecCapabilities{}; }};
        InternetAccess internet{store, desktop};
        Device() {
            QString error;
            if (!store.open(error))
                qFatal("本地设备创建失败");
            connect(&internet, &InternetAccess::notice, &internet, [](const QString &s) { qInfo() << s; });
            connect(&desktop, &DesktopSession::notice, &desktop, [](const QString &s) { qInfo() << s; });
        }
    };
private slots:
    void wanInviteDuringLanConnection()
    {
        // 捕获真实管道帧，无需启动外部服务或监听本机端口。
        struct CommandSink final : QProcess {
            QList<QJsonObject> commands;
            CommandSink()
            {
                setOpenMode(QIODevice::WriteOnly);
                setProcessState(Running);
            }
            ~CommandSink() override { setProcessState(NotRunning); }
            qint64 writeData(const char *data, qint64 len) override
            {
                commands.append(QJsonDocument::fromJson(QByteArray(data + 5, len - 5)).object());
                return len;
            }
        } sink;
        struct IncomingSocket final : QTcpSocket {
            IncomingSocket()
            {
                setPeerAddress(QHostAddress::LocalHost);
                setOpenMode(QIODevice::ReadWrite);
            }
        };
        Device d, peer;
        auto &access = d.internet;
        const auto key = peer.store.publicKey();
        const QString id = "123456789012";
        QString error;
        QVERIFY(d.store.saveInternetProfile({{"hub", "test"}, {"enabled", true}, {"receive", true},
                                            {"id", "987654321012"}}, error));
        QVERIFY(d.store.rememberInternet(key, "新设备", id, true, error));
        QVERIFY(d.store.rememberInternet(key, "新设备", id, false, error));
        d.links = loopbackLinks();
        d.probe.setReceiving(true);
        emit d.probe.desktopRequested(new IncomingSocket, d.links.first());
        QCOMPARE(d.desktop.state(), DesktopSession::Connecting);
        QVERIFY(!d.desktop.internet());
        access.process_ = &sink;
        access.online_ = true;
        const auto reset = qScopeGuard([&] {
            access.process_ = nullptr;
            access.online_ = false;
        });
        QJsonObject invite{{"Op", "invite"}, {"Kind", "control"}, {"ID", id}, {"Platform", 1},
                           {"Key", QString::fromLatin1(key.toBase64())}, {"SID", QString(32, 'a')}};
        access.eventMessage(invite);
        QCOMPARE(sink.commands.size(), 1);
        QCOMPARE(sink.commands.last()["Op"].toString(), "deny");
        QVERIFY(sink.commands.last()["Reason"].toString().startsWith("busy"));
        QVERIFY(!d.desktop.internet());
        invite["Force"] = true;
        invite["SID"] = QString(32, 'b');
        access.eventMessage(invite);
        QCOMPARE(sink.commands.size(), 2);
        QCOMPARE(sink.commands.last()["Op"].toString(), "allow");
        QVERIFY(d.desktop.internet());
        QCOMPARE(d.desktop.route().sessionId.toHex(), QByteArray(32, 'b'));
        // 再次强连时，必须且只能先停止旧公网 SID 一次。
        invite["SID"] = QString(32, 'c');
        access.eventMessage(invite);
        QCOMPARE(sink.commands.size(), 4);
        QCOMPARE(sink.commands.at(2)["Op"].toString(), "stop");
        QCOMPARE(sink.commands.at(2)["Reason"].toString(), "preempted");
        QCOMPARE(sink.commands.at(2)["SID"].toString(), QString(32, 'b'));
        QCOMPARE(sink.commands.last()["Op"].toString(), "allow");
        QCOMPARE(d.desktop.route().sessionId.toHex(), QByteArray(32, 'c'));
        d.desktop.stop();
    }

    void takeoverEndReasons()
    {
        Device d, peer;
        auto &access = d.internet;
        QSignalSpy busy(&access, &InternetAccess::peerBusy);
        QSignalSpy taken(&access, &InternetAccess::preempted);
        for (const auto &reason : {QStringLiteral("busy"), QStringLiteral("preempted")}) {
            // 注入代理已完成身份校验后的协商状态及对应 SID 的终止事件。
            ConnectionInfo info;
            info.route = ConnectionRoute::Negotiating;
            info.sessionId = QUuid::createUuid().toRfc4122();
            info.peerKey = peer.store.publicKey();
            info.peerName = QStringLiteral("目标");
            info.account = info.control = true;
            QVERIFY(d.desktop.beginInternet(info));
            access.request_ = info;
            access.kind_ = "control";
            access.eventMessage({{"Op", "ended"}, {"SID", QString::fromLatin1(info.sessionId.toHex())},
                                 {"Message", reason}, {"Holder", "占用者"}});
            QCOMPARE(d.desktop.state(), DesktopSession::Idle);
            QVERIFY(!d.desktop.recoveryPending() && access.kind_.isEmpty());
        }
        QCOMPARE(busy.size(), 1);
        QCOMPARE(busy.first()[0].toByteArray(), peer.store.publicKey());
        QCOMPARE(busy.first()[1].toString(), QStringLiteral("目标"));
        QCOMPARE(busy.first()[2].toString(), QStringLiteral("占用者"));
        QVERIFY(busy.first()[3].toBool());
        QCOMPARE(taken.size(), 1);
        QVERIFY(taken.first().first().toString().contains("强制接管"));
    }

    void disabled()
    {
        Device a;
        QCoreApplication::processEvents();
        QVERIFY(!a.internet.enabled());
        QVERIFY(!a.internet.process_);
        QCOMPARE(InternetAccess::origin("https://test.invalid:443/"), "https://test.invalid");
        for (const auto *v : {"http://test.invalid", "https://example.org?abc", "https://u:p@example.org", "https://test/path"})
            QVERIFY(InternetAccess::origin(v).isEmpty());
        QCOMPARE(InternetAccess::formatId("003100456789"), "003 100 456 789");
        QVERIFY(!a.internet.dial(QByteArray(32, 'x'), true));
    }

    void logoutDiscardsLateRefresh()
    {
        Device d;
        auto &access = d.internet;
        access.helper_ = networkTestHelper();
        QVERIFY(access.ensureProcess());
        QVERIFY(access.process_->waitForStarted(5000));
        // 固定返回顺序，辅助进程只承接请求，不把真实响应与模拟响应交错投递。
        access.process_->closeReadChannel(QProcess::StandardOutput);
        QJsonObject auth{{"device", QJsonObject{{"id", "001234567890"}}},
                         {"user", QJsonObject{{"email", "test@example.invalid"}}},
                         {"hub", QString(32, u'a')}, {"access_token", "old-access"},
                         {"refresh_token", "old-refresh"}};
        QVERIFY(access.applyAuthResponse(auth));
        QVERIFY(access.loggedIn());
        access.requestRefresh(QStringLiteral("revoked"));
        QString request;
        for (auto it = access.pending_.cbegin(); it != access.pending_.cend(); ++it)
            if (it->op == QStringLiteral("account.refresh"))
                request = it.key();
        QVERIFY(!request.isEmpty());

        access.logoutAccount();
        QVERIFY(!access.loggedIn());
        auth["access_token"] = "late-access";
        auth["refresh_token"] = "late-refresh";
        access.eventMessage({{"Op", "response"}, {"ReqID", request}, {"OK", true}, {"Data", auth}});
        QVERIFY(!access.loggedIn());
        QVERIFY(access.accountEmail().isEmpty());
        QVERIFY(!d.store.accountProfile().contains("accessToken"));
        QVERIFY(!d.store.accountProfile().contains("refreshToken"));
    }

    void activeAccountRefreshAndRetry()
    {
        Device d;
        auto &access = d.internet;
        access.helper_ = networkTestHelper();
        QVERIFY(access.ensureProcess());
        QVERIFY(access.process_->waitForStarted(5000));
        access.process_->closeReadChannel(QProcess::StandardOutput);
        const auto now = QDateTime::currentSecsSinceEpoch();
        QJsonObject auth{{"device", QJsonObject{{"id", "001234567890"}}},
                         {"hub", QString(32, u'a')}, {"access_token", "old-access"},
                         {"access_expires", now + 7200}, {"refresh_token", "old-refresh"}};
        QVERIFY(access.applyAuthResponse(auth));
        access.startAccountConnection();
        access.eventMessage({{"Op", "online"}, {"ID", "001234567890"}, {"Hub", QString(32, u'a')}});
        QVERIFY(access.accountOnline());
        QVERIFY(access.accountRefreshTimer_.isActive());
        QSignalSpy expired(&access, &InternetAccess::accountSessionExpired);
        auto pendingRefresh = [&] {
            QStringList ids;
            for (auto it = access.pending_.cbegin(); it != access.pending_.cend(); ++it)
                if (it->op == QStringLiteral("account.refresh"))
                    ids.append(it.key());
            return ids;
        };

        // 远未到期不续期，临近到期时定时检查和重复通知只发送一个刷新请求。
        access.checkAccountRefresh();
        QVERIFY(pendingRefresh().isEmpty());
        auth["access_expires"] = now + 300;
        QVERIFY(access.applyAuthResponse(auth));
        access.checkAccountRefresh();
        access.checkAccountRefresh();
        QCOMPARE(pendingRefresh().size(), 1);
        const auto first = pendingRefresh().first();
        QCOMPARE(access.pending_.value(first).kind, QStringLiteral("timer"));
        access.eventMessage({{"Op", "response"}, {"ReqID", first}, {"OK", false}, {"Code", "network_error"}});
        QVERIFY(access.loggedIn());
        QVERIFY(access.accountOnline());
        QVERIFY(expired.isEmpty());
        QVERIFY(access.refreshRetryPending_);

        // 网络恢复后更新令牌，不重新发起连接，也不让上轮迟到的错误覆盖新令牌。
        access.checkAccountRefresh();
        QCOMPARE(pendingRefresh().size(), 1);
        const auto retry = pendingRefresh().first();
        QVERIFY(first != retry);
        auth["access_token"] = "new-access";
        auth["refresh_token"] = "new-refresh";
        auth["access_expires"] = now + 7200;
        access.eventMessage({{"Op", "response"}, {"ReqID", retry}, {"OK", true}, {"Data", auth}});
        access.eventMessage({{"Op", "response"}, {"ReqID", first}, {"OK", false}, {"Code", "invalid_token"}});
        QVERIFY(access.accountOnline());
        QVERIFY(!access.starting());
        QCOMPARE(access.accountAccessToken(), QStringLiteral("new-access"));
        QCOMPARE(access.accountRefreshToken(), QStringLiteral("new-refresh"));
        access.checkAccountRefresh();
        QVERIFY(pendingRefresh().isEmpty());
        QVERIFY(expired.isEmpty());

        // 服务端明确吊销刷新令牌则退出并停止巡检。
        access.handleRevoked();
        QCOMPARE(pendingRefresh().size(), 1);
        access.eventMessage({{"Op", "response"}, {"ReqID", pendingRefresh().first()},
                             {"OK", false}, {"Code", "session_revoked"}});
        QCOMPARE(expired.size(), 1);
        QVERIFY(!access.loggedIn());
        QVERIFY(!access.accountRefreshTimer_.isActive());
    }

    void helperFailureCompletesAccountAction()
    {
        Device d;
        auto &access = d.internet;
        access.helper_ = networkTestHelper();
        QSignalSpy finished(&access, &InternetAccess::accountActionFinished);
        // 模拟登录尚无回包时辅助进程退出，用户随后应当能再次发起登录。
        for (int attempt = 1; attempt <= 2; ++attempt) {
            QVERIFY(access.ensureProcess());
            QVERIFY(access.process_->waitForStarted(5000));
            access.process_->closeReadChannel(QProcess::StandardOutput);
            access.loginAccount(QStringLiteral("test@example.invalid"), QStringLiteral("test-password"));
            QCOMPARE(finished.size(), attempt - 1);
            access.process_->kill();
            QTRY_VERIFY_WITH_TIMEOUT(!access.process_, 5000);
            QTRY_COMPARE_WITH_TIMEOUT(finished.size(), attempt, 1000);
            QCOMPARE(finished.last().at(0).toString(), QStringLiteral("account.login"));
            QVERIFY(!finished.last().at(1).toBool());
            QVERIFY(access.pending_.isEmpty());
        }
    }

    void directPortConfigPersistence()
    {
        QTemporaryDir dir;
        QByteArray vault;
        const auto cleaned = DirectPortConfig{true, 52184, 52185, QStringLiteral("example.com")};
        {
            ReloadableDevice d(dir, vault);
            QVERIFY(d.internet.directPortConfig() == DirectPortConfig{});
            QVERIFY(d.internet.setDirectPortConfig({true, 52184, 52185, QStringLiteral("  example.com  ")}));
            QVERIFY(d.internet.directPortConfig() == cleaned);
            const auto object = d.store.accountProfile().value("directPort").toObject();
            QCOMPARE(object.value("enabled").toBool(), true);
            QCOMPARE(object.value("publicPort").toInt(), 52184);
            QCOMPARE(object.value("localPort").toInt(), 52185);
            QCOMPARE(object.value("publicHost").toString(), QStringLiteral("example.com"));
            // 校验边界：启用时端口为 0、端口低于 1024、本地端口非法、公网地址含空白/控制字符/超长均拒绝。
            const auto rejected = [&](const DirectPortConfig &bad) {
                QSignalSpy notices(&d.internet, &InternetAccess::notice);
                return !d.internet.setDirectPortConfig(bad) && notices.count() == 1;
            };
            QVERIFY(rejected({true, 0, 0, {}}));
            QVERIFY(rejected({true, 80, 0, {}}));
            QVERIFY(rejected({false, 80, 0, {}}));
            QVERIFY(rejected({true, 52184, 80, {}}));
            QVERIFY(rejected({true, 52184, 0, QStringLiteral("bad host")}));
            QVERIFY(rejected({true, 52184, 0, QStringLiteral("bad\x01host")}));
            QVERIFY(rejected({true, 52184, 0, QString(254, u'a')}));
            QVERIFY(d.internet.setDirectPortConfig({true, 52184, 0, QString(253, u'a')}));
            QVERIFY(d.internet.setDirectPortConfig(cleaned));
        }
        // 重新打开同一保险库，验证配置已持久化并正确回读。
        {
            ReloadableDevice d(dir, vault);
            QVERIFY(d.internet.directPortConfig() == cleaned);
            // 自建公网模式（internet 启用且未登录账号）优先读取 internet profile。
            const DirectPortConfig legacy{true, 53000, 0, QStringLiteral("legacy.example.com")};
            auto internetProfile = d.store.internetProfile();
            internetProfile["enabled"] = true;
            internetProfile["directPort"] = QJsonObject{{"enabled", true}, {"publicPort", 53000},
                                                        {"localPort", 0}, {"publicHost", "legacy.example.com"}};
            QString error;
            QVERIFY(d.store.saveInternetProfile(internetProfile, error));
            QVERIFY(d.internet.directPortConfig() == legacy);
            // 关闭自建公网模式后优先账号 profile。
            internetProfile["enabled"] = false;
            QVERIFY(d.store.saveInternetProfile(internetProfile, error));
            QVERIFY(d.internet.directPortConfig() == cleaned);
            // 账号 profile 缺少 directPort 时回退 internet profile。
            auto accountProfile = d.store.accountProfile();
            accountProfile.remove("directPort");
            QVERIFY(d.store.saveAccountProfile(accountProfile, error));
            QVERIFY(d.internet.directPortConfig() == legacy);
        }
    }

    void localUdpPortProbe()
    {
        const quint16 port = freeUdpPort();
        QVERIFY(port >= 1024);
        QString error = QStringLiteral("stale");
        QVERIFY(InternetAccess::testLocalUdpPort(port, &error));
        QVERIFY(error.isEmpty());
        QUdpSocket holder;
        QVERIFY(holder.bind(QHostAddress::Any, port, QAbstractSocket::DontShareAddress));
        error.clear();
        QVERIFY(!InternetAccess::testLocalUdpPort(port, &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(error.contains(QStringLiteral("占用")));
        holder.close();
        error.clear();
        QVERIFY(InternetAccess::testLocalUdpPort(port, &error));
        QVERIFY(!InternetAccess::testLocalUdpPort(0, &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(!InternetAccess::testLocalUdpPort(80, &error));
        QVERIFY(!error.isEmpty());
    }

    void interfaceStates_data()
    {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }
    void interfaceStates()
    {
        QFETCH(bool, dark);
        const auto original = qApp->palette();
        auto colors = original;
        colors.setColor(QPalette::Window, QColor(dark ? "#1E222A" : "#ECEEF2"));
        for (auto role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText})
            colors.setColor(role, QColor(dark ? "#E8EDF5" : "#263247"));
        for (auto role : {QPalette::Base, QPalette::Button})
            colors.setColor(role, QColor(dark ? "#282D36" : "#FFFFFF"));
        qApp->setPalette(colors);
        const auto restore = qScopeGuard([&] { qApp->setPalette(original); });
        auto preview = [dark](QWidget &w, const QString &name) {
            QCoreApplication::processEvents();
            const auto path = qEnvironmentVariable("WWMM_UI_PREVIEWS");
            if (!path.isEmpty())
                QVERIFY(w.grab().save(path + (dark ? "/dark-" : "/light-") + name + ".png"));
        };
        // 核对密码框内嵌切换按钮的尺寸、可访问名称与点击切换逻辑。
        auto verifySecretToggle = [](QLineEdit *input, QPushButton *toggle, const char *name) {
            QVERIFY2(input && toggle, name);
            QVERIFY2(toggle->isVisible(), name);
            QCOMPARE(toggle->parentWidget(), input);
            QCOMPARE(toggle->height(), 26);
            const QRect buttonRect(toggle->geometry());
            QVERIFY2(input->rect().contains(buttonRect), name);
            QVERIFY2(toggle->width() >= toggle->fontMetrics().horizontalAdvance(toggle->text()) + 2,
                     qPrintable(QStringLiteral("%1 宽度不足").arg(QString::fromLatin1(name))));
            QCOMPARE(toggle->accessibleName(), QStringLiteral("显示密码"));
            QCOMPARE(input->echoMode(), QLineEdit::Password);
            toggle->click();
            QCOMPARE(input->echoMode(), QLineEdit::Normal);
            QCOMPARE(toggle->text(), QStringLiteral("隐藏"));
            QCOMPARE(toggle->accessibleName(), QStringLiteral("隐藏密码"));
            QVERIFY(toggle->width() >= toggle->fontMetrics().horizontalAdvance(toggle->text()));
            toggle->click();
            QCOMPARE(input->echoMode(), QLineEdit::Password);
            QCOMPARE(toggle->text(), QStringLiteral("显示"));
            QCOMPARE(toggle->accessibleName(), QStringLiteral("显示密码"));
        };
        Device a;
        a.links = loopbackLinks();
        InternetFakeDns *bus = nullptr;
        Discovery discovery(a.probe, a.store.publicKey(), "Office",
                            [&](QObject *parent) { return bus = new InternetFakeDns(parent); });
        Pairing pairing(a.probe, a.store, "Office");
        DevicesPanel panel(a.probe, discovery, pairing, a.store);
        panel.resize(560, 380);
        panel.show();
        auto *net = panel.findChild<InternetAccess *>();
        auto *accountButton = panel.findChild<QPushButton *>("accountButton");
        QVERIFY(net && accountButton);
        QVERIFY(accountButton->isVisible());
        QCOMPARE(accountButton->text(), QStringLiteral("登录账号"));
        QVERIFY(!panel.findChild<QPushButton *>("internetPairButton"));
        auto *settingsMenu = panel.settingsMenu();
        auto *manualPair = panel.findChild<QAction *>("manualPairAction");
        auto *accountSettings = panel.findChild<QAction *>("internetSettings");
        QVERIFY(settingsMenu && manualPair && accountSettings);
        QVERIFY(settingsMenu->actions().contains(manualPair));
        QVERIFY(settingsMenu->actions().contains(accountSettings));
        QCOMPARE(manualPair->text(), QStringLiteral("按地址配对…"));
        QCOMPARE(accountSettings->text(), QStringLiteral("登录账号…"));
        QVERIFY(!net->loggedIn());

        // 未登录时局域网发现的设备仍然正常展示在可控设备列表中。
        const QByteArray lanPeerKey(32, 'p');
        resolveLanPeer(discovery, bus, a.links.first(), lanPeerKey, QStringLiteral("办公室-同事"));
        auto *list = panel.findChild<QListWidget *>();
        QTRY_VERIFY(list && list->count() == 1);
        auto *lanItem = list->item(0);
        QCOMPARE(lanItem->data(Qt::UserRole).toByteArray(), lanPeerKey);
        QCOMPARE(lanItem->text(), QStringLiteral("办公室-同事"));
        QVERIFY(lanItem->data(Qt::AccessibleTextRole).toString().contains(QStringLiteral("待配对")));
        QVERIFY(list->isVisible());
        preview(panel, "logged-out");

        // 点击顶栏账号按钮打开认证弹窗，验证登录、注册、重置密码三个标签页。
        accountButton->click();
        auto *auth = panel.findChild<QDialog *>("accountAuthDialog");
        QVERIFY(auth);
        QTRY_VERIFY(auth->isVisible());
        preview(*auth, "auth-login");
        auto *stack = auth->findChild<QStackedWidget *>("accountAuthStack");
        QVERIFY(stack);
        auto *segmentLogin = auth->findChild<QPushButton *>("accountAuthSegmentLogin");
        auto *segmentRegister = auth->findChild<QPushButton *>("accountAuthSegmentRegister");
        auto *segmentReset = auth->findChild<QPushButton *>("accountAuthSegmentReset");
        QVERIFY(segmentLogin && segmentRegister && segmentReset);
        QVERIFY(segmentLogin->isChecked() && segmentLogin->isVisible());
        QCOMPARE(segmentLogin->text(), QStringLiteral("登录"));
        QCOMPARE(segmentRegister->text(), QStringLiteral("注册"));
        QCOMPARE(segmentReset->text(), QStringLiteral("重置密码"));
        QCOMPARE(stack->currentIndex(), 0);
        QVERIFY(auth->findChild<QWidget *>("accountLoginTab")->isVisible());
        QVERIFY(auth->findChild<QLineEdit *>("accountEmailInput"));
        QVERIFY(auth->findChild<QLineEdit *>("accountPasswordInput"));
        verifySecretToggle(auth->findChild<QLineEdit *>("accountPasswordInput"),
                           auth->findChild<QPushButton *>("accountPasswordToggle"), "accountPasswordToggle");
        auto *toRegister = auth->findChild<QPushButton *>("accountToRegisterButton");
        QVERIFY(toRegister && toRegister->isVisible());
        QCOMPARE(toRegister->property("dialogButton").toString(), QStringLiteral("ghost"));
        toRegister->click();
        QTRY_COMPARE(stack->currentIndex(), 1);
        QVERIFY(segmentRegister->isChecked() && !segmentLogin->isChecked());
        QVERIFY(auth->findChild<QWidget *>("accountRegisterTab")->isVisible());
        QVERIFY(auth->findChild<QLineEdit *>("registerEmailInput"));
        QVERIFY(auth->findChild<QLineEdit *>("registerCodeInput"));
        QVERIFY(auth->findChild<QPushButton *>("registerSendCodeButton"));
        verifySecretToggle(auth->findChild<QLineEdit *>("registerPasswordInput"),
                           auth->findChild<QPushButton *>("registerPasswordToggle"), "registerPasswordToggle");
        preview(*auth, "auth-register");
        auto *toLogin = auth->findChild<QPushButton *>("accountToLoginButton");
        QVERIFY(toLogin && toLogin->isVisible());
        QCOMPARE(toLogin->property("dialogButton").toString(), QStringLiteral("ghost"));
        toLogin->click();
        QTRY_COMPARE(stack->currentIndex(), 0);
        QVERIFY(segmentLogin->isChecked());
        auto *forgot = auth->findChild<QPushButton *>("accountForgotButton");
        QVERIFY(forgot && forgot->isVisible());
        QCOMPARE(forgot->property("dialogButton").toString(), QStringLiteral("ghost"));
        forgot->click();
        QTRY_COMPARE(stack->currentIndex(), 2);
        QVERIFY(segmentReset->isChecked());
        QVERIFY(auth->findChild<QWidget *>("accountResetTab")->isVisible());
        QVERIFY(auth->findChild<QLineEdit *>("resetEmailInput"));
        QVERIFY(auth->findChild<QLineEdit *>("resetCodeInput"));
        QVERIFY(auth->findChild<QLineEdit *>("resetPasswordInput"));
        QVERIFY(auth->findChild<QLabel *>("accountResetWarningLabel")->isVisible());
        verifySecretToggle(auth->findChild<QLineEdit *>("resetPasswordInput"),
                           auth->findChild<QPushButton *>("resetPasswordToggle"), "resetPasswordToggle");
        preview(*auth, "auth-reset");
        // 认证弹窗只能包含邮箱、密码、验证码与昵称输入，不得出现服务器地址或 IP 字段。
        QVERIFY2(!containsAddressLike(*auth), "认证弹窗不应展示服务器地址或 IP 文案");
        const QStringList allowedInputs{
            "accountEmailInput", "accountPasswordInput", "registerEmailInput", "registerCodeInput",
            "registerPasswordInput", "registerNicknameInput", "resetEmailInput", "resetCodeInput",
            "resetPasswordInput"};
        const auto authInputs = auth->findChildren<QLineEdit *>();
        QVERIFY(!authInputs.isEmpty());
        for (auto *input : authInputs)
            QVERIFY2(allowedInputs.contains(input->objectName()), qPrintable(input->objectName()));
        QVERIFY(!auth->findChild<QLineEdit *>("internetServer"));
        auth->findChild<QPushButton *>("accountAuthCancel")->click();
        QTRY_VERIFY(!auth->isVisible());
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

        // 构造并注入同账号设备列表：本机公钥自动过滤、与局域网同公钥严格去重合并。
        const auto localKey = a.store.publicKey();
        const QString localId = QStringLiteral("100000000001");
        const QString mergedId = QStringLiteral("200000000002");
        const QString remoteId = QStringLiteral("200000000003");
        const QString controlId = QStringLiteral("200000000004");
        const QString offlineId = QStringLiteral("200000000005");
        const QString androidId = QStringLiteral("200000000006");
        const QString iosId = QStringLiteral("200000000007");
        const QByteArray remoteKey(32, 'r');
        const QByteArray controlKey(32, 'c');
        const QByteArray offlineKey(32, 'f');
        const QByteArray androidKey(32, 'a');
        const QByteArray iosKey(32, 'i');
        QString error;
        QJsonObject profile{
            {"loggedIn", true}, {"accessToken", QStringLiteral("ui-test-token")}, {"deviceId", localId},
            {"userId", QStringLiteral("user-1")}, {"email", QStringLiteral("tester@example.com")},
            {"nickname", QStringLiteral("测试账号")}, {"receiving", true},
            {"accessMode", QStringLiteral("direct")}, {"relay", false}};
        QVERIFY(a.store.saveAccountProfile(profile, error));
        QVERIFY(net->loggedIn());
        const auto encodeKey = [](const QByteArray &key) { return QString::fromLatin1(key.toBase64()); };
        const auto now = QDateTime::currentSecsSinceEpoch();
        const QJsonArray devices{
            QJsonObject{{"id", localId}, {"pub", encodeKey(localKey)}, {"name", QStringLiteral("本机")},
                        {"os", int(localOS())}, {"online", true}, {"receiving", true},
                        {"access_mode", QStringLiteral("direct")}, {"last_seen", now}, {"self", true}},
            QJsonObject{{"id", mergedId}, {"pub", encodeKey(lanPeerKey)}, {"name", QStringLiteral("工作室-Mac")},
                        {"os", int(localOS())}, {"online", true}, {"receiving", true},
                        {"access_mode", QStringLiteral("direct")}, {"last_seen", now}, {"self", false}},
            QJsonObject{{"id", remoteId}, {"pub", encodeKey(remoteKey)}, {"name", QStringLiteral("家里-PC")},
                        {"os", int(DesktopOS::windows)}, {"online", true}, {"receiving", true},
                        {"access_mode", QStringLiteral("one_time_password")}, {"last_seen", now}, {"self", false}},
            QJsonObject{{"id", controlId}, {"pub", encodeKey(controlKey)}, {"name", QStringLiteral("仅主控设备")},
                        {"os", int(localOS())}, {"online", true}, {"receiving", false},
                        {"access_mode", QStringLiteral("fixed_password")}, {"last_seen", now}, {"self", false}},
            QJsonObject{{"id", offlineId}, {"pub", encodeKey(offlineKey)}, {"name", QStringLiteral("离线-Mac")},
                        {"os", int(localOS())}, {"online", false}, {"receiving", true},
                        {"access_mode", QStringLiteral("direct")}, {"last_seen", now - 3600}, {"self", false}},
            QJsonObject{{"id", androidId}, {"pub", encodeKey(androidKey)}, {"name", QStringLiteral("安卓手机")},
                        {"os", int(DesktopOS::android)}, {"online", true}, {"receiving", false},
                        {"access_mode", QStringLiteral("direct")}, {"last_seen", now}, {"self", false}},
            QJsonObject{{"id", iosId}, {"pub", encodeKey(iosKey)}, {"name", QStringLiteral("我的 iPhone Duo")},
                        {"os", int(DesktopOS::ios)}, {"online", true}, {"receiving", false},
                        {"access_mode", QStringLiteral("direct")}, {"last_seen", now}, {"self", false}}};
        net->handleDevices(devices);
        net->accountOnline_ = true;
        // 兼容旧版辅助进程：仅主控设备收到不可接收通知后仍在线，且不能作为被控目标。
        net->eventMessage({{"Op", "presence"}, {"ID", controlId}, {"Online", false}});
        QVERIFY(net->accountDevice(controlKey) && net->accountDevice(controlKey)->online);
        QVERIFY(!net->canDialInternet(controlKey));
        emit net->changed();
        QTRY_VERIFY(list->count() == 4);
        QSet<QByteArray> keys;
        for (int i = 0; i < list->count(); ++i)
            keys.insert(list->item(i)->data(Qt::UserRole).toByteArray());
        QCOMPARE(keys.size(), 4);
        QVERIFY(keys.contains(lanPeerKey) && keys.contains(remoteKey) && keys.contains(controlKey) &&
                keys.contains(offlineKey));
        QVERIFY(!keys.contains(localKey));
        // Android 与 iOS 移动设备仅主控，不得进入可控制电脑列表。
        QVERIFY(!keys.contains(androidKey));
        QVERIFY(!keys.contains(iosKey));
        auto itemFor = [&](const QByteArray &key) -> QListWidgetItem * {
            for (int i = 0; i < list->count(); ++i)
                if (list->item(i)->data(Qt::UserRole).toByteArray() == key)
                    return list->item(i);
            return nullptr;
        };
        auto *mergedItem = itemFor(lanPeerKey);
        auto *remoteItem = itemFor(remoteKey);
        auto *controlItem = itemFor(controlKey);
        auto *offlineItem = itemFor(offlineKey);
        QVERIFY(mergedItem && remoteItem && controlItem && offlineItem);
        const auto mergedText = mergedItem->data(Qt::AccessibleTextRole).toString();
        QVERIFY2(mergedText.contains(QStringLiteral("局域网")), qPrintable(mergedText));
        QVERIFY2(mergedText.contains(QStringLiteral("账号同机")), qPrintable(mergedText));
        QVERIFY2(mergedText.contains(QStringLiteral("免密码")), qPrintable(mergedText));
        QVERIFY(remoteItem->data(Qt::AccessibleTextRole).toString().contains(QStringLiteral("远程在线")));
        QVERIFY(remoteItem->data(Qt::AccessibleTextRole).toString().contains(QStringLiteral("动态密码")));
        QVERIFY(controlItem->data(Qt::AccessibleTextRole).toString().contains(QStringLiteral("仅主控")));
        QVERIFY(controlItem->data(Qt::AccessibleTextRole).toString().contains(QStringLiteral("安全密码")));
        QVERIFY(offlineItem->data(Qt::AccessibleTextRole).toString().contains(QStringLiteral("离线")));
        preview(panel, "logged-in");

        // 同账号局域网设备未经过手工配对，选中后也应可直接查看和控制。
        QVERIFY(!a.store.peers().persisted().contains(lanPeerKey));
        list->setCurrentItem(mergedItem);
        auto *viewAction = panel.findChild<QAction *>("viewDesktop");
        auto *controlAction = panel.findChild<QAction *>("controlDesktop");
        QVERIFY(viewAction && controlAction);
        QTRY_VERIFY(viewAction->isEnabled() && controlAction->isEnabled());
        QVERIFY(!panel.findChild<QPushButton *>("pairButton")->isVisible());

        // 最小窗口 420 × 260：顶栏按钮全部在窗口内且互不重叠，底栏可见且不撑破尺寸。
        panel.resize(420, 260);
        preview(panel, "logged-in-mini");
        QTRY_COMPARE(panel.size(), QSize(420, 260));
        auto *toolbar = accountButton->parentWidget();
        QVERIFY(toolbar && accountButton->isVisible());
        bool sawAccountButton = false;
        const auto toolbarButtons = toolbar->findChildren<QPushButton *>();
        for (auto *button : toolbarButtons) {
            if (!button->isVisible())
                continue;
            if (button == accountButton)
                sawAccountButton = true;
            const QRect rect(button->mapTo(&panel, QPoint()), button->size());
            QVERIFY2(panel.rect().contains(rect), qPrintable(button->objectName()));
            for (auto *other : toolbarButtons) {
                if (other == button || !other->isVisible())
                    continue;
                const QRect otherRect(other->mapTo(&panel, QPoint()), other->size());
                QVERIFY2(!rect.intersects(otherRect),
                         qPrintable(button->objectName() + QStringLiteral(" 与 ") + other->objectName()));
            }
        }
        QVERIFY(sawAccountButton);
        auto *cardViewButton = panel.findChild<QPushButton *>("cardViewButton");
        auto *listViewButton = panel.findChild<QPushButton *>("listViewButton");
        QVERIFY(cardViewButton && listViewButton && cardViewButton->isVisible() && listViewButton->isVisible());
        const QRect cardViewRect(cardViewButton->mapTo(&panel, QPoint()), cardViewButton->size());
        const QRect listViewRect(listViewButton->mapTo(&panel, QPoint()), listViewButton->size());
        QVERIFY2(cardViewRect.right() < listViewRect.left(),
                 qPrintable(QStringLiteral("卡片与列表按钮重叠：%1 / %2")
                                .arg(cardViewRect.right())
                                .arg(listViewRect.left())));
        auto *pairMenuButton = panel.findChild<QPushButton *>("pairMenuButton");
        auto *settingsButton = panel.findChild<QPushButton *>("settingsMenuButton");
        QVERIFY(pairMenuButton && pairMenuButton->isVisible());
        QVERIFY(settingsButton && settingsButton->isVisible());
        QVERIFY(panel.findChild<QWidget *>("sourceStatusBadge") &&
                !panel.findChild<QWidget *>("sourceStatusBadge")->isVisible());
        auto *footerBar = panel.findChild<QWidget *>("accountFooterBar");
        QVERIFY(footerBar && footerBar->isVisible());
        const QRect footerRect(footerBar->mapTo(&panel, QPoint()), footerBar->size());
        QVERIFY(panel.rect().contains(footerRect));
        QCOMPARE(panel.size(), QSize(420, 260));
        auto *footerRight = panel.findChild<QLabel *>("accountFooterRight");
        QVERIFY(footerRight && footerRight->text().contains(QStringLiteral("同机已自动去重")));

        // 模拟 Windows 宽字体回退场景：临时放大 30% 后重新布局并复核顶栏零重叠、零越界。
        {
            const QFont originalFont = panel.font();
            QFont wideFont = originalFont;
            if (wideFont.pixelSize() > 0)
                wideFont.setPixelSize(qMax(wideFont.pixelSize() + 1, qRound(wideFont.pixelSize() * 1.3)));
            else if (wideFont.pointSizeF() > 0)
                wideFont.setPointSizeF(wideFont.pointSizeF() * 1.3);
            else
                wideFont.setPointSizeF(13.0);
            panel.setFont(wideFont);
            if (auto *layout = toolbar->layout()) {
                layout->invalidate();
                layout->activate();
            }
            QCoreApplication::processEvents();
            QCOMPARE(panel.size(), QSize(420, 260));
            bool sawWideAccountButton = false;
            const auto wideButtons = toolbar->findChildren<QPushButton *>();
            for (auto *button : wideButtons) {
                if (!button->isVisible())
                    continue;
                if (button == accountButton)
                    sawWideAccountButton = true;
                const QRect rect(button->mapTo(&panel, QPoint()), button->size());
                QVERIFY2(panel.rect().contains(rect),
                         qPrintable(QStringLiteral("宽字体越界：") + button->objectName()));
                for (auto *other : wideButtons) {
                    if (other == button || !other->isVisible())
                        continue;
                    const QRect otherRect(other->mapTo(&panel, QPoint()), other->size());
                    QVERIFY2(!rect.intersects(otherRect),
                             qPrintable(QStringLiteral("宽字体重叠：") + button->objectName() +
                                        QStringLiteral(" 与 ") + other->objectName()));
                }
            }
            QVERIFY(sawWideAccountButton);
            const QRect wideCardRect(cardViewButton->mapTo(&panel, QPoint()), cardViewButton->size());
            const QRect wideListRect(listViewButton->mapTo(&panel, QPoint()), listViewButton->size());
            QVERIFY2(wideCardRect.right() < wideListRect.left(),
                     qPrintable(QStringLiteral("宽字体下卡片与列表按钮重叠")));
            panel.setFont(originalFont);
            if (auto *layout = toolbar->layout()) {
                layout->invalidate();
                layout->activate();
            }
            QCoreApplication::processEvents();
            QCOMPARE(panel.size(), QSize(420, 260));
        }

        // 切换到一次性动态密码模式，验证账号菜单中的快捷卡与连接策略切换。
        profile = a.store.accountProfile();
        profile["receiving"] = true;
        profile["accessMode"] = QStringLiteral("one_time_password");
        QVERIFY(a.store.saveAccountProfile(profile, error));
        QTRY_VERIFY(QRegularExpression(QStringLiteral("^[0-9]{6}$")).match(net->oneTimePassword()).hasMatch());
        accountButton->click();
        auto *popup = panel.findChild<QWidget *>("accountMenuPopup");
        QVERIFY(popup);
        QTRY_VERIFY(popup->isVisible());
        QCOMPARE(popup->width(), 292);
        QVERIFY2(!containsAddressLike(*popup), "账号菜单不应展示服务器地址、IP 或 URL");
        preview(*popup, "account-menu");
        QVERIFY(popup->findChild<QLabel *>("accountMenuAvatar"));
        QVERIFY(popup->findChild<QLabel *>("accountMenuNickname"));
        QVERIFY(popup->findChild<QLabel *>("accountMenuEmail"));
        QVERIFY(popup->findChild<QLabel *>("accountMenuOnlineText"));
        auto *logoutButton = popup->findChild<QPushButton *>("accountLogoutButton");
        QVERIFY(logoutButton && logoutButton->isVisible());
        QCOMPARE(logoutButton->property("dialogButton").toString(), QStringLiteral("dangerSoft"));
        auto *accessModeButton = popup->findChild<QPushButton *>("accountAccessModeButton");
        auto *accessModeValue = popup->findChild<QLabel *>("accountAccessModeValue");
        auto *devicesButton = popup->findChild<QPushButton *>("accountDevicesButton");
        auto *devicesCount = popup->findChild<QLabel *>("accountDevicesCount");
        QVERIFY(accessModeButton && accessModeValue && devicesButton && devicesCount);
        QVERIFY(accessModeButton->width() > 200 && devicesButton->width() > 200);
        QCOMPARE(accessModeValue->text(), QStringLiteral("动态密码 ›"));
        QVERIFY(devicesCount->text().endsWith(QStringLiteral(" 台 ›")));
        auto *quickCard = popup->findChild<QWidget *>("accountMenuOneTimeCard");
        auto *quickCode = popup->findChild<QLabel *>("accountMenuOneTimeCode");
        QVERIFY(quickCard && quickCard->isVisible());
        QVERIFY(quickCode && quickCode->isVisible());
        QCOMPARE(quickCode->text(), net->oneTimePassword());
        auto *directRoute = popup->findChild<QPushButton *>("accountRouteDirectButton");
        auto *relayRoute = popup->findChild<QPushButton *>("accountRouteRelayButton");
        QVERIFY(directRoute && relayRoute);
        QVERIFY(directRoute->isChecked() && !relayRoute->isChecked());
        relayRoute->click();
        QTRY_VERIFY(net->relayOnly());
        QVERIFY(relayRoute->isChecked() && !directRoute->isChecked());
        directRoute->click();
        QTRY_VERIFY(!net->relayOnly());
        QVERIFY(directRoute->isChecked() && !relayRoute->isChecked());

        // 本机公网直连端口入口与状态摘要：未启用 / 仅中继 / UDP 端口。
        auto *directPortButton = popup->findChild<QPushButton *>("accountDirectPortButton");
        auto *directPortValue = popup->findChild<QLabel *>("accountDirectPortValue");
        QVERIFY(directPortButton && directPortValue);
        QCOMPARE(directPortButton->text(), QStringLiteral("公网直连端口…"));
        QCOMPARE(directPortValue->text(), QStringLiteral("未启用 ▸"));
        relayRoute->click();
        QTRY_VERIFY(net->relayOnly());
        QTRY_COMPARE(directPortValue->text(), QStringLiteral("仅中继"));
        directRoute->click();
        QTRY_VERIFY(!net->relayOnly());
        QTRY_COMPARE(directPortValue->text(), QStringLiteral("未启用 ▸"));
        QVERIFY(net->setDirectPortConfig(DirectPortConfig{true, 52184, 0, {}}));
        QTRY_COMPARE(directPortValue->text(), QStringLiteral("UDP 52184 ▸"));

        // 点击入口关闭菜单并打开固定端口设置弹窗，验证控件、检测、校验与保存。
        directPortButton->click();
        QTRY_VERIFY(!popup->isVisible());
        auto *directPortDialog = panel.findChild<QDialog *>("accountDirectPortDialog");
        QVERIFY(directPortDialog);
        QTRY_VERIFY(directPortDialog->isVisible());
        QCOMPARE(directPortDialog->width(), 440);
        auto *enableSwitch = directPortDialog->findChild<QCheckBox *>("directPortEnableSwitch");
        auto *statusBadge = directPortDialog->findChild<QLabel *>("directPortStatusBadge");
        auto *publicInput = directPortDialog->findChild<QLineEdit *>("directPortPublicInput");
        auto *hostInput = directPortDialog->findChild<QLineEdit *>("directPortHostInput");
        auto *localInput = directPortDialog->findChild<QLineEdit *>("directPortLocalInput");
        auto *routerHint = directPortDialog->findChild<QLabel *>("directPortRouterHint");
        auto *testButton = directPortDialog->findChild<QPushButton *>("directPortTestButton");
        auto *saveButton = directPortDialog->findChild<QPushButton *>("directPortSaveButton");
        auto *relayNotice = directPortDialog->findChild<QLabel *>("directPortRelayNotice");
        QVERIFY(enableSwitch && statusBadge && publicInput && hostInput && localInput);
        QVERIFY(routerHint && testButton && saveButton && relayNotice);
        QVERIFY(enableSwitch->isChecked());
        QCOMPARE(publicInput->text(), QStringLiteral("52184"));
        QVERIFY2(!relayNotice->isVisible(), "优先 P2P 直连时不应显示仅中继提示条");
        // 仅中继提示条随策略切换显隐。
        net->setAccountRelayOnly(true);
        QTRY_VERIFY(relayNotice->isVisible());
        net->setAccountRelayOnly(false);
        QTRY_VERIFY(!relayNotice->isVisible());
        // 禁用态联动：关闭开关后输入框与检测按钮全部置灰，重新开启时恢复。
        enableSwitch->setChecked(false);
        QVERIFY(!publicInput->isEnabled() && !localInput->isEnabled() && !hostInput->isEnabled());
        QVERIFY(!testButton->isEnabled());
        publicInput->clear();
        enableSwitch->setChecked(true);
        QVERIFY(publicInput->isEnabled() && localInput->isEnabled() && hostInput->isEnabled());
        QVERIFY(testButton->isEnabled());
        QCOMPARE(publicInput->text(), QStringLiteral("52184"));
        // 路由器提示随公网端口与本地端口实时更新。
        const quint16 probePort = freeUdpPort();
        QVERIFY(probePort >= 1024);
        publicInput->setText(QString::number(probePort));
        QTRY_VERIFY(routerHint->text().contains(QString::number(probePort)));
        const auto localHintPort = probePort == 52185 ? QStringLiteral("52186") : QStringLiteral("52185");
        localInput->setText(localHintPort);
        QTRY_VERIFY(routerHint->text().contains(localHintPort));
        localInput->clear();
        QTRY_VERIFY(routerHint->text().contains(localHintPort) == false);
        // 非法端口与非法公网地址阻止保存且弹窗保持打开。
        publicInput->setText(QStringLiteral("80"));
        saveButton->click();
        QVERIFY(directPortDialog->isVisible());
        QTRY_VERIFY(statusBadge->text().contains(QStringLiteral("1024–65535")));
        publicInput->setText(QString::number(probePort));
        hostInput->setText(QStringLiteral("bad host"));
        saveButton->click();
        QVERIFY(directPortDialog->isVisible());
        hostInput->setText(QStringLiteral("example.com"));
        // 检测本地端口返回可用并更新状态胶囊。
        testButton->click();
        QTRY_VERIFY(statusBadge->text().contains(QStringLiteral("✓ 本地 UDP %1 可用").arg(probePort)));
        preview(*directPortDialog, "direct-port");
        saveButton->click();
        QTRY_VERIFY(!directPortDialog->isVisible());
        const auto savedConfig = net->directPortConfig();
        QVERIFY(savedConfig.enabled);
        QCOMPARE(savedConfig.publicPort, probePort);
        QCOMPARE(savedConfig.localPort, quint16(0));
        QCOMPARE(savedConfig.publicHost, QStringLiteral("example.com"));
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

        // 访问验证设置弹窗：三模式切换与立即换码。
        accountSettings->trigger();
        auto *modeDialog = panel.findChild<QDialog *>("accountAccessModeDialog");
        QVERIFY(modeDialog);
        QTRY_VERIFY(modeDialog->isVisible());
        QVERIFY2(!containsAddressLike(*modeDialog), "访问验证弹窗不应展示服务器地址或 IP");
        auto *allowSwitch = modeDialog->findChild<QCheckBox *>("accountAllowControlSwitch");
        QVERIFY(allowSwitch && allowSwitch->isChecked());
        auto *directRadio = modeDialog->findChild<QRadioButton *>("modeDirectRadio");
        auto *fixedRadio = modeDialog->findChild<QRadioButton *>("modeFixedRadio");
        auto *oneTimeRadio = modeDialog->findChild<QRadioButton *>("modeOneTimeRadio");
        QVERIFY(directRadio && fixedRadio && oneTimeRadio);
        QVERIFY(oneTimeRadio->isChecked());
        auto *oneTimeFields = modeDialog->findChild<QWidget *>("oneTimePasswordFields");
        auto *fixedFields = modeDialog->findChild<QWidget *>("fixedPasswordFields");
        auto *codeLabel = modeDialog->findChild<QLabel *>("oneTimeCodeLabel");
        QVERIFY(oneTimeFields && fixedFields && codeLabel);
        QVERIFY(oneTimeFields->isVisible());
        QCOMPARE(codeLabel->text(), net->oneTimePassword());
        const auto beforeRefresh = net->oneTimePassword();
        auto *refreshOneTime = modeDialog->findChild<QPushButton *>("refreshOneTimeCodeButton");
        QVERIFY(refreshOneTime && refreshOneTime->isVisible());
        refreshOneTime->click();
        QTRY_VERIFY(net->oneTimePassword() != beforeRefresh);
        QTRY_COMPARE(codeLabel->text(), net->oneTimePassword());
        fixedRadio->click();
        QTRY_VERIFY(fixedFields->isVisible());
        QVERIFY(!oneTimeFields->isVisible());
        verifySecretToggle(modeDialog->findChild<QLineEdit *>("fixedPasswordInput"),
                           modeDialog->findChild<QPushButton *>("fixedPasswordToggle"), "fixedPasswordToggle");
        verifySecretToggle(modeDialog->findChild<QLineEdit *>("fixedPasswordConfirmInput"),
                           modeDialog->findChild<QPushButton *>("fixedPasswordConfirmToggle"),
                           "fixedPasswordConfirmToggle");
        directRadio->click();
        QTRY_VERIFY(!fixedFields->isVisible());
        QVERIFY(!oneTimeFields->isVisible());
        oneTimeRadio->click();
        QTRY_VERIFY(oneTimeFields->isVisible());
        QVERIFY(!fixedFields->isVisible());
        preview(*modeDialog, "access-mode");
        modeDialog->findChild<QPushButton *>("cancelAccessModeButton")->click();
        QTRY_VERIFY(!modeDialog->isVisible());
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

        // 账号设备管理弹窗列表渲染（本机、四台同账号电脑、一台 Android 手机与一台 iOS 设备）。
        net->helper_ = networkTestHelper();
        openAccountDevicesDialog(&panel, *net);
        auto *devicesDialog = panel.findChild<QDialog *>("accountDevicesDialog");
        QVERIFY(devicesDialog);
        QTRY_VERIFY(devicesDialog->isVisible());
        QTRY_VERIFY(devicesDialog->findChildren<QFrame *>("accountDeviceCard").size() == 7);
        QFrame *androidCard = nullptr;
        QFrame *iosCard = nullptr;
        for (auto *card : devicesDialog->findChildren<QFrame *>("accountDeviceCard")) {
            if (card->property("deviceId").toString() == androidId)
                androidCard = card;
            else if (card->property("deviceId").toString() == iosId)
                iosCard = card;
        }
        QVERIFY(androidCard && iosCard);
        auto *iosOsBadge = iosCard->findChild<QLabel *>("accountDeviceOsBadge");
        auto *iosModeBadge = iosCard->findChild<QLabel *>("accountDeviceAccessModeBadge");
        QVERIFY(iosOsBadge && iosModeBadge);
        QCOMPARE(iosOsBadge->text(), QStringLiteral("iOS"));
        QCOMPARE(iosOsBadge->accessibleName(), QStringLiteral("iOS 设备"));
        QCOMPARE(iosModeBadge->text(), QStringLiteral("仅主控"));
        auto *androidOsBadge = androidCard->findChild<QLabel *>("accountDeviceOsBadge");
        auto *androidModeBadge = androidCard->findChild<QLabel *>("accountDeviceAccessModeBadge");
        QVERIFY(androidOsBadge && androidModeBadge);
        QCOMPARE(androidOsBadge->text(), QStringLiteral("Android"));
        QCOMPARE(androidOsBadge->accessibleName(), QStringLiteral("Android 设备"));
        QCOMPARE(androidModeBadge->text(), QStringLiteral("仅主控"));
        auto *unbindButton = androidCard->findChild<QPushButton *>("unbindAccountDeviceButton");
        QVERIFY(unbindButton);
        QCOMPARE(unbindButton->property("dialogButton").toString(), QStringLiteral("dangerSoft"));
        auto *renameButton = androidCard->findChild<QPushButton *>("renameAccountDeviceButton");
        QVERIFY(renameButton);
        QCOMPARE(renameButton->property("dialogButton").toString(), QStringLiteral("secondary"));
        QVERIFY2(!containsAddressLike(*devicesDialog), "账号设备管理弹窗不应展示服务器地址或 IP");
        preview(*devicesDialog, "account-devices");
        devicesDialog->findChild<QPushButton *>("closeAccountDevicesDialog")->click();
        QTRY_VERIFY(!devicesDialog->isVisible());
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

        // 设置中心账号页：摘要卡、访问验证分段、动态码快捷操作与连接策略同步。
        panel.openSettingsCenter(SettingsSection::Account);
        auto *settingsCenter = panel.findChild<SettingsDialog *>("settingsCenterDialog");
        QVERIFY(settingsCenter);
        QTRY_VERIFY(settingsCenter->isVisible());
        QCOMPARE(settingsCenter->currentSection(), SettingsSection::Account);
        QVERIFY(settingsCenter->findChild<QWidget *>("settingsPageAccount")->isVisible());
        QVERIFY(settingsCenter->findChild<QWidget *>("settingsAccountLoggedIn")->isVisible());
        auto *settingsAvatar = settingsCenter->findChild<QLabel *>("settingsAccountAvatar");
        auto *settingsNickname = settingsCenter->findChild<QLabel *>("settingsAccountNickname");
        auto *settingsEmail = settingsCenter->findChild<QLabel *>("settingsAccountEmail");
        auto *settingsOnline = settingsCenter->findChild<QLabel *>("settingsAccountOnlineBadge");
        auto *settingsCount = settingsCenter->findChild<QLabel *>("settingsAccountDeviceCount");
        QVERIFY(settingsAvatar && settingsNickname && settingsEmail && settingsOnline && settingsCount);
        QCOMPARE(settingsAvatar->text(), QStringLiteral("测"));
        QCOMPARE(settingsNickname->text(), QStringLiteral("测试账号"));
        // 验证设置中心危险区入口可打开永久注销确认弹窗并展示密码输入框与确认按钮。
        auto *deleteBtn = settingsCenter->findChild<QPushButton *>("settingsDeleteAccountButton");
        QVERIFY(deleteBtn && deleteBtn->isVisible());
        deleteBtn->click();
        auto *deleteDialog = settingsCenter->findChild<QDialog *>("deleteAccountDialog");
        QVERIFY(deleteDialog);
        QTRY_VERIFY(deleteDialog->isVisible());
        QVERIFY(deleteDialog->findChild<QLineEdit *>("deleteAccountPasswordEdit"));
        QVERIFY(deleteDialog->findChild<QPushButton *>("deleteAccountConfirmButton"));
        deleteDialog->reject();
        QTRY_VERIFY(!deleteDialog->isVisible());
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCOMPARE(settingsEmail->text(), QStringLiteral("tester@example.com"));
        QCOMPARE(settingsOnline->text(), QStringLiteral("在线"));
        QVERIFY(settingsCount->text().contains(QStringLiteral("台设备")));
        auto *manageButton = settingsCenter->findChild<QPushButton *>("settingsManageDevicesButton");
        auto *settingsLogoutButton = settingsCenter->findChild<QPushButton *>("settingsLogoutButton");
        QVERIFY(manageButton && settingsLogoutButton);
        QCOMPARE(manageButton->text(), QStringLiteral("管理设备"));
        QCOMPARE(manageButton->property("dialogButton").toString(), QStringLiteral("secondary"));
        QCOMPARE(settingsLogoutButton->text(), QStringLiteral("退出登录"));
        QCOMPARE(settingsLogoutButton->property("dialogButton").toString(), QStringLiteral("dangerSoft"));
        auto *allowControl = settingsCenter->findChild<QCheckBox *>("settingsAccountAllowControlSwitch");
        QVERIFY(allowControl && allowControl->isChecked() && allowControl->isEnabled());
        auto *settingsDirect = settingsCenter->findChild<QPushButton *>("settingsAccessModeDirect");
        auto *settingsPassword = settingsCenter->findChild<QPushButton *>("settingsAccessModePassword");
        auto *settingsOneTime = settingsCenter->findChild<QPushButton *>("settingsAccessModeOneTime");
        QVERIFY(settingsDirect && settingsPassword && settingsOneTime);
        QVERIFY(settingsOneTime->isChecked());
        auto *settingsOneTimeCode = settingsCenter->findChild<QLabel *>("settingsOneTimeCode");
        auto *settingsOneTimeCountdown = settingsCenter->findChild<QLabel *>("settingsOneTimeCountdown");
        auto *settingsCopyCode = settingsCenter->findChild<QPushButton *>("settingsCopyOneTimeButton");
        auto *settingsRefreshCode = settingsCenter->findChild<QPushButton *>("settingsRefreshOneTimeButton");
        QVERIFY(settingsOneTimeCode && settingsOneTimeCountdown && settingsCopyCode && settingsRefreshCode);
        QVERIFY(settingsOneTimeCode->isVisible());
        QCOMPARE(settingsOneTimeCode->text(), net->oneTimePassword());
        QVERIFY(settingsOneTimeCountdown->text().contains(QStringLiteral("剩余")));
        QCOMPARE(settingsCopyCode->property("dialogButton").toString(), QStringLiteral("secondary"));
        QCOMPARE(settingsRefreshCode->property("dialogButton").toString(), QStringLiteral("secondary"));
        const auto codeBefore = net->oneTimePassword();
        settingsRefreshCode->click();
        QTRY_VERIFY(net->oneTimePassword() != codeBefore);
        QTRY_COMPARE(settingsOneTimeCode->text(), net->oneTimePassword());
        settingsCopyCode->click();
        QCOMPARE(QApplication::clipboard()->text(), net->oneTimePassword());
        auto *settingsRouteDirect = settingsCenter->findChild<QPushButton *>("settingsRouteDirectButton");
        auto *settingsRouteRelay = settingsCenter->findChild<QPushButton *>("settingsRouteRelayButton");
        auto *settingsDirectPort = settingsCenter->findChild<QPushButton *>("settingsDirectPortButton");
        auto *settingsDirectPortValue = settingsCenter->findChild<QLabel *>("settingsDirectPortValue");
        QVERIFY(settingsRouteDirect && settingsRouteRelay && settingsDirectPort && settingsDirectPortValue);
        QCOMPARE(settingsDirectPort->text(), QStringLiteral("本机固定公网直连端口"));
        QVERIFY(settingsRouteDirect->isChecked() && !settingsRouteRelay->isChecked());
        settingsRouteRelay->click();
        QTRY_VERIFY(net->relayOnly());
        QTRY_COMPARE(settingsDirectPortValue->text(), QStringLiteral("仅中继"));
        settingsRouteDirect->click();
        QTRY_VERIFY(!net->relayOnly());
        QTRY_COMPARE(settingsDirectPortValue->text(), QStringLiteral("UDP 端口 ›"));
        settingsCenter->close();

        // 保留查看器路径徽标与断线恢复界面的既有回归覆盖。
        DesktopViewer viewer(nullptr, true, true);
        viewer.resize(960, 600);
        viewer.show();
        ConnectionStats stats;
        stats.route.route = ConnectionRoute::Direct;
        stats.route.peerId = "483100222333";
        viewer.setConnectionStats(stats);
        auto *badge = viewer.findChild<QLabel *>("internetRoute");
        QVERIFY(badge && badge->isVisible());
        QVERIFY(badge->text().contains(QStringLiteral("互联网 · P2P 直连")));
        stats.route.route = ConnectionRoute::Relay;
        viewer.setConnectionStats(stats);
        QVERIFY(badge->text().contains(QStringLiteral("互联网 · 加密中继")));
        stats.route.route = ConnectionRoute::DirectPort;
        viewer.setConnectionStats(stats);
        QVERIFY(badge->text().contains(QStringLiteral("互联网 · 固定端口")));
        QVERIFY(!badge->text().contains(QStringLiteral("127.0.0.1")));
        viewer.showInternetInterrupted("直连已中断，正在切换到中继", "已暂停键鼠输入。中继接通后，需要对方重新确认。", true);
        preview(viewer, "recovery");
        auto *card = viewer.findChild<QWidget *>("internetRecoveryCard");
        QVERIFY(card && qAbs(card->mapTo(&viewer, card->rect().center()).x() - viewer.rect().center().x()) <= 1);
        QCOMPARE(viewer.size(), QSize(960, 600));
        QSignalSpy cancel(&viewer, &DesktopViewer::cancelRecoveryRequested);
        viewer.findChild<QPushButton *>("cancelRecovery")->click();
        QCOMPARE(cancel.size(), 1);
        viewer.showInternetInterrupted("已取消重连", "再次连接需要对方重新确认。", false, true);
        QVERIFY(viewer.findChild<QPushButton *>("retryInternet")->isVisible());
    }

    // 验证访问密码弹窗的切换按钮内嵌于输入框且宽度足以显示完整文案。
    void accessPasswordToggleEmbedded()
    {
        QCOMPARE(osName(DesktopOS::android), QStringLiteral("Android"));
        QCOMPARE(osName(DesktopOS::ios), QStringLiteral("iOS"));
        bool found = false, embedded = false, widthOk = false, heightOk = false;
        bool toggled = false, restored = false;
        QString accessible, afterAccessible;
        QTimer timer;
        QObject::connect(&timer, &QTimer::timeout, [&] {
            QDialog *dialog = nullptr;
            for (auto *widget : QApplication::topLevelWidgets()) {
                auto *candidate = qobject_cast<QDialog *>(widget);
                if (candidate && candidate->objectName() == QStringLiteral("accessPasswordDialog") &&
                    candidate->isVisible()) {
                    dialog = candidate;
                    break;
                }
            }
            if (!dialog)
                return;
            timer.stop();
            found = true;
            auto *input = dialog->findChild<QLineEdit *>("accessPasswordInput");
            auto *toggle = dialog->findChild<QPushButton *>("accessPasswordToggle");
            if (input && toggle) {
                embedded = toggle->isVisible() && toggle->parentWidget() == input &&
                           input->rect().contains(toggle->geometry());
                widthOk = toggle->width() >= toggle->fontMetrics().horizontalAdvance(toggle->text()) &&
                          toggle->width() >= toggle->fontMetrics().horizontalAdvance(QStringLiteral("隐藏"));
                heightOk = toggle->height() == 26;
                accessible = toggle->accessibleName();
                toggle->click();
                toggled = input->echoMode() == QLineEdit::Normal;
                afterAccessible = toggle->accessibleName();
                toggle->click();
                restored = input->echoMode() == QLineEdit::Password;
            }
            if (auto *cancel = dialog->findChild<QPushButton *>("accessPasswordCancel"))
                cancel->click();
            else
                dialog->reject();
        });
        timer.start(10);
        // 兜底定时器防止弹窗在异常情况下阻塞测试进程。
        QTimer::singleShot(5000, [&] {
            for (auto *widget : QApplication::topLevelWidgets()) {
                auto *dialog = qobject_cast<QDialog *>(widget);
                if (dialog && dialog->objectName() == QStringLiteral("accessPasswordDialog") && dialog->isVisible())
                    dialog->reject();
            }
        });
        const auto result = promptAccountAccessPassword(QByteArray(32, 'k'), QStringLiteral("测试设备"),
                                                        QStringLiteral("fixed_password"), false, nullptr);
        QVERIFY(!result);
        QVERIFY(found);
        QVERIFY(embedded && widthOk && heightOk && toggled && restored);
        QCOMPARE(accessible, QStringLiteral("显示密码"));
        QCOMPARE(afterAccessible, QStringLiteral("隐藏密码"));
    }

    void endToEnd_data()
    {
        QTest::addColumn<bool>("relay");
        QTest::newRow("relay") << true;
        QTest::newRow("direct") << false;
    }

    void endToEnd()
    {
        QFETCH(bool, relay);
        auto helper = networkTestHelper();
        QProcess hub;
        const auto stopHub = qScopeGuard([&] {
            if (hub.state() != QProcess::NotRunning) {
                hub.closeWriteChannel();
                if (!hub.waitForFinished(5000)) {
                    hub.kill();
                    hub.waitForFinished(3000);
                }
            }
        });
        hub.start(helper, {"--hub"});
        QVERIFY(hub.waitForReadyRead(15000));
        const auto env = QJsonDocument::fromJson(hub.readLine()).object();
        QVERIFY(!env["root"].toString().isEmpty());
        qputenv("WWMM_TEST_CA", env["root"].toString().toLatin1());
        Device a, b;
        auto &client = a.internet;
        auto &host = b.internet;
        client.helper_ = host.helper_ = helper;
        client.enroll(env["url"].toString(), env["a"].toString());
        host.enroll(env["url"].toString(), env["b"].toString());
        QTRY_VERIFY_WITH_TIMEOUT(client.online() && host.online(), 15000);
        QVERIFY(!host.receiving());
        QVERIFY(host.id() != client.id());
        host.setPolicy(true, relay);
        host.offer();
        QVERIFY(validPairCode(host.code()));
        auto first = a.store.publicKey(), second = b.store.publicKey();
        // 预存局域网免确认设置，检查新的公网配对与逐次授权互不影响。
        QString error;
        QVERIFY(b.store.remember(first, "viewer", error, true));
        QSignalSpy pairing(&client, &InternetAccess::pairFinished);
        QTest::qWait(100);
        const auto wrong = host.code() == "00000000" ? "99999999" : "00000000";
        client.pair(host.id(), wrong);
        QTRY_COMPARE_WITH_TIMEOUT(pairing.count(), 1, 15000);
        QVERIFY(!pairing.first().first().toBool());
        QTRY_COMPARE(host.attemptsLeft(), 4);
        QVERIFY(client.peerId(second).isEmpty());
        QTRY_VERIFY(!host.pairing());
        if (relay) {
            const auto old = host.code();
            for (int attempt = 2; attempt <= 5; ++attempt) {
                client.pair(host.id(), wrong);
                QTRY_COMPARE_WITH_TIMEOUT(pairing.count(), attempt, 15000);
                QVERIFY(!pairing.last().first().toBool());
                QTRY_VERIFY(!host.pairing());
            }
            QCOMPARE(host.attemptsLeft(), 0);
            QVERIFY(host.code().isEmpty());
            // 第六次即使给出原来的正确配对码，也不能继续握手。
            client.pair(host.id(), old);
            QTRY_COMPARE_WITH_TIMEOUT(pairing.count(), 6, 15000);
            QVERIFY(!pairing.last().first().toBool());
            QVERIFY(client.peerId(second).isEmpty());
            host.offer();
            QTRY_COMPARE(host.attemptsLeft(), 5);
            QTest::qWait(150);
        }
        pairing.clear();
        client.pair(InternetAccess::formatId(host.id()), host.code());
        QTRY_COMPARE_WITH_TIMEOUT(pairing.count(), 1, 15000);
        QVERIFY2(pairing.last().first().toBool(), qPrintable(pairing.last().last().toString()));
        QCOMPARE(host.peerId(first), client.id());
        QCOMPARE(client.peerId(second), host.id());
        QVERIFY(b.store.allowsDirectAccess(first));
        QTRY_VERIFY(client.available(second));
        QTRY_VERIFY(host.kind_.isEmpty());
        if (relay) {
            // 使用真实代理和第三台局域网设备验证拒绝原因、强连标记与放行顺序。
            Device local;
            local.links = b.links = loopbackLinks();
            b.probe.setReceiving(true);
            b.probe.refresh();
            QVERIFY(!b.probe.endpoints().isEmpty());
            const auto endpoint = b.probe.endpoints().first();
            QVERIFY(local.store.remember(second, "目标", error));
            QVERIFY(b.store.remember(local.store.publicKey(), "局域网设备", error));
            NearbyDevice target{second, "目标", localOS(), {endpoint.link.address, endpoint.port}, endpoint.link};
            target.stopReason = true;
            local.desktop.view(target);
            QTRY_COMPARE(b.desktop.state(), DesktopSession::Requested);
            b.desktop.accept();
            QTRY_COMPARE(local.desktop.state(), DesktopSession::Viewing);
            QSignalSpy busy(&client, &InternetAccess::peerBusy);
            QSignalSpy taken(&local.desktop, &DesktopSession::preempted);
            QVERIFY(client.dial(second, true));
            QTRY_COMPARE_WITH_TIMEOUT(busy.size(), 1, 10000);
            QCOMPARE(busy.first()[2].toString(), QStringLiteral("局域网设备"));
            QCOMPARE(local.desktop.state(), DesktopSession::Viewing);
            QVERIFY(client.dial(second, true, false, true));
            QTRY_COMPARE_WITH_TIMEOUT(taken.size(), 1, 10000);
            QCOMPARE(local.desktop.state(), DesktopSession::Idle);
            QTRY_COMPARE_WITH_TIMEOUT(b.desktop.state(), DesktopSession::Requested, 10000);
            QVERIFY(b.desktop.internet());
            b.desktop.stop();
            QTRY_COMPARE(a.desktop.state(), DesktopSession::Idle);
            QTRY_VERIFY(host.kind_.isEmpty() && client.kind_.isEmpty());
            b.probe.setReceiving(false);
            b.links.clear();
        }
        QWidget window;
        QMenu menu;
        QVBoxLayout layout(&window);
        Discovery discovery(b.probe, b.store.publicKey(), "Host");
        auto *controls = new DesktopControls(b.desktop, discovery, &menu, &window);
        layout.addWidget(controls);
        window.resize(420, 260);
        window.show();
        QVERIFY(client.dial(second, true));
        QTRY_COMPARE_WITH_TIMEOUT(b.desktop.state(), DesktopSession::Requested, 10000);
        QVERIFY(!b.desktop.authorizedForLockScreen());
        QSignalSpy frames(&a.desktop, &DesktopSession::frame);
        QVERIFY(!b.desktop.dataLink().ready());
        QCOMPARE(a.desktop.state(), DesktopSession::Waiting);
        QVERIFY(!controls->findChild<QPushButton *>("rememberAccess")->isVisible());
        QVERIFY(controls->findChild<QPushButton *>("allowDesktop")->isVisible());
        auto *deny = controls->findChild<QPushButton *>("endDesktop");
        QVERIFY(deny && deny->isVisible());
        QVERIFY(controls->findChild<QLabel *>("internetRequestTitle")->text().contains("控制"));
        showInternetWaiting(&window, a.desktop);
        auto *waiting = window.findChild<QDialog *>("internetWaiting");
        QVERIFY(waiting && waiting->isVisible());
        QVERIFY2(!containsAddressLike(*waiting), "等待确认弹窗不应展示服务器地址或 IP");
        deny->click();
        QTRY_COMPARE(a.desktop.state(), DesktopSession::Idle);
        QCOMPARE(frames.count(), 0);
        delete controls;

        QVERIFY(client.dial(second, true));
        QTRY_COMPARE_WITH_TIMEOUT(b.desktop.state(), DesktopSession::Requested, 10000);
        b.desktop.accept(true);
        QTRY_COMPARE(a.desktop.state(), DesktopSession::Viewing);
        QCOMPARE(a.desktop.connectionStats().route.route, relay ? ConnectionRoute::Relay : ConnectionRoute::Direct);
        QVERIFY(!b.desktop.authorizedForLockScreen());
        QTRY_VERIFY(b.desktop.dataLink().ready() && a.desktop.dataLink().ready());
        QVERIFY(!a.desktop.dataLink().clipboardEnabled());
        QFile f(QFINDTESTDATA("fixtures/test-pattern-idr.h264"));
        QVERIFY(f.open(QIODevice::ReadOnly));
        b.desktop.updateHostDisplays({{1, "Main", {1920, 1080}, true, "screen"},
                                      {2, "Second", {1280, 720}, false, "second"}});
        QTRY_COMPARE(a.desktop.displayId(), quint64(1));
        b.desktop.sendFrame(f.readAll(), rtpTime(videoClockUs()), true);
        QTRY_VERIFY(!frames.isEmpty());
        a.desktop.picturePresented();
        QSignalSpy inputs(&b.desktop, &DesktopSession::inputReceived);
        InputEvent text;
        text.kind = InputKind::Text;
        text.text = QStringLiteral("公网测试");
        a.desktop.sendInput(text);
        QTRY_COMPARE(inputs.size(), 1);
        a.desktop.chooseDisplay(2);
        QTRY_COMPARE(b.desktop.displayId(), quint64(2));
        QTRY_COMPARE(a.desktop.displayId(), quint64(2));
        a.desktop.enableSound(true);
        b.desktop.enableSound(true);
        QTRY_VERIFY(a.desktop.sound() && b.desktop.sound());
        std::array<float, AudioStream::frames * 4> tone{};
        for (size_t i = 0; i < tone.size(); ++i)
            tone[i] = float(std::sin(i * 0.1) * 0.5);
        b.desktop.sound()->capture(tone.data(), tone.data(), 1, int(tone.size()));
        bool heard = false;
        auto audible = [&] {
            if (!heard && a.desktop.sound()) {
                std::array<float, 2 * AudioStream::frames> output{};
                a.desktop.sound()->render(output.data(), AudioStream::frames);
                heard = std::any_of(output.cbegin(), output.cend(), [](float v) { return std::abs(v) > 0.01f; });
            }
            return heard;
        };
        QTRY_VERIFY(audible());
        b.desktop.enableSound(false);
        QTRY_VERIFY(!a.desktop.sound());
        auto &up = a.desktop.dataLink();
        auto &down = b.desktop.dataLink();
        up.enableClipboard(true);
        down.enableClipboard(true);
        QTRY_VERIFY(up.clipboardEnabled() && down.clipboardEnabled());
        QSignalSpy clips(&down, &SessionData::clipboardText);
        up.copyText("clipboard");
        QTRY_VERIFY(!clips.isEmpty());
        QSignalSpy replies(&up, &SessionData::clipboardText);
        down.copyText("reply");
        QTRY_VERIFY(!replies.isEmpty());
        b.desktop.setHostScreenLocked(true);
        QTRY_VERIFY(!up.ready() && !down.ready());
        b.desktop.setHostScreenLocked(false);
        QTRY_VERIFY(up.ready() && down.ready());
        QVERIFY(!up.clipboardEnabled() && !down.clipboardEnabled());

        // 跨越文件分片、TLS 记录与管道窗口，验证背压不会截断内容。
        const auto dst = QDir(QDir(b.dir.path()).canonicalPath()).filePath("received.bin");
        const auto path = QDir(QDir(a.dir.path()).canonicalPath()).filePath("source.bin");
        QFile source(path);
        QVERIFY(source.open(QIODevice::WriteOnly));
        const auto content = QByteArray("WWMM Remote\n").repeated(24576);
        QCOMPARE(source.write(content), content.size());
        source.close();
        up.offerFile(path);
        QTRY_COMPARE(down.fileState(), SessionData::Offered);
        down.acceptFile(dst);
        QTRY_COMPARE(down.fileState(), SessionData::NoFile);
        QFile result(dst);
        QVERIFY2(result.open(QIODevice::ReadOnly), qPrintable(result.errorString()));
        QCOMPARE(result.readAll(), content);
        if (!relay) {
            // 注入一次链路丢失，验证恢复重新协商、仍然等待人确认及无旧输入重放。
            const auto old = a.desktop.route().sessionId;
            client.online_ = false;
            host.transport_->finish(true);
            QTRY_VERIFY(a.desktop.recoveryPending());
            // 信令恢复慢于旧的 500ms 定时器，不应耗掉唯一一次中继呼叫。
            QTest::qWait(750);
            QVERIFY(a.desktop.recoveryPending());
            QCOMPARE(a.desktop.route().sessionId, old);
            QVERIFY(client.kind_.isEmpty());
            client.online_ = true;
            QTRY_COMPARE_WITH_TIMEOUT(b.desktop.state(), DesktopSession::Requested, 10000);
            QVERIFY(a.desktop.route().sessionId != old);
            QCOMPARE(a.desktop.route().route, ConnectionRoute::Relay);
            b.desktop.accept();
            QTRY_COMPARE(a.desktop.state(), DesktopSession::Viewing);
            QTRY_VERIFY(up.ready() && down.ready());
            QVERIFY(!down.clipboardEnabled());
        }
        a.desktop.stop();
        QTRY_COMPARE(b.desktop.state(), DesktopSession::Idle);
        QVERIFY(client.dial(second, false));
        QTRY_COMPARE_WITH_TIMEOUT(b.desktop.state(), DesktopSession::Requested, 10000);
        QVERIFY(!b.desktop.interactive());
        b.desktop.accept();
        QTRY_COMPARE(a.desktop.state(), DesktopSession::Viewing);
        QVERIFY(!up.ready());
        if (!relay) {
            client.transport_->finish(true);
            QCOMPARE(a.desktop.state(), DesktopSession::Interrupted);
            a.desktop.cancelInternetRecovery();
            QVERIFY(a.desktop.recoveryCancelled());
            QTRY_COMPARE(b.desktop.state(), DesktopSession::Idle);
            QTest::qWait(650);
            QCOMPARE(a.desktop.state(), DesktopSession::Interrupted);
            QVERIFY(client.kind_.isEmpty());
            emit a.desktop.retryInternet();
            QTRY_COMPARE_WITH_TIMEOUT(b.desktop.state(), DesktopSession::Requested, 10000);
            b.desktop.accept();
            QTRY_COMPARE(a.desktop.state(), DesktopSession::Viewing);
            QVERIFY(!a.desktop.interactive());
        }
        QVERIFY(b.store.forget(first, error));
        QTRY_COMPARE(a.desktop.state(), DesktopSession::Idle);
        QVERIFY(host.peerId(first).isEmpty());
        client.disable();
        QVERIFY(!client.online());
        QVERIFY(a.store.peers().contains(second));
        hub.closeWriteChannel();
        QVERIFY(hub.waitForFinished(5000));
    }

    void directPortEndToEnd()
    {
        const auto helper = networkTestHelper();
        QProcess hub;
        const auto stopHub = qScopeGuard([&] {
            if (hub.state() != QProcess::NotRunning) {
                hub.closeWriteChannel();
                if (!hub.waitForFinished(5000)) {
                    hub.kill();
                    hub.waitForFinished(3000);
                }
            }
        });
        hub.start(helper, {"--hub"});
        QVERIFY(hub.waitForReadyRead(15000));
        const auto env = QJsonDocument::fromJson(hub.readLine()).object();
        QVERIFY(!env["root"].toString().isEmpty());
        const bool hadCa = qEnvironmentVariableIsSet("WWMM_TEST_CA");
        const auto oldCa = qgetenv("WWMM_TEST_CA");
        const auto restoreCa = qScopeGuard([&] {
            if (hadCa)
                qputenv("WWMM_TEST_CA", oldCa);
            else
                qunsetenv("WWMM_TEST_CA");
        });
        qputenv("WWMM_TEST_CA", env["root"].toString().toLatin1());
        const quint16 fixedPort = freeUdpPort();
        QVERIFY(fixedPort >= 1024);

        Device a, b;
        auto &client = a.internet;
        auto &host = b.internet;
        client.helper_ = host.helper_ = helper;
        // 在接入前写入固定端口配置，验证 start/launch 命令会透传 PublicPort/LocalPort/PublicHost。
        QVERIFY(host.setDirectPortConfig(
            DirectPortConfig{true, fixedPort, fixedPort, QStringLiteral("127.0.0.1")}));
        client.enroll(env["url"].toString(), env["a"].toString());
        host.enroll(env["url"].toString(), env["b"].toString());
        QTRY_VERIFY_WITH_TIMEOUT(client.online() && host.online(), 15000);
        host.setPolicy(true, false);
        host.offer();
        const auto first = a.store.publicKey(), second = b.store.publicKey();
        QSignalSpy pairing(&client, &InternetAccess::pairFinished);
        QTest::qWait(100);
        client.pair(InternetAccess::formatId(host.id()), host.code());
        QTRY_COMPARE_WITH_TIMEOUT(pairing.count(), 1, 15000);
        QVERIFY2(pairing.last().first().toBool(), qPrintable(pairing.last().last().toString()));
        QTRY_VERIFY(client.available(second));
        QTRY_VERIFY(host.kind_.isEmpty());

        // 空闲时本机不应常驻监听固定端口。
        QString error;
        QVERIFY(InternetAccess::testLocalUdpPort(fixedPort, &error));
        QWidget window;
        QMenu menu;
        QVBoxLayout layout(&window);
        Discovery discovery(b.probe, b.store.publicKey(), "Host");
        auto *controls = new DesktopControls(b.desktop, discovery, &menu, &window);
        layout.addWidget(controls);
        window.resize(420, 260);
        window.show();

        QVERIFY(client.dial(second, true, false));
        QTRY_COMPARE_WITH_TIMEOUT(b.desktop.state(), DesktopSession::Requested, 10000);
        b.desktop.accept(true);
        QTRY_COMPARE_WITH_TIMEOUT(a.desktop.state(), DesktopSession::Viewing, 15000);
        QCOMPARE(a.desktop.route().route, ConnectionRoute::DirectPort);
        QCOMPARE(b.desktop.route().route, ConnectionRoute::DirectPort);
        QVERIFY(a.desktop.route().isDirect() && b.desktop.route().isDirect());
        // 会话期间固定端口确实被网络辅助进程占用。
        QVERIFY(!InternetAccess::testLocalUdpPort(fixedPort, &error));

        // 查看器顶栏与连接监控浮窗展示固定端口直连路径。
        DesktopViewer viewer(nullptr, true, true);
        viewer.resize(960, 600);
        viewer.show();
        auto *badge = viewer.findChild<QLabel *>("internetRoute");
        auto *statsAction = viewer.findChild<QAction *>("toggleStatsOverlay");
        auto *overlay = viewer.findChild<QWidget *>("statsOverlay");
        QVERIFY(badge && statsAction && overlay);
        statsAction->setChecked(true);
        viewer.setConnectionStats(a.desktop.connectionStats());
        QTRY_VERIFY_WITH_TIMEOUT(badge->isVisible() &&
                                     badge->text().contains(QStringLiteral("互联网 · 固定端口")), 5000);
        auto overlayHasPath = [&] {
            for (auto *label : overlay->findChildren<QLabel *>())
                if (label->text().contains(QStringLiteral("互联网 · 固定端口直连")))
                    return true;
            return false;
        };
        QTRY_VERIFY_WITH_TIMEOUT(overlayHasPath(), 5000);

        // 被控端授权/共享状态栏与顶部隐私栏展示固定端口直连。
        auto controlsHasText = [&](const QString &text) {
            for (auto *label : controls->findChildren<QLabel *>())
                if (label->text().contains(text))
                    return true;
            return false;
        };
        QTRY_VERIFY_WITH_TIMEOUT(controlsHasText(QStringLiteral("互联网 · 固定端口直连")), 5000);
        bool privacyFound = false;
        for (auto *widget : QApplication::topLevelWidgets()) {
            if (widget->objectName() != QStringLiteral("hostPrivacyBar"))
                continue;
            auto *route = widget->findChild<QLabel *>("hostPrivacyRoute");
            if (route && route->text() == QStringLiteral("固定端口直连"))
                privacyFound = true;
        }
        QVERIFY(privacyFound);

        a.desktop.stop();
        QTRY_COMPARE_WITH_TIMEOUT(b.desktop.state(), DesktopSession::Idle, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(client.kind_.isEmpty() && host.kind_.isEmpty(), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(InternetAccess::testLocalUdpPort(fixedPort, &error), 5000);

        // 关闭固定端口后 settings 必须清零 Go 侧配置，下一次连接回退普通直连且不占用固定端口。
        QVERIFY(host.setDirectPortConfig(DirectPortConfig{}));
        QVERIFY(client.dial(second, true, false));
        QTRY_COMPARE_WITH_TIMEOUT(b.desktop.state(), DesktopSession::Requested, 10000);
        b.desktop.accept();
        QTRY_COMPARE_WITH_TIMEOUT(a.desktop.state(), DesktopSession::Viewing, 15000);
        QCOMPARE(a.desktop.route().route, ConnectionRoute::Direct);
        QCOMPARE(b.desktop.route().route, ConnectionRoute::Direct);
        QVERIFY(InternetAccess::testLocalUdpPort(fixedPort, &error));
        a.desktop.stop();
        QTRY_COMPARE_WITH_TIMEOUT(b.desktop.state(), DesktopSession::Idle, 10000);
        delete controls;
        client.disable();
        QVERIFY(!client.online());
        hub.closeWriteChannel();
        QVERIFY(hub.waitForFinished(5000));
    }

    void accountEndToEnd()
    {
        const auto helper = networkTestHelper();
        QProcess hub;
        const auto stopHub = qScopeGuard([&] {
            if (hub.state() != QProcess::NotRunning) {
                hub.closeWriteChannel();
                if (!hub.waitForFinished(5000)) {
                    hub.kill();
                    hub.waitForFinished(3000);
                }
            }
        });
        hub.start(helper, {"--account-hub"});
        QVERIFY2(hub.waitForReadyRead(15000), qPrintable(hub.errorString()));
        const auto env = QJsonDocument::fromJson(hub.readLine()).object();
        const auto baseUrl = env["url"].toString();
        const auto root = env["root"].toString();
        QVERIFY(!baseUrl.isEmpty() && !root.isEmpty());
        const QUrl hubUrl(baseUrl);
        QVERIFY(hubUrl.isValid());
        const quint16 hubPort = hubUrl.port();
        QVERIFY(hubPort != 0);

        // 测试夹具通过环境变量注入测试端点与根 CA；用例结束时恢复原值避免污染其他用例。
        const bool hadEndpoint = qEnvironmentVariableIsSet("WWMM_TEST_ENDPOINT");
        const bool hadCa = qEnvironmentVariableIsSet("WWMM_TEST_CA");
        const bool hadCaB64 = qEnvironmentVariableIsSet("WWMM_TEST_CA_B64");
        const auto oldEndpoint = qgetenv("WWMM_TEST_ENDPOINT");
        const auto oldCa = qgetenv("WWMM_TEST_CA");
        const auto oldCaB64 = qgetenv("WWMM_TEST_CA_B64");
        const auto restoreEnv = qScopeGuard([&] {
            auto restore = [](const char *name, const QByteArray &value, bool existed) {
                if (existed)
                    qputenv(name, value);
                else
                    qunsetenv(name);
            };
            restore("WWMM_TEST_ENDPOINT", oldEndpoint, hadEndpoint);
            restore("WWMM_TEST_CA", oldCa, hadCa);
            restore("WWMM_TEST_CA_B64", oldCaB64, hadCaB64);
        });
        qputenv("WWMM_TEST_ENDPOINT", baseUrl.toLatin1());
        qputenv("WWMM_TEST_CA", root.toLatin1());
        qunsetenv("WWMM_TEST_CA_B64");

        Device a, b;
        auto &client = a.internet;
        auto &host = b.internet;
        client.helper_ = host.helper_ = helper;
        QSignalSpy actions(&client, &InternetAccess::accountActionFinished);
        int cursor = 0;
        QList<QVariant> picked;
        // QTRY 会多次求值条件表达式，匹配函数必须保持幂等，命中后由调用方推进游标。
        const auto pick = [&](const QString &name) {
            for (int i = cursor; i < actions.count(); ++i) {
                if (actions.at(i).at(0).toString() == name) {
                    picked = actions.at(i);
                    return true;
                }
            }
            return false;
        };
        const auto advance = [&] {
            for (int i = cursor; i < actions.count(); ++i) {
                if (actions.at(i) == picked) {
                    cursor = i + 1;
                    return;
                }
            }
        };
        QSignalSpy hostActions(&host, &InternetAccess::accountActionFinished);
        int hostCursor = 0;
        QList<QVariant> hostPicked;
        const auto pickHost = [&](const QString &name) {
            for (int i = hostCursor; i < hostActions.count(); ++i) {
                if (hostActions.at(i).at(0).toString() == name) {
                    hostPicked = hostActions.at(i);
                    return true;
                }
            }
            return false;
        };
        const auto advanceHost = [&] {
            for (int i = hostCursor; i < hostActions.count(); ++i) {
                if (hostActions.at(i) == hostPicked) {
                    hostCursor = i + 1;
                    return;
                }
            }
        };
        const QString email = QStringLiteral("Stage34@Example.com");
        const QString password = QStringLiteral("Stage34-pass-123");

        // 1. 邮箱验证码注册并登录设备 A。
        client.sendEmailCode(email, QStringLiteral("register"));
        QTRY_VERIFY_WITH_TIMEOUT(pick(QStringLiteral("account.sendCode")), 15000);
        advance();
        QVERIFY2(picked.at(1).toBool(), qPrintable(picked.at(3).toString()));
        QString registerCode;
        {
            const auto caDer = QByteArray::fromBase64(root.toLatin1());
            QVERIFY(!caDer.isEmpty());
            const QUrl codeUrl(baseUrl + QStringLiteral("/test/code?email=") +
                               QString::fromLatin1(QUrl::toPercentEncoding(email)) +
                               QStringLiteral("&purpose=register"));
            QByteArray body;
            int status = 0;
            QString fetchError;
            QVERIFY2(httpsGet(codeUrl, caDer, body, status, fetchError), qPrintable(fetchError));
            QVERIFY2(status == 200, qPrintable(QStringLiteral("读取验证码失败：HTTP %1 %2").arg(status).arg(QString::fromUtf8(body))));
            registerCode = QJsonDocument::fromJson(body).object().value("code").toString();
            QVERIFY(QRegularExpression(QStringLiteral("^[0-9]{6}$")).match(registerCode).hasMatch());
        }
        client.registerAccount(email, password, registerCode, QStringLiteral("阶段三角色"));
        QTRY_VERIFY_WITH_TIMEOUT(pick(QStringLiteral("account.register")), 15000);
        advance();
        QVERIFY2(picked.at(1).toBool(), qPrintable(picked.at(3).toString()));
        QTRY_VERIFY_WITH_TIMEOUT(client.loggedIn() && client.accountOnline(), 15000);
        QCOMPARE(client.accountEmail(), email.toLower());
        QCOMPARE(client.accountNickname(), QStringLiteral("阶段三角色"));
        QVERIFY(!client.accountDeviceId().isEmpty());
        QVERIFY(client.accountDevices().isEmpty());

        // 2. 设备 B 登录同一账号并上线，双方通过 WSS devices 自动发现彼此且隐藏本机。
        host.loginAccount(email, password);
        QTRY_VERIFY_WITH_TIMEOUT(pickHost(QStringLiteral("account.login")), 15000);
        advanceHost();
        QVERIFY2(hostPicked.at(1).toBool(), qPrintable(hostPicked.at(3).toString()));
        QTRY_VERIFY_WITH_TIMEOUT(host.loggedIn() && host.accountOnline(), 15000);
        const auto first = a.store.publicKey();
        const auto second = b.store.publicKey();
        const auto clientId = client.accountDeviceId();
        const auto hostId = host.accountDeviceId();
        QVERIFY(clientId != hostId);
        auto discovered = [&] {
            const auto al = client.accountDevices();
            const auto bl = host.accountDevices();
            return al.size() == 1 && bl.size() == 1 && al.first().key == second && al.first().id == hostId &&
                   al.first().online && al.first().receiving && !al.first().self &&
                   bl.first().key == first && bl.first().id == clientId && bl.first().online &&
                   bl.first().receiving && !bl.first().self;
        };
        QTRY_VERIFY_WITH_TIMEOUT(discovered(), 15000);
        QVERIFY(client.accountDevices().first().key != first);
        QVERIFY(host.accountDevices().first().key != second);

        DesktopViewer viewer(nullptr, true, true);
        viewer.resize(960, 600);
        viewer.show();
        auto *badge = viewer.findChild<QLabel *>("internetRoute");
        auto *statsAction = viewer.findChild<QAction *>("toggleStatsOverlay");
        auto *overlay = viewer.findChild<QWidget *>("statsOverlay");
        QVERIFY(badge && statsAction && overlay);
        statsAction->setChecked(true);
        auto overlayTexts = [&] {
            QStringList texts;
            for (auto *label : overlay->findChildren<QLabel *>())
                texts << label->text();
            return texts;
        };
        auto overlayHasPath = [&](const QString &path) {
            const auto texts = overlayTexts();
            return std::any_of(texts.cbegin(), texts.cend(),
                               [&](const QString &text) { return text.contains(path); });
        };
        auto exposesAddress = [&](const QStringList &texts) {
            for (const auto &text : texts) {
                if (text.contains(QStringLiteral("127.0.0.1")) || text.contains(QStringLiteral("localhost")) ||
                    text.contains(QStringLiteral("https://")) || text.contains(QString::number(hubPort)))
                    return true;
            }
            return false;
        };

        // 3. 模式一：默认免密码直连（P2P），被控端无需人工 accept 自动共享。
        QVERIFY(client.receiving() && host.receiving());
        QCOMPARE(client.accessMode(), AccessMode::Direct);
        QCOMPARE(host.accessMode(), AccessMode::Direct);
        QVERIFY(!client.relayOnly() && !host.relayOnly());
        QVERIFY(client.dial(second, true, false));
        QTRY_COMPARE_WITH_TIMEOUT(b.desktop.state(), DesktopSession::Sharing, 15000);
        QTRY_COMPARE_WITH_TIMEOUT(a.desktop.state(), DesktopSession::Viewing, 15000);
        QVERIFY(b.desktop.interactive());
        QCOMPARE(a.desktop.route().route, ConnectionRoute::Direct);
        QCOMPARE(b.desktop.route().route, ConnectionRoute::Direct);
        QVERIFY(a.desktop.route().account && b.desktop.route().account);
        viewer.setConnectionStats(a.desktop.connectionStats());
        QTRY_VERIFY_WITH_TIMEOUT(badge->isVisible() && badge->text().contains(QStringLiteral("互联网 · P2P 直连")), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(overlay->isVisible(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(overlayHasPath(QStringLiteral("互联网 · P2P 直连")), 5000);
        QVERIFY(!exposesAddress(overlayTexts()));
        QVERIFY(!exposesAddress({badge->text()}));
        a.desktop.stop();
        QTRY_COMPARE_WITH_TIMEOUT(b.desktop.state(), DesktopSession::Idle, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(client.kind_.isEmpty() && host.kind_.isEmpty(), 10000);

        // 模式一（续）：relayOnly=true 强制走加密中继，界面与监控文本同样不得暴露 IP/端口。
        client.setAccountRelayOnly(true);
        host.setAccountRelayOnly(true);
        QVERIFY(client.relayOnly() && host.relayOnly());
        QVERIFY(client.dial(second, true, client.relayOnly()));
        QTRY_COMPARE_WITH_TIMEOUT(b.desktop.state(), DesktopSession::Sharing, 15000);
        QTRY_COMPARE_WITH_TIMEOUT(a.desktop.state(), DesktopSession::Viewing, 15000);
        QCOMPARE(a.desktop.route().route, ConnectionRoute::Relay);
        QCOMPARE(b.desktop.route().route, ConnectionRoute::Relay);
        viewer.setConnectionStats(a.desktop.connectionStats());
        QTRY_VERIFY_WITH_TIMEOUT(badge->isVisible() && badge->text().contains(QStringLiteral("互联网 · 加密中继")), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(overlayHasPath(QStringLiteral("互联网 · 加密中继")), 5000);
        QVERIFY(!exposesAddress(overlayTexts()));
        QVERIFY(!exposesAddress({badge->text()}));
        a.desktop.stop();
        QTRY_COMPARE_WITH_TIMEOUT(b.desktop.state(), DesktopSession::Idle, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(client.kind_.isEmpty() && host.kind_.isEmpty(), 10000);

        // 4. 模式二：固定安全密码，先错后对，错误重试标志必须为真。
        host.setAccountAccessPolicy(true, AccessMode::FixedPassword, QStringLiteral("246810"));
        QCOMPARE(host.accessMode(), AccessMode::FixedPassword);
        QVERIFY(host.hasFixedPassword());
        QTRY_VERIFY_WITH_TIMEOUT(pickHost(QStringLiteral("account.patchDevice")), 10000);
        advanceHost();
        QVERIFY2(hostPicked.at(1).toBool(), qPrintable(hostPicked.at(3).toString()));
        QSignalSpy passwordSignals(&a.desktop, &DesktopSession::accessPasswordRequired);
        QVERIFY(client.dial(second, true, client.relayOnly()));
        QTRY_VERIFY_WITH_TIMEOUT(passwordSignals.size() == 1, 12000);
        QCOMPARE(passwordSignals.at(0).at(0).toByteArray(), second);
        QCOMPARE(passwordSignals.at(0).at(2).toString(), QStringLiteral("fixed_password"));
        QVERIFY(!passwordSignals.at(0).at(3).toBool());
        QCOMPARE(a.desktop.state(), DesktopSession::Waiting);
        QVERIFY(b.desktop.state() != DesktopSession::Sharing);
        a.desktop.submitAccessPassword(QStringLiteral("000000"));
        QTRY_VERIFY_WITH_TIMEOUT(passwordSignals.size() == 2, 10000);
        QCOMPARE(passwordSignals.at(1).at(2).toString(), QStringLiteral("fixed_password"));
        QVERIFY(passwordSignals.at(1).at(3).toBool());
        QCOMPARE(a.desktop.state(), DesktopSession::Waiting);
        QVERIFY(b.desktop.state() != DesktopSession::Sharing);
        a.desktop.submitAccessPassword(QStringLiteral("246810"));
        QTRY_COMPARE_WITH_TIMEOUT(b.desktop.state(), DesktopSession::Sharing, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(a.desktop.state(), DesktopSession::Viewing, 10000);
        QCOMPARE(passwordSignals.size(), 2);
        a.desktop.stop();
        QTRY_COMPARE_WITH_TIMEOUT(b.desktop.state(), DesktopSession::Idle, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(client.kind_.isEmpty() && host.kind_.isEmpty(), 10000);

        // 5. 模式三：一次性动态密码自动生成，使用后立即刷新；重连时旧码失效、新码生效。
        host.setAccountAccessPolicy(true, AccessMode::OneTimePassword);
        QCOMPARE(host.accessMode(), AccessMode::OneTimePassword);
        QTRY_VERIFY_WITH_TIMEOUT(pickHost(QStringLiteral("account.patchDevice")), 10000);
        advanceHost();
        QVERIFY2(hostPicked.at(1).toBool(), qPrintable(hostPicked.at(3).toString()));
        const auto code1 = host.oneTimePassword();
        QVERIFY(QRegularExpression(QStringLiteral("^[0-9]{6}$")).match(code1).hasMatch());
        passwordSignals.clear();
        QVERIFY(client.dial(second, true, client.relayOnly()));
        QTRY_VERIFY_WITH_TIMEOUT(passwordSignals.size() == 1, 12000);
        QCOMPARE(passwordSignals.at(0).at(2).toString(), QStringLiteral("one_time_password"));
        QVERIFY(!passwordSignals.at(0).at(3).toBool());
        a.desktop.submitAccessPassword(code1);
        QTRY_COMPARE_WITH_TIMEOUT(b.desktop.state(), DesktopSession::Sharing, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(a.desktop.state(), DesktopSession::Viewing, 10000);
        const auto code2 = host.oneTimePassword();
        QVERIFY2(code2.size() == 6 && code2 != code1, "一次性动态密码应在成功使用后立即刷新");
        a.desktop.stop();
        QTRY_COMPARE_WITH_TIMEOUT(b.desktop.state(), DesktopSession::Idle, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(client.kind_.isEmpty() && host.kind_.isEmpty(), 10000);
        passwordSignals.clear();
        QVERIFY(client.dial(second, true, client.relayOnly()));
        QTRY_VERIFY_WITH_TIMEOUT(passwordSignals.size() == 1, 12000);
        QCOMPARE(passwordSignals.at(0).at(2).toString(), QStringLiteral("one_time_password"));
        QVERIFY(!passwordSignals.at(0).at(3).toBool());
        a.desktop.submitAccessPassword(code1);
        QTRY_VERIFY_WITH_TIMEOUT(passwordSignals.size() == 2, 10000);
        QVERIFY(passwordSignals.at(1).at(3).toBool());
        QCOMPARE(a.desktop.state(), DesktopSession::Waiting);
        QVERIFY(b.desktop.state() != DesktopSession::Sharing);
        a.desktop.submitAccessPassword(code2);
        QTRY_COMPARE_WITH_TIMEOUT(b.desktop.state(), DesktopSession::Sharing, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(a.desktop.state(), DesktopSession::Viewing, 10000);
        const auto code3 = host.oneTimePassword();
        QVERIFY2(code3.size() == 6 && code3 != code2, "新动态码使用后同样应立即刷新");
        a.desktop.stop();
        QTRY_COMPARE_WITH_TIMEOUT(b.desktop.state(), DesktopSession::Idle, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(client.kind_.isEmpty() && host.kind_.isEmpty(), 10000);

        // 6. 账号设备改名实时同步到另一端；退出登录清空账号态但保留原有局域网配对。
        const QString renamed = QStringLiteral("改名后的-B");
        client.renameAccountDevice(hostId, renamed);
        QTRY_VERIFY_WITH_TIMEOUT(pick(QStringLiteral("account.patchDevice")), 10000);
        advance();
        QVERIFY2(picked.at(1).toBool(), qPrintable(picked.at(3).toString()));
        auto renamedOnA = [&] {
            const auto list = client.accountDevices();
            return list.size() == 1 && list.first().id == hostId && list.first().name == renamed;
        };
        auto renamedOnB = [&] {
            const auto list = host.allAccountDevices();
            return std::any_of(list.cbegin(), list.cend(), [&](const AccountDevice &device) {
                return device.id == hostId && device.self && device.name == renamed;
            });
        };
        QTRY_VERIFY_WITH_TIMEOUT(renamedOnA(), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(renamedOnB(), 10000);

        QString error;
        QVERIFY(a.store.remember(second, QStringLiteral("局域网-B"), error, true));
        QVERIFY(b.store.remember(first, QStringLiteral("局域网-A"), error, true));
        QVERIFY(a.store.peers().persisted().contains(second));
        QVERIFY(a.store.allowsDirectAccess(second));
        // 验证永久注销账号：空密码拦截、错误密码保留会话、正确密码注销并保留本地局域网配对。
        client.deleteAccount({});
        QTRY_VERIFY_WITH_TIMEOUT(pick(QStringLiteral("account.deleteAccount")), 10000);
        advance();
        QCOMPARE(picked.at(1).toBool(), false);
        QCOMPARE(picked.at(2).toString(), QStringLiteral("invalid_request"));
        QVERIFY(client.loggedIn());

        client.deleteAccount(QStringLiteral("wrong-password-123"));
        QTRY_VERIFY_WITH_TIMEOUT(pick(QStringLiteral("account.deleteAccount")), 10000);
        advance();
        QCOMPARE(picked.at(1).toBool(), false);
        QCOMPARE(picked.at(2).toString(), QStringLiteral("invalid_password"));
        QVERIFY(client.loggedIn());

        client.deleteAccount(password);
        QTRY_VERIFY_WITH_TIMEOUT(pick(QStringLiteral("account.deleteAccount")), 10000);
        advance();
        QVERIFY2(picked.at(1).toBool(), qPrintable(picked.at(3).toString()));
        QTRY_VERIFY_WITH_TIMEOUT(!client.loggedIn() && !client.accountOnline(), 10000);
        QVERIFY(!client.online());
        QVERIFY(client.accountDevices().isEmpty());
        QVERIFY(client.accountEmail().isEmpty());
        QVERIFY(client.accountDeviceId().isEmpty());
        QVERIFY(a.store.peers().persisted().contains(second));
        QVERIFY(a.store.allowsDirectAccess(second));
        QVERIFY(b.store.peers().persisted().contains(first));
        QVERIFY(b.store.allowsDirectAccess(first));

        hub.closeWriteChannel();
        QVERIFY(hub.waitForFinished(5000));
    }
};
} // namespace wwmm
QTEST_MAIN(wwmm::InternetTest)
#include "internet_test.moc"
