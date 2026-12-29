#pragma once
#include "desktop_display.h"
#include "probe_message.h"
#include "video_packets.h"
#include <QByteArray>
#include <QDialog>
#include <QElapsedTimer>
#include <QStringList>
#include <QTimer>
#include <memory>
#include <optional>
class QMenu;
class QVBoxLayout;
class QLabel;
class QPushButton;
class QStackedWidget;
class QScrollBar;
class QTabBar;
class QAction;

namespace wwmm {
QString toggleFullScreenShortcutText(DesktopOS os = localOS());
QString peerViewSettings(const QByteArray &key);

enum class RemoteShortcut { SwitchApp, LockScreen, Search, Overview, ShowDesktop };
enum class StatsCorner { TopLeft, TopRight, BottomLeft, BottomRight };
struct ConnectionStats;
struct CursorShape;
class ControlCenterPopup;
class ElidedLabel;
class FullscreenBall;
class HeaderCapsLockButton;
class HeaderFullScreenButton;
class InputWindow;
class QuickActionsPopup;
class StatsOverlay;

class DesktopViewer final : public QDialog {
    Q_OBJECT
  public:
    explicit DesktopViewer(QWidget *parent = nullptr, bool interactive = false, bool rich = false,
                           const QList<QAction *> &cursorActions = {}, QAction *macKeysAction = nullptr,
                           QAction *physicalKeysAction = nullptr, QAction *naturalScrollAction = nullptr);
    ~DesktopViewer() override;
    quintptr videoView() const;

    InputWindow *inputSurface() const { return surface_; }

    void focusVideo();
    void setPeerName(const QString &name);
    void setPeerIdentity(const QByteArray &key);
    void setPeerOS(DesktopOS os);
    void setLocalCursorVisible(bool visible);
    void setRemoteCursorShape(const CursorShape &shape);
    void clearRemoteCursorShape();
    void setRemoteCapsLock(std::optional<bool> enabled);
    void setStatus(const QString &text, int durationMs = 6000, bool showInFullscreen = false);
    void waitForPicture(const QString &message);
    void pictureShown();
    void setConnectionStats(const ConnectionStats &stats);
    StatsCorner statsCorner() const { return statsCorner_; }
    void setStatsCorner(StatsCorner corner);
    QMenu *sessionMenu() const { return menu_; }
    void insertSessionAction(QAction *action);
    void showQuality(VideoQuality limit, VideoQuality active);
    void showFrameRate(int limit, int active, bool supported = true);
    void showBitrateLimit(int mbps, bool supported);
    void showVideoFormat(wwmm::VideoCodec preferredCodec, wwmm::VideoChroma preferredChroma,
                         wwmm::VideoCodec activeCodec, wwmm::VideoChroma activeChroma,
                         bool supported, bool hevcSupported, bool chroma444Supported);
    void showInterrupted(const QString &message, bool canRetry);
    void showInternetInterrupted(const QString &title, const QString &detail, bool pending, bool cancelled = false);
    void showDesktop(bool rich, bool frameRateControl = false);
    void showSound(bool local, bool peer);
    void setDisplays(const QList<DesktopDisplay> &list, quint64 selected);
    void addTools(QWidget *tools);
    void allowFileDrops(bool allow);
  signals:
    void switchRequested();
    void remoteShortcutRequested(wwmm::RemoteShortcut shortcut);
    void capsLockToggleRequested();
    void displayRequested(quint64 id);
    void qualityRequested(wwmm::VideoQuality quality);
    void frameRateRequested(int fps);
    void bitrateLimitRequested(int mbps);
    void videoFormatRequested(wwmm::VideoCodec codec, wwmm::VideoChroma chroma);
    void soundRequested(bool enable);
    void fileDropped(const QString &path);
    void filesDropped(const QStringList &paths);
    void reconnectRequested();
    void cancelRecoveryRequested();
    void viewportChanged();

  protected:
    bool event(QEvent *event) override;
    bool eventFilter(QObject *object, QEvent *event) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dropEvent(QDropEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void moveEvent(QMoveEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void changeEvent(QEvent *event) override;

  private:
    struct RemoteCursorCache;
    void updateViewport();
    void applyViewport();
    void captureWindowedGeometry();
    void saveViewState();
    void setViewerFullScreen(bool fullscreen);
    void finishFullScreenTransition();
    void toggleFullScreen();
    void updateFullscreenButton();
    bool viewerIsActive() const;
    void updateFullscreenBall();
    void requestDisplay(quint64 id);
    void cycleDisplay(int step);
    void openControlCenter(QWidget *anchor);
    void updateQualityResolution();
    void updateTheme();
    void updateTabIcons();
    void updateStatus();
    void updateSessionTime();
    void updateNetworkSignal(const ConnectionStats &stats);
    void updateNetworkIcon();
    void updateStatsOverlay();

    InputWindow *surface_;
    std::unique_ptr<RemoteCursorCache> remoteCursors_;
    bool localCursorVisible_ = true;
    QWidget *video_;
    QWidget *picturePage_;
    QScrollBar *horizontal_, *vertical_;
    QStackedWidget *pages_;
    QLabel *interrupted_, *routeBadge_, *recoveryTitle_, *recoveryDetail_, *recoveryIcon_;
    QWidget *recoveryCard_;
    QPushButton *recoveryRetry_, *recoveryCancel_;
    QPushButton *retry_;
    QWidget *header_ = nullptr;
    QPushButton *quickActions_ = nullptr, *controlCenter_ = nullptr;
    HeaderCapsLockButton *capsLockButton_ = nullptr;
    HeaderFullScreenButton *headerFullScreen_ = nullptr;
    FullscreenBall *fullscreenBall_ = nullptr;
    QuickActionsPopup *quickActionsPopup_ = nullptr;
    ControlCenterPopup *popup_ = nullptr;
    ElidedLabel *peerLabel_, *sessionTime_, *status_;
    QTabBar *displayTabs_;
    QLabel *shield_, *networkSignal_;
    StatsOverlay *statsOverlay_;
    QMenu *menu_, *displays_, *quality_, *frameRate_, *videoFormat_;
    QAction *fit_, *original_, *fullScreen_, *fullscreenBallAction_, *sound_, *collaboration_, *monitoring_, *stats_;
    QMenu *shortcuts_ = nullptr;
    QList<DesktopDisplay> displayList_;
    QSize frameSize_;
    int selectedTab_ = 0, signalBars_ = -1;
    DesktopOS peerOS_ = localOS();
    StatsCorner statsCorner_ = StatsCorner::TopLeft;
    std::optional<bool> darkTheme_;
    std::optional<double> lastJitterMs_, lastLossPercent_;
    QByteArray peerKey_, windowedGeometry_;
    bool restoreFullScreen_ = false, windowedGeometryLocked_ = false;
    bool waitingForCocoaFullScreenExit_ = false;
    QString peerName_, waitingMessage_, notice_, preedit_;
    QElapsedTimer sessionClock_;
    QTimer sessionTimer_, noticeTimer_;
    QVBoxLayout *column_;
};
} // namespace wwmm
