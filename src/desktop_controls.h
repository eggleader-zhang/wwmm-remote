#pragma once
#include "desktop_session.h"
#include "native_desktop.h"
#include "native_input.h"
#include "native_audio.h"
#include <QPointer>
#include <QTimer>
#include <QWidget>
#include <functional>
#include <optional>
class QLabel;
class QCheckBox;
class QAction;
class QMenu;
class QPushButton;
class QVariant;
class QHBoxLayout;
class QVBoxLayout;

namespace wwmm {
class DesktopViewer;
#ifdef Q_OS_WIN
class ConsoleBridge;
class HeadlessWorkspace;
#endif
class HostPrivacyBar;
class ShareSleepGuard;
class TransferBar;
class VirtualDisplayController;
enum class RemoteShortcut;

QList<InputEvent> remoteShortcutEvents(RemoteShortcut shortcut, DesktopOS target);
bool applyRemoteInput(HostInput &input, InputSink &sink, const InputEvent &event, bool windowsTaskView);

class DesktopControls final : public QWidget {
  public:
    struct AccessPasswordResult {
        QString secret;
        bool remember = false;
    };
    using AccessPasswordPrompt = std::function<std::optional<AccessPasswordResult>(
        const QByteArray &peerKey, const QString &peerName, const QString &mode,
        bool retryAfterError, QWidget *parent)>;
    struct SharedActions {
        QAction *localCursor = nullptr;
        QAction *remoteCursor = nullptr;
        QAction *dynamicCursor = nullptr;
        QAction *physicalKeys = nullptr;
        QAction *naturalScroll = nullptr;
        QAction *macKeys = nullptr;
    };
    DesktopControls(DesktopSession &session, Discovery &discovery, QMenu *settings, QWidget *parent,
                    QAction *macKeysAction = nullptr);
    DesktopControls(DesktopSession &session, Discovery &discovery, const SharedActions &actions, QWidget *parent);
    ~DesktopControls() override;
    SharedActions sharedActions() const;
    DesktopViewer *viewer() const;
    void focusViewer();
    void setAccessPasswordPrompt(AccessPasswordPrompt prompt) { passwordPrompt_ = std::move(prompt); }

  protected:
    void changeEvent(QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;

  private:
    friend struct DesktopTransportTest;
    struct Callbacks;
    void init();
    void updateState();
    void refreshTheme();
    void refreshRequestStyle();
    void handleAccessPasswordRequired(const QByteArray &peerKey, const QString &peerName,
                                      const QString &mode, bool retryAfterError);
    void loadPeerInitialPreferences();
    void loadPeerMediaPreferences();
    void applyPendingPeerQuality();
    void savePeerPreference(const QString &name, const QVariant &value);
    void updateCursorAction();
    bool dynamicCursorActive() const;
    void updateCursorPolling(bool reset = false);
    void refreshCursorShape();
    void updateConnectionStats();
    bool startVirtualDisplay();
    void updateHostDisplays();
    void startCapture();
    void openViewer();
    void showMacKeyboardHint();
    void sendRemoteShortcut(RemoteShortcut shortcut);
    void switchDisplay(bool formatOnly);
    void startPlayer(decltype(&playDesktop) createPlayer = playDesktop);
    void checkPresentation(qint64 stalledMs);
    void retireMedia(bool keepInput = false);
    void updateSound();
    void closeSound();
    void addTransferBar();
    void endMedia(bool keepViewer = false);
    std::optional<NearbyDevice> reconnectPeer() const;
    void updateReconnect();
    void refreshInputFocus();
    void refreshCapsLock(bool force = false);
    DesktopSession &session_;
    Discovery &discovery_;
    QLabel *label_, *internetTitle_, *internetPath_, *internetDetail_;
    QCheckBox *soundCheck_;
    std::shared_ptr<Callbacks> soundCallbacks_;
    std::shared_ptr<AudioStream> audioStream_;
    std::unique_ptr<NativeAudio> audio_;
    QVBoxLayout *column_;
    QHBoxLayout *sessionActions_;
    TransferBar *transfer_ = nullptr;
    QPushButton *yes_, *stop_, *rememberAccess_;
    QPointer<DesktopViewer> viewer_;
    QAction *localCursor_, *remoteCursor_, *dynamicCursor_, *physicalKeys_, *naturalScroll_, *macKeysAction_;
    std::unique_ptr<HostPrivacyBar> privacyBar_;
    std::unique_ptr<VirtualDisplayController> virtualDisplay_;
    std::unique_ptr<ShareSleepGuard> sleepGuard_;
    std::shared_ptr<Callbacks> callbacks_;
    std::unique_ptr<DesktopCapture> capture_;
    std::unique_ptr<DesktopPlayer> player_;
    std::unique_ptr<InputSink> inputSink_;
    std::unique_ptr<HostInput> input_;
    QTimer *focusTimer_;
    QTimer settleMotion_, topology_, frameTimer_, cursorTimer_, virtualDisplayWait_;
    QTimer lidPoll_;
#ifdef Q_OS_MACOS
    QTimer displayWakeWait_, macVirtualDisplayRetry_;
    int displayWakeWaitAttempts_ = 0, macVirtualDisplayRetries_ = 0;
#endif
#ifdef Q_OS_WIN
    QTimer sessionPoll_;
    std::unique_ptr<ConsoleBridge> console_;
    std::unique_ptr<HeadlessWorkspace> headlessWorkspace_;
    QString beforeLockScreen_;
    bool retainHeadless_ = false, retriedAttach_ = false;
#endif
    std::optional<bool> lastLidClosed_;
    int virtualDisplayWaitAttempts_ = 0;
    bool virtualDisplayAttempted_ = false;
    QString virtualDisplayError_;
    std::optional<QString> captureError_;
    int captureFailures_ = 0;
    QElapsedTimer lastPolish_, frameClock_, lastCursorPoll_;
    quint64 cursorToken_ = 0;
    std::optional<CursorShape> lastCursorShape_, viewerCursorShape_;
    int presentedFps_ = 0;
    VideoQuality playerQuality_ = VideoQuality::FullHD;
    VideoCodec playerCodec_ = VideoCodec::H264;
    VideoChroma playerChroma_ = VideoChroma::YUV420;
    bool dragging_ = false, viewerHasPicture_ = false, macHintShown_ = false;
    std::optional<InputFocus> lastFocus_;
    std::optional<bool> lastCapsLock_;
    std::optional<VideoQuality> pendingPeerQuality_;
    std::optional<int> pendingPeerFrameRate_;
    bool focusPending_ = false;
    bool secondary_ = false;
    AccessPasswordPrompt passwordPrompt_;
    QByteArray autoTriedKey_;
    QString autoTriedMode_;
    bool autoTried_ = false;
    std::optional<bool> darkTheme_;
};
} // namespace wwmm
