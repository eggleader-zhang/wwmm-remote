package com.wwmm.remote.core

import java.io.ByteArrayOutputStream
import java.security.MessageDigest

/** 远程会话阶段状态机（与桌面端 DesktopSession::State 语义对齐）。 */
sealed interface SessionPhase {
    data object Idle : SessionPhase
    data object Connecting : SessionPhase
    data object WaitingApproval : SessionPhase
    data class BusyConfirm(val deviceName: String, val holderName: String) : SessionPhase
    data class PasswordRequired(
        val mode: String,
        val retryAfterError: Boolean = false
    ) : SessionPhase

    data object Viewing : SessionPhase
    data class Interrupted(
        val reason: String,
        val canRetry: Boolean = false
    ) : SessionPhase
}

/** 会话指标（绝对不包含任何中继服务器 IP、域名或端口）。 */
data class SessionMetrics(
    val routeKind: ConnectionRouteKind = ConnectionRouteKind.LAN_DIRECT,
    val routeLabel: String = routeKind.label,
    val tlsVersion: String = "",
    val cipherSuite: String = "",
    val rttMs: Int? = null,
    val fps: Int = 0,
    val videoBitrateMbps: Double = 0.0,
    val quality: VideoQuality = VideoQuality.FULL_HD,
    val frameRate: Int = 60,
    /** 当前实际生效的视频编码。 */
    val videoCodec: VideoCodec = VideoCodec.H264,
    /** 本机与对端是否共同支持 H.265（HEVC 4:2:0）。 */
    val hevcSupported: Boolean = false,
    /** 当前实际生效的码率上限（Mbps，0=自动）。 */
    val bitrateLimitMbps: Int = 0,
    /** 对端是否支持动态码率上限调节（'O' 'M' / 'O' 'm'）。 */
    val bitrateControlSupported: Boolean = false,
    val audioEnabled: Boolean = false,
    val remoteDisplays: List<RemoteDisplay> = emptyList(),
    val selectedDisplayId: Long? = null
) {
    /** 返回脱敏后的指标副本：清除任何 URL/IP/域名/端口样式文本。 */
    fun sanitized(): SessionMetrics = copy(
        routeLabel = if (!routeLabel.isBlank() && !containsEndpointLeak(routeLabel)) {
            routeLabel
        } else {
            routeKind.label
        },
        tlsVersion = if (containsEndpointLeak(tlsVersion)) "" else tlsVersion,
        cipherSuite = if (containsEndpointLeak(cipherSuite)) "" else cipherSuite,
        remoteDisplays = remoteDisplays.map { display ->
            if (containsEndpointLeak(display.name)) display.copy(name = "显示器") else display
        }
    )

    /** 检查当前指标任意字符串字段是否疑似泄露端点信息。 */
    fun hasEndpointLeak(): Boolean =
        containsEndpointLeak(routeLabel) || containsEndpointLeak(tlsVersion) || containsEndpointLeak(cipherSuite) ||
            remoteDisplays.any { containsEndpointLeak(it.name) }

    /** 生成安全的界面指标文案（不含任何端点信息）。 */
    fun formatSummary(): String {
        val safe = sanitized()
        val parts = mutableListOf<String>()
        parts += safe.routeLabel.ifBlank { safe.routeKind.label }
        if (safe.tlsVersion.isNotBlank()) parts += safe.tlsVersion
        if (safe.cipherSuite.isNotBlank()) parts += safe.cipherSuite
        safe.rttMs?.let { parts += "RTT $it ms" }
        parts += "${safe.fps} FPS"
        parts += if (safe.videoCodec == VideoCodec.HEVC) "H.265" else "H.264"
        val bitrateText = String.format(java.util.Locale.ROOT, "%.1f Mbps", safe.videoBitrateMbps)
        parts += if (safe.bitrateLimitMbps > 0) {
            "$bitrateText (上限 ${bitrateLimitLabel(safe.bitrateLimitMbps)})"
        } else {
            bitrateText
        }
        parts += safe.quality.label
        parts += "目标 ${safe.frameRate} fps"
        parts += if (safe.audioEnabled) "音频开" else "音频关"
        return parts.joinToString(" · ")
    }

    companion object {
        private val URL_RE = Regex("""(?i)\b(?:https?|wss?|stun|turn)://""")
        private val IPV4_RE = Regex("""\b(?:\d{1,3}\.){3}\d{1,3}\b""")
        private val IPV6_RE = Regex("""(?i)(?:\[[0-9a-f:]+\]|\b[0-9a-f]{1,4}:[0-9a-f:]{2,}\b)""")
        private val HOST_PORT_RE = Regex("""(?i)\b[a-z0-9][a-z0-9.-]*:\d{2,5}\b""")
        private val DOMAIN_RE = Regex("""(?i)\b[a-z0-9-]+(?:\.[a-z0-9-]+)*\.[a-z]{2,}\b""")

        /** 判断文本中是否出现 URL、IPv4/IPv6、host:port 或域名样式。 */
        fun containsEndpointLeak(text: String): Boolean {
            if (text.isBlank()) return false
            return URL_RE.containsMatchIn(text) ||
                IPV4_RE.containsMatchIn(text) ||
                IPV6_RE.containsMatchIn(text) ||
                HOST_PORT_RE.containsMatchIn(text) ||
                DOMAIN_RE.containsMatchIn(text)
        }

        /** 安全构造指标：所有字符串字段均在构造时脱敏。 */
        fun safe(
            routeKind: ConnectionRouteKind = ConnectionRouteKind.LAN_DIRECT,
            tlsVersion: String = "",
            cipherSuite: String = "",
            rttMs: Int? = null,
            fps: Int = 0,
            videoBitrateMbps: Double = 0.0,
            quality: VideoQuality = VideoQuality.FULL_HD,
            frameRate: Int = 60,
            videoCodec: VideoCodec = VideoCodec.H264,
            hevcSupported: Boolean = false,
            bitrateLimitMbps: Int = 0,
            bitrateControlSupported: Boolean = false,
            audioEnabled: Boolean = false,
            remoteDisplays: List<RemoteDisplay> = emptyList(),
            selectedDisplayId: Long? = null
        ): SessionMetrics = SessionMetrics(
            routeKind = routeKind,
            routeLabel = routeKind.label,
            tlsVersion = tlsVersion,
            cipherSuite = cipherSuite,
            rttMs = rttMs,
            fps = fps,
            videoBitrateMbps = videoBitrateMbps,
            quality = quality,
            frameRate = frameRate,
            videoCodec = videoCodec,
            hevcSupported = hevcSupported,
            bitrateLimitMbps = bitrateLimitMbps,
            bitrateControlSupported = bitrateControlSupported,
            audioEnabled = audioEnabled,
            remoteDisplays = remoteDisplays,
            selectedDisplayId = selectedDisplayId
        ).sanitized()
    }
}

