#include "rdp_session.h"
#include <windows.h>
#include <wtsapi32.h>
#include <memory>

namespace wwmm {
std::optional<quint16> windowsDesktopSignInPort()
{
    LPWSTR buffer = nullptr;
    DWORD size = 0;
    if (!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, WTS_CURRENT_SESSION,
                                     WTSSessionInfoEx, &buffer, &size)) {
        // A local console can still be usable with Remote Desktop Services disabled.
        DWORD session = 0;
        BOOL receivingInput = FALSE;
        if (ProcessIdToSessionId(GetCurrentProcessId(), &session) && session == WTSGetActiveConsoleSessionId() &&
            GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()), UOI_IO,
                                      &receivingInput, sizeof(receivingInput), nullptr) && receivingInput)
            return 0;
        return {};
    }
    const std::unique_ptr<void, decltype(&WTSFreeMemory)> freeInfo(buffer, WTSFreeMemory);
    const auto *info = reinterpret_cast<const WTSINFOEXW *>(buffer);
    if (!info || size < sizeof(*info) || info->Level != 1)
        return {};
    const auto &own = info->Data.WTSInfoExLevel1;
    if (own.SessionState == WTSActive && own.SessionFlags == WTS_SESSIONSTATE_UNLOCK)
        return 0;
    if (own.SessionState != WTSDisconnected &&
        !(own.SessionState == WTSActive && own.SessionFlags == WTS_SESSIONSTATE_LOCK))
        return {};
    DWORD port = 0, bytes = sizeof(port);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, LR"(SYSTEM\CurrentControlSet\Control\Terminal Server\WinStations\RDP-Tcp)",
                     L"PortNumber", RRF_RT_REG_DWORD, nullptr, &port, &bytes) != ERROR_SUCCESS)
        port = 3389;
    return port && port <= 65535 ? std::optional<quint16>(quint16(port)) : std::nullopt;
}
}
