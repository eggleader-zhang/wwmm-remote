package com.wwmm.remote.core

import java.io.ByteArrayOutputStream
import java.util.TreeMap

/**
 * 桌面端 RTP 视频/音频报文解析与视频访问单元重组。
 *
 * 与桌面端 `src/video_link.cpp` 和 `src/video_packets.cpp` 保持一致：
 * - 视频 RTP：V=2、无填充、无 CSRC、固定 1 个 RFC 8285 扩展字（profile 0xBEDE，
 *   帧标记扩展 ID=1），20 字节头部；PT 96 = H.264，PT 97 = HEVC；
 *   SSRC = 0x57564D33；帧标记 flags：S=0x80（首分片）、E=0x40（末分片）、
 *   I=0x20（关键帧），且 E 位必须与 RTP marker 位一致。
 * - 音频 RTP：20 字节头部（12 字节基础头 + 8 字节 AudioStream generation），
 *   PT = 111，SSRC = 0x57415531，负载为 Opus 包。
 */
data class RtpHeader(
    val version: Int,
    val hasPadding: Boolean,
    val hasExtension: Boolean,
    val csrcCount: Int,
    val payloadType: Int,
    val marker: Boolean,
    val sequenceNumber: Int,
    val timestamp: Long,
    val ssrc: Long,
    val payloadOffset: Int,
    val payloadEnd: Int
)

/** 解析后的视频 RTP 报文（保留帧标记与负载视图）。 */
data class ParsedVideoRtp(
    val header: RtpHeader,
    val codec: VideoCodec,
    val payload: ByteArray,
    val firstFragment: Boolean,
    val lastFragment: Boolean,
    val keyframeHint: Boolean
)

/** 解析后的音频 RTP 报文。 */
data class ParsedAudioRtp(
    val header: RtpHeader,
    val generation: Long,
    val payload: ByteArray
)

/** 重组完成的 Annex-B 访问单元。 */
data class AssembledVideoFrame(
    val annexB: ByteArray,
    val timestamp: Long,
    val codec: VideoCodec,
    val keyframe: Boolean,
    val hadPacketLoss: Boolean,
    val firstSequence: Int,
    val lastSequence: Int
) {
    val sizeBytes: Int get() = annexB.size
}

object RtpParser {
    const val VIDEO_SSRC = ProtocolConstants.VIDEO_SSRC
    const val AUDIO_SSRC = ProtocolConstants.AUDIO_SSRC
    const val PT_H264 = 96
    const val PT_HEVC = 97
    const val PT_OPUS = 111
    const val VIDEO_HEADER_BYTES = 20
    const val AUDIO_HEADER_BYTES = 20

    private const val EXT_PROFILE_ONE_BYTE = 0xBEDE
    private const val EXT_FRAME_MARKING_ID = 1

    /** 解析桌面端视频 RTP 报文；任何头部或字段不符都返回 null。 */
    fun parseVideoPacket(packet: ByteArray): ParsedVideoRtp? {
        if (packet.size <= VIDEO_HEADER_BYTES) return null
        val b0 = packet[0].toInt() and 0xff
        val version = (b0 ushr 6) and 0x03
        if (version != 2) return null
        if ((b0 and 0x20) != 0) return null // 桌面端从不使用 RTP padding
        if ((b0 and 0x10) == 0) return null // 必须携带帧标记扩展
        if ((b0 and 0x0f) != 0) return null // 桌面端不使用 CSRC
        val b1 = packet[1].toInt() and 0xff
        val payloadType = b1 and 0x7f
        val codec = when (payloadType) {
            PT_H264 -> VideoCodec.H264
            PT_HEVC -> VideoCodec.HEVC
            else -> return null
        }
        val marker = (b1 and 0x80) != 0
        val extProfile = packet.readU16Be(12)
        if (extProfile != EXT_PROFILE_ONE_BYTE) return null
        val extWords = packet.readU16Be(14)
        if (extWords < 1) return null
        val extEnd = 16 + extWords * 4
        if (extEnd > packet.size) return null
        val frameMarking = parseFrameMarking(packet, 16, extEnd) ?: return null
        val first = (frameMarking and 0x80) != 0
        val last = (frameMarking and 0x40) != 0
        val keyHint = (frameMarking and 0x20) != 0
        // 与桌面端一致：帧标记末分片位必须与 RTP marker 位一致。
        if (last != marker) return null
        val header = RtpHeader(
            version = version,
            hasPadding = false,
            hasExtension = true,
            csrcCount = 0,
            payloadType = payloadType,
            marker = marker,
            sequenceNumber = packet.readU16Be(2),
            timestamp = packet.readU32Be(4),
            ssrc = packet.readU32Be(8),
            payloadOffset = VIDEO_HEADER_BYTES,
            payloadEnd = packet.size
        )
        if (header.ssrc != VIDEO_SSRC.toLong()) return null
        val payload = packet.copyOfRange(VIDEO_HEADER_BYTES, packet.size)
        return ParsedVideoRtp(header, codec, payload, first, last, keyHint)
    }

