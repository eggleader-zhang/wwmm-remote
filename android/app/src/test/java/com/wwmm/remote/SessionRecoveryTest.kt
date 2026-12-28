package com.wwmm.remote

import com.wwmm.remote.core.AccountDevice
import com.wwmm.remote.core.AccountProfile
import com.wwmm.remote.core.ConnectionRouteKind
import com.wwmm.remote.core.DeviceRepository
import com.wwmm.remote.core.IdentityState
import com.wwmm.remote.core.LanDevice
import com.wwmm.remote.core.PairedPeer
import com.wwmm.remote.core.SessionPhase
import com.wwmm.remote.core.SessionRecovery
import com.wwmm.remote.core.recoveryTarget
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class SessionRecoveryTest {
    private val p2p = ConnectionRouteKind.INTERNET_P2P
    private val lan = ConnectionRouteKind.LAN_DIRECT

    @Test
    fun onlyPreviouslyEstablishedTransportCanRetryAndBudgetIsBounded() {
        val recovery = SessionRecovery()
        assertNull(recovery.nextDelay(SessionPhase.Connecting, p2p, true, 0))
        assertNull(recovery.nextDelay(SessionPhase.Viewing, p2p, false, 0))
        assertEquals(750L, recovery.nextDelay(SessionPhase.Viewing, p2p, true, 0))
        assertTrue(recovery.forceRelay)
        assertNull(recovery.nextDelay(SessionPhase.WaitingApproval, p2p, true, 0))
        assertNull(recovery.nextDelay(SessionPhase.PasswordRequired("fixed_password"), p2p, true, 0))
        assertEquals(1750L, recovery.nextDelay(SessionPhase.Connecting, lan, true, 0))
        assertTrue(recovery.forceRelay)
        assertEquals(3500L, recovery.nextDelay(SessionPhase.Viewing, lan, true, 1_000_000L))
        assertFalse(recovery.forceRelay)
        assertNull(recovery.nextDelay(SessionPhase.Viewing, lan, true, 1000))
        assertEquals(750L, recovery.nextDelay(SessionPhase.Viewing, lan, true, 30_000_000_000L))
    }

    @Test
    fun targetRefreshUsesNewLanAddressAndHonorsRemovalAndIdentityChanges() {
        val key = ByteArray(32) { 3 }
        val peer = LanDevice(key, "电脑", "Windows", "192.168.2.10", 39101)
        val identity = IdentityState(pairedPeers = mapOf(peer.publicKeyHex to PairedPeer("电脑")))
        val original = DeviceRepository.merge(listOf(peer), identity.pairedPeers).single()
        val changed = peer.copy(address = "192.168.2.28", port = 39108)
        val refreshed = DeviceRepository.merge(listOf(changed), identity.pairedPeers)
        assertEquals(changed, original.recoveryTarget(refreshed, identity, false, null, false)?.lanDevice)
        assertNull(original.recoveryTarget(refreshed, IdentityState(), false, null, false))
        assertNull(original.recoveryTarget(emptyList(), identity, false, null, false))
        val replacement = DeviceRepository.merge(listOf(peer.copy(publicKey = ByteArray(32) { 9 })))
        assertNull(original.recoveryTarget(replacement, identity, false, null, true))
    }

    @Test
    fun accountRecoveryNeedsSameUserSameDeviceAndOnlineSignaling() {
        val peer = AccountDevice("000000000043", ByteArray(32) { 5 }, "电脑", 1, true, true, false, "direct", 1, false)
        val identity = IdentityState(account = AccountProfile("hub", "user", "", "", "000000000042",
            "a", 1, "r", 1))
        val original = DeviceRepository.merge(accountDevices = listOf(peer)).single()
        fun target(device: AccountDevice = peer, online: Boolean = true, user: String = "user") =
            original.recoveryTarget(DeviceRepository.merge(accountDevices = listOf(device)), identity, online, user, false)
        assertEquals(peer, target()?.accountDevice)
        assertNull(target(online = false))
        assertNull(target(user = "other"))
        assertNull(target(peer.copy(id = "000000000044")))
        assertNull(target(peer.copy(receiving = false)))
        assertNull(target(peer.copy(online = false)))
    }
}
