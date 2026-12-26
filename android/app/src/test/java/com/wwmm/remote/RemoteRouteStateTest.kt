package com.wwmm.remote

import com.wwmm.remote.core.AccessModes
import com.wwmm.remote.core.AccountProfile
import com.wwmm.remote.core.ANDROID_AGENT_PLATFORM
import com.wwmm.remote.core.ConnectionRouteKind
import com.wwmm.remote.core.ConnectedCall
import com.wwmm.remote.core.CryptoBox
import com.wwmm.remote.core.DeviceIdentityStore
import com.wwmm.remote.core.IdentityKeyProvider
import com.wwmm.remote.core.InputEncoder
import com.wwmm.remote.core.NetworkBridge
import com.wwmm.remote.core.PairedPeer
import com.wwmm.remote.core.ProtocolConstants
import com.wwmm.remote.core.RemoteDisplay
import com.wwmm.remote.core.RemoteProtocol
import com.wwmm.remote.core.RemoteSessionController
import com.wwmm.remote.core.SessionMetrics
import com.wwmm.remote.core.TofuResult
import com.wwmm.remote.core.TouchMode
import com.wwmm.remote.core.DesktopOs
import com.wwmm.remote.core.VideoFormat
import com.wwmm.remote.core.VideoQuality
import com.wwmm.remote.core.decodeUtf8Strict
import com.wwmm.remote.core.readU16Be
import com.wwmm.remote.core.readU32Be
import com.wwmm.remote.core.readU64Be
import com.wwmm.remote.core.toHexLower
import com.wwmm.remote.core.u32Be
import com.wwmm.remote.core.u64Be
import com.wwmm.remote.core.writeU16Be
import com.wwmm.remote.core.writeU32Be
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.async
import kotlinx.coroutines.awaitAll
import kotlinx.coroutines.runBlocking
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File
import java.nio.file.Files
import java.security.MessageDigest
import java.security.SecureRandom
import javax.crypto.Cipher
import javax.crypto.spec.GCMParameterSpec
import javax.crypto.spec.SecretKeySpec

/**
 * 路径文案、指标脱敏、身份仓库加密读写往返以及协议消息字节级辅助测试。
 */
class RemoteRouteStateTest {

    // ============================ 路径文案与指标脱敏 ============================

    @Test
    fun routeLabelsMatchRequirement() {
        assertEquals("局域网直连", ConnectionRouteKind.LAN_DIRECT.label)
        assertEquals("互联网 · 固定端口直连", ConnectionRouteKind.INTERNET_DIRECT_PORT.label)
        assertEquals("互联网 · P2P 直连", ConnectionRouteKind.INTERNET_P2P.label)
        assertEquals("互联网 · 加密中继", ConnectionRouteKind.INTERNET_RELAY.label)
    }

    @Test
    fun directPortRouteParsesAndMapsToDedicatedKind() {
        // Go 白名单必须同时接受三种路由，拒绝未知取值。
        assertTrue(NetworkBridge.isValidRoute("direct"))
        assertTrue(NetworkBridge.isValidRoute("direct_port"))
        assertTrue(NetworkBridge.isValidRoute("relay"))
        assertFalse(NetworkBridge.isValidRoute(""))
        assertFalse(NetworkBridge.isValidRoute("unknown"))

        fun callOf(route: String) = ConnectedCall(
            sid = "0123456789abcdef0123456789abcdef",
            route = route,
            host = false,
            peerId = "000000000001",
            peerKey = ByteArray(32) { 0x11 },
            platform = DesktopOs.MACOS,
            kind = "control",
            binding = ByteArray(32) { 0x22 }
        )

        val directPort = callOf("direct_port")
        assertTrue(directPort.isDirectPort)
        assertFalse(directPort.isRelay)
        assertEquals(
            ConnectionRouteKind.INTERNET_DIRECT_PORT,
            RemoteSessionController.routeKindForCall(directPort)
        )

        val direct = callOf("direct")
        assertFalse(direct.isDirectPort)
        assertFalse(direct.isRelay)
        assertEquals(ConnectionRouteKind.INTERNET_P2P, RemoteSessionController.routeKindForCall(direct))

        val relay = callOf("relay")
        assertFalse(relay.isDirectPort)
        assertTrue(relay.isRelay)
        assertEquals(ConnectionRouteKind.INTERNET_RELAY, RemoteSessionController.routeKindForCall(relay))
    }

