#include <windows.h>
#include "virtual_display.h"
#include "vdd/vdd_protocol.h"
#include <QDir>
#include <QFileInfo>
#include <dxgi1_2.h>
#include <powrprof.h>
#include <setupapi.h>
#include <shellapi.h>
#include <wrl/client.h>
#include <algorithm>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace wwmm {
namespace {
constexpr GUID powerButtonSubgroup{
    0x4f971e89, 0xeebd, 0x4455, {0xa8, 0xde, 0x9e, 0x59, 0x04, 0x0e, 0x73, 0x47}};
constexpr GUID lidCloseAction{
    0x5ca83367, 0x6e45, 0x459f, {0xa2, 0x7b, 0x47, 0x6b, 0x1d, 0x01, 0xc9, 0x36}};

bool fail(QString *error, const QString &message)
{
    if (error)
        *error = message;
    return false;
}

QString systemError(const QString &message, DWORD code)
{
    wchar_t *buffer = nullptr;
    const auto length = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                                          FORMAT_MESSAGE_IGNORE_INSERTS,
                                      nullptr, code, 0, reinterpret_cast<wchar_t *>(&buffer), 0, nullptr);
    const std::unique_ptr<wchar_t, decltype(&LocalFree)> text(buffer, LocalFree);
    const auto detail = length ? QString::fromWCharArray(text.get(), length).trimmed() : QString{};
    if (detail.isEmpty())
        return QStringLiteral("%1（Windows 错误 %2）").arg(message).arg(code);
    return QStringLiteral("%1（Windows 错误 %2：%3）").arg(message).arg(code).arg(detail);
}

struct CloseHandleDeleter {
    void operator()(HANDLE handle) const { CloseHandle(handle); }
};
using UniqueHandle = std::unique_ptr<void, CloseHandleDeleter>;

struct DriverConnection {
    UniqueHandle handle;
    DWORD error = ERROR_FILE_NOT_FOUND;
    bool interfaceFound = false;
};

DriverConnection openDriver()
{
    const auto raw = SetupDiGetClassDevsW(&GUID_DEVINTERFACE_WWMM_VDD, nullptr, nullptr,
                                         DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (raw == INVALID_HANDLE_VALUE)
        return {{}, GetLastError(), false};
    const std::unique_ptr<void, decltype(&SetupDiDestroyDeviceInfoList)> list(raw, SetupDiDestroyDeviceInfoList);
    DriverConnection result;
    for (DWORD index = 0; ; ++index) {
        SP_DEVICE_INTERFACE_DATA interfaceData{};
        interfaceData.cbSize = sizeof(interfaceData);
        if (!SetupDiEnumDeviceInterfaces(list.get(), nullptr, &GUID_DEVINTERFACE_WWMM_VDD, index, &interfaceData)) {
            const auto code = GetLastError();
            if (code != ERROR_NO_MORE_ITEMS)
                result.error = code;
            return result;
        }
        result.interfaceFound = true;
        DWORD required = 0;
        if (!SetupDiGetDeviceInterfaceDetailW(list.get(), &interfaceData, nullptr, 0, &required, nullptr) &&
            GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
            result.error = GetLastError();
            continue;
        }
        if (required < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W)) {
            result.error = ERROR_INVALID_DATA;
            continue;
        }
        std::vector<std::byte> storage(required);
        auto *detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W *>(storage.data());
        detail->cbSize = sizeof(*detail);
        if (!SetupDiGetDeviceInterfaceDetailW(list.get(), &interfaceData, detail, required, nullptr, nullptr)) {
            result.error = GetLastError();
            continue;
        }
        const auto handle = CreateFileW(detail->DevicePath, GENERIC_READ | GENERIC_WRITE,
                                        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                        FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle != INVALID_HANDLE_VALUE)
            return {UniqueHandle(handle), ERROR_SUCCESS, true};
        result.error = GetLastError();
    }
}

bool hasDriverNode()
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, WWMM_VDD_DEVICE_KEY, 0, KEY_ENUMERATE_SUB_KEYS, &key) != ERROR_SUCCESS)
        return false;
    wchar_t name[256]{};
    const auto status = RegEnumKeyW(key, 0, name, ARRAYSIZE(name));
    RegCloseKey(key);
    return status == ERROR_SUCCESS;
}

DWORD checkProtocol(HANDLE device)
{
    uint32_t version = 0;
    DWORD bytes = 0;
    if (!DeviceIoControl(device, IOCTL_WWMM_VDD_GET_VERSION, nullptr, 0, &version, sizeof(version), &bytes, nullptr))
        return GetLastError();
    return bytes == sizeof(version) && version == WWMM_VDD_PROTOCOL_VERSION ? ERROR_SUCCESS : ERROR_REVISION_MISMATCH;
}

