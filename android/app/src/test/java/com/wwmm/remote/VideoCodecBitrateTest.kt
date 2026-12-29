package com.wwmm.remote

import com.wwmm.remote.core.CryptoBox
import com.wwmm.remote.core.DeviceIdentityStore
import com.wwmm.remote.core.IdentityKeyProvider
import com.wwmm.remote.core.RemoteProtocol
import com.wwmm.remote.core.SUPPORTED_BITRATE_LIMITS_MBPS
import com.wwmm.remote.core.SessionMetrics
import com.wwmm.remote.core.UserPreferences
import com.wwmm.remote.core.VideoDecoder
import com.wwmm.remote.core.VideoCodec
import com.wwmm.remote.core.VideoFormat
import com.wwmm.remote.core.VideoQuality
import com.wwmm.remote.core.bitrateLimitLabel
import com.wwmm.remote.core.isValidBitrateLimitMbps
import kotlinx.coroutines.runBlocking
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.jsonObject
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertThrows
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
 * H.265（HEVC 4:2:0）编码协商、实时切换与动态码率上限协议单元测试。
 */
class VideoCodecBitrateTest {

    // ============================ 码率档位辅助函数 ============================

    @Test
    fun bitrateLimitHelpersValidateSupportedLevelsAndLabels() {
        assertEquals(listOf(0, 4, 8, 15, 30), SUPPORTED_BITRATE_LIMITS_MBPS)
        for (mbps in listOf(0, 4, 8, 15, 30)) {
            assertTrue("合法档位必须通过校验：$mbps", isValidBitrateLimitMbps(mbps))
        }
        for (mbps in listOf(-30, -1, 1, 2, 3, 5, 7, 12, 16, 31, 100)) {
            assertFalse("非法档位必须被拒绝：$mbps", isValidBitrateLimitMbps(mbps))
        }
        assertEquals("自动", bitrateLimitLabel(0))
        assertEquals("4M", bitrateLimitLabel(4))
        assertEquals("8M", bitrateLimitLabel(8))
        assertEquals("15M", bitrateLimitLabel(15))
        assertEquals("30M", bitrateLimitLabel(30))
        // 兜底文案保持可读且不抛异常。
        assertEquals("7M", bitrateLimitLabel(7))
        assertEquals("自动", bitrateLimitLabel(-1))
    }

    @Test
    fun userPreferencesDefaultsPreferHevcAndAutoBitrate() {
        val defaults = UserPreferences()
        assertEquals(VideoCodec.HEVC, defaults.preferredCodec)
        assertEquals(0, defaults.preferredBitrateMbps)

        val custom = defaults.copy(
            preferredCodec = VideoCodec.H264,
            preferredBitrateMbps = 15
        )
        assertEquals(VideoCodec.H264, custom.preferredCodec)
        assertEquals(15, custom.preferredBitrateMbps)
    }

    @Test
    fun videoDecoderHevcDetectionFallsBackSafelyOnJvm() {
        // 纯 JVM 单测无 Android MediaCodecList 实现，探测异常必须安全回退为 false。
        assertFalse(VideoDecoder.supportsHevcDecoding())
    }

    // ============================ 协议帧构造与解析 ============================

