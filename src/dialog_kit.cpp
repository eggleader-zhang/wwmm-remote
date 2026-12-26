#include "dialog_kit.h"
#include "wwmm_theme.h"
#include <QCheckBox>
#include <QCloseEvent>
#include <QFrame>
#include <QGraphicsDropShadowEffect>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QStyle>
#include <QStyleHints>
#include <QTextDocument>
#include <QTextEdit>
#include <QVariantAnimation>
#include <QVBoxLayout>
#include <QtMath>
#include <array>
#include <memory>

namespace wwmm {
namespace {
using Icon = UnifiedDialog::Icon;
using Tone = UnifiedDialog::Tone;
using ButtonRole = UnifiedDialog::ButtonRole;
using TextRole = UnifiedDialog::TextRole;

constexpr int bodyPadding = 20;
constexpr int cardPadding = 16;

struct SemanticColors {
    const char *background, *foreground;
};

// Penpot 的表面、边框、文字和控件令牌供样式表与自绘控件共用。
struct DialogColors {
    const char *window, *surface, *footer, *input;
    const char *border, *cardBorder, *divider, *inputBorder, *focus;
    const char *text, *secondaryText, *disabledText, *accent;
    const char *primary, *primaryHover;
    const char *secondary, *secondaryBorder, *secondaryHover, *secondaryPressed;
    const char *subtle, *subtleBorder, *subtleHover;
    const char *danger, *progressTrack, *progressFill;
    std::array<SemanticColors, 4> semantic; // 顺序与 Tone 一致，下载图标共用信息色。
};

bool usesDarkColors(const QPalette &palette)
{
    const auto scheme = QGuiApplication::styleHints()->colorScheme();
    return scheme == Qt::ColorScheme::Unknown ? qGray(palette.color(QPalette::Window).rgb()) < 128
                                             : scheme == Qt::ColorScheme::Dark;
}

const DialogColors &dialogColors(bool dark)
{
    static constexpr DialogColors light{
        lightUiTheme.window, lightUiTheme.surface, "#F6F8FC", lightUiTheme.surface,
        lightUiTheme.divider, lightUiTheme.border, "#E4E8EF", "#C3CEDF", lightUiTheme.accent,
        lightUiTheme.text, lightUiTheme.secondary, lightUiTheme.muted, lightUiTheme.accent,
        lightUiTheme.primary, "#194BAE",
        "#FFFFFF", "#C3CEDF", "#DFE7F3", "#D8E3F3",
        "#F8FAFE", "#D5DFEC", "#DFE7F3",
        "#C34748", "#DFE7F3", "#205BCD",
        {{{"#E4EFFF", "#205BCD"}, {"#DDF5EC", "#086649"}, {"#FFF1D9", "#8D5100"}, {"#FFE9ED", "#A62C43"}}}
    };
    static constexpr DialogColors darkColors{
        darkUiTheme.window, darkUiTheme.surface, "#192437", "#111C2D",
        darkUiTheme.divider, darkUiTheme.border, "#32425A", darkUiTheme.border, "#74ABFF",
        "#EAF1FC", darkUiTheme.muted, darkUiTheme.disabled, darkUiTheme.accent,
        darkUiTheme.primary, "#2758B9",
        "#2E3542", "#394960", "#3A4354", "#31425C",
        "#26354B", "#394960", "#31425C",
        "#C34748", "#32425A", "#74ABFF",
        {{{"#293F62", "#96C4FF"}, {"#204441", "#67D391"}, {"#473620", "#FFCA83"}, {"#4A2637", "#FFB6C4"}}}
    };
    return dark ? darkColors : light;
}

Tone iconTone(Icon icon)
{
    switch (icon) {
    case Icon::Success: return Tone::Success;
    case Icon::Warning: return Tone::Warning;
    case Icon::Error: return Tone::Error;
    default: return Tone::Info;
    }
}

const char *buttonRoleName(ButtonRole role)
{
    switch (role) {
    case ButtonRole::Primary: return "primary";
    case ButtonRole::Secondary: return "secondary";
    case ButtonRole::Subtle: return "subtle";
    case ButtonRole::Danger: return "danger";
    }
    Q_UNREACHABLE_RETURN("secondary");
}

QString dialogStyle(const DialogColors &colors)
{
    auto style = QStringLiteral(R"(
        QWidget[dialogPart="body"] { background: %1; }
        QFrame[dialogPart="card"] { background: %2; border: 1px solid %3; border-radius: 10px; }
        QWidget[dialogPart="footer"] { background: %4; }
        QFrame[dialogPart="divider"] { background: %5; border: none; }
        QLabel[dialogText="primary"], QLabel[dialogText="title"], QCheckBox[dialogCheck="true"] { color: %6; }
        QLabel[dialogText="secondary"] { color: %7; }
        QLabel[dialogText="muted"] { color: %10; }
        QTextEdit[dialogPart="message"] { background: transparent; border: none; color: %6; selection-background-color: %8; }
        QLabel[dialogText] { background: transparent; }
        QLabel[dialogText="accent"] { color: %9; }
    )").arg(colors.window, colors.surface, colors.cardBorder, colors.footer, colors.divider,
             colors.text, colors.secondaryText, colors.primary, colors.accent, colors.disabledText);
    style += QStringLiteral(R"(
        QLineEdit[dialogInput="true"] {
            background: %1; color: %2; placeholder-text-color: %3;
            border: 1px solid %4; border-radius: 7px; padding: 0 10px;
            selection-background-color: %5; selection-color: white;
        }
        QLineEdit[dialogInput="true"]:focus { border-color: %6; }
        QPushButton[dialogButton] { border: 1px solid transparent; border-radius: 7px; padding: 0 16px; }
        QPushButton[dialogInline="true"] { padding: 0 12px; }
        QPushButton[dialogButton="primary"] { background: %5; color: white; }
        QPushButton[dialogButton="primary"]:hover, QPushButton[dialogButton="primary"]:pressed { background: %7; }
        QPushButton[dialogButton="danger"] { background: %8; color: white; }
        QPushButton[dialogButton="danger"]:hover, QPushButton[dialogButton="danger"]:pressed { background: #A62C43; }
    )").arg(colors.input, colors.text, colors.disabledText, colors.inputBorder, colors.primary, colors.focus,
             colors.primaryHover, colors.danger);
    style += QStringLiteral(R"(
        QPushButton[dialogButton="secondary"] { background: %1; border-color: %2; color: %3; }
        QPushButton[dialogButton="secondary"]:hover { background: %4; }
        QPushButton[dialogButton="secondary"]:pressed { background: %5; }
        QPushButton[dialogButton="subtle"] { background: %6; border-color: %7; color: %3; }
        QPushButton[dialogButton="subtle"]:hover, QPushButton[dialogButton="subtle"]:pressed { background: %8; }
        QPushButton[dialogButton="secondary"]:focus, QPushButton[dialogButton="subtle"]:focus { border-color: %9; }
        QPushButton[dialogButton="primary"]:focus, QPushButton[dialogButton="danger"]:focus { border-color: %3; }
        QPushButton[dialogButton]:disabled { background: %10; border-color: %11; color: %12; }
    )").arg(colors.secondary, colors.secondaryBorder, colors.text, colors.secondaryHover, colors.secondaryPressed,
             colors.subtle, colors.subtleBorder, colors.subtleHover, colors.accent, colors.footer, colors.border,
             colors.disabledText);
    for (size_t i = 0; i < colors.semantic.size(); ++i) {
        const auto &[background, foreground] = colors.semantic[i];
        style += QStringLiteral("QLabel[dialogBadge=\"%1\"] { background: %2; color: %3; border-radius: 10px; padding: 0 8px; }\n")
                     .arg(i).arg(background, foreground);
    }
    return style;
}

