package com.wwmm.remote

import com.wwmm.remote.core.AccountDevice
import com.wwmm.remote.core.AccountProfile
import com.wwmm.remote.core.ApiResult
import com.wwmm.remote.core.CallEnded
import com.wwmm.remote.core.DeviceIdentityStore
import com.wwmm.remote.core.DeviceRepository
import com.wwmm.remote.core.NetworkBridge
import com.wwmm.remote.core.PairedPeer
import com.wwmm.remote.core.RemoteSessionController
import com.wwmm.remote.core.SessionPhase
import com.wwmm.remote.core.readU32Be
import kotlinx.coroutines.async
import kotlinx.coroutines.channels.Channel
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.runBlocking
import kotlinx.coroutines.withTimeout
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.jsonObject
import kotlinx.serialization.json.jsonPrimitive
import kotlinx.serialization.json.put
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.ByteArrayInputStream
import java.io.ByteArrayOutputStream
import java.io.DataOutputStream
import java.io.IOException
import java.io.PipedInputStream
import java.io.PipedOutputStream

/** 用内存管道模拟 Go 子进程，走实际的消息分发、超时等待和登录状态提交路径。 */
class NetworkBridgeTest {
    @get:Rule val temp = TemporaryFolder()
    private val account = AccountProfile(
        hub = "test", userId = "u", email = "a@example.invalid", nickname = "测试",
        deviceId = "000000000042", accessToken = "a1", refreshToken = "r1",
        accessExpires = 1_900_000_000L, refreshExpires = 1_900_100_000L, relayOnly = true
    )

    private class Helper : Process() {
        @Volatile var failNextWrite = false
        private val input = PipedInputStream(8192)
        private val events = DataOutputStream(PipedOutputStream(input))
        private val commands = Channel<JsonObject>(Channel.UNLIMITED)
        private val output = object : ByteArrayOutputStream() {
            override fun flush() {
                val bytes = toByteArray()
                reset()
                if (failNextWrite) {
                    failNextWrite = false
                    throw IOException("模拟管道写入失败")
                }
                check(bytes.readU32Be(0) == bytes.size - 4L && bytes[4].toInt() == 0)
                val obj = Json.parseToJsonElement(bytes.copyOfRange(5, bytes.size).decodeToString())
                commands.trySend(obj.jsonObject).getOrThrow()
            }
        }

        suspend fun command(op: String): JsonObject {
            val cmd = withTimeout(5_000) { commands.receive() }
            assertEquals(op, cmd.getValue("Op").jsonPrimitive.content)
            return cmd
        }

        suspend fun expectRoute(op: String, relayOnly: Boolean): JsonObject {
            val cmd = command(op)
            assertEquals(relayOnly.toString(), cmd.getValue("Relay").jsonPrimitive.content)
            return cmd
        }

        fun emit(json: String) {
            val bytes = json.toByteArray()
            events.writeInt(bytes.size + 1)
            events.writeByte(0)
            events.write(bytes)
            events.flush()
        }

        suspend fun answerRefresh(fields: String) {
            val request = command("account.refresh")
            val response = buildJsonObject {
                put("Op", "response")
                put("ReqID", request.getValue("ReqID"))
                Json.parseToJsonElement(fields).jsonObject.forEach { (key, value) -> put(key, value) }
            }
            emit(response.toString())
        }

        override fun getInputStream() = input
        override fun getOutputStream() = output
        override fun getErrorStream() = ByteArrayInputStream(byteArrayOf())
        override fun waitFor() = 0
        override fun exitValue(): Int = throw IllegalThreadStateException()
        override fun destroy() = events.close()
    }

    private suspend fun store() = DeviceIdentityStore(
        temp.newFolder(), RemoteRouteStateTest.MemoryCryptoBox(), RemoteRouteStateTest.FakeIdentityKeyProvider()
    ).apply { updateAccount(account) }

    @Test
    fun helperReceivesDeviceSdkLevelNotReleaseName() {
        val binary = temp.newFile("libwwmm_network.so")
        for (sdk in listOf(26, 29, 30, 37)) {
            val command = NetworkBridge.helperCommand(binary, sdk)
            assertEquals(listOf(binary.absolutePath), command.command())
            assertEquals(sdk.toString(), command.environment()["WWMM_ANDROID_SDK_INT"])
        }
    }

