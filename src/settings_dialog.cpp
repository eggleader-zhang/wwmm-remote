#include "settings_dialog.h"
#include "auto_start.h"
#include "desktop_update.h"
#include "devices_panel.h"
#include "dialog_kit.h"
#include "internet_access.h"
#include "internet_dialogs.h"
#include "lan_address.h"
#include "native_input.h"
#include "probe_message.h"
#include "release_version.h"
#include "transfer_bar.h"
#include "virtual_display.h"
#include "wwmm_theme.h"
#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDateTime>
#include <QEvent>
#include <QFrame>
#include <QGridLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHostAddress>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMetaType>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QStyle>
#include <QStyleHints>
#include <QSysInfo>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>
#include <array>
#include <utility>

namespace wwmm {
namespace {
using Dialog = UnifiedDialog;
using Role = Dialog::ButtonRole;
using Text = Dialog::TextRole;
using Tone = Dialog::Tone;

bool darkPalette(const QPalette &palette)
{
    return qGray(palette.color(QPalette::Window).rgb()) < 128;
}

// 将主题令牌写入局部样式表，确保浅色与深色切换时无需重启窗口。
QString fillThemeTokens(QString text, const UiTheme &theme)
{
    const std::array replacements{
        std::pair{"{{window}}", theme.window}, std::pair{"{{surface}}", theme.surface},
        std::pair{"{{sidebar}}", theme.sidebar}, std::pair{"{{divider}}", theme.divider},
        std::pair{"{{border}}", theme.border}, std::pair{"{{text}}", theme.text},
        std::pair{"{{secondary}}", theme.secondary}, std::pair{"{{muted}}", theme.muted},
        std::pair{"{{disabled}}", theme.disabled}, std::pair{"{{accent}}", theme.accent},
        std::pair{"{{primary}}", theme.primary}, std::pair{"{{selected}}", theme.selected},
        std::pair{"{{ghostHover}}", theme.ghostHover}, std::pair{"{{input}}", theme.surface},
    };
    for (const auto &[token, value] : replacements)
        text.replace(QString::fromLatin1(token), QString::fromLatin1(value));
    return text;
}

QString settingsExtraStyle(const UiTheme &theme)
{
    QString style = QStringLiteral(R"(
        QWidget#settingsCenterRoot { background: {{window}}; }
        QWidget#settingsNavSidebar { background: {{sidebar}}; }
        QFrame#settingsNavDivider { background: {{divider}}; border: none; }
        QPushButton[settingsNavButton="true"] {
            background: transparent; border: none; border-radius: 7px;
            text-align: left; padding: 0 10px; color: {{secondary}};
        }
        QPushButton[settingsNavButton="true"]:hover { background: {{ghostHover}}; color: {{text}}; }
        QPushButton[settingsNavButton="true"]:checked {
            background: {{selected}}; color: {{accent}}; font-weight: 600;
        }
        QScrollArea { background: transparent; border: none; }
        QScrollArea > QWidget > QWidget { background: transparent; }
        QLabel[settingsAvatar="true"] {
            background: {{primary}}; color: white; border-radius: 22px; font-size: 17px; font-weight: 600;
        }
        QLabel[settingsCodeBox="true"] {
            background: {{input}}; color: {{text}}; border: 1px solid {{border}};
            border-radius: 7px; padding: 4px 10px;
        }
        QComboBox[settingsCombo="true"] {
            background: {{input}}; color: {{text}}; border: 1px solid {{border}};
            border-radius: 7px; padding: 0 10px;
        }
        QComboBox[settingsCombo="true"]:focus { border-color: {{accent}}; }
    )");
    return fillThemeTokens(style, theme);
}
} // 匿名命名空间

SettingsDialog::SettingsDialog(DevicesPanel &panel) : QDialog(&panel), panel_(panel)
{
    setObjectName("settingsCenterDialog");
    setWindowFlag(Qt::Window, true);
    setModal(false);
    resize(680, 496);
    setMinimumSize(560, 380);

    client_ = new QWidget(this);
    client_->setObjectName("settingsCenterRoot");
    client_->setAttribute(Qt::WA_StyledBackground, true);
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);
    outer->addWidget(client_);
    auto *root = new QHBoxLayout(client_);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    navSidebar_ = new QWidget(client_);
    navSidebar_->setObjectName("settingsNavSidebar");
    navSidebar_->setFixedWidth(172);
    auto *navLayout = new QVBoxLayout(navSidebar_);
    navLayout->setContentsMargins(12, 14, 12, 14);
    navLayout->setSpacing(4);
    auto *sidebarTitle = Dialog::makeLabel(navSidebar_, tr("设置中心"), Text::Primary);
    sidebarTitle->setObjectName("settingsSidebarTitle");
    auto titleFont = sidebarTitle->font();
    titleFont.setPixelSize(14);
    titleFont.setWeight(QFont::DemiBold);
    sidebarTitle->setFont(titleFont);
    sidebarTitle->setContentsMargins(6, 0, 0, 8);
    navLayout->addWidget(sidebarTitle);

    const std::array<QString, 5> navTexts{tr("常规与网络"), tr("账号与远程访问"), tr("显示与控制"),
                                          tr("权限与诊断"), tr("关于与更新")};
    const std::array<const char *, 5> navNames{"settingsNavGeneral", "settingsNavAccount", "settingsNavDisplay",
                                               "settingsNavPermissions", "settingsNavAbout"};
    auto *navGroup = new QButtonGroup(this);
    navGroup->setExclusive(true);
    for (int i = 0; i < 5; ++i) {
        auto *button = new QPushButton(navTexts[size_t(i)], navSidebar_);
        button->setObjectName(QLatin1StringView(navNames[size_t(i)]));
        button->setAccessibleName(navTexts[size_t(i)]);
        button->setCheckable(true);
        button->setAutoDefault(false);
        button->setCursor(Qt::PointingHandCursor);
        button->setProperty("settingsNavButton", true);
        button->setFixedHeight(34);
        auto font = button->font();
        font.setPixelSize(13);
        button->setFont(font);
        navGroup->addButton(button, i);
        navLayout->addWidget(button);
        navButtons_[i] = button;
        connect(button, &QPushButton::clicked, this, [this, i] { selectSection(SettingsSection(i)); });
    }
    navLayout->addStretch(1);
    root->addWidget(navSidebar_);

    auto *navDivider = new QFrame(this);
    navDivider->setParent(client_);
    navDivider->setObjectName("settingsNavDivider");
    navDivider->setFixedWidth(1);
    root->addWidget(navDivider);

    pages_ = new QStackedWidget(this);
    pages_->setParent(client_);
    pages_->setObjectName("settingsPageStack");
    root->addWidget(pages_, 1);

    const std::array<QWidget *(SettingsDialog::*)(), 5> builders{
        &SettingsDialog::buildGeneralPage, &SettingsDialog::buildAccountPage, &SettingsDialog::buildDisplayPage,
        &SettingsDialog::buildPermissionsPage, &SettingsDialog::buildAboutPage};
    for (int i = 0; i < 5; ++i) {
        QWidget *page = (this->*builders[size_t(i)])();
        pageWidgets_[i] = page;
        pageScrolls_[i] = qobject_cast<QScrollArea *>(page);
        pages_->addWidget(page);
    }
    navButtons_[0]->setChecked(true);

    // 常规与网络页的双向联动。
    if (auto *action = panel_.findChild<QAction *>("autoStartSetting")) {
        connect(action, &QAction::toggled, this, [this](bool checked) {
            if (syncing_ || !autoStartSwitch_)
                return;
            const QSignalBlocker block(autoStartSwitch_);
            autoStartSwitch_->setChecked(checked);
        });
    }
    if (auto *action = panel_.findChild<QAction *>("autoConnectSetting")) {
        connect(action, &QAction::toggled, this, [this](bool) { syncGeneral(); });
    }
    if (auto *action = panel_.findChild<QAction *>("autoClipboardSetting")) {
        connect(action, &QAction::toggled, this, [this](bool) { syncGeneral(); });
    }
    if (auto *action = panel_.findChild<QAction *>("privateRoutedSetting")) {
        connect(action, &QAction::toggled, this, [this](bool) { syncGeneral(); });
    }
    if (auto *action = panel_.findChild<QAction *>("lanDiscoverySetting")) {
        connect(action, &QAction::toggled, this, [this](bool) { syncGeneral(); });
    }
    connect(&panel_.probe_, &LanProbe::receivingChanged, this, [this](bool) { syncGeneral(); });
    connect(&panel_.probe_, &LanProbe::scopeChanged, this, [this](NetworkScope) { syncGeneral(); });

    // 账号与远程访问页实时响应账号状态、访问模式与连接策略变化。
    connect(panel_.internet_, &InternetAccess::changed, this, [this] { syncAccount(); });

    // 权限与诊断页复用局域网检测信号。
    connect(&panel_.probe_, &LanProbe::endpointsChanged, this, &SettingsDialog::updateLanAddresses);
    connect(&panel_.probe_, &LanProbe::scopeChanged, this, [this](NetworkScope) { updateLanAddresses(); });
    connect(&panel_.probe_, &LanProbe::receivingChanged, this, [this](bool) { updateLanAddresses(); });
    connect(&panel_.probe_, &LanProbe::networkRefreshed, this, [this](const QList<LanAddress> &) { updateLanAddresses(); });

