import Combine
import Foundation
import UIKit

/// 端到端远控会话控制器：
/// - 优先局域网 `"WMV3"` TCP + TLS 1.3 RPK + UDP 媒体直连（3.5 秒超时，仅限已配对设备）；
/// - 失败且账号设备在线时自动降级到 Go `NetworkBridge` 公网通道（P2P 直连 / 固定端口直连 / 加密中继）；
/// - 控制通道 TLS 读写严格串行在 `controlQueue`，媒体重组与解码严格串行在 `mediaQueue`，杜绝跨线程竞争与主线程阻塞；
/// - 完整支持访问密码、强制接管、多显示器切换、画质/帧率/H.265/码率上限调节、系统音频（含 generation 校验）、CapsLock 状态同步、首帧恢复与 RTCP 报告；
/// - 退出时先 `shutdown` 再释放所有 TLS/SRTP/Socket/VideoToolbox/AudioPlayer 资源。
final class RemoteSessionController: ObservableObject, NetworkBridgeListener {
    private static let lanTimeoutMs = 3500
    private static let wanConnectTimeoutSec: TimeInterval = 20
    private static let wanTlsTimeoutSec: TimeInterval = 10
    private static let waitingTimeoutSec: TimeInterval = 45
    private static let authTimeoutSec: TimeInterval = 60
    private static let lanHeartbeatTimeoutSec: TimeInterval = 4.5
    private static let wanDirectHeartbeatTimeoutSec: TimeInterval = 4.5
    private static let wanRelayHeartbeatTimeoutSec: TimeInterval = 14.0
    private static let maxControlClearBufferBytes = 98304
    private static let maxAnnouncedDisplays = 32
    private static let pointerSettleDelaySec: TimeInterval = 0.035

    let frameStore = VideoFrameStore()

    @Published private(set) var uiState = RemoteSessionUiState()
    @Published private(set) var cursorNormalized = CGPoint(x: 0.5, y: 0.5)
    @Published var toastMessage: String?

    private let identityStore: DeviceIdentityStore
    private let networkBridge: NetworkBridge
    private let workQueue = DispatchQueue(label: "com.wwmm.remote.ios.session", qos: .userInteractive)
    // 所有控制通道 TLS 读写、缓冲解析与 socket 发送统一串行化，防止 TLS 记录交错损坏与主线程阻塞。
    private let controlQueue = DispatchQueue(label: "com.wwmm.remote.ios.control", qos: .userInteractive)
    // 媒体重组、VideoToolbox 解码与切屏 IDR 边界状态严格串行化。
    private let mediaQueue = DispatchQueue(label: "com.wwmm.remote.ios.media", qos: .userInteractive)
    private let lock = NSLock()

    /// 预注册的单次异步等待槽位，彻底消除“事件先于 continuation 注册”导致的超时竞态。
    private final class SingleShotSlot<T> {
        private let lock = NSLock()
        private var resolved = false
        private var value: T?
        private var waiter: CheckedContinuation<T, Never>?

        func resolve(_ result: T) {
            lock.lock()
            guard !resolved else {
                lock.unlock()
                return
            }
            resolved = true
            if let cont = waiter {
                waiter = nil
                lock.unlock()
                cont.resume(returning: result)
            } else {
                value = result
                lock.unlock()
            }
        }

        func wait() async -> T {
            await withCheckedContinuation { cont in
                lock.lock()
                if resolved, let val = value {
                    value = nil
                    lock.unlock()
                    cont.resume(returning: val)
                } else {
                    waiter = cont
                    lock.unlock()
                }
            }
        }
    }

    /// 带引用计数的托管文件描述符：仅当读线程与所有写路径都退出后才真正执行 Darwin.close，彻底消除 FD 复用竞态。
    private final class ManagedFd {
        private let lock = NSLock()
        let raw: Int32
        private var refCount = 1
        private var shutdownDone = false

        init(raw: Int32) {
            self.raw = raw
        }

        func acquire() -> Int32? {
            lock.lock()
            defer { lock.unlock() }
            guard !shutdownDone, refCount > 0, raw >= 0 else { return nil }
            refCount += 1
            return raw
        }

        func retainForReader() -> Bool {
            lock.lock()
            defer { lock.unlock() }
            guard refCount > 0, raw >= 0 else { return false }
            refCount += 1
            return true
        }

        func release() {
            var shouldClose = false
            lock.lock()
            refCount -= 1
            if refCount == 0 {
                shouldClose = true
            }
            lock.unlock()
            if shouldClose {
                BsdSocket.close(raw)
            }
        }

        func shutdownAndReleaseOwner() {
            var doShutdown = false
            var shouldClose = false
            lock.lock()
            if !shutdownDone {
                shutdownDone = true
                doShutdown = true
            }
            refCount -= 1
            if refCount == 0 {
                shouldClose = true
            }
            lock.unlock()
            if doShutdown {
                BsdSocket.shutdown(raw)
            }
            if shouldClose {
                BsdSocket.close(raw)
            }
        }
    }

    // 会话级上下文（受 lock 保护跨线程读取）
    private var sessionEpoch: UInt64 = 0
    private var stopRequested = false
    private var sessionPhase: SessionPhase = .idle
    private var currentDevice: MergedDevice?
    private var currentViewOnly = false
    private var interactive = false
    private var internet = false
    private var routeKind: ConnectionRouteKind = .lanDirect
    private var wanSid: String?
    private var wanBinding: Data?
    private var wanBindBytes: Data?
    private var wanAwaitBind = false
    private var wanConnectedSlot: SingleShotSlot<ConnectedCall?>?
    private var wanAuthSlot: SingleShotSlot<Bool>?

    private var controlFdHandle: ManagedFd?
    private var udpFdHandle: ManagedFd?
    private var remoteHost = ""
    private var remoteScopeId: UInt32 = 0
    private var remoteUdpPort = 0
    private var controlTls: TlsRpkSession?
    private var controlClearBuffer = Data()
    private var controlAuthenticated = false
    private var videoSrtp: SrtpSession?
    private var feedbackSrtp: SrtpSession?
    private var audioSrtp: SrtpSession?
    private var videoDecoder: VideoDecoder?
    private var audioPlayer: AudioPlayer?
    private let assembler = RtpVideoAssembler()

    // 协商参数与统计
    private var requestedVersion = RemoteProtocol.optionsVersion23
    private var expectedFormatLimit: VideoFormat = .avc420
    private var negotiatedFormatLimit: VideoFormat = .avc420
    private var activeFormat: VideoFormat = .avc420
    private var expectedQualityLimit: VideoQuality = .fullHD
    private var negotiatedQualityLimit: VideoQuality = .fullHD
    private var expectedFrameRateLimit = 60
    private var negotiatedFrameRateLimit = 60
    private var extendedDesktop = false
    private var richMedia = false
    private var adaptiveVideo = false
    private var macKeyboardProtocol = false
    private var rttProtocol = false
    private var frameRateProtocol = false
    private var codecProtocol = false
    private var cursorShapeProtocol = false
    private var capsLockProtocol = false
    private var bitrateControlSupported = false
    private var bitrateLimitMbps = 0
    private var appliedInitialBitrateLimit = false
    private var peerOs = 0
    private var localSoundId: UInt32 = 0
    private var peerSoundId: UInt32 = 0
    private var displayReady = true
    private var needDisplayIdr = false
    private var displayBoundary: Int32 = 0
    private var listingDisplays = false
    private var announcedDisplays: [RemoteDisplay] = []
    private var selectedDisplayId: UInt64?

    // 输入与指针围栏状态（受 lock 保护，确保与按键/滚轮边界严格一致）
    private var inputSeq: UInt32 = 0
    private var moveFence: UInt32 = 0
    private var latestCursor = CGPoint(x: 0.5, y: 0.5)
    private var pointerSettleItem: DispatchWorkItem?
    private var hasPendingPointerMove = false

    // 计时与媒体统计
    private var lastSeenAt: TimeInterval = 0
    private var lastKeepaliveAt: TimeInterval = 0
    private var lastRttAt: TimeInterval = 0
    private var lastStatsAt: TimeInterval = 0
    private var lastReportAt: TimeInterval = 0
    private var lastFirstFramePliAt: TimeInterval = 0
    private var firstFrameReceived = false
    private var firstFramePliAttempts = 0
    private var phaseDeadlineAt: TimeInterval = 0
    private var rttSequence: UInt32 = 0
    private var pendingRttToken: UInt32 = 0
    private var pendingRttSentAt: TimeInterval = 0
    private var framesCount = 0
    private var bytesCount = 0
    private var highestVideoSeq: UInt32 = 0
    private var droppedFramesSnapshot = 0
    private var lastDecodedTimestamp: UInt32?
    private var maintenanceTimer: DispatchSourceTimer?
    private var assemblerPollTimer: DispatchSourceTimer?
    private var lastAuthMode = ""
    private var authRetryUsed = false
    private var pendingSubmitPassword: String?
    private var pendingRememberPassword = false

    init(identityStore: DeviceIdentityStore, networkBridge: NetworkBridge) {
        self.identityStore = identityStore
        self.networkBridge = networkBridge
        networkBridge.addListener(self)
    }

    deinit {
        networkBridge.removeListener(self)
        disconnectInternal(notifyRemote: false, finalPhase: nil)
    }

    // ============================ 对外控制入口 ============================

    func connect(to device: MergedDevice, viewOnly: Bool = false, forceTakeover: Bool = false) {
        disconnectInternal(notifyRemote: false, finalPhase: nil)
        let prefs = identityStore.snapshot().preferences

        lock.lock()
        sessionEpoch &+= 1
        let epoch = sessionEpoch
        resetSessionFieldsLocked()
        stopRequested = false
        sessionPhase = .connecting
        currentDevice = device
        currentViewOnly = viewOnly
        interactive = !viewOnly
        latestCursor = CGPoint(x: 0.5, y: 0.5)
        lock.unlock()

        DispatchQueue.main.async { self.cursorNormalized = CGPoint(x: 0.5, y: 0.5) }
        publishState { s in
            s = RemoteSessionUiState(
                phase: .connecting,
                routeKind: .lanDirect,
                stats: SessionMetrics(
                    routeKind: .lanDirect,
                    quality: prefs.preferredQuality,
                    frameRate: supportedFrameRates.contains(prefs.preferredFps) ? prefs.preferredFps : 60
                ).sanitized(),
                viewOnly: viewOnly,
                touchMode: prefs.defaultTouchMode,
                clipboardSyncEnabled: false,
                deviceName: device.name
            )
        }

        workQueue.async { [weak self] in
            self?.runSession(device: device, viewOnly: viewOnly, forceTakeover: forceTakeover, epoch: epoch)
        }
    }

