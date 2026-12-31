import CoreMedia
import CoreVideo
import Foundation
import VideoToolbox

/// 基于 VideoToolbox 的低延迟 H.264 / HEVC 硬件解码器。
/// - 支持会话代数隔离（防止旧异步回调串帧）；
/// - 切后台/解码器失效（kVTInvalidSessionErr）时自动重建并上报错误回调触发关键帧请求或编码降级；
/// - 仅在成功重建会话后提交新参数集（SPS/PPS/VPS）。
final class VideoDecoder {
    typealias FrameHandler = (CVPixelBuffer, Int, Int, UInt32, Bool) -> Void
    typealias ErrorHandler = (VideoCodec, Bool) -> Void

    private let lock = NSLock()
    private var codec: VideoCodec
    private var formatDescription: CMVideoFormatDescription?
    private var session: VTDecompressionSession?
    private var sessionGeneration: UInt64 = 0
    private var sps: Data?
    private var pps: Data?
    private var vps: Data?
    private var needsKeyframe = true
    private var closed = false
    private var consecutiveFailures = 0
    private let onFrame: FrameHandler
    private let onError: ErrorHandler?

    init(
        codec: VideoCodec,
        onError: ErrorHandler? = nil,
        onFrame: @escaping FrameHandler
    ) {
        self.codec = codec
        self.onError = onError
        self.onFrame = onFrame
    }

    deinit { close() }

    /// 探测当前设备是否支持 HEVC 硬件解码。
    static func supportsHevcDecoding() -> Bool {
        VTIsHardwareDecodeSupported(kCMVideoCodecType_HEVC)
    }

    func switchCodec(_ next: VideoCodec) {
        var oldSession: VTDecompressionSession?
        lock.lock()
        guard codec != next else {
            lock.unlock()
            return
        }
        codec = next
        consecutiveFailures = 0
        oldSession = detachSessionLocked()
        lock.unlock()
        invalidateOutsideLock(oldSession)
    }

    func reset() {
        var oldSession: VTDecompressionSession?
        lock.lock()
        consecutiveFailures = 0
        oldSession = detachSessionLocked()
        lock.unlock()
        invalidateOutsideLock(oldSession)
    }

    func close() {
        var oldSession: VTDecompressionSession?
        lock.lock()
        closed = true
        oldSession = detachSessionLocked()
        lock.unlock()
        invalidateOutsideLock(oldSession)
    }

