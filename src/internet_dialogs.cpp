#include "internet_dialogs.h"
#include "dialog_kit.h"
#include "internet_access.h"
#include "wwmm_theme.h"
#include <QAbstractButton>
#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QClipboard>
#include <QDateTime>
#include <QEvent>
#include <QFontMetrics>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QIntValidator>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QScreen>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QStackedWidget>
#include <QStyle>
#include <QStyleHints>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

namespace wwmm {
namespace {
using Dialog = UnifiedDialog;
using Role = Dialog::ButtonRole;
using Text = Dialog::TextRole;
using Tone = Dialog::Tone;

bool dark(const QWidget *w)
{
    const auto scheme = QGuiApplication::styleHints()->colorScheme();
    return scheme == Qt::ColorScheme::Unknown ? qGray(w->palette().window().color().rgb()) < 128
                                               : scheme == Qt::ColorScheme::Dark;
}

// 与 UnifiedDialog / DevicesPanel 共用的浅色、深色主题令牌。
struct DialogTokens {
    const char *window, *surface, *footer, *input;
    const char *border, *cardBorder, *divider, *inputBorder, *focus;
    const char *text, *secondary, *muted, *accent;
    const char *primary, *primaryHover, *danger, *dangerHover;
    const char *successBg, *successFg, *warningBg, *warningFg, *errorBg, *errorFg;
    const char *infoBg, *infoFg, *disabledText;
    const char *ghostHover, *dangerSoftBorder;
};

const DialogTokens &tokens(bool night)
{
    static const DialogTokens light{
        lightUiTheme.window, lightUiTheme.surface, "#F6F8FC", lightUiTheme.surface,
        lightUiTheme.divider, lightUiTheme.border, "#E4E8EF", "#C3CEDF", lightUiTheme.accent,
        lightUiTheme.text, lightUiTheme.secondary, lightUiTheme.muted, lightUiTheme.accent,
        lightUiTheme.primary, "#194BAE", "#C34748", "#A62C43",
        "#DDF5EC", "#086649", "#FFF1D9", "#8D5100", "#FFE9ED", "#A62C43",
        "#E4EFFF", "#205BCD", "#627087",
        lightUiTheme.ghostHover, lightUiTheme.dangerSoftBorder
    };
    static const DialogTokens nightColors{
        darkUiTheme.window, darkUiTheme.surface, "#192437", "#111C2D",
        darkUiTheme.divider, darkUiTheme.border, "#32425A", darkUiTheme.border, "#74ABFF",
        "#EAF1FC", darkUiTheme.muted, darkUiTheme.disabled, darkUiTheme.accent,
        darkUiTheme.primary, "#2758B9", "#C34748", "#A62C43",
        "#204441", "#67D391", "#473620", "#FFCA83", "#4A2637", "#FFB6C4",
        "#293F62", "#96C4FF", "#93A5C0",
        darkUiTheme.ghostHover, darkUiTheme.dangerSoftBorder
    };
    return night ? nightColors : light;
}

QString color(const char *value)
{
    return QString::fromLatin1(value);
}

// 将 UnifiedDialog 的固定宽度调整到 Penpot 指定的 420 / 440 / 480，并重新锁定高度。
void settleDialogSize(Dialog &dialog, int width)
{
    auto *outer = dialog.layout();
    if (outer)
        outer->setSizeConstraint(QLayout::SetNoConstraint);
    QWidget *client = nullptr;
    if (outer) {
        for (int i = 0; i < outer->count(); ++i) {
            if (auto *widget = outer->itemAt(i)->widget()) {
                client = widget;
                break;
            }
        }
    }
    if (client) {
        client->setFixedWidth(width);
        if (auto *layout = client->layout()) {
            layout->invalidate();
            layout->activate();
        }
    }
    dialog.setMinimumSize(0, 0);
    dialog.setMaximumSize(QWIDGETSIZE_MAX, QWIDGETSIZE_MAX);
    dialog.setFixedWidth(width);
    if (!outer) {
        dialog.adjustSize();
        return;
    }
    outer->invalidate();
    outer->activate();
    dialog.setFixedHeight(qMax(1, outer->sizeHint().height()));
}

// 保留完整 text() 供无障碍与测试读取，绘制时按可用宽度省略。
class ElidedLabel final : public QLabel {
public:
    enum class Ink { Primary, Secondary, Muted, Accent, Danger, Success, Warning };

    ElidedLabel(QWidget *parent, Ink ink = Ink::Secondary) : QLabel(parent), ink_(ink)
    {
        setTextFormat(Qt::PlainText);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    }

    void setInk(Ink ink)
    {
        ink_ = ink;
        update();
    }

    QSize sizeHint() const override
    {
        const int width = fontMetrics().horizontalAdvance(text());
        return {qMin(width, 260), fontMetrics().height() + 2};
    }

    QSize minimumSizeHint() const override
    {
        return {0, fontMetrics().height() + 2};
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        const auto &c = tokens(dark(this));
        QColor paintColor;
        switch (ink_) {
        case Ink::Primary: paintColor = QColor(c.text); break;
        case Ink::Muted: paintColor = QColor(c.muted); break;
        case Ink::Accent: paintColor = QColor(c.accent); break;
        case Ink::Danger: paintColor = QColor(c.errorFg); break;
        case Ink::Success: paintColor = QColor(c.successFg); break;
        case Ink::Warning: paintColor = QColor(c.warningFg); break;
        case Ink::Secondary: default: paintColor = QColor(c.secondary); break;
        }
        QPainter painter(this);
        painter.setPen(paintColor);
        painter.setFont(font());
        const auto area = contentsRect();
        painter.drawText(area, Qt::AlignVCenter | Qt::AlignLeft,
                         fontMetrics().elidedText(text(), Qt::ElideRight, area.width()));
    }

