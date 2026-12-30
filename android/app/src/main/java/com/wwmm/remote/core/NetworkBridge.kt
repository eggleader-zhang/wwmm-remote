package com.wwmm.remote.core

import android.content.Context
import android.os.Build
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.NonCancellable
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.channels.Channel
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.Flow
import kotlinx.coroutines.flow.MutableSharedFlow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.SharedFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asSharedFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.emptyFlow
import kotlinx.coroutines.flow.receiveAsFlow
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext
import kotlinx.coroutines.withTimeoutOrNull
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonElement
import kotlinx.serialization.json.JsonNull
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonObjectBuilder
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.booleanOrNull
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.contentOrNull
import kotlinx.serialization.json.doubleOrNull
import kotlinx.serialization.json.jsonArray
import kotlinx.serialization.json.jsonObject
import kotlinx.serialization.json.longOrNull
import kotlinx.serialization.json.put
import java.io.BufferedInputStream
import java.io.File
import java.io.InputStream
import java.io.OutputStream
import java.security.SecureRandom
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicLong

/** 账号 REST 调用结果。 */
sealed interface ApiResult<out T> {
    data class Success<T>(val value: T) : ApiResult<T>
    data class Failure(val code: String, val message: String) : ApiResult<Nothing>

    val isSuccess: Boolean get() = this is Success
}

/** 账号长连阶段。 */
enum class AccountPhase { LOGGED_OUT, CONNECTING, ONLINE, OFFLINE, ERROR }

/** 账号长连状态快照（绝不包含服务器地址、IP 或端口）。 */
data class AccountConnectionState(
    val phase: AccountPhase = AccountPhase.LOGGED_OUT,
    val message: String = ""
)

/** Go 辅助进程通知的 `connected` 事件，字段严格对齐 network/internal/agent/path.go。 */
data class ConnectedCall(
    val sid: String,
    val route: String,
    val host: Boolean,
    val peerId: String,
    val peerKey: ByteArray,
    val platform: Int,
    val kind: String,
    val binding: ByteArray
) {
    /** 是否通过互联网加密中继传输。 */
    val isRelay: Boolean get() = route == "relay"

    /** 是否通过主机固定公网 UDP 端口直连（Go 侧 Route == "direct_port"）。 */
    val isDirectPort: Boolean get() = route == "direct_port"
}

sealed interface NetworkEvent {
    val sid: String?
}

data class CallConnected(val call: ConnectedCall) : NetworkEvent {
    override val sid: String get() = call.sid
}

data class CallEnded(override val sid: String, val message: String, val holder: String = "") : NetworkEvent

data class CallDataLost(override val sid: String) : NetworkEvent

data class CallChannelData(
    override val sid: String,
    val channel: Int,
    val data: ByteArray
) : NetworkEvent

/** 安全告警（例如同账号设备公钥 TOFU 变更）。 */
data class SecurityAlertEvent(val message: String) : NetworkEvent {
    override val sid: String? get() = null
}

/** 监听器接口，供会话控制器按通道接收密文与连接生命周期事件。 */
interface NetworkListener {
    fun onChannelData(sid: String, channel: Int, data: ByteArray) {}
    fun onConnected(call: ConnectedCall) {}
    fun onEnded(sid: String, message: String) {}
    fun onDataLost(sid: String) {}
    fun onSecurityAlert(message: String) {}
    fun onDevicesChanged(devices: List<AccountDevice>) {}
    fun onAccountStateChanged(state: AccountConnectionState) {}
}

/**
 * Go `libwwmm_network.so` 辅助进程管道桥接。
 *
 * 帧格式严格对齐 `network/internal/agent/io.go`：
 * `4 字节大端长度 + 1 字节通道类型 (0=JSON 控制, 1=Control, 2=Data, 3=Media)
 *  + [通道 > 0 时 16 字节原始 SID] + 负载`。
 * 长度字段包含类型字节、SID 与负载，不包含自身 4 字节。
 *
 * 账号长连约定：
 * - 账号与桌面协议平台编号约定：桌面端 macOS=1、Windows=2，Android 使用独立平台号 3；
 *   Android 客户端注册、登录、WSS `start` 上报与桌面请求统一使用 [ANDROID_AGENT_PLATFORM] = 3；
 * - 登录/注册成功后立即落盘双 Token 并发送 `start`；
 * - 定时检查 Token 剩余有效期（小于 10 分钟）或收到 `revoked` 自动刷新并发送 `token.update`，
 *   服务端明确拒绝刷新时清理登录态，暂时断网保留凭据等待重试；
 * - 收到 `devices` 快照时执行 TOFU 公钥一致性校验，公钥变更发出安全告警并拒绝该设备；
 * - 全程不记录、不向 UI/日志暴露任何服务器地址、IP 或端口。
 */
