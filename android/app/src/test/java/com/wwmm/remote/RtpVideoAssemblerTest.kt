package com.wwmm.remote

import com.wwmm.remote.core.ProtocolConstants
import com.wwmm.remote.core.RtpParser
import com.wwmm.remote.core.RtpVideoAssembler
import com.wwmm.remote.core.writeU16Be
import com.wwmm.remote.core.writeU32Be
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * RTP 视频报文解析与 H.264/HEVC 访问单元重组测试。
 */
class RtpVideoAssemblerTest {

    private fun rtpVideoPacket(
        payload: ByteArray,
        pt: Int,
        seq: Int,
        timestamp: Long,
        first: Boolean,
        last: Boolean,
        key: Boolean,
        marker: Boolean = last,
        ssrc: Int = ProtocolConstants.VIDEO_SSRC
    ): ByteArray {
        val header = 20
        val out = ByteArray(header + payload.size)
        out[0] = 0x90.toByte()
        out[1] = ((pt and 0x7f) or if (marker) 0x80 else 0).toByte()
        writeU16Be(out, 2, seq)
        writeU32Be(out, 4, timestamp.toInt())
        writeU32Be(out, 8, ssrc)
        writeU16Be(out, 12, 0xbede)
        writeU16Be(out, 14, 1)
        out[16] = 0x10
        out[17] = ((if (first) 0x80 else 0) or (if (last) 0x40 else 0) or (if (key) 0x20 else 0)).toByte()
        out[18] = 0
        out[19] = 0
        payload.copyInto(out, header)
        return out
    }

    private fun rtpAudioPacket(
        payload: ByteArray,
        seq: Int,
        timestamp: Long,
        generation: Long,
        ssrc: Int = ProtocolConstants.AUDIO_SSRC
    ): ByteArray {
        val out = ByteArray(20 + payload.size)
        out[0] = 0x80.toByte()
        out[1] = 111
        writeU16Be(out, 2, seq)
        writeU32Be(out, 4, timestamp.toInt())
        writeU32Be(out, 8, ssrc)
        for (i in 0 until 8) {
            out[12 + 7 - i] = ((generation ushr (i * 8)) and 0xff).toByte()
        }
        payload.copyInto(out, 20)
        return out
    }

    @Test
    fun h264SingleNalIdrAndDelta() {
        val assembler = RtpVideoAssembler()
        val idrNal = byteArrayOf(0x65, 0x88.toByte(), 0x84.toByte(), 0x21, 0xaa.toByte())
        val idrPacket = rtpVideoPacket(idrNal, 96, 5, 42, first = true, last = true, key = true)
        val frames = assembler.push(idrPacket)
        assertEquals(1, frames.size)
        val frame = frames.single()
        assertTrue(frame.keyframe)
        assertEquals(42L, frame.timestamp)
        assertArrayEquals(byteArrayOf(0, 0, 0, 1) + idrNal, frame.annexB)
        assertFalse(frame.hadPacketLoss)
        assertTrue(frame.annexB.copyOfRange(0, 4).contentEquals(byteArrayOf(0, 0, 0, 1)))

        val deltaNal = byteArrayOf(0x41, 0x9a.toByte(), 0x22, 0x11)
        val deltaPacket = rtpVideoPacket(deltaNal, 96, 6, 42 + 3000, first = true, last = true, key = false)
        val deltaFrames = assembler.push(deltaPacket)
        assertEquals(1, deltaFrames.size)
        assertFalse(deltaFrames.single().keyframe)
        assertArrayEquals(byteArrayOf(0, 0, 0, 1) + deltaNal, deltaFrames.single().annexB)
        assertFalse(assembler.packetLossDetected)
    }