    void changeEvent(QEvent *event) override
    {
        QLabel::changeEvent(event);
        if (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange ||
            event->type() == QEvent::FontChange)
            update();
    }

private:
    Ink ink_;
};

// 复用统一开关控件，保留原有构造签名兼容各弹窗。
class InternetSwitch final : public ToggleSwitch {
public:
    InternetSwitch(QWidget *parent, const QString &title, const char *name)
        : ToggleSwitch(parent, title, QString::fromLatin1(name))
    {
    }
};

QLineEdit *addLabeledInput(QVBoxLayout *layout, QWidget *parent, const QString &title, const char *name,
                           const QString &placeholder = {}, int maxLength = 0)
{
    auto *label = Dialog::makeLabel(parent, title, Text::Primary);
    label->setBuddy(nullptr);
    auto *input = Dialog::makeInput(parent);
    input->setObjectName(QString::fromLatin1(name));
    input->setAccessibleName(title);
    if (!placeholder.isEmpty())
        input->setPlaceholderText(placeholder);
    if (maxLength > 0)
        input->setMaxLength(maxLength);
    label->setBuddy(input);
    layout->addWidget(label);
    layout->addWidget(input);
    return input;
}

// 应用密码输入框与内嵌显示/隐藏按钮的浅/深色令牌，保留焦点蓝框与圆角。
void applySecretFieldStyle(QLineEdit *input, QPushButton *toggle)
{
    const auto &c = tokens(dark(input));
    input->setProperty("secretInput", true);
    input->setStyleSheet(QStringLiteral(
        "QLineEdit[secretInput=\"true\"]{background:%1;color:%2;placeholder-text-color:%3;"
        "border:1px solid %4;border-radius:7px;padding:0 54px 0 10px;"
        "selection-background-color:%5;selection-color:white;}"
        "QLineEdit[secretInput=\"true\"]:focus{border-color:%6;}")
        .arg(color(c.input), color(c.text), color(c.disabledText), color(c.inputBorder),
             color(c.primary), color(c.focus)));
    toggle->setProperty("dialogButton", "ghost");
    toggle->setStyleSheet(QStringLiteral(
        "QPushButton{background:transparent;border:1px solid transparent;border-radius:6px;padding:0 2px;"
        "color:%1;font-size:12px;font-weight:400;}"
        "QPushButton:hover,QPushButton:pressed{background:%2;color:%3;border-color:transparent;}")
        .arg(color(c.secondary), color(c.ghostHover), color(c.accent)));
}

// 创建内嵌在输入框右侧的紧凑文字切换按钮，供所有密码输入框复用。
QPushButton *makeSecretToggle(QLineEdit *input, QWidget *context, const char *toggleName)
{
    auto *toggle = new QPushButton(context);
    toggle->setObjectName(QString::fromLatin1(toggleName));
    toggle->setAutoDefault(false);
    toggle->setCursor(Qt::PointingHandCursor);
    // 按钮只负责切换可见性，避免抢走输入框的键盘焦点。
    toggle->setFocusPolicy(Qt::NoFocus);
    toggle->setFixedHeight(26);
    toggle->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    auto font = toggle->font();
    font.setPixelSize(12);
    toggle->setFont(font);
    const auto showText = QObject::tr("显示");
    const auto hideText = QObject::tr("隐藏");
    toggle->setText(showText);
    toggle->setAccessibleName(QObject::tr("显示密码"));
    const QFontMetrics metrics(toggle->font());
    // 预留两侧文字宽度，切换为「隐藏」时按钮宽度不会变化或被裁切。
    toggle->setMinimumWidth(qMax(38, qMax(metrics.horizontalAdvance(showText),
                                          metrics.horizontalAdvance(hideText)) + 12));

    toggle->setParent(input);
    auto *overlay = new QHBoxLayout(input);
    overlay->setContentsMargins(0, 0, 6, 0);
    overlay->setSpacing(0);
    overlay->addStretch(1);
    overlay->addWidget(toggle, 0, Qt::AlignVCenter);
    QObject::connect(toggle, &QPushButton::clicked, input, [input, toggle] {
        const bool hidden = input->echoMode() == QLineEdit::Password;
        input->setEchoMode(hidden ? QLineEdit::Normal : QLineEdit::Password);
        toggle->setText(hidden ? QObject::tr("隐藏") : QObject::tr("显示"));
        toggle->setAccessibleName(hidden ? QObject::tr("隐藏密码") : QObject::tr("显示密码"));
        input->setFocus();
    });
    applySecretFieldStyle(input, toggle);
    if (auto *dialog = qobject_cast<UnifiedDialog *>(context->window())) {
        QObject::connect(dialog, &UnifiedDialog::themeChanged, toggle, [input, toggle] {
            applySecretFieldStyle(input, toggle);
        });
    }
    return toggle;
}

QLineEdit *addSecretInput(QVBoxLayout *layout, QWidget *parent, const QString &title, const char *name,
                          const char *toggleName, QPushButton **toggleOut)
{
    auto *label = Dialog::makeLabel(parent, title, Text::Primary);
    auto *input = Dialog::makeInput(parent);
    input->setObjectName(QString::fromLatin1(name));
    input->setAccessibleName(title);
    input->setEchoMode(QLineEdit::Password);
    input->setMaxLength(128);
    label->setBuddy(input);
    auto *toggle = makeSecretToggle(input, parent, toggleName);
    layout->addWidget(label);
    layout->addWidget(input);
    if (toggleOut)
        *toggleOut = toggle;
    return input;
}

QLineEdit *addVerificationCodeInput(QVBoxLayout *layout, QWidget *parent, const QString &title,
                                    const char *name, const char *sendName, QPushButton **sendOut)
{
    auto *label = Dialog::makeLabel(parent, title, Text::Primary);
    auto *row = new QHBoxLayout;
    row->setSpacing(6);
    auto *input = Dialog::makeInput(parent);
    input->setObjectName(QString::fromLatin1(name));
    input->setAccessibleName(title);
    input->setPlaceholderText(QObject::tr("6 位验证码"));
    input->setInputMethodHints(Qt::ImhDigitsOnly);
    input->setMaxLength(32);
    Dialog::setMonospaceFont(*input);
    label->setBuddy(input);
    QObject::connect(input, &QLineEdit::textChanged, input, [input](const QString &text) {
        QString digits;
        for (const QChar ch : text) {
            if (ch.isDigit())
                digits += ch;
            if (digits.size() == 6)
                break;
        }
        if (digits != text) {
            const QSignalBlocker block(input);
            input->setText(digits);
        }
    });
    auto *send = new QPushButton(parent);
    send->setObjectName(QString::fromLatin1(sendName));
    send->setProperty("dialogButton", "secondary");
    send->setAutoDefault(false);
    send->setCursor(Qt::PointingHandCursor);
    send->setFixedHeight(34);
    send->setMinimumWidth(112);
    auto font = send->font();
    font.setPixelSize(12);
    send->setFont(font);
    send->setText(QObject::tr("获取验证码"));
    send->setAccessibleName(QObject::tr("获取邮箱验证码"));
    row->addWidget(input, 1);
    row->addWidget(send);
    layout->addWidget(label);
    layout->addLayout(row);
    if (sendOut)
        *sendOut = send;
    return input;
}

QLabel *makeMessageLabel(QWidget *parent, const char *name)
{
    auto *label = Dialog::makeLabel(parent, {}, Text::Primary);
    label->setObjectName(QString::fromLatin1(name));
    label->setWordWrap(true);
    label->setVisible(false);
    return label;
}

void applyMessageColor(QLabel *label, int tone)
{
    if (!label)
        return;
    const auto &c = tokens(dark(label));
    const char *fg = c.text;
    switch (tone) {
    case 1: fg = c.successFg; break;
    case 2: fg = c.warningFg; break;
    case 3: fg = c.errorFg; break;
    case 4: fg = c.infoFg; break;
    default: break;
    }
    label->setStyleSheet(QStringLiteral("QLabel{color:%1;}").arg(color(fg)));
}

enum class MessageTone { None = 0, Success = 1, Warning = 2, Error = 3, Info = 4 };

void setMessage(QLabel *label, const QString &text, MessageTone tone)
{
    if (!label)
        return;
    label->setText(text);
    label->setProperty("accountMessageTone", int(tone));
    label->setVisible(!text.isEmpty());
    applyMessageColor(label, int(tone));
}

bool validEmail(const QString &email)
{
    static const QRegularExpression pattern(QStringLiteral("^[^\\s@]+@[^\\s@]+\\.[^\\s@]+$"));
    return !email.isEmpty() && email.size() <= 254 && pattern.match(email).hasMatch();
}

QString shortModeText(AccessMode mode)
{
    switch (mode) {
    case AccessMode::FixedPassword:
        return QObject::tr("安全密码");
    case AccessMode::OneTimePassword:
        return QObject::tr("动态密码");
    case AccessMode::Direct:
    default:
        return QObject::tr("免密码");
    }
}

QString menuModeText(AccessMode mode)
{
    switch (mode) {
    case AccessMode::FixedPassword:
        return QObject::tr("固定安全密码");
    case AccessMode::OneTimePassword:
        return QObject::tr("一次性动态密码");
    case AccessMode::Direct:
    default:
        return QObject::tr("免密码直连");
    }
}

QString formatRelativeTime(qint64 timestamp)
{
    if (timestamp <= 0)
        return {};
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    const qint64 delta = qMax<qint64>(0, now - timestamp);
    if (delta < 60)
        return QObject::tr("刚刚");
    if (delta < 3600)
        return QObject::tr("%1 分钟前").arg(delta / 60);
    if (delta < 86400)
        return QObject::tr("%1 小时前").arg(delta / 3600);
    return QObject::tr("%1 天前").arg(delta / 86400);
}

// ---------------------------------------------------------------------------
// 账号 · 05 / 06 / 07：登录、注册、重置密码三视图弹窗
// ---------------------------------------------------------------------------
class AccountAuthDialog final : public Dialog {
public:
    AccountAuthDialog(QWidget *owner, InternetAccess &access, int initialTab)
        : Dialog(owner, Width::Compact, tr("账号")), access_(access)
    {
        setObjectName("accountAuthDialog");
        setAttribute(Qt::WA_DeleteOnClose);
        auto *card = addCard(QMargins(16, 14, 16, 14), 8);
        auto *surface = card->parentWidget();
        segments_ = new SegmentedControl(surface);
        segments_->setObjectName("accountAuthSegments");
        segments_->addSegment(tr("登录"), "accountAuthSegmentLogin", 0);
        segments_->addSegment(tr("注册"), "accountAuthSegmentRegister", 1);
        segments_->addSegment(tr("重置密码"), "accountAuthSegmentReset", 2);
        card->addWidget(segments_);
        stack_ = new QStackedWidget(surface);
        stack_->setObjectName("accountAuthStack");
        card->addWidget(stack_);

        // Tab 0：登录账号
        auto *login = new QWidget(stack_);
        login->setObjectName("accountLoginTab");
        auto *loginLayout = new QVBoxLayout(login);
        loginLayout->setContentsMargins(0, 0, 0, 0);
        loginLayout->setSpacing(8);
        loginEmail_ = addLabeledInput(loginLayout, login, tr("邮箱"), "accountEmailInput",
                                      tr("name@example.com"), 254);
        loginEmail_->setInputMethodHints(Qt::ImhEmailCharactersOnly | Qt::ImhNoAutoUppercase);
        loginPassword_ = addSecretInput(loginLayout, login, tr("密码"), "accountPasswordInput",
                                        "accountPasswordToggle", nullptr);
        auto *forgotRow = new QHBoxLayout;
        forgotRow->setContentsMargins(0, 0, 0, 0);
        forgotButton_ = Dialog::makeRoleButton(login, tr("忘记密码？"), Role::Ghost, 12);
        forgotButton_->setObjectName("accountForgotButton");
        forgotButton_->setAccessibleName(tr("忘记密码？"));
        forgotButton_->setFixedHeight(28);
        forgotRow->addWidget(forgotButton_);
        forgotRow->addStretch(1);
        loginLayout->addLayout(forgotRow);
        loginMessage_ = makeMessageLabel(login, "accountLoginMessage");
        loginLayout->addWidget(loginMessage_);
        loginLayout->addStretch(1);
        stack_->addWidget(login);

        // Tab 1：注册账号
        auto *reg = new QWidget(stack_);
        reg->setObjectName("accountRegisterTab");
        auto *regLayout = new QVBoxLayout(reg);
        regLayout->setContentsMargins(0, 0, 0, 0);
        regLayout->setSpacing(8);
        registerEmail_ = addLabeledInput(regLayout, reg, tr("邮箱"), "registerEmailInput",
                                         tr("name@example.com"), 254);
        registerEmail_->setInputMethodHints(Qt::ImhEmailCharactersOnly | Qt::ImhNoAutoUppercase);
        registerCode_ = addVerificationCodeInput(regLayout, reg, tr("邮箱验证码"), "registerCodeInput",
                                                "registerSendCodeButton", &registerSendButton_);
        registerPassword_ = addSecretInput(regLayout, reg, tr("设置密码"), "registerPasswordInput",
                                           "registerPasswordToggle", nullptr);
        registerPassword_->setPlaceholderText(tr("8~128 位密码"));
        registerNickname_ = addLabeledInput(regLayout, reg, tr("昵称（可选）"), "registerNicknameInput",
                                            tr("显示在设备列表中的称呼"), 64);
        registerMessage_ = makeMessageLabel(reg, "accountRegisterMessage");
        regLayout->addWidget(registerMessage_);
        regLayout->addStretch(1);
        stack_->addWidget(reg);

        // Tab 2：重置密码
        auto *reset = new QWidget(stack_);
        reset->setObjectName("accountResetTab");
        auto *resetLayout = new QVBoxLayout(reset);
        resetLayout->setContentsMargins(0, 0, 0, 0);
        resetLayout->setSpacing(8);
        resetEmail_ = addLabeledInput(resetLayout, reset, tr("注册邮箱"), "resetEmailInput",
                                      tr("name@example.com"), 254);
        resetEmail_->setInputMethodHints(Qt::ImhEmailCharactersOnly | Qt::ImhNoAutoUppercase);
        resetCode_ = addVerificationCodeInput(resetLayout, reset, tr("邮箱验证码"), "resetCodeInput",
                                             "resetSendCodeButton", &resetSendButton_);
        resetPassword_ = addSecretInput(resetLayout, reset, tr("新密码"), "resetPasswordInput",
                                        "resetPasswordToggle", nullptr);
        resetPassword_->setPlaceholderText(tr("8~128 位新密码"));
        warnings_.append(new QFrame(reset));
        auto *warning = warnings_.last();
        warning->setObjectName("accountResetWarning");
        warning->setAttribute(Qt::WA_StyledBackground);
        auto *warningLayout = new QVBoxLayout(warning);
        warningLayout->setContentsMargins(10, 8, 10, 8);
        auto *warningLabel = Dialog::makeLabel(warning, tr("重置密码成功后，当前账号在其他设备上的登录会话将自动退出"),
                                               Text::Primary);
        warningLabel->setObjectName("accountResetWarningLabel");
        warningLabel->setWordWrap(true);
        warningLayout->addWidget(warningLabel);
        resetLayout->addWidget(warning);
        resetMessage_ = makeMessageLabel(reset, "accountResetMessage");
        resetLayout->addWidget(resetMessage_);
        resetLayout->addStretch(1);
        stack_->addWidget(reset);

        // 底栏：左侧链接与右侧取消/主按钮按当前视图显示。
        toRegister_ = addFooterButton(tr("没有账号？去注册"), Role::Ghost, Side::Left);
        toRegister_->setObjectName("accountToRegisterButton");
        toLogin_ = addFooterButton(tr("已有账号？去登录"), Role::Ghost, Side::Left);
        toLogin_->setObjectName("accountToLoginButton");
        resetToLogin_ = addFooterButton(tr("返回登录"), Role::Ghost, Side::Left);
        resetToLogin_->setObjectName("accountResetToLoginButton");
        cancel_ = addFooterButton(tr("取消"), Role::Secondary);
        cancel_->setObjectName("accountAuthCancel");
        loginSubmit_ = addFooterButton(tr("登录"), Role::Primary);
        loginSubmit_->setObjectName("accountLoginSubmit");
        registerSubmit_ = addFooterButton(tr("注册并登录"), Role::Primary);
        registerSubmit_->setObjectName("accountRegisterSubmit");
        resetSubmit_ = addFooterButton(tr("确认重置"), Role::Primary);
        resetSubmit_->setObjectName("accountResetSubmit");

        registerCountdown_ = new QTimer(this);
        registerCountdown_->setInterval(1000);
        resetCountdown_ = new QTimer(this);
        resetCountdown_->setInterval(1000);
        connect(registerCountdown_, &QTimer::timeout, this, [this] {
            if (--registerSecondsLeft_ > 0) {
                registerSendButton_->setText(tr("%1s 后重发").arg(registerSecondsLeft_));
            } else {
                registerCountdown_->stop();
                registerSendButton_->setText(tr("获取验证码"));
                registerSendButton_->setEnabled(true);
            }
        });
        connect(resetCountdown_, &QTimer::timeout, this, [this] {
            if (--resetSecondsLeft_ > 0) {
                resetSendButton_->setText(tr("%1s 后重发").arg(resetSecondsLeft_));
            } else {
                resetCountdown_->stop();
                resetSendButton_->setText(tr("获取验证码"));
                resetSendButton_->setEnabled(true);
            }
        });

        connect(forgotButton_, &QPushButton::clicked, this, [this] {
            const auto email = loginEmail_->text().trimmed();
            if (!email.isEmpty())
                resetEmail_->setText(email);
            showTab(2);
            if (resetEmail_->text().trimmed().isEmpty())
                resetEmail_->setFocus();
            else
                resetCode_->setFocus();
        });
        connect(toRegister_, &QPushButton::clicked, this, [this] {
            const auto email = loginEmail_->text().trimmed();
            if (!email.isEmpty())
                registerEmail_->setText(email);
            showTab(1);
            registerEmail_->setFocus();
        });
        connect(toLogin_, &QPushButton::clicked, this, [this] {
            const auto email = registerEmail_->text().trimmed();
            if (!email.isEmpty())
                loginEmail_->setText(email);
            showTab(0);
            loginPassword_->setFocus();
        });
        connect(resetToLogin_, &QPushButton::clicked, this, [this] {
            const auto email = resetEmail_->text().trimmed();
            if (!email.isEmpty())
                loginEmail_->setText(email);
            showTab(0);
            loginPassword_->setFocus();
        });
        connect(cancel_, &QPushButton::clicked, this, &QDialog::reject);
        connect(segments_, &SegmentedControl::currentChanged, this, [this](int index) {
            if (stack_ && stack_->currentIndex() != index)
                showTab(index);
        });
        connect(loginSubmit_, &QPushButton::clicked, this, &AccountAuthDialog::submitLogin);
        connect(registerSubmit_, &QPushButton::clicked, this, &AccountAuthDialog::submitRegister);
        connect(resetSubmit_, &QPushButton::clicked, this, &AccountAuthDialog::submitReset);
        connect(loginEmail_, &QLineEdit::returnPressed, this, [this] { loginPassword_->setFocus(); });
        connect(loginPassword_, &QLineEdit::returnPressed, loginSubmit_, &QPushButton::click);
        connect(registerCode_, &QLineEdit::returnPressed, this, [this] { registerPassword_->setFocus(); });
        connect(registerNickname_, &QLineEdit::returnPressed, registerSubmit_, &QPushButton::click);
        connect(resetCode_, &QLineEdit::returnPressed, this, [this] { resetPassword_->setFocus(); });
        connect(resetPassword_, &QLineEdit::returnPressed, resetSubmit_, &QPushButton::click);
        connect(registerSendButton_, &QPushButton::clicked, this, [this] {
            requestEmailCode(registerEmail_, registerSendButton_, "register", 1);
        });
        connect(resetSendButton_, &QPushButton::clicked, this, [this] {
            requestEmailCode(resetEmail_, resetSendButton_, "reset_password", 2);
        });
        connect(&access_, &InternetAccess::accountActionFinished, this, &AccountAuthDialog::handleActionFinished);
        connect(&access_, &InternetAccess::accountSessionExpired, this, [this](const QString &message) {
            showTab(0);
            setMessage(loginMessage_, message.isEmpty() ? tr("账号登录已失效，请重新登录") : message,
                       MessageTone::Error);
            settleDialogSize(*this, 420);
        });
        connect(this, &Dialog::themeChanged, this, [this] {
            for (auto *label : {loginMessage_, registerMessage_, resetMessage_})
                if (label)
                    applyMessageColor(label, label->property("accountMessageTone").toInt());
            applyCustomTheme();
        });
        applyCustomTheme();
        showTab(initialTab);
    }

    void showTab(int index)
    {
        index = qBound(0, index, 2);
        stack_->setCurrentIndex(index);
        if (segments_)
            segments_->setCurrentId(index);
        for (auto *label : {loginMessage_, registerMessage_, resetMessage_})
            setMessage(label, {}, MessageTone::None);
        forgotButton_->setVisible(index == 0);
        toRegister_->setVisible(index == 0);
        toLogin_->setVisible(index == 1);
        resetToLogin_->setVisible(index == 2);
        loginSubmit_->setVisible(index == 0);
        registerSubmit_->setVisible(index == 1);
        resetSubmit_->setVisible(index == 2);
        cancel_->setVisible(true);
        if (index == 0) {
            setWindowTitle(tr("登录账号"));
            setHeader(Icon::None, tr("登录账号"), tr("使用邮箱和密码登录 WWMM 账号"));
        } else if (index == 1) {
            setWindowTitle(tr("注册账号"));
            setHeader(Icon::None, tr("注册账号"), tr("验证邮箱后创建账号并登录"));
        } else {
            setWindowTitle(tr("重置密码"));
            setHeader(Icon::None, tr("重置密码"), tr("通过邮箱验证码设置新密码"));
        }
        settleDialogSize(*this, 420);
    }

private:
    void applyCustomTheme()
    {
        const auto &c = tokens(dark(this));
        for (auto *warning : warnings_) {
            warning->setStyleSheet(QStringLiteral(
                "QFrame#accountResetWarning{background:%1;border:1px solid %2;border-radius:7px;}"
                "QLabel#accountResetWarningLabel{color:%3;}")
                .arg(color(c.warningBg), color(c.warningFg), color(c.warningFg)));
        }
    }

    void setBusy(const QString &action, QPushButton *submit, const QString &busyText)
    {
        busyAction_ = action;
        for (auto *button : {loginSubmit_, registerSubmit_, resetSubmit_})
            button->setEnabled(false);
        submit->setText(busyText);
        submit->setEnabled(false);
    }

    void clearBusy()
    {
        busyAction_.clear();
        loginSubmit_->setText(tr("登录"));
        registerSubmit_->setText(tr("注册并登录"));
        resetSubmit_->setText(tr("确认重置"));
        for (auto *button : {loginSubmit_, registerSubmit_, resetSubmit_})
            button->setEnabled(true);
    }

    void requestEmailCode(QLineEdit *emailInput, QPushButton *sendButton, const QString &purpose, int tab)
    {
        const auto email = emailInput->text().trimmed();
        if (!validEmail(email)) {
            showTabForError(tab, tr("请输入有效的邮箱地址。"));
            emailInput->setFocus();
            return;
        }
        if (!sendButton->isEnabled())
            return;
        pendingCodePurpose_ = purpose;
        sendButton->setEnabled(false);
        sendButton->setText(tr("发送中…"));
        access_.sendEmailCode(email, purpose);
    }

    void startCodeCountdown(bool forReset)
    {
        auto *timer = forReset ? resetCountdown_ : registerCountdown_;
        auto *button = forReset ? resetSendButton_ : registerSendButton_;
        int &seconds = forReset ? resetSecondsLeft_ : registerSecondsLeft_;
        seconds = 60;
        button->setEnabled(false);
        button->setText(tr("%1s 后重发").arg(seconds));
        timer->start(1000);
    }

    void showTabForError(int tab, const QString &message)
    {
        showTab(tab);
        auto *label = tab == 0 ? loginMessage_ : tab == 1 ? registerMessage_ : resetMessage_;
        setMessage(label, message, MessageTone::Error);
        settleDialogSize(*this, 420);
    }

    void submitLogin()
    {
        if (!busyAction_.isEmpty())
            return;
        const auto email = loginEmail_->text().trimmed();
        if (!validEmail(email)) {
            showTabForError(0, tr("请输入有效的邮箱地址。"));
            loginEmail_->setFocus();
            return;
        }
        if (loginPassword_->text().isEmpty()) {
            showTabForError(0, tr("请输入密码。"));
            loginPassword_->setFocus();
            return;
        }
        showTab(0);
        setBusy("account.login", loginSubmit_, tr("登录中…"));
        access_.loginAccount(email, loginPassword_->text());
    }

    void submitRegister()
    {
        if (!busyAction_.isEmpty())
            return;
        const auto email = registerEmail_->text().trimmed();
        if (!validEmail(email)) {
            showTabForError(1, tr("请输入有效的邮箱地址。"));
            registerEmail_->setFocus();
            return;
        }
        if (registerCode_->text().size() != 6) {
            showTabForError(1, tr("请输入 6 位邮箱验证码。"));
            registerCode_->setFocus();
            return;
        }
        if (registerPassword_->text().isEmpty()) {
            showTabForError(1, tr("请输入要设置的密码。"));
            registerPassword_->setFocus();
            return;
        }
        showTab(1);
        setBusy("account.register", registerSubmit_, tr("注册中…"));
        access_.registerAccount(email, registerPassword_->text(), registerCode_->text(),
                                registerNickname_->text().trimmed());
    }

    void submitReset()
    {
        if (!busyAction_.isEmpty())
            return;
        const auto email = resetEmail_->text().trimmed();
        if (!validEmail(email)) {
            showTabForError(2, tr("请输入有效的注册邮箱。"));
            resetEmail_->setFocus();
            return;
        }
        if (resetCode_->text().size() != 6) {
            showTabForError(2, tr("请输入 6 位邮箱验证码。"));
            resetCode_->setFocus();
            return;
        }
        if (resetPassword_->text().isEmpty()) {
            showTabForError(2, tr("请输入新密码。"));
            resetPassword_->setFocus();
            return;
        }
        showTab(2);
        setBusy("account.resetPassword", resetSubmit_, tr("重置中…"));
        access_.resetPassword(email, resetCode_->text(), resetPassword_->text());
    }

