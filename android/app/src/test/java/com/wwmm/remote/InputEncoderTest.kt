package com.wwmm.remote

import com.wwmm.remote.core.DesktopShortcuts
import com.wwmm.remote.core.HidKeys
import com.wwmm.remote.core.InputEncoder
import com.wwmm.remote.core.decodeUtf8Strict
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 输入编码字节级测试：与桌面端 src/desktop_input.cpp 的 packInput 完全一致。
 */
class InputEncoderTest {

    private fun bytes(vararg values: Int): ByteArray = ByteArray(values.size) { values[it].toByte() }

    @Test
    fun packMoveMatchesDesktopWireFormat() {
        val frame = InputEncoder.packMove(
            fence = 0x01020304,
            sequence = 0x0a0b0c0d,
            x = 0x1234,
            y = 0xabcd
        )
        assertArrayEquals(
            bytes(
                0x49, 0x03,
                0x01, 0x02, 0x03, 0x04,
                0x0a, 0x0b, 0x0c, 0x0d,
                0x12, 0x34,
                0xab, 0xcd
            ),
            frame
        )
        assertEquals(14, frame.size)
    }

    @Test
    fun packButtonMatchesDesktopWireFormatForDownAndUp() {
        val down = InputEncoder.packButton(
            down = true,
            sequence = 0x00000001,
            x = 0x0010,
            y = 0x0020,
            mods = 0x11,
            button = 2
        )
        assertArrayEquals(
            bytes(0x49, 0x04, 0x00, 0x00, 0x00, 0x01, 0x00, 0x10, 0x00, 0x20, 0x11, 0x02),
            down
        )
        val up = InputEncoder.packButton(
            down = false,
            sequence = 0x00000001,
            x = 0x0010,
            y = 0x0020,
            mods = 0x00,
            button = 5
        )
        assertArrayEquals(
            bytes(0x49, 0x05, 0x00, 0x00, 0x00, 0x01, 0x00, 0x10, 0x00, 0x20, 0x00, 0x05),
            up
        )
        assertEquals(12, down.size)
        assertEquals(12, up.size)
    }

    @Test
    fun packWheelMatchesDesktopWireFormat() {
        val frame = InputEncoder.packWheel(
            sequence = 2,
            x = 3,
            y = 4,
            mods = 0x02,
            pixels = true,
            dx = -1,
            dy = 120
        )
        assertArrayEquals(
            bytes(
                0x49, 0x06,
                0x00, 0x00, 0x00, 0x02,
                0x00, 0x03,
                0x00, 0x04,
                0x02,
                0x01,
                0xff, 0xff,
                0x00, 0x78
            ),
            frame
        )
        assertEquals(16, frame.size)
        val wheelNotPixels = InputEncoder.packWheel(3, 0, 0, 0, false, 1, -2)
        assertEquals(0, wheelNotPixels[11].toInt())
        assertArrayEquals(
            byteArrayOf(0x00, 0x01, 0xff.toByte(), 0xfe.toByte()),
            wheelNotPixels.copyOfRange(12, 16)
        )
    }

    @Test
    fun packKeyMatchesDesktopWireFormatIncludingMacKeyboardFlag() {
        val keyDown = InputEncoder.packKey(
            down = true,
            hidUsage = HidKeys.KEY_C,
            letter = 'C'.code,
            mods = HidKeys.MOD_CTRL,
            macKeyboard = false
        )
        assertArrayEquals(bytes(0x49, 0x00, 0x06, 0x43, 0x11), keyDown)
        val macDown = InputEncoder.packKey(true, HidKeys.KEY_V, 'V', HidKeys.MOD_ALT, macKeyboard = true)
        assertArrayEquals(bytes(0x49, 0x80, 0x19, 0x56, 0x44), macDown)
        val macUp = InputEncoder.packKey(false, HidKeys.USAGE_LEFT_ALT, null, 0, macKeyboard = true)
        assertArrayEquals(bytes(0x49, 0x81, 0xe2, 0x00, 0x00), macUp)
        // Text/Reset 等不携带修饰键的事件不置位 0x80。
        assertArrayEquals(bytes(0x49, 0x02, 0x41), InputEncoder.packTextFrame("A"))
    }