QString driverError(DWORD code)
{
    if (code == ERROR_NOT_READY)
        return QStringLiteral("虚拟显示器驱动正在初始化或暂不可用。");
    if (code == ERROR_REVISION_MISMATCH)
        return QStringLiteral("虚拟显示器驱动版本不兼容，请重新安装驱动。");
    return systemError(QStringLiteral("虚拟显示器驱动存在异常，建议重新安装。"), code);
}

QString setupError(DWORD code)
{
    switch (static_cast<WwmmVddSetupExit>(code)) {
    case WwmmVddSetupExit::MissingFiles:
        return QStringLiteral("虚拟显示器驱动包缺少 INF、DLL、目录签名或发布证书，请重新安装 WWMM Remote。");
    case WwmmVddSetupExit::Certificate:
        return QStringLiteral("虚拟显示器驱动证书校验或导入失败。");
    case WwmmVddSetupExit::Stage:
        return QStringLiteral("Windows 无法将虚拟显示器驱动导入 DriverStore。");
    case WwmmVddSetupExit::DeviceList:
        return QStringLiteral("无法枚举 Windows 虚拟显示器设备。");
    case WwmmVddSetupExit::DeviceCreate:
        return QStringLiteral("无法创建 Windows 虚拟显示器设备。");
    case WwmmVddSetupExit::DeviceUpdate:
        return QStringLiteral("Windows 无法绑定或更新虚拟显示器驱动。");
    case WwmmVddSetupExit::DeviceRemove:
        return QStringLiteral("Windows 无法移除虚拟显示器设备。");
    case WwmmVddSetupExit::PackageRemove:
        return QStringLiteral("Windows 无法从 DriverStore 移除虚拟显示器驱动包。");
    case WwmmVddSetupExit::CertificateRemove:
        return QStringLiteral("无法清理本机的虚拟显示器驱动证书。");
    case WwmmVddSetupExit::Internal:
        return QStringLiteral("虚拟显示器驱动安装工具无法访问系统文件或保存安装状态。");
    case WwmmVddSetupExit::RebootRequired:
        return QStringLiteral("驱动操作已完成，请重启 Windows 以使变更生效。");
    default:
        return QStringLiteral("虚拟显示器驱动安装工具执行失败（退出码 %1）。").arg(code);
    }
}

bool runSetup(const wchar_t *arguments, QString *error)
{
    std::wstring module(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, module.data(), static_cast<DWORD>(module.size()));
    if (!length || length >= module.size())
        return fail(error, systemError(QStringLiteral("无法定位 WWMM Remote 安装目录。"), GetLastError()));
    const auto directory = QFileInfo(QString::fromWCharArray(module.data(), length)).absolutePath();
    const auto path = QDir::toNativeSeparators(QDir(directory).filePath(QStringLiteral("wwmm-vdd-setup.exe")));
    if (!QFileInfo(path).isFile())
        return fail(error, QStringLiteral("找不到 wwmm-vdd-setup.exe，请重新安装 WWMM Remote。"));

    const auto executable = path.toStdWString();
    SHELLEXECUTEINFOW launch{};
    launch.cbSize = sizeof(launch);
    launch.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    launch.lpVerb = L"runas";
    launch.lpFile = executable.c_str();
    launch.lpParameters = arguments;
    launch.nShow = SW_HIDE;
    if (!ShellExecuteExW(&launch)) {
        const auto code = GetLastError();
        return fail(error, code == ERROR_CANCELLED ? QStringLiteral("已取消管理员授权。")
                                                   : systemError(QStringLiteral("无法启动驱动安装工具。"), code));
    }
    const UniqueHandle process(launch.hProcess);
    if (!process)
        return fail(error, QStringLiteral("无法获取驱动安装工具的进程句柄。"));
    DWORD code = 0;
    if (WaitForSingleObject(process.get(), INFINITE) != WAIT_OBJECT_0 || !GetExitCodeProcess(process.get(), &code))
        return fail(error, systemError(QStringLiteral("无法读取驱动安装工具执行结果。"), GetLastError()));
    return code == ERROR_SUCCESS || fail(error, setupError(code));
}