    @Test
    fun metricsSanitizeRemovesAnyEndpointInformation() {
        val displays = listOf(RemoteDisplay(1L, "内置显示器", 1920, 1080, true))
        val dirty = SessionMetrics(
            routeKind = ConnectionRouteKind.INTERNET_RELAY,
            routeLabel = "relay.example.com:443",
            tlsVersion = "TLS 1.3",
            cipherSuite = "TLS_AES_128_GCM_SHA256",
            rttMs = 12,
            fps = 60,
            videoBitrateMbps = 12.5,
            quality = VideoQuality.QHD,
            frameRate = 60,
            audioEnabled = true,
            remoteDisplays = displays,
            selectedDisplayId = 42L
        )
        assertTrue(dirty.hasEndpointLeak())
        val clean = dirty.sanitized()
        assertFalse(clean.hasEndpointLeak())
        assertEquals(ConnectionRouteKind.INTERNET_RELAY.label, clean.routeLabel)
        assertEquals("TLS 1.3", clean.tlsVersion)
        assertEquals("TLS_AES_128_GCM_SHA256", clean.cipherSuite)
        assertEquals(12, clean.rttMs)
        assertEquals(60, clean.fps)
        assertEquals(12.5, clean.videoBitrateMbps, 0.0001)
        assertEquals(VideoQuality.QHD, clean.quality)
        assertEquals(60, clean.frameRate)
        assertTrue(clean.audioEnabled)
        assertEquals(42L, clean.selectedDisplayId)
        assertEquals(displays, clean.remoteDisplays)

        val summary = clean.formatSummary()
        assertTrue(summary.contains("互联网 · 加密中继"))
        assertTrue(summary.contains("TLS 1.3"))
        assertTrue(summary.contains("RTT 12 ms"))
        assertTrue(summary.contains("60 FPS"))
        assertTrue(summary.contains("12.5 Mbps"))
        assertTrue(summary.contains("1440p"))
        for (forbidden in listOf("relay.example.com", "443", "192.168.", "10.0.0.", "https://", "http://", "//", ":")) {
            if (forbidden == ":") {
                // IPv6 或 host:port 泄露检查：指标文案中不应出现冒号。
                assertFalse("指标文案不应包含端点分隔符：$summary", summary.contains(":"))
            } else {
                assertFalse("指标文案泄露端点信息 $forbidden：$summary", summary.contains(forbidden))
            }
        }

        // 所有字符串字段注入端点样式文本都必须被脱敏。
        val injected = SessionMetrics(
            routeKind = ConnectionRouteKind.INTERNET_P2P,
            routeLabel = "192.168.1.5:53535",
            tlsVersion = "https://relay.example.org",
            cipherSuite = "[2001:db8::1]:443",
            remoteDisplays = listOf(RemoteDisplay(2L, "box.example.com:8080", 1280, 720, false))
        )
        val safe = injected.sanitized()
        assertFalse(safe.hasEndpointLeak())
        assertEquals(ConnectionRouteKind.INTERNET_P2P.label, safe.routeLabel)
        assertEquals("", safe.tlsVersion)
        assertEquals("", safe.cipherSuite)
        assertEquals("显示器", safe.remoteDisplays.single().name)
        assertFalse(safe.formatSummary().contains("example"))
        assertFalse(safe.formatSummary().contains("192.168"))
    }

