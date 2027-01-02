#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#endif

#include "desktop_controls.h"
#ifdef Q_OS_WIN
#include "../platform/windows/console_bridge.h"
#include "../platform/windows/console_session.h"
#include "../platform/windows/headless_workspace.h"
#endif
#include "desktop_viewer.h"
#include "desktop_tray.h"
#include "input_window.h"
#include "internet_access.h"
#include "internet_dialogs.h"
#include "transfer_bar.h"
#include "wwmm_theme.h"
#include "video_packets.h"
#include "virtual_display.h"
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QLinearGradient>
#include <QMenu>
#include <QMouseEvent>
#include <QMutex>
#include <QPainter>
#include <QPainterPath>
#include <QPlatformSurfaceEvent>
#include <QPointer>
#include <QPushButton>
#include <QScreen>
#include <QSettings>
#include <QSignalBlocker>
#include <QStyleHints>
#include <QTimer>
#include <QVBoxLayout>
#include <QtConcurrentRun>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <iterator>
#include <utility>
#ifdef Q_OS_MACOS
#include <CoreGraphics/CGDirectDisplay.h>
#include <CoreGraphics/CGDisplayConfiguration.h>
#elif defined(Q_OS_WIN)
#include <windows.h>
#include <QtGui/qscreen_platform.h>
#endif

namespace wwmm {
namespace {
constexpr quint8 leftControl = 224, leftGui = 227, tab = 43, capsLockUsage = 57;
constexpr auto legacyVideoFormatSetting = "desktop/videoFormat";
constexpr int virtualDisplayWaitLimit = 25;
#ifdef Q_OS_MACOS
constexpr int displayWakeWaitLimit = 25;
constexpr int macVirtualDisplayRetryLimit = 2;
constexpr auto macDisplayWakeFailure = QT_TR_NOOP("macOS 显示器未能唤醒，请唤醒共享端屏幕后重试。");
#endif
constexpr int captureFailureLimit = 10;
constexpr int settleMotionMs = 180;

struct QualityPreference {
    VideoQuality quality;
    const char *value;
};

constexpr QualityPreference qualityPreferences[] = {
    {VideoQuality::HD, "720p"},
    {VideoQuality::FullHD, "1080p"},
    {VideoQuality::QHD, "1440p"},
    {VideoQuality::UHD, "4k"},
};

struct VideoFormatPreference {
    VideoCodec codec;
    VideoChroma chroma;
    const char *value;
};

constexpr VideoFormatPreference videoFormatPreferences[] = {
    {VideoCodec::H264, VideoChroma::YUV420, "h264"},
    {VideoCodec::HEVC, VideoChroma::YUV420, "hevc"},
    {VideoCodec::HEVC, VideoChroma::YUV444, "hevc444"},
};

bool isWindowsTaskViewKey(const InputEvent &event)
{
    return event.kind == InputKind::KeyDown && event.key == tab && event.mods == modifierBit(leftGui);
}

QScreen *screenForDisplay(quint64 id)
{
    if (id) {
#ifdef Q_OS_MACOS
        const auto display = CGDirectDisplayID(id);
        if (CGDisplayIsActive(display)) {
            const auto bounds = CGDisplayBounds(display);
            if (auto *screen = QGuiApplication::screenAt({qRound(CGRectGetMidX(bounds)), qRound(CGRectGetMidY(bounds))}))
                return screen;
        }
#elif defined(Q_OS_WIN)
        const auto monitor = reinterpret_cast<HMONITOR>(quintptr(id));
        for (auto *screen : QGuiApplication::screens()) {
            const auto *native = screen->nativeInterface<QNativeInterface::QWindowsScreen>();
            if (native && native->handle() == monitor)
                return screen;
        }
#endif
    }
    return QGuiApplication::primaryScreen();
}
} // 匿名命名空间

class HostPrivacyBar final : public QWidget {
    Q_DECLARE_TR_FUNCTIONS(HostPrivacyBar)
    enum class Edge { None, Top, Left, Right };
    static constexpr const char *edgeNames[] = {"none", "top", "left", "right"};
    static constexpr int edgeInset = 8, snapDistance = 12, dragThreshold = 4;
    static constexpr int handleLength = 68, handleThickness = 6;

  public:
    explicit HostPrivacyBar(DesktopSession &session)
        : QWidget(nullptr, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint |
                              Qt::WindowDoesNotAcceptFocus | Qt::NoDropShadowWindowHint),
          interactive_(session.interactive())
    {
        setObjectName("hostPrivacyBar");
        setAttribute(Qt::WA_TranslucentBackground);
        setAttribute(Qt::WA_ShowWithoutActivating);
        setAttribute(Qt::WA_QuitOnClose, false);
#ifdef Q_OS_MACOS
        setAttribute(Qt::WA_MacAlwaysShowToolWindow);
#endif
        setFocusPolicy(Qt::NoFocus);
        setCursor(Qt::OpenHandCursor);
        setStyleSheet(QStringLiteral(R"(
            QLabel { color: #F1F4FA; font-weight: 600; }
            QPushButton { color: #E4EBF5; background: #3A4556; border: none;
                border-radius: 9px; min-height: 20px; padding: 1px 7px; }
            QPushButton:hover { background: #4C5A70; }
            QPushButton:checked { color: #A9E8DB; background: #30554F; }
            QPushButton#hostPrivacyStop { color: #FFD1D6; background: #643941; }
            QPushButton#hostPrivacyStop:hover { background: #86454F; }
            QPushButton#hostPrivacyCollapse { color: #E4EBF5; background: transparent; }
            QPushButton#hostPrivacyCollapse:hover { background: #4C5A70; }
        )"));

        // 单独约束内容尺寸，让顶层窗口可以缩成贴边把手。
        content_ = new QWidget(this);
        auto *row = new QHBoxLayout(content_);
        row->setContentsMargins(25, 4, 5, 4);
        row->setSpacing(5);
        row->setSizeConstraint(QLayout::SetFixedSize);
        const auto name = session.peerName();
        message_ = (interactive_ ? tr("正在被 %1 控制") : tr("正在向 %1 共享")).arg(name);
        setAccessibleName(message_);
        setToolTip(message_);
        label_ = new QLabel(content_);
        label_->setObjectName("hostPrivacyStatus");
        label_->setTextFormat(Qt::PlainText);
        label_->setAttribute(Qt::WA_TransparentForMouseEvents);
        row->addWidget(label_);
        const auto &route = session.route();
        const QString routeText = !route.internet()
            ? tr("局域网直连")
            : route.route == ConnectionRoute::DirectPort ? tr("固定端口直连")
            : route.route == ConnectionRoute::Direct ? tr("互联网 P2P") : tr("互联网中继");
        route_ = new QLabel(routeText, content_);
        route_->setObjectName("hostPrivacyRoute");
        route_->setTextFormat(Qt::PlainText);
        route_->setAttribute(Qt::WA_TransparentForMouseEvents);
        route_->setStyleSheet(QStringLiteral("color: #A9B4C5; font-weight: 500;"));
        row->addWidget(route_);

        sound_ = new QPushButton(content_);
        sound_->setObjectName("hostPrivacySound");
        sound_->setCheckable(true);
        stop_ = new QPushButton(tr("停止"), content_);
        stop_->setObjectName("hostPrivacyStop");
        collapse_ = new QPushButton(content_);
        collapse_->setObjectName("hostPrivacyCollapse");
        collapse_->setCheckable(true);
        for (auto *button : {sound_, stop_, collapse_}) {
            button->setFocusPolicy(Qt::NoFocus);
            button->setAutoDefault(false);
            button->setCursor(Qt::PointingHandCursor);
            row->addWidget(button);
            button->installEventFilter(this);
            connect(button, &QPushButton::pressed, this, &HostPrivacyBar::updateInteraction);
            connect(button, &QPushButton::released, this, &HostPrivacyBar::updateInteraction);
        }
        connect(sound_, &QPushButton::clicked, &session, &DesktopSession::enableSound);
        connect(stop_, &QPushButton::clicked, &session, [&session] { session.stop(); });
        connect(collapse_, &QPushButton::toggled, this, &HostPrivacyBar::updateContents);
        restorePosition();
        setProperty("wwmmPrivacyHidden", false);
        for (auto *timer : {&hideTimer_, &reminderTimer_}) {
            timer->setSingleShot(true);
            timer->setTimerType(Qt::PreciseTimer);
            connect(timer, &QTimer::timeout, this, [this] {
                if (canAutoHide())
                    setHandleVisible(true);
            });
        }
        hideTimer_.setInterval(400);
        reminderTimer_.setInterval(2500);
        updateContents();
        pulse_.start();
        connect(&pulseTimer_, &QTimer::timeout, this, [this] {
            if (hidden_)
                update();
            else
                update(7, 0, 14, height());
        });
        pulseTimer_.start(75);
    }

    void setSound(bool available, bool local, bool peer)
    {
        rich_ = available;
        const QSignalBlocker block(sound_);
        sound_->setChecked(local);
        sound_->setText(local ? tr("声音已开") : tr("开启声音"));
        sound_->setToolTip(local && !peer ? tr("等待对方收听")
                           : !local && peer ? tr("对方请求系统声音") : tr("共享系统声音"));
        updateContents();
    }

    void placeOnScreen(QScreen *screen)
    {
        if (screen_ != screen) {
            if (screen_)
                disconnect(screen_, &QScreen::availableGeometryChanged, this, &HostPrivacyBar::updatePlacement);
            screen_ = screen;
            if (screen) {
                connect(screen, &QScreen::availableGeometryChanged, this, &HostPrivacyBar::updatePlacement);
                setScreen(screen);
                if (isVisible())
                    ensureNonActivating();
            }
        }
        updatePlacement();
    }

  protected:
    bool event(QEvent *event) override
    {
        const bool handled = QWidget::event(event);
        if (event->type() == QEvent::WinIdChange ||
            (event->type() == QEvent::PlatformSurface &&
             static_cast<QPlatformSurfaceEvent *>(event)->surfaceEventType() !=
                 QPlatformSurfaceEvent::SurfaceAboutToBeDestroyed))
            ensureNonActivating();
        return handled;
    }

    bool eventFilter(QObject *watched, QEvent *event) override
    {
        const auto type = event->type();
        if ((type == QEvent::MouseButtonPress || type == QEvent::MouseButtonDblClick) &&
            static_cast<QMouseEvent *>(event)->button() == Qt::LeftButton) {
            pressedWidget_ = watched;
            updateInteraction();
        } else if (pressedWidget_ == watched &&
                   (type == QEvent::Hide || type == QEvent::UngrabMouse ||
                    (type == QEvent::MouseButtonRelease &&
                     static_cast<QMouseEvent *>(event)->button() == Qt::LeftButton))) {
            // 指针拖出按钮时，按钮会提前解除按下外观，仍需等到松手才允许缩回。
            pressedWidget_ = nullptr;
            updateInteraction();
        }
        return QWidget::eventFilter(watched, event);
    }

    void showEvent(QShowEvent *event) override
    {
        QWidget::showEvent(event);
        ensureNonActivating();
        if (!screen_)
            placeOnScreen(screen());
        if (std::exchange(firstShow_, false) && edge_ != Edge::None)
            reminderTimer_.start();
        else
            scheduleHide();
    }

    void hideEvent(QHideEvent *event) override
    {
        dragOffset_.reset();
        pressedWidget_ = nullptr;
        hovered_ = false;
        hideTimer_.stop();
        reminderTimer_.stop();
        setCursor(Qt::OpenHandCursor);
        for (auto *button : {sound_, stop_, collapse_})
            button->setDown(false);
        updateInteraction();
        QWidget::hideEvent(event);
    }

    void enterEvent(QEnterEvent *event) override
    {
        hovered_ = true;
        hideTimer_.stop();
        if (hidden_)
            setHandleVisible(false);
        QWidget::enterEvent(event);
    }

    void leaveEvent(QEvent *event) override
    {
        hovered_ = false;
        scheduleHide();
        QWidget::leaveEvent(event);
    }

#ifdef Q_OS_WIN
    bool nativeEvent(const QByteArray &eventType, void *message, qintptr *result) override
    {
        if (message && result && (eventType == "windows_generic_MSG" || eventType == "windows_dispatcher_MSG")) {
            if (static_cast<const MSG *>(message)->message == WM_MOUSEACTIVATE) {
                // 保留鼠标事件，防止点击或拖动被控栏时激活窗口或抢占焦点。
                *result = MA_NOACTIVATE;
                return true;
            }
        }
        return QWidget::nativeEvent(eventType, message, result);
    }
#endif

    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        QColor dot(interactive_ ? "#FFAC62" : "#7FD7A5");
        dot.setAlphaF(float(0.8 + 0.2 * std::cos(double(pulse_.elapsed()) * 0.003)));
        if (hidden_) {
            paintHandle(painter, dot);
            return;
        }
        painter.setPen(QColor(255, 255, 255, 58));
        painter.setBrush(QColor(30, 34, 42, 238));
        const qreal radius = height() / 2.0;
        painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
        painter.setPen(Qt::NoPen);
        painter.setBrush(dot);
        painter.drawEllipse(QPointF(14, radius), 4.5, 4.5);
    }

    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton) {
            if (hidden_) {
                pressedWidget_ = this;
                updateInteraction();
                setHandleVisible(false);
            } else {
                dragStart_ = event->globalPosition();
                dragOffset_ = dragStart_ - QPointF(pos());
                dragMoved_ = false;
                setCursor(Qt::ClosedHandCursor);
                updateInteraction();
            }
            event->accept();
        } else
            QWidget::mousePressEvent(event);
    }

    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (dragOffset_ && event->buttons().testFlag(Qt::LeftButton)) {
            moveDuringDrag(event->globalPosition());
            event->accept();
        } else
            QWidget::mouseMoveEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton) {
            if (dragOffset_) {
                moveDuringDrag(event->globalPosition());
                dragOffset_.reset();
                setCursor(Qt::OpenHandCursor);
                if (dragMoved_ && screen_ && !screen_->availableGeometry().isEmpty())
                    finishDrag(screen_->availableGeometry());
                updateInteraction();
                event->accept();
                return;
            }
            if (pressedWidget_ == this) {
                pressedWidget_ = nullptr;
                updateInteraction();
                event->accept();
                return;
            }
            updateInteraction();
        }
        QWidget::mouseReleaseEvent(event);
    }

