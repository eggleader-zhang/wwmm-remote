#pragma once
#include "windows_session_policy.h"
#include <windows.h>
#include <QString>

namespace wwmm {
inline constexpr wchar_t consoleServiceName[] = L"WWMMConsole";
inline const QString consolePipeName = QStringLiteral("WWMM.Remote.Console.1");
inline constexpr quint64 lockDisplayId = UINT64_MAX;
WindowsSessionState sessionState(DWORD id);
HostDesktop currentHostDesktop();
bool consoleLockAvailable(DWORD owner, DWORD console);
QString processImage(DWORD pid);
QString installedConsoleHost();
bool authenticConsoleWorker(qintptr pipe);
}
