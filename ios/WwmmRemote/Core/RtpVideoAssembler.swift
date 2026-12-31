import Foundation

/// 解析后的 RTP 头部。
struct RtpHeader {
    let payloadType: Int
    let marker: Bool
    let sequenceNumber: Int
    let timestamp: UInt32
    let ssrc: UInt32
}

/// 解析后的视频 RTP 报文。
struct ParsedVideoRtp {
    let header: RtpHeader
    let codec: VideoCodec
    let payload: Data
    let firstFragment: Bool
    let lastFragment: Bool
    let keyframeHint: Bool
}

/// 解析后的音频 RTP 报文。
struct ParsedAudioRtp {
    let header: RtpHeader
    let generation: UInt64
    let payload: Data
}

/// 重组完成的 Annex-B 访问单元。
struct AssembledVideoFrame {
    let annexB: Data
    let timestamp: UInt32
    let codec: VideoCodec
    let keyframe: Bool
    let hadPacketLoss: Bool
    let firstSequence: Int
    let lastSequence: Int
}

/// RTCP 通用 NACK 请求。
struct RtpNack: Equatable {
    let base: Int
    let mask: Int
}

/// 桌面端 RTP 报文解析（严格对齐 src/video_link.cpp 与 Android RtpParser）。
enum RtpParser {
    static let ptH264 = 96
    static let ptHevc = 97
    static let ptOpus = 111
    static let videoHeaderBytes = 20
    static let audioHeaderBytes = 20
    private static let extProfileOneByte: UInt16 = 0xBEDE

    static func parseVideoPacket(_ packet: Data) -> ParsedVideoRtp? {
        guard packet.count > videoHeaderBytes else { return nil }
        let s = packet.startIndex
        let b0 = packet[s]
        guard (b0 >> 6) == 2, (b0 & 0x20) == 0, (b0 & 0x10) != 0, (b0 & 0x0F) == 0 else { return nil }
        let b1 = packet[s + 1]
        let pt = Int(b1 & 0x7F)
        let codec: VideoCodec
        switch pt {
        case ptH264: codec = .h264
        case ptHevc: codec = .hevc
        default: return nil
        }
        let marker = (b1 & 0x80) != 0
        guard packet.readU16BE(12) == extProfileOneByte,
              packet.readU16BE(14) == 1,
              packet[s + 16] == 0x10 else { return nil }
        let fm = packet[s + 17]
        guard (fm & 0x1F) == 0, packet[s + 18] == 0, packet[s + 19] == 0 else { return nil }
        let first = (fm & 0x80) != 0
        let last = (fm & 0x40) != 0
        let keyHint = (fm & 0x20) != 0
        guard last == marker else { return nil }
        let ssrc = packet.readU32BE(8)
        guard ssrc == ProtocolConstants.videoSsrc else { return nil }
        let header = RtpHeader(
            payloadType: pt,
            marker: marker,
            sequenceNumber: Int(packet.readU16BE(2)),
            timestamp: packet.readU32BE(4),
            ssrc: ssrc
        )
        return ParsedVideoRtp(
            header: header,
            codec: codec,
            payload: packet.subdata(in: (s + videoHeaderBytes)..<packet.endIndex),
            firstFragment: first,
            lastFragment: last,
            keyframeHint: keyHint
        )
    }

    static func parseAudioPacket(_ packet: Data) -> ParsedAudioRtp? {
        guard packet.count > audioHeaderBytes else { return nil }
        let s = packet.startIndex
        let b0 = packet[s]
        guard (b0 >> 6) == 2, (b0 & 0x20) == 0, (b0 & 0x10) == 0, (b0 & 0x0F) == 0 else { return nil }
        let b1 = packet[s + 1]
        guard Int(b1 & 0x7F) == ptOpus else { return nil }
        let ssrc = packet.readU32BE(8)
        guard ssrc == ProtocolConstants.audioSsrc else { return nil }
        let header = RtpHeader(
            payloadType: ptOpus,
            marker: (b1 & 0x80) != 0,
            sequenceNumber: Int(packet.readU16BE(2)),
            timestamp: packet.readU32BE(4),
            ssrc: ssrc
        )
        return ParsedAudioRtp(
            header: header,
            generation: packet.readU64BE(12),
            payload: packet.subdata(in: (s + audioHeaderBytes)..<packet.endIndex)
        )
    }
}

