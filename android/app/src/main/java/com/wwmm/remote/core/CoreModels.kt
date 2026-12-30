package com.wwmm.remote.core

import java.nio.ByteBuffer
import java.nio.charset.CodingErrorAction
import java.nio.charset.StandardCharsets
import java.util.Base64
import java.util.Locale

/**
 * 核心业务层共享数据模型与纯函数工具。
 *
 * 所有数值均与桌面端 v3.0.0 / Go 辅助进程协议对齐：
 * - 画质枚举对应协议中的 qint8 线值（HD = -1，FullHD = 0，QHD = 1，UHD = 2）；
 * - 视频编码格式对应协议中的单字节 Format（Avc420 = 0，Hevc420 = 1，Hevc444 = 2）；
 * - 账号访问模式沿用 protocol.Access* 常量字符串。
 */

/** Android 客户端接入桌面/Go 信令时使用的独立平台编号（Android = 3）。 */
const val ANDROID_AGENT_PLATFORM = 3

/** 桌面端 DesktopOS 枚举值（src/probe_message.h）：macOS = 1，Windows = 2，Android = 3，iOS = 4。 */
object DesktopOs {
    const val MACOS = 1
    const val WINDOWS = 2
    const val ANDROID = 3
    const val IOS = 4

    /** 是否为仅主控端移动设备（Android / iOS）。 */
    fun isControllerOnly(os: Int): Boolean = os == ANDROID || os == IOS

    fun name(os: Int): String = when (os) {
        MACOS -> "macOS"
        WINDOWS -> "Windows"
        ANDROID -> "Android"
        IOS -> "iOS"
        else -> ""
    }

    fun fromName(name: String): Int = when (name) {
        "macOS" -> MACOS
        "Windows" -> WINDOWS
        "Android" -> ANDROID
        "iOS" -> IOS
        else -> 0
    }
}

/** 账号访问模式字符串（network/internal/protocol/wire.go）。 */
object AccessModes {
    const val DIRECT = "direct"
    const val FIXED_PASSWORD = "fixed_password"
    const val ONE_TIME_PASSWORD = "one_time_password"

    fun isValid(mode: String): Boolean =
        mode == DIRECT || mode == FIXED_PASSWORD || mode == ONE_TIME_PASSWORD
}

/** 触控模式：默认使用触控板相对模式，用户可切到直接触控。 */
enum class TouchMode { TRACKPAD, DIRECT_TOUCH }

/** 画质枚举，wireValue 与桌面端 VideoQuality 的 qint8 值一致。 */
enum class VideoQuality(val wireValue: Byte) {
    HD(-1),
    FULL_HD(0),
    QHD(1),
    UHD(2);

    val label: String
        get() = when (this) {
            HD -> "720p"
            FULL_HD -> "1080p"
            QHD -> "1440p"
            UHD -> "4K"
        }

    companion object {
        fun fromWire(value: Byte): VideoQuality? =
            entries.firstOrNull { it.wireValue == value }
    }
}

/** 视频编解码器（与桌面端 VideoCodec 对齐）。 */
enum class VideoCodec(val wireValue: Int, val mimeType: String) {
    H264(0, "video/avc"),
    HEVC(1, "video/hevc")
}

/** 视频色度采样格式。 */
enum class VideoChroma { YUV420, YUV444 }

/** 支持的视频码率上限档位（Mbps，0 表示自动）。 */
val SUPPORTED_BITRATE_LIMITS_MBPS = listOf(0, 4, 8, 15, 30)

/** 校验码率上限档位是否合法。 */
fun isValidBitrateLimitMbps(mbps: Int): Boolean = mbps in SUPPORTED_BITRATE_LIMITS_MBPS

/** 码率上限档位对应的界面文案。 */
fun bitrateLimitLabel(mbps: Int): String = when (mbps) {
    0 -> "自动"
    4, 8, 15, 30 -> "${mbps}M"
    // 兜底：合法正数保持可读的 Mbps 简写，其余非法值回退为自动档。
    else -> if (mbps > 0) "${mbps}M" else "自动"
}

/** 桌面端 Format 单字节标识（Avc420 = 0，Hevc420 = 1，Hevc444 = 2）。 */
enum class VideoFormat(val wireValue: Byte, val codec: VideoCodec, val chroma: VideoChroma) {
    AVC_420(0, VideoCodec.H264, VideoChroma.YUV420),
    HEVC_420(1, VideoCodec.HEVC, VideoChroma.YUV420),
    HEVC_444(2, VideoCodec.HEVC, VideoChroma.YUV444);

    companion object {
        fun fromWire(value: Byte): VideoFormat? = entries.firstOrNull { it.wireValue == value }
    }
}

