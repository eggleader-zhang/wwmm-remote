#include "input_window.h"
#include "transfer_bar.h"
#ifdef Q_OS_WIN
#include "../platform/windows/keyboard_grab.h"
#include "../platform/windows/wheel_source.h"
#include <QApplication>
#endif
#include <QDragEnterEvent>
#include <QGuiApplication>
#include <QInputDevice>
#include <QInputMethod>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QWheelEvent>

namespace wwmm {
QPoint adjustWheelDelta(QPoint delta, bool eventInverted, bool fromTouchPad, DesktopOS localOs,
                        DesktopOS peerOs, bool naturalScroll, bool windowsPadReversed)
{
    if (peerOs != DesktopOS::macOS || (localOs != DesktopOS::macOS && localOs != DesktopOS::windows))
        return delta;
    const bool naturalPad = localOs == DesktopOS::windows && fromTouchPad && !windowsPadReversed;
    const bool currentNatural = eventInverted || naturalPad;
    return naturalScroll == currentNatural ? delta : -delta;
}

namespace {
quint8 fallbackKey(int key)
{
    if (key >= Qt::Key_A && key <= Qt::Key_Z)
        return quint8(key - Qt::Key_A + 4);
    if (key >= Qt::Key_1 && key <= Qt::Key_9)
        return quint8(key - Qt::Key_1 + 30);
    if (key >= Qt::Key_F1 && key <= Qt::Key_F12)
        return quint8(key - Qt::Key_F1 + 58);
    switch (key) {
    case Qt::Key_0:
        return 39;
    case Qt::Key_Return:
        return 40;
    case Qt::Key_Enter:
        return 88;
    case Qt::Key_Escape:
        return 41;
    case Qt::Key_Backspace:
        return 42;
    case Qt::Key_Tab:
    case Qt::Key_Backtab:
        return 43;
    case Qt::Key_Space:
        return 44;
    case Qt::Key_Delete:
        return 76;
    case Qt::Key_Insert:
        return 73;
    case Qt::Key_Home:
        return 74;
    case Qt::Key_End:
        return 77;
    case Qt::Key_PageUp:
        return 75;
    case Qt::Key_PageDown:
        return 78;
    case Qt::Key_Right:
        return 79;
    case Qt::Key_Left:
        return 80;
    case Qt::Key_Down:
        return 81;
    case Qt::Key_Up:
        return 82;
    case Qt::Key_Shift:
        return 225;
    case Qt::Key_Alt:
        return 226;
    case Qt::Key_AltGr:
        return 230;
    case Qt::Key_Control:
        return localOS() == DesktopOS::macOS ? 227 : 224;
    case Qt::Key_Meta:
        return localOS() == DesktopOS::macOS ? 224 : 227;
    default:
        return 0;
    }
}

quint8 physicalKey(const QKeyEvent &e)
{
#ifdef Q_OS_MACOS
    // kVK_ANSI_A is zero even when the active layout puts another letter there.
    if (e.timestamp() || e.nativeVirtualKey() || e.key() == Qt::Key_A || e.nativeScanCode() ||
        e.nativeModifiers())
        return hidKey(DesktopOS::macOS, int(e.nativeVirtualKey()));
#else
    if (e.key() == Qt::Key_AltGr)
        return 230;
    const auto native = e.nativeScanCode();
    const bool extended = (native & 0xff00) == 0xe000 || (native & 0x100) || (e.nativeModifiers() & 0x01000000);
    if (const auto usage = windowsKeyUsage(e.nativeVirtualKey(), native, extended))
        return usage;
#endif
    return fallbackKey(e.key());
}

quint8 currentModifiers(Qt::KeyboardModifiers qt, quint8 previous, quint32 native = 0)
{
    auto group = [&](bool present, quint8 bits, quint8 fallback) -> quint8 {
        return present ? ((previous & bits) ? (previous & bits) : fallback) : 0;
    };
#ifdef Q_OS_MACOS
    constexpr quint32 sides[] = {1, 2, 0x20, 8, 0x2000, 4, 0x40, 0x10};
    quint8 actual = 0;
    for (int i = 0; i < 8; i++)
        if (native & sides[i])
            actual |= quint8(1u << i);
    if (actual)
        previous = actual;
    const auto ctrl = Qt::MetaModifier, gui = Qt::ControlModifier;
#else
    Q_UNUSED(native);
    const auto ctrl = Qt::ControlModifier, gui = Qt::MetaModifier;
#endif
    return group(qt.testFlag(ctrl), 0x11, 1) | group(qt.testFlag(Qt::ShiftModifier), 0x22, 2) |
           group(qt.testFlag(Qt::AltModifier) || qt.testFlag(Qt::GroupSwitchModifier), 0x44, 4) |
           group(qt.testFlag(gui), 0x88, 8);
}

std::optional<MouseButton> buttonFor(Qt::MouseButton b)
{
    switch (b) {
    case Qt::LeftButton:
        return MouseButton::Left;
    case Qt::RightButton:
        return MouseButton::Right;
    case Qt::MiddleButton:
        return MouseButton::Middle;
    case Qt::BackButton:
        return MouseButton::Back;
    case Qt::ForwardButton:
        return MouseButton::Forward;
    default:
        return {};
    }
}

bool printable(QStringView text)
{
    if (text.isEmpty())
        return false;
    for (QChar c : text)
        if (c.unicode() < 32 || c.unicode() == 127 || (c.unicode() >= 0xf700 && c.unicode() <= 0xf8ff))
            return false;
    return true;
}
} // namespace

InputWindow::InputWindow(bool interactive) : interactive_(interactive)
{
    motion_.setSingleShot(true);
    motion_.setTimerType(Qt::PreciseTimer);
    motion_.setInterval(4);
    connect(&motion_, &QTimer::timeout, this, [this] {
        if (pendingMove_) {
            auto p = *pendingMove_;
            pendingMove_.reset();
            sendMove(p);
        }
    });
    connect(qApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
        updateInputCapture();
        if (state != Qt::ApplicationActive && interactive_)
            resetInput();
    });
    connect(qApp, &QGuiApplication::focusObjectChanged, this, [this] { updateInputCapture(); });
}

