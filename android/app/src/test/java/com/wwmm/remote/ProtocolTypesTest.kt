package com.wwmm.remote

import com.wwmm.remote.core.ANDROID_AGENT_PLATFORM
import com.wwmm.remote.core.DesktopOs
import com.wwmm.remote.core.ProtocolConstants
import com.wwmm.remote.core.VideoQuality
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 纯 JVM 单元测试：校验三端版本号解析/换算、协议常量及密钥长度定义。
 */
class ProtocolTypesTest {

    @Test
    fun buildConfigVersionMatchesDesktopCmakeVersion() {
        assertEquals(BuildConfig.VERSION_NAME, BuildConfig.WWMM_VERSION_NAME)
        assertEquals(BuildConfig.VERSION_CODE, BuildConfig.WWMM_VERSION_CODE)
        assertTrue(
            "versionName 必须为 X.Y.Z 格式，实际为 ${BuildConfig.VERSION_NAME}",
            Regex("""\d+\.\d+\.\d+""").matches(BuildConfig.VERSION_NAME)
        )

        val parsed = ProtocolConstants.parseVersionName(BuildConfig.VERSION_NAME)
        assertNotNull(parsed)
        val (major, minor, patch) = parsed!!
        assertEquals(major * 10000 + minor * 100 + patch, BuildConfig.VERSION_CODE)
        assertEquals(
            ProtocolConstants.versionCodeFor(major, minor, patch),
            BuildConfig.VERSION_CODE
        )
        assertEquals(
            ProtocolConstants.versionNameFor(major, minor, patch),
            BuildConfig.VERSION_NAME
        )
    }

    @Test
    fun versionCodeConversionRuleMatchesRequirement() {
        assertEquals(30000, ProtocolConstants.versionCodeFor(3, 0, 0))
        assertEquals(10203, ProtocolConstants.versionCodeFor(1, 2, 3))
        assertEquals(123456, ProtocolConstants.versionCodeFor(12, 34, 56))
        assertEquals(Triple(3, 0, 0), ProtocolConstants.parseVersionName("3.0.0"))
        assertEquals(Triple(12, 34, 56), ProtocolConstants.parseVersionName("12.34.56"))
        assertNull(ProtocolConstants.parseVersionName("3.0"))
        assertNull(ProtocolConstants.parseVersionName("3.0.0.1"))
        assertNull(ProtocolConstants.parseVersionName("-1.0.0"))
        assertNull(ProtocolConstants.parseVersionName("a.b.c"))
    }

    @Test
    fun protocolConstantsMatchDesktopReference() {
        assertEquals("EXPORTER-WWMM-desktop-v3-SRTP", ProtocolConstants.EXPORTER_DESKTOP_SRTP)
        assertEquals("EXPORTER-WWMM-system-audio-v1", ProtocolConstants.EXPORTER_SYSTEM_AUDIO)
        assertEquals("EXPORTER-WWMM-pairing-v2", ProtocolConstants.EXPORTER_PAIRING_V2)
        assertEquals("WWMM Remote LAN pairing v2", ProtocolConstants.PAIRING_CONTEXT)
        assertEquals("pairing-client", ProtocolConstants.PAIRING_CLIENT_ID)
        assertEquals("WWMM Remote WAN pairing v1", ProtocolConstants.WAN_PAIRING_CONTEXT_PREFIX)
        assertEquals("WWMM pair proof v2", ProtocolConstants.PAIRING_PROOF_PREFIX)
        assertEquals("wan/1", ProtocolConstants.WAN_BINDING_PREFIX)
        assertEquals(0x57564D33, ProtocolConstants.VIDEO_SSRC)
        assertEquals(0x57565233, ProtocolConstants.VIEWER_SSRC)
        assertEquals(0x57415531, ProtocolConstants.AUDIO_SSRC)
    }

    @Test
    fun keyMaterialLengthsMatchDesktopReference() {
        assertEquals(30, ProtocolConstants.SRTP_KEY_BYTES)
        assertEquals(30, ProtocolConstants.SYSTEM_AUDIO_KEY_BYTES)
        assertEquals(60, ProtocolConstants.DESKTOP_SRTP_MATERIAL_BYTES)
        assertEquals(ProtocolConstants.SRTP_KEY_BYTES * 2, ProtocolConstants.DESKTOP_SRTP_MATERIAL_BYTES)
        assertEquals(32, ProtocolConstants.ED25519_SEED_BYTES)
        assertEquals(32, ProtocolConstants.ED25519_PUBLIC_KEY_BYTES)
        assertEquals(64, ProtocolConstants.ED25519_PRIVATE_KEY_BYTES)
        assertEquals(64, ProtocolConstants.ED25519_SIGNATURE_BYTES)
        assertEquals(32, ProtocolConstants.PAIRING_SERVER_KEY_BYTES)
        assertEquals(32, ProtocolConstants.PAIRING_BINDING_BYTES)
        assertEquals(32, ProtocolConstants.WAN_BINDING_BYTES)
        assertEquals(8, ProtocolConstants.PAIRING_CODE_LENGTH)
        assertEquals(48000, ProtocolConstants.OPUS_SAMPLE_RATE)
        assertEquals(2, ProtocolConstants.OPUS_CHANNELS)
        assertEquals(480, ProtocolConstants.OPUS_FRAME_SAMPLES)
    }

    @Test
    fun pairingCodeValidationMatchesDesktopValidPairCode() {
        assertTrue(ProtocolConstants.isValidPairCode("01234567"))
        assertTrue(ProtocolConstants.isValidPairCode("99999999"))
        assertFalse(ProtocolConstants.isValidPairCode("0123456"))
        assertFalse(ProtocolConstants.isValidPairCode("012345678"))
        assertFalse(ProtocolConstants.isValidPairCode("0123456a"))
        assertFalse(ProtocolConstants.isValidPairCode(" 1234567"))
    }

    @Test
    fun androidUsesIndependentPlatformNumberAndDesktopOsMapping() {
        assertEquals(3, DesktopOs.ANDROID)
        assertEquals(4, DesktopOs.IOS)
        assertEquals(3, ANDROID_AGENT_PLATFORM)
        assertEquals("Android", DesktopOs.name(DesktopOs.ANDROID))
        assertEquals(DesktopOs.ANDROID, DesktopOs.fromName("Android"))
        assertEquals("iOS", DesktopOs.name(DesktopOs.IOS))
        assertEquals(DesktopOs.IOS, DesktopOs.fromName("iOS"))
        assertTrue(DesktopOs.isControllerOnly(DesktopOs.ANDROID))
        assertTrue(DesktopOs.isControllerOnly(DesktopOs.IOS))
        assertFalse(DesktopOs.isControllerOnly(DesktopOs.MACOS))
        assertFalse(DesktopOs.isControllerOnly(DesktopOs.WINDOWS))
        assertEquals("macOS", DesktopOs.name(DesktopOs.MACOS))
        assertEquals(DesktopOs.MACOS, DesktopOs.fromName("macOS"))
        assertEquals("Windows", DesktopOs.name(DesktopOs.WINDOWS))
        assertEquals(DesktopOs.WINDOWS, DesktopOs.fromName("Windows"))
        assertEquals("", DesktopOs.name(0))
        assertEquals(0, DesktopOs.fromName("Unknown"))
        assertEquals("720P", VideoQuality.HD.label)
        assertEquals("1080P", VideoQuality.FULL_HD.label)
        assertEquals("2K", VideoQuality.QHD.label)
        assertEquals("4K", VideoQuality.UHD.label)
    }
}
