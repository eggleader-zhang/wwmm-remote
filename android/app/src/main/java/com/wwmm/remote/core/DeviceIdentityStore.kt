package com.wwmm.remote.core

import android.content.Context
import android.security.keystore.KeyGenParameterSpec
import android.security.keystore.KeyProperties
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonNull
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.booleanOrNull
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.contentOrNull
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.intOrNull
import kotlinx.serialization.json.jsonObject
import kotlinx.serialization.json.jsonPrimitive
import kotlinx.serialization.json.longOrNull
import kotlinx.serialization.json.put
import kotlinx.serialization.json.putJsonObject
import java.io.File
import java.io.FileOutputStream
import java.nio.file.AtomicMoveNotSupportedException
import java.nio.file.Files
import java.nio.file.StandardCopyOption
import java.security.KeyStore
import java.util.Base64
import javax.crypto.Cipher
import javax.crypto.KeyGenerator
import javax.crypto.SecretKey
import javax.crypto.spec.GCMParameterSpec

/**
 * 对称加密盒抽象：负责把明文加密为 `12 字节 IV + GCM 密文（含 16 字节标签）`。
 * 生产环境使用 Android Keystore；JVM 单元测试可注入内存实现。
 */
interface CryptoBox {
    fun encrypt(plaintext: ByteArray): ByteArray

    fun decrypt(payload: ByteArray): ByteArray
}

/** 基于 AndroidKeyStore 的 AES-256-GCM 实现，密钥别名固定为 wwmm_remote_master_key。 */
class AndroidKeystoreCryptoBox : CryptoBox {
    companion object {
        private const val KEY_STORE = "AndroidKeyStore"
        private const val KEY_ALIAS = "wwmm_remote_master_key"
        private const val IV_BYTES = 12
        private const val TAG_BITS = 128
        private const val TRANSFORMATION = "AES/GCM/NoPadding"
    }

    private val mutex = Mutex()

    private suspend fun loadOrCreateKey(): SecretKey = mutex.withLock {
        val store = KeyStore.getInstance(KEY_STORE).apply { load(null) }
        (store.getKey(KEY_ALIAS, null) as? SecretKey) ?: run {
            val generator = KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, KEY_STORE)
            generator.init(
                KeyGenParameterSpec.Builder(
                    KEY_ALIAS,
                    KeyProperties.PURPOSE_ENCRYPT or KeyProperties.PURPOSE_DECRYPT
                )
                    .setBlockModes(KeyProperties.BLOCK_MODE_GCM)
                    .setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE)
                    .setKeySize(256)
                    .setRandomizedEncryptionRequired(true)
                    .build()
            )
            generator.generateKey()
        }
    }

    override fun encrypt(plaintext: ByteArray): ByteArray {
        val key = runBlockingKey()
        val cipher = Cipher.getInstance(TRANSFORMATION)
        cipher.init(Cipher.ENCRYPT_MODE, key)
        val iv = cipher.iv
        require(iv.size == IV_BYTES) { "AES-GCM IV 长度异常" }
        val ciphertext = cipher.doFinal(plaintext)
        return iv + ciphertext
    }

    override fun decrypt(payload: ByteArray): ByteArray {
        require(payload.size > IV_BYTES) { "加密状态数据长度不足" }
        val key = runBlockingKey()
        val iv = payload.copyOfRange(0, IV_BYTES)
        val ciphertext = payload.copyOfRange(IV_BYTES, payload.size)
        val cipher = Cipher.getInstance(TRANSFORMATION)
        cipher.init(Cipher.DECRYPT_MODE, key, GCMParameterSpec(TAG_BITS, iv))
        return cipher.doFinal(ciphertext)
    }

    // CryptoBox 为同步接口，Android 侧在 IO 线程调用；此处用简单阻塞桥接保证锁语义。
    private fun runBlockingKey(): SecretKey =
        kotlinx.coroutines.runBlocking { loadOrCreateKey() }
}

/** Ed25519 身份操作抽象：JVM 测试可注入确定性实现，生产环境委托 NativeCore。 */
interface IdentityKeyProvider {
    fun generateSeed(): ByteArray

    fun derivePublicKey(seed: ByteArray): ByteArray

    fun sign(seed: ByteArray, message: ByteArray): ByteArray?
}

/** 调用 NativeCore JNI 的身份操作实现。 */
object NativeIdentityKeyProvider : IdentityKeyProvider {
    override fun generateSeed(): ByteArray = NativeCore.ed25519GenerateSeed()

    override fun derivePublicKey(seed: ByteArray): ByteArray =
        NativeCore.ed25519PublicKey(seed) ?: ByteArray(0)

