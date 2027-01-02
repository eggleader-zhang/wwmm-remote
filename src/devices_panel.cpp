#include "devices_panel.h"
#include "auto_start.h"
#include "desktop_controls.h"
#include "desktop_tray.h"
#include "desktop_update.h"
#include "dialog_kit.h"
#include "internet_access.h"
#include "internet_dialogs.h"
#include "main_window.h"
#include "native_input.h"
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
#include <QContextMenuEvent>
#include <QDateTime>
#include <QEvent>
#include <QFontDatabase>
#include <QFrame>
#include <QFutureWatcher>
#include <QGridLayout>
#include <QHelpEvent>
#include <QHideEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPersistentModelIndex>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollBar>
#include <QSet>
#include <QSettings>
#include <QStyleHints>
#include <QShortcut>
#include <QSignalBlocker>
#include <QStringList>
#include <QStyledItemDelegate>
#include <QSysInfo>
#include <QTimer>
#include <QToolTip>
#include <QVBoxLayout>
#include <QtConcurrentRun>
#include <QtMath>
#include <algorithm>
#include <array>
#include <functional>
#include <utility>
#include <utility>

namespace wwmm
{
namespace
{
using ButtonRole = UnifiedDialog::ButtonRole;
using TextRole = UnifiedDialog::TextRole;
using Tone = UnifiedDialog::Tone;

constexpr int statusRole = Qt::UserRole + 1;
constexpr int osRole = Qt::UserRole + 2;
constexpr int onlineRole = Qt::UserRole + 3;
constexpr int accessBadgeRole = Qt::UserRole + 4;
constexpr int pairedRole = Qt::UserRole + 5;
constexpr int connectionRole = Qt::UserRole + 6;
constexpr int manualAddressRole = Qt::UserRole + 7;
constexpr int accountBadgeRole = Qt::UserRole + 8;
constexpr int canViewRole = Qt::UserRole + 9;
constexpr int canControlRole = Qt::UserRole + 10;
constexpr int pairableRole = Qt::UserRole + 11;
constexpr int pairCodeLength = 8;
constexpr int pairCodeLifetime = 120;
constexpr auto directPairingSetting = "pairing/allowDirectAccess";
constexpr auto viewModeSetting = "ui/controlCenterViewMode";

QAction *addMenuAction(QMenu *menu, const QString &text)
{
    auto *action = menu->addAction(text);
    action->setMenuRole(QAction::NoRole);
    return action;
}

void addVirtualDisplayMenu(QMenu *settings, QWidget *owner)
{
    auto *menu = settings->addMenu(QObject::tr("虚拟显示器"));
    menu->setObjectName("virtualDisplayMenu");
    menu->menuAction()->setMenuRole(QAction::NoRole);
    auto *modes = new QActionGroup(menu);
    const auto addMode = [menu, modes](const QString &text, VirtualDisplayMode mode) {
        auto *action = addMenuAction(menu, text);
        switch (mode) {
        case VirtualDisplayMode::AutoWhenEmpty: action->setObjectName("virtualDisplayModeAuto"); break;
        case VirtualDisplayMode::AlwaysOnShare: action->setObjectName("virtualDisplayModeAlways"); break;
        case VirtualDisplayMode::Disabled: action->setObjectName("virtualDisplayModeDisabled"); break;
        }
        action->setCheckable(true);
        action->setData(int(mode));
        modes->addAction(action);
    };
#if defined(Q_OS_MACOS) || defined(Q_OS_WIN)
    const bool laptop = hasLaptopBattery();
#endif
    auto automaticModeText = QObject::tr("无显示器时自动启用（推荐）");
#ifdef Q_OS_MACOS
    if (laptop)
        automaticModeText = QObject::tr("无显示器或合盖时自动启用（推荐）");
#endif
    addMode(automaticModeText, VirtualDisplayMode::AutoWhenEmpty);
    addMode(QObject::tr("远程共享时始终启用"), VirtualDisplayMode::AlwaysOnShare);
    addMode(QObject::tr("关闭"), VirtualDisplayMode::Disabled);
    QObject::connect(modes, &QActionGroup::triggered, menu,
                     [](const QAction *action) { setVirtualDisplayMode(VirtualDisplayMode(action->data().toInt())); });

    auto *resolution = menu->addMenu(QObject::tr("虚拟屏分辨率"));
    resolution->setObjectName("virtualDisplayResolutionMenu");
    resolution->menuAction()->setMenuRole(QAction::NoRole);
    auto *sizes = new QActionGroup(resolution);
    const auto addSize = [resolution, sizes](QSize size, const QString &aspect) {
        auto *action = addMenuAction(resolution,
                                     QStringLiteral("%1 × %2 (%3)").arg(size.width()).arg(size.height()).arg(aspect));
        action->setCheckable(true);
        action->setData(size);
        sizes->addAction(action);
    };
    // 16:9、16:10 与 4:3 三组顺序及文案与 Penpot 原型保持一致（4:3 适配 iPad Pro）。
    for (const auto size : {QSize(1920, 1080), QSize(2560, 1440), QSize(3840, 2160), QSize(1600, 900)})
        addSize(size, QStringLiteral("16:9"));
    resolution->addSeparator()->setMenuRole(QAction::NoRole);
    for (const auto size : {QSize(1440, 900), QSize(1680, 1050), QSize(1920, 1200), QSize(3840, 2400)})
        addSize(size, QStringLiteral("16:10"));
    resolution->addSeparator()->setMenuRole(QAction::NoRole);
    for (const auto size : {QSize(1600, 1200), QSize(2048, 1536), QSize(2752, 2064), QSize(3200, 2400)})
        addSize(size, QStringLiteral("4:3"));
    QObject::connect(sizes, &QActionGroup::triggered, resolution,
                     [](const QAction *action) { setVirtualDisplayPreferredSize(action->data().toSize()); });

#ifdef Q_OS_MACOS
    auto *hiDPI = addMenuAction(menu, QObject::tr("启用 HiDPI（Retina 清晰文字）"));
    hiDPI->setObjectName("virtualDisplayHiDPI");
    hiDPI->setCheckable(true);
    menu->setToolTipsVisible(true);
    // macOS 原生菜单通过菜单项显示提示文案。
    auto *hiDPIInfo = addMenuAction(menu, QString{});
    hiDPIInfo->setObjectName("virtualDisplayHiDPIInfo");
    hiDPIInfo->setEnabled(false);
    const auto refreshHiDPI = [hiDPI, hiDPIInfo] {
        const auto size = virtualDisplayPreferredSize();
        const bool supported = virtualDisplaySupportsHiDPI(size);
        hiDPI->setChecked(virtualDisplayHiDPI());
        hiDPI->setEnabled(supported);
        const auto hint = supported
            ? QObject::tr("当前将创建 %1 × %2 (2×) Retina 虚拟屏").arg(size.width() * 2).arg(size.height() * 2)
            : QObject::tr("仅支持 ≤ 1920 × 1200 的分辨率（当前自动使用 1×）");
        hiDPI->setToolTip(hint);
        hiDPIInfo->setText(hint);
    };
    QObject::connect(hiDPI, &QAction::triggered, menu, setVirtualDisplayHiDPI);
    QObject::connect(menu, &QMenu::aboutToShow, menu, refreshHiDPI);
    QObject::connect(sizes, &QActionGroup::triggered, menu, refreshHiDPI);
    refreshHiDPI();
#endif

    menu->addSeparator()->setMenuRole(QAction::NoRole);
    auto *status = addMenuAction(menu, QString{});
    status->setObjectName("virtualDisplayStatus");
    status->setEnabled(false);
    const auto refreshStatus = [status] {
        status->setText(QObject::tr("状态：%1").arg(virtualDisplayDriverStatus().detail));
    };
    const auto refreshPreferences = [modes, sizes, refreshStatus] {
        const int mode = int(virtualDisplayMode());
        for (auto *action : modes->actions())
            action->setChecked(action->data().toInt() == mode);
        const auto size = virtualDisplayPreferredSize();
        for (auto *action : sizes->actions())
            action->setChecked(action->data().toSize() == size);
        refreshStatus();
    };
    refreshPreferences();
    QObject::connect(menu, &QMenu::aboutToShow, menu, refreshPreferences);

#ifdef Q_OS_WIN
    const auto addDriverAction = [menu, owner, refreshStatus](const QString &text, const QString &success,
                                                              bool (*run)(QString *)) {
        auto *action = addMenuAction(menu, text);
        QObject::connect(action, &QAction::triggered, menu, [owner, text, success, run, refreshStatus] {
            QString error;
            const bool done = run(&error);
            refreshStatus();
            if (done)
                MessageDialog::information(owner, text, success);
            else
                MessageDialog::warning(owner, text, error);
        });
    };
    addDriverAction(QObject::tr("安装虚拟显示器驱动…"), QObject::tr("虚拟显示器驱动已安装。"),
                    installVirtualDisplayDriver);
    addDriverAction(QObject::tr("卸载虚拟显示器驱动…"), QObject::tr("虚拟显示器驱动已卸载。"),
                    uninstallVirtualDisplayDriver);
#endif

#if defined(Q_OS_MACOS) || defined(Q_OS_WIN)
    if (!laptop)
        return;
#ifdef Q_OS_MACOS
    auto *clamshell = addMenuAction(menu, QObject::tr("允许合盖时保持运行（MacBook）"));
#else
    auto *clamshell = addMenuAction(menu, QObject::tr("接通电源时合盖保持运行"));
#endif
    clamshell->setObjectName("clamshellKeepAwake");
    clamshell->setCheckable(true);
    QObject::connect(menu, &QMenu::aboutToShow, clamshell,
                     [clamshell] { clamshell->setChecked(isClamshellKeepAwakeEnabled()); });
    QObject::connect(clamshell, &QAction::triggered, menu, [owner, clamshell](bool enabled) {
        clamshell->setChecked(!enabled);
#ifdef Q_OS_MACOS
        if (enabled && !MessageDialog::question(owner, clamshell->text(),
                                                QObject::tr("开启后合盖不会休眠，请尽量接通电源并注意散热。"
                                                            "不使用时可随时在此关闭。")))
            return;
#endif
        // 等待系统授权期间保持界面和远程会话正常处理事件。
        clamshell->setEnabled(false);
        auto *watcher = new QFutureWatcher<QString>(clamshell);
        QObject::connect(watcher, &QFutureWatcherBase::finished, clamshell, [owner, clamshell, watcher, enabled] {
            const auto error = watcher->result();
            watcher->deleteLater();
            clamshell->setEnabled(true);
            if (error.isEmpty())
                clamshell->setChecked(enabled);
            else
                MessageDialog::warning(owner, clamshell->text(), error);
        });
        watcher->setFuture(QtConcurrent::run([enabled] {
            QString error;
            if (setClamshellKeepAwakeEnabled(enabled, &error))
                return QString{};
            return error.isEmpty() ? QObject::tr("无法更改合盖电源设置。") : error;
        }));
    });
#endif
}

bool isPairCodeDigit(QChar ch)
{
    return ch >= u'0' && ch <= u'9';
}

bool isPairCode(const QString &code)
{
    return code.size() == pairCodeLength && std::all_of(code.cbegin(), code.cend(), isPairCodeDigit);
}

void normalizePairCode(QLineEdit &input, const QString &text)
{
    QString clean;
    clean.reserve(pairCodeLength);
    const int position = input.cursorPosition();
    int cursor = 0;
    for (qsizetype i = 0; i < text.size() && clean.size() < pairCodeLength; ++i) {
        const auto digit = text.at(i);
        if (isPairCodeDigit(digit)) {
            clean += digit;
            if (i < position)
                ++cursor;
        }
    }
    if (clean != text) {
        const QSignalBlocker block(input);
        input.setText(clean);
        input.setCursorPosition(cursor);
    }
}

QLabel *label(QWidget *parent)
{
    auto *view = new QLabel(parent);
    view->setTextFormat(Qt::PlainText);
    view->setWordWrap(true);
    return view;
}

bool darkPalette(const QPalette &palette)
{
    return qGray(palette.color(QPalette::Window).rgb()) < 128;
}

// 统一分段轨道：卡片/列表视图切换放在同一圆角容器内。
class ViewModeTrack final : public QFrame {
  public:
    explicit ViewModeTrack(QWidget *parent) : QFrame(parent)
    {
        // 固定轨道尺寸，避免窄窗下布局器挤压内部两个按钮导致重叠。
        setFrameShape(QFrame::NoFrame);
        setLineWidth(0);
        setFixedSize(94, 30);
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    }

    QSize sizeHint() const override { return {94, 30}; }
    QSize minimumSizeHint() const override { return {94, 30}; }

  protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const auto &theme = uiTheme(darkPalette(palette()));
        const QRectF area = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        painter.setPen(QPen(QColor(theme.border), 1));
        painter.setBrush(QColor(theme.button));
        painter.drawRoundedRect(area, 8, 8);
    }

    void changeEvent(QEvent *event) override
    {
        QFrame::changeEvent(event);
        if (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange)
            update();
    }
};

class ViewSegmentButton final : public QPushButton {
  public:
    enum class Icon { Cards, List };

    ViewSegmentButton(Icon icon, const QString &text, QWidget *parent)
        : QPushButton(text, parent), icon_(icon)
    {
        // 与 94 × 30 轨道匹配：2 + 44 + 2 + 44 + 2 = 94，2 + 26 + 2 = 30。
        setFixedSize(44, 26);
        setAutoDefault(false);
        setCheckable(true);
        setAttribute(Qt::WA_Hover);
        setCursor(Qt::PointingHandCursor);
    }

  protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const auto &theme = uiTheme(darkPalette(palette()));
        const QRectF area = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        if (isChecked() || isDown() || underMouse() || hasFocus()) {
            const QColor fill(isDown() ? theme.pressed : isChecked() ? theme.selected : theme.hover);
            painter.setPen(hasFocus() ? QPen(QColor(theme.accent)) : Qt::NoPen);
            painter.setBrush(isEnabled() ? fill : Qt::NoBrush);
            painter.drawRoundedRect(area, 6, 6);
        }
        const QColor color(isEnabled() ? (isChecked() ? theme.accent : theme.text) : theme.disabled);
        auto font = this->font();
        // 无中文字体回退时适当收紧字号，确保图标与两字文案始终居中且不裁切。
        int pixelSize = 11;
        int textWidth = 0;
        while (pixelSize >= 9) {
            font.setPixelSize(pixelSize);
            textWidth = QFontMetrics(font).horizontalAdvance(text());
            if (13 + textWidth <= width() - 2)
                break;
            --pixelSize;
        }
        font.setWeight(isChecked() ? QFont::DemiBold : QFont::Normal);
        painter.setFont(font);
        painter.setPen(QPen(color, 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.setBrush(Qt::NoBrush);
        const int iconWidth = 11;
        const int gap = 2;
        const int totalWidth = iconWidth + gap + textWidth;
        const int startX = qMax(0, (width() - totalWidth) / 2);
        const QPointF center(startX + iconWidth / 2.0, height() / 2.0);
        if (icon_ == Icon::Cards) {
            painter.drawRoundedRect(QRectF(center.x() - 5.5, center.y() - 5, iconWidth, 4), 1.2, 1.2);
            painter.drawRoundedRect(QRectF(center.x() - 5.5, center.y() + 1, iconWidth, 4), 1.2, 1.2);
        } else {
            for (const qreal y : {-4.0, 0.0, 4.0}) {
                painter.drawPoint(QPointF(center.x() - 5, center.y() + y));
                painter.drawLine(QPointF(center.x() - 2, center.y() + y), QPointF(center.x() + 5, center.y() + y));
            }
        }
        painter.setPen(color);
        const int textLeft = startX + iconWidth + gap;
        painter.drawText(QRect(textLeft, 0, qMax(0, width() - textLeft), height()),
                         Qt::AlignVCenter | Qt::AlignLeft, text());
    }

    void changeEvent(QEvent *event) override
    {
        QPushButton::changeEvent(event);
        if (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange ||
            event->type() == QEvent::EnabledChange)
            update();
    }

  private:
    Icon icon_;
};

enum class DeviceConnection { Unavailable, View, Control };
enum class DeviceButton { NoButton, View, Control, More, Pair };

struct DeviceCardGeometry {
    QRect card, preview, identity, view, control, more, pair;
};

DeviceCardGeometry deviceCardGeometry(const QRect &row, bool compact, bool pairable, bool canView, bool canControl)
{
    constexpr int previewWidth = 124;
    constexpr int buttonHeight = 28;
    constexpr int inset = 12;
    DeviceCardGeometry geometry;
    geometry.card = row.adjusted(1, 2, -1, -2);
    const auto &card = geometry.card;
    const int left = card.left() + inset + (compact ? 0 : previewWidth);
    const int right = card.x() + card.width() - inset;
    const int buttonY = compact ? card.y() + (card.height() - buttonHeight) / 2
                                : card.y() + card.height() - buttonHeight - 8;
    if (pairable) {
        geometry.pair = {right - 54, buttonY, 54, buttonHeight};
    } else if (canView || canControl) {
        geometry.more = {right - 30, buttonY, 30, buttonHeight};
        geometry.control = {geometry.more.x() - 6 - 48, buttonY, 48, buttonHeight};
        if (!compact)
            geometry.view = {geometry.control.x() - 6 - 48, buttonY, 48, buttonHeight};
    } else {
        geometry.more = {right - 30, buttonY, 30, buttonHeight};
    }
    if (compact) {
        int actionLeft = geometry.more.isNull() ? card.right() : geometry.more.left();
        if (!geometry.control.isNull())
            actionLeft = geometry.control.left();
        if (!geometry.pair.isNull())
            actionLeft = geometry.pair.left();
        geometry.identity = {left, card.y(), qMax(0, actionLeft - left - 6), card.height()};
    } else {
        geometry.preview = {card.left(), card.top(), previewWidth, card.height()};
        geometry.identity = {left, card.top() + 10, qMax(0, right - left), 28};
    }
    return geometry;
}

DeviceButton deviceButtonAt(const DeviceCardGeometry &geometry, const QPoint &pos)
{
    if (!geometry.view.isEmpty() && geometry.view.contains(pos))
        return DeviceButton::View;
    if (!geometry.control.isEmpty() && geometry.control.contains(pos))
        return DeviceButton::Control;
    if (!geometry.more.isEmpty() && geometry.more.contains(pos))
        return DeviceButton::More;
    if (!geometry.pair.isEmpty() && geometry.pair.contains(pos))
        return DeviceButton::Pair;
    return DeviceButton::NoButton;
}

void paintSystemIcon(QPainter &painter, const QRect &rect, int os, const QColor &color)
{
    painter.save();
    painter.translate(rect.topLeft());
    painter.scale(rect.width() / 16.0, rect.height() / 16.0);
    if (os == int(DesktopOS::windows)) {
        painter.setPen(Qt::NoPen);
        painter.setBrush(color);
        for (const int y : {1, 9})
            for (const int x : {1, 9})
                painter.drawRect(QRectF(x, y, 6, 6));
    } else {
        painter.setPen(QPen(color, 1.25, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.setBrush(Qt::NoBrush);
        if (os == int(DesktopOS::macOS)) {
            painter.drawRoundedRect(QRectF(1, 1, 14, 14), 3, 3);
            QPainterPath face;
            face.moveTo(8.5, 1.5);
            face.lineTo(6.5, 8);
            face.lineTo(9, 8);
            face.lineTo(9, 14.5);
            face.moveTo(4, 10);
            face.quadTo(8, 13.5, 12, 10);
            painter.drawPath(face);
            painter.drawPoint(QPointF(4.5, 5.5));
            painter.drawPoint(QPointF(11.5, 5.5));
        } else {
            painter.drawRoundedRect(QRectF(1, 1.5, 14, 10.5), 2, 2);
            painter.drawLine(QPointF(8, 12), QPointF(8, 14.5));
            painter.drawLine(QPointF(5.5, 14.5), QPointF(10.5, 14.5));
        }
    }
    painter.restore();
}

enum class ActionButtonStyle { Secondary, Primary, Ghost };

void paintActionButton(QPainter &painter, const QRect &rect, const QString &text, ActionButtonStyle style,
                       bool hovered, bool enabled, bool dark)
{
    if (rect.isEmpty())
        return;
    const auto &theme = uiTheme(dark);
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    const QRectF area = QRectF(rect).adjusted(0.5, 0.5, -0.5, -0.5);
    QColor fill, border, color;
    switch (style) {
    case ActionButtonStyle::Primary:
        fill = enabled ? QColor(hovered ? (dark ? "#2758B9" : "#194BAE") : theme.primary)
                       : QColor(theme.divider);
        border = fill;
        color = enabled ? QColor("#FFFFFF") : QColor(theme.disabled);
        break;
    case ActionButtonStyle::Secondary:
        fill = enabled ? QColor(hovered ? theme.ghostHover : theme.surface) : QColor(theme.divider);
        border = enabled ? QColor(theme.border) : QColor(theme.divider);
        color = enabled ? QColor(theme.text) : QColor(theme.disabled);
        break;
    case ActionButtonStyle::Ghost:
    default:
        fill = hovered && enabled ? QColor(theme.ghostHover) : QColor(Qt::transparent);
        border = QColor(Qt::transparent);
        color = enabled ? QColor(theme.secondary) : QColor(theme.disabled);
        break;
    }
    painter.setPen(QPen(border, 1));
    painter.setBrush(fill);
    painter.drawRoundedRect(area, 7, 7);
    auto font = painter.font();
    font.setPixelSize(text == QStringLiteral("⋯") ? 14 : 11);
    font.setWeight(style == ActionButtonStyle::Primary ? QFont::DemiBold : QFont::Normal);
    painter.setFont(font);
    painter.setPen(color);
    painter.drawText(rect, Qt::AlignCenter, text);
    painter.restore();
}

class DeviceDelegate final : public QStyledItemDelegate {
  public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void setCompact(bool compact) { compact_ = compact; }
    bool compact() const { return compact_; }
    void setHoverPosition(const QPoint &position) { hoverPosition_ = position; }

    DeviceCardGeometry geometry(const QRect &row, const QModelIndex &index) const
    {
        return deviceCardGeometry(row, compact_, index.data(pairableRole).toBool(),
                                   index.data(canViewRole).toBool(), index.data(canControlRole).toBool());
    }

    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        return {QStyledItemDelegate::sizeHint(option, index).width(), compact_ ? 50 : 92};
    }

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        QStyleOptionViewItem opt(option);
        initStyleOption(&opt, index);
        const auto layout = geometry(opt.rect, index);
        const bool selected = opt.state.testFlag(QStyle::State_Selected);
        const bool focused = opt.state.testFlag(QStyle::State_HasFocus);
        const bool dark = darkPalette(opt.palette);
        const auto &theme = uiTheme(dark);
        const QColor fill(selected ? theme.selected : dark ? theme.surface : "#FDFEFF");
        const QColor border(focused ? theme.accent : selected ? theme.selectedBorder : theme.border);
        const int os = index.data(osRole).toInt();
        const bool online = index.data(onlineRole).toBool();
        const auto dot = online ? QColor(dark || !compact_ ? "#63E0B4" : "#0B8766")
                                : QColor(dark || !compact_ ? "#A5AFBE" : "#68768C");

        QPainterPath card;
        card.addRoundedRect(QRectF(layout.card).adjusted(0.5, 0.5, -0.5, -0.5), 9, 9);
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        // 在现有行间留白内绘制卡片下缘阴影，不扩大行高或改变点击区域。
        const QColor shadow(dark ? (selected ? "#54061329" : "#38050B19")
                                 : (selected ? "#1D205BCD" : "#0D233F70"));
        painter->fillPath(card.translated(0, selected || dark ? 2 : 1), shadow);
        painter->fillPath(card, fill);
        painter->save();
        painter->setClipPath(card, Qt::IntersectClip);
        if (!compact_) {
            QLinearGradient preview(layout.preview.topLeft(), layout.preview.bottomRight());
            preview.setColorAt(0, QColor("#313845"));
            preview.setColorAt(0.65, QColor("#232730"));
            preview.setColorAt(1, QColor("#1D2129"));
            painter->fillRect(layout.preview, preview);
            const QPoint center = layout.preview.center();
            paintSystemIcon(*painter, QRect(center - QPoint(18, 18), QSize(36, 36)), os,
                            QColor(os == int(DesktopOS::windows) ? "#AACBFF" : "#E5EBF4"));
            painter->setPen(Qt::NoPen);
            painter->setBrush(dot);
            painter->drawEllipse(QPointF(layout.preview.left() + 14, layout.preview.bottom() - 13), 4.5, 4.5);
        }
        paintIdentity(*painter, layout.identity, opt, index, os, dark, dot);
        const auto hovered = deviceButtonAt(layout, hoverPosition_);
        const bool canView = index.data(canViewRole).toBool();
        const bool canControl = index.data(canControlRole).toBool();
        if (!layout.pair.isEmpty()) {
            paintActionButton(*painter, layout.pair, DevicesPanel::tr("配对"), ActionButtonStyle::Secondary,
                              hovered == DeviceButton::Pair, true, dark);
        } else {
            if (!layout.view.isEmpty()) {
                paintActionButton(*painter, layout.view, DevicesPanel::tr("查看"), ActionButtonStyle::Secondary,
                                  hovered == DeviceButton::View, canView, dark);
            }
            if (!layout.control.isEmpty()) {
                const auto label = compact_ && !canControl ? DevicesPanel::tr("查看") : DevicesPanel::tr("控制");
                paintActionButton(*painter, layout.control, label, ActionButtonStyle::Primary,
                                  hovered == DeviceButton::Control, compact_ ? (canView || canControl) : canControl,
                                  dark);
            }
            if (!layout.more.isEmpty()) {
                paintActionButton(*painter, layout.more, QStringLiteral("⋯"), ActionButtonStyle::Ghost,
                                  hovered == DeviceButton::More, true, dark);
            }
        }
        painter->restore();
        painter->setPen(border);
        painter->setBrush(Qt::NoBrush);
        painter->drawPath(card);
        painter->restore();
    }

    bool helpEvent(QHelpEvent *event, QAbstractItemView *view, const QStyleOptionViewItem &option,
                   const QModelIndex &index) override
    {
        if (event && view && event->type() == QEvent::ToolTip) {
            const auto layout = geometry(option.rect, index);
            const auto button = deviceButtonAt(layout, event->pos());
            QRect rect;
            QString tip;
            switch (button) {
            case DeviceButton::More: rect = layout.more; tip = DevicesPanel::tr("设备操作"); break;
            case DeviceButton::View: rect = layout.view; tip = DevicesPanel::tr("连接并查看"); break;
            case DeviceButton::Control: rect = layout.control; tip = DevicesPanel::tr("连接并控制"); break;
            case DeviceButton::Pair: rect = layout.pair; tip = DevicesPanel::tr("配对设备"); break;
            case DeviceButton::NoButton:
            default: break;
            }
            if (!rect.isEmpty() && !tip.isEmpty()) {
                QToolTip::showText(event->globalPos(), tip, view->viewport(), rect);
                return true;
            }
        }
        return QStyledItemDelegate::helpEvent(event, view, option, index);
    }

  private:
    void paintIdentity(QPainter &painter, const QRect &line, const QStyleOptionViewItem &opt, const QModelIndex &index,
                       int os, bool dark, const QColor &dot) const
    {
        const QColor text(uiTheme(dark).text);
        const int iconSize = compact_ ? 18 : 16;
        const int y = line.center().y();
        paintSystemIcon(painter, QRect(line.left(), y - iconSize / 2, iconSize, iconSize), os, text);
        if (compact_) {
            painter.setPen(Qt::NoPen);
            painter.setBrush(dot);
            painter.drawEllipse(QPointF(line.left() + 26, y), 3.5, 3.5);
        }

        auto nameFont = opt.font;
        nameFont.setWeight(QFont::DemiBold);
        if (!compact_) {
            if (nameFont.pointSizeF() > 0)
                nameFont.setPointSizeF(nameFont.pointSizeF() + 2);
            else
                nameFont.setPixelSize(nameFont.pixelSize() + 3);
        }
        auto badgeFont = opt.font;
        badgeFont.setWeight(QFont::Medium);
        if (badgeFont.pointSizeF() > 8)
            badgeFont.setPointSizeF(badgeFont.pointSizeF() - 1);

        const int left = line.left() + (compact_ ? 37 : 23);
        const QFontMetrics nameMetrics(nameFont), badgeMetrics(badgeFont);
        const auto state = index.data(statusRole).toString();
        const auto accountBadge = index.data(accountBadgeRole).toString();
        const auto access = index.data(accessBadgeRole).toString();
        constexpr int gap = 6;
        const auto badgeWidth = [&](const QString &label) { return badgeMetrics.horizontalAdvance(label) + 14; };
        const int stateWidth = badgeWidth(state);
        const int accountWidth = badgeWidth(accountBadge);
        const int accessWidth = badgeWidth(access);
        int nameWidth = line.right() - left + 1;
        const int minimumName = nameMetrics.horizontalAdvance(u'…');
        const auto reserve = [&](const QString &label, int width, bool &shown) {
            shown = !label.isEmpty() && nameWidth >= minimumName + gap + width;
            if (shown)
                nameWidth -= gap + width;
        };
        bool showState = false, showAccount = false, showAccess = false;
        reserve(state, stateWidth, showState);
        reserve(accountBadge, accountWidth, showAccount);
        reserve(access, accessWidth, showAccess);

        const auto shown = nameMetrics.elidedText(opt.text, Qt::ElideRight, qMax(0, nameWidth));
        painter.setFont(nameFont);
        painter.setPen(text);
        painter.drawText(QRect(left, line.y(), qMax(0, nameWidth), line.height()), Qt::AlignVCenter | Qt::AlignLeft, shown);

        painter.setFont(badgeFont);
        int next = left + nameMetrics.horizontalAdvance(shown) + gap;
        const int height = badgeMetrics.height() + 4;
        const auto paintBadge = [&](const QString &label, int width, const QColor &fill, const QColor &color) {
            const QRect badge(next, y - height / 2, width, height);
            painter.setPen(Qt::NoPen);
            painter.setBrush(fill);
            painter.drawRoundedRect(badge, height / 2.0, height / 2.0);
            painter.setPen(color);
            painter.drawText(badge, Qt::AlignCenter, label);
            next += width + gap;
        };
        if (showState) {
            const bool onlineState = state == DevicesPanel::tr("局域网") || state == DevicesPanel::tr("远程在线") ||
                                     state == DevicesPanel::tr("公网可用");
            const bool restricted = state == DevicesPanel::tr("仅主控");
            if (onlineState)
                paintBadge(state, stateWidth, QColor(dark ? "#293F62" : "#E4EFFF"),
                           QColor(dark ? "#96C4FF" : "#205BCD"));
            else if (restricted)
                paintBadge(state, stateWidth, QColor(dark ? "#473620" : "#FFF1D9"),
                           QColor(dark ? "#FFCA83" : "#8D5100"));
            else
                paintBadge(state, stateWidth, QColor(dark ? "#304059" : "#E5ECF5"), text);
        }
        if (showAccount)
            paintBadge(accountBadge, accountWidth, QColor(dark ? "#1B433F" : "#DDF5EC"),
                       QColor(dark ? "#A2EFD4" : "#106047"));
        if (showAccess)
            paintBadge(access, accessWidth,
                       access == DevicesPanel::tr("免确认") || access == DevicesPanel::tr("免密码")
                           ? QColor(dark ? "#1B433F" : "#DDF5EC")
                           : QColor(dark ? "#293F62" : "#E4EFFF"),
                       access == DevicesPanel::tr("免确认") || access == DevicesPanel::tr("免密码")
                           ? QColor(dark ? "#A2EFD4" : "#106047")
                           : QColor(dark ? "#96C4FF" : "#205BCD"));
    }

    bool compact_ = false;
    QPoint hoverPosition_{-1, -1};
};

void showDiagnostics(LanProbe &probe, QWidget *owner)
{
    auto *window = owner->window();
    auto *diagnostics = window->findChild<MainWindow *>();
    if (!diagnostics) {
        diagnostics = new MainWindow(probe, window);
        diagnostics->setWindowFlag(Qt::Window);
        diagnostics->setAttribute(Qt::WA_DeleteOnClose);
    }
    diagnostics->showNormal();
    diagnostics->raise();
    diagnostics->activateWindow();
}

void showPermissions(QWidget *owner)
{
    auto *dialog = owner->findChild<UnifiedDialog *>("permissionsDialog", Qt::FindDirectChildrenOnly);
    if (!dialog) {
        const auto title = QObject::tr("权限检查");
        dialog = new UnifiedDialog(owner, UnifiedDialog::Width::Wide, title);
        dialog->setObjectName("permissionsDialog");
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->setHeader(UnifiedDialog::Icon::None, title, QObject::tr("检查屏幕共享、远程控制和设备发现所需的权限。"));
        auto *rows = dialog->addCard(QMargins(16, 4, 16, 4), 0);
        auto *surface = rows->parentWidget();
        const auto addStatus = [rows, surface](const char *objectName, PermissionKind kind,
                                               const QString &name, const QString &description) {
            if (rows->count() > 0)
                rows->addWidget(UnifiedDialog::makeDivider(surface));
            auto *row = new QWidget(surface);
            row->setObjectName(objectName);
            auto *layout = new QHBoxLayout(row);
            layout->setContentsMargins(0, 8, 0, 8);
            layout->setSpacing(8);
            auto *labels = new QVBoxLayout;
            labels->setSpacing(3);
            auto *heading = new QHBoxLayout;
            heading->setSpacing(8);
            auto *nameLabel = UnifiedDialog::makeLabel(row, name);
            nameLabel->setObjectName("permissionName");
            heading->addWidget(nameLabel, 0, Qt::AlignVCenter);
            QLabel *badge = nullptr;
            // 本地网络行提供系统指引，状态胶囊对应可检测的权限。
            if (kind != PermissionKind::LocalNetwork) {
                badge = UnifiedDialog::makeBadge(row);
                badge->setObjectName("permissionStatus");
                heading->addWidget(badge, 0, Qt::AlignVCenter);
            }
            heading->addStretch(1);
            labels->addLayout(heading);
            auto *detail = UnifiedDialog::makeLabel(row, description, TextRole::Secondary);
            detail->setObjectName("permissionDescription");
            detail->setWordWrap(true);
            labels->addWidget(detail);
            layout->addLayout(labels, 1);
#ifdef Q_OS_MACOS
            auto *open = UnifiedDialog::makeInlineButton(row, QObject::tr("打开系统设置"));
            open->setAccessibleName(QObject::tr("打开「%1」系统设置").arg(name));
            layout->addWidget(open, 0, Qt::AlignVCenter);
            QObject::connect(open, &QPushButton::clicked, row, [kind] { openSystemPermissionSettings(kind); });
#endif
            rows->addWidget(row);
            return badge;
        };
#ifdef Q_OS_MACOS
        const auto screenDetail = QObject::tr("允许捕获并共享本机屏幕画面");
        const auto accessDetail = QObject::tr("允许接收远端键盘与鼠标控制");
        const auto networkDetail = QObject::tr("macOS 15 及更新版本请在「隐私与安全性 → 本地网络」中允许 WWMM Remote。");
#else
        const auto screenDetail = QObject::tr("用于共享普通交互桌面的屏幕画面。");
        const auto accessDetail = QObject::tr("用于控制普通应用。UAC 安全桌面和高权限窗口受系统限制。");
        const auto networkDetail = QObject::tr("发现设备需要两端位于同一局域网，且 Windows 防火墙允许 WWMM Remote 通信。");
#endif
        auto *screen = addStatus("screenRecordingPermission", PermissionKind::ScreenRecording, QObject::tr("屏幕录制"), screenDetail);
        auto *accessibility = addStatus("accessibilityPermission", PermissionKind::Accessibility, QObject::tr("辅助功能"), accessDetail);
        addStatus("localNetworkPermission", PermissionKind::LocalNetwork, QObject::tr("本地网络"), networkDetail);
        const auto refresh = [screen, accessibility] {
            const auto permissions = checkDesktopPermissions();
            const auto update = [](QLabel &badge, bool available) {
#ifdef Q_OS_MACOS
                const auto status = available ? QObject::tr("已授权") : QObject::tr("未授权");
#else
                const auto status = available ? QObject::tr("可用") : QObject::tr("不可用");
#endif
                UnifiedDialog::setBadge(badge, status, available ? Tone::Success : Tone::Warning);
            };
            update(*screen, permissions.screenRecording);
            update(*accessibility, permissions.accessibility);
        };
        auto *recheck = dialog->addFooterButton(QObject::tr("重新检测"), ButtonRole::Secondary, UnifiedDialog::Side::Left);
        recheck->setObjectName("refreshPermissions");
        QObject::connect(recheck, &QPushButton::clicked, dialog, refresh);
        auto *close = dialog->addFooterButton(QObject::tr("关闭"), ButtonRole::Primary);
        QObject::connect(close, &QPushButton::clicked, dialog, &QDialog::reject);
        close->setFocus();
        refresh();
    }
    dialog->show();
    dialog->raise();
    dialog->activateWindow();
}

// 底部状态条：单行文字按可用宽度省略，保留完整 text() 供无障碍读取。
class FooterLabel final : public QLabel {
  public:
    enum class Ink { Primary, Secondary };