  private:
    void ensureNonActivating()
    {
#ifdef Q_OS_MACOS
        if (testAttribute(Qt::WA_WState_Created) && windowHandle())
            setMacNonActivatingPanel(windowHandle());
#elif defined(Q_OS_WIN)
        if (!testAttribute(Qt::WA_WState_Created) || QGuiApplication::platformName() == QStringLiteral("offscreen"))
            return;
        const auto hwnd = reinterpret_cast<HWND>(internalWinId());
        if (!hwnd)
            return;
        const auto style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        // 补齐原生窗口的非激活样式，防止操作被控栏时激活应用。
        if (!(style & WS_EX_NOACTIVATE))
            SetWindowLongPtrW(hwnd, GWL_EXSTYLE, style | WS_EX_NOACTIVATE);
#endif
    }

    void updateInteraction()
    {
        for (auto *button : {sound_, stop_, collapse_})
            if (button->isHidden())
                button->setDown(false);
        const bool active = interacting();
        setProperty("wwmmToolInteracting", active);
        if (active)
            hideTimer_.stop();
        else
            scheduleHide();
    }

    bool interacting() const
    {
        return dragOffset_ || pressedWidget_ || sound_->isDown() || stop_->isDown() || collapse_->isDown();
    }

    bool canAutoHide() const
    {
        return isVisible() && edge_ != Edge::None && !hidden_ && !hovered_ &&
               !reminderTimer_.isActive() && !interacting();
    }

    void scheduleHide()
    {
        if (canAutoHide() && !hideTimer_.isActive())
            hideTimer_.start();
    }

    void setHandleVisible(bool hidden)
    {
        hidden_ = hidden;
        if (hidden)
            hovered_ = false;
        content_->setVisible(!hidden);
        updatePlacement();
        setProperty("wwmmPrivacyHidden", hidden_);
        update();
    }

    void paintHandle(QPainter &painter, const QColor &dot) const
    {
        // 统一绘制上边缘的轮廓，再旋转到左右两边，保留贴屏一侧的直角。
        if (edge_ == Edge::Left) {
            painter.translate(0, handleLength);
            painter.rotate(-90);
        } else if (edge_ == Edge::Right) {
            painter.translate(handleThickness, 0);
            painter.rotate(90);
        }
        constexpr qreal radius = 6;
        QPainterPath outline;
        outline.moveTo(0, 0);
        outline.lineTo(handleLength, 0);
        outline.arcTo(QRectF(handleLength - 2 * radius, -radius, 2 * radius, 2 * radius), 0, -90);
        outline.lineTo(radius, handleThickness);
        outline.arcTo(QRectF(0, -radius, 2 * radius, 2 * radius), 270, -90);
        outline.closeSubpath();
        painter.fillPath(outline, QColor(30, 34, 42, 238));
        painter.setClipPath(outline);
        painter.strokePath(outline, QPen(QColor(255, 255, 255, 61), 2));

        const QRectF light((handleLength - 28) / 2.0, (handleThickness - 2) / 2.0, 28, 2);
        QLinearGradient glow(0, 0, 0, handleThickness);
        QColor halo = dot;
        halo.setAlphaF(dot.alphaF() * 0.32f);
        glow.setColorAt(0, Qt::transparent);
        glow.setColorAt(0.5, halo);
        glow.setColorAt(1, Qt::transparent);
        painter.setPen(Qt::NoPen);
        painter.setBrush(glow);
        painter.drawRoundedRect(light.adjusted(-2, -2, 2, 2), 3, 3);
        painter.setBrush(dot);
        painter.drawRoundedRect(light, 1, 1);
    }

    static QString edgeName(Edge edge) { return QString::fromLatin1(edgeNames[static_cast<int>(edge)]); }

    void restorePosition()
    {
        QSettings settings;
        settings.beginGroup("hostPrivacyBar");
        bool validX = false, validY = false;
        const double rx = settings.value("posX").toDouble(&validX);
        const double ry = settings.value("posY").toDouble(&validY);
        if (validX && validY && std::isfinite(rx) && std::isfinite(ry)) {
            anchor_ = QPointF(qBound(0.0, rx, 1.0), qBound(0.0, ry, 1.0));
            const auto savedEdge = settings.value("edge").toString();
            for (const auto edge : {Edge::Top, Edge::Left, Edge::Right})
                if (savedEdge == edgeName(edge))
                    edge_ = edge;
        }
        setProperty("wwmmPrivacyEdge", edgeName(edge_));
    }

    QPoint centerOffset() const { return {width() / 2, height() / 2}; }

    QPointF relativeCenter(const QRect &area) const
    {
        const auto center = pos() + centerOffset() - area.topLeft();
        return {qBound(0.0, double(center.x()) / area.width(), 1.0),
                qBound(0.0, double(center.y()) / area.height(), 1.0)};
    }

    QPoint clampPosition(QPoint position, const QRect &area) const
    {
        return {qBound(area.left(), position.x(), qMax(area.left(), area.right() + 1 - width())),
                qBound(area.top(), position.y(), qMax(area.top(), area.bottom() + 1 - height()))};
    }

    void updatePlacement()
    {
        if (hidden_) {
            setFixedSize(edge_ == Edge::Top ? QSize(handleLength, handleThickness)
                                          : QSize(handleThickness, handleLength));
        } else {
            content_->layout()->activate();
            setFixedSize(content_->size());
        }
        if (!screen_)
            return;
        const auto area = screen_->availableGeometry();
        if (area.isEmpty())
            return;
        if (dragOffset_) {
            move(clampPosition(pos(), area));
            return;
        }
        if (!anchor_) {
            move(clampPosition({area.x() + (area.width() - width()) / 2, area.top() + edgeInset}, area));
            anchor_ = relativeCenter(area);
            return;
        }

        // 记住中心的相对位置，折叠、切屏或把手尺寸改变时仍沿同一锚点对齐。
        QPoint position = area.topLeft() + QPoint(qRound(anchor_->x() * area.width()),
                                                  qRound(anchor_->y() * area.height())) - centerOffset();
        const int inset = hidden_ ? 0 : edgeInset;
        if (edge_ == Edge::Top)
            position.setY(area.top() + inset);
        else if (edge_ == Edge::Left)
            position.setX(area.left() + inset);
        else if (edge_ == Edge::Right)
            position.setX(area.right() + 1 - width() - inset);
        move(clampPosition(position, area));
    }

    void moveDuringDrag(QPointF pointer)
    {
        if (!dragMoved_) {
            if ((pointer - dragStart_).manhattanLength() < dragThreshold)
                return;
            dragMoved_ = true;
        }
        // 越过阈值后仍使用按下时的偏移，保持抓取点与指针对齐。
        if (screen_)
            move(clampPosition((pointer - *dragOffset_).toPoint(), screen_->availableGeometry()));
    }

    void finishDrag(const QRect &area)
    {
        const int top = y() - area.top();
        const int left = x() - area.left();
        const int right = qMax(0, area.right() + 1 - (x() + width()));
        const int nearest = std::min({top, left, right});
        // 等距时按上、左、右的顺序吸附，避开屏幕底部的系统控件。
        if (nearest > snapDistance)
            edge_ = Edge::None;
        else if (nearest == top)
            edge_ = Edge::Top;
        else
            edge_ = nearest == left ? Edge::Left : Edge::Right;

        anchor_ = relativeCenter(area);
        QSettings settings;
        settings.beginGroup("hostPrivacyBar");
        settings.setValue("posX", anchor_->x());
        settings.setValue("posY", anchor_->y());
        settings.setValue("edge", edgeName(edge_));
        setProperty("wwmmPrivacyEdge", edgeName(edge_));

        reminderTimer_.stop();
        hideTimer_.stop();
        if (edge_ != Edge::None)
            setHandleVisible(true);
    }

    void updateContents()
    {
        const bool collapsed = collapse_->isChecked();
        const auto status = collapsed ? (interactive_ ? tr("控制中") : tr("共享中")) : message_;
        label_->setText(label_->fontMetrics().elidedText(status, Qt::ElideRight, 260));
        if (route_)
            route_->setVisible(!collapsed);
        sound_->setVisible(!collapsed && rich_);
        stop_->setVisible(!collapsed);
        collapse_->setText(collapsed ? QStringLiteral("▾") : QStringLiteral("▴"));
        collapse_->setToolTip(collapsed ? tr("展开共享状态") : tr("折叠共享状态"));
        collapse_->setAccessibleName(collapse_->toolTip());
        updateInteraction();
        if (!hidden_)
            updatePlacement();
    }

    const bool interactive_;
    bool rich_ = false, hidden_ = false, hovered_ = false, firstShow_ = true, dragMoved_ = false;
    QString message_;
    QWidget *content_;
    QLabel *label_, *route_ = nullptr;
    QPushButton *sound_, *stop_, *collapse_;
    QObject *pressedWidget_ = nullptr;
    QPointer<QScreen> screen_;
    QElapsedTimer pulse_;
    QTimer pulseTimer_, hideTimer_, reminderTimer_;
    Edge edge_ = Edge::None;
    std::optional<QPointF> anchor_;
    QPointF dragStart_;
    std::optional<QPointF> dragOffset_;
};

QList<InputEvent> remoteShortcutEvents(RemoteShortcut shortcut, DesktopOS target)
{
    const bool mac = target == DesktopOS::macOS;
    QList<quint8> keys;
    switch (shortcut) {
    case RemoteShortcut::SwitchApp: {
        InputEvent event;
        event.kind = InputKind::SwitchApp;
        return {event};
    }
    case RemoteShortcut::LockScreen:
        keys = mac ? QList<quint8>{leftControl, leftGui, 20} : QList<quint8>{leftGui, 15};
        break;
    case RemoteShortcut::Search:
        keys = {leftGui, quint8(mac ? 44 : 22)};
        break;
    case RemoteShortcut::Overview:
        keys = mac ? QList<quint8>{leftControl, 82} : QList<quint8>{leftGui, tab};
        break;
    case RemoteShortcut::ShowDesktop:
        keys = mac ? QList<quint8>{68} : QList<quint8>{leftGui, 7};
        break;
    }
    QList<InputEvent> events;
    quint8 mods = 0;
    for (const quint8 key : keys) {
        mods |= modifierBit(key);
        InputEvent event;
        event.kind = InputKind::KeyDown;
        event.key = key;
        event.mods = mods;
        events.append(event);
    }
    for (auto key = keys.crbegin(); key != keys.crend(); ++key) {
        mods &= ~modifierBit(*key);
        InputEvent event;
        event.kind = InputKind::KeyUp;
        event.key = *key;
        event.mods = mods;
        events.append(event);
    }
    return events;
}

