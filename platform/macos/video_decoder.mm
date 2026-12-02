#import <Foundation/Foundation.h>
#include "video_decoder.h"
#include "video_packets.h"
#include <QtEndian>
#include <atomic>
#include <cstring>

namespace wwmm
{
MacVideoDecoder::MacVideoDecoder(Output output, MediaError failure, VideoCodec codec, VideoChroma chroma)
    : output_(std::move(output)), failure_(std::move(failure)), codec_(codec), chroma_(chroma)
{
}
MacVideoDecoder::~MacVideoDecoder()
{
    reset();
}
void MacVideoDecoder::reset()
{
    if (decoder_) {
        VTDecompressionSessionWaitForAsynchronousFrames(decoder_);
        VTDecompressionSessionInvalidate(decoder_);
        CFRelease(decoder_);
        decoder_ = nullptr;
    }
    if (format_) {
        CFRelease(format_);
        format_ = nullptr;
    }
}
bool MacVideoDecoder::format(const QByteArray &vps, const QByteArray &sps, const QByteArray &pps)
{
    if (codec_ != VideoCodec::HEVC && chroma_ == VideoChroma::YUV444) {
        failure_(QStringLiteral("全色度解码需要 HEVC。"));
        return false;
    }
    if (decoder_ && vps == vps_ && sps == sps_ && pps == pps_)
        return true;
    reset();
    vps_ = vps;
    sps_ = sps;
    pps_ = pps;
    const uint8_t *params[] = {reinterpret_cast<const uint8_t *>(vps.constData()),
                               reinterpret_cast<const uint8_t *>(sps.constData()),
                               reinterpret_cast<const uint8_t *>(pps.constData())};
    size_t sizes[] = {size_t(vps.size()), size_t(sps.size()), size_t(pps.size())};
    auto status = codec_ == VideoCodec::HEVC
        ? CMVideoFormatDescriptionCreateFromHEVCParameterSets(nullptr, 3, params, sizes, 4, nullptr, &format_)
        : CMVideoFormatDescriptionCreateFromH264ParameterSets(nullptr, 2, params + 1, sizes + 1, 4, &format_);
    if (!status) {
        NSDictionary *spec = @{
            (__bridge NSString *)kVTVideoDecoderSpecification_RequireHardwareAcceleratedVideoDecoder : @YES
        };
        auto create = [&](OSType pixel) {
            NSDictionary *attrs = @{
                (__bridge NSString *)kCVPixelBufferPixelFormatTypeKey : @(pixel),
                (__bridge NSString *)kCVPixelBufferMetalCompatibilityKey : @YES,
                (__bridge NSString *)kCVPixelBufferIOSurfacePropertiesKey : @{}
            };
            return VTDecompressionSessionCreate(nullptr, format_, (__bridge CFDictionaryRef)spec,
                                                (__bridge CFDictionaryRef)attrs, nullptr, &decoder_);
        };
        if (chroma_ == VideoChroma::YUV444) {
            status = create(kCVPixelFormatType_444YpCbCr8BiPlanarVideoRange);
            if (status)
                status = create(kCVPixelFormatType_32BGRA);
        } else
            status = create(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange);
    }
    if (status) {
        reset();
        failure_(QStringLiteral("无法启动 VideoToolbox 硬件解码（%1）。").arg(status));
        return false;
    }
    VTSessionSetProperty(decoder_, kVTDecompressionPropertyKey_RealTime, kCFBooleanTrue);
    return true;
}
void MacVideoDecoder::push(const QByteArray &annexB, quint32 stamp)
{
    if (annexB.isEmpty() || annexB.size() > maxAccessUnit)
        return;
    const bool hevc = codec_ == VideoCodec::HEVC;
    QByteArray vps, sps, pps;
    auto units = nalUnits(annexB);
    size_t sampleSize = 0;
    for (auto &unit : units) {
        if (hevc && unit.size() < 2)
            return;
        const auto type = hevc ? (quint8(unit[0]) >> 1) & 63 : quint8(unit[0]) & 31;
        if (hevc && type == 32)
            vps = unit.toByteArray();
        else if (type == (hevc ? 33 : 7))
            sps = unit.toByteArray();
        else if (type == (hevc ? 34 : 8))
            pps = unit.toByteArray();
        else {
            sampleSize += sizeof(quint32) + size_t(unit.size());
            continue;
        }
        // Parameter sets go in the format description, outside the sample payload.
        unit = {};
    }
    if (!sps.isEmpty() && (pps.isEmpty() || (hevc && vps.isEmpty()) || !format(vps, sps, pps)))
        return;
    if (!decoder_ || !sampleSize)
        return;
    CMBlockBufferRef block = nullptr;
    CMSampleBufferRef sample = nullptr;
    auto status = CMBlockBufferCreateWithMemoryBlock(nullptr, nullptr, sampleSize, nullptr, nullptr, 0,
                                                     sampleSize, kCMBlockBufferAssureMemoryNowFlag, &block);
    char *destination = nullptr;
    if (!status)
        status = CMBlockBufferGetDataPointer(block, 0, nullptr, nullptr, &destination);
    CMSampleTimingInfo timing{kCMTimeInvalid, CMTimeMake(stamp, 90000), kCMTimeInvalid};
    if (!status) {
        for (auto unit : units) {
            if (unit.isEmpty())
                continue;
            qToBigEndian<quint32>(quint32(unit.size()), destination);
            destination += sizeof(quint32);
            std::memcpy(destination, unit.data(), size_t(unit.size()));
            destination += unit.size();
        }
        status = CMSampleBufferCreateReady(nullptr, block, format_, 1, 1, &timing, 1, &sampleSize, &sample);
    }
    if (!status) {
        status = VTDecompressionSessionDecodeFrameWithOutputHandler(
            decoder_, sample,
            kVTDecodeFrame_EnableAsynchronousDecompression | kVTDecodeFrame_1xRealTimePlayback, nullptr,
            ^(OSStatus result, VTDecodeInfoFlags flags, CVImageBufferRef image, CMTime, CMTime) {
              if (result)
                  failure_(QStringLiteral("桌面视频解码中断（%1）。").arg(result));
              else if (image && !(flags & kVTDecodeInfo_FrameDropped)) {
                  const auto pixel = CVPixelBufferGetPixelFormatType(image);
                  if (chroma_ == VideoChroma::YUV444 && pixel != kCVPixelFormatType_444YpCbCr8BiPlanarVideoRange &&
                      pixel != kCVPixelFormatType_32BGRA)
                      failure_(QStringLiteral("硬件解码器未输出协商的全色度画面。"));
                  else
                      output_(image, stamp);
              }
            });
    }
    if (sample)
        CFRelease(sample);
    if (block)
        CFRelease(block);
    if (status)
        failure_(QStringLiteral("桌面视频数据无法解码（%1）。").arg(status));
}

bool MacVideoDecoder::supportsHevc444()
{
    std::atomic_bool decoded{false};
    {
        MacVideoDecoder probe([&](CVPixelBufferRef image, quint32) {
            const auto pixel = CVPixelBufferGetPixelFormatType(image);
            decoded = pixel == kCVPixelFormatType_444YpCbCr8BiPlanarVideoRange || pixel == kCVPixelFormatType_32BGRA;
        }, [](QString) {}, VideoCodec::HEVC, VideoChroma::YUV444);
        probe.push(hevc444ProbeFrame(), 0);
    }
    return decoded.load();
}
} // namespace wwmm
