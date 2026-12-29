package com.wwmm.remote

import com.wwmm.remote.core.CallEnded
import com.wwmm.remote.core.RemoteProtocol
import com.wwmm.remote.core.SessionPhase
import com.wwmm.remote.core.UserPreferences
import com.wwmm.remote.core.isTakeoverStopReason
import com.wwmm.remote.ui.dialogs.sanitizeTakeoverDisplayName
import com.wwmm.remote.ui.input.resolveScrollDelta
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class NaturalScrollAndTakeoverTest {
    @Test
    fun naturalScrollFollowsFingerOnBothAxes() {
        assertTrue(UserPreferences().naturalScroll)
        // 手势入口先取反，开启自然滚动后应还原手指向上、向左的负增量。
        val fingerY = -12
        assertEquals(0 to fingerY, resolveScrollDelta(0, -fingerY, true))
        assertEquals(0 to 12, resolveScrollDelta(0, -fingerY, false))
        assertEquals(-9 to 0, resolveScrollDelta(9, 0, true))
        assertEquals(9 to 0, resolveScrollDelta(9, 0, false))
        assertEquals(4 to 7, resolveScrollDelta(-4, -7, true))
        assertEquals(-4 to -7, resolveScrollDelta(-4, -7, false))
    }

    @Test
    fun busyReplyPreservesOccupancyEvenWithoutValidName() {
        fun parse(bytes: ByteArray) = RemoteProtocol.parseHostReply(bytes, internet = false, interactive = true)
        assertEquals(RemoteProtocol.HostReply.Busy(""), parse("busy:".toByteArray()))
        assertEquals(RemoteProtocol.HostReply.Busy("MacBook Pro"), parse("busy:MacBook Pro".toByteArray()))
        assertEquals(RemoteProtocol.HostReply.Busy("电脑"), parse("busy: 电脑 ".toByteArray()))
        assertEquals(RemoteProtocol.HostReply.Busy(""), parse("busy:".toByteArray() + 0xff.toByte()))
        assertArrayEquals("takeover/req".toByteArray(Charsets.US_ASCII), RemoteProtocol.buildTakeoverRequest())
    }

    @Test
    fun busyAndPreemptedHaveDistinctHolderSemantics() {
        val event = CallEnded("sid", "busy", "holder")
        val phase = SessionPhase.BusyConfirm("电脑", event.holder)
        assertEquals("sid", event.sid)
        assertEquals("busy", event.message)
        assertEquals("电脑", phase.deviceName)
        assertEquals("holder", phase.holderName)
        assertEquals("", CallEnded("sid", "preempted").holder)
    }

    @Test
    fun keepsDeviceNamesWithPunctuationAndSpaces() {
        for (name in listOf(
            "MacBook-Pro.local", "J.Smith Mac", "工作室: Mac", "Studio: 1",
            "MacBook Pro", "客厅电脑", "小明的 MacBook", "工作室：电脑", "Lab.Mac.local"
        )) {
            assertEquals(name, name, sanitizeTakeoverDisplayName(name, "远程设备"))
        }
    }

    @Test
    fun hidesAddressesAndUsesAnonymousHolderForMissingNames() {
        for (raw in listOf(
            "", " \t\n", "192.168.1.10", "10.0.0.5:8443", "192。168。1。10",
            "fe80::1", "2001:db8::1", "::1", "[fe80::1]", "[fe80::1]:8443",
            "2001:db8:0:1:2:3:4:feed", "fe80::abcd%en0", "relay.example.com:443",
            "mac-mini.local:9000", "my-host:1234", "[host]:8080", "example.com:8443",
            "relay.example.com", "example.com", "https://example.com/path", "电脑 10.0.0.1"
        )) {
            assertEquals(raw, "远程设备", sanitizeTakeoverDisplayName(raw, "远程设备"))
            assertEquals(raw, "", sanitizeTakeoverDisplayName(raw, ""))
        }
    }

    @Test
    fun recognizesNamedAndAnonymousTakeoverStopsOnly() {
        assertTrue(isTakeoverStopReason("当前连接已被「客厅电脑」强制接管并断开。"))
        assertTrue(isTakeoverStopReason("当前连接已被其他设备强制接管并断开。"))
        assertFalse(isTakeoverStopReason("当前连接已被关闭。"))
        assertFalse(isTakeoverStopReason("对方已结束本次桌面会话。"))
    }
}
