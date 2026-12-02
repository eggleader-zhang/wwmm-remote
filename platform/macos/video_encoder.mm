#import <Foundation/Foundation.h>
#include "video_encoder.h"
#include "video_decoder.h"
#include "video_packets.h"

namespace wwmm
{
MacVideoEncoder::MacVideoEncoder(EncodedFrame output, MediaError failure, VideoCodec codec, VideoChroma chroma)
    : output_(std::move(output)), failure_(std::move(failure)), codec_(codec), chroma_(chroma)
{
}
MacVideoEncoder::~MacVideoEncoder()
{
    if (encoder_) {
        VTCompressionSessionCompleteFrames(encoder_, kCMTimeInvalid);
        VTCompressionSessionInvalidate(encoder_);
        CFRelease(encoder_);
    }
}

bool MacVideoEncoder::open(QSize size, int bitrate, int fps)
{
    pendingLimit_ = fps > videoFps ? 3 : 2;
    const bool hevc = codec_ == VideoCodec::HEVC;
    const bool fullChroma = chroma_ == VideoChroma::YUV444;
    if (!hevc && fullChroma) {
        failure_(QStringLiteral("全色度编码需要 HEVC。"));
        return false;
    }
    if (encoder_)
        return false;
    NSMutableDictionary *spec = [NSMutableDictionary dictionary];
    spec[(__bridge NSString *)kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder] = @YES;
    auto *lowLatencyKey = (__bridge NSString *)kVTVideoEncoderSpecification_EnableLowLatencyRateControl;
    spec[lowLatencyKey] = @YES;
    CFStringRef profile = hevc ? (fullChroma ? CFSTR("HEVC_Main444_AutoLevel") : kVTProfileLevel_HEVC_Main_AutoLevel)
                               : kVTProfileLevel_H264_Main_AutoLevel;
    NSDictionary *source = fullChroma
        ? @{(__bridge NSString *)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_32BGRA)} : nil;
    NSDictionary *properties = @{
        (__bridge NSString *)kVTCompressionPropertyKey_RealTime : @YES,
        (__bridge NSString *)kVTCompressionPropertyKey_AllowFrameReordering : @NO,
        (__bridge NSString *)kVTCompressionPropertyKey_ExpectedFrameRate : @(fps),
        (__bridge NSString *)kVTCompressionPropertyKey_AverageBitRate : @(bitrate),
        (__bridge NSString *)kVTCompressionPropertyKey_MaxKeyFrameInterval : @(fps * 10),
        (__bridge NSString *)kVTCompressionPropertyKey_ProfileLevel : (__bridge NSString *)profile,
        (__bridge NSString *)kVTCompressionPropertyKey_ColorPrimaries :
            (__bridge NSString *)kCMFormatDescriptionColorPrimaries_ITU_R_709_2,
        (__bridge NSString *)kVTCompressionPropertyKey_YCbCrMatrix :
            (__bridge NSString *)kCMFormatDescriptionYCbCrMatrix_ITU_R_709_2
    };
    const auto openSession = [&] {
        auto status = VTCompressionSessionCreate(nullptr, size.width(), size.height(),
                                                  hevc ? kCMVideoCodecType_HEVC : kCMVideoCodecType_H264,
                                                  (__bridge CFDictionaryRef)spec, (__bridge CFDictionaryRef)source,
                                                  nullptr, encoded, this, &encoder_);
        if (!status)
            status = VTSessionSetProperties(encoder_, (__bridge CFDictionaryRef)properties);
        if (!status) {
            if (hevc)
                VTSessionSetProperty(encoder_, kVTCompressionPropertyKey_MaxFrameDelayCount, (__bridge CFNumberRef) @0);
            VTSessionSetProperty(encoder_, kVTCompressionPropertyKey_ReferenceBufferCount,
                                 (__bridge CFNumberRef) @1);
            status = VTCompressionSessionPrepareToEncodeFrames(encoder_);
        }
        if (status && encoder_) {
            VTCompressionSessionInvalidate(encoder_);
            CFRelease(encoder_);
            encoder_ = nullptr;
        }
        return status;
    };
    auto status = openSession();
    if (status && hevc) {
        // 驱动可能在创建会话或配置编码格式时拒绝低延迟码控。
        [spec removeObjectForKey:lowLatencyKey];
        status = openSession();
    }
    if (status)
        failure_(QStringLiteral("无法启动 VideoToolbox 硬件编码（%1）。").arg(status));
    return !status;
}
void MacVideoEncoder::setBitrate(int rate)
{
    if (encoder_)
        VTSessionSetProperty(encoder_, kVTCompressionPropertyKey_AverageBitRate,
                             (__bridge CFNumberRef) @(rate));
}
bool MacVideoEncoder::encode(CVPixelBufferRef image, qint64 us, bool force)
{
    if (!encoder_ || pending_.load() >= pendingLimit_)
        return false;
    ++pending_;
    VTEncodeInfoFlags flags = 0;
    NSDictionary *props = force ? @{(__bridge NSString *)kVTEncodeFrameOptionKey_ForceKeyFrame : @YES} : nil;
    auto err = VTCompressionSessionEncodeFrame(encoder_, image, CMTimeMake(us, 1000000), kCMTimeInvalid,
                                               (__bridge CFDictionaryRef)props, nullptr, &flags);
    if (err) {
        --pending_;
        failure_(QStringLiteral("桌面硬件编码中断（%1）。").arg(err));
    }
    return !err;
}
void MacVideoEncoder::encoded(void *context, void *, OSStatus status, VTEncodeInfoFlags flags,
                              CMSampleBufferRef sample)
{
    auto *self = static_cast<MacVideoEncoder *>(context);
    --self->pending_;
    if (status) {
        self->failure_(QStringLiteral("视频编码失败（%1）。").arg(status));
        return;
    }
    if (flags & kVTEncodeInfo_FrameDropped)
        return;
    auto malformed = [self] { self->failure_(QStringLiteral("硬件编码器返回了无效的视频样本。")); };
    if (!sample)
        return malformed();
    @autoreleasepool {
        auto format = CMSampleBufferGetFormatDescription(sample);
        auto attrs = (__bridge NSArray *)CMSampleBufferGetSampleAttachmentsArray(sample, false);
        const bool key =
            ![[attrs.firstObject objectForKey:(__bridge NSString *)kCMSampleAttachmentKey_NotSync] boolValue];
        const uint8_t *param = nullptr;
        size_t bytes = 0, count = 0;
        int header = 0;
        const auto parameterSet = self->codec_ == VideoCodec::HEVC ? CMVideoFormatDescriptionGetHEVCParameterSetAtIndex
                                                                   : CMVideoFormatDescriptionGetH264ParameterSetAtIndex;
        if (!format || parameterSet(format, 0, &param, &bytes, &count, &header) ||
            header < 1 || header > 4 || !count || count > 16) {
            self->failure_(QStringLiteral("硬件编码器未提供可用的视频参数集。"));
            return;
        }
        constexpr char prefix[] = {0, 0, 0, 1};
        QByteArray result;
        if (key)
            for (size_t i = 0; i < count; ++i) {
                if (parameterSet(format, i, &param, &bytes, nullptr, nullptr) || !param || !bytes || bytes > 65536)
                    return malformed();
                result.append(prefix, 4).append(reinterpret_cast<const char *>(param), qsizetype(bytes));
            }
        auto block = CMSampleBufferGetDataBuffer(sample);
        if (!block)
            return malformed();
        size_t n = CMBlockBufferGetDataLength(block);
        if (!n || n > maxAccessUnit)
            return malformed();
        char *data = nullptr;
        size_t contiguous = 0;
        QByteArray storage;
        if (CMBlockBufferGetDataPointer(block, 0, &contiguous, nullptr, &data) || contiguous < n) {
            storage.resize(qsizetype(n));
            if (CMBlockBufferCopyDataBytes(block, 0, n, storage.data()))
                return malformed();
            data = storage.data();
        }
        if (!appendLengthPrefixedNals(result, QByteArrayView(data, qsizetype(n)), header))
            return malformed();
        const auto pts = CMTimeConvertScale(CMSampleBufferGetPresentationTimeStamp(sample), 1000000,
                                            kCMTimeRoundingMethod_Default);
        self->output_(std::move(result), rtpTime(pts.value), key);
    }
}

