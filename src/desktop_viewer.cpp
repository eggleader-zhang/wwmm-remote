#include "desktop_viewer.h"
#include "cursor_shape.h"
#include "desktop_session.h"
#include "input_window.h"
#include "internet_access.h"
#include "internet_dialogs.h"
#include "transfer_bar.h"
#include "wwmm_theme.h"
#include <QAbstractButton>
#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QBuffer>
#include <QButtonGroup>
#include <QCheckBox>
#include <QCoreApplication>
#include <QCursor>
#include <QDragEnterEvent>
#include <QFontDatabase>
#include <QFrame>
#include <QGridLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QImage>
#include <QImageReader>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLocale>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPixmap>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QStringList>
#include <QStyle>
#include <QStyleHints>
#include <QStyleOptionButton>
#include <QTabBar>
#include <QTextLayout>
#include <QVBoxLayout>
#include <QWindow>
#include <QtMath>
#include <array>
#include <cstddef>
#include <functional>
#include <utility>

namespace wwmm {
namespace {
constexpr auto statsSetting = "viewer/showConnectionStats";
constexpr auto statsCornerSetting = "viewer/statsCorner";
constexpr auto fullscreenBallSetting = "viewer/fullscreenFloatingBall";
constexpr auto fullscreenBallPosXSetting = "viewer/fullscreenBallPosX";
constexpr auto fullscreenBallPosYSetting = "viewer/fullscreenBallPosY";
constexpr QSize defaultViewerSize(960, 600);
constexpr QKeyCombination previousDisplayKey(Qt::ControlModifier, Qt::Key_PageUp);
constexpr QKeyCombination nextDisplayKey(Qt::ControlModifier, Qt::Key_PageDown);
constexpr QKeyCombination toggleFullScreenKey(Qt::ControlModifier | Qt::ShiftModifier, Qt::Key_F);

bool usesCocoaFullScreen()
{
    return QGuiApplication::platformName() == QStringLiteral("cocoa");
}

int displayKeyStep(const QKeyEvent &event)
{
    return event.keyCombination() == previousDisplayKey ? -1 : event.keyCombination() == nextDisplayKey ? 1 : 0;
}

// 匹配本地全屏切换快捷键：macOS 为 Cmd+Shift+F，Windows 为 Ctrl+Shift+F。
bool isToggleFullScreenKey(const QKeyEvent &event)
{
    const auto mods =
        event.modifiers() & (Qt::ControlModifier | Qt::ShiftModifier | Qt::AltModifier | Qt::MetaModifier);
    return event.key() == toggleFullScreenKey.key() && mods == toggleFullScreenKey.keyboardModifiers();
}

struct RemoteShortcutInfo {
    QString title;
    QString shortcut;
};

// 根据远端操作系统生成快捷操作名称及对应的快捷键展示文案。
RemoteShortcutInfo remoteShortcutInfo(RemoteShortcut shortcut, DesktopOS target)
{
    const bool mac = target == DesktopOS::macOS;
    switch (shortcut) {
    case RemoteShortcut::SwitchApp:
        return {DesktopViewer::tr("切换应用"), mac ? QStringLiteral("⌘ Tab") : QStringLiteral("Alt + Tab")};
    case RemoteShortcut::LockScreen:
        return {DesktopViewer::tr("锁屏"), mac ? QStringLiteral("⌃⌘ Q") : QStringLiteral("Win + L")};
    case RemoteShortcut::Search:
        return {DesktopViewer::tr("远端搜索"), mac ? QStringLiteral("⌘ 空格") : QStringLiteral("Win + S")};
    case RemoteShortcut::Overview:
        return mac ? RemoteShortcutInfo{DesktopViewer::tr("调度中心"), QStringLiteral("⌃ ↑")}
                   : RemoteShortcutInfo{DesktopViewer::tr("任务视图"), QStringLiteral("Win + Tab")};
    case RemoteShortcut::ShowDesktop:
        return {DesktopViewer::tr("显示桌面"), mac ? QStringLiteral("F11") : QStringLiteral("Win + D")};
    }
    return {};
}

struct ViewerTheme {
    QString header, border, selected, text, secondary;
    QString button, hover, pressed, disabled;
    QString accent, switchTrack, switchThumb;
    QString shield, shieldFill, signalInactive, signalGood, signalFair, signalPoor;
    QString danger, dangerFill, dangerHover;
};

bool usesDarkTheme(const QPalette &palette)
{
    const auto scheme = QGuiApplication::styleHints()->colorScheme();
    return scheme == Qt::ColorScheme::Unknown ? qGray(palette.color(QPalette::Window).rgb()) < 128
                                             : scheme == Qt::ColorScheme::Dark;
}

const ViewerTheme &viewerTheme(bool dark)
{
    static const ViewerTheme light{
        lightUiTheme.window, lightUiTheme.divider, lightUiTheme.surface, lightUiTheme.text, lightUiTheme.secondary,
        lightUiTheme.button, lightUiTheme.hover, lightUiTheme.pressed, lightUiTheme.muted,
        lightUiTheme.accent, "#ABB6C6", "#FFFFFF",
        "#08765C", "#DCF5EE", "#BDC5D0", "#08785D", "#B87912", "#C34748",
        "#A62C43", "#FFE9ED", "#F7D8DD"};
    static const ViewerTheme darkColors{
        darkUiTheme.window, darkUiTheme.divider, darkUiTheme.button, "#EAF1FC", darkUiTheme.muted,
        "#26354B", darkUiTheme.hover, darkUiTheme.pressed, darkUiTheme.disabled,
        darkUiTheme.accent, "#505E71", "#EDF3FC",
        "#77E4C2", "#204441", "#566176", "#77E4C2", "#F0BD65", "#F78E91",
        "#FFB6C4", "#4A2637", "#59343E"};
    return dark ? darkColors : light;
}

enum class HeaderIcon { Display, Loading, Shield, Sliders, Signal, QuickActions, EnterFullScreen, ExitFullScreen };

QPixmap headerPixmap(HeaderIcon icon, const QColor &color, const QColor &fill, qreal scale, int bars = 0)
{
    const int pixels = qRound(16 * scale);
    QPixmap result(pixels, pixels);
    result.setDevicePixelRatio(scale);
    result.fill(Qt::transparent);
    QPainter p(&result);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(color, 1.35, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    switch (icon) {
    case HeaderIcon::Display:
        p.drawRoundedRect(QRectF(1.5, 2.5, 13, 8.5), 1.4, 1.4);
        p.drawLine(QLineF(8, 11, 8, 13.5));
        p.drawLine(QLineF(5, 13.5, 11, 13.5));
        break;
    case HeaderIcon::Loading:
        p.drawArc(QRectF(2.5, 2.5, 11, 11), 35 * 16, 285 * 16);
        p.drawLine(QLineF(8, 4.8, 8, 8));
        p.drawLine(QLineF(8, 8, 10.2, 9.4));
        break;
    case HeaderIcon::Shield: {
        QPainterPath shield;
        shield.moveTo(8, 1.5);
        shield.lineTo(13.5, 3.5);
        shield.lineTo(13.5, 7.5);
        shield.quadTo(13.5, 11.8, 8, 14.5);
        shield.quadTo(2.5, 11.8, 2.5, 7.5);
        shield.lineTo(2.5, 3.5);
        shield.closeSubpath();
        p.setBrush(fill);
        p.drawPath(shield);
        p.drawPolyline(QPolygonF{{5.6, 8}, {7.2, 9.6}, {10.7, 6.2}});
        break;
    }
    case HeaderIcon::Sliders:
        for (int i = 0; i < 3; ++i) {
            const qreal y = 3.5 + i * 4.5;
            p.drawLine(QLineF(1.5, y, 14.5, y));
            p.setBrush(fill);
            p.drawEllipse(QPointF(i == 1 ? 10.5 : 5.5, y), 1.4, 1.4);
        }
        break;
    case HeaderIcon::Signal:
        p.setPen(Qt::NoPen);
        for (int i = 0; i < 4; ++i) {
            const int height = 4 + i * 3;
            p.setBrush(i < bars ? color : fill);
            p.drawRoundedRect(QRectF(0.8 + i * 3.9, 14.5 - height, 2.7, height), 0.8, 0.8);
        }
        break;
    case HeaderIcon::QuickActions: {
        // 闪电图标表示快捷命令面板。
        QPainterPath bolt;
        bolt.moveTo(9.2, 1.8);
        bolt.lineTo(4.0, 8.6);
        bolt.lineTo(7.9, 8.6);
        bolt.lineTo(6.8, 14.2);
        bolt.lineTo(12.0, 7.4);
        bolt.lineTo(8.1, 7.4);
        bolt.closeSubpath();
        p.setBrush(fill);
        p.drawPath(bolt);
        break;
    }
    case HeaderIcon::EnterFullScreen:
        // 四角向外扩张图标表示进入全屏。
        p.drawPolyline(QPolygonF{{2.3, 6.0}, {2.3, 2.3}, {6.0, 2.3}});
        p.drawPolyline(QPolygonF{{10.0, 2.3}, {13.7, 2.3}, {13.7, 6.0}});
        p.drawPolyline(QPolygonF{{13.7, 10.0}, {13.7, 13.7}, {10.0, 13.7}});
        p.drawPolyline(QPolygonF{{6.0, 13.7}, {2.3, 13.7}, {2.3, 10.0}});
        break;
    case HeaderIcon::ExitFullScreen:
        // 四角向内收拢图标表示退出全屏。
        p.drawPolyline(QPolygonF{{6.2, 2.3}, {6.2, 6.2}, {2.3, 6.2}});
        p.drawPolyline(QPolygonF{{9.8, 2.3}, {9.8, 6.2}, {13.7, 6.2}});
        p.drawPolyline(QPolygonF{{13.7, 9.8}, {9.8, 9.8}, {9.8, 13.7}});
        p.drawPolyline(QPolygonF{{2.3, 9.8}, {6.2, 9.8}, {6.2, 13.7}});
        break;
    }
    return result;
}

QIcon headerIcon(HeaderIcon icon, const ViewerTheme &theme)
{
    QIcon result;
    for (int scale : {1, 2, 3}) {
        const QColor fill(theme.selected);
        const QColor color(icon == HeaderIcon::Loading ? theme.accent : theme.secondary);
        result.addPixmap(headerPixmap(icon, color, fill, scale));
        result.addPixmap(headerPixmap(icon, QColor(theme.disabled), fill, scale), QIcon::Disabled);
    }
    return result;
}

QFont numericFont()
{
    auto font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    font.setStyleHint(QFont::Monospace);
    font.setFixedPitch(true);
    font.setPixelSize(12);
    return font;
}

QString resolutionText(VideoQuality quality)
{
    switch (quality) {
    case VideoQuality::HD: return QStringLiteral("720p");
    case VideoQuality::FullHD: return QStringLiteral("1080p");
    case VideoQuality::QHD: return QStringLiteral("1440p");
    case VideoQuality::UHD: return QStringLiteral("4K");
    }
    return QStringLiteral("—");
}

QString qualityText(VideoQuality quality)
{
    return quality == VideoQuality::HD ? DesktopViewer::tr("720p 自适应") : resolutionText(quality);
}

struct VideoFormatOption {
    VideoCodec codec;
    VideoChroma chroma;
    const char *label, *buttonName;
};

constexpr std::array<VideoFormatOption, 3> videoFormats{{
    {VideoCodec::H264, VideoChroma::YUV420, "H.264", "videoFormatH264"},
    {VideoCodec::HEVC, VideoChroma::YUV420, "H.265", "videoFormatHevc"},
    {VideoCodec::HEVC, VideoChroma::YUV444, "H.265 4:4:4", "videoFormatHevc444"},
}};

int videoFormatIndex(VideoCodec codec, VideoChroma chroma)
{
    if (codec == VideoCodec::H264)
        return 0;
    return chroma == VideoChroma::YUV444 ? 2 : 1;
}

QString formatSpeed(qint64 bytes)
{
    const QLocale locale;
    if (bytes >= 1000000)
        return QStringLiteral("%1 MB/s").arg(locale.toString(double(bytes) / 1000000.0, 'f', 2));
    if (bytes >= 1000)
        return QStringLiteral("%1 KB/s").arg(locale.toString(double(bytes) / 1000.0, 'f', 0));
    return QStringLiteral("%1 B/s").arg(locale.toString(bytes));
}

QString formatBitrate(qint64 bits)
{
    const QLocale locale;
    if (bits >= 1000000)
        return QStringLiteral("%1 Mbps").arg(locale.toString(double(bits) / 1000000.0, 'f', 1));
    if (bits >= 1000)
        return QStringLiteral("%1 Kbps").arg(locale.toString(double(bits) / 1000.0, 'f', 1));
    return QStringLiteral("%1 bps").arg(locale.toString(bits));
}

QString formatMetric(std::optional<double> value, const QString &unit, int decimals)
{
    return value ? QLocale().toString(*value, 'f', decimals) + unit : QStringLiteral("—");
}

std::optional<double> networkDelay(const ConnectionStats &stats)
{
    return stats.rttMs ? stats.rttMs : stats.tcpConnectMs;
}

QString networkMetrics(const ConnectionStats &stats)
{
    return QStringLiteral("%1 / %2 / %3")
        .arg(formatMetric(networkDelay(stats), QStringLiteral(" ms"), 1),
             formatMetric(stats.jitterMs, QStringLiteral(" ms"), 1),
             formatMetric(stats.lossPercent, QStringLiteral("%"), 2));
}
} // 匿名命名空间

QString peerViewSettings(const QByteArray &key)
{
    return QStringLiteral("viewer/peers/") + QString::fromLatin1(key.toHex());
}

QString toggleFullScreenShortcutText(DesktopOS os)
{
    return os == DesktopOS::macOS ? QStringLiteral("⌘⇧F") : QStringLiteral("Ctrl+Shift+F");
}

class DisplayTabs final : public QTabBar {
  public:
    using QTabBar::QTabBar;

  protected:
    QSize tabSizeHint(int index) const override
    {
        // 仅限制绘制宽度，交由标签栏按实际字体省略，保留完整名称供切屏和辅助功能使用。
        auto hint = QTabBar::tabSizeHint(index);
        hint.setWidth(qMin(hint.width(), 175 + iconSize().width() + 24));
        return hint;
    }
};

class ElidedLabel final : public QLabel {
  public:
    explicit ElidedLabel(QWidget *parent) : QLabel(parent) { setTextFormat(Qt::PlainText); }

    void setFullText(const QString &text)
    {
        const auto previous = this->text();
        if (previous == text)
            return;
        if (accessibleName().isEmpty() || accessibleName() == previous)
            setAccessibleName(text);
        setToolTip(text);
        setText(text);
    }

    QSize sizeHint() const override { return {fontMetrics().horizontalAdvance(text()) + 2, fontMetrics().height()}; }
    QSize minimumSizeHint() const override { return {0, fontMetrics().height()}; }

  protected:
    void paintEvent(QPaintEvent *) override
    {
        // 只在绘制时省略，保留完整的标签文本和提示。
        const auto area = contentsRect();
        const auto displayed = fontMetrics().elidedText(text(), Qt::ElideRight, area.width());
        QPainter painter(this);
        style()->drawItemText(&painter, area, alignment(), palette(), isEnabled(), displayed, foregroundRole());
    }
};

// 全屏模式下的灰色半透明悬浮球，支持拖动位置，点击弹出完整控制中心。
class FullscreenBall final : public QWidget {
  public:
    FullscreenBall(QWidget *parent, std::function<void()> onClicked)
        : QWidget(parent, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint |
                              Qt::WindowDoesNotAcceptFocus | Qt::NoDropShadowWindowHint),
          onClicked_(std::move(onClicked))
    {
        setObjectName("fullscreenBall");
        setAccessibleName(DesktopViewer::tr("全屏悬浮球"));
        setToolTip(DesktopViewer::tr("点击打开控制中心，按住可拖动位置（%1 退出全屏）")
                       .arg(toggleFullScreenShortcutText()));
        setAttribute(Qt::WA_TranslucentBackground);
        setAttribute(Qt::WA_ShowWithoutActivating);
        setFocusPolicy(Qt::NoFocus);
        setFixedSize(44, 44);
        setCursor(Qt::PointingHandCursor);
        setMouseTracking(true);
        QSettings settings;
        bool okX = false, okY = false;
        const double x = settings.value(fullscreenBallPosXSetting, 1.0).toDouble(&okX);
        const double y = settings.value(fullscreenBallPosYSetting, 0.25).toDouble(&okY);
        if (okX)
            rx_ = qBound(0.0, x, 1.0);
        if (okY)
            ry_ = qBound(0.0, y, 1.0);
    }

    void setTheme(const ViewerTheme &theme)
    {
        accent_ = QColor(theme.accent);
        update();
    }

    void setActive(bool active)
    {
        if (active_ == active)
            return;
        active_ = active;
        update();
    }

    void placeIn(const QRect &bounds)
    {
        bounds_ = bounds;
        if (bounds_.isEmpty())
            return;
        constexpr int margin = 14;
        const int usableWidth = qMax(0, bounds_.width() - width() - 2 * margin);
        const int usableHeight = qMax(0, bounds_.height() - height() - 2 * margin);
        const QPoint target(bounds_.left() + margin + qRound(rx_ * usableWidth),
                            bounds_.top() + margin + qRound(ry_ * usableHeight));
        if (pos() != target)
            move(target);
    }

  protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const QRectF circle = QRectF(rect()).adjusted(1.5, 1.5, -1.5, -1.5);
        QColor fill(96, 102, 112, 140);
        QColor ring(255, 255, 255, 96);
        qreal ringWidth = 1.2;
        if (active_ || pressed_) {
            fill = QColor(80, 86, 96, 224);
            ring = accent_.isValid() ? accent_ : QColor(255, 255, 255, 200);
            ringWidth = 1.6;
        } else if (hovered_) {
            fill = QColor(108, 115, 126, 194);
            ring = QColor(255, 255, 255, 165);
            ringWidth = 1.3;
        }
        painter.setPen(QPen(ring, ringWidth));
        painter.setBrush(fill);
        painter.drawEllipse(circle);

