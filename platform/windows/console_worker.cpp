#include "console_bridge.h"
#include "console_session.h"
#include "headless_workspace.h"
#include "native_input.h"
#include <QCryptographicHash>
#include <QFile>
#include <QSettings>
#include <QtEndian>
#include <sddl.h>
#include <wtsapi32.h>
#include <algorithm>
#include <atomic>
#include <mutex>

namespace wwmm {
QString processSid(HANDLE process);
QString tokenSid(HANDLE token);
std::unique_ptr<InputSink> createConsoleLockInput(quint64 display, std::function<bool()> active, DWORD *lastError = nullptr);
std::unique_ptr<DesktopCapture> captureConsoleLock(EncodedFrame, MediaError, quint64, VideoQuality,
                                                  VideoCodec, VideoChroma, int, std::function<bool()>);
namespace {
struct Handle {
    HANDLE value{};
    ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
};

bool enrolledClient(HANDLE pipe, DWORD &owner)
{
    ULONG pid = 0;
    if (!GetNamedPipeClientProcessId(pipe, &pid) || !GetNamedPipeClientSessionId(pipe, &owner) || !owner)
        return false;
    Handle process{OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)};
    DWORD session = 0;
    if (!process.value || !ProcessIdToSessionId(pid, &session) || session != owner) return false;
    const QString sid = processSid(process.value);
    Handle sessionToken;
    if (sid.isEmpty() || !WTSQueryUserToken(owner, &sessionToken.value) || tokenSid(sessionToken.value) != sid)
        return false;
    QSettings users(QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\WWMM Remote\\Console\\Users"), QSettings::Registry64Format);
    const auto image = processImage(pid);
    if (image.isEmpty() || image.compare(users.value(sid + "/path").toString(), Qt::CaseInsensitive) != 0)
        return false;
    QFile file(image);
    QCryptographicHash sha(QCryptographicHash::Sha256);
    if (!ImpersonateNamedPipeClient(pipe)) return false;
    const bool opened = file.open(QIODevice::ReadOnly);
    if (!RevertToSelf()) ExitProcess(ERROR_CANNOT_IMPERSONATE);
    if (!opened || file.size() <= 0 || file.size() > 256 * 1024 * 1024 || !sha.addData(&file)) return false;
    const auto digest = sha.result().toHex();
    return digest == users.value(sid + "/hash").toByteArray() ||
           digest == users.value(sid + "/previousHash").toByteArray();
}

constexpr DWORD pipeIoTimeout = 1800;

void cancelPipeIo(HANDLE pipe, OVERLAPPED &ov)
{
    // 取消可能与正常完成同时发生，两种情况都要等内核释放缓冲区和 OVERLAPPED。
    DWORD transferred = 0;
    CancelIoEx(pipe, &ov);
    GetOverlappedResult(pipe, &ov, &transferred, TRUE);
}

bool finishPipeIo(HANDLE pipe, OVERLAPPED &ov, BOOL completed, DWORD timeout, DWORD &transferred)
{
    if (!completed) {
        if (GetLastError() != ERROR_IO_PENDING) return false;
        if (WaitForSingleObject(ov.hEvent, timeout) != WAIT_OBJECT_0) {
            cancelPipeIo(pipe, ov);
            return false;
        }
    }
    return GetOverlappedResult(pipe, &ov, &transferred, TRUE) != FALSE;
}

bool connectPipe(HANDLE pipe, DWORD console)
{
    Handle event{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    if (!event.value) return false;
    OVERLAPPED ov{};
    ov.hEvent = event.value;
    if (ConnectNamedPipe(pipe, &ov)) return true;
    const DWORD error = GetLastError();
    if (error == ERROR_PIPE_CONNECTED) return true;
    if (error != ERROR_IO_PENDING) return false;
    while (console == WTSGetActiveConsoleSessionId()) {
        const DWORD wait = WaitForSingleObject(event.value, 250);
        if (wait == WAIT_OBJECT_0) {
            DWORD transferred = 0;
            return GetOverlappedResult(pipe, &ov, &transferred, TRUE) != FALSE;
        }
        if (wait != WAIT_TIMEOUT) break;
    }
    cancelPipeIo(pipe, ov);
    return false;
}

bool readBytes(HANDLE pipe, char *data, DWORD bytes, ULONGLONG deadline = GetTickCount64() + pipeIoTimeout)
{
    Handle event{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    if (!event.value) return false;
    while (bytes) {
        const auto now = GetTickCount64();
        if (now >= deadline) return false;
        OVERLAPPED ov{};
        ov.hEvent = event.value;
        DWORD got = 0;
        const BOOL completed = ReadFile(pipe, data, bytes, nullptr, &ov);
        if (!finishPipeIo(pipe, ov, completed, DWORD(deadline - now), got) || !got) return false;
        bytes -= got;
        data += got;
    }
    return true;
}

QByteArray command(HANDLE pipe)
{
    quint32 wire = 0;
    if (!readBytes(pipe, reinterpret_cast<char *>(&wire), sizeof(wire))) return {};
    const auto length = qFromBigEndian(wire);
    if (!length || length > 1024) return {};
    QByteArray message(int(length), '\0');
    return readBytes(pipe, message.data(), length) ? message : QByteArray{};
}

class LockConnection {
  public:
    LockConnection(HANDLE pipe, DWORD owner, DWORD console)
        : pipe_(pipe), owner_(owner), console_(console) {}

    void run(const QByteArray &hello)
    {
        attachWinlogonDesktop();
        serve(hello);
        if (errorSent_) {
            // 客户端读到诊断后会关闭管道。限时丢弃在途命令，避免主动断开时清掉未读诊断。
            const auto deadline = GetTickCount64() + pipeIoTimeout;
            char discarded[1024];
            while (readBytes(pipe_, discarded, sizeof(discarded), deadline)) {}
        }
    }

  private:
    bool active() const { return consoleLockAvailable(owner_, console_); }
    void serve(const QByteArray &hello)
    {
        HeadlessWorkspace workspace;
        if (hello.size() != 8 || hello[0] != 'H' ||
            (quint8(hello[1]) != quint8(DesktopOS::macOS) && quint8(hello[1]) != quint8(DesktopOS::windows) &&
             quint8(hello[1]) != quint8(DesktopOS::android) && quint8(hello[1]) != quint8(DesktopOS::ios)) ||
            quint8(hello[2]) > 1 || quint8(hello[3]) > quint8(VirtualDisplayMode::AlwaysOnShare)) return;
        if (!active()) {
            // Windows may still be creating its physical sign-in desktop after RDP disconnects.
            for (int i = 0; i < 12 && !active(); ++i) Sleep(100);
            if (!active()) {
                send('E', QStringLiteral("Windows 控制台尚未显示此用户可接管的锁屏，或正在使用另一个账户。").toUtf8());
                return;
            }
        }
        const auto mode = VirtualDisplayMode(hello[3]);
        auto plan = windowsDisplayPlan(desktopDisplays(), mode);
        // The user's existing WWMM process owns the driver handle across lock, unlock and reconnect.
        if (plan.attach && !send('V', {})) return;
        for (int i = 0; i < 35; ++i) {
            plan = windowsDisplayPlan(desktopDisplays(), mode);
            if (!plan.attach && !plan.screens.isEmpty()) break;
            if (!active()) return;
            Sleep(100);
        }
        if (plan.attach || plan.screens.isEmpty()) {
            send('E', QStringLiteral("Windows 锁屏没有可用的显示输出。").toUtf8());
            return;
        }
        if (plan.retain) {
            QString error;
            if (!workspace.select(desktopDisplays(), error)) { send('E', error.toUtf8()); return; }
            plan = windowsDisplayPlan(desktopDisplays(), mode);
            if (plan.screens.isEmpty()) return;
        } else {
            workspace.restore();
        }
        auto selected = std::find_if(plan.screens.cbegin(), plan.screens.cend(), [](const auto &d) { return d.primary; });
        const auto monitor = selected == plan.screens.cend() ? plan.screens.first() : *selected;
        QByteArray dimensions(4, '\0');
        qToBigEndian(quint16(monitor.pixels.width()), dimensions.data());
        qToBigEndian(quint16(monitor.pixels.height()), dimensions.data() + 2);
        // 旧客户端会跳过未知通告，新客户端可从首帧起沿用主会话的目标码率。
        if (!send('B', {}) || !send('D', dimensions)) return;
        DWORD lastInputError = ERROR_SUCCESS;
        std::unique_ptr<InputSink> sink;
        std::unique_ptr<HostInput> keys;
        if (hello[2]) {
            sink = createConsoleLockInput(monitor.id, [this] { return active(); }, &lastInputError);
            // Android 主控端按非 macOS 的通用 Windows 键位源处理。
            const auto source = quint8(hello[1]) == quint8(DesktopOS::macOS) ? DesktopOS::macOS : DesktopOS::windows;
            keys = std::make_unique<HostInput>(source, DesktopOS::windows, *sink);
        }
        std::unique_ptr<DesktopCapture> capture;
        const auto maxBitrate = quint32(qualityBitrate(VideoQuality::UHD, 120, VideoCodec::HEVC, VideoChroma::YUV444));
        while (!failed_ && active()) {
            DWORD bytes = 0;
            if (!PeekNamedPipe(pipe_, nullptr, 0, nullptr, &bytes, nullptr)) break;
            if (!bytes) { Sleep(25); continue; }
            const auto msg = command(pipe_);
            if (msg.isEmpty() || failed_ || !active()) break;
            if (msg[0] == 'C' && (msg.size() == 8 || msg.size() == 12)) {
                const auto quality = VideoQuality(qint8(msg[5]));
                const auto codec = VideoCodec(msg[6]);
                const auto chroma = VideoChroma(msg[7]);
                const auto bitrate = msg.size() == 12 ? qFromBigEndian<quint32>(msg.constData() + 8) : 0u;
                if (msg.size() == 12 && (bitrate < 3000000 || bitrate > maxBitrate)) break;
                if (quality < VideoQuality::HD || quality > VideoQuality::UHD || codec > VideoCodec::HEVC ||
                    chroma > VideoChroma::YUV444 || (codec == VideoCodec::H264 && chroma != VideoChroma::YUV420)) break;
                capture.reset();
                const auto generation = msg.mid(1, 4);
                capture = captureConsoleLock([this, generation](QByteArray frame, quint32 stamp, bool key) {
                    if (!active() || frame.isEmpty() || frame.size() > maxAccessUnit) return;
                    QByteArray meta = generation;
                    meta.resize(9);
                    qToBigEndian(stamp, meta.data() + 4);
                    meta[8] = char(key);
                    send('F', meta + frame);
                }, [this](QString reason) {
                    if (active()) send('E', reason.toUtf8());
                    failed_ = true;
                }, monitor.id, quality, codec, chroma, int(bitrate), [this] { return active(); });
            } else if (msg[0] == 'B' && msg.size() == 5) {
                const auto bitrate = qFromBigEndian<quint32>(msg.constData() + 1);
                if (bitrate < 3000000 || bitrate > maxBitrate) break;
                if (capture) capture->setBitrate(int(bitrate));
            } else if (msg == "R") {
                if (capture) capture->refresh();
            } else if (msg[0] == 'I' && keys) {
                const auto event = readInput(msg.mid(1));
                if (!event || !active()) break;
                if (!capture) continue;
                lastInputError = ERROR_SUCCESS;
                if (!keys->apply(*event)) {
                    if (active())
                        send('E', QStringLiteral("Windows 锁屏无法注入远程输入（error:%1）。").arg(lastInputError).toUtf8());
                    break;
                }
            } else {
                break;
            }
        }
    }
    bool send(char op, const QByteArray &data)
    {
        std::lock_guard guard(write_);
        if (failed_ || !writeEvent_.value) return false;
        const auto packet = consolePacket(op, data);
        OVERLAPPED ov{};
        ov.hEvent = writeEvent_.value;
        DWORD written = 0;
        const BOOL completed = WriteFile(pipe_, packet.constData(), DWORD(packet.size()), nullptr, &ov);
        if (!finishPipeIo(pipe_, ov, completed, pipeIoTimeout, written) || written != DWORD(packet.size())) {
            failed_ = true;
            return false;
        }
        if (op == 'E') {
            errorSent_ = true;
            failed_ = true;
        }
        return true;
    }
    HANDLE pipe_;
    DWORD owner_, console_;
    std::atomic_bool failed_{false};
    std::mutex write_;
    Handle writeEvent_{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    bool errorSent_ = false;
};
}

void runConsoleWorker()
{
    DWORD console = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &console) || !console) return;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"O:SYG:SYD:P(A;;GA;;;SY)(A;;GRGW;;;IU)", SDDL_REVISION_1, &descriptor, nullptr)) return;
    SECURITY_ATTRIBUTES security{sizeof(security), descriptor, FALSE};
    const auto name = (QStringLiteral("\\\\.\\pipe\\") + consolePipeName).toStdWString();
    Handle pipe{CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE | FILE_FLAG_OVERLAPPED,
                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                1, 262144, 65536, 1000, &security)};
    LocalFree(descriptor);
    if (pipe.value == INVALID_HANDLE_VALUE) { Sleep(500); return; }
    while (console == WTSGetActiveConsoleSessionId()) {
        if (!connectPipe(pipe.value, console) || console != WTSGetActiveConsoleSessionId()) break;
        DWORD owner = 0;
        const auto hello = command(pipe.value);
        if (hello.size() == 8 && hello[0] == 'H' && enrolledClient(pipe.value, owner))
            LockConnection(pipe.value, owner, console).run(hello);
        DisconnectNamedPipe(pipe.value);
    }
}
}