    @Test
    fun switchingBothDirectionsUpdatesHelperAndNextCall() = runBlocking {
        val store = store()
        val helper = Helper()
        val bridge = NetworkBridge(store) { helper }
        try {
            bridge.start()
            helper.expectRoute("start", true)
            helper.emit("""{"Op":"online","ID":"000000000042","Hub":"test"}""")
            helper.expectRoute("settings", true)
            for (onlyRelay in listOf(false, true, false)) {
                assertTrue(bridge.setRelayOnly(onlyRelay))
                assertEquals(onlyRelay, store.snapshot().account?.relayOnly)
                val settings = helper.expectRoute("settings", onlyRelay)
                assertEquals("false", settings.getValue("Receive").jsonPrimitive.content)
                assertFalse(bridge.setRelayOnly(onlyRelay))
                val sid = bridge.dial("000000000043", ByteArray(32), control = !onlyRelay)
                assertNotNull(sid)
                val dial = helper.expectRoute("dial", onlyRelay)
                assertEquals(sid, dial.getValue("SID").jsonPrimitive.content)
                assertEquals(if (onlyRelay) "view" else "control", dial.getValue("Kind").jsonPrimitive.content)
            }
        } finally {
            bridge.close()
        }
    }

    @Test
    fun rejectedCallEndsImmediatelyWithoutTimeoutOrRetry() = runBlocking {
        val store = store()
        val helper = Helper()
        val bridge = NetworkBridge(store) { helper }
        val peer = AccountDevice("000000000043", ByteArray(32) { 6 }, "电脑", 1, true, true, false, "direct", 1, false)
        val devices = MutableStateFlow(DeviceRepository.merge(accountDevices = listOf(peer)))
        val controller = RemoteSessionController(store, bridge, devices)
        try {
            bridge.start()
            helper.expectRoute("start", true)
            helper.emit("""{"Op":"online","ID":"000000000042","Hub":"test"}""")
            helper.expectRoute("settings", true)
            controller.connect(devices.value.single())
            val dial = helper.command("dial")
            // 让 ended 先于 connected 到达，不能被错误覆盖为可重试的握手超时。
            helper.emit("""{"Op":"ended","SID":${dial["SID"]},"Message":"revoked"}""")
            val end = withTimeout(3000) {
                controller.uiState.first { it.phase is SessionPhase.Interrupted }.phase as SessionPhase.Interrupted
            }
            assertFalse(end.canRetry)
            assertTrue(end.reason.contains("撤销"))
            assertEquals(dial["SID"], helper.command("stop")["SID"])
        } finally {
            controller.close()
            bridge.close()
        }
    }

    @Test
    fun busyBeforeHandshakeRequiresExplicitTakeoverAndPreemptionStopsRetry() = runBlocking {
        val store = store()
        val helper = Helper()
        val bridge = NetworkBridge(store) { helper }
        val peer = AccountDevice("000000000043", ByteArray(32) { 6 }, "电脑", 1, true, true, false, "direct", 1, false)
        val devices = MutableStateFlow(DeviceRepository.merge(accountDevices = listOf(peer)))
        val controller = RemoteSessionController(store, bridge, devices)
        try {
            bridge.start()
            helper.expectRoute("start", true)
            helper.emit("""{"Op":"online","ID":"000000000042","Hub":"test"}""")
            helper.expectRoute("settings", true)
            controller.connect(devices.value.single(), viewOnly = true)
            val dial = helper.command("dial")
            assertFalse(dial.containsKey("Force"))
            helper.emit("""{"Op":"ended","SID":${dial["SID"]},"Message":"busy","Holder":"客厅电脑"}""")
            val busy = withTimeout(3000) {
                controller.uiState.first { it.phase is SessionPhase.BusyConfirm }.phase
            }
            assertEquals(SessionPhase.BusyConfirm("电脑", "客厅电脑"), busy)
            assertEquals(dial["SID"], helper.command("stop")["SID"])
            controller.confirmForceConnect()
            val forced = helper.command("dial")
            assertEquals("true", forced.getValue("Force").jsonPrimitive.content)
            assertEquals("view", forced.getValue("Kind").jsonPrimitive.content)
            helper.emit("""{"Op":"ended","SID":${forced["SID"]},"Message":"preempted"}""")
            val end = withTimeout(3000) {
                controller.uiState.first { it.phase is SessionPhase.Interrupted }.phase as SessionPhase.Interrupted
            }
            assertFalse(end.canRetry)
            assertTrue(end.reason.contains("强制接管"))
            assertEquals(forced["SID"], helper.command("stop")["SID"])

            // 后续普通连接不继承接管权限；匿名占用也必须等待确认，取消后回到空闲态。
            controller.connect(devices.value.single())
            val next = helper.command("dial")
            assertFalse(next.containsKey("Force"))
            helper.emit("""{"Op":"ended","SID":${next["SID"]},"Message":"busy"}""")
            val anonymous = withTimeout(3000) {
                controller.uiState.first { it.phase is SessionPhase.BusyConfirm }.phase
            }
            assertEquals(SessionPhase.BusyConfirm("电脑", ""), anonymous)
            controller.cancelBusyConfirm()
            assertEquals(SessionPhase.Idle, controller.uiState.value.phase)
            assertEquals(next["SID"], helper.command("stop")["SID"])
        } finally {
            controller.close()
            bridge.close()
        }
    }