        // 在悬浮球中心绘制简洁的控制中心滑块图标。
        const QColor glyphColor(255, 255, 255, (hovered_ || active_ || pressed_) ? 245 : 212);
        painter.setPen(QPen(glyphColor, 1.55, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        const qreal cx = width() / 2.0;
        const qreal cy = height() / 2.0;
        for (int i = -1; i <= 1; ++i) {
            const qreal y = cy + i * 5.2;
            painter.drawLine(QLineF(cx - 7.2, y, cx + 7.2, y));
            painter.setBrush(fill);
            painter.drawEllipse(QPointF(cx + (i == 0 ? 3.2 : -3.2), y), 1.75, 1.75);
        }
    }

    void enterEvent(QEnterEvent *event) override
    {
        hovered_ = true;
        update();
        QWidget::enterEvent(event);
    }

    void leaveEvent(QEvent *event) override
    {
        hovered_ = false;
        update();
        QWidget::leaveEvent(event);
    }

    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton) {
            pressed_ = true;
            dragging_ = false;
            pressGlobal_ = event->globalPosition().toPoint();
            pressPos_ = pos();
            update();
            event->accept();
            return;
        }
        QWidget::mousePressEvent(event);
    }

    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (pressed_ && event->buttons().testFlag(Qt::LeftButton)) {
            const QPoint delta = event->globalPosition().toPoint() - pressGlobal_;
            if (!dragging_ && delta.manhattanLength() >= QApplication::startDragDistance()) {
                dragging_ = true;
                setCursor(Qt::ClosedHandCursor);
            }
            if (dragging_ && !bounds_.isEmpty()) {
                constexpr int margin = 14;
                const int minX = bounds_.left() + margin;
                const int maxX = qMax(minX, bounds_.right() + 1 - width() - margin);
                const int minY = bounds_.top() + margin;
                const int maxY = qMax(minY, bounds_.bottom() + 1 - height() - margin);
                const QPoint next(qBound(minX, pressPos_.x() + delta.x(), maxX),
                                  qBound(minY, pressPos_.y() + delta.y(), maxY));
                move(next);
                rx_ = maxX > minX ? double(next.x() - minX) / double(maxX - minX) : 1.0;
                ry_ = maxY > minY ? double(next.y() - minY) / double(maxY - minY) : 0.25;
            }
            event->accept();
            return;
        }
        QWidget::mouseMoveEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton && pressed_) {
            const bool wasDragging = dragging_;
            pressed_ = false;
            dragging_ = false;
            setCursor(Qt::PointingHandCursor);
            update();
            if (wasDragging) {
                QSettings settings;
                settings.setValue(fullscreenBallPosXSetting, rx_);
                settings.setValue(fullscreenBallPosYSetting, ry_);
            } else if (rect().contains(event->position().toPoint()) && onClicked_) {
                onClicked_();
            }
            event->accept();
            return;
        }
        QWidget::mouseReleaseEvent(event);
    }

  private:
    std::function<void()> onClicked_;
    QRect bounds_;
    QColor accent_;
    double rx_ = 1.0, ry_ = 0.25;
    bool hovered_ = false, pressed_ = false, dragging_ = false, active_ = false;
    QPoint pressGlobal_, pressPos_;
};

// 双行排版的快捷命令按钮：上行显示简洁命令名称，下行显示对应快捷键。
class QuickActionButton final : public QPushButton {
  public:
    explicit QuickActionButton(QWidget *parent) : QPushButton(parent)
    {
        setAutoDefault(false);
        setFixedHeight(50);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setCursor(Qt::PointingHandCursor);
    }

    void setLabels(const QString &title, const QString &shortcut)
    {
        if (title_ == title && shortcut_ == shortcut)
            return;
        title_ = title;
        shortcut_ = shortcut;
        setText(title_);
        setProperty("shortcutText", shortcut_);
        setAccessibleName(shortcut_.isEmpty() ? title_ : QStringLiteral("%1（%2）").arg(title_, shortcut_));
        updateGeometry();
        update();
    }

    QString shortcutText() const { return shortcut_; }

    void setDark(bool dark)
    {
        dark_ = dark;
        update();
    }

    QSize sizeHint() const override
    {
        const QFontMetrics titleMetrics(titleFont());
        const QFontMetrics keyMetrics(shortcutFont());
        const int contentWidth = qMax(titleMetrics.horizontalAdvance(title_), keyMetrics.horizontalAdvance(shortcut_));
        return {qMax(118, contentWidth + 24), 50};
    }

    QSize minimumSizeHint() const override { return sizeHint(); }

  protected:
    void paintEvent(QPaintEvent *) override
    {
        const auto &theme = viewerTheme(dark_);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        QColor bg(theme.button);
        if (isEnabled()) {
            if (isDown())
                bg = QColor(theme.pressed);
            else if (underMouse())
                bg = QColor(theme.hover);
        }
        const QColor border(isEnabled() && hasFocus() ? theme.accent : theme.border);
        painter.setPen(QPen(border, 1.0));
        painter.setBrush(bg);
        painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 8, 8);

        // 上行绘制命令名称，留足水平边距确保文字完整展示。
        painter.setFont(titleFont());
        painter.setPen(QColor(isEnabled() ? theme.text : theme.disabled));
        painter.drawText(QRect(8, 6, qMax(0, width() - 16), 20), Qt::AlignHCenter | Qt::AlignVCenter, title_);

        // 下行绘制快捷键说明。
        painter.setFont(shortcutFont());
        painter.setPen(QColor(isEnabled() ? theme.secondary : theme.disabled));
        painter.drawText(QRect(8, 27, qMax(0, width() - 16), 17), Qt::AlignHCenter | Qt::AlignVCenter, shortcut_);
    }

  private:
    QFont titleFont() const
    {
        auto f = font();
        f.setPixelSize(13);
        f.setWeight(QFont::DemiBold);
        return f;
    }

    QFont shortcutFont() const
    {
        auto f = font();
        f.setPixelSize(11);
        f.setWeight(QFont::Normal);
        return f;
    }

    QString title_, shortcut_;
    bool dark_ = false;
};

class HeaderCapsLockButton final : public QPushButton {
  public:
    explicit HeaderCapsLockButton(QWidget *parent) : QPushButton(DesktopViewer::tr("大写"), parent)
    {
        setObjectName("headerCapsLockButton");
        setAutoDefault(false);
        setFocusPolicy(Qt::TabFocus);
        setIconSize({14, 14});
        setCursor(Qt::PointingHandCursor);
        setLockState(std::nullopt);
    }

    void setLockState(std::optional<bool> enabled)
    {
        enabled_ = enabled;
        if (!enabled) {
            setProperty("capsLockState", QStringLiteral("unknown"));
            setToolTip(DesktopViewer::tr("点击切换远端大写锁定"));
            setAccessibleName(DesktopViewer::tr("切换远端大写锁定"));
        } else if (*enabled) {
            setProperty("capsLockState", QStringLiteral("on"));
            setToolTip(DesktopViewer::tr("远端大写锁定已开启（点击关闭）"));
            setAccessibleName(DesktopViewer::tr("远端大写锁定已开启"));
        } else {
            setProperty("capsLockState", QStringLiteral("off"));
            setToolTip(DesktopViewer::tr("远端大写锁定已关闭（点击开启）"));
            setAccessibleName(DesktopViewer::tr("远端大写锁定已关闭"));
        }
        style()->unpolish(this);
        style()->polish(this);
        updateIndicator();
    }

    void setDark(bool dark)
    {
        if (dark_ != dark) {
            dark_ = dark;
            updateIndicator();
        }
    }

  private:
    void updateIndicator()
    {
        const auto &theme = viewerTheme(dark_);
        const QColor green(dark_ ? "#34C759" : "#2ECC71");
        const QPointF center(7, 7);
        QIcon icon;
        for (int scale : {1, 2, 3}) {
            QPixmap pixmap(14 * scale, 14 * scale);
            pixmap.setDevicePixelRatio(scale);
            pixmap.fill(Qt::transparent);
            QPainter painter(&pixmap);
            painter.setRenderHint(QPainter::Antialiasing);
            if (enabled_.value_or(false)) {
                // 高亮描边和半透明底色让亮灯在深浅主题下都清晰可见。
                auto glow = green;
                glow.setAlpha(52);
                painter.setPen(Qt::NoPen);
                painter.setBrush(glow);
                painter.drawEllipse(center, 6, 6);
                painter.setPen(QPen(QColor(dark_ ? "#82EBA1" : "#218747"), 1));
                painter.setBrush(green);
            } else if (enabled_) {
                painter.setPen(Qt::NoPen);
                painter.setBrush(QColor(theme.disabled));
            } else {
                painter.setPen(QPen(QColor(theme.signalInactive), 1.25));
            }
            painter.drawEllipse(center, 3.5, 3.5);
            painter.end();
            icon.addPixmap(pixmap);
        }
        setIcon(icon);
    }

    std::optional<bool> enabled_;
    bool dark_ = false;
};

class HeaderFullScreenButton final : public QPushButton {
  public:
    explicit HeaderFullScreenButton(QWidget *parent) : QPushButton(parent)
    {
        setObjectName("headerFullScreenButton");
        setAutoDefault(false);
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        setIconSize({16, 16});
        setCursor(Qt::PointingHandCursor);
        setProperty("shortcutText", shortcut_);
    }

    void setDark(bool dark)
    {
        dark_ = dark;
        update();
    }

    QSize sizeHint() const override
    {
        ensurePolished();
        QStyleOptionButton option;
        initStyleOption(&option);
        const auto label = labelSize();
        const auto keycap = keycapSize(shortcutFont());
        const QSize contents(label.width() + shortcutGap + keycap.width(), label.height());
        auto hint = style()->sizeFromContents(QStyle::CT_PushButton, &option, contents, this);
        // 在原生样式与样式表混排时，仍为按钮边框、图文间距和快捷键保留完整宽度。
        const int inlineWidth = iconSize().width() + fontMetrics().horizontalAdvance(text()) +
                                fontMetrics().horizontalAdvance(shortcut_) + 20;
        hint.setWidth(qMax(hint.width(), qMax(contents.width() + 18, inlineWidth)));
        hint.setHeight(QPushButton::sizeHint().height());
        return hint;
    }

    QSize minimumSizeHint() const override { return sizeHint(); }

  protected:
    void paintEvent(QPaintEvent *) override
    {
        QStyleOptionButton option;
        initStyleOption(&option);
        const auto area = style()->subElementRect(QStyle::SE_PushButtonContents, &option, this);
        QPainter painter(this);

        // 沿用顶栏按钮的边框和交互状态，分别绘制图标文案与快捷键。
        auto frame = option;
        frame.text.clear();
        frame.icon = {};
        style()->drawControl(QStyle::CE_PushButton, &frame, &painter, this);

        const auto label = labelSize();
        const auto keyFont = shortcutFont();
        const auto keycap = keycapSize(keyFont);
        const int contentsWidth = label.width() + shortcutGap + keycap.width();
        if (contentsWidth > area.width()) {
            // 只读窄窗优先保留按钮和显示器切换，快捷键仍可通过工具提示和辅助功能读取。
            option.rect = area;
            style()->drawControl(QStyle::CE_PushButtonLabel, &option, &painter, this);
            return;
        }
        const int left = area.x() + (area.width() - contentsWidth) / 2;
        option.rect = {left, area.y(), label.width(), area.height()};
        style()->drawControl(QStyle::CE_PushButtonLabel, &option, &painter, this);

        const int keycapHeight = qMin(keycap.height(), area.height());
        const QRect keyRect(left + label.width() + shortcutGap, area.y() + (area.height() - keycapHeight) / 2,
                            keycap.width(), keycapHeight);
        const auto &theme = viewerTheme(dark_);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QColor(theme.border));
        painter.setBrush(QColor(theme.header));
        painter.drawRoundedRect(QRectF(keyRect).adjusted(0.5, 0.5, -0.5, -0.5), 5, 5);
        painter.setFont(keyFont);
        painter.setPen(QColor(isEnabled() ? theme.secondary : theme.disabled));
        painter.drawText(keyRect, Qt::AlignCenter | Qt::TextSingleLine, shortcut_);
    }

  private:
    QSize labelSize() const
    {
        const auto size = fontMetrics().size(Qt::TextShowMnemonic, text());
        return {size.width() + iconSize().width() + 4, qMax(size.height(), iconSize().height())};
    }

    QFont shortcutFont() const
    {
        auto f = font();
        if (f.pixelSize() > 0)
            f.setPixelSize(qMax(1, f.pixelSize() - 2));
        else
            f.setPointSizeF(qMax(1.0, f.pointSizeF() - 1.5));
        return f;
    }

    QSize keycapSize(const QFont &font) const
    {
        return QFontMetrics(font, this).size(Qt::TextSingleLine, shortcut_) + QSize(12, 2);
    }

    static constexpr int shortcutGap = 6;
    const QString shortcut_ = toggleFullScreenShortcutText();
    bool dark_ = false;
};

// 顶栏独立的快捷操作下拉面板，点击快捷操作按钮后向下弹出。
class QuickActionsPopup final : public QWidget {
    Q_DECLARE_TR_FUNCTIONS(QuickActionsPopup)
  public:
    QuickActionsPopup(DesktopViewer *viewer, QPushButton *anchor, QMenu *shortcuts)
        : QWidget(viewer, Qt::Popup | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint),
          viewer_(viewer), anchor_(anchor), menu_(viewer->sessionMenu()), shortcuts_(shortcuts)
    {
        setObjectName("quickActionsPopup");
        setAccessibleName(tr("快捷操作"));
        setAttribute(Qt::WA_TranslucentBackground);
        setMinimumWidth(276);

        auto *column = new QVBoxLayout(this);
        column->setContentsMargins(11, 10, 11, 10);
        column->setSpacing(8);

        auto *headerRow = new QHBoxLayout;
        headerRow->setContentsMargins(2, 0, 2, 0);
        headerRow->setSpacing(6);
        auto *title = new QLabel(tr("快捷操作"), this);
        title->setObjectName("popupSectionTitle");
        osLabel_ = new QLabel(this);
        osLabel_->setObjectName("quickActionsOsBadge");
        headerRow->addWidget(title);
        headerRow->addStretch();
        headerRow->addWidget(osLabel_);
        column->addLayout(headerRow);

        auto *grid = new QGridLayout;
        grid->setContentsMargins(0, 0, 0, 0);
        grid->setHorizontalSpacing(6);
        grid->setVerticalSpacing(6);
        grid->setColumnStretch(0, 1);
        grid->setColumnStretch(1, 1);
        column->addLayout(grid);

        constexpr std::array<std::pair<RemoteShortcut, const char *>, 5> specs{{
            {RemoteShortcut::SwitchApp, "quickShortcutSwitchApp"},
            {RemoteShortcut::LockScreen, "quickShortcutLockScreen"},
            {RemoteShortcut::Search, "quickShortcutSearch"},
            {RemoteShortcut::Overview, "quickShortcutOverview"},
            {RemoteShortcut::ShowDesktop, "quickShortcutShowDesktop"},
        }};
        const auto shortcutActions = shortcuts_ ? shortcuts_->actions() : QList<QAction *>{};
        for (int i = 0; i < int(specs.size()) && i < int(shortcutActions.size()); ++i) {
            auto *button = new QuickActionButton(this);
            button->setObjectName(QString::fromLatin1(specs[std::size_t(i)].second));
            grid->addWidget(button, i / 2, i % 2);
            buttons_.append(button);
            bind({.button = button, .action = shortcutActions.at(i), .shortcut = specs[std::size_t(i)].first,
                  .sourceMenu = shortcuts_});
        }
        auto *send = new QuickActionButton(this);
        send->setObjectName("sendFileButton");
        grid->addWidget(send, 2, 1);
        buttons_.append(send);
        bind({.button = send, .sessionName = "sessionSendFile"});

        for (auto *watched : {menu_, shortcuts_})
            if (watched)
                watched->installEventFilter(this);
        setPeerOS(localOS());
        syncActions();
    }

    void setPeerOS(DesktopOS os)
    {
        peerOS_ = os;
        osLabel_->setText(os == DesktopOS::macOS ? QStringLiteral("macOS") : QStringLiteral("Windows"));
        syncActions();
    }

    void open()
    {
        syncActions();
        placeBelowButton();
        show();
    }

    void placeBelowButton()
    {
        constexpr int gap = 4;
        layout()->activate();
        const QSize hint = layout()->sizeHint();
        resize(qMax(minimumWidth(), hint.width()), hint.height());
        const auto edge = anchor_->mapToGlobal(QPoint(anchor_->width(), anchor_->height()));
        QPoint origin(edge.x() - width(), edge.y() + gap);
        if (const auto *screen = anchor_->screen()) {
            const auto area = viewer_->isFullScreen() ? screen->geometry() : screen->availableGeometry();
            origin.setX(qBound(area.left(), origin.x(), qMax(area.left(), area.right() + 1 - width())));
            const int above = edge.y() - anchor_->height() - gap - height();
            const int lowest = area.bottom() + 1 - height();
            if (origin.y() > lowest && above >= area.top())
                origin.setY(above);
            else
                origin.setY(qBound(area.top(), origin.y(), qMax(area.top(), lowest)));
        }
        move(origin);
    }

