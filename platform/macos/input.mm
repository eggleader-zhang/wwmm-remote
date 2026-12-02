#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>
#import <Carbon/Carbon.h>
#import <CoreGraphics/CoreGraphics.h>
#include "native_input.h"
#include <Availability.h>
#include <IOKit/hidsystem/IOHIDLib.h>
#include <IOKit/hidsystem/IOHIDParameter.h>
#include <QBuffer>
#include <QImage>
#include <QProcess>
#include <QScopeGuard>
#include <QStringList>
#include <algorithm>
#include <cmath>
#include <dispatch/dispatch.h>
#include <dlfcn.h>

namespace wwmm {
namespace {
QImage rasterCursor(NSImage *source, QSize pixels)
{
    QImage image(pixels, QImage::Format_ARGB32_Premultiplied);
    if (image.isNull())
        return {};
    image.fill(Qt::transparent);
    const auto colorSpace = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    if (!colorSpace)
        return {};
    const auto flags = CGBitmapInfo(kCGBitmapByteOrder32Host) | CGBitmapInfo(kCGImageAlphaPremultipliedFirst);
    const auto context = CGBitmapContextCreate(image.bits(), size_t(pixels.width()), size_t(pixels.height()),
                                               8, size_t(image.bytesPerLine()), colorSpace, flags);
    CGColorSpaceRelease(colorSpace);
    if (!context)
        return {};
    const auto releaseContext = qScopeGuard([context] { CGContextRelease(context); });

    const auto size = source.size;
    CGContextScaleCTM(context, pixels.width() / size.width, pixels.height() / size.height);
    [NSGraphicsContext saveGraphicsState];
    NSGraphicsContext.currentContext = [NSGraphicsContext graphicsContextWithCGContext:context flipped:NO];
    [source drawInRect:NSMakeRect(0, 0, size.width, size.height) fromRect:NSZeroRect
             operation:NSCompositingOperationCopy fraction:1.0 respectFlipped:NO hints:nil];
    [NSGraphicsContext restoreGraphicsState];
    return image;
}

CGEventFlags flagsFor(quint8 mods)
{
    CGEventFlags f = 0;
    if (mods & 0x11)
        f |= kCGEventFlagMaskControl;
    if (mods & 0x22)
        f |= kCGEventFlagMaskShift;
    if (mods & 0x44)
        f |= kCGEventFlagMaskAlternate;
    if (mods & 0x88)
        f |= kCGEventFlagMaskCommand;
    constexpr CGEventFlags sides[] = {1, 2, 0x20, 8, 0x2000, 4, 0x40, 0x10};
    for (int i = 0; i < 8; i++)
        if (mods & (1u << i))
            f |= sides[i];
    return f;
}

constexpr quint8 capsLockUsage = 57, upArrowUsage = 82, f11Usage = 68;

bool toggleSystemCapsLock()
{
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 120000
    const auto mainPort = kIOMainPortDefault;
#else
    const auto mainPort = kIOMasterPortDefault;
#endif
    const auto service = IOServiceGetMatchingService(mainPort, IOServiceMatching(kIOHIDSystemClass));
    if (!service)
        return false;
    const auto releaseService = qScopeGuard([service] { IOObjectRelease(service); });
    io_connect_t connection = IO_OBJECT_NULL;
    if (IOServiceOpen(service, mach_task_self(), kIOHIDParamConnectType, &connection) != KERN_SUCCESS)
        return false;
    const auto closeConnection = qScopeGuard([connection] { IOServiceClose(connection); });
    bool on = false;
    return IOHIDGetModifierLockState(connection, kIOHIDCapsLockState, &on) == KERN_SUCCESS &&
           IOHIDSetModifierLockState(connection, kIOHIDCapsLockState, !on) == KERN_SUCCESS;
}

constexpr CGEventFlags hardwareFlagsFor(quint8 usage)
{
    // 方向键的硬件事件同时带有数字键盘和 Fn 标志。
    if (usage >= 79 && usage <= upArrowUsage)
        return kCGEventFlagMaskNumericPad | kCGEventFlagMaskSecondaryFn;
    // F1–F12 和 F13–F24 分属两个 HID 键码区间。
    if ((usage >= 58 && usage <= 69) || (usage >= 104 && usage <= 115))
        return kCGEventFlagMaskSecondaryFn;
    return 0;
}

enum class DockAction { None, MissionControl, ShowDesktop };

constexpr DockAction dockActionFor(quint8 usage, quint8 mods)
{
    // 左右 Control 均可触发调度中心，F11 仅在无修饰键时显示桌面。
    if (usage == upArrowUsage && (mods & 0x11) && !(mods & ~0x11))
        return DockAction::MissionControl;
    if (usage == f11Usage && mods == 0)
        return DockAction::ShowDesktop;
    return DockAction::None;
}

void triggerMacDockNotification(CFStringRef notification, const char *fallbackArg)
{
    using SendNotification = void (*)(CFStringRef, int);
    static const auto fn = reinterpret_cast<SendNotification>(dlsym(RTLD_DEFAULT, "CoreDockSendNotification"));
    // 等同批次的修饰键抬起处理完，再从主队列触发 Dock 动作。
    if (fn) {
        CFRetain(notification);
        dispatch_async(dispatch_get_main_queue(), ^{
            fn(notification, 0);
            CFRelease(notification);
        });
        return;
    }
    const QStringList args = fallbackArg && *fallbackArg ? QStringList{QString::fromLatin1(fallbackArg)}
                                                        : QStringList{};
    dispatch_async(dispatch_get_main_queue(), ^{
        QProcess::startDetached(
            QStringLiteral("/System/Applications/Mission Control.app/Contents/MacOS/Mission Control"), args);
    });
}

CGPoint location(ScreenPoint p, CGDirectDisplayID display)
{
    const auto bounds = CGDisplayBounds(display);
    return {bounds.origin.x + p.x * std::max(0., bounds.size.width - 1) / 65535.,
            bounds.origin.y + p.y * std::max(0., bounds.size.height - 1) / 65535.};
}

// 采集和输入注入都在主线程，状态由当前的输入实例持有。
CursorVisibilityState *activeCursorVisibility = nullptr;

bool systemCursorVisible()
{
    static const auto isVisible = reinterpret_cast<boolean_t (*)()>(dlsym(RTLD_DEFAULT, "CGCursorIsVisible"));
    return !isVisible || isVisible();
}

void wakeSystemCursor()
{
    using SetConnectionProperty = CGError (*)(int, int, CFStringRef, CFTypeRef);
    static const auto mainConnection = reinterpret_cast<int (*)()>(dlsym(RTLD_DEFAULT, "CGSMainConnectionID"));
    static const auto setProperty =
        reinterpret_cast<SetConnectionProperty>(dlsym(RTLD_DEFAULT, "CGSSetConnectionProperty"));
    static int preparedConnection = 0;
    if (mainConnection && setProperty) {
        const int connection = mainConnection();
        if (connection && connection != preparedConnection) {
            setProperty(connection, connection, CFSTR("SetsCursorInBackground"), kCFBooleanTrue);
            preparedConnection = connection;
        }
    }
    // 只清除输入后临时隐藏的标志，保留应用显式隐藏的计数。
    [NSCursor setHiddenUntilMouseMoves:NO];
}

class MacInput final : public InputSink {
    CGEventSourceRef source_ = CGEventSourceCreate(kCGEventSourceStatePrivate);
    CGDirectDisplayID display_;
    quint8 mods_ = 0, buttons_ = 0;
    quint8 swallowedDockKey_ = 0;
    quint8 otherSwallowedDockKey_ = 0;
    bool upArrowPosted_ = false, f11Posted_ = false;
    bool capsLockEventPosted_ = false;
    std::optional<CGPoint> lastPointer_;
    CursorVisibilityState cursorVisibility_;