    FooterLabel(QWidget *parent, Ink ink = Ink::Secondary) : QLabel(parent), ink_(ink)
    {
        setTextFormat(Qt::PlainText);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        setMinimumWidth(0);
    }

  protected:
    void paintEvent(QPaintEvent *) override
    {
        const bool dark = darkPalette(palette());
        const QColor color(ink_ == Ink::Primary ? (dark ? "#F2F6FD" : "#152640")
                                                : (dark ? "#B3C2D8" : "#4E6079"));
        QPainter painter(this);
        painter.setPen(color);
        painter.setFont(font());
        const auto area = contentsRect();
        painter.drawText(area, Qt::AlignVCenter | Qt::AlignLeft,
                         fontMetrics().elidedText(text(), Qt::ElideRight, area.width()));
    }

    void changeEvent(QEvent *event) override
    {
        QLabel::changeEvent(event);
        if (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange ||
            event->type() == QEvent::FontChange || event->type() == QEvent::LanguageChange)
            update();
    }

  private:
    Ink ink_;
};

class AccountFooterBar final : public QFrame {
  public:
    explicit AccountFooterBar(QWidget *parent) : QFrame(parent) {}

  protected:
    void paintEvent(QPaintEvent *) override
    {
        const bool dark = darkPalette(palette());
        QPainter painter(this);
        painter.fillRect(rect(), QColor(dark ? "#192437" : "#F6F8FC"));
        painter.setPen(QColor(dark ? "#32425A" : "#E4E8EF"));
        painter.drawLine(rect().topLeft(), rect().topRight());
    }

    void changeEvent(QEvent *event) override
    {
        QFrame::changeEvent(event);
        if (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange)
            update();
    }
};

} // 匿名命名空间

// 顶栏账号入口：未登录为蓝色主按钮，已登录为带在线状态点的胶囊按钮。
class AccountButton final : public QPushButton {
  public:
    explicit AccountButton(QWidget *parent) : QPushButton(parent)
    {
        setFixedHeight(30);
        setAutoDefault(false);
        setAttribute(Qt::WA_Hover);
        setCursor(Qt::PointingHandCursor);
        setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
        setAccountState(false, false, {});
    }

    void setAccountState(bool loggedIn, bool online, const QString &name)
    {
        loggedIn_ = loggedIn;
        online_ = online;
        displayName_ = name;
        if (!loggedIn_) {
            setText(tr("登录账号"));
            setToolTip(tr("登录或注册账号"));
            setAccessibleName(tr("登录账号"));
        } else {
            setText(displayName_ + QStringLiteral(" ▾"));
            const auto status = online_ ? tr("在线") : tr("重连中");
            setToolTip(tr("%1 · %2").arg(displayName_, status));
            setAccessibleName(tr("账号 %1，%2").arg(displayName_, status));
        }
        updateGeometry();
        update();
    }

    QSize sizeHint() const override
    {
        if (!loggedIn_)
            return {fontMetrics().horizontalAdvance(text()) + 28, 30};
        // 窄窗下限制最大宽度，文字由 paintEvent 按可用宽度右省略。
        const int textWidth = fontMetrics().horizontalAdvance(displayName_);
        return {qBound(64, textWidth + 38, 136), 30};
    }

    QSize minimumSizeHint() const override
    {
        return loggedIn_ ? QSize(64, 30) : sizeHint();
    }

  protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const bool dark = darkPalette(palette());
        const bool hovered = underMouse() && isEnabled();
        const QRectF card = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        if (!loggedIn_) {
            const auto &theme = uiTheme(dark);
            const QColor fill = !isEnabled() ? QColor(theme.divider)
                              : isDown() ? QColor(theme.pressed)
                              : hovered ? QColor(theme.ghostHover)
                                        : QColor(theme.surface);
            const QColor border = hasFocus() ? QColor(theme.accent) : QColor(theme.border);
            painter.setPen(QPen(border, 1));
            painter.setBrush(fill);
            painter.drawRoundedRect(card, 7, 7);
            auto font = this->font();
            font.setWeight(QFont::Normal);
            painter.setFont(font);
            painter.setPen(QColor(isEnabled() ? theme.text : theme.disabled));
            painter.drawText(rect(), Qt::AlignCenter, text());
            return;
        }
        const auto fill = isDown() ? QColor(dark ? "#2E3542" : "#DFE7F3")
                          : hovered ? QColor(dark ? "#31425C" : "#F6F8FC")
                                    : QColor(dark ? "#202C40" : "#FFFFFF");
        const QColor border(hasFocus() ? (dark ? "#74ABFF" : "#205BCD")
                                       : (dark ? "#394960" : "#D9E2EE"));
        painter.setPen(QPen(border, 1));
        painter.setBrush(fill);
        painter.drawRoundedRect(card, 15, 15);

        const QColor dotColor(online_ ? (dark ? "#63E0B4" : "#0B8766")
                                      : (dark ? "#FFCA83" : "#C77B14"));
        const QPointF dotCenter(12, height() / 2.0);
        painter.setPen(Qt::NoPen);
        painter.setBrush(dotColor);
        painter.drawEllipse(dotCenter, 3.5, 3.5);

        const QColor textColor(dark ? "#F2F6FD" : "#152640");
        painter.setPen(textColor);
        painter.setFont(font());
        const QFontMetrics metrics(font());
        const int arrowWidth = metrics.horizontalAdvance(QStringLiteral("▾"));
        const int textLeft = 22;
        const int textRight = width() - 10 - arrowWidth;
        const int textWidth = qMax(0, textRight - textLeft);
        const auto shown = metrics.elidedText(displayName_, Qt::ElideRight, textWidth);
        painter.drawText(QRect(textLeft, 0, textWidth, height()), Qt::AlignVCenter | Qt::AlignLeft, shown);
        painter.setPen(QColor(dark ? "#B3C2D8" : "#4E6079"));
        painter.drawText(QRect(textRight, 0, arrowWidth + 2, height()), Qt::AlignVCenter | Qt::AlignRight,
                         QStringLiteral("▾"));
    }

    void changeEvent(QEvent *event) override
    {
        QPushButton::changeEvent(event);
        if (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange ||
            event->type() == QEvent::EnabledChange || event->type() == QEvent::FontChange)
            update();
    }

  private:
    bool loggedIn_ = false;
    bool online_ = false;
    QString displayName_;
};

class DeviceList final : public QListWidget {
  public:
    DeviceList(QWidget *parent, QMenu *menu, std::function<void(bool)> requestConnection,
               std::function<void()> requestPair)
        : QListWidget(parent), delegate_(new DeviceDelegate(this)), menu_(menu),
          requestConnection_(std::move(requestConnection)), requestPair_(std::move(requestPair))
    {
        setItemDelegate(delegate_);
        setUniformItemSizes(true);
        setResizeMode(QListView::Adjust);
        setFrameShape(QFrame::NoFrame);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
        setMouseTracking(true);
        viewport()->setBackgroundRole(QPalette::Window);
        connect(verticalScrollBar(), &QScrollBar::valueChanged, viewport(), qOverload<>(&QWidget::update));
    }

    void setCompact(bool compact)
    {
        delegate_->setCompact(compact);
        doItemsLayout();
        if (currentIndex().isValid())
            scrollTo(currentIndex());
        viewport()->update();
    }

  protected:
    bool viewportEvent(QEvent *event) override
    {
        if (event->type() == QEvent::Leave)
            updateHover(QPoint(-1, -1));
        return QListWidget::viewportEvent(event);
    }

    void mouseMoveEvent(QMouseEvent *event) override
    {
        updateHover(event->position().toPoint());
        QListWidget::mouseMoveEvent(event);
    }

    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton) {
            const auto pos = event->position().toPoint();
            const auto index = indexAt(pos);
            pressedButton_ = buttonAt(index, pos);
            if (pressedButton_ != DeviceButton::NoButton) {
                pressedIndex_ = index;
                setCurrentIndex(index);
                setFocus(Qt::MouseFocusReason);
                event->accept();
                return;
            }
        }
        QListWidget::mousePressEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton && pressedButton_ != DeviceButton::NoButton) {
            const auto pressed = std::exchange(pressedButton_, DeviceButton::NoButton);
            const auto index = std::exchange(pressedIndex_, QPersistentModelIndex{});
            const auto pos = event->position().toPoint();
            if (index.isValid() && index == currentIndex() && index == indexAt(pos) &&
                pressed == buttonAt(index, pos)) {
                if (pressed == DeviceButton::View) {
                    requestConnection_(false);
                } else if (pressed == DeviceButton::Control) {
                    const bool canControl = index.data(canControlRole).toBool();
                    if (canControl || delegate_->compact())
                        requestConnection_(canControl);
                } else if (pressed == DeviceButton::Pair) {
                    requestPair_();
                } else if (pressed == DeviceButton::More) {
                    const auto more = delegate_->geometry(visualRect(index), index).more;
                    const QPoint anchor(more.right() + 1 - menu_->sizeHint().width(), more.bottom() + 2);
                    menu_->popup(viewport()->mapToGlobal(anchor));
                }
            }
            event->accept();
            return;
        }
        QListWidget::mouseReleaseEvent(event);
    }

    void mouseDoubleClickEvent(QMouseEvent *event) override
    {
        const auto pos = event->position().toPoint();
        if (event->button() == Qt::LeftButton && buttonAt(indexAt(pos), pos) != DeviceButton::NoButton) {
            event->accept();
            return;
        }
        QListWidget::mouseDoubleClickEvent(event);
    }

    void contextMenuEvent(QContextMenuEvent *event) override
    {
        const bool keyboard = event->reason() == QContextMenuEvent::Keyboard;
        const auto index = keyboard ? currentIndex() : indexAt(event->pos());
        if (index.data(pairedRole).toBool()) {
            setCurrentIndex(index);
            const auto position = keyboard ? viewport()->mapToGlobal(visualRect(index).center()) : event->globalPos();
            menu_->popup(position);
            event->accept();
            return;
        }
        QListWidget::contextMenuEvent(event);
    }

  private:
    DeviceButton buttonAt(const QModelIndex &index, const QPoint &pos) const
    {
        return index.isValid() ? deviceButtonAt(delegate_->geometry(visualRect(index), index), pos)
                               : DeviceButton::NoButton;
    }

    void updateHover(const QPoint &pos)
    {
        delegate_->setHoverPosition(pos);
        viewport()->update();
    }

    DeviceDelegate *delegate_;
    QMenu *menu_;
    std::function<void(bool)> requestConnection_;
    std::function<void()> requestPair_;
    QPersistentModelIndex pressedIndex_;
    DeviceButton pressedButton_ = DeviceButton::NoButton;
};

void showAboutDialog(QWidget *parent)
{
    static QPointer<UnifiedDialog> about;
    if (!about) {
        auto *dialog = new UnifiedDialog(parent, UnifiedDialog::Width::Standard, QObject::tr("关于 WWMM Remote"));
        about = dialog;
        dialog->setObjectName("aboutDialog");
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        // 关闭后即可重开，旧窗口由 Qt 延迟删除。
        QObject::connect(dialog, &QDialog::finished, dialog, [](int) { about.clear(); });

        const auto name = QStringLiteral("WWMM Remote");
        const auto versionTag = QStringLiteral("v%1").arg(QStringLiteral(WWMM_VERSION_STRING));
        auto version = versionTag;
        if constexpr (WWMM_BUILD_NUMBER > 0)
            version = QObject::tr("%1（构建 %2）").arg(version).arg(WWMM_BUILD_NUMBER);
        const auto architecture = QSysInfo::buildCpuArchitecture();
        const auto os = QSysInfo::prettyProductName();
        const auto license = QStringLiteral("MITNC-1.0");
        const auto details = QStringList{
            QObject::tr("版本：%1").arg(version),
            QObject::tr("CPU 架构：%1").arg(architecture),
            QObject::tr("操作系统：%1").arg(os),
            QObject::tr("许可协议：%1").arg(license),
        }.join(u'\n');

        dialog->setHeader(UnifiedDialog::Icon::App, name, QObject::tr("局域网低延迟远程桌面控制工具"), versionTag, 44);
        auto *card = dialog->addCard(QMargins(16, 4, 16, 4), 0);
        auto *info = card->parentWidget();
        info->setObjectName("aboutVersionInfo");
        info->setAccessibleName(QObject::tr("版本信息"));
        auto *rows = new QGridLayout;
        rows->setColumnStretch(1, 1);
        rows->setHorizontalSpacing(14);
        rows->setVerticalSpacing(0);
        card->addLayout(rows);
        const auto addRow = [info, rows](const QString &key, const QString &value, const char *objectName) {
            int row = 0;
            if (rows->count() > 0) {
                row = rows->rowCount();
                rows->addWidget(UnifiedDialog::makeDivider(info), row++, 0, 1, 2);
            }
            auto *label = UnifiedDialog::makeLabel(info, key, TextRole::Secondary);
            auto *text = UnifiedDialog::makeLabel(info, value);
            text->setObjectName(objectName);
            text->setWordWrap(true);
            text->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
            text->setTextInteractionFlags(Qt::TextSelectableByMouse);
            label->setContentsMargins(0, 8, 0, 8);
            text->setContentsMargins(0, 8, 0, 8);
            rows->addWidget(label, row, 0);
            rows->addWidget(text, row, 1);
            return text;
        };
        UnifiedDialog::setMonospaceFont(*addRow(QObject::tr("版本"), version, "aboutVersion"));
        UnifiedDialog::setMonospaceFont(*addRow(QObject::tr("CPU 架构"), architecture, "aboutArchitecture"));
        addRow(QObject::tr("操作系统"), os, "aboutOperatingSystem");
        addRow(QObject::tr("许可协议"), license, "aboutLicense");
        auto *motto = dialog->addBodyNote(QObject::tr("知识属于全人类"));
        motto->setObjectName("aboutMotto");

        auto *check = dialog->addFooterButton(QObject::tr("检查更新"), ButtonRole::Secondary, UnifiedDialog::Side::Left);
        check->setObjectName("aboutCheckUpdates");
        QObject::connect(check, &QPushButton::clicked, dialog, [dialog] { triggerCheckForUpdates(dialog); });
        auto *copy = dialog->addFooterButton(QObject::tr("复制版本信息"), ButtonRole::Secondary, UnifiedDialog::Side::Left);
        copy->setObjectName("copyVersionInfo");
        copy->ensurePolished();
        copy->setMinimumWidth(copy->sizeHint().width());
        auto *close = dialog->addFooterButton(QObject::tr("关闭"), ButtonRole::Primary);
        close->setObjectName("closeAboutDialog");
        QObject::connect(close, &QPushButton::clicked, dialog, &QDialog::reject);
        close->setFocus();

        auto *feedback = new QTimer(copy);
        feedback->setSingleShot(true);
        QObject::connect(feedback, &QTimer::timeout, copy, [copy, text = copy->text()] { copy->setText(text); });
        QObject::connect(copy, &QPushButton::clicked, dialog, [copy, feedback, summary = name + u'\n' + details] {
            QApplication::clipboard()->setText(summary);
            copy->setText(QObject::tr("已复制"));
            feedback->start(1500);
        });
    }
    about->showNormal();
    about->raise();
    about->activateWindow();
}

