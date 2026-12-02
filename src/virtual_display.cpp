#include "virtual_display.h"
#include <QSettings>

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
