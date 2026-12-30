import Foundation

/// 跨端协议常量：严格对齐桌面端 src/trusted_channel.cpp、src/pair_session.cpp、
/// src/video_link.cpp、src/video_packets.h 与 Android ProtocolConstants.kt。
enum ProtocolConstants {
    // TLS 1.3 exporter 标签
    static let exporterDesktopSrtp = "EXPORTER-WWMM-desktop-v3-SRTP"
    static let exporterSystemAudio = "EXPORTER-WWMM-system-audio-v1"
    static let exporterPairingV2 = "EXPORTER-WWMM-pairing-v2"

    // 局域网配对 SPAKE2+ v1 参数
    static let pairingContext = "WWMM Remote LAN pairing v2"
    static let pairingClientId = "pairing-client"
    static let pairingProofPrefix = "WWMM pair proof v2"
    static let pairingCodeLength = 8
    static let pairingServerKeyBytes = 32
    static let pairingBindingBytes = 32
    static let pairingProofSignatureBytes = 64

    // SRTP 密钥材料长度（AES-CM-128 + HMAC-SHA1-80 = 30 字节）
    static let srtpKeyBytes = 30
    static let systemAudioKeyBytes = 30
    static let desktopSrtpMaterialBytes = 60 // 前 30 字节接收，后 30 字节反馈发送

    // Ed25519 身份与签名长度
    static let ed25519SeedBytes = 32
    static let ed25519PublicKeyBytes = 32
    static let ed25519SignatureBytes = 64

    // 公网会话绑定与帧限制
    static let wanBindingBytes = 32
    static let wanBindingPrefix = "wan/1"
    static let signDomain = "WWMM/wan/1/"
    static let maxDataFrameBytes = 16384 + 64
    static let maxControlFrameBytes = 255
    static let maxPairingProofFrameBytes = 192

    // 媒体 SSRC
    static let videoSsrc: UInt32 = 0x57564D33 // "WVM3"
    static let viewerSsrc: UInt32 = 0x57565233 // "WVR3"
    static let audioSsrc: UInt32 = 0x57415531 // "WAU1"

    // Opus 音频参数
    static let opusSampleRate: Int32 = 48000
    static let opusChannels: Int32 = 2
    static let opusFrameSamples: Int32 = 480
    static let opusMaxPacketBytes = 1000

    // 局域网发现服务类型
    static let bonjourServiceType = "_wwmm-remote._tcp"

    /// 校验 8 位纯数字配对码。
    static func isValidPairCode(_ code: String) -> Bool {
        code.count == pairingCodeLength && code.allSatisfy { $0.isASCII && $0.isNumber }
    }
}
