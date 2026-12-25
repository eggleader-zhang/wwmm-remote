package com.wwmm.remote.core

/**
 * JNI 原生核心桥接层。
 *
 * 所有 native 方法均为静态方法，由 libwwmm_android_core.so 导出；
 * 句柄为 Long 型非零整数，内部使用注册表管理生命周期，Kotlin 侧封装类
 * 通过互斥锁保证线程安全并阻止重复关闭与 use-after-free。
 */
object NativeCore {
    init {
        System.loadLibrary("wwmm_android_core")
    }

    // ---------- Ed25519 身份与签名 ----------
    @JvmStatic external fun ed25519GenerateSeed(): ByteArray
    @JvmStatic external fun ed25519PublicKey(seed: ByteArray): ByteArray?
    @JvmStatic external fun ed25519Sign(seed: ByteArray, message: ByteArray): ByteArray?
    @JvmStatic external fun ed25519Verify(pubKey: ByteArray, message: ByteArray, signature: ByteArray): Boolean

    // ---------- BoringSSL TLS 1.3 Raw Public Key 会话 ----------
    @JvmStatic external fun tlsCreate(
        seed: ByteArray,
        expectedPeerKey: ByteArray?,
        binding: ByteArray?,
        isServer: Boolean
    ): Long

    @JvmStatic external fun tlsFeed(handle: Long, wire: ByteArray): Int
    @JvmStatic external fun tlsDrainOutgoing(handle: Long): ByteArray
    @JvmStatic external fun tlsReadClear(handle: Long): ByteArray
    @JvmStatic external fun tlsWriteClear(handle: Long, clear: ByteArray): Boolean
    @JvmStatic external fun tlsExportKeyingMaterial(
        handle: Long,
        label: String,
        context: ByteArray?,
        length: Int
    ): ByteArray?

    @JvmStatic external fun tlsInfo(handle: Long): Array<String>
    @JvmStatic external fun tlsPeerKey(handle: Long): ByteArray?
    @JvmStatic external fun tlsDestroy(handle: Long)

    // ---------- BoringSSL TLS 1.3 SPAKE2+ v1 局域网配对会话 ----------
    @JvmStatic external fun spakeCreate(code8: String, serverKey: ByteArray, isServer: Boolean): Long
    @JvmStatic external fun spakeStep(handle: Long, incoming: ByteArray): Int
    @JvmStatic external fun spakeDrain(handle: Long): ByteArray
    @JvmStatic external fun spakeReadClear(handle: Long): ByteArray
    @JvmStatic external fun spakeWriteClear(handle: Long, clear: ByteArray): Boolean
    @JvmStatic external fun spakeExportBinding(handle: Long): ByteArray?
    @JvmStatic external fun spakeDestroy(handle: Long)

    // ---------- libsrtp2 音视频加解密 ----------
    @JvmStatic external fun srtpCreate(key30: ByteArray, ssrc: Int): Long
    @JvmStatic external fun srtpUnprotectRtp(handle: Long, packet: ByteArray): ByteArray?
    @JvmStatic external fun srtpProtectRtcp(handle: Long, packet: ByteArray): ByteArray?
    @JvmStatic external fun srtpUnprotectRtcp(handle: Long, packet: ByteArray): ByteArray?
    @JvmStatic external fun srtpDestroy(handle: Long)

    // ---------- libopus 解码 ----------
    @JvmStatic external fun opusDecoderCreate(sampleRate: Int, channels: Int): Long
    @JvmStatic external fun opusDecode(handle: Long, packet: ByteArray, maxFrameSamples: Int): ShortArray?
    @JvmStatic external fun opusDecoderDestroy(handle: Long)

    // ---------- PBKDF2-SHA256 ----------
    @JvmStatic external fun pbkdf2Sha256(
        secret: ByteArray,
        salt: ByteArray,
        iterations: Int,
        keyLen: Int
    ): ByteArray?
}

/**
 * 原生句柄通用生命周期基类：
 * - 所有原生调用在同一把锁下串行执行，避免并发读写 BoringSSL/Opus/SRTP 上下文；
 * - close() 只销毁一次，关闭后所有调用返回安全默认值，杜绝重复释放与 use-after-free。
 */
abstract class NativeHandleOwner : AutoCloseable {
    private val lock = Any()
    private var handle: Long = 0L
    private var closed = false

    val isClosed: Boolean
        get() = synchronized(lock) { closed }

    protected fun attach(nativeHandle: Long) {
        synchronized(lock) {
            require(nativeHandle > 0L) { "原生会话句柄创建失败" }
            check(!closed && handle == 0L) { "原生会话句柄已初始化或已关闭" }
            handle = nativeHandle
        }
    }

