#include "console_session.h"
#include <wtsapi32.h>
#include <shlobj.h>
#include <aclapi.h>
#include <QDir>
#include <optional>

namespace wwmm {
namespace {
std::optional<WTSINFOEX_LEVEL1_W> information(DWORD id)
{
    LPWSTR buffer = nullptr;
    DWORD size = 0;
    if (!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, id, WTSSessionInfoEx, &buffer, &size))
        return {};
    const auto *info = reinterpret_cast<WTSINFOEXW *>(buffer);
    std::optional<WTSINFOEX_LEVEL1_W> result;
    if (size >= sizeof(*info) && info->Level == 1)
        result = info->Data.WTSInfoExLevel1;
    WTSFreeMemory(buffer);
    return result;
}

bool onSignInDesktop()
{
    auto desk = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (!desk) return false;
    wchar_t name[64]{};
    DWORD bytes = 0;
    const bool match = GetUserObjectInformationW(desk, UOI_NAME, name, sizeof(name), &bytes) &&
                       _wcsicmp(name, L"Winlogon") == 0;
    CloseDesktop(desk);
    return match;
}
}

WindowsSessionState sessionState(DWORD id)
{
    const auto info = information(id);
    if (!info) return WindowsSessionState::Unknown;
    if (info->SessionState == WTSDisconnected) return WindowsSessionState::Disconnected;
    if (info->SessionState != WTSActive) return WindowsSessionState::Unknown;
    if (info->SessionFlags == WTS_SESSIONSTATE_LOCK) return WindowsSessionState::Locked;
    if (info->SessionFlags == WTS_SESSIONSTATE_UNLOCK) return WindowsSessionState::Unlocked;
    return WindowsSessionState::Unknown;
}

HostDesktop currentHostDesktop()
{
    DWORD id = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &id))
        return HostDesktop::Wait;
    auto route = hostDesktop(sessionState(id));
    if (route == HostDesktop::Wait && id == WTSGetActiveConsoleSessionId()) {
        BOOL current = FALSE;
        DWORD bytes = 0;
        if (GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()), UOI_IO,
                                      &current, sizeof(current), &bytes) && current)
            return HostDesktop::User;
    }
    return route;
}

bool consoleLockAvailable(DWORD owner, DWORD console)
{
    if (!owner || console != WTSGetActiveConsoleSessionId() || !onSignInDesktop())
        return false;
    const auto state = sessionState(owner);
    if (owner == console)
        return mayShowConsoleLock(state, true, false, false, true);
    const auto local = information(console);
    if (!local || local->UserName[0] || state != WindowsSessionState::Disconnected)
        return false;
    PWTS_SESSION_INFOW sessions = nullptr;
    DWORD count = 0;
    if (!WTSEnumerateSessionsW(WTS_CURRENT_SERVER_HANDLE, 0, 1, &sessions, &count))
        return false;
    bool sole = true;
    for (DWORD i = 0; i < count && sole; ++i) {
        const auto &s = sessions[i];
        if (s.SessionId == 0 || s.SessionId == owner || s.SessionId == console || s.State == WTSListen)
            continue;
        const auto other = information(s.SessionId);
        sole = other && !other->UserName[0];
    }
    WTSFreeMemory(sessions);
    return mayShowConsoleLock(state, false, true, sole, true);
}

QString processImage(DWORD pid)
{
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return {};
    wchar_t image[32768];
    DWORD length = ARRAYSIZE(image);
    const bool ok = QueryFullProcessImageNameW(process, 0, image, &length);
    CloseHandle(process);
    return ok ? QDir::fromNativeSeparators(QString::fromWCharArray(image, int(length))) : QString{};
}

QString installedConsoleHost()
{
    PWSTR root = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_ProgramFilesX64, KF_FLAG_DEFAULT, nullptr, &root)))
        return {};
    const auto path = QDir::fromNativeSeparators(QString::fromWCharArray(root)) +
                      QStringLiteral("/WWMM Remote Host/wwmm-session-host.exe");
    CoTaskMemFree(root);
    return path;
}

bool authenticConsoleWorker(qintptr pipe)
{
    ULONG pid = 0;
    if (!GetNamedPipeServerProcessId(reinterpret_cast<HANDLE>(pipe), &pid)) return false;
    HANDLE process = OpenProcess(READ_CONTROL | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return false;
    PSID owner = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    const auto result = GetSecurityInfo(process, SE_KERNEL_OBJECT, OWNER_SECURITY_INFORMATION,
                                        &owner, nullptr, nullptr, nullptr, &descriptor);
    const auto trusted = installedConsoleHost();
    const bool valid = result == ERROR_SUCCESS && IsWellKnownSid(owner, WinLocalSystemSid) &&
                       !trusted.isEmpty() && processImage(pid).compare(trusted, Qt::CaseInsensitive) == 0;
    if (descriptor) LocalFree(descriptor);
    CloseHandle(process);
    return valid;
}
}