    @Test
    fun metricsSafeFactoryProducesSanitizedValuesForAllRoutes() {
        val p2p = SessionMetrics.safe(
            routeKind = ConnectionRouteKind.INTERNET_P2P,
            tlsVersion = "TLS 1.3",
            cipherSuite = "TLS_AES_256_GCM_SHA384"
        )
        assertEquals("互联网 · P2P 直连", p2p.routeLabel)
        assertFalse(p2p.hasEndpointLeak())
        val lan = SessionMetrics.safe(routeKind = ConnectionRouteKind.LAN_DIRECT)
        assertEquals("局域网直连", lan.routeLabel)
        val relay = SessionMetrics.safe(routeKind = ConnectionRouteKind.INTERNET_RELAY)
        assertEquals("互联网 · 加密中继", relay.routeLabel)
        assertFalse(relay.hasEndpointLeak())
        val directPort = SessionMetrics.safe(routeKind = ConnectionRouteKind.INTERNET_DIRECT_PORT)
        assertEquals("互联网 · 固定端口直连", directPort.routeLabel)
        assertFalse(directPort.hasEndpointLeak())
        // 固定端口直连文案不得包含任何端点分隔符或 IP/端口信息。
        assertFalse(directPort.formatSummary().contains(":"))
    }

    // ============================ 身份仓库读写往返 ============================

    /** 内存 AES-256-GCM CryptoBox：与 Android Keystore 实现的 12B IV + 密文格式一致。 */
    internal class MemoryCryptoBox : CryptoBox {
        private val key = SecretKeySpec(ByteArray(32) { 0x5a.toByte() }, "AES")
        private val random = SecureRandom()

        override fun encrypt(plaintext: ByteArray): ByteArray {
            val iv = ByteArray(12)
            random.nextBytes(iv)
            val cipher = Cipher.getInstance("AES/GCM/NoPadding")
            cipher.init(Cipher.ENCRYPT_MODE, key, GCMParameterSpec(128, iv))
            return iv + cipher.doFinal(plaintext)
        }

        override fun decrypt(payload: ByteArray): ByteArray {
            require(payload.size > 12)
            val iv = payload.copyOfRange(0, 12)
            val cipher = Cipher.getInstance("AES/GCM/NoPadding")
            cipher.init(Cipher.DECRYPT_MODE, key, GCMParameterSpec(128, iv))
            return cipher.doFinal(payload.copyOfRange(12, payload.size))
        }
    }

    /** 确定性假身份密钥提供器：JVM 测试不加载 JNI NativeCore。 */
    internal class FakeIdentityKeyProvider(seedByte: Int = 0x11) : IdentityKeyProvider {
        private val generatedSeed = ByteArray(32) { (seedByte + it).toByte() }
        override fun generateSeed(): ByteArray = generatedSeed.copyOf()

        override fun derivePublicKey(seed: ByteArray): ByteArray =
            MessageDigest.getInstance("SHA-256").digest(seed)

        override fun sign(seed: ByteArray, message: ByteArray): ByteArray {
            val digest = MessageDigest.getInstance("SHA-256")
            digest.update(seed)
            digest.update(message)
            val first = digest.digest()
            digest.update(first)
            digest.update(seed)
            return first + digest.digest()
        }
    }

    private fun withTempDir(block: (File) -> Unit) {
        val dir = Files.createTempDirectory("wwmm-identity-test").toFile()
        try {
            block(dir)
        } finally {
            dir.deleteRecursively()
        }
    }