void setDialogFont(QWidget &widget, int pixels, QFont::Weight weight = QFont::Normal)
{
    auto font = widget.font();
    font.setPixelSize(pixels);
    font.setWeight(weight);
    widget.setFont(font);
}

void styleLabel(QLabel &label, TextRole role)
{
    constexpr std::array roleNames{"primary", "secondary", "accent", "muted"};
    label.setTextFormat(Qt::PlainText);
    label.setProperty("dialogText", roleNames[size_t(role)]);
    setDialogFont(label, 12);
}

class ElidedLabel final : public QLabel {
public:
    ElidedLabel(UnifiedDialog &dialog, QWidget *parent, TextRole role) : QLabel(parent), role_(role)
    {
        styleLabel(*this, role);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        connect(&dialog, &UnifiedDialog::themeChanged, this, qOverload<>(&QWidget::update));
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        const auto area = contentsRect();
        QPainter painter(this);
        // 自绘文本直接读取窗口主题的角色色，确保与 Penpot 令牌一致。
        const auto &colors = dialogColors(usesDarkColors(window()->palette()));
        const std::array roleColors{colors.text, colors.secondaryText, colors.accent, colors.disabledText};
        painter.setPen(QColor(roleColors[size_t(role_)]));
        painter.drawText(area, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine,
                         fontMetrics().elidedText(text(), Qt::ElideRight, area.width()));
    }

private:
    TextRole role_;
};

