#include "virtual_display.h"
#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/pwr_mgt/IOPMLib.h>
#include <IOKit/ps/IOPSKeys.h>
#include <IOKit/ps/IOPowerSources.h>
#include <QList>
#include <QProcess>
#include <QRegularExpression>
#include <algorithm>
#include <dispatch/dispatch.h>
#include <optional>
#include <unistd.h>
#include <utility>

// 通过运行时加载 CoreGraphics 私有类，声明供 ARC 检查调用及所有权。
@interface CGVirtualDisplayDescriptor : NSObject
@property(nonatomic, strong) dispatch_queue_t queue;
@property(nonatomic, strong) NSString *name;
@property(nonatomic) unsigned int vendorID;
@property(nonatomic) unsigned int productID;
@property(nonatomic) unsigned int serialNum;
@property(nonatomic) unsigned int serialNumber;
@property(nonatomic) unsigned int maxPixelsWide;
@property(nonatomic) unsigned int maxPixelsHigh;
@property(nonatomic) CGSize sizeInMillimeters;
@property(nonatomic) CGPoint redPrimary;
@property(nonatomic) CGPoint greenPrimary;
@property(nonatomic) CGPoint bluePrimary;
@property(nonatomic) CGPoint whitePoint;
@end

@interface CGVirtualDisplayMode : NSObject
- (instancetype)initWithWidth:(unsigned int)width height:(unsigned int)height refreshRate:(double)refreshRate;
@property(nonatomic, readonly) unsigned int width;
@property(nonatomic, readonly) unsigned int height;
@property(nonatomic, readonly) double refreshRate;
@end

@interface CGVirtualDisplaySettings : NSObject
@property(nonatomic) unsigned int hiDPI;
@property(nonatomic, strong) NSArray<CGVirtualDisplayMode *> *modes;
@end

@interface CGVirtualDisplay : NSObject
- (instancetype)initWithDescriptor:(CGVirtualDisplayDescriptor *)descriptor;
- (BOOL)applySettings:(CGVirtualDisplaySettings *)settings;
@property(nonatomic, readonly) CGDirectDisplayID displayID;
@end

namespace wwmm {
namespace {
constexpr unsigned int virtualDisplayVendorId = 0x5757;
constexpr unsigned int virtualDisplayProductId = 0x4d4d;

struct VirtualDisplayClasses {
    Class descriptor = NSClassFromString(@"CGVirtualDisplayDescriptor");
    Class mode = NSClassFromString(@"CGVirtualDisplayMode");
    Class settings = NSClassFromString(@"CGVirtualDisplaySettings");
    Class display = NSClassFromString(@"CGVirtualDisplay");

    bool available() const { return descriptor && mode && settings && display; }
};

bool fail(QString *error, const QString &message)
{
    if (error)
        *error = message;
    return false;
}

std::optional<QList<CGDirectDisplayID>> onlineDisplays()
{
    uint32_t count = 0;
    if (CGGetOnlineDisplayList(0, nullptr, &count) != kCGErrorSuccess)
        return std::nullopt;
    QList<CGDirectDisplayID> displays(count);
    if (count && CGGetOnlineDisplayList(count, displays.data(), &count) != kCGErrorSuccess)
        return std::nullopt;
    displays.resize(count);
    return displays;
}

class MacVirtualDisplayController final : public VirtualDisplayController {
  public:
    ~MacVirtualDisplayController() override { destroy(); }
    bool isActive() const override { return displayId_ != 0; }
    quint64 displayId() const override { return displayId_; }
    bool isMirroringBuiltIn() const override { return !mirroredBuiltins_.isEmpty(); }