    settingsMenuFilter_ = settingsMenu();
    if (settingsMenuFilter_)
        settingsMenuFilter_->installEventFilter(this);
    connect(settingsMenu(), &QMenu::aboutToShow, this, [this] {
        if (section_ == SettingsSection::General)
            syncGeneral();
        else if (section_ == SettingsSection::Display) {
            rebuildKeyboardPreferences();
            syncDisplay();
        }
    });
    virtualDisplayMenuFilter_ = virtualDisplayMenu();
    if (virtualDisplayMenuFilter_)
        virtualDisplayMenuFilter_->installEventFilter(this);

    connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged, this, &SettingsDialog::refreshTheme);

    refreshTheme();
    syncGeneral();
    syncAccount();
    syncDisplay();
    syncPermissions();
    updateLanAddresses();
    selectSection(SettingsSection::General);
}

void SettingsDialog::selectSection(SettingsSection section)
{
    section_ = section;
    const int index = int(section);
    if (pages_)
        pages_->setCurrentIndex(index);
    for (int i = 0; i < 5; ++i) {
        if (navButtons_[i])
            navButtons_[i]->setChecked(i == index);
    }
    if (pageScrolls_[index] && pageScrolls_[index]->verticalScrollBar())
        pageScrolls_[index]->verticalScrollBar()->setValue(0);
    switch (section) {
    case SettingsSection::General:
        syncGeneral();
        break;
    case SettingsSection::Account:
        syncAccount();
        break;
    case SettingsSection::Display:
        rebuildKeyboardPreferences();
        syncDisplay();
        break;
    case SettingsSection::Permissions:
        syncPermissions();
        updateLanAddresses();
        break;
    case SettingsSection::About:
        break;
    }
}

QWidget *SettingsDialog::wrapPage(const QString &name, QVBoxLayout **content)
{
    auto *scroll = new QScrollArea(this);
    scroll->setObjectName(name);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    scroll->viewport()->setAutoFillBackground(false);
    auto *container = new QWidget(scroll);
    container->setObjectName(name + QStringLiteral("Content"));
    auto *layout = new QVBoxLayout(container);
    layout->setContentsMargins(20, 18, 20, 18);
    layout->setSpacing(14);
    scroll->setWidget(container);
    *content = layout;
    return scroll;
}

QFrame *SettingsDialog::makeCard(QWidget *parent, const QString &title)
{
    auto *card = new QFrame(parent);
    card->setProperty("dialogPart", "card");
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(16, 14, 16, 14);
    layout->setSpacing(10);
    if (!title.isEmpty()) {
        auto *heading = Dialog::makeLabel(card, title, Text::Primary);
        auto font = heading->font();
        font.setPixelSize(13);
        font.setWeight(QFont::DemiBold);
        heading->setFont(font);
        layout->addWidget(heading);
    }
    return card;
}

QMenu *SettingsDialog::settingsMenu() const
{
    return panel_.settingsMenu();
}

QMenu *SettingsDialog::virtualDisplayMenu() const
{
    if (!panel_.settingsMenu())
        return nullptr;
    if (auto *menu = panel_.settingsMenu()->findChild<QMenu *>("virtualDisplayMenu"))
        return menu;
    for (auto *action : panel_.settingsMenu()->actions()) {
        if (action && action->menu() && action->text() == tr("虚拟显示器"))
            return action->menu();
    }
    return nullptr;
}

QAction *SettingsDialog::findAction(const QString &name) const
{
    return panel_.findChild<QAction *>(name);
}

QWidget *SettingsDialog::buildGeneralPage()
{
    QVBoxLayout *layout = nullptr;
    auto *page = wrapPage("settingsPageGeneral", &layout);

    auto *behavior = makeCard(page, tr("启动与会话行为"));
    auto *behaviorLayout = qobject_cast<QVBoxLayout *>(behavior->layout());
    const auto addSwitch = [this, behavior, behaviorLayout](const QString &title, const QString &name) {
        auto *sw = new ToggleSwitch(behavior, title, name);
        behaviorLayout->addWidget(sw);
        connect(sw, &QCheckBox::toggled, this, [this, sw](bool checked) {
            if (syncing_)
                return;
            const char *actionName = sw == autoStartSwitch_ ? "autoStartSetting"
                                   : sw == autoConnectSwitch_ ? "autoConnectSetting"
                                   : sw == autoClipboardSwitch_ ? "autoClipboardSetting" : nullptr;
            if (actionName) {
                if (auto *action = findAction(QLatin1StringView(actionName))) {
                    if (action->isChecked() != checked)
                        action->trigger();
                }
            }
            syncGeneral();
        });
        return sw;
    };
    autoStartSwitch_ = addSwitch(tr("开机自动启动"), "settingsAutoStartSwitch");
    autoConnectSwitch_ = addSwitch(tr("自动连接上次的设备"), "settingsAutoConnectSwitch");
    autoClipboardSwitch_ = addSwitch(tr("连接时自动开启剪贴板同步"), "settingsAutoClipboardSwitch");
    layout->addWidget(behavior);

    auto *network = makeCard(page, tr("局域网与虚拟组网"));
    auto *networkLayout = qobject_cast<QVBoxLayout *>(network->layout());
    lanDiscoverySwitch_ = new ToggleSwitch(network, tr("允许局域网发现本机"), "settingsLanDiscoverySwitch");
    networkLayout->addWidget(lanDiscoverySwitch_);
    connect(lanDiscoverySwitch_, &QCheckBox::toggled, this, [this](bool checked) {
        if (syncing_)
            return;
        if (panel_.probe_.receiving() != checked)
            panel_.probe_.setReceiving(checked);
        syncGeneral();
    });
    privateRoutedSwitch_ = new ToggleSwitch(network, tr("允许跨网段和虚拟组网连接"), "settingsPrivateRoutedSwitch");
    networkLayout->addWidget(privateRoutedSwitch_);
    connect(privateRoutedSwitch_, &QCheckBox::toggled, this, [this](bool checked) {
        if (syncing_)
            return;
        const auto scope = checked ? NetworkScope::PrivateRouted : NetworkScope::DirectLinkOnly;
        if (panel_.probe_.scope() != scope)
            panel_.probe_.setScope(scope);
        if (auto *action = findAction("privateRoutedSetting")) {
            if (action->isChecked() != checked)
                action->trigger();
        }
        syncGeneral();
    });
    auto *routedNote = Dialog::makeLabel(network, tr("允许通过 EasyTier、Tailscale、WireGuard 等私有组网或跨网段地址进行配对和直连。"),
                                         Text::Secondary);
    routedNote->setWordWrap(true);
    networkLayout->addWidget(routedNote);
    layout->addWidget(network);
    layout->addStretch(1);
    return page;
}

void SettingsDialog::syncGeneral()
{
    if (!autoConnectSwitch_ || syncing_)
        return;
    syncing_ = true;
    const auto syncSwitch = [](QCheckBox *sw, bool checked) {
        if (!sw)
            return;
        const QSignalBlocker block(sw);
        sw->setChecked(checked);
    };
    if (auto *action = findAction("autoStartSetting")) {
        const bool enabled = isAutoStartEnabled();
        if (action->isChecked() != enabled) {
            const QSignalBlocker block(action);
            action->setChecked(enabled);
        }
        syncSwitch(autoStartSwitch_, enabled);
    }
    if (auto *action = findAction("autoConnectSetting")) {
        syncSwitch(autoConnectSwitch_, action->isChecked());
    } else {
        syncSwitch(autoConnectSwitch_, QSettings().value("desktop/autoConnect", false).toBool());
    }
    if (auto *action = findAction("autoClipboardSetting")) {
        const bool enabled = TransferBar::autoClipboardSync();
        if (action->isChecked() != enabled) {
            const QSignalBlocker block(action);
            action->setChecked(enabled);
        }
        syncSwitch(autoClipboardSwitch_, enabled);
    }
    if (auto *action = findAction("lanDiscoverySetting")) {
        const bool enabled = panel_.probe_.receiving();
        if (action->isChecked() != enabled) {
            const QSignalBlocker block(action);
            action->setChecked(enabled);
        }
    }
    syncSwitch(lanDiscoverySwitch_, panel_.probe_.receiving());
    if (auto *action = findAction("privateRoutedSetting")) {
        const bool enabled = panel_.probe_.scope() == NetworkScope::PrivateRouted;
        if (action->isChecked() != enabled) {
            const QSignalBlocker block(action);
            action->setChecked(enabled);
        }
    }
    syncSwitch(privateRoutedSwitch_, panel_.probe_.scope() == NetworkScope::PrivateRouted);
    syncing_ = false;
}