    override fun sign(seed: ByteArray, message: ByteArray): ByteArray? =
        NativeCore.ed25519Sign(seed, message)
}

/**
 * 加密身份与状态仓库。
 *
 * - 文件位置：`storageDir/identity.enc`，格式为 `12B IV + AES-GCM 密文`；
 * - 所有读写通过协程 Mutex 串行化，写入采用临时文件 + fsync + 原子重命名，避免半写损坏；
 * - 通过 [state] 对外暴露不可变 [IdentityState] 快照；
 * - 首次加载若文件不存在，会生成 32 字节 Ed25519 种子并立即持久化，此后永不更换。
 */
class DeviceIdentityStore(
    private val storageDir: File,
    private val cryptoBox: CryptoBox,
    private val keyProvider: IdentityKeyProvider = NativeIdentityKeyProvider,
    private val ioDispatcher: kotlinx.coroutines.CoroutineDispatcher = Dispatchers.IO
) {
    companion object {
        private const val FILE_NAME = "identity.enc"
        private const val FORMAT_VERSION = 1

        /** Android 生产环境入口：使用 filesDir 与 AndroidKeyStore 主密钥。 */
        fun forContext(context: Context): DeviceIdentityStore =
            DeviceIdentityStore(context.filesDir, AndroidKeystoreCryptoBox())
    }

    private val mutex = Mutex()
    private val json = Json { ignoreUnknownKeys = true }
    private val _state = MutableStateFlow(IdentityState())
    val state: StateFlow<IdentityState> = _state.asStateFlow()

    @Volatile
    private var loaded = false

    private val stateFile: File
        get() = File(storageDir, FILE_NAME)

    /** 确保已完成加载（首次调用会生成或读取身份）。 */
    suspend fun load() {
        withContext(ioDispatcher) { mutex.withLock { ensureLoadedLocked() } }
    }

    /** 当前内存快照（可能尚未加载；需要最新磁盘状态时先调用 [load]）。 */
    fun snapshot(): IdentityState = _state.value

    suspend fun seed(): ByteArray = withContext(ioDispatcher) {
        mutex.withLock {
            ensureLoadedLocked()
            _state.value.seed.copyOf()
        }
    }

    suspend fun publicKey(): ByteArray = withContext(ioDispatcher) {
        mutex.withLock {
            ensureLoadedLocked()
            _state.value.publicKey.copyOf()
        }
    }

    suspend fun publicKeyHex(): String = withContext(ioDispatcher) {
        mutex.withLock {
            ensureLoadedLocked()
            _state.value.publicKeyHex
        }
    }

    /** 使用本机设备种子签名任意消息（例如账号协议 Digest 或配对证明）。 */
    suspend fun sign(message: ByteArray): ByteArray? = withContext(ioDispatcher) {
        mutex.withLock {
            ensureLoadedLocked()
            keyProvider.sign(_state.value.seed, message)
        }
    }

    /** 写入或清空账号登录态。 */
    suspend fun updateAccount(profile: AccountProfile?) {
        mutate { it.copy(account = profile) }
    }

    suspend fun clearAccount() {
        mutate { it.copy(account = null) }
    }

    suspend fun setRelayOnly(relayOnly: Boolean) {
        mutate { current ->
            current.account?.let { current.copy(account = it.copy(relayOnly = relayOnly)) } ?: current
        }
    }

    /** 保存/更新已配对设备（key 必须为 64 位小写 hex 公钥）。 */
    suspend fun savePairedPeer(publicKeyHex: String, peer: PairedPeer) {
        require(isValidPublicKeyHex(publicKeyHex)) { "配对设备公钥格式无效" }
        val name = sanitizeDeviceName(peer.name)
        mutate { current ->
            current.copy(pairedPeers = current.pairedPeers + (publicKeyHex to peer.copy(name = name)))
        }
    }

    /** 更新已配对设备最近成功连接的地址。 */
    suspend fun updatePairedEndpoint(publicKeyHex: String, host: String, port: Int) {
        if (!isValidPublicKeyHex(publicKeyHex) || port !in 1..65535 || host.isBlank()) return
        mutate { current ->
            val existing = current.pairedPeers[publicKeyHex] ?: return@mutate current
            current.copy(
                pairedPeers = current.pairedPeers +
                    (publicKeyHex to existing.copy(savedHost = host, savedPort = port))
            )
        }
    }

    suspend fun removePairedPeer(publicKeyHex: String) {
        mutate { current ->
            if (publicKeyHex !in current.pairedPeers) current
            else current.copy(
                pairedPeers = current.pairedPeers - publicKeyHex,
                rememberedPasswords = current.rememberedPasswords - publicKeyHex
            )
        }
    }

    /** 记住固定访问密码（一次性密码绝不调用本方法）。 */
    suspend fun rememberPassword(publicKeyHex: String, secret: String) {
        if (!isValidPublicKeyHex(publicKeyHex) || secret.isEmpty()) return
        mutate { current ->
            current.copy(rememberedPasswords = current.rememberedPasswords + (publicKeyHex to secret))
        }
    }

    suspend fun forgetPassword(publicKeyHex: String) {
        mutate { current ->
            if (publicKeyHex !in current.rememberedPasswords) current
            else current.copy(rememberedPasswords = current.rememberedPasswords - publicKeyHex)
        }
    }

    suspend fun rememberedPassword(publicKeyHex: String): String? = withContext(ioDispatcher) {
        mutex.withLock {
            ensureLoadedLocked()
            _state.value.rememberedPasswords[publicKeyHex]
        }
    }

    /**
     * 同账号设备公钥 TOFU 校验：
     * - 首次见到该 deviceId 时记录公钥并返回 [TofuResult.New]；
     * - 公钥一致返回 [TofuResult.Match]；
     * - 公钥变更返回 [TofuResult.Changed]，保持原记录不变，由调用方发出安全告警并拒绝该设备。
     */
    suspend fun checkAndRecordTofu(deviceId: String, publicKeyHex: String): TofuResult {
        require(deviceId.isNotEmpty()) { "deviceId 不能为空" }
        require(isValidPublicKeyHex(publicKeyHex)) { "设备公钥格式无效" }
        return withContext(ioDispatcher) {
            mutex.withLock {
                ensureLoadedLocked()
                val current = _state.value
                val recorded = current.deviceKeyTofu[deviceId]
                val (result, next) = when {
                    recorded == null -> {
                        TofuResult.New to current.copy(
                            deviceKeyTofu = current.deviceKeyTofu + (deviceId to publicKeyHex)
                        )
                    }
                    recorded == publicKeyHex -> {
                        TofuResult.Match to current
                    }
                    else -> {
                        TofuResult.Changed(recorded) to current
                    }
                }
                if (next !== current) {
                    persistLocked(next)
                    _state.value = next
                }
                result
            }
        }
    }

    suspend fun removeTofu(deviceId: String) {
        mutate { current ->
            if (deviceId !in current.deviceKeyTofu) current
            else current.copy(deviceKeyTofu = current.deviceKeyTofu - deviceId)
        }
    }

    /** 更新用户偏好（线程安全）。 */
    suspend fun updatePreferences(transform: (UserPreferences) -> UserPreferences) {
        mutate { current -> current.copy(preferences = transform(current.preferences)) }
    }

    private suspend fun mutate(block: (IdentityState) -> IdentityState) {
        withContext(ioDispatcher) {
            mutex.withLock {
                ensureLoadedLocked()
                val next = block(_state.value)
                if (next != _state.value) {
                    persistLocked(next)
                    _state.value = next
                }
            }
        }
    }

    private suspend fun ensureLoadedLocked() {
        if (loaded) return
        val file = stateFile
        val state = if (file.isFile) {
            val payload = kotlinx.coroutines.withContext(ioDispatcher) { file.readBytes() }
            val plain = cryptoBox.decrypt(payload)
            parseState(decodeUtf8Strict(plain) ?: error("身份状态解密后不是有效 UTF-8"))
        } else {
            val seed = keyProvider.generateSeed()
            require(seed.size == ProtocolConstants.ED25519_SEED_BYTES) { "生成 Ed25519 种子失败" }
            val publicKey = keyProvider.derivePublicKey(seed)
            require(publicKey.size == ProtocolConstants.ED25519_PUBLIC_KEY_BYTES) { "派生 Ed25519 公钥失败" }
            val initial = IdentityState(seed = seed, publicKey = publicKey)
            persistLocked(initial)
            initial
        }
        _state.value = state
        loaded = true
    }

    private suspend fun persistLocked(value: IdentityState) {
        require(value.seed.size == ProtocolConstants.ED25519_SEED_BYTES) { "身份种子长度异常" }
        require(value.publicKey.size == ProtocolConstants.ED25519_PUBLIC_KEY_BYTES) { "身份公钥长度异常" }
        val encoded = encodeState(value).toByteArray(Charsets.UTF_8)
        val encrypted = cryptoBox.encrypt(encoded)
        require(encrypted.size > 12) { "加密状态结果无效" }
        kotlinx.coroutines.withContext(ioDispatcher) {
            if (!storageDir.exists()) storageDir.mkdirs()
            val tmp = File(storageDir, FILE_NAME + ".tmp")
            FileOutputStream(tmp).use { output ->
                output.write(encrypted)
                output.flush()
                output.fd.sync()
            }
            val target = stateFile
            try {
                Files.move(
                    tmp.toPath(),
                    target.toPath(),
                    StandardCopyOption.REPLACE_EXISTING,
                    StandardCopyOption.ATOMIC_MOVE
                )
            } catch (_: AtomicMoveNotSupportedException) {
                Files.move(tmp.toPath(), target.toPath(), StandardCopyOption.REPLACE_EXISTING)
            }
        }
    }

    private fun encodeState(value: IdentityState): String {
        val root = buildJsonObject {
            put("version", FORMAT_VERSION)
            put("seed", Base64.getEncoder().encodeToString(value.seed))
            put("publicKey", Base64.getEncoder().encodeToString(value.publicKey))
            val account = value.account
            if (account == null) {
                put("account", JsonNull)
            } else {
                put("account", buildJsonObject {
                    put("hub", account.hub)
                    put("userId", account.userId)
                    put("email", account.email)
                    put("nickname", account.nickname)
                    put("deviceId", account.deviceId)
                    put("accessToken", account.accessToken)
                    put("accessExpires", account.accessExpires)
                    put("refreshToken", account.refreshToken)
                    put("refreshExpires", account.refreshExpires)
                    put("relayOnly", account.relayOnly)
                })
            }
            put("pairedPeers", buildJsonObject {
                value.pairedPeers.forEach { (key, peer) ->
                    put(key, buildJsonObject {
                        put("name", peer.name)
                        put("savedHost", peer.savedHost)
                        put("savedPort", peer.savedPort)
                    })
                }
            })
            put("rememberedPasswords", buildJsonObject {
                value.rememberedPasswords.forEach { (key, secret) -> put(key, secret) }
            })
            put("deviceKeyTofu", buildJsonObject {
                value.deviceKeyTofu.forEach { (id, key) -> put(id, key) }
            })
            put("preferences", buildJsonObject {
                val prefs = value.preferences
                put("autoAudio", prefs.autoAudio)
                put("autoClipboard", prefs.autoClipboard)
                put("defaultTouchMode", prefs.defaultTouchMode.name)
                put("lanDiscoveryEnabled", prefs.lanDiscoveryEnabled)
                put("preferredQuality", prefs.preferredQuality.name)
                put("preferredFps", prefs.preferredFps)
                put("preferredCodec", prefs.preferredCodec.name)
                put("preferredBitrateMbps", prefs.preferredBitrateMbps)
                put("trackpadSpeed", prefs.trackpadSpeed)
                put("virtualMouseSpeed", prefs.virtualMouseSpeed)
                put("naturalScroll", prefs.naturalScroll)
            })
        }
        return root.toString()
    }

    private fun parseState(text: String): IdentityState {
        val root = json.parseToJsonElement(text).jsonObject
        val seed = Base64.getDecoder().decode(root["seed"]?.jsonPrimitive?.contentOrNull.orEmpty())
        val storedPub = Base64.getDecoder().decode(root["publicKey"]?.jsonPrimitive?.contentOrNull.orEmpty())
        require(seed.size == ProtocolConstants.ED25519_SEED_BYTES) { "身份种子损坏" }
        val derived = keyProvider.derivePublicKey(seed)
        require(derived.size == ProtocolConstants.ED25519_PUBLIC_KEY_BYTES) { "身份公钥派生失败" }
        // 以种子派生公钥为准；同时校验落盘公钥与派生结果一致，防止状态被篡改。
        require(storedPub.isEmpty() || storedPub.contentEquals(derived)) { "身份公钥与种子不一致" }

        val accountElement = root["account"]
        val account = if (accountElement == null || accountElement is JsonNull) {
            null
        } else {
            val obj = accountElement.jsonObject
            AccountProfile(
                hub = obj["hub"]?.jsonPrimitive?.contentOrNull.orEmpty(),
                userId = obj["userId"]?.jsonPrimitive?.contentOrNull.orEmpty(),
                email = obj["email"]?.jsonPrimitive?.contentOrNull.orEmpty(),
                nickname = obj["nickname"]?.jsonPrimitive?.contentOrNull.orEmpty(),
                deviceId = obj["deviceId"]?.jsonPrimitive?.contentOrNull.orEmpty(),
                accessToken = obj["accessToken"]?.jsonPrimitive?.contentOrNull.orEmpty(),
                accessExpires = obj["accessExpires"]?.jsonPrimitive?.longOrNull ?: 0L,
                refreshToken = obj["refreshToken"]?.jsonPrimitive?.contentOrNull.orEmpty(),
                refreshExpires = obj["refreshExpires"]?.jsonPrimitive?.longOrNull ?: 0L,
                relayOnly = obj["relayOnly"]?.jsonPrimitive?.booleanOrNull ?: false
            )
        }

        val paired = root["pairedPeers"]?.jsonObject?.mapNotNull { (hex, element) ->
            if (!isValidPublicKeyHex(hex)) return@mapNotNull null
            val obj = element.jsonObject
            val peer = PairedPeer(
                name = sanitizeDeviceName(obj["name"]?.jsonPrimitive?.contentOrNull.orEmpty()),
                savedHost = obj["savedHost"]?.jsonPrimitive?.contentOrNull.orEmpty(),
                savedPort = obj["savedPort"]?.jsonPrimitive?.intOrNull ?: 0
            )
            hex to peer
        }?.toMap().orEmpty()

        val passwords = root["rememberedPasswords"]?.jsonObject?.mapNotNull { (hex, element) ->
            if (!isValidPublicKeyHex(hex)) return@mapNotNull null
            val secret = element.jsonPrimitive.contentOrNull ?: return@mapNotNull null
            if (secret.isEmpty()) null else hex to secret
        }?.toMap().orEmpty()

        val tofu = root["deviceKeyTofu"]?.jsonObject?.mapNotNull { (id, element) ->
            val key = element.jsonPrimitive.contentOrNull ?: return@mapNotNull null
            if (id.isEmpty() || !isValidPublicKeyHex(key)) null else id to key
        }?.toMap().orEmpty()

        val prefsObj = root["preferences"]?.jsonObject
        val touchMode = prefsObj?.get("defaultTouchMode")?.jsonPrimitive?.contentOrNull
            ?.let { runCatching { TouchMode.valueOf(it) }.getOrNull() } ?: TouchMode.TRACKPAD
        val quality = prefsObj?.get("preferredQuality")?.jsonPrimitive?.contentOrNull
            ?.let { runCatching { VideoQuality.valueOf(it) }.getOrNull() } ?: VideoQuality.FULL_HD
        val fps = prefsObj?.get("preferredFps")?.jsonPrimitive?.intOrNull?.takeIf { it in listOf(30, 60, 120) } ?: 60
        // 兼容旧版本本地 JSON：字段缺失或编码非法时安全回退到默认优先 HEVC。
        val preferredCodec = prefsObj?.get("preferredCodec")?.let { element ->
            runCatching { element.jsonPrimitive.contentOrNull }.getOrNull()
        }?.let { name ->
            VideoCodec.entries.firstOrNull { it.name == name }
        } ?: VideoCodec.HEVC
        // 码率上限缺失或不在合法档位内时回退到自动档（0）。
        val preferredBitrateMbps = prefsObj?.get("preferredBitrateMbps")?.let { element ->
            runCatching { element.jsonPrimitive.intOrNull }.getOrNull()
        }?.takeIf { isValidBitrateLimitMbps(it) } ?: 0
        val prefs = UserPreferences(
            autoAudio = prefsObj?.get("autoAudio")?.jsonPrimitive?.booleanOrNull ?: true,
            autoClipboard = prefsObj?.get("autoClipboard")?.jsonPrimitive?.booleanOrNull ?: true,
            defaultTouchMode = touchMode,
            lanDiscoveryEnabled = prefsObj?.get("lanDiscoveryEnabled")?.jsonPrimitive?.booleanOrNull ?: true,
            preferredQuality = quality,
            preferredFps = fps,
            preferredCodec = preferredCodec,
            preferredBitrateMbps = preferredBitrateMbps,
            trackpadSpeed = PointerSpeed.validated(
                (prefsObj?.get("trackpadSpeed") as? JsonPrimitive)?.intOrNull, PointerSpeed.TRACKPAD
            ),
            naturalScroll = (prefsObj?.get("naturalScroll") as? JsonPrimitive)?.booleanOrNull ?: true,
            virtualMouseSpeed = PointerSpeed.validated(
                (prefsObj?.get("virtualMouseSpeed") as? JsonPrimitive)?.intOrNull, PointerSpeed.MOUSE
            )
        )

        return IdentityState(
            seed = seed,
            publicKey = derived,
            account = account,
            pairedPeers = paired,
            rememberedPasswords = passwords,
            deviceKeyTofu = tofu,
            preferences = prefs
        )
    }
}
