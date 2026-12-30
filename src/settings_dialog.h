#pragma once
#include <QDialog>
#include <QString>
#include <optional>

class QAction;
class QCheckBox;
class QComboBox;
class QEvent;
class QFrame;
class QLabel;
class QLineEdit;
class QMenu;
class QPushButton;
class QScrollArea;
class QStackedWidget;
class QTimer;
class QVBoxLayout;
class QWidget;

namespace wwmm {
class DevicesPanel;
class SegmentedControl;
class NavRowButton;

// 设置中心左侧导航的 5 个分类，与 Unified UX v3.4 原型保持一致。
enum class SettingsSection { General, Account, Display, Permissions, About };

class SettingsDialog final : public QDialog {
    Q_OBJECT
public:
    explicit SettingsDialog(DevicesPanel &panel);
    void selectSection(SettingsSection section);
    SettingsSection currentSection() const { return section_; }

protected:
    bool event(QEvent *event) override;
    void changeEvent(QEvent *event) override;
    void showEvent(QShowEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    QWidget *buildGeneralPage();
    QWidget *buildAccountPage();
    QWidget *buildDisplayPage();
    QWidget *buildPermissionsPage();
    QWidget *buildAboutPage();
    QWidget *wrapPage(const QString &name, QVBoxLayout **content);
    QFrame *makeCard(QWidget *parent, const QString &title = {});
    QMenu *settingsMenu() const;
    QMenu *virtualDisplayMenu() const;
    QAction *findAction(const QString &name) const;

    void refreshTheme();
    void syncGeneral();
    void syncAccount();
    void syncDisplay();
    void syncVirtualDisplay();
    void rebuildKeyboardPreferences();
    void syncPermissions();
    void updateLanAddresses();
    void refreshAboutCopyFeedback();

    DevicesPanel &panel_;
    std::optional<bool> darkTheme_;
    SettingsSection section_ = SettingsSection::General;
    QWidget *client_ = nullptr;
    QWidget *navSidebar_ = nullptr;
    QMenu *settingsMenuFilter_ = nullptr;
    QMenu *virtualDisplayMenuFilter_ = nullptr;
    QStackedWidget *pages_ = nullptr;
    QPushButton *navButtons_[5]{};
    QWidget *pageWidgets_[5]{};
    QScrollArea *pageScrolls_[5]{};

    // 常规与网络
    class ToggleSwitch *autoStartSwitch_ = nullptr;
    class ToggleSwitch *autoConnectSwitch_ = nullptr;
    class ToggleSwitch *autoClipboardSwitch_ = nullptr;
    class ToggleSwitch *lanDiscoverySwitch_ = nullptr;
    class ToggleSwitch *privateRoutedSwitch_ = nullptr;
    bool syncing_ = false;

    // 账号与远程访问
    QWidget *accountLoggedOutCard_ = nullptr;
    QPushButton *loginPromptButton_ = nullptr;
    QWidget *accountLoggedInHost_ = nullptr;
    QLabel *accountAvatar_ = nullptr;
    QLabel *accountNickname_ = nullptr;
    QLabel *accountEmail_ = nullptr;
    QLabel *accountOnlineBadge_ = nullptr;
    QLabel *accountDevicesCount_ = nullptr;
    ToggleSwitch *accountAllowControlSwitch_ = nullptr;
    SegmentedControl *accessModeSegments_ = nullptr;
    QPushButton *accessPasswordButton_ = nullptr;
    QWidget *oneTimePanel_ = nullptr;
    QLabel *oneTimeCodeLabel_ = nullptr;
    QLabel *oneTimeCountdownLabel_ = nullptr;
    QPushButton *copyOneTimeButton_ = nullptr;
    QPushButton *refreshOneTimeButton_ = nullptr;
    QTimer *oneTimeTimer_ = nullptr;
    QTimer *copyOneTimeFeedback_ = nullptr;
    SegmentedControl *routeSegments_ = nullptr;
    NavRowButton *directPortRow_ = nullptr;
    QFrame *accountDangerCard_ = nullptr;
    QLabel *accountDangerTitle_ = nullptr;
    QLabel *accountDangerNote_ = nullptr;
    QPushButton *deleteAccountButton_ = nullptr;

    // 显示与控制
    QLabel *virtualDisplayStatusBadge_ = nullptr;
    QLabel *virtualDisplayStatusDetail_ = nullptr;
    SegmentedControl *virtualDisplayModes_ = nullptr;
    QComboBox *virtualDisplayResolution_ = nullptr;
    ToggleSwitch *virtualDisplayHiDPISwitch_ = nullptr;
    QLabel *virtualDisplayHiDPIHint_ = nullptr;
    ToggleSwitch *clamshellSwitch_ = nullptr;
    QWidget *keyboardPrefsHost_ = nullptr;

    // 权限与诊断
    QLabel *permissionBadges_[3]{};
    QLabel *permissionDetails_[3]{};
    QComboBox *lanAddresses_ = nullptr;
    QPushButton *lanCopyButton_ = nullptr;
    QLabel *lanLocalStatus_ = nullptr;
    QLineEdit *lanPeerAddress_ = nullptr;
    QPushButton *lanCheckButton_ = nullptr;
    QLabel *lanStatus_ = nullptr;

    // 关于与更新
    QLabel *aboutVersion_ = nullptr;
    QLabel *aboutArchitecture_ = nullptr;
    QLabel *aboutOperatingSystem_ = nullptr;
    QLabel *aboutLicense_ = nullptr;
    QPushButton *aboutCopyButton_ = nullptr;
    QTimer *aboutCopyFeedback_ = nullptr;
    QString aboutDetails_;
};
} // namespace wwmm