    @Test
    fun packTextSplitsAtUtf8CodepointBoundaryUnder200Bytes() {
        val text = "文".repeat(70) // 210 UTF-8 字节
        val chunks = InputEncoder.packText(text)
        assertEquals(2, chunks.size)
        val firstPayload = chunks[0].copyOfRange(2, chunks[0].size)
        val secondPayload = chunks[1].copyOfRange(2, chunks[1].size)
        assertEquals(198, firstPayload.size) // 66 个汉字
        assertEquals(12, secondPayload.size) // 4 个汉字
        assertTrue(chunks.all { it.size <= 2 + InputEncoder.TEXT_CHUNK_MAX_BYTES })
        assertTrue(chunks.all { it.size <= InputEncoder.MAX_FRAME_BYTES })
        assertTrue(chunks.all { it[0] == 0x49.toByte() && it[1] == 0x02.toByte() })
        val reconstructed = decodeUtf8Strict(firstPayload)!! + decodeUtf8Strict(secondPayload)!!
        assertEquals(text, reconstructed)
    }

    @Test
    fun packTextHandlesMixedMultibyteEmojiAndDropsNul() {
        val text = "中😀文\u0000A" + "测试".repeat(80)
        val chunks = InputEncoder.packText(text)
        assertTrue(chunks.isNotEmpty())
        val builder = StringBuilder()
        for (frame in chunks) {
            assertTrue(frame.size <= 2 + 200)
            val payload = frame.copyOfRange(2, frame.size)
            assertNotNull("分片必须落在合法 UTF-8 边界", decodeUtf8Strict(payload))
            assertFalse(payload.contains(0.toByte()))
            builder.append(decodeUtf8Strict(payload))
        }
        assertEquals(text.replace("\u0000", ""), builder.toString())
        assertEquals(0, InputEncoder.packText("").size)
        assertEquals(0, InputEncoder.packTextChunks("\u0000").size)
    }

    @Test
    fun packResetAndSwitchAppMatchDesktopWireFormat() {
        assertArrayEquals(
            bytes(0x49, 0x07, 0x11, 0x22, 0x33, 0x44),
            InputEncoder.packReset(0x11223344)
        )
        assertArrayEquals(bytes(0x49, 0x08), InputEncoder.packSwitchApp())
    }

    @Test
    fun shortcutTableCoversCommonOfficeKeys() {
        val expected = mapOf(
            "Esc" to Triple(HidKeys.KEY_ESC, 0, null),
            "Tab" to Triple(HidKeys.KEY_TAB, 0, null),
            "Enter" to Triple(HidKeys.KEY_ENTER, 0, null),
            "Backspace" to Triple(HidKeys.KEY_BACKSPACE, 0, null),
            "Delete" to Triple(HidKeys.KEY_DELETE, 0, null),
            "Home" to Triple(HidKeys.KEY_HOME, 0, null),
            "End" to Triple(HidKeys.KEY_END, 0, null),
            "Left" to Triple(HidKeys.KEY_LEFT, 0, null),
            "Right" to Triple(HidKeys.KEY_RIGHT, 0, null),
            "Up" to Triple(HidKeys.KEY_UP, 0, null),
            "Down" to Triple(HidKeys.KEY_DOWN, 0, null),
            "F1" to Triple(HidKeys.KEY_F1, 0, null),
            "F12" to Triple(HidKeys.KEY_F12, 0, null),
            "Ctrl+C" to Triple(HidKeys.KEY_C, HidKeys.MOD_CTRL, 'C'),
            "Ctrl+V" to Triple(HidKeys.KEY_V, HidKeys.MOD_CTRL, 'V'),
            "Ctrl+Z" to Triple(HidKeys.KEY_Z, HidKeys.MOD_CTRL, 'Z'),
            "Ctrl+A" to Triple(HidKeys.KEY_A, HidKeys.MOD_CTRL, 'A'),
            "Alt+Tab" to Triple(HidKeys.KEY_TAB, HidKeys.MOD_ALT, null)
        )
        for ((name, expectation) in expected) {
            val shortcut = DesktopShortcuts.byName(name)
            assertNotNull("缺少快捷键 $name", shortcut)
            assertEquals(name, expectation.first, shortcut!!.usage)
            assertEquals(name, expectation.second, shortcut.mods)
            assertEquals(name, expectation.third, shortcut.letter)
        }
        assertEquals(224, DesktopShortcuts.CTRL.usage)
        assertEquals(HidKeys.MOD_LEFT_CTRL, DesktopShortcuts.CTRL.mods)
        assertEquals(226, DesktopShortcuts.ALT.usage)
        assertEquals(225, DesktopShortcuts.SHIFT.usage)
        assertEquals(227, DesktopShortcuts.META.usage)
        assertEquals(HidKeys.MOD_LEFT_GUI, DesktopShortcuts.COMMAND.mods)
        assertTrue((1..12).all { DesktopShortcuts.byName("F$it") != null })
    }
}
