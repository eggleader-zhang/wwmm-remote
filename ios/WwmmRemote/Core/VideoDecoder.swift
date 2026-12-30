import CoreMedia
import CoreVideo
import Foundation
import VideoToolbox

/// 基于 VideoToolbox 的低延迟 H.264 / HEVC 硬件解码器。
final class VideoDecoder {
    typealias FrameHandler = (CVPixelBuffer, Int, Int) -> Void

    private let lock = NSLock()
    private var codec: VideoCodec
    private var formatDescription: CMVideoFormatDescription?
    private var session: VTDecompressionSession?
    private var sps: Data?
    private var pps: Data?
    private var vps: Data?
    private var closed = false
    private let onFrame: FrameHandler

    init(codec: VideoCodec, onFrame: @escaping FrameHandler) {
        self.codec = codec
        self.onFrame = onFrame
    }

    deinit { close() }

    /// 探测当前设备是否支持 HEVC 硬件解码。
    static func supportsHevcDecoding() -> Bool {
        VTIsHardwareDecodeSupported(kCMVideoCodecType_HEVC)
    }

    func switchCodec(_ next: VideoCodec) {
        lock.lock()
        guard codec != next else {
            lock.unlock()
            return
        }
        codec = next
        resetSessionLocked()
        lock.unlock()
    }

    func reset() {
        lock.lock()
        resetSessionLocked()
        lock.unlock()
    }

    func close() {
        lock.lock()
        closed = true
        resetSessionLocked()
        lock.unlock()
    }

    /// 解码一帧 Annex-B 访问单元；返回是否成功送入解码器。
    @discardableResult
    func decode(_ frame: AssembledVideoFrame) -> Bool {
        lock.lock()
        defer { lock.unlock() }
        guard !closed else { return false }
        if frame.codec != codec {
            codec = frame.codec
            resetSessionLocked()
        }

        let nals = AnnexB.split(frame.annexB)
        guard !nals.isEmpty else { return false }

        var sampleData = Data()
        var paramsChanged = false

        for nal in nals {
            guard !nal.isEmpty else { continue }
            if codec == .h264 {
                let type = nal[nal.startIndex] & 0x1F
                if type == 7 {
                    if sps != nal { sps = nal; paramsChanged = true }
                    continue
                } else if type == 8 {
                    if pps != nal { pps = nal; paramsChanged = true }
                    continue
                } else if type == 9 {
                    continue
                }
            } else {
                let type = (nal[nal.startIndex] >> 1) & 0x3F
                if type == 32 {
                    if vps != nal { vps = nal; paramsChanged = true }
                    continue
                } else if type == 33 {
                    if sps != nal { sps = nal; paramsChanged = true }
                    continue
                } else if type == 34 {
                    if pps != nal { pps = nal; paramsChanged = true }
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
            if !rebuildSessionLocked() {
                return false
            }
        }

        guard !sampleData.isEmpty,
              let fmt = formatDescription,
              let vt = session else {
            return true
        }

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
            duration: CMTime(value: 1, timescale: 60),
            presentationTimeStamp: CMTime(value: CMTimeValue(frame.timestamp), timescale: 90000),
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
        let flags: VTDecodeFrameFlags = [._EnableAsynchronousDecompression]
        let decodeStatus = VTDecompressionSessionDecodeFrame(
            vt,
            sampleBuffer: sb,
            flags: flags,
            infoFlagsOut: &infoFlags
        ) { [weak self] status, _, imageBuffer, _, _ in
            guard status == noErr, let pixelBuffer = imageBuffer, let self = self else { return }
            let width = CVPixelBufferGetWidth(pixelBuffer)
            let height = CVPixelBufferGetHeight(pixelBuffer)
            self.onFrame(pixelBuffer, width, height)
        }
        return decodeStatus == noErr
    }

    private func rebuildSessionLocked() -> Bool {
        var newFormat: CMVideoFormatDescription?
        let status: OSStatus
        if codec == .h264 {
            guard let sps = sps, let pps = pps else { return false }
            status = sps.withUnsafeBytes { spsBuf in
                pps.withUnsafeBytes { ppsBuf in
                    guard let spsPtr = spsBuf.bindMemory(to: UInt8.self).baseAddress,
                          let ppsPtr = ppsBuf.bindMemory(to: UInt8.self).baseAddress else {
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
            guard let vps = vps, let sps = sps, let pps = pps else { return false }
            status = vps.withUnsafeBytes { vpsBuf in
                sps.withUnsafeBytes { spsBuf in
                    pps.withUnsafeBytes { ppsBuf in
                        guard let vpsPtr = vpsBuf.bindMemory(to: UInt8.self).baseAddress,
                              let spsPtr = spsBuf.bindMemory(to: UInt8.self).baseAddress,
                              let ppsPtr = ppsBuf.bindMemory(to: UInt8.self).baseAddress else {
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
        guard status == noErr, let fmt = newFormat else { return false }
        if let old = session {
            VTDecompressionSessionInvalidate(old)
            session = nil
        }
        let attrs: [CFString: Any] = [
            kCVPixelBufferPixelFormatTypeKey: kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
            kCVPixelBufferMetalCompatibilityKey: true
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
        guard createStatus == noErr, let vt = newSession else { return false }
        VTSessionSetProperty(vt, key: kVTDecompressionPropertyKey_RealTime, value: kCFBooleanTrue)
        formatDescription = fmt
        session = vt
        return true
    }

    private func resetSessionLocked() {
        if let old = session {
            VTDecompressionSessionInvalidate(old)
            session = nil
        }
        formatDescription = nil
        sps = nil
        pps = nil
        vps = nil
    }
}