    void handleActionFinished(const QString &action, bool ok, const QString &code, const QString &message)
    {
        Q_UNUSED(code);
        if (action == QStringLiteral("account.sendCode")) {
            const bool forReset = pendingCodePurpose_ == QStringLiteral("reset_password") ||
                                  (pendingCodePurpose_.isEmpty() && stack_->currentIndex() == 2);
            pendingCodePurpose_.clear();
            auto *button = forReset ? resetSendButton_ : registerSendButton_;
            auto *label = forReset ? resetMessage_ : registerMessage_;
            const int tab = forReset ? 2 : 1;
            if (ok) {
                showTab(tab == 2 ? 2 : 1);
                setMessage(label, tr("验证码已发送，请查收邮箱。"), MessageTone::Info);
                startCodeCountdown(forReset);
            } else {
                button->setEnabled(true);
                button->setText(tr("获取验证码"));
                showTabForError(tab, message.isEmpty() ? tr("验证码发送失败，请稍后重试。") : message);
                return;
            }
            settleDialogSize(*this, 420);
            return;
        }
        if (action == QStringLiteral("account.login")) {
            clearBusy();
            if (ok) {
                loginPassword_->clear();
                accept();
            } else {
                showTabForError(0, message.isEmpty() ? tr("登录失败，请检查邮箱和密码。") : message);
            }
            return;
        }
        if (action == QStringLiteral("account.register")) {
            clearBusy();
            if (ok) {
                registerPassword_->clear();
                registerCode_->clear();
                accept();
            } else {
                showTabForError(1, message.isEmpty() ? tr("注册失败，请稍后重试。") : message);
            }
            return;
        }
        if (action == QStringLiteral("account.resetPassword")) {
            clearBusy();
            if (ok) {
                const auto email = resetEmail_->text().trimmed();
                resetCode_->clear();
                resetPassword_->clear();
                if (!email.isEmpty())
                    loginEmail_->setText(email);
                loginPassword_->clear();
                showTab(0);
                setMessage(loginMessage_, tr("密码重置成功，请使用新密码登录。"), MessageTone::Success);
                loginPassword_->setFocus();
                settleDialogSize(*this, 420);
            } else {
                showTabForError(2, message.isEmpty() ? tr("重置密码失败，请稍后重试。") : message);
            }
        }
    }

    InternetAccess &access_;
    SegmentedControl *segments_ = nullptr;
    QStackedWidget *stack_ = nullptr;
    QLineEdit *loginEmail_ = nullptr, *loginPassword_ = nullptr;
    QLineEdit *registerEmail_ = nullptr, *registerCode_ = nullptr, *registerPassword_ = nullptr,
              *registerNickname_ = nullptr;
    QLineEdit *resetEmail_ = nullptr, *resetCode_ = nullptr, *resetPassword_ = nullptr;
    QPushButton *forgotButton_ = nullptr, *registerSendButton_ = nullptr, *resetSendButton_ = nullptr;
    QPushButton *toRegister_ = nullptr, *toLogin_ = nullptr, *resetToLogin_ = nullptr;
    QPushButton *cancel_ = nullptr, *loginSubmit_ = nullptr, *registerSubmit_ = nullptr, *resetSubmit_ = nullptr;
    QLabel *loginMessage_ = nullptr, *registerMessage_ = nullptr, *resetMessage_ = nullptr;
    QList<QFrame *> warnings_;
    QTimer *registerCountdown_ = nullptr, *resetCountdown_ = nullptr;
    int registerSecondsLeft_ = 0, resetSecondsLeft_ = 0;
    QString busyAction_, pendingCodePurpose_;
};

// ---------------------------------------------------------------------------
// 账号 · 08：本机远程访问验证设置
// ---------------------------------------------------------------------------
class AccountAccessModeDialog final : public Dialog {
public:
    AccountAccessModeDialog(QWidget *owner, InternetAccess &access)
        : Dialog(owner, Width::Standard, tr("本机远程访问验证设置")), access_(access)
    {
        setObjectName("accountAccessModeDialog");
        setAttribute(Qt::WA_DeleteOnClose);
        setHeader(Icon::None, tr("本机远程访问验证设置"), tr("控制同账号设备访问本机时的验证方式"));

        // 顶部总开关卡片
        auto *switchCard = addCard(QMargins(14, 12, 14, 12), 4);
        auto *switchSurface = switchCard->parentWidget();
        switchSurface->setObjectName("accountAllowControlCard");
        allowSwitch_ = new InternetSwitch(switchSurface, tr("允许同账号设备控制本机"), "accountAllowControlSwitch");
        switchCard->addWidget(allowSwitch_);
        auto *switchNote = Dialog::makeLabel(switchSurface, tr("关闭后，同账号设备无法查看或控制本机。"), Text::Secondary);
        switchNote->setWordWrap(true);
        switchCard->addWidget(switchNote);

        // 三选一访问模式卡片
        auto *directCardLayout = addCard(QMargins(14, 12, 14, 12), 4);
        directCard_ = qobject_cast<QFrame *>(directCardLayout->parentWidget());
        directCard_->setObjectName("accountModeDirectCard");
        auto *directRow = new QHBoxLayout;
        directRow->setSpacing(8);
        directRadio_ = new QRadioButton(tr("无需密码 · 同账号直接访问"), directCard_);
        directRadio_->setObjectName("modeDirectRadio");
        directRadio_->setAccessibleName(tr("无需密码 · 同账号直接访问"));
        directRow->addWidget(directRadio_);
        auto *defaultBadge = Dialog::makeBadge(directCard_, tr("默认"), Tone::Success);
        defaultBadge->setObjectName("modeDirectDefaultBadge");
        directRow->addWidget(defaultBadge);
        directRow->addStretch(1);
        directCardLayout->addLayout(directRow);
        auto *directNote = Dialog::makeLabel(directCard_, tr("同账号登录的设备可直接查看或控制本机，无需输入密码。"),
                                             Text::Secondary);
        directNote->setWordWrap(true);
        directCardLayout->addWidget(directNote);

        auto *fixedCardLayout = addCard(QMargins(14, 12, 14, 12), 6);
        fixedCard_ = qobject_cast<QFrame *>(fixedCardLayout->parentWidget());
        fixedCard_->setObjectName("accountModeFixedCard");
        fixedRadio_ = new QRadioButton(tr("固定安全密码验证"), fixedCard_);
        fixedRadio_->setObjectName("modeFixedRadio");
        fixedRadio_->setAccessibleName(tr("固定安全密码验证"));
        fixedCardLayout->addWidget(fixedRadio_);
        auto *fixedNote = Dialog::makeLabel(fixedCard_, tr("同账号设备需要输入本机设置的安全密码。"), Text::Secondary);
        fixedNote->setWordWrap(true);
        fixedCardLayout->addWidget(fixedNote);
        fixedFields_ = new QWidget(fixedCard_);
        fixedFields_->setObjectName("fixedPasswordFields");
        auto *fixedLayout = new QVBoxLayout(fixedFields_);
        fixedLayout->setContentsMargins(20, 2, 0, 0);
        fixedLayout->setSpacing(6);
        fixedPasswordInput_ = addSecretInput(fixedLayout, fixedFields_, tr("安全密码"), "fixedPasswordInput",
                                             "fixedPasswordToggle", nullptr);
        fixedPasswordConfirmInput_ = addSecretInput(fixedLayout, fixedFields_, tr("确认安全密码"),
                                                    "fixedPasswordConfirmInput", "fixedPasswordConfirmToggle", nullptr);
        const bool hasFixed = access_.hasFixedPassword();
        fixedPasswordInput_->setPlaceholderText(hasFixed ? tr("留空则保持当前密码不变") : tr("请输入 4~64 位安全密码"));
        fixedPasswordConfirmInput_->setPlaceholderText(hasFixed ? tr("留空则保持当前密码不变") : tr("请再次输入安全密码"));
        fixedCardLayout->addWidget(fixedFields_);

        auto *oneTimeCardLayout = addCard(QMargins(14, 12, 14, 12), 6);
        oneTimeCard_ = qobject_cast<QFrame *>(oneTimeCardLayout->parentWidget());
        oneTimeCard_->setObjectName("accountModeOneTimeCard");
        oneTimeRadio_ = new QRadioButton(tr("一次性动态密码验证（自动生成）"), oneTimeCard_);
        oneTimeRadio_->setObjectName("modeOneTimeRadio");
        oneTimeRadio_->setAccessibleName(tr("一次性动态密码验证（自动生成）"));
        oneTimeCardLayout->addWidget(oneTimeRadio_);
        auto *oneTimeNote = Dialog::makeLabel(oneTimeCard_, tr("本机生成 6 位动态码，每次连接使用后立即作废。"),
                                              Text::Secondary);
        oneTimeNote->setWordWrap(true);
        oneTimeCardLayout->addWidget(oneTimeNote);
        oneTimeFields_ = new QWidget(oneTimeCard_);
        oneTimeFields_->setObjectName("oneTimePasswordFields");
        auto *oneTimeLayout = new QVBoxLayout(oneTimeFields_);
        oneTimeLayout->setContentsMargins(20, 2, 0, 0);
        oneTimeLayout->setSpacing(6);
        auto *codeRow = new QHBoxLayout;
        codeRow->setSpacing(8);
        oneTimeCodeLabel_ = new QLabel(oneTimeFields_);
        oneTimeCodeLabel_->setObjectName("oneTimeCodeLabel");
        oneTimeCodeLabel_->setAccessibleName(tr("本机一次性动态密码"));
        oneTimeCodeLabel_->setAlignment(Qt::AlignCenter);
        UnifiedDialog::setMonospaceFont(*oneTimeCodeLabel_);
        auto codeFont = oneTimeCodeLabel_->font();
        codeFont.setPixelSize(25);
        codeFont.setWeight(QFont::DemiBold);
        codeFont.setLetterSpacing(QFont::AbsoluteSpacing, 4);
        oneTimeCodeLabel_->setFont(codeFont);
        oneTimeCodeLabel_->setMinimumHeight(40);
        codeRow->addWidget(oneTimeCodeLabel_, 1);
        oneTimeCountdownLabel_ = Dialog::makeLabel(oneTimeFields_, {}, Text::Secondary);
        oneTimeCountdownLabel_->setObjectName("oneTimeCountdownLabel");
        oneTimeCountdownLabel_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        oneTimeCountdownLabel_->setMinimumWidth(92);
        codeRow->addWidget(oneTimeCountdownLabel_);
        oneTimeLayout->addLayout(codeRow);
        auto *oneTimeButtons = new QHBoxLayout;
        oneTimeButtons->setSpacing(8);
        copyOneTimeCodeButton_ = Dialog::makeRoleButton(oneTimeFields_, tr("复制"), Role::Secondary, 12);
        copyOneTimeCodeButton_->setObjectName("copyOneTimeCodeButton");
        copyOneTimeCodeButton_->setFixedHeight(28);
        copyOneTimeCodeButton_->setMinimumWidth(64);
        refreshOneTimeCodeButton_ = Dialog::makeRoleButton(oneTimeFields_, tr("立即换码"), Role::Secondary, 12);
        refreshOneTimeCodeButton_->setObjectName("refreshOneTimeCodeButton");
        refreshOneTimeCodeButton_->setFixedHeight(28);
        refreshOneTimeCodeButton_->setMinimumWidth(84);
        oneTimeButtons->addWidget(copyOneTimeCodeButton_);
        oneTimeButtons->addWidget(refreshOneTimeCodeButton_);
        oneTimeButtons->addStretch(1);
        oneTimeLayout->addLayout(oneTimeButtons);
        oneTimeCardLayout->addWidget(oneTimeFields_);

        errorLabel_ = addBodyNote({});
        errorLabel_->setObjectName("accessModeErrorLabel");
        errorLabel_->setWordWrap(true);
        errorLabel_->setVisible(false);
        privacyLabel_ = addBodyNote(tr("固定密码与动态密码均仅在被控端本地保存与端到端校验，服务器无法获取"),
                                    Text::Secondary);
        privacyLabel_->setObjectName("accessModePrivacyBar");
        privacyLabel_->setWordWrap(true);
        privacyLabel_->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);

        auto *cancel = addFooterButton(tr("取消"), Role::Secondary);
        cancel->setObjectName("cancelAccessModeButton");
        saveButton_ = addFooterButton(tr("保存设置"), Role::Primary);
        saveButton_->setObjectName("saveAccessModeButton");

        // 初始状态来自当前策略；未登录时默认关闭被控开关。
        allowSwitch_->setChecked(access_.receiving());
        const auto mode = access_.accessMode();
        auto *group = new QButtonGroup(this);
        group->setExclusive(true);
        group->addButton(directRadio_, int(AccessMode::Direct));
        group->addButton(fixedRadio_, int(AccessMode::FixedPassword));
        group->addButton(oneTimeRadio_, int(AccessMode::OneTimePassword));
        if (mode == AccessMode::FixedPassword)
            fixedRadio_->setChecked(true);
        else if (mode == AccessMode::OneTimePassword)
            oneTimeRadio_->setChecked(true);
        else
            directRadio_->setChecked(true);

        copyFeedback_ = new QTimer(this);
        copyFeedback_->setSingleShot(true);
        copyFeedback_->setInterval(1500);
        connect(copyFeedback_, &QTimer::timeout, this, [this] { copyOneTimeCodeButton_->setText(tr("复制")); });

        if (oneTimeRadio_->isChecked() && access_.oneTimePassword().isEmpty())
            access_.refreshOneTimePassword();

        connect(allowSwitch_, &QCheckBox::toggled, this, [this] { updateStates(); });
        connect(group, &QButtonGroup::idClicked, this, [this](int) { updateStates(); });
        for (auto *radio : {directRadio_, fixedRadio_, oneTimeRadio_}) {
            connect(radio, &QRadioButton::toggled, this, [this](bool checked) {
                if (checked)
                    updateStates();
            });
        }
        connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
        connect(saveButton_, &QPushButton::clicked, this, &AccountAccessModeDialog::save);
        connect(copyOneTimeCodeButton_, &QPushButton::clicked, this, [this] {
            ensureOneTimeCode();
            const auto code = access_.oneTimePassword();
            if (code.isEmpty())
                return;
            QApplication::clipboard()->setText(code);
            copyOneTimeCodeButton_->setText(tr("已复制"));
            copyFeedback_->start();
        });
        connect(refreshOneTimeCodeButton_, &QPushButton::clicked, this, [this] {
            access_.refreshOneTimePassword();
            updateOneTimeDisplay();
        });
        oneTimeTimer_ = new QTimer(this);
        oneTimeTimer_->setInterval(1000);
        connect(oneTimeTimer_, &QTimer::timeout, this, [this] {
            if (oneTimeRadio_->isChecked() && access_.oneTimePasswordSecondsLeft() <= 0)
                access_.refreshOneTimePassword();
            updateOneTimeDisplay();
        });
        oneTimeTimer_->start();
        connect(&access_, &InternetAccess::changed, this, [this] { updateOneTimeDisplay(); });
        connect(this, &Dialog::themeChanged, this, [this] {
            if (errorLabel_ && errorLabel_->isVisible())
                applyMessageColor(errorLabel_, 3);
            applyTheme();
            settleDialogSize(*this, 440);
        });
        updateStates();
    }

private:
    void ensureOneTimeCode()
    {
        if (!oneTimeRadio_->isChecked() || !access_.oneTimePassword().isEmpty() || refreshing_)
            return;
        refreshing_ = true;
        access_.refreshOneTimePassword();
        refreshing_ = false;
    }