    struct Click {
        CGPoint point{};
        double time = 0;
        int count = 0;
    };

    std::array<Click, 5> clicks_;

    bool post(CGEventRef event, CGEventFlags flags)
    {
        if (!event)
            return false;
        CGEventSetFlags(event, flags);
        CGEventPost(kCGHIDEventTap, event);
        CFRelease(event);
        return true;
    }

    void recordKeyboardInput()
    {
        Q_ASSERT([NSThread isMainThread]);
        cursorVisibility_.keyboardInput(systemCursorVisible(), NSProcessInfo.processInfo.systemUptime);
    }

    bool swallowDockKey(quint8 usage, bool down, bool repeat)
    {
        auto &swallowed = usage == swallowedDockKey_ ? swallowedDockKey_ : otherSwallowedDockKey_;
        const bool wasSwallowed = swallowed == usage;
        if (!down) {
            if (wasSwallowed)
                swallowed = 0;
            return wasSwallowed;
        }
        if (repeat && wasSwallowed)
            return true;

        const auto action = dockActionFor(usage, mods_);
        if (action == DockAction::None)
            return wasSwallowed;
        if (!repeat) {
            if (action == DockAction::MissionControl)
                triggerMacDockNotification(CFSTR("com.apple.expose.awake"), nullptr);
            else
                triggerMacDockNotification(CFSTR("com.apple.showdesktop.awake"), "1");
        }
        if (!wasSwallowed) {
            // 两个快捷键可同时处于按下状态，分别记录各自待吞掉的抬起事件。
            if (swallowedDockKey_)
                otherSwallowedDockKey_ = swallowedDockKey_;
            swallowedDockKey_ = usage;
        }
        return true;
    }