class NetworkBridge internal constructor(
    private val identityStore: DeviceIdentityStore,
    private val startHelper: () -> Process?
) {
    constructor(context: Context, identityStore: DeviceIdentityStore) : this(
        identityStore, helperLauncher(File(context.applicationInfo.nativeLibraryDir, "libwwmm_network.so"))
    )

    companion object {
        // CGO 关闭时 Go 侧不能自动识别 Android 版本，由启动它的应用提供真实 SDK 级别。
        internal fun helperCommand(file: File, sdk: Int): ProcessBuilder =
            ProcessBuilder(file.absolutePath).apply {
                environment()["WWMM_ANDROID_SDK_INT"] = sdk.toString()
            }

        private fun helperLauncher(file: File): () -> Process? = {
            if (file.isFile && file.canExecute()) helperCommand(file, Build.VERSION.SDK_INT).start() else null
        }

        private const val TYPE_JSON = 0
        private const val CHANNEL_CONTROL = 1
        private const val CHANNEL_DATA = 2
        private const val CHANNEL_MEDIA = 3
        private const val MAX_FRAME_BYTES = 1 shl 20
        private const val MAX_CHANNEL_PAYLOAD = 16384
        private const val REQUEST_TIMEOUT_MS = 20_000L
        private const val TOKEN_REFRESH_MARGIN_SECONDS = 600L
        private const val REFRESH_CHECK_INTERVAL_MS = 30_000L
        private const val SIGN_DOMAIN = "WWMM/wan/1/"

        /** 生成 32 位小写十六进制会话 ID（16 字节随机数）。 */
        fun randomSessionId(): String {
            val bytes = ByteArray(16)
            SecureRandom().nextBytes(bytes)
            return bytes.toHexLower()
        }

        /** 校验 Go connected 事件允许的路由白名单：P2P 直连、固定端口直连与加密中继。 */
        internal fun isValidRoute(route: String): Boolean =
            route == "direct" || route == "direct_port" || route == "relay"
    }

    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.IO)
    private val processLock = Mutex()
    private val writeMutex = Mutex()
    private val refreshMutex = Mutex()
    // 串行提交登录、登出与刷新结果；等待网络响应时不持有此锁。
    private val accountMutex = Mutex()
    private val json = Json { ignoreUnknownKeys = true }

    @Volatile
    private var process: Process? = null
    @Volatile
    private var writer: OutputStream? = null
    @Volatile
    private var syncedRelayOnly: Boolean? = null
    private var readerJob: Job? = null
    private var refreshJob: Job? = null
    private val started = AtomicBoolean(false)
    private val requestCounter = AtomicLong(0)

    private val pending = ConcurrentHashMap<String, CompletableDeferred<ApiResult<JsonElement>>>()
    private val callChannels = ConcurrentHashMap<String, Channel<NetworkEvent>>()
    private val listeners = CopyOnWriteArrayList<NetworkListener>()

    private val _accountState = MutableStateFlow(AccountConnectionState())
    val accountState: StateFlow<AccountConnectionState> = _accountState.asStateFlow()

    private val _accountDevices = MutableStateFlow<List<AccountDevice>>(emptyList())
    val accountDevices: StateFlow<List<AccountDevice>> = _accountDevices.asStateFlow()

    private val _events = MutableSharedFlow<NetworkEvent>(extraBufferCapacity = 1024)
    val events: SharedFlow<NetworkEvent> = _events.asSharedFlow()

    private val _securityAlerts = MutableSharedFlow<String>(extraBufferCapacity = 32)
    val securityAlerts: SharedFlow<String> = _securityAlerts.asSharedFlow()

    private val _accountNotices = MutableSharedFlow<String>(extraBufferCapacity = 32)
    val accountNotices: SharedFlow<String> = _accountNotices.asSharedFlow()

    /** 启动辅助进程与后台 Token 刷新巡检（幂等）。 */
    fun start() {
        if (!started.compareAndSet(false, true)) return
        scope.launch {
            if (ensureProcess()) accountMutex.withLock {
                val profile = identityStore.snapshot().account
                if (profile != null && profile.accessToken.isNotEmpty() && isValidDeviceId(profile.deviceId)) {
                    startAccountSession(profile)
                }
            }
        }
        refreshJob = scope.launch { tokenRefreshLoop() }
    }

    /** 释放辅助进程与全部后台任务。 */
    fun close() {
        scope.cancel()
        readerJob?.cancel()
        refreshJob?.cancel()
        val proc = process
        process = null
        writer = null
        runCatching { proc?.destroyForcibly() }
        failAllPending()
        callChannels.values.forEach { it.close() }
        callChannels.clear()
    }

    fun addListener(listener: NetworkListener) {
        listeners.addIfAbsent(listener)
    }

    fun removeListener(listener: NetworkListener) {
        listeners.remove(listener)
    }

    /** 返回指定会话的按序事件流（在 dial 前创建，避免丢失首个 connected 事件）。 */
    fun eventsFor(sid: String): Flow<NetworkEvent> =
        callChannels[sid]?.receiveAsFlow() ?: emptyFlow()

    // ============================ 账号 REST 命令 ============================

    suspend fun cloudStatus(): Boolean {
        val result = request("cloud.status") {}
        return when (result) {
            is ApiResult.Success -> {
                val obj = result.value as? JsonObject
                obj?.boolVal("configured") == true
            }
            is ApiResult.Failure -> false
        }
    }

    suspend fun sendEmailCode(email: String, purpose: String): ApiResult<Unit> {
        val result = request("account.sendCode") {
            put("Email", email)
            put("Purpose", purpose)
        }
        return result.mapUnit()
    }

    suspend fun register(
        email: String,
        password: String,
        code: String,
        nickname: String,
        deviceName: String
    ): ApiResult<AuthData> {
        val publicKey = identityStore.publicKey()
        if (publicKey.size != 32) return ApiResult.Failure("sign_error", "设备签名失败")
        val result = request("account.register") {
            put("Email", email)
            put("Password", password)
            put("Code", code)
            put("Nickname", nickname)
            put("Name", sanitizeDeviceName(deviceName))
            put("Platform", ANDROID_AGENT_PLATFORM)
            put("Key", publicKey.toBase64())
        }
        return result.mapAuth()
    }

    suspend fun login(
        email: String,
        password: String,
        deviceName: String
    ): ApiResult<AuthData> {
        val publicKey = identityStore.publicKey()
        if (publicKey.size != 32) return ApiResult.Failure("sign_error", "设备签名失败")
        val result = request("account.login") {
            put("Email", email)
            put("Password", password)
            put("Name", sanitizeDeviceName(deviceName))
            put("Platform", ANDROID_AGENT_PLATFORM)
            put("Key", publicKey.toBase64())
        }
        return result.mapAuth()
    }

    suspend fun resetPassword(email: String, code: String, newPassword: String): ApiResult<Unit> {
        val result = request("account.resetPassword") {
            put("Email", email)
            put("Code", code)
            put("NewPassword", newPassword)
        }
        return result.mapUnit()
    }

    suspend fun refresh(refreshToken: String): ApiResult<AuthData> = refreshMutex.withLock {
        val invalid = ApiResult.Failure("invalid_token", "账号登录已失效，请重新登录")
        // 定时器和长连撤销事件可能同时触发，后到的任务不能重复使用已轮换的令牌。
        if (refreshToken.isEmpty() || identityStore.snapshot().account?.refreshToken != refreshToken) {
            return invalid
        }
        val result = request("account.refresh") { put("RefreshToken", refreshToken) }
        accountMutex.withLock {
            val current = identityStore.snapshot().account
            if (current == null || current.refreshToken != refreshToken) return invalid
            when (result) {
                is ApiResult.Failure -> {
                    if (isSessionInvalidCode(result.code)) expireAccountSession()
                    result
                }
                is ApiResult.Success -> {
                    val auth = parseAuthData(result.value)
                        ?: return ApiResult.Failure("server_error", "账号服务响应异常")
                    identityStore.updateAccount(auth.toProfile(current.relayOnly))
                    if (sendTokenUpdate(auth.accessToken) && _accountState.value.phase == AccountPhase.ONLINE) {
                        sendSettings()
                    }
                    ApiResult.Success(auth)
                }
            }
        }
    }

    suspend fun logout(): ApiResult<Unit> = refreshMutex.withLock {
        val profile = identityStore.snapshot().account
        val token = profile?.accessToken.orEmpty()
        var result: ApiResult<Unit> = ApiResult.Success(Unit)
        if (token.isNotEmpty()) {
            result = request("account.logout") { put("AccessToken", token) }.mapUnit()
        }
        accountMutex.withLock {
            // 在退出请求完成前若已经登录其他账号，不能清除该账号的设备和长连。
            val current = identityStore.snapshot().account
            if (current != null && current.refreshToken != profile?.refreshToken) return result
            clearSession("账号已退出登录。")
        }
        result
    }

    /**
     * 永久注销当前登录账号：校验当前密码后请求服务端永久删除账号与全部设备绑定；
     * 仅在服务端明确成功（或会话已失效）时清理本地账号凭据，本地局域网配对记录保留。
     */
    suspend fun deleteAccount(password: String): ApiResult<Unit> {
        if (password.isEmpty()) {
            return ApiResult.Failure("invalid_request", "请输入当前账号密码")
        }
        return refreshMutex.withLock {
            val profile = identityStore.snapshot().account
                ?: return@withLock ApiResult.Failure("invalid_token", "请先登录账号")
            val result = request("account.deleteAccount") {
                put("AccessToken", profile.accessToken)
                put("Password", password)
            }.mapUnit()
            when (result) {
                is ApiResult.Success -> accountMutex.withLock {
                    val current = identityStore.snapshot().account
                    if (current != null && current.refreshToken != profile.refreshToken) return@withLock
                    clearSession("账号已永久注销。")
                }
                is ApiResult.Failure -> if (result.code == "session_revoked") {
                    accountMutex.withLock {
                        val current = identityStore.snapshot().account
                        if (current != null && current.refreshToken != profile.refreshToken) return@withLock
                        clearSession("账号登录已失效，请重新登录")
                    }
                }
            }
            result
        }
    }

    suspend fun fetchDevices(): ApiResult<List<AccountDevice>> {
        val profile = identityStore.snapshot().account
            ?: return ApiResult.Failure("invalid_token", "请先登录账号")
        val result = request("account.devices") { put("AccessToken", profile.accessToken) }
        return when (result) {
            is ApiResult.Failure -> result
            is ApiResult.Success -> {
                val array = result.value as? JsonArray
                    ?: return ApiResult.Failure("server_error", "账号服务响应异常")
                val devices = processDevices(array)
                ApiResult.Success(devices)
            }
        }
    }

    suspend fun renameDevice(deviceId: String, newName: String): ApiResult<AccountDevice> {
        if (!isValidDeviceId(deviceId)) return ApiResult.Failure("invalid_request", "设备身份无效。")
        val profile = identityStore.snapshot().account
            ?: return ApiResult.Failure("invalid_token", "请先登录账号")
        val result = request("account.patchDevice") {
            put("DeviceID", deviceId)
            put("Name", newName)
            put("AccessToken", profile.accessToken)
        }
        return when (result) {
            is ApiResult.Failure -> result
            is ApiResult.Success -> {
                val summary = result.value as? JsonObject
                    ?: return ApiResult.Failure("server_error", "账号服务响应异常")
                val existing = _accountDevices.value.firstOrNull { it.id == deviceId }
                val updated = if (existing != null) {
                    existing.copy(
                        name = summary.str("name")?.trim()?.takeIf { it.isNotEmpty() } ?: existing.name,
                        receiving = summary.boolVal("receiving") ?: existing.receiving,
                        accessMode = summary.str("access_mode") ?: existing.accessMode,
                        online = summary.boolVal("online") ?: existing.online
                    )
                } else {
                    parseAccountDevice(summary)
                        ?: return ApiResult.Failure("server_error", "账号服务响应异常")
                }
                val next = _accountDevices.value.map { if (it.id == deviceId) updated else it }
                _accountDevices.value = next
                notifyDevices()
                ApiResult.Success(updated)
            }
        }
    }

    suspend fun unbindDevice(deviceId: String): ApiResult<Unit> {
        if (!isValidDeviceId(deviceId)) return ApiResult.Failure("invalid_request", "设备身份无效。")
        val profile = identityStore.snapshot().account
            ?: return ApiResult.Failure("invalid_token", "请先登录账号")
        val result = request("account.deleteDevice") {
            put("DeviceID", deviceId)
            put("AccessToken", profile.accessToken)
        }
        return when (result) {
            is ApiResult.Failure -> result
            is ApiResult.Success -> {
                _accountDevices.value = _accountDevices.value.filterNot { it.id == deviceId }
                identityStore.removeTofu(deviceId)
                notifyDevices()
                ApiResult.Success(Unit)
            }
        }
    }

    // ============================ 呼叫与媒体通道 ============================

    /** 两种策略共用同一个变更判断，避免从仅中继切回直连时误判为重复点击。 */
    suspend fun setRelayOnly(relayOnly: Boolean): Boolean = accountMutex.withLock {
        val identity = identityStore.snapshot()
        if (!identity.hasAccount || identity.account?.relayOnly == relayOnly) return false
        identityStore.setRelayOnly(relayOnly)
        if (_accountState.value.phase == AccountPhase.ONLINE) sendSettings()
        true
    }

    /**
     * 发起公网呼叫（由 Go 侧优先 P2P 直连，失败自动退加密中继）。
     * @param targetId 目标账号设备 ID（12 位数字）
     * @param targetKey 目标 32 字节公钥（用于本地参数校验）
     * @return 会话 SID（32 位十六进制），失败返回 null
     */
    suspend fun dial(
        targetId: String,
        targetKey: ByteArray,
        control: Boolean,
        forceRelay: Boolean = false,
        forceTakeover: Boolean = false
    ): String? = accountMutex.withLock {
        if (!isValidDeviceId(targetId) || targetKey.size != 32) return null
        val relayOnly = identityStore.snapshot().account?.relayOnly ?: return null
        if (!ensureProcess()) return null
        // Go 同时检查进程配置与本次拨号。离线修改或上次写入中断时，先按序补发最新配置。
        if (syncedRelayOnly != relayOnly && !sendSettings()) return null
        val sid = randomSessionId()
        callChannels[sid] = Channel(Channel.UNLIMITED)
        val kind = if (control) "control" else "view"
        val sent = try {
            sendJson(buildJsonObject {
                put("Op", "dial")
                put("Kind", kind)
                put("ID", targetId)
                // 公网直连中断时，仅这一次呼叫走中继，不修改用户的长期路径偏好。
                put("Relay", relayOnly || forceRelay)
                if (forceTakeover) put("Force", true)
                put("SID", sid)
            })
        } catch (cancelled: CancellationException) {
            // 取消恰好发生在管道写入时，控制器还拿不到 SID，由这里清理已发出的呼叫。
            withContext(NonCancellable) { stopCall(sid, transportLost = false) }
            throw cancelled
        }
        if (!sent) {
            callChannels.remove(sid)?.close()
            return null
        }
        return sid
    }

    /** 向指定会话的通道写入密文/媒体数据（channel: 1=Control, 2=Data, 3=Media）。 */
    suspend fun writeChannel(sid: String, channel: Int, data: ByteArray): Boolean {
        if (channel !in CHANNEL_CONTROL..CHANNEL_MEDIA) return false
        if (data.isEmpty() || data.size > MAX_CHANNEL_PAYLOAD) return false
        val rawSid = sid.hexToBytesOrNull() ?: return false
        if (rawSid.size != 16) return false
        val frame = ByteArray(4 + 1 + 16 + data.size)
        writeU32Be(frame, 0, 1 + 16 + data.size)
        frame[4] = channel.toByte()
        rawSid.copyInto(frame, 5)
        data.copyInto(frame, 21)
        return writeRawFrame(frame)
    }

    /** 停止当前呼叫并通知 Go 侧清理资源。 */
    suspend fun stopCall(sid: String, transportLost: Boolean) {
        if (sid.isNotEmpty()) {
            sendJson(buildJsonObject {
                put("Op", "stop")
                put("SID", sid)
                put("TransportLost", transportLost)
            })
            callChannels.remove(sid)?.close()
        }
    }

    // ============================ 管道读写与事件分发 ============================

    /** 网络抖动由运行中的 Go 进程自行恢复。仅在进程已经退出时重建并恢复账号信令。 */
    internal suspend fun restoreSignaling() = accountMutex.withLock {
        val profile = identityStore.snapshot().account ?: return@withLock
        if (process?.isAlive != true && scope.isActive && ensureProcess()) startAccountSession(profile)
    }

    private suspend fun ensureProcess(): Boolean = processLock.withLock {
        val existing = process
        if (existing != null && existing.isAlive) return true
        val proc = try {
            withContext(Dispatchers.IO) { startHelper() } ?: return false
        } catch (_: Exception) {
            return false
        }
        syncedRelayOnly = null
        process = proc
        writer = proc.getOutputStream()
        // 丢弃 Go 辅助进程 stderr，避免管道写满阻塞且绝不向日志暴露任何内部信息。
        scope.launch(Dispatchers.IO) {
            runCatching {
                val buffer = ByteArray(1024)
                val error = proc.errorStream
                while (error.read(buffer) >= 0) {
                    // 主动读取并丢弃。
                }
            }
        }
        readerJob?.cancel()
        readerJob = scope.launch(Dispatchers.IO) { readLoop(proc) }
        true
    }

    private suspend fun readLoop(proc: Process) {
        try {
            val input = BufferedInputStream(proc.inputStream)
            while (scope.isActive && proc.isAlive) {
                val header = readFully(input, 4) ?: break
                val length = header.readU32Be(0)
                if (length < 2 || length > MAX_FRAME_BYTES) break
                val body = readFully(input, length.toInt()) ?: break
                val type = body[0].toInt() and 0xff
                if (type == TYPE_JSON) {
                    val text = decodeUtf8Strict(body.copyOfRange(1, body.size)) ?: continue
                    val message = runCatching { json.parseToJsonElement(text) as? JsonObject }.getOrNull()
                    if (message != null) handleEvent(message)
                } else if (type in 1..5 && body.size > 17) {
                    val sid = body.copyOfRange(1, 17).toHexLower()
                    val data = body.copyOfRange(17, body.size)
                    deliverCallEvent(CallChannelData(sid, type, data))
                }
            }
        } catch (_: Exception) {
            // 管道关闭或辅助进程异常退出，统一在主循环后清理。
        } finally {
            if (process === proc) {
                process = null
                writer = null
                failAllPending()
                // 辅助进程退出时没有 ended 消息，立即唤醒所有等待握手或收包的旧会话。
                for (sid in callChannels.keys) deliverCallEvent(CallEnded(sid, "transport"))
                if (_accountState.value.phase == AccountPhase.ONLINE) {
                    _accountState.value = AccountConnectionState(AccountPhase.OFFLINE, "账号服务连接已断开。")
                    notifyAccountState()
                }
            }
        }
    }

    private suspend fun handleEvent(message: JsonObject) {
        when (message.str("Op")) {
            "sign" -> handleSignEvent(message)
            "response" -> handleResponseEvent(message)
            "devices" -> {
                val array = message["Data"] as? JsonArray ?: return
                processDevices(array)
            }
            "online" -> handleOnlineEvent(message)
            "offline" -> {
                val reason = message.str("Message").orEmpty()
                val profile = identityStore.snapshot().account
                if (profile != null) {
                    _accountState.value = AccountConnectionState(AccountPhase.OFFLINE, offlineText(reason))
                    notifyAccountState()
                }
            }
            "error" -> handleErrorEvent(message)
            "presence" -> handlePresenceEvent(message)
            "connected" -> handleConnectedEvent(message)
            "ended" -> {
                val sid = message.str("SID").orEmpty()
                if (sid.isNotEmpty()) {
                    val holder = message.str("Holder").orEmpty()
                    deliverCallEvent(CallEnded(sid, message.str("Message").orEmpty(), holder))
                }
            }
            "dataLost" -> {
                val sid = message.str("SID").orEmpty()
                if (sid.isNotEmpty()) deliverCallEvent(CallDataLost(sid))
            }
            else -> Unit
        }
    }

    private suspend fun handleSignEvent(message: JsonObject) {
        val digest = message.str("Digest")?.base64ToBytesOrNull() ?: return
        if (digest.size != 32) return
        val seed = identityStore.seed()
        val signature = identityStore.sign(SIGN_DOMAIN.toByteArray(Charsets.UTF_8) + digest)
        if (signature == null || signature.size != 64) return
        sendJson(buildJsonObject {
            put("Op", "signed")
            put("Digest", digest.toBase64())
            put("Signature", signature.toBase64())
        })
    }

    private suspend fun handleResponseEvent(message: JsonObject) {
        val reqId = message.str("ReqID").orEmpty()
        if (reqId.isEmpty()) return
        val deferred = pending.remove(reqId) ?: return
        val ok = message.boolVal("OK") == true
        if (ok) {
            deferred.complete(ApiResult.Success(message["Data"] ?: JsonNull))
        } else {
            val code = sanitizeCloudToken(message.str("Code").orEmpty(), "server_error")
            val msg = sanitizeCloudMessage(message.str("Message").orEmpty())
            deferred.complete(ApiResult.Failure(code, msg))
        }
    }

    private suspend fun handleOnlineEvent(message: JsonObject) = accountMutex.withLock {
        val profile = identityStore.snapshot().account ?: return
        val id = message.str("ID").orEmpty()
        val hub = message.str("Hub") ?: profile.hub
        if (id != profile.deviceId || hub != profile.hub) return
        _accountState.value = AccountConnectionState(AccountPhase.ONLINE)
        notifyAccountState()
        sendSettings()
        Unit
    }

    private suspend fun handleErrorEvent(message: JsonObject) {
        val profile = identityStore.snapshot().account ?: return
        val reason = message.str("Message").orEmpty()
        if (reason == "revoked") {
            // 回包与签名请求也从本读循环分发，必须异步刷新，避免阻塞自己。
            scope.launch {
                if (profile.refreshToken.isNotEmpty()) {
                    refresh(profile.refreshToken)
                } else {
                    accountMutex.withLock {
                        if (identityStore.snapshot().account == profile) expireAccountSession()
                    }
                }
            }
            return
        }
        _accountState.value = AccountConnectionState(AccountPhase.ERROR, offlineText(reason))
        notifyAccountState()
    }

    private fun handlePresenceEvent(message: JsonObject) {
        val id = message.str("ID").orEmpty()
        val online = message.boolVal("Online") == true
        if (id.isEmpty()) return
        var changed = false
        val next = _accountDevices.value.map { device ->
            if (device.id == id && device.online != online) {
                changed = true
                device.copy(online = online)
            } else device
        }
        if (changed) {
            _accountDevices.value = next
            notifyDevices()
        }
    }

    private fun handleConnectedEvent(message: JsonObject) {
        val sid = message.str("SID").orEmpty()
        if (sid.isEmpty()) return
        val key = message.str("Key")?.base64ToBytesOrNull()
        val binding = message.str("Digest")?.base64ToBytesOrNull()
        val route = message.str("Route").orEmpty()
        val kind = message.str("Kind").orEmpty()
        val peerId = message.str("ID").orEmpty()
        val platform = message.intVal("Platform") ?: 0
        val host = message.boolVal("Host") == true
        if (key == null || key.size != 32 || binding == null || binding.size != 32 ||
            !isValidRoute(route) || sid.length != 32
        ) {
            deliverCallEvent(CallEnded(sid, "identity"))
            return
        }
        deliverCallEvent(
            CallConnected(
                ConnectedCall(
                    sid = sid,
                    route = route,
                    host = host,
                    peerId = peerId,
                    peerKey = key,
                    platform = platform,
                    kind = kind,
                    binding = binding
                )
            )
        )
    }

    private suspend fun tokenRefreshLoop() {
        while (scope.isActive) {
            delay(REFRESH_CHECK_INTERVAL_MS)
            val profile = identityStore.snapshot().account ?: continue
            if (profile.refreshToken.isEmpty()) continue
            val now = System.currentTimeMillis() / 1000L
            if (profile.accessExpires > 0 &&
                profile.accessExpires - now >= TOKEN_REFRESH_MARGIN_SECONDS
            ) continue
            refresh(profile.refreshToken)
        }
    }

    private suspend fun expireAccountSession() = clearSession("账号登录已失效，请重新登录")

    private suspend fun clearSession(notice: String) {
        identityStore.clearAccount()
        _accountDevices.value = emptyList()
        _accountState.value = AccountConnectionState(AccountPhase.LOGGED_OUT)
        notifyAccountState()
        notifyDevices()
        sendJson(buildJsonObject { put("Op", "disconnect") })
        _accountNotices.tryEmit(notice)
    }

    private suspend fun sendTokenUpdate(accessToken: String): Boolean =
        sendJson(buildJsonObject {
            put("Op", "token.update")
            put("AccessToken", accessToken)
        })

    private suspend fun startAccountSession(profile: AccountProfile) {
        if (profile.deviceId.isEmpty() || profile.hub.isEmpty() || profile.accessToken.isEmpty()) return
        val publicKey = identityStore.publicKey()
        if (publicKey.size != 32) return
        _accountState.value = AccountConnectionState(AccountPhase.CONNECTING)
        notifyAccountState()
        syncedRelayOnly = null
        // 账号协议平台号：桌面端 macOS=1、Windows=2，Android 使用独立平台号 3。
        val sent = sendJson(buildJsonObject {
            put("Op", "start")
            put("ID", profile.deviceId)
            put("Hub", profile.hub)
            put("Key", publicKey.toBase64())
            put("Platform", ANDROID_AGENT_PLATFORM)
            put("AccessToken", profile.accessToken)
            put("Receive", false)
            put("Relay", profile.relayOnly)
        })
        if (!sent) {
            _accountState.value = AccountConnectionState(AccountPhase.ERROR, "无法连接账号服务，请检查网络")
            notifyAccountState()
        }
    }

    private suspend fun sendSettings(): Boolean {
        val identity = identityStore.snapshot()
        val profile = identity.account ?: return false
        val tofu = identity.deviceKeyTofu
        val peers = buildJsonObject {
            for ((id, hex) in tofu) {
                if (!isValidDeviceId(id)) continue
                val key = parsePublicKeyHex(hex) ?: continue
                put(id, key.toBase64())
            }
        }
        val sent = sendJson(buildJsonObject {
            put("Op", "settings")
            put("Peers", peers)
            put("Receive", false)
            put("Relay", profile.relayOnly)
        })
        syncedRelayOnly = if (sent) profile.relayOnly else null
        return sent
    }

    // ============================ 账号设备列表与 TOFU ============================

    private suspend fun processDevices(array: JsonArray): List<AccountDevice> {
        val profile = identityStore.snapshot().account ?: return emptyList()
        val ownKey = identityStore.publicKey()
        val ownKeyHex = ownKey.toHexLower()
        val accepted = mutableListOf<AccountDevice>()
        for (element in array) {
            val obj = element as? JsonObject ?: continue
            val parsed = parseAccountDevice(obj) ?: continue
            val localKey = parsed.publicKey.contentEquals(ownKey)
            val localId = parsed.id == profile.deviceId
            if (localId && !localKey) {
                emitSecurityAlert("本机设备公钥与账号记录不一致，已忽略该设备。")
                continue
            }
            val self = localKey || localId
            val keyHex = parsed.publicKey.toHexLower()
            when (identityStore.checkAndRecordTofu(parsed.id, keyHex)) {
                is TofuResult.Changed -> {
                    val label = sanitizeDeviceName(parsed.name, parsed.id)
                    emitSecurityAlert("设备 $label 的公钥与已记录不一致，已拒绝静默连接。")
                    continue
                }
                TofuResult.New, TofuResult.Match -> Unit
            }
            accepted += parsed.copy(self = self, publicKey = parsed.publicKey)
        }
        _accountDevices.value = accepted
        notifyDevices()
        return accepted
    }

    private fun parseAccountDevice(obj: JsonObject): AccountDevice? {
        val id = obj.str("id")?.trim().orEmpty()
        if (!isValidDeviceId(id)) return null
        val pub = obj.str("pub")?.base64ToBytesOrNull() ?: return null
        if (pub.size != 32) return null
        val rawName = obj.str("name")?.trim().orEmpty()
        val name = if (rawName.isEmpty()) id else rawName
        return AccountDevice(
            id = id,
            publicKey = pub,
            name = name,
            os = obj.intVal("os") ?: 0,
            online = obj.boolVal("online") == true,
            receiving = obj.boolVal("receiving") ?: true,
            requirePassword = obj.boolVal("require_password") == true,
            accessMode = obj.str("access_mode").orEmpty().ifEmpty { AccessModes.DIRECT },
            lastSeen = obj.longVal("last_seen") ?: 0L,
            self = obj.boolVal("self") == true
        )
    }

    private fun parseAuthData(element: JsonElement): AuthData? {
        val obj = element as? JsonObject ?: return null
        val user = obj["user"] as? JsonObject
        val device = obj["device"] as? JsonObject
        val hub = obj.str("hub").orEmpty()
        val accessToken = obj.str("access_token").orEmpty()
        val refreshToken = obj.str("refresh_token").orEmpty()
        val deviceId = device?.str("id").orEmpty()
        if (hub.isEmpty() || accessToken.isEmpty() || refreshToken.isEmpty() || !isValidDeviceId(deviceId)) {
            return null
        }
        return AuthData(
            hub = hub,
            userId = user?.str("id").orEmpty(),
            email = user?.str("email").orEmpty(),
            nickname = user?.str("nickname").orEmpty(),
            deviceId = deviceId,
            deviceName = device?.str("name").orEmpty(),
            accessToken = accessToken,
            accessExpires = obj.longVal("access_expires") ?: 0L,
            refreshToken = refreshToken,
            refreshExpires = obj.longVal("refresh_expires") ?: 0L,
            deviceOs = device?.intVal("os") ?: 0,
            deviceReceiving = device?.boolVal("receiving") ?: true,
            deviceAccessMode = device?.str("access_mode").orEmpty().ifEmpty { AccessModes.DIRECT }
        )
    }

    private suspend fun ApiResult<JsonElement>.mapAuth(): ApiResult<AuthData> = when (this) {
        is ApiResult.Failure -> this
        is ApiResult.Success -> {
            val auth = parseAuthData(value)
            if (auth == null) {
                ApiResult.Failure("server_error", "账号服务响应异常")
            } else accountMutex.withLock {
                val relayOnly = identityStore.snapshot().account?.relayOnly ?: false
                val profile = auth.toProfile(relayOnly)
                identityStore.updateAccount(profile)
                _accountDevices.value = emptyList()
                notifyDevices()
                // 切换账号或重新登录前先断开旧的长连状态，避免 Go 侧 start 因已有配置而被忽略。
                sendJson(buildJsonObject { put("Op", "disconnect") })
                startAccountSession(profile)
                ApiResult.Success(auth)
            }
        }
    }

    private fun ApiResult<JsonElement>.mapUnit(): ApiResult<Unit> = when (this) {
        is ApiResult.Success -> ApiResult.Success(Unit)
        is ApiResult.Failure -> this
    }

    private fun isSessionInvalidCode(code: String): Boolean =
        code == "session_revoked" || code == "invalid_token" || code == "unauthorized"

    // ============================ 请求关联与 JSON 字段工具 ============================

    private suspend fun request(
        op: String,
        fields: JsonObjectBuilder.() -> Unit
    ): ApiResult<JsonElement> {
        if (!ensureProcess()) {
            return ApiResult.Failure("not_configured", "未配置账号服务")
        }
        val reqId = "req-${requestCounter.incrementAndGet()}-${randomSessionId().take(16)}"
        val deferred = CompletableDeferred<ApiResult<JsonElement>>()
        val command = buildJsonObject {
            put("Op", op)
            put("ReqID", reqId)
            fields()
        }
        pending[reqId] = deferred
        try {
            if (!sendJson(command)) {
                return ApiResult.Failure("network_error", "无法连接账号服务，请检查网络")
            }
            return withTimeoutOrNull(REQUEST_TIMEOUT_MS) { deferred.await() }
                ?: ApiResult.Failure("network_error", "账号服务请求超时，请检查网络")
        } finally {
            // 页面关闭或协程取消时也释放请求关联。
            pending.remove(reqId)
        }
    }

    private suspend fun sendJson(obj: JsonObject): Boolean {
        val bytes = obj.toString().toByteArray(Charsets.UTF_8)
        if (bytes.isEmpty() || bytes.size > 65536) return false
        val frame = ByteArray(5 + bytes.size)
        writeU32Be(frame, 0, 1 + bytes.size)
        frame[4] = TYPE_JSON.toByte()
        bytes.copyInto(frame, 5)
        return writeRawFrame(frame)
    }

    private suspend fun writeRawFrame(frame: ByteArray): Boolean = writeMutex.withLock {
        val out = writer ?: return@withLock false
        // 主线程发起的操作也必须在 IO 线程写管道，仍在同一把锁内保证顺序。
        withContext(Dispatchers.IO) {
            try {
                out.write(frame)
                out.flush()
                true
            } catch (_: java.io.IOException) {
                false
            }
        }
    }

    private fun failAllPending() {
        for ((_, deferred) in pending) {
            deferred.complete(ApiResult.Failure("network_error", "无法连接账号服务，请检查网络"))
        }
        pending.clear()
    }

    private fun deliverCallEvent(event: NetworkEvent) {
        event.sid?.let { sid -> callChannels[sid]?.trySend(event) }
        _events.tryEmit(event)
        when (event) {
            is CallChannelData -> listeners.forEach { it.onChannelData(event.sid, event.channel, event.data) }
            is CallConnected -> listeners.forEach { it.onConnected(event.call) }
            is CallEnded -> listeners.forEach { it.onEnded(event.sid, event.message) }
            is CallDataLost -> listeners.forEach { it.onDataLost(event.sid) }
            else -> Unit
        }
    }

    private fun notifyAccountState() {
        val state = _accountState.value
        listeners.forEach { it.onAccountStateChanged(state) }
    }

    private fun notifyDevices() {
        val list = _accountDevices.value
        listeners.forEach { it.onDevicesChanged(list) }
    }

    private suspend fun emitSecurityAlert(message: String) {
        _securityAlerts.tryEmit(message)
        _events.tryEmit(SecurityAlertEvent(message))
        listeners.forEach { it.onSecurityAlert(message) }
    }

    private fun readFully(input: InputStream, count: Int): ByteArray? {
        val out = ByteArray(count)
        var offset = 0
        while (offset < count) {
            val n = input.read(out, offset, count - offset)
            if (n < 0) return null
            offset += n
        }
        return out
    }

    private fun offlineText(code: String): String = when (code) {
        "clock_skew" -> "设备系统时间与服务器偏差过大，请同步本机系统时间后重试。"
        "certificate" -> "无法验证服务器证书。请检查网络或联系管理员更新证书。"
        "enroll" -> "无法接入服务器，请检查一次性接入码。"
        "revoked" -> "服务器已撤销本机的接入权限。"
        "address" -> "账号服务配置无效，请检查网络或更新应用。"
        else -> "账号服务连接失败，请检查网络。"
    }

    private fun sanitizeCloudToken(text: String, fallback: String): String {
        val trimmed = text.trim()
        if (trimmed.isEmpty() || trimmed.length > 64) return fallback
        return if (trimmed.all { it.isLetterOrDigit() || it == '_' || it == '-' }) trimmed else fallback
    }

    private fun sanitizeCloudMessage(text: String): String {
        val trimmed = text.trim()
        if (trimmed.isEmpty()) return "账号服务请求失败"
        if (trimmed.contains("://") || trimmed.contains("@")) return "账号服务请求失败"
        val ipv4 = Regex("""\b\d{1,3}(\.\d{1,3}){3}\b""")
        val ipv6 = Regex("""(?i)\[[0-9a-f:]+\]|[0-9a-f]{0,4}:[0-9a-f:]{2,}""")
        if (ipv4.containsMatchIn(trimmed) || ipv6.containsMatchIn(trimmed)) return "账号服务请求失败"
        return trimmed.take(200)
    }

    private fun JsonObject.str(key: String): String? = (this[key] as? JsonPrimitive)?.contentOrNull

    private fun JsonObject.boolVal(key: String): Boolean? = (this[key] as? JsonPrimitive)?.booleanOrNull

    private fun JsonObject.longVal(key: String): Long? {
        val primitive = this[key] as? JsonPrimitive ?: return null
        return primitive.longOrNull ?: primitive.doubleOrNull?.toLong()
    }

    private fun JsonObject.intVal(key: String): Int? = longVal(key)?.toInt()
}