QPushButton *makeButton(QWidget *parent, const QString &text, ButtonRole role, int pixels)
{
    auto *button = new QPushButton(text, parent);
    button->setProperty("dialogButton", buttonRoleName(role));
    button->setAutoDefault(false);
    const auto weight = role == ButtonRole::Primary || role == ButtonRole::Danger ? QFont::DemiBold : QFont::Normal;
    setDialogFont(*button, pixels, weight);
    return button;
}
} // 匿名命名空间

class DialogHeaderIcon final : public QWidget {
public:
    explicit DialogHeaderIcon(QWidget *parent) : QWidget(parent)
    {
        setObjectName("dialogHeaderIcon");
        hide();
    }

    void setIcon(Icon icon, int appSize)
    {
        icon_ = icon;
        setVisible(icon != Icon::None);
        const auto side = icon == Icon::App ? appSize : 36;
        setFixedSize(side, side);
        update();
    }

    Icon icon() const { return icon_; }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        if (icon_ == Icon::App) {
            const QIcon app(QStringLiteral(":/icons/wwmm.png"));
            QPainterPath mask;
            mask.addRoundedRect(QRectF(rect()), 10, 10);
            painter.setClipPath(mask);
            painter.drawPixmap(0, 0, app.pixmap(size(), devicePixelRatioF()));
            return;
        }

        const auto &colors = dialogColors(usesDarkColors(window()->palette())).semantic[size_t(iconTone(icon_))];
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(colors.background));
        painter.drawRoundedRect(QRectF(rect()), 10, 10);
        painter.setPen(QPen(QColor(colors.foreground), 1.75, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.setBrush(Qt::NoBrush);
        painter.translate(8, 8);

        switch (icon_) {
        case Icon::Download:
            painter.drawLine(QPointF(10, 2), QPointF(10, 12));
            painter.drawPolyline(QPolygonF{QPointF(6, 8), QPointF(10, 12), QPointF(14, 8)});
            painter.drawPolyline(QPolygonF{QPointF(3, 12), QPointF(3, 17), QPointF(17, 17), QPointF(17, 12)});
            break;
        case Icon::Info:
            painter.drawEllipse(QRectF(2, 2, 16, 16));
            painter.drawPoint(QPointF(10, 6));
            painter.drawLine(QPointF(10, 9), QPointF(10, 14));
            break;
        case Icon::Success:
            painter.drawEllipse(QRectF(2, 2, 16, 16));
            painter.drawPolyline(QPolygonF{QPointF(6, 10), QPointF(9, 13), QPointF(14, 7)});
            break;
        case Icon::Warning: {
            QPainterPath triangle;
            triangle.moveTo(10, 2);
            triangle.lineTo(18, 17);
            triangle.lineTo(2, 17);
            triangle.closeSubpath();
            painter.drawPath(triangle);
            painter.drawLine(QPointF(10, 7), QPointF(10, 11));
            painter.drawPoint(QPointF(10, 14));
            break;
        }
        case Icon::Error:
            painter.drawEllipse(QRectF(2, 2, 16, 16));
            painter.drawLine(QPointF(7, 7), QPointF(13, 13));
            painter.drawLine(QPointF(13, 7), QPointF(7, 13));
            break;
        case Icon::None:
        case Icon::App:
            break;
        }
    }

private:
    Icon icon_ = Icon::None;
};

class DialogProgressBar final : public QProgressBar {
public:
    explicit DialogProgressBar(QWidget *parent) : QProgressBar(parent)
    {
        setFixedHeight(8);
        setTextVisible(false);
        setRange(0, 0);
        setValue(0);
        animation_.setStartValue(0.0);
        animation_.setEndValue(1.0);
        animation_.setDuration(1350);
        animation_.setLoopCount(-1);
        connect(&animation_, &QVariantAnimation::valueChanged, this, qOverload<>(&QWidget::update));
    }

