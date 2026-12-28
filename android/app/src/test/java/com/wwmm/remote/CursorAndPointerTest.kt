package com.wwmm.remote

import com.wwmm.remote.core.CursorShapeReceiver
import com.wwmm.remote.core.InputEncoder
import com.wwmm.remote.core.PointerSender
import com.wwmm.remote.core.RemoteProtocol
import com.wwmm.remote.ui.input.trackpadMoveNormalized
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Job
import kotlinx.coroutines.cancel
import kotlinx.coroutines.channels.Channel
import kotlinx.coroutines.runBlocking
import kotlinx.coroutines.withTimeout
import kotlinx.coroutines.withTimeoutOrNull
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.nio.ByteBuffer
import java.security.MessageDigest

class CursorAndPointerTest {
    // 用桌面端线格式独立构造一条定义、多片数据和一条激活消息。
    private fun frames(png: ByteArray): List<ByteArray> {
        val geometry = byteArrayOf(0, 32, 0, 48, 0, 3, 0, 5, 7, 0xd0.toByte())
        val id = MessageDigest.getInstance("SHA-256").digest(geometry + png).copyOf(8)
        val result = mutableListOf(ByteBuffer.allocate(21).put(109).put(id).put(geometry)
            .putShort(png.size.toShort()).array())
        for (offset in png.indices step 244) {
            val part = png.copyOfRange(offset, minOf(offset + 244, png.size))
            result += ByteBuffer.allocate(11 + part.size).put(110).put(id).putShort(offset.toShort()).put(part).array()
        }
        result += byteArrayOf(77, 1) + id
        return result
    }

    @Test
    fun definitionAndActivationAreSeparateAndHiddenIsNotATimeout() {
        var decodes = 0
        val receiver = CursorShapeReceiver { bytes, w, h ->
            assertEquals(32, w)
            assertEquals(48, h)
            decodes++
            bytes
        }
        val data = ByteArray(600) { it.toByte() }
        val frames = frames(data)
        val late = System.nanoTime() + 4_000_000_000L
        assertTrue(receiver.timedOut(late))
        frames.dropLast(1).forEach { assertTrue(receiver.receive(it)) }
        assertNull(receiver.current)
        assertTrue(receiver.receive(frames.last()))
        val cursor = requireNotNull(receiver.current)
        assertArrayEquals(data, cursor.image)
        assertEquals(3, cursor.hotX)
        assertEquals(5, cursor.hotY)
        assertEquals(2000, cursor.scaleMilli)
        assertTrue(receiver.receive(byteArrayOf(77, 0)))
        assertNull(receiver.current)
        assertFalse(receiver.timedOut(late))
        assertTrue(receiver.receive(frames.last()))
        assertEquals(cursor, receiver.current)
        assertEquals(1, decodes)
        assertTrue(receiver.receive(frames.first()))
        assertTrue(receiver.timedOut(System.nanoTime() + 4_000_000_000L))
    }

    @Test
    fun invalidOrIncompleteFramesDoNotPublishAnImage() {
        val frames = frames(ByteArray(600))
        fun receiver() = CursorShapeReceiver { bytes, _, _ -> bytes }
        for (bad in listOf(
            byteArrayOf(), byteArrayOf(77, 1), frames.last(), frames[1],
            frames.first().copyOf(20), frames.first().alsoCopy(10, 129),
            frames.first().alsoCopy(14, 32), frames.first().alsoCopy(17, 16),
            frames.first().alsoCopy(19, 129)
        )) assertFalse(receiver().receive(bad))
        for (bad in listOf(frames.last(), frames[2], frames[1].copyOf(256), frames[1].alsoCopy(10, 1))) {
            val r = receiver()
            assertTrue(r.receive(frames.first()))
            assertFalse(r.receive(bad))
            assertNull(r.current)
        }
        val corrupt = receiver()
        frames.take(3).forEach { assertTrue(corrupt.receive(it)) }
        assertFalse(corrupt.receive(frames[3].alsoCopy(11, 42)))
        assertNull(corrupt.current)
        val undecodable = CursorShapeReceiver<ByteArray> { _, _, _ -> null }
        frames.take(3).forEach { assertTrue(undecodable.receive(it)) }
        assertFalse(undecodable.receive(frames[3]))
    }

    private fun ByteArray.alsoCopy(index: Int, value: Int) = copyOf().also { it[index] = value.toByte() }

    @Test
    fun cursorCacheEvictsLeastRecentlyUsedAndDoesNotCrossSessions() {
        val r = CursorShapeReceiver { bytes, _, _ -> bytes }
        val shapes = (0..64).map { frames(byteArrayOf(it.toByte())) }
        shapes.take(64).flatten().forEach { assertTrue(r.receive(it)) }
        assertTrue(r.receive(shapes[0].last()))
        shapes.last().forEach { assertTrue(r.receive(it)) }
        assertTrue(r.receive(shapes[0].last()))
        assertFalse(r.receive(shapes[1].last()))
        val next = CursorShapeReceiver { bytes, _, _ -> bytes }
        assertFalse(next.receive(shapes.last().last()))
    }

    @Test
    fun cursorNegotiationKeepsVideoCursorForLegacyHostsAndReadOnly() {
        for (version in 16..23) {
            assertEquals(version >= 20, RemoteProtocol.canSeparateCursor(true, version, true, true, true))
            assertFalse(RemoteProtocol.canSeparateCursor(false, version, true, true, true))
            assertFalse(RemoteProtocol.canSeparateCursor(true, version, true, true, false))
            assertFalse(RemoteProtocol.canSeparateCursor(true, version, true, false, true))
        }
    }

    @Test
    fun shortTrackpadDoesNotAmplifyVerticalMotion() {
        fun move(height: Float, speed: Float) =
            trackpadMoveNormalized(0, 0, 100f, 50f, 1000f, height, speed)
        assertEquals(move(500f, 0.75f), move(120f, 0.75f))
        assertEquals(4915, move(120f, 0.75f).y)
        assertEquals(6554, move(500f, 1f).x)
        assertEquals(9830, move(500f, 1.50f).x)
    }

    @Test
    fun unreliableMovesSettleOnceAndCannotCrossButtonOrReset() = runBlocking {
        val scope = CoroutineScope(coroutineContext + Job())
        val fast = Channel<ByteArray>(Channel.UNLIMITED)
        val control = Channel<ByteArray>(Channel.UNLIMITED)
        val sender = PointerSender(scope, { fast.send(it) }, { control.send(it) })
        try {
            repeat(300) { sender.move(it, it * 2) }
            val last = InputEncoder.packMove(0, 300, 299, 598)
            assertArrayEquals(last, withTimeout(1000) { fast.receive() })
            assertArrayEquals(last, withTimeout(1000) { control.receive() })
            sender.move(100, 200)
            sender.boundary { InputEncoder.packButton(true, it, 100, 200, 0, 1) }
            assertArrayEquals(InputEncoder.packButton(true, 302, 100, 200, 0, 1), control.receive())
            sender.move(123, 456)
            sender.boundary(InputEncoder::packReset)
            assertArrayEquals(InputEncoder.packReset(304), control.receive())
            assertNull(withTimeoutOrNull(90) { control.receive() })
            sender.move(100000, -1)
            assertArrayEquals(InputEncoder.packMove(304, 305, 65535, 0), withTimeout(1000) { control.receive() })
            sender.move(1, 2)
            scope.cancel()
            assertNull(withTimeoutOrNull(90) { control.receive() })
        } finally {
            scope.cancel()
        }
    }
}
