#pragma once
#include "native_desktop.h"
#include <QSize>
#include <VideoToolbox/VideoToolbox.h>
#include <atomic>

namespace wwmm
{
class MacVideoEncoder
{
  public:
    MacVideoEncoder(EncodedFrame output, MediaError failure, VideoCodec codec = VideoCodec::H264,
                    VideoChroma chroma = VideoChroma::YUV420);
    ~MacVideoEncoder();
    bool open(QSize size, int bitrate = videoBitrate, int fps = videoFps);
    void setBitrate(int rate);
    bool encode(CVPixelBufferRef image, qint64 timeUs, bool force);

  private:
    static void encoded(void *context, void *, OSStatus, VTEncodeInfoFlags, CMSampleBufferRef);
    EncodedFrame output_;
    MediaError failure_;
    VideoCodec codec_;
    VideoChroma chroma_;
    VTCompressionSessionRef encoder_ = nullptr;
    std::atomic_int pending_{0};
    int pendingLimit_ = 2;
};
} // namespace wwmm