    @Test
    fun identityStoreEncryptsPersistsAndReloadsAllState() = withTempDir { dir ->
        runBlocking {
            val provider = FakeIdentityKeyProvider()
            val box = MemoryCryptoBox()
            val store = DeviceIdentityStore(dir, box, provider)
            store.load()
            val initial = store.state.value
            assertEquals(ProtocolConstants.ED25519_SEED_BYTES, initial.seed.size)
            assertEquals(ProtocolConstants.ED25519_PUBLIC_KEY_BYTES, initial.publicKey.size)
            assertEquals(initial.publicKey.toHexLower(), initial.publicKeyHex)
            assertTrue(initial.publicKeyHex.all { it in '0'..'9' || it in 'a'..'f' })
            assertTrue(initial.seed.contentEquals(provider.generateSeed()))
            assertTrue(initial.publicKey.contentEquals(provider.derivePublicKey(provider.generateSeed())))
            assertEquals(UserPreferencesDefaults(), initial.preferences)
            assertNull(initial.account)
            assertTrue(initial.pairedPeers.isEmpty())

            // 加密文件格式：12B IV + GCM 密文，且不包含明文种子或 JSON 关键字。
            val file = File(dir, "identity.enc")
            assertTrue(file.isFile)
            assertFalse(File(dir, "identity.enc.tmp").exists())
            val encrypted = file.readBytes()
            assertTrue(encrypted.size > 12)
            val plainMarker = "pairedPeers".toByteArray(Charsets.UTF_8)
            assertFalse("加密文件不应包含明文 JSON", encrypted.containsSubsequence(plainMarker))
            assertFalse("加密文件不应包含明文字段", encrypted.containsSubsequence(initial.seed))

            val peerHex = "aa".repeat(32)
            val tofuDeviceId = "000000000001"
            val account = AccountProfile(
                hub = "hub-0123456789abcdef0123456789ab",
                userId = "user-1",
                email = "user@example.invalid",
                nickname = "测试用户",
                deviceId = "000000000042",
                accessToken = "access-token-1",
                accessExpires = 1_900_000_000L,
                refreshToken = "refresh-token-1",
                refreshExpires = 1_900_100_000L,
                relayOnly = true
            )
            store.updateAccount(account)
            store.savePairedPeer(peerHex, PairedPeer("Studio Mac", "192.168.1.20", 53535))
            store.rememberPassword(peerHex, "246810")
            assertEquals(TofuResult.New, store.checkAndRecordTofu(tofuDeviceId, "bb".repeat(32)))
            assertEquals(TofuResult.Match, store.checkAndRecordTofu(tofuDeviceId, "bb".repeat(32)))
            assertEquals(
                TofuResult.Changed("bb".repeat(32)),
                store.checkAndRecordTofu(tofuDeviceId, "cc".repeat(32))
            )
            // TOFU 变更不得覆盖原有公钥记录。
            assertEquals("bb".repeat(32), store.state.value.deviceKeyTofu[tofuDeviceId])
            store.updatePreferences {
                it.copy(
                    autoAudio = false,
                    autoClipboard = false,
                    defaultTouchMode = TouchMode.DIRECT_TOUCH,
                    lanDiscoveryEnabled = false,
                    preferredQuality = VideoQuality.QHD,
                    preferredFps = 120
                )
            }
            // 并发写入若干密码，验证 Mutex 串行化不会丢失更新。
            val concurrentKeys = (1..8).map { "%02d".format(it).repeat(32) }
            concurrentKeys.map { key ->
                async(Dispatchers.Default) { store.rememberPassword(key, "pw-$key") }
            }.awaitAll()

            // 重新创建实例从磁盘解密读取，验证完整往返。
            val reloaded = DeviceIdentityStore(dir, box, provider)
            reloaded.load()
            val state = reloaded.state.value
            assertTrue(state.seed.contentEquals(initial.seed))
            assertTrue(state.publicKey.contentEquals(initial.publicKey))
            assertEquals(account, state.account)
            assertEquals(PairedPeer("Studio Mac", "192.168.1.20", 53535), state.pairedPeers[peerHex])
            assertEquals("246810", state.rememberedPasswords[peerHex])
            concurrentKeys.forEach { key ->
                assertEquals("pw-$key", state.rememberedPasswords[key])
            }
            assertEquals("bb".repeat(32), state.deviceKeyTofu[tofuDeviceId])
            assertFalse(state.preferences.autoAudio)
            assertFalse(state.preferences.autoClipboard)
            assertEquals(TouchMode.DIRECT_TOUCH, state.preferences.defaultTouchMode)
            assertFalse(state.preferences.lanDiscoveryEnabled)
            assertEquals(VideoQuality.QHD, state.preferences.preferredQuality)
            assertEquals(120, state.preferences.preferredFps)

            // 清除/更新操作同样持久化。
            reloaded.forgetPassword(peerHex)
            reloaded.removePairedPeer(peerHex)
            reloaded.removeTofu(tofuDeviceId)
            reloaded.clearAccount()
            val afterClear = DeviceIdentityStore(dir, box, provider)
            afterClear.load()
            val cleared = afterClear.state.value
            assertNull(cleared.account)
            assertFalse(cleared.pairedPeers.containsKey(peerHex))
            assertFalse(cleared.rememberedPasswords.containsKey(peerHex))
            assertFalse(cleared.deviceKeyTofu.containsKey(tofuDeviceId))
            assertTrue(cleared.seed.contentEquals(initial.seed))
        }
    }