    func reconnect(forceTakeover: Bool = false) {
        lock.lock()
        let dev = currentDevice
        let vo = currentViewOnly
        lock.unlock()
        guard let device = dev else { return }
        connect(to: device, viewOnly: vo, forceTakeover: forceTakeover)
    }

    func disconnect() {
        disconnectInternal(notifyRemote: true, finalPhase: .idle)
    }

    func submitAccessPassword(_ password: String, remember: Bool) {
        lock.lock()
        let phase = sessionPhase
        let mode = lastAuthMode
        lock.unlock()
        guard case .passwordRequired = phase else { return }
        guard !password.isEmpty, let msg = RemoteProtocol.buildAuthResponse(password) else { return }
        // 仅暂存密码，待进入 viewing 校验通过后再决定落盘或清除，避免错误密码污染 Keychain。
        lock.lock()
        pendingSubmitPassword = (mode == AccessModes.fixedPassword) ? password : nil
        pendingRememberPassword = remember && (mode == AccessModes.fixedPassword)
        phaseDeadlineAt = nowSec() + Self.waitingTimeoutSec
        sessionPhase = .waitingApproval
        lock.unlock()
        sendControlFrame(msg)
        publishState { $0.phase = .waitingApproval }
    }

    func setTouchMode(_ mode: TouchMode) {
        publishState { $0.touchMode = mode }
    }

    func setQuality(_ quality: VideoQuality) {
        lock.lock()
        let ok = (sessionPhase == .viewing && interactive && !currentViewOnly && richMedia && quality != negotiatedQualityLimit)
        lock.unlock()
        guard ok else { return }
        sendControlFrame(RemoteProtocol.buildQualityMessage(quality))
    }

    func setFrameRate(_ fps: Int) {
        lock.lock()
        let ok = (sessionPhase == .viewing && supportedFrameRates.contains(fps) && frameRateProtocol && fps != negotiatedFrameRateLimit)
        lock.unlock()
        guard ok else { return }
        sendControlFrame(RemoteProtocol.buildFrameRateMessage(fps))
    }

    func setVideoCodec(_ codec: VideoCodec) {
        // 允许仅观看模式和交互模式切换编码格式（只要对端支持协商）。
        lock.lock()
        let ok = (sessionPhase == .viewing && codecProtocol)
        let target: VideoFormat = codec == .hevc ? .hevc420 : .avc420
        let allowed = ok && target <= negotiatedFormatLimit && target != activeFormat
        lock.unlock()
        guard allowed else { return }
        sendControlFrame(RemoteProtocol.buildCodecRequest(target))
    }

    func setBitrateLimitMbps(_ mbps: Int) {
        lock.lock()
        let ok = (sessionPhase == .viewing && bitrateControlSupported && isValidBitrateLimitMbps(mbps) && mbps != bitrateLimitMbps)
        lock.unlock()
        guard ok else { return }
        sendControlFrame(RemoteProtocol.buildBitrateLimitRequest(mbps))
    }

    func chooseDisplay(_ displayId: UInt64) {
        lock.lock()
        let ok = (sessionPhase == .viewing && extendedDesktop && displayReady)
        let exists = announcedDisplays.contains(where: { $0.id == displayId })
        guard ok && exists else {
            lock.unlock()
            return
        }
        displayReady = false
        needDisplayIdr = false
        selectedDisplayId = displayId
        lock.unlock()
        sendReset()
        sendControlFrame(RemoteProtocol.buildChooseDisplayMessage(displayId))
        publishState { s in
            s.stats.selectedDisplayId = displayId
            if let d = s.remoteDisplays.first(where: { $0.id == displayId }) {
                s.videoWidth = d.width
                s.videoHeight = d.height
            }
        }
    }

    func setAudioEnabled(_ enabled: Bool) {
        lock.lock()
        let ok = (sessionPhase == .viewing && richMedia)
        let currentlyOn = (localSoundId != 0)
        lock.unlock()
        guard ok, currentlyOn != enabled else { return }

        if enabled {
            // 音频会话激活与 AVAudioEngine 启动移到后台 workQueue，防止蓝牙切换时阻塞主线程。
            let expectedEpoch: UInt64
            lock.lock()
            expectedEpoch = sessionEpoch
            lock.unlock()
            workQueue.async { [weak self] in
                guard let self = self else { return }
                guard let player = AudioPlayer(), player.start() else {
                    DispatchQueue.main.async { self.toastMessage = "无法启动音频播放，请检查系统声音权限。" }
                    return
                }
                let id = (UInt32.random(in: 1...0x3FFF_FFFF) << 1) | 1
                self.lock.lock()
                let stillActive = self.isCurrentLocked(expectedEpoch) && self.sessionPhase == .viewing && self.localSoundId == 0
                if stillActive {
                    self.audioPlayer = player
                    self.localSoundId = id
                }
                self.lock.unlock()
                guard stillActive else {
                    player.close()
                    return
                }
                self.sendControlFrame(RemoteProtocol.buildSoundMessage(id))
                self.publishState { $0.stats.audioEnabled = true }
            }
        } else {
            lock.lock()
            let player = audioPlayer
            audioPlayer = nil
            localSoundId = 0
            peerSoundId = 0
            lock.unlock()
            player?.close()
            sendControlFrame(RemoteProtocol.buildSoundMessage(0))
            publishState { $0.stats.audioEnabled = false }
        }
    }

    func setClipboardSyncEnabled(_ enabled: Bool) {
        // 剪贴板数据通道尚未接入，保持关闭状态避免误导。
        publishState { $0.clipboardSyncEnabled = false }
    }

    // ============================ 指针与键盘输入 ============================

    func moveCursor(normalized point: CGPoint) {
        guard canSendInput() else { return }
        let clamped = CGPoint(x: max(0, min(1, point.x)), y: max(0, min(1, point.y)))
        lock.lock()
        latestCursor = clamped
        inputSeq &+= 1
        let seq = inputSeq
        let fence = moveFence
        hasPendingPointerMove = true
        lock.unlock()

        if Thread.isMainThread {
            cursorNormalized = clamped
        } else {
            DispatchQueue.main.async { [weak self] in
                guard let self = self else { return }
                self.lock.lock()
                let cur = self.latestCursor
                self.lock.unlock()
                self.cursorNormalized = cur
            }
        }

        let x = Int((clamped.x * 65535.0).rounded())
        let y = Int((clamped.y * 65535.0).rounded())
        let frame = InputEncoder.packMove(fence: fence, sequence: seq, x: x, y: y)
        sendMoveFrame(frame, reliable: false)
        schedulePointerSettle()
    }

    func moveCursorRelative(dx: CGFloat, dy: CGFloat, containerSize: CGSize) {
        let w = max(1, containerSize.width)
        let h = max(1, containerSize.height)
        lock.lock()
        let base = latestCursor
        lock.unlock()
        let next = CGPoint(x: base.x + dx / w, y: base.y + dy / h)
        moveCursor(normalized: next)
    }

    func sendMouseButton(down: Bool, button: Int = 1, mods: Int = 0, normalized point: CGPoint? = nil) {
        guard canSendInput() else { return }
        lock.lock()
        let pt = point ?? latestCursor
        let clamped = CGPoint(x: max(0, min(1, pt.x)), y: max(0, min(1, pt.y)))
        latestCursor = clamped
        // 持有 lock 期间完成 seq/moveFence 递增与 controlQueue 入队，保证与并发 sendReset 严格有序。
        inputSeq &+= 1
        moveFence = inputSeq
        let seq = inputSeq
        hasPendingPointerMove = false
        let settle = pointerSettleItem
        pointerSettleItem = nil
        let x = Int((clamped.x * 65535.0).rounded())
        let y = Int((clamped.y * 65535.0).rounded())
        let payload = InputEncoder.packButton(down: down, sequence: seq, x: x, y: y, mods: mods, button: button)
        enqueueControlFrameLocked(payload)
        lock.unlock()
        settle?.cancel()

        if Thread.isMainThread {
            cursorNormalized = clamped
        } else {
            DispatchQueue.main.async { [weak self] in
                self?.cursorNormalized = clamped
            }
        }
    }

    func sendWheel(dx: Int, dy: Int, pixels: Bool = true, mods: Int = 0) {
        guard canSendInput(), (dx != 0 || dy != 0) else { return }
        lock.lock()
        let pt = latestCursor
        inputSeq &+= 1
        moveFence = inputSeq
        let seq = inputSeq
        hasPendingPointerMove = false
        let settle = pointerSettleItem
        pointerSettleItem = nil
        let x = Int((pt.x * 65535.0).rounded())
        let y = Int((pt.y * 65535.0).rounded())
        let payload = InputEncoder.packWheel(sequence: seq, x: x, y: y, mods: mods, pixels: pixels, dx: dx, dy: dy)
        enqueueControlFrameLocked(payload)
        lock.unlock()
        settle?.cancel()
    }

    func sendText(_ text: String) {
        guard canSendInput(), !text.isEmpty else { return }
        for chunk in InputEncoder.packText(text) {
            sendControlFrame(chunk)
        }
    }

    func sendKey(down: Bool, usage: Int, letter: Character? = nil, mods: Int = 0, macKeyboard: Bool = false) {
        guard canSendInput() else { return }
        lock.lock()
        let effectiveMac = macKeyboard && macKeyboardProtocol
        lock.unlock()
        sendControlFrame(InputEncoder.packKey(down: down, hidUsage: usage, letter: letter, mods: mods, macKeyboard: effectiveMac))
    }