    /** 解析桌面端音频 RTP（unprotect 之后）；校验 PT 与 SSRC。 */
    fun parseAudioPacket(packet: ByteArray): ParsedAudioRtp? {
        if (packet.size <= AUDIO_HEADER_BYTES) return null
        val b0 = packet[0].toInt() and 0xff
        val version = (b0 ushr 6) and 0x03
        if (version != 2) return null
        if ((b0 and 0x20) != 0) return null
        if ((b0 and 0x10) != 0) return null
        if ((b0 and 0x0f) != 0) return null
        val b1 = packet[1].toInt() and 0xff
        if ((b1 and 0x7f) != PT_OPUS) return null
        val header = RtpHeader(
            version = 2,
            hasPadding = false,
            hasExtension = false,
            csrcCount = 0,
            payloadType = PT_OPUS,
            marker = (b1 and 0x80) != 0,
            sequenceNumber = packet.readU16Be(2),
            timestamp = packet.readU32Be(4),
            ssrc = packet.readU32Be(8),
            payloadOffset = AUDIO_HEADER_BYTES,
            payloadEnd = packet.size
        )
        if (header.ssrc != AUDIO_SSRC.toLong()) return null
        val generation = packet.readU64Be(12)
        val payload = packet.copyOfRange(AUDIO_HEADER_BYTES, packet.size)
        return ParsedAudioRtp(header, generation, payload)
    }

    private fun parseFrameMarking(packet: ByteArray, start: Int, end: Int): Int? {
        var pos = start
        while (pos < end) {
            val header = packet[pos].toInt() and 0xff
            if (header == 0) {
                // 对齐填充，后续必须全为 0。
                for (i in pos + 1 until end) if (packet[i].toInt() != 0) return null
                return null
            }
            val id = header ushr 4
            if (id == 15) return null
            val len = (header and 0x0f) + 1
            if (pos + 1 + len > end) return null
            if (id == EXT_FRAME_MARKING_ID) {
                if (len != 1) return null
                val flags = packet[pos + 1].toInt() and 0xff
                // 仅低 3 位（S/E/I）有定义，其余位必须为 0。
                if ((flags and 0x1f) != 0) return null
                return flags
            }
            pos += 1 + len
        }
        return null
    }
}

/**
 * 单路视频 RTP 重组器。
 *
 * 按 RTP 时间戳与序列号重组 H.264（Single NAL / STAP-A / FU-A）与
 * HEVC（Single NAL / AP / FU）为 Annex-B（`00 00 00 01` 起始码）访问单元。
 * 线程安全性：自身无锁，应在单一媒体接收协程内调用。
 */