InputWindow::~InputWindow() = default;

void InputWindow::setPeerOS(DesktopOS os)
{
    peerOS_ = os;
#ifdef Q_OS_WIN
    updateWheelSource();
#endif
}

#ifdef Q_OS_WIN
void InputWindow::updateWheelSource()
{
    if (!interactive_ || !ready_ || !focused_ || peerOS_ != DesktopOS::macOS || !handle() ||
        QGuiApplication::applicationState() != Qt::ApplicationActive ||
        QGuiApplication::platformName() != QStringLiteral("windows")) {
        wheelSource_.reset();
    } else if (!wheelSource_) {
        wheelSource_ = std::make_unique<WindowsWheelSource>(winId());
    }
}

bool InputWindow::nativeEvent(const QByteArray &type, void *message, qintptr *result)
{
    if (wheelSource_ && message && type == "windows_generic_MSG")
        wheelSource_->observe(message);
    return QWindow::nativeEvent(type, message, result);
}
#endif

void InputWindow::setMacKeyboard(bool enabled)
{
    if (macKeyboard_ == enabled)
        return;
    macKeyboard_ = enabled;
    resetInput(false); // The session fences the old mode with a reliable Reset.
    updateInputCapture();
}

bool InputWindow::keyboardGrabbed() const
{
#ifdef Q_OS_WIN
    return grab_ && grab_->installed();
#else
    return false;
#endif
}

