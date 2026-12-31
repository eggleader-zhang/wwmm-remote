import CryptoKit
import Foundation

/// 远程桌面控制面协议编解码（严格对齐 src/desktop_session.cpp 与 Android RemoteProtocol）。
enum RemoteProtocol {
    static let optionsVersion23 = 23
    static let maxControlFrameBytes = 255
    static let maxDataFrameBytes = 16384 + 64
    static let maxClipboardTextBytes = 1024 * 1024
    static let dataChunkBytes = 16 * 1024

    struct ViewerRequestOptions {
        var interactive: Bool
        var internet: Bool
        var localUdpPort: Int
        var platform: Int = iosAgentPlatform
        var version: Int = optionsVersion23
        var captureCursor: Bool = true
        var formatLimit: VideoFormat = .avc420
        var preferredFormat: VideoFormat = .avc420
        var qualityLimit: VideoQuality = .fullHD
        var frameRateLimit: Int = 60
        var macKeyboard: Bool = false
        var cursorShape: Bool = true
        var capsLock: Bool = false
        var codecNegotiation: Bool = true
        var rttProbe: Bool = true
        var frameRateControl: Bool = true
        var adaptiveVideo: Bool = true
        var richMedia: Bool = true
        var extendedDesktop: Bool = true
    }

    enum HostReply: Equatable {
        case ready(
            hostUdpPort: Int,
            peerOs: Int,
            format: VideoFormat,
            formatLimit: VideoFormat,
            quality: VideoQuality,
            qualityLimit: VideoQuality,
            frameRate: Int,
            frameRateLimit: Int,
            captureCursor: Bool,
            interactive: Bool,
            extended: Bool,
            rich: Bool,
            adaptive: Bool,
            macKeyboard: Bool,
            cursorProtocol: Bool,
            rttProtocol: Bool,
            frameRateProtocol: Bool,
            codecProtocol: Bool,
            cursorShapeProtocol: Bool,
            capsLockProtocol: Bool,
            initialMediaPrefsProtocol: Bool,
            stopReasonProtocol: Bool
        )
        case authRequired(mode: String, retryAfterError: Bool)
        case busy(holderName: String)
        case denied(reason: String)
        case ended(reason: String)
        case interrupted
    }

    static func buildTakeoverRequest() -> Data {
        Data("takeover/req".utf8)
    }

    /// 构造查看端 `'c'/'v'` 请求帧（默认使用 iOS 平台号 4）。
    static func buildViewerRequest(_ options: ViewerRequestOptions) -> Data {
        var out = Data()
        let op: UInt8
        if options.interactive {
            op = UInt8(ascii: options.extendedDesktop ? "c" : "C")
        } else {
            op = UInt8(ascii: options.extendedDesktop ? "v" : "V")
        }
        out.append(op)
        if !options.internet {
            out.append(u16BE(options.localUdpPort))
        }
        if options.interactive {
            out.append(UInt8(options.platform & 0xFF))
        }
        if options.version >= 22 {
            out.append(UInt8(options.version >= optionsVersion23 ? 23 : 22))
            out.append(options.captureCursor ? 1 : 0)
            out.append(options.formatLimit.rawValue)
            out.append(options.preferredFormat.rawValue)
            out.append(UInt8(bitPattern: options.qualityLimit.rawValue))
            out.append(UInt8(options.frameRateLimit & 0xFF))
        } else if options.version >= 19 && options.codecNegotiation {
            let v: UInt8 = (options.capsLock && options.version >= 21) ? 21 : (options.cursorShape && options.version >= 20 ? 20 : 19)
            out.append(v)
            out.append(options.captureCursor ? 1 : 0)
            out.append(options.formatLimit.rawValue)
            out.append(options.preferredFormat.rawValue)
        } else if options.version >= 16 && options.version <= 18 {
            out.append(UInt8(options.version))
            out.append(options.captureCursor ? 1 : 0)
        } else if options.version >= 13 && options.richMedia {
            let v: UInt8 = options.macKeyboard ? 15 : (options.adaptiveVideo ? 14 : 13)
            out.append(v)
        }
        return out
    }