bool applyRemoteInput(HostInput &input, InputSink &sink, const InputEvent &event, bool windowsTaskView)
{
    if (!windowsTaskView || !isWindowsTaskViewKey(event))
        return input.apply(event);
    // v17 的 Mac 查看端使用 SwitchApp 传递日常 Cmd+Tab，Win+Tab 按 Windows 布局注入。
    input.release();
    HostInput native(DesktopOS::windows, DesktopOS::windows, sink);
    for (const auto &key : remoteShortcutEvents(RemoteShortcut::Overview, DesktopOS::windows))
        if (!native.apply(key))
            return false;
    return true;
}

struct DesktopControls::Callbacks {
    QMutex mutex;
    DesktopControls *target;
    std::atomic_int presented{0};
    std::atomic<quint32> displayedStamp{0};
    std::optional<quint32> receivedStamp;
    std::atomic<qint64> capturedStamp{-1}, lastMotionUs{0};
    bool captureFailed = false;
    std::atomic_bool captureActive{true}, clearCaptureFailures{false}, motionPending{false}, firstPicture{true};
    std::atomic_bool awaitingFormatFrame{true};
    std::atomic_uint formatGeneration{0};
    int failedFrameRate = 0;
    QElapsedTimer presentationStall;

    explicit Callbacks(DesktopControls *target) : target(target) {}

    static void post(std::shared_ptr<Callbacks> gate, std::function<void(DesktopControls *)> action)
    {
        QMutexLocker lock(&gate->mutex);
        if (!gate->target)
            return;
        QMetaObject::invokeMethod(
            gate->target,
            [gate, action = std::move(action)] {
                // The target is cleared on the GUI thread before either native backend stops.
                if (gate->target)
                    action(gate->target);
            },
            Qt::QueuedConnection);
    }

    static MediaError error(std::shared_ptr<Callbacks> gate)
    {
        return [gate](QString error) {
            post(gate, [gate, error, generation = gate->formatGeneration.load()](DesktopControls *ui) {
                if (gate->failedFrameRate || gate->formatGeneration != generation)
                    return;
                gate->failedFrameRate = ui->session_.frameRate();
                if (!ui->session_.recoverVideo(error))
                    ui->session_.stop(error);
            });
        };
    }
};

DesktopControls::DesktopControls(DesktopSession &session, Discovery &discovery, QMenu *settings, QWidget *parent,
                                 QAction *macKeysAction)
    : QWidget(parent), session_(session), discovery_(discovery), macKeysAction_(macKeysAction)
{
    settings->addSeparator()->setMenuRole(QAction::NoRole);
    auto cursorAction = [this, settings](const QString &label, const QString &key) {
        auto *action = new QAction(label, this);
        action->setMenuRole(QAction::NoRole);
        action->setCheckable(true);
        action->setChecked(QSettings().value(key, true).toBool());
        settings->addAction(action);
        connect(action, &QAction::triggered, this, [key](bool visible) { QSettings().setValue(key, visible); });
        return action;
    };
    localCursor_ = cursorAction(tr("是否显示本机鼠标"), QStringLiteral("viewer/showLocalCursor"));
    remoteCursor_ = cursorAction(tr("是否显示远程鼠标"), QStringLiteral("viewer/showRemoteCursor"));
    dynamicCursor_ = cursorAction(tr("动态同步远端光标"), QStringLiteral("viewer/dynamicCursor"));
    localCursor_->setObjectName("localCursorVisible");
    remoteCursor_->setObjectName("remoteCursorVisible");
    dynamicCursor_->setObjectName("dynamicCursor");
    const auto physicalKeysSetting = QStringLiteral("viewer/passthroughPhysicalKeys");
    physicalKeys_ = new QAction(tr("始终透传物理按键"), this);
    physicalKeys_->setObjectName("physicalKeyPassthrough");
    physicalKeys_->setMenuRole(QAction::NoRole);
    physicalKeys_->setToolTip(tr("由被控端输入法处理打字和中文组词，避免切换软件时输入法失效"));
    physicalKeys_->setCheckable(true);
    physicalKeys_->setChecked(QSettings().value(physicalKeysSetting, true).toBool());
    settings->addAction(physicalKeys_);
    // 全局偏好始终可编辑，只有查看器内的开关受被控平台限制。
    naturalScroll_ = new QAction(tr("按照自然滚动方向"), this);
    naturalScroll_->setObjectName("naturalScrollDirection");
    naturalScroll_->setMenuRole(QAction::NoRole);
    naturalScroll_->setToolTip(tr("控制 macOS 时按照 macOS 原生自然滚动方向滚动，控制 Windows 时不生效"));
    naturalScroll_->setCheckable(true);
    naturalScroll_->setChecked(QSettings().value("viewer/naturalScroll", true).toBool());
    settings->addAction(naturalScroll_);
    connect(naturalScroll_, &QAction::toggled, this, [](bool enabled) {
        QSettings().setValue("viewer/naturalScroll", enabled);
    });
    connect(physicalKeys_, &QAction::toggled, this, [physicalKeysSetting](bool enabled) {
        QSettings().setValue(physicalKeysSetting, enabled);
    });
    init();
}

DesktopControls::DesktopControls(DesktopSession &session, Discovery &discovery, const SharedActions &actions,
                                 QWidget *parent)
    : QWidget(parent), session_(session), discovery_(discovery),
      localCursor_(actions.localCursor), remoteCursor_(actions.remoteCursor),
      dynamicCursor_(actions.dynamicCursor), physicalKeys_(actions.physicalKeys),
      naturalScroll_(actions.naturalScroll), macKeysAction_(actions.macKeys), secondary_(true)
{
    init();
}

DesktopControls::SharedActions DesktopControls::sharedActions() const
{
    return {localCursor_, remoteCursor_, dynamicCursor_, physicalKeys_, naturalScroll_, macKeysAction_};
}