    void updateOneTimeDisplay()
    {
        if (!oneTimeCodeLabel_ || !oneTimeCountdownLabel_)
            return;
        const auto code = access_.oneTimePassword();
        oneTimeCodeLabel_->setText(code);
        const int seconds = access_.oneTimePasswordSecondsLeft();
        oneTimeCountdownLabel_->setText(seconds > 0 ? tr("剩余 %1 秒").arg(seconds) : tr("已失效"));
    }

    void updateCardStyle(QFrame *card, bool selected, bool enabled)
    {
        if (!card)
            return;
        const auto &c = tokens(dark(this));
        const char *bg = !enabled ? c.footer : c.surface;
        const char *border = !enabled ? c.border : selected ? c.focus : c.cardBorder;
        const char *radioColor = enabled ? c.text : c.disabledText;
        card->setStyleSheet(QStringLiteral(
            "QFrame#%1{background:%2;border:1px solid %3;border-radius:10px;}"
            "QRadioButton{color:%4;font-size:12px;}"
            "QRadioButton:disabled{color:%5;}")
            .arg(card->objectName(), color(bg), color(border), color(radioColor), color(c.disabledText)));
    }

    void applyTheme()
    {
        const auto &c = tokens(dark(this));
        const bool allowed = allowSwitch_->isChecked();
        updateCardStyle(directCard_, directRadio_->isChecked(), allowed);
        updateCardStyle(fixedCard_, fixedRadio_->isChecked(), allowed);
        updateCardStyle(oneTimeCard_, oneTimeRadio_->isChecked(), allowed);
        if (oneTimeCodeLabel_) {
            oneTimeCodeLabel_->setStyleSheet(QStringLiteral(
                "QLabel#oneTimeCodeLabel{background:%1;color:%2;border:1px solid %3;border-radius:7px;}")
                .arg(color(c.input), color(c.text), color(c.inputBorder)));
        }
        if (privacyLabel_) {
            privacyLabel_->setStyleSheet(QStringLiteral(
                "QLabel#accessModePrivacyBar{background:%1;color:%2;border-radius:7px;padding:8px 10px;}")
                .arg(color(c.successBg), color(c.successFg)));
        }
        if (errorLabel_)
            applyMessageColor(errorLabel_, 3);
        if (oneTimeCountdownLabel_)
            oneTimeCountdownLabel_->setStyleSheet(
                QStringLiteral("QLabel{color:%1;}").arg(color(c.secondary)));
        if (allowSwitch_)
            allowSwitch_->update();
    }

    void updateStates()
    {
        const bool allowed = allowSwitch_->isChecked();
        directCard_->setEnabled(allowed);
        fixedCard_->setEnabled(allowed);
        oneTimeCard_->setEnabled(allowed);
        fixedFields_->setVisible(fixedRadio_->isChecked());
        oneTimeFields_->setVisible(oneTimeRadio_->isChecked());
        if (errorLabel_ && errorLabel_->isVisible()) {
            errorLabel_->setText({});
            errorLabel_->setVisible(false);
        }
        ensureOneTimeCode();
        updateOneTimeDisplay();
        applyTheme();
        settleDialogSize(*this, 440);
    }

    void showError(const QString &message)
    {
        errorLabel_->setText(message);
        errorLabel_->setVisible(true);
        applyMessageColor(errorLabel_, 3);
        settleDialogSize(*this, 440);
    }

    void save()
    {
        const bool allowed = allowSwitch_->isChecked();
        const AccessMode mode = directRadio_->isChecked() ? AccessMode::Direct
                                : fixedRadio_->isChecked() ? AccessMode::FixedPassword
                                                           : AccessMode::OneTimePassword;
        std::optional<QString> newFixedPassword;
        if (allowed && mode == AccessMode::FixedPassword) {
            const auto first = fixedPasswordInput_->text();
            const auto confirm = fixedPasswordConfirmInput_->text();
            if (first.isEmpty() && confirm.isEmpty()) {
                if (!access_.hasFixedPassword()) {
                    showError(tr("请设置安全密码（4~64 位）。"));
                    fixedPasswordInput_->setFocus();
                    return;
                }
            } else {
                if (first != confirm) {
                    showError(tr("两次输入的安全密码不一致。"));
                    fixedPasswordConfirmInput_->setFocus();
                    return;
                }
                if (first.size() < 4 || first.size() > 64) {
                    showError(tr("安全密码长度需为 4~64 位。"));
                    fixedPasswordInput_->setFocus();
                    return;
                }
                newFixedPassword = first;
            }
        }
        if (errorLabel_ && errorLabel_->isVisible()) {
            errorLabel_->setText({});
            errorLabel_->setVisible(false);
        }
        access_.setAccountAccessPolicy(allowed, mode, newFixedPassword);
        accept();
    }

    InternetAccess &access_;
    QFrame *directCard_ = nullptr, *fixedCard_ = nullptr, *oneTimeCard_ = nullptr;
    QWidget *fixedFields_ = nullptr, *oneTimeFields_ = nullptr;
    InternetSwitch *allowSwitch_ = nullptr;
    QRadioButton *directRadio_ = nullptr, *fixedRadio_ = nullptr, *oneTimeRadio_ = nullptr;
    QLineEdit *fixedPasswordInput_ = nullptr, *fixedPasswordConfirmInput_ = nullptr;
    QLabel *oneTimeCodeLabel_ = nullptr, *oneTimeCountdownLabel_ = nullptr;
    QPushButton *copyOneTimeCodeButton_ = nullptr, *refreshOneTimeCodeButton_ = nullptr;
    QLabel *errorLabel_ = nullptr, *privacyLabel_ = nullptr;
    QPushButton *saveButton_ = nullptr;
    QTimer *copyFeedback_ = nullptr, *oneTimeTimer_ = nullptr;
    bool refreshing_ = false;
};

// ---------------------------------------------------------------------------
// 账号 · 08b：本机固定公网直连端口设置
// ---------------------------------------------------------------------------
class AccountDirectPortDialog final : public Dialog {
public:
    AccountDirectPortDialog(QWidget *owner, InternetAccess &access)
        : Dialog(owner, Width::Standard, tr("本机公网直连端口")), access_(access)
    {
        setObjectName("accountDirectPortDialog");
        setAttribute(Qt::WA_DeleteOnClose);
        setHeader(Icon::None, tr("本机公网直连端口"));
        const auto config = access_.directPortConfig();

        // 仅用中继模式提示：仅在当前处于仅中继策略时显示。
        relayNotice_ = addBodyNote(tr("当前已开启「仅用加密中继」，切换为「优先 P2P 直连」后此端口生效。"),
                                   Text::Primary, Qt::AlignLeft | Qt::AlignVCenter);
        relayNotice_->setObjectName("directPortRelayNotice");
        relayNotice_->setWordWrap(true);
        relayNotice_->setVisible(access_.relayOnly());

        // 顶部启用开关卡片
        auto *enableLayout = addCard(QMargins(14, 12, 14, 12), 4);
        auto *enableSurface = enableLayout->parentWidget();
        enableSurface->setObjectName("directPortEnableCard");
        auto *enableRow = new QHBoxLayout;
        enableRow->setSpacing(10);
        auto *enableText = new QVBoxLayout;
        enableText->setSpacing(3);
        auto *enableTitle = Dialog::makeLabel(enableSurface, tr("启用本机固定公网直连端口"), Text::Primary);
        enableTitle->setObjectName("directPortEnableTitle");
        auto titleFont = enableTitle->font();
        titleFont.setPixelSize(13);
        titleFont.setWeight(QFont::DemiBold);
        enableTitle->setFont(titleFont);
        auto *enableSubtitle = Dialog::makeLabel(
            enableSurface, tr("适用于 UCG Fiber 等对称 NAT，配置 1 条 UDP 转发即可公网直连。"), Text::Secondary);
        enableSubtitle->setObjectName("directPortEnableSubtitle");
        enableSubtitle->setWordWrap(true);
        enableText->addWidget(enableTitle);
        enableText->addWidget(enableSubtitle);
        enableRow->addLayout(enableText, 1);
        enableSwitch_ = new InternetSwitch(enableSurface, QString(), "directPortEnableSwitch");
        enableSwitch_->setAccessibleName(tr("启用本机固定公网直连端口"));
        enableSwitch_->setFixedSize(40, 26);
        enableSwitch_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        enableRow->addWidget(enableSwitch_, 0, Qt::AlignTop);
        enableLayout->addLayout(enableRow);

        // 基础配置卡片：公网端口、状态胶囊与路由器转发提示
        auto *basicLayout = addCard(QMargins(14, 12, 14, 12), 8);
        auto *basicSurface = basicLayout->parentWidget();
        basicSurface->setObjectName("directPortBasicCard");
        auto *publicRow = new QHBoxLayout;
        publicRow->setSpacing(8);
        auto *publicLabel = Dialog::makeLabel(basicSurface, tr("公网 UDP 端口"), Text::Primary);
        publicLabel->setObjectName("directPortPublicLabel");
        statusBadge_ = new QLabel(basicSurface);
        statusBadge_->setObjectName("directPortStatusBadge");
        statusBadge_->setAlignment(Qt::AlignCenter);
        statusBadge_->setTextFormat(Qt::PlainText);
        statusBadge_->setFixedHeight(20);
        auto badgeFont = statusBadge_->font();
        badgeFont.setPixelSize(11);
        badgeFont.setWeight(QFont::DemiBold);
        statusBadge_->setFont(badgeFont);
        publicRow->addWidget(publicLabel);
        publicRow->addStretch(1);
        publicRow->addWidget(statusBadge_);
        basicLayout->addLayout(publicRow);

        publicInput_ = Dialog::makeInput(basicSurface);
        publicInput_->setObjectName("directPortPublicInput");
        publicInput_->setAccessibleName(tr("公网 UDP 端口"));
        publicInput_->setValidator(new QIntValidator(1024, 65535, publicInput_));
        publicInput_->setMaxLength(5);
        UnifiedDialog::setMonospaceFont(*publicInput_);
        publicInput_->setText(config.publicPort >= 1024 ? QString::number(config.publicPort)
                                                        : QStringLiteral("52184"));
        basicLayout->addWidget(publicInput_);

        routerHint_ = new QLabel(basicSurface);
        routerHint_->setObjectName("directPortRouterHint");
        routerHint_->setWordWrap(true);
        routerHint_->setTextFormat(Qt::PlainText);
        basicLayout->addWidget(routerHint_);

        // 高级选项卡片：自定义公网地址 / DDNS 与本地监听端口
        auto *advancedLayout = addCard(QMargins(14, 12, 14, 12), 8);
        auto *advancedSurface = advancedLayout->parentWidget();
        advancedSurface->setObjectName("directPortAdvancedCard");
        auto *advancedTitle = Dialog::makeLabel(advancedSurface, tr("高级选项（通常留空即可）"), Text::Secondary);
        advancedTitle->setObjectName("directPortAdvancedTitle");
        advancedLayout->addWidget(advancedTitle);

        auto *hostLabel = Dialog::makeLabel(advancedSurface, tr("自定义公网地址 / DDNS"), Text::Primary);
        hostLabel->setObjectName("directPortHostLabel");
        hostInput_ = Dialog::makeInput(advancedSurface);
        hostInput_->setObjectName("directPortHostInput");
        hostInput_->setAccessibleName(tr("自定义公网地址 / DDNS"));
        hostInput_->setPlaceholderText(tr("留空自动通过 STUN 获取公网 IP"));
        hostInput_->setMaxLength(253);
        hostInput_->setText(config.publicHost);
        advancedLayout->addWidget(hostLabel);
        advancedLayout->addWidget(hostInput_);

        auto *localLabel = Dialog::makeLabel(advancedSurface, tr("本地监听 UDP 端口"), Text::Primary);
        localLabel->setObjectName("directPortLocalLabel");
        localInput_ = Dialog::makeInput(advancedSurface);
        localInput_->setObjectName("directPortLocalInput");
        localInput_->setAccessibleName(tr("本地监听 UDP 端口"));
        localInput_->setValidator(new QIntValidator(1024, 65535, localInput_));
        localInput_->setMaxLength(5);
        UnifiedDialog::setMonospaceFont(*localInput_);
        localInput_->setText(config.localPort ? QString::number(config.localPort) : QString());
        advancedLayout->addWidget(localLabel);
        advancedLayout->addWidget(localInput_);

        // 底部安全提示条
        safetyNote_ = addBodyNote(
            tr("空闲时本机不监听此端口；仅在受信任设备通过加密信令验证后临时开启单 UDP 通道，断开即关闭。"),
            Text::Primary, Qt::AlignLeft | Qt::AlignVCenter);
        safetyNote_->setObjectName("directPortSafetyNote");
        safetyNote_->setWordWrap(true);

        // 保存校验失败提示
        errorLabel_ = addBodyNote(QString(), Text::Primary, Qt::AlignLeft | Qt::AlignVCenter);
        errorLabel_->setObjectName("directPortErrorLabel");
        errorLabel_->setWordWrap(true);
        errorLabel_->setVisible(false);

        // 底栏操作：左侧探测，右侧取消与保存
        testButton_ = addFooterButton(tr("检测本地端口"), Role::Secondary, Side::Left);
        testButton_->setObjectName("directPortTestButton");
        auto *cancel = addFooterButton(tr("取消"), Role::Secondary);
        cancel->setObjectName("directPortCancelButton");
        saveButton_ = addFooterButton(tr("保存设置"), Role::Primary);
        saveButton_->setObjectName("directPortSaveButton");

        {
            const QSignalBlocker block(enableSwitch_);
            enableSwitch_->setChecked(config.enabled);
        }
        connect(enableSwitch_, &QCheckBox::toggled, this, [this](bool checked) {
            if (checked && publicInput_->text().trimmed().isEmpty())
                publicInput_->setText(QStringLiteral("52184"));
            updateEnabledState();
            updateHint();
            resetStatus();
        });
        connect(publicInput_, &QLineEdit::textChanged, this, [this] {
            updateHint();
            resetStatus();
        });
        connect(localInput_, &QLineEdit::textChanged, this, [this] {
            updateHint();
            resetStatus();
        });
        connect(hostInput_, &QLineEdit::textChanged, this, [this] { clearError(); });
        connect(testButton_, &QPushButton::clicked, this, [this] { testPort(); });
        connect(saveButton_, &QPushButton::clicked, this, [this] { save(); });
        connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
        connect(&access_, &InternetAccess::changed, this, [this] {
            if (!relayNotice_)
                return;
            const bool relay = access_.relayOnly();
            if (relayNotice_->isVisible() != relay) {
                relayNotice_->setVisible(relay);
                settleDialogSize(*this, 440);
            }
        });
        connect(this, &Dialog::themeChanged, this, [this] {
            applyTheme();
            settleDialogSize(*this, 440);
        });
        updateEnabledState();
        updateHint();
        resetStatus();
        applyTheme();
        settleDialogSize(*this, 440);
    }

protected:
    void changeEvent(QEvent *event) override
    {
        Dialog::changeEvent(event);
        if (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange) {
            applyTheme();
            settleDialogSize(*this, 440);
        }
    }

private:
    enum class BadgeTone { Neutral, Success, Warning, Error, Info };

    int parsedPublicPort() const
    {
        const auto text = publicInput_->text().trimmed();
        bool ok = false;
        const int value = text.toInt(&ok);
        return ok && value >= 1024 && value <= 65535 ? value : 0;
    }

    int parsedLocalPort() const
    {
        const auto text = localInput_->text().trimmed();
        if (text.isEmpty())
            return parsedPublicPort();
        bool ok = false;
        const int value = text.toInt(&ok);
        return ok && value >= 1024 && value <= 65535 ? value : 0;
    }

    static bool validHost(const QString &host)
    {
        if (host.isEmpty())
            return true;
        if (host.size() > 253 || host.toUtf8().size() > 253)
            return false;
        for (const QChar c : host) {
            if (c.isSpace() || c.unicode() < 0x20 || c.unicode() == 0x7f)
                return false;
        }
        return true;
    }