    func sendShortcut(_ name: String) {
        guard canSendInput(), let sc = DesktopShortcuts.byName(name) else { return }
        var held = 0
        var pressed: [Int] = []
        for bit in 0..<8 {
            let mask = 1 << bit
            if (sc.mods & mask) != 0 {
                held |= mask
                sendControlFrame(InputEncoder.packKey(down: true, hidUsage: 224 + bit, mods: held))
                pressed.append(bit)
            }
        }
        sendControlFrame(InputEncoder.packKey(down: true, hidUsage: sc.usage, letter: sc.letter, mods: sc.mods))
        sendControlFrame(InputEncoder.packKey(down: false, hidUsage: sc.usage, letter: sc.letter, mods: sc.mods))
        for bit in pressed.reversed() {
            held &= ~(1 << bit)
            sendControlFrame(InputEncoder.packKey(down: false, hidUsage: 224 + bit, mods: held))
        }
    }

    func sendReset() {
        lock.lock()
        let ok = (sessionPhase == .viewing && interactive && !currentViewOnly)
        guard ok else {
            lock.unlock()
            return
        }
        inputSeq &+= 1
        moveFence = inputSeq
        let seq = inputSeq
        hasPendingPointerMove = false
        let settle = pointerSettleItem
        pointerSettleItem = nil
        enqueueControlFrameLocked(InputEncoder.packReset(sequence: seq))
        lock.unlock()
        settle?.cancel()
    }

    /// 向远端发送锁屏快捷键（macOS: Ctrl+Cmd+Q；Windows: Win+L）。
    func lockRemoteScreen() {
        guard canSendInput() else { return }
        lock.lock()
        let os = peerOs != 0 ? peerOs : DesktopOs.fromName(currentDevice?.os ?? "")
        lock.unlock()
        if os == DesktopOs.macOS {
            let mods = HidKeys.modLeftCtrl | HidKeys.modLeftGui
            sendControlFrame(InputEncoder.packKey(down: true, hidUsage: HidKeys.usageLeftCtrl, mods: HidKeys.modLeftCtrl))
            sendControlFrame(InputEncoder.packKey(down: true, hidUsage: HidKeys.usageLeftGui, mods: mods))
            sendControlFrame(InputEncoder.packKey(down: true, hidUsage: HidKeys.keyQ, letter: "Q", mods: mods))
            sendControlFrame(InputEncoder.packKey(down: false, hidUsage: HidKeys.keyQ, letter: "Q", mods: mods))
            sendControlFrame(InputEncoder.packKey(down: false, hidUsage: HidKeys.usageLeftGui, mods: HidKeys.modLeftCtrl))
            sendControlFrame(InputEncoder.packKey(down: false, hidUsage: HidKeys.usageLeftCtrl, mods: 0))
        } else {
            sendControlFrame(InputEncoder.packKey(down: true, hidUsage: HidKeys.usageLeftGui, mods: HidKeys.modLeftGui))
            sendControlFrame(InputEncoder.packKey(down: true, hidUsage: HidKeys.keyL, letter: "L", mods: HidKeys.modLeftGui))
            sendControlFrame(InputEncoder.packKey(down: false, hidUsage: HidKeys.keyL, letter: "L", mods: HidKeys.modLeftGui))
            sendControlFrame(InputEncoder.packKey(down: false, hidUsage: HidKeys.usageLeftGui, mods: 0))
        }
    }

    /// 静止 35ms 后经可靠控制通道补发最新鼠标坐标，确保光标停在精确终点。
    private func schedulePointerSettle() {
        let item = DispatchWorkItem { [weak self] in
            guard let self = self else { return }
            self.lock.lock()
            guard self.hasPendingPointerMove, self.sessionPhase == .viewing, self.interactive, !self.currentViewOnly else {
                self.lock.unlock()
                return
            }
            self.hasPendingPointerMove = false
            let pt = self.latestCursor
            self.inputSeq &+= 1
            let seq = self.inputSeq
            let fence = self.moveFence
            self.lock.unlock()
            let x = Int((pt.x * 65535.0).rounded())
            let y = Int((pt.y * 65535.0).rounded())
            self.sendMoveFrame(InputEncoder.packMove(fence: fence, sequence: seq, x: x, y: y), reliable: true)
        }
        lock.lock()
        let old = pointerSettleItem
        pointerSettleItem = item
        lock.unlock()
        old?.cancel()
        workQueue.asyncAfter(deadline: .now() + Self.pointerSettleDelaySec, execute: item)
    }

    private func sendMoveFrame(_ frame: Data, reliable: Bool) {
        if !reliable {
            lock.lock()
            let fCtx = feedbackSrtp
            lock.unlock()
            if let rtcp = RemoteProtocol.buildPointerRtcp(frame),
               let protected = fCtx?.protectRtcp(rtcp) {
                sendMediaPacket(protected)
                return
            }
        }
        sendControlFrame(frame)
    }

    private func canSendInput() -> Bool {
        lock.lock()
        defer { lock.unlock() }
        return sessionPhase == .viewing && interactive && !currentViewOnly
    }

    // ============================ NetworkBridgeListener ============================

    func networkBridge(_ bridge: NetworkBridge, didReceive event: NetworkEvent) {
        switch event {
        case .connected(let call):
            lock.lock()
            let slot = (call.sid == wanSid) ? wanConnectedSlot : nil
            lock.unlock()
            slot?.resolve(call)
        case .ended(let sid, let message, let holder):
            lock.lock()
            guard sid == wanSid else {
                lock.unlock()
                return
            }
            let connSlot = wanConnectedSlot
            let authSlot = wanAuthSlot
            let name = currentDevice?.name ?? ""
            lock.unlock()
            connSlot?.resolve(nil)
            authSlot?.resolve(false)
            if message == "busy" {
                failSession(phase: .busyConfirm(deviceName: name, holderName: holder), transportLost: false)
            } else if message == "preempted" {
                failSession(phase: .interrupted(reason: "当前会话已被其他设备接管。", canRetry: false), transportLost: false)
            } else if message == "closed" {
                failSession(phase: .interrupted(reason: "对方已结束本次桌面会话。", canRetry: false), transportLost: false)
            } else {
                failSession(phase: .interrupted(reason: "公网连接已断开。", canRetry: true), transportLost: true)
            }
        case .channelData(let sid, let channel, let data):
            lock.lock()
            let matches = (sid == wanSid)
            lock.unlock()
            guard matches else { return }
            if channel == 1 {
                controlQueue.async { [weak self] in
                    self?.handleControlWire(data)
                }
            } else if channel == 3 {
                mediaQueue.async { [weak self] in
                    self?.handleIncomingMedia(data)
                }
            }
        case .securityAlert(let msg):
            DispatchQueue.main.async { self.toastMessage = msg }
        case .dataLost:
            break
        }
    }

    // ============================ 会话建立流程 ============================

    private func runSession(device: MergedDevice, viewOnly: Bool, forceTakeover: Bool, epoch: UInt64) {
        // 局域网直连必须已配对，未配对设备不得尝试建立 WMV3 会话。
        let lan = (device.isPaired ? device.lanDevice : nil).flatMap { $0.canRequestDesktop(withInput: !viewOnly) ? $0 : nil }
        let account = device.accountDevice.flatMap { ($0.online && !$0.isSelf && $0.receiving && isValidDeviceId($0.id)) ? $0 : nil }

        guard lan != nil || account != nil else {
            failIfCurrent(epoch: epoch, phase: .interrupted(reason: "设备当前不可连接，若在局域网请先完成配对。", canRetry: true))
            return
        }

        if let lanDevice = lan {
            let lanOutcome = establishLan(lan: lanDevice, peerKey: device.publicKey, forceTakeover: forceTakeover, epoch: epoch)
            if lanOutcome == .established { return }
            if !isCurrent(epoch) { return }
            if lanOutcome == .identityRejected {
                failIfCurrent(epoch: epoch, phase: .interrupted(reason: "局域网设备身份校验失败，已阻止连接。", canRetry: false))
                return
            }
            if account == nil {
                failIfCurrent(epoch: epoch, phase: .interrupted(reason: "无法连接局域网设备。", canRetry: true))
                return
            }
            DispatchQueue.main.async { self.toastMessage = "局域网不可用，正在尝试公网连接…" }
        }

        if let accountDevice = account {
            establishWan(account: accountDevice, peerKey: device.publicKey, forceTakeover: forceTakeover, epoch: epoch)
        }
    }

    private enum LanAttemptResult {
        case established
        case unavailable
        case identityRejected
    }

