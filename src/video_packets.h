#pragma once
#include <QByteArray>
#include <QList>
#include <QSize>
#include <optional>

namespace wwmm
{
constexpr int videoFps = 60;
constexpr int videoBitrate = 20000000;
// 0–2 retain their 1.3 wire values. 720p is available to negotiated adaptive sessions.
enum class VideoQuality : qint8 { HD = -1, FullHD, QHD, UHD };
enum class VideoCodec : quint8 { H264 = 0, HEVC = 1 };
enum class VideoChroma : quint8 { YUV420 = 0, YUV444 = 1 };

class AdaptiveResolution {
public:
    VideoQuality observe(VideoQuality current, VideoQuality limit, qint64 nowMs,
                         int loss256, int jitterMs, bool queued);
private:
    qint64 last_ = -1, since_ = 0;
    int direction_ = 0;
};
constexpr int maxAccessUnit = 4 * 1024 * 1024;
constexpr int maxFragments = 4096;
constexpr quint32 videoSsrc = 0x57564d33, viewerSsrc = 0x57565233;

bool validFrameRate(int fps);
// 码率上限手动档位：0 表示自动（沿用画质/帧率查表），其余仅允许 4/8/15/30 Mbps。
bool validBitrateLimitMbps(int mbps);
// 计算编码码率上限：自动档或非法档位完全保持原有查表结果，手动合法档位直接以 Mbps 换算 bps。
int effectiveBitrateCeiling(VideoQuality quality, int fps, VideoCodec codec, VideoChroma chroma,
                            int manualLimitMbps);
int qualityBitrate(VideoQuality quality, int fps = videoFps, VideoCodec codec = VideoCodec::H264,
                   VideoChroma chroma = VideoChroma::YUV420);
QSize desktopSize(QSize source, VideoQuality quality = VideoQuality::FullHD);
QList<QByteArrayView> nalUnits(const QByteArray &annexB);
bool appendLengthPrefixedNals(QByteArray &annexB, QByteArrayView sample, int lengthSize);
QByteArray videoParameterSets(QByteArrayView configuration, VideoCodec codec, int &lengthSize);
QList<QByteArrayView> h264Units(const QByteArray &annexB);
QSize videoPictureSize(const QByteArray &annexB, VideoCodec codec);
QSize h264PictureSize(const QByteArray &annexB);
bool validAccessUnit(const QByteArray &annexB, bool &keyframe, VideoCodec codec = VideoCodec::H264,
                     std::optional<VideoChroma> expectedChroma = {});
QList<QByteArray> packetizeVideo(const QByteArray &annexB, bool keyframe, quint16 &sequence,
                                 quint32 timestamp, quint8 trailerBytes = 0, VideoCodec codec = VideoCodec::H264);
inline QList<QByteArray> packetizeVideo(const QByteArray &annexB, bool keyframe, quint16 &sequence,
                                        quint32 timestamp, VideoCodec codec)
{
    return packetizeVideo(annexB, keyframe, sequence, timestamp, 0, codec);
}
QByteArray assembleVideo(const QList<QByteArray> &payloads, VideoCodec codec = VideoCodec::H264);
} // namespace wwmm