    void updateHint()
    {
        if (!routerHint_ || !localInput_)
            return;
        const auto publicText = publicInput_->text().trimmed();
        const auto localText = localInput_->text().trimmed();
        const auto publicDisplay = publicText.isEmpty() ? QStringLiteral("—") : publicText;
        const auto localDisplay = localText.isEmpty() ? publicDisplay : localText;
        routerHint_->setText(
            tr("路由器转发：将 WAN UDP %1 转发至本机局域网 IP 的 UDP %2。").arg(publicDisplay, localDisplay));
        localInput_->setPlaceholderText(tr("留空则与公网端口一致 (%1)").arg(publicDisplay));
    }

    void setBadge(const QString &text, BadgeTone tone)
    {
        if (!statusBadge_)
            return;
        badgeTone_ = tone;
        statusBadge_->setText(text);
        applyBadgeStyle();
    }

    void applyBadgeStyle()
    {
        if (!statusBadge_)
            return;
        const auto &c = tokens(dark(this));
        const char *bg = c.footer;
        const char *fg = c.secondary;
        switch (badgeTone_) {
        case BadgeTone::Success: bg = c.successBg; fg = c.successFg; break;
        case BadgeTone::Warning: bg = c.warningBg; fg = c.warningFg; break;
        case BadgeTone::Error: bg = c.errorBg; fg = c.errorFg; break;
        case BadgeTone::Info: bg = c.infoBg; fg = c.infoFg; break;
        case BadgeTone::Neutral:
        default: bg = c.footer; fg = c.secondary; break;
        }
        statusBadge_->setStyleSheet(QStringLiteral(
            "QLabel#directPortStatusBadge{background:%1;color:%2;border-radius:10px;padding:0 8px;"
            "font-size:11px;font-weight:600;}")
            .arg(color(bg), color(fg)));
    }

    void resetStatus()
    {
        clearError();
        if (!enableSwitch_ || !enableSwitch_->isChecked()) {
            setBadge(tr("未启用"), BadgeTone::Neutral);
            return;
        }
        if (publicInput_->text().trimmed().isEmpty() || parsedPublicPort() == 0 ||
            (!localInput_->text().trimmed().isEmpty() && parsedLocalPort() == 0)) {
            setBadge(tr("请输入 1024–65535"), BadgeTone::Error);
            return;
        }
        setBadge(tr("尚未检测本地端口"), BadgeTone::Neutral);
    }

    void updateEnabledState()
    {
        if (!enableSwitch_)
            return;
        const bool enabled = enableSwitch_->isChecked();
        for (auto *input : {publicInput_, localInput_, hostInput_})
            if (input)
                input->setEnabled(enabled);
        if (testButton_)
            testButton_->setEnabled(enabled);
        applyTheme();
        settleDialogSize(*this, 440);
    }

    void showError(const QString &badgeText, const QString &message)
    {
        setBadge(badgeText, BadgeTone::Error);
        if (errorLabel_) {
            errorLabel_->setText(message);
            errorLabel_->setVisible(true);
            applyTheme();
        }
        settleDialogSize(*this, 440);
    }

    void clearError()
    {
        if (errorLabel_ && errorLabel_->isVisible()) {
            errorLabel_->setText({});
            errorLabel_->setVisible(false);
            settleDialogSize(*this, 440);
        }
    }

    void testPort()
    {
        if (!enableSwitch_->isChecked())
            return;
        const int publicPort = parsedPublicPort();
        const int localPort = parsedLocalPort();
        if (publicPort == 0 || localPort == 0) {
            showError(tr("请输入 1024–65535"), tr("端口需在 1024–65535 之间。"));
            return;
        }
        clearError();
        QString error;
        if (InternetAccess::testLocalUdpPort(quint16(localPort), &error)) {
            setBadge(tr("✓ 本地 UDP %1 可用").arg(localPort), BadgeTone::Success);
            return;
        }
        if (error.contains(QStringLiteral("占用")))
            setBadge(tr("本地端口已被占用"), BadgeTone::Error);
        else if (error.contains(QStringLiteral("权限")))
            setBadge(tr("权限不足，无法监听本地端口"), BadgeTone::Error);
        else
            setBadge(error.isEmpty() ? tr("本地端口不可用") : error, BadgeTone::Error);
        if (errorLabel_) {
            errorLabel_->setText(error);
            errorLabel_->setVisible(!error.isEmpty());
            applyTheme();
            settleDialogSize(*this, 440);
        }
    }

    void save()
    {
        clearError();
        const bool enabled = enableSwitch_->isChecked();
        const auto publicText = publicInput_->text().trimmed();
        const auto localText = localInput_->text().trimmed();
        const auto hostText = hostInput_->text().trimmed();
        DirectPortConfig config;
        config.enabled = enabled;
        if (enabled) {
            const int publicPort = parsedPublicPort();
            if (publicPort == 0) {
                showError(tr("请输入 1024–65535"), tr("公网 UDP 端口需在 1024–65535 之间。"));
                publicInput_->setFocus();
                return;
            }
            const int localPort = localText.isEmpty() ? 0 : parsedLocalPort();
            if (!localText.isEmpty() && localPort == 0) {
                showError(tr("请输入 1024–65535"), tr("本地监听 UDP 端口需在 1024–65535 之间。"));
                localInput_->setFocus();
                return;
            }
            if (!validHost(hostText)) {
                showError(tr("公网地址格式无效"),
                          tr("自定义公网地址不能包含空白或控制字符，且长度不超过 253。"));
                hostInput_->setFocus();
                return;
            }
            config.publicPort = quint16(publicPort);
            config.localPort = quint16(localPort);
            config.publicHost = hostText;
        } else {
            // 关闭状态不阻塞保存：非法输入退化为未配置，合法输入保留以便下次开启。
            config.publicPort = quint16(parsedPublicPort());
            config.localPort = quint16(localText.isEmpty() ? 0 : parsedLocalPort());
            config.publicHost = validHost(hostText) ? hostText : QString();
        }
        if (!access_.setDirectPortConfig(config)) {
            showError(tr("保存失败"), tr("无法保存固定端口设置，请检查输入后重试。"));
            return;
        }
        accept();
    }

    void applyTheme()
    {
        if (!statusBadge_)
            return;
        const auto &c = tokens(dark(this));
        if (relayNotice_) {
            relayNotice_->setStyleSheet(QStringLiteral(
                "QLabel#directPortRelayNotice{background:%1;color:%2;border-radius:7px;padding:8px 10px;}")
                .arg(color(c.infoBg), color(c.infoFg)));
        }
        if (routerHint_) {
            routerHint_->setStyleSheet(QStringLiteral(
                "QLabel#directPortRouterHint{background:%1;color:%2;border-radius:7px;padding:8px 10px;}")
                .arg(color(c.infoBg), color(c.infoFg)));
        }
        if (safetyNote_) {
            safetyNote_->setStyleSheet(QStringLiteral(
                "QLabel#directPortSafetyNote{background:%1;color:%2;border-radius:7px;padding:8px 10px;}")
                .arg(color(c.successBg), color(c.successFg)));
        }
        if (errorLabel_) {
            errorLabel_->setStyleSheet(
                QStringLiteral("QLabel#directPortErrorLabel{color:%1;}").arg(color(c.errorFg)));
        }
        const bool enabled = enableSwitch_ && enableSwitch_->isChecked();
        for (auto *input : {publicInput_, localInput_, hostInput_}) {
            if (!input)
                continue;
            if (enabled)
                input->setStyleSheet(QString());
            else
                input->setStyleSheet(QStringLiteral(
                    "QLineEdit{background:%1;color:%2;border:1px solid %3;border-radius:7px;padding:0 10px;}")
                    .arg(color(c.footer), color(c.disabledText), color(c.border)));
        }
        if (enableSwitch_)
            enableSwitch_->update();
        applyBadgeStyle();
    }

    InternetAccess &access_;
    QLabel *relayNotice_ = nullptr;
    InternetSwitch *enableSwitch_ = nullptr;
    QLabel *statusBadge_ = nullptr;
    QLineEdit *publicInput_ = nullptr;
    QLabel *routerHint_ = nullptr;
    QLineEdit *hostInput_ = nullptr;
    QLineEdit *localInput_ = nullptr;
    QLabel *safetyNote_ = nullptr;
    QLabel *errorLabel_ = nullptr;
    QPushButton *testButton_ = nullptr;
    QPushButton *saveButton_ = nullptr;
    BadgeTone badgeTone_ = BadgeTone::Neutral;
};

// ---------------------------------------------------------------------------
// 账号 · 09 / 09b：访问密码验证弹窗（固定安全密码 / 一次性动态密码）
// ---------------------------------------------------------------------------
} // 匿名命名空间

// ---------------------------------------------------------------------------
// 账号 · 10：账号设备管理
// ---------------------------------------------------------------------------
namespace {
class AccountDevicesDialog final : public Dialog {
public:
    AccountDevicesDialog(QWidget *owner, InternetAccess &access)
        : Dialog(owner, Width::Wide, tr("账号设备管理")), access_(access)
    {
        setObjectName("accountDevicesDialog");
        setAttribute(Qt::WA_DeleteOnClose);
        setHeader(Icon::None, tr("账号设备管理"), tr("查看并管理绑定到当前账号的设备"));
        auto *card = addCard(QMargins(12, 10, 12, 10), 8);
        auto *surface = card->parentWidget();
        message_ = Dialog::makeLabel(surface, {}, Text::Primary);
        message_->setObjectName("accountDevicesMessage");
        message_->setWordWrap(true);
        message_->setVisible(false);
        card->addWidget(message_);
        scroll_ = new QScrollArea(surface);
        scroll_->setObjectName("accountDevicesList");
        scroll_->setFrameShape(QFrame::NoFrame);
        scroll_->setWidgetResizable(true);
        scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        scroll_->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        scroll_->setFixedHeight(260);
        scroll_->viewport()->setAutoFillBackground(false);
        container_ = new QWidget(scroll_);
        container_->setObjectName("accountDevicesContainer");
        container_->setAutoFillBackground(false);
        cardsLayout_ = new QVBoxLayout(container_);
        cardsLayout_->setContentsMargins(0, 0, 0, 0);
        cardsLayout_->setSpacing(8);
        scroll_->setWidget(container_);
        card->addWidget(scroll_);
        auto *done = addFooterButton(tr("完成"), Role::Secondary);
        done->setObjectName("closeAccountDevicesDialog");
        connect(done, &QPushButton::clicked, this, &QDialog::accept);
        connect(&access_, &InternetAccess::changed, this, [this] { refreshCards(); });
        connect(&access_, &InternetAccess::accountActionFinished, this, &AccountDevicesDialog::handleAction);
        connect(this, &Dialog::themeChanged, this, [this] {
            applyTheme();
            refreshCards();
        });
        applyTheme();
        setMessage(tr("正在加载账号设备…"), MessageTone::Info);
        access_.refreshAccountDevices();
        refreshCards();
    }

private:
    void applyTheme()
    {
        if (scroll_) {
            scroll_->setStyleSheet(QStringLiteral(
                "QScrollArea{background:transparent;border:none;}"
                "QWidget#accountDevicesContainer{background:transparent;}"));
        }
        if (message_ && message_->isVisible())
            applyMessageColor(message_, messageTone_);
    }

    void setMessage(const QString &text, MessageTone tone)
    {
        messageTone_ = int(tone);
        if (!message_)
            return;
        message_->setText(text);
        message_->setVisible(!text.isEmpty());
        applyMessageColor(message_, messageTone_);
    }

    void handleAction(const QString &action, bool ok, const QString &code, const QString &message)
    {
        Q_UNUSED(code);
        if (action == QStringLiteral("account.devices")) {
            if (!ok) {
                setMessage(message.isEmpty() ? tr("无法获取账号设备列表。") : message, MessageTone::Error);
                return;
            }
            setMessage({}, MessageTone::None);
            refreshCards();
            return;
        }
        if (action == QStringLiteral("account.patchDevice") || action == QStringLiteral("account.deleteDevice")) {
            if (!ok) {
                if (isVisible()) {
                    const auto prefix = action == QStringLiteral("account.deleteDevice") ? tr("解绑失败：")
                                                                                          : tr("重命名失败：");
                    setMessage(prefix + (message.isEmpty() ? tr("请稍后重试。") : message), MessageTone::Error);
                }
            } else if (messageTone_ == int(MessageTone::Error)) {
                setMessage({}, MessageTone::None);
            }
            refreshCards();
        }
    }

    QFrame *makeCard(const AccountDevice &device, bool self, bool night)
    {
        const auto &c = tokens(night);
        const auto displayName = device.name.isEmpty() ? device.id : device.name;
        auto *card = new QFrame(container_);
        card->setObjectName("accountDeviceCard");
        card->setProperty("deviceId", device.id);
        card->setProperty("self", self);
        card->setAttribute(Qt::WA_StyledBackground);
        card->setStyleSheet(QStringLiteral(
            "QFrame#accountDeviceCard{background:%1;border:1px solid %2;border-radius:9px;}")
            .arg(color(c.surface), color(c.cardBorder)));
        card->setAccessibleName(displayName);
        auto *row = new QHBoxLayout(card);
        row->setContentsMargins(12, 10, 12, 10);
        row->setSpacing(8);

        const bool windows = device.os == DesktopOS::windows;
        const bool android = device.os == DesktopOS::android;
        const bool ios = device.os == DesktopOS::ios;
        const bool controllerOnly = isMobileControllerOS(device.os);
        const QString osBadgeText = ios ? QStringLiteral("iOS")
                                        : android ? QStringLiteral("Android")
                                        : windows ? QStringLiteral("Windows") : QStringLiteral("macOS");
        const QString osBadgeAccessible = ios ? tr("iOS 设备")
                                              : android ? tr("Android 设备")
                                              : windows ? tr("Windows 设备") : tr("macOS 设备");
        // Android 使用绿色成功徽标区分，iOS 使用蓝色信息徽标与桌面/Android 区分。
        auto *osBadge = Dialog::makeBadge(card, osBadgeText,
                                          android ? Tone::Success : Tone::Info);
        osBadge->setObjectName("accountDeviceOsBadge");
        osBadge->setAccessibleName(osBadgeAccessible);
        row->addWidget(osBadge, 0, Qt::AlignVCenter);

        auto *info = new QVBoxLayout;
        info->setSpacing(4);
        auto *nameLabel = new ElidedLabel(card, ElidedLabel::Ink::Primary);
        nameLabel->setObjectName("accountDeviceName");
        auto nameFont = nameLabel->font();
        nameFont.setPixelSize(13);
        nameFont.setWeight(QFont::DemiBold);
        nameLabel->setFont(nameFont);
        nameLabel->setText(displayName);
        nameLabel->setToolTip(displayName);
        info->addWidget(nameLabel);

        auto *badges = new QHBoxLayout;
        badges->setSpacing(6);
        QString statusText;
        Tone statusTone = Tone::Info;
        if (self) {
            statusText = tr("当前设备");
            statusTone = Tone::Info;
        } else if (device.online) {
            statusText = tr("在线");
            statusTone = Tone::Success;
        } else {
            const auto relative = formatRelativeTime(device.lastSeen);
            statusText = relative.isEmpty() ? tr("离线") : tr("离线 · %1").arg(relative);
            statusTone = Tone::Warning;
        }
        auto *statusBadge = Dialog::makeBadge(card, statusText, statusTone);
        statusBadge->setObjectName("accountDeviceStatusBadge");
        badges->addWidget(statusBadge);
        // 移动主控端不接收远程桌面，因此不再展示无意义的被控密码模式。
        auto *modeBadge = Dialog::makeBadge(card, controllerOnly ? tr("仅主控") : shortModeText(device.accessMode),
                                            Tone::Info);
        modeBadge->setObjectName("accountDeviceAccessModeBadge");
        badges->addWidget(modeBadge);
        badges->addStretch(1);
        info->addLayout(badges);
        row->addLayout(info, 1);

        auto *actions = new QHBoxLayout;
        actions->setSpacing(6);
        auto *rename = Dialog::makeRoleButton(card, tr("重命名"), Role::Secondary, 12);
        rename->setObjectName("renameAccountDeviceButton");
        rename->setFixedHeight(28);
        rename->setProperty("deviceId", device.id);
        rename->setAccessibleName(tr("重命名 %1").arg(displayName));
        actions->addWidget(rename);
        connect(rename, &QPushButton::clicked, card, [this, device] { openRenameDialog(device); });
        if (!self) {
            auto *unbind = Dialog::makeRoleButton(card, tr("解绑"), Role::DangerSoft, 12);
            unbind->setObjectName("unbindAccountDeviceButton");
            unbind->setFixedHeight(28);
            unbind->setProperty("deviceId", device.id);
            unbind->setAccessibleName(tr("解绑 %1").arg(displayName));
            actions->addWidget(unbind);
            connect(unbind, &QPushButton::clicked, card, [this, device] { openUnbindDialog(device); });
        }
        row->addLayout(actions);
        return card;
    }

