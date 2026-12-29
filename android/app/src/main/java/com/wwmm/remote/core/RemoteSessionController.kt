package com.wwmm.remote.core

import android.graphics.Bitmap
import android.view.Surface
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.NonCancellable
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.channels.Channel
import kotlinx.coroutines.channels.ReceiveChannel
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableSharedFlow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.SharedFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asSharedFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.collect
import kotlinx.coroutines.flow.combine
import kotlinx.coroutines.flow.filterNotNull
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.flow.mapNotNull
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.selects.select
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext
import kotlinx.coroutines.withTimeoutOrNull
import java.io.ByteArrayOutputStream
import java.io.IOException
import java.io.InputStream
import java.io.OutputStream
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.Socket
import java.nio.charset.StandardCharsets
import java.security.SecureRandom

/** 桌面端可能省略接管方名称，两种停止帧都不能触发自动重连。 */
internal fun isTakeoverStopReason(reason: String): Boolean =
    reason.startsWith("当前连接已被") && reason.endsWith("强制接管并断开。")

/**
 * 端到端远控会话控制器。
 *
 * 负责：
 * - 连接选路：局域网 `"WMV3"` TCP + TLS 1.3 RPK 直连（3.5 秒连接/握手超时），
 *   失败且账号设备在线时无缝降级到 Go 辅助进程公网通道（P2P 直连或加密中继）；
 * - 桌面控制协议：请求 `'c'/'v'` + 选项版本 23、访问验证 `auth/req`/`auth/err`/`auth/resp`、
 *   显示器 `L/d/l/T/t/S/R`、画质 `Q/q`、帧率 `G/g`、心跳 `K`、RTT `k/r`、音频 `U`；
 * - SRTP：导出 60B 视频密钥（前 30B 接收、后 30B 发送 RTCP）与 30B 音频密钥；
 * - 媒体：H.264/HEVC 重组、MediaCodec 硬解、Opus 音频解码播放；
 * - 剪贴板/文件：会话绑定数据 TLS 通道与协议状态提示；
 * - 资源释放：所有 TLS/SRTP/Opus/Socket/MediaCodec/AudioTrack/协程零泄漏释放，
 *   公网会话结束时通知 Go 侧 `stop`。
 */