QWidget *SettingsDialog::buildAccountPage()
{
    QVBoxLayout *layout = nullptr;
    auto *page = wrapPage("settingsPageAccount", &layout);

    // 未登录引导卡
    accountLoggedOutCard_ = makeCard(page, tr("登录账号以使用远程访问"));
    auto *loggedOutLayout = qobject_cast<QVBoxLayout *>(accountLoggedOutCard_->layout());
    auto *loginNote = Dialog::makeLabel(accountLoggedOutCard_,
                                        tr("登录同一账号后，电脑之间会自动发现并可直接查看或控制，无需手动配对。"),
                                        Text::Secondary);
    loginNote->setWordWrap(true);
    loggedOutLayout->addWidget(loginNote);
    loginPromptButton_ = Dialog::makeRoleButton(accountLoggedOutCard_, tr("登录 / 注册账号"), Role::Primary, 13);
    loginPromptButton_->setObjectName("settingsAccountLoginButton");
    loginPromptButton_->setFixedHeight(32);
    loginPromptButton_->setMinimumWidth(132);
    connect(loginPromptButton_, &QPushButton::clicked, this, [this] {
        openAccountAuthDialog(this, *panel_.internet_);
    });
    loggedOutLayout->addWidget(loginPromptButton_, 0, Qt::AlignLeft);
    layout->addWidget(accountLoggedOutCard_);

    // 已登录态的账号摘要、访问验证与连接策略
    accountLoggedInHost_ = new QWidget(page);
    accountLoggedInHost_->setObjectName("settingsAccountLoggedIn");
    auto *loggedInLayout = new QVBoxLayout(accountLoggedInHost_);
    loggedInLayout->setContentsMargins(0, 0, 0, 0);
    loggedInLayout->setSpacing(14);

    auto *summaryCard = makeCard(accountLoggedInHost_);
    summaryCard->setObjectName("settingsAccountSummaryCard");
    auto *summaryLayout = qobject_cast<QVBoxLayout *>(summaryCard->layout());
    auto *identityRow = new QHBoxLayout;
    identityRow->setSpacing(12);
    accountAvatar_ = new QLabel(summaryCard);
    accountAvatar_->setObjectName("settingsAccountAvatar");
    accountAvatar_->setProperty("settingsAvatar", true);
    accountAvatar_->setAlignment(Qt::AlignCenter);
    accountAvatar_->setFixedSize(44, 44);
    accountAvatar_->setTextFormat(Qt::PlainText);
    identityRow->addWidget(accountAvatar_, 0, Qt::AlignVCenter);
    auto *identityText = new QVBoxLayout;
    identityText->setSpacing(4);
    auto *nameRow = new QHBoxLayout;
    nameRow->setSpacing(8);
    accountNickname_ = Dialog::makeLabel(summaryCard, {}, Text::Primary);
    accountNickname_->setObjectName("settingsAccountNickname");
    auto nameFont = accountNickname_->font();
    nameFont.setPixelSize(14);
    nameFont.setWeight(QFont::DemiBold);
    accountNickname_->setFont(nameFont);
    nameRow->addWidget(accountNickname_, 0, Qt::AlignVCenter);
    accountOnlineBadge_ = Dialog::makeBadge(summaryCard);
    accountOnlineBadge_->setObjectName("settingsAccountOnlineBadge");
    nameRow->addWidget(accountOnlineBadge_, 0, Qt::AlignVCenter);
    nameRow->addStretch(1);
    identityText->addLayout(nameRow);
    accountEmail_ = Dialog::makeLabel(summaryCard, {}, Text::Secondary);
    accountEmail_->setObjectName("settingsAccountEmail");
    identityText->addWidget(accountEmail_);
    identityRow->addLayout(identityText, 1);
    summaryLayout->addLayout(identityRow);

    auto *actionRow = new QHBoxLayout;
    actionRow->setSpacing(8);
    accountDevicesCount_ = Dialog::makeLabel(summaryCard, {}, Text::Secondary);
    accountDevicesCount_->setObjectName("settingsAccountDeviceCount");
    actionRow->addWidget(accountDevicesCount_, 1, Qt::AlignVCenter);
    auto *manageButton = Dialog::makeRoleButton(summaryCard, tr("管理设备"), Role::Secondary, 12);
    manageButton->setObjectName("settingsManageDevicesButton");
    manageButton->setFixedHeight(30);
    connect(manageButton, &QPushButton::clicked, this, [this] {
        openAccountDevicesDialog(this, *panel_.internet_);
    });
    actionRow->addWidget(manageButton);
    auto *logoutButton = Dialog::makeRoleButton(summaryCard, tr("退出登录"), Role::DangerSoft, 12);
    logoutButton->setObjectName("settingsLogoutButton");
    logoutButton->setFixedHeight(30);
    connect(logoutButton, &QPushButton::clicked, this, [this] { panel_.internet_->logoutAccount(); });
    actionRow->addWidget(logoutButton);
    summaryLayout->addLayout(actionRow);
    accountAllowControlSwitch_ = new ToggleSwitch(summaryCard, tr("允许同账号设备控制本机"),
                                                  "settingsAccountAllowControlSwitch");
    summaryLayout->addWidget(accountAllowControlSwitch_);
    connect(accountAllowControlSwitch_, &QCheckBox::toggled, this, [this](bool checked) {
        if (syncing_)
            return;
        panel_.internet_->setAccountAccessPolicy(checked, panel_.internet_->accessMode(), std::nullopt);
        syncAccount();
    });
    loggedInLayout->addWidget(summaryCard);

    auto *accessCard = makeCard(accountLoggedInHost_, tr("本机访问验证方式（端到端本地校验）"));
    accessCard->setObjectName("settingsAccessModeCard");
    auto *accessLayout = qobject_cast<QVBoxLayout *>(accessCard->layout());
    accessModeSegments_ = new SegmentedControl(accessCard);
    accessModeSegments_->setObjectName("settingsAccessModeSegments");
    accessModeSegments_->addSegment(tr("免密码直连"), "settingsAccessModeDirect", int(AccessMode::Direct));
    accessModeSegments_->addSegment(tr("固定安全密码"), "settingsAccessModePassword", int(AccessMode::FixedPassword));
    accessModeSegments_->addSegment(tr("一次性动态码"), "settingsAccessModeOneTime", int(AccessMode::OneTimePassword));
    accessLayout->addWidget(accessModeSegments_);
    auto *accessNote = Dialog::makeLabel(accessCard, tr("固定密码与动态码均仅在本机端到端校验，服务器无法获取。"),
                                         Text::Secondary);
    accessNote->setWordWrap(true);
    accessLayout->addWidget(accessNote);
    accessPasswordButton_ = Dialog::makeRoleButton(accessCard, tr("设置安全密码"), Role::Secondary, 12);
    accessPasswordButton_->setObjectName("settingsAccessPasswordButton");
    accessPasswordButton_->setFixedHeight(30);
    connect(accessPasswordButton_, &QPushButton::clicked, this, [this] {
        openAccountAccessModeDialog(this, *panel_.internet_);
    });
    accessLayout->addWidget(accessPasswordButton_, 0, Qt::AlignLeft);
    oneTimePanel_ = new QWidget(accessCard);
    oneTimePanel_->setObjectName("settingsOneTimePanel");
    auto *oneTimeLayout = new QVBoxLayout(oneTimePanel_);
    oneTimeLayout->setContentsMargins(0, 4, 0, 0);
    oneTimeLayout->setSpacing(8);
    auto *codeRow = new QHBoxLayout;
    codeRow->setSpacing(10);
    oneTimeCodeLabel_ = new QLabel(oneTimePanel_);
    oneTimeCodeLabel_->setObjectName("settingsOneTimeCode");
    oneTimeCodeLabel_->setProperty("settingsCodeBox", true);
    oneTimeCodeLabel_->setAccessibleName(tr("本机一次性动态密码"));
    oneTimeCodeLabel_->setAlignment(Qt::AlignCenter);
    Dialog::setMonospaceFont(*oneTimeCodeLabel_);
    auto codeFont = oneTimeCodeLabel_->font();
    codeFont.setPixelSize(22);
    codeFont.setWeight(QFont::DemiBold);
    codeFont.setLetterSpacing(QFont::AbsoluteSpacing, 4);
    oneTimeCodeLabel_->setFont(codeFont);
    oneTimeCodeLabel_->setMinimumHeight(40);
    codeRow->addWidget(oneTimeCodeLabel_, 1);
    oneTimeCountdownLabel_ = Dialog::makeLabel(oneTimePanel_, {}, Text::Secondary);
    oneTimeCountdownLabel_->setObjectName("settingsOneTimeCountdown");
    oneTimeCountdownLabel_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    oneTimeCountdownLabel_->setMinimumWidth(86);
    codeRow->addWidget(oneTimeCountdownLabel_);
    oneTimeLayout->addLayout(codeRow);
    auto *oneTimeButtons = new QHBoxLayout;
    oneTimeButtons->setSpacing(8);
    copyOneTimeButton_ = Dialog::makeRoleButton(oneTimePanel_, tr("复制"), Role::Secondary, 12);
    copyOneTimeButton_->setObjectName("settingsCopyOneTimeButton");
    copyOneTimeButton_->setFixedHeight(28);
    copyOneTimeButton_->setMinimumWidth(64);
    refreshOneTimeButton_ = Dialog::makeRoleButton(oneTimePanel_, tr("立即换码"), Role::Secondary, 12);
    refreshOneTimeButton_->setObjectName("settingsRefreshOneTimeButton");
    refreshOneTimeButton_->setFixedHeight(28);
    refreshOneTimeButton_->setMinimumWidth(84);
    oneTimeButtons->addWidget(copyOneTimeButton_);
    oneTimeButtons->addWidget(refreshOneTimeButton_);
    oneTimeButtons->addStretch(1);
    oneTimeLayout->addLayout(oneTimeButtons);
    accessLayout->addWidget(oneTimePanel_);
    loggedInLayout->addWidget(accessCard);

    connect(accessModeSegments_, &SegmentedControl::currentChanged, this, [this](int id) {
        if (syncing_)
            return;
        auto &access = *panel_.internet_;
        const auto mode = AccessMode(id);
        if (mode == AccessMode::FixedPassword) {
            openAccountAccessModeDialog(this, access);
            syncAccount();
            return;
        }
        if (access.accessMode() != mode)
            access.setAccountAccessPolicy(access.receiving(), mode, std::nullopt);
        syncAccount();
    });
    connect(copyOneTimeButton_, &QPushButton::clicked, this, [this] {
        auto &access = *panel_.internet_;
        if (access.oneTimePassword().isEmpty())
            access.refreshOneTimePassword();
        const auto code = access.oneTimePassword();
        if (code.isEmpty())
            return;
        QApplication::clipboard()->setText(code);
        copyOneTimeButton_->setText(tr("已复制"));
        if (copyOneTimeFeedback_)
            copyOneTimeFeedback_->start(1500);
    });
    connect(refreshOneTimeButton_, &QPushButton::clicked, this, [this] {
        panel_.internet_->refreshOneTimePassword();
        syncAccount();
    });
    copyOneTimeFeedback_ = new QTimer(this);
    copyOneTimeFeedback_->setSingleShot(true);
    connect(copyOneTimeFeedback_, &QTimer::timeout, this, [this] {
        if (copyOneTimeButton_)
            copyOneTimeButton_->setText(tr("复制"));
    });
    oneTimeTimer_ = new QTimer(this);
    oneTimeTimer_->setInterval(1000);
    connect(oneTimeTimer_, &QTimer::timeout, this, [this] {
        if (!oneTimePanel_ || !oneTimePanel_->isVisible())
            return;
        auto &access = *panel_.internet_;
        if (access.accessMode() == AccessMode::OneTimePassword && access.oneTimePasswordSecondsLeft() <= 0)
            access.refreshOneTimePassword();
        if (oneTimeCodeLabel_)
            oneTimeCodeLabel_->setText(access.oneTimePassword());
        if (oneTimeCountdownLabel_) {
            const int seconds = access.oneTimePasswordSecondsLeft();
            oneTimeCountdownLabel_->setText(seconds > 0 ? tr("剩余 %1 秒").arg(seconds) : tr("已失效"));
        }
    });
    oneTimeTimer_->start();

    auto *policyCard = makeCard(accountLoggedInHost_, tr("互联网连接策略（局域网不通时生效）"));
    policyCard->setObjectName("settingsRouteCard");
    auto *policyLayout = qobject_cast<QVBoxLayout *>(policyCard->layout());
    routeSegments_ = new SegmentedControl(policyCard);
    routeSegments_->setObjectName("settingsRouteSegments");
    routeSegments_->addSegment(tr("优先 P2P 直连（推荐）"), "settingsRouteDirectButton", 0);
    routeSegments_->addSegment(tr("仅用加密中继"), "settingsRouteRelayButton", 1);
    policyLayout->addWidget(routeSegments_);
    directPortRow_ = new NavRowButton(policyCard, tr("本机固定公网直连端口"));
    directPortRow_->setObjectName("settingsDirectPortButton");
    directPortRow_->valueLabel()->setObjectName("settingsDirectPortValue");
    directPortRow_->setChevronVisible(false);
    policyLayout->addWidget(directPortRow_);
    connect(routeSegments_, &SegmentedControl::currentChanged, this, [this](int id) {
        if (syncing_)
            return;
        panel_.internet_->setAccountRelayOnly(id == 1);
        syncAccount();
    });
    connect(directPortRow_, &QPushButton::clicked, this, [this] {
        openAccountDirectPortDialog(this, *panel_.internet_);
    });
    loggedInLayout->addWidget(policyCard);

    // 危险操作区：永久注销账号入口，对齐 Penpot「桌面 · 08 设置中心 · 账号危险区」。
    accountDangerCard_ = new QFrame(accountLoggedInHost_);
    accountDangerCard_->setObjectName("settingsAccountDangerCard");
    accountDangerCard_->setAttribute(Qt::WA_StyledBackground, true);
    auto *dangerLayout = new QHBoxLayout(accountDangerCard_);
    dangerLayout->setContentsMargins(14, 12, 14, 12);
    dangerLayout->setSpacing(12);
    auto *dangerTextCol = new QVBoxLayout;
    dangerTextCol->setSpacing(2);
    accountDangerTitle_ = new QLabel(tr("危险操作 · 永久注销账号"), accountDangerCard_);
    accountDangerTitle_->setObjectName("settingsAccountDangerTitle");
    auto dangerFont = accountDangerTitle_->font();
    dangerFont.setPixelSize(13);
    dangerFont.setWeight(QFont::DemiBold);
    accountDangerTitle_->setFont(dangerFont);
    accountDangerNote_ = new QLabel(tr("永久删除云端账号与设备绑定，本地局域网配对保留。"), accountDangerCard_);
    accountDangerNote_->setObjectName("settingsAccountDangerNote");
    accountDangerNote_->setWordWrap(true);
    dangerTextCol->addWidget(accountDangerTitle_);
    dangerTextCol->addWidget(accountDangerNote_);
    dangerLayout->addLayout(dangerTextCol, 1);
    deleteAccountButton_ = Dialog::makeRoleButton(accountDangerCard_, tr("永久注销账号…"), Role::DangerSoft, 12);
    deleteAccountButton_->setObjectName("settingsDeleteAccountButton");
    deleteAccountButton_->setFixedHeight(30);
    connect(deleteAccountButton_, &QPushButton::clicked, this, [this] {
        openAccountDeleteDialog(this, *panel_.internet_);
    });
    dangerLayout->addWidget(deleteAccountButton_, 0, Qt::AlignVCenter);
    loggedInLayout->addWidget(accountDangerCard_);

    loggedInLayout->addStretch(1);
    layout->addWidget(accountLoggedInHost_);
    layout->addStretch(1);
    return page;
}