    void setDark(bool dark)
    {
        dark_ = dark;
        const auto &theme = viewerTheme(dark);
        setStyleSheet(QStringLiteral(R"(
            QLabel#popupSectionTitle { color: %1; font-weight: 600; }
            QLabel#quickActionsOsBadge { color: %1; font-size: 11px; }
        )").arg(theme.secondary));
        for (auto *button : buttons_)
            button->setDark(dark);
        update();
    }

  protected:
    bool event(QEvent *event) override
    {
        const bool handled = QWidget::event(event);
        if (event->type() == QEvent::LayoutRequest && isVisible())
            placeBelowButton();
        return handled;
    }

    bool eventFilter(QObject *object, QEvent *event) override
    {
        switch (event->type()) {
        case QEvent::ActionAdded:
        case QEvent::ActionRemoved:
        case QEvent::ActionChanged:
        case QEvent::EnabledChange:
            syncActions();
            break;
        default:
            break;
        }
        return QWidget::eventFilter(object, event);
    }

    void paintEvent(QPaintEvent *) override
    {
        const auto &theme = viewerTheme(dark_);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QColor(theme.border));
        painter.setBrush(QColor(dark_ ? theme.header : theme.selected));
        painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 13, 13);
    }

  private:
    struct Item {
        QuickActionButton *button;
        QPointer<QAction> action = {};
        std::optional<RemoteShortcut> shortcut = {};
        const char *sessionName = nullptr;
        QMenu *sourceMenu = nullptr;
    };

    void bind(const Item &item)
    {
        const auto index = items_.size();
        items_.append(item);
        connect(item.button, &QPushButton::clicked, this, [this, index] {
            const auto &binding = items_.at(index);
            const auto action = binding.action;
            if (!action || !action->isEnabled())
                return;
            hide();
            if (binding.sessionName)
                viewer_->focusVideo();
            const QPointer<QuickActionsPopup> alive(this);
            if (action)
                action->trigger();
            if (alive)
                syncActions();
        });
    }

    void syncActions()
    {
        const auto actions = menu_->actions();
        for (auto &item : items_) {
            if (item.sessionName) {
                item.action = nullptr;
                for (auto *action : actions)
                    if (action->objectName() == QLatin1StringView(item.sessionName)) {
                        item.action = action;
                        break;
                    }
            }
            const auto *action = item.action.data();
            item.button->setVisible(action && action->isVisible());
            item.button->setEnabled(action && action->isEnabled() &&
                                    (!item.sourceMenu || item.sourceMenu->isEnabled()));
            if (item.shortcut) {
                const auto info = remoteShortcutInfo(*item.shortcut, peerOS_);
                item.button->setLabels(info.title, info.shortcut);
                item.button->setToolTip(QStringLiteral("%1 (%2)").arg(info.title, info.shortcut));
            } else if (action) {
                item.button->setLabels(tr("发送文件"), tr("选择文件"));
                item.button->setToolTip(action->toolTip().isEmpty() ? tr("向远端发送文件或文件夹") : action->toolTip());
            }
        }
    }

    DesktopViewer *viewer_;
    QPushButton *anchor_;
    QMenu *menu_, *shortcuts_;
    QLabel *osLabel_;
    DesktopOS peerOS_ = localOS();
    QList<Item> items_;
    QList<QuickActionButton *> buttons_;
    bool dark_ = false;
};

class PopupSwitch final : public QCheckBox {
  public:
    explicit PopupSwitch(QWidget *parent) : QCheckBox(parent)
    {
        setFixedHeight(25);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        setCursor(Qt::PointingHandCursor);
    }

    void setDark(bool dark)
    {
        dark_ = dark;
        update();
    }

  protected:
    bool hitButton(const QPoint &point) const override { return rect().contains(point); }

    void paintEvent(QPaintEvent *) override
    {
        const auto &theme = viewerTheme(dark_);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        if (isEnabled() && (underMouse() || hasFocus())) {
            painter.setPen(hasFocus() ? QPen(QColor(theme.accent)) : QPen(Qt::NoPen));
            painter.setBrush(QColor(theme.hover));
            painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 6, 6);
        }
        const QRectF track(width() - 38, (height() - 16) / 2.0, 32, 16);
        const QRect label(4, 0, qMax(0, width() - 48), height());
        painter.setPen(QColor(isEnabled() ? theme.text : theme.disabled));
        painter.drawText(label, Qt::AlignLeft | Qt::AlignVCenter,
                         fontMetrics().elidedText(text(), Qt::ElideRight, label.width()));
        painter.setPen(Qt::NoPen);
        auto trackColor = QColor(isChecked() ? theme.accent : theme.switchTrack);
        if (!isEnabled())
            trackColor.setAlpha(120);
        painter.setBrush(trackColor);
        painter.drawRoundedRect(track, 8, 8);
        painter.setBrush(QColor(isChecked() && dark_ ? theme.header : theme.switchThumb));
        painter.drawEllipse(QPointF(isChecked() ? track.right() - 8 : track.left() + 8, track.center().y()), 5.5, 5.5);
    }

  private:
    bool dark_ = false;
};

class ControlCenterPopup final : public QWidget {
    Q_DECLARE_TR_FUNCTIONS(ControlCenterPopup)
  public:
    struct Actions {
        QMenu *quality, *frameRate, *videoFormat;
        QAction *fit, *original, *fullscreen, *fullscreenBall, *sound, *localCursor, *remoteCursor, *dynamicCursor,
            *macKeys, *physicalKeys, *naturalScroll, *stats, *end;
    };

    void setPeerOS(DesktopOS os)
    {
        peerOS_ = os;
        syncActions();
    }

    ControlCenterPopup(DesktopViewer *viewer, QPushButton *anchor, const Actions &actions)
        : QWidget(viewer, Qt::Popup | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint),
          viewer_(viewer), anchor_(anchor), currentAnchor_(anchor), menu_(viewer->sessionMenu()),
          quality_(actions.quality), frameRate_(actions.frameRate), videoFormat_(actions.videoFormat), stats_(actions.stats)
    {
        setObjectName("controlCenterPopup");
        setAccessibleName(tr("控制中心"));
        setAttribute(Qt::WA_TranslucentBackground);
        auto *outer = new QVBoxLayout(this);
        outer->setContentsMargins(1, 2, 1, 2);
        scroll_ = new QScrollArea(this);
        scroll_->setFrameShape(QFrame::NoFrame);
        scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        scroll_->setWidgetResizable(true);
        scroll_->setFocusPolicy(Qt::NoFocus);
        scroll_->viewport()->setAutoFillBackground(false);
        outer->addWidget(scroll_);
        auto *content = new QWidget;
        auto *column = new QVBoxLayout(content);
        column->setContentsMargins(11, 10, 11, 10);
        column->setSpacing(7);

        auto *qualityLayout = addSection(column, tr("画质"), false);
        qualitySection_ = qualityLayout->parentWidget();
        auto *qualities = addSegments(qualityLayout);
        const auto qualityActions = quality_->actions();
        constexpr const char *qualityNames[]{"quality720p", "quality1080p", "quality1440p", "quality4K"};
        for (int i = 0; i < int(qualityActions.size()); ++i) {
            auto *action = qualityActions.at(i);
            auto *button = addButton(qualities->parentWidget(), qualityNames[i]);
            qualities->addWidget(button, 1);
            bind({button, action, resolutionText(VideoQuality(action->data().toInt()))});
        }
        qualityResolution_ = new QLabel(qualitySection_);
        qualityResolution_->setObjectName("qualityResolutionInfo");
        qualityResolution_->hide();
        qualityLayout->addWidget(qualityResolution_);
        qualityNotice_ = new QLabel(qualitySection_);
        qualityNotice_->setObjectName("adaptiveQualityNotice");
        qualityNotice_->hide();
        qualityLayout->addWidget(qualityNotice_);

        auto *frameRateLayout = addSection(column, tr("帧率"), false);
        frameRateSection_ = frameRateLayout->parentWidget();
        frameRateSection_->setObjectName("frameRateSection");
        auto *rates = addSegments(frameRateLayout);
        for (auto *action : frameRate_->actions()) {
            auto *button = addButton(rates->parentWidget());
            button->setObjectName(QStringLiteral("frameRate%1").arg(action->data().toInt()));
            rates->addWidget(button, 1);
            bind({button, action, action->text()});
        }
        frameRateNotice_ = new QLabel(frameRateSection_);
        frameRateNotice_->setObjectName("frameRateFallbackNotice");
        frameRateNotice_->hide();
        frameRateLayout->addWidget(frameRateNotice_);

        auto *videoFormatLayout = addSection(column, tr("编码"), false);
        videoFormatSection_ = videoFormatLayout->parentWidget();
        videoFormatSection_->setObjectName("videoFormatSection");
        auto *formats = addSegments(videoFormatLayout);
        for (auto *action : videoFormat_->actions()) {
            const auto &format = videoFormats[std::size_t(action->data().toInt())];
            auto *button = addButton(formats->parentWidget(), format.buttonName);
            formats->addWidget(button, 1);
            bind({button, action});
        }
        videoFormatNotice_ = new QLabel(videoFormatSection_);
        videoFormatNotice_->setObjectName("videoFormatFallbackNotice");
        videoFormatNotice_->hide();
        videoFormatLayout->addWidget(videoFormatNotice_);

        auto *display = addSection(column, tr("显示"), false);
        // 码率上限分组视觉上位于「编码」正下方、「显示」上方；作为显示容器首个子块插入，
        // 保持既有「编码分组下一个兄弟节点仍是显示分组」的布局约定，同时复用分段按钮与浅/深主题。
        auto *displaySection = display->parentWidget();
        auto *bitrateSection = new QWidget(displaySection);
        bitrateSection->setObjectName("videoBitrateSection");
        auto *bitrateLayout = new QVBoxLayout(bitrateSection);
        bitrateLayout->setContentsMargins(0, 0, 0, 0);
        bitrateLayout->setSpacing(4);
        auto *bitrateTitle = new QLabel(tr("码率上限"), bitrateSection);
        bitrateTitle->setObjectName("popupSectionTitle");
        bitrateLayout->addWidget(bitrateTitle);
        auto *bitrates = addSegments(bitrateLayout);
        bitrateGroup_ = new QButtonGroup(this);
        bitrateGroup_->setExclusive(true);
        struct BitrateOption {
            int mbps;
            const char *name;
            const char *label;
        };
        constexpr BitrateOption bitrateOptions[]{
            {0, "videoBitrateAuto", QT_TR_NOOP("自动")},
            {4, "videoBitrate4M", QT_TR_NOOP("4M")},
            {8, "videoBitrate8M", QT_TR_NOOP("8M")},
            {15, "videoBitrate15M", QT_TR_NOOP("15M")},
            {30, "videoBitrate30M", QT_TR_NOOP("30M")},
        };
        for (const auto &option : bitrateOptions) {
            auto *button = addButton(bitrates->parentWidget(), option.name);
            button->setText(tr(option.label));
            button->setCheckable(true);
            bitrateGroup_->addButton(button, option.mbps);
            bitrates->addWidget(button, 1);
        }
        // 点击时通过 DesktopViewer 信号转发，保持与画质/帧率/编码一致的连接方式。
        connect(bitrateGroup_, &QButtonGroup::idClicked, viewer_, [viewer = viewer](int mbps) {
            emit viewer->bitrateLimitRequested(mbps);
            viewer->focusVideo();
        });
        showBitrateLimit(0, false);
        display->insertWidget(0, bitrateSection);
        auto *displayRow = new QHBoxLayout;
        displayRow->setSpacing(6);
        display->addLayout(displayRow);
        auto *scales = addSegments(displayRow);
        auto *fit = addButton(scales->parentWidget(), "fitWindowButton");
        auto *original = addButton(scales->parentWidget(), "originalPixelsButton");
        scales->addWidget(fit, 1);
        scales->addWidget(original, 1);
        bind({fit, actions.fit});
        bind({original, actions.original, tr("原始 1:1")});
        auto *fullscreen = addButton(display->parentWidget(), "fullScreenButton");
        displayRow->addWidget(fullscreen);
        bind({.button = fullscreen, .action = actions.fullscreen, .dismiss = true});

        auto *switches = addSection(column, tr("会话开关"));
        switches->setSpacing(2);
        auto addSwitch = [this, switches](const char *name, QAction *action, const QString &label = {},
                                         const char *sessionName = nullptr) {
            auto *button = new PopupSwitch(switches->parentWidget());
            button->setObjectName(QString::fromLatin1(name));
            switches->addWidget(button);
            switches_.append(button);
            bind({button, action, label, sessionName});
        };
        addSwitch("remoteSoundSwitch", actions.sound);
        addSwitch("sessionClipboardSyncSwitch", nullptr, {}, "sessionClipboardSync");
        addSwitch("autoClipboardSyncSwitch", nullptr, tr("连接时自动同步剪贴板"), "autoClipboardSync");
        addSwitch("dynamicCursorSwitch", actions.dynamicCursor, tr("动态同步远端光标"));
        addSwitch("localCursorSwitch", actions.localCursor, tr("显示本机鼠标"));
        addSwitch("remoteCursorSwitch", actions.remoteCursor, tr("显示远程鼠标"));
        addSwitch("macKeysSwitch", actions.macKeys, tr("自动映射 Mac 按键"));
        addSwitch("physicalKeysSwitch", actions.physicalKeys, tr("始终透传物理按键"));
        addSwitch("naturalScrollSwitch", actions.naturalScroll, tr("按照自然滚动方向"));
        if (actions.naturalScroll)
            connect(actions.naturalScroll, &QAction::changed, this, &ControlCenterPopup::syncActions);
        addSwitch("fullscreenBallSwitch", actions.fullscreenBall, tr("全屏悬浮球"));
        addSwitch("statsOverlaySwitch", actions.stats);

        auto *corners = addSegments(switches);
        corners->parentWidget()->setAccessibleName(tr("连接信息浮窗位置"));
        cornerGroup_ = new QButtonGroup(this);
        constexpr const char *names[]{"statsCornerTopLeft", "statsCornerTopRight",
                                      "statsCornerBottomLeft", "statsCornerBottomRight"};
        const QStringList labels{tr("左上"), tr("右上"), tr("左下"), tr("右下")};
        for (int i = 0; i < int(labels.size()); ++i) {
            auto *button = addButton(corners->parentWidget(), names[i]);
            button->setText(labels.at(i));
            button->setCheckable(true);
            cornerGroup_->addButton(button, i);
            corners->addWidget(button, 1);
        }
        connect(cornerGroup_, &QButtonGroup::idClicked, viewer_, [viewer](int id) {
            viewer->setStatsCorner(StatsCorner(id));
        });
        setStatsCorner(viewer_->statsCorner());

        auto *end = addButton(content, "endSessionButton");
        column->addWidget(end);
        bind({.button = end, .action = actions.end, .dismiss = true});

        scroll_->setWidget(content);
        content->setAutoFillBackground(false);
        content->installEventFilter(this);
        for (auto *menu : {menu_, quality_, frameRate_, videoFormat_})
            if (menu)
                menu->installEventFilter(this);
        syncActions();
    }

    QWidget *currentAnchor() const { return currentAnchor_; }

    void open(QWidget *anchor = nullptr)
    {
        currentAnchor_ = anchor ? anchor : anchor_;
        for (auto *action : menu_->actions())
            if (action->objectName() == QLatin1StringView("autoClipboardSync")) {
                action->setChecked(TransferBar::autoClipboardSync());
                break;
            }
        syncActions();
        placeBelowButton();
        scroll_->verticalScrollBar()->setValue(0);
        show();
    }

    void placeBelowButton()
    {
        constexpr int gap = 4;
        constexpr int sideGap = 8;
        constexpr int popupWidth = 320;
        QWidget *target = currentAnchor_ ? currentAnchor_.data() : anchor_;
        const auto *screen = (target && target->screen()) ? target->screen() : viewer_->screen();
        const QRect area =
            screen ? (viewer_->isFullScreen() ? screen->geometry() : screen->availableGeometry()) : QRect{};
        auto *content = scroll_->widget();
        auto *contentLayout = content->layout();
        contentLayout->activate();
        const int contentHeight = contentLayout->sizeHint().height();
        content->setMinimumHeight(contentHeight);
        const auto margins = layout()->contentsMargins();
        const int popupHeight = contentHeight + margins.top() + margins.bottom();
        setFixedSize(area.isEmpty() ? QSize(popupWidth, popupHeight)
                                    : QSize(qMin(popupWidth, area.width()), qMin(popupHeight, area.height())));

        QPoint origin;
        if (target == anchor_ && target->isVisible()) {
            const auto edge = target->mapToGlobal(QPoint(target->width(), target->height()));
            origin = QPoint(edge.x() - width(), edge.y() + gap);
            if (!area.isEmpty()) {
                origin.setX(qBound(area.left(), origin.x(), qMax(area.left(), area.right() + 1 - width())));
                const int above = edge.y() - target->height() - gap - height();
                const int lowest = area.bottom() + 1 - height();
                if (origin.y() > lowest && above >= area.top())
                    origin.setY(above);
                else
                    origin.setY(qBound(area.top(), origin.y(), qMax(area.top(), lowest)));
            }
        } else if (target && target->isVisible()) {
            // 全屏悬浮球触发时，根据悬浮球所在左右半屏智能展开至其侧边，并严格限制在屏幕可视范围内。
            const QRect anchorRect(target->mapToGlobal(QPoint{}), target->size());
            const int margin = 8;
            if (!area.isEmpty()) {
                const bool preferLeft = anchorRect.center().x() > area.center().x();
                const int leftX = anchorRect.left() - sideGap - width();
                const int rightX = anchorRect.right() + 1 + sideGap;
                if (preferLeft && leftX >= area.left() + margin)
                    origin.setX(leftX);
                else if (!preferLeft && rightX + width() <= area.right() + 1 - margin)
                    origin.setX(rightX);
                else if (leftX >= area.left() + margin)
                    origin.setX(leftX);
                else if (rightX + width() <= area.right() + 1 - margin)
                    origin.setX(rightX);
                else
                    origin.setX(qBound(area.left() + margin, anchorRect.right() + 1 - width(),
                                       qMax(area.left() + margin, area.right() + 1 - margin - width())));
                const int maxY = qMax(area.top() + margin, area.bottom() + 1 - margin - height());
                origin.setY(qBound(area.top() + margin, anchorRect.top(), maxY));
            } else {
                origin = QPoint(anchorRect.left() - sideGap - width(), anchorRect.top());
            }
        } else {
            // 兜底锚点（如全屏且未开启悬浮球时通过快捷键释放触发），贴近窗口右上角展示。
            const QRect bounds(viewer_->mapToGlobal(QPoint{}), viewer_->size());
            const QRect clamp = area.isEmpty() ? bounds : area;
            const int margin = 12;
            origin.setX(qMax(clamp.left() + margin, clamp.right() + 1 - margin - width()));
            origin.setY(clamp.top() + margin);
        }
        if (!area.isEmpty()) {
            origin.setX(qBound(area.left(), origin.x(), area.right() + 1 - width()));
            origin.setY(qBound(area.top(), origin.y(), area.bottom() + 1 - height()));
        }
        move(origin);
    }

