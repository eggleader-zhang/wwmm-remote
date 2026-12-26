#pragma once
#include "lan_address.h"
#include "audio_stream.h"
#include "video_packets.h"
#include <QMetaType>
#include <QObject>
#include <memory>
#include <optional>

namespace wwmm
{
struct VideoReceptionStats {
    qint64 mediaBytesPerSecond = 0;
    qint64 videoBitsPerSecond = 0;
    std::optional<double> jitterMs, lossPercent;
};

class VideoLink : public QObject
{
    Q_OBJECT
public:
    explicit VideoLink(bool sender, QObject *parent = nullptr);
    ~VideoLink() override;
    quint16 bind(const LanAddress &link, NetworkScope scope = NetworkScope::DirectLinkOnly);
    bool connectPeer(const Endpoint &peer, const QByteArray &keys, const QByteArray &audioKey = {});
    void useSessionTransport();
    void receiveMedia(QByteArray wire);
    void setQuality(VideoQuality quality, bool keepEstimate = false, int fps = videoFps,
                    VideoCodec codec = VideoCodec::H264, VideoChroma chroma = VideoChroma::YUV420,
                    int manualBitrateMbps = 0);
    void setAudio(std::shared_ptr<AudioStream> stream);
    void submit(const QByteArray &annexB, quint32 timestamp, VideoCodec codec = VideoCodec::H264);
    void requestKeyframe();
    void sendPointer(const QByteArray &input);
signals:
    void mediaToSend(const QByteArray &wire);
    void pointerReceived(const QByteArray &input);
    void frameReady(const QByteArray &annexB, quint32 timestamp, wwmm::VideoCodec codec);
    void keyframeNeeded();
    void bitrateChanged(int bitsPerSecond);
    void receptionSample(qint64 nowMs, int loss256, int jitterMs, bool queued);
    void receptionStats(const wwmm::VideoReceptionStats &stats);
    void failed(const QString &reason, quint32 timestamp);
    void transportLost(const QString &reason);

private:
  friend struct DesktopTransportTest;
  VideoLink(bool sender, QObject *parent, quint16 initialSequence);
  virtual quint16 openSocket(const LanAddress &link, NetworkScope scope);
  virtual bool writeDatagram(const QByteArray &wire, const Endpoint &peer);
  virtual qint64 nowMs() const;
  void receiveFrom(char *wire, int wireSize, const Endpoint &source);
  bool receiveDatagram(char *wire, int wireSize);
  struct BufferUsage {
      size_t pending, history;
      qsizetype frames, fragments, bytes;
  };
  BufferUsage bufferUsage() const;
  void pumpAudio();
  void receive();
  void tick();
  bool onRtp(QByteArrayView data, int wireSize);
  void reportReception(quint16 seq, quint32 stamp);
  void sampleReception();
  bool onFeedback(QByteArrayView data);
  void deliver();
  void sendFeedback(bool pli, quint16 seq = 0, quint16 mask = 0);
  struct Impl;
  std::unique_ptr<Impl> p_;
};
} // namespace wwmm

Q_DECLARE_METATYPE(wwmm::VideoReceptionStats)