    bool create(const VirtualDisplayConfig &config, QString *error) override
    {
        if (isActive())
            return true;
        if (config.width <= 0 || config.height <= 0 || config.refreshHz <= 0)
            return fail(error, QStringLiteral("虚拟显示器的分辨率或刷新率无效。"));
        @autoreleasepool {
            const VirtualDisplayClasses classes;
            if (!classes.available())
                return fail(error, virtualDisplayDriverStatus().detail);

            constexpr VirtualDisplayConfig fallback;
            const unsigned int pixelScale = config.hiDPI ? 2 : 1;
            constexpr double millimetersPerPixel = 25.4 / 96;
            CGVirtualDisplayDescriptor *descriptor = [classes.descriptor new];
            descriptor.queue = dispatch_queue_create("dev.wwmm.virtual-display", DISPATCH_QUEUE_SERIAL);
            descriptor.name = @"WWMM Virtual Display";
            descriptor.vendorID = virtualDisplayVendorId;
            descriptor.productID = virtualDisplayProductId;
            // 同一用户的虚拟屏使用固定标识，使会话可以沿用已保存的选屏偏好。
            descriptor.serialNum = unsigned(getuid()) + 1;
            if ([descriptor respondsToSelector:@selector(setSerialNumber:)])
                descriptor.serialNumber = descriptor.serialNum;
            descriptor.redPrimary = CGPointMake(0.640, 0.330);
            descriptor.greenPrimary = CGPointMake(0.300, 0.600);
            descriptor.bluePrimary = CGPointMake(0.150, 0.060);
            descriptor.whitePoint = CGPointMake(0.3127, 0.3290);
            descriptor.maxPixelsWide = unsigned(qMax(config.width, fallback.width)) * pixelScale;
            descriptor.maxPixelsHigh = unsigned(qMax(config.height, fallback.height)) * pixelScale;
            descriptor.sizeInMillimeters = CGSizeMake(config.width * millimetersPerPixel * pixelScale,
                                                       config.height * millimetersPerPixel * pixelScale);

            auto *modes = [NSMutableArray<CGVirtualDisplayMode *> arrayWithCapacity:3];
            const auto addMode = [&](unsigned int width, unsigned int height, double refreshRate) {
                for (CGVirtualDisplayMode *mode in modes)
                    if (mode.width == width && mode.height == height && mode.refreshRate == refreshRate)
                        return true;
                CGVirtualDisplayMode *mode = [[classes.mode alloc] initWithWidth:width
                                                                         height:height
                                                                    refreshRate:refreshRate];
                if (!mode)
                    return false;
                [modes addObject:mode];
                return true;
            };
            if (!addMode(config.width, config.height, config.refreshHz) ||
                (config.refreshHz > fallback.refreshHz && !addMode(config.width, config.height, fallback.refreshHz)) ||
                !addMode(fallback.width, fallback.height, fallback.refreshHz))
                return fail(error, QStringLiteral("无法配置虚拟显示器的分辨率和刷新率。"));

            CGVirtualDisplaySettings *settings = [classes.settings new];
            settings.hiDPI = config.hiDPI ? 1 : 0;
            settings.modes = modes;
            CGVirtualDisplay *display = [[classes.display alloc] initWithDescriptor:descriptor];
            if (!display)
                return fail(error, QStringLiteral("macOS 无法创建虚拟显示器。"));
            if (![display applySettings:settings] || !display.displayID)
                return fail(error, QStringLiteral("macOS 无法应用虚拟显示器的显示模式。"));
            displayId_ = display.displayID;
            display_ = display;
            return true;
        }
    }

    bool setMirrorBuiltIn(bool enabled) override
    {
        const auto virtualId = CGDirectDisplayID(displayId_);
        if (!virtualId)
            return false;

        QList<CGDirectDisplayID> builtins;
        const auto mirrorsVirtual = [virtualId](CGDirectDisplayID id) {
            return CGDisplayMirrorsDisplay(id) == virtualId;
        };
        if (enabled) {
            const auto online = onlineDisplays();
            if (!online)
                return false;
            for (const auto id : *online)
                if (id != virtualId && CGDisplayIsBuiltin(id))
                    builtins.append(id);
            if (builtins.isEmpty() || (CGDisplayMirrorsDisplay(virtualId) == kCGNullDirectDisplay &&
                                      std::all_of(builtins.cbegin(), builtins.cend(), mirrorsVirtual))) {
                mirroredBuiltins_ = std::move(builtins);
                return false;
            }
        } else {
            for (const auto id : std::as_const(mirroredBuiltins_))
                if (mirrorsVirtual(id))
                    builtins.append(id);
            if (builtins.isEmpty()) {
                mirroredBuiltins_.clear();
                return false;
            }
        }

        CGDisplayConfigRef config = nullptr;
        if (CGBeginDisplayConfiguration(&config) != kCGErrorSuccess)
            return false;
        // 将虚拟屏设为主屏，镜像组沿用虚拟屏的桌面。
        if (enabled && CGConfigureDisplayOrigin(config, virtualId, 0, 0) != kCGErrorSuccess) {
            CGCancelDisplayConfiguration(config);
            return false;
        }
        const auto source = enabled ? virtualId : kCGNullDirectDisplay;
        for (const auto id : std::as_const(builtins)) {
            if (CGConfigureDisplayMirrorOfDisplay(config, id, source) != kCGErrorSuccess) {
                CGCancelDisplayConfiguration(config);
                return false;
            }
        }
        // 提交返回后配置句柄即失效，失败时也无需取消。
        if (CGCompleteDisplayConfiguration(config, kCGConfigureForSession) != kCGErrorSuccess)
            return false;
        if (enabled)
            mirroredBuiltins_ = std::move(builtins);
        else
            mirroredBuiltins_.clear();
        return true;
    }

    void destroy() override
    {
        setMirrorBuiltIn(false);
        displayId_ = 0;
        display_ = nil;
        mirroredBuiltins_.clear();
    }

  private:
    CGVirtualDisplay *display_ = nil;
    quint64 displayId_ = 0;
    QList<CGDirectDisplayID> mirroredBuiltins_;
};

class MacShareSleepGuard final : public ShareSleepGuard {
  public:
    MacShareSleepGuard()
    {
        active_ = IOPMAssertionCreateWithName(kIOPMAssertionTypePreventUserIdleSystemSleep, kIOPMAssertionLevelOn,
                                              CFSTR("WWMM Remote desktop sharing"), &assertion_) == kIOReturnSuccess;
    }