    protected fun <T> withHandle(fallback: T, block: (Long) -> T): T {
        synchronized(lock) {
            if (closed || handle == 0L) return fallback
            return block(handle)
        }
    }

    override fun close() {
        val toDestroy: Long
        synchronized(lock) {
            if (closed) return
            closed = true
            toDestroy = handle
            handle = 0L
        }
        // 锁外执行释放，确保不会与进行中的原生调用交叉，也避免释放时重入死锁。
        if (toDestroy != 0L) destroyNative(toDestroy)
    }

    protected abstract fun destroyNative(handle: Long)
}

/**
 * TLS 1.3 Raw Public Key (Ed25519 RPK) 内存 BIO 会话封装。
 * 对齐桌面端 src/trusted_channel.cpp：握手后可通过 exporter 导出 SRTP 密钥材料。
 */
class TlsRpkSession private constructor(nativeHandle: Long) : NativeHandleOwner() {
    init {
        attach(nativeHandle)
    }

    companion object {
        const val FEED_CONTINUE = 0
        const val FEED_READY = 1
        const val FEED_IDENTITY_REJECTED = -1
        const val FEED_ERROR = -2

        /**
         * 创建会话。
         * @param seed 32 字节 Ed25519 种子（本机身份）
         * @param expectedPeerKey 期望的对端 32 字节 RPK；null 或空数组表示接受任意 Ed25519 RPK
         * @param binding 32 字节公网会话绑定；为空表示局域网/普通会话。非空时会成为
         *                exportKeyingMaterial 未显式传入 context 时的默认 context，与桌面端一致。
         * @param isServer true 为 TLS 服务端，false 为客户端
         */
        fun create(
            seed: ByteArray,
            expectedPeerKey: ByteArray? = null,
            binding: ByteArray? = null,
            isServer: Boolean
        ): TlsRpkSession? {
            val nativeHandle = NativeCore.tlsCreate(seed, expectedPeerKey, binding, isServer)
            return if (nativeHandle > 0L) TlsRpkSession(nativeHandle) else null
        }
    }

    override fun destroyNative(handle: Long) = NativeCore.tlsDestroy(handle)

    /** 喂入对端 TLS 密文并驱动握手/解密；返回 FEED_CONTINUE/READY/IDENTITY_REJECTED/ERROR。 */
    fun feed(wire: ByteArray): Int = withHandle(FEED_ERROR) { NativeCore.tlsFeed(it, wire) }

    /** 取出当前待发送给对端的 TLS 密文并清空队列。 */
    fun drainOutgoing(): ByteArray = withHandle(ByteArray(0)) { NativeCore.tlsDrainOutgoing(it) }

    /** 取出已解密的应用层明文并清空队列。 */
    fun readClear(): ByteArray = withHandle(ByteArray(0)) { NativeCore.tlsReadClear(it) }

    /** 写入应用层明文；握手未就绪或会话已终止时返回 false。 */
    fun writeClear(clear: ByteArray): Boolean = withHandle(false) { NativeCore.tlsWriteClear(it, clear) }

    /**
     * 导出 TLS keying material。
     * context 为 null 时：若创建会话时提供了 binding 则使用 binding 作为 context，
     * 否则使用无 context 模式；显式传入空数组表示强制无 context。
     */
    fun exportKeyingMaterial(label: String, context: ByteArray? = null, length: Int): ByteArray? =
        withHandle(null) { NativeCore.tlsExportKeyingMaterial(it, label, context, length) }

    /** 返回 [tlsVersion, cipherSuite]，握手未完成时返回空字符串对。 */
    fun info(): Array<String> = withHandle(arrayOf("", "")) { NativeCore.tlsInfo(it) }

    /** 握手就绪后返回对端 32 字节 Ed25519 RPK。 */
    fun peerKey(): ByteArray? = withHandle(null) { NativeCore.tlsPeerKey(it) }
}

/**
 * TLS 1.3 SPAKE2+ v1 局域网配对会话封装。
 * 对齐桌面端 src/pair_session.cpp：握手成功后导出 32 字节 EXPORTER-WWMM-pairing-v2 绑定值。
 */
class SpakePairingSession private constructor(nativeHandle: Long) : NativeHandleOwner() {
    init {
        attach(nativeHandle)
    }

    companion object {
        const val STEP_CONTINUE = 0
        const val STEP_READY = 1
        const val STEP_AUTH_REJECTED = -1
        const val STEP_ERROR = -2

        /**
         * 创建 SPAKE2+ 配对 TLS 会话。
         * @param code8 8 位数字配对码
         * @param serverKey 服务端 32 字节身份公钥（同时作为 SPAKE2+ server_identity）
         * @param isServer true 为配对发起方（服务端），false 为加入方（客户端）
         */
        fun create(code8: String, serverKey: ByteArray, isServer: Boolean): SpakePairingSession? {
            val nativeHandle = NativeCore.spakeCreate(code8, serverKey, isServer)
            return if (nativeHandle > 0L) SpakePairingSession(nativeHandle) else null
        }
    }

