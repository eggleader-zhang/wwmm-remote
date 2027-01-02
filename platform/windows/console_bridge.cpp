#include "console_bridge.h"
#include "console_session.h"
#include <QPointer>
#include <QtEndian>

namespace wwmm {
namespace {
constexpr qint64 consoleConnectTimeoutMs = 9000;

bool isTransientConsoleVerifyFailure(const QString &detail)
{
    // 仅放行内核管道关闭、句柄失效与工作进程退出产生的瞬态错误，保留 owner:5 等真实权限拒绝。
    return detail == QStringLiteral("pipe:invalid") || detail == QStringLiteral("pipe:6") ||
           detail == QStringLiteral("pipe:109") || detail == QStringLiteral("pipe:232") ||
           detail == QStringLiteral("pipe:233") || detail == QStringLiteral("owner:6") ||
           detail == QStringLiteral("owner:109") || detail == QStringLiteral("owner:232") ||
           detail == QStringLiteral("owner:233") || detail == QStringLiteral("open:87") ||
           detail == QStringLiteral("image:6") || detail == QStringLiteral("image:31") ||
           detail == QStringLiteral("image:299");
}
}

ConsoleBridge::ConsoleBridge(DesktopOS source, bool control, VirtualDisplayMode mode, QSize requested,
                             std::function<void()> changed)
    : ConsoleBridge(source, control, mode, requested, std::move(changed), consolePipeName, authenticConsoleWorker) {}

ConsoleBridge::ConsoleBridge(DesktopOS source, bool control, VirtualDisplayMode mode, QSize requested,
                             std::function<void()> changed, QString endpoint, std::function<bool(qintptr, QString *)> verify)
    : endpoint_(std::move(endpoint)), changed_(std::move(changed)), verify_(std::move(verify))
{
    hello_.resize(7);
    hello_[0] = char(source);
    hello_[1] = char(control);
    hello_[2] = char(mode);
    qToBigEndian(quint16(requested.width()), hello_.data() + 3);
    qToBigEndian(quint16(requested.height()), hello_.data() + 5);
    socket_.setReadBufferSize(2 * consoleFrameLimit);
    connect(&socket_, &QLocalSocket::connected, this, [this] {
        QString detail;
        if (!verify_(socket_.socketDescriptor(), &detail)) {
#ifdef Q_OS_WIN
            // 系统已解锁回普通桌面时不再记录真实锁屏管道的校验错误，交由上层销毁锁屏桥接并恢复普通采集。
            if (endpoint_ == consolePipeName && currentHostDesktop() == HostDesktop::User) {
                socket_.abort();
                if (changed_) changed_();
                return;
            }
#endif
            if (isTransientConsoleVerifyFailure(detail) && started_.elapsed() <= consoleConnectTimeoutMs) {
                lastDiag_ = detail;
                socket_.abort();
                return;
            }
            error_ = detail.isEmpty() ? tr("Windows 会话服务身份校验失败。")
                                      : tr("Windows 会话服务身份校验失败（%1）。").arg(detail);
            socket_.abort();
            if (changed_) changed_();
            return;
        }
        connected_ = true;
        send('H', hello_);
    });
    connect(&socket_, &QLocalSocket::errorOccurred, this, [this](QLocalSocket::LocalSocketError err) {
        switch (err) {
        case QLocalSocket::ServerNotFoundError:
            lastDiag_ = QStringLiteral("pipe:not_found");
            break;
        case QLocalSocket::SocketAccessError:
            lastDiag_ = QStringLiteral("pipe:denied");
            break;
        case QLocalSocket::PeerClosedError:
            lastDiag_ = QStringLiteral("pipe:closed");
            break;
        default:
            lastDiag_ = QStringLiteral("pipe:err_%1").arg(int(err));
            break;
        }
    });
    connect(&socket_, &QLocalSocket::readyRead, this, &ConsoleBridge::receive);
    connect(&socket_, &QLocalSocket::disconnected, this, [this] {
        if (size_.isValid()) started_.restart();
        needsVirtual_ = false;
        connected_ = false;
        supportsBitrate_ = false;
        size_ = {};
        buffer_.clear();
    });
    started_.start();
}

ConsoleBridge::~ConsoleBridge()
{
    // QLocalSocket can emit disconnected synchronously while releasing a Windows pipe.
    socket_.disconnect(this);
    socket_.abort();
}

void ConsoleBridge::poll()
{
    if (!error_.isEmpty()) return;
    if (!size_.isValid() && started_.elapsed() > consoleConnectTimeoutMs) {
        error_ = lastDiag_.isEmpty()
            ? tr("无法接入运行 WWMM 的 Windows 会话。请检查被控端的 WWMM Remote Host 服务及当前登录的用户。")
            : tr("无法接入运行 WWMM 的 Windows 会话（%1）。请检查被控端的 WWMM Remote Host 服务及当前登录的用户。")
                  .arg(lastDiag_);
        return;
    }
    if (socket_.state() == QLocalSocket::UnconnectedState)
        socket_.connectToServer(endpoint_);
}

void ConsoleBridge::send(char op, QByteArray payload)
{
    if (!connected_) return;
    const auto packet = consolePacket(op, payload);
    if (socket_.bytesToWrite() >= 65536 || socket_.write(packet) != packet.size()) {
        error_ = tr("Windows 会话服务的本机连接已中断。");
        socket_.abort();
    }
}

void ConsoleBridge::input(const InputEvent &event)
{
    if (size_.isValid() && frame_)
        send('I', packInput(event));
}

void ConsoleBridge::receive()
{
    buffer_ += socket_.readAll();
    while (buffer_.size() >= 4) {
        const auto n = qFromBigEndian<quint32>(buffer_.constData());
        if (!n || n > consoleFrameLimit) {
            error_ = tr("Windows 会话服务返回了无效数据。");
            return socket_.abort();
        }
        if (buffer_.size() < n + 4) return;
        const auto data = buffer_.mid(4, n);
        buffer_.remove(0, n + 4);
        if (data == "B") {
            supportsBitrate_ = true;
        } else if (data == "V") {
            needsVirtual_ = true;
            if (changed_) changed_();
        } else if (data[0] == 'D' && n == 5) {
            needsVirtual_ = false;
            lastDiag_.clear();
            size_ = QSize(qFromBigEndian<quint16>(data.constData() + 1), qFromBigEndian<quint16>(data.constData() + 3));
            if (!setup_.isEmpty()) sendSetup();
            if (changed_) changed_();
        } else if (data[0] == 'F' && n > 10 && frame_ &&
                   qFromBigEndian<quint32>(data.constData() + 1) == generation_) {
            frame_(data.mid(10), qFromBigEndian<quint32>(data.constData() + 5), data[9] != 0);
        } else if (data[0] == 'E') {
            const auto reason = QString::fromUtf8(data.mid(1, 512));
            if (reason != error_) {
                error_ = reason;
                if (changed_) changed_();
            }
        }
    }
}

void ConsoleBridge::sendSetup()
{
    // 老版锁屏进程只接受固定长度的启动帧。收到能力通告后才附加当前的编码目标。
    auto payload = setup_;
    if (supportsBitrate_ && bitrate_ > 0) {
        payload.resize(11);
        qToBigEndian(quint32(bitrate_), payload.data() + 7);
    }
    send('C', payload);
}

void ConsoleBridge::setBitrate(int rate)
{
    bitrate_ = rate;
    if (supportsBitrate_ && size_.isValid()) {
        QByteArray payload(4, '\0');
        qToBigEndian(quint32(rate), payload.data());
        send('B', payload);
    }
}

std::unique_ptr<DesktopCapture> ConsoleBridge::capture(EncodedFrame frame, VideoQuality quality, VideoCodec codec,
                                                       VideoChroma chroma, int initialBitrate)
{
    class Capture final : public DesktopCapture {
      public:
        explicit Capture(ConsoleBridge *bridge) : bridge_(bridge) {}
        void refresh() override { if (bridge_) bridge_->send('R'); }
        void setBitrate(int rate) override { if (bridge_) bridge_->setBitrate(rate); }
      private:
        QPointer<ConsoleBridge> bridge_;
    };
    frame_ = std::move(frame);
    bitrate_ = initialBitrate;
    QByteArray setup(7, '\0');
    qToBigEndian(++generation_, setup.data());
    setup[4] = char(quality);
    setup[5] = char(codec);
    setup[6] = char(chroma);
    setup_ = setup;
    if (size_.isValid()) sendSetup();
    return std::make_unique<Capture>(this);
}
}
