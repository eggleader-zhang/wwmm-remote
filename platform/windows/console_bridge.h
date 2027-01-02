#pragma once
#include "desktop_input.h"
#include "native_desktop.h"
#include "virtual_display.h"
#include <QElapsedTimer>
#include <QtEndian>
#include <QLocalSocket>

namespace wwmm {
inline constexpr int consoleFrameLimit = 8 * 1024 * 1024;
inline QByteArray consolePacket(char op, const QByteArray &data = {})
{
    QByteArray result(5, op);
    qToBigEndian(quint32(data.size() + 1), result.data());
    return result + data;
}

class ConsoleBridge final : public QObject {
  public:
    ConsoleBridge(DesktopOS source, bool control, VirtualDisplayMode mode, QSize requested,
                  std::function<void()> changed);
    ~ConsoleBridge() override;
    void poll();
    QSize size() const { return size_; }
    bool needsVirtualDisplay() const { return needsVirtual_; }
    QString error() const { return error_; }
    void input(const InputEvent &event);
    std::unique_ptr<DesktopCapture> capture(EncodedFrame frame, VideoQuality quality, VideoCodec codec, VideoChroma chroma,
                                            int initialBitrate = 0);
    void send(char op, QByteArray payload = {});
  private:
    friend struct DesktopTransportTest;
    ConsoleBridge(DesktopOS source, bool control, VirtualDisplayMode mode, QSize requested,
                  std::function<void()> changed, QString endpoint, std::function<bool(qintptr, QString *)> verify);
    void receive();
    void sendSetup();
    void setBitrate(int rate);
    QLocalSocket socket_;
    QString endpoint_;
    QElapsedTimer started_;
    QByteArray hello_, buffer_, setup_;
    QSize size_;
    QString error_, lastDiag_;
    std::function<void()> changed_;
    std::function<bool(qintptr, QString *)> verify_;
    EncodedFrame frame_;
    bool connected_ = false, needsVirtual_ = false, supportsBitrate_ = false;
    int bitrate_ = 0;
    quint32 generation_ = 0;
};
}