    void setQualityResolution(QSize frame, QSize source)
    {
        QString text;
        if (!frame.isEmpty()) {
            if (source.isEmpty())
                text = tr("%1 × %2").arg(frame.width()).arg(frame.height());
            else if (qAbs(frame.width() - source.width()) <= 2 && qAbs(frame.height() - source.height()) <= 2)
                text = tr("%1 × %2 · 原画").arg(frame.width()).arg(frame.height());
            else
                text = tr("%1 × %2（源 %3 × %4）").arg(frame.width()).arg(frame.height())
                           .arg(source.width()).arg(source.height());
        }
        qualityResolution_->setText(text);
        qualityResolution_->setVisible(!text.isEmpty());
    }

    void setAdaptiveQuality(VideoQuality limit, VideoQuality active)
    {
        qualityNotice_->setText(active < limit ? tr("当前自适应 %1").arg(resolutionText(active)) : QString{});
        qualityNotice_->setVisible(!qualityNotice_->text().isEmpty());
    }

    void setStatsCorner(StatsCorner corner)
    {
        cornerGroup_->button(int(corner))->setChecked(true);
    }

    void setFrameRate(int limit, int active)
    {
        frameRateNotice_->setText(active < limit ? tr("已自动回退至 %1 fps").arg(active) : QString{});
        frameRateNotice_->setVisible(active < limit);
    }

    void setVideoFormat(int preferred, int active, bool supported)
    {
        const bool fallback = supported && active < preferred;
        const auto label = QLatin1StringView(videoFormats[std::size_t(active)].label);
        videoFormatNotice_->setText(fallback ? tr("已自动回退至 %1").arg(label) : QString{});
        videoFormatNotice_->setVisible(fallback);
    }

    void showBitrateLimit(int mbps, bool supported)
    {
        // 对端不支持时禁用全部档位并回退到「自动」；非法值同样回退，避免无选中项。
        if (!supported || !validBitrateLimitMbps(mbps))
            mbps = 0;
        const QString tooltip = supported ? QString{} : tr("对端版本暂不支持手动调节码率上限");
        for (auto *button : bitrateGroup_->buttons()) {
            button->setEnabled(supported);
            button->setToolTip(tooltip);
        }
        if (auto *selected = bitrateGroup_->button(mbps)) {
            const QSignalBlocker block(selected);
            selected->setChecked(true);
        }
    }

    void setDark(bool dark)
    {
        dark_ = dark;
        const auto &theme = viewerTheme(dark);
        setStyleSheet(QStringLiteral(R"(
            QScrollArea, QScrollArea > QWidget > QWidget { background: transparent; border: none; }
            QLabel { color: %1; }
            QLabel#popupSectionTitle { color: %2; font-weight: 600; }
            QLabel#adaptiveQualityNotice { color: %2; padding-left: 4px; }
            QLabel#qualityResolutionInfo, QLabel#frameRateFallbackNotice, QLabel#videoFormatFallbackNotice {
                color: %2; padding-left: 4px; font-size: 11px; }
            QFrame#popupDivider { background: %3; }
            QWidget#popupSegments { background: %4; border-radius: 9px; }
            QPushButton { color: %1; background: %4; border: 1px solid %3; border-radius: 7px; padding: 3px 6px; }
            QWidget#popupSegments QPushButton { background: transparent; border-color: transparent; }
            QPushButton:hover, QWidget#popupSegments QPushButton:hover { background: %5; }
            QPushButton:pressed, QWidget#popupSegments QPushButton:pressed { background: %6; }
            QWidget#popupSegments QPushButton:checked { background: %7; color: %8; border-color: %10; font-weight: 600; }
            QPushButton:focus, QWidget#popupSegments QPushButton:focus { border-color: %8; }
            QPushButton:disabled, QWidget#popupSegments QPushButton:disabled { color: %9; }
            QWidget#popupSegments QPushButton:checked:disabled { border-color: %3; }
        )").arg(theme.text, theme.secondary, theme.border, theme.button, theme.hover, theme.pressed,
                 dark ? QString::fromLatin1(darkUiTheme.selected) : theme.selected, theme.accent,
                 theme.disabled, QString::fromLatin1(uiTheme(dark).selectedBorder)) + QStringLiteral(R"(
            QPushButton#endSessionButton { color: %1; background: %2; border: 1px solid transparent;
                min-height: 22px; font-weight: 600; }
            QPushButton#endSessionButton:hover, QPushButton#endSessionButton:pressed { background: %3; }
            QPushButton#endSessionButton:focus { border-color: %1; }
        )").arg(theme.danger, theme.dangerFill, theme.dangerHover));
        for (auto *button : switches_)
            button->setDark(dark);
        update();
    }

  protected:
    bool event(QEvent *event) override
    {
        const bool handled = QWidget::event(event);
        if (event->type() == QEvent::LayoutRequest && isVisible())
            placeBelowButton();
        return handled;
    }

    bool eventFilter(QObject *object, QEvent *event) override
    {
        switch (event->type()) {
        case QEvent::ActionAdded:
        case QEvent::ActionRemoved:
        case QEvent::ActionChanged:
        case QEvent::EnabledChange:
            syncActions();
            break;
        case QEvent::LayoutRequest:
            if (object == scroll_->widget() && isVisible())
                placeBelowButton();
            break;
        default:
            break;
        }
        return QWidget::eventFilter(object, event);
    }

    void paintEvent(QPaintEvent *) override
    {
        const auto &theme = viewerTheme(dark_);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QColor(theme.border));
        painter.setBrush(QColor(dark_ ? theme.header : theme.selected));
        painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 13, 13);
    }

  private:
    struct ActionControl {
        QAbstractButton *button;
        QPointer<QAction> action = {};
        QString label = {};
        const char *sessionName = nullptr;
        QMenu *sourceMenu = nullptr;
        bool dismiss = false;
    };

    QVBoxLayout *addSection(QVBoxLayout *column, const QString &title, bool divider = true)
    {
        auto *section = new QWidget(column->parentWidget());
        column->addWidget(section);
        auto *layout = new QVBoxLayout(section);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(4);
        if (divider) {
            auto *line = new QFrame(section);
            line->setObjectName("popupDivider");
            line->setAttribute(Qt::WA_StyledBackground);
            line->setFixedHeight(1);
            layout->addWidget(line);
        }
        auto *label = new QLabel(title, section);
        label->setObjectName("popupSectionTitle");
        layout->addWidget(label);
        return layout;
    }

    QHBoxLayout *addSegments(QBoxLayout *row)
    {
        auto *bar = new QWidget(row->parentWidget());
        bar->setObjectName("popupSegments");
        bar->setAttribute(Qt::WA_StyledBackground);
        auto *layout = new QHBoxLayout(bar);
        layout->setContentsMargins(3, 3, 3, 3);
        layout->setSpacing(3);
        row->addWidget(bar, 1);
        return layout;
    }

    QPushButton *addButton(QWidget *parent, const char *name = "")
    {
        auto *button = new QPushButton(parent);
        button->setObjectName(QString::fromLatin1(name));
        button->setAutoDefault(false);
        button->setMinimumHeight(24);
        button->setCursor(Qt::PointingHandCursor);
        return button;
    }

    DesktopOS peerOS_ = localOS();
    void bind(const ActionControl &control)
    {
        const auto index = controls_.size();
        controls_.append(control);
        connect(control.button, &QAbstractButton::clicked, this, [this, index] {
            const auto &binding = controls_.at(index);
            const auto action = binding.action;
            if (!action || !action->isEnabled())
                return;
            if (binding.dismiss) {
                hide();
                if (binding.sessionName)
                    viewer_->focusVideo();
            }
            const QPointer<ControlCenterPopup> alive(this);
            if (action)
                action->trigger();
            if (alive)
                syncActions();
        });
    }

    void syncActions()
    {
        const auto actions = menu_->actions();
        for (auto &control : controls_) {
            if (control.sessionName) {
                control.action = nullptr;
                for (auto *action : actions)
                    if (action->objectName() == QLatin1StringView(control.sessionName)) {
                        control.action = action;
                        break;
                    }
            }
            auto *button = control.button;
            const auto *action = control.action.data();
            const QSignalBlocker block(button);
            button->setVisible(action && action->isVisible());
            button->setEnabled(action && action->isEnabled() &&
                               (!control.sourceMenu || control.sourceMenu->isEnabled()));
            if (!action)
                continue;
            button->setCheckable(action->isCheckable());
            button->setChecked(action->isChecked());
            button->setText(control.label.isEmpty() ? action->text() : control.label);
            button->setToolTip(action->toolTip());
            // 每次动作刷新都重新判断，避免全局偏好变化重新启用 Windows 会话开关。
            if (button->objectName() == "naturalScrollSwitch") {
                const bool mac = peerOS_ == DesktopOS::macOS;
                button->setEnabled(mac && action->isEnabled());
                button->setToolTip(mac ? tr("控制 macOS 时按照 macOS 原生自然滚动方向滚动")
                                       : tr("仅控制 macOS 时生效；当前被控端为 Windows，保持原有滚动方向"));
            }
        }
        qualitySection_->setVisible(quality_->menuAction()->isVisible());
        qualitySection_->setEnabled(quality_->menuAction()->isEnabled());
        frameRateSection_->setVisible(frameRate_->menuAction()->isVisible());
        videoFormatSection_->setVisible(videoFormat_->menuAction()->isVisible());
        cornerGroup_->buttons().constFirst()->parentWidget()->setVisible(stats_->isVisible());
    }

    DesktopViewer *viewer_;
    QPushButton *anchor_;
    QPointer<QWidget> currentAnchor_;
    QMenu *menu_, *quality_, *frameRate_, *videoFormat_;
    QAction *stats_;
    QScrollArea *scroll_;
    QWidget *qualitySection_, *frameRateSection_, *videoFormatSection_;
    QButtonGroup *bitrateGroup_ = nullptr;
    QLabel *qualityResolution_, *qualityNotice_, *frameRateNotice_, *videoFormatNotice_;
    QButtonGroup *cornerGroup_;
    QList<ActionControl> controls_;
    QList<PopupSwitch *> switches_;
    bool dark_ = false;
};

class StatsValueLabel final : public QLabel {
  public:
    using QLabel::QLabel;

    int heightForWidth(int width) const override
    {
        QTextLayout textLayout(text(), font(), this);
        return qCeil(reflow(textLayout, width));
    }

  protected:
    void paintEvent(QPaintEvent *) override
    {
        const auto area = contentsRect();
        QTextLayout textLayout(text(), font(), this);
        const qreal height = reflow(textLayout, area.width());
        QPainter painter(this);
        painter.setPen(palette().color(foregroundRole()));
        textLayout.draw(&painter, QPointF(area.x(), area.y() + (area.height() - height) / 2));
    }

  private:
    static qreal reflow(QTextLayout &textLayout, int width)
    {
        QTextOption option;
        option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        textLayout.setTextOption(option);
        qreal height = 0;
        textLayout.beginLayout();
        for (auto line = textLayout.createLine(); line.isValid(); line = textLayout.createLine()) {
            line.setLineWidth(qMax(1, width));
            line.setPosition(QPointF(0, height));
            height += line.height();
        }
        textLayout.endLayout();
        return height;
    }
};

class StatsTrend final : public QWidget {
    Q_DECLARE_TR_FUNCTIONS(StatsTrend)
  public:
    explicit StatsTrend(QWidget *parent) : QWidget(parent)
    {
        setObjectName("statsTrend");
        setAccessibleName(tr("视频码率和延迟趋势"));
        setFont(numericFont());
        setFixedHeight(38);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    }

    void clear()
    {
        next_ = count_ = 0;
        updatePeaks();
    }

    void append(double mbps, std::optional<double> delay)
    {
        samples_[std::size_t(next_)] = {mbps, delay};
        next_ = (next_ + 1) % capacity;
        count_ = qMin(count_ + 1, capacity);
        updatePeaks();
    }

  protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const QColor bitrateColor("#8DE3E4"), delayColor("#FFC77A");
        const auto rate = tr("峰值 %1").arg(formatMetric(bitratePeak_, QStringLiteral(" Mbps"), 1));
        const auto delay = tr("峰值 %1").arg(formatMetric(delayPeak_, QStringLiteral(" ms"), 1));
        const int textWidth = qMax(fontMetrics().horizontalAdvance(rate), fontMetrics().horizontalAdvance(delay));
        const int labelWidth = qMin(textWidth, width() / 2);
        const QRect label(width() - labelWidth, 0, labelWidth, height() / 2);
        painter.setPen(bitrateColor);
        painter.drawText(label, Qt::AlignRight | Qt::AlignVCenter, rate);
        painter.setPen(delayColor);
        painter.drawText(label.translated(0, label.height()), Qt::AlignRight | Qt::AlignVCenter, delay);

        const QRectF plot(1, 3, width() - labelWidth - 12, height() - 6);
        if (plot.width() <= 0)
            return;
        painter.setPen(QColor(255, 255, 255, 52));
        for (int i = 0; i < 3; ++i) {
            const qreal y = plot.top() + i * plot.height() / 2;
            painter.drawLine(QLineF(plot.left(), y, plot.right(), y));
        }