    private fun UserPreferencesDefaults() = com.wwmm.remote.core.UserPreferences()

    private fun ByteArray.containsSubsequence(needle: ByteArray): Boolean {
        if (needle.isEmpty() || needle.size > size) return false
        outer@ for (i in 0..(size - needle.size)) {
            for (j in needle.indices) {
                if (this[i + j] != needle[j]) continue@outer
            }
            return true
        }
        return false
    }

    // ============================ 协议辅助字节级校验 ============================

    @Test
    fun viewerRequestVersion23BytesMatchDesktopAppendMediaOptions() {
        val lanControl = RemoteProtocol.buildViewerRequest(
            RemoteProtocol.ViewerRequestOptions(
                interactive = true,
                internet = false,
                localUdpPort = 0x1234,
                platform = ANDROID_AGENT_PLATFORM,
                version = 23,
                qualityLimit = VideoQuality.FULL_HD,
                frameRateLimit = 60
            )
        )
        assertArrayEquals(
            byteArrayOf(0x63, 0x12, 0x34, 0x03, 23, 0x01, 0x00, 0x00, 0x00, 60),
            lanControl
        )
        assertEquals(10, lanControl.size)

        val lanView = RemoteProtocol.buildViewerRequest(
            RemoteProtocol.ViewerRequestOptions(
                interactive = false,
                internet = false,
                localUdpPort = 0x1234,
                version = 23,
                qualityLimit = VideoQuality.QHD,
                frameRateLimit = 30
            )
        )
        assertArrayEquals(
            byteArrayOf(0x76, 0x12, 0x34, 23, 0x01, 0x00, 0x00, 0x01, 30),
            lanView
        )
        assertEquals(9, lanView.size)

        val wanControl = RemoteProtocol.buildViewerRequest(
            RemoteProtocol.ViewerRequestOptions(
                interactive = true,
                internet = true,
                localUdpPort = 0,
                platform = ANDROID_AGENT_PLATFORM,
                version = 23,
                qualityLimit = VideoQuality.FULL_HD,
                frameRateLimit = 60
            )
        )
        assertArrayEquals(
            byteArrayOf(0x63, 0x03, 23, 0x01, 0x00, 0x00, 0x00, 60),
            wanControl
        )
        assertEquals(8, wanControl.size)

        val wanView = RemoteProtocol.buildViewerRequest(
            RemoteProtocol.ViewerRequestOptions(
                interactive = false,
                internet = true,
                localUdpPort = 0,
                version = 23,
                qualityLimit = VideoQuality.FULL_HD,
                frameRateLimit = 60
            )
        )
        assertArrayEquals(byteArrayOf(0x76, 23, 0x01, 0x00, 0x00, 0x00, 60), wanView)
        assertEquals(7, wanView.size)
    }

    @Test
    fun legacyHostRepliesReadCursorFlagAfterVersion() {
        // 局域网响应中，控制模式比只读模式多一个平台字节，末尾均为协议版本和光标开关。
        val rejected = mutableListOf<String>()
        for (version in 16..18) {
            for (interactive in listOf(false, true)) {
                val header = if (interactive) byteArrayOf(0x61, 0x45, 0x67, 0x01) else byteArrayOf(0x79, 0x45, 0x67)
                fun parse(flag: Int) = RemoteProtocol.parseHostReply(
                    header + byteArrayOf(version.toByte(), flag.toByte()), internet = false, interactive = interactive
                )
                assertNull(parse(2))
                assertNull(parse(255))
                for (flag in 0..1) {
                    val ready = parse(flag) as? RemoteProtocol.HostReply.Ready
                    if (ready == null) {
                        rejected += "v$version interactive=$interactive cursor=$flag"
                        continue
                    }
                    assertEquals(flag == 1, ready.captureCursor)
                    assertTrue(ready.cursorProtocol)
                    assertEquals(version >= 17, ready.rttProtocol)
                    assertEquals(version >= 18, ready.frameRateProtocol)
                    assertFalse(ready.codecProtocol)
                }
            }
        }
        assertTrue("合法局域网响应被拒绝 $rejected", rejected.isEmpty())
    }