/** 远程会话界面状态。 */
data class RemoteSessionUiState(
    val phase: SessionPhase = SessionPhase.Idle,
    val routeKind: ConnectionRouteKind = ConnectionRouteKind.LAN_DIRECT,
    val stats: SessionMetrics = SessionMetrics(),
    val viewOnly: Boolean = false,
    val touchMode: TouchMode = TouchMode.TRACKPAD,
    val clipboardSyncEnabled: Boolean = true,
    /** 当前实际生效的视频编码。 */
    val videoCodec: VideoCodec = VideoCodec.H264,
    /** 当前会话协商结果：本机与对端是否共同支持 H.265。 */
    val hevcSupported: Boolean = false,
    /** 当前实际生效的码率上限（Mbps，0=自动）。 */
    val bitrateLimitMbps: Int = 0,
    /** 对端是否支持动态码率上限调节。 */
    val bitrateControlSupported: Boolean = false,
    val remoteDisplays: List<RemoteDisplay> = emptyList(),
    val deviceName: String = "",
    // 对端桌面系统：1=macOS，2=Windows；用于远端锁屏快捷键等平台差异处理。
    val peerOs: Int = 0,
    // 远端画面分辨率：用于本地 SurfaceView 纵横比居中缩放与触屏绝对坐标映射。
    val videoWidth: Int = 0,
    val videoHeight: Int = 0
)

/** 文件传输状态提示（供界面状态栏使用）。 */
data class FileTransferStatus(
    val active: Boolean = false,
    val receiving: Boolean = false,
    val name: String = "",
    val totalBytes: Long = 0L,
    val transferredBytes: Long = 0L,
    val notice: String = ""
)