        drawSeries(painter, plot, bitrateColor, &Sample::mbps, bitratePeak_.value_or(0));
        drawSeries(painter, plot, delayColor, &Sample::delay, delayPeak_.value_or(0));
    }

  private:
    static constexpr int capacity = 30;
    struct Sample {
        std::optional<double> mbps, delay;
    };

    const Sample &sample(int index) const
    {
        return samples_[std::size_t((next_ + capacity - count_ + index) % capacity)];
    }

    void updatePeaks()
    {
        bitratePeak_.reset();
        delayPeak_.reset();
        for (int i = 0; i < count_; ++i) {
            const auto &point = sample(i);
            bitratePeak_ = qMax(bitratePeak_, point.mbps);
            delayPeak_ = qMax(delayPeak_, point.delay);
        }
        setAccessibleDescription(tr("视频码率峰值 %1，延迟峰值 %2")
                                     .arg(formatMetric(bitratePeak_, QStringLiteral(" Mbps"), 1),
                                          formatMetric(delayPeak_, QStringLiteral(" ms"), 1)));
        update();
    }

    void drawSeries(QPainter &painter, const QRectF &plot, const QColor &color,
                    std::optional<double> Sample::*metric, double peak) const
    {
        const qreal scale = plot.height() / qMax(1.0, peak);
        QPainterPath path;
        bool connected = false;
        QPointF last;
        for (int i = 0; i < count_; ++i) {
            const auto value = sample(i).*metric;
            if (!value) {
                connected = false;
                continue;
            }
            last = QPointF(plot.left() + plot.width() * (capacity - count_ + i) / (capacity - 1),
                           plot.bottom() - *value * scale);
            if (connected)
                path.lineTo(last);
            else
                path.moveTo(last);
            connected = true;
        }
        painter.setPen(QPen(color, 1.3, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.drawPath(path);
        if (connected)
            painter.drawPoint(last);
    }

    std::array<Sample, capacity> samples_;
    int next_ = 0, count_ = 0;
    std::optional<double> bitratePeak_, delayPeak_;
};

class StatsOverlay final : public QWidget {
    Q_DECLARE_TR_FUNCTIONS(StatsOverlay)
  public:
    explicit StatsOverlay(QWidget *parent)
        : QWidget(parent, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowDoesNotAcceptFocus |
                              Qt::WindowTransparentForInput | Qt::NoDropShadowWindowHint)
    {
        setObjectName("statsOverlay");
        setAccessibleName(tr("连接具体信息"));
        setAttribute(Qt::WA_TranslucentBackground);
        setAttribute(Qt::WA_ShowWithoutActivating);
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setFocusPolicy(Qt::NoFocus);
        auto *grid = new QGridLayout(this);
        grid->setContentsMargins(12, 9, 12, 9);
        grid->setHorizontalSpacing(14);
        grid->setVerticalSpacing(2);
        grid->setColumnStretch(1, 1);
        grid->setSizeConstraint(QLayout::SetNoConstraint);
        const QStringList titles{
            tr("连接协议"), tr("对端地址"), tr("加密套件"), tr("实时速度"), tr("视频码率"), tr("帧率"),
            tr("延迟 / 抖动 / 丢包"), tr("编码协议"), tr("解码协议"), tr("音频协议"), tr("连接路径")};
        auto labelFont = font();
        labelFont.setPixelSize(12);
        const auto mono = numericFont();
        for (qsizetype i = 0; i < titles.size(); ++i) {
            auto *name = new QLabel(titles[i], this);
            titles_.append(name);
            name->setFont(labelFont);
            name->setStyleSheet("color: #C4CDD9;");
            grid->addWidget(name, int(i), 0, Qt::AlignTop);
            auto *value = new StatsValueLabel(this);
            values_.append(value);
            value->setFont(mono);
            value->setTextFormat(Qt::PlainText);
            value->setStyleSheet("color: #FFFFFF;");
            value->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
            value->setWordWrap(true);
            grid->addWidget(value, int(i), 1);
        }
        titles_.last()->hide();
        values_.last()->hide();
        trend_ = new StatsTrend(this);
        grid->addWidget(trend_, int(titles.size()), 0, 1, 2);
    }

    void clearTrend() { trend_->clear(); }

    void setStats(const ConnectionStats &stats, bool pictureShown)
    {
        const QString unavailable = QStringLiteral("—");
        const bool wan = stats.route.internet();
        titles_.last()->setVisible(true);
        values_.last()->setVisible(true);
        titles_[1]->setText(wan ? tr("对端设备 ID") : tr("对端地址"));
        auto protocol = stats.tlsVersion;
        if (!protocol.isEmpty()) {
            protocol += wan ? QStringLiteral(" + SRTP") : QStringLiteral(" + SRTP/UDP");
            if (stats.peer.address.protocol() == QAbstractSocket::IPv4Protocol)
                protocol += tr(" · 局域网 IPv4");
            else if (stats.peer.address.protocol() == QAbstractSocket::IPv6Protocol)
                protocol += tr(" · 局域网 IPv6");
        }
        const bool still = stats.framesPerSecond == 0 && pictureShown;
        auto frameRate = still ? tr("0 fps（静止保持）") : tr("%1 fps").arg(stats.framesPerSecond);
        if (stats.targetFrameRate > 0) {
            if (!still)
                frameRate += tr(" / %1 fps").arg(stats.targetFrameRate);
            else if (stats.targetFrameRate != stats.frameRateLimit)
                frameRate += tr(" · 当前目标 %1 fps").arg(stats.targetFrameRate);
            if (stats.frameRateLimit > 0 && (still || stats.targetFrameRate != stats.frameRateLimit))
                frameRate += tr(" · 上限 %1 fps").arg(stats.frameRateLimit);
        }
        if (!stats.frameSize.isEmpty())
            frameRate += tr(" · %1 × %2").arg(stats.frameSize.width()).arg(stats.frameSize.height());
        const auto codec = stats.codec == VideoCodec::HEVC ? QStringLiteral("HEVC") : QStringLiteral("H.264");
        const auto format = stats.codec == VideoCodec::HEVC
            ? codec + (stats.chroma == VideoChroma::YUV444 ? QStringLiteral(" 4:4:4") : QStringLiteral(" 4:2:0")) : codec;
        QString encoder = tr("%1 硬件编码").arg(format);
        if (stats.peerOS == DesktopOS::macOS)
            encoder = tr("%1 硬编 (VideoToolbox)").arg(format);
        else if (stats.peerOS == DesktopOS::windows)
            encoder = tr("%1 硬编 (Media Foundation)").arg(format);
        const auto decoder = localOS() == DesktopOS::macOS ? tr("%1 硬解 (VideoToolbox · Metal)").arg(codec)
                                                          : tr("%1 硬解 (Media Foundation · D3D11)").arg(codec);
        // 仅当启用人工码率上限时追加展示，自动档保持原有监控文本格式完全不变。
        auto video = stats.bitrateLimitMbps > 0
            ? tr("%1 / 上限 %2 Mbps · %3").arg(formatBitrate(stats.videoBitsPerSecond))
                  .arg(stats.bitrateLimitMbps).arg(qualityText(stats.quality))
            : tr("%1 · %2").arg(formatBitrate(stats.videoBitsPerSecond), qualityText(stats.quality));
        if (stats.adaptiveReduced)
            video += tr(" · 自适应降档");
        const auto pathText = !wan ? tr("局域网直连 (LAN)")
            : stats.route.route == ConnectionRoute::DirectPort ? tr("互联网 · 固定端口直连")
            : stats.route.route == ConnectionRoute::Direct ? tr("互联网 · P2P 直连")
                                                           : tr("互联网 · 加密中继");
        const QStringList lines{
            protocol.isEmpty() ? unavailable : protocol,
            wan ? InternetAccess::formatId(stats.route.peerId) : stats.peer.port ? formatEndpoint(stats.peer) : unavailable,
            stats.cipherSuite.isEmpty() ? unavailable : stats.cipherSuite,
            formatSpeed(stats.mediaBytesPerSecond),
            video, frameRate, networkMetrics(stats), encoder, decoder,
            stats.audioEnabled ? tr("Opus 48kHz (SRTP)") : tr("未开启"),
            pathText};
        for (qsizetype i = 0; i < lines.size(); ++i)
            values_[i]->setText(lines[i]);
        const auto delay = networkDelay(stats);
        if (!stats.tlsVersion.isEmpty() || stats.videoBitsPerSecond || delay)
            trend_->append(double(stats.videoBitsPerSecond) / 1000000.0, delay);
    }

    void placeIn(const QRect &area, StatsCorner corner)
    {
        auto *grid = static_cast<QGridLayout *>(layout());
        int titleWidth = 0, valueWidth = 0;
        for (qsizetype i = 0; i < values_.size(); ++i) {
            titleWidth = qMax(titleWidth, grid->itemAtPosition(int(i), 0)->sizeHint().width());
            const auto *value = values_[i];
            valueWidth = qMax(valueWidth, value->fontMetrics().size(Qt::TextSingleLine, value->text()).width());
        }
        const auto margins = grid->contentsMargins();
        const int naturalWidth = margins.left() + titleWidth + grid->horizontalSpacing() + valueWidth + margins.right();
        const int width = qMin(qMin(area.width(), 380), naturalWidth);
        const QSize targetSize(width, qMin(area.height(), grid->totalHeightForWidth(width)));
        auto origin = area.topLeft();
        if (corner == StatsCorner::TopRight || corner == StatsCorner::BottomRight)
            origin.setX(area.right() + 1 - targetSize.width());
        if (corner == StatsCorner::BottomLeft || corner == StatsCorner::BottomRight)
            origin.setY(area.bottom() + 1 - targetSize.height());
        if (size() != targetSize)
            resize(targetSize);
        if (pos() != origin)
            move(origin);
    }

  protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(QColor(255, 255, 255, 36));
        p.setBrush(QColor(32, 36, 44, 200));
        p.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 10, 10);
    }

  private:
    QList<QLabel *> titles_, values_;
    StatsTrend *trend_;
};

struct DesktopViewer::RemoteCursorCache {
    CursorShapeCache<QPair<quint64, qreal>, QCursor> rendered;
    std::optional<CursorShape> active;
};