    private func establishLan(lan: LanDevice, peerKey: Data, forceTakeover: Bool, epoch: UInt64) -> LanAttemptResult {
        let seed = identityStore.seed()
        guard seed.count == 32 else { return .unavailable }
        let cleanHost = LanPairing.stripIpv6Brackets(lan.address)
        let scopeId = lan.interfaceIndex
        let fd = BsdSocket.connectTcp(host: cleanHost, port: lan.port, timeoutMs: Self.lanTimeoutMs, scopeId: scopeId)
        guard fd >= 0 else { return .unavailable }

        let deadline = BsdSocket.deadline(afterMs: Self.lanTimeoutMs)
        guard BsdSocket.writeAll(fd, Data("WMV3".utf8), deadline: deadline),
              let tls = TlsRpkSession.create(seed: seed, expectedPeerKey: peerKey, binding: nil, isServer: false) else {
            BsdSocket.close(fd)
            return .unavailable
        }

        var status = tls.feed(Data())
        guard status >= 0, flushTlsToFd(tls, fd: fd, deadline: deadline) else {
            tls.close()
            BsdSocket.close(fd)
            return status == TlsRpkSession.feedIdentityRejected ? .identityRejected : .unavailable
        }
        while status == TlsRpkSession.feedContinue {
            guard isCurrent(epoch), let chunk = BsdSocket.readSome(fd, deadline: deadline) else {
                tls.close()
                BsdSocket.close(fd)
                return .unavailable
            }
            status = tls.feed(chunk)
            guard status >= 0, flushTlsToFd(tls, fd: fd, deadline: deadline) else {
                tls.close()
                BsdSocket.close(fd)
                return status == TlsRpkSession.feedIdentityRejected ? .identityRejected : .unavailable
            }
        }
        let isIpv6 = BsdSocket.isIpv6Address(cleanHost)
        guard status == TlsRpkSession.feedReady, let udp = BsdSocket.bindUdpAny(ipv6: isIpv6) else {
            tls.close()
            BsdSocket.close(fd)
            return status == TlsRpkSession.feedIdentityRejected ? .identityRejected : .unavailable
        }

        let cHandle = ManagedFd(raw: fd)
        let uHandle = ManagedFd(raw: udp.fd)
        lock.lock()
        guard isCurrentLocked(epoch) else {
            lock.unlock()
            tls.close()
            cHandle.shutdownAndReleaseOwner()
            uHandle.shutdownAndReleaseOwner()
            return .unavailable
        }
        controlFdHandle = cHandle
        udpFdHandle = uHandle
        remoteHost = cleanHost
        remoteScopeId = scopeId
        remoteUdpPort = 0
        controlTls = tls
        controlClearBuffer = Data()
        controlAuthenticated = true
        internet = false
        routeKind = .lanDirect
        requestedVersion = lan.desktopVersion > 0 ? lan.desktopVersion : RemoteProtocol.optionsVersion23
        let tcpReaderAcquired = cHandle.retainForReader()
        lock.unlock()

        // 局域网直连握手成功后回写最新可达地址与端口。
        identityStore.updatePairedEndpoint(peerKey.hexLower, host: cleanHost, port: lan.port)

        startUdpReader(handle: uHandle, epoch: epoch)
        sendViewerRequest(localUdpPort: udp.port, lan: lan, forceTakeover: forceTakeover)
        startMaintenanceTimer(epoch: epoch)
        startAssemblerPollTimer(epoch: epoch)

        // 持续读取局域网 TCP 控制流（仅捕获 weak self，通过 ManagedFd 引用计数安全关闭 fd）。
        if tcpReaderAcquired {
            DispatchQueue.global(qos: .userInteractive).async { [weak self] in
                defer { cHandle.release() }
                var shouldFail = false
                while true {
                    guard let owner = self, owner.isCurrent(epoch) else { break }
                    guard let chunk = BsdSocket.readSome(cHandle.raw, deadline: nil) else {
                        shouldFail = true
                        break
                    }
                    owner.controlQueue.async { [weak owner] in
                        owner?.handleControlWire(chunk)
                    }
                }
                if shouldFail, let owner = self, owner.isCurrent(epoch) {
                    owner.failSession(phase: .interrupted(reason: "桌面连接已断开。", canRetry: true), transportLost: true)
                }
            }
        }
        return .established
    }

    private func establishWan(account: AccountDevice, peerKey: Data, forceTakeover: Bool, epoch: UInt64) {
        let seed = identityStore.seed()
        guard seed.count == 32 else {
            failIfCurrent(epoch: epoch, phase: .interrupted(reason: "设备身份尚未就绪。", canRetry: false))
            return
        }

        // 先预生成 sid 并挂接等待槽位，再发起 dial，彻底消除快速回调丢失竞态。
        let presetSid = NetworkBridge.randomSessionId()
        let connectedSlot = SingleShotSlot<ConnectedCall?>()
        lock.lock()
        wanSid = presetSid
        wanConnectedSlot = connectedSlot
        internet = true
        requestedVersion = RemoteProtocol.optionsVersion23
        lock.unlock()

        guard let sid = networkBridge.dial(
            targetId: account.id,
            targetKey: peerKey,
            control: interactive,
            forceTakeover: forceTakeover,
            presetSid: presetSid
        ) else {
            lock.lock()
            wanSid = nil
            wanConnectedSlot = nil
            lock.unlock()
            failIfCurrent(epoch: epoch, phase: .interrupted(reason: "无法发起公网连接。", canRetry: true))
            return
        }

        Task { [weak self] in
            guard let self = self else { return }
            DispatchQueue.global().asyncAfter(deadline: .now() + Self.wanConnectTimeoutSec) {
                connectedSlot.resolve(nil)
            }
            let call = await connectedSlot.wait()
            guard self.isCurrent(epoch), let connected = call else {
                self.failIfCurrent(epoch: epoch, phase: .interrupted(reason: "公网连接超时。", canRetry: true))
                return
            }
            let expectedKind = self.interactive ? "control" : "view"
            guard connected.sid == sid,
                  connected.peerKey == peerKey,
                  connected.binding.count == 32,
                  !connected.host,
                  connected.kind == expectedKind else {
                self.failIfCurrent(epoch: epoch, phase: .interrupted(reason: "公网会话身份校验失败。", canRetry: false))
                return
            }
            let kind: ConnectionRouteKind = connected.isRelay ? .internetRelay : (connected.isDirectPort ? .internetDirectPort : .internetP2P)
            guard let tls = TlsRpkSession.create(seed: seed, expectedPeerKey: peerKey, binding: connected.binding, isServer: false) else {
                self.failIfCurrent(epoch: epoch, phase: .interrupted(reason: "无法创建公网加密连接。", canRetry: true))
                return
            }

            // 同样先挂接 authSlot，再通过 controlQueue 触发 ClientHello。
            let authSlot = SingleShotSlot<Bool>()
            self.lock.lock()
            self.routeKind = kind
            self.wanBinding = connected.binding
            self.wanBindBytes = Data("wan/1".utf8) + connected.binding
            self.wanAwaitBind = false
            self.wanAuthSlot = authSlot
            self.controlTls = tls
            self.controlClearBuffer = Data()
            self.controlAuthenticated = false
            self.lock.unlock()

            self.publishState { s in
                s.routeKind = kind
                s.stats.routeKind = kind
                s.stats.routeLabel = kind.label
                s.stats = s.stats.sanitized()
            }

            self.controlQueue.async { [weak self] in
                guard let self = self, self.isCurrent(epoch) else { return }
                let status = tls.feed(Data())
                _ = self.flushControlTlsOutgoingOnControlQueue()
                if status == TlsRpkSession.feedReady {
                    self.sendWanBindFrameOnControlQueue()
                } else if status < 0 {
                    authSlot.resolve(false)
                    self.failIfCurrent(epoch: epoch, phase: .interrupted(reason: "双方设备身份验证失败。", canRetry: false))
                }
            }

            DispatchQueue.global().asyncAfter(deadline: .now() + Self.wanTlsTimeoutSec) {
                authSlot.resolve(false)
            }
            let authOk = await authSlot.wait()
            guard self.isCurrent(epoch), authOk else {
                self.failIfCurrent(epoch: epoch, phase: .interrupted(reason: "公网加密握手超时。", canRetry: true))
                return
            }
            self.workQueue.async { [weak self] in
                guard let self = self, self.isCurrent(epoch) else { return }
                self.sendViewerRequest(localUdpPort: 0, lan: nil, forceTakeover: false)
                self.startMaintenanceTimer(epoch: epoch)
                self.startAssemblerPollTimer(epoch: epoch)
            }
        }
    }

    private func sendWanBindFrameOnControlQueue() {
        lock.lock()
        guard let bindBytes = wanBindBytes else {
            lock.unlock()
            return
        }
        wanAwaitBind = true
        lock.unlock()
        sendControlFrameOnControlQueue(bindBytes)
    }

    private func sendViewerRequest(localUdpPort: Int, lan: LanDevice?, forceTakeover: Bool) {
        let prefs = identityStore.snapshot().preferences
        lock.lock()
        let isInternet = internet
        let version = isInternet ? RemoteProtocol.optionsVersion23 : requestedVersion
        extendedDesktop = isInternet ? true : (lan?.extendedDesktop ?? true)
        richMedia = isInternet ? true : (lan?.richMedia ?? true)
        adaptiveVideo = isInternet ? true : (lan?.adaptiveVideo ?? true)
        rttProtocol = isInternet ? true : (lan?.rttProbe ?? true)
        frameRateProtocol = isInternet ? true : (lan?.frameRateControl ?? true)
        codecProtocol = isInternet ? true : (lan?.codecNegotiation ?? true)
        cursorShapeProtocol = false // 未完整实现独立光标渲染前，强制请求主机将光标合入视频画面避免光标消失。
        capsLockProtocol = isInternet ? true : (lan?.capsLockState ?? false)

        let localHevc = VideoDecoder.supportsHevcDecoding()
        let formatLimit: VideoFormat = localHevc ? .hevc420 : .avc420
        let preferredFormat: VideoFormat = (localHevc && prefs.preferredCodec == .hevc) ? .hevc420 : .avc420
        expectedFormatLimit = formatLimit
        expectedQualityLimit = prefs.preferredQuality
        expectedFrameRateLimit = supportedFrameRates.contains(prefs.preferredFps) ? prefs.preferredFps : 60
        negotiatedQualityLimit = expectedQualityLimit
        negotiatedFrameRateLimit = expectedFrameRateLimit

        let opts = RemoteProtocol.ViewerRequestOptions(
            interactive: interactive,
            internet: isInternet,
            localUdpPort: localUdpPort,
            platform: iosAgentPlatform,
            version: version,
            captureCursor: true,
            formatLimit: formatLimit,
            preferredFormat: preferredFormat,
            qualityLimit: expectedQualityLimit,
            frameRateLimit: expectedFrameRateLimit,
            macKeyboard: false,
            cursorShape: false,
            capsLock: capsLockProtocol,
            codecNegotiation: codecProtocol,
            rttProbe: rttProtocol,
            frameRateControl: frameRateProtocol,
            adaptiveVideo: adaptiveVideo,
            richMedia: richMedia,
            extendedDesktop: extendedDesktop
        )

        let now = nowSec()
        lastSeenAt = now
        lastKeepaliveAt = now
        phaseDeadlineAt = now + Self.waitingTimeoutSec
        sessionPhase = .waitingApproval
        let rk = routeKind
        let q = expectedQualityLimit
        let fps = expectedFrameRateLimit
        lock.unlock()

        publishState { s in
            s.phase = .waitingApproval
            s.stats.routeKind = rk
            s.stats.routeLabel = rk.label
            s.stats.quality = q
            s.stats.frameRate = fps
            s.stats = s.stats.sanitized()
        }
        if !isInternet && forceTakeover {
            sendControlFrame(RemoteProtocol.buildTakeoverRequest())
        }
        sendControlFrame(RemoteProtocol.buildViewerRequest(opts))
    }