void DesktopControls::init()
{
    auto &session = session_;
    auto &discovery = discovery_;
    if (physicalKeys_) {
        connect(physicalKeys_, &QAction::toggled, this, [this](bool enabled) {
            if (viewer_)
                viewer_->inputSurface()->setPhysicalKeyPassthrough(enabled);
        });
    }
    if (remoteCursor_) {
        session.setRemoteCursorVisible(remoteCursor_->isChecked());
        connect(remoteCursor_, &QAction::triggered, this, [this](bool visible) {
            if (visible)
                viewerCursorShape_.reset();
            session_.setRemoteCursorVisible(visible);
        });
    }
    if (localCursor_) {
        connect(localCursor_, &QAction::toggled, this, [this](bool visible) {
            if (viewer_)
                viewer_->setLocalCursorVisible(visible);
        });
    }
    if (dynamicCursor_)
        connect(dynamicCursor_, &QAction::toggled, this, &DesktopControls::updateCursorAction);
    connect(&session, &DesktopSession::cursorShapeReceived, this, [this](const CursorShape &shape) {
        if (!viewer_ || session_.captureCursorVisible())
            return;
        viewerCursorShape_ = shape;
        if (dynamicCursorActive())
            viewer_->setRemoteCursorShape(shape);
    });
    connect(&session, &DesktopSession::capsLockReceived, this, [this](bool on) {
        if (viewer_)
            viewer_->setRemoteCapsLock(on);
    });
    connect(&session, &DesktopSession::remoteCursorUnavailable, this, [this] {
        viewerCursorShape_.reset();
        updateCursorAction();
        if (viewer_)
            viewer_->setStatus(tr("共享端无法隐藏系统指针，已恢复显示远程鼠标。"));
    });
    connect(&session, &DesktopSession::captureCursorChanged, this, [this] {
        if (capture_) {
            retireMedia(true);
            startCapture();
        }
        updateCursorPolling();
    });
    cursorTimer_.setInterval(25);
    cursorTimer_.setTimerType(Qt::PreciseTimer);
    connect(&cursorTimer_, &QTimer::timeout, this, &DesktopControls::refreshCursorShape);
    setObjectName("desktopSessionStatus");
    column_ = new QVBoxLayout(this);
    column_->setContentsMargins(9, 8, 9, 8);
    column_->setSpacing(8);
    auto *heading = new QHBoxLayout;
    internetTitle_ = new QLabel(this);
    internetTitle_->setObjectName("internetRequestTitle");
    internetTitle_->setTextFormat(Qt::PlainText);
    internetPath_ = new QLabel(this);
    internetPath_->setFixedHeight(22);
    heading->addWidget(internetTitle_, 1);
    heading->addWidget(internetPath_);
    column_->addLayout(heading);
    internetDetail_ = new QLabel(this);
    internetDetail_->setWordWrap(true);
    internetDetail_->setTextFormat(Qt::PlainText);
    column_->addWidget(internetDetail_);
    auto *row = sessionActions_ = new QHBoxLayout;
    row->setSpacing(8);
    column_->addLayout(row);
    label_ = new QLabel(this);
    label_->setTextFormat(Qt::PlainText);
    label_->setWordWrap(true);
    yes_ = new QPushButton(tr("允许本次查看"), this);
    yes_->setObjectName("allowDesktop");
    stop_ = new QPushButton(this);
    stop_->setObjectName("endDesktop");
    row->addWidget(label_, 1);
    soundCheck_ = sessionCheckBox(this);
    soundCheck_->setText(tr("共享系统声音"));
    soundCheck_->hide();
    row->addWidget(soundCheck_);
    connect(soundCheck_, &QCheckBox::toggled, &session, &DesktopSession::enableSound);
    connect(&session, &DesktopSession::soundChanged, this, &DesktopControls::updateSound);
    connect(&session, &DesktopSession::macKeyboardChanged, this, &DesktopControls::showMacKeyboardHint);
    connect(&session, &DesktopSession::qualityChanged, this, [this] {
        if (viewer_)
            viewer_->showQuality(session_.qualityLimit(), session_.quality());
    });
    connect(&session, &DesktopSession::frameRateChanged, this, [this] {
        if (viewer_)
            viewer_->showFrameRate(session_.frameRateLimit(), session_.frameRate(), session_.frameRateProtocol());
        if (player_) {
            const int fps = session_.frameRate();
            const bool usable = player_->setFrameRate(fps);
            callbacks_->presentationStall.invalidate();
            if (callbacks_->failedFrameRate && callbacks_->failedFrameRate != fps) {
                callbacks_->failedFrameRate = 0;
                if (!usable) {
                    retireMedia(true);
                    startPlayer();
                }
                session_.refreshVideo();
            }
        }
    });
    connect(&session, &DesktopSession::bitrateLimitChanged, this, [this] {
        // 会话层收到能力通告、确认或复位时同步控制中心浮窗按钮状态。
        if (viewer_)
            viewer_->showBitrateLimit(session_.bitrateLimitMbps(), session_.supportsBitrateControl());
    });
    connect(&session, &DesktopSession::connectionStatsChanged, this, &DesktopControls::updateConnectionStats);
    connect(&session, &DesktopSession::accessPasswordRequired, this,
            [this](const QByteArray &peerKey, const QString &peerName, const QString &mode, bool retry) {
                handleAccessPasswordRequired(peerKey, peerName, mode, retry);
            });
    connect(&session, &DesktopSession::notice, this, [this](const QString &message) {
        if (viewer_)
            viewer_->setStatus(message);
    });
    rememberAccess_ = new QPushButton(tr("允许并记住"), this);
    rememberAccess_->setObjectName("rememberAccess");
    rememberAccess_->setToolTip(tr("允许这台已配对设备以后直接查看和控制本机"));
    row->addWidget(rememberAccess_);
    row->addWidget(yes_);
    row->addWidget(stop_);
    focusTimer_ = new QTimer(this);
    focusTimer_->setInterval(200);
    connect(focusTimer_, &QTimer::timeout, this, [this] {
        refreshInputFocus();
        refreshCapsLock();
    });
    connect(rememberAccess_, &QPushButton::clicked, this, [this] { session_.accept(true); });
    connect(yes_, &QPushButton::clicked, this, [this] { session_.accept(); });
    connect(stop_, &QPushButton::clicked, this, [this] { session_.stop(); });
    connect(&session, &DesktopSession::changed, this, &DesktopControls::updateState);
    connect(&session, &DesktopSession::reconnectAvailabilityChanged, this, &DesktopControls::updateReconnect);
    connect(&discovery, &Discovery::changed, this, &DesktopControls::updateReconnect);
    connect(&session, &DesktopSession::displaySwitched, this, &DesktopControls::switchDisplay);
    connect(&session, &DesktopSession::displaysChanged, this, [this] {
        if (viewer_)
            viewer_->setDisplays(session_.displays(), session_.displayId());
    });
    connect(&session, &DesktopSession::beforePaste, this, [this] {
        if (transfer_)
            transfer_->pollClipboard();
    });
#ifdef Q_OS_WIN
    sessionPoll_.setInterval(250);
    connect(&sessionPoll_, &QTimer::timeout, this, [this] {
        if (console_ || currentHostDesktop() != HostDesktop::User) updateHostDisplays();
    });
#endif
    topology_.setSingleShot(true);
    topology_.setInterval(120);
    auto topologyChanged = [this] {
        if (session_.state() == DesktopSession::Sharing) {
            topology_.start();
        }
#ifdef Q_OS_WIN
        else if (retainHeadless_ && virtualDisplay_ && currentHostDesktop() == HostDesktop::User &&
                 !windowsDisplayPlan(desktopDisplays(), VirtualDisplayMode::AutoWhenEmpty).retain) {
            headlessWorkspace_.reset();
            virtualDisplay_.reset();
            retainHeadless_ = false;
        }
#endif
    };
    auto watchScreen = [this, topologyChanged](QScreen *screen) {
        connect(screen, &QScreen::geometryChanged, this, topologyChanged);
        connect(screen, &QScreen::availableGeometryChanged, this, topologyChanged);
        connect(screen, &QScreen::physicalDotsPerInchChanged, this, topologyChanged);
        connect(screen, &QScreen::orientationChanged, this, topologyChanged);
        topologyChanged();
    };
    for (auto *screen : QGuiApplication::screens())
        watchScreen(screen);
    connect(qApp, &QGuiApplication::screenAdded, this, watchScreen);
    connect(qApp, &QGuiApplication::screenRemoved, this, topologyChanged);
    connect(qApp, &QGuiApplication::primaryScreenChanged, this, topologyChanged);
    connect(&topology_, &QTimer::timeout, this, &DesktopControls::updateHostDisplays);
    lidPoll_.setInterval(1000);
    connect(&lidPoll_, &QTimer::timeout, this, [this] {
        const bool closed = isLidClosed();
        if (lastLidClosed_ == closed)
            return;
        lastLidClosed_ = closed;
        updateHostDisplays();
    });
    virtualDisplayWait_.setInterval(150);
    virtualDisplayWait_.setTimerType(Qt::PreciseTimer);
    connect(&virtualDisplayWait_, &QTimer::timeout, this, [this] {
        ++virtualDisplayWaitAttempts_;
        updateHostDisplays();
    });
#ifdef Q_OS_MACOS
    displayWakeWait_.setInterval(100);
    displayWakeWait_.setTimerType(Qt::PreciseTimer);
    connect(&displayWakeWait_, &QTimer::timeout, this, [this] {
        ++displayWakeWaitAttempts_;
        updateHostDisplays();
    });
    macVirtualDisplayRetry_.setSingleShot(true);
    macVirtualDisplayRetry_.setTimerType(Qt::PreciseTimer);
    macVirtualDisplayRetry_.setInterval(350);
    connect(&macVirtualDisplayRetry_, &QTimer::timeout, this, &DesktopControls::updateHostDisplays);
#endif
    settleMotion_.setSingleShot(true);
    connect(&settleMotion_, &QTimer::timeout, this, [this] {
        if (!capture_)
            return;
        const auto &gate = callbacks_;
        gate->motionPending = false;
        const auto motion = gate->lastMotionUs.load();
        const auto remaining = settleMotionMs - (videoClockUs() - motion) / 1000;
        if (motion && remaining > 0) {
            gate->motionPending = true;
            settleMotion_.start(int(remaining));
            return;
        }
        if (!lastPolish_.isValid() || lastPolish_.elapsed() > 600) {
            lastPolish_.start();
            capture_->refresh();
        }
    });
    frameTimer_.setInterval(1000);
    connect(&frameTimer_, &QTimer::timeout, this, [this] {
        const auto &gate = callbacks_;
        checkPresentation(gate && gate->presentationStall.isValid() ? gate->presentationStall.elapsed() : 0);
    });
    connect(&session, &DesktopSession::frame, this, [this](const QByteArray &frame, quint32 time) {
        if (player_ && viewer_) {
            if (!callbacks_->receivedStamp)
                callbacks_->presentationStall.start();
            if (!callbacks_->receivedStamp || !viewer_->inputSurface()->hasPictureSize())
                viewer_->inputSurface()->setPictureSize(videoPictureSize(frame, session_.codec()));
            callbacks_->receivedStamp = time;
            if (!frameTimer_.isActive()) {
                frameClock_.start();
                frameTimer_.start();
            }
            player_->push(frame, time);
        }
    });
    connect(&session, &DesktopSession::inputReceived, this, [this](const InputEvent &event) {
#ifdef Q_OS_WIN
        if (console_) {
            if (session_.authorizedForLockScreen() && session_.displayId() == lockDisplayId)
                console_->input(event);
            return;
        }
        if (QGuiApplication::platformName() != QStringLiteral("offscreen") && currentHostDesktop() != HostDesktop::User) {
            topology_.start();
            return;
        }
#endif
        if (!input_)
            return;
        const bool windowsTaskView = session_.supportsRttProbe() && localOS() == DesktopOS::windows &&
                                     session_.peerOS() == DesktopOS::macOS;
        if (!applyRemoteInput(*input_, *inputSink_, event, windowsTaskView)) {
#ifdef Q_OS_WIN
            // 输入失败瞬间若已切往锁屏/安全桌面，改为触发拓扑切换而非直接终止会话。
            if (QGuiApplication::platformName() != QStringLiteral("offscreen") &&
                currentHostDesktop() != HostDesktop::User) {
                topology_.start();
                return;
            }
#endif
            session_.stop(tr("系统未能执行远程输入。请确认输入权限并返回普通桌面后重试。"));
            return;
        }
        if (session_.supportsCapsLockState() && event.key == capsLockUsage &&
            (event.kind == InputKind::KeyDown || event.kind == InputKind::KeyUp)) {
            // 给系统处理注入事件留出时间，并复查一次更新较慢的状态。
            auto refresh = [this] { refreshCapsLock(); };
            QTimer::singleShot(15, this, refresh);
            QTimer::singleShot(60, this, refresh);
        }
        if (event.kind != InputKind::Reset)
            refreshCursorShape();
        if (capture_ && (event.kind == InputKind::KeyDown || event.kind == InputKind::Text ||
                         event.kind == InputKind::Wheel || event.kind == InputKind::ButtonDown))
            capture_->inputActivity();
        if (transfer_ && session_.dataLink().clipboardEnabled() && event.kind == InputKind::KeyDown &&
            (event.letter == 'C' || event.letter == 'X') && (event.mods & 0x99))
            QTimer::singleShot(16, transfer_, &TransferBar::pollClipboard);
        if (event.kind == InputKind::ButtonDown)
            dragging_ = true;
        if (event.kind == InputKind::Wheel || (dragging_ && event.kind == InputKind::Move) ||
            event.kind == InputKind::ButtonUp)
            settleMotion_.start(settleMotionMs);
        if (event.kind == InputKind::ButtonUp || event.kind == InputKind::Reset)
            dragging_ = false;
        if (event.kind == InputKind::ButtonUp || event.kind == InputKind::SwitchApp)
            QTimer::singleShot(15, this, &DesktopControls::refreshInputFocus);
    });
    connect(&session, &DesktopSession::focusReceived, this, [this](InputFocus focus) {
        if (viewer_)
            viewer_->inputSurface()->setInputFocus(focus);
    });
    connect(&session, &DesktopSession::bitrateChanged, this, [this](int rate) {
        if (capture_)
            capture_->setBitrate(rate);
    });
    connect(&session, &DesktopSession::keyframeNeeded, this, [this] {
        if (capture_)
            capture_->refresh();
    });
    connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged, this, &DesktopControls::refreshTheme);
    refreshTheme();
    updateState();
}

DesktopControls::~DesktopControls()
{
    endMedia();
}

void DesktopControls::changeEvent(QEvent *event)
{
    QWidget::changeEvent(event);
    if (darkTheme_ && (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange))
        refreshTheme();
}

void DesktopControls::paintEvent(QPaintEvent *)
{
    // 仅绘制卡片，不把背景写入自身调色板。这样隐藏期间也能继续接收父窗口换肤事件。
    const auto &c = uiTheme(darkTheme_.value_or(false));
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(QColor(c.border), 1));
    p.setBrush(QColor(c.surface));
    p.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 8, 8);
}

void DesktopControls::refreshTheme()
{
    const bool dark = sessionDarkTheme(*this);
    if (darkTheme_ == dark)
        return;
    darkTheme_ = dark;
    const auto &c = uiTheme(dark);
    label_->setStyleSheet(QStringLiteral("font-size: 12px; font-weight: 500; color: %1;").arg(c.text));
    internetTitle_->setStyleSheet(QStringLiteral("font-size: 14px; font-weight: 600; color: %1;").arg(c.text));
    internetDetail_->setStyleSheet(QStringLiteral("font-size: 12px; color: %1;").arg(c.secondary));
    rememberAccess_->setStyleSheet(sessionButtonStyle(dark, SessionButton::Primary));
    stop_->setStyleSheet(sessionButtonStyle(dark, SessionButton::Danger));
    refreshRequestStyle();
    update();
}

void DesktopControls::refreshRequestStyle()
{
    // 换肤只更新颜色，不能重新执行授权提示、打开窗口或重启媒体采集。
    const bool dark = darkTheme_.value_or(false);
    const bool internet = session_.internet();
    yes_->setStyleSheet(sessionButtonStyle(dark, internet ? SessionButton::Primary : SessionButton::Normal));
    if (internet) {
        const auto tone = session_.route().isDirect() ? NetworkTone::Route : NetworkTone::Pending;
        internetPath_->setStyleSheet(networkBadgeStyle(dark, tone));
    }
}

void DesktopControls::checkPresentation(qint64 stalledMs)
{
    const auto gate = callbacks_;
    if (!gate || !viewer_ || !gate->receivedStamp) {
        frameTimer_.stop();
        return;
    }
    const int count = gate->presented.exchange(0);
    const bool awaitingPicture = gate->firstPicture || gate->awaitingFormatFrame;
    const bool outstanding = awaitingPicture || *gate->receivedStamp != gate->displayedStamp.load();
    const auto *surface = viewer_->inputSurface();
    const bool exposed = viewer_->isVisible() && !viewer_->isMinimized() &&
                         (QGuiApplication::platformName() == QStringLiteral("offscreen") || surface->isExposed());
    const bool occluded = player_ && player_->presentationOccluded();
    if (exposed && !occluded && !count && outstanding) {
        session_.refreshVideo();
        if (session_.frameRate() > videoFps || session_.codecProtocol()) {
            const int timeout = awaitingPicture && session_.codec() == VideoCodec::HEVC
                ? (session_.inScreenTransition() ? 3500 : 900)
                : 6500;
            if (!gate->presentationStall.isValid())
                gate->presentationStall.start();
            else if (stalledMs > timeout) {
                gate->presentationStall.restart();
                session_.recoverVideo();
            }
        }
    } else {
        gate->presentationStall.invalidate();
        if (exposed && occluded)
            player_->setViewport(surface->viewport());
    }
    const auto elapsed = qMax<qint64>(1, frameClock_.restart());
    presentedFps_ = qRound(double(count) * 1000 / double(elapsed));
    updateConnectionStats();
    if (!count && !outstanding && !occluded)
        frameTimer_.stop();
}