void selectRenderAdapter(WwmmVddAttach &request)
{
    using Microsoft::WRL::ComPtr;
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
        return;
    for (UINT index = 0; ; ++index) {
        ComPtr<IDXGIAdapter1> adapter;
        if (FAILED(factory->EnumAdapters1(index, &adapter)))
            return;
        DXGI_ADAPTER_DESC1 description{};
        if (SUCCEEDED(adapter->GetDesc1(&description)) && !(description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
            request.adapterLuid = description.AdapterLuid;
            request.hasAdapterLuid = 1;
            return;
        }
    }
}

bool isVirtualDisplayDevice(const DISPLAY_DEVICEW &device)
{
    const auto name = QString::fromWCharArray(device.DeviceString);
    const auto id = QString::fromWCharArray(device.DeviceID);
    return name.compare(QString::fromWCharArray(WWMM_VDD_DISPLAY_NAME), Qt::CaseInsensitive) == 0 ||
           name.compare(QStringLiteral("WWMM Virtual"), Qt::CaseInsensitive) == 0 ||
           id.startsWith(QStringLiteral("\\\\?\\DISPLAY#WWM0001#"), Qt::CaseInsensitive) ||
           id.compare(QStringLiteral("MONITOR\\WWM0001"), Qt::CaseInsensitive) == 0 ||
           id.startsWith(QStringLiteral("MONITOR\\WWM0001\\"), Qt::CaseInsensitive) ||
           id.compare(QString::fromWCharArray(WWMM_VDD_HARDWARE_ID), Qt::CaseInsensitive) == 0;
}

bool isVirtualMonitor(HMONITOR monitor)
{
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(monitor, &info))
        return false;
    for (DWORD index = 0; ; ++index) {
        DISPLAY_DEVICEW device{};
        device.cb = sizeof(device);
        if (!EnumDisplayDevicesW(info.szDevice, index, &device, EDD_GET_DEVICE_INTERFACE_NAME))
            break;
        if ((device.StateFlags & DISPLAY_DEVICE_ACTIVE) && isVirtualDisplayDevice(device))
            return true;
    }
    for (DWORD index = 0; ; ++index) {
        DISPLAY_DEVICEW device{};
        device.cb = sizeof(device);
        if (!EnumDisplayDevicesW(nullptr, index, &device, 0))
            return false;
        if (lstrcmpiW(device.DeviceName, info.szDevice) == 0)
            return isVirtualDisplayDevice(device);
    }
}

class WindowsVirtualDisplayController final : public VirtualDisplayController {
  public:
    ~WindowsVirtualDisplayController() override { destroy(); }

    bool isActive() const override { return bool(device_); }

    quint64 displayId() const override
    {
        if (!device_)
            return 0;
        auto monitor = reinterpret_cast<HMONITOR>(quintptr(displayId_));
        if (!monitor || !isVirtualMonitor(monitor)) {
            monitor = nullptr;
            EnumDisplayMonitors(nullptr, nullptr, findMonitor, reinterpret_cast<LPARAM>(&monitor));
            displayId_ = quint64(quintptr(monitor));
        }
        return displayId_;
    }

    bool create(const VirtualDisplayConfig &config, QString *error) override
    {
        destroy();
        auto driver = openDriver();
        if (!driver.handle) {
            if (!driver.interfaceFound && driver.error == ERROR_FILE_NOT_FOUND && !hasDriverNode())
                return fail(error, QStringLiteral("未安装虚拟显示器驱动。"));
            return fail(error, driverError(driver.error));
        }
        if (const auto code = checkProtocol(driver.handle.get()); code != ERROR_SUCCESS)
            return fail(error, driverError(code));
        WwmmVddAttach request{
            uint32_t(std::clamp(config.width, int(WWMM_VDD_MIN_WIDTH), int(WWMM_VDD_MAX_WIDTH))),
            uint32_t(std::clamp(config.height, int(WWMM_VDD_MIN_HEIGHT), int(WWMM_VDD_MAX_HEIGHT))),
            uint32_t(std::clamp(config.refreshHz, int(WWMM_VDD_MIN_REFRESH), int(WWMM_VDD_MAX_REFRESH))), {}, 0};
        selectRenderAdapter(request);
        WwmmVddMonitor response{};
        DWORD bytes = 0;
        if (!DeviceIoControl(driver.handle.get(), IOCTL_WWMM_VDD_ATTACH, &request, sizeof(request),
                             &response, sizeof(response), &bytes, nullptr)) {
            const auto code = GetLastError();
            if (code == ERROR_BUSY)
                return fail(error, QStringLiteral("虚拟显示器已由另一个共享会话使用。"));
            return fail(error, systemError(QStringLiteral("无法创建 Windows 虚拟显示器。"), code));
        }
        if (bytes != sizeof(response))
            return fail(error, QStringLiteral("虚拟显示器驱动返回了无效的创建结果。"));
        device_ = std::move(driver.handle);
        return true;
    }