    /// 解析被控端响应帧。
    static func parseHostReply(
        _ data: Data,
        internet: Bool,
        interactive: Bool,
        expectedFormatLimit: VideoFormat = .avc420,
        expectedQualityLimit: VideoQuality? = nil,
        expectedFrameRateLimit: Int? = nil
    ) -> HostReply? {
        guard !data.isEmpty else { return nil }
        if data.starts(with: Data("busy:".utf8)) {
            let holder = data.dropFirst(5).strictUTF8String()?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
            return .busy(holderName: holder)
        }
        if data.starts(with: Data("auth/req:".utf8)) || data.starts(with: Data("auth/err:".utf8)) {
            let retry = data.starts(with: Data("auth/err:".utf8))
            guard let mode = data.dropFirst(9).strictUTF8String(),
                  mode == AccessModes.fixedPassword || mode == AccessModes.oneTimePassword else {
                return nil
            }
            return .authRequired(mode: mode, retryAfterError: retry)
        }
        let bytes = Array(data)
        if bytes.count == 1 {
            switch bytes[0] {
            case UInt8(ascii: "N"): return .denied(reason: "对方拒绝了本次桌面请求。")
            case UInt8(ascii: "D"): return .interrupted
            case UInt8(ascii: "X"): return .ended(reason: "对方已结束本次桌面会话。")
            default: break
            }
        }
        if bytes[0] == UInt8(ascii: "X") {
            let reason = Data(bytes.dropFirst()).strictUTF8String() ?? ""
            return .ended(reason: reason.isEmpty ? "对方已结束本次桌面会话。" : reason)
        }
        let op = bytes[0]
        // 严格限定主机回复操作码：仅接受 y/Y 或 a/A，不接受客户端请求码 v/V/c/C。
        let replyOk = op == UInt8(ascii: "y") || op == UInt8(ascii: "Y") || op == UInt8(ascii: "a") || op == UInt8(ascii: "A")
        let modern = op == UInt8(ascii: "y") || op == UInt8(ascii: "a")
        let controlOffer = op == UInt8(ascii: "a") || op == UInt8(ascii: "A")
        guard replyOk, interactive == controlOffer else { return nil }

        let osOffset = internet ? 1 : 3
        let baseSize = osOffset + (controlOffer ? 1 : 0)
        guard bytes.count >= baseSize else { return nil }

        let cursorOptions = !internet && bytes.count == baseSize + 2
            && (16...18).contains(bytes[baseSize]) && bytes.last! <= 1
        let initialMediaPrefsOffer = bytes.count == baseSize + 6
            && (bytes[baseSize] == 22 || bytes[baseSize] == 23)
        let stopReasonOffer = initialMediaPrefsOffer && bytes[baseSize] == 23
        if internet && !stopReasonOffer {
            // 公网路径严格要求 v23（含停机原因协商），对齐桌面端协议。
            return nil
        }
        let legacyCodecOffer = bytes.count == baseSize + 4 && (19...21).contains(bytes[baseSize])
        let codecOffer = (initialMediaPrefsOffer || legacyCodecOffer)
            && bytes[baseSize + 1] <= 1
            && bytes[baseSize + 2] <= VideoFormat.hevc444.rawValue
            && bytes[baseSize + 3] <= bytes[baseSize + 2]
        let cursorShapeOffer = codecOffer && bytes[baseSize] >= 20
        let capsLockOffer = codecOffer && bytes[baseSize] >= 21
        let frameRateOffer = codecOffer || (cursorOptions && bytes[baseSize] == 18)
        let rttOffer = frameRateOffer || (cursorOptions && bytes[baseSize] == 17)
        let cursorOffer = rttOffer || (cursorOptions && bytes[baseSize] == 16)
        let v15 = bytes.count == baseSize + 1 && bytes.last! == 15
        let peerOsValue = controlOffer ? Int(bytes[osOffset]) : 0
        // iOS 平台号为 4（非 macOS），对端是 macOS 时启用 macKeys。
        let macKeysOffer = (cursorOffer || v15) && controlOffer && iosAgentPlatform != DesktopOs.macOS && peerOsValue == DesktopOs.macOS
        let adaptiveOffer = cursorOffer || macKeysOffer || (bytes.count == baseSize + 1 && bytes[baseSize] == 14)
        let richOffer = adaptiveOffer || (bytes.count == baseSize + 1 && bytes[baseSize] == 13)

        let reqQualityRaw: Int8 = initialMediaPrefsOffer ? Int8(bitPattern: bytes[baseSize + 4]) : VideoQuality.fullHD.rawValue
        let reqFps = initialMediaPrefsOffer ? Int(bytes[baseSize + 5]) : 60
        guard let reqQuality = VideoQuality.fromWire(reqQualityRaw) else { return nil }
        guard richOffer || bytes.count == baseSize else { return nil }
        if initialMediaPrefsOffer && !supportedFrameRates.contains(reqFps) { return nil }
        if controlOffer && peerOsValue != DesktopOs.macOS && peerOsValue != DesktopOs.windows { return nil }

        let hostUdpPort = internet ? 0 : Int(data.readU16BE(1))
        if !internet && hostUdpPort == 0 { return nil }

        var format = VideoFormat.avc420
        var formatLimit = VideoFormat.avc420
        if codecOffer {
            guard let lim = VideoFormat(rawValue: bytes[baseSize + 2]),
                  let fmt = VideoFormat(rawValue: bytes[baseSize + 3]),
                  lim <= expectedFormatLimit,
                  fmt <= lim else { return nil }
            formatLimit = lim
            format = fmt
        }
        if initialMediaPrefsOffer {
            if let expQ = expectedQualityLimit, reqQuality != expQ { return nil }
            if let expF = expectedFrameRateLimit, reqFps != expF { return nil }
        }
        let captureCursor = !cursorOffer || bytes[baseSize + 1] != 0
        return .ready(
            hostUdpPort: hostUdpPort,
            peerOs: peerOsValue,
            format: format,
            formatLimit: formatLimit,
            quality: reqQuality,
            qualityLimit: reqQuality,
            frameRate: reqFps,
            frameRateLimit: reqFps,
            captureCursor: captureCursor,
            interactive: controlOffer,
            extended: modern,
            rich: richOffer,
            adaptive: adaptiveOffer,
            macKeyboard: macKeysOffer,
            cursorProtocol: cursorOffer,
            rttProtocol: rttOffer,
            frameRateProtocol: frameRateOffer,
            codecProtocol: codecOffer,
            cursorShapeProtocol: cursorShapeOffer,
            capsLockProtocol: capsLockOffer,
            initialMediaPrefsProtocol: initialMediaPrefsOffer,
            stopReasonProtocol: stopReasonOffer
        )
    }