/** 会话事件通知（剪贴板、文件、安全等）。 */
sealed interface SessionNotice {
    data class ClipboardReceived(val text: String) : SessionNotice
    data class FileTransfer(val status: FileTransferStatus) : SessionNotice
    data class Info(val message: String) : SessionNotice
}

/**
 * 远程桌面控制面协议辅助函数（纯函数，严格对齐桌面端 src/desktop_session.cpp
 * 与 src/session_media.cpp）。
 */
object RemoteProtocol {
    internal fun canSeparateCursor(
        interactive: Boolean, version: Int, codec: Boolean, visibility: Boolean, shapes: Boolean
    ): Boolean = interactive && version >= 20 && codec && visibility && shapes

    const val OPTIONS_VERSION_23 = 23
    const val MAX_CONTROL_FRAME_BYTES = 255
    const val MAX_DATA_FRAME_BYTES = 16384 + 64
    const val MAX_CLIPBOARD_TEXT_BYTES = 1024 * 1024
    const val DATA_CHUNK_BYTES = 16 * 1024

    data class ViewerRequestOptions(
        val interactive: Boolean,
        val internet: Boolean,
        val localUdpPort: Int,
        val platform: Int = ANDROID_AGENT_PLATFORM,
        val version: Int = OPTIONS_VERSION_23,
        val captureCursor: Boolean = true,
        val formatLimit: VideoFormat = VideoFormat.AVC_420,
        val preferredFormat: VideoFormat = VideoFormat.AVC_420,
        val qualityLimit: VideoQuality = VideoQuality.FULL_HD,
        val frameRateLimit: Int = 60,
        val macKeyboard: Boolean = false,
        val cursorShape: Boolean = true,
        val capsLock: Boolean = false,
        val codecNegotiation: Boolean = true,
        val rttProbe: Boolean = true,
        val frameRateControl: Boolean = true,
        val adaptiveVideo: Boolean = true,
        val richMedia: Boolean = true,
        val extendedDesktop: Boolean = true
    )

    fun buildTakeoverRequest(): ByteArray = "takeover/req".toByteArray(Charsets.US_ASCII)

    /** 解析后的桌面端对 `'c'/'v'` 请求的响应。 */
    sealed interface HostReply {
        data class Ready(
            val hostUdpPort: Int,
            val peerOs: Int,
            val format: VideoFormat,
            val formatLimit: VideoFormat,
            val quality: VideoQuality,
            val qualityLimit: VideoQuality,
            val frameRate: Int,
            val frameRateLimit: Int,
            val captureCursor: Boolean,
            val interactive: Boolean,
            val extended: Boolean,
            val rich: Boolean,
            val adaptive: Boolean,
            val macKeyboard: Boolean,
            val cursorProtocol: Boolean,
            val rttProtocol: Boolean,
            val frameRateProtocol: Boolean,
            val codecProtocol: Boolean,
            val cursorShapeProtocol: Boolean,
            val capsLockProtocol: Boolean,
            val initialMediaPrefsProtocol: Boolean,
            val stopReasonProtocol: Boolean
        ) : HostReply

        data class AuthRequired(val mode: String, val retryAfterError: Boolean) : HostReply
        data class Busy(val holderName: String) : HostReply
        data class Denied(val reason: String) : HostReply
        data class Ended(val reason: String) : HostReply
        data object Interrupted : HostReply
    }

