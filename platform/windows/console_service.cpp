#include "console_session.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QScopeGuard>
#include <QSettings>
#include <sddl.h>
#include <string>
#include <vector>

namespace wwmm {
void runConsoleWorker();
namespace {
SERVICE_STATUS_HANDLE statusHandle{};
HANDLE stopEvent{};

void status(DWORD state, DWORD error = ERROR_SUCCESS)
{
    SERVICE_STATUS status{};
    status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    status.dwCurrentState = state;
    status.dwWin32ExitCode = error;
    status.dwControlsAccepted = state == SERVICE_RUNNING ? SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN : 0;
    if (state == SERVICE_STOP_PENDING) {
        status.dwCheckPoint = 1;
        status.dwWaitHint = 4000;
    }
    SetServiceStatus(statusHandle, &status);
}

DWORD WINAPI control(DWORD command, DWORD, void *, void *)
{
    if (command == SERVICE_CONTROL_STOP || command == SERVICE_CONTROL_SHUTDOWN) {
        status(SERVICE_STOP_PENDING);
        SetEvent(stopEvent);
    }
    return NO_ERROR;
}

HANDLE createWorkerJob()
{
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (!job) return nullptr;
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
    limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limit, sizeof(limit))) {
        CloseHandle(job);
        return nullptr;
    }
    return job;
}

// The service can launch only its own installed image on the active physical console.
// All incoming connections, pairing keys and network sockets stay in the user application.
HANDLE launchWorker(DWORD console, HANDLE &outJob)
{
    outJob = nullptr;
    const auto location = installedConsoleHost();
    if (location.isEmpty() || location.compare(processImage(GetCurrentProcessId()), Qt::CaseInsensitive) != 0)
        return nullptr;
    // Windows Job Object 会永久绑定到首个加入进程所在的 Session，切换控制台会话时必须新建。
    HANDLE job = createWorkerJob();
    if (!job) return nullptr;
    const auto path = QDir::toNativeSeparators(location).toStdWString();
    const auto folder = path.substr(0, path.find_last_of(L'\\'));
    HANDLE own = nullptr, primary = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE | TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &own) &&
        !OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE, &own)) {
        CloseHandle(job);
        return nullptr;
    }
    TOKEN_PRIVILEGES tcb{}, previous{};
    tcb.PrivilegeCount = 1;
    tcb.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    DWORD size = 0;
    const bool adjusted = LookupPrivilegeValueW(nullptr, SE_TCB_NAME, &tcb.Privileges[0].Luid) &&
                          AdjustTokenPrivileges(own, FALSE, &tcb, sizeof(previous), &previous, &size) &&
                          GetLastError() == ERROR_SUCCESS;
    const auto release = qScopeGuard([&] {
        if (adjusted && previous.PrivilegeCount)
            AdjustTokenPrivileges(own, FALSE, &previous, 0, nullptr, nullptr);
        CloseHandle(own);
    });
    const bool duplicated = DuplicateTokenEx(own, TOKEN_QUERY | TOKEN_DUPLICATE | TOKEN_ASSIGN_PRIMARY |
                                             TOKEN_ADJUST_SESSIONID | TOKEN_ADJUST_DEFAULT, nullptr, SecurityIdentification,
                                             TokenPrimary, &primary);
    if (!duplicated) {
        CloseHandle(job);
        return nullptr;
    }
    // 受限环境可能拒绝 UIAccess，仍按原有权限启动锁屏进程。
    DWORD uiAccess = 1;
    const bool uiAccessSet = SetTokenInformation(primary, TokenUIAccess, &uiAccess, sizeof(uiAccess)) != FALSE;
    STARTUPINFOW startup{sizeof(startup)};
    wchar_t desktop[] = L"WinSta0\\Winlogon";
    startup.lpDesktop = desktop;
    std::wstring command = L"\"" + path + L"\" --lock-screen";
    PROCESS_INFORMATION child{};
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    const bool acl = ConvertStringSecurityDescriptorToSecurityDescriptorW(
        L"O:SYG:SYD:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;0x21000;;;IU)", SDDL_REVISION_1, &descriptor, nullptr);
    SECURITY_ATTRIBUTES readableIdentity{sizeof(SECURITY_ATTRIBUTES), descriptor, FALSE};
    const bool sessionSet = acl && SetTokenInformation(primary, TokenSessionId, &console, sizeof(console));
    bool created = sessionSet &&
        CreateProcessAsUserW(primary, path.c_str(), command.data(), &readableIdentity, nullptr, FALSE,
                             CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, folder.c_str(), &startup, &child);
    if (!created && sessionSet && uiAccessSet) {
        // 部分系统策略在未签名二进制带 UIAccess 令牌时拒绝 CreateProcessAsUserW，回退普通系统令牌重试一次。
        uiAccess = 0;
        if (SetTokenInformation(primary, TokenUIAccess, &uiAccess, sizeof(uiAccess))) {
            command = L"\"" + path + L"\" --lock-screen";
            created = CreateProcessAsUserW(primary, path.c_str(), command.data(), &readableIdentity, nullptr, FALSE,
                                           CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, folder.c_str(), &startup, &child);
        }
    }
    if (descriptor) LocalFree(descriptor);
    CloseHandle(primary);
    if (!created) {
        CloseHandle(job);
        return nullptr;
    }
    const bool started = AssignProcessToJobObject(job, child.hProcess) && ResumeThread(child.hThread) != DWORD(-1);
    CloseHandle(child.hThread);
    if (started) {
        outJob = job;
        return child.hProcess;
    }
    TerminateProcess(child.hProcess, ERROR_PROCESS_ABORTED);
    CloseHandle(child.hProcess);
    CloseHandle(job);
    return nullptr;
}

