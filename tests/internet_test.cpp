#include "internet_access.h"
#include "video_packets.h"
#include "desktop_viewer.h"
#include "devices_panel.h"
#include <QCheckBox>
#include <QDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QScopeGuard>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QtTest>

namespace wwmm {
class InternetTest : public QObject {
    Q_OBJECT
    struct Device {
        QTemporaryDir dir;
        QByteArray vault;
        DeviceStore store{dir.path(), {
            [this](QByteArray &value, QString &) { value = vault; return true; },
            [this](const QByteArray &value, QString &) { vault = value; return true; }}};
        LanProbe probe{[] { return QList<LanAddress>{}; }, 0};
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
        Device a;
        Discovery discovery(a.probe, a.store.publicKey(), "Office");
        Pairing pairing(a.probe, a.store, "Office");
        DevicesPanel panel(a.probe, discovery, pairing, a.store);
        panel.resize(560, 380);
        panel.show();
        auto *net = panel.findChild<InternetAccess *>();
        auto *entry = panel.findChild<QAction *>("internetSettings");
        auto *join = panel.findChild<QPushButton *>("internetPairButton");
        QVERIFY(net && entry && join && !join->isVisible());
        entry->trigger();
        auto *settings = panel.findChild<QDialog *>("internetSettingsDialog");
        QVERIFY(settings && settings->isVisible());
        preview(*settings, "disabled");
        settings->findChild<QCheckBox *>("internetEnable")->click();
        preview(*settings, "setup");
        auto *token = settings->findChild<QLineEdit *>("internetEnrollment");
        QVERIFY(token && token->isVisibleTo(settings));
        QVERIFY(token->visibleRegion().boundingRect().height() == token->height());
        QVERIFY(settings->findChild<QLineEdit *>("internetServer")->isVisible());
        settings->reject();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        // 在启动检查完成后模拟已登记的显示状态，界面用例不依赖公网、DNS 或外部证书。
        const QByteArray key(32, 'k');
        QString error;
        QVERIFY(a.store.saveInternetProfile({{"enabled",true},{"receive",false},{"url","https://example.invalid"},
                  {"id","742001938125"},{"hub",QString(32, 'a')}}, error));
        QVERIFY(a.store.rememberInternet(key, "Studio-Mac", "483100222333", true, error));
        QVERIFY(a.store.rememberInternet(key, "Studio-Mac", "483100222333", false, error));
        net->online_ = true;
        net->reachable_.insert("483100222333");
        emit net->changed();
        QTRY_VERIFY(join->isVisible());
        auto *list = panel.findChild<QListWidget *>();
        QTRY_VERIFY(list && list->count() == 1);
        QVERIFY(list->item(0)->data(Qt::AccessibleTextRole).toString().contains("公网可用"));
        preview(panel, "home");
        panel.resize(420, 260);
        preview(panel, "mini");
        QCOMPARE(panel.size(), QSize(420,260));
        QVERIFY(panel.rect().contains(join->mapTo(&panel, join->rect().bottomRight())));
        entry->trigger();
        settings = panel.findChild<QDialog *>("internetSettingsDialog");
        QVERIFY(settings && settings->isVisible());
        preview(*settings, "online");
        settings->findChild<QPushButton *>("internetRoute1")->click();
        QVERIFY(net->relayOnly() && !net->receiving());
        settings->findChild<QPushButton *>("internetApply")->click();
        join->click();
        auto *p = panel.findChild<QDialog *>("internetPairDialog");
        QVERIFY(p && p->isVisible());
        preview(*p, "join");
        auto *apply = p->findChild<QPushButton *>("internetPairApply");
        QVERIFY(apply && !apply->isEnabled());
        p->findChild<QLineEdit *>("internetTarget")->setText("483 100 222 333");
        p->findChild<QLineEdit *>("internetPairCode")->setText("2222 3333");
        QVERIFY(apply->isEnabled());
        p->findChild<QPushButton *>("internetPairTab1")->click();
        QCOMPARE(apply->text(), QStringLiteral("前往设置"));
        preview(*p, "receive-off");
        p->reject();
        QVERIFY(!net->process_);
        DesktopViewer viewer(nullptr, true, true);
        viewer.resize(960, 600);
        viewer.show();
        ConnectionStats stats;
        stats.route.route = ConnectionRoute::Direct;
        stats.route.peerId = "483100222333";
        viewer.setConnectionStats(stats);
        auto *badge = viewer.findChild<QLabel *>("internetRoute");
        QVERIFY(badge && badge->isVisible() && badge->text().contains("P2P"));
        stats.route.route = ConnectionRoute::Relay;
        viewer.setConnectionStats(stats);
        QVERIFY(badge->text().contains("中继"));
        viewer.showInternetInterrupted("直连已中断，正在切换到中继", "已暂停键鼠输入。中继接通后，需要对方重新确认。", true);
        preview(viewer, "recovery");
        auto *card = viewer.findChild<QWidget *>("internetRecoveryCard");
        QVERIFY(card && qAbs(card->mapTo(&viewer, card->rect().center()).x() - viewer.rect().center().x()) <= 1);
        QCOMPARE(viewer.size(), QSize(960,600));
        QSignalSpy cancel(&viewer, &DesktopViewer::cancelRecoveryRequested);
        viewer.findChild<QPushButton *>("cancelRecovery")->click();
        QCOMPARE(cancel.size(), 1);
        viewer.showInternetInterrupted("已取消重连", "再次连接需要对方重新确认。", false, true);
        QVERIFY(viewer.findChild<QPushButton *>("retryInternet")->isVisible());
        net->disable();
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
        auto helper = QCoreApplication::applicationDirPath() + "/wwmm-network-test";
#ifdef Q_OS_WIN
        helper += ".exe";
#endif
        QProcess hub;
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
        client.pair(InternetAccess::formatId(host.id()), host.code());
        QTRY_COMPARE_WITH_TIMEOUT(pairing.count(), 2, 15000);
        QVERIFY2(pairing.last().first().toBool(), qPrintable(pairing.last().last().toString()));
        QCOMPARE(host.peerId(first), client.id());
        QCOMPARE(client.peerId(second), host.id());
        QVERIFY(b.store.allowsDirectAccess(first));
        QTRY_VERIFY(client.available(second));
        QTRY_VERIFY(host.kind_.isEmpty());
        QVERIFY(client.dial(second, true));
        QTRY_COMPARE_WITH_TIMEOUT(b.desktop.state(), DesktopSession::Requested, 10000);
        QVERIFY(!b.desktop.authorizedForLockScreen());
        QSignalSpy frames(&a.desktop, &DesktopSession::frame);
        QVERIFY(!b.desktop.dataLink().ready());
        QCOMPARE(a.desktop.state(), DesktopSession::Waiting);
        b.desktop.stop();
        QTRY_COMPARE(a.desktop.state(), DesktopSession::Idle);
        QCOMPARE(frames.count(), 0);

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
        b.desktop.updateHostDisplays({{1, "Main", {1920, 1080}, true, "screen"}});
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
        auto &up = a.desktop.dataLink();
        auto &down = b.desktop.dataLink();
        up.enableClipboard(true);
        down.enableClipboard(true);
        QTRY_VERIFY(up.clipboardEnabled() && down.clipboardEnabled());
        QSignalSpy clips(&down, &SessionData::clipboardText);
        up.copyText("clipboard");
        QTRY_VERIFY(!clips.isEmpty());
        const auto dst = QDir(QDir(b.dir.path()).canonicalPath()).filePath("test.h264");
        up.offerFile(f.fileName());
        QTRY_COMPARE(down.fileState(), SessionData::Offered);
        down.acceptFile(dst);
        QTRY_COMPARE(down.fileState(), SessionData::NoFile);
        QFile result(dst);
        QVERIFY(result.open(QIODevice::ReadOnly));
        QVERIFY(f.seek(0));
        QCOMPARE(result.readAll(), f.readAll());
        if (!relay) {
            // 注入一次链路丢失，验证恢复重新协商、仍然等待人确认及无旧输入重放。
            const auto old = a.desktop.route().sessionId;
            client.transport_->finish(true);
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
        QVERIFY(b.store.forget(first, error));
        QTRY_COMPARE(a.desktop.state(), DesktopSession::Idle);
        QVERIFY(host.peerId(first).isEmpty());
        client.disable();
        QVERIFY(!client.online());
        QVERIFY(a.store.peers().contains(second));
        hub.closeWriteChannel();
        QVERIFY(hub.waitForFinished(5000));
    }
};
} // namespace wwmm
QTEST_MAIN(wwmm::InternetTest)
#include "internet_test.moc"
