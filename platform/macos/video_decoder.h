#pragma once
#include "native_desktop.h"
#include <VideoToolbox/VideoToolbox.h>

namespace wwmm
{
class MacVideoDecoder
{
public:
    using Output = std::function<void(CVPixelBufferRef, quint32)>;
    MacVideoDecoder(Output output, MediaError failure, VideoCodec codec = VideoCodec::H264,
                    VideoChroma chroma = VideoChroma::YUV420);
    ~MacVideoDecoder();
    void push(const QByteArray &annexB, quint32 timestamp);
    static bool supportsHevc444();

private:
    void reset();
    bool format(const QByteArray &vps, const QByteArray &sps, const QByteArray &pps);
    Output output_;
    MediaError failure_;
    VideoCodec codec_;
    VideoChroma chroma_;
    QByteArray vps_, sps_, pps_;
    VTDecompressionSessionRef decoder_ = nullptr;
    CMVideoFormatDescriptionRef format_ = nullptr;
};
} // namespace wwmm
