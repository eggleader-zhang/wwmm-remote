#include "dialog_kit.h"
#include "wwmm_theme.h"
#include <QCheckBox>
#include <QButtonGroup>
#include <QCloseEvent>
#include <QFrame>
#include <QGraphicsDropShadowEffect>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QResizeEvent>
#include <QStyle>
#include <QStyleHints>
#include <QTextDocument>
#include <QTextEdit>
#include <QVariantAnimation>
#include <QVBoxLayout>
#include <QtMath>
#include <array>
#include <algorithm>
#include <cstring>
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
    const char *danger, *dangerFill, *dangerSoftBorder, *dangerSoftHover, *dangerSoftText;
    const char *dangerSolid, *dangerSolidHover;
    const char *ghostHover, *sidebar;
    const char *progressTrack, *progressFill;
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
        lightUiTheme.danger, lightUiTheme.dangerFill, lightUiTheme.dangerSoftBorder, "#FFDCE3",
        lightUiTheme.danger, lightUiTheme.dangerSolid, lightUiTheme.dangerSolidHover,
        lightUiTheme.ghostHover, lightUiTheme.sidebar,
        "#DFE7F3", "#205BCD",
        {{{"#E4EFFF", "#205BCD"}, {"#DDF5EC", "#086649"}, {"#FFF1D9", "#8D5100"}, {"#FFE9ED", "#A62C43"}}}
    };
    static constexpr DialogColors darkColors{
        darkUiTheme.window, darkUiTheme.surface, "#192437", "#111C2D",
        darkUiTheme.divider, darkUiTheme.border, "#32425A", darkUiTheme.border, "#74ABFF",
        "#EAF1FC", darkUiTheme.muted, darkUiTheme.disabled, darkUiTheme.accent,
        darkUiTheme.primary, "#2758B9",
        "#2E3542", "#394960", "#3A4354", "#31425C",
        "#26354B", "#394960", "#31425C",
        darkUiTheme.danger, darkUiTheme.dangerFill, darkUiTheme.dangerSoftBorder, "#5A3042",
        "#FFB6C4", darkUiTheme.dangerSolid, darkUiTheme.dangerSolidHover,
        darkUiTheme.ghostHover, darkUiTheme.sidebar,
        "#32425A", "#74ABFF",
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
    case ButtonRole::Ghost: return "ghost";
    case ButtonRole::Subtle: return "subtle";
    case ButtonRole::Danger: return "danger";
    case ButtonRole::DangerSoft: return "dangerSoft";
    }
    Q_UNREACHABLE_RETURN("secondary");
}