    // ============================ 控制帧收发（严格在 controlQueue 串行） ============================

    private func handleControlWire(_ wire: Data) {
        lock.lock()
        guard let tls = controlTls else {
            lock.unlock()
            return
        }
        lock.unlock()

        let status = tls.feed(wire)
        _ = flushControlTlsOutgoingOnControlQueue()
        if status < 0 {
            failSession(phase: .interrupted(reason: "桌面连接已断开。", canRetry: true), transportLost: true)
            return
        }
        lock.lock()
        let needBind = (status == TlsRpkSession.feedReady && internet && !controlAuthenticated && !wanAwaitBind)
        lock.unlock()
        if needBind {
            sendWanBindFrameOnControlQueue()
        }
        let clear = tls.readClear()
        if !clear.isEmpty {
            if controlClearBuffer.count + clear.count > Self.maxControlClearBufferBytes {
                failSession(phase: .interrupted(reason: "控制协议缓冲超限。", canRetry: false), transportLost: true)
                return
            }
            controlClearBuffer.append(clear)
        }
        while !controlClearBuffer.isEmpty {
            let len = Int(controlClearBuffer[controlClearBuffer.startIndex])
            guard len > 0, len <= RemoteProtocol.maxControlFrameBytes else {
                failSession(phase: .interrupted(reason: "控制协议帧无效。", canRetry: false), transportLost: true)
                return
            }
            guard controlClearBuffer.count >= 1 + len else { break }
            let frame = controlClearBuffer.subdata(in: (controlClearBuffer.startIndex + 1)..<(controlClearBuffer.startIndex + 1 + len))
            controlClearBuffer.removeSubrange(controlClearBuffer.startIndex..<(controlClearBuffer.startIndex + 1 + len))

            lock.lock()
            let awaitingBind = wanAwaitBind
            let expectedBind = wanBindBytes
            lock.unlock()
            if awaitingBind {
                if frame == expectedBind {
                    lock.lock()
                    wanAwaitBind = false
                    controlAuthenticated = true
                    let slot = wanAuthSlot
                    lock.unlock()
                    slot?.resolve(true)
                } else {
                    lock.lock()
                    let slot = wanAuthSlot
                    lock.unlock()
                    slot?.resolve(false)
                    failSession(phase: .interrupted(reason: "公网会话绑定校验失败。", canRetry: false), transportLost: false)
                    return
                }
            } else {
                handleControlFrameOnControlQueue(frame)
            }
        }
    }

    private func handleControlFrameOnControlQueue(_ frame: Data) {
        lock.lock()
        lastSeenAt = nowSec()
        let phase = sessionPhase
        let isInternet = internet
        let isInteractive = interactive
        let expFmt = expectedFormatLimit
        let expQ = expectedQualityLimit
        let expFps = expectedFrameRateLimit
        lock.unlock()

        guard let first = frame.first else { return }

        if phase == .waitingApproval || {
            if case .passwordRequired = phase { return true }
            return false
        }() {
            if let reply = RemoteProtocol.parseHostReply(
                frame,
                internet: isInternet,
                interactive: isInteractive,
                expectedFormatLimit: expFmt,
                expectedQualityLimit: expQ,
                expectedFrameRateLimit: expFps
            ) {
                switch reply {
                case .authRequired(let mode, let retry):
                    lock.lock()
                    lastAuthMode = mode
                    let savedKeyHex = currentDevice?.publicKeyHex
                    if retry && mode == AccessModes.fixedPassword {
                        // 密码校验失败后立即清除失效的已保存密码。
                        pendingSubmitPassword = nil
                        pendingRememberPassword = false
                    }
                    let shouldAutoRetry = (mode == AccessModes.fixedPassword && !retry && !authRetryUsed)
                    if shouldAutoRetry { authRetryUsed = true }
                    lock.unlock()

                    if retry && mode == AccessModes.fixedPassword, let keyHex = savedKeyHex {
                        identityStore.savePassword("", for: keyHex)
                    }
                    if shouldAutoRetry,
                       let keyHex = savedKeyHex,
                       let saved = identityStore.savedPassword(for: keyHex),
                       let msg = RemoteProtocol.buildAuthResponse(saved) {
                        lock.lock()
                        phaseDeadlineAt = nowSec() + Self.waitingTimeoutSec
                        lock.unlock()
                        sendControlFrameOnControlQueue(msg)
                        return
                    }
                    lock.lock()
                    phaseDeadlineAt = nowSec() + Self.authTimeoutSec
                    sessionPhase = .passwordRequired(mode: mode, retryAfterError: retry)
                    lock.unlock()
                    publishState { $0.phase = .passwordRequired(mode: mode, retryAfterError: retry) }
                case .busy(let holder):
                    lock.lock()
                    let name = currentDevice?.name ?? ""
                    lock.unlock()
                    failSession(phase: .busyConfirm(deviceName: name, holderName: holder), transportLost: false)
                case .denied(let reason):
                    failSession(phase: .interrupted(reason: reason, canRetry: false), transportLost: false)
                case .ended(let reason):
                    let safe = Self.sanitizeStopReason(reason)
                    failSession(phase: .interrupted(reason: safe.text, canRetry: safe.canRetry), transportLost: false)
                case .interrupted:
                    failSession(phase: .interrupted(reason: "对方中断了连接。", canRetry: true), transportLost: true)
                case .ready(
                    let hostUdpPort, let peerOsVal, let format, let formatLimit,
                    let quality, let qLimit, let fps, let fpsLimit, _, _, let ext, let rich, let adapt, let macKeys,
                    _, let rttP, let fpsP, let codecP, let cshapeP, let capsP, _, _
                ):
                    startViewing(
                        hostUdpPort: hostUdpPort,
                        peerOs: peerOsVal,
                        format: format,
                        formatLimit: formatLimit,
                        quality: quality,
                        qualityLimit: qLimit,
                        fps: fps,
                        fpsLimit: fpsLimit,
                        extended: ext,
                        rich: rich,
                        adaptive: adapt,
                        macKeys: macKeys,
                        rttP: rttP,
                        fpsP: fpsP,
                        codecP: codecP,
                        cshapeP: cshapeP,
                        capsP: capsP
                    )
                }
                return
            }
            // 等待审批阶段收到非法响应，立即快速失败而非卡死至 45s 超时。
            if first == UInt8(ascii: "a") || first == UInt8(ascii: "A") || first == UInt8(ascii: "y") || first == UInt8(ascii: "Y") {
                failSession(phase: .interrupted(reason: "对方返回的连接协商无效。", canRetry: false), transportLost: false)
            }
            return
        }

        switch first {
        case UInt8(ascii: "K"):
            break
        case UInt8(ascii: "k"):
            // 处理对端反向 RTT 探测，原样回显。
            if frame.count == 5 {
                let echo = Data([UInt8(ascii: "r")]) + frame.subdata(in: (frame.startIndex + 1)..<(frame.startIndex + 5))
                sendControlFrameOnControlQueue(echo)
            }
        case UInt8(ascii: "D"):
            failSession(phase: .interrupted(reason: "对方中断了连接。", canRetry: true), transportLost: true)
        case UInt8(ascii: "N"):
            failSession(phase: .interrupted(reason: "对方拒绝了本次桌面请求。", canRetry: false), transportLost: false)
        case UInt8(ascii: "X"):
            let reason = frame.dropFirst().strictUTF8String() ?? ""
            let safe = Self.sanitizeStopReason(reason)
            failSession(phase: .interrupted(reason: safe.text, canRetry: safe.canRetry), transportLost: false)
        case UInt8(ascii: "r"):
            lock.lock()
            let matches = (frame.count == 5 && frame.readU32BE(1) == pendingRttToken)
            let sentAt = pendingRttSentAt
            lock.unlock()
            if matches {
                let rttMs = Int(((nowSec() - sentAt) * 1000).rounded())
                publishState { $0.stats.rttMs = max(0, rttMs) }
            }
        case UInt8(ascii: "q"):
            // 对齐桌面端：v14+ adaptive 会话固定 3 字节（'q' + active + limit），仅 v13 为 2 字节。
            lock.lock()
            let adapt = adaptiveVideo
            lock.unlock()
            if adapt && frame.count == 3,
               let activeQ = VideoQuality.fromWire(Int8(bitPattern: frame[frame.startIndex + 1])),
               let limitQ = VideoQuality.fromWire(Int8(bitPattern: frame[frame.startIndex + 2])),
               activeQ <= limitQ {
                lock.lock()
                negotiatedQualityLimit = limitQ
                lock.unlock()
                publishState { $0.stats.quality = activeQ }
            } else if !adapt && frame.count == 2,
                      let q = VideoQuality.fromWire(Int8(bitPattern: frame[frame.startIndex + 1])) {
                lock.lock()
                negotiatedQualityLimit = q
                lock.unlock()
                publishState { $0.stats.quality = q }
            }
        case UInt8(ascii: "g"):
            // 对齐桌面端：'g' 帧固定 3 字节（'g' + activeFps + limitFps）。
            if frame.count == 3 {
                let activeFps = Int(frame[frame.startIndex + 1])
                let limitFps = Int(frame[frame.startIndex + 2])
                if supportedFrameRates.contains(activeFps),
                   supportedFrameRates.contains(limitFps),
                   activeFps <= limitFps {
                    lock.lock()
                    negotiatedFrameRateLimit = limitFps
                    lock.unlock()
                    publishState { $0.stats.frameRate = activeFps }
                }
            }
        case UInt8(ascii: "e"):
            if let (act, pref) = RemoteProtocol.parseCodecAck(frame) {
                lock.lock()
                let limit = negotiatedFormatLimit
                guard pref <= limit, act <= .hevc420 else {
                    lock.unlock()
                    return
                }
                activeFormat = act
                lock.unlock()
                mediaQueue.async { [weak self] in
                    self?.videoDecoder?.switchCodec(act.codec)
                }
                publishState { s in
                    s.videoCodec = act.codec
                    s.stats.videoCodec = act.codec
                }
            }
        case UInt8(ascii: "O"):
            if frame.count == 2 {
                // 2 字节远端 CapsLock 状态同步帧（仅接受 0 或 1）。
                let value = frame[frame.startIndex + 1]
                guard value <= 1 else { return }
                let on = (value != 0)
                publishState { $0.remoteCapsLock = on }
            } else if let mbps = RemoteProtocol.parseBitrateLimitAck(frame) {
                lock.lock()
                bitrateControlSupported = true
                bitrateLimitMbps = mbps
                let needApplyDefault = !appliedInitialBitrateLimit
                appliedInitialBitrateLimit = true
                lock.unlock()
                publishState { s in
                    s.bitrateControlSupported = true
                    s.bitrateLimitMbps = mbps
                    s.stats.bitrateControlSupported = true
                    s.stats.bitrateLimitMbps = mbps
                }
                if needApplyDefault {
                    let prefMbps = identityStore.snapshot().preferences.preferredBitrateMbps
                    if isValidBitrateLimitMbps(prefMbps) && prefMbps > 0 && prefMbps != mbps {
                        sendControlFrameOnControlQueue(RemoteProtocol.buildBitrateLimitRequest(prefMbps))
                    }
                }
            }
        case UInt8(ascii: "U"):
            // 5 字节音频控制确认帧：对齐 generation 校验，主机停推时立即关闭本地播放器。
            if frame.count == 5 {
                let hostSound = frame.readU32BE(1)
                lock.lock()
                peerSoundId = hostSound
                if hostSound == 0, let player = audioPlayer {
                    audioPlayer = nil
                    localSoundId = 0
                    lock.unlock()
                    player.close()
                    publishState { $0.stats.audioEnabled = false }
                } else {
                    lock.unlock()
                }
            }
        case UInt8(ascii: "F"):
            // 静止帧同步帧：若客户端尚未收到该时间戳，主动请求关键帧补齐。
            if frame.count == 5 {
                let hostTs = frame.readU32BE(1)
                lock.lock()
                let decodedTs = lastDecodedTimestamp
                lock.unlock()
                if decodedTs != hostTs {
                    mediaQueue.async { [weak self] in
                        self?.requestKeyframe()
                    }
                }
            }
        case UInt8(ascii: "L"):
            lock.lock()
            listingDisplays = true
            announcedDisplays.removeAll()
            lock.unlock()
        case UInt8(ascii: "d"):
            guard let entry = RemoteProtocol.parseDisplayEntry(frame) else { return }
            lock.lock()
            if listingDisplays, announcedDisplays.count < Self.maxAnnouncedDisplays {
                announcedDisplays.removeAll { $0.id == entry.id }
                announcedDisplays.append(entry)
            }
            lock.unlock()
        case UInt8(ascii: "l"):
            lock.lock()
            guard listingDisplays else {
                lock.unlock()
                return
            }
            listingDisplays = false
            let list = announcedDisplays
            guard !list.isEmpty else {
                lock.unlock()
                return
            }
            let curSelected = selectedDisplayId ?? list.first(where: { $0.primary })?.id ?? list.first?.id
            selectedDisplayId = curSelected
            lock.unlock()
            publishState { s in
                s.remoteDisplays = list
                s.stats.remoteDisplays = list
                s.stats.selectedDisplayId = curSelected
                s.stats = s.stats.sanitized()
            }
        case UInt8(ascii: "T"):
            // 全切屏边界：同一锁内原子更新 displayReady/displayBoundary/needDisplayIdr，杜绝状态撕裂窗口。
            if let sw = RemoteProtocol.parseDisplaySwitch(frame) {
                sendReset()
                lock.lock()
                displayReady = false
                selectedDisplayId = sw.id
                displayBoundary = sw.boundary
                needDisplayIdr = true
                lastDecodedTimestamp = nil
                let displays = announcedDisplays
                lock.unlock()
                mediaQueue.async { [weak self] in
                    guard let self = self else { return }
                    self.assembler.reset()
                    self.videoDecoder?.reset()
                    self.requestKeyframe()
                }
                publishState { s in
                    s.stats.selectedDisplayId = sw.id
                    if let d = displays.first(where: { $0.id == sw.id }) {
                        s.videoWidth = d.width
                        s.videoHeight = d.height
                    }
                }
            }
        case UInt8(ascii: "t"):
            // 仅格式切换（如画质/码率/帧率变化）：保持 displayReady 不变，不发 Reset、不发 R。
            if let sw = RemoteProtocol.parseDisplaySwitch(frame) {
                lock.lock()
                let matches = (selectedDisplayId == nil || selectedDisplayId == sw.id)
                lock.unlock()
                guard matches else { return }
                mediaQueue.async { [weak self] in
                    guard let self = self else { return }
                    self.requestKeyframe()
                }
            }
        default:
            break
        }
    }

