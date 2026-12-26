package com.wwmm.remote.core

import java.io.ByteArrayOutputStream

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
        // 协议固定使用一个扩展字，其他长度不能按 20 字节头解析。
        if (packet.readU16Be(14) != 1 || packet[16].toInt() != 0x10) return null
        val frameMarking = packet[17].toInt() and 0xff
        if ((frameMarking and 0x1f) != 0 || packet[18].toInt() != 0 || packet[19].toInt() != 0) return null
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
}

/** 一组 RTCP 通用重传请求。base 是首个缺失序号，mask 的第 i 位代表其后第 i+1 个包。 */
data class RtpNack(val base: Int, val mask: Int)

/**
 * 单路视频 RTP 重组器。
 *
 * 按 RTP 时间戳与序列号重组 H.264（Single NAL / STAP-A / FU-A）与
 * HEVC（Single NAL / AP / FU）为 Annex-B（`00 00 00 01` 起始码）访问单元。
 * 线程安全性：自身无锁，应在单一媒体接收协程内调用。
 */
class RtpVideoAssembler(
    private val maxAccessUnit: Int = 4 * 1024 * 1024,
    private val maxFragments: Int = 4096,
    private val nowMs: () -> Long = { System.nanoTime() / 1_000_000 }
) {
    private companion object {
        // 桌面端保留 100ms 发送历史。为补包留出一个往返，持续到达的大帧另设总时限。
        const val MAX_FRAMES = 8
        const val IDLE_MS = 65L
        const val MAX_AGE_MS = 180L
        // 直连冷启动时大关键帧可能需要多轮拥塞窗口增长，不能按普通帧总时长截断。
        const val KEYFRAME_IDLE_MS = 125L
        const val KEYFRAME_MAX_AGE_MS = 750L
        const val REORDER_MS = 4L
        const val NACK_INTERVAL_MS = 12L
        const val MAX_NACK_GROUPS = 4
    }

    private class PendingFrame(packet: ParsedVideoRtp, val arrived: Long) {
        val timestamp = packet.header.timestamp
        val codec = packet.codec
        val keyHint = packet.keyframeHint
        val parts = HashMap<Int, ByteArray>()
        var bytes = 0
        var lastPart = arrived
        private var endAt: Long? = null
        var invalid = false

        // 相对第一个到达的包做有符号序号展开，首片和末片都可以后到，也允许跨过 65535。
        private val anchor = packet.header.sequenceNumber
        private var low = 0
        private var high = 0
        var hasStart = false
        val hasEnd get() = endAt != null
        val first get() = (anchor + low) and 0xffff
        val last get() = (anchor + high) and 0xffff
        val complete get() = hasStart && hasEnd && parts.size == high - low + 1

        fun expired(now: Long, hasNext: Boolean): Boolean {
            val receivingKey = keyHint && !hasEnd && !hasNext
            if (now - lastPart >= (if (receivingKey) KEYFRAME_IDLE_MS else IDLE_MS)) return true
            if (!keyHint) return now - arrived >= MAX_AGE_MS
            if (now - arrived >= KEYFRAME_MAX_AGE_MS) return true
            // 大帧的末片晚于普通帧时限到达时，仍给在途补包一个有限的追赶窗口。
            val end = endAt ?: return false
            return now - arrived >= MAX_AGE_MS && now - end >= IDLE_MS
        }

        fun add(packet: ParsedVideoRtp, now: Long, maxFragments: Int, byteLimit: Int) {
            if (invalid) return
            val seq = packet.header.sequenceNumber
            val offset = (seq - anchor).toShort().toInt()
            val existing = parts[seq]
            if (packet.codec != codec || packet.keyframeHint != keyHint) {
                invalid = true
            } else if (existing != null) {
                // 重复包不能延长帧寿命，同一序号的内容或边界不一致则不能交付。
                invalid = !existing.contentEquals(packet.payload) ||
                    packet.firstFragment != (hasStart && seq == first) ||
                    packet.lastFragment != (hasEnd && seq == last)
            } else if (bytes + packet.payload.size > byteLimit ||
                maxOf(high, offset) - minOf(low, offset) >= maxFragments ||
                (packet.firstFragment && (hasStart || offset > low)) ||
                (packet.lastFragment && (hasEnd || offset < high)) ||
                (hasStart && offset < low) || (hasEnd && offset > high)
            ) {
                invalid = true
            } else {
                low = minOf(low, offset)
                high = maxOf(high, offset)
                hasStart = hasStart || packet.firstFragment
                if (packet.lastFragment) endAt = now
                parts[seq] = packet.payload
                bytes += packet.payload.size
                lastPart = now
            }
        }
    }

    private val pending = ArrayList<PendingFrame>(MAX_FRAMES + 1)
    private var expectedNextSequence: Int? = null
    private var lastFinalizedTimestamp: Long? = null
    private var lastNackMs: Long? = null
    private val byteLimit = maxAccessUnit + 3 * maxFragments

    val hasPendingFrames: Boolean get() = pending.isNotEmpty()

    /** 已经丢失参考图像，直到交付下一张完整关键帧才解除。 */
    var needsKeyframe: Boolean = false
        private set

    /** 仅在无法恢复时置位，正常乱序和已补齐的分片不触发关键帧请求。 */
    var packetLossDetected: Boolean = false
        private set

    var droppedFrames: Int = 0
        private set

    fun consumePacketLossFlag(): Boolean {
        val value = packetLossDetected
        packetLossDetected = false
        return value
    }

    /** 清空重组状态和旧反馈，保留累计丢帧数。 */
    fun reset() {
        pending.clear()
        expectedNextSequence = null
        lastFinalizedTimestamp = null
        lastNackMs = null
        needsKeyframe = false
        packetLossDetected = false
    }

    /** 逐包重组，在缺片补到时一次按序交付被阻塞的后续帧。 */
    fun push(packet: ByteArray): List<AssembledVideoFrame> {
        val parsed = RtpParser.parseVideoPacket(packet) ?: return emptyList()
        val timestamp = parsed.header.timestamp
        val finalized = lastFinalizedTimestamp
        if (finalized != null && signed32(timestamp - finalized) <= 0) return emptyList()
        val now = nowMs()
        val frame = pending.find { it.timestamp == timestamp } ?: PendingFrame(parsed, now).also {
            val pos = pending.indexOfFirst { other -> signed32(timestamp - other.timestamp) < 0 }
            pending.add(if (pos < 0) pending.size else pos, it)
        }
        if (!frame.expired(now, frame !== pending.last())) frame.add(parsed, now, maxFragments, byteLimit)
        return drain(now)
    }

    /** 无新包时也需要推进缺片超时。调用者与 push 共用同一个媒体接收协程。 */
    fun poll(): List<AssembledVideoFrame> = drain(nowMs())

    fun flush(): List<AssembledVideoFrame> = drain(nowMs(), flush = true)

    private fun drain(now: Long, flush: Boolean = false): List<AssembledVideoFrame> {
        if (pending.isEmpty()) return emptyList()
        var result: MutableList<AssembledVideoFrame>? = null
        while (pending.isNotEmpty()) {
            val f = pending.first()
            val gap = expectedNextSequence?.let { it != f.first } ?: false
            val ready = f.complete && !f.invalid
            // 后到的完整关键帧不依赖旧帧。其余情况给乱序和 NACK 留出时间，包括整帧迟到。
            val waiting = !ready || (gap && !f.keyHint && !needsKeyframe)
            if (waiting && !f.invalid && !flush && !f.expired(now, pending.size > 1) &&
                pending.size <= MAX_FRAMES && pending.sumOf { it.bytes } <= 2 * byteLimit &&
                pending.none { it !== f && it.keyHint && it.complete && !it.invalid }
            ) break

            pending.removeAt(0)
            lastFinalizedTimestamp = f.timestamp
            expectedNextSequence = if (f.hasEnd) (f.last + 1) and 0xffff else null
            if (ready && (f.keyHint || (!gap && !needsKeyframe))) {
                val ordered = List(f.parts.size) { f.parts.getValue((f.first + it) and 0xffff) }
                val data = assemble(ordered, f.codec)
                if (data != null && data.isNotEmpty() && scanKeyframe(data, f.codec) == f.keyHint) {
                    if (gap) packetLossDetected = true
                    if (result == null) result = mutableListOf()
                    result.add(AssembledVideoFrame(data, f.timestamp, f.codec, f.keyHint,
                        gap || needsKeyframe, f.first, f.last))
                    needsKeyframe = false
                    continue
                }
            }
            // 已丢失参考图像，持续接收普通帧也不能恢复；避免对每个依赖帧反复发 PLI。
            if (!needsKeyframe || f.keyHint) packetLossDetected = true
            needsKeyframe = true
            droppedFrames++
        }
        return result ?: emptyList()
    }

    /** 只为队首阻塞的帧请求补包。使用最新的缺口生成位图，避免已补齐的包被重复请求。 */
    fun consumeNacks(): List<RtpNack> {
        val f = pending.firstOrNull() ?: return emptyList()
        val now = nowMs()
        if (f.invalid || f.expired(now, pending.size > 1) || now - f.arrived < REORDER_MS ||
            (lastNackMs?.let { now - it < NACK_INTERVAL_MS } == true)
        ) return emptyList()
        // 缺首片时优先用上帧末序号推断；第一帧没有基准时，只回溯一个确定缺失的前序包。
        val prior = expectedNextSequence
        val start = when {
            prior != null && ((f.last - prior) and 0xffff) < maxFragments && !(f.hasStart && f.keyHint) -> prior
            !f.hasStart -> (f.first - 1) and 0xffff
            else -> f.first
        }
        var extent = (f.last - start) and 0xffff
        if (!f.hasEnd) {
            val next = pending.getOrNull(1)
            if (next != null && next.hasStart) {
                val span = (next.first - start) and 0xffff
                if (span in (extent + 1)..maxFragments) extent = span - 1
            } else if (now - f.lastPart >= REORDER_MS) {
                // 末片丢失且屏幕静止时没有下一帧可参照，至少还能确定紧邻的一包。
                extent++
            }
        }
        if (extent >= maxFragments || extent + 1 == f.parts.size) return emptyList()
        lastNackMs = now
        val requests = mutableListOf<RtpNack>()
        var i = 0
        while (i <= extent && requests.size < MAX_NACK_GROUPS) {
            val base = (start + i) and 0xffff
            if (base in f.parts) {
                i++
                continue
            }
            var mask = 0
            for (j in 1..minOf(16, extent - i)) {
                if (((base + j) and 0xffff) !in f.parts) mask = mask or (1 shl (j - 1))
            }
            requests.add(RtpNack(base, mask))
            i += 17
        }
        return requests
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
            if (fuHeader >= 0 && type != 28) return null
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