void SettingsDialog::syncAccount()
{
    if (!accountLoggedOutCard_ || syncing_)
        return;
    auto &access = *panel_.internet_;
    const bool logged = access.loggedIn();
    accountLoggedOutCard_->setVisible(!logged);
    accountLoggedInHost_->setVisible(logged);
    if (!logged)
        return;
    syncing_ = true;
    const auto nickname = access.accountNickname().trimmed();
    const auto email = access.accountEmail().trimmed();
    const auto display = !nickname.isEmpty() ? nickname : email;
    if (accountAvatar_) {
        const auto initial = display.isEmpty() ? QStringLiteral("?") : display.left(1).toUpper();
        accountAvatar_->setText(initial);
        accountAvatar_->setToolTip(display);
    }
    if (accountNickname_) {
        accountNickname_->setText(display.isEmpty() ? tr("已登录账号") : display);
        accountNickname_->setToolTip(display);
    }
    if (accountEmail_) {
        accountEmail_->setText(email);
        accountEmail_->setVisible(!email.isEmpty());
    }
    if (accountOnlineBadge_) {
        const bool online = access.accountOnline();
        Dialog::setBadge(*accountOnlineBadge_, online ? tr("在线") : access.starting() ? tr("正在连接") : tr("重连中"),
                         online ? Tone::Success : Tone::Warning);
    }
    if (accountDevicesCount_) {
        const int count = int(access.allAccountDevices().size());
        accountDevicesCount_->setText(tr("已绑定 %1 台设备").arg(count));
    }
    if (accountAllowControlSwitch_) {
        const QSignalBlocker block(accountAllowControlSwitch_);
        accountAllowControlSwitch_->setChecked(access.receiving());
        accountAllowControlSwitch_->setEnabled(logged);
    }
    if (accessModeSegments_) {
        const auto mode = access.accessMode();
        accessModeSegments_->setCurrentId(int(mode));
    }
    if (accessPasswordButton_) {
        const bool fixed = access.accessMode() == AccessMode::FixedPassword;
        accessPasswordButton_->setVisible(fixed);
        accessPasswordButton_->setText(access.hasFixedPassword() ? tr("修改安全密码") : tr("设置安全密码"));
    }
    if (oneTimePanel_) {
        const bool oneTime = access.accessMode() == AccessMode::OneTimePassword;
        oneTimePanel_->setVisible(oneTime);
        if (oneTime) {
            if (access.oneTimePassword().isEmpty())
                access.refreshOneTimePassword();
            if (oneTimeCodeLabel_)
                oneTimeCodeLabel_->setText(access.oneTimePassword());
            if (oneTimeCountdownLabel_) {
                const int seconds = access.oneTimePasswordSecondsLeft();
                oneTimeCountdownLabel_->setText(seconds > 0 ? tr("剩余 %1 秒").arg(seconds) : tr("已失效"));
            }
        }
    }
    if (routeSegments_) {
        routeSegments_->setCurrentId(access.relayOnly() ? 1 : 0);
    }
    if (directPortRow_) {
        const bool relay = access.relayOnly();
        const auto config = access.directPortConfig();
        if (relay) {
            directPortRow_->setValueText(tr("仅中继"));
            directPortRow_->setValueTone(NavRowButton::ValueTone::Muted);
        } else if (config.enabled && config.publicPort >= 1024) {
            directPortRow_->setValueText(tr("UDP 端口 ›"));
            directPortRow_->setValueTone(NavRowButton::ValueTone::Accent);
        } else {
            directPortRow_->setValueText(tr("未启用 ›"));
            directPortRow_->setValueTone(NavRowButton::ValueTone::Secondary);
        }
    }
    syncing_ = false;
}