class RtpVideoAssembler(
    private val maxAccessUnit: Int = 4 * 1024 * 1024,
    private val maxFragments: Int = 4096
) {
    private data class CurrentFrame(
        val timestamp: Long,
        val codec: VideoCodec,
        val startSequence: Int,
        val hadGapBefore: Boolean
    )

    private val parts = TreeMap<Int, ByteArray>()
    private var current: CurrentFrame? = null
    private var firstSequence: Int = -1
    private var lastSequence: Int = -1
    private var frameEnded: Boolean = false
    private var expectedNextSequence: Int? = null
    private var frameSizeBytes: Int = 0
    private var lastFinalizedTimestamp: Long? = null

    /** 任意时刻检测到丢包/缺片/乱序丢弃均置位；可由 [consumePacketLossFlag] 读取并清除。 */
    var packetLossDetected: Boolean = false
        private set

    /** 因缺片、混合或丢失被丢弃的访问单元数量。 */
    var droppedFrames: Int = 0
        private set

    /** 读取并清除丢包标记。 */
    fun consumePacketLossFlag(): Boolean {
        val value = packetLossDetected
        packetLossDetected = false
        return value
    }

    /** 清空重组状态（保留统计）。 */
    fun reset() {
        clearCurrent()
        expectedNextSequence = null
        lastFinalizedTimestamp = null
    }

    /**
     * 喂入一个 SRTP 解密后的视频 RTP 包。
     * 返回本次调用完成的访问单元列表（通常 0 或 1 个）。
     */
    fun push(packet: ByteArray): List<AssembledVideoFrame> {
        val parsed = RtpParser.parseVideoPacket(packet) ?: return emptyList()
        val timestamp = parsed.header.timestamp
        val seq = parsed.header.sequenceNumber
        val codec = parsed.codec
        val out = mutableListOf<AssembledVideoFrame>()
        // 与桌面端 delivered 时间戳一致：已交付或更早时间戳的迟到包直接忽略。
        val finalized = lastFinalizedTimestamp
        if (finalized != null && signed32(timestamp - finalized) <= 0) return emptyList()

        val active = current
        if (active != null) {
            if (timestamp != active.timestamp) {
                // 上一帧未收到结束分片或缺少分片，按丢包丢弃。
                abandonCurrent()
                val frame = startFrame(parsed)
                current = frame
                // 上一帧最后序号与当前帧首片不连续时标记丢包。
                val expected = expectedNextSequence
                if (expected != null && seq != expected) {
                    packetLossDetected = true
                    current = frame.copy(hadGapBefore = true)
                }
            } else if (parsed.firstFragment && parts.isNotEmpty()) {
                // 同一时间戳出现新的首分片，说明上一访问单元未正常结束。
                abandonCurrent()
                val frame = startFrame(parsed)
                current = frame
                val expected = expectedNextSequence
                if (expected != null && seq != expected) {
                    packetLossDetected = true
                    current = frame.copy(hadGapBefore = true)
                }
            } else if (codec != active.codec) {
                // 同一访问单元混入不同编码格式，丢弃并标记混合。
                packetLossDetected = true
                current = active.copy(codec = active.codec) // 保留原格式，交由后续缺片丢弃
                abandonCurrent()
                return emptyList()
            }
        } else {
            var hadGap = false
            val expected = expectedNextSequence
            if (expected != null && seq != expected) {
                packetLossDetected = true
                hadGap = true
            }
            current = startFrame(parsed).copy(hadGapBefore = hadGap)
        }

        val frame = current ?: return emptyList()
        if (parts.containsKey(seq)) return emptyList() // 重复包
        if (parts.size >= maxFragments) {
            packetLossDetected = true
            abandonCurrent()
            return emptyList()
        }
        val payload = parsed.payload
        if (frameSizeBytes + payload.size > maxAccessUnit + (if (codec == VideoCodec.HEVC) 3 else 2) * maxFragments) {
            packetLossDetected = true
            abandonCurrent()
            return emptyList()
        }
        parts[seq] = payload
        frameSizeBytes += payload.size
        if (parsed.firstFragment) {
            if (firstSequence >= 0 && firstSequence != seq) {
                packetLossDetected = true
                abandonCurrent()
                return emptyList()
            }
            firstSequence = seq
        } else if (firstSequence < 0 && parts.size == 1) {
            // 兼容未置首分片标志的单包访问单元：以第一个到达的包作为起始序号。
            firstSequence = seq
        }
        if (parsed.lastFragment) {
            if (frameEnded) {
                packetLossDetected = true
                abandonCurrent()
                return emptyList()
            }
            frameEnded = true
            lastSequence = seq
        } else if (frameEnded) {
            // 已收到末分片后又出现后续分片，属于异常混合。
            packetLossDetected = true
            abandonCurrent()
            return emptyList()
        }

        if (frameEnded) {
            val assembled = finalizeCurrent()
            if (assembled != null) out += assembled
        }
        return out
    }

    /** 会话结束或超时刷新：未完整接收的当前访问单元按丢包丢弃。 */
    fun flush(): List<AssembledVideoFrame> {
        if (current == null) return emptyList()
        val out = finalizeCurrent()
        return if (out != null) listOf(out) else emptyList()
    }

    private fun startFrame(parsed: ParsedVideoRtp): CurrentFrame {
        val seq = parsed.header.sequenceNumber
        parts.clear()
        frameSizeBytes = 0
        firstSequence = if (parsed.firstFragment) seq else -1
        lastSequence = -1
        frameEnded = false
        return CurrentFrame(parsed.header.timestamp, parsed.codec, seq, false)
    }

    private fun clearCurrent() {
        parts.clear()
        current = null
        firstSequence = -1
        lastSequence = -1
        frameEnded = false
        frameSizeBytes = 0
    }

    /** 放弃当前访问单元并更新期望的下一个序列号。 */
    private fun abandonCurrent() {
        val frame = current
        if (frame != null) {
            // 收到末分片但仍缺片或末分片未到达，均视为一次丢帧。
            droppedFrames++
            packetLossDetected = true
            val endSeq = if (lastSequence >= 0) lastSequence else parts.lastKey()
            expectedNextSequence = (endSeq + 1) and 0xffff
            lastFinalizedTimestamp = frame.timestamp
        }
        clearCurrent()
    }

    private fun finalizeCurrent(): AssembledVideoFrame? {
        val frame = current ?: return null
        if (!frameEnded || firstSequence < 0 || lastSequence < 0) {
            abandonCurrent()
            return null
        }
        val count = ((lastSequence - firstSequence) and 0xffff) + 1
        val complete = count in 1..maxFragments && parts.size == count
        if (parts.size > count) {
            packetLossDetected = true
        }
        if (!complete) {
            packetLossDetected = true
            droppedFrames++
            expectedNextSequence = (lastSequence + 1) and 0xffff
            lastFinalizedTimestamp = frame.timestamp
            clearCurrent()
            return null
        }
        val ordered = ArrayList<ByteArray>(count)
        var missing = false
        for (i in 0 until count) {
            val seq = (firstSequence + i) and 0xffff
            val payload = parts[seq]
            if (payload == null) {
                missing = true
                break
            }
            ordered += payload
        }
        if (missing) {
            packetLossDetected = true
            droppedFrames++
            expectedNextSequence = (lastSequence + 1) and 0xffff
            lastFinalizedTimestamp = frame.timestamp
            clearCurrent()
            return null
        }
        val annexB = assemble(ordered, frame.codec)
        val hadLoss = frame.hadGapBefore
        val startSeq = firstSequence
        val endSeq = lastSequence
        expectedNextSequence = (endSeq + 1) and 0xffff
        lastFinalizedTimestamp = frame.timestamp
        clearCurrent()
        if (annexB == null || annexB.isEmpty()) {
            packetLossDetected = true
            droppedFrames++
            return null
        }
        val keyframe = scanKeyframe(annexB, frame.codec)
        if (!keyframe && hadLoss) {
            // 丢包后无法确认非关键帧可独立解码，丢弃并等待关键帧。
            packetLossDetected = true
            droppedFrames++
            return null
        }
        return AssembledVideoFrame(
            annexB = annexB,
            timestamp = frame.timestamp,
            codec = frame.codec,
            keyframe = keyframe,
            hadPacketLoss = hadLoss,
            firstSequence = startSeq,
            lastSequence = endSeq
        )
    }

    private fun assemble(payloads: List<ByteArray>, codec: VideoCodec): ByteArray? =
        if (codec == VideoCodec.HEVC) assembleHevc(payloads) else assembleH264(payloads)

    private fun assembleH264(payloads: List<ByteArray>): ByteArray? {
        if (payloads.isEmpty() || payloads.size > maxFragments) return null
        val out = ByteArrayOutputStream()
        var fuHeader = -1
        val start = AnnexB.START_CODE
        for (p in payloads) {
            if (p.isEmpty()) return null
            if ((p[0].toInt() and 0x80) != 0) return null
            val type = p[0].toInt() and 0x1f
            when {
                type in 1..23 -> {
                    if (!validH264Nal(p)) return null
                    if (out.size() + 4 + p.size > maxAccessUnit) return null
                    out.write(start)
                    out.write(p)
                }
                type == 24 -> {
                    if (p.size <= 1) return null
                    var offset = 1
                    var units = 0
                    while (offset < p.size) {
                        if (offset + 2 > p.size) return null
                        val len = p.readU16Be(offset)
                        offset += 2
                        if (len <= 0 || offset + len > p.size) return null
                        val nal = p.copyOfRange(offset, offset + len)
                        if (!validH264Nal(nal)) return null
                        if (out.size() + 4 + len > maxAccessUnit) return null
                        out.write(start)
                        out.write(nal)
                        offset += len
                        units++
                    }
                    if (units == 0) return null
                }
                type == 28 -> {
                    if (p.size < 3) return null
                    val flags = p[1].toInt() and 0xff
                    if ((flags and 0x20) != 0) return null // 保留位必须为 0
                    val fuType = flags and 0x1f
                    if (fuType == 0 || fuType >= 24) return null
                    val begin = (flags and 0x80) != 0
                    val end = (flags and 0x40) != 0
                    if (begin && end) return null
                    val header = (p[0].toInt() and 0xe0) or fuType
                    if (begin) {
                        if (fuHeader >= 0) return null
                        if (out.size() + 5 > maxAccessUnit) return null
                        out.write(start)
                        out.write(header)
                        fuHeader = header
                    } else {
                        if (fuHeader != header) return null
                    }
                    val payloadLen = p.size - 2
                    if (out.size() + payloadLen > maxAccessUnit) return null
                    out.write(p, 2, payloadLen)
                    if (end) {
                        if (fuHeader < 0) return null
                        fuHeader = -1
                    }
                }
                else -> return null
            }
        }
        if (fuHeader >= 0) return null
        return out.toByteArray()
    }

    private fun assembleHevc(payloads: List<ByteArray>): ByteArray? {
        if (payloads.isEmpty() || payloads.size > maxFragments) return null
        val out = ByteArrayOutputStream()
        var fragment = -1
        val start = AnnexB.START_CODE
        for (p in payloads) {
            val type = hevcType(p)
            if (type < 0 || type > 49 || p.size > maxAccessUnit) return null
            when {
                type == 49 -> {
                    if (p.size <= 3) return null
                    val flags = p[2].toInt() and 0xff
                    val fuType = flags and 0x3f
                    val begin = (flags and 0x80) != 0
                    val end = (flags and 0x40) != 0
                    val header = ((p[0].toInt() and 0x01) shl 8) or (fuType shl 9) or (p[1].toInt() and 0xff)
                    if (fuType >= 48 || (begin && end)) return null
                    if (begin) {
                        if (fragment >= 0) return null
                    } else {
                        if (fragment != header) return null
                    }
                    if (begin) {
                        if (out.size() + 6 > maxAccessUnit) return null
                        out.write(start)
                        out.write(header ushr 8)
                        out.write(header and 0xff)
                        fragment = header
                    }
                    val len = p.size - 3
                    if (out.size() + len > maxAccessUnit) return null
                    out.write(p, 3, len)
                    if (end) fragment = -1
                }
                fragment >= 0 -> return null
                type == 48 -> {
                    val layer = ((p[0].toInt() and 1) shl 5) or ((p[1].toInt() and 0xff) ushr 3)
                    val temporal = p[1].toInt() and 0x07
                    var pos = 2
                    var count = 0
                    var minLayer = 63
                    var minTemporal = 7
                    while (pos < p.size) {
                        if (p.size - pos < 2) return null
                        val len = p.readU16Be(pos)
                        pos += 2
                        if (len < 2 || len > p.size - pos || out.size() + 4 + len > maxAccessUnit) return null
                        val unit = p.copyOfRange(pos, pos + len)
                        if (!validHevcNal(unit)) return null
                        val unitLayer = ((unit[0].toInt() and 1) shl 5) or ((unit[1].toInt() and 0xff) ushr 3)
                        val unitTemporal = unit[1].toInt() and 0x07
                        if (unitLayer < minLayer) minLayer = unitLayer
                        if (unitTemporal < minTemporal) minTemporal = unitTemporal
                        out.write(start)
                        out.write(unit)
                        pos += len
                        count++
                    }
                    if (count < 2 || minLayer != layer || minTemporal != temporal) return null
                }
                else -> {
                    if (!validHevcNal(p)) return null
                    if (out.size() + 4 + p.size > maxAccessUnit) return null
                    out.write(start)
                    out.write(p)
                }
            }
        }
        if (fragment >= 0) return null
        return out.toByteArray()
    }

    private fun hevcType(nal: ByteArray): Int {
        if (nal.size < 2) return -1
        if ((nal[0].toInt() and 0x80) != 0) return -1
        if ((nal[1].toInt() and 0x07) == 0) return -1
        return (nal[0].toInt() ushr 1) and 0x3f
    }

    private fun validHevcNal(nal: ByteArray): Boolean {
        val type = hevcType(nal)
        if (type < 0 || type >= 48) return false
        return nal.size > 2 || type == 36 || type == 37
    }

    private fun validH264Nal(nal: ByteArray): Boolean {
        if (nal.isEmpty() || (nal[0].toInt() and 0x80) != 0) return false
        val type = nal[0].toInt() and 0x1f
        if (type <= 0 || type >= 24) return false
        return nal.size > 1 || type == 10 || type == 11
    }

    /** 扫描 Annex-B 访问单元中的 NAL 类型，判断是否包含 IDR/CRA 关键帧。 */
    private fun scanKeyframe(annexB: ByteArray, codec: VideoCodec): Boolean {
        for (nal in AnnexB.split(annexB)) {
            if (codec == VideoCodec.HEVC) {
                val type = hevcType(nal)
                if (type in 19..21) return true
            } else {
                if (nal.isEmpty()) continue
                val type = nal[0].toInt() and 0x1f
                if (type == 5) return true
            }
        }
        return false
    }

    private fun signed32(value: Long): Int = value.toInt()
}

