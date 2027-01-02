#pragma once
#include "pairing.h"
#include "settings_dialog.h"
#include <QPointer>
#include <QTimer>
#include <QWidget>
#include <optional>

class QAction;
class QCheckBox;
class QComboBox;
class QDialog;
class QFrame;
class QHBoxLayout;
class QHideEvent;
class QLabel;
class QLineEdit;
class QMenu;
class QMenuBar;
class QProgressBar;
class QPushButton;
class QResizeEvent;
class QVBoxLayout;

namespace wwmm
{
QWidget *createDevicesPage(LanProbe &probe, DeviceStore &store, QMenuBar *appMenuBar = nullptr);
void showAboutDialog(QWidget *parent);
class DesktopControls;
class DesktopSession;
class InternetAccess;
class DeviceList;
class AccountButton;

class DevicesPanel final : public QWidget
{
    Q_OBJECT
  public:
    DevicesPanel(LanProbe &, Discovery &, Pairing &, DeviceStore &, QWidget *parent = nullptr);
    ~DevicesPanel() override;
    DesktopSession &desktopSession() const { return *desktop_; }
    QList<DesktopSession *> activeViewerSessions() const;
    bool allSessionsIdle() const;
    QMenu *settingsMenu() const { return settingsMenu_; }
    QMenu *aboutMenu() const { return aboutMenu_; }
    void openLastDevice();
    // 打开独立设置中心并切换到指定分类；重复调用复用同一窗口。
    void openSettingsCenter(SettingsSection section = SettingsSection::General);
    void openDiagnosticsWindow();

  signals:
    void sessionsChanged();

  protected:
    void changeEvent(QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

  private:
    friend class SettingsDialog;
    struct ViewerSlot {
        QPointer<DesktopSession> session;
        QPointer<DesktopControls> controls;
    };
    void refreshTheme();
    void refreshList();
    void updateActions();
    void updateOffer();
    void updateLocalEndpoints();
    void updateHeaderLayout();
    void openManualPairDialog();
    void openEditEndpointDialog();
    std::optional<Endpoint> reachableEndpoint(const QByteArray &key) const;
    bool canStartConnection() const;
    DesktopSession *sessionForPeer(const QByteArray &key) const;
    DesktopControls *controlsForSession(const DesktopSession *session) const;
    DesktopSession *acquireOutboundSession();
    void cleanupExtraViewer(DesktopSession *session);
    void stopExtraViewers(const QString &reason = {}, bool interrupt = false);
    void connectSelectedDevice(bool explicitRequest = false);
    void requestDesktop(bool control, bool force = false, const QByteArray &explicitKey = {});
    void promptForceTakeover(const QByteArray &key, const QString &peerName, const QString &holder, bool control);
    void showPreempted(const QString &message);
    void rememberTarget(const QByteArray &key, bool control);
    void tryAutoConnect(bool timerDue = false);
    void showStatus(const QString &message);
    QByteArray selectedKey() const;
    QStringList recent_;
    QString recentSetting_;
    LanProbe &probe_;
    Discovery &discovery_;
    Pairing &pairing_;
    DeviceStore &store_;
    DesktopSession *desktop_;
    DesktopControls *controls_ = nullptr;
    QList<ViewerSlot> extraViewers_;
    InternetAccess *internet_;
    QMenu *settingsMenu_, *aboutMenu_;
    QMenu *pairMenu_ = nullptr;
    DeviceList *list_;
    QFrame *divider_, *pairCodeCard_;
    std::optional<bool> darkTheme_;
    QWidget *toolbar_ = nullptr;
    QHBoxLayout *headerLayout_ = nullptr;
    QVBoxLayout *sessionsLayout_ = nullptr;
    QLabel *empty_, *issue_, *localCode_, *pairCodeDetails_, *status_, *sourceBadge_;
    QLineEdit *code_;
    QComboBox *localEndpoints_;
    QCheckBox *pairAccess_;
    QProgressBar *pairCountdownBar_;
    QPushButton *pairMenuButton_, *settingsMenuButton_, *copyCode_, *copyEndpoint_, *pair_, *closePairCode_;
    AccountButton *accountButton_ = nullptr;
    QAction *view_, *control_, *directAccess_, *editEndpoint_, *repair_, *forget_, *autoConnect_;
    QAction *macKeysAction_ = nullptr;
    QAction *manualPairAction_ = nullptr, *offerAction_ = nullptr;
    QPointer<QDialog> manualPairDialog_;
    QPointer<SettingsDialog> settingsDialog_;
    QTimer refresh_, countdown_, copyFeedback_, endpointCopyFeedback_, autoDial_;
    QString localEndpointSelection_;
    QByteArray actionKey_, repairKey_, pendingPeer_;
    int retryDelayMs_ = 0;
    bool pendingControl_ = false, asleep_ = false;
};
} // namespace wwmm
