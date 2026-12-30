#include "wheel_source.h"
#include <QOperatingSystemVersion>
#include <qt_windows.h>
#include <vector>

namespace wwmm {
namespace {
using RegisterTouchpadThread = BOOL(WINAPI *)(BOOL);

RegisterTouchpadThread touchpadRegistration()
{
    // 新版 Windows 11 才支持此接口，部分版本仅按微软文档中的序号导出。
    static const auto registration = []() -> RegisterTouchpadThread {
        if (QOperatingSystemVersion::current() < QOperatingSystemVersion::Windows11)
            return nullptr;
        const auto user32 = GetModuleHandleW(L"user32.dll");
        auto proc = GetProcAddress(user32, "RegisterTouchpadCapableThread");
        if (!proc)
            proc = GetProcAddress(user32, MAKEINTRESOURCEA(2688));
        return reinterpret_cast<RegisterTouchpadThread>(proc);
    }();
    return registration;
}

// 原始鼠标注册在进程内共享。已有注册时不抢占，退出时只撤销本窗口自己的注册。
bool canChangeRawMouse(HWND owner)
{
    UINT count = 0;
    if (GetRegisteredRawInputDevices(nullptr, &count, sizeof(RAWINPUTDEVICE)) == UINT(-1))
        return false;
    if (count) {
        std::vector<RAWINPUTDEVICE> devices(count);
        if (GetRegisteredRawInputDevices(devices.data(), &count, sizeof(RAWINPUTDEVICE)) == UINT(-1))
            return false;
        for (const auto &device : devices) {
            if (device.usUsagePage == 1 && (device.usUsage == 2 || device.usUsage == 0))
                return owner && device.hwndTarget == owner && device.dwFlags == 0 && device.usUsage == 2;
        }
    }
    return !owner;
}
} // 命名空间

WindowsWheelSource::WindowsWheelSource(quintptr window) : window_(window)
{
    // 仅窗口注册不足以让 GetCurrentInputMessageSource 区分触摸板。随远控焦点成对注册线程，
    // 保留 Qt / DefWindowProc 对双指手势的默认处理，仍由 Qt 发送唯一的滚动事件。
    if (auto registration = touchpadRegistration())
        registered_ = registration(TRUE);
    if (!registered_ && canChangeRawMouse(nullptr)) {
        const RAWINPUTDEVICE mouse{1, 2, 0, reinterpret_cast<HWND>(window_)};
        raw_ = RegisterRawInputDevices(&mouse, 1, sizeof(mouse));
    }
}

WindowsWheelSource::~WindowsWheelSource()
{
    if (registered_)
        touchpadRegistration()(FALSE);
    if (raw_ && canChangeRawMouse(reinterpret_cast<HWND>(window_))) {
        const RAWINPUTDEVICE remove{1, 2, RIDEV_REMOVE, nullptr};
        RegisterRawInputDevices(&remove, 1, sizeof(remove));
    }
}

void WindowsWheelSource::observe(const void *message)
{
    const auto &msg = *static_cast<const MSG *>(message);
    if (raw_ && msg.message == WM_INPUT) {
        RAWINPUT input{};
        UINT size = sizeof(input);
        if (GetRawInputData(reinterpret_cast<HRAWINPUT>(msg.lParam), RID_INPUT, &input, &size,
                            sizeof(RAWINPUTHEADER)) == UINT(-1) || input.header.dwType != RIM_TYPEMOUSE)
            return;
        // 旧系统可将精密触摸板报告为无设备句柄的原始鼠标输入。只关联同一笔滚轮消息，
        // 不能按滚动量是否小于 120 判定，否则会误伤高分辨率鼠标。
        const auto &mouse = input.data.mouse;
        const int delta = static_cast<SHORT>(mouse.usButtonData);
        if (mouse.usButtonFlags & RI_MOUSE_WHEEL)
            wheels_.recordRaw(msg.time, {0, delta}, input.header.hDevice != nullptr);
        if (mouse.usButtonFlags & RI_MOUSE_HWHEEL)
            wheels_.recordRaw(msg.time, {delta, 0}, input.header.hDevice != nullptr);
        return;
    }
    if (msg.message != WM_MOUSEWHEEL && msg.message != WM_MOUSEHWHEEL)
        return;
    const bool horizontal = msg.message == WM_MOUSEHWHEEL;
    const int delta = GET_WHEEL_DELTA_WPARAM(msg.wParam);
    const QPoint native = horizontal ? QPoint(delta, 0) : QPoint(0, delta);
    auto device = WheelDevice::Unknown;
    INPUT_MESSAGE_SOURCE source{};
    const bool known = GetCurrentInputMessageSource(&source);
    if (known) {
        if (source.deviceType == IMDT_TOUCHPAD)
            device = WheelDevice::TouchPad;
        else if (registered_ && source.deviceType == IMDT_MOUSE)
            device = WheelDevice::Mouse;
    }
    wheels_.recordWheel(msg.time, native, device, GetKeyState(VK_MENU) < 0, known && source.originId == IMO_INJECTED);
}

bool WindowsWheelSource::reversed()
{
    // 只读当前用户的精密触摸板偏好。缺失时采用 Windows 默认的自然滚动方向。
    DWORD value = 0, size = sizeof(value);
    return RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\PrecisionTouchPad",
                        L"ScrollDirection", RRF_RT_REG_DWORD, nullptr, &value, &size) == ERROR_SUCCESS && value == 1;
}
} // 命名空间 wwmm