    ~MacShareSleepGuard() override
    {
        if (active_)
            IOPMAssertionRelease(assertion_);
    }

  private:
    IOPMAssertionID assertion_ = kIOPMNullAssertionID;
    bool active_ = false;
};
} // 匿名命名空间

VirtualDisplayDriverStatus virtualDisplayDriverStatus()
{
    if (VirtualDisplayClasses{}.available())
        return {true, true, false, QStringLiteral("macOS 原生虚拟显示器已就绪")};
    return {false, false, false, QStringLiteral("当前 macOS 系统未提供原生虚拟显示器接口。")};
}

bool installVirtualDisplayDriver(QString *error)
{
    const auto status = virtualDisplayDriverStatus();
    return status.installed || fail(error, status.detail);
}

bool uninstallVirtualDisplayDriver(QString *error)
{
    return fail(error, QStringLiteral("macOS 原生虚拟显示器由系统提供，无法单独卸载。"));
}

bool hasLaptopBattery()
{
    const auto info = IOPSCopyPowerSourcesInfo();
    if (!info)
        return false;
    bool battery = false;
    if (const auto sources = IOPSCopyPowerSourcesList(info)) {
        for (CFIndex i = 0, count = CFArrayGetCount(sources); i < count; ++i) {
            const auto description = IOPSGetPowerSourceDescription(info, CFArrayGetValueAtIndex(sources, i));
            const auto type = description ? CFDictionaryGetValue(description, CFSTR(kIOPSTypeKey)) : nullptr;
            if (type && CFEqual(type, CFSTR(kIOPSInternalBatteryType))) {
                battery = true;
                break;
            }
        }
        CFRelease(sources);
    }
    CFRelease(info);
    return battery;
}

bool isLidClosed()
{
    const auto root = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("IOPMrootDomain"));
    if (!root)
        return false;
    const auto state = IORegistryEntryCreateCFProperty(root, CFSTR("AppleClamshellState"), kCFAllocatorDefault, 0);
    IOObjectRelease(root);
    if (!state)
        return false;
    const bool closed = CFGetTypeID(state) == CFBooleanGetTypeID() && CFBooleanGetValue(static_cast<CFBooleanRef>(state));
    CFRelease(state);
    return closed;
}

bool hasExternalPhysicalDisplay(quint64 excludeDisplayId)
{
    const auto online = onlineDisplays();
    if (!online)
        return false;
    return std::any_of(online->cbegin(), online->cend(), [excludeDisplayId](CGDirectDisplayID id) {
        return id != excludeDisplayId && !CGDisplayIsBuiltin(id) &&
               (CGDisplayVendorNumber(id) != virtualDisplayVendorId || CGDisplayModelNumber(id) != virtualDisplayProductId);
    });
}

bool isClamshellKeepAwakeEnabled()
{
    QProcess process;
    process.start(QStringLiteral("/usr/bin/pmset"), {QStringLiteral("-g")});
    if (!process.waitForFinished(2000)) {
        if (process.state() != QProcess::NotRunning) {
            process.kill();
            process.waitForFinished();
        }
        return false;
    }
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0)
        return false;
    static const QRegularExpression enabled(QStringLiteral("^\\s*SleepDisabled\\s+1\\s*$"),
                                            QRegularExpression::MultilineOption);
    return enabled.match(QString::fromUtf8(process.readAllStandardOutput())).hasMatch();
}

bool setClamshellKeepAwakeEnabled(bool enabled, QString *error)
{
    const auto script = QStringLiteral("do shell script \"/usr/bin/pmset -a disablesleep %1\" with administrator privileges")
                            .arg(enabled ? 1 : 0);
    QProcess process;
    process.start(QStringLiteral("/usr/bin/osascript"), {QStringLiteral("-e"), script});
    if (!process.waitForFinished(-1))
        return fail(error, QStringLiteral("无法运行 macOS 授权命令：%1").arg(process.errorString()));
    if (process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0)
        return true;
    const auto detail = QString::fromUtf8(process.readAllStandardError()).trimmed();
    if (detail.contains(QStringLiteral("(-128)")) || detail.contains(QStringLiteral("User canceled"), Qt::CaseInsensitive) ||
        detail.contains(QStringLiteral("User cancelled"), Qt::CaseInsensitive))
        return fail(error, QStringLiteral("已取消管理员授权，合盖设置未更改。"));
    return fail(error, QStringLiteral("无法更改 macOS 合盖设置：%1")
                           .arg(detail.isEmpty() ? QString::number(process.exitCode()) : detail));
}

std::unique_ptr<VirtualDisplayController> createVirtualDisplayController()
{
    return std::make_unique<MacVirtualDisplayController>();
}

std::unique_ptr<ShareSleepGuard> createShareSleepGuard()
{
    return std::make_unique<MacShareSleepGuard>();
}
} // 命名空间 wwmm