static bool probeHevcEncoder(VideoChroma chroma)
{
    const QSize size(640, 360);
    const bool full = chroma == VideoChroma::YUV444;
    const auto pixel = full ? kCVPixelFormatType_32BGRA : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
    NSDictionary *attrs = @{(__bridge NSString *)kCVPixelBufferIOSurfacePropertiesKey : @{}};
    CVPixelBufferRef image = nullptr;
    if (CVPixelBufferCreate(nullptr, size.width(), size.height(), pixel, (__bridge CFDictionaryRef)attrs, &image))
        return false;
    std::atomic_bool matches{false};
    {
        MacVideoEncoder probe([&](QByteArray data, quint32, bool) {
            bool key = false;
            matches = validAccessUnit(data, key, VideoCodec::HEVC, chroma) && key;
        }, [](QString) {}, VideoCodec::HEVC, chroma);
        if (probe.open(size, 2000000, 30))
            probe.encode(image, 0, true);
    }
    CVPixelBufferRelease(image);
    return matches.load();
}

VideoCodecCapabilities localVideoCapabilities()
{
    static const auto caps = [] {
        @autoreleasepool {
            VideoCodecCapabilities found;
            found.hevcDecode = VTIsHardwareDecodeSupported(kCMVideoCodecType_HEVC);
            if (found.hevcDecode)
                found.hevc444Decode = MacVideoDecoder::supportsHevc444();
            // 后台只编码一个样本并检查 SPS，拒绝驱动悄悄降为 4:2:0 的配置。
            found.hevcEncode = probeHevcEncoder(VideoChroma::YUV420);
            found.hevc444Encode = found.hevcEncode && probeHevcEncoder(VideoChroma::YUV444);
            return found;
        }
    }();
    return caps;
}
} // namespace wwmm