    void setProgress(std::optional<int> percent)
    {
        setRange(0, percent ? 100 : 0);
        setValue(percent.value_or(0));
        updateAnimation();
        update();
    }

protected:
    void showEvent(QShowEvent *event) override
    {
        QProgressBar::showEvent(event);
        updateAnimation();
    }

    void hideEvent(QHideEvent *event) override
    {
        animation_.stop();
        QProgressBar::hideEvent(event);
    }

    void paintEvent(QPaintEvent *) override
    {
        const auto &colors = dialogColors(usesDarkColors(window()->palette()));
        const QRectF track(rect());
        constexpr qreal radius = 4;
        QPainterPath capsule;
        capsule.addRoundedRect(track, radius, radius);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.fillPath(capsule, QColor(colors.progressTrack));
        painter.setClipPath(capsule);
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(colors.progressFill));

        if (maximum() == 0) {
            const auto segment = track.width() * 0.32;
            const auto x = (track.width() + segment) * animation_.currentValue().toReal() - segment;
            painter.drawRoundedRect(QRectF(x, 0, segment, track.height()), radius, radius);
        } else if (value() > 0) {
            const auto fill = track.width() * value() / maximum();
            painter.drawRoundedRect(QRectF(0, 0, fill, track.height()), radius, radius);
        }
    }

private:
    void updateAnimation()
    {
        if (!isVisible() || maximum() != 0)
            animation_.stop();
        else if (animation_.state() != QAbstractAnimation::Running)
            animation_.start();
    }

    QVariantAnimation animation_;
};

UnifiedDialog::UnifiedDialog(QWidget *parent, Width width, const QString &windowTitle)
    : QDialog(parent)
{
#ifdef Q_OS_WIN
    setWindowFlag(Qt::MSWindowsFixedSizeDialogHint);
#endif
    setWindowTitle(windowTitle);
    setFixedWidth(int(width));
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    // 先按设计宽度计算内容高度，再由外层布局锁定窗口尺寸。
    outer->setSizeConstraint(QLayout::SetFixedSize);
    client_ = new QWidget(this);
    client_->setFixedWidth(int(width));
    outer->addWidget(client_);
    auto *layout = new QVBoxLayout(client_);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    auto *body = new QWidget(client_);
    body->setProperty("dialogPart", "body");
    body->setAttribute(Qt::WA_StyledBackground);
    body_ = new QVBoxLayout(body);
    body_->setContentsMargins(bodyPadding, 18, bodyPadding, 16);
    body_->setSpacing(14);
    layout->addWidget(body, 1);

    auto *header = new QWidget(body);
    auto *heading = new QHBoxLayout(header);
    heading->setContentsMargins(0, 0, 0, 0);
    heading->setSpacing(12);
    icon_ = new DialogHeaderIcon(header);
    heading->addWidget(icon_, 0, Qt::AlignVCenter);
    auto *headingText = new QVBoxLayout;
    headingText->setSpacing(3);
    auto *titleRow = new QHBoxLayout;
    titleRow->setSpacing(8);
    title_ = makeLabel(header);
    title_->setObjectName("dialogHeaderTitle");
    title_->setProperty("dialogText", "title");
    title_->setWordWrap(true);
    setDialogFont(*title_, 15, QFont::DemiBold);
    titleRow->addWidget(title_, 0, Qt::AlignVCenter);
    badge_ = makeBadge(header);
    badge_->setObjectName("dialogHeaderBadge");
    titleRow->addWidget(badge_, 0, Qt::AlignVCenter);
    titleRow->addStretch(1);
    headingText->addLayout(titleRow);
    subtitle_ = new ElidedLabel(*this, header, TextRole::Secondary);
    subtitle_->setObjectName("dialogHeaderSubtitle");
    headingText->addWidget(subtitle_);
    heading->addLayout(headingText, 1);
    body_->addWidget(header);
    body_->addStretch(1);

    layout->addWidget(makeDivider(client_));
    auto *footer = new QWidget(client_);
    footer->setProperty("dialogPart", "footer");
    footer->setAttribute(Qt::WA_StyledBackground);
    footer->setFixedHeight(56);
    auto *actions = new QHBoxLayout(footer);
    actions->setContentsMargins(bodyPadding, 12, bodyPadding, 12);
    actions->setSpacing(0);
    footerLeft_ = new QHBoxLayout;
    footerLeft_->setSpacing(8);
    footerRight_ = new QHBoxLayout;
    footerRight_->setSpacing(8);
    actions->addLayout(footerLeft_);
    actions->addStretch(1);
    actions->addLayout(footerRight_);
    layout->addWidget(footer);

    connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged, this, &UnifiedDialog::refreshTheme);
    refreshTheme();
}