    private func startViewing(
        hostUdpPort: Int,
        peerOs peerOsVal: Int,
        format: VideoFormat,
        formatLimit: VideoFormat,
        quality: VideoQuality,
        qualityLimit: VideoQuality,
        fps: Int,
        fpsLimit: Int,
        extended: Bool,
        rich: Bool,
        adaptive: Bool,
        macKeys: Bool,
        rttP: Bool,
        fpsP: Bool,
        codecP: Bool,
        cshapeP: Bool,
        capsP: Bool
    ) {
        lock.lock()
        guard let tls = controlTls else {
            lock.unlock()
            failSession(phase: .interrupted(reason: "控制连接尚未就绪。", canRetry: true), transportLost: true)
            return
        }
        let devKeyHex = currentDevice?.publicKeyHex
        let savePwd = pendingSubmitPassword
        let shouldRemember = pendingRememberPassword
        let authMode = lastAuthMode
        pendingSubmitPassword = nil
        pendingRememberPassword = false
        lock.unlock()

        guard let keys = tls.exportKeyingMaterial(label: ProtocolConstants.exporterDesktopSrtp, context: nil, length: 60),
              keys.count == 60 else {
            failSession(phase: .interrupted(reason: "无法导出视频解密密钥。", canRetry: true), transportLost: true)
            return
        }
        let vKey = keys.subdata(in: 0..<30)
        let fKey = keys.subdata(in: 30..<60)
        let aKey = rich ? tls.exportKeyingMaterial(label: ProtocolConstants.exporterSystemAudio, context: nil, length: 30) : nil
        guard let vCtx = SrtpSession.create(key30: vKey, ssrc: ProtocolConstants.videoSsrc),
              let fCtx = SrtpSession.create(key30: fKey, ssrc: ProtocolConstants.viewerSsrc) else {
            failSession(phase: .interrupted(reason: "无法初始化加密媒体会话。", canRetry: true), transportLost: true)
            return
        }
        let aCtx = aKey.flatMap { SrtpSession.create(key30: $0, ssrc: ProtocolConstants.audioSsrc) }

        // 校验通过进入 viewing 后，才按用户勾选保存或清除固定密码。
        if authMode == AccessModes.fixedPassword, let keyHex = devKeyHex {
            if let pwd = savePwd, shouldRemember {
                identityStore.savePassword(pwd, for: keyHex)
            } else if savePwd != nil && !shouldRemember {
                identityStore.savePassword("", for: keyHex)
            }
        }

        let info = tls.info()
        let decoder = VideoDecoder(codec: format.codec, onError: { [weak self] failedCodec, shouldFallback in
            guard let self = self else { return }
            self.mediaQueue.async { [weak self] in
                guard let self = self else { return }
                self.requestKeyframe()
                if shouldFallback && failedCodec == .hevc {
                    self.sendControlFrame(RemoteProtocol.buildCodecFallback(.avc420))
                }
            }
        }, onFrame: { [weak self] pb, w, h, ts, isKey in
            guard let self = self else { return }
            self.handleDecodedFrame(pb, width: w, height: h, timestamp: ts, isKeyframe: isKey)
        })

        lock.lock()
        videoSrtp = vCtx
        feedbackSrtp = fCtx
        audioSrtp = aCtx
        remoteUdpPort = hostUdpPort
        peerOs = peerOsVal
        extendedDesktop = extended
        richMedia = rich
        adaptiveVideo = adaptive
        macKeyboardProtocol = macKeys
        rttProtocol = rttP
        frameRateProtocol = fpsP
        codecProtocol = codecP
        cursorShapeProtocol = cshapeP
        capsLockProtocol = capsP
        negotiatedFormatLimit = formatLimit
        activeFormat = format
        negotiatedQualityLimit = qualityLimit
        negotiatedFrameRateLimit = fpsLimit
        displayReady = true
        needDisplayIdr = false
        displayBoundary = 0
        lastDecodedTimestamp = nil
        highestVideoSeq = 0
        droppedFramesSnapshot = 0
        sessionPhase = .viewing
        let curEpoch = sessionEpoch
        firstFrameReceived = false
        firstFramePliAttempts = 0
        lastFirstFramePliAt = nowSec()
        lastStatsAt = nowSec()
        framesCount = 0
        bytesCount = 0
        lock.unlock()

        mediaQueue.async { [weak self] in
            guard let self = self else { return }
            self.videoDecoder?.close()
            self.videoDecoder = decoder
            self.assembler.reset()
            self.requestKeyframe()
        }

        publishState { s in
            s.phase = .viewing
            s.peerOs = peerOsVal
            s.videoCodec = format.codec
            s.hevcSupported = formatLimit >= .hevc420
            s.frameRateSupported = fpsP
            s.audioSupported = rich
            s.stats.tlsVersion = info.version
            s.stats.cipherSuite = info.cipher
            s.stats.quality = quality
            s.stats.frameRate = fps
            s.stats.videoCodec = format.codec
            s.stats.hevcSupported = formatLimit >= .hevc420
            s.stats = s.stats.sanitized()
        }

        // 切到 workQueue 异步启动音频，绝不阻塞 controlQueue 心跳与控制帧处理。
        if rich && identityStore.snapshot().preferences.autoAudio {
            workQueue.async { [weak self] in
                guard let self = self, self.isCurrent(curEpoch) else { return }
                self.setAudioEnabled(true)
            }
        }
    }