    override fun destroyNative(handle: Long) = NativeCore.spakeDestroy(handle)

    /** 喂入对端 TLS 密文并驱动握手；返回 STEP_CONTINUE/READY/AUTH_REJECTED/ERROR。 */
    fun step(incoming: ByteArray): Int = withHandle(STEP_ERROR) { NativeCore.spakeStep(it, incoming) }

    /** 取出待发送的 TLS 密文并清空队列。 */
    fun drain(): ByteArray = withHandle(ByteArray(0)) { NativeCore.spakeDrain(it) }

    /** 取出握手后解密出的应用层明文并清空队列。 */
    fun readClear(): ByteArray = withHandle(ByteArray(0)) { NativeCore.spakeReadClear(it) }

    /** 在已建立的 SPAKE2+ TLS 通道内写入应用层明文。 */
    fun writeClear(clear: ByteArray): Boolean = withHandle(false) { NativeCore.spakeWriteClear(it, clear) }

    /** 返回握手导出的 32 字节配对绑定值；握手未完成时返回 null。 */
    fun exportBinding(): ByteArray? = withHandle(null) { NativeCore.spakeExportBinding(it) }
}

/**
 * 单个 SSRC 的 libsrtp2 会话封装：默认 SRTP/SRTCP 策略、window_size=1024。
 * 对齐桌面端 src/video_link.cpp 的 configure()/seal()。
 */
class SrtpSession private constructor(nativeHandle: Long) : NativeHandleOwner() {
    init {
        attach(nativeHandle)
    }

    companion object {
        const val KEY_BYTES = ProtocolConstants.SRTP_KEY_BYTES

        /** key30 必须为 30 字节（AES-CM-128 + HMAC-SHA1-80）。 */
        fun create(key30: ByteArray, ssrc: Int): SrtpSession? {
            val nativeHandle = NativeCore.srtpCreate(key30, ssrc)
            return if (nativeHandle > 0L) SrtpSession(nativeHandle) else null
        }
    }

    override fun destroyNative(handle: Long) = NativeCore.srtpDestroy(handle)

    /** 解密入站 SRTP RTP 包。 */
    fun unprotectRtp(packet: ByteArray): ByteArray? =
        withHandle(null) { NativeCore.srtpUnprotectRtp(it, packet) }

    /** 保护出站 RTCP 包（内部已预留 SRTP_MAX_TRAILER_LEN + 4 字节空间）。 */
    fun protectRtcp(packet: ByteArray): ByteArray? =
        withHandle(null) { NativeCore.srtpProtectRtcp(it, packet) }

    /** 解密入站 SRTCP 包。 */
    fun unprotectRtcp(packet: ByteArray): ByteArray? =
        withHandle(null) { NativeCore.srtpUnprotectRtcp(it, packet) }
}

/**
 * Opus 解码器封装：48kHz 双声道 PCM16 输出，支持空包 PLC（丢包隐藏）。
 */
class OpusDecoder private constructor(nativeHandle: Long) : NativeHandleOwner() {
    init {
        attach(nativeHandle)
    }

    companion object {
        const val DEFAULT_SAMPLE_RATE = ProtocolConstants.OPUS_SAMPLE_RATE
        const val DEFAULT_CHANNELS = ProtocolConstants.OPUS_CHANNELS
        const val DEFAULT_FRAME_SAMPLES = ProtocolConstants.OPUS_FRAME_SAMPLES

        fun create(
            sampleRate: Int = DEFAULT_SAMPLE_RATE,
            channels: Int = DEFAULT_CHANNELS
        ): OpusDecoder? {
            val nativeHandle = NativeCore.opusDecoderCreate(sampleRate, channels)
            return if (nativeHandle > 0L) OpusDecoder(nativeHandle) else null
        }
    }

    override fun destroyNative(handle: Long) = NativeCore.opusDecoderDestroy(handle)

    /**
     * 解码一个 Opus 包，返回 samples * channels 个 PCM16 采样。
     * packet 为空数组时 native 侧以 nullptr/0 调用 opus_decode 执行 PLC。
     */
    fun decode(packet: ByteArray, maxFrameSamples: Int = DEFAULT_FRAME_SAMPLES): ShortArray? =
        withHandle(null) { NativeCore.opusDecode(it, packet, maxFrameSamples) }
}