void InputWindow::updateInputCapture()
{
#ifdef Q_OS_WIN
    updateWheelSource();
    const bool active = macKeyboard_ && interactive_ && ready_ && focused_ && isVisible() &&
                        QGuiApplication::applicationState() == Qt::ApplicationActive &&
                        QGuiApplication::focusObject() == this && !QApplication::activePopupWidget();
    if (!active) {
        if (grab_) {
            ++grabGeneration_;
            grab_.reset();
            resetInput();
        }
        return;
    }
    if (grab_) {
        grab_->setAcceptsText(acceptsText());
        return;
    }
    const auto generation = ++grabGeneration_;
    grab_ = std::make_unique<WindowsKeyboardGrab>(reinterpret_cast<HWND>(winId()), acceptsText());
    connect(grab_.get(), &WindowsKeyboardGrab::key, this, [this, generation](quint8 usage, bool down, quint8 mods) {
        if (generation != grabGeneration_)
            return;
        mods_ = mods;
        InputEvent event;
        event.kind = down ? InputKind::KeyDown : InputKind::KeyUp;
        event.key = usage;
        event.mods = mods;
        emit input(event);
    }, Qt::QueuedConnection);
    connect(grab_.get(), &WindowsKeyboardGrab::releaseRequested, this, [this, generation] {
        if (generation == grabGeneration_) {
            focused_ = false;
            updateInputCapture();
            resetInput();
            emit keyboardReleaseRequested();
        }
    }, Qt::QueuedConnection);
    connect(grab_.get(), &WindowsKeyboardGrab::toggleFullScreenRequested, this, [this, generation] {
        if (generation == grabGeneration_) {
            resetInput();
            emit toggleFullScreenRequested();
        }
    }, Qt::QueuedConnection);
    connect(grab_.get(), &WindowsKeyboardGrab::unavailable, this, [this, generation] {
        if (generation == grabGeneration_)
            emit keyboardGrabFailed();
    }, Qt::QueuedConnection);
    grab_->start();
#endif
}

void InputWindow::presented()
{
    ready_ = true;
    updateInputCapture();
    if (focused_)
        QGuiApplication::inputMethod()->update(Qt::ImQueryAll);
    emit firstPictureShown();
}

void InputWindow::changeDisplay()
{
    resetInput();
    ready_ = false;
    updateInputCapture();
    picture_ = {};
    emit pictureSizeChanged();
}

void InputWindow::cancelPreedit()
{
    resetting_ = true;
    if (QGuiApplication::focusObject() == this)
        QGuiApplication::inputMethod()->reset();
    resetting_ = false;
    if (composing_)
        emit preeditChanged({});
    composing_ = false;
}

void InputWindow::setInputFocus(InputFocus kind)
{
    if (kind == focus_)
        return;
    cancelPreedit();
    focus_ = kind;
    updateInputCapture();
    if (QGuiApplication::focusObject() == this)
        QGuiApplication::inputMethod()->update(Qt::ImQueryAll);
}

void InputWindow::setPhysicalKeyPassthrough(bool enabled)
{
    if (physicalKeyPassthrough_ == enabled)
        return;
    physicalKeyPassthrough_ = enabled;
    if (enabled)
        cancelPreedit();
    updateInputCapture();
    if (QGuiApplication::focusObject() == this)
        QGuiApplication::inputMethod()->update(Qt::ImQueryAll);
}

void InputWindow::resetInput(bool notify)
{
    motion_.stop();
    pendingMove_.reset();
    held_.clear();
    mods_ = buttons_ = 0;
    cancelPreedit();
    if (notify && ready_) {
        InputEvent e;
        e.kind = InputKind::Reset;
        emit input(e);
    }
}