void UnifiedDialog::setHeader(Icon icon, const QString &title, const QString &subtitle,
                              const QString &badge, int appIconSize)
{
    icon_->setIcon(icon, appIconSize);
    setHeaderTitle(title);
    subtitle_->setText(subtitle);
    subtitle_->setToolTip(subtitle);
    subtitle_->setVisible(!subtitle.isEmpty());
    setBadge(*badge_, badge, Tone::Info);
    badge_->setMaximumWidth(190);
    badge_->setToolTip(badge);
    badge_->setVisible(!badge.isEmpty());
}

UnifiedDialog::Icon UnifiedDialog::headerIcon() const { return icon_->icon(); }

void UnifiedDialog::replaceHeader(QWidget *widget)
{
    body_->itemAt(0)->widget()->hide();
    body_->insertWidget(1, widget);
}

void UnifiedDialog::setHeaderTitle(const QString &title)
{
    if (title_->text() != title)
        title_->setText(title);
}

QVBoxLayout *UnifiedDialog::addCard(const QMargins &padding, int spacing)
{
    auto *card = new QFrame(body_->parentWidget());
    card->setProperty("dialogPart", "card");
    auto *content = new QVBoxLayout(card);
    content->setContentsMargins(padding);
    content->setSpacing(spacing);
    body_->insertWidget(body_->count() - 1, card);
    return content;
}

QPushButton *UnifiedDialog::addFooterButton(const QString &text, ButtonRole role, Side side)
{
    auto *row = side == Side::Left ? footerLeft_ : footerRight_;
    auto *button = makeButton(row->parentWidget(), text, role, 13);
    button->setFixedHeight(32);
    button->setMinimumWidth(76);
    button->setAutoDefault(side == Side::Right);
    row->addWidget(button);
    if (role == ButtonRole::Primary) {
        if (side == Side::Right)
            button->setDefault(true);
        auto *shadow = new QGraphicsDropShadowEffect(button);
        shadow->setOffset(0, 2);
        shadow->setBlurRadius(4);
        const auto updateShadow = [this, shadow] {
            shadow->setColor(QColor(dark_.value_or(false) ? "#40040E25" : "#24164BAF"));
        };
        connect(this, &UnifiedDialog::themeChanged, shadow, updateShadow);
        updateShadow();
        button->setGraphicsEffect(shadow);
    }
    return button;
}

QLabel *UnifiedDialog::addBodyNote(const QString &text, TextRole role, Qt::Alignment alignment)
{
    auto *label = makeLabel(body_->parentWidget(), text, role);
    label->setAlignment(alignment);
    label->setWordWrap(true);
    body_->insertWidget(body_->count() - 1, label);
    return label;
}

QLabel *UnifiedDialog::makeLabel(QWidget *parent, const QString &text, TextRole role)
{
    auto *label = new QLabel(text, parent);
    styleLabel(*label, role);
    return label;
}

QLabel *UnifiedDialog::makeBadge(QWidget *parent, const QString &text, Tone tone)
{
    auto *badge = new QLabel(parent);
    badge->setTextFormat(Qt::PlainText);
    badge->setAlignment(Qt::AlignCenter);
    badge->setFixedHeight(20);
    setDialogFont(*badge, 11, QFont::DemiBold);
    setBadge(*badge, text, tone);
    return badge;
}

void UnifiedDialog::setBadge(QLabel &badge, const QString &text, Tone tone)
{
    badge.setText(text);
    const auto value = int(tone);
    if (badge.property("dialogBadge") == value)
        return;
    badge.setProperty("dialogBadge", value);
    if (badge.testAttribute(Qt::WA_WState_Polished)) {
        badge.style()->unpolish(&badge);
        badge.style()->polish(&badge);
        badge.update();
    }
}

