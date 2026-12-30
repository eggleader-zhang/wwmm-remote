import Combine
import Foundation
import UIKit

/// 端到端远控会话控制器：
/// - 优先局域网 `"WMV3"` TCP + TLS 1.3 RPK + UDP 媒体直连（3.5 秒超时）；
/// - 失败且账号设备在线时自动降级到 Go `NetworkBridge` 公网通道（P2P 直连 / 固定端口直连 / 加密中继）；
/// - 完整支持访问密码、强制接管、多显示器切换、画质/帧率/H.265/码率上限调节、系统音频与剪贴板同步；
/// - 退出时释放所有 TLS/SRTP/Socket/VideoToolbox/AudioPlayer 资源。
final class RemoteSessionController: ObservableObject, NetworkBridgeListener {
    private static let lanTimeoutMs = 3500
    private static let wanConnectTimeoutSec: TimeInterval = 20
    private static let wanTlsTimeoutSec: TimeInterval = 10
    private static let waitingTimeoutSec: TimeInterval = 45
    private static let authTimeoutSec: TimeInterval = 60
    private static let lanHeartbeatTimeoutSec: TimeInterval = 4.5
    private static let wanHeartbeatTimeoutSec: TimeInterval = 14.0

    let frameStore = VideoFrameStore()

    @Published private(set) var uiState = RemoteSessionUiState()
    @Published private(set) var cursorNormalized = CGPoint(x: 0.5, y: 0.5)
    @Published var toastMessage: String?

    private let identityStore: DeviceIdentityStore
    private let networkBridge: NetworkBridge
    private let workQueue = DispatchQueue(label: "com.wwmm.remote.ios.session", qos: .userInteractive)
    private let mediaQueue = DispatchQueue(label: "com.wwmm.remote.ios.media", qos: .userInteractive)
    private let lock = NSLock()

    // 会话级上下文
    private var sessionEpoch: UInt64 = 0
    private var stopRequested = false
    private var currentDevice: MergedDevice?
    private var currentViewOnly = false
    private var interactive = false
    private var internet = false
    private var routeKind: ConnectionRouteKind = .lanDirect
    private var wanSid: String?
    private var wanBinding: Data?
    private var wanBindBytes: Data?
    private var wanAwaitBind = false
    private var wanConnectedWaiter: CheckedContinuation<ConnectedCall?, Never>?
    private var wanAuthWaiter: CheckedContinuation<Bool, Never>?

    private var controlFd: Int32 = -1
    private var udpFd: Int32 = -1
    private var remoteHost = ""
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
    private var expectedFrameRateLimit = 60
    private var extendedDesktop = false
    private var richMedia = false
    private var rttProtocol = false
    private var frameRateProtocol = false
    private var codecProtocol = false
    private var cursorShapeProtocol = false
    private var capsLockProtocol = false
    private var bitrateControlSupported = false
    private var bitrateLimitMbps = 0
    private var localSoundId: UInt32 = 0
    private var displayReady = true
    private var needDisplayIdr = false
    private var displayBoundary: Int32 = 0
    private var announcedDisplays: [RemoteDisplay] = []

    private var inputSeq: UInt32 = 0
    private var moveFence: UInt32 = 0
    private var lastSeenAt: TimeInterval = 0
    private var lastKeepaliveAt: TimeInterval = 0
    private var lastRttAt: TimeInterval = 0
    private var lastStatsAt: TimeInterval = 0
    private var phaseDeadlineAt: TimeInterval = 0
    private var rttSequence: UInt32 = 0
    private var pendingRttToken: UInt32 = 0
    private var pendingRttSentAt: TimeInterval = 0
    private var framesCount = 0
    private var bytesCount = 0
    private var maintenanceTimer: DispatchSourceTimer?
    private var lastAuthMode = ""
    private var authRetryUsed = false

    init(identityStore: DeviceIdentityStore, networkBridge: NetworkBridge) {
        self.identityStore = identityStore
        self.networkBridge = networkBridge
        networkBridge.addListener(self)
    }

    deinit {
        networkBridge.removeListener(self)
        disconnect()
    }

    // ============================ 对外控制入口 ============================