    @Test
    fun legacyCodecReplyAllowsNegotiatedHevcWithoutBitrateExtension() {
        // v19–21 已有编码协商，但没有 v22 的初始媒体偏好，不能据此认定支持三字节码率帧。
        for (version in 19..21) {
            val reply = byteArrayOf(0x61, 0x45, 0x67, 0x01, version.toByte(), 1, 1, 1)
            fun parse(limit: VideoFormat) = RemoteProtocol.parseHostReply(
                reply, internet = false, interactive = true, expectedFormatLimit = limit
            )
            val ready = parse(VideoFormat.HEVC_420) as RemoteProtocol.HostReply.Ready
            assertEquals(VideoFormat.HEVC_420, ready.format)
            assertTrue(ready.codecProtocol)
            assertEquals(version >= 20, ready.cursorShapeProtocol)
            assertEquals(version >= 21, ready.capsLockProtocol)
            assertFalse(ready.initialMediaPrefsProtocol)
            assertNull(parse(VideoFormat.AVC_420))
        }
    }

    @Test
    fun hostReplyParsingHandlesReadyAuthDeniedAndEnded() {
        val lanReply = byteArrayOf(0x61, 0x45, 0x67, 0x01, 23, 0x01, 0x00, 0x00, 0x00, 60)
        val ready = RemoteProtocol.parseHostReply(
            lanReply,
            internet = false,
            interactive = true,
            expectedFormatLimit = VideoFormat.AVC_420,
            expectedQualityLimit = VideoQuality.FULL_HD,
            expectedFrameRateLimit = 60
        ) as RemoteProtocol.HostReply.Ready
        assertEquals(0x4567, ready.hostUdpPort)
        assertEquals(1, ready.peerOs)
        assertEquals(VideoFormat.AVC_420, ready.format)
        assertEquals(VideoQuality.FULL_HD, ready.quality)
        assertEquals(60, ready.frameRate)
        assertTrue(ready.interactive)
        assertTrue(ready.extended)
        assertTrue(ready.rich)
        assertTrue(ready.adaptive)
        assertTrue(ready.codecProtocol)
        assertTrue(ready.initialMediaPrefsProtocol)
        assertTrue(ready.stopReasonProtocol)

        val wanReply = byteArrayOf(0x61, 0x02, 23, 0x01, 0x00, 0x00, 0x00, 60)
        val wanReady = RemoteProtocol.parseHostReply(
            wanReply,
            internet = true,
            interactive = true,
            expectedFormatLimit = VideoFormat.AVC_420,
            expectedQualityLimit = VideoQuality.FULL_HD,
            expectedFrameRateLimit = 60
        ) as RemoteProtocol.HostReply.Ready
        assertEquals(0, wanReady.hostUdpPort)
        assertEquals(2, wanReady.peerOs)

        val authReq = RemoteProtocol.parseHostReply(
            "auth/req:${AccessModes.FIXED_PASSWORD}".toByteArray(Charsets.UTF_8),
            internet = false,
            interactive = true
        ) as RemoteProtocol.HostReply.AuthRequired
        assertEquals(AccessModes.FIXED_PASSWORD, authReq.mode)
        assertFalse(authReq.retryAfterError)
        val authErr = RemoteProtocol.parseHostReply(
            "auth/err:${AccessModes.ONE_TIME_PASSWORD}".toByteArray(Charsets.UTF_8),
            internet = false,
            interactive = true
        ) as RemoteProtocol.HostReply.AuthRequired
        assertEquals(AccessModes.ONE_TIME_PASSWORD, authErr.mode)
        assertTrue(authErr.retryAfterError)

        assertTrue(RemoteProtocol.parseHostReply("N".toByteArray(), true, true) is RemoteProtocol.HostReply.Denied)
        assertTrue(RemoteProtocol.parseHostReply("D".toByteArray(), true, true) is RemoteProtocol.HostReply.Interrupted)
        assertTrue(RemoteProtocol.parseHostReply("X".toByteArray(), true, true) is RemoteProtocol.HostReply.Ended)
        val ended = RemoteProtocol.parseHostReply("X对方已结束".toByteArray(Charsets.UTF_8), true, true)
        assertEquals("对方已结束", (ended as RemoteProtocol.HostReply.Ended).reason)
        assertNull(RemoteProtocol.parseHostReply(byteArrayOf(0x61, 0x00, 0x01), false, true))
    }

