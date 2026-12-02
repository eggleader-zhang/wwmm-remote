#include <QtSystemDetection>
#ifdef Q_OS_MACOS
#import <AppKit/AppKit.h>
#include <QGuiApplication>
#include <QWindow>

namespace wwmm {
namespace {
NSPanel *nativePanel(QWindow *window)
{
    if (!window || !window->handle() || QGuiApplication::platformName() == QStringLiteral("offscreen"))
        return nil;
    auto *view = (__bridge NSView *)reinterpret_cast<void *>(window->winId());
    auto *nativeWindow = [view window];
    return [nativeWindow isKindOfClass:[NSPanel class]] ? (NSPanel *)nativeWindow : nil;
}
} // 匿名命名空间

void setMacDockVisible(bool visible)
{
    if (QGuiApplication::platformName() == QStringLiteral("offscreen") || !NSApp)
        return;
    const auto target = visible ? NSApplicationActivationPolicyRegular : NSApplicationActivationPolicyAccessory;
    if ([NSApp activationPolicy] == target)
        return;
    if ([NSApp setActivationPolicy:target] && visible)
        [NSApp activateIgnoringOtherApps:YES];
}

void setMacNonActivatingPanel(QWindow *window)
{
    auto *panel = nativePanel(window);
    if (!panel)
        return;
    const auto style = [panel styleMask];
    // 显式启用非激活面板样式，防止操作被控栏时激活应用并误弹设备窗口。
    if (!(style & NSWindowStyleMaskNonactivatingPanel)) {
        const auto level = [panel level];
        const auto shadow = [panel hasShadow];
        const auto opaque = [panel isOpaque];
        auto *background = [panel backgroundColor];
        [panel setStyleMask:style | NSWindowStyleMaskNonactivatingPanel];
        [panel setLevel:level];
        [panel setHasShadow:shadow];
        [panel setOpaque:opaque];
        [panel setBackgroundColor:background];
    }
    [panel setBecomesKeyOnlyIfNeeded:YES];
    [panel setFloatingPanel:YES];
    [panel setHidesOnDeactivate:NO];
}

bool isMacNonActivatingPanel(QWindow *window)
{
    auto *panel = nativePanel(window);
    return panel && ([panel styleMask] & NSWindowStyleMaskNonactivatingPanel) != 0 &&
           [panel becomesKeyOnlyIfNeeded] && ![panel hidesOnDeactivate];
}
} // 命名空间 wwmm
#endif