    /**
     * 按桌面端 `appendMediaOptions` 逻辑构造查看端请求消息。
     * 局域网：`op + 2B 大端本机 UDP 端口 [+ 1B 平台] + 选项`；
     * 公网：`op [+ 1B 平台] + 选项`（无 UDP 端口字段）。
     */
    fun buildViewerRequest(options: ViewerRequestOptions): ByteArray {
        val out = ByteArrayOutputStream()
        val extended = options.extendedDesktop
        val op = when {
            options.interactive -> if (extended) 'c' else 'C'
            else -> if (extended) 'v' else 'V'
        }
        out.write(op.code)
        if (!options.internet) {
            require(options.localUdpPort in 1..65535) { "本机 UDP 端口无效" }
            out.write(u16Be(options.localUdpPort))
        }
        if (options.interactive) out.write(options.platform and 0xff)
        if (options.version >= OPTIONS_VERSION_23) {
            out.write(23)
            out.write(if (options.captureCursor) 1 else 0)
            out.write(options.formatLimit.wireValue.toInt())
            out.write(options.preferredFormat.wireValue.toInt())
            out.write(options.qualityLimit.wireValue.toInt() and 0xff)
            out.write(options.frameRateLimit and 0xff)
        } else if (options.version >= 22) {
            out.write(22)
            out.write(if (options.captureCursor) 1 else 0)
            out.write(options.formatLimit.wireValue.toInt())
            out.write(options.preferredFormat.wireValue.toInt())
            out.write(options.qualityLimit.wireValue.toInt() and 0xff)
            out.write(options.frameRateLimit and 0xff)
        } else if (options.version >= 19 && options.codecNegotiation) {
            val version = if (options.capsLock && options.version >= 21) 21
            else if (options.cursorShape && options.version >= 20) 20
            else 19
            out.write(version)
            out.write(if (options.captureCursor) 1 else 0)
            out.write(options.formatLimit.wireValue.toInt())
            out.write(options.preferredFormat.wireValue.toInt())
        } else if (options.version >= 16 && options.cursorVisibilityCompat()) {
            val version = if (options.frameRateControl && options.version >= 18) 18
            else if (options.rttProbe && options.version >= 17) 17
            else 16
            out.write(version)
            out.write(if (options.captureCursor) 1 else 0)
        } else if (options.version >= 13 && options.richMedia) {
            val version = when {
                options.macKeyboard -> 15
                options.adaptiveVideo -> 14
                else -> 13
            }
            out.write(version)
        }
        return out.toByteArray()
    }

    // 兼容旧版本分支判断：cursorVisibility 在 v16 起存在，v23 路径不会走到这里。
    private fun ViewerRequestOptions.cursorVisibilityCompat(): Boolean = version in 16..18

