#include "desktop_tray.h"
#include "auto_start.h"
#include "desktop_session.h"
#include "desktop_update.h"
#include "desktop_viewer.h"
#include "devices_panel.h"
#include "dialog_kit.h"
#include "release_version.h"
#include <QAction>
#include <QApplication>
#include <QCursor>
#include <QSignalBlocker>
#include <QSysInfo>
#ifdef Q_OS_MACOS
#include <QEvent>
#include <QTimer>
#endif

namespace wwmm {
namespace {
QString idleToolTip()
{
    return QStringLiteral("%1 v%2").arg(qApp->applicationName(), QStringLiteral(WWMM_VERSION_STRING));
}

#ifdef Q_OS_MACOS
class MacDockPolicy final : public QObject {
  public:
    explicit MacDockPolicy(QObject *parent) : QObject(parent)
    {
        // 合并同一轮窗口事件，避免切换窗口时程序坞图标闪烁。
        syncTimer_.setSingleShot(true);
        syncTimer_.setInterval(0);
        connect(&syncTimer_, &QTimer::timeout, this, [] { setMacDockVisible(hasVisibleAppWindow()); });
        qApp->installEventFilter(this);
        syncTimer_.start();
    }

  protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (syncTimer_.isActive())
            return false;
        switch (event->type()) {
        case QEvent::Show:
        case QEvent::Hide:
        case QEvent::Close:
        case QEvent::DeferredDelete:
            if (const auto *widget = qobject_cast<QWidget *>(watched); widget && widget->isWindow())
                syncTimer_.start();
            break;
        default:
            break;
        }
        return false;
    }

  private:
    QTimer syncTimer_;
};
#endif
}

bool hasVisibleAppWindow()
{
    for (const auto *widget : QApplication::topLevelWidgets()) {
        if (!widget || !widget->isVisible() || widget->testAttribute(Qt::WA_DontShowOnScreen))
            continue;
        switch (widget->windowType()) {
        case Qt::Window:
        case Qt::Dialog:
        case Qt::Sheet:
        case Qt::Drawer:
            return true;
        default:
            break;
        }
    }
    return false;
}

bool shouldShowDevicesOnActivate()
{
    if (QApplication::activeModalWidget() || hasVisibleAppWindow())
        return false;

    const bool mousePressed = QGuiApplication::mouseButtons() != Qt::NoButton;
    for (const auto *widget : QApplication::topLevelWidgets()) {
        if (!widget || !widget->isVisible())
            continue;
        // 操作被控栏等工具窗口时，避免应用激活误弹控制中心。
        if (widget->windowType() == Qt::Tool &&
            widget->windowFlags().testFlag(Qt::WindowDoesNotAcceptFocus) &&
            (widget->property("wwmmToolInteracting").toBool() ||
             (mousePressed && widget->frameGeometry().contains(QCursor::pos()))))
            return false;
    }
    return true;
}

bool shouldAllowQuitShortcut(const QWidget *activeWindow)
{
    return !activeWindow || !qobject_cast<const DesktopViewer *>(activeWindow->window());
}

void showDevicesWindow(QWidget &window)
{
#ifdef Q_OS_MACOS
    setMacDockVisible(true);
#endif
    if (window.isMinimized())
        window.setWindowState(window.windowState() & ~Qt::WindowMinimized);
    window.show();
    window.raise();
    window.activateWindow();
}

void openDevicesWindow(QWidget &window)
{
    showDevicesWindow(window);
    if (auto *panel = window.findChild<DevicesPanel *>())
        panel->openLastDevice();
}

