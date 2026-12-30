#include "virtual_display.h"
#include <QSettings>
#include <algorithm>

namespace wwmm {
namespace {
constexpr auto modeSetting = "desktop/virtualDisplayMode";
constexpr auto sizeSetting = "desktop/virtualDisplayPreferredSize";
constexpr auto hiDpiSetting = "desktop/virtualDisplayHiDPI";
constexpr VirtualDisplayConfig defaults;
constexpr QSize defaultSize(defaults.width, defaults.height);

QSize preferredSizeOrDefault(QSize size)
{
    // 支持横屏 16:9（3840×2160）与 16:10（3840×2400）4K 虚拟屏分辨率。
    if (size.width() < 1280 || size.width() > 3840 || size.height() < 720 || size.height() > 2400)
        return defaultSize;
    return size;
}
} // 匿名命名空间

MacDisplayPlan macDisplayPlan(const QList<DesktopDisplay> &outputs, VirtualDisplayMode mode, bool lidClosed,
                              bool hasExternalPhysical, bool mirroringBuiltIn, quint64 current)
{
    // 内置屏加入镜像组后不再单独枚举，开盖时仍可恢复为物理输出。
    const bool hasPhysicalOutput = mirroringBuiltIn || std::any_of(outputs.cbegin(), outputs.cend(),
        [](const auto &d) { return d.output == DisplayOutput::Physical; });
    const bool hasUsablePhysical = hasExternalPhysical || (!lidClosed && hasPhysicalOutput);
    const bool hasWwmmVirtual = std::any_of(outputs.cbegin(), outputs.cend(),
        [](const auto &d) { return d.output == DisplayOutput::WwmmVirtual; });
    MacDisplayPlan plan;
    plan.needVirtualDisplay = mode == VirtualDisplayMode::AlwaysOnShare ||
                              (mode == VirtualDisplayMode::AutoWhenEmpty && !hasUsablePhysical);
    plan.attach = plan.needVirtualDisplay && !hasWwmmVirtual;
    plan.preferVirtualDisplay = plan.needVirtualDisplay;
    plan.mirrorBuiltIn = plan.needVirtualDisplay && lidClosed && !hasExternalPhysical;
    const bool includePhysical = mode != VirtualDisplayMode::AutoWhenEmpty || !plan.mirrorBuiltIn;
    for (const auto &screen : outputs) {
        if (screen.output == DisplayOutput::Physical && includePhysical)
            plan.screens.append(screen);
        else if (screen.output == DisplayOutput::WwmmVirtual &&
                 (plan.needVirtualDisplay || (mode == VirtualDisplayMode::AutoWhenEmpty && screen.id == current)))
            plan.screens.append(screen);
    }
    return plan;
}

WindowsDisplayPlan windowsDisplayPlan(const QList<DesktopDisplay> &outputs, VirtualDisplayMode mode,
                                      quint64 current)
{
    WindowsDisplayPlan plan;
    const auto has = [&](DisplayOutput kind) {
        return std::any_of(outputs.cbegin(), outputs.cend(), [kind](const auto &d) { return d.output == kind; });
    };
    const bool physical = has(DisplayOutput::Physical);
    const bool wantsVirtual = mode == VirtualDisplayMode::AlwaysOnShare ||
                              (mode == VirtualDisplayMode::AutoWhenEmpty && !physical);
    plan.attach = wantsVirtual && !has(DisplayOutput::WwmmVirtual);
    plan.retain = mode == VirtualDisplayMode::AutoWhenEmpty && !physical;
    for (const auto &screen : outputs) {
        if (screen.output == DisplayOutput::Remote)
            continue;
        if (mode == VirtualDisplayMode::AutoWhenEmpty) {
            if (screen.output == DisplayOutput::OtherVirtual)
                continue;
            if (physical && screen.output == DisplayOutput::WwmmVirtual && screen.id != current)
                continue;
        }
        plan.screens.append(screen);
    }
    return plan;
}

VirtualDisplayPlan planVirtualDisplay(VirtualDisplayMode mode, bool hasPhysicalDisplays,
                                      bool lidClosed, bool hasExternalPhysical)
{
    const bool mirrorBuiltIn = lidClosed && !hasExternalPhysical;
    switch (mode) {
    case VirtualDisplayMode::Disabled:
        return {};
    case VirtualDisplayMode::AutoWhenEmpty:
        if (!hasPhysicalDisplays)
            return {true, false, true};
        if (mirrorBuiltIn)
            return {true, true, true};
        return {};
    case VirtualDisplayMode::AlwaysOnShare:
        return {true, mirrorBuiltIn, true};
    }
    return {};
}

VirtualDisplayMode virtualDisplayMode()
{
    bool ok = false;
    const auto value = QSettings().value(modeSetting).toInt(&ok);
    if (ok && value >= int(VirtualDisplayMode::Disabled) && value <= int(VirtualDisplayMode::AlwaysOnShare))
        return VirtualDisplayMode(value);
    return VirtualDisplayMode::AutoWhenEmpty;
}

void setVirtualDisplayMode(VirtualDisplayMode mode)
{
    QSettings().setValue(modeSetting, int(mode));
}

QSize virtualDisplayPreferredSize()
{
    return preferredSizeOrDefault(QSettings().value(sizeSetting).toSize());
}

void setVirtualDisplayPreferredSize(QSize size)
{
    QSettings().setValue(sizeSetting, preferredSizeOrDefault(size));
}

bool virtualDisplaySupportsHiDPI(QSize size)
{
    // 2× HiDPI 物理像素上限对应 3840×2400，覆盖 1920×1080 与 1920×1200 Retina 虚拟屏。
    return !size.isEmpty() && size.width() <= 3840 / 2 && size.height() <= 2400 / 2;
}

bool virtualDisplayHiDPI()
{
    return QSettings().value(hiDpiSetting, false).toBool();
}

void setVirtualDisplayHiDPI(bool enabled)
{
    QSettings().setValue(hiDpiSetting, enabled);
}

bool effectiveVirtualDisplayHiDPI(QSize size, bool requested)
{
    return requested && virtualDisplaySupportsHiDPI(size);
}
} // 命名空间 wwmm
