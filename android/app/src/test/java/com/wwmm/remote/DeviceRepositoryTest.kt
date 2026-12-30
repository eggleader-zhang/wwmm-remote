package com.wwmm.remote

import com.wwmm.remote.core.AccountDevice
import com.wwmm.remote.core.DesktopAccess
import com.wwmm.remote.core.DesktopOs
import com.wwmm.remote.core.DeviceRepository
import com.wwmm.remote.core.LanDevice
import com.wwmm.remote.core.PairedPeer
import com.wwmm.remote.core.toHexLower
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 公钥融合去重仓库测试：32B 公钥去重、本机过滤、双通道合并、排序与未登录局域网场景。
 */
class DeviceRepositoryTest {

    private fun key(seed: Int): ByteArray = ByteArray(32) { (seed + it).toByte() }

    private fun lan(
        pk: ByteArray,
        name: String,
        lastSeen: Long = 1_000L,
        address: String = "192.168.1.10",
        paired: Boolean = true
    ): LanDevice = LanDevice(
        publicKey = pk,
        name = name,
        os = "macOS",
        address = address,
        port = 53535,
        desktop = if (paired) DesktopAccess.CONTROL else DesktopAccess.UNSPECIFIED,
        extendedDesktop = true,
        richMedia = true,
        adaptiveVideo = true,
        macKeyboard = true,
        cursorVisibility = true,
        rttProbe = true,
        frameRateControl = true,
        codecNegotiation = true,
        cursorShape = true,
        capsLockState = true,
        initialMediaPrefs = true,
        stopReason = true,
        lastSeen = lastSeen
    )

    private fun account(
        id: String,
        pk: ByteArray,
        name: String,
        online: Boolean,
        lastSeen: Long = 1_000L,
        self: Boolean = false,
        accessMode: String = "direct",
        os: Int = DesktopOs.MACOS
    ): AccountDevice = AccountDevice(
        id = id,
        publicKey = pk,
        name = name,
        os = os,
        online = online,
        receiving = true,
        requirePassword = accessMode != "direct",
        accessMode = accessMode,
        lastSeen = lastSeen,
        self = self
    )

    @Test
    fun deduplicatesSamePublicKeyAcrossLanAccountAndPairedMap() {
        val pk = key(1)
        val hex = pk.toHexLower()
        val merged = DeviceRepository.merge(
            lanDevices = listOf(lan(pk, "Office Mac"), lan(pk, "Office Mac Duplicate")),
            pairedPeers = mapOf(hex to PairedPeer("Office Mac", "192.168.1.10", 53535)),
            accountDevices = listOf(account("000000000001", pk, "office-mac", online = true)),
            selfPublicKeyHex = key(99).toHexLower()
        )
        assertEquals(1, merged.size)
        val device = merged.single()
        assertEquals(hex, device.publicKeyHex)
        assertTrue(device.publicKey.contentEquals(pk))
        assertTrue(device.lanPaired)
        assertTrue(device.isDualChannel)
        assertTrue(device.canConnect)
        assertEquals("Office Mac", device.name)
        assertEquals("macOS", device.os)
        assertEquals("direct", device.accessMode)
        assertTrue(device.lanDevice != null)
        assertTrue(device.accountDevice != null)
    }

    @Test
    fun filtersSelfDeviceByKeyAndSelfFlag() {
        val selfKey = key(5)
        val otherKey = key(6)
        val merged = DeviceRepository.merge(
            lanDevices = listOf(lan(selfKey, "Android Self"), lan(otherKey, "Other PC")),
            pairedPeers = mapOf(
                selfKey.toHexLower() to PairedPeer("Android Self"),
                otherKey.toHexLower() to PairedPeer("Other PC")
            ),
            accountDevices = listOf(
                account("000000000002", selfKey, "self-account", online = true, self = true),
                account("000000000003", key(7), "flagged-self", online = true, self = true),
                account("000000000004", key(8), "local-id-but-key-mismatch", online = true)
            ),
            selfPublicKey = selfKey
        )
        val keys = merged.map { it.publicKeyHex }
        assertFalse(keys.contains(selfKey.toHexLower()))
        assertFalse(keys.contains(key(7).toHexLower()))
        // 通过 selfPublicKey 参数过滤本机，同时 self 标记记录也会被剔除。
        assertTrue(keys.contains(otherKey.toHexLower()))
    }

    @Test
    fun selfAccountDeviceWithSelfFlagIsExcludedEvenIfKeyDiffers() {
        val selfKey = key(10)
        val merged = DeviceRepository.merge(
            accountDevices = listOf(
                account("000000000010", key(11), "another", online = true, self = true),
                account("000000000011", key(12), "remote", online = true, self = false)
            ),
            selfPublicKeyHex = selfKey.toHexLower()
        )
        assertEquals(1, merged.size)
        assertEquals(key(12).toHexLower(), merged.single().publicKeyHex)
    }

