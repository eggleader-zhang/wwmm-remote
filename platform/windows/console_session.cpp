#include "console_session.h"
#ifdef Q_OS_WIN
#include <wtsapi32.h>
#include <shlobj.h>
#include <aclapi.h>
#include <sddl.h>
#include <QDir>
#include <memory>
#include <optional>
#endif

namespace wwmm {
#ifdef Q_OS_WIN
namespace {
using ProcessHandle = std::unique_ptr<void, decltype(&CloseHandle)>;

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

QString queryProcessImage(HANDLE process)
{
    wchar_t image[32768];
    DWORD length = static_cast<DWORD>(ARRAYSIZE(image));
    if (!QueryFullProcessImageNameW(process, 0, image, &length)) return {};
    return QDir::fromNativeSeparators(QString::fromWCharArray(image, qsizetype(length)));
}

bool isPrivilegedSystemOwner(PSID owner)
{
    // 系统服务令牌的默认所有者也可能是内置管理员组。
    return owner != nullptr && (IsWellKnownSid(owner, WinLocalSystemSid) ||
                                IsWellKnownSid(owner, WinBuiltinAdministratorsSid));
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
    const ProcessHandle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid), CloseHandle);
    return process ? queryProcessImage(process.get()) : QString{};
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

bool authenticConsoleWorker(qintptr pipe, QString *detail)
{
    if (detail) detail->clear();
    const auto fail = [detail](const QString &reason) {
        if (detail) *detail = reason;
        return false;
    };
    if (pipe == 0 || pipe == -1) return fail(QStringLiteral("pipe:invalid"));
    HANDLE pipeHandle = reinterpret_cast<HANDLE>(pipe);
    ULONG pid = 0;
    if (!GetNamedPipeServerProcessId(pipeHandle, &pid))
        return fail(QStringLiteral("pipe:%1").arg(GetLastError()));

    PSID owner = nullptr;
    std::unique_ptr<void, decltype(&LocalFree)> descriptor(nullptr, LocalFree);
    const auto queryOwner = [&](HANDLE object) {
        PSECURITY_DESCRIPTOR buffer = nullptr;
        owner = nullptr;
        const DWORD result = GetSecurityInfo(object, SE_KERNEL_OBJECT, OWNER_SECURITY_INFORMATION,
                                             &owner, nullptr, nullptr, nullptr, &buffer);
        descriptor.reset(buffer);
        return result;
    };
    // 优先读取管道所有者，普通用户可能无权读取系统服务进程的所有者。
    DWORD result = queryOwner(pipeHandle);
    if (result != ERROR_SUCCESS) {
        const ProcessHandle ownerProcess(OpenProcess(READ_CONTROL | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid),
                                         CloseHandle);
        result = ownerProcess ? queryOwner(ownerProcess.get()) : GetLastError();
        if (result != ERROR_SUCCESS)
            return fail(QStringLiteral("owner:%1").arg(result));
    }
    if (!isPrivilegedSystemOwner(owner)) {
        LPWSTR sid = nullptr;
        if (!owner || !ConvertSidToStringSidW(owner, &sid))
            return fail(QStringLiteral("sid:unknown"));
        const std::unique_ptr<wchar_t, decltype(&LocalFree)> text(sid, LocalFree);
        return fail(QStringLiteral("sid:%1").arg(QString::fromWCharArray(text.get())));
    }
    descriptor.reset();

    ProcessHandle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid), CloseHandle);
    if (!process) return fail(QStringLiteral("open:%1").arg(GetLastError()));
    const auto actual = queryProcessImage(process.get());
    if (actual.isEmpty()) return fail(QStringLiteral("image:%1").arg(GetLastError()));
    process.reset();
    const auto expected = installedConsoleHost();
    if (expected.isEmpty() || actual.compare(expected, Qt::CaseInsensitive) != 0)
        return fail(QStringLiteral("image:%1").arg(actual));
    return true;
}
#else
bool authenticConsoleWorker(qintptr pipe, QString *detail)
{
    Q_UNUSED(pipe);
    if (detail) detail->clear();
    return false;
}
#endif
}
