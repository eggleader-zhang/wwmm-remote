#include "display_target.h"
#include <setupapi.h>

namespace wwmm {
DisplayOutput windowsTargetOutput(const DISPLAYCONFIG_PATH_TARGET_INFO &target)
{
    DISPLAYCONFIG_TARGET_DEVICE_NAME monitor{};
    monitor.header = {DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME, sizeof(monitor), target.adapterId, target.id};
    if (DisplayConfigGetDeviceInfo(&monitor.header) == ERROR_SUCCESS &&
        QString::fromWCharArray(monitor.monitorDevicePath).contains(QStringLiteral("DISPLAY#WWM0001#"), Qt::CaseInsensitive))
        return DisplayOutput::WwmmVirtual;
    DISPLAYCONFIG_ADAPTER_NAME adapter{};
    adapter.header = {DISPLAYCONFIG_DEVICE_INFO_GET_ADAPTER_NAME, sizeof(adapter), target.adapterId, target.id};
    QString description;
    if (DisplayConfigGetDeviceInfo(&adapter.header) == ERROR_SUCCESS) {
        SP_DEVICE_INTERFACE_DATA iface{sizeof(iface)};
        SP_DEVINFO_DATA device{sizeof(device)};
        HDEVINFO list = SetupDiCreateDeviceInfoList(nullptr, nullptr);
        if (list != INVALID_HANDLE_VALUE) {
            if (SetupDiOpenDeviceInterfaceW(list, adapter.adapterDevicePath, 0, &iface)) {
                DWORD size = 0;
                SetupDiGetDeviceInterfaceDetailW(list, &iface, nullptr, 0, &size, &device);
                wchar_t name[512]{};
                if (SetupDiGetDeviceRegistryPropertyW(list, &device, SPDRP_DEVICEDESC, nullptr,
                                                      reinterpret_cast<BYTE *>(name), sizeof(name), nullptr))
                    description = QString::fromWCharArray(name);
            }
            SetupDiDestroyDeviceInfoList(list);
        }
    }
    if (description.compare(QStringLiteral("WWMM Virtual Display"), Qt::CaseInsensitive) == 0)
        return DisplayOutput::WwmmVirtual;
    if (description.contains(QStringLiteral("Remote Display Adapter"), Qt::CaseInsensitive))
        return DisplayOutput::Remote;
    if (target.outputTechnology == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_VIRTUAL ||
        description.contains(QStringLiteral("Virtual Display"), Qt::CaseInsensitive))
        return DisplayOutput::OtherVirtual;
    // Indirect wired includes real monitors attached through USB docks.
    return DisplayOutput::Physical;
}
}