    /**
     * 解析对端控制消息中的连接响应 / 访问验证 / 拒绝 / 结束标记。
     * 严格复刻桌面端 `DesktopSession::handle` 对 modern offer 的校验顺序与字段。
     */
    fun parseHostReply(
        data: ByteArray,
        internet: Boolean,
        interactive: Boolean,
        expectedFormatLimit: VideoFormat = VideoFormat.AVC_420,
        expectedQualityLimit: VideoQuality? = null,
        expectedFrameRateLimit: Int? = null
    ): HostReply? {
        if (data.isEmpty()) return null
        if (data.startsWithAscii("busy:")) {
            val holder = decodeUtf8Strict(data.copyOfRange(5, data.size)).orEmpty().trim()
            return HostReply.Busy(holder)
        }
        if (data.startsWithAscii("auth/req:") || data.startsWithAscii("auth/err:")) {
            val retry = data.startsWithAscii("auth/err:")
            val mode = decodeUtf8Strict(data.copyOfRange(9, data.size)) ?: return null
            if (mode != AccessModes.FIXED_PASSWORD && mode != AccessModes.ONE_TIME_PASSWORD) return null
            return HostReply.AuthRequired(mode, retry)
        }
        if (data.size == 1) {
            when (data[0].toInt().toChar()) {
                'N' -> return HostReply.Denied("对方拒绝了本次桌面请求。")
                'D' -> return HostReply.Interrupted
                'X' -> return HostReply.Ended("对方已结束本次桌面会话。")
            }
        }
        if (data[0] == 'X'.code.toByte()) {
            val reason = decodeUtf8Strict(data.copyOfRange(1, data.size)).orEmpty()
            return HostReply.Ended(reason.ifEmpty { "对方已结束本次桌面会话。" })
        }
        val op = data[0].toInt().toChar()
        val modern = op == 'v' || op == 'y' || op == 'c' || op == 'a'
        val controlOffer = op == 'C' || op == 'A' || op == 'c' || op == 'a'
        if (!modern) return null
        if (interactive != controlOffer) return null
        val osOffset = if (internet) 1 else 3
        val baseSize = osOffset + if (controlOffer) 1 else 0
        if (data.size < baseSize) return null
        // 局域网 v16–18 的两个字段依次为版本号、光标开关，公网仍要求完整的新版协商。
        val cursorOptions = !internet && data.size == baseSize + 2 &&
            (data[baseSize].toInt() and 0xff) in 16..18 && (data.last().toInt() and 0xff) <= 1
        val initialMediaPrefsOffer = data.size == baseSize + 6 &&
            (data[baseSize].toInt() and 0xff).let { it == 22 || it == 23 }
        val stopReasonOffer = initialMediaPrefsOffer && (data[baseSize].toInt() and 0xff) == 23
        val legacyCodecOffer = data.size == baseSize + 4 &&
            (data[baseSize].toInt() and 0xff) in 19..21
        val codecOffer = (initialMediaPrefsOffer || legacyCodecOffer) &&
            (data[baseSize + 1].toInt() and 0xff) <= 1 &&
            (data[baseSize + 2].toInt() and 0xff) <= VideoFormat.HEVC_444.wireValue.toInt() &&
            (data[baseSize + 3].toInt() and 0xff) <= (data[baseSize + 2].toInt() and 0xff)
        val cursorShapeOffer = codecOffer && (data[baseSize].toInt() and 0xff) >= 20
        val capsLockOffer = codecOffer && (data[baseSize].toInt() and 0xff) >= 21
        val frameRateOffer = codecOffer || (cursorOptions && (data[baseSize].toInt() and 0xff) == 18)
        val rttOffer = frameRateOffer || (cursorOptions && (data[baseSize].toInt() and 0xff) == 17)
        val cursorOffer = rttOffer || (cursorOptions && (data[baseSize].toInt() and 0xff) == 16)
        val v15 = data.size == baseSize + 1 && (data[data.size - 1].toInt() and 0xff) == 15
        // 查看端以 Android 独立平台号（3）接入；自身平台非 macOS 且对端为 macOS 时启用 macOS 键盘映射能力。
        val macKeysOffer = (cursorOffer || v15) && controlOffer &&
            ANDROID_AGENT_PLATFORM != DesktopOs.MACOS &&
            (data[osOffset].toInt() and 0xff) == DesktopOs.MACOS
        val adaptiveOffer = cursorOffer || macKeysOffer ||
            (data.size == baseSize + 1 && (data[baseSize].toInt() and 0xff) == 14)
        val richOffer = adaptiveOffer ||
            (data.size == baseSize + 1 && (data[baseSize].toInt() and 0xff) == 13)
        val requestedQuality = if (initialMediaPrefsOffer) {
            (data[baseSize + 4].toByte()) // qint8 线值
        } else VideoQuality.FULL_HD.wireValue
        val requestedFps = if (initialMediaPrefsOffer) data[baseSize + 5].toInt() and 0xff else 60
        val requestedQualityEnum = VideoQuality.fromWire(requestedQuality)
        if (data.size < baseSize || (!richOffer && data.size != baseSize) ||
            (initialMediaPrefsOffer && (requestedQualityEnum == null ||
                requestedQualityEnum < VideoQuality.HD || requestedQualityEnum > VideoQuality.UHD ||
                requestedFps !in listOf(30, 60, 120))) ||
            (controlOffer && (data[osOffset].toInt() and 0xff) != DesktopOs.MACOS &&
                (data[osOffset].toInt() and 0xff) != DesktopOs.WINDOWS)
        ) return null
        val hostUdpPort = if (internet) 0 else {
            if (data.size < 3) return null
            val port = data.readU16Be(1)
            if (port == 0) return null
            port
        }
        var format = VideoFormat.AVC_420
        var formatLimit = VideoFormat.AVC_420
        if (codecOffer) {
            formatLimit = VideoFormat.fromWire(data[baseSize + 2]) ?: return null
            format = VideoFormat.fromWire(data[baseSize + 3]) ?: return null
            if (formatLimit > expectedFormatLimit) return null
            if (format > formatLimit) return null
        }
        if (initialMediaPrefsOffer) {
            if (expectedQualityLimit != null && requestedQualityEnum != expectedQualityLimit) return null
            if (expectedFrameRateLimit != null && requestedFps != expectedFrameRateLimit) return null
        }
        val peerOs = if (controlOffer) data[osOffset].toInt() and 0xff else 0
        val captureCursor = !cursorOffer || (data[baseSize + 1].toInt() and 0xff) != 0
        val quality = requestedQualityEnum ?: VideoQuality.FULL_HD
        return HostReply.Ready(
            hostUdpPort = hostUdpPort,
            peerOs = peerOs,
            format = format,
            formatLimit = formatLimit,
            quality = quality,
            qualityLimit = quality,
            frameRate = requestedFps,
            frameRateLimit = requestedFps,
            captureCursor = captureCursor,
            interactive = controlOffer,
            extended = modern,
            rich = richOffer,
            adaptive = adaptiveOffer,
            macKeyboard = macKeysOffer,
            cursorProtocol = cursorOffer,
            rttProtocol = rttOffer,
            frameRateProtocol = frameRateOffer,
            codecProtocol = codecOffer,
            cursorShapeProtocol = cursorShapeOffer,
            capsLockProtocol = capsLockOffer,
            initialMediaPrefsProtocol = initialMediaPrefsOffer,
            stopReasonProtocol = stopReasonOffer
        )
    }