    @Test
    fun sortsDualThenLanPairedThenAccountThenPendingThenOffline() {
        val dualKey = key(20)
        val lanPairedKey = key(21)
        val accountKey = key(22)
        val pendingKey = key(23)
        val offlineKey = key(24)

        val merged = DeviceRepository.merge(
            lanDevices = listOf(
                lan(dualKey, "A Dual"),
                lan(lanPairedKey, "B LanPaired"),
                lan(pendingKey, "D Pending", paired = false)
            ),
            pairedPeers = mapOf(
                dualKey.toHexLower() to PairedPeer("A Dual"),
                lanPairedKey.toHexLower() to PairedPeer("B LanPaired"),
                offlineKey.toHexLower() to PairedPeer("E Offline")
            ),
            accountDevices = listOf(
                account("000000000020", dualKey, "A Dual", online = true),
                account("000000000022", accountKey, "C Account", online = true),
                account("000000000024", offlineKey, "E Offline", online = false)
            ),
            selfPublicKeyHex = key(0).toHexLower()
        )
        assertEquals(
            listOf(
                dualKey.toHexLower(),
                lanPairedKey.toHexLower(),
                accountKey.toHexLower(),
                pendingKey.toHexLower(),
                offlineKey.toHexLower()
            ),
            merged.map { it.publicKeyHex }
        )
        assertTrue(merged[0].isDualChannel)
        assertTrue(merged[1].lanPaired && !merged[1].isDualChannel)
        assertTrue(merged[2].accountOnline && merged[2].lanDevice == null)
        assertTrue(merged[3].needsLanPairing)
        assertFalse(merged[3].canConnect)
        assertFalse(merged[4].canConnect)
        assertTrue(merged[4].lanPaired)
    }

    @Test
    fun samePriorityUsesNameThenLastSeenThenKeyStably() {
        val k1 = key(30)
        val k2 = key(31)
        val k3 = key(32)
        val merged = DeviceRepository.merge(
            lanDevices = listOf(
                lan(k1, "beta", lastSeen = 100L, paired = false),
                lan(k2, "Alpha", lastSeen = 100L, paired = false),
                lan(k3, "Alpha", lastSeen = 300L, paired = false)
            ),
            selfPublicKeyHex = key(0).toHexLower()
        )
        // 先按名称不区分大小写；同名按 lastSeen 降序。
        assertEquals(listOf(k3.toHexLower(), k2.toHexLower(), k1.toHexLower()), merged.map { it.publicKeyHex })
    }

    @Test
    fun worksWithLanOnlyWhenNotLoggedIn() {
        val pk = key(40)
        val merged = DeviceRepository.merge(
            lanDevices = listOf(lan(pk, "Home PC", paired = false)),
            pairedPeers = emptyMap(),
            accountDevices = emptyList(),
            selfPublicKeyHex = key(0).toHexLower()
        )
        assertEquals(1, merged.size)
        val device = merged.single()
        assertNull(device.accountDevice)
        assertFalse(device.lanPaired)
        assertFalse(device.isDualChannel)
        assertTrue(device.needsLanPairing)
        assertTrue(device.lanOnline)
        assertEquals("Home PC", device.name)
    }

    @Test
    fun lanPairedWithoutAccountCanConnect() {
        val pk = key(50)
        val merged = DeviceRepository.merge(
            lanDevices = listOf(lan(pk, "Studio Mac", paired = true)),
            pairedPeers = mapOf(pk.toHexLower() to PairedPeer("Studio Mac")),
            accountDevices = emptyList(),
            selfPublicKeyHex = key(0).toHexLower()
        )
        val device = merged.single()
        assertTrue(device.lanPaired)
        assertTrue(device.canConnect)
        assertFalse(device.isDualChannel)
    }

    @Test
    fun invalidOrShortKeysAreIgnored() {
        val short = ByteArray(31) { 1 }
        val merged = DeviceRepository.merge(
            lanDevices = listOf(
                LanDevice(short, "Bad", "macOS", "192.168.1.2", 1234)
            ),
            accountDevices = listOf(account("000000000099", short, "Bad Account", online = true)),
            selfPublicKeyHex = null
        )
        assertTrue(merged.isEmpty())
    }

    @Test
    fun filtersAndroidControllerOnlyAccountDevicesFromMergedList() {
        val androidKey = key(60)
        val iosKey = key(62)
        val macKey = key(61)
        val merged = DeviceRepository.merge(
            accountDevices = listOf(
                account(
                    "000000000060",
                    androidKey,
                    "Android Phone",
                    online = true,
                    os = DesktopOs.ANDROID
                ),
                account(
                    "000000000062",
                    iosKey,
                    "iPhone Duo",
                    online = true,
                    os = DesktopOs.IOS
                ),
                account(
                    "000000000061",
                    macKey,
                    "Office Mac",
                    online = true,
                    os = DesktopOs.MACOS
                )
            ),
            selfPublicKeyHex = key(0).toHexLower()
        )
        // Android 与 iOS 仅做主控端，不应出现在首页可控设备列表中。
        assertEquals(1, merged.size)
        assertEquals(macKey.toHexLower(), merged.single().publicKeyHex)
        assertFalse(merged.any { it.os == DesktopOs.name(DesktopOs.ANDROID) })
        assertFalse(merged.any { it.os == DesktopOs.name(DesktopOs.IOS) })
    }
}