    @Test
    fun protocolCodecAndBitrateFramesMatchSpec() {
        assertArrayEquals(
            byteArrayOf('E'.code.toByte(), VideoFormat.HEVC_420.wireValue),
            RemoteProtocol.buildCodecRequest(VideoFormat.HEVC_420)
        )
        assertArrayEquals(
            byteArrayOf('E'.code.toByte(), VideoFormat.AVC_420.wireValue),
            RemoteProtocol.buildCodecRequest(VideoFormat.AVC_420)
        )
        assertArrayEquals(
            byteArrayOf('j'.code.toByte(), VideoFormat.HEVC_420.wireValue),
            RemoteProtocol.buildCodecFallback(VideoFormat.HEVC_420)
        )

        for (mbps in SUPPORTED_BITRATE_LIMITS_MBPS) {
            val request = RemoteProtocol.buildBitrateLimitRequest(mbps)
            assertArrayEquals(
                byteArrayOf('O'.code.toByte(), 'M'.code.toByte(), mbps.toByte()),
                request
            )
            val ack = byteArrayOf('O'.code.toByte(), 'm'.code.toByte(), mbps.toByte())
            assertEquals(mbps, RemoteProtocol.parseBitrateLimitAck(ack))
        }

        // 非法码率档位必须拒绝构造。
        for (invalid in listOf(-1, 1, 3, 5, 7, 16, 31, 255)) {
            assertThrows(IllegalArgumentException::class.java) {
                RemoteProtocol.buildBitrateLimitRequest(invalid)
            }
        }

        // 2 字节 CapsLock 帧与 3 字节 'O' 'm' 帧互不干扰。
        assertNull(RemoteProtocol.parseBitrateLimitAck(byteArrayOf('O'.code.toByte(), 0)))
        assertNull(RemoteProtocol.parseBitrateLimitAck(byteArrayOf('O'.code.toByte(), 1)))
        assertNull(RemoteProtocol.parseBitrateLimitAck(byteArrayOf('O'.code.toByte(), 1, 0)))
        assertNull(RemoteProtocol.parseBitrateLimitAck(byteArrayOf('O'.code.toByte())))
        assertNull(
            RemoteProtocol.parseBitrateLimitAck(
                byteArrayOf('O'.code.toByte(), 'm'.code.toByte(), 5)
            )
        )
        assertNull(
            RemoteProtocol.parseBitrateLimitAck(
                byteArrayOf('O'.code.toByte(), 'm'.code.toByte(), 8, 0)
            )
        )
        assertNull(RemoteProtocol.parseBitrateLimitAck(byteArrayOf('X'.code.toByte(), 'm'.code.toByte(), 8)))

        // 被控端 'e' 确认帧解析。
        assertEquals(
            VideoFormat.HEVC_420 to VideoFormat.HEVC_420,
            RemoteProtocol.parseCodecAck(
                byteArrayOf(
                    'e'.code.toByte(),
                    VideoFormat.HEVC_420.wireValue,
                    VideoFormat.HEVC_420.wireValue
                )
            )
        )
        assertNull(
            RemoteProtocol.parseCodecAck(
                byteArrayOf(
                    'e'.code.toByte(),
                    VideoFormat.HEVC_420.wireValue,
                    VideoFormat.AVC_420.wireValue
                )
            )
        )
        assertNull(RemoteProtocol.parseCodecAck(byteArrayOf('e'.code.toByte(), 0)))
    }

    @Test
    fun viewerRequestAndHostReplyNegotiateHevc420WithBackwardCompatibility() {
        val hevcRequest = RemoteProtocol.buildViewerRequest(
            RemoteProtocol.ViewerRequestOptions(
                interactive = true,
                internet = false,
                localUdpPort = 0x1234,
                platform = 3,
                version = 23,
                formatLimit = VideoFormat.HEVC_420,
                preferredFormat = VideoFormat.HEVC_420,
                qualityLimit = VideoQuality.FULL_HD,
                frameRateLimit = 60
            )
        )
        assertArrayEquals(
            byteArrayOf(0x63, 0x12, 0x34, 0x03, 23, 0x01, 0x01, 0x01, 0x00, 60),
            hevcRequest
        )
        assertEquals(10, hevcRequest.size)

        // 本机宣告 HEVC 但偏好 H.264 时，首选格式字段回退为 AVC_420。
        val avcPreferred = RemoteProtocol.buildViewerRequest(
            RemoteProtocol.ViewerRequestOptions(
                interactive = false,
                internet = false,
                localUdpPort = 0x1234,
                version = 23,
                formatLimit = VideoFormat.HEVC_420,
                preferredFormat = VideoFormat.AVC_420,
                qualityLimit = VideoQuality.FULL_HD,
                frameRateLimit = 60
            )
        )
        assertArrayEquals(
            byteArrayOf(0x76, 0x12, 0x34, 23, 0x01, 0x01, 0x00, 0x00, 60),
            avcPreferred
        )

        // 对端接受 HEVC 4:2:0：返回 formatLimit=HEVC_420、format=HEVC_420。
        val hevcReply = byteArrayOf(
            0x61, 0x45, 0x67, 0x01, 23, 0x01, 0x01, 0x01, 0x00, 60
        )
        val ready = RemoteProtocol.parseHostReply(
            hevcReply,
            internet = false,
            interactive = true,
            expectedFormatLimit = VideoFormat.HEVC_420,
            expectedQualityLimit = VideoQuality.FULL_HD,
            expectedFrameRateLimit = 60
        ) as RemoteProtocol.HostReply.Ready
        assertEquals(VideoFormat.HEVC_420, ready.formatLimit)
        assertEquals(VideoFormat.HEVC_420, ready.format)
        assertTrue(ready.codecProtocol)

        // 对端协商上限为 HEVC，但自动回退到 H.264 生效。
        val fallbackReply = byteArrayOf(
            0x61, 0x45, 0x67, 0x01, 23, 0x01, 0x01, 0x00, 0x00, 60
        )
        val fallbackReady = RemoteProtocol.parseHostReply(
            fallbackReply,
            internet = false,
            interactive = true,
            expectedFormatLimit = VideoFormat.HEVC_420,
            expectedQualityLimit = VideoQuality.FULL_HD,
            expectedFrameRateLimit = 60
        ) as RemoteProtocol.HostReply.Ready
        assertEquals(VideoFormat.HEVC_420, fallbackReady.formatLimit)
        assertEquals(VideoFormat.AVC_420, fallbackReady.format)

        // 旧版主机仅返回 AVC_420 上限时仍可完成握手并保持 H.264。
        val legacyReply = byteArrayOf(
            0x61, 0x45, 0x67, 0x01, 23, 0x01, 0x00, 0x00, 0x00, 60
        )
        val legacyReady = RemoteProtocol.parseHostReply(
            legacyReply,
            internet = false,
            interactive = true,
            expectedFormatLimit = VideoFormat.HEVC_420,
            expectedQualityLimit = VideoQuality.FULL_HD,
            expectedFrameRateLimit = 60
        ) as RemoteProtocol.HostReply.Ready
        assertEquals(VideoFormat.AVC_420, legacyReady.formatLimit)
        assertEquals(VideoFormat.AVC_420, legacyReady.format)
        assertTrue(legacyReady.codecProtocol)

        // 本机不支持 HEVC 时，拒绝对端返回超出本机宣告上限的格式。
        assertNull(
            RemoteProtocol.parseHostReply(
                hevcReply,
                internet = false,
                interactive = true,
                expectedFormatLimit = VideoFormat.AVC_420,
                expectedQualityLimit = VideoQuality.FULL_HD,
                expectedFrameRateLimit = 60
            )
        )
    }