/// 单路视频 RTP 重组器：将 H.264 / HEVC 分片按序号重组为 Annex-B 访问单元。
final class RtpVideoAssembler {
    private static let startCode = Data([0, 0, 0, 1])
    private static let maxFrames = 8
    private static let idleMs: Int64 = 65
    private static let maxAgeMs: Int64 = 180
    private static let keyframeIdleMs: Int64 = 125
    private static let keyframeMaxAgeMs: Int64 = 750
    private static let reorderMs: Int64 = 4
    private static let nackIntervalMs: Int64 = 12
    private static let maxNackGroups = 4

    private final class PendingFrame {
        let timestamp: UInt32
        let codec: VideoCodec
        let keyHint: Bool
        let arrived: Int64
        var parts: [Int: Data] = [:]
        var bytes = 0
        var lastPart: Int64
        var endAt: Int64?
        var invalid = false

        private let anchor: Int
        private var low = 0
        private var high = 0
        var hasStart = false
        var hasEnd: Bool { endAt != nil }
        var first: Int { (anchor + low) & 0xFFFF }
        var last: Int { (anchor + high) & 0xFFFF }
        var complete: Bool { hasStart && hasEnd && parts.count == high - low + 1 }

        init(packet: ParsedVideoRtp, arrived: Int64) {
            self.timestamp = packet.header.timestamp
            self.codec = packet.codec
            self.keyHint = packet.keyframeHint
            self.arrived = arrived
            self.lastPart = arrived
            self.anchor = packet.header.sequenceNumber
        }

        func expired(now: Int64, hasNext: Bool) -> Bool {
            let receivingKey = keyHint && !hasEnd && !hasNext
            if now - lastPart >= (receivingKey ? keyframeIdleMs : idleMs) { return true }
            if !keyHint { return now - arrived >= maxAgeMs }
            if now - arrived >= keyframeMaxAgeMs { return true }
            guard let end = endAt else { return false }
            return now - arrived >= maxAgeMs && now - end >= idleMs
        }

        func add(_ packet: ParsedVideoRtp, now: Int64, maxFragments: Int, byteLimit: Int) {
            guard !invalid else { return }
            let seq = packet.header.sequenceNumber
            let offset = Int(Int16(bitPattern: UInt16(truncatingIfNeeded: seq - anchor)))
            if packet.codec != codec || packet.keyframeHint != keyHint {
                invalid = true
                return
            }
            if let existing = parts[seq] {
                invalid = existing != packet.payload
                    || packet.firstFragment != (hasStart && seq == first)
                    || packet.lastFragment != (hasEnd && seq == last)
                return
            }
            if bytes + packet.payload.count > byteLimit
                || max(high, offset) - min(low, offset) >= maxFragments
                || (packet.firstFragment && (hasStart || offset > low))
                || (packet.lastFragment && (hasEnd || offset < high))
                || (hasStart && offset < low)
                || (hasEnd && offset > high) {
                invalid = true
                return
            }
            low = min(low, offset)
            high = max(high, offset)
            hasStart = hasStart || packet.firstFragment
            if packet.lastFragment { endAt = now }
            parts[seq] = packet.payload
            bytes += packet.payload.count
            lastPart = now
        }
    }

    private let maxAccessUnit: Int
    private let maxFragments: Int
    private let byteLimit: Int
    private let nowMs: () -> Int64
    private var pending: [PendingFrame] = []
    private var expectedNextSequence: Int?
    private var lastFinalizedTimestamp: UInt32?
    private var lastNackMs: Int64?

    private(set) var needsKeyframe = false
    private(set) var packetLossDetected = false
    private(set) var droppedFrames = 0

    init(
        maxAccessUnit: Int = 4 * 1024 * 1024,
        maxFragments: Int = 4096,
        nowMs: @escaping () -> Int64 = { Int64(DispatchTime.now().uptimeNanoseconds / 1_000_000) }
    ) {
        self.maxAccessUnit = maxAccessUnit
        self.maxFragments = maxFragments
        self.byteLimit = maxAccessUnit + 3 * maxFragments
        self.nowMs = nowMs
    }

    func consumePacketLossFlag() -> Bool {
        let value = packetLossDetected
        packetLossDetected = false
        return value
    }

    func reset() {
        pending.removeAll()
        expectedNextSequence = nil
        lastFinalizedTimestamp = nil
        lastNackMs = nil
        needsKeyframe = false
        packetLossDetected = false
    }

