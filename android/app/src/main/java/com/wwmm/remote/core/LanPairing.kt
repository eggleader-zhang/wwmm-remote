package com.wwmm.remote.core

import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import java.io.ByteArrayOutputStream
import java.io.InputStream
import java.io.OutputStream
import java.net.InetSocketAddress
import java.net.Socket
import java.security.SecureRandom

/** 配对结果（成功时 peerPublicKeyHex 为 64 位小写 hex）。 */
data class PairingResult(
    val success: Boolean,
    val peerName: String = "",
    val peerPublicKeyHex: String = "",
    val message: String = "",
    val device: LanDevice? = null
) {
    companion object {
        fun ok(peerName: String, peerKeyHex: String, device: LanDevice?): PairingResult =
            PairingResult(true, peerName, peerKeyHex, "已保存 $peerName 的设备身份。", device)

        fun fail(message: String): PairingResult = PairingResult(false, message = message)
    }
}

/**
 * 局域网 SPAKE2+ v1 配对客户端。
 *
 * 严格对齐 `src/pair_session.cpp` 与 `src/lan_probe.cpp`：
 * 1. 「按地址配对」先通过 24 字节探测请求（nonce 以 `WWMMep01` 开头）获取服务端
 *    desktopVersion 与 32 字节配对身份公钥；
 * 2. 建立 TCP 连接并发送 4 字节 `"WMP2"`；
 * 3. 使用 [SpakePairingSession] 完成 SPAKE2+ v1 / TLS 1.3 握手并导出 32 字节绑定值；
 * 4. 在 TLS 加密通道内交换长度前缀（2 字节大端）的身份证明帧：
 *    客户端 `'C'` + 本机公钥 + 本机名称 + Ed25519 签名，
 *    服务端 `'S'` 证明校验通过后客户端发送 `'A'`，
 *    服务端回送 `'D'` 后双方保存身份；
 * 5. 成功后自动写入 [DeviceIdentityStore.savePairedPeer]。
 */