    void refreshCards()
    {
        if (!cardsLayout_)
            return;
        while (auto *item = cardsLayout_->takeAt(0)) {
            if (auto *widget = item->widget())
                delete widget;
            delete item;
        }
        const bool night = dark(this);
        const auto devices = access_.allAccountDevices();
        if (devices.isEmpty()) {
            auto *empty = Dialog::makeLabel(container_, tr("暂无账号设备。登录并刷新后可查看账号中绑定的设备。"),
                                            Text::Secondary);
            empty->setObjectName("accountDevicesEmpty");
            empty->setAlignment(Qt::AlignCenter);
            empty->setWordWrap(true);
            empty->setMinimumHeight(120);
            cardsLayout_->addWidget(empty);
            cardsLayout_->addStretch(1);
            return;
        }
        for (const auto &device : devices) {
            if (device.key.size() != 32 || device.id.isEmpty())
                continue;
            const bool self = device.self || device.id == access_.accountDeviceId();
            cardsLayout_->addWidget(makeCard(device, self, night));
        }
        cardsLayout_->addStretch(1);
    }

    void openRenameDialog(const AccountDevice &device)
    {
        auto *dialog = new Dialog(this, Width::Compact, tr("重命名设备"));
        dialog->setObjectName("renameAccountDeviceDialog");
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->setHeader(Icon::None, tr("重命名设备"), tr("为账号中的这台设备设置新名称"));
        auto *card = dialog->addCard();
        auto *surface = card->parentWidget();
        auto *label = Dialog::makeLabel(surface, tr("设备名称"), Text::Primary);
        auto *input = Dialog::makeInput(surface);
        input->setObjectName("renameAccountDeviceInput");
        input->setAccessibleName(tr("设备名称"));
        input->setMaxLength(64);
        input->setText(device.name);
        label->setBuddy(input);
        card->addWidget(label);
        card->addWidget(input);
        auto *error = Dialog::makeLabel(surface, {}, Text::Primary);
        error->setObjectName("renameAccountDeviceError");
        error->setWordWrap(true);
        error->setVisible(false);
        card->addWidget(error);
        auto *cancel = dialog->addFooterButton(tr("取消"), Role::Secondary);
        auto *confirm = dialog->addFooterButton(tr("保存"), Role::Primary);
        confirm->setObjectName("renameAccountDeviceConfirm");
        auto applyError = [dialog, error] {
            if (error->isVisible())
                applyMessageColor(error, 3);
        };
        connect(dialog, &Dialog::themeChanged, dialog, applyError);
        connect(cancel, &QPushButton::clicked, dialog, &QDialog::reject);
        connect(confirm, &QPushButton::clicked, dialog, [this, dialog, input, error, device] {
            const auto name = input->text().trimmed();
            if (name.isEmpty()) {
                error->setText(tr("设备名称不能为空。"));
                error->setVisible(true);
                applyMessageColor(error, 3);
                settleDialogSize(*dialog, 400);
                input->setFocus();
                return;
            }
            access_.renameAccountDevice(device.id, name);
            dialog->accept();
        });
        connect(input, &QLineEdit::returnPressed, confirm, &QPushButton::click);
        settleDialogSize(*dialog, 400);
        applyError();
        dialog->show();
        input->setFocus();
        input->selectAll();
    }

    void openUnbindDialog(const AccountDevice &device)
    {
        const auto displayName = device.name.isEmpty() ? device.id : device.name;
        auto *dialog = new Dialog(this, Width::Compact, tr("解绑设备"));
        dialog->setObjectName("unbindAccountDeviceDialog");
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->setHeader(Icon::Warning, tr("解绑设备"), tr("从当前账号中移除这台设备"));
        auto *card = dialog->addCard();
        auto *surface = card->parentWidget();
        auto *question = Dialog::makeLabel(surface, tr("确定要解绑「%1」吗？").arg(displayName), Text::Primary);
        question->setWordWrap(true);
        card->addWidget(question);
        auto *note = Dialog::makeLabel(surface, tr("解绑后需要在该设备上重新登录账号才能再次绑定。"), Text::Secondary);
        note->setWordWrap(true);
        card->addWidget(note);
        auto *cancel = dialog->addFooterButton(tr("取消"), Role::Secondary);
        auto *confirm = dialog->addFooterButton(tr("解绑"), Role::Danger);
        confirm->setObjectName("unbindAccountDeviceConfirm");
        connect(cancel, &QPushButton::clicked, dialog, &QDialog::reject);
        connect(confirm, &QPushButton::clicked, dialog, [this, dialog, device] {
            access_.unbindAccountDevice(device.id);
            dialog->accept();
        });
        settleDialogSize(*dialog, 400);
        dialog->show();
        confirm->setFocus();
    }

    InternetAccess &access_;
    QLabel *message_ = nullptr;
    QScrollArea *scroll_ = nullptr;
    QWidget *container_ = nullptr;
    QVBoxLayout *cardsLayout_ = nullptr;
    int messageTone_ = 4;
};

// ---------------------------------------------------------------------------
// 账号 · 03：顶栏账号下拉菜单
// ---------------------------------------------------------------------------
class AccountMenuPopup final : public QWidget {
public:
    AccountMenuPopup(QWidget *anchor, InternetAccess &access)
        : QWidget(anchor, Qt::Popup | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint),
          anchor_(anchor), access_(access)
    {
        setObjectName("accountMenuPopup");
        setAttribute(Qt::WA_TranslucentBackground);
        setAttribute(Qt::WA_DeleteOnClose);
        setFocusPolicy(Qt::StrongFocus);
        // 账号弹层在切换主题时继续继承锚点调色板，避免固化打开瞬间的窗口颜色。
        setAttribute(Qt::WA_WindowPropagation);
        setFixedWidth(292);

        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(14, 12, 14, 12);
        root->setSpacing(10);

        // 顶部账号摘要卡：圆形首字头像 + 昵称 + 在线徽标 + 邮箱 + 开关。
        accountCard_ = new QFrame(this);
        accountCard_->setObjectName("accountMenuAccountCard");
        accountCard_->setAttribute(Qt::WA_StyledBackground);
        auto *accountLayout = new QVBoxLayout(accountCard_);
        accountLayout->setContentsMargins(12, 10, 12, 10);
        accountLayout->setSpacing(8);
        auto *identityRow = new QHBoxLayout;
        identityRow->setSpacing(10);
        avatarLabel_ = new QLabel(accountCard_);
        avatarLabel_->setObjectName("accountMenuAvatar");
        avatarLabel_->setAlignment(Qt::AlignCenter);
        avatarLabel_->setFixedSize(36, 36);
        avatarLabel_->setTextFormat(Qt::PlainText);
        identityRow->addWidget(avatarLabel_, 0, Qt::AlignVCenter);
        auto *identityText = new QVBoxLayout;
        identityText->setSpacing(3);
        auto *nameRow = new QHBoxLayout;
        nameRow->setSpacing(6);
        nicknameLabel_ = new ElidedLabel(accountCard_, ElidedLabel::Ink::Primary);
        nicknameLabel_->setObjectName("accountMenuNickname");
        auto nickFont = nicknameLabel_->font();
        nickFont.setPixelSize(13);
        nickFont.setWeight(QFont::DemiBold);
        nicknameLabel_->setFont(nickFont);
        nameRow->addWidget(nicknameLabel_, 0, Qt::AlignVCenter);
        onlineBadge_ = new QFrame(accountCard_);
        onlineBadge_->setObjectName("accountMenuOnlineBadge");
        onlineBadge_->setAttribute(Qt::WA_StyledBackground);
        auto *badgeLayout = new QHBoxLayout(onlineBadge_);
        badgeLayout->setContentsMargins(6, 1, 7, 1);
        badgeLayout->setSpacing(4);
        onlineDot_ = new QLabel(onlineBadge_);
        onlineDot_->setObjectName("accountMenuOnlineDot");
        onlineDot_->setFixedSize(6, 6);
        badgeLayout->addWidget(onlineDot_, 0, Qt::AlignVCenter);
        onlineText_ = new QLabel(onlineBadge_);
        onlineText_->setObjectName("accountMenuOnlineText");
        onlineText_->setTextFormat(Qt::PlainText);
        auto badgeFont = onlineText_->font();
        badgeFont.setPixelSize(11);
        badgeFont.setWeight(QFont::DemiBold);
        onlineText_->setFont(badgeFont);
        badgeLayout->addWidget(onlineText_, 0, Qt::AlignVCenter);
        nameRow->addWidget(onlineBadge_, 0, Qt::AlignVCenter);
        nameRow->addStretch(1);
        identityText->addLayout(nameRow);
        emailLabel_ = new ElidedLabel(accountCard_, ElidedLabel::Ink::Secondary);
        emailLabel_->setObjectName("accountMenuEmail");
        identityText->addWidget(emailLabel_);
        identityRow->addLayout(identityText, 1);
        accountLayout->addLayout(identityRow);
        allowSwitch_ = new InternetSwitch(accountCard_, tr("允许同账号控制本机"), "accountMenuAllowControlSwitch");
        allowSwitch_->setAccessibleName(tr("允许同账号控制本机"));
        accountLayout->addWidget(allowSwitch_);
        root->addWidget(accountCard_);

        // 本机动态密码快捷卡（仅一次性动态密码且允许被控时显示）
        oneTimeCard_ = new QFrame(this);
        oneTimeCard_->setObjectName("accountMenuOneTimeCard");
        oneTimeCard_->setAttribute(Qt::WA_StyledBackground);
        auto *oneTimeLayout = new QVBoxLayout(oneTimeCard_);
        oneTimeLayout->setContentsMargins(10, 8, 10, 8);
        oneTimeLayout->setSpacing(6);
        auto *codeRow = new QHBoxLayout;
        codeRow->setSpacing(8);
        oneTimeCodeLabel_ = new QLabel(oneTimeCard_);
        oneTimeCodeLabel_->setObjectName("accountMenuOneTimeCode");
        oneTimeCodeLabel_->setAccessibleName(tr("本机一次性动态密码"));
        UnifiedDialog::setMonospaceFont(*oneTimeCodeLabel_);
        auto codeFont = oneTimeCodeLabel_->font();
        codeFont.setPixelSize(22);
        codeFont.setWeight(QFont::DemiBold);
        codeFont.setLetterSpacing(QFont::AbsoluteSpacing, 4);
        oneTimeCodeLabel_->setFont(codeFont);
        codeRow->addWidget(oneTimeCodeLabel_, 1);
        oneTimeCountdownLabel_ = new QLabel(oneTimeCard_);
        oneTimeCountdownLabel_->setObjectName("accountMenuOneTimeCountdown");
        oneTimeCountdownLabel_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        codeRow->addWidget(oneTimeCountdownLabel_);
        oneTimeLayout->addLayout(codeRow);
        auto *oneTimeButtons = new QHBoxLayout;
        oneTimeButtons->setSpacing(6);
        copyOneTimeButton_ = Dialog::makeRoleButton(oneTimeCard_, tr("复制"), Role::Secondary, 12);
        copyOneTimeButton_->setObjectName("accountMenuCopyOneTimeCode");
        copyOneTimeButton_->setFixedHeight(26);
        copyOneTimeButton_->setCursor(Qt::PointingHandCursor);
        refreshOneTimeButton_ = Dialog::makeRoleButton(oneTimeCard_, tr("换码"), Role::Secondary, 12);
        refreshOneTimeButton_->setObjectName("accountMenuRefreshOneTimeCode");
        refreshOneTimeButton_->setFixedHeight(26);
        refreshOneTimeButton_->setCursor(Qt::PointingHandCursor);
        oneTimeButtons->addWidget(copyOneTimeButton_);
        oneTimeButtons->addWidget(refreshOneTimeButton_);
        oneTimeButtons->addStretch(1);
        oneTimeLayout->addLayout(oneTimeButtons);
        root->addWidget(oneTimeCard_);

        // 互联网连接策略分段切换
        routeRow_ = new SegmentedControl(this);
        routeRow_->setObjectName("accountRouteRow");
        directRouteButton_ = routeRow_->addSegment(tr("优先 P2P 直连"), "accountRouteDirectButton", 0);
        relayRouteButton_ = routeRow_->addSegment(tr("仅用加密中继"), "accountRouteRelayButton", 1);
        root->addWidget(routeRow_);
        routeNote_ = new ElidedLabel(this, ElidedLabel::Ink::Muted);
        routeNote_->setObjectName("accountRouteNote");
        routeNote_->setText(tr("局域网不通时生效"));
        root->addWidget(routeNote_);

        // 3 条整行可点击 L3 Ghost NavRow
        modeButton_ = new NavRowButton(this, tr("访问验证方式"));
        modeButton_->setObjectName("accountAccessModeButton");
        modeButton_->valueLabel()->setObjectName("accountAccessModeValue");
        modeButton_->setChevronVisible(false);
        root->addWidget(modeButton_);

        devicesButton_ = new NavRowButton(this, tr("账号设备管理"));
        devicesButton_->setObjectName("accountDevicesButton");
        devicesButton_->valueLabel()->setObjectName("accountDevicesCount");
        devicesButton_->setChevronVisible(false);
        root->addWidget(devicesButton_);

        directPortButton_ = new NavRowButton(this, tr("公网直连端口…"));
        directPortButton_->setObjectName("accountDirectPortButton");
        directPortButton_->valueLabel()->setObjectName("accountDirectPortValue");
        directPortButton_->setChevronVisible(false);
        root->addWidget(directPortButton_);

        // 底部通栏 L4 Danger Soft 退出登录
        logoutButton_ = Dialog::makeRoleButton(this, tr("退出登录"), Role::DangerSoft, 12);
        logoutButton_->setObjectName("accountLogoutButton");
        logoutButton_->setFixedHeight(32);
        logoutButton_->setCursor(Qt::PointingHandCursor);
        root->addWidget(logoutButton_);

        copyFeedback_ = new QTimer(this);
        copyFeedback_->setSingleShot(true);
        copyFeedback_->setInterval(1500);
        connect(copyFeedback_, &QTimer::timeout, this, [this] { copyOneTimeButton_->setText(tr("复制")); });

        connect(allowSwitch_, &QCheckBox::toggled, this, [this](bool checked) {
            if (updating_)
                return;
            access_.setAccountAccessPolicy(checked, access_.accessMode(), std::nullopt);
        });
        connect(routeRow_, &SegmentedControl::currentChanged, this, [this](int id) {
            access_.setAccountRelayOnly(id == 1);
            updateAccount();
        });
        connect(modeButton_, &QPushButton::clicked, this, [this] {
            QWidget *owner = anchor_.data();
            close();
            openAccountAccessModeDialog(owner, access_);
        });
        connect(devicesButton_, &QPushButton::clicked, this, [this] {
            QWidget *owner = anchor_.data();
            close();
            openAccountDevicesDialog(owner, access_);
        });
        connect(directPortButton_, &QPushButton::clicked, this, [this] {
            QWidget *owner = anchor_.data();
            close();
            openAccountDirectPortDialog(owner, access_);
        });
        connect(copyOneTimeButton_, &QPushButton::clicked, this, [this] {
            ensureOneTimeCode();
            const auto code = access_.oneTimePassword();
            if (code.isEmpty())
                return;
            QApplication::clipboard()->setText(code);
            copyOneTimeButton_->setText(tr("已复制"));
            copyFeedback_->start();
        });
        connect(refreshOneTimeButton_, &QPushButton::clicked, this, [this] {
            access_.refreshOneTimePassword();
            updateOneTimeDisplay();
        });
        connect(logoutButton_, &QPushButton::clicked, this, [this] {
            close();
            access_.logoutAccount();
        });
        connect(&access_, &InternetAccess::changed, this, [this] { updateAccount(); });
        connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged, this, [this] {
            refreshTheme();
            update();
        });
        oneTimeTimer_ = new QTimer(this);
        oneTimeTimer_->setInterval(1000);
        connect(oneTimeTimer_, &QTimer::timeout, this, [this] {
            if (oneTimeCard_->isVisible() && access_.oneTimePasswordSecondsLeft() <= 0)
                access_.refreshOneTimePassword();
            updateOneTimeDisplay();
            updateAccountSize();
        });
        oneTimeTimer_->start();
        updateAccount();
        refreshTheme();
    }