QString dialogStyle(const DialogColors &colors)
{
    QString style = QStringLiteral(R"(
        QWidget[dialogPart="body"] { background: @window; }
        QFrame[dialogPart="card"] { background: @surface; border: 1px solid @cardBorder; border-radius: 10px; }
        QWidget[dialogPart="footer"] { background: @footer; }
        QFrame[dialogPart="divider"] { background: @divider; border: none; }
        QLabel[dialogText="primary"], QLabel[dialogText="title"], QCheckBox[dialogCheck="true"] { color: @text; }
        QLabel[dialogText="secondary"] { color: @secondaryText; }
        QLabel[dialogText="muted"] { color: @disabledText; }
        QTextEdit[dialogPart="message"] { background: transparent; border: none; color: @text; selection-background-color: @primary; }
        QLabel[dialogText] { background: transparent; }
        QLabel[dialogText="accent"] { color: @accent; }
        QLineEdit[dialogInput="true"] {
            background: @input; color: @text; placeholder-text-color: @disabledText;
            border: 1px solid @inputBorder; border-radius: 7px; padding: 0 10px;
            selection-background-color: @primary; selection-color: white;
        }
        QLineEdit[dialogInput="true"]:focus { border-color: @focus; }
        QComboBox[dialogInput="true"] {
            background: @input; color: @text; border: 1px solid @inputBorder;
            border-radius: 7px; padding: 0 10px;
        }
        QComboBox[dialogInput="true"]:focus { border-color: @focus; }
        QComboBox[dialogInput="true"]:disabled { color: @disabledText; }
        QComboBox[dialogInput="true"]::drop-down { border: none; width: 22px; }
        QPushButton[dialogButton] { border: 1px solid transparent; border-radius: 7px; padding: 0 16px; }
        QPushButton[dialogInline="true"] { padding: 0 12px; }
        QPushButton[dialogButton="primary"] { background: @primary; color: white; }
        QPushButton[dialogButton="primary"]:hover, QPushButton[dialogButton="primary"]:pressed { background: @primaryHover; }
        QPushButton[dialogButton="danger"] { background: @dangerSolid; color: white; }
        QPushButton[dialogButton="danger"]:hover, QPushButton[dialogButton="danger"]:pressed { background: @dangerSolidHover; }
        QPushButton[dialogButton="dangerSoft"] { background: @dangerFill; border-color: @dangerSoftBorder; color: @dangerSoftText; }
        QPushButton[dialogButton="dangerSoft"]:hover, QPushButton[dialogButton="dangerSoft"]:pressed { background: @dangerSoftHover; }
        QPushButton[dialogButton="secondary"] { background: @secondary; border-color: @secondaryBorder; color: @text; }
        QPushButton[dialogButton="secondary"]:hover { background: @secondaryHover; }
        QPushButton[dialogButton="secondary"]:pressed { background: @secondaryPressed; }
        QPushButton[dialogButton="ghost"] { background: transparent; border-color: transparent; color: @accent; }
        QPushButton[dialogButton="ghost"]:hover, QPushButton[dialogButton="ghost"]:pressed { background: @ghostHover; }
        QPushButton[dialogButton="subtle"] { background: transparent; border-color: transparent; color: @text; }
        QPushButton[dialogButton="subtle"]:hover, QPushButton[dialogButton="subtle"]:pressed { background: @ghostHover; }
        QPushButton[dialogButton="secondary"]:focus, QPushButton[dialogButton="ghost"]:focus,
        QPushButton[dialogButton="subtle"]:focus, QPushButton[dialogButton="dangerSoft"]:focus { border-color: @accent; }
        QPushButton[dialogButton="primary"]:focus, QPushButton[dialogButton="danger"]:focus { border-color: @text; }
        QPushButton[dialogButton]:disabled { background: @footer; border-color: @border; color: @disabledText; }
        QFrame[segmentContainer="true"] { background: @footer; border: 1px solid @cardBorder; border-radius: 8px; }
        QPushButton[segmentButton="true"] {
            background: transparent; border: 1px solid transparent; border-radius: 6px;
            color: @secondaryText; padding: 0 8px;
        }
        QPushButton[segmentButton="true"]:hover { background: @ghostHover; color: @text; }
        QPushButton[segmentButton="true"]:checked {
            background: @surface; border-color: @focus; color: @accent; font-weight: 600;
        }
        QPushButton[segmentButton="true"]:disabled { color: @disabledText; }
    )");
    const std::array replacements{
        std::pair{"@window", colors.window}, std::pair{"@surface", colors.surface},
        std::pair{"@cardBorder", colors.cardBorder}, std::pair{"@footer", colors.footer},
        std::pair{"@divider", colors.divider}, std::pair{"@text", colors.text},
        std::pair{"@secondaryText", colors.secondaryText}, std::pair{"@disabledText", colors.disabledText},
        std::pair{"@accent", colors.accent}, std::pair{"@primary", colors.primary},
        std::pair{"@primaryHover", colors.primaryHover}, std::pair{"@input", colors.input},
        std::pair{"@inputBorder", colors.inputBorder}, std::pair{"@focus", colors.focus},
        std::pair{"@dangerSolid", colors.dangerSolid}, std::pair{"@dangerSolidHover", colors.dangerSolidHover},
        std::pair{"@dangerFill", colors.dangerFill}, std::pair{"@dangerSoftBorder", colors.dangerSoftBorder},
        std::pair{"@dangerSoftHover", colors.dangerSoftHover}, std::pair{"@dangerSoftText", colors.dangerSoftText},
        std::pair{"@secondary", colors.secondary}, std::pair{"@secondaryBorder", colors.secondaryBorder},
        std::pair{"@secondaryHover", colors.secondaryHover}, std::pair{"@secondaryPressed", colors.secondaryPressed},
        std::pair{"@ghostHover", colors.ghostHover}, std::pair{"@border", colors.border},
    };
    // 先替换较长令牌，避免 @secondary 误伤 @secondaryBorder 等前缀重合项。
    auto ordered = replacements;
    std::sort(ordered.begin(), ordered.end(), [](const auto &a, const auto &b) {
        return std::strlen(a.first) > std::strlen(b.first);
    });
    for (const auto &[token, value] : ordered)
        style.replace(QString::fromLatin1(token), QString::fromLatin1(value));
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

bool paletteDark(const QPalette &palette)
{
    // 自绘控件沿用面板的灰阶判断，保证离屏测试手动切换调色板时即时生效。
    return qGray(palette.color(QPalette::Window).rgb()) < 128;
}
} // 匿名命名空间