QWidget *SettingsDialog::buildDisplayPage()
{
    QVBoxLayout *layout = nullptr;
    auto *page = wrapPage("settingsPageDisplay", &layout);

    auto *virtualCard = makeCard(page, tr("虚拟显示器（无屏 / 合盖远程桌面）"));
    virtualCard->setObjectName("settingsVirtualDisplayCard");
    auto *virtualLayout = qobject_cast<QVBoxLayout *>(virtualCard->layout());
    auto *statusRow = new QHBoxLayout;
    statusRow->setSpacing(8);
    virtualDisplayStatusBadge_ = Dialog::makeBadge(virtualCard);
    virtualDisplayStatusBadge_->setObjectName("settingsVirtualDisplayStatusBadge");
    statusRow->addWidget(virtualDisplayStatusBadge_, 0, Qt::AlignVCenter);
    virtualDisplayStatusDetail_ = Dialog::makeLabel(virtualCard, {}, Text::Secondary);
    virtualDisplayStatusDetail_->setObjectName("settingsVirtualDisplayStatusDetail");
    virtualDisplayStatusDetail_->setWordWrap(true);
    statusRow->addWidget(virtualDisplayStatusDetail_, 1, Qt::AlignVCenter);
    virtualLayout->addLayout(statusRow);

    virtualDisplayModes_ = new SegmentedControl(virtualCard);
    virtualDisplayModes_->setObjectName("settingsVirtualDisplayModes");
    virtualDisplayModes_->addSegment(tr("无屏/合盖自动启用"), "settingsVirtualDisplayAuto",
                                     int(VirtualDisplayMode::AutoWhenEmpty));
    virtualDisplayModes_->addSegment(tr("共享时始终启用"), "settingsVirtualDisplayAlways",
                                     int(VirtualDisplayMode::AlwaysOnShare));
    virtualDisplayModes_->addSegment(tr("关闭"), "settingsVirtualDisplayOff", int(VirtualDisplayMode::Disabled));
    virtualLayout->addWidget(virtualDisplayModes_);
    connect(virtualDisplayModes_, &SegmentedControl::currentChanged, this, [this](int id) {
        if (syncing_)
            return;
        if (auto *menu = virtualDisplayMenu()) {
            for (auto *action : menu->actions()) {
                if (action->isCheckable() && action->data().toInt() == id &&
                    action->data().typeId() == QMetaType::Int) {
                    action->trigger();
                    break;
                }
            }
        } else {
            setVirtualDisplayMode(VirtualDisplayMode(id));
        }
        syncVirtualDisplay();
    });

    auto *resolutionRow = new QHBoxLayout;
    resolutionRow->setSpacing(10);
    auto *resolutionLabel = Dialog::makeLabel(virtualCard, tr("虚拟屏分辨率"), Text::Primary);
    resolutionRow->addWidget(resolutionLabel, 0, Qt::AlignVCenter);
    virtualDisplayResolution_ = new QComboBox(virtualCard);
    virtualDisplayResolution_->setObjectName("settingsVirtualDisplayResolution");
    virtualDisplayResolution_->setAccessibleName(tr("虚拟屏分辨率"));
    virtualDisplayResolution_->setProperty("settingsCombo", true);
    virtualDisplayResolution_->setFixedHeight(32);
    virtualDisplayResolution_->setMinimumWidth(185);
    resolutionLabel->setBuddy(virtualDisplayResolution_);
    resolutionRow->addWidget(virtualDisplayResolution_, 1, Qt::AlignVCenter);
    virtualLayout->addLayout(resolutionRow);
    connect(virtualDisplayResolution_, &QComboBox::currentIndexChanged, this, [this](int) {
        if (syncing_)
            return;
        const auto size = virtualDisplayResolution_->currentData().toSize();
        // 忽略分隔线或空项触发的索引变化。
        if (!size.isValid())
            return;
        if (auto *menu = virtualDisplayMenu()) {
            for (auto *action : menu->actions()) {
                auto *resolutionMenu = action->menu();
                if (!resolutionMenu)
                    continue;
                for (auto *sizeAction : resolutionMenu->actions()) {
                    if (sizeAction->isCheckable() && sizeAction->data().toSize() == size) {
                        sizeAction->trigger();
                        syncVirtualDisplay();
                        return;
                    }
                }
            }
        }
        setVirtualDisplayPreferredSize(size);
        syncVirtualDisplay();
    });

#ifdef Q_OS_MACOS
    virtualDisplayHiDPISwitch_ = new ToggleSwitch(virtualCard, tr("启用 HiDPI（Retina 清晰文字）"),
                                                  "settingsVirtualDisplayHiDPISwitch");
    virtualLayout->addWidget(virtualDisplayHiDPISwitch_);
    // 与 Penpot 原型保持一致，在开关下方实时展示 HiDPI 实际像素尺寸或禁用原因。
    virtualDisplayHiDPIHint_ = Dialog::makeLabel(virtualCard, {}, Text::Secondary);
    virtualDisplayHiDPIHint_->setObjectName("settingsVirtualDisplayHiDPIHint");
    virtualDisplayHiDPIHint_->setWordWrap(true);
    virtualLayout->addWidget(virtualDisplayHiDPIHint_);
    connect(virtualDisplayHiDPISwitch_, &QCheckBox::toggled, this, [this](bool checked) {
        if (syncing_)
            return;
        if (auto *action = findAction("virtualDisplayHiDPI")) {
            if (action->isChecked() != checked)
                action->trigger();
        } else {
            setVirtualDisplayHiDPI(checked);
        }
        syncVirtualDisplay();
    });
#endif

    if (panel_.findChild<QAction *>("clamshellKeepAwake")) {
        if (auto *action = panel_.findChild<QAction *>("clamshellKeepAwake")) {
            clamshellSwitch_ = new ToggleSwitch(virtualCard, action->text(), "settingsClamshellSwitch");
            virtualLayout->addWidget(clamshellSwitch_);
            connect(clamshellSwitch_, &QCheckBox::toggled, this, [this, action](bool checked) {
                if (syncing_)
                    return;
                if (action->isChecked() != checked)
                    action->trigger();
                syncVirtualDisplay();
            });
        }
    }
    if (auto *menu = virtualDisplayMenu()) {
        const auto scheduleSync = [this] {
            QTimer::singleShot(0, this, [this] { syncVirtualDisplay(); });
        };
        for (auto *action : menu->actions()) {
            if (action->isCheckable()) {
                connect(action, &QAction::triggered, this, [scheduleSync](bool) { scheduleSync(); });
                connect(action, &QAction::toggled, this, [scheduleSync](bool) { scheduleSync(); });
            }
            if (auto *resolutionMenu = action->menu()) {
                for (auto *sizeAction : resolutionMenu->actions()) {
                    if (sizeAction->isCheckable()) {
                        connect(sizeAction, &QAction::triggered, this, [scheduleSync](bool) { scheduleSync(); });
                        connect(sizeAction, &QAction::toggled, this, [scheduleSync](bool) { scheduleSync(); });
                    }
                }
            }
        }
    }
    layout->addWidget(virtualCard);

    auto *prefsCard = makeCard(page, tr("键盘与鼠标偏好"));
    prefsCard->setObjectName("settingsKeyboardPrefsCard");
    auto *prefsLayout = qobject_cast<QVBoxLayout *>(prefsCard->layout());
    keyboardPrefsHost_ = new QWidget(prefsCard);
    keyboardPrefsHost_->setObjectName("settingsKeyboardPrefsHost");
    auto *prefsHostLayout = new QVBoxLayout(keyboardPrefsHost_);
    prefsHostLayout->setContentsMargins(0, 0, 0, 0);
    prefsHostLayout->setSpacing(8);
    prefsLayout->addWidget(keyboardPrefsHost_);
    layout->addWidget(prefsCard);
    layout->addStretch(1);
    return page;
}