    /// 解码一帧 Annex-B 访问单元；返回是否成功送入解码器。
    @discardableResult
    func decode(_ frame: AssembledVideoFrame) -> Bool {
        var sessionsToInvalidate: [VTDecompressionSession] = []
        var notifyError: (VideoCodec, Bool)?

        lock.lock()
        guard !closed else {
            lock.unlock()
            return false
        }
        if frame.codec != codec {
            codec = frame.codec
            consecutiveFailures = 0
            if let old = detachSessionLocked() {
                sessionsToInvalidate.append(old)
            }
        }

        // 重置或刚失效后丢弃首个关键帧之前的 P 帧，避免花屏或反复报解码错误。
        if needsKeyframe && !frame.keyframe {
            lock.unlock()
            invalidateSessionsOutsideLock(sessionsToInvalidate)
            return false
        }

        let nals = AnnexB.split(frame.annexB)
        guard !nals.isEmpty else {
            lock.unlock()
            invalidateSessionsOutsideLock(sessionsToInvalidate)
            return false
        }

        var nextVps = vps
        var nextSps = sps
        var nextPps = pps
        var sampleData = Data()
        sampleData.reserveCapacity(frame.annexB.count)
        var paramsChanged = false

        for nal in nals {
            guard !nal.isEmpty else { continue }
            if codec == .h264 {
                let type = nal[nal.startIndex] & 0x1F
                if type == 7 {
                    if nextSps != nal { nextSps = nal; paramsChanged = true }
                    continue
                } else if type == 8 {
                    if nextPps != nal { nextPps = nal; paramsChanged = true }
                    continue
                } else if type == 9 {
                    continue
                }
            } else {
                guard nal.count >= 2 else { continue }
                let type = (nal[nal.startIndex] >> 1) & 0x3F
                if type == 32 {
                    if nextVps != nal { nextVps = nal; paramsChanged = true }
                    continue
                } else if type == 33 {
                    if nextSps != nal { nextSps = nal; paramsChanged = true }
                    continue
                } else if type == 34 {
                    if nextPps != nal { nextPps = nal; paramsChanged = true }
                    continue
                } else if type == 35 {
                    continue
                }
            }
            // VideoToolbox 要求 4 字节大端长度前缀（AVCC / HVCC）。
            sampleData.append(u32BE(UInt32(nal.count)))
            sampleData.append(nal)
        }

        if paramsChanged || session == nil {
            let (ok, replaced) = rebuildSessionLocked(vps: nextVps, sps: nextSps, pps: nextPps)
            if let replaced = replaced {
                sessionsToInvalidate.append(replaced)
            }
            if !ok {
                let activeCodec = codec
                consecutiveFailures += 1
                needsKeyframe = true
                let fatalFallback = (activeCodec == .hevc && consecutiveFailures >= 3)
                notifyError = (activeCodec, fatalFallback)
                lock.unlock()
                invalidateSessionsOutsideLock(sessionsToInvalidate)
                if let err = notifyError { onError?(err.0, err.1) }
                return false
            }
            // 仅在会话重建成功后才正式提交新的参数集。
            vps = nextVps
            sps = nextSps
            pps = nextPps
        }

        guard !sampleData.isEmpty,
              let fmt = formatDescription,
              let vt = session else {
            lock.unlock()
            invalidateSessionsOutsideLock(sessionsToInvalidate)
            return true
        }
        let gen = sessionGeneration
        let activeCodec = codec
        let frameTs = frame.timestamp
        let isKey = frame.keyframe
        lock.unlock()
        // 统一在解锁后销毁所有旧会话，彻底避免 AB-BA 死锁。
        invalidateSessionsOutsideLock(sessionsToInvalidate)

        var blockBuffer: CMBlockBuffer?
        let copyStatus = sampleData.withUnsafeBytes { rawBuf -> OSStatus in
            guard let base = rawBuf.baseAddress else { return kCMBlockBufferBadPointerParameterErr }
            let st = CMBlockBufferCreateWithMemoryBlock(
                allocator: kCFAllocatorDefault,
                memoryBlock: nil,
                blockLength: sampleData.count,
                blockAllocator: kCFAllocatorDefault,
                customBlockSource: nil,
                offsetToData: 0,
                dataLength: sampleData.count,
                flags: 0,
                blockBufferOut: &blockBuffer
            )
            guard st == kCMBlockBufferNoErr, let bb = blockBuffer else { return st }
            return CMBlockBufferReplaceDataBytes(
                with: base,
                blockBuffer: bb,
                offsetIntoDestination: 0,
                dataLength: sampleData.count
            )
        }
        guard copyStatus == kCMBlockBufferNoErr, let bb = blockBuffer else { return false }

        var sampleBuffer: CMSampleBuffer?
        var timing = CMSampleTimingInfo(
            duration: .invalid,
            presentationTimeStamp: CMTime(value: CMTimeValue(frameTs), timescale: 90000),
            decodeTimeStamp: .invalid
        )
        var size = sampleData.count
        let sbStatus = CMSampleBufferCreateReady(
            allocator: kCFAllocatorDefault,
            dataBuffer: bb,
            formatDescription: fmt,
            sampleCount: 1,
            sampleTimingEntryCount: 1,
            sampleTimingArray: &timing,
            sampleSizeEntryCount: 1,
            sampleSizeArray: &size,
            sampleBufferOut: &sampleBuffer
        )
        guard sbStatus == noErr, let sb = sampleBuffer else { return false }

        var infoFlags = VTDecodeInfoFlags()
        let flags: VTDecodeFrameFlags = [._EnableAsynchronousDecompression, ._1xRealTimePlayback]
        let decodeStatus = VTDecompressionSessionDecodeFrame(
            vt,
            sampleBuffer: sb,
            flags: flags,
            infoFlagsOut: &infoFlags
        ) { [weak self] status, outFlags, imageBuffer, _, _ in
            guard let self = self else { return }
            if outFlags.contains(.frameDropped) { return }
            self.lock.lock()
            let valid = (!self.closed && self.sessionGeneration == gen)
            if status != noErr && valid {
                self.consecutiveFailures += 1
                self.needsKeyframe = true
                let fatalFallback = (activeCodec == .hevc && self.consecutiveFailures >= 3)
                let old = self.detachSessionLocked(keepParams: false)
                self.lock.unlock()
                // 绝不在 VT 异步完成回调线程内同步 WaitForAsynchronousFrames，防止自死锁。
                if let old = old {
                    DispatchQueue.global(qos: .utility).async {
                        VTDecompressionSessionWaitForAsynchronousFrames(old)
                        VTDecompressionSessionInvalidate(old)
                    }
                }
                self.onError?(activeCodec, fatalFallback)
                return
            }
            if valid && status == noErr {
                self.consecutiveFailures = 0
                self.needsKeyframe = false
            }
            self.lock.unlock()
            guard valid, status == noErr, let pixelBuffer = imageBuffer else { return }
            let width = CVPixelBufferGetWidth(pixelBuffer)
            let height = CVPixelBufferGetHeight(pixelBuffer)
            self.onFrame(pixelBuffer, width, height, frameTs, isKey)
        }

        if decodeStatus != noErr {
            var old: VTDecompressionSession?
            var fallback = false
            lock.lock()
            if !closed && sessionGeneration == gen {
                consecutiveFailures += 1
                needsKeyframe = true
                fallback = (activeCodec == .hevc && consecutiveFailures >= 3)
                if decodeStatus == kVTInvalidSessionErr || decodeStatus == kVTVideoDecoderMalfunctionErr || fallback {
                    old = detachSessionLocked(keepParams: false)
                }
            }
            lock.unlock()
            invalidateOutsideLock(old)
            onError?(activeCodec, fallback)
            return false
        }
        return true
    }