    @Test
    fun recoveryRelayDoesNotChangePreferencesAndDeadHelperWakesWaiters() = runBlocking {
        val store = store()
        store.updateAccount(account.copy(relayOnly = false))
        val first = Helper()
        val second = Helper()
        val helpers = ArrayDeque(listOf(first, second))
        val bridge = NetworkBridge(store) { helpers.removeFirst() }
        try {
            bridge.start()
            first.expectRoute("start", false)
            first.emit("""{"Op":"online","ID":"000000000042","Hub":"test"}""")
            first.expectRoute("settings", false)
            val sid = requireNotNull(bridge.dial("000000000043", ByteArray(32), control = false, forceRelay = true))
            first.expectRoute("dial", true)
            assertEquals(false, store.snapshot().account?.relayOnly)
            first.destroy()
            assertEquals(CallEnded(sid, "transport"), withTimeout(3000) { bridge.eventsFor(sid).first() })
            bridge.restoreSignaling()
            second.expectRoute("start", false)
            second.emit("""{"Op":"online","ID":"000000000042","Hub":"test"}""")
            second.expectRoute("settings", false)
            assertNotNull(bridge.dial("000000000043", ByteArray(32), control = true))
            second.expectRoute("dial", false)
            Unit
        } finally {
            bridge.close()
        }
    }

    @Test
    fun dialRetriesInterruptedSettingsBeforeSendingInvite() = runBlocking {
        val store = store()
        val helper = Helper()
        val bridge = NetworkBridge(store) { helper }
        try {
            bridge.start()
            helper.expectRoute("start", true)
            helper.emit("""{"Op":"online","ID":"000000000042","Hub":"test"}""")
            helper.expectRoute("settings", true)
            helper.failNextWrite = true
            assertTrue(bridge.setRelayOnly(false))
            assertFalse(helper.failNextWrite)
            assertNotNull(bridge.dial("000000000043", ByteArray(32), control = true))
            helper.expectRoute("settings", false)
            helper.expectRoute("dial", false)
            Unit
        } finally {
            bridge.close()
        }
    }

    @Test
    fun dialUsesLatestOfflinePreferenceAndRejectsLoggedOutCalls() = runBlocking {
        val store = store()
        val helper = Helper()
        val bridge = NetworkBridge(store) { helper }
        try {
            assertTrue(bridge.setRelayOnly(false))
            assertNotNull(bridge.dial("000000000043", ByteArray(32), control = true))
            helper.expectRoute("settings", false)
            helper.expectRoute("dial", false)
            store.clearAccount()
            assertFalse(bridge.setRelayOnly(true))
            assertNull(bridge.dial("000000000043", ByteArray(32), control = true))
        } finally {
            bridge.close()
        }
    }