    void showNearAnchor()
    {
        updateAccountSize();
        positionNearAnchor();
        show();
        raise();
        activateWindow();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        const bool night = dark(this);
        const auto &c = tokens(night);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const QRectF card = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        painter.setPen(QPen(QColor(c.border), 1));
        painter.setBrush(QColor(c.surface));
        painter.drawRoundedRect(card, 10, 10);
    }

    void keyPressEvent(QKeyEvent *event) override
    {
        if (event->key() == Qt::Key_Escape) {
            close();
            return;
        }
        QWidget::keyPressEvent(event);
    }

    void hideEvent(QHideEvent *event) override
    {
        QWidget::hideEvent(event);
        deleteLater();
    }

    void changeEvent(QEvent *event) override
    {
        QWidget::changeEvent(event);
        if (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange) {
            refreshTheme();
            update();
        }
    }

private:
    void refreshTheme()
    {
        if (theming_)
            return;
        theming_ = true;
        const auto &c = tokens(dark(this));
        const QString sheet = UnifiedDialog::themeStyleSheet(dark(this)) + QStringLiteral(
            "QFrame#accountMenuAccountCard{background:%1;border:1px solid %2;border-radius:8px;}"
            "QFrame#accountMenuOneTimeCard{background:%3;border:1px solid %2;border-radius:8px;}"
            "QLabel#accountMenuAvatar{background:%4;color:white;border-radius:18px;font-size:16px;font-weight:600;}"
            "QLabel#accountMenuOneTimeCode{color:%5;}"
            "QLabel#accountMenuOneTimeCountdown{color:%6;}")
            .arg(color(c.surface), color(c.cardBorder), color(c.footer), color(c.primary),
                 color(c.text), color(c.secondary));
        setStyleSheet(sheet);
        const bool online = access_.accountOnline();
        const char *badgeBg = online ? c.successBg : c.warningBg;
        const char *badgeFg = online ? c.successFg : c.warningFg;
        if (onlineBadge_) {
            onlineBadge_->setStyleSheet(
                QStringLiteral("QFrame#accountMenuOnlineBadge{background:%1;border-radius:9px;}")
                    .arg(color(badgeBg)));
        }
        if (onlineDot_)
            onlineDot_->setStyleSheet(QStringLiteral("background:%1;border-radius:3px;").arg(color(badgeFg)));
        if (onlineText_)
            onlineText_->setStyleSheet(QStringLiteral("color:%1;background:transparent;").arg(color(badgeFg)));
        if (nicknameLabel_)
            nicknameLabel_->update();
        if (emailLabel_)
            emailLabel_->update();
        if (routeNote_)
            routeNote_->update();
        if (allowSwitch_)
            allowSwitch_->update();
        theming_ = false;
    }

    void ensureOneTimeCode()
    {
        if (access_.oneTimePassword().isEmpty() && !refreshing_) {
            refreshing_ = true;
            access_.refreshOneTimePassword();
            refreshing_ = false;
        }
    }

    void updateOneTimeDisplay()
    {
        if (!oneTimeCard_)
            return;
        const auto code = access_.oneTimePassword();
        if (oneTimeCodeLabel_)
            oneTimeCodeLabel_->setText(code);
        if (oneTimeCountdownLabel_) {
            const int seconds = access_.oneTimePasswordSecondsLeft();
            oneTimeCountdownLabel_->setText(seconds > 0 ? tr("剩余 %1 秒").arg(seconds) : tr("已失效"));
        }
    }

    void updateAccount()
    {
        if (updating_)
            return;
        updating_ = true;
        const bool logged = access_.loggedIn();
        const bool online = access_.accountOnline();
        const auto &c = tokens(dark(this));
        const auto display = logged ? (access_.accountNickname().trimmed().isEmpty()
                                           ? access_.accountEmail().trimmed()
                                           : access_.accountNickname().trimmed())
                                    : tr("未登录账号");
        nicknameLabel_->setText(display);
        if (avatarLabel_)
            avatarLabel_->setText(display.isEmpty() ? QStringLiteral("?") : display.left(1).toUpper());
        const auto email = access_.accountEmail().trimmed();
        const bool showEmail = logged && !email.isEmpty() &&
                               !access_.accountNickname().trimmed().isEmpty();
        emailLabel_->setText(logged ? email : QString());
        emailLabel_->setVisible(showEmail);
        onlineText_->setText(online ? tr("在线") : access_.starting() ? tr("正在连接") : tr("重连中"));
        const char *badgeBg = online ? c.successBg : c.warningBg;
        const char *badgeFg = online ? c.successFg : c.warningFg;
        if (onlineBadge_) {
            onlineBadge_->setStyleSheet(
                QStringLiteral("QFrame#accountMenuOnlineBadge{background:%1;border-radius:9px;}")
                    .arg(color(badgeBg)));
        }
        onlineDot_->setStyleSheet(QStringLiteral("background:%1;border-radius:3px;").arg(color(badgeFg)));
        onlineText_->setStyleSheet(QStringLiteral("color:%1;background:transparent;").arg(color(badgeFg)));
        onlineDot_->setAccessibleName(online ? tr("账号在线") : tr("账号重连中"));
        {
            const QSignalBlocker block(allowSwitch_);
            allowSwitch_->setChecked(access_.receiving());
        }
        allowSwitch_->setEnabled(logged);
        modeButton_->setValueText(shortModeText(access_.accessMode()) + QStringLiteral(" ›"));
        modeButton_->setValueTone(NavRowButton::ValueTone::Accent);
        int count = access_.allAccountDevices().size();
        if (count == 0 && logged)
            count = 1;
        devicesButton_->setValueText(tr("%1 台 ›").arg(count));
        const bool relay = access_.relayOnly();
        routeRow_->setCurrentId(relay ? 1 : 0);
        const auto directPort = access_.directPortConfig();
        if (relay) {
            directPortButton_->setValueText(tr("仅中继"));
            directPortButton_->setValueTone(NavRowButton::ValueTone::Muted);
        } else if (directPort.enabled && directPort.publicPort >= 1024) {
            directPortButton_->setValueText(tr("UDP %1 ▸").arg(directPort.publicPort));
            directPortButton_->setValueTone(NavRowButton::ValueTone::Accent);
        } else {
            directPortButton_->setValueText(tr("未启用 ▸"));
            directPortButton_->setValueTone(NavRowButton::ValueTone::Secondary);
        }
        const bool quick = logged && access_.accessMode() == AccessMode::OneTimePassword && access_.receiving();
        if (quick && access_.oneTimePassword().isEmpty())
            ensureOneTimeCode();
        oneTimeCard_->setVisible(quick);
        if (quick)
            updateOneTimeDisplay();
        updateAccountSize();
        updating_ = false;
    }

    void updateAccountSize()
    {
        if (sizing_)
            return;
        sizing_ = true;
        auto *root = layout();
        if (root) {
            root->invalidate();
            root->activate();
            const int height = qMax(60, root->sizeHint().height());
            if (height != this->height() || width() != 292)
                resize(292, height);
        }
        if (isVisible())
            positionNearAnchor();
        sizing_ = false;
    }

    void positionNearAnchor()
    {
        if (!anchor_)
            return;
        const QPoint anchorTop = anchor_->mapToGlobal(QPoint(0, 0));
        QScreen *screen = QGuiApplication::screenAt(anchorTop);
        if (!screen)
            screen = QGuiApplication::primaryScreen();
        const QRect available = screen ? screen->availableGeometry() : QRect(0, 0, 1024, 768);
        const int popupWidth = width() > 0 ? width() : 292;
        const int popupHeight = height() > 0 ? height() : sizeHint().height();
        int x = anchorTop.x() + anchor_->width() - popupWidth;
        int y = anchorTop.y() + anchor_->height() + 6;
        if (y + popupHeight > available.bottom() + 1) {
            const int above = anchorTop.y() - 6 - popupHeight;
            y = above >= available.top() ? above : qMax(available.top(), available.bottom() + 1 - popupHeight);
        }
        x = qBound(available.left(), x, qMax(available.left(), available.right() + 1 - popupWidth));
        y = qBound(available.top(), y, qMax(available.top(), available.bottom() + 1 - popupHeight));
        move(x, y);
    }

    QPointer<QWidget> anchor_;
    InternetAccess &access_;
    QFrame *accountCard_ = nullptr;
    QFrame *onlineBadge_ = nullptr;
    QLabel *onlineDot_ = nullptr, *onlineText_ = nullptr, *avatarLabel_ = nullptr;
    ElidedLabel *nicknameLabel_ = nullptr, *emailLabel_ = nullptr;
    InternetSwitch *allowSwitch_ = nullptr;
    NavRowButton *modeButton_ = nullptr;
    QFrame *oneTimeCard_ = nullptr;
    QLabel *oneTimeCodeLabel_ = nullptr, *oneTimeCountdownLabel_ = nullptr;
    QPushButton *copyOneTimeButton_ = nullptr, *refreshOneTimeButton_ = nullptr;
    NavRowButton *devicesButton_ = nullptr;
    SegmentedControl *routeRow_ = nullptr;
    QPushButton *directRouteButton_ = nullptr, *relayRouteButton_ = nullptr;
    ElidedLabel *routeNote_ = nullptr;
    NavRowButton *directPortButton_ = nullptr;
    QPushButton *logoutButton_ = nullptr;
    QTimer *copyFeedback_ = nullptr, *oneTimeTimer_ = nullptr;
    bool updating_ = false, refreshing_ = false, sizing_ = false, theming_ = false;
};
} // 匿名命名空间

// ---------------------------------------------------------------------------
// 访问密码模态验证入口
// ---------------------------------------------------------------------------
std::optional<DesktopControls::AccessPasswordResult> promptAccountAccessPassword(
    const QByteArray &peerKey, const QString &peerName, const QString &mode,
    bool retryAfterError, QWidget *parent)
{
    Q_UNUSED(peerKey);
    Dialog dialog(parent, Dialog::Width::Compact, QObject::tr("访问验证"));
    dialog.setObjectName("accessPasswordDialog");
    dialog.setModal(true);
    const bool oneTime = mode == QStringLiteral("one_time_password");
    const auto modeLabel = oneTime ? QObject::tr("一次性动态密码") : QObject::tr("固定安全密码");
    dialog.setHeader(Dialog::Icon::None, QObject::tr("访问验证"),
                     QObject::tr("对方请求查看或控制本机桌面，请完成访问验证"));

    // 顶部目标设备信息卡片：只展示设备名与验证模式，不暴露任何网络地址。
    auto *peerCard = dialog.addCard(QMargins(14, 10, 14, 10), 6);
    auto *peerSurface = peerCard->parentWidget();
    peerSurface->setObjectName("accessPasswordPeerCard");
    auto *peerNameLabel = Dialog::makeLabel(peerSurface, peerName.isEmpty() ? QObject::tr("未知设备") : peerName,
                                            Text::Primary);
    peerNameLabel->setObjectName("accessPasswordPeerName");
    peerNameLabel->setWordWrap(true);
    auto nameFont = peerNameLabel->font();
    nameFont.setPixelSize(13);
    nameFont.setWeight(QFont::DemiBold);
    peerNameLabel->setFont(nameFont);
    peerCard->addWidget(peerNameLabel);
    auto *modeRow = new QHBoxLayout;
    modeRow->setSpacing(6);
    auto *modeBadge = Dialog::makeBadge(peerSurface, modeLabel,
                                        oneTime ? Tone::Warning : Tone::Info);
    modeBadge->setObjectName("accessPasswordModeLabel");
    modeRow->addWidget(modeBadge);
    modeRow->addStretch(1);
    peerCard->addLayout(modeRow);

    auto *form = dialog.addCard(QMargins(14, 12, 14, 12), 8);
    auto *surface = form->parentWidget();
    auto *inputLabel = Dialog::makeLabel(surface, oneTime ? QObject::tr("一次性动态码") : QObject::tr("访问密码"),
                                         Text::Primary);
    QLineEdit *input = nullptr;
    QCheckBox *remember = nullptr;
    if (oneTime) {
        input = Dialog::makeInput(surface);
        input->setObjectName("accessPasswordInput");
        input->setAccessibleName(QObject::tr("一次性动态码"));
        input->setPlaceholderText(QObject::tr("请输入 6 位动态码"));
        input->setMaxLength(64);
        input->setAlignment(Qt::AlignCenter);
        Dialog::setMonospaceFont(*input);
        auto font = input->font();
        font.setPixelSize(20);
        font.setWeight(QFont::DemiBold);
        font.setLetterSpacing(QFont::AbsoluteSpacing, 4);
        input->setFont(font);
        inputLabel->setBuddy(input);
        form->addWidget(inputLabel);
        form->addWidget(input);
    } else {
        input = Dialog::makeInput(surface);
        input->setObjectName("accessPasswordInput");
        input->setAccessibleName(QObject::tr("访问密码"));
        input->setEchoMode(QLineEdit::Password);
        input->setMaxLength(128);
        inputLabel->setBuddy(input);
        makeSecretToggle(input, surface, "accessPasswordToggle");
        form->addWidget(inputLabel);
        form->addWidget(input);
        remember = Dialog::makeCheckBox(surface, QObject::tr("在本机钥匙串中记住该设备的访问密码"));
        remember->setObjectName("rememberPasswordCheck");
        remember->setAccessibleName(QObject::tr("在本机钥匙串中记住该设备的访问密码"));
        remember->setChecked(true);
        form->addWidget(remember);
    }

    QLabel *hint = nullptr;
    if (oneTime) {
        auto *hintFrame = new QFrame(surface);
        hintFrame->setObjectName("accessPasswordOneTimeHintBar");
        hintFrame->setAttribute(Qt::WA_StyledBackground);
        auto *hintLayout = new QVBoxLayout(hintFrame);
        hintLayout->setContentsMargins(10, 8, 10, 8);
        hint = Dialog::makeLabel(hintFrame, QObject::tr("该密码为被控端自动生成的一次性动态码，本次连接建立后将立即作废"),
                                 Text::Primary);
        hint->setObjectName("accessPasswordOneTimeHint");
        hint->setWordWrap(true);
        hintLayout->addWidget(hint);
        form->addWidget(hintFrame);
    }

    auto *error = Dialog::makeLabel(surface, {}, Text::Primary);
    error->setObjectName("accessPasswordError");
    error->setWordWrap(true);
    error->setVisible(retryAfterError);
    if (retryAfterError)
        error->setText(QObject::tr("密码不正确，请核对后重新输入"));
    form->addWidget(error);

    auto *cancel = dialog.addFooterButton(QObject::tr("取消"), Role::Secondary);
    cancel->setObjectName("accessPasswordCancel");
    auto *submit = dialog.addFooterButton(QObject::tr("验证并连接"), Role::Primary);
    submit->setObjectName("accessPasswordSubmit");

    const auto applyTheme = [&dialog, hint, error, oneTime] {
        const auto &tk = tokens(dark(&dialog));
        if (error && error->isVisible())
            applyMessageColor(error, 3);
        if (oneTime && hint) {
            if (auto *frame = qobject_cast<QFrame *>(hint->parentWidget()))
                frame->setStyleSheet(QStringLiteral(
                    "QFrame#accessPasswordOneTimeHintBar{background:%1;border:1px solid %2;border-radius:7px;}"
                    "QLabel#accessPasswordOneTimeHint{color:%3;}")
                    .arg(color(tk.warningBg), color(tk.warningFg), color(tk.warningFg)));
        }
    };
    const auto submitInput = [&dialog, input, error, submit] {
        if (input->text().isEmpty()) {
            error->setText(QObject::tr("请输入访问密码。"));
            error->setVisible(true);
            applyMessageColor(error, 3);
            settleDialogSize(dialog, 420);
            input->setFocus();
            return;
        }
        if (error->isVisible() && error->text() != QObject::tr("密码不正确，请核对后重新输入")) {
            error->setVisible(false);
            settleDialogSize(dialog, 420);
        }
        dialog.accept();
    };
    QObject::connect(cancel, &QPushButton::clicked, &dialog, &QDialog::reject);
    QObject::connect(submit, &QPushButton::clicked, &dialog, submitInput);
    QObject::connect(input, &QLineEdit::returnPressed, submit, &QPushButton::click);
    QObject::connect(&dialog, &Dialog::themeChanged, &dialog, applyTheme);
    QObject::connect(input, &QLineEdit::textChanged, &dialog, [error, dialog = &dialog] {
        if (error->isVisible() && error->text() == QObject::tr("请输入访问密码。")) {
            error->setVisible(false);
            settleDialogSize(*dialog, 420);
        }
    });
    settleDialogSize(dialog, 420);
    applyTheme();
    input->setFocus();
    if (dialog.exec() != QDialog::Accepted)
        return std::nullopt;
    DesktopControls::AccessPasswordResult result;
    result.secret = input->text();
    result.remember = !oneTime && remember && remember->isChecked();
    return result;
}

