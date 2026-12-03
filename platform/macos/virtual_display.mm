#include "virtual_display.h"
#include "display_classify.h"
#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/pwr_mgt/IOPMLib.h>
#include <IOKit/ps/IOPSKeys.h>
#include <IOKit/ps/IOPowerSources.h>
#include <QList>
#include <QProcess>
#include <QRegularExpression>
#include <algorithm>
#include <atomic>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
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
    explicit MacVirtualDisplayController(quint64 displayId = 0) : displayId_(displayId) {}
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
            descriptor.redPrimary = CGPointMake(0.640, 0.330);
            descriptor.greenPrimary = CGPointMake(0.300, 0.600);
            descriptor.bluePrimary = CGPointMake(0.150, 0.060);
            descriptor.whitePoint = CGPointMake(0.3127, 0.3290);
            descriptor.maxPixelsWide = unsigned(qMax(config.width, fallback.width)) * pixelScale;
            descriptor.maxPixelsHigh = unsigned(qMax(config.height, fallback.height)) * pixelScale;
            descriptor.sizeInMillimeters = CGSizeMake(config.width * millimetersPerPixel,
                                                       config.height * millimetersPerPixel);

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
            CGVirtualDisplay *display = nil;
            // 首选固定序列号以保留选屏偏好，旧屏尚未拔出时再尝试备用序列号。
            for (unsigned offset = 1; offset <= 3 && !display; ++offset) {
                descriptor.serialNum = unsigned(getuid()) + offset;
                if ([descriptor respondsToSelector:@selector(setSerialNumber:)])
                    descriptor.serialNumber = descriptor.serialNum;
                display = [[classes.display alloc] initWithDescriptor:descriptor];
            }
            if (!display)
                return fail(error, QStringLiteral("macOS 无法创建 WWMM 虚拟显示器，已尝试默认和备用序列号。"));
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
        if (!virtualId || !CGDisplayIsActive(virtualId) || CGDisplayIsAsleep(virtualId))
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
    explicit MacShareSleepGuard(std::function<void()> onDisplayWake)
        : onWake_(std::make_shared<std::function<void()>>(std::move(onDisplayWake)))
    {
        const auto asleep = asleep_;
        const std::weak_ptr<std::function<void()>> wake = onWake_;
        NSNotificationCenter *center = NSWorkspace.sharedWorkspace.notificationCenter;
        sleepObserver_ = [center addObserverForName:NSWorkspaceScreensDidSleepNotification object:nil queue:nil
                                        usingBlock:^(NSNotification *) { asleep->store(true); }];
        wakeObserver_ = [center addObserverForName:NSWorkspaceScreensDidWakeNotification object:nil queue:nil
                                       usingBlock:^(NSNotification *) {
            asleep->store(false);
            // 通知可来自其他线程，守卫销毁后排队的唤醒事件随之失效。
            dispatch_async(dispatch_get_main_queue(), ^{
                if (auto callback = wake.lock(); callback && *callback)
                    (*callback)();
            });
        }];
        IOPMAssertionCreateWithName(kIOPMAssertionTypePreventUserIdleDisplaySleep, kIOPMAssertionLevelOn,
                                    CFSTR("WWMM Remote desktop sharing"), &displayAssertion_);
        IOPMAssertionCreateWithName(kIOPMAssertionTypePreventUserIdleSystemSleep, kIOPMAssertionLevelOn,
                                    CFSTR("WWMM Remote desktop sharing"), &systemAssertion_);
        wakeDisplay();
    }

    ~MacShareSleepGuard() override
    {
        onWake_.reset();
        NSNotificationCenter *center = NSWorkspace.sharedWorkspace.notificationCenter;
        [center removeObserver:sleepObserver_];
        [center removeObserver:wakeObserver_];
        for (auto assertion : {wakeAssertion_, systemAssertion_, displayAssertion_})
            if (assertion != kIOPMNullAssertionID)
                IOPMAssertionRelease(assertion);
    }

    bool isDisplayAsleep() const override
    {
        const auto online = onlineDisplays();
        if (!online || online->isEmpty())
            return asleep_->load();
        bool allAsleep = true;
        for (auto id : *online) {
            if (CGDisplayIsAsleep(id))
                continue;
            if (CGDisplayIsActive(id))
                return false;
            allAsleep = false;
        }
        return allAsleep || asleep_->load();
    }

    void wakeDisplay() override
    {
        const auto previous = wakeAssertion_;
        if (IOPMAssertionDeclareUserActivity(CFSTR("WWMM Remote wake display"), kIOPMUserActiveLocal,
                                             &wakeAssertion_) != kIOReturnSuccess)
            wakeAssertion_ = previous;
    }

  private:
    std::shared_ptr<std::atomic_bool> asleep_ = std::make_shared<std::atomic_bool>(false);
    std::shared_ptr<std::function<void()>> onWake_;
    id sleepObserver_ = nil, wakeObserver_ = nil;
    IOPMAssertionID displayAssertion_ = kIOPMNullAssertionID, systemAssertion_ = kIOPMNullAssertionID;
    IOPMAssertionID wakeAssertion_ = kIOPMNullAssertionID;
};
} // 匿名命名空间