QWidget *createDevicesPage(LanProbe &probe, DeviceStore &store, QMenuBar *appMenuBar)
{
    auto *page = new QWidget;
    auto *tray = new DesktopTray(*page);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    auto *loading = new QWidget(page);
    auto *loadingLayout = new QVBoxLayout(loading);
    auto *status = label(loading);
    status->setObjectName("identityStatus");
    auto *retry = new QPushButton(QObject::tr("重新读取"), loading);
    retry->setObjectName("retryIdentity");
    auto *diagnostics = new QPushButton(QObject::tr("连接检测"), loading);
    diagnostics->setObjectName("openDiagnostics");
    QObject::connect(diagnostics, &QPushButton::clicked, page, [page, &probe] { showDiagnostics(probe, page); });
    loadingLayout->addWidget(status);
    loadingLayout->addWidget(retry, 0, Qt::AlignLeft);
    loadingLayout->addWidget(diagnostics, 0, Qt::AlignLeft);
    loadingLayout->addStretch();
    layout->addWidget(loading);

    auto readIdentity = [&store, status, retry] {
#ifdef Q_OS_MACOS
        status->setText(QObject::tr("正在读取设备身份。如钥匙串询问，请在系统弹窗中确认。"));
#else
        status->setText(QObject::tr("正在读取设备身份…"));
#endif
        retry->hide();
        store.openAsync();
    };
    QObject::connect(retry, &QPushButton::clicked, loading, readIdentity);
    const QPointer<QMenuBar> menuBar(appMenuBar);
    QObject::connect(&store, &DeviceStore::openFinished, loading, [=, &probe, &store](const QString &error) {
        if (!error.isEmpty()) {
            status->setText(error);
            retry->show();
            return;
        }
        QObject::disconnect(&store, &DeviceStore::openFinished, loading, nullptr);
        const auto name = localDeviceName();
        auto *discovery = new Discovery(probe, store.publicKey(), name);
        auto *pairing = new Pairing(probe, store, name);
        auto *panel = new DevicesPanel(probe, *discovery, *pairing, store, page);
        tray->watch(panel->desktopSession());
        if (auto *updater = tray->updater()) {
            QPointer<DevicesPanel> panelGuard(panel);
            updater->setExtraIdleCheck([panelGuard] { return !panelGuard || panelGuard->allSessionsIdle(); });
            QObject::connect(panel, &DevicesPanel::sessionsChanged, updater, &DesktopUpdate::checkIdle);
        }
        discovery->setParent(panel);
        pairing->setParent(panel);
        layout->addWidget(panel);
        if (menuBar) {
            auto *menu = panel->settingsMenu();
            const QPointer<QAction> action(menuBar->addMenu(menu));
            QObject::connect(panel, &QObject::destroyed, menuBar, [menuBar, action] {
                if (menuBar && action)
                    menuBar->removeAction(action);
            });
        }
        loading->hide();
        loading->deleteLater();
        QTimer::singleShot(0, panel, &DevicesPanel::openLastDevice);
        QObject::connect(qApp, &QGuiApplication::applicationStateChanged, panel,
                         [&store](Qt::ApplicationState state) {
                             if (state == Qt::ApplicationActive)
                                 store.openAsync();
                         });
    });
    QTimer::singleShot(0, loading, readIdentity);
    return page;
}