class LanPairing(
    private val identityStore: DeviceIdentityStore,
    private val localName: String = defaultLocalName()
) {
    companion object {
        private const val WMP2_PREFIX = "WMP2"
        private const val PROBE_PREFIX_1 = "WWMM\u0001\u0001\u0000\u0000"
        private const val PROBE_PREFIX_2 = "WWMM\u0001\u0002"
        private const val ENDPOINT_TAG = "WWMMep01"
        private const val PROBE_MESSAGE_SIZE = 24
        private const val PROBE_TIMEOUT_MS = 3000
        private const val CONNECT_TIMEOUT_MS = 5000
        private const val PAIR_TIMEOUT_MS = 12000
        private const val MAX_FRAME_BYTES = 192

        private fun defaultLocalName(): String {
            val raw = runCatching { android.os.Build.MODEL }.getOrNull().orEmpty()
            return sanitizeDeviceName(raw.ifBlank { "Android" }, "Android")
        }
    }

    /**
     * 与 mDNS 发现的局域网设备配对。
     */
    suspend fun pair(device: LanDevice, code: String): PairingResult {
        if (!ProtocolConstants.isValidPairCode(code)) {
            return PairingResult.fail("请输入 8 位数字配对码。")
        }
        if (device.publicKey.size != ProtocolConstants.PAIRING_SERVER_KEY_BYTES) {
            return PairingResult.fail("设备身份公钥无效。")
        }
        val ownKey = identityStore.publicKey()
        if (device.publicKey.contentEquals(ownKey)) {
            return PairingResult.fail("不能与本机配对。")
        }
        val result = pairOverTcp(device.address, device.port, code, device.publicKey)
        return if (result.success) result.copy(device = device) else result
    }

    /**
     * 按地址配对：先查询对方配对身份公钥，再执行 SPAKE2+ 配对。
     */
    suspend fun pairByAddress(host: String, port: Int, code: String): PairingResult {
        if (!ProtocolConstants.isValidPairCode(code)) {
            return PairingResult.fail("请输入 8 位数字配对码。")
        }
        if (port !in 1..65535 || !LanDiscovery.isValidNumericIp(host)) {
            return PairingResult.fail("请检查设备地址、端口与 8 位配对码。")
        }
        val probe = withContext(Dispatchers.IO) { queryEndpoint(host, port) }
        if (!probe.success) return PairingResult.fail(probe.message)
        val serverKey = probe.serverKey ?: return PairingResult.fail("对方未开启配对码，请让对方生成后重试。")
        val ownKey = identityStore.publicKey()
        if (serverKey.contentEquals(ownKey)) return PairingResult.fail("不能与本机配对。")
        return pairOverTcp(host, port, code, serverKey)
    }

    private data class ProbeOutcome(
        val success: Boolean,
        val message: String = "",
        val serverKey: ByteArray? = null,
        val os: Int = 0
    )

    /** 发送 24 字节端点探测并解析扩展响应。 */
    private fun queryEndpoint(host: String, port: Int): ProbeOutcome {
        val random = SecureRandom()
        val nonce = ByteArray(16)
        val tag = ENDPOINT_TAG.toByteArray(Charsets.US_ASCII)
        tag.copyInto(nonce, 0)
        val tail = ByteArray(16 - tag.size)
        random.nextBytes(tail)
        tail.copyInto(nonce, tag.size)
        val request = PROBE_PREFIX_1.toByteArray(Charsets.ISO_8859_1) + nonce
        val socket = Socket()
        try {
            socket.tcpNoDelay = true
            socket.soTimeout = PROBE_TIMEOUT_MS
            socket.connect(InetSocketAddress(host, port), PROBE_TIMEOUT_MS)
            val output = socket.getOutputStream()
            output.write(request)
            output.flush()
            val header = readExact(socket.getInputStream(), PROBE_MESSAGE_SIZE)
                ?: return ProbeOutcome(false, "对方未返回有效的 WWMM Remote 响应，请核对地址和端口。")
            if (!header.copyOfRange(0, 6).contentEquals(PROBE_PREFIX_2.toByteArray(Charsets.ISO_8859_1))) {
                return ProbeOutcome(false, "对方未返回有效的 WWMM Remote 响应，请核对地址和端口。")
            }
            val os = header[6].toInt() and 0xff
            if (os != DesktopOs.MACOS && os != DesktopOs.WINDOWS) {
                return ProbeOutcome(false, "对方未返回有效的 WWMM Remote 响应，请核对地址和端口。")
            }
            val extra = header[7].toInt() and 0xff
            if (extra != 0 && extra != 1 && extra != 33) {
                return ProbeOutcome(false, "对方未返回有效的 WWMM Remote 响应，请核对地址和端口。")
            }
            if (!header.copyOfRange(8, 24).contentEquals(nonce)) {
                return ProbeOutcome(false, "对方未返回有效的 WWMM Remote 响应，请核对地址和端口。")
            }
            val extension = if (extra > 0) {
                readExact(socket.getInputStream(), extra)
                    ?: return ProbeOutcome(false, "对方未返回有效的 WWMM Remote 响应，请核对地址和端口。")
            } else ByteArray(0)
            if (extra != 33 || extension.size != 33) {
                return ProbeOutcome(false, "对方未开启配对码，请让对方生成后重试。", os = os)
            }
            return ProbeOutcome(true, serverKey = extension.copyOfRange(1, 33), os = os)
        } catch (_: java.net.SocketTimeoutException) {
            return ProbeOutcome(false, "连接或等待对方响应超时，请确认对方在线并检查网络。")
        } catch (_: java.net.ConnectException) {
            return ProbeOutcome(false, "对方拒绝连接，请核对地址和端口，并确认对方已开启接收。")
        } catch (_: Exception) {
            return ProbeOutcome(false, "探测连接失败，请检查网络。")
        } finally {
            runCatching { socket.close() }
        }
    }

    /** 执行 "WMP2" + SPAKE2+ v1 握手与身份证明交换（阻塞 IO，调用方切到 IO 线程）。 */
    private suspend fun pairOverTcp(
        host: String,
        port: Int,
        code: String,
        serverKey: ByteArray
    ): PairingResult = withContext(Dispatchers.IO) {
        val deadline = System.nanoTime() + PAIR_TIMEOUT_MS * 1_000_000L
        val socket = Socket()
        var session: SpakePairingSession? = null
        try {
            socket.tcpNoDelay = true
            socket.soTimeout = 500
            socket.connect(InetSocketAddress(host, port), CONNECT_TIMEOUT_MS)
            val output = socket.getOutputStream()
            val input = socket.getInputStream()
            // 客户端先发送 "WMP2" 协议前缀，再启动 SPAKE2+ v1 握手。
            output.write(WMP2_PREFIX.toByteArray(Charsets.US_ASCII))
            output.flush()

            val ownPub = identityStore.publicKey()
            val seed = identityStore.seed()
            if (ownPub.size != 32 || seed.size != 32) {
                return@withContext PairingResult.fail("本机身份尚未就绪。")
            }
            session = SpakePairingSession.create(code, serverKey, isServer = false)
                ?: return@withContext PairingResult.fail("无法验证配对码。")

            // 驱动 TLS 1.3 SPAKE2+ 握手。
            var status = session.step(ByteArray(0))
            if (status < 0) return@withContext PairingResult.fail("配对验证未通过，请核对设备和配对码。")
            flushDrain(session, output)
            while (status == SpakePairingSession.STEP_CONTINUE) {
                val chunk = readSome(input, deadline)
                    ?: return@withContext PairingResult.fail("配对连接超时。")
                status = session.step(chunk)
                if (status < 0) {
                    return@withContext PairingResult.fail("配对验证未通过，请核对设备和配对码。")
                }
                flushDrain(session, output)
            }
            if (status != SpakePairingSession.STEP_READY) {
                return@withContext PairingResult.fail("配对验证未通过，请核对设备和配对码。")
            }
            val binding = session.exportBinding()
            if (binding == null || binding.size != ProtocolConstants.PAIRING_BINDING_BYTES) {
                return@withContext PairingResult.fail("无法导出配对绑定值。")
            }

            val name = sanitizeDeviceName(localName, "Android")
            val nameBytes = name.toByteArray(Charsets.UTF_8)
            val signed = buildProofMessage('C', binding, ownPub, serverKey, nameBytes)
            val signature = identityStore.sign(signed)
            if (signature == null || signature.size != ProtocolConstants.PAIRING_PROOF_SIGNATURE_BYTES) {
                return@withContext PairingResult.fail("设备签名失败。")
            }
            val clientProof = ByteArray(1 + 32 + nameBytes.size + 64)
            clientProof[0] = 'C'.code.toByte()
            ownPub.copyInto(clientProof, 1)
            nameBytes.copyInto(clientProof, 33)
            signature.copyInto(clientProof, 33 + nameBytes.size)
            if (clientProof.size !in 98..160) {
                return@withContext PairingResult.fail("本机设备名称长度无效。")
            }
            sendTlsFrame(session, output, clientProof)

            val clearBuffer = ByteArrayOutputStream()
            var next: Char = 'S'
            var peerName = ""
            while (true) {
                val incoming = readSome(input, deadline)
                    ?: return@withContext PairingResult.fail("配对连接超时。")
                val step = session.step(incoming)
                if (step < 0) {
                    return@withContext PairingResult.fail("配对验证未通过，请核对设备和配对码。")
                }
                flushDrain(session, output)
                val clear = session.readClear()
                if (clear.isNotEmpty()) clearBuffer.write(clear)
                while (true) {
                    val all = clearBuffer.toByteArray()
                    if (all.size < 2) break
                    val len = all.readU16Be(0)
                    if (len == 0 || len > MAX_FRAME_BYTES) {
                        return@withContext PairingResult.fail("配对消息无效。")
                    }
                    if (all.size < 2 + len) break
                    val frame = all.copyOfRange(2, 2 + len)
                    clearBuffer.reset()
                    if (all.size > 2 + len) clearBuffer.write(all, 2 + len, all.size - 2 - len)
                    if (frame.isEmpty() || frame[0].toInt().toChar() != next) {
                        return@withContext PairingResult.fail("配对握手顺序无效。")
                    }
                    if (next == 'S') {
                        val parsed = readPeerProof(frame, 'S', binding, ownPub, serverKey)
                            ?: return@withContext PairingResult.fail("配对验证未通过，请核对设备和配对码。")
                        peerName = parsed.first
                        // 客户端确认服务端证明后发送 "A"。
                        sendTlsFrame(session, output, byteArrayOf('A'.code.toByte()))
                        next = 'D'
                    } else {
                        if (frame.size != 1 || frame[0] != 'D'.code.toByte()) {
                            return@withContext PairingResult.fail("配对确认消息无效。")
                        }
                        val peerKeyHex = serverKey.toHexLower()
                        identityStore.savePairedPeer(
                            peerKeyHex,
                            PairedPeer(name = peerName, savedHost = host, savedPort = port)
                        )
                        return@withContext PairingResult.ok(peerName, peerKeyHex, null)
                    }
                }
            }
            return@withContext PairingResult.fail("配对连接已断开，请重新配对。")
        } catch (_: java.net.SocketTimeoutException) {
            PairingResult.fail("配对连接超时。")
        } catch (_: java.net.ConnectException) {
            PairingResult.fail("配对连接中断，请确认对方已开启配对。")
        } catch (_: Exception) {
            PairingResult.fail("配对连接已断开，请重新配对。")
        } finally {
            runCatching { session?.close() }
            runCatching { socket.close() }
        }
    }

    private fun buildProofMessage(
        role: Char,
        binding: ByteArray,
        clientKey: ByteArray,
        serverKey: ByteArray,
        nameBytes: ByteArray
    ): ByteArray {
        val prefix = ProtocolConstants.PAIRING_PROOF_PREFIX.toByteArray(Charsets.US_ASCII)
        val out = ByteArrayOutputStream()
        out.write(prefix)
        // 局域网配对的 PairSession context_ 为空，因此不追加 WAN 绑定上下文。
        out.write(role.code)
        out.write(binding)
        out.write(clientKey)
        out.write(serverKey)
        out.write(nameBytes)
        return out.toByteArray()
    }

    /** 校验对端 'S' 证明帧，返回 (名称, 公钥)，失败返回 null。 */
    private fun readPeerProof(
        frame: ByteArray,
        role: Char,
        binding: ByteArray,
        ownPub: ByteArray,
        serverKey: ByteArray
    ): Pair<String, ByteArray>? {
        if (frame.size < 98 || frame.size > 160) return null
        if (frame[0].toInt().toChar() != role) return null
        val key = frame.copyOfRange(1, 33)
        val nameLen = frame.size - 97
        if (nameLen <= 0) return null
        val nameBytes = frame.copyOfRange(33, 33 + nameLen)
        val signature = frame.copyOfRange(frame.size - 64, frame.size)
        if (!key.contentEquals(serverKey)) return null
        if (key.contentEquals(ownPub)) return null
        val display = decodeUtf8Strict(nameBytes) ?: return null
        if (display.toByteArray(Charsets.UTF_8).size != nameBytes.size) return null
        if (!isValidDeviceName(display)) return null
        // 服务端证明：role='S' 时签名消息使用 (client=ownPub, server=key, name)。
        val message = buildProofMessage(role, binding, ownPub, key, nameBytes)
        if (!NativeCore.ed25519Verify(key, message, signature)) return null
        return display to key
    }

    private fun flushDrain(session: SpakePairingSession, output: OutputStream) {
        val wire = session.drain()
        if (wire.isNotEmpty()) {
            output.write(wire)
            output.flush()
        }
    }

    private fun sendTlsFrame(session: SpakePairingSession, output: OutputStream, payload: ByteArray) {
        require(payload.isNotEmpty() && payload.size <= MAX_FRAME_BYTES) { "配对帧长度无效" }
        val framed = u16Be(payload.size) + payload
        if (!session.writeClear(framed)) throw IllegalStateException("配对通道写入失败")
        flushDrain(session, output)
    }

    private fun readSome(input: InputStream, deadlineNanos: Long): ByteArray? {
        val buffer = ByteArray(4096)
        while (true) {
            if (System.nanoTime() > deadlineNanos) return null
            try {
                val n = input.read(buffer)
                if (n < 0) {
                    // 对端关闭：若尚无数据按超时/断开处理。
                    return null
                }
                if (n > 0) return buffer.copyOfRange(0, n)
            } catch (_: java.net.SocketTimeoutException) {
                // 短超时仅用于周期性检查总截止时间。
            }
        }
    }

    private fun readExact(input: InputStream, count: Int): ByteArray? {
        val out = ByteArray(count)
        var offset = 0
        val deadline = System.nanoTime() + PROBE_TIMEOUT_MS * 1_000_000L
        while (offset < count) {
            if (System.nanoTime() > deadline) return null
            val n = try {
                input.read(out, offset, count - offset)
            } catch (_: java.net.SocketTimeoutException) {
                return null
            }
            if (n <= 0) return null
            offset += n
        }
        return out
    }
}
