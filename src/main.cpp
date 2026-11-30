#include "devices_panel.h"
#include "desktop_tray.h"
#include "release_version.h"
#include <QJsonObject>
#include <QJsonDocument>
#include <QFile>
#include <QSysInfo>
#ifdef Q_OS_WIN
#include <windows.h>
#endif
#include <QApplication>
#include <QCryptographicHash>
#include <QDebug>
#include <QDir>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLockFile>
#include <QMessageBox>
#include <QSettings>
#include <QStandardPaths>
#include <QThread>
#ifdef Q_OS_MACOS
#include <QAction>
#include <QMenu>
#include <QMenuBar>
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
    QApplication app(argc, argv);
    app.setOrganizationName(QStringLiteral("WWMM"));
    app.setOrganizationDomain(QStringLiteral("wwmm.dev"));
    app.setApplicationName(QStringLiteral("WWMM Remote"));
    app.setApplicationVersion(QStringLiteral(WWMM_VERSION_STRING));
    if (app.arguments().contains("--installation-info")) {
        QFile out;
        if (!out.open(stdout, QIODevice::WriteOnly) || QIcon(":/icons/wwmm.png").pixmap(32).isNull()) return 1;
        out.write(QJsonDocument(QJsonObject{{"Product","dev.wwmm.remote"},{"Version",WWMM_VERSION_STRING},
            {"Build",WWMM_BUILD_NUMBER},{"CPU",QSysInfo::buildCpuArchitecture()}}).toJson(QJsonDocument::Compact));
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
            // The first launch may still be between acquiring the lock and starting its listener.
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
            QMessageBox::warning(nullptr, app.applicationName(),
                                 QObject::tr("无法打开设备窗口。可从菜单栏或系统托盘打开已运行的应用。"));
        return 1;
    }
    QLocalServer launcher;
#ifdef Q_OS_WIN
    // The per-user installer detects this mutex and asks for a graceful tray exit.
    const auto runningMutex = CreateMutexW(nullptr, FALSE, L"Local\\WWMMRemote-Desktop");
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
            QMessageBox::warning(nullptr, app.applicationName(), launcher.errorString());
        return 1;
    }
    QSettings settings;
    wwmm::LanProbe probe;
    probe.setReceiving(settings.value(QStringLiteral("diagnostics/receive"), true).toBool());
    wwmm::DeviceStore store(directory, wwmm::systemVault(directory));
    std::unique_ptr<QWidget> window(wwmm::createDevicesPage(probe, store));
    window->setWindowTitle(QStringLiteral("WWMM Remote"));
    window->resize(500, 340);
#ifdef Q_OS_MACOS
    QMenuBar appMenu;
    auto *applicationMenu = new QMenu(app.applicationName(), &appMenu);
    auto *aboutRole = applicationMenu->addAction(QObject::tr("关于 WWMM Remote"));
    aboutRole->setMenuRole(QAction::AboutRole);
    QObject::connect(aboutRole, &QAction::triggered, window.get(), [owner = window.get()] {
        wwmm::showAboutDialog(owner);
    });
    // 禁用原生退出项，防止远控时误按 Command-Q 退出应用。
    auto *quitRole = applicationMenu->addAction(QObject::tr("退出"));
    quitRole->setMenuRole(QAction::QuitRole);
    quitRole->setEnabled(false);
    appMenu.addMenu(applicationMenu);
#endif
    QObject::connect(&launcher, &QLocalServer::newConnection, window.get(), [&] {
        while (auto *socket = launcher.nextPendingConnection())
            socket->deleteLater();
        wwmm::openDevicesWindow(*window);
    });
    QObject::connect(&probe, &wwmm::LanProbe::receivingChanged, &app, [&](bool enabled) {
        settings.setValue(QStringLiteral("diagnostics/receive"), enabled);
    });
    if (!startInBackground)
        window->show();
#ifdef Q_OS_MACOS
    // 响应应用激活和程序坞重开，后台启动时也可打开设备窗口。
    QObject::connect(&app, &QGuiApplication::applicationStateChanged, window.get(),
                     [devices = window.get()](Qt::ApplicationState state) {
        if (state != Qt::ApplicationActive || QApplication::activeModalWidget())
            return;
        for (const auto *widget : QApplication::topLevelWidgets()) {
            if (!widget->isVisible() || widget->testAttribute(Qt::WA_DontShowOnScreen))
                continue;
            switch (widget->windowType()) {
            case Qt::Window:
            case Qt::Dialog:
            case Qt::Sheet:
            case Qt::Drawer:
                return;
            default:
                break;
            }
        }
        wwmm::showDevicesWindow(*devices);
    });
#endif
    return app.exec();
}
