#pragma once

#include <windows.h>
#include <winioctl.h>
#include <cstdint>

// 内联常量可由驱动、安装工具和客户端共同包含，无需 INITGUID。
inline constexpr GUID GUID_DEVINTERFACE_WWMM_VDD{
    0x989f10eb, 0x817e, 0x4bb4, {0xa2, 0x53, 0x35, 0xf5, 0x72, 0x23, 0x42, 0x9a}};
inline constexpr wchar_t WWMM_VDD_HARDWARE_ID[] = L"ROOT\\WWMMVirtualDisplay";
inline constexpr wchar_t WWMM_VDD_SERVICE_NAME[] = L"WWMMVirtualDisplay";
inline constexpr wchar_t WWMM_VDD_DEVICE_KEY[] = L"SYSTEM\\CurrentControlSet\\Enum\\ROOT\\WWMMVirtualDisplay";
inline constexpr wchar_t WWMM_VDD_DISPLAY_NAME[] = L"WWMM Virtual Display";
inline constexpr wchar_t WWMM_VDD_CERTIFICATE_NAME[] = L"WWMM Remote Virtual Display Driver";
inline constexpr uint32_t WWMM_VDD_PROTOCOL_VERSION = 1;
inline constexpr uint32_t WWMM_VDD_MIN_WIDTH = 640, WWMM_VDD_MAX_WIDTH = 7680;
inline constexpr uint32_t WWMM_VDD_MIN_HEIGHT = 480, WWMM_VDD_MAX_HEIGHT = 4320;
inline constexpr uint32_t WWMM_VDD_MIN_REFRESH = 30, WWMM_VDD_MAX_REFRESH = 240;

inline constexpr DWORD IOCTL_WWMM_VDD_GET_VERSION =
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x800, METHOD_BUFFERED, FILE_READ_ACCESS);
inline constexpr DWORD IOCTL_WWMM_VDD_ATTACH =
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x801, METHOD_BUFFERED, FILE_WRITE_ACCESS);
inline constexpr DWORD IOCTL_WWMM_VDD_DETACH =
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x802, METHOD_BUFFERED, FILE_WRITE_ACCESS);
inline constexpr DWORD IOCTL_WWMM_VDD_PING =
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x803, METHOD_BUFFERED, FILE_READ_ACCESS);

struct WwmmVddAttach {
    uint32_t width;
    uint32_t height;
    uint32_t refreshHz;
    LUID adapterLuid;
    uint32_t hasAdapterLuid;
};

struct WwmmVddMonitor {
    uint32_t monitorIndex;
};

static_assert(sizeof(WwmmVddAttach) == 24 && sizeof(WwmmVddMonitor) == 4);

enum class WwmmVddSetupExit : DWORD {
    Success = 0,
    Usage = 2,
    MissingFiles,
    Certificate,
    Stage,
    DeviceList,
    DeviceCreate,
    DeviceUpdate,
    DeviceRemove,
    PackageRemove,
    CertificateRemove,
    NotInstalled,
    NotReady,
    Internal,
    RebootRequired = ERROR_SUCCESS_REBOOT_REQUIRED,
};