    @Test
    fun controlDisplayAuthAndMediaHelpersMatchProtocol() {
        val auth = RemoteProtocol.buildAuthResponse("secret")!!
        assertEquals("auth/resp:secret", decodeUtf8Strict(auth))
        assertNull(RemoteProtocol.buildAuthResponse("bad\nsecret"))
        assertNull(RemoteProtocol.buildAuthResponse("x".repeat(201)))
        assertArrayEquals(byteArrayOf(0x51, 0xff.toByte()), RemoteProtocol.buildQualityMessage(VideoQuality.HD))
        assertArrayEquals(byteArrayOf(0x47, 60), RemoteProtocol.buildFrameRateMessage(60))
        assertArrayEquals(byteArrayOf(0x53) + u64Be(0x0102030405060708L), RemoteProtocol.buildChooseDisplayMessage(0x0102030405060708L))
        assertArrayEquals(byteArrayOf(0x52) + u32Be(0x12345678), RemoteProtocol.buildDisplayAck(0x12345678))
        assertArrayEquals(byteArrayOf(0x55) + u32Be(0x01020304), RemoteProtocol.buildSoundMessage(0x01020304))
        assertArrayEquals(byteArrayOf(0x6b) + u32Be(7), RemoteProtocol.buildRttProbeMessage(7))

        val displayFrame = byteArrayOf(0x64) + u64Be(0x0102030405060708L) +
            byteArrayOf(0x07, 0x80.toByte(), 0x04, 0x38) +
            byteArrayOf(1) + "主显示器".toByteArray(Charsets.UTF_8)
        val display = RemoteProtocol.parseDisplayEntry(displayFrame)
        assertNotNull(display)
        assertEquals(0x0102030405060708L, display!!.id)
        assertEquals(1920, display.width)
        assertEquals(1080, display.height)
        assertTrue(display.primary)
        assertEquals("主显示器", display.name)

        val switchFrame = byteArrayOf(0x54) + u64Be(0x0102030405060708L) + u32Be(0x12345678)
        val switch = RemoteProtocol.parseDisplaySwitch(switchFrame)
        assertNotNull(switch)
        assertEquals(0x0102030405060708L, switch!!.first)
        assertEquals(0x12345678, switch.second)
        assertNull(RemoteProtocol.parseDisplaySwitch(byteArrayOf(0x54)))

        val move = InputEncoder.packMove(0, 1, 0x1000, 0x2000)
        val rtcp = RemoteProtocol.buildPointerRtcp(move)!!
        assertEquals(28, rtcp.size)
        assertEquals(0x80.toByte(), rtcp[0])
        assertEquals(204.toByte(), rtcp[1])
        assertEquals(6, rtcp.readU16Be(2))
        assertEquals(ProtocolConstants.VIEWER_SSRC.toLong(), rtcp.readU32Be(4))
        assertEquals("WMI4", String(rtcp.copyOfRange(8, 12), Charsets.US_ASCII))
        assertArrayEquals(move, rtcp.copyOfRange(12, 26))
        val pli = RemoteProtocol.buildPliRtcp()
        assertEquals(12, pli.size)
        assertEquals(0x81.toByte(), pli[0])
        assertEquals(206.toByte(), pli[1])
        assertEquals(2, pli.readU16Be(2))
        assertEquals(ProtocolConstants.VIDEO_SSRC.toLong(), pli.readU32Be(8))

        val binding = ByteArray(32) { 0x33 }
        val token = ByteArray(16) { 0x44 }
        val derived = RemoteProtocol.wanDataBinding(binding, token)
        assertEquals(32, derived.size)
        assertFalse(derived.contentEquals(binding))
        assertArrayEquals(derived, RemoteProtocol.wanDataBinding(binding, token))
        assertFalse(derived.contentEquals(RemoteProtocol.wanDataBinding(binding, ByteArray(16) { 0x45 })))

        // 结束消息：'X' + 完整 UTF-8 原因，且不超过 254 字节负载。
        val stop = RemoteProtocol.buildStopMessage("会话结束")
        assertEquals('X'.code.toByte(), stop[0])
        assertNotNull(decodeUtf8Strict(stop.copyOfRange(1, stop.size)))
        assertTrue(stop.size <= 255)
        val longStop = RemoteProtocol.buildStopMessage("测".repeat(200))
        assertTrue(longStop.size <= 255)
        assertNotNull(decodeUtf8Strict(longStop.copyOfRange(1, longStop.size)))
    }