    func push(_ packet: Data) -> [AssembledVideoFrame] {
        guard let parsed = RtpParser.parseVideoPacket(packet) else { return [] }
        let ts = parsed.header.timestamp
        if let finalized = lastFinalizedTimestamp, Int32(bitPattern: ts &- finalized) <= 0 {
            return []
        }
        let now = nowMs()
        let frame: PendingFrame
        if let existing = pending.first(where: { $0.timestamp == ts }) {
            frame = existing
        } else {
            frame = PendingFrame(packet: parsed, arrived: now)
            if let idx = pending.firstIndex(where: { Int32(bitPattern: ts &- $0.timestamp) < 0 }) {
                pending.insert(frame, at: idx)
            } else {
                pending.append(frame)
            }
        }
        if !frame.expired(now: now, hasNext: frame !== pending.last) {
            frame.add(parsed, now: now, maxFragments: maxFragments, byteLimit: byteLimit)
        }
        return drain(now: now, flush: false)
    }

    func poll() -> [AssembledVideoFrame] {
        drain(now: nowMs(), flush: false)
    }

    func consumeNacks() -> [RtpNack] {
        guard let f = pending.first else { return [] }
        let now = nowMs()
        if f.invalid || f.expired(now: now, hasNext: pending.count > 1) || now - f.arrived < Self.reorderMs {
            return []
        }
        if let last = lastNackMs, now - last < Self.nackIntervalMs { return [] }
        let start: Int
        if let prior = expectedNextSequence, ((f.last - prior) & 0xFFFF) < maxFragments, !(f.hasStart && f.keyHint) {
            start = prior
        } else if !f.hasStart {
            start = (f.first - 1) & 0xFFFF
        } else {
            start = f.first
        }
        var extent = (f.last - start) & 0xFFFF
        if !f.hasEnd {
            if pending.count > 1 && pending[1].hasStart {
                let span = (pending[1].first - start) & 0xFFFF
                if span > extent && span <= maxFragments { extent = span - 1 }
            } else if now - f.lastPart >= Self.reorderMs {
                extent += 1
            }
        }
        guard extent < maxFragments, extent + 1 != f.parts.count else { return [] }
        lastNackMs = now
        var requests: [RtpNack] = []
        var i = 0
        while i <= extent && requests.count < Self.maxNackGroups {
            let base = (start + i) & 0xFFFF
            if f.parts[base] != nil {
                i += 1
                continue
            }
            var mask = 0
            let upper = min(16, extent - i)
            if upper >= 1 {
                for j in 1...upper {
                    if f.parts[(base + j) & 0xFFFF] == nil {
                        mask |= (1 << (j - 1))
                    }
                }
            }
            requests.append(RtpNack(base: base, mask: mask))
            i += 17
        }
        return requests
    }

    private func drain(now: Int64, flush: Bool) -> [AssembledVideoFrame] {
        guard !pending.isEmpty else { return [] }
        var output: [AssembledVideoFrame] = []
        while let f = pending.first {
            let gap = expectedNextSequence.map { $0 != f.first } ?? false
            let ready = f.complete && !f.invalid
            let waiting = !ready || (gap && !f.keyHint && !needsKeyframe)
            let totalBytes = pending.reduce(0) { $0 + $1.bytes }
            let hasLaterCompleteKey = pending.dropFirst().contains { $0.keyHint && $0.complete && !$0.invalid }
            if waiting && !f.invalid && !flush && !f.expired(now: now, hasNext: pending.count > 1)
                && pending.count <= Self.maxFrames && totalBytes <= 2 * byteLimit && !hasLaterCompleteKey {
                break
            }
            pending.removeFirst()
            lastFinalizedTimestamp = f.timestamp
            expectedNextSequence = f.hasEnd ? ((f.last + 1) & 0xFFFF) : nil
            if ready && (f.keyHint || (!gap && !needsKeyframe)) {
                let ordered = (0..<f.parts.count).compactMap { f.parts[(f.first + $0) & 0xFFFF] }
                if let annexB = assemble(ordered, codec: f.codec), !annexB.isEmpty, scanKeyframe(annexB, codec: f.codec) == f.keyHint {
                    if gap { packetLossDetected = true }
                    output.append(AssembledVideoFrame(
                        annexB: annexB,
                        timestamp: f.timestamp,
                        codec: f.codec,
                        keyframe: f.keyHint,
                        hadPacketLoss: gap || needsKeyframe,
                        firstSequence: f.first,
                        lastSequence: f.last
                    ))
                    needsKeyframe = false
                    continue
                }
            }
            if !needsKeyframe || f.keyHint { packetLossDetected = true }
            needsKeyframe = true
            droppedFrames += 1
        }
        return output
    }