    private func handleDecodedFrame(_ pb: CVPixelBuffer, width: Int, height: Int, timestamp: UInt32, isKeyframe: Bool) {
        frameStore.update(pb, width: width, height: height)

        var ackBoundary: UInt32?
        lock.lock()
        firstFrameReceived = true
        lastDecodedTimestamp = timestamp
        if needDisplayIdr && isKeyframe {
            let delta = Int32(bitPattern: timestamp &- UInt32(bitPattern: displayBoundary))
            if delta >= 0 {
                needDisplayIdr = false
                displayReady = true
                ackBoundary = UInt32(bitPattern: displayBoundary)
            }
        }
        lock.unlock()

        if let boundary = ackBoundary {
            sendControlFrame(RemoteProtocol.buildDisplayAck(boundary))
        }
        publishState { s in
            if s.videoWidth != width || s.videoHeight != height {
                s.videoWidth = width
                s.videoHeight = height
            }
        }
    }

    // ============================ 媒体收发 ============================

    private func startUdpReader(handle: ManagedFd, epoch: UInt64) {
        guard handle.retainForReader() else { return }
        DispatchQueue.global(qos: .userInteractive).async { [weak self] in
            defer { handle.release() }
            var buf = [UInt8](repeating: 0, count: 4096)
            while true {
                guard let owner = self, owner.isCurrent(epoch) else { break }
                let n = recv(handle.raw, &buf, buf.count, 0)
                if n > 0 {
                    let pkt = Data(buf[0..<n])
                    owner.mediaQueue.async { [weak owner] in
                        owner?.handleIncomingMedia(pkt)
                    }
                } else if n < 0 && errno == EINTR {
                    continue
                } else {
                    break
                }
            }
        }
    }

    private func handleIncomingMedia(_ wire: Data) {
        guard wire.count >= 12 else { return }
        let ssrc = wire.readU32BE(8)
        if ssrc == ProtocolConstants.audioSsrc {
            lock.lock()
            let lSound = localSoundId
            let pSound = peerSoundId
            let aCtx = audioSrtp
            let player = audioPlayer
            lock.unlock()
            guard lSound != 0, let plain = aCtx?.unprotectRtp(wire),
                  let parsed = RtpParser.parseAudioPacket(plain) else { return }
            // 严格校验音频 generation，过滤旧代残余音频包。
            let expectedGen = (UInt64(pSound) << 32) | UInt64(lSound)
            if pSound != 0 && parsed.generation != expectedGen { return }
            player?.playPacket(parsed.payload, sequenceNumber: parsed.header.sequenceNumber)
            return
        }

        lock.lock()
        let vCtx = videoSrtp
        let fCtx = feedbackSrtp
        let ext = extendedDesktop
        let awaitingIdr = needDisplayIdr
        let boundary = displayBoundary
        lock.unlock()

        guard let plain = vCtx?.unprotectRtp(wire) else { return }
        let seq = UInt32(plain.readU16BE(2))
        let frames = assembler.push(plain)
        let dropped = assembler.droppedFrames
        lock.lock()
        if seq > highestVideoSeq || (highestVideoSeq - seq) > 32768 {
            highestVideoSeq = seq
        }
        if plain.count > 20 { bytesCount += (plain.count - 20) }
        droppedFramesSnapshot = dropped
        lock.unlock()

        for nack in assembler.consumeNacks() {
            let rtcp = RemoteProtocol.buildNackRtcp(baseSequence: nack.base, mask: nack.mask)
            if let protected = fCtx?.protectRtcp(rtcp) {
                sendMediaPacket(protected)
            }
        }
        deliverAssembledFrames(frames, ext: ext, awaitingIdr: awaitingIdr, boundary: boundary)
        if assembler.consumePacketLossFlag() {
            requestKeyframe()
        }
    }

    private func deliverAssembledFrames(_ frames: [AssembledVideoFrame], ext: Bool, awaitingIdr: Bool, boundary: Int32) {
        for frame in frames {
            lock.lock()
            framesCount += 1
            lock.unlock()
            if ext && awaitingIdr {
                let delta = Int32(bitPattern: frame.timestamp &- UInt32(bitPattern: boundary))
                if !frame.keyframe || delta < 0 { continue }
            }
            videoDecoder?.decode(frame)
        }
    }

    private func requestKeyframe() {
        lock.lock()
        let fCtx = feedbackSrtp
        lock.unlock()
        let pli = RemoteProtocol.buildPliRtcp()
        if let protected = fCtx?.protectRtcp(pli) {
            sendMediaPacket(protected)
        }
    }

    private func sendMediaPacket(_ wire: Data) {
        lock.lock()
        let isInternet = internet
        let sid = wanSid
        let uHandle = udpFdHandle
        let host = remoteHost
        let scopeId = remoteScopeId
        let port = remoteUdpPort
        lock.unlock()

        if isInternet {
            if let sid = sid {
                _ = networkBridge.writeChannel(sid: sid, channel: 3, data: wire)
            }
        } else if let uHandle = uHandle, port > 0, let rawFd = uHandle.acquire() {
            defer { uHandle.release() }
            BsdSocket.sendUdp(rawFd, host: host, port: port, data: wire, scopeId: scopeId)
        }
    }

    private func enqueueControlFrameLocked(_ payload: Data) {
        guard !payload.isEmpty, payload.count <= RemoteProtocol.maxControlFrameBytes else { return }
        controlQueue.async { [weak self] in
            self?.sendControlFrameOnControlQueue(payload)
        }
    }

    private func sendControlFrame(_ payload: Data) {
        guard !payload.isEmpty, payload.count <= RemoteProtocol.maxControlFrameBytes else { return }
        controlQueue.async { [weak self] in
            self?.sendControlFrameOnControlQueue(payload)
        }
    }

    private func sendControlFrameOnControlQueue(_ payload: Data) {
        guard !payload.isEmpty, payload.count <= RemoteProtocol.maxControlFrameBytes else { return }
        lock.lock()
        guard let tls = controlTls else {
            lock.unlock()
            return
        }
        lock.unlock()
        let framed = Data([UInt8(payload.count)]) + payload
        if tls.writeClear(framed) {
            _ = flushControlTlsOutgoingOnControlQueue()
        }
    }

    private func flushControlTlsOutgoingOnControlQueue() -> Bool {
        lock.lock()
        guard let tls = controlTls else {
            lock.unlock()
            return false
        }
        let isInternet = internet
        let sid = wanSid
        let cHandle = controlFdHandle
        lock.unlock()

        let out = tls.drainOutgoing()
        guard !out.isEmpty else { return true }
        if isInternet {
            guard let sid = sid else { return false }
            var offset = 0
            while offset < out.count {
                let end = min(offset + 4096, out.count)
                if !networkBridge.writeChannel(sid: sid, channel: 1, data: out.subdata(in: offset..<end)) {
                    return false
                }
                offset = end
            }
            return true
        } else if let cHandle = cHandle, let rawFd = cHandle.acquire() {
            defer { cHandle.release() }
            return BsdSocket.writeAll(rawFd, out)
        } else {
            return false
        }
    }

    private func flushTlsToFd(_ tls: TlsRpkSession, fd: Int32, deadline: UInt64) -> Bool {
        let out = tls.drainOutgoing()
        return out.isEmpty || BsdSocket.writeAll(fd, out, deadline: deadline)
    }

    // ============================ 维护、轮询与清理 ============================

    /// 10ms 定时驱动 RtpVideoAssembler.poll()，确保静止画面尾包丢失时仍能及时触发 NACK/PLI 恢复。
    private func startAssemblerPollTimer(epoch: UInt64) {
        assemblerPollTimer?.cancel()
        let timer = DispatchSource.makeTimerSource(queue: mediaQueue)
        timer.schedule(deadline: .now() + 0.01, repeating: 0.01)
        timer.setEventHandler { [weak self] in
            guard let self = self, self.isCurrent(epoch) else { return }
            let frames = self.assembler.poll()
            self.lock.lock()
            let fCtx = self.feedbackSrtp
            let ext = self.extendedDesktop
            let awaitingIdr = self.needDisplayIdr
            let boundary = self.displayBoundary
            self.lock.unlock()
            for nack in self.assembler.consumeNacks() {
                let rtcp = RemoteProtocol.buildNackRtcp(baseSequence: nack.base, mask: nack.mask)
                if let protected = fCtx?.protectRtcp(rtcp) {
                    self.sendMediaPacket(protected)
                }
            }
            if !frames.isEmpty {
                self.deliverAssembledFrames(frames, ext: ext, awaitingIdr: awaitingIdr, boundary: boundary)
            }
            if self.assembler.consumePacketLossFlag() {
                self.requestKeyframe()
            }
        }
        timer.resume()
        lock.lock()
        assemblerPollTimer = timer
        lock.unlock()
    }