/** 连接路径类型及界面文案（禁止包含任何服务器地址/端口）。 */
enum class ConnectionRouteKind(val label: String) {
    LAN_DIRECT("局域网直连"),
    INTERNET_DIRECT_PORT("互联网 · 固定端口直连"),
    INTERNET_P2P("互联网 · P2P 直连"),
    INTERNET_RELAY("互联网 · 加密中继")
}

/** 远端显示器条目（网络仅传会话内 ID，不传本机持久化 ID）。 */
data class RemoteDisplay(
    val id: Long,
    val name: String,
    val width: Int,
    val height: Int,
    val primary: Boolean
) {
    init {
        require(id != 0L) { "显示器 ID 不能为 0" }
        require(width > 0 && height > 0) { "显示器尺寸无效" }
    }
}

/** 单台设备的账号设备摘要（解析自 protocol.DeviceSummary）。 */
data class AccountDevice(
    val id: String,
    val publicKey: ByteArray,
    val name: String,
    val os: Int,
    val online: Boolean,
    val receiving: Boolean,
    val requirePassword: Boolean,
    val accessMode: String,
    val lastSeen: Long,
    val self: Boolean
) {
    val publicKeyHex: String
        get() = publicKey.toHexLower()

    override fun equals(other: Any?): Boolean {
        if (this === other) return true
        if (other !is AccountDevice) return false
        return id == other.id && publicKey.contentEquals(other.publicKey) && name == other.name &&
            os == other.os && online == other.online && receiving == other.receiving &&
            requirePassword == other.requirePassword && accessMode == other.accessMode &&
            lastSeen == other.lastSeen && self == other.self
    }

    override fun hashCode(): Int {
        var result = id.hashCode()
        result = 31 * result + publicKey.contentHashCode()
        result = 31 * result + name.hashCode()
        result = 31 * result + os
        result = 31 * result + online.hashCode()
        result = 31 * result + receiving.hashCode()
        result = 31 * result + requirePassword.hashCode()
        result = 31 * result + accessMode.hashCode()
        result = 31 * result + lastSeen.hashCode()
        result = 31 * result + self.hashCode()
        return result
    }
}

/** 账号登录资料（持久化于加密状态文件）。 */
data class AccountProfile(
    val hub: String,
    val userId: String,
    val email: String,
    val nickname: String,
    val deviceId: String,
    val accessToken: String,
    val accessExpires: Long,
    val refreshToken: String,
    val refreshExpires: Long,
    val relayOnly: Boolean = false
)

/** 登录/注册/刷新接口返回的认证数据（对应 protocol.AuthResponse）。 */
data class AuthData(
    val hub: String,
    val userId: String,
    val email: String,
    val nickname: String,
    val deviceId: String,
    val deviceName: String,
    val accessToken: String,
    val accessExpires: Long,
    val refreshToken: String,
    val refreshExpires: Long,
    val deviceOs: Int,
    val deviceReceiving: Boolean,
    val deviceAccessMode: String
) {
    /** 结合原有偏好生成待持久化的账号资料。 */
    fun toProfile(relayOnly: Boolean): AccountProfile = AccountProfile(
        hub = hub,
        userId = userId,
        email = email,
        nickname = nickname,
        deviceId = deviceId,
        accessToken = accessToken,
        accessExpires = accessExpires,
        refreshToken = refreshToken,
        refreshExpires = refreshExpires,
        relayOnly = relayOnly
    )
}

/** 本地已配对桌面设备。 */
data class PairedPeer(
    val name: String,
    val savedHost: String = "",
    val savedPort: Int = 0
)

/** 以整数百分比存储，避免每次拖动和保存时累积浮点误差。 */
object PointerSpeed {
    const val MIN = 25
    const val MAX = 150
    const val STEP = 5
    const val TRACKPAD = 75
    const val MOUSE = 100

    fun validated(percent: Int?, fallback: Int): Int =
        percent?.takeIf { it in MIN..MAX && it % STEP == 0 } ?: fallback
}

/** 用户偏好；默认值与需求约定一致。 */
data class UserPreferences(
    val autoAudio: Boolean = true,
    val autoClipboard: Boolean = true,
    val defaultTouchMode: TouchMode = TouchMode.TRACKPAD,
    val lanDiscoveryEnabled: Boolean = true,
    val preferredQuality: VideoQuality = VideoQuality.FULL_HD,
    val preferredFps: Int = 60,
    /** 默认视频编码偏好：仅允许 H264/HEVC，本机或对端不支持 HEVC 时自动回退 H264。 */
    val preferredCodec: VideoCodec = VideoCodec.HEVC,
    /** 默认视频码率上限（Mbps，0=自动，合法值 0/4/8/15/30）。 */
    val preferredBitrateMbps: Int = 0,
    val trackpadSpeed: Int = PointerSpeed.TRACKPAD,
    val virtualMouseSpeed: Int = PointerSpeed.MOUSE,
    val naturalScroll: Boolean = true
)