  public:
    explicit MacInput(CGDirectDisplayID display) : display_(display)
    {
        Q_ASSERT([NSThread isMainThread]);
        activeCursorVisibility = &cursorVisibility_;
        if (source_)
            CGEventSourceSetLocalEventsSuppressionInterval(source_, 0);
    }

    ~MacInput() override
    {
        Q_ASSERT([NSThread isMainThread]);
        if (activeCursorVisibility == &cursorVisibility_)
            activeCursorVisibility = nullptr;
        if (source_)
            CFRelease(source_);
    }

    bool key(quint8 usage, bool down, bool repeat) override
    {
        if (usage == capsLockUsage) {
            // 只在首次按下时翻转锁定状态。回退投递了按下事件时，仍需投递对应的抬起事件。
            if (repeat || (!down && !capsLockEventPosted_))
                return true;
            if (down && toggleSystemCapsLock()) {
                recordKeyboardInput();
                return true;
            }
        }
        bool *postedDockKey = nullptr;
        if (usage == upArrowUsage)
            postedDockKey = &upArrowPosted_;
        else if (usage == f11Usage)
            postedDockKey = &f11Posted_;
        // 已注入的按键保持正常重复与释放，即使按住期间修饰键发生变化。
        if (postedDockKey && !*postedDockKey && swallowDockKey(usage, down, repeat))
            return true;

        int code = nativeKeyCode(DesktopOS::macOS, usage);
        if (code < 0)
            return true;
        auto event = CGEventCreateKeyboardEvent(source_, CGKeyCode(code), down);
        if (!event)
            return false;
        if (auto bit = modifierBit(usage)) {
            if (down)
                mods_ |= bit;
            else
                mods_ &= ~bit;
            CGEventSetType(event, kCGEventFlagsChanged);
        }
        CGEventSetIntegerValueField(event, kCGKeyboardEventAutorepeat, repeat);
        if (postedDockKey)
            *postedDockKey = down;
        if (down)
            recordKeyboardInput();
        auto flags = flagsFor(mods_) | hardwareFlagsFor(usage);
        if (usage == capsLockUsage)
            capsLockEventPosted_ = down;
        else if (systemCapsLockOn())
            flags |= kCGEventFlagMaskAlphaShift;
        return post(event, flags);
    }

    quint8 letterKey(quint8 ascii) override
    {
        auto input = TISCopyCurrentASCIICapableKeyboardLayoutInputSource();
        if (!input)
            return 0;
        auto data =
            static_cast<CFDataRef>(TISGetInputSourceProperty(input, kTISPropertyUnicodeKeyLayoutData));
        quint8 found = 0;
        if (data) {
            auto layout = reinterpret_cast<const UCKeyboardLayout *>(CFDataGetBytePtr(data));
            for (quint16 code = 0; code < 128 && !found; code++) {
                UInt32 state = 0;
                UniChar value[4]{};
                UniCharCount count = 0;
                if (UCKeyTranslate(layout, code, kUCKeyActionDown, 0, LMGetKbdType(),
                                   kUCKeyTranslateNoDeadKeysMask, &state, 4, &count, value) == noErr &&
                    count == 1 && QChar(value[0]).toUpper() == QLatin1Char(char(ascii)))
                    found = hidKey(DesktopOS::macOS, code);
            }
        }
        CFRelease(input);
        return found;
    }