DesktopViewer::DesktopViewer(QWidget *parent, bool interactive, bool rich, const QList<QAction *> &cursorActions,
                             QAction *macKeysAction, QAction *physicalKeysAction, QAction *naturalScrollAction)
    : QDialog(parent, Qt::Window | Qt::WindowTitleHint | Qt::WindowSystemMenuHint |
                          Qt::WindowMinMaxButtonsHint | Qt::WindowCloseButtonHint),
      surface_(new InputWindow(interactive)),
      remoteCursors_(std::make_unique<RemoteCursorCache>())
{
    column_ = new QVBoxLayout(this);
    column_->setContentsMargins(0, 0, 0, 0);
    column_->setSpacing(0);
    // 原生渲染器独占视频表面，Qt 控件布置在视频区之外。
    pages_ = new QStackedWidget(this);
    picturePage_ = new QWidget(pages_);
    auto picturePalette = picturePage_->palette();
    picturePalette.setColor(QPalette::Window, Qt::black);
    picturePage_->setPalette(picturePalette);
    picturePage_->setAutoFillBackground(true);
    auto *grid = new QGridLayout(picturePage_);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setSpacing(0);
    grid->setColumnStretch(0, 1);
    grid->setRowStretch(0, 1);
    video_ = QWidget::createWindowContainer(surface_, picturePage_);
    video_->setObjectName("videoContainer");
    video_->setFocusPolicy(interactive ? Qt::StrongFocus : Qt::NoFocus);
    video_->setMouseTracking(true);
    video_->setMinimumSize(320, 180);
    grid->addWidget(video_, 0, 0);
    horizontal_ = new QScrollBar(Qt::Horizontal, picturePage_);
    horizontal_->setObjectName("horizontalPan");
    vertical_ = new QScrollBar(Qt::Vertical, picturePage_);
    horizontal_->setAccessibleName(tr("水平查看画面"));
    vertical_->setAccessibleName(tr("垂直查看画面"));
    grid->addWidget(horizontal_, 1, 0);
    grid->addWidget(vertical_, 0, 1);
    for (auto *bar : {horizontal_, vertical_}) {
        bar->hide();
        bar->setFocusPolicy(Qt::NoFocus);
        connect(bar, &QScrollBar::valueChanged, this, &DesktopViewer::applyViewport);
    }
    pages_->addWidget(picturePage_);
    auto *offline = new QWidget(pages_);
    offline->setMouseTracking(true);
    auto *actions = new QVBoxLayout(offline);
    interrupted_ = new QLabel(offline);
    interrupted_->setTextFormat(Qt::PlainText);
    interrupted_->setWordWrap(true);
    retry_ = new QPushButton(tr("重新连接"), offline);
    retry_->setAutoDefault(false);
    actions->addStretch();
    actions->addWidget(interrupted_, 0, Qt::AlignCenter);
    actions->addWidget(retry_, 0, Qt::AlignCenter);
    actions->addStretch();
    pages_->addWidget(offline);
    auto *recovery = new QWidget(pages_);
    recovery->setObjectName("internetRecovery");
    auto *center = new QHBoxLayout(recovery);
    recoveryCard_ = new QWidget(recovery);
    recoveryCard_->setObjectName("internetRecoveryCard");
    recovery->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    recoveryCard_->setMaximumWidth(424);
    recoveryCard_->setFixedHeight(214);
    center->addStretch(1);
    center->addWidget(recoveryCard_, 1000, Qt::AlignVCenter);
    center->addStretch(1);
    auto *panel = new QVBoxLayout(recoveryCard_);
    panel->setContentsMargins(24, 18, 24, 18);
    panel->setSpacing(10);
    recoveryIcon_ = new QLabel(recoveryCard_);
    recoveryIcon_->setAlignment(Qt::AlignCenter);
    recoveryIcon_->setFixedSize(36, 36);
    panel->addWidget(recoveryIcon_, 0, Qt::AlignCenter);
    recoveryTitle_ = new QLabel(recoveryCard_);
    recoveryTitle_->setObjectName("internetRecoveryTitle");
    recoveryTitle_->setAlignment(Qt::AlignCenter);
    recoveryTitle_->setTextFormat(Qt::PlainText);
    panel->addWidget(recoveryTitle_);
    recoveryDetail_ = new QLabel(recoveryCard_);
    recoveryDetail_->setTextFormat(Qt::PlainText);
    recoveryDetail_->setWordWrap(true);
    recoveryDetail_->setAlignment(Qt::AlignCenter);
    panel->addWidget(recoveryDetail_);
    auto *buttons = new QHBoxLayout;
    buttons->addStretch();
    recoveryCancel_ = new QPushButton(recoveryCard_);
    recoveryCancel_->setObjectName("cancelRecovery");
    recoveryRetry_ = new QPushButton(tr("重试连接"), recoveryCard_);
    recoveryRetry_->setObjectName("retryInternet");
    buttons->addWidget(recoveryCancel_);
    buttons->addWidget(recoveryRetry_);
    buttons->addStretch();
    panel->addLayout(buttons);
    connect(recoveryRetry_, &QPushButton::clicked, this, &DesktopViewer::reconnectRequested);
    connect(recoveryCancel_, &QPushButton::clicked, this, [this] {
        if (recoveryRetry_->isHidden())
            emit cancelRecoveryRequested();
        else
            close();
    });
    pages_->addWidget(recovery);
    column_->addWidget(pages_, 1);
    connect(retry_, &QPushButton::clicked, this, &DesktopViewer::reconnectRequested);
    auto *header = header_ = new QWidget(this);
    header->setObjectName("viewerHeader");
    header->setFixedHeight(40);
    // 顶栏的最小宽度随按钮内容变化，空间不足时先收缩标签和可省略的文字。
    header->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    header->setAttribute(Qt::WA_StyledBackground);
    auto *row = new QHBoxLayout(header);
#ifdef Q_OS_WIN
    // Windows 全屏快捷键占宽较大，按设计稿的逻辑像素排版，保留窄窗口的切屏空间。
    auto headerFont = header->font();
    headerFont.setPixelSize(12);
    header->setFont(headerFont);
    row->setContentsMargins(4, 0, 4, 0);
    row->setSpacing(3);
#else
    row->setContentsMargins(10, 0, 8, 0);
    row->setSpacing(6);
#endif
    auto *identity = new QHBoxLayout;
    identity->setSpacing(5);
    auto *appIcon = new QLabel(header);
    const QIcon icon(":/icons/wwmm.png");
    const auto applicationIcon = QApplication::windowIcon();
    setWindowIcon(applicationIcon.isNull() ? icon : applicationIcon);
    appIcon->setPixmap(icon.pixmap(QSize(18, 18), 2));
    appIcon->setFixedSize(18, 18);
    identity->addWidget(appIcon, 0, Qt::AlignVCenter);
    peerLabel_ = new ElidedLabel(header);
    peerLabel_->setObjectName("peerName");
    peerLabel_->setMaximumWidth(136);
    peerLabel_->hide();
    identity->addWidget(peerLabel_);
    shield_ = new QLabel(header);
    shield_->setFixedSize(16, 16);
    shield_->setToolTip(tr("端到端加密：桌面控制使用 TLS，媒体使用 SRTP，只有已配对的设备可以解密。"));
    shield_->setAccessibleName(tr("端到端加密"));
    identity->addWidget(shield_, 0, Qt::AlignVCenter);
    row->addLayout(identity);
    connect(this, &QWidget::windowTitleChanged, this, [this] { setPeerName(peerName_); });

    displayTabs_ = new DisplayTabs(header);
    displayTabs_->setObjectName("displayTabs");
    displayTabs_->setAccessibleName(tr("远端显示器"));
    displayTabs_->setDrawBase(false);
    displayTabs_->setExpanding(false);
    displayTabs_->setUsesScrollButtons(true);
    displayTabs_->setElideMode(Qt::ElideRight);
    displayTabs_->setMinimumWidth(40);
    displayTabs_->setIconSize({16, 16});
    displayTabs_->setFocusPolicy(Qt::TabFocus);
    row->addWidget(displayTabs_, 1, Qt::AlignBottom);
    connect(displayTabs_, &QTabBar::currentChanged, this, [this](int index) {
        const auto id = displayTabs_->tabData(index).toULongLong();
        {
            const QSignalBlocker block(displayTabs_);
            displayTabs_->setCurrentIndex(selectedTab_);
        }
        if (id)
            requestDisplay(id);
    });

    networkSignal_ = new QLabel(header);
    networkSignal_->setObjectName("networkSignal");
    networkSignal_->setFixedSize(16, 16);
    row->addWidget(networkSignal_, 0, Qt::AlignVCenter);
    routeBadge_ = new QLabel(header);
    routeBadge_->setObjectName("internetRoute");
    routeBadge_->setFixedHeight(22);
    routeBadge_->hide();
    row->addWidget(routeBadge_, 0, Qt::AlignVCenter);
    sessionTime_ = new ElidedLabel(header);
    sessionTime_->setObjectName("sessionDuration");
    sessionTime_->setFont(numericFont());
    sessionTime_->setAccessibleName(tr("会话持续时间"));
    row->addWidget(sessionTime_);
    sessionTimer_.setTimerType(Qt::PreciseTimer);
    sessionTimer_.setInterval(1000);
    connect(&sessionTimer_, &QTimer::timeout, this, &DesktopViewer::updateSessionTime);
    status_ = new ElidedLabel(header);
    status_->setObjectName("viewerStatus");
    status_->setMaximumWidth(520);
    row->addWidget(status_);
    noticeTimer_.setSingleShot(true);
    connect(&noticeTimer_, &QTimer::timeout, this, [this] { setStatus({}); });
    connect(surface_, &InputWindow::preeditChanged, this, [this](const QString &text) {
        preedit_ = text;
        updateStatus();
    });
    connect(surface_, &InputWindow::firstPictureShown, this, &DesktopViewer::pictureShown);
    // 交互控制时，大写指示灯紧挨全屏按钮的左侧。
    if (interactive) {
        quickActions_ = new QPushButton(tr("快捷操作 ▾"), header);
        quickActions_->setObjectName("quickActionsButton");
        quickActions_->setToolTip(tr("向远端发送快捷命令或文件"));
        quickActions_->setAutoDefault(false);
        quickActions_->setIconSize({16, 16});
        quickActions_->setCursor(Qt::PointingHandCursor);
        row->addWidget(quickActions_);
        capsLockButton_ = new HeaderCapsLockButton(header);
        row->addWidget(capsLockButton_);
        connect(capsLockButton_, &QPushButton::clicked, this, [this] {
            emit capsLockToggleRequested();
            focusVideo();
        });
    }
    headerFullScreen_ = new HeaderFullScreenButton(header);
#ifdef Q_OS_WIN
    if (!interactive) {
        // Ctrl+Shift+F 的键帽在只读窄窗里可以收起，按钮本身仍能完整操作。
        headerFullScreen_->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
        headerFullScreen_->setMinimumWidth(headerFullScreen_->iconSize().width() +
                                            headerFullScreen_->fontMetrics().horizontalAdvance(tr("全屏")) + 22);
        header->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    }
#endif
    row->addWidget(headerFullScreen_);

    controlCenter_ = new QPushButton(tr("控制中心"), header);
    controlCenter_->setObjectName("controlCenterButton");
    controlCenter_->setAutoDefault(false);
    controlCenter_->setIconSize({16, 16});
    controlCenter_->setCursor(Qt::PointingHandCursor);
    row->addWidget(controlCenter_);
    // 这些按钮共用自绘边框和内边距，按控件矩形分配空间。
    QPushButton *const headerButtons[]{quickActions_, capsLockButton_, headerFullScreen_, controlCenter_};
    for (auto *button : headerButtons)
        if (button)
            button->setAttribute(Qt::WA_LayoutUsesWidgetRect);
    column_->insertWidget(0, header);
    connect(surface_, &InputWindow::keyboardReleaseRequested, this, [this] {
        if (isFullScreen())
            openControlCenter(fullscreenBall_->isVisible() ? fullscreenBall_ : nullptr);
        else
            controlCenter_->setFocus(Qt::OtherFocusReason);
    });
    connect(surface_, &InputWindow::toggleFullScreenRequested, this, &DesktopViewer::toggleFullScreen);
    connect(surface_, &InputWindow::keyboardGrabFailed, this, [this] {
        setStatus(tr("Windows 未能接管系统快捷键。请切出后重新点入远控画面。"));
    });
    auto *menu = menu_ = new QMenu(controlCenter_);
    menu->setToolTipsVisible(true);
    menu->addSection(tr("显示与画面"));
    displays_ = menu->addMenu(tr("远端显示器"));
    displays_->setObjectName("displayMenu");
    connect(displays_, &QMenu::triggered, this, [this](QAction *action) {
        action->setChecked(action->data() == displayTabs_->tabData(selectedTab_));
        requestDisplay(action->data().toULongLong());
    });
    quality_ = menu->addMenu(tr("最高画质"));
    quality_->setObjectName("qualityMenu");
    quality_->setToolTipsVisible(true);
    auto *qualities = new QActionGroup(quality_);
    // 画质档位依次包含 720p、1080p、1440p 与 4K，与控制中心浮窗按钮一一对应。
    for (const auto q : {VideoQuality::HD, VideoQuality::FullHD, VideoQuality::QHD, VideoQuality::UHD}) {
        auto *action = quality_->addAction(QString{});
        action->setCheckable(true);
        action->setData(int(q));
        if (q == VideoQuality::UHD)
            action->setToolTip(tr("原画（最高 4K）"));
        qualities->addAction(action);
    }
    connect(quality_, &QMenu::triggered, this, [this](QAction *action) {
        emit qualityRequested(VideoQuality(action->data().toInt()));
        focusVideo();
    });
    frameRate_ = menu->addMenu(tr("帧率上限"));
    frameRate_->setObjectName("frameRateMenu");
    auto *rates = new QActionGroup(frameRate_);
    for (int fps : {30, 60, 120}) {
        auto *action = frameRate_->addAction(tr("%1 fps").arg(fps));
        action->setCheckable(true);
        action->setData(fps);
        rates->addAction(action);
    }
    connect(frameRate_, &QMenu::triggered, this, [this](QAction *action) {
        emit frameRateRequested(action->data().toInt());
        focusVideo();
    });
    videoFormat_ = menu->addMenu(tr("视频编码"));
    videoFormat_->setObjectName("videoFormatMenu");
    videoFormat_->setToolTipsVisible(true);
    auto *formats = new QActionGroup(videoFormat_);
    for (int i = 0; const auto &format : videoFormats) {
        auto *action = videoFormat_->addAction(QString::fromLatin1(format.label));
        action->setCheckable(true);
        action->setData(i++);
        formats->addAction(action);
    }
    connect(videoFormat_, &QMenu::triggered, this, [this](QAction *action) {
        const auto &format = videoFormats[std::size_t(action->data().toInt())];
        emit videoFormatRequested(format.codec, format.chroma);
        focusVideo();
    });
    auto *scale = new QActionGroup(menu);
    fit_ = menu->addAction(tr("适应窗口"));
    original_ = menu->addAction(tr("原始像素（1:1）"));
    original_->setObjectName("originalPixels");
    for (auto *action : {fit_, original_}) {
        action->setCheckable(true);
        scale->addAction(action);
    }
    fit_->setChecked(true);
    connect(original_, &QAction::toggled, this, &DesktopViewer::updateViewport);
    connect(scale, &QActionGroup::triggered, this, &DesktopViewer::focusVideo);
    fullScreen_ = menu->addAction(tr("全屏"));
    fullScreen_->setObjectName("toggleFullScreen");
    connect(fullScreen_, &QAction::triggered, this, &DesktopViewer::toggleFullScreen);
    connect(headerFullScreen_, &QPushButton::clicked, fullScreen_, &QAction::trigger);

    fullscreenBallAction_ = menu->addAction(tr("全屏悬浮球"));
    fullscreenBallAction_->setObjectName("toggleFullscreenBall");
    fullscreenBallAction_->setCheckable(true);
    fullscreenBallAction_->setChecked(QSettings().value(fullscreenBallSetting, true).toBool());
    fullscreenBallAction_->setToolTip(tr("全屏模式下显示灰色半透明悬浮球，点击可打开完整控制中心"));
    connect(fullscreenBallAction_, &QAction::toggled, this, [this](bool enabled) {
        QSettings().setValue(fullscreenBallSetting, enabled);
        updateFullscreenBall();
    });
    connect(fullscreenBallAction_, &QAction::triggered, this, &DesktopViewer::focusVideo);

    if (interactive || !cursorActions.isEmpty())
        menu->addSection(tr("输入与鼠标"));
    menu->addActions(cursorActions);
    for (auto *action : cursorActions)
        connect(action, &QAction::triggered, this, [this, interactive] {
            if (interactive && isActiveWindow())
                focusVideo();
        });
    if (interactive) {
        if (macKeysAction)
            menu->addAction(macKeysAction);
        if (physicalKeysAction) {
            menu->addAction(physicalKeysAction);
            surface_->setPhysicalKeyPassthrough(physicalKeysAction->isChecked());
            connect(physicalKeysAction, &QAction::toggled, surface_, &InputWindow::setPhysicalKeyPassthrough);
            connect(physicalKeysAction, &QAction::triggered, this, [this] {
                if (isActiveWindow())
                    focusVideo();
            });
        }
        shortcuts_ = menu->addMenu(tr("快捷组合键"));
        shortcuts_->setObjectName("remoteShortcutsMenu");
        auto addShortcut = [this](const QString &label, RemoteShortcut shortcut) {
            shortcuts_->addAction(label, this, [this, shortcut] {
                emit remoteShortcutRequested(shortcut);
                if (shortcut == RemoteShortcut::SwitchApp)
                    emit switchRequested();
                focusVideo();
            });
        };
        addShortcut(tr("切换远端应用"), RemoteShortcut::SwitchApp);
        addShortcut(tr("锁定屏幕"), RemoteShortcut::LockScreen);
        addShortcut(tr("系统搜索"), RemoteShortcut::Search);
        addShortcut(tr("调度中心 / 任务视图"), RemoteShortcut::Overview);
        addShortcut(tr("显示桌面"), RemoteShortcut::ShowDesktop);
    }
    collaboration_ = menu->addSection(tr("声音与协同"));
    sound_ = menu->addAction(tr("远端声音"));
    sound_->setObjectName("remoteSound");
    sound_->setCheckable(true);
    connect(sound_, &QAction::triggered, this, [this](bool enabled) {
        emit soundRequested(enabled);
        focusVideo();
    });
    monitoring_ = menu->addSection(tr("监控信息"));
    stats_ = menu->addAction(tr("查看连接具体信息"));
    stats_->setObjectName("toggleStatsOverlay");
    stats_->setCheckable(true);
    stats_->setChecked(QSettings().value(statsSetting, false).toBool());
    bool cornerOk = false;
    const int corner = QSettings().value(statsCornerSetting, int(StatsCorner::TopLeft)).toInt(&cornerOk);
    if (cornerOk && corner >= int(StatsCorner::TopLeft) && corner <= int(StatsCorner::BottomRight))
        statsCorner_ = StatsCorner(corner);
    statsOverlay_ = new StatsOverlay(this);
    connect(pages_, &QStackedWidget::currentChanged, this, &DesktopViewer::updateStatsOverlay);
    connect(stats_, &QAction::toggled, this, [this](bool enabled) {
        QSettings().setValue(statsSetting, enabled);
        updateStatsOverlay();
    });
    connect(stats_, &QAction::triggered, this, &DesktopViewer::focusVideo);
    menu->addSeparator();
    auto *end = menu->addAction(interactive ? tr("结束控制") : tr("结束查看"));
    connect(end, &QAction::triggered, this, &QDialog::accept);

    if (naturalScrollAction) {
        surface_->setNaturalScroll(naturalScrollAction->isChecked());
        connect(naturalScrollAction, &QAction::toggled, surface_, &InputWindow::setNaturalScroll);
    }
    popup_ = new ControlCenterPopup(this, controlCenter_, {
        .quality = quality_, .frameRate = frameRate_, .videoFormat = videoFormat_,
        .fit = fit_, .original = original_, .fullscreen = fullScreen_, .fullscreenBall = fullscreenBallAction_,
        .sound = sound_, .localCursor = cursorActions.value(0), .remoteCursor = cursorActions.value(1),
        .dynamicCursor = interactive ? cursorActions.value(2) : nullptr,
        .macKeys = interactive ? macKeysAction : nullptr, .physicalKeys = interactive ? physicalKeysAction : nullptr,
        .naturalScroll = interactive ? naturalScrollAction : nullptr,
        .stats = stats_, .end = end});
    connect(controlCenter_, &QPushButton::clicked, this, [this] {
        if (quickActionsPopup_)
            quickActionsPopup_->hide();
        openControlCenter(controlCenter_);
    });
    if (quickActions_ && shortcuts_) {
        quickActionsPopup_ = new QuickActionsPopup(this, quickActions_, shortcuts_);
        quickActionsPopup_->setPeerOS(peerOS_);
        connect(quickActions_, &QPushButton::clicked, this, [this] {
            popup_->hide();
            quickActionsPopup_->open();
        });
    }
    fullscreenBall_ = new FullscreenBall(this, [this] {
        if (popup_->isVisible())
            popup_->hide();
        else
            openControlCenter(fullscreenBall_);
    });
    QObject *const observed[]{surface_, video_, offline, header_, quickActions_, controlCenter_,
                              fullscreenBall_, quickActionsPopup_, popup_, menu_};
    for (auto *object : observed)
        if (object)
            object->installEventFilter(this);
    connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged, this, &DesktopViewer::updateTheme);

    auto *layoutTimer = new QTimer(this);
    layoutTimer->setSingleShot(true);
    auto resized = [layoutTimer] { layoutTimer->start(0); };
    connect(surface_, &QWindow::widthChanged, this, resized);
    connect(surface_, &QWindow::heightChanged, this, resized);
    connect(surface_, &InputWindow::pixelRatioChanged, this, resized);
    connect(surface_, &InputWindow::pixelRatioChanged, this, [this] {
        if (remoteCursors_->active && remoteCursors_->active->visible)
            setRemoteCursorShape(*remoteCursors_->active);
    });
    connect(surface_, &InputWindow::pictureSizeChanged, this, [this] {
        frameSize_ = surface_->pictureSize();
        updateQualityResolution();
        updateViewport();
    });
    connect(layoutTimer, &QTimer::timeout, this, [this] {
        updateViewport();
        updateStatsOverlay();
    });
    connect(surface_, &InputWindow::fileDropped, this, &DesktopViewer::fileDropped);
    connect(surface_, &InputWindow::filesDropped, this, &DesktopViewer::filesDropped);
    updateTheme();
    updateFullscreenButton();
    showDesktop(rich);
    resize(defaultViewerSize);
}

DesktopViewer::~DesktopViewer()
{
    saveViewState();
    auto *quickPopup = quickActionsPopup_;
    quickActionsPopup_ = nullptr;
    delete quickPopup;
    auto *popup = popup_;
    popup_ = nullptr;
    delete popup;
    auto *ball = fullscreenBall_;
    fullscreenBall_ = nullptr;
    delete ball;
}

void DesktopViewer::updateViewport()
{
    const auto picture = surface_->pictureSize();
    const auto page = picturePage_->size();
    const auto scale = surface_->devicePixelRatio();
    const int barWidth = vertical_->sizeHint().width(), barHeight = horizontal_->sizeHint().height();
    const bool original = original_->isChecked() && !picture.isEmpty();
    bool horizontal = original && picture.width() > qRound(page.width() * scale);
    const bool vertical = original && picture.height() > qRound((page.height() - (horizontal ? barHeight : 0)) * scale);
    horizontal = horizontal || (vertical && picture.width() > qRound((page.width() - barWidth) * scale));
    auto setBar = [](QScrollBar *bar, bool show, int span, int pixels) {
        QSignalBlocker block(bar);
        bar->setVisible(show);
        bar->setPageStep(span);
        bar->setRange(0, show ? qMax(0, pixels - span) : 0);
    };
    setBar(horizontal_, horizontal, qRound((page.width() - (vertical ? barWidth : 0)) * scale), picture.width());
    setBar(vertical_, vertical, qRound((page.height() - (horizontal ? barHeight : 0)) * scale), picture.height());
    applyViewport();
}

void DesktopViewer::applyViewport()
{
    surface_->setViewport({original_->isChecked(), {horizontal_->value(), vertical_->value()}});
    emit viewportChanged();
}

void DesktopViewer::captureWindowedGeometry()
{
    if (!windowedGeometryLocked_ && !isFullScreen() && !isMinimized())
        windowedGeometry_ = saveGeometry();
}

void DesktopViewer::saveViewState()
{
    if (peerKey_.isEmpty())
        return;
    captureWindowedGeometry();
    QSettings settings;
    settings.beginGroup(peerViewSettings(peerKey_));
    if (!windowedGeometry_.isEmpty())
        settings.setValue("geometry", windowedGeometry_);
    settings.setValue("originalPixels", original_->isChecked());
    settings.setValue("fullScreen", restoreFullScreen_ || isFullScreen());
}

void DesktopViewer::setViewerFullScreen(bool fullscreen)
{
    if (fullscreen == isFullScreen())
        return;
    if (fullscreen) {
        waitingForCocoaFullScreenExit_ = false;
        captureWindowedGeometry();
    }
    windowedGeometryLocked_ = true;
    setWindowState(windowState().setFlag(Qt::WindowFullScreen, fullscreen));
}

void DesktopViewer::finishFullScreenTransition()
{
    if (waitingForCocoaFullScreenExit_) {
        const auto *window = windowHandle();
        waitingForCocoaFullScreenExit_ = window && window->windowStates().testFlag(Qt::WindowFullScreen);
    }
    if (!windowedGeometryLocked_ || isFullScreen() || isMinimized() ||
        (waitingForCocoaFullScreenExit_ && isVisible()))
        return;
    // 恢复期间触发的移动和缩放也不能覆盖窗口模式的快照。
    if (windowedGeometry_.isEmpty() || !restoreGeometry(windowedGeometry_))
        resize(defaultViewerSize);
    waitingForCocoaFullScreenExit_ = false;
    windowedGeometryLocked_ = false;
    saveViewState();
}

void DesktopViewer::toggleFullScreen()
{
    const bool enterFullScreen = !restoreFullScreen_ && !isFullScreen();
    restoreFullScreen_ = false;
    setViewerFullScreen(enterFullScreen);
    saveViewState();
    if (pages_->currentWidget() == picturePage_)
        focusVideo();
}

void DesktopViewer::updateFullscreenButton()
{
    const bool fullscreen = isFullScreen();
    const auto text = fullscreen ? tr("退出全屏") : tr("全屏");
    const auto shortcut = toggleFullScreenShortcutText();
    const auto tooltip = QStringLiteral("%1 (%2)").arg(text, shortcut);
    fullScreen_->setText(text);
    fullScreen_->setToolTip(tooltip);
    headerFullScreen_->setText(text);
    headerFullScreen_->setToolTip(tooltip);
    headerFullScreen_->setAccessibleName(tooltip);
    headerFullScreen_->setIcon(headerIcon(fullscreen ? HeaderIcon::ExitFullScreen : HeaderIcon::EnterFullScreen,
                                          viewerTheme(darkTheme_.value_or(false))));
    headerFullScreen_->updateGeometry();
}

bool DesktopViewer::viewerIsActive() const
{
    if (isActiveWindow() || (popup_ && popup_->isVisible()) ||
        (quickActionsPopup_ && quickActionsPopup_->isVisible()))
        return true;
    const auto *focused = QGuiApplication::focusWindow();
    return focused &&
           (focused == windowHandle() || focused == surface_ ||
            (fullscreenBall_ && focused == fullscreenBall_->windowHandle()));
}

void DesktopViewer::updateFullscreenBall()
{
    if (!fullscreenBall_)
        return;
    const bool available = isFullScreen() && isVisible() && !isMinimized() && fullscreenBallAction_->isChecked();
    fullscreenBall_->setEnabled(available);
    const bool allowShow = viewerIsActive() || QGuiApplication::platformName() == "offscreen";
    if (!available || !allowShow) {
        fullscreenBall_->hide();
        return;
    }
    fullscreenBall_->placeIn(QRect(mapToGlobal(QPoint{}), size()));
    if (!fullscreenBall_->isVisible())
        fullscreenBall_->show();
}

bool DesktopViewer::event(QEvent *event)
{
    // 基类处理延迟删除或重入关闭时可能销毁查看器，返回后先确认对象仍存活。
    const QPointer<DesktopViewer> alive(this);
    const bool handled = QDialog::event(event);
    if (!alive || !popup_)
        return handled;
    switch (event->type()) {
    case QEvent::ApplicationPaletteChange:
    case QEvent::PaletteChange:
        updateTheme();
        break;
    case QEvent::WindowActivate:
        updateFullscreenBall();
        applyViewport();
        break;
    case QEvent::WindowDeactivate:
        saveViewState();
        // 延迟一帧再判断是否真的失活，避免焦点切到内嵌视频窗口 surface_ 或控制中心弹窗时误隐藏悬浮球。
        QTimer::singleShot(0, this, &DesktopViewer::updateFullscreenBall);
        break;
    default:
        break;
    }
    return handled;
}