DesktopViewer *DesktopControls::viewer() const
{
    return viewer_.data();
}

void DesktopControls::focusViewer()
{
    if (!viewer_)
        return;
    if (viewer_->isMinimized())
        viewer_->setWindowState(viewer_->windowState() & ~Qt::WindowMinimized);
    viewer_->show();
    viewer_->raise();
    viewer_->activateWindow();
    if (session_.interactive())
        viewer_->focusVideo();
}

void DesktopControls::retireMedia(bool keepInput)
{
    if (!keepInput) {
        focusTimer_->stop();
        dragging_ = false;
        input_.reset();
        inputSink_.reset();
        lastFocus_.reset();
        lastCapsLock_.reset();
    }
    settleMotion_.stop();
    frameTimer_.stop();
    presentedFps_ = 0;
    focusPending_ = false;
    captureError_.reset();
    if (callbacks_) {
        callbacks_->captureActive = false;
        QMutexLocker lock(&callbacks_->mutex);
        callbacks_->target = nullptr;
    }
    capture_.reset();
    player_.reset();
    callbacks_.reset();
}

void DesktopControls::closeSound()
{
    if (soundCallbacks_) {
        QMutexLocker guard(&soundCallbacks_->mutex);
        soundCallbacks_->target = nullptr;
    }
    audio_.reset();
    soundCallbacks_.reset();
    audioStream_.reset();
}

void DesktopControls::updateSound()
{
    const bool local = session_.localSound(), peer = session_.peerSound();
    if (viewer_) {
        viewer_->showSound(local, peer);
        updateConnectionStats();
    }
    {
        QSignalBlocker block(soundCheck_);
        soundCheck_->setChecked(local);
        soundCheck_->setText(!local && peer ? tr("对方请求系统声音")
                                            : (local && !peer ? tr("等待对方收听") : tr("共享系统声音")));
    }
    if (privacyBar_)
        privacyBar_->setSound(session_.richMedia(), local, peer);
    auto stream = session_.sound();
    if (audioStream_ == stream)
        return;
    closeSound();
    if (!stream)
        return;
    audioStream_ = stream;
    auto gate = soundCallbacks_ = std::make_shared<Callbacks>(this);
    audio_ = openSystemAudio(session_.state() == DesktopSession::Sharing, std::move(stream),
                             [gate](QString reason) {
                                 Callbacks::post(gate, [reason](DesktopControls *ui) {
                                     ui->session_.enableSound(false);
                                     emit ui->session_.notice(reason);
                                 });
                             });
}

void DesktopControls::updateConnectionStats()
{
    if (!viewer_ || session_.state() != DesktopSession::Viewing)
        return;
    viewer_->showVideoFormat(session_.preferredCodec(), session_.preferredChroma(), session_.codec(), session_.chroma(),
                             session_.codecProtocol(), session_.supportsHevc(), session_.supportsChroma444());
    auto stats = session_.connectionStats();
    stats.framesPerSecond = presentedFps_;
    stats.frameSize = viewer_->inputSurface()->pictureSize();
    viewer_->setConnectionStats(stats);
}

void DesktopControls::endMedia(bool keepViewer)
{
    closeSound();
    retireMedia();
    captureFailures_ = 0;
    lidPoll_.stop();
    lastLidClosed_.reset();
    virtualDisplayWait_.stop();
    virtualDisplayWaitAttempts_ = 0;
    virtualDisplayAttempted_ = false;
    virtualDisplayError_.clear();
#ifdef Q_OS_MACOS
    displayWakeWait_.stop();
    displayWakeWaitAttempts_ = 0;
    macVirtualDisplayRetry_.stop();
    macVirtualDisplayRetries_ = 0;
#endif
#ifdef Q_OS_WIN
    sessionPoll_.stop();
    retriedAttach_ = false;
    console_.reset();
    beforeLockScreen_.clear();
    if (!retainHeadless_)
#endif
        virtualDisplay_.reset();
    sleepGuard_.reset();
    topology_.stop();
    viewerCursorShape_.reset();
    viewerHasPicture_ = false;
    if (!keepViewer)
        macHintShown_ = false;
    delete transfer_;
    transfer_ = nullptr;
    if (viewer_) {
        viewer_->allowFileDrops(false);
        if (keepViewer) {
            viewer_->setRemoteCapsLock(std::nullopt);
            viewer_->inputSurface()->changeDisplay();
            viewer_->inputSurface()->setInputFocus(InputFocus::Raw);
            return;
        }
        auto *window = viewer_.data();
        viewer_.clear();
        window->disconnect(this);
        window->inputSurface()->disconnect(this);
        window->hide();
        window->deleteLater();
    }
}

std::optional<NearbyDevice> DesktopControls::reconnectPeer() const
{
    const auto &devices = discovery_.devicesByKey();
    const auto peer = devices.constFind(session_.peerKey());
    if (peer != devices.cend() && peer->canRequestDesktop(session_.interactive()))
        return *peer;
    return {};
}

void DesktopControls::updateReconnect()
{
    if (!viewer_ || session_.state() != DesktopSession::Interrupted)
        return;
    const auto name = session_.peerName();
    if (session_.internet()) {
        const bool pending = session_.recoveryPending(), cancelled = session_.recoveryCancelled();
        viewer_->showInternetInterrupted(pending ? tr("直连已中断，正在切换到中继") :
                                         cancelled ? tr("已取消重连") : tr("公网连接已中断"),
            pending ? tr("已暂停键鼠输入。中继接通后，需要对方重新确认。") :
            cancelled ? tr("画面和输入已停止。再次连接需要对方重新确认。") :
                        tr("请检查网络和公网服务。重新连接需要对方再次确认。"), pending, cancelled);
        return;
    }
    if (reconnectPeer())
        viewer_->showInterrupted(tr("已在局域网中找到 %1。").arg(name), true);
    else if (const auto endpoint = session_.reconnectEndpoint())
        viewer_->showInterrupted(tr("可通过已保存地址 %1 重新连接 %2。").arg(formatEndpoint(*endpoint), name), true);
    else
        viewer_->showInterrupted(tr("正在等待 %1 回到局域网…").arg(name), false);
}

void DesktopControls::updateCursorAction()
{
    const bool viewing = session_.state() == DesktopSession::Viewing;
    const bool available = !viewing || session_.canSetRemoteCursor();
    const bool supported = viewing && session_.interactive() && session_.canSyncCursorShape();
    const bool dynamicEnabled = supported || (!viewing && !viewer_);
    const bool dynamicActive = dynamicCursorActive();
    if (!secondary_) {
        // 空闲时也按会话中的接管规则置灰手动光标选项。
        const bool dynamicManaged = dynamicActive || (dynamicEnabled && dynamicCursor_->isChecked());
        const auto managed = tr("已由“动态同步远端光标”接管");
        dynamicCursor_->setVisible(!viewing || session_.interactive());
        dynamicCursor_->setEnabled(dynamicEnabled);
        dynamicCursor_->setToolTip(viewing && !supported ? tr("当前会话无法同步远端光标")
                                                        : tr("用本机指针显示远端系统光标的样式"));
        localCursor_->setEnabled(!dynamicManaged);
        localCursor_->setToolTip(dynamicManaged ? managed : tr("在远控画面中显示这台电脑的指针"));
        remoteCursor_->setChecked(!available || session_.prefersRemoteCursor());
        remoteCursor_->setEnabled(available && !dynamicManaged);
        remoteCursor_->setToolTip(dynamicManaged ? managed : available ? tr("在远程画面中显示共享端的系统指针")
                                                                      : tr("当前共享端不支持隐藏鼠标指针"));
    }
    if (viewer_) {
        if (!dynamicActive)
            viewer_->clearRemoteCursorShape();
        else if (viewerCursorShape_)
            viewer_->setRemoteCursorShape(*viewerCursorShape_);
    }
    if (viewing) {
        const bool capture = !dynamicActive && session_.prefersRemoteCursor();
        if (capture)
            viewerCursorShape_.reset();
        session_.setRemoteCursorVisible(capture, false);
    }
}

bool DesktopControls::dynamicCursorActive() const
{
    return session_.state() == DesktopSession::Viewing && session_.interactive() &&
           session_.canSyncCursorShape() && dynamicCursor_->isChecked();
}

void DesktopControls::updateCursorPolling(bool reset)
{
    const bool poll = session_.state() == DesktopSession::Sharing && session_.interactive() &&
                      session_.supportsCursorShape() && !session_.captureCursorVisible() &&
                      QGuiApplication::platformName() != "offscreen";
    if (!poll || reset || !cursorTimer_.isActive()) {
        cursorToken_ = 0;
        lastCursorShape_.reset();
        lastCursorPoll_.invalidate();
        if (poll) {
            cursorTimer_.start();
            refreshCursorShape();
        } else {
            cursorTimer_.stop();
        }
    }
}

void DesktopControls::refreshCursorShape()
{
    if (!cursorTimer_.isActive() || (lastCursorPoll_.isValid() && !lastCursorPoll_.hasExpired(4)))
        return;
    lastCursorPoll_.start();
    const auto shape = captureSystemCursor(cursorToken_);
    if (!shape || (lastCursorShape_ && lastCursorShape_->visible == shape->visible &&
                   (!shape->visible || lastCursorShape_->hash == shape->hash)))
        return;
    lastCursorShape_ = shape;
    session_.sendCursorShape(*shape);
}

void DesktopControls::loadPeerInitialPreferences()
{
    const auto key = session_.peerKey();
    if (key.isEmpty())
        return;
    QSettings settings;
    const auto legacyFormat = settings.value(legacyVideoFormatSetting);
    settings.beginGroup(peerViewSettings(key));
    const auto savedFormat = settings.value("videoFormat", legacyFormat).toString();
    const auto format = std::ranges::find_if(videoFormatPreferences, [&savedFormat](const auto &option) {
        return savedFormat == QLatin1StringView(option.value);
    });
    if (format != std::end(videoFormatPreferences))
        session_.chooseVideoFormat(format->codec, format->chroma);
    else
        session_.chooseVideoFormat(VideoCodec::HEVC, VideoChroma::YUV420);

    const auto savedQuality = settings.value("quality").toString();
    const auto quality = std::ranges::find_if(qualityPreferences, [&savedQuality](const auto &option) {
        return savedQuality == QLatin1StringView(option.value);
    });
    pendingPeerQuality_ = quality != std::end(qualityPreferences) ? std::optional(quality->quality) : std::nullopt;
    const int fps = settings.value("frameRate").toInt();
    pendingPeerFrameRate_ = validFrameRate(fps) ? std::optional(fps) : std::nullopt;
    // 码率上限按设备公钥持久化，缺失或非法值回退到 0（自动）。
    const int bitrateLimit = settings.value("bitrateLimitMbps").toInt();
    session_.setInitialBitrateLimitMbps(validBitrateLimitMbps(bitrateLimit)
                                            ? std::optional(bitrateLimit) : std::nullopt);
    session_.chooseQuality(pendingPeerQuality_.value_or(VideoQuality::FullHD));
    session_.chooseFrameRate(pendingPeerFrameRate_.value_or(videoFps));
}

void DesktopControls::loadPeerMediaPreferences()
{
    const auto fps = std::exchange(pendingPeerFrameRate_, std::nullopt);
    if (session_.frameRateProtocol() && fps && *fps != session_.frameRateLimit())
        session_.chooseFrameRate(*fps);
}

void DesktopControls::applyPendingPeerQuality()
{
    // 旧版画质请求需要远端显示器 ID，每次连接只恢复一次。
    if (!session_.displayId())
        return;
    const auto saved = std::exchange(pendingPeerQuality_, std::nullopt);
    if (saved && session_.richMedia() && *saved != session_.qualityLimit())
        session_.chooseQuality(*saved);
}

void DesktopControls::savePeerPreference(const QString &name, const QVariant &value)
{
    const auto key = session_.peerKey();
    if (!key.isEmpty())
        QSettings().setValue(peerViewSettings(key) + u'/' + name, value);
}

