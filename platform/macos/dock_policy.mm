#include <QtSystemDetection>
#ifdef Q_OS_MACOS
#import <AppKit/AppKit.h>
#include <QGuiApplication>

namespace wwmm {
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
} // 命名空间 wwmm
#endif