NavRowButton::NavRowButton(QWidget *parent, const QString &title) : QPushButton(title, parent)
{
    setAutoDefault(false);
    setFlat(true);
    setAttribute(Qt::WA_Hover);
    setCursor(Qt::PointingHandCursor);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    value_ = new QLabel(this);
    value_->setTextFormat(Qt::PlainText);
    value_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    value_->setAttribute(Qt::WA_TransparentForMouseEvents);
    setDialogFont(*value_, 12);
    value_->setStyleSheet(QStringLiteral("background:transparent;"));
    updateValueColor();
}

void NavRowButton::setValueText(const QString &text)
{
    value_->setText(text);
    layoutValue();
}

void NavRowButton::setValueTone(ValueTone tone)
{
    tone_ = tone;
    updateValueColor();
}

void NavRowButton::setChevronVisible(bool visible)
{
    chevronVisible_ = visible;
    layoutValue();
    update();
}

QSize NavRowButton::sizeHint() const
{
    const int valueWidth = value_ ? value_->sizeHint().width() : 0;
    const int width = fontMetrics().horizontalAdvance(text()) + valueWidth + 64;
    return {qMax(120, width), 34};
}

QSize NavRowButton::minimumSizeHint() const
{
    return {72, 34};
}

void NavRowButton::layoutValue()
{
    if (!value_)
        return;
    const int rightMargin = chevronVisible_ ? 24 : 10;
    const int available = qMax(0, width() - 20 - rightMargin);
    const int wanted = qMin(value_->sizeHint().width(), qMax(0, width() * 2 / 3));
    const int valueWidth = qMin(wanted, available);
    value_->setGeometry(width() - rightMargin - valueWidth, 0, valueWidth, height());
}

void NavRowButton::updateValueColor()
{
    if (!value_)
        return;
    const auto &theme = uiTheme(paletteDark(palette()));
    const char *color = theme.secondary;
    switch (tone_) {
    case ValueTone::Accent: color = theme.accent; break;
    case ValueTone::Muted: color = theme.muted; break;
    case ValueTone::Primary: color = theme.text; break;
    case ValueTone::Secondary:
    default: color = theme.secondary; break;
    }
    value_->setStyleSheet(QStringLiteral("background:transparent;color:%1;").arg(QLatin1StringView(color)));
}

void NavRowButton::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const auto &theme = uiTheme(paletteDark(palette()));
    const QRectF area = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    const bool hovered = underMouse() && isEnabled();
    if (isDown() || hovered || hasFocus()) {
        painter.setPen(hasFocus() ? QPen(QColor(theme.accent), 1) : QPen(Qt::NoPen));
        painter.setBrush(isEnabled() ? QColor(isDown() ? theme.pressed : theme.ghostHover) : Qt::NoBrush);
        painter.drawRoundedRect(area, 7, 7);
    }
    auto font = this->font();
    font.setPixelSize(12);
    painter.setFont(font);
    const QFontMetrics metrics(font);
    const int left = 10;
    const int titleRight = (value_ ? value_->x() : width() - 10) - 8;
    const int titleWidth = qMax(0, titleRight - left);
    painter.setPen(QColor(isEnabled() ? theme.text : theme.disabled));
    const auto shown = metrics.elidedText(text(), Qt::ElideRight, titleWidth);
    painter.drawText(QRect(left, 0, titleWidth, height()), Qt::AlignLeft | Qt::AlignVCenter, shown);
    if (chevronVisible_) {
        painter.setPen(QColor(theme.secondary));
        painter.drawText(QRect(width() - 20, 0, 14, height()), Qt::AlignCenter, QStringLiteral("›"));
    }
}

void NavRowButton::resizeEvent(QResizeEvent *event)
{
    QPushButton::resizeEvent(event);
    layoutValue();
}

void NavRowButton::changeEvent(QEvent *event)
{
    QPushButton::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange ||
        event->type() == QEvent::EnabledChange) {
        updateValueColor();
        update();
    }
}

