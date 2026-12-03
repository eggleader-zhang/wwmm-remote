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
std::unique_ptr<InputSink> createConsoleLockInput(quint64 display, std::function<bool()> active);
std::unique_ptr<DesktopCapture> captureConsoleLock(EncodedFrame, MediaError, quint64, VideoQuality,
                                                  VideoCodec, VideoChroma, std::function<bool()>);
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

bool readBytes(HANDLE pipe, char *data, DWORD bytes)
{
    const auto deadline = GetTickCount64() + 1800;
    while (bytes) {
        DWORD available = 0;
        if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr) || GetTickCount64() >= deadline)
            return false;
        if (!available) { Sleep(10); continue; }
        DWORD got = 0;
        if (!ReadFile(pipe, data, std::min(bytes, available), &got, nullptr) || !got) return false;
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

    bool active() const { return consoleLockAvailable(owner_, console_); }
    void run(const QByteArray &hello)
    {
        HeadlessWorkspace workspace;
        if (hello.size() != 8 || hello[0] != 'H' ||
            (quint8(hello[1]) != quint8(DesktopOS::macOS) && quint8(hello[1]) != quint8(DesktopOS::windows)) ||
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
        if (!send('D', dimensions)) return;
        std::unique_ptr<InputSink> sink;
        std::unique_ptr<HostInput> keys;
        if (hello[2]) {
            sink = createConsoleLockInput(monitor.id, [this] { return active(); });
            keys = std::make_unique<HostInput>(DesktopOS(hello[1]), DesktopOS::windows, *sink);
        }
        std::unique_ptr<DesktopCapture> capture;
        while (!failed_ && active()) {
            DWORD bytes = 0;
            if (!PeekNamedPipe(pipe_, nullptr, 0, nullptr, &bytes, nullptr)) break;
            if (!bytes) { Sleep(25); continue; }
            const auto msg = command(pipe_);
            if (msg.isEmpty() || !active()) break;
            if (msg[0] == 'C' && msg.size() == 8) {
                const auto quality = VideoQuality(qint8(msg[5]));
                const auto codec = VideoCodec(msg[6]);
                const auto chroma = VideoChroma(msg[7]);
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
                    if (!send('F', meta + frame)) failed_ = true;
                }, [this](QString reason) {
                    if (active()) send('E', reason.toUtf8());
                    failed_ = true;
                }, monitor.id, quality, codec, chroma, [this] { return active(); });
            } else if (msg == "R" && capture) {
                capture->refresh();
            } else if (msg[0] == 'I' && keys) {
                if (!capture) continue;
                const auto event = readInput(msg.mid(1));
                if (!event || !active() || !keys->apply(*event)) break;
            } else {
                break;
            }
        }
    }
  private:
    bool send(char op, const QByteArray &data)
    {
        std::lock_guard guard(write_);
        const auto packet = consolePacket(op, data);
        DWORD written = 0;
        return WriteFile(pipe_, packet.constData(), DWORD(packet.size()), &written, nullptr) &&
               written == DWORD(packet.size());
    }
    HANDLE pipe_;
    DWORD owner_, console_;
    std::atomic_bool failed_{false};
    std::mutex write_;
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
    Handle pipe{CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                1, 262144, 65536, 1000, &security)};
    LocalFree(descriptor);
    if (pipe.value == INVALID_HANDLE_VALUE) { Sleep(500); return; }
    while (console == WTSGetActiveConsoleSessionId()) {
        if (!ConnectNamedPipe(pipe.value, nullptr) && GetLastError() != ERROR_PIPE_CONNECTED) break;
        DWORD owner = 0;
        const auto hello = command(pipe.value);
        if (hello.size() == 8 && hello[0] == 'H' && enrolledClient(pipe.value, owner))
            LockConnection(pipe.value, owner, console).run(hello);
        DisconnectNamedPipe(pipe.value);
    }
}
}
