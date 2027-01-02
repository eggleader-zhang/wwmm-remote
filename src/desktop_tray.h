#pragma once
#include <QMenu>
#include <QSystemTrayIcon>

class QWidget;
#ifdef Q_OS_MACOS
class QWindow;
#endif

namespace wwmm {
class DesktopSession;
class DesktopUpdate;

bool hasVisibleAppWindow();
bool shouldShowDevicesOnActivate();
bool shouldAllowQuitShortcut(const QWidget *activeWindow);
#ifdef Q_OS_MACOS
void setMacDockVisible(bool visible);
void setMacNonActivatingPanel(QWindow *window);
bool isMacNonActivatingPanel(QWindow *window);
#endif
void showDevicesWindow(QWidget &window);
void openDevicesWindow(QWidget &window);

class DesktopTray final : public QObject {
  public:
    explicit DesktopTray(QWidget &window);
    void watch(DesktopSession &session);
    DesktopUpdate *updater() const { return update_; }

  private:
    QWidget &window_;
    QMenu menu_;
    QSystemTrayIcon icon_;
    QAction *stop_;
    DesktopUpdate *update_;
};
} // namespace wwmm
