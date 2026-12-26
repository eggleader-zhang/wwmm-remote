#pragma once
#include "pairing.h"
#include <QPointer>
#include <QTimer>
#include <QWidget>
#include <optional>

class QAction;
class QCheckBox;
class QComboBox;
class QDialog;
class QFrame;
class QHideEvent;
class QLabel;
class QLineEdit;
class QMenu;
class QMenuBar;
class QProgressBar;
class QPushButton;

namespace wwmm
{
QWidget *createDevicesPage(LanProbe &probe, DeviceStore &store, QMenuBar *appMenuBar = nullptr);
void showAboutDialog(QWidget *parent);
class DesktopSession;
class InternetAccess;
class DeviceList;
class AccountButton;

class DevicesPanel final : public QWidget
{
    Q_OBJECT
  public:
    DevicesPanel(LanProbe &, Discovery &, Pairing &, DeviceStore &, QWidget *parent = nullptr);
    DesktopSession &desktopSession() const { return *desktop_; }
    QMenu *settingsMenu() const { return settingsMenu_; }
    QMenu *aboutMenu() const { return aboutMenu_; }
    void openLastDevice();

  protected:
    void changeEvent(QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void hideEvent(QHideEvent *event) override;

  private:
    void refreshTheme();
    void refreshList();
    void updateActions();
    void updateOffer();
    void updateLocalEndpoints();
    void openManualPairDialog();
    void openEditEndpointDialog();
    std::optional<Endpoint> reachableEndpoint(const QByteArray &key) const;
    bool canStartConnection() const;
    void connectSelectedDevice(bool explicitRequest = false);
    void requestDesktop(bool control);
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
    InternetAccess *internet_;
    QMenu *settingsMenu_, *aboutMenu_;
    DeviceList *list_;
    QFrame *divider_, *pairCodeCard_;
    std::optional<bool> darkTheme_;
    QLabel *empty_, *issue_, *localCode_, *pairCodeDetails_, *status_;
    QLineEdit *code_;
    QComboBox *localEndpoints_;
    QCheckBox *pairAccess_;
    QProgressBar *pairCountdownBar_;
    QPushButton *offer_, *copyCode_, *copyEndpoint_, *pair_;
    AccountButton *accountButton_ = nullptr;
    QAction *view_, *control_, *directAccess_, *editEndpoint_, *repair_, *forget_, *autoConnect_;
    QAction *manualPairAction_ = nullptr;
    QPointer<QDialog> manualPairDialog_;
    QTimer refresh_, countdown_, copyFeedback_, endpointCopyFeedback_, autoDial_;
    QString localEndpointSelection_;
    QByteArray actionKey_, repairKey_, pendingPeer_;
    int retryDelayMs_ = 0;
    bool pendingControl_ = false, asleep_ = false;
};
} // namespace wwmm