    private func rebuildSessionLocked(vps: Data?, sps: Data?, pps: Data?) -> (Bool, VTDecompressionSession?) {
        var newFormat: CMVideoFormatDescription?
        let status: OSStatus
        if codec == .h264 {
            guard let sps = sps, let pps = pps else { return (false, nil) }
            status = sps.withUnsafeBytes { spsBuf in
                pps.withUnsafeBytes { ppsBuf in
                    guard let spsPtr = spsBuf.baseAddress?.assumingMemoryBound(to: UInt8.self),
                          let ppsPtr = ppsBuf.baseAddress?.assumingMemoryBound(to: UInt8.self) else {
                        return kCMFormatDescriptionError_InvalidParameter
                    }
                    let pointers: [UnsafePointer<UInt8>] = [spsPtr, ppsPtr]
                    let sizes: [Int] = [sps.count, pps.count]
                    return CMVideoFormatDescriptionCreateFromH264ParameterSets(
                        allocator: kCFAllocatorDefault,
                        parameterSetCount: 2,
                        parameterSetPointers: pointers,
                        parameterSetSizes: sizes,
                        nalUnitHeaderLength: 4,
                        formatDescriptionOut: &newFormat
                    )
                }
            }
        } else {
            guard let vps = vps, let sps = sps, let pps = pps else { return (false, nil) }
            status = vps.withUnsafeBytes { vpsBuf in
                sps.withUnsafeBytes { spsBuf in
                    pps.withUnsafeBytes { ppsBuf in
                        guard let vpsPtr = vpsBuf.baseAddress?.assumingMemoryBound(to: UInt8.self),
                              let spsPtr = spsBuf.baseAddress?.assumingMemoryBound(to: UInt8.self),
                              let ppsPtr = ppsBuf.baseAddress?.assumingMemoryBound(to: UInt8.self) else {
                            return kCMFormatDescriptionError_InvalidParameter
                        }
                        let pointers: [UnsafePointer<UInt8>] = [vpsPtr, spsPtr, ppsPtr]
                        let sizes: [Int] = [vps.count, sps.count, pps.count]
                        return CMVideoFormatDescriptionCreateFromHEVCParameterSets(
                            allocator: kCFAllocatorDefault,
                            parameterSetCount: 3,
                            parameterSetPointers: pointers,
                            parameterSetSizes: sizes,
                            nalUnitHeaderLength: 4,
                            extensions: nil,
                            formatDescriptionOut: &newFormat
                        )
                    }
                }
            }
        }
        guard status == noErr, let fmt = newFormat else { return (false, nil) }
        let attrs: [CFString: Any] = [
            kCVPixelBufferPixelFormatTypeKey: kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
            kCVPixelBufferMetalCompatibilityKey: true,
            kCVPixelBufferIOSurfacePropertiesKey: [:] as [CFString: Any]
        ]
        var newSession: VTDecompressionSession?
        let createStatus = VTDecompressionSessionCreate(
            allocator: kCFAllocatorDefault,
            formatDescription: fmt,
            decoderSpecification: nil,
            imageBufferAttributes: attrs as CFDictionary,
            outputCallback: nil,
            decompressionSessionOut: &newSession
        )
        guard createStatus == noErr, let vt = newSession else { return (false, nil) }
        VTSessionSetProperty(vt, key: kVTDecompressionPropertyKey_RealTime, value: kCFBooleanTrue)
        let old = session
        session = vt
        formatDescription = fmt
        sessionGeneration &+= 1
        return (true, old)
    }

    private func detachSessionLocked(keepParams: Bool = false) -> VTDecompressionSession? {
        let old = session
        session = nil
        formatDescription = nil
        sessionGeneration &+= 1
        needsKeyframe = true
        if !keepParams {
            sps = nil
            pps = nil
            vps = nil
        }
        return old
    }

    private func invalidateSessionsOutsideLock(_ sessions: [VTDecompressionSession]) {
        for old in sessions {
            VTDecompressionSessionWaitForAsynchronousFrames(old)
            VTDecompressionSessionInvalidate(old)
        }
    }

    private func invalidateOutsideLock(_ session: VTDecompressionSession?) {
        guard let old = session else { return }
        VTDecompressionSessionWaitForAsynchronousFrames(old)
        VTDecompressionSessionInvalidate(old)
    }
}