QLineEdit *UnifiedDialog::makeInput(QWidget *parent)
{
    auto *input = new QLineEdit(parent);
    input->setProperty("dialogInput", true);
    input->setFixedHeight(34);
    setDialogFont(*input, 12);
    return input;
}

QCheckBox *UnifiedDialog::makeCheckBox(QWidget *parent, const QString &text)
{
    auto *checkBox = new QCheckBox(text, parent);
    checkBox->setProperty("dialogCheck", true);
    setDialogFont(*checkBox, 12);
    return checkBox;
}

QPushButton *UnifiedDialog::makeInlineButton(QWidget *parent, const QString &text)
{
    auto *button = makeButton(parent, text, ButtonRole::Subtle, 12);
    button->setProperty("dialogInline", true);
    button->setFixedHeight(28);
    return button;
}

QFrame *UnifiedDialog::makeDivider(QWidget *parent)
{
    auto *line = new QFrame(parent);
    line->setProperty("dialogPart", "divider");
    line->setFixedHeight(1);
    return line;
}

void UnifiedDialog::setMonospaceFont(QWidget &widget)
{
    // Qt 的离屏后端可将系统等宽字体解析为比例字体，指定各平台常用的等宽字族。
    auto font = widget.font();
    font.setFamilies({QStringLiteral("JetBrains Mono"), QStringLiteral("Menlo"), QStringLiteral("Consolas"),
                      QStringLiteral("DejaVu Sans Mono"), QStringLiteral("Courier New")});
    font.setStyleHint(QFont::Monospace);
    font.setFixedPitch(true);
    widget.setFont(font);
}

bool UnifiedDialog::event(QEvent *event)
{
    const bool paletteChanged = event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange;
    const bool handled = QDialog::event(event);
    if (paletteChanged && icon_)
        refreshTheme();
    return handled;
}

void UnifiedDialog::refreshTheme()
{
    const bool dark = usesDarkColors(palette());
    if (dark_ == dark)
        return;
    dark_ = dark;
    // 样式表仅覆盖客户区，保留窗口的原始调色板供主题判断。
    client_->setStyleSheet(dialogStyle(dialogColors(dark)));
    icon_->update();
    emit themeChanged();
}

MessageDialog::MessageDialog(QWidget *parent, const QString &title, const QString &text, Icon icon,
                             Width width, const QString &subtitle, const QString &badge)
    : UnifiedDialog(parent, width, title)
{
    setWindowModality(Qt::ApplicationModal);
    setHeader(icon, title, subtitle, badge);
    auto *card = addCard();
    message_ = new QTextEdit(card->parentWidget());
    message_->setObjectName("dialogMessageText");
    message_->setProperty("dialogPart", "message");
    message_->setReadOnly(true);
    message_->setFocusPolicy(Qt::ClickFocus);
    message_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    message_->setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    setDialogFont(*message_, 12);
    message_->document()->setDocumentMargin(0);
    message_->setPlainText(text);
    card->addWidget(message_);
    sizeMessage();
}

QString MessageDialog::text() const { return message_->toPlainText(); }

void MessageDialog::useMonospaceText()
{
    setMonospaceFont(*message_);
    sizeMessage();
}

void MessageDialog::sizeMessage()
{
    // 视口显示前尚未布局，单独按卡片宽度测量文本，长详情可在卡片内滚动。
    const std::unique_ptr<QTextDocument> document(message_->document()->clone());
    document->setTextWidth(width() - 2 * (bodyPadding + cardPadding + 1));
    message_->setFixedHeight(qBound(message_->fontMetrics().height(), qCeil(document->size().height()), 208));
}

QPushButton *MessageDialog::addAcceptButton(const QString &text)
{
    auto *button = addFooterButton(text, ButtonRole::Primary);
    button->setObjectName("messageAcceptButton");
    connect(button, &QPushButton::clicked, this, &QDialog::accept);
    return button;
}

QPushButton *MessageDialog::addCancelButton(const QString &text)
{
    auto *button = addFooterButton(text, ButtonRole::Secondary);
    button->setObjectName("messageCancelButton");
    connect(button, &QPushButton::clicked, this, &QDialog::reject);
    return button;
}

void MessageDialog::information(QWidget *parent, const QString &title, const QString &text)
{
    MessageDialog dialog(parent, title, text);
    dialog.addAcceptButton(tr("确定"));
    dialog.exec();
}

