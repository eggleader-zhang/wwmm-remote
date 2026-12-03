#include "headless_workspace.h"
#include "display_target.h"
#include <algorithm>

namespace wwmm {
namespace {
bool virtualOnly(const QList<DesktopDisplay> &screens)
{
    return !screens.isEmpty() && std::all_of(screens.cbegin(), screens.cend(), [](const auto &d) {
        return d.output == DisplayOutput::WwmmVirtual || d.output == DisplayOutput::OtherVirtual;
    });
}
}

bool HeadlessWorkspace::select(const QList<DesktopDisplay> &screens, QString &error)
{
    if (!virtualOnly(screens) || screens.size() < 2) return true;
    const auto own = std::find_if(screens.cbegin(), screens.cend(), [](const auto &d) {
        return d.output == DisplayOutput::WwmmVirtual;
    });
    if (own == screens.cend()) return true;
    MONITORINFOEXW monitor{};
    monitor.cbSize = sizeof(monitor);
    if (!GetMonitorInfoW(reinterpret_cast<HMONITOR>(quintptr(own->id)), &monitor)) {
        error = QStringLiteral("WWMM 虚拟显示器已断开。");
        return false;
    }
    UINT32 pathCount = 0, modeCount = 0;
    const auto fail = [&](LONG code) {
        error = QStringLiteral("Windows 无法把现有工作区显示在 WWMM 虚拟屏（%1）。").arg(code);
        return false;
    };
    auto rc = GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount);
    if (rc != ERROR_SUCCESS) return fail(rc);
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
    rc = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount, modes.data(), nullptr);
    if (rc != ERROR_SUCCESS) return fail(rc);
    paths.resize(pathCount);
    modes.resize(modeCount);
    std::vector<DISPLAYCONFIG_PATH_INFO> selected;
    for (const auto &p : paths) {
        // A physical and a virtual target may share one cloned source/HMONITOR.
        const auto kind = windowsTargetOutput(p.targetInfo);
        if (kind == DisplayOutput::Physical || kind == DisplayOutput::Remote) return true;
        DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
        source.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(source), p.sourceInfo.adapterId, p.sourceInfo.id};
        if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS) return fail(ERROR_NOT_READY);
        if (_wcsicmp(source.viewGdiDeviceName, monitor.szDevice) == 0) selected.push_back(p);
    }
    if (selected.empty()) return fail(ERROR_NOT_FOUND);
    if (selected.size() == paths.size()) return true; // Already cloned on the same source.
    // Recheck after enumerating. A newly attached physical monitor always wins.
    if (!virtualOnly(desktopDisplays())) return true;
    auto appliedModes = modes;
    for (const auto &p : selected) {
        const auto i = p.sourceInfo.modeInfoIdx;
        if (i < appliedModes.size() && appliedModes[i].infoType == DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE)
            appliedModes[i].sourceMode.position = {0, 0};
    }
    constexpr UINT32 flags = SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES;
    rc = SetDisplayConfig(UINT32(selected.size()), selected.data(), modeCount, appliedModes.data(), flags | SDC_VALIDATE);
    if (rc == ERROR_SUCCESS)
        rc = SetDisplayConfig(UINT32(selected.size()), selected.data(), modeCount, appliedModes.data(), flags | SDC_APPLY);
    if (rc != ERROR_SUCCESS) return fail(rc);
    if (previous_.empty()) {
        previous_ = std::move(paths);
        modes_ = std::move(modes);
    }
    return true;
}

void HeadlessWorkspace::restore()
{
    if (previous_.empty()) return;
    if (virtualOnly(desktopDisplays()))
        SetDisplayConfig(UINT32(previous_.size()), previous_.data(), UINT32(modes_.size()), modes_.data(),
                         SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES);
    previous_.clear();
    modes_.clear();
}
}