    @Test
    fun videoNackMatchesDesktopWireFormatAcrossSequenceWrap() {
        // 对应 VideoLink::onFeedback 的 PID=65535，位图的最低位和最高位请求序号 0、15。
        assertArrayEquals(
            byteArrayOf(
                0x81.toByte(), 205.toByte(), 0, 3,
                0x57, 0x56, 0x52, 0x33, 0x57, 0x56, 0x4d, 0x33,
                0xff.toByte(), 0xff.toByte(), 0x80.toByte(), 1
            ),
            RemoteProtocol.buildNackRtcp(0xffff, 0x8001)
        )
        val single = RemoteProtocol.buildNackRtcp(0, 0)
        assertEquals(0, single.readU16Be(12))
        assertEquals(0, single.readU16Be(14))
        assertTrue(runCatching { RemoteProtocol.buildNackRtcp(-1, 0) }.exceptionOrNull() is IllegalArgumentException)
        assertTrue(runCatching { RemoteProtocol.buildNackRtcp(0, 65536) }.exceptionOrNull() is IllegalArgumentException)
    }

    @Test
    fun hdQualityNegotiationAndMacKeyboardOnAndroidPlatform() {
        // 默认平台号应为 Android 独立编号 3，且 720p（HD = -1）可作为初始画质上限协商。
        val options = RemoteProtocol.ViewerRequestOptions(
            interactive = true,
            internet = false,
            localUdpPort = 0x1234,
            qualityLimit = VideoQuality.HD,
            frameRateLimit = 60
        )
        assertEquals(DesktopOs.ANDROID, options.platform)
        val request = RemoteProtocol.buildViewerRequest(options)
        assertEquals(ANDROID_AGENT_PLATFORM.toByte(), request[3])
        assertEquals(VideoQuality.HD.wireValue, request[8])

        // 控制 macOS（os=1）时，平台号为 3 的 Android 查看端应启用 macOS 键盘映射能力。
        val macReply = byteArrayOf(
            0x61, 0x45, 0x67, 0x01, 23, 0x01, 0x00, 0x00, 0xff.toByte(), 60
        )
        val macReady = RemoteProtocol.parseHostReply(
            macReply,
            internet = false,
            interactive = true,
            expectedFormatLimit = VideoFormat.AVC_420,
            expectedQualityLimit = VideoQuality.HD,
            expectedFrameRateLimit = 60
        ) as RemoteProtocol.HostReply.Ready
        assertEquals(VideoQuality.HD, macReady.quality)
        assertEquals(VideoQuality.HD, macReady.qualityLimit)
        assertEquals(DesktopOs.MACOS, macReady.peerOs)
        assertTrue(macReady.macKeyboard)
        assertTrue(macReady.initialMediaPrefsProtocol)

        // 控制 Windows（os=2）时不启用 macOS 键盘映射。
        val winReply = byteArrayOf(
            0x61, 0x45, 0x67, 0x02, 23, 0x01, 0x00, 0x00, 0xff.toByte(), 60
        )
        val winReady = RemoteProtocol.parseHostReply(
            winReply,
            internet = false,
            interactive = true,
            expectedFormatLimit = VideoFormat.AVC_420,
            expectedQualityLimit = VideoQuality.HD,
            expectedFrameRateLimit = 60
        ) as RemoteProtocol.HostReply.Ready
        assertEquals(VideoQuality.HD, winReady.quality)
        assertEquals(DesktopOs.WINDOWS, winReady.peerOs)
        assertFalse(winReady.macKeyboard)
    }
}