void MessageDialog::warning(QWidget *parent, const QString &title, const QString &text)
{
    MessageDialog dialog(parent, title, text, Icon::Warning);
    dialog.addAcceptButton(tr("确定"));
    dialog.exec();
}

bool MessageDialog::question(QWidget *parent, const QString &title, const QString &text)
{
    MessageDialog dialog(parent, title, text, Icon::Warning);
    auto *cancel = dialog.addCancelButton(tr("取消"));
    dialog.addAcceptButton(tr("是"));
    cancel->setDefault(true);
    cancel->setFocus();
    return dialog.exec() == QDialog::Accepted;
}

ProgressDialog::ProgressDialog(QWidget *parent, const QString &version)
    : UnifiedDialog(parent, Width::Compact, tr("下载更新"))
{
    setObjectName("updateProgressDialog");
    setHeader(Icon::Download, tr("正在准备下载"), tr("WWMM Remote v%1 · 安装包下载与校验").arg(version));
    auto *card = addCard(QMargins(14, 12, 14, 12), 8);
    auto *surface = card->parentWidget();
    surface->setFixedHeight(82);
    auto *top = new QHBoxLayout;
    top->setSpacing(8);
    status_ = new ElidedLabel(*this, surface, TextRole::Primary);
    status_->setObjectName("updateProgressStatus");
    status_->setText(tr("正在获取 SHA-256 校验清单…"));
    percent_ = makeLabel(surface, tr("校验中"), TextRole::Accent);
    percent_->setObjectName("updateProgressPercent");
    setDialogFont(*percent_, 12, QFont::DemiBold);
    setMonospaceFont(*percent_);
    top->addWidget(status_, 1);
    top->addWidget(percent_);
    card->addLayout(top);

    bar_ = new DialogProgressBar(surface);
    bar_->setAccessibleName(tr("下载进度"));
    card->addWidget(bar_);
    connect(this, &UnifiedDialog::themeChanged, bar_, qOverload<>(&QWidget::update));

    auto *bottom = new QHBoxLayout;
    bottom->setSpacing(8);
    detail_ = new ElidedLabel(*this, surface, TextRole::Secondary);
    detail_->setObjectName("updateProgressDetail");
    detail_->setText(tr("正在连接 GitHub 发布校验清单…"));
    setMonospaceFont(*detail_);
    bottom->addWidget(detail_, 1);
    bottom->addWidget(makeLabel(surface, tr("SHA-256 校验"), TextRole::Secondary));
    card->addLayout(bottom);

    auto *cancel = addFooterButton(tr("取消"), ButtonRole::Secondary);
    cancel->setObjectName("cancelUpdateDownload");
    cancel->setDefault(true);
    connect(cancel, &QPushButton::clicked, this, &ProgressDialog::reject);
    // 进度窗的产品尺寸优先，布局仅在既定客户区内安排各行。
    layout()->setSizeConstraint(QLayout::SetDefaultConstraint);
    setFixedSize(400, 226);
}

void ProgressDialog::setDownloadProgress(const QString &detail, std::optional<int> percent)
{
    setHeaderTitle(tr("正在下载更新"));
    status_->setText(tr("正在下载安装包…"));
    detail_->setText(detail);
    if (percent)
        *percent = qBound(0, *percent, 100);
    percent_->setText(percent ? tr("%1%").arg(*percent) : tr("下载中"));
    bar_->setProgress(percent);
}

int ProgressDialog::value() const { return bar_->value(); }
int ProgressDialog::maximum() const { return bar_->maximum(); }
QString ProgressDialog::detailText() const { return detail_->text(); }
QString ProgressDialog::statusText() const { return status_->text(); }

void ProgressDialog::reject()
{
    const bool wasVisible = isVisible();
    const QPointer<ProgressDialog> guard(this);
    QDialog::reject();
    if (wasVisible && guard)
        emit canceled();
}

void ProgressDialog::closeEvent(QCloseEvent *event)
{
    if (event->spontaneous()) {
        QDialog::closeEvent(event);
    } else {
        // 下载流程主动关闭时只结束窗口，系统标题栏触发的关闭才相当于取消。
        if (isVisible())
            QDialog::reject();
        event->accept();
    }
}
} // wwmm 命名空间