bool DesktopViewer::eventFilter(QObject *object, QEvent *event)
{
    if (!popup_)
        return QDialog::eventFilter(object, event);
    const auto type = event->type();
    if (object == surface_ && type == QEvent::Expose && surface_->isExposed())
        applyViewport();
    if (object == windowHandle()) {
        if (type == QEvent::WindowStateChange && event->spontaneous()) {
            const auto previous = static_cast<QWindowStateChangeEvent *>(event)->oldState();
            const bool fullscreen = windowHandle()->windowStates().testFlag(Qt::WindowFullScreen);
            if (!fullscreen && previous.testFlag(Qt::WindowFullScreen)) {
                // Cocoa 退出动画结束后，再恢复窗口模式的几何。
                QTimer::singleShot(0, this, [this] {
                    waitingForCocoaFullScreenExit_ = false;
                    finishFullScreenTransition();
                });
            } else if (fullscreen && waitingForCocoaFullScreenExit_) {
                // 进入动画期间提交的退出请求可能要在原生全屏就绪后再提交一次。
                QTimer::singleShot(0, this, [this] {
                    if (waitingForCocoaFullScreenExit_ && isFullScreen()) {
                        setViewerFullScreen(false);
                        saveViewState();
                    }
                });
            }
        }
        return QDialog::eventFilter(object, event);
    }
    if (object == popup_ || object == quickActionsPopup_ || object == menu_) {
        if (type == QEvent::Show || type == QEvent::Hide) {
            const bool shown = type == QEvent::Show;
            if (object == popup_) {
                const bool fromBall = popup_->currentAnchor() == fullscreenBall_;
                controlCenter_->setDown(shown && !fromBall);
                if (fullscreenBall_)
                    fullscreenBall_->setActive(shown && fromBall);
            } else if (object == quickActionsPopup_ && quickActions_) {
                quickActions_->setDown(shown);
            }
            if (!shown) {
                QTimer::singleShot(0, this, [this] {
                    updateFullscreenBall();
                    if (isActiveWindow())
                        focusVideo();
                });
            }
        }
    } else if (object == controlCenter_) {
        if ((type == QEvent::Move || type == QEvent::Resize) && popup_->isVisible() &&
            popup_->currentAnchor() == controlCenter_)
            popup_->placeBelowButton();
    } else if (object == quickActions_) {
        if ((type == QEvent::Move || type == QEvent::Resize) && quickActionsPopup_ && quickActionsPopup_->isVisible())
            quickActionsPopup_->placeBelowButton();
    } else if (object == fullscreenBall_) {
        if ((type == QEvent::Move || type == QEvent::Resize) && popup_->isVisible() &&
            popup_->currentAnchor() == fullscreenBall_)
            popup_->placeBelowButton();
    }

    // 任意焦点状态下拦截 Cmd+Shift+F（Windows 为 Ctrl+Shift+F）切换全屏/窗口模式，不透传给远端。
    if (type == QEvent::ShortcutOverride || type == QEvent::KeyPress || type == QEvent::KeyRelease) {
        const auto *key = static_cast<QKeyEvent *>(event);
        if (isToggleFullScreenKey(*key)) {
            if (type == QEvent::KeyPress && !key->isAutoRepeat()) {
                if (object == surface_)
                    surface_->releaseInput();
                toggleFullScreen();
            }
            event->accept();
            return true;
        }
    }

    // 原生视频窗口会接收大部分按键。全屏时只在控制中心或菜单内处理本地切屏组合键。
    if (((object == surface_ && !isFullScreen()) || object == popup_ || object == quickActionsPopup_ ||
         object == menu_) &&
        (type == QEvent::ShortcutOverride || type == QEvent::KeyPress || type == QEvent::KeyRelease) &&
        displayTabs_->count() > 1 && displayTabs_->isEnabled()) {
        const auto *key = static_cast<QKeyEvent *>(event);
        if (const int step = displayKeyStep(*key)) {
            if (type == QEvent::KeyPress && !key->isAutoRepeat())
                cycleDisplay(step);
            event->accept();
            return true;
        }
    }
    return QDialog::eventFilter(object, event);
}

void DesktopViewer::moveEvent(QMoveEvent *event)
{
    QDialog::moveEvent(event);
    if (popup_) {
        captureWindowedGeometry();
        updateFullscreenBall();
        updateStatsOverlay();
        if (popup_->isVisible())
            popup_->placeBelowButton();
        if (quickActionsPopup_ && quickActionsPopup_->isVisible())
            quickActionsPopup_->placeBelowButton();
    }
}

void DesktopViewer::resizeEvent(QResizeEvent *event)
{
    QDialog::resizeEvent(event);
    if (popup_) {
        captureWindowedGeometry();
        updateFullscreenBall();
        updateStatsOverlay();
    }
}

void DesktopViewer::showEvent(QShowEvent *event)
{
    QDialog::showEvent(event);
    if (usesCocoaFullScreen() && windowHandle())
        windowHandle()->installEventFilter(this);
    if (std::exchange(restoreFullScreen_, false)) {
        if (windowedGeometry_.isEmpty())
            captureWindowedGeometry();
        windowedGeometryLocked_ = true;
        setViewerFullScreen(true);
        saveViewState();
    } else {
        captureWindowedGeometry();
    }
    updateFullscreenBall();
    updateStatsOverlay();
}

void DesktopViewer::hideEvent(QHideEvent *event)
{
    saveViewState();
    popup_->hide();
    if (quickActionsPopup_)
        quickActionsPopup_->hide();
    if (fullscreenBall_) {
        fullscreenBall_->hide();
        fullscreenBall_->setEnabled(false);
    }
    statsOverlay_->hide();
    QDialog::hideEvent(event);
}

void DesktopViewer::changeEvent(QEvent *event)
{
    QDialog::changeEvent(event);
    if (event->type() != QEvent::WindowStateChange || !popup_)
        return;
    const bool fullscreen = isFullScreen();
    const auto old = static_cast<QWindowStateChangeEvent *>(event)->oldState();
    const bool wasFullScreen = old.testFlag(Qt::WindowFullScreen);
    if (fullscreen != wasFullScreen) {
        windowedGeometryLocked_ = true;
        if (fullscreen && isVisible())
            restoreFullScreen_ = false;
        popup_->hide();
        if (quickActionsPopup_)
            quickActionsPopup_->hide();
        // 全屏后保持顶部栏隐藏，不再因鼠标移到顶部边缘弹出。
        updateFullscreenButton();
        header_->setVisible(!fullscreen);
        column_->activate();
        if (!fullscreen) {
            // 原生窗口仍处于全屏时，等 Cocoa 完成退出后再恢复几何。
            const auto *window = windowHandle();
            waitingForCocoaFullScreenExit_ = usesCocoaFullScreen() && isVisible() && !event->spontaneous() &&
                                            window && window->windowStates().testFlag(Qt::WindowFullScreen);
            saveViewState();
            if (waitingForCocoaFullScreenExit_)
                QTimer::singleShot(0, this, &DesktopViewer::finishFullScreenTransition);
            else
                finishFullScreenTransition();
        }
    }
    if (!isMinimized() && old.testFlag(Qt::WindowMinimized)) {
        applyViewport();
        if (windowedGeometryLocked_ && !fullscreen)
            QTimer::singleShot(0, this, &DesktopViewer::finishFullScreenTransition);
    }
    if (isMinimized()) {
        popup_->hide();
        if (quickActionsPopup_)
            quickActionsPopup_->hide();
    }
    updateFullscreenBall();
    updateStatsOverlay();
}

void DesktopViewer::keyPressEvent(QKeyEvent *event)
{
    if (isToggleFullScreenKey(*event)) {
        if (!event->isAutoRepeat())
            toggleFullScreen();
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_Escape && isFullScreen()) {
        toggleFullScreen();
        event->accept();
        return;
    }
    if (displayTabs_->count() > 1 && displayTabs_->isEnabled() &&
        (!isFullScreen() || (header_->isVisible() && header_->isAncestorOf(focusWidget())))) {
        if (const int step = displayKeyStep(*event)) {
            if (!event->isAutoRepeat())
                cycleDisplay(step);
            event->accept();
            return;
        }
    }
    QDialog::keyPressEvent(event);
}

void DesktopViewer::setDisplays(const QList<DesktopDisplay> &list, quint64 selected)
{
    const QSignalBlocker block(displayTabs_);
    if (displayList_ != list || displayTabs_->count() == 0) {
        static const QRegularExpression numbered(
            QStringLiteral(R"(^(?:(?:显示屏|显示器|屏幕)\s*\d+|(?:Display|Screen|Monitor)\s+\d+))"),
            QRegularExpression::CaseInsensitiveOption);
        const auto previous = QKeySequence(previousDisplayKey).toString(QKeySequence::NativeText);
        const auto next = QKeySequence(nextDisplayKey).toString(QKeySequence::NativeText);
        displayList_ = list;
        displays_->clear();
        while (displayTabs_->count())
            displayTabs_->removeTab(displayTabs_->count() - 1);
        for (int i = 0; i < int(list.size()); ++i) {
            const auto &d = list.at(i);
            const auto prefix = tr("显示屏 %1").arg(i + 1);
            const auto name = d.name.trimmed();
            auto title = prefix;
            if (numbered.match(name).hasMatch())
                title = name;
            else if (!name.isEmpty())
                title = tr("%1 (%2)").arg(prefix, name);
            const int tab = displayTabs_->addTab(title);
            displayTabs_->setTabData(tab, QVariant::fromValue(d.id));
            displayTabs_->setTabToolTip(tab, list.size() > 1 ? tr("%1\n切换显示器：%2 / %3").arg(title, previous, next)
                                                             : title);
            displayTabs_->setAccessibleTabName(tab, title);
            const auto menuText = tr("%1 · %2 × %3%4")
                                      .arg(title).arg(d.pixels.width()).arg(d.pixels.height())
                                      .arg(d.primary ? tr(" · 主屏幕") : QString{});
            auto *action = displays_->addAction(menuText);
            action->setData(QVariant::fromValue(d.id));
            action->setCheckable(true);
        }
        if (list.isEmpty())
            displayTabs_->addTab(tr("显示屏 1"));
    }
    selectedTab_ = 0;
    for (int i = 0; i < int(list.size()); ++i)
        if (list.at(i).id == selected)
            selectedTab_ = i;
    displayTabs_->setCurrentIndex(selectedTab_);
    updateTabIcons();
    for (auto *action : displays_->actions())
        action->setChecked(action->data() == displayTabs_->tabData(selectedTab_));
    displays_->menuAction()->setVisible(!list.isEmpty());
    quality_->menuAction()->setEnabled(selected != 0);
    updateQualityResolution();
}

void DesktopViewer::requestDisplay(quint64 id)
{
    emit displayRequested(id);
    focusVideo();
}

void DesktopViewer::cycleDisplay(int step)
{
    const int count = displayTabs_->count();
    const int index = (selectedTab_ + count + step) % count;
    requestDisplay(displayTabs_->tabData(index).toULongLong());
}

void DesktopViewer::openControlCenter(QWidget *anchor)
{
    updateQualityResolution();
    popup_->open(anchor);
}

void DesktopViewer::updateQualityResolution()
{
    popup_->setQualityResolution(frameSize_, displayList_.value(selectedTab_).pixels);
}

void DesktopViewer::showQuality(VideoQuality limit, VideoQuality active)
{
    for (auto *action : quality_->actions()) {
        const auto quality = VideoQuality(action->data().toInt());
        const bool chosen = quality == limit;
        const auto title = quality == VideoQuality::FullHD ? tr("1080p · 办公")
                          : quality == VideoQuality::HD ? resolutionText(quality)
                                                         : qualityText(quality);
        action->setText(chosen && active != limit ? tr("%1（当前 %2）").arg(title, qualityText(active)) : title);
        action->setChecked(chosen);
    }
    popup_->setAdaptiveQuality(limit, active);
}

void DesktopViewer::showInterrupted(const QString &message, bool canRetry)
{
    clearRemoteCursorShape();
    if (sessionClock_.isValid()) {
        updateSessionTime();
        sessionClock_.invalidate();
        sessionTimer_.stop();
    }
    pages_->setCurrentIndex(1);
    interrupted_->setText(message);
    retry_->setEnabled(canRetry);
    displayTabs_->setEnabled(false);
    displays_->menuAction()->setVisible(false);
    quality_->menuAction()->setVisible(false);
    frameRate_->menuAction()->setVisible(false);
    videoFormat_->menuAction()->setVisible(false);
    sound_->setVisible(false);
    collaboration_->setVisible(false);
    monitoring_->setVisible(false);
    stats_->setVisible(false);
    if (shortcuts_)
        shortcuts_->setEnabled(false);
    waitingMessage_.clear();
    updateTabIcons();
    preedit_.clear();
    setStatus({});
    lastJitterMs_.reset();
    lastLossPercent_.reset();
    statsOverlay_->clearTrend();
    setConnectionStats({});
    routeBadge_->hide();
}

void DesktopViewer::showInternetInterrupted(const QString &title, const QString &detail, bool pending, bool cancelled)
{
    showInterrupted(detail, false);
    pages_->setCurrentIndex(2);
    recoveryTitle_->setToolTip(title);
    recoveryTitle_->setText(recoveryTitle_->fontMetrics().elidedText(title, Qt::ElideRight, 368));
    recoveryDetail_->setText(detail);
    recoveryIcon_->setText(pending || cancelled ? "i" : "!");
    recoveryCancel_->setText(pending ? tr("取消连接") : tr("关闭"));
    recoveryRetry_->setVisible(!pending);
    routeBadge_->setText(pending ? tr("●  正在连接") : cancelled ? tr("●  已取消") : tr("●  连接失败"));
    routeBadge_->setProperty("tone", int(pending || cancelled ? NetworkTone::Pending : NetworkTone::Failed));
    routeBadge_->setStyleSheet(networkBadgeStyle(darkTheme_.value_or(false), NetworkTone(routeBadge_->property("tone").toInt())));
    routeBadge_->show();
}

void DesktopViewer::showFrameRate(int limit, int active, bool supported)
{
    frameRate_->menuAction()->setVisible(supported);
    for (auto *action : frameRate_->actions()) {
        const int fps = action->data().toInt();
        action->setText(fps == limit && active != limit ? tr("%1 fps（当前 %2 fps）").arg(fps).arg(active)
                                                         : tr("%1 fps").arg(fps));
        action->setChecked(fps == limit);
    }
    popup_->setFrameRate(limit, active);
}

void DesktopViewer::showBitrateLimit(int mbps, bool supported)
{
    // 状态由会话层同步，非法值或不支持时由浮窗统一回退为「自动」。
    popup_->showBitrateLimit(mbps, supported);
}

void DesktopViewer::showVideoFormat(VideoCodec preferredCodec, VideoChroma preferredChroma,
                                    VideoCodec activeCodec, VideoChroma activeChroma,
                                    bool supported, bool hevcSupported, bool chroma444Supported)
{
    const int preferred = videoFormatIndex(preferredCodec, preferredChroma);
    const int active = videoFormatIndex(activeCodec, activeChroma);
    for (auto *action : videoFormat_->actions()) {
        const int index = action->data().toInt();
        QString tooltip;
        if (index > 0 && !hevcSupported)
            tooltip = tr("当前设备或对端硬件不支持 H.265");
        else if (index == 2 && !chroma444Supported)
            tooltip = tr("当前设备或对端硬件不支持 H.265 4:4:4");
        action->setEnabled(tooltip.isEmpty());
        action->setToolTip(tooltip);
        action->setChecked(index == preferred);
    }
    videoFormat_->menuAction()->setVisible(supported);
    popup_->setVideoFormat(preferred, active, supported);
}

void DesktopViewer::showDesktop(bool rich, bool frameRateControl)
{
    clearRemoteCursorShape();
    pages_->setCurrentIndex(0);
    displayTabs_->setEnabled(true);
    quality_->menuAction()->setVisible(rich);
    monitoring_->setVisible(true);
    stats_->setVisible(true);
    collaboration_->setVisible(rich);
    sound_->setVisible(rich);
    showQuality(VideoQuality::FullHD, VideoQuality::FullHD);
    showFrameRate(videoFps, videoFps, rich && frameRateControl);
    showBitrateLimit(0, false);
    videoFormat_->menuAction()->setVisible(false);
    setDisplays({}, 0);
    showSound(false, false);
    preedit_.clear();
    setStatus({});
    waitForPicture(tr("等待第一帧…"));
    sessionClock_.start();
    updateSessionTime();
    sessionTimer_.start();
    lastJitterMs_.reset();
    lastLossPercent_.reset();
    statsOverlay_->clearTrend();
    setConnectionStats({});
}

void DesktopViewer::showSound(bool local, bool peer)
{
    sound_->setChecked(local);
    sound_->setText(local && !peer ? tr("等待共享端开启声音") : tr("远端声音"));
}

void DesktopViewer::addTools(QWidget *tools)
{
    column_->addWidget(tools);
}

void DesktopViewer::insertSessionAction(QAction *action)
{
    collaboration_->setVisible(true);
    menu_->insertAction(monitoring_, action);
}

void DesktopViewer::allowFileDrops(bool allow)
{
    surface_->allowFileDrops(allow);
    setAcceptDrops(allow);
}

void DesktopViewer::dragEnterEvent(QDragEnterEvent *event)
{
    if (!droppedFiles(event->mimeData()).isEmpty())
        event->acceptProposedAction();
}

void DesktopViewer::dropEvent(QDropEvent *event)
{
    const auto paths = droppedFiles(event->mimeData());
    if (!paths.isEmpty()) {
        event->acceptProposedAction();
        emit filesDropped(paths);
        emit fileDropped(paths.first());
    }
}