DevicesPanel::DevicesPanel(LanProbe &probe, Discovery &discovery, Pairing &pairing, DeviceStore &store,
                           QWidget *parent)
    : QWidget(parent), recentSetting_(QStringLiteral("desktop/recent/") + store.publicKey().toHex()),
      probe_(probe), discovery_(discovery), pairing_(pairing), store_(store),
      desktop_(new DesktopSession(probe, store, allowRemoteInput, this)),
      internet_(new InternetAccess(store, *desktop_, this)),
      settingsMenu_(new QMenu(tr("设置"), this)), aboutMenu_(new QMenu(tr("关于"), this))
{
    const QSettings preferences;
    recent_ = preferences.value(recentSetting_).toStringList().mid(0, 5);
    const bool compact = preferences.value(viewModeSetting).toString() == QStringLiteral("list");
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    toolbar_ = new QWidget(this);
    toolbar_->setObjectName("panelToolbar");
    toolbar_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    headerLayout_ = new QHBoxLayout(toolbar_);
    headerLayout_->setContentsMargins(12, 6, 12, 6);
    headerLayout_->setSpacing(8);
    auto *title = new QLabel(tr("可控制设备"), toolbar_);
    title->setObjectName("panelTitle");
    title->setTextFormat(Qt::PlainText);
    title->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    title->setMinimumWidth(0);
    auto titleFont = title->font();
    titleFont.setPixelSize(14);
    titleFont.setWeight(QFont::DemiBold);
    title->setFont(titleFont);
    headerLayout_->addWidget(title, 0, Qt::AlignVCenter);
    sourceBadge_ = UnifiedDialog::makeBadge(toolbar_, tr("仅局域网"), Tone::Info);
    sourceBadge_->setObjectName("sourceStatusBadge");
    headerLayout_->addWidget(sourceBadge_, 0, Qt::AlignVCenter);
    headerLayout_->addStretch(1);
    layout->addWidget(toolbar_);
    divider_ = new QFrame(this);
    divider_->setFixedHeight(1);
    layout->addWidget(divider_);

    auto *viewTrack = new ViewModeTrack(toolbar_);
    auto *viewTrackLayout = new QHBoxLayout(viewTrack);
    viewTrackLayout->setContentsMargins(2, 2, 2, 2);
    viewTrackLayout->setSpacing(2);
    auto *viewModes = new QButtonGroup(viewTrack);
    const auto addViewButton = [&](ViewSegmentButton::Icon icon, const QString &text, const char *name,
                                   const QString &description, bool listMode) {
        auto *button = new ViewSegmentButton(icon, text, viewTrack);
        button->setObjectName(QLatin1StringView(name));
        button->setAccessibleName(description);
        button->setToolTip(description);
        viewModes->addButton(button);
        button->setChecked(compact == listMode);
        viewTrackLayout->addWidget(button);
        connect(button, &QPushButton::clicked, this, [this, listMode] {
            list_->setCompact(listMode);
            QSettings().setValue(viewModeSetting, listMode ? QStringLiteral("list") : QStringLiteral("card"));
        });
    };
    addViewButton(ViewSegmentButton::Icon::Cards, tr("卡片"), "cardViewButton", tr("卡片视图"), false);
    addViewButton(ViewSegmentButton::Icon::List, tr("列表"), "listViewButton", tr("紧凑列表视图"), true);
    headerLayout_->addWidget(viewTrack, 0, Qt::AlignVCenter);

    settingsMenu_->setObjectName("settingsMenu");
    settingsMenu_->menuAction()->setMenuRole(QAction::NoRole);
    settingsMenu_->setToolTipsVisible(true);
    aboutMenu_->setObjectName("aboutMenu");
    aboutMenu_->menuAction()->setMenuRole(QAction::NoRole);
    pairMenu_ = new QMenu(this);
    pairMenu_->setObjectName("pairMenu");
    offerAction_ = addMenuAction(pairMenu_, tr("生成本机配对码"));
    offerAction_->setObjectName("offerCodeAction");
    offerAction_->setCheckable(true);
    connect(offerAction_, &QAction::triggered, this, [this](bool) {
        pendingPeer_.clear();
        if (pairing_.code().isEmpty()) {
            const bool controlled = desktop_->state() == DesktopSession::Sharing && desktop_->interactive();
            const bool allow = !controlled && QSettings().value(directPairingSetting, true).toBool();
            pairAccess_->setChecked(allow);
            pairing_.offer(allow);
        } else {
            pairing_.cancelOffer();
        }
        updateOffer();
    });
    pairMenuButton_ = UnifiedDialog::makeRoleButton(toolbar_, tr("+ 配对 ▾"), ButtonRole::Secondary, 12);
    pairMenuButton_->setObjectName("pairMenuButton");
    pairMenuButton_->setAccessibleName(tr("配对菜单"));
    pairMenuButton_->setToolTip(tr("生成本机配对码或按地址配对"));
    pairMenuButton_->setFixedHeight(30);
    pairMenuButton_->setProperty("toolbarCompact", true);
    pairMenuButton_->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    pairMenuButton_->setMenu(pairMenu_);
    pairMenuButton_->setCursor(Qt::PointingHandCursor);
    headerLayout_->addWidget(pairMenuButton_, 0, Qt::AlignVCenter);
    accountButton_ = new AccountButton(toolbar_);
    accountButton_->setObjectName("accountButton");
    headerLayout_->addWidget(accountButton_, 0, Qt::AlignVCenter);
    settingsMenuButton_ = UnifiedDialog::makeRoleButton(toolbar_, tr("设置"), ButtonRole::Ghost, 12);
    settingsMenuButton_->setObjectName("settingsMenuButton");
    settingsMenuButton_->setFixedHeight(30);
    settingsMenuButton_->setProperty("toolbarCompact", true);
    settingsMenuButton_->setMinimumWidth(42);
    settingsMenuButton_->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    settingsMenuButton_->setCursor(Qt::PointingHandCursor);
    headerLayout_->addWidget(settingsMenuButton_, 0, Qt::AlignVCenter);
    connect(settingsMenuButton_, &QPushButton::clicked, this, [this] { openSettingsCenter(); });
    connect(accountButton_, &QPushButton::clicked, this, [this] {
        if (internet_->loggedIn())
            openAccountMenu(accountButton_, *internet_);
        else
            openAccountAuthDialog(this, *internet_);
    });

    addMenuAction(settingsMenu_, localDeviceName())->setEnabled(false);
    auto *receive = addMenuAction(settingsMenu_, tr("允许局域网发现本机"));
    receive->setObjectName("lanDiscoverySetting");
    receive->setCheckable(true);
    receive->setChecked(probe.receiving());
    connect(receive, &QAction::toggled, &probe, &LanProbe::setReceiving);
    connect(&probe, &LanProbe::receivingChanged, receive, &QAction::setChecked);
    auto *privateRoutedSetting = addMenuAction(settingsMenu_, tr("允许跨网段和虚拟组网连接"));
    privateRoutedSetting->setObjectName("privateRoutedSetting");
    privateRoutedSetting->setToolTip(tr("允许通过 EasyTier、Tailscale、WireGuard 等私有组网或跨网段地址进行配对和直连"));
    privateRoutedSetting->setCheckable(true);
    privateRoutedSetting->setChecked(probe.scope() == NetworkScope::PrivateRouted);
    connect(privateRoutedSetting, &QAction::toggled, &probe, [&probe](bool enabled) {
        probe.setScope(enabled ? NetworkScope::PrivateRouted : NetworkScope::DirectLinkOnly);
    });
    connect(&probe, &LanProbe::scopeChanged, privateRoutedSetting, [privateRoutedSetting](NetworkScope scope) {
        const QSignalBlocker block(privateRoutedSetting);
        privateRoutedSetting->setChecked(scope == NetworkScope::PrivateRouted);
    });
    settingsMenu_->addSeparator()->setMenuRole(QAction::NoRole);
    auto *accountSettings = addMenuAction(settingsMenu_, tr("登录账号…"));
    accountSettings->setObjectName("internetSettings");
    manualPairAction_ = addMenuAction(settingsMenu_, tr("按地址配对…"));
    manualPairAction_->setObjectName("manualPairAction");
    manualPairAction_->setToolTip(tr("通过 IP 地址和配对码连接无法自动发现的设备"));
    connect(manualPairAction_, &QAction::triggered, this, &DevicesPanel::openManualPairDialog);
    pairMenu_->addAction(manualPairAction_);
    pairMenu_->addSeparator()->setMenuRole(QAction::NoRole);
    auto *pairHint = addMenuAction(pairMenu_, tr("登录同一账号的电脑会自动发现，无需手动配对。"));
    pairHint->setObjectName("pairMenuHint");
    pairHint->setEnabled(false);
    connect(accountSettings, &QAction::triggered, this, [this] {
        if (internet_->loggedIn())
            openAccountAccessModeDialog(this, *internet_);
        else
            openAccountAuthDialog(this, *internet_);
    });
    auto *autoStart = addMenuAction(settingsMenu_, tr("开机自动启动"));
    autoStart->setObjectName("autoStartSetting");
    autoStart->setToolTip(tr("登录系统后自动在后台启动 WWMM Remote"));
    autoStart->setCheckable(true);
    autoStart->setChecked(isAutoStartEnabled());
    connect(settingsMenu_, &QMenu::aboutToShow, autoStart, [autoStart] {
        const QSignalBlocker block(autoStart);
        autoStart->setChecked(isAutoStartEnabled());
    });
    connect(autoStart, &QAction::triggered, this, [this, autoStart](bool enabled) {
        QString error;
        if (setAutoStartEnabled(enabled, &error))
            return;
        {
            const QSignalBlocker block(autoStart);
            autoStart->setChecked(!enabled);
        }
        MessageDialog::warning(this, autoStart->text(), error);
    });
    autoConnect_ = addMenuAction(settingsMenu_, tr("自动连接上次的设备"));
    autoConnect_->setObjectName("autoConnectSetting");
    autoConnect_->setCheckable(true);
    // 首次安装默认关闭，避免打开应用后在未操作时主动发起远程连接。
    autoConnect_->setChecked(preferences.value("desktop/autoConnect", false).toBool());
    autoConnect_->setToolTip(tr("打开应用时连接上次的设备，意外断线后自动重连"));
    auto *autoClipboard = addMenuAction(settingsMenu_, tr("连接时自动开启剪贴板同步"));
    autoClipboard->setObjectName("autoClipboardSetting");
    autoClipboard->setCheckable(true);
    autoClipboard->setChecked(TransferBar::autoClipboardSync());
    connect(settingsMenu_, &QMenu::aboutToShow, autoClipboard, [autoClipboard] {
        const QSignalBlocker block(autoClipboard);
        autoClipboard->setChecked(TransferBar::autoClipboardSync());
    });
    connect(autoClipboard, &QAction::toggled, this, &TransferBar::setAutoClipboardSync);
    addVirtualDisplayMenu(settingsMenu_, this);
#ifdef Q_OS_WIN
    auto *macKeys = addMenuAction(settingsMenu_, tr("自动映射 Mac 按键关系"));
    macKeys->setObjectName("autoMapMacKeys");
    macKeys->setCheckable(true);
    macKeys->setToolTip(tr("Windows 控制 Mac 时，Alt 对应 ⌘，Win 对应 ⌥。Ctrl+Alt+Shift+F12 释放键盘。"));
    static constexpr auto preference = "keyboard/autoMapMacKeys";
    macKeys->setChecked(preferences.value(preference, true).toBool());
    macKeysAction_ = macKeys;
    desktop_->setAutoMacKeys(macKeys->isChecked());
    connect(macKeys, &QAction::toggled, this, [this](bool enabled) {
        QSettings().setValue(preference, enabled);
        desktop_->setAutoMacKeys(enabled);
        for (const auto &slot : extraViewers_)
            if (slot.session)
                slot.session->setAutoMacKeys(enabled);
    });
#else
    QAction *macKeys = nullptr;
#endif
    auto *content = new QVBoxLayout;
    content->setContentsMargins(12, 10, 12, 12);
    content->setSpacing(8);
    layout->addLayout(content, 1);
    sessionsLayout_ = new QVBoxLayout;
    sessionsLayout_->setContentsMargins(0, 0, 0, 0);
    sessionsLayout_->setSpacing(6);
    controls_ = new DesktopControls(*desktop_, discovery, settingsMenu_, this, macKeys);
    // 访问密码回调固定以控制中心自身作为父窗口，确保模态弹窗生命周期随面板管理。
    controls_->setAccessPasswordPrompt(
        [this](const QByteArray &peerKey, const QString &peerName, const QString &mode,
               bool retryAfterError, QWidget *) {
            return promptAccountAccessPassword(peerKey, peerName, mode, retryAfterError, this);
        });
    sessionsLayout_->addWidget(controls_);
    content->addLayout(sessionsLayout_);
    settingsMenu_->addSeparator()->setMenuRole(QAction::NoRole);
    auto *permissions = addMenuAction(settingsMenu_, tr("权限检查…"));
    permissions->setObjectName("openPermissions");
    connect(permissions, &QAction::triggered, this, [this] { showPermissions(this); });
    auto *diagnostics = addMenuAction(settingsMenu_, tr("连接检测…"));
    diagnostics->setObjectName("openDiagnosticsAction");
    connect(diagnostics, &QAction::triggered, this, [this] { showDiagnostics(probe_, this); });
    auto *localVersion = addMenuAction(aboutMenu_, tr("当前版本：v%1 (%2)")
                                           .arg(QStringLiteral(WWMM_VERSION_STRING), QSysInfo::buildCpuArchitecture()));
    localVersion->setObjectName("localMenuVersion");
    localVersion->setEnabled(false);
    auto *check = addMenuAction(aboutMenu_, tr("检查更新…"));
    check->setObjectName("localMenuCheckUpdate");
    connect(check, &QAction::triggered, this, [this] { triggerCheckForUpdates(this); });
    auto *about = addMenuAction(aboutMenu_, tr("关于 WWMM Remote…"));
    about->setObjectName("openAboutDialog");
    connect(about, &QAction::triggered, this, [this] { showAboutDialog(this); });

    pairCodeCard_ = new QFrame(this);
    pairCodeCard_->setObjectName("pairCodeCard");
    auto *card = new QVBoxLayout(pairCodeCard_);
    card->setContentsMargins(12, 10, 12, 10);
    card->setSpacing(6);
    auto *codeRow = new QHBoxLayout;
    localCode_ = label(pairCodeCard_);
    localCode_->setObjectName("localPairCode");
    localCode_->setAccessibleName(tr("本机配对码"));
    localCode_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    localCode_->setWordWrap(false);
    auto codeFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    codeFont.setPointSize(qMax(20, codeFont.pointSize() + 8));
    codeFont.setBold(true);
    codeFont.setLetterSpacing(QFont::AbsoluteSpacing, 3);
    localCode_->setFont(codeFont);
    codeRow->addWidget(localCode_, 1);
    copyCode_ = UnifiedDialog::makeRoleButton(pairCodeCard_, tr("复制配对码"), ButtonRole::Secondary, 12);
    copyCode_->setObjectName("copyPairCode");
    copyCode_->setFixedHeight(28);
    copyCode_->setMinimumWidth(copyCode_->sizeHint().width());
    codeRow->addWidget(copyCode_);
    closePairCode_ = UnifiedDialog::makeRoleButton(pairCodeCard_, tr("关闭"), ButtonRole::Secondary, 12);
    closePairCode_->setObjectName("closePairCode");
    closePairCode_->setFixedHeight(28);
    closePairCode_->setMinimumWidth(52);
    codeRow->addWidget(closePairCode_);
    card->addLayout(codeRow);
    pairCodeDetails_ = label(pairCodeCard_);
    card->addWidget(pairCodeDetails_);
    auto *endpointRow = new QHBoxLayout;
    auto *endpointLabel = new QLabel(tr("本机地址"), pairCodeCard_);
    localEndpoints_ = new QComboBox(pairCodeCard_);
    localEndpoints_->setObjectName("localPairEndpoints");
    localEndpoints_->setProperty("dialogInput", true);
    localEndpoints_->setFixedHeight(30);
    localEndpoints_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    endpointLabel->setBuddy(localEndpoints_);
    copyEndpoint_ = UnifiedDialog::makeRoleButton(pairCodeCard_, tr("复制地址"), ButtonRole::Secondary, 12);
    copyEndpoint_->setObjectName("copyPairEndpoint");
    copyEndpoint_->setFixedHeight(28);
    copyEndpoint_->setMinimumWidth(copyEndpoint_->sizeHint().width());
    endpointRow->addWidget(endpointLabel);
    endpointRow->addWidget(localEndpoints_, 1);
    endpointRow->addWidget(copyEndpoint_);
    card->addLayout(endpointRow);
    pairCountdownBar_ = new QProgressBar(pairCodeCard_);
    pairCountdownBar_->setObjectName("pairCountdownBar");
    pairCountdownBar_->setAccessibleName(tr("配对码剩余时间"));
    pairCountdownBar_->setRange(0, pairCodeLifetime);
    pairCountdownBar_->setTextVisible(false);
    pairCountdownBar_->setFixedHeight(6);
    card->addWidget(pairCountdownBar_);
    pairAccess_ = new QCheckBox(tr("允许持此配对码的设备以后直接查看和控制本机"), pairCodeCard_);
    pairAccess_->setProperty("dialogCheck", true);
    auto pairAccessFont = pairAccess_->font();
    pairAccessFont.setPixelSize(12);
    pairAccess_->setFont(pairAccessFont);
    card->addWidget(pairAccess_);
    content->addWidget(pairCodeCard_);
    copyFeedback_.setSingleShot(true);
    copyFeedback_.setInterval(1500);
    connect(&copyFeedback_, &QTimer::timeout, this, [this] { copyCode_->setText(tr("复制配对码")); });
    connect(copyCode_, &QPushButton::clicked, this, [this] {
        const auto code = pairing_.code();
        if (code.isEmpty() || pairing_.secondsLeft() <= 0)
            return;
        QApplication::clipboard()->setText(code);
        copyCode_->setText(tr("已复制"));
        copyFeedback_.start();
    });
    connect(closePairCode_, &QPushButton::clicked, this, [this] {
        pendingPeer_.clear();
        if (pairing_.preparing() || !pairing_.code().isEmpty())
            pairing_.cancelOffer();
        updateOffer();
    });
    endpointCopyFeedback_.setSingleShot(true);
    endpointCopyFeedback_.setInterval(1500);
    connect(&endpointCopyFeedback_, &QTimer::timeout, this, [this] { copyEndpoint_->setText(tr("复制地址")); });
    connect(localEndpoints_, &QComboBox::activated, this, [this] {
        localEndpointSelection_ = localEndpoints_->currentText();
    });
    connect(copyEndpoint_, &QPushButton::clicked, this, [this] {
        const auto address = localEndpoints_->currentData().toString();
        if (address.isEmpty())
            return;
        QApplication::clipboard()->setText(address);
        copyEndpoint_->setText(tr("已复制"));
        endpointCopyFeedback_.start();
    });
    connect(pairAccess_, &QCheckBox::clicked, this, [this](bool allow) {
        QSettings().setValue(directPairingSetting, allow);
        pairing_.setOfferDirectAccess(allow);
    });

    auto *deviceMenu = new QMenu(this);
    deviceMenu->setObjectName("deviceActionsMenu");
    view_ = addMenuAction(deviceMenu, tr("查看桌面"));
    view_->setObjectName("viewDesktop");
    control_ = addMenuAction(deviceMenu, tr("控制桌面"));
    control_->setObjectName("controlDesktop");
    deviceMenu->addSeparator();
    directAccess_ = addMenuAction(deviceMenu, tr("允许此设备免确认查看和控制本机"));
    directAccess_->setObjectName("directAccess");
    directAccess_->setCheckable(true);
    editEndpoint_ = addMenuAction(deviceMenu, tr("设置连接地址…"));
    editEndpoint_->setObjectName("editEndpoint");
    repair_ = addMenuAction(deviceMenu, tr("重新配对…"));
    repair_->setObjectName("repairDevice");
    forget_ = addMenuAction(deviceMenu, tr("撤销本机信任"));
    forget_->setObjectName("forgetDevice");

    list_ = new DeviceList(this, deviceMenu,
                           [this](bool control) { requestDesktop(control); },
                           [this] {
                               code_->setFocus();
                               updateActions();
                           });
    list_->setObjectName("deviceList");
    list_->setAccessibleName(tr("局域网设备"));
    list_->setCompact(compact);
    content->addWidget(list_, 1);
    empty_ = label(this);
    empty_->setAlignment(Qt::AlignCenter);
#ifdef Q_OS_MACOS
    empty_->setText(tr("等待局域网设备…\n请在另一台电脑打开 WWMM Remote，并允许访问本地网络。"));
#else
    empty_->setText(tr("等待局域网设备…\n请在同一网络的另一台电脑打开 WWMM Remote。"));
#endif
    empty_->setText(empty_->text() + u'\n' + tr("使用 EasyTier 等虚拟组网时，可在顶栏「+ 配对」中选择「按地址配对…」。"));
    content->addWidget(empty_, 1);
    issue_ = label(this);
    issue_->setObjectName("connectionHint");
    content->addWidget(issue_);

    auto *actions = new QHBoxLayout;
    code_ = UnifiedDialog::makeInput(this);
    code_->setObjectName("peerCode");
    code_->setAccessibleName(tr("对方的配对码"));
    code_->setPlaceholderText(tr("对方的 8 位配对码"));
    actions->addWidget(code_, 1);
    pair_ = UnifiedDialog::makeRoleButton(this, tr("配对"), ButtonRole::Primary, 12);
    pair_->setObjectName("pairButton");
    pair_->setFixedHeight(34);
    pair_->setMinimumWidth(64);
    actions->addWidget(pair_);
    content->addLayout(actions);
    status_ = label(this);
    status_->setObjectName("pairStatus");
    status_->hide();
    content->addWidget(status_);

    // 底部精简状态条：展示本机摘要与账号登录状态，窄窗下按比例省略。
    auto *footerBar = new AccountFooterBar(this);
    footerBar->setObjectName("accountFooterBar");
    footerBar->setFixedHeight(26);
    auto *footerLayout = new QHBoxLayout(footerBar);
    footerLayout->setContentsMargins(12, 3, 12, 4);
    footerLayout->setSpacing(8);
    auto *footerLocal = new FooterLabel(footerBar, FooterLabel::Ink::Primary);
    footerLocal->setObjectName("accountFooterLocal");
    auto *footerRight = new FooterLabel(footerBar, FooterLabel::Ink::Secondary);
    footerRight->setObjectName("accountFooterRight");
    footerLayout->addWidget(footerLocal, 3);
    footerLayout->addWidget(footerRight, 2);
    layout->addWidget(footerBar);

    refresh_.setSingleShot(true);
    auto schedule = [this] {
        if (!refresh_.isActive())
            refresh_.start(0);
    };
    connect(&refresh_, &QTimer::timeout, this, &DevicesPanel::refreshList);
    connect(&discovery, &Discovery::changed, this, schedule);
    connect(&store, &DeviceStore::changed, this, schedule);
    const auto refreshAccountUi = [this, accountSettings, footerLocal, footerRight] {
        const bool logged = internet_->loggedIn();
        const auto nickname = internet_->accountNickname().trimmed();
        const auto email = internet_->accountEmail().trimmed();
        const auto displayName = !nickname.isEmpty() ? nickname : email;
        accountButton_->setAccountState(logged, internet_->accountOnline(), displayName);
        if (sourceBadge_) {
            UnifiedDialog::setBadge(*sourceBadge_, logged ? tr("局域网 + 账号") : tr("仅局域网"), Tone::Info);
            sourceBadge_->setToolTip(logged ? tr("局域网发现与账号设备目录") : tr("当前仅使用局域网发现"));
        }
        accountSettings->setText(logged ? tr("账号与远程访问…") : tr("登录账号…"));
        const auto localName = localDeviceName();
        if (logged) {
            QString modeText;
            if (!internet_->receiving()) {
                modeText = tr("已关闭被控");
            } else {
                switch (internet_->accessMode()) {
                case AccessMode::FixedPassword: modeText = tr("固定密码"); break;
                case AccessMode::OneTimePassword: modeText = tr("动态密码"); break;
                case AccessMode::Direct:
                default: modeText = tr("同账号免密码直连"); break;
                }
            }
            footerLocal->setText(tr("本机：%1（%2）").arg(localName, modeText));
            footerRight->setText(tr("同机已自动去重 · 优先局域网"));
        } else {
            footerLocal->setText(tr("本机：%1（仅局域网可见）").arg(localName));
            footerRight->setText(tr("未登录账号"));
        }
        footerLocal->update();
        footerRight->update();
        updateHeaderLayout();
    };
    connect(internet_, &InternetAccess::changed, this, refreshAccountUi);
    connect(internet_, &InternetAccess::changed, this, schedule);
    connect(internet_, &InternetAccess::notice, this, &DevicesPanel::showStatus);
    connect(internet_, &InternetAccess::accountSessionExpired, this, &DevicesPanel::showStatus);
    connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged, this, refreshAccountUi);
    refreshAccountUi();
    connect(desktop_, &DesktopSession::peerBusy, this, &DevicesPanel::promptForceTakeover);
    connect(internet_, &InternetAccess::peerBusy, this, &DevicesPanel::promptForceTakeover);
    connect(desktop_, &DesktopSession::preempted, this, &DevicesPanel::showPreempted);
    connect(internet_, &InternetAccess::preempted, this, &DevicesPanel::showPreempted);
    connect(desktop_, &DesktopSession::localUnreachable, this, [this](const QByteArray &key, bool control, bool force) {
        // 局域网超时后统一交给 InternetAccess 判断旧公网绑定或账号设备路径。
        if (!asleep_ && canStartConnection())
            internet_->dial(*desktop_, key, control, false, force);
    });
    connect(&probe, &LanProbe::scopeChanged, this, schedule);
    connect(&probe, &LanProbe::networkRefreshed, this, schedule);
    connect(&store, &DeviceStore::openFinished, this, [this](const QString &error) {
        if (!error.isEmpty())
            showStatus(error);
    });
    connect(list_, &QListWidget::currentItemChanged, this, [this] {
        if (pendingPeer_ != selectedKey())
            pendingPeer_.clear();
        updateActions();
    });
    connect(list_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem *item) {
        if (item == list_->currentItem())
            connectSelectedDevice();
    });
    auto *connectShortcut = new QShortcut(list_);
    connectShortcut->setKeys({QKeySequence(Qt::Key_Return), QKeySequence(Qt::Key_Enter)});
    connectShortcut->setContext(Qt::WidgetShortcut);
    connectShortcut->setAutoRepeat(false);
    connect(connectShortcut, &QShortcut::activated, this, [this] { connectSelectedDevice(); });
    connect(code_, &QLineEdit::textChanged, this, [this](const QString &text) {
        normalizePairCode(*code_, text);
        updateActions();
    });
    connect(code_, &QLineEdit::returnPressed, pair_, &QPushButton::click);
    connect(view_, &QAction::triggered, this, [this] { requestDesktop(false); });
    connect(control_, &QAction::triggered, this, [this] { requestDesktop(true); });
    connect(directAccess_, &QAction::triggered, this, [this](bool allow) {
        QString error;
        if (!store_.setDirectAccess(selectedKey(), allow, error))
            showStatus(error);
        updateActions();
    });
    connect(editEndpoint_, &QAction::triggered, this, &DevicesPanel::openEditEndpointDialog);
    connect(repair_, &QAction::triggered, this, [this] {
        pendingPeer_.clear();
        repairKey_ = repairKey_.isEmpty() ? selectedKey() : QByteArray{};
        code_->clear();
        updateActions();
        if (!repairKey_.isEmpty())
            code_->setFocus();
    });
    connect(forget_, &QAction::triggered, this, [this] {
        QString error;
        showStatus(store_.forget(selectedKey(), error) ? tr("已撤销本机对该设备的信任。") : error);
    });
    connect(pair_, &QPushButton::clicked, this, [this] {
        if (pairing_.busy()) {
            pairing_.cancelPair();
            return;
        }
        const auto key = selectedKey();
        const auto &online = discovery_.devicesByKey();
        const auto peer = online.constFind(key);
        const auto code = code_->text();
        const bool repairing = key == repairKey_;
        if (!isPairCode(code) || (store_.peers().contains(key) && !repairing))
            return;
        const auto saved = peer == online.cend() && repairing ? reachableEndpoint(key) : std::nullopt;
        if (peer == online.cend() && !saved)
            return;
        pendingPeer_.clear();
        repairKey_.clear();
        showStatus(tr("正在验证设备身份…"));
        if (saved) {
            pairing_.pairEndpoint(*saved, code);
        } else {
            const auto target = *peer;
            pairing_.pair(target, code);
        }
        code_->clear();
    });
    countdown_.setInterval(1000);
    countdown_.setTimerType(Qt::PreciseTimer);
    connect(&countdown_, &QTimer::timeout, this, &DevicesPanel::updateOffer);
    connect(&pairing, &Pairing::stateChanged, this, [this] {
        updateOffer();
        updateActions();
    });
    connect(&probe, &LanProbe::endpointsChanged, this, &DevicesPanel::updateOffer);
    connect(&probe, &LanProbe::endpointsChanged, this, &DevicesPanel::updateLocalEndpoints);
    connect(&probe, &LanProbe::scopeChanged, this, &DevicesPanel::updateLocalEndpoints);
    connect(&probe, &LanProbe::receivingChanged, this, &DevicesPanel::updateOffer);
    connect(&pairing, &Pairing::notice, this, &DevicesPanel::showStatus);
    connect(&pairing, &Pairing::pairedWithHost, this, [this](const NearbyDevice &host) {
        if (!autoConnect_->isChecked() || desktop_->state() != DesktopSession::Idle || !host.canRequestDesktop(false))
            return;
        pendingPeer_ = host.key;
        pendingControl_ = host.canRequestDesktop(true) && !recent_.contains(QStringLiteral("v") + host.key.toHex());
        rememberTarget(pendingPeer_, pendingControl_);
        retryDelayMs_ = 0;
        tryAutoConnect();
    });
    connect(&pairing, &Pairing::pairedWithEndpoint, this, [this](const QByteArray &key) {
        refreshList();
        for (int row = 0; row < list_->count(); ++row) {
            if (list_->item(row)->data(Qt::UserRole).toByteArray() == key) {
                list_->setCurrentRow(row);
                break;
            }
        }
        if (manualPairDialog_)
            manualPairDialog_->accept();
        if (!autoConnect_->isChecked() || desktop_->state() != DesktopSession::Idle)
            return;
        pendingPeer_ = key;
        pendingControl_ = !recent_.contains(QStringLiteral("v") + key.toHex());
        retryDelayMs_ = 0;
        autoDial_.stop();
        tryAutoConnect();
    });
    autoDial_.setSingleShot(true);
    connect(&autoDial_, &QTimer::timeout, this, [this] { tryAutoConnect(true); });
    connect(autoConnect_, &QAction::toggled, this, [this](bool enabled) {
        QSettings().setValue("desktop/autoConnect", enabled);
        if (enabled && desktop_->state() == DesktopSession::Interrupted) {
            tryAutoConnect();
        } else if (enabled) {
            openLastDevice();
        } else {
            pendingPeer_.clear();
            autoDial_.stop();
        }
        updateActions();
    });
    connect(desktop_, &DesktopSession::notice, this, [this](const QString &message) {
        if (desktop_->state() == DesktopSession::Idle && !pendingPeer_.isEmpty() && autoDial_.isActive())
            showStatus(tr("%1 暂时未接通，稍后会自动重试。").arg(store_.peers().value(pendingPeer_)));
        else
            showStatus(message);
    });
    connect(desktop_, &DesktopSession::ended, this, [this](bool targetUnreachable) {
        if (!targetUnreachable)
            pendingPeer_.clear();
        tryAutoConnect();
    });
    connect(desktop_, &DesktopSession::changed, this, [this] {
        const auto state = desktop_->state();
        autoDial_.stop();
        if (state == DesktopSession::Connecting) {
            if (pendingPeer_ != desktop_->peerKey())
                pendingPeer_.clear();
            showStatus({});
        }
        if (state == DesktopSession::Waiting || state == DesktopSession::Sharing || state == DesktopSession::Requested)
            pendingPeer_.clear();
        if (state == DesktopSession::Sharing && desktop_->interactive() &&
            (pairing_.preparing() || !pairing_.code().isEmpty()))
            pairing_.cancelOffer();
        if (state == DesktopSession::Interrupted)
            tryAutoConnect();
        if (desktop_->internet() && state == DesktopSession::Waiting && !desktop_->recovering())
            showInternetWaiting(this, *desktop_);
        if (state == DesktopSession::Viewing && !desktop_->internet()) {
            retryDelayMs_ = 0;
            rememberTarget(desktop_->peerKey(), desktop_->interactive());
        }
        updateActions();
        updateOffer();
        emit sessionsChanged();
    });
    connect(qApp, &QCoreApplication::aboutToQuit, this, [this] { stopExtraViewers(); });
    watchDesktopPower(this, [this](bool awake) {
        asleep_ = !awake;
        autoDial_.stop();
        const auto sleepReason = tr("电脑已休眠，本次桌面授权已结束。");
        desktop_->interrupt(sleepReason);
        stopExtraViewers(sleepReason, true);
        if (awake) {
            probe_.refresh();
            discovery_.restart();
            tryAutoConnect();
        }
    });
    refreshTheme();
    refreshList();
    updateLocalEndpoints();
    updateOffer();
}

