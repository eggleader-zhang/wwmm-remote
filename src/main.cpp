#include "devices_panel.h"
#include "desktop_tray.h"
#include "dialog_kit.h"
#include "release_version.h"
#include "windows_portable.h"
#include <QJsonObject>
#include <QJsonDocument>
#include <QFile>
#include <QSysInfo>
#include <QApplication>
#include <QCryptographicHash>
#include <QDebug>
#include <QDir>
#include <QIcon>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLockFile>
#include <QSettings>
#include <QStandardPaths>
#include <QThread>
#ifdef Q_OS_MACOS
#include <QAction>
#include <QKeySequence>
#include <QMenu>
#include <QMenuBar>
#endif
#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <shobjidl.h>
#endif
#include <cstring>
#include <memory>

int main(int argc, char **argv)
{
    bool startInBackground = false;
    for (int i = 1; argv && i < argc; ++i) {
        if (argv[i] && std::strcmp(argv[i], "--background") == 0) {
            startInBackground = true;
            break;
        }
    }
#ifdef Q_OS_MACOS
    if (startInBackground) {
        // Cocoa 平台插件在 QApplication 构造期间读取此环境变量，必须提前设置。
        qputenv("QT_MAC_DISABLE_FOREGROUND_APPLICATION_TRANSFORM", "1");
    }
#endif
#ifdef Q_OS_WIN
    // 让各个独立窗口使用同一个任务栏分组标识。
    if (FAILED(SetCurrentProcessExplicitAppUserModelID(L"dev.wwmm.remote")))
        qWarning("无法设置 WWMM Remote 的 Windows 应用标识。");
#endif
    QApplication app(argc, argv);
    // 分开 QSettings、设备身份、更新缓存及单实例锁，应用显示名称保持一致。
    const auto &portable = wwmm::portableLauncher();
    app.setOrganizationName(portable ? QStringLiteral("WWMM Portable") : QStringLiteral("WWMM"));
    app.setOrganizationDomain(QStringLiteral("wwmm.dev"));
    app.setApplicationName(QStringLiteral("WWMM Remote"));
    app.setApplicationVersion(QStringLiteral(WWMM_VERSION_STRING));
    if (app.arguments().contains("--installation-info")) {
        QFile out;
        if (!out.open(stdout, QIODevice::WriteOnly) || QIcon(":/icons/wwmm.png").pixmap(32).isNull()) return 1;
        out.write(QJsonDocument(QJsonObject{{"Product","dev.wwmm.remote"},{"Version",WWMM_VERSION_STRING},
            {"Build",WWMM_BUILD_NUMBER},{"Portable",bool(portable)},{"CPU",QSysInfo::buildCpuArchitecture()}}).toJson(QJsonDocument::Compact));
        return out.flush() ? 0 : 1;
    }
    const auto directory = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    const auto socketName = QStringLiteral("wwmm-remote-") + QString::fromLatin1(
        QCryptographicHash::hash(directory.toUtf8(), QCryptographicHash::Sha256).toHex().left(24));
    QLockFile instanceLock(QDir::temp().filePath(socketName + ".lock"));
    instanceLock.setStaleLockTime(0);
    if (!instanceLock.tryLock()) {
        if (instanceLock.error() == QLockFile::LockFailedError) {
            if (startInBackground)
                return 0;
            // 首个实例可能已取得锁，但尚未开始监听。
            for (int attempt = 0; attempt < 12; ++attempt) {
                QLocalSocket existing;
                existing.connectToServer(socketName);
                if (existing.waitForConnected(100))
                    return 0;
                QThread::msleep(50);
            }
        }
        if (startInBackground)
            qWarning() << QObject::tr("无法获取 WWMM Remote 实例锁。") << instanceLock.error();
        else
            wwmm::MessageDialog::warning(nullptr, app.applicationName(),
                                         QObject::tr("无法打开控制中心。可从菜单栏或系统托盘打开已运行的应用。"));
        return 1;
    }
    QLocalServer launcher;
#ifdef Q_OS_WIN
    // 用户级安装程序通过此互斥量检测运行状态，并请求应用正常退出。
    const auto runningMutex = CreateMutexW(nullptr, FALSE, portable ? L"Local\\WWMMRemote-Portable"
                                                                : L"Local\\WWMMRemote-Desktop");
    QObject::connect(&app, &QCoreApplication::aboutToQuit, &app, [runningMutex] {
        if (runningMutex) CloseHandle(runningMutex);
    });
#endif
    launcher.setSocketOptions(QLocalServer::UserAccessOption);
    QLocalServer::removeServer(socketName);
    if (!launcher.listen(socketName)) {
        if (startInBackground)
            qWarning().noquote() << launcher.errorString();
        else
            wwmm::MessageDialog::warning(nullptr, app.applicationName(), launcher.errorString());
        return 1;
    }
    QSettings settings;
    wwmm::LanProbe probe;
    const auto privateRoutedSetting = QStringLiteral("network/allowPrivateRouted");
    if (settings.value(privateRoutedSetting, false).toBool())
        probe.setScope(wwmm::NetworkScope::PrivateRouted);
    QObject::connect(&probe, &wwmm::LanProbe::scopeChanged, &app,
                     [&settings, privateRoutedSetting](wwmm::NetworkScope scope) {
        settings.setValue(privateRoutedSetting, scope == wwmm::NetworkScope::PrivateRouted);
    });
    probe.setReceiving(settings.value(QStringLiteral("diagnostics/receive"), true).toBool());
    wwmm::DeviceStore store(directory, wwmm::systemVault(directory));
#ifdef Q_OS_MACOS
    QMenuBar appMenu;
    appMenu.setNativeMenuBar(true);
    auto *applicationMenu = appMenu.addMenu(app.applicationName());
    auto *controlCenter = applicationMenu->addAction(QObject::tr("控制中心"));
    controlCenter->setMenuRole(QAction::ApplicationSpecificRole);
    auto *preferences = applicationMenu->addAction(QObject::tr("设置…"));
    preferences->setMenuRole(QAction::PreferencesRole);
    preferences->setShortcut(QKeySequence::Preferences);
    auto *aboutRole = applicationMenu->addAction(QObject::tr("关于 WWMM Remote"));
    aboutRole->setMenuRole(QAction::AboutRole);
    auto *quitRole = applicationMenu->addAction(QObject::tr("退出"));
    quitRole->setMenuRole(QAction::QuitRole);
    QObject::connect(quitRole, &QAction::triggered, &app, &QCoreApplication::quit);
    const auto updateQuitRole = [quitRole] {
        const bool allow = wwmm::shouldAllowQuitShortcut(QApplication::activeWindow());
        if (allow != quitRole->isEnabled())
            quitRole->setEnabled(allow);
    };
    QObject::connect(&app, &QApplication::focusWindowChanged, quitRole, updateQuitRole);
    QObject::connect(&app, &QGuiApplication::applicationStateChanged, quitRole, updateQuitRole);
    updateQuitRole();
    std::unique_ptr<QWidget> window(wwmm::createDevicesPage(probe, store, &appMenu));
    QObject::connect(controlCenter, &QAction::triggered, window.get(), [owner = window.get()] {
        wwmm::openDevicesWindow(*owner);
    });
    QObject::connect(aboutRole, &QAction::triggered, window.get(), [owner = window.get()] {
        wwmm::showAboutDialog(owner);
    });
    QObject::connect(preferences, &QAction::triggered, window.get(), [owner = window.get()] {
        wwmm::showDevicesWindow(*owner);
        if (auto *panel = owner->findChild<wwmm::DevicesPanel *>())
            panel->openSettingsCenter();
    });
#else
    std::unique_ptr<QWidget> window(wwmm::createDevicesPage(probe, store));
#endif
    window->setWindowTitle(QObject::tr("控制中心"));
    window->setMinimumSize(420, 260);
    window->resize(560, 380);
    QObject::connect(&launcher, &QLocalServer::newConnection, window.get(), [&] {
        while (auto *socket = launcher.nextPendingConnection())
            socket->deleteLater();
        wwmm::openDevicesWindow(*window);
    });
    QObject::connect(&probe, &wwmm::LanProbe::receivingChanged, &app, [&](bool enabled) {
        settings.setValue(QStringLiteral("diagnostics/receive"), enabled);
    });
    if (!startInBackground)
        wwmm::showDevicesWindow(*window);
#ifdef Q_OS_MACOS
    // 当应用没有可见窗口时，程序坞重新激活应用可打开控制中心。
    QObject::connect(&app, &QGuiApplication::applicationStateChanged, window.get(),
                     [devices = window.get()](Qt::ApplicationState state) {
        if (state != Qt::ApplicationActive || !wwmm::shouldShowDevicesOnActivate())
            return;
        wwmm::showDevicesWindow(*devices);
    });
#endif
    return app.exec();
}