    /** 构造访问验证响应；秘密超过 200 字节或含 CR/LF 时返回 null。 */
    fun buildAuthResponse(secret: String): ByteArray? {
        if (secret.contains('\r') || secret.contains('\n')) return null
        val bytes = secret.toByteArray(Charsets.UTF_8)
        if (bytes.size > 200) return null
        return "auth/resp:".toByteArray(Charsets.US_ASCII) + bytes
    }

    fun buildQualityMessage(quality: VideoQuality): ByteArray =
        byteArrayOf('Q'.code.toByte(), quality.wireValue)

    fun buildFrameRateMessage(fps: Int): ByteArray {
        require(fps == 30 || fps == 60 || fps == 120) { "帧率仅支持 30/60/120" }
        return byteArrayOf('G'.code.toByte(), fps.toByte())
    }

    fun buildFormatMessage(format: VideoFormat): ByteArray =
        byteArrayOf('E'.code.toByte(), format.wireValue)

    /** 会话中请求切换编码：`['E', format.wireValue]`。 */
    fun buildCodecRequest(format: VideoFormat): ByteArray = buildFormatMessage(format)

    /** 解码失败时请求被控端降级编码：`['j', format.wireValue]`。 */
    fun buildCodecFallback(format: VideoFormat): ByteArray =
        byteArrayOf('j'.code.toByte(), format.wireValue)

    /** 构造动态码率上限请求：`['O', 'M', mbps]`；非法档位直接拒绝。 */
    fun buildBitrateLimitRequest(mbps: Int): ByteArray {
        require(isValidBitrateLimitMbps(mbps)) { "不支持的码率上限档位：$mbps" }
        return byteArrayOf('O'.code.toByte(), 'M'.code.toByte(), mbps.toByte())
    }

    /** 解析动态码率上限确认帧：`['O', 'm', mbps]`，非法帧或非法档位返回 null。 */
    fun parseBitrateLimitAck(frame: ByteArray): Int? {
        if (frame.size != 3) return null
        if (frame[0] != 'O'.code.toByte() || frame[1] != 'm'.code.toByte()) return null
        val mbps = frame[2].toInt() and 0xFF
        return if (isValidBitrateLimitMbps(mbps)) mbps else null
    }

    /** 解析被控端编码切换确认帧：`['e', active, preferred]`，非法帧返回 null。 */
    fun parseCodecAck(frame: ByteArray): Pair<VideoFormat, VideoFormat>? {
        if (frame.size != 3 || frame[0] != 'e'.code.toByte()) return null
        val active = VideoFormat.fromWire(frame[1]) ?: return null
        val preferred = VideoFormat.fromWire(frame[2]) ?: return null
        if (preferred.wireValue < active.wireValue) return null
        return active to preferred
    }

    fun buildChooseDisplayMessage(displayId: Long): ByteArray =
        byteArrayOf('S'.code.toByte()) + u64Be(displayId)

    fun buildDisplayAck(boundary: Int): ByteArray =
        byteArrayOf('R'.code.toByte()) + u32Be(boundary)

    fun buildSoundMessage(soundId: Int): ByteArray =
        byteArrayOf('U'.code.toByte()) + u32Be(soundId)

    fun buildRttProbeMessage(token: Int): ByteArray =
        byteArrayOf('k'.code.toByte()) + u32Be(token)

    fun buildPointerRtcp(moveFrame14: ByteArray): ByteArray? {
        if (moveFrame14.size != 14) return null
        val out = ByteArray(28)
        out[0] = 0x80.toByte()
        out[1] = 204.toByte()
        writeU16Be(out, 2, 6)
        writeU32Be(out, 4, ProtocolConstants.VIEWER_SSRC)
        "WMI4".toByteArray(Charsets.US_ASCII).copyInto(out, 8)
        moveFrame14.copyInto(out, 12)
        return out
    }