/** 身份与状态仓库对外暴露的不可变快照。 */
data class IdentityState(
    val seed: ByteArray = ByteArray(0),
    val publicKey: ByteArray = ByteArray(0),
    val account: AccountProfile? = null,
    val pairedPeers: Map<String, PairedPeer> = emptyMap(),
    val rememberedPasswords: Map<String, String> = emptyMap(),
    val deviceKeyTofu: Map<String, String> = emptyMap(),
    val preferences: UserPreferences = UserPreferences()
) {
    val publicKeyHex: String
        get() = publicKey.toHexLower()

    val hasAccount: Boolean
        get() = account != null && account.accessToken.isNotEmpty() && account.deviceId.isNotEmpty()

    override fun equals(other: Any?): Boolean {
        if (this === other) return true
        if (other !is IdentityState) return false
        return seed.contentEquals(other.seed) && publicKey.contentEquals(other.publicKey) &&
            account == other.account && pairedPeers == other.pairedPeers &&
            rememberedPasswords == other.rememberedPasswords &&
            deviceKeyTofu == other.deviceKeyTofu && preferences == other.preferences
    }

    override fun hashCode(): Int {
        var result = seed.contentHashCode()
        result = 31 * result + publicKey.contentHashCode()
        result = 31 * result + (account?.hashCode() ?: 0)
        result = 31 * result + pairedPeers.hashCode()
        result = 31 * result + rememberedPasswords.hashCode()
        result = 31 * result + deviceKeyTofu.hashCode()
        result = 31 * result + preferences.hashCode()
        return result
    }
}

/** TOFU 校验结果。 */
sealed interface TofuResult {
    data object New : TofuResult
    data object Match : TofuResult
    data class Changed(val previousPublicKeyHex: String) : TofuResult
}

// ============================ 文本与字节工具 ============================

private val LOWER_HEX = "0123456789abcdef".toCharArray()

/** 字节数组转小写十六进制（无分隔符）。 */
fun ByteArray.toHexLower(): String {
    val out = CharArray(size * 2)
    for (i in indices) {
        val v = this[i].toInt() and 0xff
        out[i * 2] = LOWER_HEX[v ushr 4]
        out[i * 2 + 1] = LOWER_HEX[v and 0x0f]
    }
    return String(out)
}

/** 严格解析十六进制字符串；长度为奇数或含非法字符时返回 null。 */
fun String.hexToBytesOrNull(): ByteArray? {
    if (length % 2 != 0) return null
    val out = ByteArray(length / 2)
    for (i in out.indices) {
        val hi = hexNibble(this[i * 2]) ?: return null
        val lo = hexNibble(this[i * 2 + 1]) ?: return null
        out[i] = ((hi shl 4) or lo).toByte()
    }
    return out
}

private fun hexNibble(c: Char): Int? = when (c) {
    in '0'..'9' -> c - '0'
    in 'a'..'f' -> c - 'a' + 10
    in 'A'..'F' -> c - 'A' + 10
    else -> null
}

/** 校验 64 位小写十六进制公钥字符串。 */
fun isValidPublicKeyHex(hex: String): Boolean =
    hex.length == 64 && hex.all { (it in '0'..'9') || (it in 'a'..'f') }

/** 把十六进制公钥解析为 32 字节；不合法返回 null。 */
fun parsePublicKeyHex(hex: String): ByteArray? =
    if (isValidPublicKeyHex(hex)) hex.hexToBytesOrNull()
    else null

/** Base64 标准编码（Go []byte JSON 编码格式）。 */
fun ByteArray.toBase64(): String = Base64.getEncoder().encodeToString(this)

/** Base64 标准/无填充解码，失败返回 null。 */
fun String.base64ToBytesOrNull(): ByteArray? {
    val cleaned = filterNot { it.isWhitespace() }
    return try {
        Base64.getDecoder().decode(cleaned)
    } catch (_: IllegalArgumentException) {
        try {
            Base64.getDecoder().decode(cleaned.trimEnd('='))
        } catch (_: IllegalArgumentException) {
            null
        }
    }
}

/** Base64URL 无填充编码（mDNS TXT name 字段）。 */
fun ByteArray.toBase64UrlNoPadding(): String =
    Base64.getUrlEncoder().withoutPadding().encodeToString(this)

/** 严格 Base64URL 解码（兼容无填充，拒绝非法字符与非法 UTF-8）。 */
fun decodeBase64UrlStrict(encoded: String): ByteArray? {
    val decoded = try {
        Base64.getUrlDecoder().decode(encoded)
    } catch (_: IllegalArgumentException) {
        return null
    }
    // 桌面端要求重新编码后与原文完全一致，拒绝非规范编码。
    if (decoded.toBase64UrlNoPadding() != encoded) return null
    return decoded
}