    bool text(const QString &value) override
    {
        for (qsizetype i = 0; i < value.size();) {
            const int n =
                value[i].isHighSurrogate() && i + 1 < value.size() && value[i + 1].isLowSurrogate() ? 2 : 1;
            for (bool down : {true, false}) {
                auto event = CGEventCreateKeyboardEvent(source_, 0, down);
                if (!event)
                    return false;
                CGEventKeyboardSetUnicodeString(event, n,
                                                reinterpret_cast<const UniChar *>(value.utf16() + i));
                if (i == 0 && down)
                    recordKeyboardInput();
                if (!post(event, 0))
                    return false;
            }
            i += n;
        }
        return true;
    }

    bool pointer(ScreenPoint p, MouseButton button, InputKind kind) override
    {
        Q_ASSERT([NSThread isMainThread]);
        const bool down = kind == InputKind::ButtonDown, move = kind == InputKind::Move;
        int index = move ? 0 : int(button) - 1;
        if (index < 0 || index >= int(clicks_.size()))
            return false;
        if (move && buttons_)
            for (index = 0; !(buttons_ & (1u << index)); ++index) {
            }
        constexpr CGEventType pressed[] = {kCGEventLeftMouseDown, kCGEventRightMouseDown,
                                           kCGEventOtherMouseDown};
        constexpr CGEventType lifted[] = {kCGEventLeftMouseUp, kCGEventRightMouseUp, kCGEventOtherMouseUp};
        constexpr CGEventType dragged[] = {kCGEventLeftMouseDragged, kCGEventRightMouseDragged,
                                           kCGEventOtherMouseDragged};
        const int t = std::min(index, 2);
        auto type = move ? (buttons_ ? dragged[t] : kCGEventMouseMoved) : (down ? pressed[t] : lifted[t]);
        auto point = location(p, display_);
        auto event = CGEventCreateMouseEvent(source_, type, point, CGMouseButton(index));
        if (!event)
            return false;
        if (!lastPointer_) {
            // 首次注入也可能是一次有效移动，用系统光标位置作为起点。
            if (auto current = CGEventCreate(nullptr)) {
                lastPointer_ = CGEventGetLocation(current);
                CFRelease(current);
            }
        }
        const auto dx = lastPointer_ ? std::lround(point.x - lastPointer_->x) : 0;
        const auto dy = lastPointer_ ? std::lround(point.y - lastPointer_->y) : 0;
        if (move) {
            CGEventSetIntegerValueField(event, kCGMouseEventDeltaX, dx);
            CGEventSetIntegerValueField(event, kCGMouseEventDeltaY, dy);
        }
        lastPointer_ = point;
        if (!move) {
            auto &click = clicks_[index];
            if (down) {
                auto now = NSProcessInfo.processInfo.systemUptime;
                bool successive = now - click.time <= NSEvent.doubleClickInterval &&
                                  std::hypot(point.x - click.point.x, point.y - click.point.y) <= 4.;
                click = {point, now, successive ? click.count + 1 : 1};
                buttons_ |= quint8(1u << index);
            } else
                buttons_ &= ~quint8(1u << index);
            CGEventSetIntegerValueField(event, kCGMouseEventClickState, click.count);
        }
        if (!down && dx == 0 && dy == 0)
            return post(event, flagsFor(mods_));
        const bool visible = systemCursorVisible();
        cursorVisibility_.observeSystemVisibility(visible, NSProcessInfo.processInfo.systemUptime);
        const bool posted = post(event, flagsFor(mods_));
        if (!visible)
            wakeSystemCursor();
        cursorVisibility_.pointerActivity(visible || systemCursorVisible());
        return posted;
    }