void InputWindow::handleKey(QKeyEvent *event)
{
    const bool down = event->type() == QEvent::KeyPress;
    if (!down && event->isAutoRepeat())
        return;
#ifdef Q_OS_WIN
    // 忽略 AltGr 的伴生左 Ctrl，避免回退映射或修饰键状态误用该事件。
    if (event->nativeVirtualKey() == 0xa2 && (event->nativeScanCode() & 0x200))
        return;
#endif
    const auto code = physicalKey(*event);
    const auto bit = modifierBit(code);
    InputEvent e;
    if (bit) {
        if (keyboardGrabbed() || event->isAutoRepeat())
            return;
        if (down)
            mods_ |= bit;
        else
            mods_ &= ~bit;
    } else {
        if (!keyboardGrabbed())
            mods_ = currentModifiers(event->modifiers(), mods_, event->nativeModifiers());
        if (!down) {
            if (!held_.contains(code))
                return;
            e.key = held_.take(code);
        } else if (composing_)
            return;
        else {
            bool allowsLetters = !(mods_ & (0x11 | 0x88));
#ifdef Q_OS_WIN
            const bool altGr = (mods_ & 0x40) || event->modifiers().testFlag(Qt::GroupSwitchModifier);
            allowsLetters = (allowsLetters && !(mods_ & 0x44)) || (!macKeyboard_ && altGr && !(mods_ & 0x88));
#endif
            if (acceptsText() && allowsLetters && printable(event->text()) && !held_.contains(code)) {
                e.kind = InputKind::Text;
                e.text = event->text();
                emit input(e);
                return;
            }
            if (acceptsText() && allowsLetters && event->key() >= Qt::Key_Dead_Grave &&
                event->key() <= Qt::Key_Dead_Longsolidusoverlay)
                return;
            if (!code)
                return;
            e.key = held_.value(code, code);
            if (event->key() == Qt::Key_Delete && code == 42)
                e.key = 76;
            held_[code] = e.key;
        }
    }
    if (bit)
        e.key = code;
    e.kind = down ? InputKind::KeyDown : InputKind::KeyUp;
    e.mods = mods_;
    if (event->key() >= Qt::Key_A && event->key() <= Qt::Key_Z)
        e.letter = quint8(event->key());
    emit input(e);
}

void InputWindow::sendMove(ScreenPoint point)
{
    InputEvent e;
    e.kind = InputKind::Move;
    e.point = point;
    emit input(e);
    motion_.start();
}

bool InputWindow::mouse(QMouseEvent *m)
{
    bool move = m->type() == QEvent::MouseMove;
    const bool down = m->type() == QEvent::MouseButtonPress || m->type() == QEvent::MouseButtonDblClick;
    const auto scale = devicePixelRatio();
    auto p = screenPoint(m->position() * scale, size() * scale, picture_, buttons_ != 0, viewport_);
    if (!p)
        return true;
    if (!move && down)
        requestActivate();
    if (move) {
        if (!focused_)
            return true;
        if (motion_.isActive())
            pendingMove_ = *p;
        else
            sendMove(*p);
        return true;
    }
    auto b = buttonFor(m->button());
    if (!b)
        return true;
    const auto bit = quint8(1u << (int(*b) - 1));
    if (bool(buttons_ & bit) == down)
        return true;
    pendingMove_.reset();
    motion_.stop();
    buttons_ ^= bit;
    caret_ = m->position();
    if (acceptsText())
        QGuiApplication::inputMethod()->update(Qt::ImCursorRectangle);
    InputEvent e;
    e.kind = down ? InputKind::ButtonDown : InputKind::ButtonUp;
    e.button = *b;
    e.point = *p;
    e.mods = keyboardGrabbed() ? mods_ : currentModifiers(m->modifiers(), mods_);
    emit input(e);
    return true;
}