quintptr DesktopViewer::videoView() const
{
    return quintptr(surface_->winId());
}

void DesktopViewer::setPeerName(const QString &name)
{
    peerName_ = name;
    const auto text = peerName_.isEmpty() ? windowTitle() : peerName_;
    peerLabel_->setFullText(text);
    peerLabel_->setVisible(!text.isEmpty());
}

void DesktopViewer::setPeerIdentity(const QByteArray &key)
{
    if (peerKey_ == key)
        return;
    const bool replacingPeer = !peerKey_.isEmpty();
    const bool restoringGeometry = windowedGeometryLocked_;
    saveViewState();
    // 恢复几何期间可能触发窗口事件，等新设备的显示偏好就绪后再允许保存。
    peerKey_.clear();
    restoreFullScreen_ = false;
    windowedGeometryLocked_ = false;
    if (key.isEmpty())
        return;

    QSettings settings;
    settings.beginGroup(peerViewSettings(key));
    const auto geometry = settings.value("geometry").toByteArray();
    const bool originalPixels = settings.value("originalPixels", false).toBool();
    const bool fullScreen = settings.value("fullScreen", false).toBool();
    if (restoringGeometry) {
        // 当前全屏或仍在切换时，留到退出全屏后恢复新设备的窗口几何。
        windowedGeometry_ = geometry;
        windowedGeometryLocked_ = true;
    } else {
        if ((geometry.isEmpty() || !restoreGeometry(geometry)) && replacingPeer && !isMaximized())
            resize(defaultViewerSize);
        captureWindowedGeometry();
    }
    (originalPixels ? original_ : fit_)->setChecked(true);
    peerKey_ = key;
    if (isVisible()) {
        setViewerFullScreen(fullScreen);
    } else {
        setViewerFullScreen(false);
        restoreFullScreen_ = fullScreen;
    }
}

void DesktopViewer::setPeerOS(DesktopOS os)
{
    peerOS_ = os;
    surface_->setPeerOS(os);
    popup_->setPeerOS(os);
    if (quickActionsPopup_)
        quickActionsPopup_->setPeerOS(os);
}

void DesktopViewer::setLocalCursorVisible(bool visible)
{
    localCursorVisible_ = visible;
    if (remoteCursors_->active)
        return;
    if (visible) {
        video_->unsetCursor();
        surface_->unsetCursor();
    } else {
        video_->setCursor(Qt::BlankCursor);
        surface_->setCursor(Qt::BlankCursor);
    }
}

void DesktopViewer::setRemoteCursorShape(const CursorShape &shape)
{
    if (!shape.visible) {
        remoteCursors_->active = shape;
        video_->setCursor(Qt::BlankCursor);
        surface_->setCursor(Qt::BlankCursor);
        return;
    }
    if (!shape.isValid() || !shape.png.startsWith(QByteArrayView("\x89PNG\r\n\x1a\n", 8)))
        return clearRemoteCursorShape();

    const qreal viewerDpr = qBound(1.0, surface_->devicePixelRatio(), 4.0);
    const auto key = qMakePair(shape.hash, viewerDpr);
    auto &cache = remoteCursors_->rendered;
    const auto *cursor = cache.find(key);
    if (!cursor) {
        QBuffer buffer;
        buffer.setData(shape.png);
        if (!buffer.open(QIODevice::ReadOnly))
            return clearRemoteCursorShape();
        QImageReader reader(&buffer, "png");
        reader.setAutoDetectImageFormat(false);
        // 解码前核对实际像素尺寸，限制压缩图片可以分配的位图大小。
        const QSize size(shape.width, shape.height);
        if (reader.size() != size)
            return clearRemoteCursorShape();
        auto image = reader.read();
        if (image.size() != size)
            return clearRemoteCursorShape();

        const auto sourceScale = qBound(0.5, shape.scaleMilli / 1000.0, 4.0);
        const int logicalW = qMax(1, qRound(shape.width / sourceScale));
        const int logicalH = qMax(1, qRound(shape.height / sourceScale));
        const int hotX = qBound(0, qRound(shape.hotX / sourceScale), logicalW - 1);
        const int hotY = qBound(0, qRound(shape.hotY / sourceScale), logicalH - 1);
        const QSize targetSize(qMax(1, qRound(logicalW * viewerDpr)), qMax(1, qRound(logicalH * viewerDpr)));
        if (image.size() != targetSize)
            image = image.scaled(targetSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        auto pixmap = QPixmap::fromImage(image);
        if (pixmap.isNull())
            return clearRemoteCursorShape();
        pixmap.setDevicePixelRatio(viewerDpr);
        cache.insert(key, QCursor(pixmap, hotX, hotY));
        cursor = cache.find(key);
    }
    remoteCursors_->active = shape;
    video_->setCursor(*cursor);
    surface_->setCursor(*cursor);
}

void DesktopViewer::clearRemoteCursorShape()
{
    remoteCursors_->active.reset();
    remoteCursors_->rendered.clear();
    setLocalCursorVisible(localCursorVisible_);
}

void DesktopViewer::setRemoteCapsLock(std::optional<bool> enabled)
{
    if (capsLockButton_)
        capsLockButton_->setLockState(enabled);
}

void DesktopViewer::focusVideo()
{
    if (!isVisible() || pages_->currentWidget() != picturePage_ || popup_->isVisible() ||
        (quickActionsPopup_ && quickActionsPopup_->isVisible()))
        return;
    video_->setFocus(Qt::OtherFocusReason);
    surface_->requestActivate();
}

void DesktopViewer::setStatus(const QString &text, int durationMs, bool showInFullscreen)
{
    Q_UNUSED(showInFullscreen);
    notice_ = text;
    if (text.isEmpty())
        noticeTimer_.stop();
    else
        noticeTimer_.start(durationMs);
    updateStatus();
}

void DesktopViewer::waitForPicture(const QString &message)
{
    waitingMessage_ = message;
    if (shortcuts_)
        shortcuts_->setEnabled(false);
    updateTabIcons();
    updateStatus();
}

void DesktopViewer::pictureShown()
{
    waitingMessage_.clear();
    if (shortcuts_)
        shortcuts_->setEnabled(true);
    updateTabIcons();
    updateStatus();
}

void DesktopViewer::updateTheme()
{
    const bool dark = usesDarkTheme(palette());
    if (darkTheme_ == dark)
        return;
    darkTheme_ = dark;
    const auto &theme = viewerTheme(dark);
    routeBadge_->setStyleSheet(networkBadgeStyle(dark, NetworkTone(routeBadge_->property("tone").toInt())));
    recoveryIcon_->setStyleSheet(networkBadgeStyle(dark, NetworkTone::Route));
    recoveryCard_->parentWidget()->setStyleSheet(QStringLiteral(R"(
        QWidget#internetRecovery { background:%1; }
        QWidget#internetRecoveryCard { background:%2; border:1px solid %3; border-radius:10px; }
        QLabel { color:%4; font-size:13px; }
        QLabel#internetRecoveryTitle { color:%5; font-size:16px; font-weight:600; }
        QPushButton { color:%5; background:%6; border:1px solid %3; border-radius:6px; padding:7px 14px; }
        QPushButton#retryInternet { background:%8; color:white; }
        QPushButton:focus, QPushButton:hover { border-color:%7; }
    )").arg(theme.header, uiTheme(dark).surface, uiTheme(dark).border,
            theme.secondary, theme.text, theme.button, theme.accent, uiTheme(dark).primary));
    auto headerPalette = palette();
    headerPalette.setColor(QPalette::Window, QColor(theme.header));
    headerPalette.setColor(QPalette::WindowText, QColor(theme.secondary));
    headerPalette.setColor(QPalette::Button, QColor(theme.button));
    headerPalette.setColor(QPalette::ButtonText, QColor(theme.text));
    headerPalette.setColor(QPalette::Disabled, QPalette::ButtonText, QColor(theme.disabled));
    header_->setPalette(headerPalette);
    header_->setStyleSheet(QStringLiteral(R"(
        QWidget#viewerHeader { background: %1; border-bottom: 1px solid %2; }
        QTabBar#displayTabs::tab {
            background: transparent; color: %5; min-height: 30px; padding: 0 9px;
            border: 1px solid transparent; border-top-left-radius: 8px; border-top-right-radius: 8px;
        }
        QTabBar#displayTabs::tab:hover:!selected { background: %6; }
        QTabBar#displayTabs::tab:selected {
            background: %3; color: %4; border-color: %2; border-bottom-color: %3;
        }
        QTabBar#displayTabs::tab:disabled { color: %7; }
        QTabBar#displayTabs QToolButton { background: %1; border: 1px solid %2; }
        QTabBar#displayTabs QToolButton:hover { background: %6; }
        QLabel#peerName { color: %4; font-weight: 600; }
        QLabel#sessionDuration, QLabel#viewerStatus { color: %5; }
    )").arg(theme.header, theme.border, theme.selected, theme.text, theme.secondary, theme.hover, theme.disabled) +
        QStringLiteral(R"(
        QPushButton#quickActionsButton, QPushButton#headerCapsLockButton,
        QPushButton#headerFullScreenButton, QPushButton#controlCenterButton {
            background: %1; color: %2; border: 1px solid %3; border-radius: 7px; padding: 4px 8px;
        }
        QPushButton#quickActionsButton:hover, QPushButton#headerCapsLockButton:hover,
        QPushButton#headerFullScreenButton:hover, QPushButton#controlCenterButton:hover { background: %4; }
        QPushButton#quickActionsButton:focus, QPushButton#headerCapsLockButton:focus,
        QPushButton#headerFullScreenButton:focus, QPushButton#controlCenterButton:focus { border-color: %6; }
        QPushButton#quickActionsButton:pressed, QPushButton#headerCapsLockButton:pressed,
        QPushButton#headerFullScreenButton:pressed, QPushButton#controlCenterButton:pressed { background: %5; }
    )").arg(theme.button, theme.text, theme.border, theme.selected, theme.pressed, theme.accent) +
        QStringLiteral(R"(
        QPushButton#headerCapsLockButton[capsLockState="on"] { border-color: %1; background: %2; }
        QPushButton#headerCapsLockButton[capsLockState="on"]:hover { background: %3; }
        QPushButton#headerCapsLockButton[capsLockState="on"]:pressed { background: %4; }
        QPushButton#headerCapsLockButton[capsLockState="on"]:focus { border-color: %5; }
    )").arg(dark ? "#59AC79" : "#62AC7A", dark ? "#253B30" : "#E2F7F0", dark ? "#2B4A38" : "#D8F1E1",
            dark ? "#315541" : "#C9EBD5", dark ? "#8CE5A9" : "#2F8550"));
    if (quickActions_)
        quickActions_->setIcon(headerIcon(HeaderIcon::QuickActions, theme));
    if (capsLockButton_)
        capsLockButton_->setDark(dark);
    headerFullScreen_->setDark(dark);
    updateFullscreenButton();
    controlCenter_->setIcon(headerIcon(HeaderIcon::Sliders, theme));
    // 混排中文、快捷键和符号时字体回退可能相差一像素，按同一行的最高内容对齐。
    QPushButton *const buttons[]{quickActions_, capsLockButton_, headerFullScreen_, controlCenter_};
    int buttonHeight = 26;
    for (auto *button : buttons)
        if (button)
            buttonHeight = qMax(buttonHeight, button->sizeHint().height());
    for (auto *button : buttons)
        if (button)
            button->setFixedHeight(qMin(buttonHeight, header_->height() - 4));
    shield_->setPixmap(headerPixmap(HeaderIcon::Shield, QColor(theme.shield), QColor(theme.shieldFill), 3));
    if (fullscreenBall_)
        fullscreenBall_->setTheme(theme);
    if (quickActionsPopup_)
        quickActionsPopup_->setDark(dark);
    popup_->setDark(dark);
    updateTabIcons();
    updateNetworkIcon();
}

void DesktopViewer::updateTabIcons()
{
    const auto &theme = viewerTheme(darkTheme_.value_or(false));
    const auto display = headerIcon(HeaderIcon::Display, theme);
    const auto loading = waitingMessage_.isEmpty() ? QIcon{} : headerIcon(HeaderIcon::Loading, theme);
    for (int i = 0; i < displayTabs_->count(); ++i)
        displayTabs_->setTabIcon(i, i == selectedTab_ && !loading.isNull() ? loading : display);
}

void DesktopViewer::updateStatus()
{
    const auto &text = !preedit_.isEmpty() ? preedit_ : !notice_.isEmpty() ? notice_ : waitingMessage_;
    status_->setFullText(text);
    status_->setVisible(pages_->currentWidget() == picturePage_ && !text.isEmpty());
}

void DesktopViewer::updateSessionTime()
{
    const auto seconds = sessionClock_.elapsed() / 1000;
    sessionTime_->setFullText(QStringLiteral("%1:%2:%3").arg(seconds / 3600, 2, 10, u'0')
                                 .arg(seconds / 60 % 60, 2, 10, u'0').arg(seconds % 60, 2, 10, u'0'));
}

void DesktopViewer::setConnectionStats(const ConnectionStats &stats)
{
    const auto route = stats.route.route;
    const bool hasConnection = route != ConnectionRoute::Local || stats.route.internet() ||
                               !stats.tlsVersion.isEmpty() || stats.peer.port ||
                               !stats.route.peerId.isEmpty() || stats.framesPerSecond > 0 ||
                               stats.videoBitsPerSecond > 0;
    if (hasConnection && route != ConnectionRoute::Negotiating) {
        QString text;
        NetworkTone tone = NetworkTone::Online;
        if (route == ConnectionRoute::DirectPort) {
            text = tr("●  互联网 · 固定端口");
            tone = NetworkTone::Route;
        } else if (route == ConnectionRoute::Direct) {
            text = tr("●  互联网 · P2P 直连");
            tone = NetworkTone::Route;
        } else if (route == ConnectionRoute::Relay) {
            text = tr("●  互联网 · 加密中继");
            tone = NetworkTone::Pending;
        } else {
            text = tr("●  局域网直连");
            tone = NetworkTone::Online;
        }
        routeBadge_->setText(text);
        if (routeBadge_->isHidden() || routeBadge_->property("tone").toInt() != int(tone)) {
            routeBadge_->setProperty("tone", int(tone));
            routeBadge_->setStyleSheet(networkBadgeStyle(darkTheme_.value_or(false), tone));
            routeBadge_->show();
        }
    } else {
        routeBadge_->hide();
    }
    frameSize_ = stats.frameSize.isEmpty() ? surface_->pictureSize() : stats.frameSize;
    updateQualityResolution();
    if (stats.jitterMs)
        lastJitterMs_ = stats.jitterMs;
    if (stats.lossPercent)
        lastLossPercent_ = stats.lossPercent;
    auto displayedStats = stats;
    displayedStats.jitterMs = lastJitterMs_;
    displayedStats.lossPercent = lastLossPercent_;
    statsOverlay_->setStats(displayedStats, waitingMessage_.isEmpty());
    updateNetworkSignal(displayedStats);
    updateStatsOverlay();
}

void DesktopViewer::updateNetworkSignal(const ConnectionStats &stats)
{
    const bool desktop = pages_->currentWidget() == picturePage_;
    const auto delay = networkDelay(stats);
    int bars = 0;
    QString detail = desktop ? tr("等待网络质量采样") : tr("桌面连接已中断");
    if (desktop && (delay || stats.lossPercent || stats.jitterMs)) {
        const double loss = stats.lossPercent.value_or(0), jitter = stats.jitterMs.value_or(0);
        const double ms = delay.value_or(0);
        if (ms >= 100 || loss >= 8 || jitter >= 60)
            bars = 1;
        else if (ms >= 50 || loss >= 3 || jitter >= 35)
            bars = 2;
        else if (ms >= 20 || loss >= 1 || jitter >= 15)
            bars = 3;
        else
            bars = 4;
    }
    if (bars) {
        detail = bars == 4 ? tr("网络良好") : bars == 3 ? tr("网络波动") : tr("网络较差");
        detail += tr("\n延迟 / 抖动 / 丢包\n%1").arg(networkMetrics(stats));
    }
    if (desktop && stats.adaptiveReduced)
        detail += tr("\n自适应降档");
    if (signalBars_ != bars) {
        signalBars_ = bars;
        updateNetworkIcon();
    }
    networkSignal_->setToolTip(detail);
    networkSignal_->setAccessibleName(detail);
}

void DesktopViewer::updateNetworkIcon()
{
    const auto &theme = viewerTheme(darkTheme_.value_or(false));
    const QColor color(signalBars_ == 4 ? theme.signalGood : signalBars_ == 3 ? theme.signalFair : theme.signalPoor);
    networkSignal_->setPixmap(headerPixmap(HeaderIcon::Signal, color, QColor(theme.signalInactive), 3, signalBars_));
}

void DesktopViewer::setStatsCorner(StatsCorner corner)
{
    const int index = int(corner);
    if (index < int(StatsCorner::TopLeft) || index > int(StatsCorner::BottomRight))
        return;
    statsCorner_ = corner;
    QSettings().setValue(statsCornerSetting, index);
    popup_->setStatsCorner(corner);
    updateStatsOverlay();
}

void DesktopViewer::updateStatsOverlay()
{
    constexpr int margin = 14;
    const auto area = QRect(video_->mapToGlobal(QPoint{}), video_->size()).adjusted(margin, margin, -margin, -margin);
    if (!stats_->isChecked() || !isVisible() || isMinimized() || pages_->currentWidget() != picturePage_ || area.isEmpty()) {
        statsOverlay_->hide();
        return;
    }
    statsOverlay_->placeIn(area, statsCorner_);
    if (!statsOverlay_->isVisible())
        statsOverlay_->show();
}
} // namespace wwmm