void SettingsDialog::rebuildKeyboardPreferences()
{
    if (!keyboardPrefsHost_)
        return;
    auto *layout = qobject_cast<QVBoxLayout *>(keyboardPrefsHost_->layout());
    if (!layout)
        return;
    while (auto *item = layout->takeAt(0)) {
        if (auto *widget = item->widget())
            delete widget;
        delete item;
    }
    const QStringList excluded{"lanDiscoverySetting", "privateRoutedSetting", "autoStartSetting",
                               "autoConnectSetting", "autoClipboardSetting"};
    int dynamicIndex = 0;
    for (QAction *action : settingsMenu()->actions()) {
        if (!action || action->isSeparator() || action->menu() || !action->isCheckable())
            continue;
        if (excluded.contains(action->objectName()))
            continue;
        auto *sw = new ToggleSwitch(keyboardPrefsHost_, action->text());
        const auto name = action->objectName().isEmpty()
                              ? QStringLiteral("settingsActionDynamic%1").arg(++dynamicIndex)
                              : QStringLiteral("settingsAction_") + action->objectName();
        sw->setObjectName(name);
        sw->setAccessibleName(action->text());
        sw->setToolTip(action->toolTip());
        {
            const QSignalBlocker block(sw);
            sw->setChecked(action->isChecked());
        }
        sw->setEnabled(action->isEnabled());
        sw->setVisible(action->isVisible());
        layout->addWidget(sw);
        // 复用全局动作的说明，保持两处文案一致。
        if (action->objectName() == "naturalScrollDirection") {
            auto *note = Dialog::makeLabel(keyboardPrefsHost_, action->toolTip(), Text::Secondary);
            note->setWordWrap(true);
            layout->addWidget(note);
        }
        connect(sw, &QCheckBox::toggled, sw, [action, sw](bool checked) {
            if (action->isChecked() == checked)
                return;
            action->trigger();
            if (sw->isChecked() != action->isChecked()) {
                const QSignalBlocker block(sw);
                sw->setChecked(action->isChecked());
            }
        });
        connect(action, &QAction::toggled, sw, [action, sw](bool checked) {
            if (sw->isChecked() != checked) {
                const QSignalBlocker block(sw);
                sw->setChecked(checked);
            }
        });
        connect(action, &QAction::changed, sw, [action, sw] {
            sw->setEnabled(action->isEnabled());
            sw->setVisible(action->isVisible());
            if (sw->text() != action->text())
                sw->setText(action->text());
        });
    }
    if (layout->count() == 0) {
        auto *empty = Dialog::makeLabel(keyboardPrefsHost_, tr("暂无可配置项"), Text::Secondary);
        empty->setObjectName("settingsKeyboardPrefsEmpty");
        layout->addWidget(empty);
    }
}

void SettingsDialog::syncVirtualDisplay()
{
    if (syncing_)
        return;
    syncing_ = true;
    auto *menu = virtualDisplayMenu();
    if (menu) {
        // 让原有子菜单刷新 checked 状态、HiDPI 可用性与状态提示。
        emit menu->aboutToShow();
    }
    const auto status = virtualDisplayDriverStatus();
    if (virtualDisplayStatusBadge_) {
        const auto tone = !status.supported ? Tone::Warning
                          : (status.installed || !status.requiresInstall) ? Tone::Success
                                                                          : Tone::Warning;
        const auto text = !status.supported ? tr("不可用")
                          : status.installed ? tr("已安装")
                          : status.requiresInstall ? tr("需要安装")
                                                   : tr("可用");
        Dialog::setBadge(*virtualDisplayStatusBadge_, text, tone);
    }
    if (virtualDisplayStatusDetail_)
        virtualDisplayStatusDetail_->setText(status.detail);
    const auto mode = virtualDisplayMode();
    if (virtualDisplayModes_)
        virtualDisplayModes_->setCurrentId(int(mode));
    if (virtualDisplayResolution_) {
        const auto size = virtualDisplayPreferredSize();
        if (virtualDisplayResolution_->count() == 0) {
            if (menu) {
                for (auto *action : menu->actions()) {
                    auto *resolutionMenu = action->menu();
                    if (!resolutionMenu || action->text() != tr("虚拟屏分辨率"))
                        continue;
                    for (auto *sizeAction : resolutionMenu->actions()) {
                        if (sizeAction->isSeparator()) {
                            virtualDisplayResolution_->insertSeparator(virtualDisplayResolution_->count());
                            continue;
                        }
                        if (!sizeAction->isCheckable())
                            continue;
                        const auto itemSize = sizeAction->data().toSize();
                        virtualDisplayResolution_->addItem(sizeAction->text(), itemSize);
                    }
                }
            }
            if (virtualDisplayResolution_->count() == 0) {
                for (const auto itemSize : {QSize(1920, 1080), QSize(2560, 1440), QSize(3840, 2160),
                                            QSize(1600, 900)}) {
                    virtualDisplayResolution_->addItem(
                        QStringLiteral("%1 × %2 (16:9)").arg(itemSize.width()).arg(itemSize.height()), itemSize);
                }
                virtualDisplayResolution_->insertSeparator(virtualDisplayResolution_->count());
                for (const auto itemSize : {QSize(1440, 900), QSize(1680, 1050), QSize(1920, 1200),
                                            QSize(3840, 2400)}) {
                    virtualDisplayResolution_->addItem(
                        QStringLiteral("%1 × %2 (16:10)").arg(itemSize.width()).arg(itemSize.height()), itemSize);
                }
                virtualDisplayResolution_->insertSeparator(virtualDisplayResolution_->count());
                for (const auto itemSize : {QSize(1600, 1200), QSize(2048, 1536), QSize(2752, 2064),
                                            QSize(3200, 2400)}) {
                    virtualDisplayResolution_->addItem(
                        QStringLiteral("%1 × %2 (4:3)").arg(itemSize.width()).arg(itemSize.height()), itemSize);
                }
            }
        }
        const int index = virtualDisplayResolution_->findData(size);
        if (index >= 0)
            virtualDisplayResolution_->setCurrentIndex(index);
    }
#ifdef Q_OS_MACOS
    if (virtualDisplayHiDPISwitch_) {
        auto *action = findAction("virtualDisplayHiDPI");
        const auto size = virtualDisplayPreferredSize();
        const bool supported = virtualDisplaySupportsHiDPI(size);
        const bool visible = action ? action->isVisible() : true;
        const bool enabled = action ? action->isEnabled() : supported;
        virtualDisplayHiDPISwitch_->setVisible(visible);
        virtualDisplayHiDPISwitch_->setEnabled(enabled);
        {
            const QSignalBlocker block(virtualDisplayHiDPISwitch_);
            virtualDisplayHiDPISwitch_->setChecked(virtualDisplayHiDPI());
        }
        const auto hint = action && !action->toolTip().isEmpty()
            ? action->toolTip()
            : (supported ? tr("当前将创建 %1 × %2 (2×) Retina 虚拟屏").arg(size.width() * 2).arg(size.height() * 2)
                         : tr("仅支持 ≤ 1920 × 1200 的分辨率（当前自动使用 1×）"));
        virtualDisplayHiDPISwitch_->setToolTip(hint);
        if (virtualDisplayHiDPIHint_) {
            virtualDisplayHiDPIHint_->setVisible(visible);
            virtualDisplayHiDPIHint_->setEnabled(enabled);
            virtualDisplayHiDPIHint_->setText(hint);
        }
    }
#endif
    if (clamshellSwitch_) {
        if (auto *action = findAction("clamshellKeepAwake")) {
            clamshellSwitch_->setVisible(action->isVisible());
            clamshellSwitch_->setEnabled(action->isEnabled());
            {
                const QSignalBlocker block(clamshellSwitch_);
                clamshellSwitch_->setChecked(action->isChecked());
            }
        }
    }
    syncing_ = false;
}

void SettingsDialog::syncDisplay()
{
    syncVirtualDisplay();
}

