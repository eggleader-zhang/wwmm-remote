import AVFoundation
import Foundation

/// 基于 AVAudioEngine + OpusAudioDecoder 的 48kHz 双声道实时系统音频播放器。
/// - 所有 engine / playerNode / AVAudioSession 操作严格串行在 audioQueue，彻底杜绝并发 ObjC 异常崩溃；
/// - 维护 bufferGeneration 防止清空追赶后旧 buffer 回调扣减新计数值；
/// - 监听系统中断、路由变更与配置变更并自动恢复。
final class AudioPlayer {
    private let audioQueue = DispatchQueue(label: "com.wwmm.remote.ios.audio", qos: .userInteractive)
    private let stateLock = NSLock()
    private let decoder: OpusAudioDecoder?
    private let engine = AVAudioEngine()
    private let playerNode = AVAudioPlayerNode()
    private let format: AVAudioFormat
    private var started = false
    private var closed = false
    private var closeEnqueued = false
    private var pendingBuffers = 0
    private var bufferGeneration: UInt64 = 0
    private var lastSeq: UInt16?
    private var observers: [NSObjectProtocol] = []
    private static let maxQueuedBuffers = 5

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
        registerNotifications()
    }

    deinit {
        let tokens: [NSObjectProtocol]
        let needCleanup: Bool
        stateLock.lock()
        tokens = observers
        observers.removeAll()
        needCleanup = !closeEnqueued
        closeEnqueued = true
        stateLock.unlock()
        for token in tokens {
            NotificationCenter.default.removeObserver(token)
        }
        // deinit 期间严禁在异步闭包中强捕获 self（会导致对象复活 UAF 崩溃）。
        if needCleanup {
            let capturedEngine = engine
            let capturedPlayer = playerNode
            let capturedDecoder = decoder
            audioQueue.async {
                capturedPlayer.stop()
                capturedEngine.stop()
                try? AVAudioSession.sharedInstance().setActive(false, options: .notifyOthersOnDeactivation)
                capturedDecoder?.close()
            }
        }
    }

    @discardableResult
    func start() -> Bool {
        audioQueue.sync {
            guard !closed else { return false }
            if started { return true }
            let session = AVAudioSession.sharedInstance()
            do {
                try session.setCategory(.playback, mode: .default, options: [.mixWithOthers])
                try session.setActive(true)
                try engine.start()
                playerNode.play()
                started = true
                return true
            } catch {
                return false
            }
        }
    }

    func playPacket(_ opusData: Data, sequenceNumber: Int? = nil) {
        audioQueue.async { [weak self] in
            self?.enqueueOnAudioQueue(opusData, sequenceNumber: sequenceNumber)
        }
    }

    private func enqueueOnAudioQueue(_ opusData: Data, sequenceNumber: Int?) {
        guard started, !closed, let decoder = decoder else { return }

        // 过载时丢弃旧包并递增 generation，避免旧 completion 误扣新排队计数。
        if pendingBuffers >= Self.maxQueuedBuffers {
            playerNode.stop()
            playerNode.play()
            pendingBuffers = 0
            bufferGeneration &+= 1
        }

        if let seq = sequenceNumber {
            let cur = UInt16(truncatingIfNeeded: seq)
            if let prev = lastSeq {
                let gap = Int(cur &- prev)
                if gap == 0 || gap > 0x8000 { return }
                if gap == 2, let plcPcm = decoder.decode(Data()), !plcPcm.isEmpty {
                    schedulePcm16(plcPcm)
                }
            }
            lastSeq = cur
        }

        guard let pcm16 = decoder.decode(opusData), !pcm16.isEmpty else { return }
        schedulePcm16(pcm16)
    }

    private func schedulePcm16(_ pcm16: [Int16]) {
        guard started, !closed else { return }
        let channels = Int(ProtocolConstants.opusChannels)
        let frames = pcm16.count / channels
        guard frames > 0,
              let buf = AVAudioPCMBuffer(pcmFormat: format, frameCapacity: AVAudioFrameCount(frames)),
              let ch0 = buf.floatChannelData?[0],
              let ch1 = buf.floatChannelData?[1] else { return }
        buf.frameLength = AVAudioFrameCount(frames)
        let invScale: Float = 1.0 / 32768.0
        for i in 0..<frames {
            ch0[i] = Float(pcm16[i * 2]) * invScale
            ch1[i] = Float(pcm16[i * 2 + 1]) * invScale
        }
        pendingBuffers += 1
        let gen = bufferGeneration
        playerNode.scheduleBuffer(buf) { [weak self] in
            guard let self = self else { return }
            self.audioQueue.async {
                guard !self.closed, self.bufferGeneration == gen else { return }
                self.pendingBuffers = max(0, self.pendingBuffers - 1)
            }
        }
    }

    private func registerNotifications() {
        let nc = NotificationCenter.default
        observers.append(nc.addObserver(forName: AVAudioSession.interruptionNotification, object: nil, queue: nil) { [weak self] note in
            guard let self = self,
                  let typeVal = note.userInfo?[AVAudioSessionInterruptionTypeKey] as? UInt,
                  let type = AVAudioSession.InterruptionType(rawValue: typeVal) else { return }
            if type == .ended {
                let optVal = (note.userInfo?[AVAudioSessionInterruptionOptionKey] as? UInt) ?? 0
                if AVAudioSession.InterruptionOptions(rawValue: optVal).contains(.shouldResume) {
                    self.resumeEngine()
                }
            }
        })
        observers.append(nc.addObserver(forName: AVAudioSession.routeChangeNotification, object: nil, queue: nil) { [weak self] _ in
            self?.resumeEngine()
        })
        observers.append(nc.addObserver(forName: .AVAudioEngineConfigurationChange, object: engine, queue: nil) { [weak self] _ in
            self?.resumeEngine()
        })
    }

    private func resumeEngine() {
        audioQueue.async { [weak self] in
            guard let self = self, self.started, !self.closed else { return }
            do {
                try AVAudioSession.sharedInstance().setActive(true)
                if !self.engine.isRunning {
                    try self.engine.start()
                }
                if !self.playerNode.isPlaying {
                    self.playerNode.play()
                }
            } catch {
                // 系统中断期间可能暂不可重启，等待下次恢复通知重试。
            }
        }
    }

    func close() {
        stateLock.lock()
        let tokens = observers
        observers.removeAll()
        let shouldEnqueue = !closeEnqueued
        closeEnqueued = true
        stateLock.unlock()
        for token in tokens {
            NotificationCenter.default.removeObserver(token)
        }
        guard shouldEnqueue else { return }
        // 仅值捕获需停止/释放的成员对象，避免弱/强捕获 self 与析构竞态。
        let capturedEngine = engine
        let capturedPlayer = playerNode
        let capturedDecoder = decoder
        audioQueue.async { [weak self] in
            if let self = self {
                guard !self.closed else { return }
                self.closed = true
                let wasStarted = self.started
                self.started = false
                self.pendingBuffers = 0
                self.bufferGeneration &+= 1
                if wasStarted {
                    capturedPlayer.stop()
                    capturedEngine.stop()
                    try? AVAudioSession.sharedInstance().setActive(false, options: .notifyOthersOnDeactivation)
                }
            } else {
                capturedPlayer.stop()
                capturedEngine.stop()
                try? AVAudioSession.sharedInstance().setActive(false, options: .notifyOthersOnDeactivation)
            }
            capturedDecoder?.close()
        }
    }
}
