import AVFoundation
import Foundation

/// 基于 AVAudioEngine + OpusAudioDecoder 的 48kHz 双声道实时系统音频播放器。
final class AudioPlayer {
    private let lock = NSLock()
    private let decoder: OpusAudioDecoder?
    private let engine = AVAudioEngine()
    private let playerNode = AVAudioPlayerNode()
    private let format: AVAudioFormat
    private var started = false
    private var pendingBuffers = 0
    private static let maxQueuedBuffers = 12

    init?() {
        guard let fmt = AVAudioFormat(
            commonFormat: .pcmFormatFloat32,
            sampleRate: Double(ProtocolConstants.opusSampleRate),
            channels: AVAudioChannelCount(ProtocolConstants.opusChannels),
            interleaved: false
        ) else { return nil }
        self.format = fmt
        self.decoder = OpusAudioDecoder.create()
        guard self.decoder != nil else { return nil }
        engine.attach(playerNode)
        engine.connect(playerNode, to: engine.mainMixerNode, format: fmt)
    }

    deinit { close() }

    func start() {
        lock.lock()
        defer { lock.unlock() }
        guard !started else { return }
        let session = AVAudioSession.sharedInstance()
        try? session.setCategory(.playback, mode: .default, options: [.mixWithOthers])
        try? session.setActive(true)
        if (try? engine.start()) != nil {
            playerNode.play()
            started = true
        }
    }

    func playPacket(_ opusData: Data) {
        lock.lock()
        guard started, let decoder = decoder else {
            lock.unlock()
            return
        }
        if pendingBuffers >= Self.maxQueuedBuffers {
            lock.unlock()
            return
        }
        guard let pcm16 = decoder.decode(opusData), !pcm16.isEmpty else {
            lock.unlock()
            return
        }
        let channels = Int(ProtocolConstants.opusChannels)
        let frames = pcm16.count / channels
        guard frames > 0,
              let buf = AVAudioPCMBuffer(pcmFormat: format, frameCapacity: AVAudioFrameCount(frames)),
              let ch0 = buf.floatChannelData?[0],
              let ch1 = buf.floatChannelData?[1] else {
            lock.unlock()
            return
        }
        buf.frameLength = AVAudioFrameCount(frames)
        let invScale: Float = 1.0 / 32768.0
        for i in 0..<frames {
            ch0[i] = Float(pcm16[i * 2]) * invScale
            ch1[i] = Float(pcm16[i * 2 + 1]) * invScale
        }
        pendingBuffers += 1
        playerNode.scheduleBuffer(buf) { [weak self] in
            self?.lock.lock()
            self?.pendingBuffers = max(0, (self?.pendingBuffers ?? 1) - 1)
            self?.lock.unlock()
        }
        lock.unlock()
    }

    func close() {
        lock.lock()
        let wasStarted = started
        started = false
        pendingBuffers = 0
        lock.unlock()
        if wasStarted {
            playerNode.stop()
            engine.stop()
        }
        decoder?.close()
    }
}