/** 严格 UTF-8 解码；非法字节序列返回 null。 */
fun decodeUtf8Strict(bytes: ByteArray): String? {
    val decoder = StandardCharsets.UTF_8.newDecoder()
        .onMalformedInput(CodingErrorAction.REPORT)
        .onUnmappableCharacter(CodingErrorAction.REPORT)
    return try {
        decoder.decode(ByteBuffer.wrap(bytes)).toString()
    } catch (_: Exception) {
        null
    }
}

/** 与桌面端 validDeviceName 一致：非空、UTF-8 <= 63 字节且所有码点可打印。 */
fun isValidDeviceName(name: String): Boolean {
    if (name.trim().isEmpty()) return false
    if (name.toByteArray(StandardCharsets.UTF_8).size > 63) return false
    var i = 0
    while (i < name.length) {
        val cp = name.codePointAt(i)
        if (Character.isISOControl(cp) || Character.getType(cp) == Character.UNASSIGNED.toInt()) return false
        i += Character.charCount(cp)
    }
    return true
}

/** 截断设备名称到不超过 63 个 UTF-8 字节且不切断码点。 */
fun sanitizeDeviceName(raw: String, fallback: String = "WWMM Remote"): String {
    val trimmed = raw.trim().mapNotNull { ch ->
        val cp = ch.code
        if (cp < 0x20 || cp == 0x7f) ' ' else ch
    }.joinToString("").trim()
    if (trimmed.isEmpty()) return fallback
    val sb = StringBuilder()
    var bytes = 0
    var i = 0
    while (i < trimmed.length) {
        val cp = trimmed.codePointAt(i)
        val text = String(Character.toChars(cp))
        val len = text.toByteArray(StandardCharsets.UTF_8).size
        if (bytes + len > 63) break
        sb.append(text)
        bytes += len
        i += Character.charCount(cp)
    }
    val result = sb.toString().trim()
    return if (result.isEmpty() || !isValidDeviceName(result)) fallback else result
}

/** 设备 ID 合法性（与 Go protocol.ValidID 一致：12 位十进制数字）。 */
fun isValidDeviceId(id: String): Boolean = id.length == 12 && id.all { it in '0'..'9' }

/** 会话 SID 合法性（32 位十六进制字符）。 */
fun isValidSessionId(sid: String): Boolean = sid.length == 32 && sid.all { (it in '0'..'9') || (it in 'a'..'f') || (it in 'A'..'F') }

/** 大小端辅助。 */
fun ByteArray.readU16Be(offset: Int): Int =
    ((this[offset].toInt() and 0xff) shl 8) or (this[offset + 1].toInt() and 0xff)

fun ByteArray.readI16Be(offset: Int): Int {
    val v = readU16Be(offset)
    return if (v >= 0x8000) v - 0x10000 else v
}

fun ByteArray.readU32Be(offset: Int): Long =
    ((this[offset].toLong() and 0xff) shl 24) or
        ((this[offset + 1].toLong() and 0xff) shl 16) or
        ((this[offset + 2].toLong() and 0xff) shl 8) or
        (this[offset + 3].toLong() and 0xff)

fun ByteArray.readI32Be(offset: Int): Int = readU32Be(offset).toInt()

fun ByteArray.readU64Be(offset: Int): Long {
    var value = 0L
    for (i in 0 until 8) value = (value shl 8) or (this[offset + i].toLong() and 0xff)
    return value
}

fun writeU16Be(out: ByteArray, offset: Int, value: Int) {
    out[offset] = (value ushr 8).toByte()
    out[offset + 1] = value.toByte()
}

fun writeU32Be(out: ByteArray, offset: Int, value: Int) {
    out[offset] = (value ushr 24).toByte()
    out[offset + 1] = (value ushr 16).toByte()
    out[offset + 2] = (value ushr 8).toByte()
    out[offset + 3] = value.toByte()
}

fun writeU64Be(out: ByteArray, offset: Int, value: Long) {
    for (i in 0 until 8) {
        out[offset + 7 - i] = ((value ushr (i * 8)).toByte())
    }
}

fun u16Be(value: Int): ByteArray = ByteArray(2).also { writeU16Be(it, 0, value) }
fun u32Be(value: Int): ByteArray = ByteArray(4).also { writeU32Be(it, 0, value) }
fun i32Be(value: Int): ByteArray = u32Be(value)
fun u64Be(value: Long): ByteArray = ByteArray(8).also { writeU64Be(it, 0, value) }

/** 小写名称排序键，保证稳定排序且不受系统 Locale 影响。 */
fun stableNameKey(name: String): String = name.lowercase(Locale.ROOT)
