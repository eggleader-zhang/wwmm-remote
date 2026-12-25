package com.wwmm.remote.core

/**
 * 跨端协议常量：与桌面端 src/trusted_channel.cpp、src/pair_session.cpp、
 * src/video_link.cpp、src/video_packets.h 及音频/配对逻辑严格对齐。
 * 集中放在这里便于 JVM 单元测试与后续 Stage 2/3 复用。
 */
object ProtocolConstants {
    // TLS 1.3 exporter 标签（桌面端 TrustedChannel::mediaKeys 与 PairSession::pump）
    const val EXPORTER_DESKTOP_SRTP = "EXPORTER-WWMM-desktop-v3-SRTP"
    const val EXPORTER_SYSTEM_AUDIO = "EXPORTER-WWMM-system-audio-v1"
    const val EXPORTER_PAIRING_V2 = "EXPORTER-WWMM-pairing-v2"

    // 局域网配对 SPAKE2+ v1 参数（src/pair_session.cpp）
    const val PAIRING_CONTEXT = "WWMM Remote LAN pairing v2"
    const val PAIRING_CLIENT_ID = "pairing-client"
    const val WAN_PAIRING_CONTEXT_PREFIX = "WWMM Remote WAN pairing v1"
    const val PAIRING_PROOF_PREFIX = "WWMM pair proof v2"
    const val PAIRING_CODE_LENGTH = 8
    const val PAIRING_SERVER_KEY_BYTES = 32
    const val PAIRING_BINDING_BYTES = 32
    const val PAIRING_SERVER_RATE_LIMIT = 5
    const val PAIRING_CLIENT_ERROR_LIMIT = 1
    const val PAIRING_PROOF_SIGNATURE_BYTES = 64

    // SRTP 密钥材料长度（AES-CM-128 + HMAC-SHA1-80 = 30 字节）
    const val SRTP_KEY_BYTES = 30
    const val SYSTEM_AUDIO_KEY_BYTES = 30
    const val DESKTOP_SRTP_MATERIAL_BYTES = 60 // 发送/接收方向各 30 字节

    // Ed25519 身份与签名长度
    const val ED25519_SEED_BYTES = 32
    const val ED25519_PUBLIC_KEY_BYTES = 32
    const val ED25519_PRIVATE_KEY_BYTES = 64
    const val ED25519_SIGNATURE_BYTES = 64

    // 公网会话绑定与帧限制（src/trusted_channel.cpp）
    const val WAN_BINDING_BYTES = 32
    const val WAN_BINDING_PREFIX = "wan/1"
    const val TLS_MAX_HANDSHAKE_BYTES = 65536
    const val SPAKE_MAX_HANDSHAKE_BYTES = 98304
    const val MAX_DATA_FRAME_BYTES = 16384 + 64
    const val MAX_CONTROL_FRAME_BYTES = 255
    const val MAX_PAIRING_PROOF_FRAME_BYTES = 192

    // 媒体 SSRC（src/video_packets.h 与 src/video_link.cpp）
    const val VIDEO_SSRC = 0x57564D33 // "WVM3"
    const val VIEWER_SSRC = 0x57565233 // "WVR3"
    const val AUDIO_SSRC = 0x57415531 // "WAU1"

    // Opus 音频参数（src/audio_stream.h）
    const val OPUS_SAMPLE_RATE = 48000
    const val OPUS_CHANNELS = 2
    const val OPUS_FRAME_SAMPLES = 480
    const val OPUS_MAX_PACKET_BYTES = 1000

    /** 校验 8 位纯数字局域网配对码，与桌面端 validPairCode 一致。 */
    fun isValidPairCode(code: String): Boolean =
        code.length == PAIRING_CODE_LENGTH && code.all { it in '0'..'9' }

    /**
     * 解析 X.Y.Z 语义版本号；格式不合法或出现负数时返回 null。
     */
    fun parseVersionName(versionName: String): Triple<Int, Int, Int>? {
        val parts = versionName.split('.')
        if (parts.size != 3) return null
        val numbers = parts.map { part ->
            part.toIntOrNull()?.takeIf { it >= 0 } ?: return null
        }
        return Triple(numbers[0], numbers[1], numbers[2])
    }

    /** 三端统一版本码换算：major * 10000 + minor * 100 + patch（3.0.0 -> 30000）。 */
    fun versionCodeFor(major: Int, minor: Int, patch: Int): Int =
        major * 10000 + minor * 100 + patch

    /** 拼接 X.Y.Z 版本名。 */
    fun versionNameFor(major: Int, minor: Int, patch: Int): String =
        "$major.$minor.$patch"
}