    private func assemble(_ payloads: [Data], codec: VideoCodec) -> Data? {
        codec == .hevc ? assembleHevc(payloads) : assembleH264(payloads)
    }

    private func assembleH264(_ payloads: [Data]) -> Data? {
        guard !payloads.isEmpty, payloads.count <= maxFragments else { return nil }
        var out = Data()
        let estimated = payloads.reduce(0) { $0 + $1.count + 4 }
        out.reserveCapacity(min(estimated, maxAccessUnit))
        var fuHeader = -1
        for p in payloads {
            guard !p.isEmpty else { return nil }
            let p0 = p[p.startIndex]
            guard (p0 & 0x80) == 0 else { return nil }
            let type = Int(p0 & 0x1F)
            if fuHeader >= 0 && type != 28 { return nil }
            if (1...23).contains(type) {
                guard validH264Nal(p), out.count + 4 + p.count <= maxAccessUnit else { return nil }
                out.append(Self.startCode)
                out.append(p)
            } else if type == 24 {
                guard p.count > 1 else { return nil }
                var offset = 1
                var units = 0
                while offset < p.count {
                    guard offset + 2 <= p.count else { return nil }
                    let len = Int(p.readU16BE(offset))
                    offset += 2
                    guard len > 0, offset + len <= p.count else { return nil }
                    let nal = p.subdata(in: (p.startIndex + offset)..<(p.startIndex + offset + len))
                    guard validH264Nal(nal), out.count + 4 + len <= maxAccessUnit else { return nil }
                    out.append(Self.startCode)
                    out.append(nal)
                    offset += len
                    units += 1
                }
                guard units > 0 else { return nil }
            } else if type == 28 {
                guard p.count >= 3 else { return nil }
                let flags = p[p.startIndex + 1]
                guard (flags & 0x20) == 0 else { return nil }
                let fuType = Int(flags & 0x1F)
                guard fuType != 0, fuType < 24 else { return nil }
                let begin = (flags & 0x80) != 0
                let end = (flags & 0x40) != 0
                guard !(begin && end) else { return nil }
                let header = Int((p0 & 0xE0) | UInt8(fuType))
                if begin {
                    guard fuHeader < 0, out.count + 5 <= maxAccessUnit else { return nil }
                    out.append(Self.startCode)
                    out.append(UInt8(header))
                    fuHeader = header
                } else {
                    guard fuHeader == header else { return nil }
                }
                let payload = p.subdata(in: (p.startIndex + 2)..<p.endIndex)
                guard out.count + payload.count <= maxAccessUnit else { return nil }
                out.append(payload)
                if end { fuHeader = -1 }
            } else {
                return nil
            }
        }
        return fuHeader >= 0 ? nil : out
    }

    private func assembleHevc(_ payloads: [Data]) -> Data? {
        guard !payloads.isEmpty, payloads.count <= maxFragments else { return nil }
        var out = Data()
        let estimated = payloads.reduce(0) { $0 + $1.count + 4 }
        out.reserveCapacity(min(estimated, maxAccessUnit))
        var fragment = -1
        for p in payloads {
            let type = hevcType(p)
            guard type >= 0, type <= 49, p.count <= maxAccessUnit else { return nil }
            if type == 49 {
                guard p.count > 3 else { return nil }
                let p0 = p[p.startIndex]
                let p1 = p[p.startIndex + 1]
                let flags = p[p.startIndex + 2]
                let fuType = Int(flags & 0x3F)
                let begin = (flags & 0x80) != 0
                let end = (flags & 0x40) != 0
                let header = (Int(p0 & 0x01) << 8) | (fuType << 9) | Int(p1)
                guard fuType < 48, !(begin && end) else { return nil }
                if begin {
                    guard fragment < 0, out.count + 6 <= maxAccessUnit else { return nil }
                    out.append(Self.startCode)
                    out.append(UInt8((header >> 8) & 0xFF))
                    out.append(UInt8(header & 0xFF))
                    fragment = header
                } else {
                    guard fragment == header else { return nil }
                }
                let body = p.subdata(in: (p.startIndex + 3)..<p.endIndex)
                guard out.count + body.count <= maxAccessUnit else { return nil }
                out.append(body)
                if end { fragment = -1 }
            } else if fragment >= 0 {
                return nil
            } else if type == 48 {
                let apLayer = ((Int(p[p.startIndex]) & 0x01) << 5) | (Int(p[p.startIndex + 1]) >> 3)
                let apTemporal = Int(p[p.startIndex + 1]) & 0x07
                var minLayer = Int.max
                var minTemporal = Int.max
                var pos = 2
                var count = 0
                while pos < p.count {
                    guard p.count - pos >= 2 else { return nil }
                    let len = Int(p.readU16BE(pos))
                    pos += 2
                    guard len >= 2, len <= p.count - pos, out.count + 4 + len <= maxAccessUnit else { return nil }
                    let unit = p.subdata(in: (p.startIndex + pos)..<(p.startIndex + pos + len))
                    guard validHevcNal(unit) else { return nil }
                    let layer = ((Int(unit[unit.startIndex]) & 0x01) << 5) | (Int(unit[unit.startIndex + 1]) >> 3)
                    let temporal = Int(unit[unit.startIndex + 1]) & 0x07
                    minLayer = min(minLayer, layer)
                    minTemporal = min(minTemporal, temporal)
                    out.append(Self.startCode)
                    out.append(unit)
                    pos += len
                    count += 1
                }
                guard count >= 2, minLayer == apLayer, minTemporal == apTemporal else { return nil }
            } else {
                guard validHevcNal(p), out.count + 4 + p.count <= maxAccessUnit else { return nil }
                out.append(Self.startCode)
                out.append(p)
            }
        }
        return fragment >= 0 ? nil : out
    }