    static func buildAuthResponse(_ secret: String) -> Data? {
        guard !secret.contains("\r"), !secret.contains("\n") else { return nil }
        let bytes = Data(secret.utf8)
        guard bytes.count <= 200 else { return nil }
        return Data("auth/resp:".utf8) + bytes
    }

    static func buildQualityMessage(_ quality: VideoQuality) -> Data {
        Data([UInt8(ascii: "Q"), UInt8(bitPattern: quality.rawValue)])
    }

    static func buildFrameRateMessage(_ fps: Int) -> Data {
        let clamped = supportedFrameRates.contains(fps) ? fps : 60
        return Data([UInt8(ascii: "G"), UInt8(clamped & 0xFF)])
    }

    static func buildCodecRequest(_ format: VideoFormat) -> Data {
        Data([UInt8(ascii: "E"), format.rawValue])
    }

    static func buildCodecFallback(_ format: VideoFormat) -> Data {
        Data([UInt8(ascii: "j"), format.rawValue])
    }

    static func buildBitrateLimitRequest(_ mbps: Int) -> Data {
        let clamped = isValidBitrateLimitMbps(mbps) ? mbps : 0
        return Data([UInt8(ascii: "O"), UInt8(ascii: "M"), UInt8(clamped & 0xFF)])
    }

    static func parseBitrateLimitAck(_ frame: Data) -> Int? {
        guard frame.count == 3,
              frame[frame.startIndex] == UInt8(ascii: "O"),
              frame[frame.startIndex + 1] == UInt8(ascii: "m") else { return nil }
        let mbps = Int(frame[frame.startIndex + 2])
        return isValidBitrateLimitMbps(mbps) ? mbps : nil
    }

    static func parseCodecAck(_ frame: Data) -> (active: VideoFormat, preferred: VideoFormat)? {
        guard frame.count == 3, frame[frame.startIndex] == UInt8(ascii: "e"),
              let active = VideoFormat(rawValue: frame[frame.startIndex + 1]),
              let preferred = VideoFormat(rawValue: frame[frame.startIndex + 2]),
              preferred >= active else { return nil }
        return (active, preferred)
    }

    static func buildChooseDisplayMessage(_ displayId: UInt64) -> Data {
        Data([UInt8(ascii: "S")]) + u64BE(displayId)
    }

    static func buildDisplayAck(_ boundary: UInt32) -> Data {
        Data([UInt8(ascii: "R")]) + u32BE(boundary)
    }