DesktopTray::DesktopTray(QWidget &window) : QObject(&window), window_(window), icon_(this)
{
    qApp->setQuitOnLastWindowClosed(false);
#ifdef Q_OS_MACOS
    // qApp->setWindowIcon() 会触发 [NSApp setApplicationIconImage:]，用 256×256 裸位图覆盖原生 WWMM.icns，
    // 导致启动前后程序坞图标外观和系统圆角底框不一致。
    // 关于窗口和更新弹窗均直接加载 :/icons/wwmm.png，无需设置全局窗口图标。
    QIcon glyph(QStringLiteral(":/icons/menubar.png"));
    glyph.setIsMask(true);
    icon_.setIcon(glyph);
#else
    qApp->setWindowIcon(QIcon(QStringLiteral(":/icons/wwmm.png")));
    icon_.setIcon(qApp->windowIcon());
#endif
    icon_.setToolTip(idleToolTip());
    auto *open = menu_.addAction(tr("控制中心"));
    open->setObjectName("trayOpenControlCenter");
    open->setMenuRole(QAction::NoRole);
    connect(open, &QAction::triggered, this, [this] { openDevicesWindow(window_); });
    auto *autoStart = menu_.addAction(tr("开机自动启动"));
    autoStart->setObjectName("trayAutoStartSetting");
    autoStart->setCheckable(true);
    autoStart->setChecked(isAutoStartEnabled());
    connect(&menu_, &QMenu::aboutToShow, autoStart, [autoStart] {
        const QSignalBlocker block(autoStart);
        autoStart->setChecked(isAutoStartEnabled());
    });
    connect(autoStart, &QAction::triggered, this, [this, autoStart](bool enabled) {
        QString error;
        if (setAutoStartEnabled(enabled, &error))
            return;
        {
            const QSignalBlocker block(autoStart);
            autoStart->setChecked(!enabled);
        }
        MessageDialog::warning(&window_, autoStart->text(), error);
    });
    stop_ = menu_.addAction(tr("停止共享"));
    stop_->setVisible(false);
    menu_.addSeparator();
    auto *version = menu_.addAction(tr("当前版本：v%1 (%2)")
                                    .arg(QStringLiteral(WWMM_VERSION_STRING), QSysInfo::buildCpuArchitecture()));
    version->setObjectName("trayVersionInfo");
    version->setEnabled(false);
    version->setMenuRole(QAction::NoRole);
    update_ = new DesktopUpdate(menu_, window, this);
#ifdef Q_OS_MACOS
    // 菜单栏常驻模式可从状态图标打开同一个关于窗口。
    auto *about = menu_.addAction(tr("关于 WWMM Remote…"));
    about->setObjectName("trayOpenAboutDialog");
    about->setMenuRole(QAction::NoRole);
    connect(about, &QAction::triggered, this, [this] { showAboutDialog(&window_); });
#endif
    auto *quit = menu_.addAction(tr("退出 WWMM Remote"));
    quit->setMenuRole(QAction::NoRole);
    connect(quit, &QAction::triggered, qApp, &QCoreApplication::quit);
    icon_.setContextMenu(&menu_);
    connect(&icon_, &QSystemTrayIcon::messageClicked, open, &QAction::trigger);
#ifdef Q_OS_WIN
    connect(&icon_, &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason reason) {
        if (reason == QSystemTrayIcon::Trigger || reason == QSystemTrayIcon::DoubleClick)
            openDevicesWindow(window_);
    });
#endif
    icon_.show();
#ifdef Q_OS_MACOS
    new MacDockPolicy(this);
#endif
}

void DesktopTray::watch(DesktopSession &session)
{
    update_->watch(session);
    connect(stop_, &QAction::triggered, &session, [&session] { session.stop(); });
    connect(qApp, &QCoreApplication::aboutToQuit, &session, [&session] { session.stop(); });
    connect(&session, &DesktopSession::changed, this, [this, &session] {
        const bool sharing = session.state() == DesktopSession::Sharing;
        stop_->setVisible(sharing);
        if (!sharing) {
            icon_.setToolTip(idleToolTip());
            return;
        }
        const auto name = session.peerName();
        const auto status = (session.interactive() ? tr("%1 正在控制本机") : tr("%1 正在查看本机")).arg(name);
        icon_.setToolTip(status);
        stop_->setText(tr("停止与 %1 共享").arg(QString(name).replace('&', "&&")));
        if (!window_.isVisible() || window_.isMinimized())
            icon_.showMessage(qApp->applicationName(), status, QSystemTrayIcon::Information);
    });
}
} // namespace wwmm