class RemoteSessionController(
    private val identityStore: DeviceIdentityStore,
    private val networkBridge: NetworkBridge,
    private val devices: StateFlow<List<MergedDevice>>? = null,
    /** 本机 H.265 解码能力探测入口，默认调用 VideoDecoder；单测可注入固定结果。 */
    private val hevcSupportProvider: () -> Boolean = { VideoDecoder.supportsHevcDecoding() }
) {
    companion object {
        private const val LAN_TIMEOUT_MS = 3500L
        private const val WAN_CONNECT_TIMEOUT_MS = 20_000L
        private const val WAN_TLS_TIMEOUT_MS = 10_000L
        private const val DATA_CHANNEL_TLS_TIMEOUT_MS = 8000L
        private const val WAITING_TIMEOUT_MS = 45_000L
        private const val AUTH_TIMEOUT_MS = 60_000L
        private const val HEARTBEAT_FAST_MS = 900L
        private const val HEARTBEAT_SLOW_MS = 2500L
        private const val DIRECT_TIMEOUT_MS = 3000L
        private const val LAN_TIMEOUT_HEARTBEAT_MS = 4500L
        private const val WAN_TIMEOUT_HEARTBEAT_MS = 14_000L
        private const val RTT_INTERVAL_MS = 2000L
        private const val MAINTENANCE_TICK_MS = 200L
        private const val MEDIA_POLL_MS = 10L
        private const val DISPLAY_LIMIT = 32
        private const val MAX_FRAMES = 4096

        /** 将 Go connected 事件路由映射为界面路径类型；固定端口直连按互联网直连展示。 */
        internal fun routeKindForCall(call: ConnectedCall): ConnectionRouteKind = when {
            call.isRelay -> ConnectionRouteKind.INTERNET_RELAY
            call.isDirectPort -> ConnectionRouteKind.INTERNET_DIRECT_PORT
            else -> ConnectionRouteKind.INTERNET_P2P
        }
    }

    /** 会话结束原因（内部传递）。 */
    private data class SessionEnd(
        val reason: String,
        val canRetry: Boolean,
        val transportLost: Boolean,
        val userInitiated: Boolean,
        val isBusy: Boolean = false,
        val busyHolder: String = ""
    )

    private class SessionAbort(val end: SessionEnd) : Exception(end.reason)

    /** TLS 通道 IO 结果：状态码与本次解密出的完整应用帧。 */
    private data class TlsIoResult(val status: Int, val frames: List<ByteArray>)

    /**
     * 封装单个 TLS 内存 BIO 会话与长度前缀应用帧：
     * 控制通道 1 字节长度（<=255），数据通道 2 字节大端长度（<=16384+64）。
     */
    private class TlsChannelIo(
        private val session: TlsRpkSession,
        private val prefixLength: Int,
        private val maxFrameBytes: Int,
        private val writeWire: suspend (ByteArray) -> Unit
    ) {
        private val mutex = Mutex()
        private val clearBuffer = ByteArrayOutputStream()
        private var protocolError = false

        suspend fun startHandshake(): TlsIoResult = mutex.withLock {
            if (protocolError) return@withLock TlsIoResult(TlsRpkSession.FEED_ERROR, emptyList())
            val status = session.feed(ByteArray(0))
            if (!flushLocked()) return@withLock TlsIoResult(TlsRpkSession.FEED_ERROR, emptyList())
            TlsIoResult(status, emptyList())
        }

        suspend fun receive(wire: ByteArray): TlsIoResult = mutex.withLock {
            if (protocolError) return@withLock TlsIoResult(TlsRpkSession.FEED_ERROR, emptyList())
            val status = session.feed(wire)
            val flushed = flushLocked()
            if (!flushed) {
                protocolError = true
                return@withLock TlsIoResult(TlsRpkSession.FEED_ERROR, emptyList())
            }
            val frames = if (status >= 0) extractFramesLocked() else emptyList()
            TlsIoResult(status, frames)
        }

        suspend fun sendFrame(payload: ByteArray): Boolean = mutex.withLock {
            if (protocolError || payload.isEmpty() || payload.size > maxFrameBytes) return@withLock false
            val framed = if (prefixLength == 1) {
                byteArrayOf(payload.size.toByte()) + payload
            } else {
                u16Be(payload.size) + payload
            }
            // 主线程的按键和剪贴板操作可能直接到达这里。先持锁定序，再切到 IO 线程写入完整帧。
            withContext(Dispatchers.IO) {
                session.writeClear(framed) && flushLocked()
            }
        }

        private suspend fun flushLocked(): Boolean {
            while (true) {
                val outgoing = session.drainOutgoing()
                if (outgoing.isEmpty()) return true
                var offset = 0
                while (offset < outgoing.size) {
                    val chunkSize = minOf(4096, outgoing.size - offset)
                    val chunk = outgoing.copyOfRange(offset, offset + chunkSize)
                    try {
                        writeWire(chunk)
                    } catch (_: Throwable) {
                        protocolError = true
                        return false
                    }
                    offset += chunkSize
                }
            }
        }

        private fun extractFramesLocked(): List<ByteArray> {
            val clear = session.readClear()
            if (clear.isNotEmpty()) {
                if (clearBuffer.size() + clear.size > 98304) {
                    protocolError = true
                    clearBuffer.reset()
                    return emptyList()
                }
                clearBuffer.write(clear)
            }
            val frames = mutableListOf<ByteArray>()
            while (true) {
                val all = clearBuffer.toByteArray()
                if (all.size < prefixLength) break
                val length = if (prefixLength == 1) {
                    all[0].toInt() and 0xff
                } else {
                    all.readU16Be(0)
                }
                if (length <= 0 || length > maxFrameBytes) {
                    protocolError = true
                    clearBuffer.reset()
                    break
                }
                if (all.size < prefixLength + length) break
                frames += all.copyOfRange(prefixLength, prefixLength + length)
                clearBuffer.reset()
                if (all.size > prefixLength + length) {
                    clearBuffer.write(all, prefixLength + length, all.size - prefixLength - length)
                }
            }
            return frames
        }
    }

    private val internalScope = CoroutineScope(SupervisorJob() + Dispatchers.IO)
    private val stateLock = Any()
    // 控制通道切屏时的时间戳边界和解码器刷新，必须与媒体通道的送帧串行。
    private val videoLock = Any()
    private val sessionMutex = Mutex()
    private val clipboardMutex = Mutex()
    private val random = SecureRandom()

    private val _uiState = MutableStateFlow(RemoteSessionUiState())
    val uiState: StateFlow<RemoteSessionUiState> = _uiState.asStateFlow()

    private val _notices = MutableSharedFlow<SessionNotice>(extraBufferCapacity = 64)
    val notices: SharedFlow<SessionNotice> = _notices.asSharedFlow()

    private data class ClipboardDelivery(val generation: Long, val text: String)

    private val clipboardGeneration = java.util.concurrent.atomic.AtomicLong()
    private val _clipboardText = MutableSharedFlow<ClipboardDelivery>(extraBufferCapacity = 16)
    // UI 恢复收集前可能已关掉同步或切换设备，已排队的旧内容不得写入系统剪贴板。
    val clipboardText = _clipboardText.mapNotNull { delivery ->
        delivery.text.takeIf { delivery.generation == clipboardGeneration.get() && clipboardActive() }
    }

    private val _safetyAlerts = MutableSharedFlow<String>(extraBufferCapacity = 16)
    val safetyAlerts: SharedFlow<String> = _safetyAlerts.asSharedFlow()

    private val _fileStatus = MutableStateFlow(FileTransferStatus())
    val fileStatus: StateFlow<FileTransferStatus> = _fileStatus.asStateFlow()

    @Volatile
    private var sessionJob: Job? = null
    @Volatile
    private var sessionEpoch: Long = 0L
    @Volatile
    private var activeAbort: CompletableDeferred<SessionEnd>? = null
    @Volatile
    private var stopRequested: Boolean = false
    private var sessionChildren: Job? = null
    @Volatile
    private var sessionScope: CoroutineScope? = null

    @Volatile
    private var currentSurface: Surface? = null
    @Volatile
    private var lastDevice: MergedDevice? = null
    @Volatile
    private var lastViewOnly: Boolean = false
    @Volatile
    private var lastAccountUser: String? = null
    @Volatile
    private var viewingSinceNanos: Long = 0L

    // 会话级资源
    @Volatile
    private var controlTls: TlsRpkSession? = null
    @Volatile
    private var controlIo: TlsChannelIo? = null
    @Volatile
    private var controlSocket: Socket? = null
    @Volatile
    private var controlTlsReady: Boolean = false
    @Volatile
    private var controlAuthenticated: Boolean = false
    @Volatile
    private var controlAwaitBind: Boolean = false
    @Volatile
    private var controlAuthSignal: CompletableDeferred<Unit>? = null
    @Volatile
    private var wanBindBytes: ByteArray? = null

    @Volatile
    private var dataTls: TlsRpkSession? = null
    @Volatile
    private var dataIo: TlsChannelIo? = null
    @Volatile
    private var dataSocket: Socket? = null
    @Volatile
    private var dataJob: Job? = null
    @Volatile
    private var dataToken: ByteArray? = null
    @Volatile
    private var wanDataIncoming: Channel<ByteArray>? = null
    @Volatile
    private var dataReady: Boolean = false
    @Volatile
    private var dataAuthenticated: Boolean = false
    @Volatile
    private var dataBound: Boolean = false
    @Volatile
    private var dataLocalClip: Boolean = false
    @Volatile
    private var dataPeerClip: Boolean = false

    @Volatile
    private var udpSocket: DatagramSocket? = null
    @Volatile
    private var remoteUdpAddress: InetAddress? = null
    @Volatile
    private var remoteUdpPort: Int = 0

    @Volatile
    private var videoSrtp: SrtpSession? = null
    @Volatile
    private var feedbackSrtp: SrtpSession? = null
    @Volatile
    private var audioSrtp: SrtpSession? = null
    @Volatile
    private var decoder: VideoDecoder? = null
    @Volatile
    private var audioPlayer: AudioPlayer? = null

    @Volatile
    private var devicePublicKey: ByteArray = ByteArray(0)
    @Volatile
    private var devicePublicKeyHex: String = ""
    @Volatile
    private var localPublicKey: ByteArray = ByteArray(0)
    @Volatile
    private var localSeed: ByteArray = ByteArray(0)
    @Volatile
    private var wanSid: String? = null
    @Volatile
    private var wanBinding: ByteArray? = null
    @Volatile
    private var interactive: Boolean = false
    @Volatile
    private var internet: Boolean = false
    @Volatile
    private var routeKind: ConnectionRouteKind = ConnectionRouteKind.LAN_DIRECT
    @Volatile
    private var requestedVersion: Int = 23
    @Volatile
    private var expectedFormatLimit: VideoFormat = VideoFormat.AVC_420
    @Volatile
    private var localHevcSupported: Boolean = false
    @Volatile
    private var negotiatedFormatLimit: VideoFormat = VideoFormat.AVC_420
    @Volatile
    private var activeFormat: VideoFormat = VideoFormat.AVC_420
    @Volatile
    private var hevcSupported: Boolean = false
    @Volatile
    private var bitrateControlSupported: Boolean = false
    @Volatile
    private var bitrateLimitMbps: Int = 0
    @Volatile
    private var codecFallbackPending: Boolean = false
    @Volatile
    private var requestedCodec: VideoCodec? = null
    @Volatile
    private var expectedQualityLimit: VideoQuality = VideoQuality.FULL_HD
    @Volatile
    private var expectedFrameRateLimit: Int = 60
    @Volatile
    private var negotiatedQualityLimit: VideoQuality = VideoQuality.FULL_HD
    @Volatile
    private var negotiatedFrameRateLimit: Int = 60
    @Volatile
    private var adaptiveVideo: Boolean = true
    @Volatile
    private var richMedia: Boolean = true
    @Volatile
    private var extendedDesktop: Boolean = true
    @Volatile
    private var rttProtocol: Boolean = false
    @Volatile
    private var frameRateProtocol: Boolean = false
    @Volatile
    private var codecProtocol: Boolean = false
    @Volatile
    private var cursorProtocol: Boolean = false
    @Volatile
    private var cursorShapeProtocol: Boolean = false
    @Volatile
    private var capsLockProtocol: Boolean = false
    @Volatile
    private var initialMediaPrefsProtocol: Boolean = false
    @Volatile
    private var stopReasonProtocol: Boolean = false

    // 媒体与输入状态
    @Volatile
    private var videoDecoderConfigured: Boolean = false
    @Volatile
    private var displayReady: Boolean = true
    @Volatile
    private var needDisplayIdr: Boolean = false
    @Volatile
    private var displayBoundary: Int = 0
    @Volatile
    private var listingDisplays: Boolean = false
    private val announcedDisplays = mutableListOf<RemoteDisplay>()

    @Volatile
    private var pointerSender: PointerSender? = null
    private val cursorLock = Any()
    private var cursorReceiver: CursorShapeReceiver<Bitmap>? = null
    private val _cursorShape = MutableStateFlow<CursorShape<Bitmap>?>(null)
    val cursorShape: StateFlow<CursorShape<Bitmap>?> = _cursorShape.asStateFlow()

    @Volatile
    private var localSound: Int = 0
    @Volatile
    private var peerSound: Int = 0
    @Volatile
    private var lastAuthMode: String = ""
    @Volatile
    private var lastSubmittedPassword: String? = null
    @Volatile
    private var lastRememberPassword: Boolean = false
    @Volatile
    private var authRetryUsedForFixed: Boolean = false

    // 心跳/RTT/统计
    @Volatile
    private var lastSeenNanos: Long = 0L
    @Volatile
    private var lastKeepaliveNanos: Long = 0L
    @Volatile
    private var phaseDeadlineNanos: Long = 0L
    @Volatile
    private var pendingRttToken: Int = -1
    @Volatile
    private var rttSentNanos: Long = 0L
    @Volatile
    private var rttSequence: Int = 0
    @Volatile
    private var lastPliNanos: Long = 0L
    @Volatile
    private var maintenanceStarted: Boolean = false
    @Volatile
    private var mediaStarted: Boolean = false
    @Volatile
    private var lanReaderActive: Boolean = false

    private val framesCounter = java.util.concurrent.atomic.AtomicLong(0)
    private val bytesCounter = java.util.concurrent.atomic.AtomicLong(0)
    @Volatile
    private var lastStatsNanos: Long = 0L

    // 剪贴板状态（由 clipboardMutex 保护）
    private var clipboardRevision: Long = 0L
    private var clipboardWriterKey: ByteArray = ByteArray(0)
    private var clipboardPendingRevision: Long = 0L
    private var clipboardReceivingRevision: Long = 0L
    private var clipboardExpectedBytes: Int = 0
    private val clipboardIncoming = ByteArrayOutputStream()
    private var clipboardPendingData: ByteArray? = null
    private var clipboardPendingOffset: Int = 0
    private var clipboardReceivingImage: Boolean = false

    private var fileTransferId: ByteArray? = null
    private var fileTransferReceiving: Boolean = false
    private var fileTransferName: String = ""
    private var fileTransferTotal: Long = 0L
    private var fileTransferProgress: Long = 0L

    init {
        val prefs = identityStore.snapshot().preferences
        _uiState.value = _uiState.value.copy(
            touchMode = prefs.defaultTouchMode,
            clipboardSyncEnabled = prefs.autoClipboard
        )
    }

    /** 设置解码输出 Surface（折叠屏/悬停切换时可在运行时热切换）。 */
    fun setSurface(surface: Surface?) {
        val target = synchronized(videoLock) {
            currentSurface = surface
            decoder
        }
        target?.setSurface(surface)
    }

    /** 发起远控会话（viewOnly 为 true 时仅观看不发输入）。 */
    fun connect(device: MergedDevice, viewOnly: Boolean = false, forceTakeover: Boolean = false) {
        if (device.publicKey.size != 32 || device.publicKeyHex.length != 64) {
            updateState { it.copy(phase = SessionPhase.Interrupted("设备身份无效。", false)) }
            return
        }
        lastDevice = device
        lastAccountUser = identityStore.snapshot().account?.userId
        lastViewOnly = viewOnly
        stopRequested = false
        val epoch = ++sessionEpoch
        // 连续切换三台设备时，中间任务可能尚未启动便被取消。清理完上一会话才可复用资源。
        sessionJob?.cancel()
        sessionJob = internalScope.launch {
            sessionMutex.withLock {
                if (epoch == sessionEpoch) runWithRecovery(device, viewOnly, epoch, forceTakeover)
            }
        }
    }

    /** 仅允许从占用确认页发起一次接管，立即切换状态以防重复点击。 */
    fun confirmForceConnect() {
        val device = lastDevice ?: return
        if (uiState.value.phase !is SessionPhase.BusyConfirm) return
        updateState { it.copy(phase = SessionPhase.Connecting) }
        connect(device, lastViewOnly, forceTakeover = true)
    }

    fun cancelBusyConfirm() {
        if (uiState.value.phase !is SessionPhase.BusyConfirm) return
        disconnect()
        // 占用提示出现时，会话任务已完成清理，不再有协程负责恢复空闲态。
        applyFinalState(SessionEnd("", false, false, true))
    }

    /** 重试最近一次会话。 */
    fun retry() {
        val device = lastDevice ?: return
        if ((uiState.value.phase as? SessionPhase.Interrupted)?.canRetry != true) return
        val latest = if (devices == null) device else device.recoveryTarget(
            devices.value, identityStore.snapshot(), networkBridge.accountState.value.phase == AccountPhase.ONLINE,
            lastAccountUser, lastViewOnly
        )
        if (latest != null) connect(latest, lastViewOnly)
        else updateState { it.copy(phase = SessionPhase.Interrupted("设备当前不可连接。", true)) }
    }

    /** 用户主动断开并释放全部资源。 */
    fun disconnect() {
        stopRequested = true
        val abort = activeAbort
        if (abort != null && !abort.isCompleted) {
            abort.complete(SessionEnd("本次桌面会话已结束。", false, false, true))
        }
        sessionJob?.cancel()
    }

    /** 释放控制器内部协程；应在 Activity 销毁时调用。 */
    fun close() {
        disconnect()
        internalScope.cancel()
    }

    /**
     * 提交访问密码（仅 PasswordRequired 阶段有效）。
     * @param remember 仅固定安全密码在鉴权通过后记住；一次性动态密码绝不记住。
     */
    fun submitAccessPassword(secret: String, remember: Boolean = true) {
        val phase = uiState.value.phase as? SessionPhase.PasswordRequired ?: return
        val valid = secret.toByteArray(Charsets.UTF_8).size <= 200 && !secret.contains('\r') && !secret.contains('\n')
        if (!valid) {
            _notices.tryEmit(SessionNotice.Info("访问密码格式无效。"))
            return
        }
        val response = RemoteProtocol.buildAuthResponse(secret) ?: return
        sessionScope?.launch {
            val io = controlIo
            if (io == null || !controlAuthenticated) {
                requestEnd(SessionEnd("桌面连接已断开。", true, true, false))
                return@launch
            }
            if (!io.sendFrame(response)) {
                requestEnd(SessionEnd("桌面连接已断开。", true, true, false))
                return@launch
            }
            lastAuthMode = phase.mode
            lastSubmittedPassword = secret
            // 只有固定密码且用户勾选记住时才在鉴权成功后持久化，一次性密码始终不记住。
            lastRememberPassword = phase.mode == AccessModes.FIXED_PASSWORD && remember
            updateState { it.copy(phase = SessionPhase.WaitingApproval) }
            lastSeenNanos = System.nanoTime()
            phaseDeadlineNanos = System.nanoTime() + AUTH_TIMEOUT_MS * 1_000_000L
        }
    }

    /** 切换画质（HD/FullHD/QHD/UHD）。 */
    suspend fun chooseQuality(quality: VideoQuality) {
        if (quality < VideoQuality.HD || quality > VideoQuality.UHD) return
        val state = uiState.value
        if (state.phase != SessionPhase.Viewing || state.viewOnly || !richMedia) return
        if (quality == negotiatedQualityLimit) return
        sendControl(RemoteProtocol.buildQualityMessage(quality))
    }

    /** 切换目标帧率（30/60/120）。 */
    suspend fun chooseFrameRate(fps: Int) {
        if (fps != 30 && fps != 60 && fps != 120) return
        if (uiState.value.phase != SessionPhase.Viewing || !frameRateProtocol) return
        sendControl(RemoteProtocol.buildFrameRateMessage(fps))
    }

    /** 切换编解码格式（Android 仅支持 H.264 420 与 HEVC 420 协商）。 */
    suspend fun chooseVideoFormat(format: VideoFormat) {
        if (format.chroma != VideoChroma.YUV420) return
        chooseVideoCodec(format.codec)
    }

    /**
     * 会话中实时切换视频编码（H.264 / H.265）。
     * 仅在连接中、非仅观看、目标格式处于协商允许范围内时发送 'E' 请求。
     */
    suspend fun chooseVideoCodec(codec: VideoCodec) {
        val state = uiState.value
        if (state.phase != SessionPhase.Viewing || state.viewOnly || !codecProtocol) return
        val target = when (codec) {
            VideoCodec.H264 -> VideoFormat.AVC_420
            VideoCodec.HEVC -> {
                if (!hevcSupported) return
                VideoFormat.HEVC_420
            }
        }
        if (target.wireValue > negotiatedFormatLimit.wireValue) return
        if (target == activeFormat) return
        requestedCodec = codec
        codecFallbackPending = false
        if (!sendControl(RemoteProtocol.buildCodecRequest(target))) {
            requestedCodec = activeFormat.codec
        }
    }

    /**
     * 会话中调整视频码率上限（0=自动，合法档位 4/8/15/30 Mbps）。
     * 仅在连接中且对端已确认支持动态码率控制时发送 'O' 'M' 请求。
     */
    suspend fun chooseBitrateLimitMbps(mbps: Int) {
        if (!isValidBitrateLimitMbps(mbps)) return
        if (uiState.value.phase != SessionPhase.Viewing) return
        if (!bitrateControlSupported) return
        if (mbps == bitrateLimitMbps) return
        sendControl(RemoteProtocol.buildBitrateLimitRequest(mbps))
    }

    /** 切换远端显示器。 */
    suspend fun chooseDisplay(displayId: Long) {
        val state = uiState.value
        if (state.phase != SessionPhase.Viewing || !extendedDesktop) return
        if (!displayReady || displayId == state.stats.selectedDisplayId) return
        if (state.remoteDisplays.none { it.id == displayId }) return
        val targetDisplay = state.remoteDisplays.firstOrNull { it.id == displayId }
        if (interactive) sendReset()
        synchronized(videoLock) {
            displayReady = false
            needDisplayIdr = false
        }
        if (!sendControl(RemoteProtocol.buildChooseDisplayMessage(displayId))) {
            requestEnd(SessionEnd("无法切换显示器。", true, true, false))
        } else {
            updateState { current ->
                current.copy(
                    stats = current.stats.copy(selectedDisplayId = displayId).sanitized(),
                    remoteDisplays = current.remoteDisplays,
                    // 切换显示器时同步目标分辨率，等待首帧到达后由解码器校正。
                    videoWidth = targetDisplay?.width ?: current.videoWidth,
                    videoHeight = targetDisplay?.height ?: current.videoHeight
                )
            }
        }
    }

    /** 切换触控模式（阶段 3 界面手势映射使用）。 */
    fun setTouchMode(mode: TouchMode) {
        updateState { it.copy(touchMode = mode) }
    }

    /** 开启/关闭剪贴板同步。 */
    suspend fun setClipboardSyncEnabled(enabled: Boolean) {
        val io = dataIo
        updateState { it.copy(clipboardSyncEnabled = enabled) }
        // 写协程可能正持锁等待网络，先使在途任务失效，防止快速重新开启后继续发送。
        if (!enabled) clipboardGeneration.incrementAndGet()
        clipboardMutex.withLock {
            if (io !== dataIo) return
            if (!enabled) clearClipboardStateLocked()
            if (io == null || !dataBound || enabled != uiState.value.clipboardSyncEnabled) return
            dataLocalClip = enabled
            val message = if (enabled) "E" else "e"
            if (!io.sendFrame(message.toByteArray(Charsets.US_ASCII)) && io === dataIo) {
                closeDataChannel("剪贴板连接已中断。")
            }
        }
    }

    /** 开启/关闭系统音频（发送 `U` 声音流 ID 并管理 AudioPlayer）。 */
    suspend fun setAudioEnabled(enabled: Boolean) {
        if (uiState.value.phase != SessionPhase.Viewing || !richMedia) return
        if ((localSound != 0) == enabled) return
        val id = if (enabled) randomOddSoundId() else 0
        localSound = id
        if (enabled) {
            ensureAudioPlayer()
        } else {
            closeAudioPlayer()
        }
        updateMetrics { it.copy(audioEnabled = enabled) }
        if (!sendControl(RemoteProtocol.buildSoundMessage(id))) {
            requestEnd(SessionEnd("声音控制连接已断开。", true, true, false))
        }
    }

    private fun clipboardActive(): Boolean =
        dataBound && dataLocalClip && dataPeerClip && uiState.value.clipboardSyncEnabled

    /** 发送剪贴板文字（数据通道已就绪且双方均开启剪贴板时）。 */
    suspend fun sendClipboardText(text: String): Boolean {
        val bytes = text.toByteArray(Charsets.UTF_8)
        if (bytes.size > RemoteProtocol.MAX_CLIPBOARD_TEXT_BYTES) {
            _notices.tryEmit(SessionNotice.Info("文字超过 1 MiB，无法通过剪贴板发送。"))
            return false
        }
        val io = dataIo
        val generation = clipboardGeneration.get()
        return clipboardMutex.withLock {
            if (io == null || io !== dataIo || generation != clipboardGeneration.get() || !clipboardActive()) {
                _notices.tryEmit(SessionNotice.Info("剪贴板同步尚未就绪。"))
                return@withLock false
            }
            // 整段文本只发送到发起时的通道，换设备或关闭同步时停止剩余分片。
            suspend fun send(frame: ByteArray): Boolean =
                io === dataIo && generation == clipboardGeneration.get() && clipboardActive() && io.sendFrame(frame)

            if (clipboardPendingRevision != 0L) {
                send("w".toByteArray(Charsets.US_ASCII) + u64Be(clipboardPendingRevision))
                clipboardPendingRevision = 0L
                clipboardPendingData = null
            }
            if (clipboardReceivingRevision != 0L) {
                send("x".toByteArray(Charsets.US_ASCII) + u64Be(clipboardReceivingRevision))
                clipboardReceivingRevision = 0L
                clipboardIncoming.reset()
            }
            clipboardRevision += 1
            val revision = clipboardRevision
            clipboardWriterKey = localPublicKey.copyOf()
            clipboardPendingRevision = revision
            clipboardPendingData = bytes
            clipboardPendingOffset = 0
            val header = byteArrayOf('b'.code.toByte()) + u64Be(revision) + u32Be(bytes.size)
            if (!send(header)) {
                clipboardPendingRevision = 0L
                clipboardPendingData = null
                return@withLock false
            }
            val chunkSize = RemoteProtocol.DATA_CHUNK_BYTES
            var offset = 0
            while (offset < bytes.size) {
                val partSize = minOf(chunkSize, bytes.size - offset)
                val part = bytes.copyOfRange(offset, offset + partSize)
                if (!send(byteArrayOf('t'.code.toByte()) + u64Be(revision) + part)) {
                    clipboardPendingRevision = 0L
                    clipboardPendingData = null
                    return@withLock false
                }
                offset += partSize
                clipboardPendingOffset = offset
            }
            true
        }
    }

    /** 取消/拒收当前文件传输提议或进行中的传输。 */
    suspend fun cancelFileTransfer() {
        val id = fileTransferId ?: return
        sendDataFrame("X".toByteArray(Charsets.US_ASCII) + id)
        clearFileStatus(notice = "已取消文件传输。")
    }

    // ============================ 输入事件发送 ============================

    fun sendPointerMove(x: Int, y: Int) {
        if (canSendInput()) pointerSender?.move(x, y)
    }

    fun sendPointerButton(down: Boolean, x: Int, y: Int, button: Int = 1, mods: Int = 0) {
        if (!canSendInput()) return
        pointerSender?.boundary { seq ->
            InputEncoder.packButton(down, seq, x.coerceIn(0, 0xffff), y.coerceIn(0, 0xffff), mods, button)
        }
    }

    fun sendPointerWheel(
        x: Int,
        y: Int,
        dx: Int,
        dy: Int,
        pixels: Boolean = false,
        mods: Int = 0
    ) {
        if (!canSendInput()) return
        pointerSender?.boundary { seq ->
            InputEncoder.packWheel(seq, x.coerceIn(0, 0xffff), y.coerceIn(0, 0xffff), mods, pixels, dx, dy)
        }
    }

    suspend fun sendKey(down: Boolean, usage: Int, letter: Char? = null, mods: Int = 0) {
        if (!canSendInput()) return
        val frame = InputEncoder.packKey(down, usage, letter, mods, macKeyboard = false)
        sendControl(frame)
    }

    suspend fun sendText(text: String) {
        if (!canSendInput()) return
        for (chunk in InputEncoder.packText(text)) {
            if (!sendControl(chunk)) break
        }
    }

    /** 发送常用办公快捷键（自动补齐修饰键按下/释放序列）。 */
    suspend fun sendShortcut(name: String) {
        if (!canSendInput()) return
        val shortcut = DesktopShortcuts.byName(name) ?: return
        var held = 0
        val pressed = mutableListOf<Int>()
        for (bit in 0 until 8) {
            val mask = 1 shl bit
            if (shortcut.mods and mask != 0) {
                val usage = 224 + bit
                held = held or mask
                sendControl(InputEncoder.packKey(true, usage, 0, held, macKeyboard = false))
                pressed += bit
            }
        }
        sendControl(InputEncoder.packKey(true, shortcut.usage, shortcut.letter, shortcut.mods, macKeyboard = false))
        sendControl(InputEncoder.packKey(false, shortcut.usage, shortcut.letter, shortcut.mods, macKeyboard = false))
        for (bit in pressed.asReversed()) {
            val mask = 1 shl bit
            held = held and mask.inv()
            sendControl(InputEncoder.packKey(false, 224 + bit, 0, held, macKeyboard = false))
        }
    }

    suspend fun sendReset() {
        if (uiState.value.phase != SessionPhase.Viewing || !interactive) return
        pointerSender?.boundary(InputEncoder::packReset)?.join()
    }

    /**
     * 向远端发送锁屏快捷键：
     * - Windows：Win + L；
     * - macOS：Ctrl + Cmd + Q；
     * - 系统未知时优先读取 uiState.peerOs，其次回退 lastDevice.os，仍未知按 Windows 处理。
     */
    suspend fun lockRemoteScreen() {
        if (!canSendInput()) return
        val peerOs = uiState.value.peerOs.takeIf { it != 0 }
            ?: lastDevice?.os?.let { DesktopOs.fromName(it) }
            ?: 0
        val mods: Int
        val usage: Int
        val letter: Char
        if (peerOs == DesktopOs.MACOS) {
            mods = HidKeys.MOD_LEFT_CTRL or HidKeys.MOD_LEFT_GUI
            usage = HidKeys.KEY_Q
            letter = 'Q'
        } else {
            mods = HidKeys.MOD_LEFT_GUI
            usage = HidKeys.KEY_L
            letter = 'L'
        }
        sendKeyCombo(mods, usage, letter)
    }

    /** 发送带修饰键的组合按键（按下修饰键 → 主键按下/抬起 → 逆序释放修饰键）。 */
    private suspend fun sendKeyCombo(mods: Int, usage: Int, letter: Char?) {
        if (!canSendInput()) return
        var held = 0
        val pressed = mutableListOf<Int>()
        for (bit in 0 until 8) {
            val mask = 1 shl bit
            if (mods and mask != 0) {
                held = held or mask
                sendControl(InputEncoder.packKey(true, 224 + bit, null, held, macKeyboard = false))
                pressed += bit
            }
        }
        sendControl(InputEncoder.packKey(true, usage, letter, mods, macKeyboard = false))
        sendControl(InputEncoder.packKey(false, usage, letter, mods, macKeyboard = false))
        for (bit in pressed.asReversed()) {
            val mask = 1 shl bit
            held = held and mask.inv()
            sendControl(InputEncoder.packKey(false, 224 + bit, null, held, macKeyboard = false))
        }
    }

    // ============================ 会话执行与连接选路 ============================

    private suspend fun runWithRecovery(
        device: MergedDevice, viewOnly: Boolean, epoch: Long, forceTakeover: Boolean = false
    ) {
        val recovery = SessionRecovery()
        val originalUser = lastAccountUser
        var target = device
        var recovering = false
        val stopped = SessionEnd("本次桌面会话已结束。", false, false, true)
        var end = stopped
        try {
            while (epoch == sessionEpoch && !stopRequested) {
                // 自动恢复只能普通拨号，不能重复使用用户上次的接管授权。
                end = runOne(target, viewOnly, recovering, recovery.forceRelay, forceTakeover && !recovering)
                if (end.isBusy || !end.canRetry) break
                if (epoch != sessionEpoch || stopRequested || devices == null) break
                val wait = recovery.nextDelay(
                    uiState.value.phase, routeKind, end.canRetry && end.transportLost && !end.userInitiated,
                    System.nanoTime() - viewingSinceNanos
                ) ?: break
                // 旧会话已完整释放。等待期间仍允许取消或切换设备，不重放任何输入。
                recovering = true
                updateState { it.copy(phase = SessionPhase.Connecting) }
                delay(wait)
                if (device.accountDevice != null) networkBridge.restoreSignaling()
                target = withTimeoutOrNull(10_000L) {
                    combine(devices, identityStore.state, networkBridge.accountState) { list, identity, account ->
                        device.recoveryTarget(list, identity, account.phase == AccountPhase.ONLINE, originalUser, viewOnly)
                    }.filterNotNull().first()
                } ?: break
            }
        } finally {
            if (epoch == sessionEpoch) applyFinalState(if (stopRequested) stopped else end)
        }
    }

    private suspend fun runOne(
        device: MergedDevice, viewOnly: Boolean, recovering: Boolean, forceRelay: Boolean,
        forceTakeover: Boolean = false
    ): SessionEnd {
        val abort = CompletableDeferred<SessionEnd>()
        activeAbort = abort
        var end = SessionEnd("连接异常中断。", true, true, false)
        try {
            end = runSession(device, viewOnly, abort, recovering, forceRelay, forceTakeover)
        } catch (failure: SessionAbort) {
            end = failure.end
        } catch (cancelled: CancellationException) {
            end = if (stopRequested) SessionEnd("本次桌面会话已结束。", false, false, true)
            else SessionEnd("已切换会话。", false, true, false)
        } catch (_: Exception) {
            // 保留上面的通用中断提示，不向界面暴露地址和底层错误信息。
        } finally {
            withContext(NonCancellable) {
                // 握手或发送失败可能与结束事件并发，优先保留已收到的占用或接管结果。
                if (!abort.complete(end)) end = abort.await()
                if (end.userInitiated && controlAuthenticated) {
                    runCatching { controlIo?.sendFrame(RemoteProtocol.buildStopMessage()) }
                }
                cleanupResources(end.transportLost)
            }
        }
        return end
    }

    private fun applyFinalState(end: SessionEnd) {
        if (end.userInitiated) {
            val current = uiState.value
            synchronized(stateLock) {
                _uiState.value = RemoteSessionUiState(
                    phase = SessionPhase.Idle,
                    routeKind = ConnectionRouteKind.LAN_DIRECT,
                    stats = SessionMetrics().sanitized(),
                    viewOnly = false,
                    touchMode = current.touchMode,
                    clipboardSyncEnabled = current.clipboardSyncEnabled,
                    videoCodec = VideoCodec.H264,
                    hevcSupported = false,
                    bitrateLimitMbps = 0,
                    bitrateControlSupported = false,
                    remoteDisplays = emptyList(),
                    deviceName = "",
                    peerOs = 0,
                    videoWidth = 0,
                    videoHeight = 0
                )
            }
        } else {
            updateState { current ->
                current.copy(
                    phase = if (end.isBusy) {
                        SessionPhase.BusyConfirm(lastDevice?.name.orEmpty(), end.busyHolder)
                    } else {
                        SessionPhase.Interrupted(end.reason, end.canRetry)
                    },
                    stats = current.stats.copy(
                        fps = 0,
                        videoBitrateMbps = 0.0,
                        videoCodec = VideoCodec.H264,
                        hevcSupported = false,
                        bitrateLimitMbps = 0,
                        bitrateControlSupported = false
                    ).sanitized(),
                    videoCodec = VideoCodec.H264,
                    hevcSupported = false,
                    bitrateLimitMbps = 0,
                    bitrateControlSupported = false
                )
            }
        }
    }

    private suspend fun runSession(
        device: MergedDevice,
        viewOnly: Boolean,
        abort: CompletableDeferred<SessionEnd>,
        recovering: Boolean,
        forceRelay: Boolean,
        forceTakeover: Boolean = false
    ): SessionEnd {
        resetSessionFields()
        val children = SupervisorJob(internalScope.coroutineContext[Job])
        sessionChildren = children
        sessionScope = CoroutineScope(children + Dispatchers.IO)

        localSeed = identityStore.seed()
        localPublicKey = runCatching { identityStore.publicKey() }.getOrDefault(ByteArray(0))
        devicePublicKey = device.publicKey.copyOf()
        devicePublicKeyHex = device.publicKeyHex
        if (localSeed.size != 32 || devicePublicKey.size != 32) {
            throw SessionAbort(SessionEnd("设备身份尚未就绪。", false, false, false))
        }
        interactive = !viewOnly
        val prefs = identityStore.snapshot().preferences
        updateState {
            it.copy(
                phase = SessionPhase.Connecting,
                viewOnly = viewOnly,
                deviceName = device.name,
                touchMode = if (recovering) it.touchMode else prefs.defaultTouchMode,
                clipboardSyncEnabled = if (recovering) it.clipboardSyncEnabled else prefs.autoClipboard,
                videoCodec = VideoCodec.H264,
                hevcSupported = false,
                bitrateLimitMbps = 0,
                bitrateControlSupported = false,
                stats = SessionMetrics.safe(
                    routeKind = ConnectionRouteKind.LAN_DIRECT,
                    quality = if (prefs.preferredQuality >= VideoQuality.HD) prefs.preferredQuality else VideoQuality.HD,
                    frameRate = if (prefs.preferredFps in listOf(30, 60, 120)) prefs.preferredFps else 60
                ),
                remoteDisplays = emptyList(),
                peerOs = 0,
                videoWidth = 0,
                videoHeight = 0
            )
        }
        lastSeenNanos = System.nanoTime()
        lastKeepaliveNanos = lastSeenNanos
        lastStatsNanos = lastSeenNanos
        lastPliNanos = 0L

        val lan = device.lanDevice?.takeIf {
            it.desktop != DesktopAccess.INCOMPATIBLE && it.canRequestDesktop(!viewOnly)
        }
        val account = device.accountDevice?.takeIf {
            it.online && !it.self && it.receiving && isValidDeviceId(it.id)
        }
        if (lan == null && account == null) {
            throw SessionAbort(SessionEnd("设备当前不可连接。", true, false, false))
        }

        var lanFailureReason: String? = null
        if (lan != null) {
            val established = try {
                establishLan(lan, device, abort, forceTakeover)
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (abortException: SessionAbort) {
                throw abortException
            } catch (t: Throwable) {
                false
            }
            if (established || abort.isCompleted) {
                return awaitSessionEnd(abort)
            }
            lanFailureReason = lastLanFailure
            closeLanAttemptResources()
            if (account == null) {
                throw SessionAbort(
                    SessionEnd(lanFailureReason ?: "无法连接局域网设备。", true, true, false)
                )
            }
            // 局域网握手失败且账号设备在线：自动无缝降级公网通道。
            _notices.tryEmit(SessionNotice.Info("局域网连接不可用，正在尝试公网连接。"))
            updateState { it.copy(phase = SessionPhase.Connecting) }
        }
        if (account != null) {
            establishWan(device, account, viewOnly, abort, forceRelay, forceTakeover)
            return awaitSessionEnd(abort)
        }
        throw SessionAbort(SessionEnd(lanFailureReason ?: "无法连接设备。", true, true, false))
    }

    @Volatile
    private var lastLanFailure: String? = null

    private suspend fun awaitSessionEnd(abort: CompletableDeferred<SessionEnd>): SessionEnd {
        val end = abort.await()
        return end
    }

    private fun resetSessionFields() {
        lastLanFailure = null
        lanReaderActive = false
        controlTls = null
        controlIo = null
        controlSocket = null
        controlTlsReady = false
        controlAuthenticated = false
        controlAwaitBind = false
        controlAuthSignal = null
        wanBindBytes = null
        dataTls = null
        dataIo = null
        dataSocket = null
        dataJob = null
        dataToken = null
        wanDataIncoming = null
        dataReady = false
        dataAuthenticated = false
        dataBound = false
        dataLocalClip = false
        dataPeerClip = false
        udpSocket = null
        remoteUdpAddress = null
        remoteUdpPort = 0
        videoSrtp = null
        feedbackSrtp = null
        audioSrtp = null
        decoder = null
        audioPlayer = null
        videoDecoderConfigured = false
        wanSid = null
        wanBinding = null
        internet = false
        routeKind = ConnectionRouteKind.LAN_DIRECT
        localHevcSupported = false
        expectedFormatLimit = VideoFormat.AVC_420
        negotiatedFormatLimit = VideoFormat.AVC_420
        activeFormat = VideoFormat.AVC_420
        hevcSupported = false
        bitrateControlSupported = false
        bitrateLimitMbps = 0
        codecFallbackPending = false
        requestedCodec = null
        displayReady = true
        needDisplayIdr = false
        displayBoundary = 0
        listingDisplays = false
        announcedDisplays.clear()
        localSound = 0
        peerSound = 0
        lastAuthMode = ""
        lastSubmittedPassword = null
        lastRememberPassword = false
        authRetryUsedForFixed = false
        pendingRttToken = -1
        rttSequence = 0
        lastPliNanos = 0L
        maintenanceStarted = false
        mediaStarted = false
        framesCounter.set(0)
        bytesCounter.set(0)
        clipboardRevision = 0L
        clipboardWriterKey = ByteArray(0)
        clipboardPendingRevision = 0L
        clipboardReceivingRevision = 0L
        clipboardExpectedBytes = 0
        clipboardIncoming.reset()
        clipboardPendingData = null
        clipboardPendingOffset = 0
        clipboardReceivingImage = false
        fileTransferId = null
        fileTransferReceiving = false
        fileTransferName = ""
        fileTransferTotal = 0L
        fileTransferProgress = 0L
        _fileStatus.value = FileTransferStatus()
    }

    // ============================ 局域网直连 ============================

    private suspend fun establishLan(
        lan: LanDevice,
        device: MergedDevice,
        abort: CompletableDeferred<SessionEnd>,
        forceTakeover: Boolean = false
    ): Boolean = withContext(Dispatchers.IO) {
        val deadline = System.nanoTime() + LAN_TIMEOUT_MS * 1_000_000L
        val socket = Socket()
        var tls: TlsRpkSession? = null
        var established = false
        try {
            socket.tcpNoDelay = true
            val remaining = ((deadline - System.nanoTime()) / 1_000_000L).coerceAtLeast(1L).toInt()
            socket.connect(InetSocketAddress(lan.address, lan.port), remaining)
            socket.soTimeout = 250
            val output = socket.getOutputStream()
            output.write("WMV3".toByteArray(StandardCharsets.US_ASCII))
            output.flush()

            tls = TlsRpkSession.create(localSeed, device.publicKey, null, isServer = false)
                ?: run {
                    lastLanFailure = "无法创建局域网加密连接。"
                    return@withContext false
                }
            var status = tls.feed(ByteArray(0))
            if (!flushTlsToSocket(tls, output)) {
                lastLanFailure = "无法发送桌面请求。"
                return@withContext false
            }
            if (status < 0) {
                throw SessionAbort(SessionEnd("双方设备身份验证失败，请检查配对记录。", false, false, false))
            }
            val input = socket.getInputStream()
            while (status == TlsRpkSession.FEED_CONTINUE) {
                if (System.nanoTime() > deadline) {
                    lastLanFailure = "本地连接超时。"
                    return@withContext false
                }
                val chunk = readSocketWithDeadline(input, deadline)
                if (chunk == null) {
                    if (System.nanoTime() > deadline) lastLanFailure = "本地连接超时。" else lastLanFailure = "桌面连接已断开。"
                    return@withContext false
                }
                status = tls.feed(chunk)
                if (!flushTlsToSocket(tls, output)) {
                    lastLanFailure = "桌面连接已断开。"
                    return@withContext false
                }
                if (status < 0) {
                    if (status == TlsRpkSession.FEED_IDENTITY_REJECTED) {
                        throw SessionAbort(SessionEnd("双方设备身份验证失败，请检查配对记录。", false, false, false))
                    }
                    lastLanFailure = "桌面连接已断开。"
                    return@withContext false
                }
            }
            if (status != TlsRpkSession.FEED_READY) {
                lastLanFailure = "桌面连接已断开。"
                return@withContext false
            }
            // 创建本机 UDP 媒体套接字并读取端口。
            val udp = DatagramSocket(0)
            udp.soTimeout = 0
            udpSocket = udp
            remoteUdpAddress = InetAddress.getByName(lan.address)
            remoteUdpPort = 0

            socket.soTimeout = 0
            controlSocket = socket
            controlTls = tls
            val io = TlsChannelIo(
                session = tls,
                prefixLength = 1,
                maxFrameBytes = RemoteProtocol.MAX_CONTROL_FRAME_BYTES,
                writeWire = { bytes ->
                    output.write(bytes)
                    output.flush()
                }
            )
            controlIo = io
            controlTlsReady = true
            controlAuthenticated = true
            internet = false
            routeKind = ConnectionRouteKind.LAN_DIRECT
            requestedVersion = lan.desktopVersion.takeIf { it > 0 } ?: RemoteProtocol.OPTIONS_VERSION_23
            expectedQualityLimit = selectedQualityLimit(identityStore.snapshot().preferences)
            expectedFrameRateLimit = selectedFrameRateLimit(identityStore.snapshot().preferences)
            updateRouteState(routeKind)

            // 先确认请求写入。失败后可以改走公网，不能让旧局域网读协程再结束新连接。
            if (!sendViewerRequest(udp.localPort, lan, forceTakeover)) return@withContext false
            val scope = sessionScope
            if (scope != null) {
                lanReaderActive = true
                scope.launch {
                    try {
                        val reader = socket.getInputStream()
                        val buffer = ByteArray(8192)
                        while (isActive) {
                            val n = reader.read(buffer)
                            if (n < 0) break
                            if (n == 0) continue
                            val result = io.receive(buffer.copyOfRange(0, n))
                            if (result.status < 0) {
                                requestEnd(SessionEnd("桌面连接已断开。", true, true, false))
                                return@launch
                            }
                            for (frame in result.frames) handleControlFrame(frame)
                        }
                    } catch (_: Throwable) {
                    }
                    if (!abort.isCompleted && lanReaderActive) {
                        requestEnd(SessionEnd("桌面连接已断开。", true, true, false))
                    }
                }
            }
            startMaintenance(abort)
            lastLanFailure = null
            established = true
            true
        } catch (cancelled: CancellationException) {
            throw cancelled
        } catch (failure: SessionAbort) {
            throw failure
        } catch (_: java.net.SocketTimeoutException) {
            lastLanFailure = "本地连接超时。"
            runCatching { tls?.close() }
            runCatching { socket.close() }
            false
        } catch (_: java.net.ConnectException) {
            lastLanFailure = "无法连接局域网设备。"
            runCatching { tls?.close() }
            runCatching { socket.close() }
            false
        } catch (_: Throwable) {
            lastLanFailure = "无法连接局域网设备。"
            false
        } finally {
            if (!established) {
                runCatching { tls?.close() }
                runCatching { socket.close() }
            }
        }
    }

    private fun flushTlsToSocket(tls: TlsRpkSession, output: OutputStream): Boolean {
        return try {
            while (true) {
                val bytes = tls.drainOutgoing()
                if (bytes.isEmpty()) break
                output.write(bytes)
                output.flush()
            }
            true
        } catch (_: Throwable) {
            false
        }
    }

    private fun readSocketWithDeadline(input: InputStream, deadline: Long): ByteArray? {
        val buffer = ByteArray(8192)
        while (true) {
            val remaining = (deadline - System.nanoTime()) / 1_000_000L
            if (remaining <= 0) return null
            try {
                val n = input.read(buffer)
                if (n < 0) return null
                if (n > 0) return buffer.copyOfRange(0, n)
            } catch (_: java.net.SocketTimeoutException) {
                if (System.nanoTime() > deadline) return null
            }
        }
    }

    // ============================ 公网通道（Go 辅助进程） ============================

    private suspend fun establishWan(
        device: MergedDevice,
        account: AccountDevice,
        viewOnly: Boolean,
        abort: CompletableDeferred<SessionEnd>,
        forceRelay: Boolean,
        forceTakeover: Boolean = false
    ) {
        val control = !viewOnly
        val sid = networkBridge.dial(account.id, device.publicKey, control, forceRelay, forceTakeover)
            ?: throw SessionAbort(SessionEnd("无法发起公网连接。", true, true, false))
        wanSid = sid
        internet = true
        requestedVersion = RemoteProtocol.OPTIONS_VERSION_23
        val prefs = identityStore.snapshot().preferences
        expectedQualityLimit = selectedQualityLimit(prefs)
        expectedFrameRateLimit = selectedFrameRateLimit(prefs)
        val scope = sessionScope
            ?: throw SessionAbort(SessionEnd("无法建立公网连接。", true, true, false))

        val connected = CompletableDeferred<ConnectedCall>()
        val controlIncoming = Channel<ByteArray>(Channel.UNLIMITED)
        val dataIncoming = Channel<ByteArray>(Channel.UNLIMITED)
        // 媒体突发时限制积压，满时丢弃多余媒体包，保留已入队的重组唤醒信号。
        val mediaIncoming = Channel<ByteArray>(512)
        wanDataIncoming = dataIncoming
        // 事件收集协程：按类型分发 connected/ended/通道密文。
        scope.launch {
            networkBridge.eventsFor(sid).collect { event ->
                when (event) {
                    is CallConnected -> {
                        connected.complete(event.call)
                    }
                    is CallEnded -> {
                        // 拨号、加密握手与观看阶段共用此事件流，明确的结束原因不参与链路恢复。
                        when (event.message) {
                            "busy" -> {
                                requestEnd(busyEnd(event.holder))
                                return@collect
                            }
                            "preempted" -> {
                                requestEnd(preemptedEnd())
                                return@collect
                            }
                        }
                        val lost = event.message == "transport" || event.message == "timeout" ||
                            event.message == "offline" || event.message == "unavailable"
                        val reason = when (event.message) {
                            "closed" -> "对方已结束本次桌面会话。"
                            "revoked" -> "本次会话已被撤销。"
                            "identity" -> "双方设备身份验证失败，请检查配对记录。"
                            "unavailable" -> "对方当前不可连接。"
                            "timeout" -> "公网桌面连接已超时。"
                            else -> "公网连接已断开。"
                        }
                        requestEnd(SessionEnd(reason, lost, lost, false))
                    }
                    is CallChannelData -> when (event.channel) {
                        1 -> controlIncoming.trySend(event.data)
                        2 -> {
                            val token = dataToken
                            if (token != null && token.size == 16 && event.data.size > 16 &&
                                event.data.copyOfRange(0, 16).contentEquals(token)
                            ) {
                                wanDataIncoming?.trySend(event.data.copyOfRange(16, event.data.size))
                            }
                        }
                        3 -> mediaIncoming.trySend(event.data)
                        else -> Unit
                    }
                    is CallDataLost -> closeDataChannel("剪贴板与文件连接已中断。")
                    is SecurityAlertEvent -> _safetyAlerts.tryEmit(event.message)
                    else -> Unit
                }
            }
        }

        val call = withTimeoutOrNull(WAN_CONNECT_TIMEOUT_MS) {
            select<ConnectedCall> {
                abort.onAwait { throw SessionAbort(it) }
                connected.onAwait { it }
            }
        } ?: throw SessionAbort(SessionEnd("公网连接超时。", true, true, false))

        // 严格校验 connected 事件身份与访问模式。
        val expectedKind = if (control) "control" else "view"
        if (call.sid != sid || !call.peerKey.contentEquals(device.publicKey) || call.binding.size != 32 ||
            call.host || call.kind != expectedKind || (call.peerId.isNotEmpty() && call.peerId != account.id)
        ) {
            throw SessionAbort(SessionEnd("公网会话身份校验失败。", false, false, false))
        }
        routeKind = routeKindForCall(call)
        updateRouteState(routeKind)
        wanBinding = call.binding.copyOf()

        val controlTlsSession = TlsRpkSession.create(localSeed, device.publicKey, call.binding, isServer = false)
            ?: throw SessionAbort(SessionEnd("无法创建公网加密连接。", true, true, false))
        controlTls = controlTlsSession
        val bindBytes = "wan/1".toByteArray(StandardCharsets.US_ASCII) + call.binding
        wanBindBytes = bindBytes
        val io = TlsChannelIo(
            session = controlTlsSession,
            prefixLength = 1,
            maxFrameBytes = RemoteProtocol.MAX_CONTROL_FRAME_BYTES,
            writeWire = { bytes ->
                if (!networkBridge.writeChannel(sid, 1, bytes)) throw IOException("控制通道发送失败")
            }
        )
        controlIo = io
        controlTlsReady = false
        controlAuthenticated = false
        controlAwaitBind = false
        val authSignal = CompletableDeferred<Unit>()
        controlAuthSignal = authSignal

        scope.launch {
            try {
                val initial = io.startHandshake()
                if (initial.status < 0) {
                    requestEnd(SessionEnd("双方设备身份验证失败，请检查配对记录。", false, false, false))
                    return@launch
                }
                var readyHandled = false
                if (initial.status == TlsRpkSession.FEED_READY) {
                    readyHandled = true
                    controlTlsReady = true
                    controlAwaitBind = true
                    if (!io.sendFrame(bindBytes)) {
                        requestEnd(SessionEnd("无法绑定公网会话。", false, false, false))
                        return@launch
                    }
                }
                for (bytes in controlIncoming) {
                    val result = io.receive(bytes)
                    if (result.status < 0) {
                        requestEnd(SessionEnd("双方设备身份验证失败，请检查配对记录。", false, false, false))
                        return@launch
                    }
                    if (result.status == TlsRpkSession.FEED_READY && !readyHandled) {
                        readyHandled = true
                        controlTlsReady = true
                        controlAwaitBind = true
                        if (!io.sendFrame(bindBytes)) {
                            requestEnd(SessionEnd("无法绑定公网会话。", false, false, false))
                            return@launch
                        }
                    }
                    for (frame in result.frames) {
                        if (controlAwaitBind) {
                            if (!frame.contentEquals(bindBytes)) {
                                requestEnd(SessionEnd("公网会话身份校验失败。", false, false, false))
                                return@launch
                            }
                            controlAwaitBind = false
                            controlAuthenticated = true
                            if (!authSignal.isCompleted) authSignal.complete(Unit)
                        } else if (controlAuthenticated) {
                            handleControlFrame(frame)
                        }
                    }
                }
            } catch (_: Throwable) {
            }
            if (!abort.isCompleted) {
                requestEnd(SessionEnd("公网连接已断开。", true, true, false))
            }
        }

        val authOk = withTimeoutOrNull(WAN_TLS_TIMEOUT_MS) {
            select<Unit> {
                abort.onAwait { throw SessionAbort(it) }
                authSignal.onAwait { Unit }
            }
        }
        if (authOk == null) {
            throw SessionAbort(SessionEnd("公网加密握手超时。", true, true, false))
        }
        // 对端可能同步确认桌面请求，发送前就要准备好媒体队列。
        pendingWanMediaIncoming = mediaIncoming
        if (!sendViewerRequest(0, null)) {
            throw SessionAbort(SessionEnd("无法发送桌面请求。", true, true, false))
        }
        startMaintenance(abort)
    }

    @Volatile
    private var pendingWanMediaIncoming: Channel<ByteArray>? = null

    // ============================ 请求与响应 ============================

    private suspend fun sendViewerRequest(
        localUdpPort: Int, lan: LanDevice?, forceTakeover: Boolean = false
    ): Boolean {
        val prefs = identityStore.snapshot().preferences
        val version = if (internet) RemoteProtocol.OPTIONS_VERSION_23 else requestedVersion
        val qualityLimit = expectedQualityLimit
        val frameRateLimit = expectedFrameRateLimit
        extendedDesktop = if (internet) true else (lan?.extendedDesktop ?: true)
        richMedia = if (internet) true else (lan?.richMedia ?: true)
        adaptiveVideo = if (internet) true else (lan?.adaptiveVideo ?: true)
        rttProtocol = if (internet) true else (lan?.rttProbe ?: true)
        frameRateProtocol = if (internet) true else (lan?.frameRateControl ?: true)
        codecProtocol = if (internet) true else (lan?.codecNegotiation ?: true)
        cursorProtocol = if (internet) true else (lan?.cursorVisibility ?: true)
        cursorShapeProtocol = if (internet) true else (lan?.cursorShape ?: true)
        capsLockProtocol = if (internet) true else (lan?.capsLockState ?: false)
        stopReasonProtocol = version >= 23
        // 本机 HEVC 能力仅在探测通过时宣告 HEVC_420；Android 不宣告 HEVC_444。
        val localHevc = runCatching { hevcSupportProvider() }.getOrDefault(false)
        val formatLimit = if (localHevc) VideoFormat.HEVC_420 else VideoFormat.AVC_420
        val preferredFormat = if (localHevc && prefs.preferredCodec == VideoCodec.HEVC) {
            VideoFormat.HEVC_420
        } else {
            VideoFormat.AVC_420
        }
        localHevcSupported = localHevc
        expectedFormatLimit = formatLimit
        negotiatedFormatLimit = VideoFormat.AVC_420
        activeFormat = VideoFormat.AVC_420
        hevcSupported = false
        bitrateControlSupported = false
        bitrateLimitMbps = 0
        codecFallbackPending = false
        requestedCodec = null
        val options = RemoteProtocol.ViewerRequestOptions(
            interactive = interactive,
            internet = internet,
            localUdpPort = localUdpPort,
            platform = ANDROID_AGENT_PLATFORM,
            version = version,
            // 只读、旧版或不支持独立形状的主机继续把光标录入视频。
            captureCursor = !RemoteProtocol.canSeparateCursor(
                interactive, version, codecProtocol, cursorProtocol, cursorShapeProtocol
            ),
            formatLimit = formatLimit,
            preferredFormat = preferredFormat,
            qualityLimit = qualityLimit,
            frameRateLimit = frameRateLimit,
            macKeyboard = false,
            cursorShape = cursorShapeProtocol,
            capsLock = capsLockProtocol,
            codecNegotiation = codecProtocol,
            rttProbe = rttProtocol,
            frameRateControl = frameRateProtocol,
            adaptiveVideo = adaptiveVideo,
            richMedia = richMedia,
            extendedDesktop = extendedDesktop
        )
        // 先切换状态再发送，避免对端响应先于状态更新到达时被丢弃。
        updateState {
            it.copy(
                phase = SessionPhase.WaitingApproval,
                videoCodec = VideoCodec.H264,
                hevcSupported = false,
                bitrateLimitMbps = 0,
                bitrateControlSupported = false,
                stats = it.stats.copy(
                    routeKind = routeKind,
                    routeLabel = routeKind.label,
                    quality = qualityLimit,
                    frameRate = frameRateLimit,
                    videoCodec = VideoCodec.H264,
                    hevcSupported = false,
                    bitrateLimitMbps = 0,
                    bitrateControlSupported = false
                ).sanitized()
            )
        }
        lastSeenNanos = System.nanoTime()
        lastKeepaliveNanos = lastSeenNanos
        phaseDeadlineNanos = lastSeenNanos + WAITING_TIMEOUT_MS * 1_000_000L
        val request = RemoteProtocol.buildViewerRequest(options)
        // 公网已在拨号时声明接管，仅局域网需要额外的前置帧。
        if (!internet && forceTakeover && controlIo?.sendFrame(RemoteProtocol.buildTakeoverRequest()) != true) {
            lastLanFailure = "无法发送接管请求。"
            return false
        }
        val sent = controlIo?.sendFrame(request) ?: false
        if (!sent) {
            lastLanFailure = "无法发送桌面请求。"
            return false
        }
        return true
    }

    private fun startMaintenance(abort: CompletableDeferred<SessionEnd>) {
        if (maintenanceStarted) return
        maintenanceStarted = true
        val scope = sessionScope ?: return
        scope.launch {
            while (isActive) {
                delay(MAINTENANCE_TICK_MS)
                val now = System.nanoTime()
                val phase = uiState.value.phase
                if (phase is SessionPhase.WaitingApproval || phase is SessionPhase.PasswordRequired) {
                    val timeoutMs = if (phase is SessionPhase.PasswordRequired) AUTH_TIMEOUT_MS else WAITING_TIMEOUT_MS
                    if (phaseDeadlineNanos > 0 && now > phaseDeadlineNanos) {
                        requestEnd(SessionEnd("本次桌面请求已超时。", false, false, false))
                        return@launch
                    }
                    val heartbeatMs = if (interactive) HEARTBEAT_FAST_MS else HEARTBEAT_SLOW_MS
                    if (now - lastKeepaliveNanos >= heartbeatMs * 1_000_000L) {
                        lastKeepaliveNanos = now
                        if (!sendControl("K".toByteArray(StandardCharsets.US_ASCII))) {
                            requestEnd(SessionEnd("桌面连接已断开。", true, true, false))
                            return@launch
                        }
                    }
                } else if (phase == SessionPhase.Viewing) {
                    updateLocalCursor(null, now)
                    val timeoutMs = if (!internet && interactive) LAN_TIMEOUT_HEARTBEAT_MS else WAN_TIMEOUT_HEARTBEAT_MS
                    if (lastSeenNanos > 0 && now - lastSeenNanos > timeoutMs * 1_000_000L) {
                        requestEnd(
                            SessionEnd(
                                if (internet) "公网桌面连接已超时。" else "局域网桌面连接已超时。",
                                true,
                                true,
                                false
                            )
                        )
                        return@launch
                    }
                    // 即使整个关键帧都没收到、没有任何可供重组器识别的缺口，也要能自行恢复。
                    if ((displayReady || needDisplayIdr) && decoder?.firstFrameRetryDue() == true) {
                        requestKeyframeThrottled()
                    }
                    val heartbeatMs = if (interactive || (!internet && routeKind == ConnectionRouteKind.LAN_DIRECT)) {
                        HEARTBEAT_FAST_MS
                    } else HEARTBEAT_SLOW_MS
                    if (now - lastKeepaliveNanos >= heartbeatMs * 1_000_000L) {
                        lastKeepaliveNanos = now
                        if (!sendControl("K".toByteArray(StandardCharsets.US_ASCII))) {
                            requestEnd(SessionEnd("桌面连接已断开。", true, true, false))
                            return@launch
                        }
                    }
                    if (rttProtocol && now - rttSentNanos >= RTT_INTERVAL_MS * 1_000_000L) {
                        rttSequence = (rttSequence + 1) and 0x7fffffff
                        if (rttSequence == 0) rttSequence = 1
                        pendingRttToken = rttSequence
                        rttSentNanos = now
                        if (!sendControl(RemoteProtocol.buildRttProbeMessage(rttSequence))) {
                            requestEnd(SessionEnd("桌面连接已断开。", true, true, false))
                            return@launch
                        }
                    }
                }
                // 每秒统计一次帧率与视频码率。
                if (now - lastStatsNanos >= 1_000_000_000L) {
                    val elapsedSeconds = (now - lastStatsNanos).coerceAtLeast(1) / 1_000_000_000.0
                    lastStatsNanos = now
                    val frames = framesCounter.getAndSet(0)
                    val bytes = bytesCounter.getAndSet(0)
                    if (uiState.value.phase == SessionPhase.Viewing) {
                        val fps = (frames / elapsedSeconds).toInt()
                        val mbps = bytes * 8.0 / 1_000_000.0 / elapsedSeconds
                        updateMetrics { it.copy(fps = fps, videoBitrateMbps = mbps) }
                    }
                }
                if (uiState.value.phase != SessionPhase.Viewing && dataIo != null && !dataBound) {
                    // 数据通道在 Viewing 前不会建立；此处仅防御。
                }
                if (abort.isCompleted) return@launch
            }
        }
    }

    // ============================ 控制消息处理 ============================

    /** 控制读协程处理形状，维护协程只检查超时。两者最多发出一次回退请求。 */
    private suspend fun updateLocalCursor(frame: ByteArray?, now: Long = System.nanoTime()) {
        synchronized(cursorLock) {
            val receiver = cursorReceiver ?: return
            if (frame == null) {
                if (!receiver.timedOut(now)) return
            } else if (frame.size == 1 && frame[0] == 'p'.code.toByte()) {
                // 主机已主动切回视频内光标，无须再发送设置。
                cursorReceiver = null
                _cursorShape.value = null
                return
            } else if (receiver.receive(frame)) {
                _cursorShape.value = receiver.current
                return
            }
            cursorReceiver = null
            _cursorShape.value = null
        }
        if (!sendControl(byteArrayOf('P'.code.toByte(), 1))) {
            requestEnd(SessionEnd("桌面连接已断开。", true, true, false))
        }
    }

    private fun preemptedEnd() = SessionEnd(
        "当前连接已被其他设备强制接管并断开。为避免冲突，本次断开不会自动重连。",
        canRetry = false, transportLost = false, userInitiated = false
    )

    private fun busyEnd(holder: String) = SessionEnd(
        "设备已被连接。", canRetry = false, transportLost = false, userInitiated = false,
        isBusy = true, busyHolder = holder
    )

    private suspend fun handleControlFrame(frame: ByteArray) {
        lastSeenNanos = System.nanoTime()
        if (frame.isEmpty()) return
        val phase = uiState.value.phase
        // 桌面端通过停止帧携带接管方名称，统一使用脱敏提示，避免暴露地址。
        if (frame[0] == 'X'.code.toByte() && frame.size > 1) {
            val reason = decodeUtf8Strict(frame.copyOfRange(1, frame.size)).orEmpty()
            if (isTakeoverStopReason(reason)) {
                requestEnd(preemptedEnd())
            } else {
                requestEnd(SessionEnd(reason.ifEmpty { "对方已结束本次桌面会话。" }, false, false, false))
            }
            return
        }
        // 等待阶段优先解析访问验证、拒绝与桌面响应。
        if (phase is SessionPhase.WaitingApproval || phase is SessionPhase.PasswordRequired) {
            val reply = RemoteProtocol.parseHostReply(
                data = frame,
                internet = internet,
                interactive = interactive,
                expectedFormatLimit = expectedFormatLimit,
                expectedQualityLimit = expectedQualityLimit,
                expectedFrameRateLimit = expectedFrameRateLimit
            )
            when (reply) {
                is RemoteProtocol.HostReply.Busy -> requestEnd(busyEnd(reply.holderName))
                is RemoteProtocol.HostReply.AuthRequired -> handleAuthRequired(reply)
                is RemoteProtocol.HostReply.Ready -> startViewing(reply, frame)
                is RemoteProtocol.HostReply.Denied -> requestEnd(SessionEnd(reply.reason, false, false, false))
                is RemoteProtocol.HostReply.Ended -> requestEnd(SessionEnd(reply.reason, false, false, false))
                RemoteProtocol.HostReply.Interrupted ->
                    requestEnd(SessionEnd("对方的连接已中断。", true, true, false))
                null -> {
                    // 兼容等待阶段先到达的通用控制消息。
                    if (frame.size == 1 && frame[0] == 'K'.code.toByte()) return
                    if (frame.contentEquals("wan/lock".toByteArray(StandardCharsets.US_ASCII))) return
                    val op = frame[0].toInt().toChar()
                    if (op == 'a' || op == 'A' || op == 'y' || op == 'Y') {
                        requestEnd(SessionEnd("对方发送了无效的桌面消息。", false, false, false))
                    }
                }
            }
            return
        }
        if (phase != SessionPhase.Viewing) {
            if (frame.size == 1 && frame[0] == 'K'.code.toByte()) return
            if (frame.contentEquals("wan/lock".toByteArray(StandardCharsets.US_ASCII))) return
            if (frame.size == 1 && frame[0] == 'N'.code.toByte()) {
                requestEnd(SessionEnd("对方拒绝了本次桌面请求。", false, false, false))
            } else if (frame.size == 1 && frame[0] == 'X'.code.toByte()) {
                requestEnd(SessionEnd("对方已结束本次桌面会话。", false, false, false))
            } else if (frame.size == 1 && frame[0] == 'D'.code.toByte()) {
                requestEnd(SessionEnd("对方的连接已中断。", true, true, false))
            }
            return
        }
        // Viewing 阶段控制消息分发。
        if (frame.size == 1) {
            when (frame[0].toInt().toChar()) {
                'K' -> return
                'N' -> {
                    requestEnd(SessionEnd("对方拒绝了本次桌面请求。", false, false, false))
                    return
                }
                'D' -> {
                    requestEnd(SessionEnd("对方的连接已中断。", true, true, false))
                    return
                }
                'X' -> {
                    requestEnd(SessionEnd("对方已结束本次桌面会话。", false, false, false))
                    return
                }
            }
        }
        when (frame[0].toInt().toChar()) {
            'm', 'n', 'M' -> return updateLocalCursor(frame)
            'p' -> if (frame.size == 1) return updateLocalCursor(frame)
        }
        if (frame.contentEquals("wan/lock".toByteArray(StandardCharsets.US_ASCII))) {
            closeDataChannel("对方已锁屏，剪贴板与文件传输已暂停。", emitNotice = true)
            return
        }
        val op = frame[0].toInt().toChar()
        when (op) {
            'O' -> {
                // 严格收紧为 2 字节 CapsLock 帧，避免 3 字节 'O' 'm' 码率确认帧被误判。
                if (frame.size == 2 && frame[1] in 0..1) {
                    val caps = frame[1].toInt() != 0
                    _notices.tryEmit(SessionNotice.Info(if (caps) "对方大写锁定已开启。" else "对方大写锁定已关闭。"))
                    return
                }
                // 与桌面端一致，只有协商了 v22 及以上媒体偏好且收到有效通告才可回复扩展帧。
                if (!initialMediaPrefsProtocol) return
                val mbps = RemoteProtocol.parseBitrateLimitAck(frame) ?: return
                val first = !bitrateControlSupported
                bitrateControlSupported = true
                bitrateLimitMbps = mbps
                updateState { current ->
                    current.copy(
                        bitrateControlSupported = true,
                        bitrateLimitMbps = mbps,
                        stats = current.stats.copy(
                            bitrateControlSupported = true,
                            bitrateLimitMbps = mbps
                        ).sanitized()
                    )
                }
                if (first) {
                    // 对端首次确认支持码率控制时，自动应用用户默认的非自动档位偏好一次。
                    val preferred = identityStore.snapshot().preferences.preferredBitrateMbps
                    if (isValidBitrateLimitMbps(preferred) && preferred != 0 && preferred != mbps) {
                        sendControl(RemoteProtocol.buildBitrateLimitRequest(preferred))
                    }
                }
                return
            }
            'B' -> {
                if (internet && interactive && frame.size == 17) {
                    val token = frame.copyOfRange(1, 17)
                    prepareWanDataChannel(token)
                    sessionScope?.launch { setupWanDataChannel() }
                } else if (!internet && interactive && frame.size == 19) {
                    val port = frame.readU16Be(1)
                    val token = frame.copyOfRange(3, 19)
                    val host = remoteUdpAddress?.hostAddress
                    if (port > 0 && host != null) {
                        sessionScope?.launch { setupLanDataChannel(host, port, token) }
                    }
                }
                return
            }
            'F' -> return
            'q' -> {
                if (frame.size == 2 || (adaptiveVideo && frame.size == 3)) {
                    val quality = VideoQuality.fromWire(frame[1]) ?: return
                    val limit = if (frame.size == 3) VideoQuality.fromWire(frame[2]) ?: return else quality
                    if (limit < VideoQuality.HD || limit > VideoQuality.UHD || quality > limit) return
                    negotiatedQualityLimit = limit
                    updateMetrics { it.copy(quality = quality, routeKind = routeKind).sanitized() }
                }
                return
            }
            'g' -> {
                if (frame.size == 3) {
                    val fps = frame[1].toInt() and 0xff
                    val limit = frame[2].toInt() and 0xff
                    if (fps !in listOf(30, 60, 120) || limit !in listOf(30, 60, 120) || fps > limit) return
                    negotiatedFrameRateLimit = limit
                    updateMetrics { it.copy(frameRate = fps) }
                }
                return
            }
            'e' -> {
                val parsed = RemoteProtocol.parseCodecAck(frame) ?: return
                val (active, preferred) = parsed
                if (preferred.wireValue > negotiatedFormatLimit.wireValue) return
                if (active.wireValue > negotiatedFormatLimit.wireValue) return
                if (active.wireValue > VideoFormat.HEVC_420.wireValue) return
                val previousCodec = activeFormat.codec
                val pendingCodec = requestedCodec
                val fellBackFromHevc = active.codec == VideoCodec.H264 &&
                    (previousCodec == VideoCodec.HEVC || pendingCodec == VideoCodec.HEVC)
                activeFormat = active
                requestedCodec = active.codec
                if (active.codec == VideoCodec.H264) codecFallbackPending = false
                updateState { current ->
                    current.copy(
                        videoCodec = active.codec,
                        stats = current.stats.copy(videoCodec = active.codec).sanitized()
                    )
                }
                if (fellBackFromHevc) {
                    _notices.tryEmit(SessionNotice.Info("当前设备或对端暂不支持 H.265，已自动回退到 H.264。"))
                }
                return
            }
            'U' -> {
                if (frame.size == 5) {
                    peerSound = frame.readI32Be(1)
                    if (peerSound != 0 && localSound != 0) ensureAudioPlayer()
                    if (peerSound == 0) closeAudioPlayer()
                    updateMetrics { it.copy(audioEnabled = localSound != 0) }
                }
                return
            }
            'r' -> {
                if (frame.size == 5) {
                    val token = frame.readI32Be(1)
                    if (token == pendingRttToken && pendingRttToken >= 0) {
                        val elapsedMs = ((System.nanoTime() - rttSentNanos) / 1_000_000L).toInt().coerceAtLeast(0)
                        pendingRttToken = -1
                        updateMetrics { it.copy(rttMs = elapsedMs) }
                    }
                }
                return
            }
            'k' -> {
                if (frame.size == 5) {
                    // 少数对端也会发送 RTT 探测，按协议回送 'r' 保持对称。
                    val reply = byteArrayOf('r'.code.toByte()) + frame.copyOfRange(1, 5)
                    sendControl(reply)
                }
                return
            }
            'L' -> {
                if (frame.size == 1) {
                    announcedDisplays.clear()
                    listingDisplays = true
                }
                return
            }
            'd' -> {
                if (listingDisplays && frame.size >= 14 && announcedDisplays.size < DISPLAY_LIMIT) {
                    val display = RemoteProtocol.parseDisplayEntry(frame)
                    if (display != null && announcedDisplays.none { it.id == display.id }) {
                        announcedDisplays.add(display)
                    }
                }
                return
            }
            'l' -> {
                if (listingDisplays && frame.size == 1 && announcedDisplays.isNotEmpty()) {
                    val list = announcedDisplays.toList()
                    announcedDisplays.clear()
                    listingDisplays = false
                    val selected = list.firstOrNull { it.id == uiState.value.stats.selectedDisplayId }
                        ?: list.firstOrNull { it.primary }
                        ?: list.firstOrNull()
                    updateState {
                        it.copy(
                            remoteDisplays = list,
                            stats = it.stats.copy(remoteDisplays = list).sanitized(),
                            videoWidth = selected?.width?.takeIf { w -> w > 0 } ?: it.videoWidth,
                            videoHeight = selected?.height?.takeIf { h -> h > 0 } ?: it.videoHeight
                        )
                    }
                }
                return
            }
            'T', 't' -> {
                val parsed = RemoteProtocol.parseDisplaySwitch(frame) ?: return
                val (id, boundary) = parsed
                val displays = uiState.value.remoteDisplays
                if (displays.isNotEmpty() && displays.none { it.id == id }) return
                if (op == 't' && uiState.value.stats.selectedDisplayId != id) return
                val formatOnly = op == 't'
                synchronized(videoLock) {
                    displayBoundary = boundary
                    if (!formatOnly) displayReady = false
                    needDisplayIdr = true
                    decoder?.flush()
                }
                if (interactive && !formatOnly) sendReset()
                val switchedDisplay = displays.firstOrNull { it.id == id }
                updateState {
                    it.copy(
                        stats = it.stats.copy(selectedDisplayId = id).sanitized(),
                        videoWidth = switchedDisplay?.width ?: it.videoWidth,
                        videoHeight = switchedDisplay?.height ?: it.videoHeight
                    )
                }
                _notices.tryEmit(SessionNotice.Info("正在切换远端显示器。"))
                return
            }
            'J' -> return
            else -> return
        }
    }

    private suspend fun handleAuthRequired(reply: RemoteProtocol.HostReply.AuthRequired) {
        val mode = reply.mode
        if (reply.retryAfterError) {
            if (mode == AccessModes.FIXED_PASSWORD) {
                identityStore.forgetPassword(devicePublicKeyHex)
            }
            lastSubmittedPassword = null
            lastRememberPassword = false
            lastAuthMode = mode
            updateState { it.copy(phase = SessionPhase.PasswordRequired(mode, retryAfterError = true)) }
            phaseDeadlineNanos = System.nanoTime() + AUTH_TIMEOUT_MS * 1_000_000L
            return
        }
        if (mode == AccessModes.FIXED_PASSWORD) {
            val remembered = identityStore.rememberedPassword(devicePublicKeyHex)
            if (remembered != null) {
                val response = RemoteProtocol.buildAuthResponse(remembered)
                if (response != null && controlIo?.sendFrame(response) == true) {
                    lastAuthMode = mode
                    lastSubmittedPassword = remembered
                    // 已记住的固定密码自动复用，成功后保持持久化，不因本次未手动勾选而被清除。
                    lastRememberPassword = true
                    updateState { it.copy(phase = SessionPhase.WaitingApproval) }
                    phaseDeadlineNanos = System.nanoTime() + AUTH_TIMEOUT_MS * 1_000_000L
                    return
                }
            }
        }
        lastSubmittedPassword = null
        lastRememberPassword = false
        lastAuthMode = mode
        updateState { it.copy(phase = SessionPhase.PasswordRequired(mode, retryAfterError = false)) }
        phaseDeadlineNanos = System.nanoTime() + AUTH_TIMEOUT_MS * 1_000_000L
    }

    private suspend fun startViewing(reply: RemoteProtocol.HostReply.Ready, rawReply: ByteArray) {
        if (reply.interactive != interactive) {
            requestEnd(SessionEnd("对方确认了未协商的桌面模式。", false, false, false))
            return
        }
        // 导出 60B 视频 SRTP 密钥（前 30B 接收、后 30B 反馈发送）与 30B 音频密钥。
        val tls = controlTls
        if (tls == null) {
            requestEnd(SessionEnd("桌面加密通道已关闭。", true, true, false))
            return
        }
        val keys = tls.exportKeyingMaterial(
            ProtocolConstants.EXPORTER_DESKTOP_SRTP,
            null,
            ProtocolConstants.DESKTOP_SRTP_MATERIAL_BYTES
        )
        if (keys == null || keys.size != 60) {
            requestEnd(SessionEnd("无法导出视频解密密钥。", true, true, false))
            return
        }
        val videoReceiveKey = keys.copyOfRange(0, 30)
        val viewerSendKey = keys.copyOfRange(30, 60)
        val audioKey = if (reply.rich) {
            tls.exportKeyingMaterial(ProtocolConstants.EXPORTER_SYSTEM_AUDIO, null, 30)
        } else null
        if (reply.rich && (audioKey == null || audioKey.size != 30)) {
            requestEnd(SessionEnd("无法导出音频解密密钥。", true, true, false))
            return
        }
        val videoCtx = SrtpSession.create(videoReceiveKey, ProtocolConstants.VIDEO_SSRC)
        val feedbackCtx = SrtpSession.create(viewerSendKey, ProtocolConstants.VIEWER_SSRC)
        val audioCtx = audioKey?.let { SrtpSession.create(it, ProtocolConstants.AUDIO_SSRC) }
        if (videoCtx == null || feedbackCtx == null || (reply.rich && audioCtx == null)) {
            videoCtx?.close()
            feedbackCtx?.close()
            audioCtx?.close()
            requestEnd(SessionEnd("无法初始化加密媒体会话。", true, true, false))
            return
        }
        videoSrtp = videoCtx
        feedbackSrtp = feedbackCtx
        audioSrtp = audioCtx

        richMedia = reply.rich
        adaptiveVideo = reply.adaptive
        extendedDesktop = reply.extended
        rttProtocol = reply.rttProtocol
        frameRateProtocol = reply.frameRateProtocol
        codecProtocol = reply.codecProtocol
        cursorProtocol = reply.cursorProtocol
        cursorShapeProtocol = reply.cursorShapeProtocol
        if (interactive && cursorProtocol && cursorShapeProtocol && !reply.captureCursor) {
            synchronized(cursorLock) { cursorReceiver = CursorShapeReceiver(::decodeCursorPng) }
        }
        if (interactive) {
            val io = controlIo ?: return
            val abort = activeAbort ?: return
            pointerSender = PointerSender(
                scope = sessionScope ?: return,
                sendFast = { move ->
                    RemoteProtocol.buildPointerRtcp(move)?.let { feedbackCtx.protectRtcp(it) }
                        ?.let { sendMediaPacket(it) }
                },
                sendReliable = { frame ->
                    if (!abort.isCompleted && !io.sendFrame(frame)) {
                        abort.complete(SessionEnd("桌面连接已断开。", true, true, false))
                    }
                }
            )
        }
        capsLockProtocol = reply.capsLockProtocol
        initialMediaPrefsProtocol = reply.initialMediaPrefsProtocol
        stopReasonProtocol = reply.stopReasonProtocol
        // Android 仅协商到 HEVC 4:2:0，记录会话实际协商上限与生效格式。
        val negotiatedLimit = if (reply.formatLimit.wireValue > VideoFormat.HEVC_420.wireValue) {
            VideoFormat.HEVC_420
        } else {
            reply.formatLimit
        }
        negotiatedFormatLimit = negotiatedLimit
        activeFormat = reply.format
        hevcSupported = localHevcSupported && reply.codecProtocol &&
            reply.formatLimit.wireValue >= VideoFormat.HEVC_420.wireValue
        bitrateControlSupported = false
        bitrateLimitMbps = 0
        codecFallbackPending = false
        requestedCodec = activeFormat.codec
        expectedFormatLimit = negotiatedLimit
        negotiatedQualityLimit = reply.qualityLimit
        negotiatedFrameRateLimit = reply.frameRateLimit
        if (!internet) {
            remoteUdpPort = reply.hostUdpPort
        }
        val codec = activeFormat.codec
        synchronized(videoLock) {
            decoder = VideoDecoder(
                initialCodec = codec,
                surface = currentSurface,
                onCodecError = { failedCodec, _ -> handleDecoderCodecError(failedCodec) }
            )
        }
        videoDecoderConfigured = true
        displayReady = true
        needDisplayIdr = false
        displayBoundary = 0

        // 固定密码验证成功且用户勾选记住时才持久化；一次性动态密码绝不记住。
        if (lastAuthMode == AccessModes.FIXED_PASSWORD) {
            val secret = lastSubmittedPassword
            if (secret != null) {
                if (lastRememberPassword) {
                    identityStore.rememberPassword(devicePublicKeyHex, secret)
                } else {
                    identityStore.forgetPassword(devicePublicKeyHex)
                }
            }
        }
        lastSubmittedPassword = null
        lastAuthMode = ""
        lastRememberPassword = false

        val resolvedPeerOs = reply.peerOs.takeIf { it != 0 }
            ?: lastDevice?.os?.let { DesktopOs.fromName(it) }
            ?: 0

        viewingSinceNanos = System.nanoTime()
        updateState {
            it.copy(
                phase = SessionPhase.Viewing,
                routeKind = routeKind,
                peerOs = resolvedPeerOs,
                videoCodec = activeFormat.codec,
                hevcSupported = hevcSupported,
                bitrateLimitMbps = 0,
                bitrateControlSupported = false,
                stats = it.stats.copy(
                    routeKind = routeKind,
                    routeLabel = routeKind.label,
                    tlsVersion = controlTls?.info()?.getOrNull(0).orEmpty(),
                    cipherSuite = controlTls?.info()?.getOrNull(1).orEmpty(),
                    quality = reply.quality,
                    frameRate = reply.frameRate,
                    videoCodec = activeFormat.codec,
                    hevcSupported = hevcSupported,
                    bitrateLimitMbps = 0,
                    bitrateControlSupported = false,
                    remoteDisplays = it.remoteDisplays,
                    selectedDisplayId = it.stats.selectedDisplayId
                ).sanitized()
            )
        }
        lastSeenNanos = System.nanoTime()
        lastKeepaliveNanos = lastSeenNanos
        startMedia(abort = activeAbort ?: CompletableDeferred())
        val prefs = identityStore.snapshot().preferences
        if (prefs.autoAudio && reply.rich) {
            setAudioEnabled(true)
        }
    }

    private fun startMedia(abort: CompletableDeferred<SessionEnd>) {
        if (mediaStarted) return
        val scope = sessionScope ?: return
        val incoming = if (internet) {
            pendingWanMediaIncoming ?: return
        } else {
            val udp = udpSocket ?: return
            // 将阻塞的局域网接收与缺片计时分开；有界队列避免解码器繁忙时积压过多数据。
            val packets = Channel<ByteArray>(256)
            scope.launch(Dispatchers.IO) {
                try {
                    val buffer = ByteArray(2048)
                    while (isActive) {
                        val packet = DatagramPacket(buffer, buffer.size)
                        udp.receive(packet)
                        packets.send(packet.data.copyOfRange(packet.offset, packet.offset + packet.length))
                    }
                } catch (_: Throwable) {
                }
                if (isActive && !abort.isCompleted) {
                    requestEnd(SessionEnd("无法更新桌面，请检查局域网 UDP 连接。", true, true, false))
                }
            }
            packets
        }
        mediaStarted = true
        scope.launch {
            // 每个会话独立重组。只在有未决分片时安排一个唤醒，静止画面无后续包也能补发。
            val assembler = RtpVideoAssembler()
            val wakeup = ByteArray(0)
            var scheduled = false
            for (packet in incoming) {
                if (!isActive || abort.isCompleted) break
                if (packet === wakeup) {
                    scheduled = false
                    processVideoFrames(assembler, assembler.poll())
                } else {
                    handleMediaPacket(packet, assembler)
                }
                if (assembler.hasPendingFrames && !scheduled) {
                    scheduled = true
                    launch {
                        delay(MEDIA_POLL_MS)
                        incoming.send(wakeup)
                    }
                }
            }
        }
    }

    // ============================ 媒体解密与解码 ============================

    private suspend fun handleMediaPacket(wire: ByteArray, assembler: RtpVideoAssembler) {
        if (wire.size < 14 || wire.size > 2048) return
        val b0 = wire[0].toInt() and 0xff
        val b1 = wire[1].toInt() and 0xff
        if (b0 == 0x80 && (b1 and 0x7f) == RtpParser.PT_OPUS) {
            val ctx = audioSrtp ?: return
            val plain = ctx.unprotectRtp(wire) ?: return
            val parsed = RtpParser.parseAudioPacket(plain) ?: return
            val expectedGeneration = computeAudioGeneration()
            if (expectedGeneration != null && parsed.generation != expectedGeneration) return
            if (localSound == 0) return
            ensureAudioPlayer()
            audioPlayer?.playPacket(parsed.payload)
            return
        }
        val ctx = videoSrtp ?: return
        val plain = ctx.unprotectRtp(wire) ?: return
        // 统计接收到的视频负载字节数（扣除 20 字节 RTP 头）。
        if (plain.size > 20) bytesCounter.addAndGet((plain.size - 20).toLong())
        processVideoFrames(assembler, assembler.push(plain))
    }

    private suspend fun processVideoFrames(assembler: RtpVideoAssembler, frames: List<AssembledVideoFrame>) {
        val lost = assembler.consumePacketLossFlag()
        for (nack in assembler.consumeNacks()) {
            val plain = RemoteProtocol.buildNackRtcp(nack.base, nack.mask)
            val protected = feedbackSrtp?.protectRtcp(plain) ?: continue
            sendMediaPacket(protected)
        }
        var gotKeyframe = false
        frames.forEach { frame ->
            framesCounter.incrementAndGet()
            val ack = synchronized(videoLock) {
                // 切屏请求发出后先等控制端给出边界，编码切换也必须从该边界后的关键帧开始。
                if (extendedDesktop && !displayReady && !needDisplayIdr) return@forEach
                if (extendedDesktop && needDisplayIdr) {
                    val signedDelta = (frame.timestamp - displayBoundary.toLong()).toInt()
                    if (!frame.keyframe || signedDelta < 0) return@forEach
                    needDisplayIdr = false
                }
                decoder?.decode(frame)
                if (frame.keyframe) gotKeyframe = true
                if (extendedDesktop && !displayReady) {
                    displayReady = true
                    displayBoundary
                } else null
            }
            syncVideoSizeFromDecoder()
            if (ack != null) sendControl(RemoteProtocol.buildDisplayAck(ack))
        }
        // 同批的有效关键帧若已恢复参考链就无需再请求；后续又损坏时仍须重试。
        if (lost && (!gotKeyframe || assembler.needsKeyframe)) {
            decoder?.onVideoLoss()
            requestKeyframeThrottled()
        }
    }

    /** 将解码器当前输出分辨率同步到 uiState，仅值变化时更新以避免高频重组。 */
    private fun syncVideoSizeFromDecoder() {
        val dec = decoder ?: return
        val width = dec.videoWidth
        val height = dec.videoHeight
        if (width <= 0 || height <= 0) return
        val current = uiState.value
        if (current.videoWidth == width && current.videoHeight == height) return
        updateState { it.copy(videoWidth = width, videoHeight = height) }
    }

    private suspend fun sendMediaPacket(wire: ByteArray) {
        if (wire.isEmpty() || wire.size > 2048) return
        if (internet) {
            val sid = wanSid ?: return
            networkBridge.writeChannel(sid, 3, wire)
        } else {
            val udp = udpSocket ?: return
            val address = remoteUdpAddress ?: return
            if (remoteUdpPort <= 0) return
            withContext(Dispatchers.IO) {
                runCatching { udp.send(DatagramPacket(wire, wire.size, address, remoteUdpPort)) }
            }
        }
    }

    private suspend fun requestKeyframeThrottled() {
        // 丢包检测与首帧超时在两个协程上触发，合用同一份 100ms 请求预算。
        synchronized(stateLock) {
            val now = System.nanoTime()
            if (lastPliNanos != 0L && now - lastPliNanos < 100_000_000L) return
            lastPliNanos = now
        }
        val ctx = feedbackSrtp ?: return
        val protected = ctx.protectRtcp(RemoteProtocol.buildPliRtcp()) ?: return
        sendMediaPacket(protected)
    }

    private fun computeAudioGeneration(): Long? {
        if (peerSound == 0 || localSound == 0) return null
        return (peerSound.toLong() shl 32) or (localSound.toLong() and 0xffffffffL)
    }

    private fun ensureAudioPlayer() {
        if (audioPlayer == null) {
            audioPlayer = AudioPlayer().also { it.start() }
        }
    }

    private fun closeAudioPlayer() {
        runCatching { audioPlayer?.close() }
        audioPlayer = null
    }

    /**
     * 处理解码器上报的编解码错误：HEVC 解码失败时自动请求被控端降级回 H.264。
     * 通过 codecFallbackPending 防重入，避免每帧失败重复发送导致控制通道刷屏。
     */
    private fun handleDecoderCodecError(codec: VideoCodec) {
        if (codec != VideoCodec.HEVC) return
        if (uiState.value.phase != SessionPhase.Viewing || !codecProtocol) return
        if (activeFormat.codec != VideoCodec.HEVC && requestedCodec != VideoCodec.HEVC) return
        val shouldSend = synchronized(stateLock) {
            if (codecFallbackPending) {
                false
            } else {
                codecFallbackPending = true
                true
            }
        }
        if (!shouldSend) return
        sessionScope?.launch {
            if (uiState.value.phase != SessionPhase.Viewing) {
                codecFallbackPending = false
                return@launch
            }
            val sent = sendControl(RemoteProtocol.buildCodecFallback(VideoFormat.HEVC_420))
            if (!sent) {
                codecFallbackPending = false
            } else {
                _notices.tryEmit(SessionNotice.Info("H.265 解码失败，正在请求回退到 H.264。"))
            }
        }
    }

    private fun randomOddSoundId(): Int {
        while (true) {
            val value = random.nextInt() or 1
            if (value != 0) return value
        }
    }

    // ============================ 数据通道（剪贴板 / 文件） ============================

    private suspend fun setupLanDataChannel(host: String, port: Int, token: ByteArray) {
        closeDataChannel()
        val deadline = System.nanoTime() + DATA_CHANNEL_TLS_TIMEOUT_MS * 1_000_000L
        val socket = Socket()
        var tls: TlsRpkSession? = null
        var established = false
        try {
            withContext(Dispatchers.IO) {
                socket.tcpNoDelay = true
                val remaining = ((deadline - System.nanoTime()) / 1_000_000L).coerceAtLeast(1L).toInt()
                socket.connect(InetSocketAddress(host, port), remaining)
                socket.soTimeout = 250
            }
            val output = socket.getOutputStream()
            tls = TlsRpkSession.create(localSeed, devicePublicKey, null, isServer = false) ?: return
            var status = tls.feed(ByteArray(0))
            if (!flushTlsToSocket(tls, output) || status < 0) return
            val input = socket.getInputStream()
            while (status == TlsRpkSession.FEED_CONTINUE) {
                val chunk = readSocketWithDeadline(input, deadline) ?: return
                status = tls.feed(chunk)
                if (!flushTlsToSocket(tls, output)) return
                if (status < 0) return
            }
            if (status != TlsRpkSession.FEED_READY) return
            if (!kotlinx.coroutines.currentCoroutineContext().isActive) return
            socket.soTimeout = 0
            dataSocket = socket
            dataTls = tls
            dataToken = token.copyOf()
            val io = TlsChannelIo(
                session = tls,
                prefixLength = 2,
                maxFrameBytes = RemoteProtocol.MAX_DATA_FRAME_BYTES,
                writeWire = { bytes ->
                    output.write(bytes)
                    output.flush()
                }
            )
            dataIo = io
            dataReady = true
            dataAuthenticated = true
            dataBound = false
            val scope = sessionScope ?: return
            dataJob = scope.launch(Dispatchers.IO) {
                try {
                    val reader = socket.getInputStream()
                    val buffer = ByteArray(16384)
                    while (isActive) {
                        val n = reader.read(buffer)
                        if (io !== dataIo || !isActive) return@launch
                        if (n < 0) break
                        if (n == 0) continue
                        val result = io.receive(buffer.copyOfRange(0, n))
                        if (result.status < 0) {
                            closeDataChannel("剪贴板与文件连接已中断。")
                            return@launch
                        }
                        for (frame in result.frames) {
                            if (io !== dataIo || !isActive) return@launch
                            handleDataFrame(frame)
                        }
                    }
                } catch (_: Throwable) {
                }
                if (io === dataIo) closeDataChannel("剪贴板与文件连接已中断。")
            }
            if (!io.sendFrame("h".toByteArray(StandardCharsets.US_ASCII) + token)) {
                closeDataChannel("剪贴板与文件连接已中断。")
                return
            }
            established = true
        } catch (_: Throwable) {
            closeDataChannel()
        } finally {
            if (!established) {
                runCatching { socket.close() }
                runCatching { tls?.close() }
                closeDataChannel()
            }
        }
    }

    private fun prepareWanDataChannel(token: ByteArray) {
        closeDataChannel()
        dataToken = token.copyOf()
        wanDataIncoming = Channel(Channel.UNLIMITED)
    }

    private suspend fun setupWanDataChannel() {
        val sid = wanSid ?: return
        val binding = wanBinding ?: return
        val token = dataToken ?: return
        val incoming = wanDataIncoming ?: return
        val dataBinding = RemoteProtocol.wanDataBinding(binding, token)
        val tls = TlsRpkSession.create(localSeed, devicePublicKey, dataBinding, isServer = false)
            ?: run {
                closeDataChannel("剪贴板与文件连接已中断。")
                return
            }
        dataTls = tls
        val io = TlsChannelIo(
            session = tls,
            prefixLength = 2,
            maxFrameBytes = RemoteProtocol.MAX_DATA_FRAME_BYTES,
            writeWire = { bytes ->
                if (!networkBridge.writeChannel(sid, 2, token + bytes)) throw IOException("数据通道发送失败")
            }
        )
        dataIo = io
        dataReady = false
        dataAuthenticated = false
        dataBound = false
        val scope = sessionScope ?: run {
            closeDataChannel("剪贴板与文件连接已中断。")
            return
        }
        val bindBytes = "wan/1".toByteArray(StandardCharsets.US_ASCII) + dataBinding
        dataJob = scope.launch {
            try {
                val initial = io.startHandshake()
                if (initial.status < 0) {
                    closeDataChannel("剪贴板与文件连接已中断。")
                    return@launch
                }
                var readyHandled = false
                var awaitBind = false
                if (initial.status == TlsRpkSession.FEED_READY) {
                    readyHandled = true
                    awaitBind = true
                    if (!io.sendFrame(bindBytes)) {
                        closeDataChannel("剪贴板与文件连接已中断。")
                        return@launch
                    }
                }
                for (bytes in incoming) {
                    if (io !== dataIo || !isActive) return@launch
                    val result = io.receive(bytes)
                    if (io !== dataIo || !isActive) return@launch
                    if (result.status < 0) {
                        closeDataChannel("剪贴板与文件连接已中断。")
                        return@launch
                    }
                    if (result.status == TlsRpkSession.FEED_READY && !readyHandled) {
                        readyHandled = true
                        awaitBind = true
                        if (!io.sendFrame(bindBytes)) {
                            closeDataChannel("剪贴板与文件连接已中断。")
                            return@launch
                        }
                    }
                    for (frame in result.frames) {
                        if (awaitBind) {
                            if (!frame.contentEquals(bindBytes)) {
                                closeDataChannel("剪贴板与文件连接已中断。")
                                return@launch
                            }
                            awaitBind = false
                            dataAuthenticated = true
                            if (!io.sendFrame("h".toByteArray(StandardCharsets.US_ASCII) + token)) {
                                closeDataChannel("剪贴板与文件连接已中断。")
                                return@launch
                            }
                        } else if (dataAuthenticated) {
                            handleDataFrame(frame)
                        }
                    }
                }
            } catch (_: Throwable) {
            }
            if (io === dataIo) closeDataChannel("剪贴板与文件连接已中断。")
        }
    }

    private suspend fun handleDataFrame(frame: ByteArray) {
        if (frame.isEmpty()) return
        if (!dataBound) {
            val token = dataToken ?: return
            val expected = "h".toByteArray(StandardCharsets.US_ASCII) + token
            if (frame.contentEquals(expected)) {
                dataBound = true
                dataLocalClip = false
                dataPeerClip = false
                clipboardMutex.withLock {
                    val enabled = uiState.value.clipboardSyncEnabled
                    dataLocalClip = enabled
                    sendDataFrame(if (enabled) "E".toByteArray(StandardCharsets.US_ASCII) else "e".toByteArray(StandardCharsets.US_ASCII))
                }
            } else {
                closeDataChannel("剪贴板与文件连接已中断。")
            }
            return
        }
        if (frame.size == 1 && (frame[0] == 'E'.code.toByte() || frame[0] == 'e'.code.toByte())) {
            clipboardMutex.withLock {
                dataPeerClip = frame[0] == 'E'.code.toByte()
                if (!dataPeerClip) {
                    clipboardGeneration.incrementAndGet()
                    clearClipboardStateLocked()
                }
            }
            return
        }
        val op = frame[0].toInt().toChar()
        if (op == 'b' || op == 't' || op == 'k' || op == 'g' || op == 'x' || op == 'w') {
            handleClipboardFrame(frame)
            return
        }
        handleFileFrame(frame)
    }

    private suspend fun handleClipboardFrame(frame: ByteArray) {
        clipboardMutex.withLock {
            if (!clipboardActive()) return@withLock
            val op = frame[0].toInt().toChar()
            if (frame.size < 9) return@withLock
            val revision = frame.readU64Be(1)
            when (op) {
                'k', 'x', 'w' -> {
                    if (frame.size != 9 || revision == 0L) return@withLock
                    if (op == 'w') {
                        if (clipboardReceivingRevision != revision) return@withLock
                        clipboardReceivingRevision = 0L
                        clipboardIncoming.reset()
                        clipboardExpectedBytes = 0
                    } else {
                        if (clipboardPendingRevision != revision) {
                            if (op == 'x' && clipboardReceivingRevision == revision) {
                                clipboardReceivingRevision = 0L
                                clipboardIncoming.reset()
                            }
                            return@withLock
                        }
                        clipboardPendingRevision = 0L
                        clipboardPendingData = null
                        clipboardPendingOffset = 0
                    }
                    return@withLock
                }
                'b', 'g' -> {
                    if (frame.size != 13 || revision == 0L || revision == -1L) return@withLock
                    val size = frame.readU32Be(9)
                    if (size > RemoteProtocol.MAX_CLIPBOARD_TEXT_BYTES.toLong() || (op == 'g' && size == 0L)) {
                        sendDataFrame(byteArrayOf('x'.code.toByte()) + u64Be(revision))
                        return@withLock
                    }
                    if (op == 'g') {
                        // 阶段 2 核心暂不安装图片剪贴板，明确拒绝并通知对端。
                        sendDataFrame(byteArrayOf('x'.code.toByte()) + u64Be(revision))
                        _notices.tryEmit(SessionNotice.Info("已忽略对方发送的图片剪贴板（当前仅支持文字）。"))
                        return@withLock
                    }
                    if (revision < clipboardRevision ||
                        (revision == clipboardRevision && compareKeys(revisionKeyPeer(), clipboardWriterKey) <= 0)
                    ) return@withLock
                    if (clipboardPendingRevision != 0L) {
                        clipboardPendingRevision = 0L
                        clipboardPendingData = null
                        clipboardPendingOffset = 0
                    }
                    clipboardWriterKey = devicePublicKey.copyOf()
                    clipboardRevision = revision
                    clipboardReceivingRevision = revision
                    clipboardExpectedBytes = size.toInt()
                    clipboardReceivingImage = false
                    clipboardIncoming.reset()
                    if (clipboardExpectedBytes == 0) {
                        finishClipboardTextLocked(revision)
                    }
                }
                't' -> {
                    if (revision != clipboardReceivingRevision || clipboardReceivingRevision == 0L) return@withLock
                    if (frame.size <= 9) return@withLock
                    val payloadLen = frame.size - 9
                    if (payloadLen > clipboardExpectedBytes - clipboardIncoming.size()) return@withLock
                    clipboardIncoming.write(frame, 9, payloadLen)
                    if (clipboardIncoming.size() == clipboardExpectedBytes) {
                        finishClipboardTextLocked(revision)
                    }
                }
            }
        }
    }

    private suspend fun finishClipboardTextLocked(revision: Long) {
        val content = clipboardIncoming.toByteArray()
        clipboardIncoming.reset()
        clipboardExpectedBytes = 0
        clipboardReceivingRevision = 0L
        val text = decodeUtf8Strict(content)
        if (text == null) {
            closeDataChannel("剪贴板数据编码无效。")
            return
        }
        if (!clipboardActive()) return
        _clipboardText.tryEmit(ClipboardDelivery(clipboardGeneration.get(), text))
        _notices.tryEmit(SessionNotice.ClipboardReceived(text))
        sendDataFrame(byteArrayOf('k'.code.toByte()) + u64Be(revision))
    }

    private fun revisionKeyPeer(): ByteArray = devicePublicKey

    private fun compareKeys(a: ByteArray, b: ByteArray): Int {
        val n = minOf(a.size, b.size)
        for (i in 0 until n) {
            val diff = (a[i].toInt() and 0xff) - (b[i].toInt() and 0xff)
            if (diff != 0) return diff
        }
        return a.size - b.size
    }

    private fun clearClipboardStateLocked() {
        clipboardIncoming.reset()
        clipboardExpectedBytes = 0
        clipboardPendingRevision = 0L
        clipboardReceivingRevision = 0L
        clipboardPendingData = null
        clipboardPendingOffset = 0
        clipboardReceivingImage = false
    }

    private suspend fun sendDataFrame(frame: ByteArray): Boolean =
        dataIo?.sendFrame(frame) ?: false

    private suspend fun handleFileFrame(frame: ByteArray) {
        if (frame.size < 17) return
        val op = frame[0].toInt().toChar()
        val id = frame.copyOfRange(1, 17)
        when (op) {
            'O', 'F' -> {
                val directory = op == 'F'
                val nameOffset = if (directory) 29 else 25
                if (frame.size < nameOffset) return
                val total = frame.readU64Be(17)
                if (total < 0) return
                val name = decodeUtf8Strict(frame.copyOfRange(nameOffset, frame.size)).orEmpty().ifEmpty { "文件" }
                fileTransferId = id
                fileTransferReceiving = true
                fileTransferName = name
                fileTransferTotal = total
                fileTransferProgress = 0L
                val status = FileTransferStatus(
                    active = true,
                    receiving = true,
                    name = name,
                    totalBytes = total,
                    transferredBytes = 0L,
                    notice = "对方请求发送${if (directory) "文件夹" else "文件"}：$name"
                )
                _fileStatus.value = status
                _notices.tryEmit(SessionNotice.FileTransfer(status))
            }
            'X' -> {
                if (fileTransferId?.contentEquals(id) == true) {
                    clearFileStatus("对方已取消文件传输。")
                }
            }
            'A' -> {
                if (fileTransferId?.contentEquals(id) == true) {
                    val status = _fileStatus.value.copy(notice = "已接受文件传输。")
                    _fileStatus.value = status
                    _notices.tryEmit(SessionNotice.FileTransfer(status))
                }
            }
            'D' -> {
                if (fileTransferReceiving && fileTransferId?.contentEquals(id) == true && frame.size > 17) {
                    val chunk = frame.size - 17
                    fileTransferProgress = (fileTransferProgress + chunk).coerceAtMost(fileTransferTotal)
                    val status = _fileStatus.value.copy(
                        transferredBytes = fileTransferProgress,
                        notice = "正在接收 ${fileTransferName}..."
                    )
                    _fileStatus.value = status
                    _notices.tryEmit(SessionNotice.FileTransfer(status))
                    // 阶段 2 仅提供状态提示；按桌面端停等协议确认后由上层决定是否保存。
                    sendDataFrame(byteArrayOf('P'.code.toByte()) + id + u64Be(fileTransferProgress))
                }
            }
            'Z' -> {
                if (fileTransferId?.contentEquals(id) == true) {
                    clearFileStatus("文件传输已结束。")
                    val status = FileTransferStatus(notice = "文件传输已完成。")
                    _fileStatus.value = status
                    _notices.tryEmit(SessionNotice.FileTransfer(status))
                }
            }
            'H' -> {
                if (fileTransferId?.contentEquals(id) == true) {
                    clearFileStatus("文件传输已完成。")
                }
            }
            else -> Unit
        }
    }

    private fun clearFileStatus(notice: String = "") {
        fileTransferId = null
        fileTransferReceiving = false
        fileTransferName = ""
        fileTransferTotal = 0L
        fileTransferProgress = 0L
        val status = FileTransferStatus(active = false, notice = notice)
        _fileStatus.value = status
        if (notice.isNotEmpty()) _notices.tryEmit(SessionNotice.FileTransfer(status))
    }

    private fun closeDataChannel(notice: String = "", emitNotice: Boolean = false) {
        dataJob?.cancel()
        dataJob = null
        dataIo = null
        val tls = dataTls
        dataTls = null
        val socket = dataSocket
        dataSocket = null
        wanDataIncoming?.cancel()
        wanDataIncoming = null
        dataToken = null
        dataReady = false
        dataAuthenticated = false
        dataBound = false
        dataLocalClip = false
        dataPeerClip = false
        clipboardGeneration.incrementAndGet()
        clipboardRevision = 0L
        clipboardPendingRevision = 0L
        clipboardReceivingRevision = 0L
        clipboardIncoming.reset()
        clipboardPendingData = null
        clearFileStatus()
        runCatching { socket?.close() }
        runCatching { tls?.close() }
        if (notice.isNotEmpty()) {
            _notices.tryEmit(SessionNotice.Info(notice))
        }
    }

    // ============================ 公共辅助与资源释放 ============================

    private fun canSendInput(): Boolean =
        uiState.value.phase == SessionPhase.Viewing && interactive

    private suspend fun sendControl(payload: ByteArray): Boolean {
        val io = controlIo ?: return false
        if (!controlAuthenticated) return false
        return io.sendFrame(payload)
    }

    private fun requestEnd(end: SessionEnd): Boolean {
        val abort = activeAbort ?: return false
        if (abort.isCompleted) return false
        return abort.complete(end)
    }

    private fun updateState(transform: (RemoteSessionUiState) -> RemoteSessionUiState) {
        synchronized(stateLock) {
            _uiState.value = transform(_uiState.value)
        }
    }

    private fun updateMetrics(transform: (SessionMetrics) -> SessionMetrics) {
        synchronized(stateLock) {
            val current = _uiState.value
            _uiState.value = current.copy(stats = transform(current.stats).sanitized())
        }
    }

    private fun updateRouteState(kind: ConnectionRouteKind) {
        updateState {
            it.copy(
                routeKind = kind,
                stats = it.stats.copy(routeKind = kind, routeLabel = kind.label).sanitized()
            )
        }
    }

    private fun selectedQualityLimit(prefs: UserPreferences): VideoQuality =
        if (prefs.preferredQuality >= VideoQuality.HD) prefs.preferredQuality else VideoQuality.HD

    private fun selectedFrameRateLimit(prefs: UserPreferences): Int =
        if (prefs.preferredFps in listOf(30, 60, 120)) prefs.preferredFps else 60

    private suspend fun closeControlResources() {
        controlIo = null
        val tls = controlTls
        controlTls = null
        val socket = controlSocket
        controlSocket = null
        controlTlsReady = false
        controlAuthenticated = false
        controlAwaitBind = false
        runCatching { socket?.close() }
        runCatching { tls?.close() }
    }

    /** 关闭局域网直连尝试期间创建的所有资源，供失败后无缝降级公网。 */
    private suspend fun closeLanAttemptResources() {
        lanReaderActive = false
        closeControlResources()
        val udp = udpSocket
        udpSocket = null
        runCatching { udp?.close() }
        remoteUdpAddress = null
        remoteUdpPort = 0
    }

    private suspend fun cleanupResources(transportLost: Boolean) {
        lanReaderActive = false
        val children = sessionChildren
        children?.cancel()
        sessionChildren = null
        sessionScope = null
        closeDataChannel()
        closeControlResources()
        val udp = udpSocket
        udpSocket = null
        runCatching { udp?.close() }
        remoteUdpAddress = null
        remoteUdpPort = 0
        // 先关闭套接字唤醒阻塞读，再等待旧读写协程退出，避免误清下一次会话的资源。
        children?.join()
        pointerSender = null
        synchronized(cursorLock) {
            cursorReceiver = null
            _cursorShape.value = null
        }
        runCatching { videoSrtp?.close() }
        runCatching { feedbackSrtp?.close() }
        runCatching { audioSrtp?.close() }
        videoSrtp = null
        feedbackSrtp = null
        audioSrtp = null
        val dec = decoder
        decoder = null
        videoDecoderConfigured = false
        runCatching { dec?.close() }
        closeAudioPlayer()
        localSound = 0
        peerSound = 0
        // 会话结束时重置编码协商与码率控制状态，避免下次连接残留旧值。
        localHevcSupported = false
        expectedFormatLimit = VideoFormat.AVC_420
        negotiatedFormatLimit = VideoFormat.AVC_420
        activeFormat = VideoFormat.AVC_420
        hevcSupported = false
        bitrateControlSupported = false
        bitrateLimitMbps = 0
        codecFallbackPending = false
        requestedCodec = null
        pendingWanMediaIncoming = null
        val sid = wanSid
        wanSid = null
        wanBinding = null
        if (sid != null) {
            withContext(NonCancellable) {
                runCatching { networkBridge.stopCall(sid, transportLost) }
            }
        }
        activeAbort = null
    }
}