void WINAPI serviceMain(DWORD, LPWSTR *)
{
    stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    statusHandle = RegisterServiceCtrlHandlerExW(consoleServiceName, control, nullptr);
    if (!statusHandle || !stopEvent) {
        if (stopEvent) CloseHandle(stopEvent);
        return;
    }
    status(SERVICE_RUNNING);
    HANDLE worker = nullptr;
    HANDLE workerJob = nullptr;
    DWORD session = MAXDWORD;
    DWORD retryDelayMs = 500;
    ULONGLONG nextLaunchAt = 0;
    const auto stopWorker = [&] {
        if (workerJob)
            TerminateJobObject(workerJob, ERROR_CANCELLED);
        if (worker) {
            WaitForSingleObject(worker, 2000);
            CloseHandle(worker);
            worker = nullptr;
        }
        if (workerJob) {
            CloseHandle(workerJob);
            workerJob = nullptr;
        }
    };
    while (WaitForSingleObject(stopEvent, 500) == WAIT_TIMEOUT) {
        const DWORD console = WTSGetActiveConsoleSessionId();
        if (worker && (console != session || WaitForSingleObject(worker, 0) == WAIT_OBJECT_0)) {
            const bool switched = console != session;
            stopWorker();
            if (switched) {
                retryDelayMs = 500;
                nextLaunchAt = 0;
            }
        }
        if (!worker && console != MAXDWORD && console != 0) {
            if (console != session) {
                retryDelayMs = 500;
                nextLaunchAt = 0;
            }
            const ULONGLONG now = GetTickCount64();
            if (now >= nextLaunchAt) {
                session = console;
                worker = launchWorker(console, workerJob);
                if (worker) {
                    retryDelayMs = 500;
                    nextLaunchAt = 0;
                } else {
                    nextLaunchAt = now + retryDelayMs;
                    retryDelayMs = retryDelayMs < 2500 ? retryDelayMs * 2 : 5000;
                }
            }
        }
    }
    stopWorker();
    status(SERVICE_STOPPED);
    CloseHandle(stopEvent);
}
}

QString tokenSid(HANDLE token)
{
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::vector<BYTE> info(size);
    const bool ok = size && GetTokenInformation(token, TokenUser, info.data(), size, &size);
    LPWSTR sid = nullptr;
    if (!ok || !ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER *>(info.data())->User.Sid, &sid))
        return {};
    const auto result = QString::fromWCharArray(sid);
    LocalFree(sid);
    return result;
}

QString processSid(HANDLE process)
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(process, TOKEN_QUERY, &token)) return {};
    const auto sid = tokenSid(token);
    CloseHandle(token);
    return sid;
}

