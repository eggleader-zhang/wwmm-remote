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
    if (size.width() < 1280 || size.width() > 3840 || size.height() < 720 || size.height() > 2160)
        return defaultSize;
    return size;
}
} // 匿名命名空间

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
    return !size.isEmpty() && size.width() <= 3840 / 2 && size.height() <= 2160 / 2;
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