    @Test
    fun sessionResetAllowsEarlierTimestampAndIndependentSequence() {
        val assembler = RtpVideoAssembler()
        val idr = byteArrayOf(0x65, 0x01, 0x02)
        val first = rtpVideoPacket(idr, 96, 900, 900_000, first = true, last = true, key = true)
        val next = rtpVideoPacket(idr, 96, 1, 3_000, first = true, last = true, key = true)
        assertEquals(1, assembler.push(first).size)
        // 同一条流应丢弃旧帧。换到另一台主机时，其独立时钟可能显著更早。
        assertTrue(assembler.push(next).isEmpty())
        assembler.reset()
        val frame = assembler.push(next).single()
        assertEquals(3_000L, frame.timestamp)
        assertTrue(frame.keyframe)
        assertFalse(frame.hadPacketLoss)
        assertFalse(assembler.consumePacketLossFlag())
    }

    @Test
    fun h264StapAAndFuAReassembledIntoOneAccessUnit() {
        val assembler = RtpVideoAssembler()
        val sps = byteArrayOf(0x67, 0x42, 0x00, 0x1f)
        val pps = byteArrayOf(0x68, 0xce.toByte(), 0x3c, 0x80.toByte())
        val nalData = ByteArray(10) { (0x10 + it).toByte() }
        val idrNal = byteArrayOf(0x65) + nalData

        val stapPayload = ByteArray(1 + 2 + sps.size + 2 + pps.size)
        stapPayload[0] = 24
        writeU16Be(stapPayload, 1, sps.size)
        sps.copyInto(stapPayload, 3)
        writeU16Be(stapPayload, 3 + sps.size, pps.size)
        pps.copyInto(stapPayload, 5 + sps.size)

        val fuIndicator = ((0x65 and 0xe0) or 28).toByte()
        val frag1 = byteArrayOf(fuIndicator, (0x80 or 0x05).toByte()) + idrNal.copyOfRange(1, 6)
        val frag2 = byteArrayOf(fuIndicator, (0x40 or 0x05).toByte()) + idrNal.copyOfRange(6, idrNal.size)

        assertTrue(assembler.push(rtpVideoPacket(stapPayload, 96, 100, 1000, first = true, last = false, key = true)).isEmpty())
        assertTrue(assembler.push(rtpVideoPacket(frag1, 96, 101, 1000, first = false, last = false, key = true)).isEmpty())
        val frames = assembler.push(rtpVideoPacket(frag2, 96, 102, 1000, first = false, last = true, key = true))
        assertEquals(1, frames.size)
        val frame = frames.single()
        assertTrue(frame.keyframe)
        assertEquals(1000L, frame.timestamp)
        val expected = byteArrayOf(0, 0, 0, 1) + sps +
            byteArrayOf(0, 0, 0, 1) + pps +
            byteArrayOf(0, 0, 0, 1) + idrNal
        assertArrayEquals(expected, frame.annexB)
        assertEquals(100, frame.firstSequence)
        assertEquals(102, frame.lastSequence)
        assertFalse(frame.hadPacketLoss)
    }

    @Test
    fun hevcSingleNalIdrAndCraKeyframeDetection() {
        val assembler = RtpVideoAssembler()
        val idr = byteArrayOf(0x26, 0x01, 0xaa.toByte(), 0xbb.toByte(), 0xcc.toByte()) // type 19 IDR_W_RADL
        val frames = assembler.push(rtpVideoPacket(idr, 97, 1, 9000, first = true, last = true, key = true))
        assertEquals(1, frames.size)
        assertTrue(frames.single().keyframe)
        assertArrayEquals(byteArrayOf(0, 0, 0, 1) + idr, frames.single().annexB)

        val cra = byteArrayOf(0x2a, 0x01, 0x11, 0x22, 0x33) // type 21 CRA_NUT
        val craFrames = assembler.push(rtpVideoPacket(cra, 97, 2, 12000, first = true, last = true, key = true))
        assertEquals(1, craFrames.size)
        assertTrue(craFrames.single().keyframe)

        val trail = byteArrayOf(0x02, 0x01, 0x44, 0x55) // type 1 TRAIL_R
        val delta = assembler.push(rtpVideoPacket(trail, 97, 3, 15000, first = true, last = true, key = false))
        assertEquals(1, delta.size)
        assertFalse(delta.single().keyframe)
    }