/** Annex-B 起始码与 NAL 扫描工具。 */
object AnnexB {
    val START_CODE = byteArrayOf(0, 0, 0, 1)

    /** 拆分 Annex-B 中的 NAL 单元（去除起始码与末尾防竞争零字节）。 */
    fun split(annexB: ByteArray): List<ByteArray> {
        if (annexB.isEmpty()) return emptyList()
        val starts = mutableListOf<Int>()
        var i = 0
        while (i + 3 <= annexB.size) {
            if (annexB[i].toInt() == 0 && annexB[i + 1].toInt() == 0) {
                if (annexB[i + 2].toInt() == 1) {
                    starts += i
                    i += 3
                    continue
                }
                if (i + 3 < annexB.size && annexB[i + 2].toInt() == 0 && annexB[i + 3].toInt() == 1) {
                    starts += i
                    i += 4
                    continue
                }
            }
            i++
        }
        if (starts.isEmpty()) return emptyList()
        val units = mutableListOf<ByteArray>()
        for (index in starts.indices) {
            val start = starts[index]
            val codeLen = if (start + 3 < annexB.size && annexB[start + 2].toInt() == 1) 3 else 4
            val begin = start + codeLen
            val end = if (index + 1 < starts.size) starts[index + 1] else annexB.size
            if (end > begin) units += annexB.copyOfRange(begin, end)
        }
        return units
    }
}