void DesktopControls::handleAccessPasswordRequired(const QByteArray &peerKey, const QString &peerName,
                                                   const QString &mode, bool retryAfterError)
{
    if (session_.state() != DesktopSession::Waiting)
        return;
    if (peerKey != autoTriedKey_ || mode != autoTriedMode_) {
        autoTried_ = false;
        autoTriedKey_ = peerKey;
        autoTriedMode_ = mode;
    }
    if (retryAfterError) {
        if (autoTried_) {
            QString error;
            session_.store().saveRememberedPeerSecret(peerKey, {}, error);
            autoTried_ = false;
        }
    } else if (mode == QStringLiteral("fixed_password") && !autoTried_) {
        const auto remembered = session_.store().rememberedPeerSecret(peerKey);
        if (!remembered.isEmpty()) {
            autoTried_ = true;
            autoTriedKey_ = peerKey;
            autoTriedMode_ = mode;
            session_.submitAccessPassword(remembered);
            return;
        }
    } else if (autoTried_) {
        return;
    }

    const auto promptDefault = [&](QWidget *parent) -> std::optional<AccessPasswordResult> {
        QDialog dialog(parent);
        dialog.setObjectName("accessPasswordDialog");
        dialog.setWindowTitle(tr("访问验证"));
        dialog.setModal(true);
        auto *column = new QVBoxLayout(&dialog);
        const bool fixed = mode == QStringLiteral("fixed_password");
        auto *title = new QLabel(
            tr("%1 请求访问本机，请输入%2。")
                .arg(peerName, fixed ? tr("固定访问密码") : tr("一次性访问密码")),
            &dialog);
        title->setWordWrap(true);
        column->addWidget(title);
        auto *input = new QLineEdit(&dialog);
        input->setObjectName("accessPasswordInput");
        input->setAccessibleName(tr("访问密码"));
        input->setEchoMode(QLineEdit::Password);
        input->setMaxLength(200);
        column->addWidget(input);
        QCheckBox *remember = nullptr;
        if (fixed) {
            remember = new QCheckBox(tr("记住密码"), &dialog);
            remember->setObjectName("accessPasswordRemember");
            column->addWidget(remember);
        }
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
        column->addWidget(buttons);
        connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        dialog.resize(360, dialog.sizeHint().height());
        if (dialog.exec() != QDialog::Accepted)
            return std::nullopt;
        return AccessPasswordResult{input->text(), remember && remember->isChecked()};
    };
    const auto result = passwordPrompt_
        ? passwordPrompt_(peerKey, peerName, mode, retryAfterError, window())
        : promptDefault(window());
    if (!result) {
        autoTried_ = false;
        autoTriedKey_.clear();
        autoTriedMode_.clear();
        session_.stop(tr("已取消访问密码验证。"));
        return;
    }
    if (result->remember && mode == QStringLiteral("fixed_password")) {
        QString error;
        if (!session_.store().saveRememberedPeerSecret(peerKey, result->secret, error)) {
            if (viewer_)
                viewer_->setStatus(error);
        }
    }
    session_.submitAccessPassword(result->secret);
}

void DesktopControls::updateState()
{
    const auto s = session_.state();
    if (s != DesktopSession::Waiting) {
        autoTried_ = false;
        autoTriedKey_.clear();
        autoTriedMode_.clear();
    }
    const bool control = session_.interactive();
    const bool disconnected = s == DesktopSession::Idle || s == DesktopSession::Interrupted;
    if (disconnected) {
        pendingPeerQuality_.reset();
        pendingPeerFrameRate_.reset();
    }
    if (s != DesktopSession::Sharing) {
        const bool wasSharing = bool(privacyBar_);
        if (privacyBar_) {
            privacyBar_->hide();
            privacyBar_.release()->deleteLater();
        }
        if (wasSharing || disconnected)
            endMedia(s == DesktopSession::Interrupted);
    }
    setVisible(s != DesktopSession::Idle);
    yes_->setVisible(s == DesktopSession::Requested);
    rememberAccess_->setVisible(s == DesktopSession::Requested && control && !session_.internet());
    const bool publicHost = session_.internet() && (s == DesktopSession::Requested || s == DesktopSession::Sharing);
    internetTitle_->setVisible(publicHost);
    internetPath_->setVisible(publicHost);
    internetDetail_->setVisible(publicHost && s == DesktopSession::Requested);
    auto *row = sessionActions_;
    row->removeWidget(stop_);
    if (publicHost) {
        row->insertWidget(row->indexOf(yes_), stop_);
        const auto route = session_.route().route;
        if (route == ConnectionRoute::DirectPort) {
            internetPath_->setText(tr("●  互联网 · 固定端口直连"));
        } else if (route == ConnectionRoute::Direct) {
            internetPath_->setText(tr("●  互联网 · P2P 直连"));
        } else {
            internetPath_->setText(tr("●  互联网 · 加密中继"));
        }
        const auto name = session_.peerName();
        const auto title = s == DesktopSession::Requested ?
            (control ? tr("%1 请求控制本机") : tr("%1 请求查看本机")) :
            (control ? tr("%1 正在控制本机") : tr("%1 正在查看本机"));
        internetTitle_->setText(title.arg(internetTitle_->fontMetrics().elidedText(name, Qt::ElideRight, 155)));
        internetTitle_->setToolTip(name);
        internetDetail_->setText(control ? tr("可查看屏幕、切换显示器和使用键鼠。文件需单独接收，剪贴板需双方开启。")
                                         : tr("可查看屏幕并切换显示器，不能使用键鼠、传输文件或同步剪贴板。"));
        label_->setText(tr("ID    %1").arg(InternetAccess::formatId(session_.route().peerId)));
    } else {
        row->addWidget(stop_);
    }
    refreshRequestStyle();
    soundCheck_->setVisible(s == DesktopSession::Sharing && session_.richMedia());
    yes_->setText(control ? tr("允许本次控制") : tr("允许本次查看"));
    stop_->setMinimumWidth(s == DesktopSession::Sharing ? 82 : 0);
    stop_->setText(s == DesktopSession::Requested ? tr("拒绝")
                   : s == DesktopSession::Sharing ? (control ? tr("停止控制") : tr("停止共享"))
                   : s == DesktopSession::Viewing ? (control ? tr("结束控制") : tr("结束查看"))
                                                  : tr("取消"));
    const auto name = session_.peerName();
    switch (s) {
    case DesktopSession::Idle:
        break;
    case DesktopSession::Interrupted:
        label_->setText(tr("与 %1 的会话已中断。").arg(name));
        updateReconnect();
        break;
    case DesktopSession::Connecting:
        loadPeerInitialPreferences();
        label_->setText(tr("正在验证设备身份…"));
        if (viewer_ && session_.internet())
            viewer_->showInternetInterrupted(tr("正在重新建立公网连接"), tr("正在验证设备身份。键鼠输入已暂停。"), true);
        else if (viewer_)
            viewer_->showInterrupted(label_->text(), false);
        break;
    case DesktopSession::Waiting:
        label_->setText(tr("等待 %1 同意桌面请求…").arg(name));
        if (viewer_ && session_.internet())
            viewer_->showInternetInterrupted((control ? tr("等待 %1 允许控制") : tr("等待 %1 允许查看")).arg(name),
                session_.route().route == ConnectionRoute::Relay ? tr("已通过加密中继验证设备身份。对方同意后才会恢复会话。")
                                                                  : tr("已通过直连验证设备身份。对方同意后才会恢复会话。"), true);
        else if (viewer_)
            viewer_->showInterrupted(label_->text(), false);
        break;
    case DesktopSession::Requested: {
        if (!publicHost)
            label_->setText(
            (session_.extended()
                 ? (control ? tr("%1 请求查看和切换显示器、使用键鼠。文件需逐次接收，剪贴板需双方开启。")
                            : tr("%1 请求查看桌面并切换显示器。"))
                 : (control ? tr("%1 请求查看主屏幕并使用键鼠。") : tr("%1 请求查看主屏幕。")))
                .arg(name));
        showDevicesWindow(*window());
        QApplication::alert(window());
        break;
    }
    case DesktopSession::Sharing:
        if (!privacyBar_) {
            if (QGuiApplication::platformName() != QStringLiteral("offscreen")) {
                sleepGuard_ = createShareSleepGuard([this] { updateHostDisplays(); });
                if (hasLaptopBattery()) {
                    lastLidClosed_ = isLidClosed();
                    lidPoll_.start();
                }
            }
            privacyBar_ = std::make_unique<HostPrivacyBar>(session_);
            if (!publicHost)
                label_->setText(tr("正在准备共享桌面…"));
        }
        updateSound();
        if (control && session_.extended())
            addTransferBar();
        updateHostDisplays();
        if (privacyBar_)
            privacyBar_->show();
        break;
    case DesktopSession::Viewing:
        if (session_.supportsInitialMediaPrefs()) {
            pendingPeerQuality_.reset();
            pendingPeerFrameRate_.reset();
        } else {
            loadPeerMediaPreferences();
        }
        if (session_.state() != DesktopSession::Viewing)
            return;
        label_->setText((control ? tr("正在控制 %1 的桌面。") : tr("正在查看 %1 的桌面。")).arg(name));
        openViewer();
        if (control && session_.extended())
            addTransferBar();
        if (!session_.extended())
            startPlayer();
        applyPendingPeerQuality();
        break;
    }
    updateCursorPolling();
    updateCursorAction();
}

void DesktopControls::addTransferBar()
{
    if (transfer_)
        return;
    auto &data = session_.dataLink();
    auto *window = viewer_.data();
    transfer_ = new TransferBar(data, window ? static_cast<QWidget *>(window) : this, window);
    if (window) {
        window->addTools(transfer_);
        connect(window, &DesktopViewer::filesDropped, transfer_, &TransferBar::sendFiles);
        connect(transfer_, &TransferBar::clipboardSynced, window,
                [window](const QString &summary) { window->setStatus(summary, 2000); });
        auto updateDrops = [this] {
            auto &link = session_.dataLink();
            if (viewer_)
                viewer_->allowFileDrops(link.ready() && link.fileState() == SessionData::NoFile);
        };
        connect(&data, &SessionData::changed, transfer_, updateDrops);
        updateDrops();
    } else
        column_->addWidget(transfer_);
}

bool DesktopControls::startVirtualDisplay()
{
    virtualDisplayAttempted_ = true;
    virtualDisplayError_.clear();
    const auto status = virtualDisplayDriverStatus();
    if (!status.supported || !status.installed) {
        virtualDisplayError_ = status.requiresInstall
            ? tr("%1 请前往「设置 → 虚拟显示器」安装驱动。").arg(status.detail)
            : tr("%1 请接入显示器后重新共享。").arg(status.detail);
        return false;
    }
    const auto size = virtualDisplayPreferredSize();
#ifdef Q_OS_MACOS
    const bool hiDPI = effectiveVirtualDisplayHiDPI(size, virtualDisplayHiDPI());
    // 枚举拓扑后屏幕仍可能再次休眠，创建前再检查一次。
    if (sleepGuard_ && sleepGuard_->isDisplayAsleep()) {
        virtualDisplayError_ = tr(macDisplayWakeFailure);
        return false;
    }
#else
    constexpr bool hiDPI = false;
#endif
    const VirtualDisplayConfig config{size.width(), size.height(), session_.frameRate() >= 120 ? 120 : 60, hiDPI};
    virtualDisplay_ = createVirtualDisplayController();
    if (!virtualDisplay_->create(config, &virtualDisplayError_)) {
        virtualDisplay_.reset();
        return false;
    }
    virtualDisplayWait_.start();
    return true;
}

