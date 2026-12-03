#pragma once
#include "desktop_display.h"
#include <QSize>
#include <QString>
#include <memory>

namespace wwmm {
enum class VirtualDisplayMode { Disabled, AutoWhenEmpty, AlwaysOnShare };

struct VirtualDisplayPlan {
    bool needVirtualDisplay = false;
    bool mirrorBuiltIn = false;
    bool preferVirtualDisplay = false;
    bool operator==(const VirtualDisplayPlan &) const = default;
};

VirtualDisplayPlan planVirtualDisplay(VirtualDisplayMode mode, bool hasPhysicalDisplays,
                                      bool lidClosed, bool hasExternalPhysical);

struct WindowsDisplayPlan {
    QList<DesktopDisplay> screens;
    bool attach = false;
    bool retain = false;
};

WindowsDisplayPlan windowsDisplayPlan(const QList<DesktopDisplay> &outputs, VirtualDisplayMode mode,
                                      quint64 current = 0);

struct VirtualDisplayConfig {
    int width = 1920;
    int height = 1080;
    int refreshHz = 60;
    bool hiDPI = false;
};

struct VirtualDisplayDriverStatus {
    bool supported = false;
    bool installed = false;
    bool requiresInstall = false;
    QString detail;
};

VirtualDisplayMode virtualDisplayMode();
void setVirtualDisplayMode(VirtualDisplayMode mode);
QSize virtualDisplayPreferredSize();
void setVirtualDisplayPreferredSize(QSize size);
bool virtualDisplaySupportsHiDPI(QSize size);
bool virtualDisplayHiDPI();
void setVirtualDisplayHiDPI(bool enabled);
bool effectiveVirtualDisplayHiDPI(QSize size, bool requested);

VirtualDisplayDriverStatus virtualDisplayDriverStatus();
bool installVirtualDisplayDriver(QString *error = nullptr);
bool uninstallVirtualDisplayDriver(QString *error = nullptr);
bool hasLaptopBattery();
bool isLidClosed();
bool hasExternalPhysicalDisplay(quint64 excludeDisplayId = 0);
bool isClamshellKeepAwakeEnabled();
bool setClamshellKeepAwakeEnabled(bool enabled, QString *error = nullptr);

class VirtualDisplayController {
  public:
    virtual ~VirtualDisplayController() = default;
    virtual bool isActive() const = 0;
    virtual quint64 displayId() const = 0;
    virtual bool isMirroringBuiltIn() const { return false; }
    virtual bool setMirrorBuiltIn(bool enabled) { Q_UNUSED(enabled); return false; }
    virtual bool create(const VirtualDisplayConfig &config, QString *error = nullptr) = 0;
    virtual void destroy() = 0;
};

std::unique_ptr<VirtualDisplayController> createVirtualDisplayController();

class ShareSleepGuard {
  public:
    virtual ~ShareSleepGuard() = default;
};

// Windows 的休眠请求归属于调用线程，共享守卫须在同一线程创建和销毁。
std::unique_ptr<ShareSleepGuard> createShareSleepGuard();
} // 命名空间 wwmm