QWidget *SettingsDialog::buildPermissionsPage()
{
    QVBoxLayout *layout = nullptr;
    auto *page = wrapPage("settingsPagePermissions", &layout);

    auto *permCard = makeCard(page);
    permCard->setObjectName("settingsPermissionsCard");
    auto *permLayout = qobject_cast<QVBoxLayout *>(permCard->layout());
    auto *permHeader = new QHBoxLayout;
    permHeader->setSpacing(8);
    auto *permTitle = Dialog::makeLabel(permCard, tr("系统权限状态"), Text::Primary);
    auto titleFont = permTitle->font();
    titleFont.setPixelSize(13);
    titleFont.setWeight(QFont::DemiBold);
    permTitle->setFont(titleFont);
    permHeader->addWidget(permTitle, 1, Qt::AlignVCenter);
    auto *recheck = Dialog::makeRoleButton(permCard, tr("重新检测"), Role::Secondary, 12);
    recheck->setObjectName("settingsRefreshPermissions");
    recheck->setFixedHeight(28);
    connect(recheck, &QPushButton::clicked, this, &SettingsDialog::syncPermissions);
    permHeader->addWidget(recheck);
    permLayout->addLayout(permHeader);

    const auto addPermissionRow = [this, permCard, permLayout](int index, const char *objectName,
                                                               PermissionKind kind, const QString &name,
                                                               const QString &description) {
        if (index > 0)
            permLayout->addWidget(Dialog::makeDivider(permCard));
        auto *row = new QWidget(permCard);
        row->setObjectName(QLatin1StringView(objectName));
        auto *rowLayout = new QHBoxLayout(row);
        rowLayout->setContentsMargins(0, 6, 0, 6);
        rowLayout->setSpacing(8);
        auto *textLayout = new QVBoxLayout;
        textLayout->setSpacing(3);
        auto *heading = new QHBoxLayout;
        heading->setSpacing(8);
        auto *nameLabel = Dialog::makeLabel(row, name, Text::Primary);
        nameLabel->setObjectName("settingsPermissionName");
        heading->addWidget(nameLabel, 0, Qt::AlignVCenter);
        auto *badge = Dialog::makeBadge(row);
        badge->setObjectName("settingsPermissionStatus");
        heading->addWidget(badge, 0, Qt::AlignVCenter);
        heading->addStretch(1);
        textLayout->addLayout(heading);
        auto *detail = Dialog::makeLabel(row, description, Text::Secondary);
        detail->setObjectName("settingsPermissionDescription");
        detail->setWordWrap(true);
        textLayout->addWidget(detail);
        rowLayout->addLayout(textLayout, 1);
        permissionBadges_[index] = badge;
        permissionDetails_[index] = detail;
#ifdef Q_OS_MACOS
        auto *open = Dialog::makeRoleButton(row, tr("系统设置"), Role::Secondary, 12);
        open->setObjectName(QStringLiteral("settingsOpenPermission%1").arg(index));
        open->setAccessibleName(tr("打开「%1」系统设置").arg(name));
        open->setFixedHeight(28);
        connect(open, &QPushButton::clicked, row, [kind] { openSystemPermissionSettings(kind); });
        rowLayout->addWidget(open, 0, Qt::AlignVCenter);
#else
        Q_UNUSED(kind);
#endif
        permLayout->addWidget(row);
    };
#ifdef Q_OS_MACOS
    const auto screenDetail = tr("允许捕获并共享本机屏幕画面");
    const auto accessDetail = tr("允许接收远端键盘与鼠标控制");
    const auto networkDetail = tr("macOS 15 及更新版本请在「隐私与安全性 → 本地网络」中允许 WWMM Remote。");
#else
    const auto screenDetail = tr("用于共享普通交互桌面的屏幕画面。");
    const auto accessDetail = tr("用于控制普通应用。UAC 安全桌面和高权限窗口受系统限制。");
    const auto networkDetail = tr("发现设备需要两端位于同一局域网，且 Windows 防火墙允许 WWMM Remote 通信。");
#endif
    addPermissionRow(0, "settingsPermissionScreenRecording", PermissionKind::ScreenRecording, tr("屏幕录制"),
                     screenDetail);
    addPermissionRow(1, "settingsPermissionAccessibility", PermissionKind::Accessibility, tr("辅助功能"),
                     accessDetail);
    addPermissionRow(2, "settingsPermissionLocalNetwork", PermissionKind::LocalNetwork, tr("本地网络"),
                     networkDetail);
    layout->addWidget(permCard);

    auto *lanCard = makeCard(page, tr("局域网连接检测"));
    lanCard->setObjectName("settingsLanCard");
    auto *lanLayout = qobject_cast<QVBoxLayout *>(lanCard->layout());
    auto *addressRow = new QHBoxLayout;
    addressRow->setSpacing(8);
    lanAddresses_ = new QComboBox(lanCard);
    lanAddresses_->setObjectName("settingsLanAddresses");
    lanAddresses_->setAccessibleName(tr("本机接收地址"));
    lanAddresses_->setProperty("settingsCombo", true);
    lanAddresses_->setFixedHeight(32);
    lanAddresses_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    addressRow->addWidget(lanAddresses_, 1);
    lanCopyButton_ = Dialog::makeRoleButton(lanCard, tr("复制地址"), Role::Secondary, 12);
    lanCopyButton_->setObjectName("settingsLanCopyAddress");
    lanCopyButton_->setFixedHeight(32);
    addressRow->addWidget(lanCopyButton_);
    auto *refreshButton = Dialog::makeRoleButton(lanCard, tr("刷新"), Role::Ghost, 12);
    refreshButton->setObjectName("settingsLanRefresh");
    refreshButton->setFixedHeight(32);
    addressRow->addWidget(refreshButton);
    lanLayout->addLayout(addressRow);
    lanLocalStatus_ = Dialog::makeLabel(lanCard, {}, Text::Secondary);
    lanLocalStatus_->setObjectName("settingsLanLocalStatus");
    lanLocalStatus_->setWordWrap(true);
    lanLayout->addWidget(lanLocalStatus_);

    auto *peerRow = new QHBoxLayout;
    peerRow->setSpacing(8);
    lanPeerAddress_ = Dialog::makeInput(lanCard);
    lanPeerAddress_->setObjectName("settingsLanPeerAddress");
    lanPeerAddress_->setAccessibleName(tr("对方的局域网地址"));
    lanPeerAddress_->setPlaceholderText(tr("输入或粘贴对方的地址和端口"));
    lanPeerAddress_->setMaxLength(160);
    peerRow->addWidget(lanPeerAddress_, 1);
    lanCheckButton_ = Dialog::makeRoleButton(lanCard, tr("检测连接"), Role::Primary, 13);
    lanCheckButton_->setObjectName("settingsLanCheckButton");
    lanCheckButton_->setFixedHeight(34);
    lanCheckButton_->setMinimumWidth(96);
    lanCheckButton_->setEnabled(false);
    peerRow->addWidget(lanCheckButton_);
    lanLayout->addLayout(peerRow);
    lanStatus_ = Dialog::makeLabel(lanCard, tr("在对方电脑上复制本机地址，粘贴到这里。"), Text::Secondary);
    lanStatus_->setObjectName("settingsLanStatus");
    lanStatus_->setWordWrap(true);
    lanStatus_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    lanLayout->addWidget(lanStatus_);
    auto *openDiagnostics = Dialog::makeRoleButton(lanCard, tr("打开独立检测窗口"), Role::Ghost, 12);
    openDiagnostics->setObjectName("settingsLanOpenDiagnostics");
    openDiagnostics->setFixedHeight(28);
    connect(openDiagnostics, &QPushButton::clicked, this, [this] { panel_.openDiagnosticsWindow(); });
    lanLayout->addWidget(openDiagnostics, 0, Qt::AlignLeft);
    layout->addWidget(lanCard);
    layout->addStretch(1);

    connect(refreshButton, &QPushButton::clicked, &panel_.probe_, &LanProbe::refresh);
    connect(lanCopyButton_, &QPushButton::clicked, this, [this] {
        const auto address = lanAddresses_->currentData().toString();
        if (address.isEmpty())
            return;
        QApplication::clipboard()->setText(address);
        lanLocalStatus_->setText(tr("地址已复制。"));
    });
    connect(lanPeerAddress_, &QLineEdit::textChanged, this, [this](const QString &text) {
        lanCheckButton_->setEnabled(panel_.probe_.busy() || !text.trimmed().isEmpty());
    });
    connect(lanPeerAddress_, &QLineEdit::returnPressed, lanCheckButton_, &QPushButton::click);
    connect(lanCheckButton_, &QPushButton::clicked, this, [this] {
        if (panel_.probe_.busy())
            panel_.probe_.cancel();
        else
            panel_.probe_.check(lanPeerAddress_->text());
    });
    connect(&panel_.probe_, &LanProbe::busyChanged, this, [this](bool busy) {
        lanPeerAddress_->setReadOnly(busy);
        lanCheckButton_->setText(busy ? tr("取消检测") : tr("检测连接"));
        lanCheckButton_->setEnabled(busy || !lanPeerAddress_->text().trimmed().isEmpty());
        if (busy)
            lanStatus_->setText(tr("正在等待对方响应…"));
    });
    connect(&panel_.probe_, &LanProbe::checkFailed, lanStatus_, &QLabel::setText);
    connect(&panel_.probe_, &LanProbe::checkSucceeded, this, [this](DesktopOS os, qint64 ms) {
        const auto elapsed = ms == 0 ? tr("不足 1 ms") : tr("%1 ms").arg(ms);
        lanStatus_->setText(tr("已收到 %1 的响应。建连及应答用时 %2。").arg(osName(os), elapsed));
    });
    connect(&panel_.probe_, &LanProbe::received, this, [this](const QHostAddress &peer) {
        lanLocalStatus_->setText(tr("已响应来自 %1 的检测。").arg(peer.toString()));
    });
    return page;
}

void SettingsDialog::syncPermissions()
{
    const auto permissions = checkDesktopPermissions();
#ifdef Q_OS_MACOS
    const auto statusText = [](bool available) { return available ? tr("已授权") : tr("未授权"); };
#else
    const auto statusText = [](bool available) { return available ? tr("可用") : tr("不可用"); };
#endif
    if (permissionBadges_[0])
        Dialog::setBadge(*permissionBadges_[0], statusText(permissions.screenRecording),
                         permissions.screenRecording ? Tone::Success : Tone::Warning);
    if (permissionBadges_[1])
        Dialog::setBadge(*permissionBadges_[1], statusText(permissions.accessibility),
                         permissions.accessibility ? Tone::Success : Tone::Warning);
    if (permissionBadges_[2])
        Dialog::setBadge(*permissionBadges_[2], tr("提示"), Tone::Info);
}

void SettingsDialog::updateLanAddresses()
{
    if (!lanAddresses_ || !lanLocalStatus_ || !lanCopyButton_)
        return;
    const auto selected = lanAddresses_->currentText();
    {
        const QSignalBlocker block(lanAddresses_);
        lanAddresses_->clear();
        for (const auto &endpoint : panel_.probe_.endpoints()) {
            const auto address = formatEndpoint({endpoint.link.address, endpoint.port});
            lanAddresses_->addItem(tr("%1  (%2)").arg(address, endpoint.link.interfaceName), address);
        }
    }
    const int index = lanAddresses_->findText(selected);
    if (index >= 0)
        lanAddresses_->setCurrentIndex(index);
    const bool available = lanAddresses_->count() > 0;
    lanAddresses_->setEnabled(available);
    lanCopyButton_->setEnabled(available);
    if (!panel_.probe_.receiving())
        lanLocalStatus_->setText(tr("本机已关闭接收，仍可主动检测其他设备。"));
    else if (!panel_.probe_.listenIssue().isEmpty())
        lanLocalStatus_->setText(panel_.probe_.listenIssue());
    else
        lanLocalStatus_->setText(tr("在另一台电脑上输入此地址，即可检测到本机。"));
}