    static func buildSoundMessage(_ soundId: UInt32) -> Data {
        Data([UInt8(ascii: "U")]) + u32BE(soundId)
    }

    static func buildRttProbeMessage(_ token: UInt32) -> Data {
        Data([UInt8(ascii: "k")]) + u32BE(token)
    }

    /// 构造 28 字节 RTCP APP 实时指针包（严格对齐 src/video_link.cpp：头4B+SSRC4B+"WMI4"4B+move14B+尾填充2B）。
    static func buildPointerRtcp(_ moveFrame14: Data) -> Data? {
        guard moveFrame14.count == 14 else { return nil }
        var out = Data([0x80, 204])
        out.append(u16BE(6))
        out.append(u32BE(ProtocolConstants.viewerSsrc))
        out.append(Data("WMI4".utf8))
        out.append(moveFrame14)
        out.append(Data([0, 0]))
        return out
    }

    static func buildPliRtcp() -> Data {
        var out = Data([0x81, 206])
        out.append(u16BE(2))
        out.append(u32BE(ProtocolConstants.viewerSsrc))
        out.append(u32BE(ProtocolConstants.videoSsrc))
        return out
    }

    static func buildNackRtcp(baseSequence: Int, mask: Int) -> Data {
        var out = Data([0x81, 205])
        out.append(u16BE(3))
        out.append(u32BE(ProtocolConstants.viewerSsrc))
        out.append(u32BE(ProtocolConstants.videoSsrc))
        out.append(u16BE(baseSequence))
        out.append(u16BE(mask))
        return out
    }

    /// 构造标准 RTCP Receiver Report (PT=201)，供桌面端 AIMD 拥塞控制与自适应画质感知丢包和抖动。
    static func buildReceiverReport(
        fractionLost: UInt8,
        cumulativeLost: UInt32,
        highestSequence: UInt32,
        jitter: UInt32
    ) -> Data {
        var out = Data([0x81, 201])
        out.append(u16BE(7))
        out.append(u32BE(ProtocolConstants.viewerSsrc))
        out.append(u32BE(ProtocolConstants.videoSsrc))
        let lostWord = (UInt32(fractionLost) << 24) | (cumulativeLost & 0x00FF_FFFF)
        out.append(u32BE(lostWord))
        out.append(u32BE(highestSequence))
        out.append(u32BE(jitter))
        out.append(u32BE(0)) // LSR
        out.append(u32BE(0)) // DLSR
        return out
    }

    static func buildStopMessage(_ reason: String = "") -> Data {
        if reason.isEmpty { return Data([UInt8(ascii: "X")]) }
        let utf8 = Data(reason.utf8)
        let clipped = utf8.prefix(254)
        var end = clipped.count
        while end > 0 && Data(clipped.prefix(end)).strictUTF8String() == nil {
            end -= 1
        }
        return Data([UInt8(ascii: "X")]) + clipped.prefix(end)
    }

    /// 公网数据通道绑定值：SHA-256("wan/data/" + 32B 会话绑定 + 16B token)。
    static func wanDataBinding(binding: Data, token: Data) -> Data {
        var hasher = SHA256()
        hasher.update(data: Data("wan/data/".utf8))
        hasher.update(data: binding)
        hasher.update(data: token)
        return Data(hasher.finalize())
    }

    static func parseDisplayEntry(_ frame: Data) -> RemoteDisplay? {
        guard frame.count >= 14, frame[frame.startIndex] == UInt8(ascii: "d") else { return nil }
        let id = frame.readU64BE(1)
        let width = Int(frame.readU16BE(9))
        let height = Int(frame.readU16BE(11))
        let primary = frame[frame.startIndex + 13] != 0
        guard id != 0, width > 0, height > 0 else { return nil }
        let name = frame.dropFirst(14).strictUTF8String() ?? "显示器"
        return RemoteDisplay(id: id, name: String(name.prefix(55)), width: width, height: height, primary: primary)
    }

    static func parseDisplaySwitch(_ frame: Data) -> (id: UInt64, boundary: Int32)? {
        guard frame.count == 13 else { return nil }
        let op = frame[frame.startIndex]
        guard op == UInt8(ascii: "T") || op == UInt8(ascii: "t") else { return nil }
        let id = frame.readU64BE(1)
        guard id != 0 else { return nil }
        return (id, frame.readI32BE(9))
    }
}
