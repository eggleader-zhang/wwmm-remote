#pragma once
#include <QString>
#ifdef Q_OS_WIN
#include "windows_session_policy.h"
#include <qt_windows.h>
#endif

namespace wwmm {
inline const QString consolePipeName = QStringLiteral("WWMM.Remote.Console.1");
#ifdef Q_OS_WIN
inline constexpr wchar_t consoleServiceName[] = L"WWMMConsole";
inline constexpr quint64 lockDisplayId = UINT64_MAX;
WindowsSessionState sessionState(DWORD id);
HostDesktop currentHostDesktop();
bool consoleLockAvailable(DWORD owner, DWORD console);
// 将锁屏工作线程绑定到经核验的当前 Winlogon 输入桌面。
bool attachWinlogonDesktop();
QString processImage(DWORD pid);
QString installedConsoleHost();
#endif
bool authenticConsoleWorker(qintptr pipe, QString *detail = nullptr);
}