QWidget *SettingsDialog::buildAboutPage()
{
    QVBoxLayout *layout = nullptr;
    auto *page = wrapPage("settingsPageAbout", &layout);

    const auto name = QStringLiteral("WWMM Remote");
    const auto versionTag = QStringLiteral("v%1").arg(QStringLiteral(WWMM_VERSION_STRING));
    auto version = versionTag;
    if constexpr (WWMM_BUILD_NUMBER > 0)
        version = tr("%1（构建 %2）").arg(version).arg(WWMM_BUILD_NUMBER);
    const auto architecture = QSysInfo::buildCpuArchitecture();
    const auto os = QSysInfo::prettyProductName();
    const auto license = QStringLiteral("MITNC-1.0");
    aboutDetails_ = QStringList{
        tr("版本：%1").arg(version),
        tr("CPU 架构：%1").arg(architecture),
        tr("操作系统：%1").arg(os),
        tr("许可协议：%1").arg(license),
    }.join(u'\n');

    auto *heroCard = makeCard(page);
    heroCard->setObjectName("settingsAboutHeroCard");
    auto *heroLayout = qobject_cast<QVBoxLayout *>(heroCard->layout());
    auto *heroRow = new QHBoxLayout;
    heroRow->setSpacing(14);
    auto *icon = new QLabel(heroCard);
    icon->setObjectName("settingsAboutIcon");
    icon->setPixmap(QIcon(QStringLiteral(":/icons/wwmm.png")).pixmap(52, 52));
    icon->setFixedSize(52, 52);
    heroRow->addWidget(icon, 0, Qt::AlignTop);
    auto *heroText = new QVBoxLayout;
    heroText->setSpacing(4);
    auto *nameRow = new QHBoxLayout;
    nameRow->setSpacing(8);
    auto *nameLabel = Dialog::makeLabel(heroCard, name, Text::Primary);
    nameLabel->setObjectName("settingsAboutName");
    auto nameFont = nameLabel->font();
    nameFont.setPixelSize(17);
    nameFont.setWeight(QFont::DemiBold);
    nameLabel->setFont(nameFont);
    nameRow->addWidget(nameLabel, 0, Qt::AlignVCenter);
    auto *versionBadge = Dialog::makeBadge(heroCard, versionTag, Tone::Info);
    versionBadge->setObjectName("settingsAboutVersionBadge");
    nameRow->addWidget(versionBadge, 0, Qt::AlignVCenter);
    nameRow->addStretch(1);
    heroText->addLayout(nameRow);
    auto *subtitle = Dialog::makeLabel(heroCard, tr("局域网低延迟远程桌面控制工具"), Text::Secondary);
    subtitle->setObjectName("settingsAboutSubtitle");
    subtitle->setWordWrap(true);
    heroText->addWidget(subtitle);
    heroRow->addLayout(heroText, 1);
    auto *check = Dialog::makeRoleButton(heroCard, tr("检查更新"), Role::Secondary, 12);
    check->setObjectName("settingsAboutCheckUpdatesButton");
    check->setFixedHeight(30);
    connect(check, &QPushButton::clicked, this, [this] { triggerCheckForUpdates(this); });
    heroRow->addWidget(check, 0, Qt::AlignVCenter);
    heroLayout->addLayout(heroRow);
    layout->addWidget(heroCard);

    auto *infoCard = makeCard(page);
    infoCard->setObjectName("settingsAboutInfoCard");
    auto *infoLayout = qobject_cast<QVBoxLayout *>(infoCard->layout());
    auto *rows = new QGridLayout;
    rows->setColumnStretch(1, 1);
    rows->setHorizontalSpacing(14);
    rows->setVerticalSpacing(0);
    infoLayout->addLayout(rows);
    int row = 0;
    const auto addRow = [this, infoCard, rows, &row](const QString &key, const QString &value,
                                                     const char *objectName) {
        if (row > 0)
            rows->addWidget(Dialog::makeDivider(infoCard), row++, 0, 1, 2);
        auto *keyLabel = Dialog::makeLabel(infoCard, key, Text::Secondary);
        auto *valueLabel = Dialog::makeLabel(infoCard, value, Text::Primary);
        valueLabel->setObjectName(QLatin1StringView(objectName));
        valueLabel->setWordWrap(true);
        valueLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        valueLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
        keyLabel->setContentsMargins(0, 8, 0, 8);
        valueLabel->setContentsMargins(0, 8, 0, 8);
        rows->addWidget(keyLabel, row, 0);
        rows->addWidget(valueLabel, row, 1);
        ++row;
        return valueLabel;
    };
    aboutVersion_ = addRow(tr("当前版本"), version, "settingsAboutVersion");
    Dialog::setMonospaceFont(*aboutVersion_);
    aboutArchitecture_ = addRow(tr("CPU 架构"), architecture, "settingsAboutArchitecture");
    Dialog::setMonospaceFont(*aboutArchitecture_);
    aboutOperatingSystem_ = addRow(tr("操作系统"), os, "settingsAboutOperatingSystem");
    aboutLicense_ = addRow(tr("许可协议"), license, "settingsAboutLicense");

    auto *motto = Dialog::makeLabel(infoCard, tr("知识属于全人类"), Text::Muted);
    motto->setObjectName("settingsAboutMotto");
    motto->setAlignment(Qt::AlignCenter);
    motto->setContentsMargins(0, 10, 0, 4);
    infoLayout->addWidget(motto);
    aboutCopyButton_ = Dialog::makeRoleButton(infoCard, tr("复制版本信息"), Role::Secondary, 12);
    aboutCopyButton_->setObjectName("settingsAboutCopyVersionButton");
    aboutCopyButton_->setFixedHeight(30);
    aboutCopyButton_->setMinimumWidth(120);
    infoLayout->addWidget(aboutCopyButton_, 0, Qt::AlignHCenter);
    aboutCopyFeedback_ = new QTimer(this);
    aboutCopyFeedback_->setSingleShot(true);
    connect(aboutCopyFeedback_, &QTimer::timeout, this, [this] {
        if (aboutCopyButton_)
            aboutCopyButton_->setText(tr("复制版本信息"));
    });
    connect(aboutCopyButton_, &QPushButton::clicked, this, [this, name] {
        QApplication::clipboard()->setText(name + u'\n' + aboutDetails_);
        aboutCopyButton_->setText(tr("已复制"));
        aboutCopyFeedback_->start(1500);
    });
    layout->addWidget(infoCard);
    layout->addStretch(1);
    return page;
}

void SettingsDialog::refreshAboutCopyFeedback()
{
    if (aboutCopyButton_)
        aboutCopyButton_->setText(tr("复制版本信息"));
}

void SettingsDialog::changeEvent(QEvent *event)
{
    QDialog::changeEvent(event);
    if (darkTheme_.has_value() &&
        (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange))
        refreshTheme();
}

bool SettingsDialog::event(QEvent *event)
{
    const bool paletteChanged = event->type() == QEvent::PaletteChange ||
                                event->type() == QEvent::ApplicationPaletteChange;
    const bool handled = QDialog::event(event);
    if (paletteChanged && darkTheme_.has_value())
        refreshTheme();
    return handled;
}

void SettingsDialog::showEvent(QShowEvent *event)
{
    QDialog::showEvent(event);
    selectSection(section_);
}

bool SettingsDialog::eventFilter(QObject *watched, QEvent *event)
{
    if ((watched == settingsMenuFilter_ || watched == virtualDisplayMenuFilter_) &&
        (event->type() == QEvent::ActionAdded || event->type() == QEvent::ActionRemoved)) {
        if (section_ == SettingsSection::Display) {
            QTimer::singleShot(0, this, [this] {
                // 控件销毁期间只处理窗口对象仍完整存活时的菜单变化。
                if (section_ == SettingsSection::Display && panel_.settingsMenu()) {
                    rebuildKeyboardPreferences();
                    syncVirtualDisplay();
                }
            });
        }
    }
    return QDialog::eventFilter(watched, event);
}

void SettingsDialog::refreshTheme()
{
    const bool dark = darkPalette(palette());
    if (darkTheme_ == dark)
        return;
    darkTheme_ = dark;
    const auto &theme = uiTheme(dark);
    if (client_)
        client_->setStyleSheet(Dialog::themeStyleSheet(dark) + settingsExtraStyle(theme));
    if (accountDangerCard_) {
        accountDangerCard_->setStyleSheet(QStringLiteral(
            "QFrame#settingsAccountDangerCard{background:%1;border:1px solid %2;border-radius:10px;}")
            .arg(QLatin1StringView(theme.dangerFill), QLatin1StringView(theme.dangerSoftBorder)));
    }
    if (accountDangerTitle_) {
        accountDangerTitle_->setStyleSheet(QStringLiteral("color:%1;background:transparent;")
                                               .arg(QLatin1StringView(theme.danger)));
    }
    if (accountDangerNote_) {
        accountDangerNote_->setStyleSheet(QStringLiteral("color:%1;font-size:11px;background:transparent;")
                                              .arg(dark ? "#E8BBC5" : "#7D3041"));
    }
    for (auto *widget : findChildren<QWidget *>())
        widget->update();
}

} // namespace wwmm