    bool wheel(ScreenPoint p, qint16 x, qint16 y, bool pixels) override
    {
        auto units = [pixels](int n) { return pixels ? n : qRound(n * 0.30); };
        auto event = CGEventCreateScrollWheelEvent(source_, kCGScrollEventUnitPixel, 2, units(y), units(x));
        if (!event)
            return false;
        CGEventSetLocation(event, location(p, display_));
        return post(event, flagsFor(mods_));
    }
};

CFTypeRef attribute(AXUIElementRef element, CFStringRef name)
{
    CFTypeRef result = nullptr;
    if (element)
        AXUIElementCopyAttributeValue(element, name, &result);
    return result;
}
} // namespace

bool systemCapsLockOn()
{
    return (CGEventSourceFlagsState(kCGEventSourceStateCombinedSessionState) & kCGEventFlagMaskAlphaShift) != 0;
}

quint64 clipboardRevision()
{
    return quint64(NSPasteboard.generalPasteboard.changeCount);
}

void watchDesktopPower(QObject *context, std::function<void(bool)> callback)
{
    auto center = NSWorkspace.sharedWorkspace.notificationCenter;
    auto add = [center, callback](NSNotificationName name, bool awake) {
        return [center addObserverForName:name
                                   object:nil
                                    queue:NSOperationQueue.mainQueue
                               usingBlock:^(NSNotification *) {
                                 callback(awake);
                               }];
    };
    auto sleep = add(NSWorkspaceWillSleepNotification, false);
    auto wake = add(NSWorkspaceDidWakeNotification, true);
    QObject::connect(context, &QObject::destroyed, [center, sleep, wake] {
        [center removeObserver:sleep];
        [center removeObserver:wake];
    });
}

DesktopPermissions checkDesktopPermissions()
{
    return {CGPreflightScreenCaptureAccess(), AXIsProcessTrusted() != 0};
}

bool openSystemPermissionSettings(PermissionKind kind)
{
    @autoreleasepool {
        NSString *address = nil;
        switch (kind) {
        case PermissionKind::ScreenRecording:
            address = @"x-apple.systempreferences:com.apple.preference.security?Privacy_ScreenCapture";
            break;
        case PermissionKind::Accessibility:
            address = @"x-apple.systempreferences:com.apple.preference.security?Privacy_Accessibility";
            break;
        case PermissionKind::LocalNetwork:
            address = @"x-apple.systempreferences:com.apple.preference.security?Privacy_LocalNetwork";
            break;
        }
        return address && [[NSWorkspace sharedWorkspace] openURL:[NSURL URLWithString:address]];
    }
}

bool allowRemoteInput(QString &reason)
{
    NSDictionary *options = @{(__bridge NSString *)kAXTrustedCheckOptionPrompt : @YES};
    if (AXIsProcessTrustedWithOptions((__bridge CFDictionaryRef)options))
        return true;
    reason = QStringLiteral("请在「系统设置 → 隐私与安全性 → 辅助功能」允许 WWMM Remote，再请求控制。");
    return false;
}

std::unique_ptr<InputSink> createInputSink(quint64 display)
{
    return std::make_unique<MacInput>(display ? CGDirectDisplayID(display) : CGMainDisplayID());
}

std::optional<CursorShape> captureSystemCursor(quint64 &lastToken)
{
    if (![NSThread isMainThread])
        return std::nullopt;
    static const auto readSeed = reinterpret_cast<int (*)()>(dlsym(RTLD_DEFAULT, "CGSCurrentCursorSeed"));
    const bool systemVisible = systemCursorVisible();
    const bool visible = activeCursorVisibility ? activeCursorVisibility->observeSystemVisibility(
                                                    systemVisible, NSProcessInfo.processInfo.systemUptime)
                                                : systemVisible;
    if (!visible) {
        if (lastToken == 1)
            return std::nullopt;
        lastToken = 1;
        CursorShape hidden;
        hidden.visible = false;
        return hidden;
    }
    // 0 表示尚未采集，1 表示隐藏。系统种子和可见状态均不变时跳过编码。
    const quint64 seedToken = readSeed ? 2 + quint64(quint32(readSeed())) * 2 + quint64(!systemVisible) : 0;
    if (seedToken != 0 && lastToken == seedToken)
        return std::nullopt;

    @autoreleasepool {
        NSCursor *cursor = [NSCursor currentSystemCursor];
        if (!cursor && !systemVisible)
            cursor = NSCursor.arrowCursor;
        NSImage *image = cursor.image;
        if (!image)
            return std::nullopt;
        const auto size = image.size;
        if (!std::isfinite(size.width) || !std::isfinite(size.height) || size.width <= 0 || size.height <= 0)
            return std::nullopt;
        const auto mouse = NSEvent.mouseLocation;
        NSScreen *screen = NSScreen.mainScreen;
        for (NSScreen *candidate in NSScreen.screens) {
            if (NSPointInRect(mouse, candidate.frame)) {
                screen = candidate;
                break;
            }
        }
        const double longest = qMax(size.width, size.height);
        double scale = qMin(screen ? qBound(1.0, double(screen.backingScaleFactor), 2.0) : 1.0,
                            cursorShapeMaxDimension / longest);
        auto pixels = [&] {
            return QSize(qMax(1, qRound(size.width * scale)), qMax(1, qRound(size.height * scale)));
        };
        CursorShape shape;
        auto encode = [&] {
            shape.png.clear();
            QBuffer buffer(&shape.png);
            return buffer.open(QIODevice::WriteOnly) && rasterCursor(image, pixels()).save(&buffer, "PNG");
        };
        if (!encode())
            return std::nullopt;
        if (shape.png.size() > cursorShapeMaxPngBytes) {
            // 给高细节的位图留出空间，同时按比例保留逻辑大小和热点。
            scale = qMin(scale, 88.0 / longest);
            if (!encode())
                return std::nullopt;
        }
        const auto bitmapSize = pixels();
        const auto hot = cursor.hotSpot;
        if (!std::isfinite(hot.x) || !std::isfinite(hot.y))
            return std::nullopt;
        shape.width = quint16(bitmapSize.width());
        shape.height = quint16(bitmapSize.height());
        shape.hotX = quint16(qRound(qBound(0.0, hot.x * shape.width / size.width, double(shape.width - 1))));
        shape.hotY = quint16(qRound(qBound(0.0, hot.y * shape.height / size.height, double(shape.height - 1))));
        shape.scaleMilli = quint16(qBound(int(cursorShapeMinScale), qRound(scale * 1000), int(cursorShapeMaxScale)));
        if (!shape.isValid())
            return std::nullopt;
        shape.hash = computeCursorShapeHash(shape);
        const quint64 token = seedToken ? seedToken : (shape.hash < 2 ? shape.hash + 2 : shape.hash);
        if (lastToken == token)
            return std::nullopt;
        lastToken = token;
        return shape;
    }
}

InputFocus focusedInputKind()
{
    @autoreleasepool {
        auto app = NSWorkspace.sharedWorkspace.frontmostApplication;
        if (!app)
            return InputFocus::Raw;
        QString id = QString::fromNSString(app.bundleIdentifier).toLower();
        if (id == "com.apple.terminal" || id == "com.googlecode.iterm2" || id.contains("ghostty") ||
            id.contains("alacritty") || id.contains("wezterm"))
            return InputFocus::Terminal;
        auto ax = AXUIElementCreateApplication(app.processIdentifier);
        if (!ax)
            return InputFocus::Raw;
        AXUIElementSetMessagingTimeout(ax, 0.08);
        auto element = static_cast<AXUIElementRef>(attribute(ax, kAXFocusedUIElementAttribute));
        CFRelease(ax);
        QString role, subrole;
        if (element && CFGetTypeID(element) == AXUIElementGetTypeID()) {
            AXUIElementSetMessagingTimeout(element, 0.08);
            auto r = attribute(element, kAXRoleAttribute), sub = attribute(element, kAXSubroleAttribute);
            if (r && CFGetTypeID(r) == CFStringGetTypeID())
                role = QString::fromCFString(static_cast<CFStringRef>(r));
            if (sub && CFGetTypeID(sub) == CFStringGetTypeID())
                subrole = QString::fromCFString(static_cast<CFStringRef>(sub));
            if (r)
                CFRelease(r);
            if (sub)
                CFRelease(sub);
        }
        if (element)
            CFRelease(element);
        if (subrole == "AXSecureTextField")
            return InputFocus::Raw;
        if (role == "AXTextField" || role == "AXTextArea" || role == "AXComboBox" || role == "AXSearchField")
            return InputFocus::Text;
        if (id == "com.apple.textedit" || id == "com.apple.notes" || id == "com.microsoft.word" ||
            id == "com.microsoft.excel" || id == "com.apple.iwork.pages" || id == "com.apple.iwork.numbers")
            return InputFocus::Text;
        if (id == "com.apple.finder" || id == "com.apple.safari" || id.contains("chrome") ||
            id.contains("firefox") || id.contains("microsoft.") || id.contains("iwork."))
            return InputFocus::Office;
        return InputFocus::Raw;
    }
}
} // namespace wwmm