    @Test
    fun revokedRefreshCanReceiveItsOwnResponseAndRotateTokens() = runBlocking {
        val store = store()
        val helper = Helper()
        val bridge = NetworkBridge(store) { helper }
        try {
            bridge.start()
            helper.command("start")
            helper.emit("""{"Op":"error","Message":"revoked"}""")
            helper.answerRefresh(
                """{"OK":true,"Data":{"hub":"test","device":{"id":"000000000042"},"access_token":"a2","refresh_token":"r2"}}"""
            )
            assertEquals("a2", helper.command("token.update")["AccessToken"]?.jsonPrimitive?.content)
            assertEquals("r2", store.snapshot().account?.refreshToken)
            assertEquals(true, store.snapshot().account?.relayOnly)
        } finally {
            bridge.close()
        }
    }

    @Test
    fun transientFailurePreservesSessionAndRevokedTokenClearsIt() = runBlocking {
        val store = store()
        val helper = Helper()
        val bridge = NetworkBridge(store) { helper }
        try {
            val offline = async { bridge.refresh("r1") }
            helper.answerRefresh("""{"Code":"network_error"}""")
            assertEquals("network_error", (offline.await() as ApiResult.Failure).code)
            assertEquals(account, store.snapshot().account)
            val revoked = async { bridge.refresh("r1") }
            helper.answerRefresh("""{"Code":"session_revoked"}""")
            assertEquals("session_revoked", (revoked.await() as ApiResult.Failure).code)
            assertNull(store.snapshot().account)
            helper.command("disconnect")
            Unit
        } finally {
            bridge.close()
        }
    }

    @Test
    fun staleRefreshCannotClearReplacementAccount() = runBlocking {
        val store = store()
        val helper = Helper()
        val bridge = NetworkBridge(store) { helper }
        try {
            val pending = async { bridge.refresh("r1") }
            val request = helper.command("account.refresh")
            val replacement = account.copy(userId = "second", accessToken = "a2", refreshToken = "r2")
            store.updateAccount(replacement)
            helper.emit("""{"Op":"response","ReqID":${request["ReqID"]},"Code":"invalid_token"}""")
            pending.await()
            assertEquals(replacement, store.snapshot().account)
        } finally {
            bridge.close()
        }
    }

    @Test
    fun clipboardPushReportsFailureWhenDisconnectedOrDisabled() = runBlocking {
        val store = store()
        val bridge = NetworkBridge(store) { null }
        val controller = RemoteSessionController(store, bridge)
        try {
            assertFalse(controller.sendClipboardText("test"))
            controller.setClipboardSyncEnabled(false)
            assertFalse(controller.sendClipboardText("test"))
        } finally {
            controller.close()
            bridge.close()
        }
    }

    @Test
    fun deleteAccountValidatesPasswordKeepsSessionOnErrorAndPreservesLanPeersOnSuccess() = runBlocking {
        val store = store()
        val peerKey = "01".repeat(32)
        store.savePairedPeer(peerKey, PairedPeer(name = "局域网 Mac"))
        val helper = Helper()
        val bridge = NetworkBridge(store) { helper }
        try {
            // 空密码应在本地直接拦截。
            val emptyRes = bridge.deleteAccount("")
            assertTrue(emptyRes is ApiResult.Failure && emptyRes.code == "invalid_request")
            assertEquals(account, store.snapshot().account)

            // 密码错误时保留登录态并返回错误码。
            val wrongJob = async { bridge.deleteAccount("wrong-pass") }
            val wrongCmd = helper.command("account.deleteAccount")
            assertEquals("wrong-pass", wrongCmd.getValue("Password").jsonPrimitive.content)
            helper.emit("""{"Op":"response","ReqID":${wrongCmd["ReqID"]},"OK":false,"Code":"invalid_password","Message":"当前密码不正确"}""")
            val wrongRes = wrongJob.await()
            assertTrue(wrongRes is ApiResult.Failure && wrongRes.code == "invalid_password")
            assertEquals(account, store.snapshot().account)

            // 注销成功后清空账号凭据，但保留本地局域网配对记录。
            val okJob = async { bridge.deleteAccount("secret-pass") }
            val okCmd = helper.command("account.deleteAccount")
            assertEquals("secret-pass", okCmd.getValue("Password").jsonPrimitive.content)
            helper.emit("""{"Op":"response","ReqID":${okCmd["ReqID"]},"OK":true}""")
            val okRes = okJob.await()
            assertTrue(okRes is ApiResult.Success)
            assertNull(store.snapshot().account)
            assertTrue(store.snapshot().pairedPeers.containsKey(peerKey))
        } finally {
            bridge.close()
        }
    }
}