void DesktopControls::updateHostDisplays()
{
    if (session_.state() != DesktopSession::Sharing)
        return;
    // 离屏测试只走共享协议和界面，跳过系统采集与虚拟显示器。
    if (QGuiApplication::platformName() == QStringLiteral("offscreen")) {
        if (privacyBar_)
            privacyBar_->placeOnScreen(QGuiApplication::primaryScreen());
        return;
    }

#ifdef Q_OS_WIN
    if (!sessionPoll_.isActive()) sessionPoll_.start();
    const auto route = currentHostDesktop();
    if (route != HostDesktop::User) {
        if (!session_.authorizedForLockScreen())
            return session_.stop(tr("此设备需要被控用户在桌面确认，尚未获准锁屏直连。"));
        if (!console_) {
            session_.setHostScreenLocked(true);
            for (const auto &screen : session_.displays())
                if (screen.id == session_.displayId()) beforeLockScreen_ = screen.persistentId;
            console_ = std::make_unique<ConsoleBridge>(session_.peerOS(), session_.interactive(), virtualDisplayMode(),
                                                       virtualDisplayPreferredSize(), [this] { topology_.start(); });
        }
        console_->poll();
        if (console_->needsVirtualDisplay() && !virtualDisplay_ && !virtualDisplayAttempted_) {
            retainHeadless_ = virtualDisplayMode() == VirtualDisplayMode::AutoWhenEmpty;
            if (!startVirtualDisplay()) return session_.stop(virtualDisplayError_);
        }
        if (!console_->error().isEmpty()) {
            // 管道报错前若系统已解锁回到普通桌面，跳过报错并平滑恢复普通采集。
            if (currentHostDesktop() != HostDesktop::User)
                return session_.stop(console_->error());
            console_.reset();
            session_.setHostScreenLocked(false);
            captureFailures_ = 0;
            captureError_.reset();
        } else {
            QSize dimensions = console_->size();
            if (dimensions.isEmpty()) {
                const auto &displays = session_.displays();
                const auto previous = std::find_if(displays.cbegin(), displays.cend(), [](const auto &screen) {
                    return screen.id == lockDisplayId && !screen.pixels.isEmpty();
                });
                dimensions = previous == displays.cend() ? QSize(1920, 1080) : previous->pixels;
            } else {
                virtualDisplayWait_.stop();
            }
            session_.updateHostDisplays({{lockDisplayId, tr("Windows 锁屏"), dimensions, true, {}, DisplayOutput::SignIn}});
            return;
        }
    }
    if (console_) {
        console_.reset();
        session_.setHostScreenLocked(false);
        captureFailures_ = 0;
        captureError_.reset();
    }
    auto available = desktopDisplays();
    if (GetSystemMetrics(SM_REMOTESESSION)) {
        for (auto &screen : available)
            if (screen.output == DisplayOutput::Remote) screen.output = DisplayOutput::Physical;
    }
    const auto mode = virtualDisplayMode();
    auto plan = windowsDisplayPlan(available, mode, session_.displayId());
    retainHeadless_ = plan.retain;
    if (plan.retain && !plan.attach) {
        if (!headlessWorkspace_) headlessWorkspace_ = std::make_unique<HeadlessWorkspace>();
        QString error;
        if (!headlessWorkspace_->select(available, error)) return session_.stop(error);
    } else if (!plan.retain) {
        headlessWorkspace_.reset();
    }
    if (virtualDisplay_ && !plan.retain && mode != VirtualDisplayMode::AlwaysOnShare &&
        (mode == VirtualDisplayMode::Disabled || virtualDisplay_->displayId() != session_.displayId())) {
        virtualDisplay_.reset();
        plan = windowsDisplayPlan(desktopDisplays(), mode, session_.displayId());
    }
    if (plan.attach) {
        if (virtualDisplay_ && !virtualDisplayWait_.isActive()) {
            virtualDisplayWaitAttempts_ = 0;
            virtualDisplayWait_.start();
        }
        if (!virtualDisplay_ && !virtualDisplayAttempted_) startVirtualDisplay();
        if (virtualDisplayWait_.isActive() && virtualDisplayWaitAttempts_ < virtualDisplayWaitLimit) return;
        if (virtualDisplay_ && !retriedAttach_) {
            retriedAttach_ = true;
            virtualDisplay_.reset();
            virtualDisplayWaitAttempts_ = 0;
            if (startVirtualDisplay()) return;
        }
        return session_.stop(virtualDisplayError_.isEmpty() ? tr("Windows 尚未激活 WWMM 虚拟显示器。") : virtualDisplayError_);
    }
    retriedAttach_ = false;
    virtualDisplayWait_.stop();
    virtualDisplayWaitAttempts_ = 0;
    virtualDisplayAttempted_ = false;
    auto displays = std::move(plan.screens);
    const bool preferVirtual = mode == VirtualDisplayMode::AlwaysOnShare;
#elif defined(Q_OS_MACOS)
    const bool asleep = sleepGuard_ && sleepGuard_->isDisplayAsleep();
    if (asleep && displayWakeWaitAttempts_ < displayWakeWaitLimit) {
        if (!displayWakeWait_.isActive()) {
            virtualDisplayWait_.stop();
            virtualDisplayWaitAttempts_ = 0;
            displayWakeWait_.start();
            sleepGuard_->wakeDisplay();
        }
        return;
    }
    displayWakeWait_.stop();
    const auto mode = virtualDisplayMode();
    const auto current = session_.displayId();
    const auto virtualId = virtualDisplay_ ? virtualDisplay_->displayId() : 0;
    const bool mirroring = virtualDisplay_ && virtualDisplay_->isMirroringBuiltIn();
    auto plan = macDisplayPlan(desktopDisplays(), mode, isLidClosed(), hasExternalPhysicalDisplay(virtualId),
                               mirroring, current);
    // 超时后复核系统状态，仍在休眠时提交显示配置会阻塞界面和心跳。
    const bool wakeTimedOut = asleep && sleepGuard_->isDisplayAsleep();
    if (!wakeTimedOut)
        displayWakeWaitAttempts_ = 0;
    if (plan.attach) {
        if (macVirtualDisplayRetry_.isActive())
            return;
        if (!virtualDisplay_) {
            if (startVirtualDisplay())
                return;
        } else if (wakeTimedOut) {
            virtualDisplayError_ = tr(macDisplayWakeFailure);
        } else if (virtualDisplayWaitAttempts_ < virtualDisplayWaitLimit) {
            if (!virtualDisplayWait_.isActive())
                virtualDisplayWait_.start();
            return;
        } else {
            virtualDisplayError_ = tr("等待 macOS 激活 WWMM 虚拟显示器超时。");
        }
        virtualDisplayWait_.stop();
        virtualDisplayWaitAttempts_ = 0;
        virtualDisplay_.reset();
        if (macVirtualDisplayRetries_ >= macVirtualDisplayRetryLimit)
            return session_.stop(tr("macOS 虚拟显示器重试 %1 次后仍未就绪。%2")
                                     .arg(macVirtualDisplayRetries_).arg(virtualDisplayError_));
        ++macVirtualDisplayRetries_;
        macVirtualDisplayRetry_.start();
        return;
    }
    if (wakeTimedOut)
        return session_.stop(tr(macDisplayWakeFailure));
    macVirtualDisplayRetry_.stop();
    macVirtualDisplayRetries_ = 0;
    virtualDisplayWait_.stop();
    virtualDisplayWaitAttempts_ = 0;
    virtualDisplayAttempted_ = false;
    if (virtualDisplay_ && !plan.needVirtualDisplay && (mode == VirtualDisplayMode::Disabled || virtualId != current)) {
        virtualDisplay_.reset();
        topology_.start();
        return;
    }
    if (plan.mirrorBuiltIn || mirroring) {
        const auto ready = std::find_if(plan.screens.cbegin(), plan.screens.cend(), [virtualId](const auto &d) {
            return d.output == DisplayOutput::WwmmVirtual && (!virtualId || d.id == virtualId);
        });
        if (ready != plan.screens.cend()) {
            if (!virtualDisplay_)
                virtualDisplay_ = useExistingMacVirtualDisplay(ready->id);
            if (virtualDisplay_->setMirrorBuiltIn(plan.mirrorBuiltIn)) {
                topology_.start();
                return;
            }
        }
    }
    auto displays = std::move(plan.screens);
    const bool preferVirtual = plan.preferVirtualDisplay;
#endif
    const auto virtualScreen = std::find_if(displays.begin(), displays.end(), [](const auto &d) {
        return d.output == DisplayOutput::WwmmVirtual;
    });
    if (preferVirtual && !session_.displayId() && virtualScreen != displays.end()) {
        // 首次选屏时锁定虚拟屏，随后发布完整拓扑，保留手动切换和已保存的物理屏偏好。
        std::rotate(displays.begin(), virtualScreen, std::next(virtualScreen));
        session_.updateHostDisplays({displays.first()});
    }
    // 先更新拓扑，让原屏幕消失时正常切屏。仍使用原采集时再按现有策略恢复视频。
    const bool restart = captureError_ && session_.extended() && displays != session_.displays();
#ifdef Q_OS_WIN
    session_.updateHostDisplays(std::move(displays), restart, std::exchange(beforeLockScreen_, {}));
#else
    session_.updateHostDisplays(std::move(displays), restart);
#endif
    if (captureError_) {
        const auto error = *std::exchange(captureError_, std::nullopt);
        ++captureFailures_;
        if (callbacks_)
            callbacks_->clearCaptureFailures = true;
        if (captureFailures_ >= captureFailureLimit || !session_.recoverVideo(error))
            session_.stop(error);
    }
    if (privacyBar_)
        privacyBar_->placeOnScreen(screenForDisplay(session_.displayId()));
}

void DesktopControls::switchDisplay(bool formatOnly)
{
    // 切编码或帧率时保留原生表面上的最后一帧，接下来只接受新边界后的关键帧。
    if (formatOnly && session_.frameRateProtocol() && player_ && playerQuality_ == session_.quality()) {
        if (playerCodec_ != session_.codec() || playerChroma_ != session_.chroma()) {
            if (player_->setVideoFormat(session_.codec(), session_.chroma())) {
                ++callbacks_->formatGeneration;
                playerCodec_ = session_.codec();
                playerChroma_ = session_.chroma();
                callbacks_->failedFrameRate = 0;
                callbacks_->awaitingFormatFrame = true;
                callbacks_->presented = 0;
                callbacks_->receivedStamp.reset();
                callbacks_->presentationStall.invalidate();
                return;
            }
        } else if (!callbacks_->failedFrameRate)
            return;
    }
    retireMedia(formatOnly);
    if (session_.state() == DesktopSession::Sharing) {
        if (QGuiApplication::platformName() == QStringLiteral("offscreen"))
            return;
#ifdef Q_OS_MACOS
        // 自动模式切回物理屏后，重新过滤仅为上一次选择保留的虚拟屏。
        if (!formatOnly && virtualDisplayMode() == VirtualDisplayMode::AutoWhenEmpty)
            topology_.start();
#endif
        if (privacyBar_)
            privacyBar_->placeOnScreen(screenForDisplay(session_.displayId()));
        QString name;
        for (const auto &d : session_.displays())
            if (d.id == session_.displayId())
                name = d.name;
        if (!session_.internet())
            label_->setText(
            tr("%1 正在%2 %3")
                .arg(session_.peerName(), session_.interactive() ? tr("控制") : tr("查看"), name));
        startCapture();
#ifdef Q_OS_WIN
        if (console_) return;
#endif
        if (session_.interactive() && !formatOnly) {
            inputSink_ = createInputSink(session_.displayId());
            input_ = std::make_unique<HostInput>(session_.peerOS(), localOS(), *inputSink_);
            focusTimer_->start();
            refreshInputFocus();
            refreshCapsLock(true);
        }
        updateCursorPolling(!formatOnly);
    } else if (session_.state() == DesktopSession::Viewing && viewer_) {
        if (!formatOnly) {
            viewerCursorShape_.reset();
            viewer_->clearRemoteCursorShape();
            viewer_->inputSurface()->changeDisplay();
        }
        viewer_->setDisplays(session_.displays(), session_.displayId());
        viewer_->waitForPicture(formatOnly ? tr("正在调整画质…") : tr("正在切换显示器…"));
        updateConnectionStats();
        startPlayer();
        applyPendingPeerQuality();
    }
}

void DesktopControls::refreshInputFocus()
{
    if (!input_ || focusPending_)
        return;
    focusPending_ = true;
    auto *watcher = new QFutureWatcher<InputFocus>(this);
    connect(watcher, &QFutureWatcher<InputFocus>::finished, this, [this, watcher, gate = callbacks_] {
        const auto kind = watcher->result();
        watcher->deleteLater();
        if (!input_ || gate != callbacks_)
            return;
        focusPending_ = false;
        if (lastFocus_ != kind) {
            input_->setFocus(kind);
            lastFocus_ = kind;
            session_.reportFocus(kind);
        }
    });
    watcher->setFuture(QtConcurrent::run(&focusedInputKind));
}