bool NavRowButton::event(QEvent *event)
{
    if (event->type() == QEvent::HoverEnter || event->type() == QEvent::HoverLeave)
        update();
    return QPushButton::event(event);
}

SegmentedControl::SegmentedControl(QWidget *parent) : QFrame(parent)
{
    setProperty("segmentContainer", true);
    setAttribute(Qt::WA_StyledBackground);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    layout_ = new QHBoxLayout(this);
    layout_->setContentsMargins(3, 3, 3, 3);
    layout_->setSpacing(2);
    group_ = new QButtonGroup(this);
    group_->setExclusive(true);
    connect(group_, &QButtonGroup::idClicked, this, &SegmentedControl::currentChanged);
}

QPushButton *SegmentedControl::addSegment(const QString &text, const QString &objectName, int id,
                                         const QString &accessibleName)
{
    auto *button = new QPushButton(text, this);
    button->setObjectName(objectName);
    if (!accessibleName.isEmpty())
        button->setAccessibleName(accessibleName);
    else
        button->setAccessibleName(text);
    button->setCheckable(true);
    button->setAutoDefault(false);
    button->setCursor(Qt::PointingHandCursor);
    button->setProperty("segmentButton", true);
    button->setFixedHeight(26);
    setDialogFont(*button, 12);
    layout_->addWidget(button, 1);
    group_->addButton(button, id);
    return button;
}

QPushButton *SegmentedControl::button(int id) const
{
    return qobject_cast<QPushButton *>(group_->button(id));
}

int SegmentedControl::currentId() const
{
    return group_->checkedId();
}

void SegmentedControl::setCurrentId(int id)
{
    if (auto *target = button(id)) {
        if (!target->isChecked())
            target->setChecked(true);
    }
}

ToggleSwitch::ToggleSwitch(QWidget *parent, const QString &title, const QString &name)
    : QCheckBox(title, parent)
{
    if (!name.isEmpty())
        setObjectName(name);
    setAccessibleName(title);
    setFixedHeight(26);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setCursor(Qt::PointingHandCursor);
}

bool ToggleSwitch::hitButton(const QPoint &pos) const
{
    return rect().contains(pos);
}

void ToggleSwitch::paintEvent(QPaintEvent *)
{
    const bool dark = paletteDark(palette());
    const auto &theme = uiTheme(dark);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    auto textFont = this->font();
    textFont.setPixelSize(12);
    painter.setFont(textFont);
    const bool disabled = !isEnabled();
    painter.setPen(QColor(disabled ? theme.disabled : theme.text));
    const QRect textArea = rect().adjusted(0, 0, -40, 0);
    painter.drawText(textArea, Qt::AlignLeft | Qt::AlignVCenter,
                     fontMetrics().elidedText(text(), Qt::ElideRight, qMax(0, textArea.width())));
    const QRectF track(width() - 33, 5, 32, 16);
    painter.setPen(Qt::NoPen);
    const QColor base = isChecked() ? QColor(theme.primary)
                                    : QColor(dark ? "#505E71" : "#A5B2C6");
    painter.setBrush(disabled ? base.darker(120) : base);
    painter.drawRoundedRect(track, 8, 8);
    painter.setBrush(QColor(dark ? "#EDF3FC" : "#FFFFFF"));
    painter.drawEllipse(track.left() + (isChecked() ? 18 : 2), 7, 12, 12);
    if (hasFocus()) {
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QColor(theme.accent));
        painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 5, 5);
    }
}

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

QPushButton *UnifiedDialog::makeRoleButton(QWidget *parent, const QString &text, ButtonRole role, int pixels)
{
    return makeButton(parent, text, role, pixels);
}

void UnifiedDialog::setButtonRole(QPushButton &button, ButtonRole role)
{
    button.setProperty("dialogButton", buttonRoleName(role));
    const bool strong = role == ButtonRole::Primary || role == ButtonRole::Danger;
    auto font = button.font();
    font.setWeight(strong ? QFont::DemiBold : QFont::Normal);
    button.setFont(font);
    if (button.testAttribute(Qt::WA_WState_Polished)) {
        button.style()->unpolish(&button);
        button.style()->polish(&button);
    }
    button.update();
}

QString UnifiedDialog::themeStyleSheet(bool dark)
{
    return dialogStyle(dialogColors(dark));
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