DevicesPanel::~DevicesPanel()
{
    // 先销毁共享菜单动作的附加主控会话，再由 Qt 析构主 DesktopControls 及其 QAction。
    const auto oldSlots = std::exchange(extraViewers_, {});
    for (const auto &slot : oldSlots) {
        if (slot.session)
            slot.session->stop();
        delete slot.controls.data();
        delete slot.session.data();
    }
}

QList<DesktopSession *> DevicesPanel::activeViewerSessions() const
{
    QList<DesktopSession *> result;
    const auto collect = [&result](DesktopSession *s) {
        if (!s)
            return;
        const auto st = s->state();
        if (st == DesktopSession::Connecting || st == DesktopSession::Waiting ||
            st == DesktopSession::Viewing || st == DesktopSession::Interrupted)
            result.append(s);
    };
    collect(desktop_);
    for (const auto &slot : extraViewers_)
        collect(slot.session.data());
    return result;
}

bool DevicesPanel::allSessionsIdle() const
{
    if (!desktop_->canInstallUpdate())
        return false;
    for (const auto &slot : extraViewers_) {
        if (slot.session && !slot.session->canInstallUpdate())
            return false;
    }
    return true;
}

DesktopSession *DevicesPanel::sessionForPeer(const QByteArray &key) const
{
    if (key.isEmpty())
        return nullptr;
    const auto matchesOutbound = [&key](DesktopSession *s) {
        if (!s || s->peerKey() != key)
            return false;
        const auto st = s->state();
        return st == DesktopSession::Connecting || st == DesktopSession::Waiting ||
               st == DesktopSession::Viewing || st == DesktopSession::Interrupted;
    };
    if (matchesOutbound(desktop_))
        return desktop_;
    for (const auto &slot : extraViewers_) {
        if (matchesOutbound(slot.session.data()))
            return slot.session.data();
    }
    return nullptr;
}

DesktopControls *DevicesPanel::controlsForSession(const DesktopSession *session) const
{
    if (!session)
        return nullptr;
    if (session == desktop_)
        return controls_;
    for (const auto &slot : extraViewers_) {
        if (slot.session.data() == session)
            return slot.controls.data();
    }
    return nullptr;
}

DesktopSession *DevicesPanel::acquireOutboundSession()
{
    if (desktop_->state() == DesktopSession::Idle)
        return desktop_;
    auto *session = new DesktopSession(probe_, store_, allowRemoteInput, this, localVideoCapabilities, localOS(), false);
#ifdef Q_OS_WIN
    if (macKeysAction_)
        session->setAutoMacKeys(macKeysAction_->isChecked());
#endif
    auto *controls = new DesktopControls(*session, discovery_, controls_->sharedActions(), this);
    controls->setAccessPasswordPrompt(
        [this](const QByteArray &peerKey, const QString &peerName, const QString &mode,
               bool retryAfterError, QWidget *) {
            return promptAccountAccessPassword(peerKey, peerName, mode, retryAfterError, this);
        });
    sessionsLayout_->addWidget(controls);
    extraViewers_.append(ViewerSlot{session, controls});
    internet_->watchSession(*session);
    connect(session, &DesktopSession::peerBusy, this, &DevicesPanel::promptForceTakeover);
    connect(session, &DesktopSession::preempted, this, &DevicesPanel::showPreempted);
    connect(session, &DesktopSession::notice, this, &DevicesPanel::showStatus);
    connect(session, &DesktopSession::localUnreachable, this,
            [this, guard = QPointer<DesktopSession>(session)](const QByteArray &key, bool control, bool force) {
                if (!guard || asleep_ || !canStartConnection())
                    return;
                if (!internet_->dial(*guard, key, control, false, force)) {
                    if (guard->state() == DesktopSession::Idle)
                        cleanupExtraViewer(guard.data());
                }
            });
    connect(session, &DesktopSession::changed, this, [this, guard = QPointer<DesktopSession>(session)] {
        if (!guard)
            return;
        const auto state = guard->state();
        if (state == DesktopSession::Connecting)
            showStatus({});
        if (guard->internet() && state == DesktopSession::Waiting && !guard->recovering())
            showInternetWaiting(this, *guard);
        if (state == DesktopSession::Viewing && !guard->internet())
            rememberTarget(guard->peerKey(), guard->interactive());
        if (state == DesktopSession::Idle) {
            // 延后到当前事件循环结束后再回收，确保 internetEnded、notice 与 localUnreachable 回退先完成。
            QTimer::singleShot(0, this, [this, guard] {
                if (guard && guard->state() == DesktopSession::Idle)
                    cleanupExtraViewer(guard.data());
            });
        }
        updateActions();
        emit sessionsChanged();
    });
    emit sessionsChanged();
    return session;
}

void DevicesPanel::cleanupExtraViewer(DesktopSession *session)
{
    if (!session || session == desktop_)
        return;
    for (int i = 0; i < extraViewers_.size(); ++i) {
        if (extraViewers_[i].session.data() != session)
            continue;
        const auto slot = extraViewers_.takeAt(i);
        if (slot.controls) {
            sessionsLayout_->removeWidget(slot.controls);
            slot.controls->hide();
            slot.controls->deleteLater();
        }
        if (slot.session) {
            slot.session->disconnect(this);
            slot.session->deleteLater();
        }
        updateActions();
        emit sessionsChanged();
        return;
    }
}

void DevicesPanel::stopExtraViewers(const QString &reason, bool interrupt)
{
    const auto snapshot = extraViewers_;
    for (const auto &slot : snapshot) {
        if (!slot.session)
            continue;
        if (interrupt)
            slot.session->interrupt(reason);
        else
            slot.session->stop(reason);
    }
}

void DevicesPanel::changeEvent(QEvent *event)
{
    QWidget::changeEvent(event);
    if (darkTheme_.has_value() &&
        (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange))
        refreshTheme();
}

void DevicesPanel::paintEvent(QPaintEvent *)
{
    QPainter(this).fillRect(rect(), QColor(uiTheme(darkPalette(palette())).window));
}

void DevicesPanel::refreshTheme()
{
    // 保留面板继承的原生调色板作为换肤依据，避免已着色的子控件把旧主题带到下一次切换。
    const bool dark = darkPalette(palette());
    if (darkTheme_ == dark)
        return;
    darkTheme_ = dark;
    const auto &c = uiTheme(dark);
    auto colors = palette();
    colors.setColor(QPalette::Window, QColor(c.window));
    colors.setColor(QPalette::WindowText, QColor(c.text));
    colors.setColor(QPalette::Text, QColor(c.text));
    colors.setColor(QPalette::Base, QColor(c.surface));
    colors.setColor(QPalette::Highlight, QColor(c.primary));
    list_->setPalette(colors);
    for (auto *label : {empty_, issue_, status_, localCode_, pairCodeDetails_})
        label->setPalette(colors);
    divider_->setStyleSheet(QStringLiteral("background:%1; border:none;").arg(c.divider));
    auto panelStyle = UnifiedDialog::themeStyleSheet(dark) + QStringLiteral(R"(
        QFrame#pairCodeCard { background: %1; border: 1px solid %2; border-radius: 10px; }
        QProgressBar#pairCountdownBar { background: %3; border: none; border-radius: 3px; }
        QProgressBar#pairCountdownBar::chunk { background: %4; border-radius: 3px; }
        QCheckBox[dialogCheck="true"] { color: %5; }
        QCheckBox[dialogCheck="true"]:disabled { color: %6; }
        QPushButton[dialogButton][toolbarCompact="true"] { padding: 0 9px; }
        QPushButton#pairMenuButton::menu-indicator { image: none; width: 0px; }
    )").arg(c.surface, c.border, c.divider, c.accent, c.text, c.disabled);
    setStyleSheet(panelStyle);
    const auto menuStyle = QStringLiteral(R"(
        QMenu { background: %1; color: %2; border: 1px solid %3; border-radius: 8px; padding: 4px; }
        QMenu::item { padding: 6px 18px 6px 10px; border-radius: 5px; }
        QMenu::item:selected { background: %4; }
        QMenu::item:disabled { color: %5; }
        QMenu::separator { height: 1px; background: %6; margin: 4px 6px; }
    )").arg(c.surface, c.text, c.border, c.ghostHover, c.disabled, c.divider);
    for (auto *menu : findChildren<QMenu *>(QString(), Qt::FindDirectChildrenOnly)) {
        if (menu == settingsMenu_)
            continue;
        menu->setStyleSheet(menuStyle);
    }
    if (pairMenu_)
        pairMenu_->setStyleSheet(menuStyle);
    update();
}

void DevicesPanel::updateHeaderLayout()
{
    if (!headerLayout_)
        return;
    const int panelWidth = width();
    const bool compact = panelWidth < 460;
    const bool narrow = panelWidth < 520;
    if (compact) {
        headerLayout_->setContentsMargins(6, 4, 6, 4);
        headerLayout_->setSpacing(3);
    } else if (narrow) {
        headerLayout_->setContentsMargins(8, 4, 8, 4);
        headerLayout_->setSpacing(4);
    } else {
        headerLayout_->setContentsMargins(12, 6, 12, 6);
        headerLayout_->setSpacing(8);
    }
    if (sourceBadge_)
        sourceBadge_->setVisible(!narrow);
    if (auto *title = findChild<QLabel *>("panelTitle")) {
        const int pixelSize = panelWidth < 450 ? 13 : 14;
        auto font = title->font();
        if (font.pixelSize() != pixelSize) {
            font.setPixelSize(pixelSize);
            title->setFont(font);
            headerLayout_->invalidate();
        }
    }
}

void DevicesPanel::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    updateHeaderLayout();
}

void DevicesPanel::openSettingsCenter(SettingsSection section)
{
    if (!settingsDialog_) {
        settingsDialog_ = new SettingsDialog(*this);
        settingsDialog_->setObjectName("settingsCenterDialog");
    }
    settingsDialog_->selectSection(section);
    settingsDialog_->show();
    settingsDialog_->raise();
    settingsDialog_->activateWindow();
}

void DevicesPanel::openDiagnosticsWindow()
{
    showDiagnostics(probe_, this);
}

void DevicesPanel::updateLocalEndpoints()
{
    const QSignalBlocker block(localEndpoints_);
    localEndpoints_->clear();
    int tunnel = -1;
    for (const auto &ep : probe_.endpoints()) {
        const auto address = formatEndpoint({ep.link.address, ep.port});
        if (tunnel < 0 && ep.link.medium == LanMedium::Tunnel)
            tunnel = localEndpoints_->count();
        localEndpoints_->addItem(tr("%1  (%2)").arg(address, ep.link.interfaceName), address);
    }
    const int chosen = localEndpoints_->findText(localEndpointSelection_);
    const bool available = localEndpoints_->count() > 0;
    if (chosen >= 0) {
        localEndpoints_->setCurrentIndex(chosen);
    } else {
        localEndpointSelection_.clear();
        if (available)
            localEndpoints_->setCurrentIndex(probe_.scope() == NetworkScope::PrivateRouted && tunnel >= 0 ? tunnel : 0);
    }
    localEndpoints_->setEnabled(available);
    copyEndpoint_->setEnabled(available);
}