    void destroy() override
    {
        if (device_) {
            DWORD bytes = 0;
            // 关闭句柄也会拔出监视器，覆盖拔出请求失败或进程异常退出的情况。
            DeviceIoControl(device_.get(), IOCTL_WWMM_VDD_DETACH, nullptr, 0, nullptr, 0, &bytes, nullptr);
            device_.reset();
        }
        displayId_ = 0;
    }

  private:
    static BOOL CALLBACK findMonitor(HMONITOR monitor, HDC, LPRECT, LPARAM data)
    {
        if (!isVirtualMonitor(monitor))
            return TRUE;
        *reinterpret_cast<HMONITOR *>(data) = monitor;
        return FALSE;
    }

    UniqueHandle device_;
    mutable quint64 displayId_ = 0;
};

class WindowsShareSleepGuard final : public ShareSleepGuard {
  public:
    ~WindowsShareSleepGuard() override
    {
        if (active_)
            SetThreadExecutionState(ES_CONTINUOUS);
    }

  private:
    const bool active_ = SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED) != 0;
};
} // 匿名命名空间

VirtualDisplayDriverStatus virtualDisplayDriverStatus()
{
    const auto driver = openDriver();
    if (!driver.handle) {
        if (!driver.interfaceFound && driver.error == ERROR_FILE_NOT_FOUND && !hasDriverNode())
            return {true, false, true, QStringLiteral("未安装虚拟显示器驱动。")};
        return {true, false, true, driverError(driver.error)};
    }
    const auto code = checkProtocol(driver.handle.get());
    if (code != ERROR_SUCCESS)
        return {true, false, true, driverError(code)};
    return {true, true, false, QStringLiteral("虚拟显示器驱动已就绪。")};
}

bool installVirtualDisplayDriver(QString *error)
{
    return runSetup(L"install --quiet", error);
}

bool uninstallVirtualDisplayDriver(QString *error)
{
    return runSetup(L"uninstall --quiet", error);
}

bool hasLaptopBattery()
{
    SYSTEM_POWER_STATUS status{};
    constexpr BYTE noBattery = 128, unknown = 255;
    return GetSystemPowerStatus(&status) && status.BatteryFlag != unknown && !(status.BatteryFlag & noBattery);
}

bool isLidClosed()
{
    return false;
}

bool hasExternalPhysicalDisplay(quint64)
{
    return false;
}

bool isClamshellKeepAwakeEnabled()
{
    GUID *active = nullptr;
    const auto status = PowerGetActiveScheme(nullptr, &active);
    const std::unique_ptr<GUID, decltype(&LocalFree)> scheme(active, LocalFree);
    DWORD value = 0;
    return status == ERROR_SUCCESS &&
           PowerReadACValueIndex(nullptr, scheme.get(), &powerButtonSubgroup, &lidCloseAction, &value) ==
               ERROR_SUCCESS && value == 0;
}

bool setClamshellKeepAwakeEnabled(bool enabled, QString *error)
{
    GUID *active = nullptr;
    auto status = PowerGetActiveScheme(nullptr, &active);
    const std::unique_ptr<GUID, decltype(&LocalFree)> scheme(active, LocalFree);
    if (status != ERROR_SUCCESS)
        return fail(error, systemError(QStringLiteral("无法获取当前 Windows 电源计划。"), status));
    DWORD previous = 0;
    status = PowerReadACValueIndex(nullptr, scheme.get(), &powerButtonSubgroup, &lidCloseAction, &previous);
    if (status != ERROR_SUCCESS)
        return fail(error, systemError(QStringLiteral("无法读取接通电源时的合盖设置。"), status));
    const DWORD value = enabled ? 0 : 1;
    if (value == previous)
        return true;
    status = PowerWriteACValueIndex(nullptr, scheme.get(), &powerButtonSubgroup, &lidCloseAction, value);
    if (status != ERROR_SUCCESS)
        return fail(error, systemError(QStringLiteral("无法更改接通电源时的合盖设置。"), status));
    status = PowerSetActiveScheme(nullptr, scheme.get());
    if (status == ERROR_SUCCESS)
        return true;
    const auto restored = PowerWriteACValueIndex(nullptr, scheme.get(), &powerButtonSubgroup, &lidCloseAction, previous);
    return fail(error, systemError(restored == ERROR_SUCCESS ? QStringLiteral("无法应用合盖设置，已恢复原设置。")
                                                            : QStringLiteral("无法应用合盖设置，也无法恢复原设置。"),
                                   status));
}

std::unique_ptr<VirtualDisplayController> createVirtualDisplayController()
{
    return std::make_unique<WindowsVirtualDisplayController>();
}

std::unique_ptr<ShareSleepGuard> createShareSleepGuard()
{
    return std::make_unique<WindowsShareSleepGuard>();
}
} // 命名空间 wwmm