    func connect(to device: MergedDevice, viewOnly: Bool = false, forceTakeover: Bool = false) {
        disconnectInternal(notifyRemote: false, finalPhase: nil)
        lock.lock()
        sessionEpoch += 1
        let epoch = sessionEpoch
        stopRequested = false
        currentDevice = device
        currentViewOnly = viewOnly
        interactive = !viewOnly
        lock.unlock()

        let prefs = identityStore.snapshot().preferences
        publishState { s in
            s = RemoteSessionUiState(
                phase: .connecting,
                routeKind: .lanDirect,
                stats: SessionMetrics(
                    routeKind: .lanDirect,
                    quality: prefs.preferredQuality,
                    frameRate: supportedFrameRates.contains(prefs.preferredFps) ? prefs.preferredFps : 60
                ),
                viewOnly: viewOnly,
                touchMode: prefs.defaultTouchMode,
                clipboardSyncEnabled: prefs.autoClipboard,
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
        guard !password.isEmpty, let msg = RemoteProtocol.buildAuthResponse(password) else { return }
        if remember && lastAuthMode == AccessModes.fixedPassword, let keyHex = currentDevice?.publicKeyHex {
            identityStore.savePassword(password, for: keyHex)
        }
        sendControlFrame(msg)
        phaseDeadlineAt = nowSec() + Self.waitingTimeoutSec
        publishState { $0.phase = .waitingApproval }
    }

    func setTouchMode(_ mode: TouchMode) {
        publishState { $0.touchMode = mode }
    }

    func setQuality(_ quality: VideoQuality) {
        guard uiState.phase == .viewing else { return }
        sendControlFrame(RemoteProtocol.buildQualityMessage(quality))
        publishState { $0.stats.quality = quality }
    }

    func setFrameRate(_ fps: Int) {
        guard uiState.phase == .viewing, supportedFrameRates.contains(fps), frameRateProtocol else { return }
        sendControlFrame(RemoteProtocol.buildFrameRateMessage(fps))
        publishState { $0.stats.frameRate = fps }
    }

    func setVideoCodec(_ codec: VideoCodec) {
        guard uiState.phase == .viewing, !uiState.viewOnly, codecProtocol else { return }
        let target: VideoFormat = codec == .hevc ? .hevc420 : .avc420
        guard target <= negotiatedFormatLimit, target != activeFormat else { return }
        sendControlFrame(RemoteProtocol.buildCodecRequest(target))
    }

    func setBitrateLimitMbps(_ mbps: Int) {
        guard uiState.phase == .viewing, bitrateControlSupported, isValidBitrateLimitMbps(mbps) else { return }
        sendControlFrame(RemoteProtocol.buildBitrateLimitRequest(mbps))
    }

    func chooseDisplay(_ displayId: UInt64) {
        guard uiState.phase == .viewing, extendedDesktop, displayReady else { return }
        guard uiState.remoteDisplays.contains(where: { $0.id == displayId }) else { return }
        sendReset()
        displayReady = false
        needDisplayIdr = false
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
        guard uiState.phase == .viewing, richMedia else { return }
        if (localSoundId != 0) == enabled { return }
        let id: UInt32 = enabled ? ((UInt32.random(in: 1...0x3FFF_FFFF) << 1) | 1) : 0
        localSoundId = id
        if enabled {
            let p = AudioPlayer()
            p?.start()
            audioPlayer = p
        } else {
            audioPlayer?.close()
            audioPlayer = nil
        }
        sendControlFrame(RemoteProtocol.buildSoundMessage(id))
        publishState { $0.stats.audioEnabled = enabled }
    }

    func setClipboardSyncEnabled(_ enabled: Bool) {
        publishState { $0.clipboardSyncEnabled = enabled }
    }

    // ============================ 指针与键盘输入 ============================

    func moveCursor(normalized point: CGPoint) {
        guard canSendInput() else { return }
        let clamped = CGPoint(x: max(0, min(1, point.x)), y: max(0, min(1, point.y)))
        DispatchQueue.main.async { self.cursorNormalized = clamped }
        let x = Int((clamped.x * 65535.0).rounded())
        let y = Int((clamped.y * 65535.0).rounded())
        inputSeq &+= 1
        let frame = InputEncoder.packMove(fence: moveFence, sequence: inputSeq, x: x, y: y)
        if let rtcp = RemoteProtocol.buildPointerRtcp(frame),
           let protected = feedbackSrtp?.protectRtcp(rtcp) {
            sendMediaPacket(protected)
        } else {
            sendControlFrame(frame)
        }
    }

    func moveCursorRelative(dx: CGFloat, dy: CGFloat, containerSize: CGSize) {
        let w = max(1, containerSize.width)
        let h = max(1, containerSize.height)
        let next = CGPoint(
            x: cursorNormalized.x + dx / w,
            y: cursorNormalized.y + dy / h
        )
        moveCursor(normalized: next)
    }

    func sendMouseButton(down: Bool, button: Int = 1, mods: Int = 0, normalized point: CGPoint? = nil) {
        guard canSendInput() else { return }
        let pt = point ?? cursorNormalized
        let clamped = CGPoint(x: max(0, min(1, pt.x)), y: max(0, min(1, pt.y)))
        DispatchQueue.main.async { self.cursorNormalized = clamped }
        let x = Int((clamped.x * 65535.0).rounded())
        let y = Int((clamped.y * 65535.0).rounded())
        inputSeq &+= 1
        sendControlFrame(InputEncoder.packButton(down: down, sequence: inputSeq, x: x, y: y, mods: mods, button: button))
    }

    func sendWheel(dx: Int, dy: Int, pixels: Bool = true, mods: Int = 0) {
        guard canSendInput() else { return }
        let x = Int((cursorNormalized.x * 65535.0).rounded())
        let y = Int((cursorNormalized.y * 65535.0).rounded())
        inputSeq &+= 1
        sendControlFrame(InputEncoder.packWheel(sequence: inputSeq, x: x, y: y, mods: mods, pixels: pixels, dx: dx, dy: dy))
    }

    func sendText(_ text: String) {
        guard canSendInput(), !text.isEmpty else { return }
        for chunk in InputEncoder.packText(text) {
            sendControlFrame(chunk)
        }
    }

    func sendKey(down: Bool, usage: Int, letter: Character? = nil, mods: Int = 0, macKeyboard: Bool = false) {
        guard canSendInput() else { return }
        sendControlFrame(InputEncoder.packKey(down: down, hidUsage: usage, letter: letter, mods: mods, macKeyboard: macKeyboard))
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
        guard canSendInput() else { return }
        inputSeq &+= 1
        sendControlFrame(InputEncoder.packReset(sequence: inputSeq))
    }

    /// 向远端发送锁屏快捷键（macOS: Ctrl+Cmd+Q；Windows: Win+L）。
    func lockRemoteScreen() {
        guard canSendInput() else { return }
        if uiState.peerOs == DesktopOs.macOS {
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

    private func canSendInput() -> Bool {
        uiState.phase == .viewing && interactive && !uiState.viewOnly
    }

    // ============================ NetworkBridgeListener ============================

    func networkBridge(_ bridge: NetworkBridge, didReceive event: NetworkEvent) {
        switch event {
        case .connected(let call):
            if call.sid == wanSid {
                lock.lock()
                let waiter = wanConnectedWaiter
                wanConnectedWaiter = nil
                lock.unlock()
                waiter?.resume(returning: call)
            }
        case .ended(let sid, let message, let holder):
            guard sid == wanSid else { return }
            lock.lock()
            let connW = wanConnectedWaiter
            wanConnectedWaiter = nil
            let authW = wanAuthWaiter
            wanAuthWaiter = nil
            lock.unlock()
            connW?.resume(returning: nil)
            authW?.resume(returning: false)
            if message == "busy" {
                failSession(phase: .busyConfirm(deviceName: currentDevice?.name ?? "", holderName: holder), transportLost: false)
            } else if message == "preempted" {
                failSession(phase: .interrupted(reason: "当前会话已被其他设备接管。", canRetry: false), transportLost: false)
            } else if message == "closed" {
                failSession(phase: .interrupted(reason: "对方已结束本次桌面会话。", canRetry: false), transportLost: false)
            } else {
                failSession(phase: .interrupted(reason: "公网连接已断开。", canRetry: true), transportLost: true)
            }
        case .channelData(let sid, let channel, let data):
            guard sid == wanSid else { return }
            if channel == 1 {
                workQueue.async { [weak self] in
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
        let lan = device.lanDevice.flatMap { $0.canRequestDesktop(withInput: !viewOnly) ? $0 : nil }
        let account = device.accountDevice.flatMap { ($0.online && !$0.isSelf && $0.receiving && isValidDeviceId($0.id)) ? $0 : nil }

        guard lan != nil || account != nil else {
            failIfCurrent(epoch: epoch, phase: .interrupted(reason: "设备当前不可连接。", canRetry: true))
            return
        }

        if let lanDevice = lan {
            if establishLan(lan: lanDevice, peerKey: device.publicKey, forceTakeover: forceTakeover, epoch: epoch) {
                return
            }
            if !isCurrent(epoch) { return }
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

    private func establishLan(lan: LanDevice, peerKey: Data, forceTakeover: Bool, epoch: UInt64) -> Bool {
        let seed = identityStore.seed()
        guard seed.count == 32 else { return false }
        let fd = BsdSocket.connectTcp(host: lan.address, port: lan.port, timeoutMs: Self.lanTimeoutMs)
        guard fd >= 0 else { return false }

        let deadline = BsdSocket.deadline(afterMs: Self.lanTimeoutMs)
        guard BsdSocket.writeAll(fd, Data("WMV3".utf8)),
              let tls = TlsRpkSession.create(seed: seed, expectedPeerKey: peerKey, binding: nil, isServer: false) else {
            BsdSocket.close(fd)
            return false
        }

        var status = tls.feed(Data())
        guard status >= 0, flushTlsToFd(tls, fd: fd) else {
            tls.close()
            BsdSocket.close(fd)
            return false
        }
        while status == TlsRpkSession.feedContinue {
            guard isCurrent(epoch), let chunk = BsdSocket.readSome(fd, deadline: deadline) else {
                tls.close()
                BsdSocket.close(fd)
                return false
            }
            status = tls.feed(chunk)
            guard status >= 0, flushTlsToFd(tls, fd: fd) else {
                tls.close()
                BsdSocket.close(fd)
                return false
            }
        }
        guard status == TlsRpkSession.feedReady, let udp = BsdSocket.bindUdpAny() else {
            tls.close()
            BsdSocket.close(fd)
            return false
        }

        lock.lock()
        guard isCurrentLocked(epoch) else {
            lock.unlock()
            tls.close()
            BsdSocket.close(fd)
            BsdSocket.close(udp.fd)
            return false
        }
        controlFd = fd
        udpFd = udp.fd
        remoteHost = lan.address
        remoteUdpPort = 0
        controlTls = tls
        controlClearBuffer = Data()
        controlAuthenticated = true
        internet = false
        routeKind = .lanDirect
        requestedVersion = lan.desktopVersion > 0 ? lan.desktopVersion : RemoteProtocol.optionsVersion23
        lock.unlock()

        startUdpReader(fd: udp.fd, epoch: epoch)
        sendViewerRequest(localUdpPort: udp.port, lan: lan, forceTakeover: forceTakeover)
        startMaintenanceTimer(epoch: epoch)

        // 持续读取局域网 TCP 控制流
        DispatchQueue.global(qos: .userInteractive).async { [weak self] in
            while let self = self, self.isCurrent(epoch) {
                guard let chunk = BsdSocket.readSome(fd, deadline: nil) else { break }
                self.workQueue.async {
                    self.handleControlWire(chunk)
                }
            }
            if self?.isCurrent(epoch) == true {
                self?.failSession(phase: .interrupted(reason: "桌面连接已断开。", canRetry: true), transportLost: true)
            }
        }
        return true
    }

    private func establishWan(account: AccountDevice, peerKey: Data, forceTakeover: Bool, epoch: UInt64) {
        let seed = identityStore.seed()
        guard seed.count == 32,
              let sid = networkBridge.dial(
                targetId: account.id,
                targetKey: peerKey,
                control: interactive,
                forceTakeover: forceTakeover
              ) else {
            failIfCurrent(epoch: epoch, phase: .interrupted(reason: "无法发起公网连接。", canRetry: true))
            return
        }
        lock.lock()
        wanSid = sid
        internet = true
        requestedVersion = RemoteProtocol.optionsVersion23
        lock.unlock()

        let task = Task { [weak self] in
            guard let self = self else { return }
            let call: ConnectedCall? = await withCheckedContinuation { cont in
                self.lock.lock()
                self.wanConnectedWaiter = cont
                self.lock.unlock()
                DispatchQueue.global().asyncAfter(deadline: .now() + Self.wanConnectTimeoutSec) { [weak self] in
                    guard let self = self else { return }
                    self.lock.lock()
                    let w = self.wanConnectedWaiter
                    self.wanConnectedWaiter = nil
                    self.lock.unlock()
                    w?.resume(returning: nil)
                }
            }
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
            self.lock.lock()
            self.routeKind = kind
            self.wanBinding = connected.binding
            self.wanBindBytes = Data("wan/1".utf8) + connected.binding
            self.wanAwaitBind = false
            self.controlTls = tls
            self.controlClearBuffer = Data()
            self.controlAuthenticated = false
            self.lock.unlock()

            self.publishState { s in
                s.routeKind = kind
                s.stats.routeKind = kind
                s.stats.routeLabel = kind.label
            }

            let status = tls.feed(Data())
            _ = self.flushControlTlsOutgoing()
            if status == TlsRpkSession.feedReady {
                self.sendWanBindFrame()
            } else if status < 0 {
                self.failIfCurrent(epoch: epoch, phase: .interrupted(reason: "双方设备身份验证失败。", canRetry: false))
                return
            }

            let authOk: Bool = await withCheckedContinuation { cont in
                self.lock.lock()
                self.wanAuthWaiter = cont
                self.lock.unlock()
                DispatchQueue.global().asyncAfter(deadline: .now() + Self.wanTlsTimeoutSec) { [weak self] in
                    guard let self = self else { return }
                    self.lock.lock()
                    let w = self.wanAuthWaiter
                    self.wanAuthWaiter = nil
                    self.lock.unlock()
                    w?.resume(returning: false)
                }
            }
            guard self.isCurrent(epoch), authOk else {
                self.failIfCurrent(epoch: epoch, phase: .interrupted(reason: "公网加密握手超时。", canRetry: true))
                return
            }
            self.workQueue.async {
                self.sendViewerRequest(localUdpPort: 0, lan: nil, forceTakeover: false)
                self.startMaintenanceTimer(epoch: epoch)
            }
        }
        _ = task
    }

    private func sendWanBindFrame() {
        guard let bindBytes = wanBindBytes else { return }
        wanAwaitBind = true
        sendControlFrame(bindBytes)
    }

    private func sendViewerRequest(localUdpPort: Int, lan: LanDevice?, forceTakeover: Bool) {
        let prefs = identityStore.snapshot().preferences
        let version = internet ? RemoteProtocol.optionsVersion23 : requestedVersion
        extendedDesktop = internet ? true : (lan?.extendedDesktop ?? true)
        richMedia = internet ? true : (lan?.richMedia ?? true)
        rttProtocol = internet ? true : (lan?.rttProbe ?? true)
        frameRateProtocol = internet ? true : (lan?.frameRateControl ?? true)
        codecProtocol = internet ? true : (lan?.codecNegotiation ?? true)
        cursorShapeProtocol = internet ? true : (lan?.cursorShape ?? true)
        capsLockProtocol = internet ? true : (lan?.capsLockState ?? false)

        let localHevc = VideoDecoder.supportsHevcDecoding()
        let formatLimit: VideoFormat = localHevc ? .hevc420 : .avc420
        let preferredFormat: VideoFormat = (localHevc && prefs.preferredCodec == .hevc) ? .hevc420 : .avc420
        expectedFormatLimit = formatLimit
        expectedQualityLimit = prefs.preferredQuality
        expectedFrameRateLimit = supportedFrameRates.contains(prefs.preferredFps) ? prefs.preferredFps : 60

        let opts = RemoteProtocol.ViewerRequestOptions(
            interactive: interactive,
            internet: internet,
            localUdpPort: localUdpPort,
            platform: iosAgentPlatform,
            version: version,
            captureCursor: !(interactive && version >= 20 && codecProtocol && cursorShapeProtocol),
            formatLimit: formatLimit,
            preferredFormat: preferredFormat,
            qualityLimit: expectedQualityLimit,
            frameRateLimit: expectedFrameRateLimit,
            macKeyboard: false,
            cursorShape: cursorShapeProtocol,
            capsLock: capsLockProtocol,
            codecNegotiation: codecProtocol,
            rttProbe: rttProtocol,
            frameRateControl: frameRateProtocol,
            adaptiveVideo: true,
            richMedia: richMedia,
            extendedDesktop: extendedDesktop
        )

        lastSeenAt = nowSec()
        lastKeepaliveAt = lastSeenAt
        phaseDeadlineAt = lastSeenAt + Self.waitingTimeoutSec
        publishState { s in
            s.phase = .waitingApproval
            s.stats.routeKind = self.routeKind
            s.stats.routeLabel = self.routeKind.label
            s.stats.quality = self.expectedQualityLimit
            s.stats.frameRate = self.expectedFrameRateLimit
        }
        if !internet && forceTakeover {
            sendControlFrame(RemoteProtocol.buildTakeoverRequest())
        }
        sendControlFrame(RemoteProtocol.buildViewerRequest(opts))
    }

    // ============================ 控制帧收发 ============================

    private func handleControlWire(_ wire: Data) {
        guard let tls = controlTls else { return }
        let status = tls.feed(wire)
        _ = flushControlTlsOutgoing()
        if status < 0 {
            failSession(phase: .interrupted(reason: "桌面连接已断开。", canRetry: true), transportLost: true)
            return
        }
        if status == TlsRpkSession.feedReady && internet && !controlAuthenticated && !wanAwaitBind {
            sendWanBindFrame()
        }
        let clear = tls.readClear()
        if !clear.isEmpty {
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
            if wanAwaitBind {
                if frame == wanBindBytes {
                    wanAwaitBind = false
                    controlAuthenticated = true
                    lock.lock()
                    let w = wanAuthWaiter
                    wanAuthWaiter = nil
                    lock.unlock()
                    w?.resume(returning: true)
                } else {
                    failSession(phase: .interrupted(reason: "公网会话绑定校验失败。", canRetry: false), transportLost: false)
                    return
                }
            } else {
                handleControlFrame(frame)
            }
        }
    }

    private func handleControlFrame(_ frame: Data) {
        lastSeenAt = nowSec()
        guard let first = frame.first else { return }

        if uiState.phase == .waitingApproval || {
            if case .passwordRequired = uiState.phase { return true }
            return false
        }() {
            if let reply = RemoteProtocol.parseHostReply(
                frame,
                internet: internet,
                interactive: interactive,
                expectedFormatLimit: expectedFormatLimit,
                expectedQualityLimit: expectedQualityLimit,
                expectedFrameRateLimit: expectedFrameRateLimit
            ) {
                switch reply {
                case .authRequired(let mode, let retry):
                    lastAuthMode = mode
                    if mode == AccessModes.fixedPassword && !retry && !authRetryUsed,
                       let keyHex = currentDevice?.publicKeyHex,
                       let saved = identityStore.savedPassword(for: keyHex),
                       let msg = RemoteProtocol.buildAuthResponse(saved) {
                        authRetryUsed = true
                        sendControlFrame(msg)
                        phaseDeadlineAt = nowSec() + Self.waitingTimeoutSec
                        return
                    }
                    phaseDeadlineAt = nowSec() + Self.authTimeoutSec
                    publishState { $0.phase = .passwordRequired(mode: mode, retryAfterError: retry) }
                case .busy(let holder):
                    failSession(phase: .busyConfirm(deviceName: currentDevice?.name ?? "", holderName: holder), transportLost: false)
                case .denied(let reason):
                    failSession(phase: .interrupted(reason: reason, canRetry: false), transportLost: false)
                case .ended(let reason):
                    failSession(phase: .interrupted(reason: reason, canRetry: false), transportLost: false)
                case .interrupted:
                    failSession(phase: .interrupted(reason: "对方中断了连接。", canRetry: true), transportLost: true)
                case .ready(
                    let hostUdpPort, let peerOs, let format, let formatLimit,
                    let quality, _, let fps, _, _, _, let ext, let rich, _, _,
                    _, let rttP, let fpsP, let codecP, let cshapeP, let capsP, _, _
                ):
                    startViewing(
                        hostUdpPort: hostUdpPort,
                        peerOs: peerOs,
                        format: format,
                        formatLimit: formatLimit,
                        quality: quality,
                        fps: fps,
                        extended: ext,
                        rich: rich,
                        rttP: rttP,
                        fpsP: fpsP,
                        codecP: codecP,
                        cshapeP: cshapeP,
                        capsP: capsP
                    )
                }
                return
            }
            return
        }

        switch first {
        case UInt8(ascii: "K"):
            break
        case UInt8(ascii: "X"):
            let reason = frame.dropFirst().strictUTF8String() ?? "对方已结束本次桌面会话。"
            failSession(phase: .interrupted(reason: reason.isEmpty ? "对方已结束本次桌面会话。" : reason, canRetry: false), transportLost: false)
        case UInt8(ascii: "r"):
            if frame.count == 5 && frame.readU32BE(1) == pendingRttToken {
                let rttMs = Int(((nowSec() - pendingRttSentAt) * 1000).rounded())
                publishState { $0.stats.rttMs = max(0, rttMs) }
            }
        case UInt8(ascii: "q"):
            if frame.count == 2, let q = VideoQuality.fromWire(Int8(bitPattern: frame[frame.startIndex + 1])) {
                publishState { $0.stats.quality = q }
            }
        case UInt8(ascii: "g"):
            if frame.count == 2 {
                let fps = Int(frame[frame.startIndex + 1])
                if supportedFrameRates.contains(fps) {
                    publishState { $0.stats.frameRate = fps }
                }
            }
        case UInt8(ascii: "e"):
            if let (act, _) = RemoteProtocol.parseCodecAck(frame) {
                activeFormat = act
                videoDecoder?.switchCodec(act.codec)
                publishState { s in
                    s.videoCodec = act.codec
                    s.stats.videoCodec = act.codec
                }
            }
        case UInt8(ascii: "O"):
            if let mbps = RemoteProtocol.parseBitrateLimitAck(frame) {
                bitrateControlSupported = true
                bitrateLimitMbps = mbps
                publishState { s in
                    s.bitrateControlSupported = true
                    s.bitrateLimitMbps = mbps
                    s.stats.bitrateControlSupported = true
                    s.stats.bitrateLimitMbps = mbps
                }
            }
        case UInt8(ascii: "L"):
            announcedDisplays.removeAll()
        case UInt8(ascii: "d"):
            if let entry = RemoteProtocol.parseDisplayEntry(frame) {
                announcedDisplays.removeAll { $0.id == entry.id }
                announcedDisplays.append(entry)
            }
        case UInt8(ascii: "l"):
            let list = announcedDisplays
            publishState { s in
                s.remoteDisplays = list
                s.stats.remoteDisplays = list
                if s.stats.selectedDisplayId == nil {
                    s.stats.selectedDisplayId = list.first(where: { $0.primary })?.id ?? list.first?.id
                }
            }
        case UInt8(ascii: "T"), UInt8(ascii: "t"):
            if let sw = RemoteProtocol.parseDisplaySwitch(frame) {
                displayBoundary = sw.boundary
                displayReady = true
                needDisplayIdr = true
                assembler.reset()
                videoDecoder?.reset()
                sendControlFrame(RemoteProtocol.buildDisplayAck(UInt32(bitPattern: sw.boundary)))
                publishState { s in
                    s.stats.selectedDisplayId = sw.id
                    if let d = s.remoteDisplays.first(where: { $0.id == sw.id }) {
                        s.videoWidth = d.width
                        s.videoHeight = d.height
                    }
                }
            }
        default:
            break
        }
    }

    private func startViewing(
        hostUdpPort: Int,
        peerOs: Int,
        format: VideoFormat,
        formatLimit: VideoFormat,
        quality: VideoQuality,
        fps: Int,
        extended: Bool,
        rich: Bool,
        rttP: Bool,
        fpsP: Bool,
        codecP: Bool,
        cshapeP: Bool,
        capsP: Bool
    ) {
        guard let tls = controlTls,
              let keys = tls.exportKeyingMaterial(label: ProtocolConstants.exporterDesktopSrtp, context: nil, length: 60),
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

        videoSrtp = vCtx
        feedbackSrtp = fCtx
        audioSrtp = aCtx
        remoteUdpPort = hostUdpPort
        extendedDesktop = extended
        richMedia = rich
        rttProtocol = rttP
        frameRateProtocol = fpsP
        codecProtocol = codecP
        cursorShapeProtocol = cshapeP
        capsLockProtocol = capsP
        negotiatedFormatLimit = formatLimit
        activeFormat = format

        let info = tls.info()
        videoDecoder = VideoDecoder(codec: format.codec) { [weak self] pb, w, h in
            guard let self = self else { return }
            self.frameStore.update(pb, width: w, height: h)
            if self.uiState.videoWidth != w || self.uiState.videoHeight != h {
                self.publishState { s in
                    s.videoWidth = w
                    s.videoHeight = h
                }
            }
        }
        assembler.reset()
        lastStatsAt = nowSec()
        framesCount = 0
        bytesCount = 0

        publishState { s in
            s.phase = .viewing
            s.peerOs = peerOs
            s.videoCodec = format.codec
            s.hevcSupported = formatLimit >= .hevc420
            s.stats.tlsVersion = info.version
            s.stats.cipherSuite = info.cipher
            s.stats.quality = quality
            s.stats.frameRate = fps
            s.stats.videoCodec = format.codec
            s.stats.hevcSupported = formatLimit >= .hevc420
        }
        requestKeyframe()
    }

    // ============================ 媒体收发 ============================

    private func startUdpReader(fd: Int32, epoch: UInt64) {
        DispatchQueue.global(qos: .userInteractive).async { [weak self] in
            var buf = [UInt8](repeating: 0, count: 4096)
            while let self = self, self.isCurrent(epoch) {
                let n = recv(fd, &buf, buf.count, 0)
                if n > 0 {
                    let pkt = Data(buf[0..<n])
                    self.mediaQueue.async {
                        self.handleIncomingMedia(pkt)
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
            guard localSoundId != 0,
                  let plain = audioSrtp?.unprotectRtp(wire),
                  let parsed = RtpParser.parseAudioPacket(plain) else { return }
            audioPlayer?.playPacket(parsed.payload)
            return
        }
        guard let plain = videoSrtp?.unprotectRtp(wire) else { return }
        if plain.count > 20 { bytesCount += (plain.count - 20) }
        let frames = assembler.push(plain)
        for nack in assembler.consumeNacks() {
            let rtcp = RemoteProtocol.buildNackRtcp(baseSequence: nack.base, mask: nack.mask)
            if let protected = feedbackSrtp?.protectRtcp(rtcp) {
                sendMediaPacket(protected)
            }
        }
        for frame in frames {
            framesCount += 1
            if extendedDesktop && needDisplayIdr {
                let delta = Int32(bitPattern: frame.timestamp &- UInt32(bitPattern: displayBoundary))
                if !frame.keyframe || delta < 0 { continue }
                needDisplayIdr = false
            }
            videoDecoder?.decode(frame)
        }
        if assembler.consumePacketLossFlag() {
            requestKeyframe()
        }
    }

    private func requestKeyframe() {
        let pli = RemoteProtocol.buildPliRtcp()
        if let protected = feedbackSrtp?.protectRtcp(pli) {
            sendMediaPacket(protected)
        }
    }

    private func sendMediaPacket(_ wire: Data) {
        if internet {
            if let sid = wanSid {
                _ = networkBridge.writeChannel(sid: sid, channel: 3, data: wire)
            }
        } else if udpFd >= 0 && remoteUdpPort > 0 {
            BsdSocket.sendUdp(udpFd, host: remoteHost, port: remoteUdpPort, data: wire)
        }
    }

    private func sendControlFrame(_ payload: Data) {
        guard !payload.isEmpty, payload.count <= RemoteProtocol.maxControlFrameBytes,
              let tls = controlTls else { return }
        let framed = Data([UInt8(payload.count)]) + payload
        if tls.writeClear(framed) {
            _ = flushControlTlsOutgoing()
        }
    }

    private func flushControlTlsOutgoing() -> Bool {
        guard let tls = controlTls else { return false }
        let out = tls.drainOutgoing()
        guard !out.isEmpty else { return true }
        if internet {
            guard let sid = wanSid else { return false }
            var offset = 0
            while offset < out.count {
                let end = min(offset + 4096, out.count)
                if !networkBridge.writeChannel(sid: sid, channel: 1, data: out.subdata(in: offset..<end)) {
                    return false
                }
                offset = end
            }
            return true
        } else {
            return controlFd >= 0 && BsdSocket.writeAll(controlFd, out)
        }
    }

    private func flushTlsToFd(_ tls: TlsRpkSession, fd: Int32) -> Bool {
        let out = tls.drainOutgoing()
        return out.isEmpty || BsdSocket.writeAll(fd, out)
    }

    // ============================ 维护与清理 ============================

    private func startMaintenanceTimer(epoch: UInt64) {
        maintenanceTimer?.cancel()
        let timer = DispatchSource.makeTimerSource(queue: workQueue)
        timer.schedule(deadline: .now() + 0.25, repeating: 0.25)
        timer.setEventHandler { [weak self] in
            guard let self = self, self.isCurrent(epoch) else { return }
            let now = self.nowSec()
            let phase = self.uiState.phase
            if phase == .waitingApproval || {
                if case .passwordRequired = phase { return true }
                return false
            }() {
                if now > self.phaseDeadlineAt {
                    self.failSession(phase: .interrupted(reason: "本次桌面请求已超时。", canRetry: false), transportLost: false)
                    return
                }
                if now - self.lastKeepaliveAt >= 1.0 {
                    self.lastKeepaliveAt = now
                    self.sendControlFrame(Data([UInt8(ascii: "K")]))
                }
            } else if phase == .viewing {
                let timeout = self.internet ? Self.wanHeartbeatTimeoutSec : Self.lanHeartbeatTimeoutSec
                if now - self.lastSeenAt > timeout {
                    self.failSession(phase: .interrupted(reason: "连接心跳超时。", canRetry: true), transportLost: true)
                    return
                }
                if now - self.lastKeepaliveAt >= 1.0 {
                    self.lastKeepaliveAt = now
                    self.sendControlFrame(Data([UInt8(ascii: "K")]))
                }
                if self.rttProtocol && now - self.lastRttAt >= 2.0 {
                    self.lastRttAt = now
                    self.rttSequence &+= 1
                    self.pendingRttToken = self.rttSequence
                    self.pendingRttSentAt = now
                    self.sendControlFrame(RemoteProtocol.buildRttProbeMessage(self.pendingRttToken))
                }
                if now - self.lastStatsAt >= 1.0 {
                    let dt = max(0.001, now - self.lastStatsAt)
                    let fps = Int((Double(self.framesCount) / dt).rounded())
                    let mbps = (Double(self.bytesCount) * 8.0) / (dt * 1_000_000.0)
                    self.framesCount = 0
                    self.bytesCount = 0
                    self.lastStatsAt = now
                    self.publishState { s in
                        s.stats.fps = fps
                        s.stats.videoBitrateMbps = mbps
                    }
                }
            }
        }
        timer.resume()
        maintenanceTimer = timer
    }

    private func failIfCurrent(epoch: UInt64, phase: SessionPhase) {
        guard isCurrent(epoch) else { return }
        failSession(phase: phase, transportLost: true)
    }

    private func failSession(phase: SessionPhase, transportLost: Bool) {
        disconnectInternal(notifyRemote: false, finalPhase: phase, transportLost: transportLost)
    }

    private func disconnectInternal(notifyRemote: Bool, finalPhase: SessionPhase?, transportLost: Bool = false) {
        maintenanceTimer?.cancel()
        maintenanceTimer = nil

        if notifyRemote && controlAuthenticated {
            sendControlFrame(RemoteProtocol.buildStopMessage())
        }

        lock.lock()
        stopRequested = true
        let sid = wanSid
        wanSid = nil
        let connW = wanConnectedWaiter
        wanConnectedWaiter = nil
        let authW = wanAuthWaiter
        wanAuthWaiter = nil
        let cFd = controlFd
        controlFd = -1
        let uFd = udpFd
        udpFd = -1
        let tls = controlTls
        controlTls = nil
        let vSrtp = videoSrtp
        videoSrtp = nil
        let fSrtp = feedbackSrtp
        feedbackSrtp = nil
        let aSrtp = audioSrtp
        audioSrtp = nil
        let dec = videoDecoder
        videoDecoder = nil
        let ap = audioPlayer
        audioPlayer = nil
        localSoundId = 0
        controlAuthenticated = false
        wanAwaitBind = false
        lock.unlock()

        connW?.resume(returning: nil)
        authW?.resume(returning: false)
        if let sid = sid { networkBridge.stopCall(sid: sid, transportLost: transportLost) }
        dec?.close()
        ap?.close()
        vSrtp?.close()
        fSrtp?.close()
        aSrtp?.close()
        tls?.close()
        BsdSocket.close(cFd)
        BsdSocket.close(uFd)
        frameStore.clear()
        assembler.reset()

        if let nextPhase = finalPhase {
            publishState { s in
                s.phase = nextPhase
                s.stats.fps = 0
                s.stats.videoBitrateMbps = 0
                s.stats.audioEnabled = false
            }
        }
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
            uiState = next
        } else {
            DispatchQueue.main.async { [weak self] in
                guard let self = self else { return }
                var next = self.uiState
                mutate(&next)
                self.uiState = next
            }
        }
    }
}