void DevicesPanel::openManualPairDialog()
{
    if (manualPairDialog_) {
        manualPairDialog_->showNormal();
        manualPairDialog_->raise();
        manualPairDialog_->activateWindow();
        return;
    }
    const auto title = tr("按地址配对");
    auto *dialog = new UnifiedDialog(this, UnifiedDialog::Width::Standard, title);
    manualPairDialog_ = dialog;
    dialog->setObjectName("manualPairDialog");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setHeader(UnifiedDialog::Icon::None, title, tr("输入对方的连接地址和配对码。"));
    auto *form = dialog->addCard();
    auto *surface = form->parentWidget();
    const auto addField = [form, surface](const QString &name, QLineEdit *input) {
        auto *field = new QVBoxLayout;
        field->setSpacing(4);
        auto *label = UnifiedDialog::makeLabel(surface, name);
        label->setBuddy(input);
        field->addWidget(label);
        field->addWidget(input);
        form->addLayout(field);
    };
    auto *address = UnifiedDialog::makeInput(surface);
    address->setObjectName("manualAddressInput");
    address->setPlaceholderText(tr("例如 10.126.126.2 或 10.126.126.2:52183"));
    addField(tr("地址"), address);
    auto *code = UnifiedDialog::makeInput(surface);
    code->setObjectName("manualCodeInput");
    code->setPlaceholderText(tr("对方的 8 位配对码"));
    UnifiedDialog::setMonospaceFont(*code);
    addField(tr("配对码"), code);
    auto *privateRouted = UnifiedDialog::makeCheckBox(surface, tr("允许跨网段和虚拟组网连接"));
    privateRouted->setObjectName("manualPrivateRoutedCheck");
    privateRouted->setChecked(probe_.scope() == NetworkScope::PrivateRouted);
    form->addWidget(privateRouted);
    auto *hint = UnifiedDialog::makeLabel(surface, {}, TextRole::Secondary);
    hint->setObjectName("manualPairHint");
    hint->setWordWrap(true);
    hint->setAlignment(Qt::AlignLeading | Qt::AlignTop);
    hint->setMinimumHeight(34);
    form->addWidget(hint);
    auto *close = dialog->addFooterButton(tr("关闭"), ButtonRole::Secondary);
    auto *confirm = dialog->addFooterButton(tr("配对"), ButtonRole::Primary);
    confirm->setObjectName("manualPairConfirm");

    const auto update = [this, address, code, hint, confirm](bool resetHint) {
        const auto input = address->text().trimmed();
        const auto endpoint = parseEndpoint(input);
        const auto scope = probe_.scope();
        const bool reachable = endpoint && selectOutboundLink(endpoint->address, probe_.links(), scope).has_value();
        if (resetHint) {
            QString message;
            if (!input.isEmpty() && !endpoint)
                message = tr("IP 地址或端口无效。");
            else if (endpoint && !reachable)
                message = scope == NetworkScope::DirectLinkOnly && isPrivateAddress(endpoint->address)
                              ? tr("该地址不在直连局域网内，请勾选上方「允许跨网段和虚拟组网连接」")
                              : tr("当前网络范围内找不到可到达该地址的接口，请检查 EasyTier 等虚拟网卡是否已连接");
            hint->setText(message);
        }
        const bool busy = pairing_.busy();
        address->setReadOnly(busy);
        code->setReadOnly(busy);
        confirm->setText(busy ? tr("取消配对") : tr("配对"));
        confirm->setEnabled(busy || (reachable && isPairCode(code->text())));
    };
    connect(address, &QLineEdit::textChanged, dialog, [update] { update(true); });
    connect(code, &QLineEdit::textChanged, dialog, [code, update](const QString &text) {
        normalizePairCode(*code, text);
        update(true);
    });
    connect(privateRouted, &QCheckBox::toggled, dialog, [this](bool enabled) {
        probe_.setScope(enabled ? NetworkScope::PrivateRouted : NetworkScope::DirectLinkOnly);
    });
    connect(&probe_, &LanProbe::scopeChanged, dialog, [privateRouted, update](NetworkScope scope) {
        const QSignalBlocker block(privateRouted);
        privateRouted->setChecked(scope == NetworkScope::PrivateRouted);
        update(true);
    });
    connect(&probe_, &LanProbe::networkRefreshed, dialog,
            [update, previous = probe_.links()](const QList<LanAddress> &links) mutable {
        if (links == previous)
            return;
        previous = links;
        update(true);
    });
    connect(&pairing_, &Pairing::stateChanged, dialog, [update] { update(false); });
    connect(&pairing_, &Pairing::notice, dialog, [dialog, hint](const QString &message) {
        if (dialog->isVisible())
            hint->setText(message);
    });
    connect(confirm, &QPushButton::clicked, dialog, [this, address, code, hint] {
        if (pairing_.busy()) {
            pairing_.cancelPair();
        } else if (const auto endpoint = parseEndpoint(address->text())) {
            pendingPeer_.clear();
            hint->setText(tr("正在验证设备身份…"));
            pairing_.pairEndpoint(*endpoint, code->text());
        }
    });
    connect(close, &QPushButton::clicked, dialog, &QDialog::reject);
    update(true);
    address->setFocus();
    dialog->show();
}

void DevicesPanel::openEditEndpointDialog()
{
    const auto key = selectedKey();
    if (!store_.peers().persisted().contains(key))
        return;
    const auto title = tr("设置连接地址");
    auto *dialog = new UnifiedDialog(this, UnifiedDialog::Width::Compact, title);
    dialog->setObjectName("editEndpointDialog");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setHeader(UnifiedDialog::Icon::None, title, tr("为已配对设备指定固定 IP 或端口，留空则清除"));
    auto *form = dialog->addCard();
    auto *surface = form->parentWidget();
    auto *input = UnifiedDialog::makeInput(surface);
    input->setObjectName("editEndpointInput");
    input->setAccessibleName(tr("连接地址"));
    input->setPlaceholderText(tr("输入 IP 地址或 IP:端口，留空则清除"));
    if (const auto saved = store_.savedEndpoint(key))
        input->setText(formatEndpoint(*saved));
    auto *label = UnifiedDialog::makeLabel(surface, tr("连接地址"));
    label->setBuddy(input);
    form->addWidget(label);
    form->addWidget(input);
    auto *hint = UnifiedDialog::makeLabel(surface, {}, TextRole::Secondary);
    hint->setWordWrap(true);
    hint->setAlignment(Qt::AlignLeading | Qt::AlignTop);
    hint->setMinimumHeight(18);
    form->addWidget(hint);
    auto *cancel = dialog->addFooterButton(tr("取消"), ButtonRole::Secondary);
    auto *save = dialog->addFooterButton(tr("保存"), ButtonRole::Primary);
    save->setObjectName("saveEndpointButton");

    const auto validEndpoint = [this, input]() -> std::optional<Endpoint> {
        const auto endpoint = parseEndpoint(input->text());
        if (endpoint && (isPrivateAddress(endpoint->address) ||
                         selectOutboundLink(endpoint->address, probe_.links(), probe_.scope())))
            return endpoint;
        return {};
    };
    const auto update = [input, hint, save, validEndpoint] {
        const bool valid = input->text().trimmed().isEmpty() || validEndpoint().has_value();
        save->setEnabled(valid);
        hint->setText(valid ? QString{} : tr("请输入有效的私有或局域网 IP 地址及端口。"));
    };
    connect(input, &QLineEdit::textChanged, dialog, update);
    connect(&probe_, &LanProbe::networkRefreshed, dialog, update);
    connect(save, &QPushButton::clicked, dialog, [this, key, dialog, input, validEndpoint] {
        const auto endpoint = validEndpoint();
        if (!endpoint && !input->text().trimmed().isEmpty())
            return;
        if (!store_.peers().persisted().contains(key)) {
            dialog->reject();
            return;
        }
        store_.saveEndpoint(key, endpoint);
        dialog->accept();
        refreshList();
        if (auto *s = sessionForPeer(key); s && s->state() == DesktopSession::Interrupted)
            probe_.refresh();
    });
    connect(cancel, &QPushButton::clicked, dialog, &QDialog::reject);
    update();
    input->setFocus();
    input->selectAll();
    dialog->open();
}

void DevicesPanel::showStatus(const QString &message)
{
    status_->setText(message);
    status_->setVisible(!message.isEmpty());
}

QByteArray DevicesPanel::selectedKey() const
{
    return list_->currentItem() ? list_->currentItem()->data(Qt::UserRole).toByteArray() : QByteArray{};
}

std::optional<Endpoint> DevicesPanel::reachableEndpoint(const QByteArray &key) const
{
    const auto endpoint = store_.savedEndpoint(key);
    if (endpoint && selectOutboundLink(endpoint->address, probe_.links(), probe_.scope()))
        return endpoint;
    return {};
}

void DevicesPanel::refreshList()
{
    const auto &online = discovery_.devicesByKey();
    const auto &persisted = store_.peers().persisted();
    if (recent_.removeIf([&persisted, this](const QString &record) {
            if (record.size() != 65 || (record[0] != u'c' && record[0] != u'v'))
                return true;
            const auto key = QByteArray::fromHex(record.mid(1).toLatin1());
            return !persisted.contains(key) && !internet_->isAccountPeer(key);
        }))
        QSettings().setValue(recentSetting_, recent_);

    const auto modeBadge = [](AccessMode mode) {
        switch (mode) {
        case AccessMode::FixedPassword: return DevicesPanel::tr("安全密码");
        case AccessMode::OneTimePassword: return DevicesPanel::tr("动态密码");
        case AccessMode::Direct:
        default: return DevicesPanel::tr("免密码");
        }
    };
    const auto relativeTime = [](qint64 timestamp) {
        if (timestamp <= 0)
            return QString{};
        const qint64 delta = qMax<qint64>(0, QDateTime::currentSecsSinceEpoch() - timestamp);
        if (delta < 60)
            return DevicesPanel::tr("刚刚");
        if (delta < 3600)
            return DevicesPanel::tr("%1 分钟前").arg(delta / 60);
        if (delta < 86400)
            return DevicesPanel::tr("%1 小时前").arg(delta / 3600);
        return DevicesPanel::tr("%1 天前").arg(delta / 86400);
    };

    enum class Group { PairedOnline, ManualAddress, Unpaired, Offline };
    struct Row {
        QByteArray key;
        QString name, status;
        Group group;
        qsizetype recency;
        std::optional<Endpoint> endpoint;
        bool localOnline = false, localPaired = false;
        bool account = false, accountOnline = false, accountReceiving = true;
        AccountDevice device;
        bool osKnown = false;
        DesktopOS os = DesktopOS::macOS;
        bool online = false, manual = false;
        QString accountBadge, accessBadge;
    };
    QHash<QByteArray, Row> merged;
    const auto rankFor = [this](const QByteArray &key) -> qsizetype {
        const auto hex = key.toHex();
        const auto controlRank = recent_.indexOf(QStringLiteral("c") + hex);
        const auto viewRank = recent_.indexOf(QStringLiteral("v") + hex);
        if (controlRank >= 0 && viewRank >= 0)
            return qMin(controlRank, viewRank);
        if (controlRank >= 0)
            return controlRank;
        return viewRank >= 0 ? viewRank : 5;
    };
    const auto ensure = [&](const QByteArray &key) -> Row & {
        auto it = merged.find(key);
        if (it == merged.end()) {
            Row row;
            row.key = key;
            row.group = Group::Offline;
            row.recency = rankFor(key);
            it = merged.insert(key, row);
        }
        return *it;
    };

    // 1. 局域网发现：未登录账号时完全沿用原有展示与配对逻辑。
    for (const auto &peer : online) {
        auto &row = ensure(peer.key);
        row.localOnline = true;
        row.osKnown = true;
        row.os = peer.os;
        const auto saved = persisted.constFind(peer.key);
        row.localPaired = saved != persisted.cend();
        row.name = row.localPaired ? *saved : peer.name;
        if (const auto device = internet_->accountDevice(peer.key)) {
            row.account = true;
            row.device = *device;
            row.accountOnline = device->online;
            row.accountReceiving = device->receiving;
            if (!row.localPaired && !device->name.isEmpty())
                row.name = device->name;
            else if (row.name.isEmpty())
                row.name = device->name;
        }
        row.online = true;
    }

    // 2. 本地已配对记录（含旧公网绑定与手动地址设备）。
    for (auto it = persisted.cbegin(); it != persisted.cend(); ++it) {
        auto &row = ensure(it.key());
        row.localPaired = true;
        row.name = it.value();
        if (const auto device = internet_->accountDevice(it.key())) {
            row.account = true;
            row.device = *device;
            row.accountOnline = device->online;
            row.accountReceiving = device->receiving;
            if (!row.localOnline) {
                row.osKnown = true;
                row.os = device->os;
            }
        }
    }

    // 3. 同账号绑定设备：防御性排除本机公钥，按 32 字节公钥与上述来源去重。
    const auto localKey = store_.publicKey();
    for (const auto &device : internet_->accountDevices()) {
        // Android 与 iOS 移动设备仅作为主控端，不展示在可控制电脑列表中。
        if (isMobileControllerOS(device.os))
            continue;
        if (device.key.size() != 32 || device.key.isEmpty() || device.key == localKey || device.self)
            continue;
        auto &row = ensure(device.key);
        row.account = true;
        row.device = device;
        row.accountOnline = device.online;
        row.accountReceiving = device.receiving;
        if (row.name.isEmpty())
            row.name = device.name;
        if (!row.localOnline) {
            row.osKnown = true;
            row.os = device.os;
        }
    }

    // 汇总每台设备的最终状态、分组与徽标。
    const auto links = probe_.links();
    for (auto &row : merged) {
        if (row.name.isEmpty())
            row.name = fingerprint(row.key);
        if (row.localOnline) {
            if (row.account) {
                row.status = tr("局域网");
                row.group = Group::PairedOnline;
                row.accountBadge = tr("账号同机");
                row.accessBadge = modeBadge(row.device.accessMode);
            } else {
                row.status = row.localPaired ? tr("已配对") : tr("待配对");
                row.group = row.localPaired ? Group::PairedOnline : Group::Unpaired;
                row.accessBadge = row.localPaired && store_.allowsDirectAccess(row.key) ? tr("免确认") : QString{};
            }
            row.online = true;
            row.manual = false;
            continue;
        }
        if (row.account && row.accountOnline) {
            row.status = row.accountReceiving ? tr("远程在线") : tr("仅主控");
            row.group = Group::PairedOnline;
            row.online = true;
            row.manual = false;
            row.accessBadge = modeBadge(row.device.accessMode);
            continue;
        }
        const auto saved = store_.savedEndpoint(row.key);
        const bool reachable = saved && selectOutboundLink(saved->address, links, probe_.scope());
        const bool legacyWan = internet_->available(row.key);
        row.endpoint = saved;
        row.accessBadge = row.account ? modeBadge(row.device.accessMode)
                                      : (row.localPaired && store_.allowsDirectAccess(row.key) ? tr("免确认") : QString{});
        if (reachable) {
            row.status = tr("手动地址");
            row.group = Group::ManualAddress;
            row.online = true;
            row.manual = true;
            continue;
        }
        if (legacyWan) {
            row.status = tr("公网可用");
            row.group = Group::PairedOnline;
            row.online = true;
            row.manual = false;
            continue;
        }
        row.group = Group::Offline;
        row.online = false;
        row.manual = false;
        if (row.account) {
            const auto relative = relativeTime(row.device.lastSeen);
            row.status = relative.isEmpty() ? tr("离线") : tr("离线 · %1").arg(relative);
        } else {
            row.status = tr("离线");
        }
    }

    QList<Row> rows = merged.values();
    std::sort(rows.begin(), rows.end(), [](const Row &a, const Row &b) {
        if (a.group != b.group)
            return a.group < b.group;
        if (a.recency != b.recency)
            return a.recency < b.recency;
        const int order = QString::localeAwareCompare(a.name, b.name);
        return order ? order < 0 : a.key < b.key;
    });
    QHash<QString, int> names;
    for (const auto &row : rows)
        ++names[row.name];

    const auto previous = selectedKey();
    const bool wasEmpty = list_->count() == 0;
    const auto scroll = list_->verticalScrollBar()->value();
    QSignalBlocker block(list_);
    QHash<QByteArray, QListWidgetItem *> items;
    QSet<QByteArray> rowKeys;
    for (const auto &row : rows)
        rowKeys.insert(row.key);
    for (int i = list_->count() - 1; i >= 0; --i) {
        auto *item = list_->item(i);
        const auto key = item->data(Qt::UserRole).toByteArray();
        if (!rowKeys.contains(key))
            delete list_->takeItem(i);
        else
            items.insert(key, item);
    }
    for (int i = 0; i < rows.size(); ++i) {
        const auto &row = rows[i];
        auto *item = items.value(row.key);
        if (!item) {
            item = new QListWidgetItem;
            item->setData(Qt::UserRole, row.key);
            list_->insertItem(i, item);
        } else if (list_->item(i) != item) {
            list_->insertItem(i, list_->takeItem(list_->row(item)));
        }
        const auto name = names.value(row.name) > 1 ? tr("%1 · %2").arg(row.name, fingerprint(row.key)) : row.name;
        item->setData(osRole, static_cast<int>(row.osKnown ? row.os : DesktopOS::macOS));
        auto tooltip = fingerprint(row.key);
        if (row.endpoint)
            tooltip += u'\n' + formatEndpoint(*row.endpoint);
        item->setToolTip(tooltip);
        item->setText(name);
        item->setData(statusRole, row.status);
        item->setData(onlineRole, row.online);
        item->setData(manualAddressRole, row.manual);
        item->setData(accessBadgeRole, row.accessBadge);
        item->setData(accountBadgeRole, row.accountBadge);
        item->setData(pairedRole, row.localPaired || row.account);
        auto accessible = name;
        if (row.osKnown)
            accessible += QStringLiteral(" · ") + osName(row.os);
        accessible += QStringLiteral(" · ") + row.status;
        if (!row.accountBadge.isEmpty())
            accessible += QStringLiteral(" · ") + row.accountBadge;
        if (!row.accessBadge.isEmpty())
            accessible += QStringLiteral(" · ") + row.accessBadge;
        item->setData(Qt::AccessibleTextRole, accessible);
    }
    if (!previous.isEmpty())
        list_->setCurrentItem(items.value(previous));
    else if (wasEmpty && list_->count())
        list_->setCurrentRow(0);
    list_->verticalScrollBar()->setValue(scroll);
    list_->setVisible(!rows.isEmpty());
    empty_->setVisible(rows.isEmpty());
    updateActions();
    tryAutoConnect();
}