    private func validH264Nal(_ nal: Data) -> Bool {
        guard !nal.isEmpty else { return false }
        let b = nal[nal.startIndex]
        guard (b & 0x80) == 0 else { return false }
        let t = Int(b & 0x1F)
        guard t > 0, t < 24 else { return false }
        return nal.count > 1 || t == 10 || t == 11
    }

    private func hevcType(_ nal: Data) -> Int {
        guard nal.count >= 2 else { return -1 }
        let b0 = nal[nal.startIndex]
        let b1 = nal[nal.startIndex + 1]
        guard (b0 & 0x80) == 0, (b1 & 0x07) != 0 else { return -1 }
        return Int((b0 >> 1) & 0x3F)
    }

    private func validHevcNal(_ nal: Data) -> Bool {
        let t = hevcType(nal)
        guard t >= 0, t < 48 else { return false }
        return nal.count > 2 || t == 36 || t == 37
    }

    private func scanKeyframe(_ annexB: Data, codec: VideoCodec) -> Bool {
        var hasVcl = false
        var hasKey = false
        var hasVps = false
        var hasSps = false
        var hasPps = false
        for nal in AnnexB.split(annexB) {
            if codec == .hevc {
                let t = hevcType(nal)
                if t == 32 { hasVps = true }
                else if t == 33 { hasSps = true }
                else if t == 34 { hasPps = true }
                else if (0...31).contains(t) {
                    hasVcl = true
                    if (19...21).contains(t) { hasKey = true }
                }
            } else if let b = nal.first {
                let t = Int(b & 0x1F)
                if t == 7 { hasSps = true }
                else if t == 8 { hasPps = true }
                else if (1...5).contains(t) {
                    hasVcl = true
                    if t == 5 { hasKey = true }
                }
            }
        }
        guard hasVcl, hasKey else { return false }
        return codec == .hevc ? (hasVps && hasSps && hasPps) : (hasSps && hasPps)
    }
}

/// Annex-B 起始码拆分工具（基于 UnsafeRawBufferPointer 扫描降低临时数组分配）。
enum AnnexB {
    static func split(_ annexB: Data) -> [Data] {
        guard annexB.count >= 4 else { return [] }
        return annexB.withUnsafeBytes { raw in
            let count = raw.count
            var starts: [(offset: Int, codeLen: Int)] = []
            var i = 0
            while i + 3 <= count {
                if raw[i] == 0 && raw[i + 1] == 0 {
                    if raw[i + 2] == 1 {
                        starts.append((i, 3))
                        i += 3
                        continue
                    }
                    if i + 3 < count && raw[i + 2] == 0 && raw[i + 3] == 1 {
                        starts.append((i, 4))
                        i += 4
                        continue
                    }
                }
                i += 1
            }
            guard !starts.isEmpty else { return [] }
            var units: [Data] = []
            units.reserveCapacity(starts.count)
            let base = annexB.startIndex
            for idx in starts.indices {
                let begin = base + starts[idx].offset + starts[idx].codeLen
                let end = idx + 1 < starts.count ? (base + starts[idx + 1].offset) : annexB.endIndex
                if end > begin {
                    units.append(annexB[begin..<end])
                }
            }
            return units
        }
    }
}