    @Test
    fun hevcApAndFuReassembly() {
        val assembler = RtpVideoAssembler()
        val vps = byteArrayOf(0x40, 0x01, 0xaa.toByte(), 0xbb.toByte(), 0xcc.toByte())
        val sps = byteArrayOf(0x42, 0x01, 0x11, 0x22, 0x33)
        val idr = byteArrayOf(0x26, 0x01) + ByteArray(8) { (0x30 + it).toByte() }
        val apPayload = ByteArray(2 + 2 + vps.size + 2 + sps.size + 2 + idr.size)
        apPayload[0] = 0x60 // type 48 AP
        apPayload[1] = 0x01
        var pos = 2
        writeU16Be(apPayload, pos, vps.size); pos += 2; vps.copyInto(apPayload, pos); pos += vps.size
        writeU16Be(apPayload, pos, sps.size); pos += 2; sps.copyInto(apPayload, pos); pos += sps.size
        writeU16Be(apPayload, pos, idr.size); pos += 2; idr.copyInto(apPayload, pos)
        val apFrames = assembler.push(rtpVideoPacket(apPayload, 97, 10, 100, first = true, last = true, key = true))
        assertEquals(1, apFrames.size)
        assertTrue(apFrames.single().keyframe)
        assertArrayEquals(
            byteArrayOf(0, 0, 0, 1) + vps + byteArrayOf(0, 0, 0, 1) + sps + byteArrayOf(0, 0, 0, 1) + idr,
            apFrames.single().annexB
        )

        // HEVC FU：类型 49，FU header 高位 S/E，低 6 位原始 NAL 类型。
        val fuHeaderHigh = 0x62.toByte()
        val fuHeaderLow = 0x01.toByte()
        val data = ByteArray(9) { (0x40 + it).toByte() }
        val frag1 = byteArrayOf(fuHeaderHigh, fuHeaderLow, (0x80 or 19).toByte()) + data.copyOfRange(0, 4)
        val frag2 = byteArrayOf(fuHeaderHigh, fuHeaderLow, (0x40 or 19).toByte()) + data.copyOfRange(4, data.size)
        assertTrue(assembler.push(rtpVideoPacket(frag1, 97, 11, 200, first = true, last = false, key = true)).isEmpty())
        val fuFrames = assembler.push(rtpVideoPacket(frag2, 97, 12, 200, first = false, last = true, key = true))
        assertEquals(1, fuFrames.size)
        assertTrue(fuFrames.single().keyframe)
        assertArrayEquals(
            byteArrayOf(0, 0, 0, 1, 0x26, 0x01) + data,
            fuFrames.single().annexB
        )
    }

    @Test
    fun missingFragmentMarksLossAndDropsIncompleteFrame() {
        val assembler = RtpVideoAssembler()
        val nal = byteArrayOf(0x65) + ByteArray(9) { (0x20 + it).toByte() }
        val indicator = ((0x65 and 0xe0) or 28).toByte()
        val frag1 = byteArrayOf(indicator, (0x80 or 0x05).toByte()) + nal.copyOfRange(1, 4)
        val frag2 = byteArrayOf(indicator, 0x05) + nal.copyOfRange(4, 7)
        val frag3 = byteArrayOf(indicator, (0x40 or 0x05).toByte()) + nal.copyOfRange(7, nal.size)
        assertTrue(assembler.push(rtpVideoPacket(frag1, 96, 10, 500, first = true, last = false, key = true)).isEmpty())
        // 故意丢弃 seq=11 中间分片。
        assertTrue(assembler.push(rtpVideoPacket(frag3, 96, 12, 500, first = false, last = true, key = true)).isEmpty())
        // 下一帧关键帧 seq=13 到达时，前一个缺片帧被丢弃并标记丢包。
        val nextKey = byteArrayOf(0x65, 0x01, 0x02)
        val frames = assembler.push(rtpVideoPacket(nextKey, 96, 13, 800, first = true, last = true, key = true))
        assertEquals(1, frames.size)
        assertTrue(frames.single().keyframe)
        assertEquals(1, assembler.droppedFrames)
        assertTrue(assembler.packetLossDetected)
        assertTrue(assembler.consumePacketLossFlag())
        assertFalse(assembler.packetLossDetected)
    }