    // ============================ 指标脱敏 ============================

    @Test
    fun sessionMetricsSanitizedPreservesCodecAndBitrateFieldsWithoutEndpointLeak() {
        val dirty = SessionMetrics(
            routeKind = com.wwmm.remote.core.ConnectionRouteKind.INTERNET_RELAY,
            routeLabel = "relay.example.com:443",
            tlsVersion = "https://relay.example.org",
            cipherSuite = "[2001:db8::1]:443",
            fps = 60,
            videoBitrateMbps = 6.4,
            quality = VideoQuality.QHD,
            frameRate = 60,
            videoCodec = VideoCodec.HEVC,
            hevcSupported = true,
            bitrateLimitMbps = 8,
            bitrateControlSupported = true
        )
        val clean = dirty.sanitized()
        assertFalse(clean.hasEndpointLeak())
        assertEquals(VideoCodec.HEVC, clean.videoCodec)
        assertTrue(clean.hevcSupported)
        assertEquals(8, clean.bitrateLimitMbps)
        assertTrue(clean.bitrateControlSupported)
        assertEquals(6.4, clean.videoBitrateMbps, 0.0001)

        val summary = clean.formatSummary()
        assertTrue(summary.contains("H.265"))
        assertTrue(summary.contains("上限 8M"))
        assertFalse("指标文案不应包含端点分隔符：$summary", summary.contains(":"))
        assertFalse(summary.contains("example"))
        assertFalse(summary.contains("2001"))

        val safe = SessionMetrics.safe(
            videoCodec = VideoCodec.HEVC,
            hevcSupported = true,
            bitrateLimitMbps = 30,
            bitrateControlSupported = true
        )
        assertEquals(VideoCodec.HEVC, safe.videoCodec)
        assertTrue(safe.hevcSupported)
        assertEquals(30, safe.bitrateLimitMbps)
        assertTrue(safe.bitrateControlSupported)
        assertFalse(safe.hasEndpointLeak())
    }

    // ============================ 偏好持久化与旧数据兼容 ============================

    private class MemoryCryptoBox : CryptoBox {
        private val key = SecretKeySpec(ByteArray(32) { 0x3c.toByte() }, "AES")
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

    private class FakeIdentityKeyProvider(seedByte: Int = 0x21) : IdentityKeyProvider {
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
        val dir = Files.createTempDirectory("wwmm-codec-bitrate-test").toFile()
        try {
            block(dir)
        } finally {
            dir.deleteRecursively()
        }
    }

    /** 重写加密状态中的 preferences JSON，用于模拟旧版字段缺失或非法值。 */
    private fun rewritePreferences(
        dir: File,
        box: MemoryCryptoBox,
        transform: (MutableMap<String, kotlinx.serialization.json.JsonElement>) -> Map<String, kotlinx.serialization.json.JsonElement>
    ) {
        val file = File(dir, "identity.enc")
        val root = Json.parseToJsonElement(String(box.decrypt(file.readBytes()), Charsets.UTF_8)).jsonObject
        val prefs = root["preferences"]?.jsonObject?.toMutableMap() ?: mutableMapOf()
        val updatedPrefs = JsonObject(transform(prefs))
        val updatedRoot = JsonObject(root.toMutableMap().also { it["preferences"] = updatedPrefs })
        file.writeBytes(box.encrypt(updatedRoot.toString().toByteArray(Charsets.UTF_8)))
    }