    fun buildPliRtcp(): ByteArray {
        val out = ByteArray(12)
        out[0] = 0x81.toByte()
        out[1] = 206.toByte()
        writeU16Be(out, 2, 2)
        writeU32Be(out, 4, ProtocolConstants.VIEWER_SSRC)
        writeU32Be(out, 8, ProtocolConstants.VIDEO_SSRC)
        return out
    }

    /** 与桌面端的通用 NACK 一致。首个缺包用 PID，后续 16 个序号用位图表示。 */
    fun buildNackRtcp(baseSequence: Int, mask: Int): ByteArray {
        require(baseSequence in 0..0xffff && mask in 0..0xffff) { "无效的重传序号或位图" }
        val out = ByteArray(16)
        out[0] = 0x81.toByte()
        out[1] = 205.toByte()
        writeU16Be(out, 2, 3)
        writeU32Be(out, 4, ProtocolConstants.VIEWER_SSRC)
        writeU32Be(out, 8, ProtocolConstants.VIDEO_SSRC)
        writeU16Be(out, 12, baseSequence)
        writeU16Be(out, 14, mask)
        return out
    }

    fun buildReceiverReport(seqHighest: Int, fractionLost: Int, jitter: Int): ByteArray {
        val out = ByteArray(32)
        out[0] = 0x81.toByte()
        out[1] = 201.toByte()
        writeU16Be(out, 2, 7)
        writeU32Be(out, 4, ProtocolConstants.VIEWER_SSRC)
        writeU32Be(out, 8, ProtocolConstants.VIDEO_SSRC)
        writeU32Be(out, 12, ((fractionLost and 0xff) shl 24) or 0)
        writeU16Be(out, 18, seqHighest and 0xffff)
        writeU32Be(out, 20, jitter)
        return out
    }

    /** 公网数据通道绑定值：SHA-256("wan/data/" + 32B 会话绑定 + 16B token)。 */
    fun wanDataBinding(binding: ByteArray, token: ByteArray): ByteArray {
        require(binding.size == 32 && token.size == 16) { "数据通道绑定参数无效" }
        val digest = MessageDigest.getInstance("SHA-256")
        digest.update("wan/data/".toByteArray(Charsets.US_ASCII))
        digest.update(binding)
        digest.update(token)
        return digest.digest()
    }

    /** 构造结束消息（版本 23 可在 'X' 后附带完整 UTF-8 原因，最多 254 字节）。 */
    fun buildStopMessage(reason: String = ""): ByteArray {
        if (reason.isEmpty()) return byteArrayOf('X'.code.toByte())
        val utf8 = reason.toByteArray(Charsets.UTF_8)
        var cut = minOf(utf8.size, 254)
        while (cut > 0 && decodeUtf8Strict(utf8.copyOfRange(0, cut)) == null) cut--
        return byteArrayOf('X'.code.toByte()) + utf8.copyOfRange(0, cut)
    }

    /**
     * 解析显示器列表条目 `'d'`：id(8) + width(2) + height(2) + primary(1) + name(UTF-8)。
     */
    fun parseDisplayEntry(frame: ByteArray): RemoteDisplay? {
        if (frame.size < 14 || frame[0] != 'd'.code.toByte()) return null
        val id = frame.readU64Be(1)
        val width = frame.readU16Be(9)
        val height = frame.readU16Be(11)
        val primary = frame[13].toInt() != 0
        if (id == 0L || width <= 0 || height <= 0) return null
        val name = decodeUtf8Strict(frame.copyOfRange(14, frame.size)).orEmpty()
        return RemoteDisplay(id, name.take(55), width, height, primary)
    }

    /** 解析切换显示器消息 `'T'`/`'t'`：id(8) + boundary(4)。 */
    fun parseDisplaySwitch(frame: ByteArray): Pair<Long, Int>? {
        if (frame.size != 13) return null
        val op = frame[0].toInt().toChar()
        if (op != 'T' && op != 't') return null
        val id = frame.readU64Be(1)
        val boundary = frame.readI32Be(9)
        if (id == 0L) return null
        return id to boundary
    }

    private fun ByteArray.startsWithAscii(prefix: String): Boolean {
        val bytes = prefix.toByteArray(Charsets.US_ASCII)
        if (size < bytes.size) return false
        for (i in bytes.indices) if (this[i] != bytes[i]) return false
        return true
    }
}