DisplayOutput classifyMacDisplay(CGDirectDisplayID id, const QString &name)
{
    if ((CGDisplayVendorNumber(id) == virtualDisplayVendorId && CGDisplayModelNumber(id) == virtualDisplayProductId) ||
        name.compare(QStringLiteral("WWMM Virtual Display"), Qt::CaseInsensitive) == 0)
        return DisplayOutput::WwmmVirtual;

    using CreateInfo = CFDictionaryRef (*)(CGDirectDisplayID);
    static const auto createInfo =
        reinterpret_cast<CreateInfo>(dlsym(RTLD_DEFAULT, "CoreDisplay_DisplayCreateInfoDictionary"));
    if (const auto info = createInfo ? createInfo(id) : nullptr) {
        NSDictionary *properties = (__bridge NSDictionary *)info;
        const auto flag = [properties](NSString *key) {
            NSNumber *value = properties[key];
            return [value isKindOfClass:NSNumber.class] && value.boolValue;
        };
        NSString *device = properties[@"CGDisplayCADeviceName"];
        const bool isVirtual = flag(@"kCGDisplayIsVirtualDevice") || flag(@"kCGDisplayIsAirPlay") ||
            ([device isKindOfClass:NSString.class] &&
             QString::fromNSString(device).startsWith(QStringLiteral("Virtual-"), Qt::CaseInsensitive));
        CFRelease(info);
        if (isVirtual)
            return DisplayOutput::OtherVirtual;
    }
    if (!CGDisplayIsBuiltin(id) && (name.contains(QStringLiteral("Virtual Display"), Qt::CaseInsensitive) ||
                                    name.contains(QStringLiteral("UURemote"), Qt::CaseInsensitive) ||
                                    name.contains(QStringLiteral("UU Remote"), Qt::CaseInsensitive)))
        return DisplayOutput::OtherVirtual;
    return DisplayOutput::Physical;
}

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
    NSArray<NSScreen *> *screens = NSScreen.screens;
    for (auto id : *online) {
        if (id == excludeDisplayId || !CGDisplayIsActive(id) || CGDisplayIsAsleep(id) || CGDisplayIsBuiltin(id))
            continue;
        QString name;
        for (NSScreen *screen in screens)
            if ([screen.deviceDescription[@"NSScreenNumber"] unsignedIntValue] == id) {
                name = QString::fromNSString(screen.localizedName);
                break;
            }
        if (classifyMacDisplay(id, name) == DisplayOutput::Physical)
            return true;
    }
    return false;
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

std::unique_ptr<VirtualDisplayController> useExistingMacVirtualDisplay(quint64 displayId)
{
    return std::make_unique<MacVirtualDisplayController>(displayId);
}

std::unique_ptr<ShareSleepGuard> createShareSleepGuard(std::function<void()> onDisplayWake)
{
    return std::make_unique<MacShareSleepGuard>(std::move(onDisplayWake));
}
} // 命名空间 wwmm