void DevicesPanel::updateActions()
{
    const auto key = selectedKey();
    if (key != actionKey_) {
        actionKey_ = key;
        repairKey_.clear();
        QSignalBlocker block(code_);
        code_->clear();
    }
    const auto &online = discovery_.devicesByKey();
    const auto peer = online.constFind(key);
    const bool present = peer != online.cend();
    const auto &persisted = store_.peers().persisted();
    const bool localPaired = persisted.contains(key);
    const bool accountPeer = internet_->isAccountPeer(key);
    const bool trusted = localPaired || accountPeer;
    const auto accountDev = internet_->accountDevice(key);
    const bool accountOnline = accountPeer && accountDev && accountDev->online;
    const bool accountConnectable = accountPeer && accountDev && accountDev->online && accountDev->receiving &&
                                    !accountDev->self;
    const bool manual = !present && list_->currentIndex().data(manualAddressRole).toBool();
    const bool reachable = present || manual;
    const bool repairing = localPaired && reachable && key == repairKey_;
    const bool pairable = reachable && (!trusted || repairing);
    const bool busy = pairing_.busy();
    const bool wan = internet_->available(key);
    bool canView = false, canControl = false;
    if (trusted) {
        if (present) {
            canView = peer->canRequestDesktop(false);
            canControl = canView && peer->canRequestDesktop(true);
        } else if (accountOnline && accountDev && !accountDev->receiving) {
            // 对端关闭「允许同账号控制本机」时仅保留主控能力，本端连接入口置灰。
            canView = false;
            canControl = false;
        } else {
            canView = manual || wan || accountConnectable;
            canControl = canView;
        }
    }
    const bool idle = desktop_->state() == DesktopSession::Idle;
    const bool ready = canStartConnection();
    for (int row = 0; row < list_->count(); ++row) {
        auto *item = list_->item(row);
        const auto target = item->data(Qt::UserRole).toByteArray();
        const auto device = online.constFind(target);
        const bool found = device != online.cend();
        const auto targetAccount = internet_->accountDevice(target);
        const bool targetAccountPeer = internet_->isAccountPeer(target);
        const bool targetAccountOnline = targetAccountPeer && targetAccount && targetAccount->online;
        const bool targetAccountConnectable = targetAccountPeer && targetAccount && targetAccount->online &&
                                              targetAccount->receiving && !targetAccount->self;
        const bool targetManual = item->data(manualAddressRole).toBool();
        const bool targetWan = internet_->available(target);
        const bool targetTrusted = persisted.contains(target) || targetAccountPeer;
        bool canV = false, canC = false;
        if (target != repairKey_ && targetTrusted && item->data(pairedRole).toBool()) {
            if (found) {
                canV = device->canRequestDesktop(false);
                canC = canV && device->canRequestDesktop(true);
            } else if (targetAccountOnline && targetAccount && !targetAccount->receiving) {
                canV = canC = false;
            } else {
                canV = targetManual || targetWan || targetAccountConnectable;
                canC = canV;
            }
        }
        const auto *targetSession = sessionForPeer(target);
        const bool targetInFlight = targetSession && (targetSession->state() == DesktopSession::Connecting ||
                                                      targetSession->state() == DesktopSession::Waiting);
        auto connection = DeviceConnection::Unavailable;
        if (ready && canV && !targetInFlight) {
            const bool preferControl = canC && !recent_.contains(QStringLiteral("v") + target.toHex());
            connection = preferControl ? DeviceConnection::Control : DeviceConnection::View;
        }
        const bool targetPairable = (found && !targetTrusted) || target == repairKey_;
        item->setData(canViewRole, canV && !targetInFlight);
        item->setData(canControlRole, canC && !targetInFlight);
        item->setData(pairableRole, targetPairable);
        item->setData(connectionRole, int(connection));
    }
    const auto *selectedSession = sessionForPeer(key);
    const bool selectedInFlight = selectedSession && (selectedSession->state() == DesktopSession::Connecting ||
                                                      selectedSession->state() == DesktopSession::Waiting);
    view_->setEnabled(ready && canView && !repairing && !selectedInFlight);
    control_->setEnabled(ready && canControl && !repairing && !selectedInFlight);
    repair_->setVisible(localPaired && reachable);
    repair_->setEnabled(localPaired && reachable && !busy);
    repair_->setText(repairing ? tr("取消重新配对") : tr("重新配对…"));
    editEndpoint_->setEnabled(localPaired);
    forget_->setEnabled(localPaired && !busy);
    directAccess_->setText(internet_->enabled() ? tr("允许此设备在局域网内免确认查看和控制本机")
                                                : tr("允许此设备免确认查看和控制本机"));
    directAccess_->setChecked(store_.allowsDirectAccess(key));
    const bool beingControlled = desktop_->state() == DesktopSession::Sharing && desktop_->interactive();
    directAccess_->setEnabled(localPaired && !busy && (!beingControlled || directAccess_->isChecked()));
    code_->setVisible(pairable && !busy);
    pair_->setVisible(pairable || busy);
    pair_->setText(busy ? tr("取消配对") : autoConnect_->isChecked() ? tr("配对并连接") : tr("配对"));
    pair_->setEnabled(busy || (pairable && isPairCode(code_->text())));
    auto hint = discovery_.issue();
    const auto saved = !present && !reachable ? store_.savedEndpoint(key) : std::nullopt;
    if (!present && accountOnline) {
        if (accountDev && !accountDev->receiving)
            hint = tr("对方已关闭「允许同账号控制本机」，当前仅主控。");
        else
            hint.clear();
    } else if (wan && !reachable)
        hint.clear();
    else if (saved) {
        const auto address = formatEndpoint(*saved);
        hint = probe_.scope() == NetworkScope::DirectLinkOnly && isPrivateAddress(saved->address)
                   ? tr("已保存地址 %1，请在「设置」中开启「允许跨网段和虚拟组网连接」后连接。").arg(address)
                   : tr("已保存地址 %1 当前不可达，请检查对应虚拟网卡或网络连接。").arg(address);
    } else if (hint.isEmpty() && trusted && !repairing && idle && !busy) {
        if (!reachable)
            hint = key == pendingPeer_ ? tr("正在等待设备上线，上线后会自动连接。")
                                       : tr("设备已离线。请在对方电脑上打开 WWMM Remote。");
        else if (present && !canView)
            hint = tr("桌面协议不兼容。请将两端的 WWMM Remote 更新到同一最新版。");
        else if (present && peer->desktop == DesktopAccess::Unspecified)
            hint = tr("如果对方收不到连接请求，请确认对方已打开支持远程桌面的 WWMM Remote。");
    }
    issue_->setText(hint);
    issue_->setVisible(!hint.isEmpty());
    list_->viewport()->update();
}

void DevicesPanel::updateOffer()
{
    const auto code = pairing_.code();
    const int seconds = pairing_.secondsLeft();
    const bool active = !code.isEmpty() && seconds > 0;
    const auto label = active ? tr("取消配对码") : pairing_.preparing() ? tr("正在生成配对码…") : tr("生成本机配对码");
    offerAction_->setChecked(active);
    offerAction_->setToolTip(!active && !probe_.receiving() ? tr("在「设置」菜单中开启局域网发现") : label);
    const bool controlled = desktop_->state() == DesktopSession::Sharing && desktop_->interactive();
    offerAction_->setEnabled(active || (!store_.publicKey().isEmpty() && !pairing_.preparing() && probe_.receiving() &&
                                        !probe_.endpoints().isEmpty()));
    offerAction_->setToolTip(!active && !probe_.receiving() ? tr("在「设置」菜单中开启局域网发现") : label);
    if (pairMenuButton_)
        pairMenuButton_->setToolTip(!active && !probe_.receiving() ? tr("在设置中开启局域网发现后可生成本机配对码")
                                                                   : tr("生成本机配对码或按地址配对"));
    pairCodeCard_->setVisible(active);
    pairAccess_->setEnabled(!controlled);
    if (!active) {
        countdown_.stop();
        copyFeedback_.stop();
        endpointCopyFeedback_.stop();
        copyCode_->setText(tr("复制配对码"));
        copyEndpoint_->setText(tr("复制地址"));
        localCode_->clear();
        pairCodeDetails_->clear();
        pairCountdownBar_->setValue(0);
        return;
    }
    localCode_->setText(code);
    pairCodeDetails_->setText(tr("剩余 %1 秒 · 可尝试 %2 次").arg(seconds).arg(pairing_.attemptsLeft()));
    pairCountdownBar_->setValue(qMin(seconds, pairCodeLifetime));
    if (!countdown_.isActive())
        countdown_.start();
}

bool DevicesPanel::canStartConnection() const
{
    return !pairing_.busy() && !internet_->pairing();
}

void DevicesPanel::connectSelectedDevice(bool explicitRequest)
{
    // 展示本机配对码期间，忽略卡片双击和回车，仍允许通过电源按钮主动连接。
    if (!explicitRequest && (pairing_.preparing() || !pairing_.code().isEmpty()))
        return;
    const auto connection = DeviceConnection(list_->currentIndex().data(connectionRole).toInt());
    if (connection != DeviceConnection::Unavailable)
        requestDesktop(connection == DeviceConnection::Control);
}

void DevicesPanel::promptForceTakeover(const QByteArray &key, const QString &peerName, const QString &holder,
                                      bool control)
{
    pendingPeer_.clear();
    autoDial_.stop();
    if (findChild<UnifiedDialog *>("forceTakeoverDialog"))
        return;
    auto *dialog = new UnifiedDialog(this, UnifiedDialog::Width::Standard, tr("设备已被连接"));
    dialog->setObjectName("forceTakeoverDialog");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    const auto subtitle = holder.isEmpty() ? tr("「%1」当前已与其他设备保持连接").arg(peerName)
                                           : tr("「%1」当前正与「%2」保持连接").arg(peerName, holder);
    dialog->setHeader(UnifiedDialog::Icon::Warning, tr("目标设备已被连接"), subtitle, tr("占用中"));
    auto *body = UnifiedDialog::makeLabel(dialog,
        tr("若继续强制连接，将会立即断开对方当前的远程会话。对方会收到「已被其他设备强制接管」的提示，且不会自动重连。"));
    body->setWordWrap(true);
    dialog->addCard()->addWidget(body);
    auto *cancel = dialog->addFooterButton(tr("取消"), ButtonRole::Secondary);
    auto *confirm = dialog->addFooterButton(tr("强制连接"), ButtonRole::Danger);
    confirm->setObjectName("confirmForceTakeoverButton");
    connect(cancel, &QPushButton::clicked, dialog, &QDialog::reject);
    connect(confirm, &QPushButton::clicked, dialog, &QDialog::accept);
    // 弹窗期间列表可能刷新，确认只针对原设备。
    connect(dialog, &QDialog::accepted, this, [this, key, control] { requestDesktop(control, true, key); });
    dialog->open();
}

void DevicesPanel::showPreempted(const QString &message)
{
    pendingPeer_.clear();
    autoDial_.stop();
    showStatus(message);
    if (!isVisible() || findChild<UnifiedDialog *>("preemptedDialog"))
        return;
    auto *dialog = new UnifiedDialog(this, UnifiedDialog::Width::Compact, tr("连接已结束"));
    dialog->setObjectName("preemptedDialog");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setHeader(UnifiedDialog::Icon::Warning, tr("连接已被接管"), message);
    connect(dialog->addFooterButton(tr("知道了"), ButtonRole::Primary), &QPushButton::clicked, dialog, &QDialog::accept);
    dialog->open();
}

void DevicesPanel::requestDesktop(bool control, bool force, const QByteArray &explicitKey)
{
    const auto key = explicitKey.isEmpty() ? selectedKey() : explicitKey;
    const auto &persisted = store_.peers().persisted();
    const bool accountPeer = internet_->isAccountPeer(key);
    if (!canStartConnection() || key == repairKey_ || (!persisted.contains(key) && !accountPeer))
        return;
    if (auto *existing = sessionForPeer(key)) {
        const auto st = existing->state();
        if (st == DesktopSession::Connecting || st == DesktopSession::Waiting)
            return;
        if (st == DesktopSession::Viewing) {
            if (auto *ctrl = controlsForSession(existing))
                ctrl->focusViewer();
            return;
        }
        if (st == DesktopSession::Interrupted) {
            if (!force) {
                if (auto *ctrl = controlsForSession(existing); ctrl && ctrl->viewer()) {
                    ctrl->focusViewer();
                    return;
                }
            }
            existing->stop();
        }
    }
    pendingPeer_.clear();
    autoDial_.stop();
    const auto &online = discovery_.devicesByKey();
    const auto peer = online.constFind(key);
    const auto accountDev = internet_->accountDevice(key);
    const bool accountConnectable = accountPeer && accountDev && accountDev->online && accountDev->receiving &&
                                    !accountDev->self;
    const bool legacyWan = internet_->available(key);
    if (peer != online.cend()) {
        const auto target = *peer;
        auto *session = acquireOutboundSession();
        // 局域网与账号同机融合条目优先直连，超时后由 localUnreachable 回退公网拨号。
        session->view(target, control, legacyWan || accountPeer, force);
        if (session != desktop_ && session->state() == DesktopSession::Idle)
            cleanupExtraViewer(session);
    } else if (const auto saved = reachableEndpoint(key)) {
        auto *session = acquireOutboundSession();
        session->viewEndpoint(key, *saved, control, legacyWan || accountConnectable, force);
        if (session != desktop_ && session->state() == DesktopSession::Idle)
            cleanupExtraViewer(session);
    } else if (accountPeer && accountDev && accountDev->online && !accountDev->receiving) {
        showStatus(tr("对方已关闭「允许同账号控制本机」，当前仅主控。"));
    } else if (accountConnectable || legacyWan) {
        if (internet_->negotiating()) {
            showStatus(tr("正在建立另一个公网连接，请稍候片刻再试。"));
            return;
        }
        auto *session = acquireOutboundSession();
        if (!internet_->dial(*session, key, control, false, force)) {
            if (session != desktop_ && session->state() == DesktopSession::Idle)
                cleanupExtraViewer(session);
            showStatus(internet_->negotiating() ? tr("正在建立另一个公网连接，请稍候片刻再试。")
                                                : tr("设备暂不可用。"));
        }
    } else {
        showStatus(tr("设备已离线。请在对方电脑上打开 WWMM Remote。"));
    }
}

void DevicesPanel::openLastDevice()
{
    if (!autoConnect_->isChecked() || desktop_->state() != DesktopSession::Idle || recent_.isEmpty() ||
        !isVisible() || window()->isMinimized())
        return;
    const auto &record = recent_.first();
    pendingPeer_ = QByteArray::fromHex(record.mid(1).toLatin1());
    pendingControl_ = record.startsWith(u'c');
    retryDelayMs_ = 0;
    autoDial_.stop();
    tryAutoConnect();
    updateActions();
}

void DevicesPanel::rememberTarget(const QByteArray &key, bool control)
{
    const auto hex = QString::fromLatin1(key.toHex());
    const auto record = (control ? QStringLiteral("c") : QStringLiteral("v")) + hex;
    if (recent_.value(0) == record)
        return;
    recent_.removeIf([&hex](const QString &previous) { return previous.mid(1) == hex; });
    recent_.prepend(record);
    if (recent_.size() > 5)
        recent_.removeLast();
    QSettings().setValue(recentSetting_, recent_);
    if (!refresh_.isActive())
        refresh_.start(0);
}

void DevicesPanel::hideEvent(QHideEvent *event)
{
    pendingPeer_.clear();
    QWidget::hideEvent(event);
}

void DevicesPanel::tryAutoConnect(bool timerDue)
{
    const bool resuming = desktop_->state() == DesktopSession::Interrupted;
    if (desktop_->internet() || internet_->pairing() || !autoConnect_->isChecked() || asleep_ || (!resuming && desktop_->state() != DesktopSession::Idle))
        return;
    if (!resuming && (!isVisible() || window()->isMinimized() || pairing_.busy() || pairing_.preparing() ||
                      !pairing_.code().isEmpty())) {
        pendingPeer_.clear();
        return;
    }
    const auto key = resuming ? desktop_->peerKey() : pendingPeer_;
    if (key.isEmpty())
        return;
    const bool localPaired = store_.peers().persisted().contains(key);
    const bool accountPeer = internet_->isAccountPeer(key);
    if (!localPaired && !accountPeer) {
        pendingPeer_.clear();
        return;
    }
    const auto &online = discovery_.devicesByKey();
    const auto peer = online.constFind(key);
    const bool present = peer != online.cend();
    const auto accountDev = internet_->accountDevice(key);
    const bool accountConnectable = accountPeer && accountDev && accountDev->online && accountDev->receiving &&
                                    !accountDev->self;
    const auto saved = present ? std::nullopt : reachableEndpoint(key);
    // 会话中断后重连时保留原有控制模式。
    if (present ? !peer->canRequestDesktop(resuming && desktop_->interactive()) : (!saved && !accountConnectable)) {
        autoDial_.stop();
        return;
    }
    if (!timerDue) {
        // 错开两台已配对设备同时发起自动连接的时间。
        const int stagger = store_.publicKey() < key ? 0 : 350;
        if (!autoDial_.isActive())
            autoDial_.start((resuming ? qMax(900, retryDelayMs_) : retryDelayMs_) + stagger);
        return;
    }
    const bool control = resuming ? desktop_->interactive()
                                  : pendingControl_ && (!present || peer->canRequestDesktop(true));
    retryDelayMs_ = qBound(1000, retryDelayMs_ * 2, 15000);
    if (present) {
        const auto target = *peer;
        desktop_->view(target, control, internet_->available(key) || accountPeer);
    } else if (saved) {
        desktop_->viewEndpoint(key, *saved, control);
    } else if (accountConnectable) {
        if (!internet_->dial(key, control)) {
            autoDial_.stop();
            return;
        }
    }
}
} // namespace wwmm