// ---------------------------------------------------------------------------
// 对外入口与旧函数转发
// ---------------------------------------------------------------------------
void openAccountAuthDialog(QWidget *parent, InternetAccess &access, int initialTab)
{
    static QPointer<AccountAuthDialog> current;
    if (current) {
        if (current->isVisible()) {
            current->showTab(initialTab);
            current->show();
            current->raise();
            current->activateWindow();
            return;
        }
        current->deleteLater();
        current = nullptr;
    }
    auto *dialog = new AccountAuthDialog(parent, access, initialTab);
    current = dialog;
    dialog->show();
    dialog->raise();
    dialog->activateWindow();
}

void openAccountAccessModeDialog(QWidget *parent, InternetAccess &access)
{
    static QPointer<AccountAccessModeDialog> current;
    if (current) {
        if (current->isVisible()) {
            current->show();
            current->raise();
            current->activateWindow();
            return;
        }
        current->deleteLater();
        current = nullptr;
    }
    auto *dialog = new AccountAccessModeDialog(parent, access);
    current = dialog;
    dialog->show();
    dialog->raise();
    dialog->activateWindow();
}

void openAccountDirectPortDialog(QWidget *parent, InternetAccess &access)
{
    static QPointer<AccountDirectPortDialog> current;
    if (current) {
        if (current->isVisible()) {
            current->show();
            current->raise();
            current->activateWindow();
            return;
        }
        current->deleteLater();
        current = nullptr;
    }
    auto *dialog = new AccountDirectPortDialog(parent, access);
    current = dialog;
    dialog->show();
    dialog->raise();
    dialog->activateWindow();
}

void openAccountDevicesDialog(QWidget *parent, InternetAccess &access)
{
    static QPointer<AccountDevicesDialog> current;
    if (current) {
        if (current->isVisible()) {
            current->show();
            current->raise();
            current->activateWindow();
            return;
        }
        current->deleteLater();
        current = nullptr;
    }
    auto *dialog = new AccountDevicesDialog(parent, access);
    current = dialog;
    dialog->show();
    dialog->raise();
    dialog->activateWindow();
}

// 永久注销账号二次确认弹窗，对齐 Penpot「桌面 · 09 永久注销账号确认弹窗」。
void openAccountDeleteDialog(QWidget *parent, InternetAccess &access)
{
    static QPointer<Dialog> current;
    if (current) {
        if (current->isVisible()) {
            current->show();
            current->raise();
            current->activateWindow();
            return;
        }
        current->deleteLater();
        current = nullptr;
    }
    const auto email = access.accountEmail().trimmed();
    const int deviceCount = int(access.allAccountDevices().size());
    auto *dialog = new Dialog(parent, Dialog::Width::Standard, QObject::tr("永久注销账号"));
    current = dialog;
    dialog->setObjectName("deleteAccountDialog");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setHeader(Dialog::Icon::Warning, QObject::tr("确认永久注销账号？"),
                      QObject::tr("此操作不可恢复，请谨慎确认"));

    // 风险提示卡：通过 addCard 构建并按当前浅/深色主题着色。
    auto *riskLayout = dialog->addCard(QMargins(14, 12, 14, 12), 5);
    auto *riskSurface = riskLayout->parentWidget();
    const bool isDarkTheme = dark(dialog);
    const auto &theme = uiTheme(isDarkTheme);
    if (auto *frame = qobject_cast<QFrame *>(riskSurface)) {
        frame->setObjectName("deleteAccountRiskCard");
        frame->setStyleSheet(QStringLiteral(
            "QFrame#deleteAccountRiskCard{background:%1;border:1px solid %2;border-radius:8px;}")
            .arg(QLatin1StringView(theme.dangerFill), QLatin1StringView(theme.dangerSoftBorder)));
    }
    const QStringList risks = {
        email.isEmpty() ? QObject::tr("• 永久删除云端账号及个人资料")
                        : QObject::tr("• 永久删除云端账号（%1）及资料").arg(email),
        QObject::tr("• 立即解绑全部 %1 台设备并断开跨网会话").arg(deviceCount),
        QObject::tr("• 本地保存的局域网配对记录保留，不受影响")
    };
    QList<QLabel *> riskLabels;
    for (const auto &line : risks) {
        auto *lbl = new QLabel(line, riskSurface);
        lbl->setWordWrap(true);
        lbl->setTextFormat(Qt::PlainText);
        lbl->setStyleSheet(QStringLiteral("color:%1;font-size:12px;background:transparent;")
                               .arg(QLatin1StringView(theme.danger)));
        riskLayout->addWidget(lbl);
        riskLabels.append(lbl);
    }

    // 二次验证密码输入框 + 内嵌显隐切换按钮。
    auto *pwdCard = dialog->addCard();
    auto *surface = pwdCard->parentWidget();
    auto *pwdLabel = Dialog::makeLabel(surface, QObject::tr("请输入当前账号密码以确认注销"), Text::Secondary);
    pwdLabel->setWordWrap(true);
    pwdCard->addWidget(pwdLabel);
    auto *pwdEdit = Dialog::makeInput(surface);
    pwdEdit->setObjectName("deleteAccountPasswordEdit");
    pwdEdit->setAccessibleName(QObject::tr("当前账号密码"));
    pwdEdit->setEchoMode(QLineEdit::Password);
    pwdEdit->setPlaceholderText(QObject::tr("请输入当前账号密码"));
    pwdEdit->setFixedHeight(34);
    auto *toggle = Dialog::makeInlineButton(pwdEdit, QObject::tr("显示"));
    toggle->setObjectName("deleteAccountPasswordToggle");
    toggle->setAccessibleName(QObject::tr("显示密码"));
    toggle->setCursor(Qt::PointingHandCursor);
    toggle->setFixedSize(46, 24);
    auto *pwdInner = new QHBoxLayout(pwdEdit);
    pwdInner->setContentsMargins(0, 0, 6, 0);
    pwdInner->addStretch(1);
    pwdInner->addWidget(toggle);
    pwdEdit->setTextMargins(0, 0, 50, 0);
    QObject::connect(toggle, &QPushButton::clicked, pwdEdit, [pwdEdit, toggle] {
        const bool hidden = pwdEdit->echoMode() == QLineEdit::Password;
        pwdEdit->setEchoMode(hidden ? QLineEdit::Normal : QLineEdit::Password);
        toggle->setText(hidden ? QObject::tr("隐藏") : QObject::tr("显示"));
        toggle->setAccessibleName(hidden ? QObject::tr("隐藏密码") : QObject::tr("显示密码"));
    });
    pwdCard->addWidget(pwdEdit);

    auto *errorLabel = new QLabel(surface);
    errorLabel->setObjectName("deleteAccountErrorLabel");
    errorLabel->setWordWrap(true);
    errorLabel->setTextFormat(Qt::PlainText);
    errorLabel->setStyleSheet(QStringLiteral("color:%1;font-size:12px;background:transparent;")
                                  .arg(QLatin1StringView(theme.danger)));
    errorLabel->setVisible(false);
    pwdCard->addWidget(errorLabel);

    QObject::connect(dialog, &Dialog::themeChanged, dialog, [dialog, riskSurface, riskLabels, errorLabel] {
        const auto &t = uiTheme(dark(dialog));
        if (auto *frame = qobject_cast<QFrame *>(riskSurface)) {
            frame->setStyleSheet(QStringLiteral(
                "QFrame#deleteAccountRiskCard{background:%1;border:1px solid %2;border-radius:8px;}")
                .arg(QLatin1StringView(t.dangerFill), QLatin1StringView(t.dangerSoftBorder)));
        }
        for (auto *lbl : riskLabels)
            lbl->setStyleSheet(QStringLiteral("color:%1;font-size:12px;background:transparent;")
                                   .arg(QLatin1StringView(t.danger)));
        errorLabel->setStyleSheet(QStringLiteral("color:%1;font-size:12px;background:transparent;")
                                      .arg(QLatin1StringView(t.danger)));
    });

    auto *cancel = dialog->addFooterButton(QObject::tr("取消"), Role::Secondary);
    auto *confirm = dialog->addFooterButton(QObject::tr("确认永久注销"), Role::Danger);
    confirm->setObjectName("deleteAccountConfirmButton");
    QObject::connect(cancel, &QPushButton::clicked, dialog, &QDialog::reject);

    auto busy = std::make_shared<bool>(false);
    auto setBusy = [cancel, confirm, pwdEdit, busy](bool active) {
        *busy = active;
        cancel->setEnabled(!active);
        pwdEdit->setEnabled(!active);
        confirm->setEnabled(!active);
        confirm->setText(active ? QObject::tr("注销中…") : QObject::tr("确认永久注销"));
    };

    QObject::connect(confirm, &QPushButton::clicked, dialog, [pwdEdit, errorLabel, &access, setBusy, busy] {
        if (*busy)
            return;
        const auto password = pwdEdit->text();
        if (password.isEmpty()) {
            errorLabel->setText(QObject::tr("请输入当前账号密码"));
            errorLabel->setVisible(true);
            pwdEdit->setFocus();
            return;
        }
        errorLabel->setVisible(false);
        setBusy(true);
        access.deleteAccount(password);
    });
    QObject::connect(pwdEdit, &QLineEdit::returnPressed, confirm, &QPushButton::click);
    QObject::connect(&access, &InternetAccess::accountActionFinished, dialog,
                     [dialog, errorLabel, pwdEdit, setBusy](const QString &action, bool ok, const QString &,
                                                            const QString &message) {
                         if (action != QStringLiteral("account.deleteAccount"))
                             return;
                         if (ok) {
                             dialog->accept();
                             return;
                         }
                         setBusy(false);
                         errorLabel->setText(message.isEmpty() ? QObject::tr("注销账号失败，请稍后重试") : message);
                         errorLabel->setVisible(true);
                         pwdEdit->setFocus();
                         pwdEdit->selectAll();
                     });
    settleDialogSize(*dialog, 440);
    dialog->show();
    dialog->raise();
    dialog->activateWindow();
    pwdEdit->setFocus();
}

void openAccountMenu(QWidget *anchor, InternetAccess &access)
{
    static QPointer<AccountMenuPopup> current;
    if (current && current->isVisible()) {
        current->close();
        current = nullptr;
    }
    auto *popup = new AccountMenuPopup(anchor, access);
    current = popup;
    popup->showNearAnchor();
}

QString networkBadgeStyle(bool dark, NetworkTone tone, bool button)
{
    const char *bg, *fg;
    switch (tone) {
    case NetworkTone::Online:
        bg = dark ? "#1B433F" : "#DDF5EC"; fg = dark ? "#A2EFD4" : "#106047"; break;
    case NetworkTone::Pending:
        bg = dark ? "#473620" : "#FFF1D9"; fg = dark ? "#FFCA83" : "#8D5100"; break;
    case NetworkTone::Failed:
        bg = dark ? "#4A2637" : "#FFE9ED"; fg = dark ? "#FFB6C4" : "#A62C43"; break;
    default:
        bg = dark ? "#293F62" : "#E4EFFF"; fg = dark ? "#96C4FF" : "#205BCD"; break;
    }
    return QStringLiteral("background:%1; color:%2; border-radius:%3px; padding:0 8px; font-size:%4px; font-weight:500;")
        .arg(QLatin1StringView(bg), QLatin1StringView(fg)).arg(button ? 6 : 10).arg(button ? 12 : 11);
}

void openInternetSettings(QWidget *owner, InternetAccess &access)
{
    // 旧入口在 Stage 3.3 转发到新版账号入口，避免旧引用失效。
    if (access.loggedIn())
        openAccountAccessModeDialog(owner, access);
    else
        openAccountAuthDialog(owner, access);
}

void openInternetPairing(QWidget *owner, InternetAccess &access)
{
    if (access.loggedIn())
        openAccountDevicesDialog(owner, access);
    else
        openAccountAuthDialog(owner, access);
}

void showInternetWaiting(QWidget *owner, DesktopSession &session)
{
    auto *d = new Dialog(owner, Dialog::Width::Standard, QObject::tr("连接到 %1").arg(session.peerName()));
    d->setAttribute(Qt::WA_DeleteOnClose);
    d->setObjectName("internetWaiting");
    d->setHeader(Dialog::Icon::None, session.interactive() ? QObject::tr("等待对方允许控制") : QObject::tr("等待对方允许查看"),
                 QObject::tr("已验证设备身份，正在等待对方确认本次请求。"),
                 session.route().route == ConnectionRoute::DirectPort ? QObject::tr("固定端口直连")
                 : session.route().route == ConnectionRoute::Direct ? QObject::tr("P2P 直连")
                                                                    : QObject::tr("加密中继"));
    auto *card = d->addCard();
    auto *row = new QHBoxLayout;
    auto *name = Dialog::makeLabel(d);
    name->setText(name->fontMetrics().elidedText(session.peerName(), Qt::ElideRight, 175));
    name->setToolTip(session.peerName());
    row->addWidget(name);
    row->addStretch();
    auto *id = Dialog::makeLabel(d, InternetAccess::formatId(session.route().peerId), Text::Secondary);
    Dialog::setMonospaceFont(*id);
    row->addWidget(id);
    card->addLayout(row);
    card->addWidget(Dialog::makeDivider(d));
    static_cast<void>(0);
    auto *note = Dialog::makeLabel(card->parentWidget(),
                                   QObject::tr("对方有 45 秒确认。等待期间不会传输桌面画面或键鼠输入。"),
                                   Text::Secondary);
    note->setWordWrap(true);
    card->addWidget(note);
    auto *cancel = d->addFooterButton(QObject::tr("取消请求"), Role::Secondary);
    QObject::connect(cancel, &QPushButton::clicked, d, &QDialog::reject);
    QObject::connect(d, &QDialog::rejected, &session, [&session, sid = session.route().sessionId] {
        if (session.state() == DesktopSession::Waiting && session.route().sessionId == sid)
            session.stop();
    });
    QObject::connect(&session, &DesktopSession::changed, d, [d, &session] {
        if (session.state() != DesktopSession::Waiting)
            d->accept();
    });
    d->open();
}
} // namespace wwmm
