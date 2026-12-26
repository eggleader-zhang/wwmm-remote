#pragma once
#include "desktop_display.h"
#include "video_packets.h"
#include "video_viewport.h"
#include <QByteArray>
#include <QString>
#include <chrono>
#include <functional>
#include <memory>

namespace wwmm
{
struct VideoCodecCapabilities {
    bool hevcEncode = false;
    bool hevcDecode = false;
    bool hevc444Encode = false;
    bool hevc444Decode = false;
};
VideoCodecCapabilities localVideoCapabilities();

inline QByteArray hevc420ProbeFrame()
{
    // 含 VPS、SPS 和 PPS 的 256×192 HEVC Main 4:2:0 8 位 IDR，由 x265 编码。
    return QByteArray::fromHex(
        "0000000140010c01ffff01600000030090000003000003003cba0240"
        "0000000142010101600000030090000003000003003ca008080c165ba924caf0168080000003008000000f04"
        "000000014401c172b42240"
        "000000012801af78ebaefbfe7557cac1714316f5c2406f034465000003000003016f");
}

inline QByteArray hevc444ProbeFrame()
{
    // 独立的 128×96 Main 4:4:4 IDR，使解码能力探测无需本机编码器。
    return QByteArray::fromHex(
        "0000000140010c01ffff0408000003009e0800000300001eba0240"
        "000000014201010408000003009e0800000300001e9002040c2cb7494985e02d010000030001000003001e08"
        "000000014401c07318300890"
        "000000012801ac218024cbffaf27d86b3de70f50c6236cad60");
}

inline qint64 videoClockUs()
{
    using namespace std::chrono;
    return duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count();
}
inline quint32 rtpTime(qint64 microseconds)
{
    return quint32(microseconds * 9 / 100);
}
using EncodedFrame = std::function<void(QByteArray, quint32, bool)>;
using MediaError = std::function<void(QString)>;
using PresentedFrame = std::function<void(quint32)>;
class DesktopCapture
{
public:
    virtual ~DesktopCapture() = default;
    virtual void refresh() = 0;

    virtual void inputActivity() {}
    virtual void setBitrate(int bitsPerSecond) = 0;
};
class DesktopPlayer
{
public:
    virtual ~DesktopPlayer() = default;
    virtual void push(const QByteArray &annexB, quint32 timestamp) = 0;
    virtual void setViewport(VideoViewport viewport) = 0;
    // 窗口最小化、隐藏或被系统遮挡时，播放器可以正常解码并跳过上屏。
    virtual bool presentationOccluded() const { return false; }
    virtual bool setVideoFormat(VideoCodec, VideoChroma) { return false; }
    // 返回值表示当前显示表面能否继续用于新帧率。
    virtual bool setFrameRate(int) { return true; }
};

std::unique_ptr<DesktopCapture> captureDesktop(EncodedFrame output, MediaError failure, quint64 display = 0,
                                               VideoQuality quality = VideoQuality::FullHD, bool showCursor = true,
                                               std::function<void()> cursorUnavailable = {}, int fps = videoFps,
                                               std::function<void(int, QString)> frameRateFallback = {},
                                               VideoCodec codec = VideoCodec::H264, VideoChroma chroma = VideoChroma::YUV420,
                                               int initialBitrate = 0);
std::unique_ptr<DesktopPlayer> playDesktop(quintptr nativeView, PresentedFrame presented, MediaError failure,
                                          VideoCodec codec = VideoCodec::H264, VideoChroma chroma = VideoChroma::YUV420);
} // namespace wwmm