    private func startMaintenanceTimer(epoch: UInt64) {
        maintenanceTimer?.cancel()
        let timer = DispatchSource.makeTimerSource(queue: workQueue)
        timer.schedule(deadline: .now() + 0.25, repeating: 0.25)
        timer.setEventHandler { [weak self] in
            guard let self = self, self.isCurrent(epoch) else { return }
            let now = self.nowSec()
            self.lock.lock()
            let phase = self.sessionPhase
            let deadline = self.phaseDeadlineAt
            let lastSeen = self.lastSeenAt
            let lastKeepalive = self.lastKeepaliveAt
            let lastRtt = self.lastRttAt
            let lastStats = self.lastStatsAt
            let lastReport = self.lastReportAt
            let isInternet = self.internet
            let rk = self.routeKind
            let rttEnabled = self.rttProtocol
            let gotFirstFrame = self.firstFrameReceived
            let lastPli = self.lastFirstFramePliAt
            let pliAttempts = self.firstFramePliAttempts
            self.lock.unlock()

            if phase == .waitingApproval || {
                if case .passwordRequired = phase { return true }
                return false
            }() {
                if now > deadline {
                    self.failSession(phase: .interrupted(reason: "本次桌面请求已超时。", canRetry: false), transportLost: false)
                    return
                }
                if now - lastKeepalive >= 0.9 {
                    self.lock.lock()
                    self.lastKeepaliveAt = now
                    self.lock.unlock()
                    self.sendControlFrame(Data([UInt8(ascii: "K")]))
                }
            } else if phase == .viewing {
                let isRelay = (rk == .internetRelay)
                let timeout = (isInternet && isRelay) ? Self.wanRelayHeartbeatTimeoutSec
                    : (isInternet ? Self.wanDirectHeartbeatTimeoutSec : Self.lanHeartbeatTimeoutSec)
                if now - lastSeen > timeout {
                    self.failSession(phase: .interrupted(reason: "连接心跳超时。", canRetry: true), transportLost: true)
                    return
                }
                let keepaliveInterval: TimeInterval = isRelay ? 1.0 : 0.9
                if now - lastKeepalive >= keepaliveInterval {
                    self.lock.lock()
                    self.lastKeepaliveAt = now
                    self.lock.unlock()
                    self.sendControlFrame(Data([UInt8(ascii: "K")]))
                }
                // 首帧恢复：未收到首帧时按退避重发 PLI。
                if !gotFirstFrame && pliAttempts < 6 && now - lastPli >= 0.6 {
                    self.lock.lock()
                    self.lastFirstFramePliAt = now
                    self.firstFramePliAttempts += 1
                    self.lock.unlock()
                    self.requestKeyframe()
                }
                if rttEnabled && now - lastRtt >= 2.0 {
                    self.lock.lock()
                    self.lastRttAt = now
                    self.rttSequence &+= 1
                    self.pendingRttToken = self.rttSequence
                    self.pendingRttSentAt = now
                    let tok = self.pendingRttToken
                    self.lock.unlock()
                    self.sendControlFrame(RemoteProtocol.buildRttProbeMessage(tok))
                }
                // 定期上报 RTCP Receiver Report 驱动桌面端自适应拥塞控制。
                if now - lastReport >= 1.0 {
                    self.lock.lock()
                    self.lastReportAt = now
                    let fCtx = self.feedbackSrtp
                    let highSeq = self.highestVideoSeq
                    let dropped = UInt32(min(0x00FF_FFFF, self.droppedFramesSnapshot))
                    self.lock.unlock()
                    let rr = RemoteProtocol.buildReceiverReport(
                        fractionLost: 0,
                        cumulativeLost: dropped,
                        highestSequence: highSeq,
                        jitter: 0
                    )
                    if let protected = fCtx?.protectRtcp(rr) {
                        self.sendMediaPacket(protected)
                    }
                }
                if now - lastStats >= 1.0 {
                    let dt = max(0.001, now - lastStats)
                    self.lock.lock()
                    let fps = Int((Double(self.framesCount) / dt).rounded())
                    let mbps = (Double(self.bytesCount) * 8.0) / (dt * 1_000_000.0)
                    self.framesCount = 0
                    self.bytesCount = 0
                    self.lastStatsAt = now
                    self.lock.unlock()
                    self.publishState { s in
                        s.stats.fps = fps
                        s.stats.videoBitrateMbps = mbps
                    }
                }
            }
        }
        timer.resume()
        lock.lock()
        maintenanceTimer = timer
        lock.unlock()
    }

    private func resetSessionFieldsLocked() {
        wanSid = nil
        wanBinding = nil
        wanBindBytes = nil
        wanAwaitBind = false
        wanConnectedSlot = nil
        wanAuthSlot = nil
        controlClearBuffer = Data()
        controlAuthenticated = false
        requestedVersion = RemoteProtocol.optionsVersion23
        expectedFormatLimit = .avc420
        negotiatedFormatLimit = .avc420
        activeFormat = .avc420
        expectedQualityLimit = .fullHD
        negotiatedQualityLimit = .fullHD
        expectedFrameRateLimit = 60
        negotiatedFrameRateLimit = 60
        extendedDesktop = false
        richMedia = false
        adaptiveVideo = false
        macKeyboardProtocol = false
        rttProtocol = false
        frameRateProtocol = false
        codecProtocol = false
        cursorShapeProtocol = false
        capsLockProtocol = false
        bitrateControlSupported = false
        bitrateLimitMbps = 0
        appliedInitialBitrateLimit = false
        peerOs = 0
        localSoundId = 0
        peerSoundId = 0
        displayReady = true
        needDisplayIdr = false
        displayBoundary = 0
        listingDisplays = false
        announcedDisplays.removeAll()
        selectedDisplayId = nil
        inputSeq = 0
        moveFence = 0
        hasPendingPointerMove = false
        pointerSettleItem?.cancel()
        pointerSettleItem = nil
        rttSequence = 0
        pendingRttToken = 0
        pendingRttSentAt = 0
        framesCount = 0
        bytesCount = 0
        highestVideoSeq = 0
        droppedFramesSnapshot = 0
        lastDecodedTimestamp = nil
        firstFrameReceived = false
        firstFramePliAttempts = 0
        lastAuthMode = ""
        authRetryUsed = false
        pendingSubmitPassword = nil
        pendingRememberPassword = false
        remoteHost = ""
        remoteScopeId = 0
        remoteUdpPort = 0
    }

    private func failIfCurrent(epoch: UInt64, phase: SessionPhase) {
        guard isCurrent(epoch) else { return }
        failSession(phase: phase, transportLost: true)
    }

    private func failSession(phase: SessionPhase, transportLost: Bool) {
        disconnectInternal(notifyRemote: false, finalPhase: phase, transportLost: transportLost)
    }

    private func disconnectInternal(notifyRemote: Bool, finalPhase: SessionPhase?, transportLost: Bool = false) {
        lock.lock()
        stopRequested = true
        let mTimer = maintenanceTimer
        maintenanceTimer = nil
        let pTimer = assemblerPollTimer
        assemblerPollTimer = nil
        let settle = pointerSettleItem
        pointerSettleItem = nil
        let shouldNotify = notifyRemote && controlAuthenticated
        let sid = wanSid
        let connSlot = wanConnectedSlot
        let authSlot = wanAuthSlot
        let cHandle = controlFdHandle
        controlFdHandle = nil
        let uHandle = udpFdHandle
        udpFdHandle = nil
        let tls = controlTls
        controlTls = nil
        let vSrtp = videoSrtp
        videoSrtp = nil
        let fSrtp = feedbackSrtp
        feedbackSrtp = nil
        let aSrtp = audioSrtp
        audioSrtp = nil
        let ap = audioPlayer
        audioPlayer = nil
        if let next = finalPhase {
            sessionPhase = next
        }
        resetSessionFieldsLocked()
        lock.unlock()

        mTimer?.cancel()
        pTimer?.cancel()
        settle?.cancel()
        connSlot?.resolve(nil)
        authSlot?.resolve(false)

        if shouldNotify, let tls = tls {
            // 在 shutdown 前通过 controlQueue 安全发送停止帧（同时覆盖局域网 TCP 与公网通道）。
            let framed = Data([1, UInt8(ascii: "X")])
            let bridge = networkBridge
            let isLan = (cHandle != nil)
            controlQueue.async {
                if tls.writeClear(framed) {
                    let out = tls.drainOutgoing()
                    guard !out.isEmpty else { return }
                    if isLan, let cHandle = cHandle, let rawFd = cHandle.acquire() {
                        defer { cHandle.release() }
                        _ = BsdSocket.writeAll(rawFd, out, deadline: BsdSocket.deadline(afterMs: 300))
                    } else if let sid = sid {
                        var offset = 0
                        while offset < out.count {
                            let end = min(offset + 16384, out.count)
                            _ = bridge.writeChannel(sid: sid, channel: 1, data: out.subdata(in: offset..<end))
                            offset = end
                        }
                    }
                }
                if let sid = sid { bridge.stopCall(sid: sid, transportLost: transportLost) }
                // 停止帧发送完成后再关闭底层句柄与 TLS，确保对端能收到 'X' 原因帧。
                cHandle?.shutdownAndReleaseOwner()
                uHandle?.shutdownAndReleaseOwner()
                tls.close()
            }
        } else {
            if let sid = sid { networkBridge.stopCall(sid: sid, transportLost: transportLost) }
            // 递减 owner 引用并执行 shutdown；真正的 Darwin.close 仅在所有读写引用归零时执行。
            cHandle?.shutdownAndReleaseOwner()
            uHandle?.shutdownAndReleaseOwner()
            tls?.close()
        }

        ap?.close()
        mediaQueue.async { [weak self] in
            guard let self = self else { return }
            self.videoDecoder?.close()
            self.videoDecoder = nil
            self.assembler.reset()
        }
        vSrtp?.close()
        fSrtp?.close()
        aSrtp?.close()
        frameStore.clear()

        if let nextPhase = finalPhase {
            publishState { s in
                s.phase = nextPhase
                s.stats.fps = 0
                s.stats.videoBitrateMbps = 0
                s.stats.audioEnabled = false
                s.remoteCapsLock = nil
                s.remoteDisplays = []
                s.stats.remoteDisplays = []
                s.bitrateControlSupported = false
                s.bitrateLimitMbps = 0
                s.frameRateSupported = false
            }
        }
    }

    /// 脱敏桌面端停止原因，强制接管原因禁止自动重试。
    private static func sanitizeStopReason(_ raw: String) -> (text: String, canRetry: Bool) {
        let trimmed = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty else {
            return ("对方已结束本次桌面会话。", false)
        }
        if trimmed.contains("强制接管") {
            return ("当前连接已被其他设备强制接管并断开。", false)
        }
        if SessionMetrics.containsEndpointLeak(trimmed) {
            return ("对方已结束本次桌面会话。", false)
        }
        return (String(trimmed.prefix(120)), false)
    }

    private func isCurrent(_ epoch: UInt64) -> Bool {
        lock.lock()
        defer { lock.unlock() }
        return isCurrentLocked(epoch)
    }

    private func isCurrentLocked(_ epoch: UInt64) -> Bool {
        !stopRequested && epoch == sessionEpoch
    }

    private func nowSec() -> TimeInterval {
        Double(DispatchTime.now().uptimeNanoseconds) / 1_000_000_000.0
    }

    private func publishState(_ mutate: @escaping (inout RemoteSessionUiState) -> Void) {
        if Thread.isMainThread {
            var next = uiState
            mutate(&next)
            next.stats = next.stats.sanitized()
            uiState = next
        } else {
            DispatchQueue.main.async { [weak self] in
                guard let self = self else { return }
                var next = self.uiState
                mutate(&next)
                next.stats = next.stats.sanitized()
                self.uiState = next
            }
        }
    }
}