    @Test
    fun interFrameSequenceGapMarksKeyframePacketLoss() {
        val assembler = RtpVideoAssembler()
        val delta = byteArrayOf(0x41, 0x01, 0x02)
        val first = assembler.push(rtpVideoPacket(delta, 96, 20, 700, first = true, last = true, key = false))
        assertEquals(1, first.size)
        assertFalse(first.single().hadPacketLoss)
        assertFalse(assembler.consumePacketLossFlag())

        // 丢失 seq=21 帧后到达关键帧 seq=22。
        val key = byteArrayOf(0x65, 0x03, 0x04)
        val second = assembler.push(rtpVideoPacket(key, 96, 22, 1100, first = true, last = true, key = true))
        assertEquals(1, second.size)
        assertTrue(second.single().keyframe)
        assertTrue(second.single().hadPacketLoss)
        assertTrue(assembler.packetLossDetected)
    }

    @Test
    fun incompleteFrameFlushedOnCloseMarksLoss() {
        val assembler = RtpVideoAssembler()
        val fu = byteArrayOf(0x60.toByte(), 0x85.toByte(), 0x11, 0x22)
        assertTrue(assembler.push(rtpVideoPacket(fu, 96, 30, 900, first = true, last = false, key = true)).isEmpty())
        assertTrue(assembler.flush().isEmpty())
        assertEquals(1, assembler.droppedFrames)
        assertTrue(assembler.packetLossDetected)
    }

    @Test
    fun rejectsMalformedRtpHeadersAndParsesAudioHeader() {
        val validNal = byteArrayOf(0x41, 0x01, 0x02)
        val valid = rtpVideoPacket(validNal, 96, 1, 10, first = true, last = true, key = false)
        assertNotNull(RtpParser.parseVideoPacket(valid))
        // 版本错误
        val wrongVersion = valid.copyOf().also { it[0] = 0x50 }
        assertNull(RtpParser.parseVideoPacket(wrongVersion))
        // 置位 padding
        val padded = valid.copyOf().also { it[0] = (it[0].toInt() or 0x20).toByte() }
        assertNull(RtpParser.parseVideoPacket(padded))
        // 无扩展
        val noExtension = valid.copyOf().also { it[0] = 0x80.toByte() }
        assertNull(RtpParser.parseVideoPacket(noExtension))
        // CSRC 数量非 0
        val withCsrc = valid.copyOf().also { it[0] = (it[0].toInt() or 0x01).toByte() }
        assertNull(RtpParser.parseVideoPacket(withCsrc))
        // 错误 SSRC
        val badSsrc = rtpVideoPacket(validNal, 96, 1, 10, true, true, false, ssrc = 0x12345678)
        assertNull(RtpParser.parseVideoPacket(badSsrc))
        // 错误 PT
        val badPt = rtpVideoPacket(validNal, 95, 1, 10, true, true, false)
        assertNull(RtpParser.parseVideoPacket(badPt))
        // marker 与帧标记末分片不一致
        val markerMismatch = rtpVideoPacket(validNal, 96, 1, 10, first = true, last = true, key = false, marker = false)
        assertNull(RtpParser.parseVideoPacket(markerMismatch))
        val assembler = RtpVideoAssembler()
        assertTrue(assembler.push(wrongVersion).isEmpty())
        assertFalse(assembler.packetLossDetected)

        val audioPayload = byteArrayOf(1, 2, 3, 4)
        val audio = rtpAudioPacket(audioPayload, seq = 7, timestamp = 4800, generation = 0x0102030405060708L)
        val parsed = RtpParser.parseAudioPacket(audio)
        assertNotNull(parsed)
        assertEquals(7, parsed!!.header.sequenceNumber)
        assertEquals(4800L, parsed.header.timestamp)
        assertEquals(0x0102030405060708L, parsed.generation)
        assertArrayEquals(audioPayload, parsed.payload)
        assertNull(RtpParser.parseAudioPacket(rtpAudioPacket(audioPayload, 7, 4800, 1, ssrc = 0x1111)))
    }
}