DWORD configureService(bool start, bool remove)
{
    const auto path = installedConsoleHost();
    if (path.isEmpty() || path.compare(processImage(GetCurrentProcessId()), Qt::CaseInsensitive) != 0)
        return ERROR_BAD_PATHNAME;
    const auto command = (L"\"" + QDir::toNativeSeparators(path).toStdWString() + L"\"");
    SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT | (start ? SC_MANAGER_CREATE_SERVICE : 0));
    if (!manager) return GetLastError();
    SC_HANDLE service = OpenServiceW(manager, consoleServiceName, SERVICE_QUERY_STATUS | SERVICE_START |
                                     SERVICE_STOP | SERVICE_CHANGE_CONFIG | DELETE);
    DWORD error = service ? ERROR_SUCCESS : GetLastError();
    if (start && !service && error == ERROR_SERVICE_DOES_NOT_EXIST) {
        service = CreateServiceW(manager, consoleServiceName, L"WWMM Remote Host", SERVICE_ALL_ACCESS,
                                 SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START, SERVICE_ERROR_NORMAL,
                                 command.c_str(), nullptr, nullptr, nullptr, nullptr, nullptr);
        error = service ? ERROR_SUCCESS : GetLastError();
    }
    if (service) {
        SERVICE_STATUS s{};
        if (start) {
            if (!ChangeServiceConfigW(service, SERVICE_NO_CHANGE, SERVICE_AUTO_START, SERVICE_NO_CHANGE,
                                      command.c_str(), nullptr, nullptr, nullptr, nullptr, nullptr, nullptr))
                error = GetLastError();
            else if (!StartServiceW(service, 0, nullptr) && GetLastError() != ERROR_SERVICE_ALREADY_RUNNING)
                error = GetLastError();
        } else {
            if (!ControlService(service, SERVICE_CONTROL_STOP, &s) && GetLastError() != ERROR_SERVICE_NOT_ACTIVE)
                error = GetLastError();
            const auto deadline = GetTickCount64() + 10000;
            while (!error && QueryServiceStatus(service, &s) && s.dwCurrentState != SERVICE_STOPPED) {
                if (GetTickCount64() >= deadline) { error = ERROR_TIMEOUT; break; }
                Sleep(100);
            }
            if (!error && remove && !DeleteService(service)) error = GetLastError();
        }
        CloseServiceHandle(service);
    } else if (!start && error == ERROR_SERVICE_DOES_NOT_EXIST) {
        error = ERROR_SUCCESS;
    }
    CloseServiceHandle(manager);
    return error;
}
}

int wmain(int argc, wchar_t **argv)
{
    using namespace wwmm;
    SetDllDirectoryW(L"");
    if (argc == 2 && wcscmp(argv[1], L"--lock-screen") == 0) {
        if (processSid(GetCurrentProcess()) != QStringLiteral("S-1-5-18")) return ERROR_ACCESS_DENIED;
        runConsoleWorker();
        return 0;
    }
    if (argc == 2 && wcscmp(argv[1], L"--start-service") == 0) return configureService(true, false);
    if (argc == 2 && wcscmp(argv[1], L"--stop-service") == 0) return configureService(false, false);
    if (argc == 2 && wcscmp(argv[1], L"--remove-service") == 0) return configureService(false, true);
    const bool unenroll = argc == 4 && wcscmp(argv[1], L"--unenroll") == 0;
    if (argc == 4 && (unenroll || wcscmp(argv[1], L"--enroll") == 0)) {
        HANDLE installer = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, QString::fromWCharArray(argv[2]).toUInt());
        if (!installer) return ERROR_INVALID_PARAMETER;
        const auto sid = processSid(installer);
        CloseHandle(installer);
        if (sid.isEmpty()) return ERROR_INVALID_SID;
        QSettings config(QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\WWMM Remote\\Console\\Users"), QSettings::Registry64Format);
        if (unenroll) {
            config.remove(sid);
        } else {
            QFile digest(QFileInfo(installedConsoleHost()).absolutePath() + QStringLiteral("/client.sha256"));
            if (!digest.open(QIODevice::ReadOnly)) return ERROR_INVALID_DATA;
            const auto approved = digest.read(66).trimmed();
            if (approved.size() != 64 || QByteArray::fromHex(approved).size() != 32) return ERROR_INVALID_DATA;
            const auto path = QDir::fromNativeSeparators(QString::fromWCharArray(argv[3]));
            const auto last = config.value(sid + "/hash").toByteArray();
            if (last != approved && !last.isEmpty() && config.value(sid + "/path").toString() == path)
                config.setValue(sid + "/previousHash", last);
            config.setValue(sid + "/hash", approved);
            config.setValue(sid + "/path", path);
        }
        config.sync();
        if (config.status() != QSettings::NoError) return ERROR_ACCESS_DENIED;
        return unenroll && config.allKeys().isEmpty() ? 10 : 0;
    }
    if (argc != 1) return ERROR_INVALID_PARAMETER;
    wchar_t name[] = L"WWMMConsole";
    SERVICE_TABLE_ENTRYW entries[] = {{name, serviceMain}, {nullptr, nullptr}};
    return StartServiceCtrlDispatcherW(entries) ? 0 : int(GetLastError());
}