    @Test
    fun naturalScrollDefaultsToEnabledAndSurvivesReload() = withTempDir { dir ->
        runBlocking {
            val box = MemoryCryptoBox()
            val provider = FakeIdentityKeyProvider()
            suspend fun reload() = DeviceIdentityStore(dir, box, provider).apply { load() }
            val store = reload()
            assertTrue(store.snapshot().preferences.naturalScroll)
            store.updatePreferences { it.copy(naturalScroll = false, trackpadSpeed = 55) }
            assertFalse(reload().snapshot().preferences.naturalScroll)
            rewritePreferences(dir, box) { prefs -> prefs.also { it.remove("naturalScroll") } }
            val legacy = reload().snapshot().preferences
            assertTrue(legacy.naturalScroll)
            // 其他设置仍在，排除整份身份数据被重置造成的假阳性。
            assertEquals(55, legacy.trackpadSpeed)
        }
    }

    @Test
    fun pointerSpeedsPersistIndependentlyAndMigrateLegacySettings() = withTempDir { dir ->
        runBlocking {
            val box = MemoryCryptoBox()
            val provider = FakeIdentityKeyProvider()
            suspend fun reload() = DeviceIdentityStore(dir, box, provider).apply { load() }
            val store = reload()
            store.updatePreferences { it.copy(trackpadSpeed = 55, virtualMouseSpeed = 145) }
            assertEquals(55, reload().snapshot().preferences.trackpadSpeed)
            assertEquals(145, reload().snapshot().preferences.virtualMouseSpeed)
            rewritePreferences(dir, box) { prefs ->
                prefs.also {
                    it.remove("trackpadSpeed")
                    it["virtualMouseSpeed"] = JsonPrimitive(155)
                }
            }
            val defaults = reload().snapshot().preferences
            assertEquals(75, defaults.trackpadSpeed)
            assertEquals(100, defaults.virtualMouseSpeed)
            rewritePreferences(dir, box) { prefs ->
                prefs.also {
                    it["trackpadSpeed"] = JsonPrimitive(62)
                    it["virtualMouseSpeed"] = JsonPrimitive(25)
                }
            }
            val partial = reload().snapshot().preferences
            assertEquals(75, partial.trackpadSpeed)
            assertEquals(25, partial.virtualMouseSpeed)
        }
    }

    @Test
    fun identityStorePersistsPreferredCodecAndBitrateAndFallsBackSafely() = withTempDir { dir ->
        runBlocking {
            val provider = FakeIdentityKeyProvider()
            val box = MemoryCryptoBox()
            val store = DeviceIdentityStore(dir, box, provider)
            store.load()
            val defaults = store.state.value.preferences
            assertEquals(VideoCodec.HEVC, defaults.preferredCodec)
            assertEquals(0, defaults.preferredBitrateMbps)

            store.updatePreferences {
                it.copy(
                    preferredCodec = VideoCodec.H264,
                    preferredBitrateMbps = 15
                )
            }
            val reloaded = DeviceIdentityStore(dir, box, provider)
            reloaded.load()
            assertEquals(VideoCodec.H264, reloaded.state.value.preferences.preferredCodec)
            assertEquals(15, reloaded.state.value.preferences.preferredBitrateMbps)

            // 旧版本地 JSON 缺失字段：回退默认优先 HEVC 与自动码率。
            rewritePreferences(dir, box) { prefs ->
                prefs.also {
                    it.remove("preferredCodec")
                    it.remove("preferredBitrateMbps")
                }
            }
            val legacy = DeviceIdentityStore(dir, box, provider)
            legacy.load()
            assertEquals(VideoCodec.HEVC, legacy.state.value.preferences.preferredCodec)
            assertEquals(0, legacy.state.value.preferences.preferredBitrateMbps)

            // 非法编码与非法码率档位：安全回退默认值。
            rewritePreferences(dir, box) { prefs ->
                prefs.also {
                    it["preferredCodec"] = JsonPrimitive("VP9")
                    it["preferredBitrateMbps"] = JsonPrimitive(7)
                }
            }
            val invalid = DeviceIdentityStore(dir, box, provider)
            invalid.load()
            assertEquals(VideoCodec.HEVC, invalid.state.value.preferences.preferredCodec)
            assertEquals(0, invalid.state.value.preferences.preferredBitrateMbps)

            // 合法值可正常从 JSON 读取（覆盖旧版本升级后保留用户选择）。
            rewritePreferences(dir, box) { prefs ->
                prefs.also {
                    it["preferredCodec"] = JsonPrimitive("H264")
                    it["preferredBitrateMbps"] = JsonPrimitive(8)
                }
            }
            val valid = DeviceIdentityStore(dir, box, provider)
            valid.load()
            assertEquals(VideoCodec.H264, valid.state.value.preferences.preferredCodec)
            assertEquals(8, valid.state.value.preferences.preferredBitrateMbps)
        }
    }
}