bool InputWindow::wheel(QWheelEvent *w)
{
    if (!focused_)
        return true;
    bool fromTouchPad = w->device() && w->device()->type() == QInputDevice::DeviceType::TouchPad;
    bool windowsPadReversed = false;
#ifdef Q_OS_WIN
    if (wheelSource_) {
        // 先消费来源，再检查画面范围，避免黑边上的事件遗留到下一笔输入。
        fromTouchPad = isTouchPad(wheelSource_->take(quint32(w->timestamp()), w->angleDelta()), fromTouchPad);
        windowsPadReversed = fromTouchPad && WindowsWheelSource::reversed();
    }
#endif
    const auto scale = devicePixelRatio();
    auto p = screenPoint(w->position() * scale, size() * scale, picture_, buttons_ != 0, viewport_);
    if (!p)
        return true;
    InputEvent e;
    e.kind = InputKind::Wheel;
    e.pixels = !w->pixelDelta().isNull();
    const auto delta = adjustWheelDelta(e.pixels ? w->pixelDelta() : w->angleDelta(), w->inverted(),
                                        fromTouchPad, localOS(), peerOS_, naturalScroll_, windowsPadReversed);
    if (delta.isNull())
        return true;
    e.dx = qint16(qBound(-32767, delta.x(), 32767));
    e.dy = qint16(qBound(-32767, delta.y(), 32767));
    e.point = *p;
    e.mods = keyboardGrabbed() ? mods_ : currentModifiers(w->modifiers(), mods_);
    pendingMove_.reset();
    motion_.stop();
    emit input(e);
    return true;
}

bool InputWindow::event(QEvent *ev)
{
    if (ev->type() == QEvent::DevicePixelRatioChange)
        emit pixelRatioChanged();
    if (fileDrops_ &&
        (ev->type() == QEvent::DragEnter || ev->type() == QEvent::DragMove || ev->type() == QEvent::Drop)) {
        auto *drop = static_cast<QDropEvent *>(ev);
        const auto paths = droppedFiles(drop->mimeData());
        if (!paths.isEmpty()) {
            drop->acceptProposedAction();
            if (ev->type() == QEvent::Drop) {
                emit filesDropped(paths);
                emit fileDropped(paths.first());
            }
            return true;
        }
    }
    if (!interactive_)
        return QWindow::event(ev);
    if (ev->type() == QEvent::InputMethodQuery) {
        auto *query = static_cast<QInputMethodQueryEvent *>(ev);
        query->setValue(Qt::ImEnabled, acceptsText());
        query->setValue(Qt::ImHints, int(Qt::ImhNone));
        const QRectF cursor(caret_, QSizeF(1, 18));
        query->setValue(Qt::ImCursorRectangle, cursor);
        query->setValue(Qt::ImAnchorRectangle, cursor);
        query->setValue(Qt::ImSurroundingText, QString{});
        query->setValue(Qt::ImCurrentSelection, QString{});
        query->setValue(Qt::ImAnchorPosition, 0);
        query->setValue(Qt::ImCursorPosition, 0);
        ev->accept();
        return true;
    }
    if (ev->type() == QEvent::FocusIn) {
        focused_ = true;
        updateInputCapture();
        QGuiApplication::inputMethod()->update(Qt::ImQueryAll);
    }
    if (ev->type() == QEvent::FocusOut || ev->type() == QEvent::Hide) {
        focused_ = false;
        updateInputCapture();
        resetInput();
    }
    if (!ready_)
        return QWindow::event(ev);
    switch (ev->type()) {
    case QEvent::ShortcutOverride:
        if (!focused_)
            return QWindow::event(ev);
        ev->accept();
        return true;
    case QEvent::KeyPress:
    case QEvent::KeyRelease:
        if (!focused_)
            return QWindow::event(ev);
        handleKey(static_cast<QKeyEvent *>(ev));
        ev->accept();
        return true;
    case QEvent::InputMethod: {
        auto *ime = static_cast<QInputMethodEvent *>(ev);
        if (acceptsText() && !resetting_) {
            composing_ = !ime->preeditString().isEmpty();
            emit preeditChanged(ime->preeditString());
            if (!ime->commitString().isEmpty()) {
                InputEvent e;
                e.kind = InputKind::Text;
                e.text = ime->commitString();
                emit input(e);
            }
        }
        ev->accept();
        return true;
    }
    case QEvent::MouseMove:
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonRelease:
    case QEvent::MouseButtonDblClick:
        return mouse(static_cast<QMouseEvent *>(ev));
    case QEvent::Wheel:
        return wheel(static_cast<QWheelEvent *>(ev));
    default:
        return QWindow::event(ev);
    }
}
} // namespace wwmm