void DesktopControls::refreshCapsLock(bool force)
{
    if (session_.state() != DesktopSession::Sharing || !session_.interactive() ||
        !session_.supportsCapsLockState() || QGuiApplication::platformName() == QStringLiteral("offscreen"))
        return;
    const bool on = systemCapsLockOn();
    if (force || lastCapsLock_ != on) {
        lastCapsLock_ = on;
        session_.reportCapsLock(on);
    }
}

void DesktopControls::startCapture()
{
    auto send = session_.directFrameSender();
    if (!send)
        return;
    auto gate = callbacks_ = std::make_shared<Callbacks>(this);
#ifdef Q_OS_WIN
    if (console_) {
        capture_ = console_->capture(std::move(send), session_.quality(), session_.codec(), session_.chroma(),
                                     session_.captureBitrate());
        return;
    }
#endif
    gate->clearCaptureFailures = captureFailures_ > 0;
    const bool trackMotion = session_.quality() >= VideoQuality::FullHD;
    capture_ = captureDesktop(
        [gate, send = std::move(send), trackMotion](QByteArray data, quint32 stamp, bool key) {
            if (!gate->captureActive)
                return;
            send(std::move(data), stamp, key);
            const bool clearFailures = gate->clearCaptureFailures && gate->clearCaptureFailures.exchange(false);
            bool startMotionTimer = false;
            if (trackMotion) {
                const auto previous = gate->capturedStamp.exchange(stamp);
                if (previous >= 0 && quint32(stamp - quint32(previous)) < 9000) {
                    gate->lastMotionUs = videoClockUs();
                    // 静止计时已在等待时，只更新时间戳，无需再通知界面。
                    startMotionTimer = !gate->motionPending && !gate->motionPending.exchange(true);
                }
            }
            if (clearFailures || startMotionTimer)
                Callbacks::post(gate, [clearFailures, startMotionTimer](DesktopControls *ui) {
                    if (clearFailures)
                        ui->captureFailures_ = 0;
                    if (startMotionTimer && !ui->settleMotion_.isActive())
                        ui->settleMotion_.start(settleMotionMs);
                });
        },
        [gate](QString error) {
            Callbacks::post(gate, [gate, error](DesktopControls *ui) {
                if (std::exchange(gate->captureFailed, true))
                    return;
                QTimer::singleShot(280, ui, [ui, gate, error] {
                    if (ui->callbacks_ != gate)
                        return;
                    ui->captureError_ = error;
                    ui->updateHostDisplays();
                });
            });
        },
        session_.displayId(), session_.quality(), session_.captureCursorVisible(), [gate] {
            Callbacks::post(gate, [](DesktopControls *ui) { ui->session_.reportCursorUnavailable(); });
        }, session_.frameRate(), [gate](int activeFps, QString reason) {
            Callbacks::post(gate, [activeFps, reason](DesktopControls *ui) {
                ui->session_.reportFrameRateFallback(activeFps, reason);
            });
        }, session_.codec(), session_.chroma(), session_.captureBitrate());
}

void DesktopControls::openViewer()
{
    const bool control = session_.interactive();
    const auto name = session_.peerName();
    const auto title = (control ? tr("%1 · 控制桌面") : tr("%1 · 只读桌面")).arg(name);
    if (viewer_) {
        viewer_->setPeerIdentity(session_.peerKey());
        viewer_->setPeerOS(session_.peerOS());
        viewer_->setRemoteCapsLock(session_.remoteCapsLock());
        viewer_->inputSurface()->setMacKeyboard(session_.usesMacKeyboard());
        viewer_->inputSurface()->setPhysicalKeyPassthrough(physicalKeys_->isChecked());
        viewer_->showDesktop(session_.richMedia(), session_.frameRateProtocol());
        viewer_->showQuality(session_.qualityLimit(), session_.quality());
        viewer_->showFrameRate(session_.frameRateLimit(), session_.frameRate(), session_.frameRateProtocol());
        viewer_->showBitrateLimit(session_.bitrateLimitMbps(), session_.supportsBitrateControl());
        viewer_->setPeerName(name);
        viewer_->setWindowTitle(title);
        updateConnectionStats();
        if (control)
            viewer_->focusVideo();
        return;
    }
    const bool mapsMacKeys = control && localOS() == DesktopOS::windows && session_.peerOS() == DesktopOS::macOS;
    auto *window = new DesktopViewer(nullptr, control, session_.richMedia(), {localCursor_, remoteCursor_, dynamicCursor_},
                                     mapsMacKeys ? macKeysAction_ : nullptr, physicalKeys_, naturalScroll_);
    viewer_ = window;
    // 关闭会话时延迟删除窗口，退出应用时也立即回收尚未处理延迟删除的窗口。
    connect(this, &QObject::destroyed, window, [window] { delete window; });
    viewer_->setPeerIdentity(session_.peerKey());
    viewer_->setPeerOS(session_.peerOS());
    viewer_->setRemoteCapsLock(session_.remoteCapsLock());
    viewer_->setLocalCursorVisible(localCursor_->isChecked());
    viewer_->showQuality(session_.qualityLimit(), session_.quality());
    viewer_->showFrameRate(session_.frameRateLimit(), session_.frameRate(), session_.frameRateProtocol());
    viewer_->showBitrateLimit(session_.bitrateLimitMbps(), session_.supportsBitrateControl());
    connect(viewer_, &DesktopViewer::cancelRecoveryRequested, &session_, &DesktopSession::cancelInternetRecovery);
    connect(viewer_, &DesktopViewer::reconnectRequested, this, [this] {
        if (session_.state() != DesktopSession::Interrupted)
            return;
        if (session_.internet()) {
            emit session_.retryInternet();
            return;
        }
        if (const auto peer = reconnectPeer())
            session_.view(*peer, session_.interactive());
        else if (const auto endpoint = session_.reconnectEndpoint())
            session_.viewEndpoint(session_.peerKey(), *endpoint, session_.interactive());
    });
    connect(viewer_, &DesktopViewer::qualityRequested, this, [this](VideoQuality quality) {
        if (session_.state() != DesktopSession::Viewing)
            return;
        pendingPeerQuality_.reset();
        for (const auto &option : qualityPreferences)
            if (quality == option.quality) {
                savePeerPreference(QStringLiteral("quality"), QString::fromLatin1(option.value));
                session_.chooseQuality(quality);
                break;
            }
    });
    connect(viewer_, &DesktopViewer::frameRateRequested, this, [this](int fps) {
        if (session_.state() != DesktopSession::Viewing || !validFrameRate(fps))
            return;
        savePeerPreference(QStringLiteral("frameRate"), fps);
        session_.chooseFrameRate(fps);
    });
    connect(viewer_, &DesktopViewer::bitrateLimitRequested, this, [this](int mbps) {
        if (session_.state() != DesktopSession::Viewing || !session_.supportsBitrateControl() ||
            !validBitrateLimitMbps(mbps))
            return;
        savePeerPreference(QStringLiteral("bitrateLimitMbps"), mbps);
        session_.chooseBitrateLimitMbps(mbps);
    });
    connect(viewer_, &DesktopViewer::videoFormatRequested, this, [this](VideoCodec codec, VideoChroma chroma) {
        if (session_.state() != DesktopSession::Viewing)
            return;
        for (const auto &format : videoFormatPreferences)
            if (format.codec == codec && format.chroma == chroma) {
                savePeerPreference(QStringLiteral("videoFormat"), QString::fromLatin1(format.value));
                session_.chooseVideoFormat(codec, chroma);
                break;
            }
    });
    connect(viewer_, &DesktopViewer::soundRequested, &session_, &DesktopSession::enableSound);
    viewer_->setPeerName(name);
    viewer_->setWindowTitle(title);
    connect(viewer_, &DesktopViewer::displayRequested, &session_, &DesktopSession::chooseDisplay);
    connect(viewer_, &DesktopViewer::viewportChanged, this, [this] {
        if (!player_)
            return;
        player_->setViewport(viewer_->inputSurface()->viewport());
        if (callbacks_->receivedStamp && !frameTimer_.isActive()) {
            frameClock_.start();
            frameTimer_.start();
        }
    });
    if (control) {
        auto *surface = viewer_->inputSurface();
        surface->setMacKeyboard(session_.usesMacKeyboard());
        connect(&session_, &DesktopSession::macKeyboardChanged, surface, &InputWindow::setMacKeyboard);
        connect(surface, &InputWindow::input, this, [this](const InputEvent &event) {
            if (session_.supportsRttProbe() && localOS() == DesktopOS::macOS &&
                session_.peerOS() == DesktopOS::windows && isWindowsTaskViewKey(event)) {
                session_.sendInput(InputEvent{});
                sendRemoteShortcut(RemoteShortcut::SwitchApp);
            } else {
                session_.sendInput(event);
            }
        });
        connect(viewer_, &DesktopViewer::remoteShortcutRequested, this, &DesktopControls::sendRemoteShortcut);
        connect(viewer_, &DesktopViewer::capsLockToggleRequested, this, [this] {
            InputEvent event;
            event.key = capsLockUsage;
            event.kind = InputKind::KeyDown;
            session_.sendInput(event, false);
            event.kind = InputKind::KeyUp;
            session_.sendInput(event, false);
            if (viewer_)
                viewer_->focusVideo();
        });
    }
    connect(viewer_, &QDialog::finished, this, [this] { session_.stop(); });
    updateConnectionStats();
    viewer_->show();
    if (control)
        viewer_->focusVideo();
}

void DesktopControls::showMacKeyboardHint()
{
    if (viewer_ && viewerHasPicture_ && !macHintShown_ && session_.usesMacKeyboard()) {
        macHintShown_ = true;
        viewer_->setStatus(tr("已启用 Mac 键位映射（Alt=⌘，Win=⌥），按 Ctrl+Alt+Shift+F12 释放键盘"), 5000, true);
    }
}

void DesktopControls::sendRemoteShortcut(RemoteShortcut shortcut)
{
    const auto target = session_.peerOS();
    if (shortcut == RemoteShortcut::Overview && localOS() == DesktopOS::macOS &&
        target == DesktopOS::windows && !session_.supportsRttProbe()) {
        viewer_->setStatus(tr("共享端版本暂不支持发送任务视图快捷键。"));
        return;
    }
    if (shortcut != RemoteShortcut::SwitchApp)
        session_.sendInput(InputEvent{});
    // 组合键已使用目标平台的 HID 键码，跳过 Windows 查看 macOS 时的 Alt 与 Win 映射。
    for (const auto &event : remoteShortcutEvents(shortcut, target))
        session_.sendInput(event, false);
}

void DesktopControls::startPlayer(decltype(&playDesktop) createPlayer)
{
    // 离屏平台的窗口 ID 无法交给原生播放器。
    if (createPlayer == playDesktop && QGuiApplication::platformName() == QStringLiteral("offscreen"))
        return;
    playerQuality_ = session_.quality();
    playerCodec_ = session_.codec();
    playerChroma_ = session_.chroma();
    auto gate = callbacks_ = std::make_shared<Callbacks>(this);
    player_ = createPlayer(
        viewer_->videoView(),
        [gate](quint32 stamp) {
            gate->displayedStamp = stamp;
            gate->awaitingFormatFrame = false;
            const bool firstPicture = gate->firstPicture.exchange(false);
            ++gate->presented;
            if (firstPicture)
                Callbacks::post(gate, [](DesktopControls *ui) {
                    ui->session_.picturePresented();
                    if (ui->viewer_ && ui->session_.state() == DesktopSession::Viewing) {
                        ui->viewer_->pictureShown();
                        if (ui->session_.interactive())
                            ui->viewer_->inputSurface()->presented();
                        ui->viewerHasPicture_ = true;
                        ui->showMacKeyboardHint();
                    }
                });
        },
        Callbacks::error(gate), playerCodec_, playerChroma_);
    player_->setFrameRate(session_.frameRate());
    player_->setViewport(viewer_->inputSurface()->viewport());
}
} // namespace wwmm
