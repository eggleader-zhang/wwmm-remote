import Combine
import Foundation
import WwmmNetwork

/// Go 网络层 `connected` 事件快照。
struct ConnectedCall: Equatable {
    let sid: String
    let route: String
    let host: Bool
    let peerId: String
    let peerKey: Data
    let platform: Int
    let kind: String
    let binding: Data

    var isRelay: Bool { route == "relay" }
    var isDirectPort: Bool { route == "direct_port" }
}

/// 网络层推送事件。
enum NetworkEvent {
    case connected(ConnectedCall)
    case ended(sid: String, message: String, holder: String)
    case dataLost(sid: String)
    case channelData(sid: String, channel: Int, data: Data)
    case securityAlert(message: String)
}

/// 网络事件监听器（使用弱引用包装防止循环引用）。
protocol NetworkBridgeListener: AnyObject {
    func networkBridge(_ bridge: NetworkBridge, didReceive event: NetworkEvent)
}

private struct WeakListener {
    weak var value: NetworkBridgeListener?
}

/// 全局 C 回调分发器：Go 回调只接收 user_data 指针，转发给对应 NetworkBridge 实例。
private func wwmmEventCallback(userData: UnsafeMutableRawPointer?, jsonBytes: UnsafePointer<UInt8>?, len: Int32) {
    guard let userData = userData, let jsonBytes = jsonBytes, len > 0 else { return }
    let data = Data(bytes: jsonBytes, count: Int(len))
    let bridge = Unmanaged<NetworkBridge>.fromOpaque(userData).takeUnretainedValue()
    bridge.enqueueEvent(data)
}

private func wwmmDeliverCallback(
    userData: UnsafeMutableRawPointer?,
    sidHex: UnsafePointer<CChar>?,
    channel: UInt8,
    dataPtr: UnsafePointer<UInt8>?,
    len: Int32
) {
    guard let userData = userData, let sidHex = sidHex, let dataPtr = dataPtr, len > 0 else { return }
    let sid = String(cString: sidHex)
    let data = Data(bytes: dataPtr, count: Int(len))
    let bridge = Unmanaged<NetworkBridge>.fromOpaque(userData).takeUnretainedValue()
    bridge.enqueueChannelData(sid: sid, channel: Int(channel), data: data)
}

/// Go `WwmmNetwork.xcframework` 进程内桥接器。
/// - 统一使用平台号 `iosAgentPlatform = 4`；
/// - 完整实现登录/注册/重置/刷新/登出/永久注销账号与设备管理；
/// - 所有 C 回调在拷贝字节后立即切回内部串行队列处理，绝不阻塞 Go 线程。
final class NetworkBridge: ObservableObject {
    private static let channelControl = 1
    private static let channelData = 2
    private static let channelMedia = 3
    private static let maxChannelPayload = 16384
    private static let requestTimeoutSeconds: TimeInterval = 20
    private static let tokenRefreshMarginSeconds: Int64 = 600
    private static let refreshIntervalSeconds: TimeInterval = 30

    private let identityStore: DeviceIdentityStore
    private let jsonSenderOverride: (([String: Any]) -> Bool)?
    private let workQueue = DispatchQueue(label: "com.wwmm.remote.ios.network", qos: .userInitiated)
    // 专用于将 Go cgo 线程送来的媒体/控制通道密文异步切出，避免回调期间反向 stop() 死锁。
    private let mediaDeliverQueue = DispatchQueue(label: "com.wwmm.remote.ios.network.deliver", qos: .userInteractive)
    private let stateLock = NSLock()
    // 串行化账号凭据提交（登录/注册/刷新/登出/永久注销），防止并发 TOCTOU 覆盖新登录态。
    private let accountSerialQueue = DispatchQueue(label: "com.wwmm.remote.ios.account.serial")
    private var handle: Int64 = 0
    private var started = false
    private var syncedRelayOnly: Bool?
    private var cachedDevices: [AccountDevice] = []
    // 每次 login/register/clearAccount 递增，refresh 不递增，避免登出/注销并发刷新时误跳过本地清理。
    private var accountEpoch: UInt64 = 0
    private var requestCounter: UInt64 = 0
    private var pending: [String: (ApiResult<Any>) -> Void] = [:]
    private var pendingTimers: [String: DispatchWorkItem] = [:]
    private var listeners: [WeakListener] = []
    private var refreshTimer: DispatchSourceTimer?
    private var isRefreshing = false

    @Published private(set) var accountState = AccountConnectionState()
    @Published private(set) var accountDevices: [AccountDevice] = []
    @Published private(set) var cloudConfigured: Bool = false
    @Published private(set) var lastNotice: String?

    init(identityStore: DeviceIdentityStore, jsonSender: (([String: Any]) -> Bool)? = nil) {
        self.identityStore = identityStore
        self.jsonSenderOverride = jsonSender
    }

    deinit {
        stop()
    }

    static func randomSessionId() -> String {
        var bytes = [UInt8](repeating: 0, count: 16)
        _ = SecRandomCopyBytes(kSecRandomDefault, bytes.count, &bytes)
        return Data(bytes).hexLower
    }

    static func isValidRoute(_ route: String) -> Bool {
        route == "direct" || route == "direct_port" || route == "relay"
    }

    func addListener(_ listener: NetworkBridgeListener) {
        stateLock.lock()
        listeners.removeAll { $0.value == nil || $0.value === listener }
        listeners.append(WeakListener(value: listener))
        stateLock.unlock()
    }

    func removeListener(_ listener: NetworkBridgeListener) {
        stateLock.lock()
        listeners.removeAll { $0.value == nil || $0.value === listener }
        stateLock.unlock()
    }

    /// 启动进程内 Go 网络实例与后台 Token 巡检（幂等）。
    func start() {
        stateLock.lock()
        if started {
            stateLock.unlock()
            return
        }
        let selfPtr = Unmanaged.passUnretained(self).toOpaque()
        let h = wwmm_net_create(selfPtr, wwmmEventCallback, wwmmDeliverCallback)
        guard h > 0 else {
            stateLock.unlock()
            return
        }
        handle = h
        started = true
        stateLock.unlock()

        startRefreshLoop()
        workQueue.async { [weak self] in
            guard let self = self else { return }
            Task {
                let configured = await self.checkCloudStatus()
                await MainActor.run { self.cloudConfigured = configured }
                if let profile = self.identityStore.snapshot().account,
                   !profile.accessToken.isEmpty,
                   isValidDeviceId(profile.deviceId) {
                    self.startAccountSession(profile, disconnectFirst: false)
                }
            }
        }
    }

    /// 幂等停止网络实例并等待所有在途 C 回调退出。
    func stop() {
        stateLock.lock()
        let timer = refreshTimer
        refreshTimer = nil
        let h = handle
        handle = 0
        started = false
        syncedRelayOnly = nil
        let callbacks = pending
        pending.removeAll()
        let timers = pendingTimers
        pendingTimers.removeAll()
        stateLock.unlock()

        timer?.cancel()
        timers.values.forEach { $0.cancel() }
        callbacks.values.forEach { $0(.failure(code: "closed", message: "网络连接已关闭")) }

        stateLock.lock()
        currentPhase = .loggedOut
        cachedDevices = []
        isRefreshing = false
        stateLock.unlock()

        if h > 0 {
            wwmm_net_destroy(h)
        }
    }

    // ============================ 内部回调派发 ============================

    fileprivate func enqueueEvent(_ jsonData: Data) {
        workQueue.async { [weak self] in
            self?.handleRawEvent(jsonData)
        }
    }

    fileprivate func enqueueChannelData(sid: String, channel: Int, data: Data) {
        // 必须切出 Go cgo 线程再派发，防止监听器调用 stop() 与 Go 回调锁互锁死锁。
        mediaDeliverQueue.async { [weak self] in
            self?.dispatchEvent(.channelData(sid: sid, channel: channel, data: data))
        }
    }

    private func dispatchEvent(_ event: NetworkEvent) {
        stateLock.lock()
        listeners.removeAll { $0.value == nil }
        let active = listeners.compactMap(\.value)
        stateLock.unlock()
        for listener in active {
            listener.networkBridge(self, didReceive: event)
        }
    }

    func clearLastNotice() {
        DispatchQueue.main.async { [weak self] in
            self?.lastNotice = nil
        }
    }

    // ============================ 账号 REST 命令 ============================

    func checkCloudStatus() async -> Bool {
        let result = await request(op: "cloud.status", extra: [:])
        if case .success(let value) = result, let dict = value as? [String: Any] {
            return (dict["configured"] as? Bool) == true
        }
        return false
    }

    func sendEmailCode(email: String, purpose: String) async -> ApiResult<Void> {
        let res = await request(op: "account.sendCode", extra: [
            "Email": email,
            "Purpose": purpose
        ])
        return res.mapVoid()
    }

    func register(
        email: String,
        password: String,
        code: String,
        nickname: String,
        deviceName: String
    ) async -> ApiResult<AuthData> {
        let pub = identityStore.publicKey()
        guard pub.count == 32 else {
            return .failure(code: "sign_error", message: "设备身份尚未就绪")
        }
        let res = await request(op: "account.register", extra: [
            "Email": email,
            "Password": password,
            "Code": code,
            "Nickname": nickname,
            "Name": sanitizeDeviceName(deviceName, fallback: "iPhone"),
            "Platform": iosAgentPlatform,
            "Key": pub.base64EncodedString()
        ])
        switch res {
        case .failure(let code, let message):
            return .failure(code: code, message: message)
        case .success(let raw):
            guard let auth = Self.parseAuthData(raw) else {
                return .failure(code: "server_error", message: "账号服务响应异常")
            }
            return accountSerialQueue.sync {
                let previous = identityStore.snapshot().account
                if let prev = previous, prev.userId != auth.userId {
                    identityStore.clearTofu()
                }
                let profile = auth.toProfile(relayOnly: false)
                stateLock.lock()
                accountEpoch &+= 1
                stateLock.unlock()
                identityStore.updateAccount(profile)
                startAccountSession(profile, disconnectFirst: true)
                return .success(auth)
            }
        }
    }

    func login(email: String, password: String, deviceName: String) async -> ApiResult<AuthData> {
        let pub = identityStore.publicKey()
        guard pub.count == 32 else {
            return .failure(code: "sign_error", message: "设备身份尚未就绪")
        }
        let res = await request(op: "account.login", extra: [
            "Email": email,
            "Password": password,
            "Name": sanitizeDeviceName(deviceName, fallback: "iPhone"),
            "Platform": iosAgentPlatform,
            "Key": pub.base64EncodedString()
        ])
        switch res {
        case .failure(let code, let message):
            return .failure(code: code, message: message)
        case .success(let raw):
            guard let auth = Self.parseAuthData(raw) else {
                return .failure(code: "server_error", message: "账号服务响应异常")
            }
            return accountSerialQueue.sync {
                let previous = identityStore.snapshot().account
                if let prev = previous, prev.userId != auth.userId {
                    identityStore.clearTofu()
                }
                let profile = auth.toProfile(relayOnly: previous?.relayOnly ?? false)
                stateLock.lock()
                accountEpoch &+= 1
                stateLock.unlock()
                identityStore.updateAccount(profile)
                startAccountSession(profile, disconnectFirst: true)
                return .success(auth)
            }
        }
    }

    func resetPassword(email: String, code: String, newPassword: String) async -> ApiResult<Void> {
        let res = await request(op: "account.resetPassword", extra: [
            "Email": email,
            "Code": code,
            "NewPassword": newPassword
        ])
        return res.mapVoid()
    }

    func refreshTokenIfNeeded(force: Bool = false) async -> ApiResult<AuthData> {
        stateLock.lock()
        if isRefreshing {
            stateLock.unlock()
            return .failure(code: "busy", message: "正在刷新登录状态")
        }
        guard let profile = identityStore.snapshot().account, !profile.refreshToken.isEmpty else {
            stateLock.unlock()
            return .failure(code: "invalid_token", message: "请先登录账号")
        }
        let now = Int64(Date().timeIntervalSince1970)
        if !force && profile.accessExpires > now + Self.tokenRefreshMarginSeconds {
            stateLock.unlock()
            return .failure(code: "not_needed", message: "")
        }
        isRefreshing = true
        stateLock.unlock()

        defer {
            stateLock.lock()
            isRefreshing = false
            stateLock.unlock()
        }

        let res = await request(op: "account.refresh", extra: ["RefreshToken": profile.refreshToken])
        return accountSerialQueue.sync {
            guard let current = identityStore.snapshot().account, current.refreshToken == profile.refreshToken else {
                return .failure(code: "invalid_token", message: "账号登录已失效，请重新登录")
            }
            switch res {
            case .failure(let code, let message):
                if Self.isSessionInvalidCode(code) {
                    clearLocalAccountSessionLocked("账号登录已失效，请重新登录")
                }
                return .failure(code: code, message: message)
            case .success(let raw):
                guard let auth = Self.parseAuthData(raw) else {
                    return .failure(code: "server_error", message: "账号服务响应异常")
                }
                identityStore.updateAccount(auth.toProfile(relayOnly: current.relayOnly))
                let updated = sendJson([
                    "Op": "token.update",
                    "AccessToken": auth.accessToken
                ])
                if updated && accountPhaseSnapshot() == .online {
                    sendSettings()
                }
                return .success(auth)
            }
        }
    }

    func logout() async -> ApiResult<Void> {
        let profile = identityStore.snapshot().account
        stateLock.lock()
        let startEpoch = accountEpoch
        stateLock.unlock()
        var res: ApiResult<Void> = .success(())
        if let token = profile?.accessToken, !token.isEmpty {
            res = (await request(op: "account.logout", extra: ["AccessToken": token])).mapVoid()
        }
        accountSerialQueue.sync {
            stateLock.lock()
            let sameSession = (accountEpoch == startEpoch)
            stateLock.unlock()
            guard sameSession else { return }
            clearLocalAccountSessionLocked("账号已退出登录。")
        }
        return res
    }

    /// 永久注销当前登录账号：校验当前密码后请求服务端永久删除账号与全部设备绑定。
    /// 仅在服务端明确成功或会话已撤销时清理本地账号凭据，本地局域网配对记录保留。
    func deleteAccount(password: String) async -> ApiResult<Void> {
        guard !password.isEmpty else {
            return .failure(code: "invalid_request", message: "请输入当前账号密码")
        }
        guard let profile = identityStore.snapshot().account else {
            return .failure(code: "invalid_token", message: "请先登录账号")
        }
        stateLock.lock()
        let startEpoch = accountEpoch
        stateLock.unlock()
        let res = (await request(op: "account.deleteAccount", extra: [
            "AccessToken": profile.accessToken,
            "Password": password
        ])).mapVoid()
        accountSerialQueue.sync {
            stateLock.lock()
            let sameSession = (accountEpoch == startEpoch)
            stateLock.unlock()
            guard sameSession else { return }
            switch res {
            case .success:
                clearLocalAccountSessionLocked("账号已永久注销。")
            case .failure(let code, _):
                if Self.isSessionInvalidCode(code) {
                    clearLocalAccountSessionLocked("账号登录已失效，请重新登录")
                }
            }
        }
        return res
    }

    func fetchDevices() async -> ApiResult<[AccountDevice]> {
        guard let profile = identityStore.snapshot().account else {
            return .failure(code: "invalid_token", message: "请先登录账号")
        }
        let res = await request(op: "account.devices", extra: ["AccessToken": profile.accessToken])
        switch res {
        case .failure(let code, let message):
            return .failure(code: code, message: message)
        case .success(let raw):
            guard let array = raw as? [[String: Any]] else {
                return .failure(code: "server_error", message: "账号服务响应异常")
            }
            let parsed = processDevices(array)
            return .success(parsed)
        }
    }

    func renameDevice(deviceId: String, newName: String) async -> ApiResult<AccountDevice> {
        guard isValidDeviceId(deviceId) else {
            return .failure(code: "invalid_request", message: "设备身份无效。")
        }
        guard let profile = identityStore.snapshot().account else {
            return .failure(code: "invalid_token", message: "请先登录账号")
        }
        let res = await request(op: "account.patchDevice", extra: [
            "DeviceID": deviceId,
            "Name": sanitizeDeviceName(newName, fallback: "设备"),
            "AccessToken": profile.accessToken
        ])
        switch res {
        case .failure(let code, let message):
            return .failure(code: code, message: message)
        case .success(let raw):
            guard let dict = raw as? [String: Any] else {
                return .failure(code: "server_error", message: "账号服务响应异常")
            }
            let existing = existingDevice(id: deviceId)
            let ownKey = identityStore.publicKey()
            let updated: AccountDevice
            if let existing = existing {
                let rawName = (dict["name"] as? String)?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
                updated = AccountDevice(
                    id: existing.id,
                    publicKey: existing.publicKey,
                    name: rawName.isEmpty ? existing.name : rawName,
                    os: existing.os,
                    online: (dict["online"] as? Bool) ?? existing.online,
                    receiving: (dict["receiving"] as? Bool) ?? existing.receiving,
                    requirePassword: (dict["require_password"] as? Bool) ?? existing.requirePassword,
                    accessMode: {
                        let m = (dict["access_mode"] as? String)?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
                        return m.isEmpty ? existing.accessMode : m
                    }(),
                    lastSeen: (dict["last_seen"] as? NSNumber)?.int64Value ?? existing.lastSeen,
                    isSelf: existing.isSelf || existing.publicKey == ownKey || existing.id == profile.deviceId
                )
            } else if let dev = Self.parseAccountDevice(dict) {
                updated = AccountDevice(
                    id: dev.id,
                    publicKey: dev.publicKey,
                    name: dev.name,
                    os: dev.os,
                    online: dev.online,
                    receiving: dev.receiving,
                    requirePassword: dev.requirePassword,
                    accessMode: dev.accessMode,
                    lastSeen: dev.lastSeen,
                    isSelf: dev.isSelf || dev.publicKey == ownKey || dev.id == profile.deviceId
                )
            } else {
                return .failure(code: "server_error", message: "账号服务响应异常")
            }
            replaceCachedDevice(updated)
            return .success(updated)
        }
    }

    func unbindDevice(deviceId: String) async -> ApiResult<Void> {
        guard isValidDeviceId(deviceId) else {
            return .failure(code: "invalid_request", message: "设备身份无效。")
        }
        guard let profile = identityStore.snapshot().account else {
            return .failure(code: "invalid_token", message: "请先登录账号")
        }
        let res = (await request(op: "account.deleteDevice", extra: [
            "DeviceID": deviceId,
            "AccessToken": profile.accessToken
        ])).mapVoid()
        if case .success = res {
            identityStore.removeTofu(deviceId: deviceId)
            removeCachedDevice(id: deviceId)
            // 解绑后立即同步最新 Peers 公钥表到 Go 侧。
            sendSettings()
        }
        return res
    }

    func setRelayOnly(_ relayOnly: Bool) {
        guard identityStore.snapshot().hasAccount else { return }
        identityStore.setRelayOnly(relayOnly)
        if accountPhaseSnapshot() == .online {
            sendSettings()
        }
    }

    // ============================ 呼叫与通道读写 ============================

    func dial(
        targetId: String,
        targetKey: Data,
        control: Bool,
        forceRelay: Bool = false,
        forceTakeover: Bool = false,
        presetSid: String? = nil
    ) -> String? {
        guard isValidDeviceId(targetId), targetKey.count == 32,
              let relayOnly = identityStore.snapshot().account?.relayOnly else { return nil }
        stateLock.lock()
        let needSync = (syncedRelayOnly != relayOnly)
        stateLock.unlock()
        if needSync && !sendSettings() {
            return nil
        }
        let sid = presetSid.flatMap { isValidSessionId($0) ? $0 : nil } ?? Self.randomSessionId()
        var payload: [String: Any] = [
            "Op": "dial",
            "Kind": control ? "control" : "view",
            "ID": targetId,
            "Relay": relayOnly || forceRelay,
            "SID": sid
        ]
        if forceTakeover {
            payload["Force"] = true
        }
        return sendJson(payload) ? sid : nil
    }

    func writeChannel(sid: String, channel: Int, data: Data) -> Bool {
        guard (Self.channelControl...Self.channelMedia).contains(channel),
              !data.isEmpty,
              data.count <= Self.maxChannelPayload,
              isValidSessionId(sid) else { return false }
        stateLock.lock()
        let h = handle
        stateLock.unlock()
        guard h > 0 else { return false }
        let code = sid.withCString { cSid in
            data.withUnsafeBytes { buf in
                wwmm_net_write_channel(
                    h,
                    cSid,
                    UInt8(channel),
                    buf.baseAddress?.assumingMemoryBound(to: UInt8.self),
                    Int32(data.count)
                )
            }
        }
        return code == 0
    }

    func stopCall(sid: String, transportLost: Bool) {
        guard !sid.isEmpty else { return }
        _ = sendJson([
            "Op": "stop",
            "SID": sid,
            "TransportLost": transportLost
        ])
    }

    // ============================ 底层 JSON 收发 ============================

    /// 为 Go 侧下发的 32 字节原始 SHA-256 摘要拼接 `"WWMM/wan/1/"` 域前缀后执行 Ed25519 签名。
    /// 严格对齐 network/internal/protocol/wire.go、桌面端与 Android 端。
    static func signChallengeDigest(_ digest: Data, using identityStore: DeviceIdentityStore) -> Data? {
        guard digest.count == 32 else { return nil }
        var payload = Data(ProtocolConstants.signDomain.utf8)
        payload.append(digest)
        guard let sig = identityStore.sign(payload),
              sig.count == ProtocolConstants.ed25519SignatureBytes else { return nil }
        return sig
    }

    /// 构造账号 WSS 长连 `Op: "start"` 命令载荷（包含必填 Hub 与平台号 iOS = 4）。
    static func makeStartCommandPayload(profile: AccountProfile, publicKey: Data) -> [String: Any]? {
        guard publicKey.count == ProtocolConstants.ed25519PublicKeyBytes,
              !profile.deviceId.isEmpty,
              !profile.hub.isEmpty,
              !profile.accessToken.isEmpty else { return nil }
        return [
            "Op": "start",
            "ID": profile.deviceId,
            "Hub": profile.hub,
            "Key": publicKey.base64EncodedString(),
            "Platform": iosAgentPlatform,
            "AccessToken": profile.accessToken,
            "Receive": false,
            "Relay": profile.relayOnly
        ]
    }

    /// 构造 Go 侧 `Op: "settings"` 命令载荷，附带通过 TOFU 校验的账号设备公钥表（deviceId -> base64(32B pubKey)）。
    static func makeSettingsCommandPayload(profile: AccountProfile, tofuKeys: [String: String]) -> [String: Any] {
        var peers: [String: String] = [:]
        for (id, hex) in tofuKeys {
            guard isValidDeviceId(id),
                  isValidPublicKeyHex(hex),
                  let key = Data(hexString: hex),
                  key.count == ProtocolConstants.ed25519PublicKeyBytes else { continue }
            peers[id] = key.base64EncodedString()
        }
        return [
            "Op": "settings",
            "Peers": peers,
            "Receive": false,
            "Relay": profile.relayOnly
        ]
    }

    private func startAccountSession(_ profile: AccountProfile, disconnectFirst: Bool) {
        let pub = identityStore.publicKey()
        guard let payload = Self.makeStartCommandPayload(profile: profile, publicKey: pub) else { return }
        if disconnectFirst {
            setCachedDevices([])
            // 切换账号或重新登录前先断开旧的长连，避免 Go 侧 start 因已有配置而被忽略。
            _ = sendJson(["Op": "disconnect"])
        }
        stateLock.lock()
        syncedRelayOnly = nil
        stateLock.unlock()
        publishAccountState(AccountConnectionState(phase: .connecting, message: "正在连接账号服务…"))
        if !sendJson(payload) {
            publishAccountState(AccountConnectionState(phase: .error, message: "无法连接账号服务，请检查网络"))
        }
    }

    @discardableResult
    private func sendSettings() -> Bool {
        let snapshot = identityStore.snapshot()
        guard let profile = snapshot.account else { return false }
        let payload = Self.makeSettingsCommandPayload(profile: profile, tofuKeys: snapshot.deviceKeyTofu)
        let sent = sendJson(payload)
        stateLock.lock()
        syncedRelayOnly = sent ? profile.relayOnly : nil
        stateLock.unlock()
        return sent
    }

    private func clearLocalAccountSessionLocked(_ notice: String) {
        stateLock.lock()
        accountEpoch &+= 1
        syncedRelayOnly = nil
        stateLock.unlock()
        _ = sendJson(["Op": "disconnect"])
        identityStore.clearAccount()
        setCachedDevices([])
        publishAccountState(AccountConnectionState(phase: .loggedOut, message: ""))
        DispatchQueue.main.async { [weak self] in
            self?.lastNotice = notice
        }
    }

    private func setCachedDevices(_ list: [AccountDevice]) {
        stateLock.lock()
        cachedDevices = list
        stateLock.unlock()
        DispatchQueue.main.async { [weak self] in
            self?.accountDevices = list
        }
    }

    private func existingDevice(id: String) -> AccountDevice? {
        stateLock.lock()
        defer { stateLock.unlock() }
        return cachedDevices.first { $0.id == id }
    }

    private func replaceCachedDevice(_ device: AccountDevice) {
        stateLock.lock()
        let next = cachedDevices.map { $0.id == device.id ? device : $0 }
        cachedDevices = next
        stateLock.unlock()
        DispatchQueue.main.async { [weak self] in
            self?.accountDevices = next
        }
    }

    private func removeCachedDevice(id: String) {
        stateLock.lock()
        let next = cachedDevices.filter { $0.id != id }
        cachedDevices = next
        stateLock.unlock()
        DispatchQueue.main.async { [weak self] in
            self?.accountDevices = next
        }
    }

    private func updatePresence(deviceId: String, online: Bool) {
        stateLock.lock()
        var changed = false
        let next = cachedDevices.map { dev -> AccountDevice in
            if dev.id == deviceId && dev.online != online {
                changed = true
                return AccountDevice(
                    id: dev.id,
                    publicKey: dev.publicKey,
                    name: dev.name,
                    os: dev.os,
                    online: online,
                    receiving: dev.receiving,
                    requirePassword: dev.requirePassword,
                    accessMode: dev.accessMode,
                    lastSeen: dev.lastSeen,
                    isSelf: dev.isSelf
                )
            }
            return dev
        }
        if changed {
            cachedDevices = next
        }
        stateLock.unlock()
        if changed {
            DispatchQueue.main.async { [weak self] in
                self?.accountDevices = next
            }
        }
    }

    private var currentPhase: AccountPhase = .loggedOut

    private func accountPhaseSnapshot() -> AccountPhase {
        stateLock.lock()
        defer { stateLock.unlock() }
        return currentPhase
    }

    private func publishAccountState(_ state: AccountConnectionState) {
        stateLock.lock()
        currentPhase = state.phase
        stateLock.unlock()
        DispatchQueue.main.async { [weak self] in
            self?.accountState = state
        }
    }

    private func sendJson(_ dict: [String: Any]) -> Bool {
        if let override = jsonSenderOverride {
            return override(dict)
        }
        guard let data = try? JSONSerialization.data(withJSONObject: dict) else { return false }
        stateLock.lock()
        let h = handle
        stateLock.unlock()
        guard h > 0 else { return false }
        let code = data.withUnsafeBytes { buf in
            wwmm_net_submit_json(h, buf.baseAddress?.assumingMemoryBound(to: UInt8.self), Int32(data.count))
        }
        return code == 0
    }

    private func request(op: String, extra: [String: Any]) async -> ApiResult<Any> {
        stateLock.lock()
        requestCounter += 1
        let reqId = "ios-\(requestCounter)"
        stateLock.unlock()

        var payload = extra
        payload["Op"] = op
        payload["ReqID"] = reqId

        return await withCheckedContinuation { continuation in
            // 使用局部独立锁保护 resumed，避免 self 释放期间 weak self == nil 触发双重 resume 崩溃。
            let resumeLock = NSLock()
            var resumed = false
            let finish: (ApiResult<Any>) -> Void = { [weak self] result in
                resumeLock.lock()
                if resumed {
                    resumeLock.unlock()
                    return
                }
                resumed = true
                resumeLock.unlock()

                var timer: DispatchWorkItem?
                if let self = self {
                    self.stateLock.lock()
                    self.pending.removeValue(forKey: reqId)
                    timer = self.pendingTimers.removeValue(forKey: reqId)
                    self.stateLock.unlock()
                }
                timer?.cancel()
                continuation.resume(returning: result)
            }

            let timeout = DispatchWorkItem {
                finish(.failure(code: "timeout", message: "请求超时，请检查网络连接"))
            }

            stateLock.lock()
            pending[reqId] = finish
            pendingTimers[reqId] = timeout
            stateLock.unlock()

            DispatchQueue.global(qos: .utility).asyncAfter(deadline: .now() + Self.requestTimeoutSeconds, execute: timeout)

            if !sendJson(payload) {
                finish(.failure(code: "network_error", message: "网络层尚未就绪"))
            }
        }
    }

    func handleRawEvent(_ data: Data) {
        guard let obj = (try? JSONSerialization.jsonObject(with: data)) as? [String: Any],
              let op = obj["Op"] as? String else { return }

        // 响应带 ReqID 的异步 REST 请求（严格限定 op == "response"）
        if op == "response", let reqId = obj["ReqID"] as? String, !reqId.isEmpty {
            stateLock.lock()
            let cb = pending[reqId]
            stateLock.unlock()
            if let cb = cb {
                let ok = (obj["OK"] as? Bool) ?? false
                if ok {
                    let payload = obj["Data"] ?? NSNull()
                    cb(.success(payload))
                } else {
                    let code = Self.sanitizeCloudToken((obj["Code"] as? String) ?? "", fallback: "server_error")
                    let message = Self.sanitizeCloudMessage((obj["Message"] as? String) ?? "")
                    cb(.failure(code: code, message: message))
                }
                return
            }
        }

        switch op {
        case "sign":
            guard let digestB64 = obj["Digest"] as? String,
                  let digest = Data(base64Encoded: digestB64),
                  let sig = Self.signChallengeDigest(digest, using: identityStore) else { return }
            _ = sendJson([
                "Op": "signed",
                "Digest": digest.base64EncodedString(),
                "Signature": sig.base64EncodedString()
            ])

        case "online":
            // Go agent.Event.Online bool 无 omitempty，JSON 恒含 "Online": false；不能读 obj["Online"] 判在线！
            guard let profile = identityStore.snapshot().account else { return }
            let id = (obj["ID"] as? String) ?? ""
            let hub = (obj["Hub"] as? String) ?? profile.hub
            guard id == profile.deviceId, hub == profile.hub else { return }
            publishAccountState(AccountConnectionState(phase: .online, message: "已连接"))
            sendSettings()

        case "offline":
            if identityStore.snapshot().hasAccount {
                let reason = (obj["Message"] as? String) ?? ""
                publishAccountState(AccountConnectionState(
                    phase: .offline,
                    message: Self.offlineText(reason)
                ))
            }

        case "presence":
            if let id = obj["ID"] as? String, !id.isEmpty {
                let online = (obj["Online"] as? Bool) ?? false
                updatePresence(deviceId: id, online: online)
            }

        case "devices":
            if let dataAny = obj["Data"] as? [[String: Any]] {
                _ = processDevices(dataAny)
            }

        case "error":
            guard let profile = identityStore.snapshot().account else { return }
            let message = (obj["Message"] as? String) ?? ""
            if message == "revoked" {
                if !profile.refreshToken.isEmpty {
                    Task { _ = await self.refreshTokenIfNeeded(force: true) }
                } else {
                    accountSerialQueue.sync {
                        if identityStore.snapshot().account?.deviceId == profile.deviceId {
                            clearLocalAccountSessionLocked("账号登录已失效，请重新登录")
                        }
                    }
                }
            } else {
                publishAccountState(AccountConnectionState(phase: .error, message: Self.offlineText(message)))
            }

        case "connected":
            guard let sid = obj["SID"] as? String, !sid.isEmpty else { return }
            guard isValidSessionId(sid),
                  let route = obj["Route"] as? String,
                  Self.isValidRoute(route),
                  let keyB64 = obj["Key"] as? String,
                  let peerKey = Data(base64Encoded: keyB64),
                  peerKey.count == 32,
                  let bindB64 = obj["Digest"] as? String,
                  let binding = Data(base64Encoded: bindB64),
                  binding.count == 32 else {
                // 非法 connected 载荷立即派发 ended，防止呼叫挂起至超时。
                dispatchEvent(.ended(sid: sid, message: "identity", holder: ""))
                return
            }
            let call = ConnectedCall(
                sid: sid,
                route: route,
                host: (obj["Host"] as? Bool) ?? false,
                peerId: (obj["ID"] as? String) ?? "",
                peerKey: peerKey,
                platform: (obj["Platform"] as? Int) ?? 0,
                kind: (obj["Kind"] as? String) ?? "",
                binding: binding
            )
            dispatchEvent(.connected(call))

        case "ended":
            guard let sid = obj["SID"] as? String, !sid.isEmpty else { return }
            let msg = (obj["Message"] as? String) ?? ""
            let holder = (obj["Holder"] as? String) ?? ""
            dispatchEvent(.ended(sid: sid, message: msg, holder: holder))

        case "dataLost":
            guard let sid = obj["SID"] as? String, !sid.isEmpty else { return }
            dispatchEvent(.dataLost(sid: sid))

        default:
            break
        }
    }

    @discardableResult
    func processDevices(_ rawList: [[String: Any]]) -> [AccountDevice] {
        let profile = identityStore.snapshot().account
        let ownKey = identityStore.publicKey()
        var result: [AccountDevice] = []
        for item in rawList {
            guard let parsed = Self.parseAccountDevice(item) else { continue }
            let localKey = (parsed.publicKey == ownKey)
            let localId = (profile != nil && parsed.id == profile!.deviceId)
            if localId && !localKey {
                dispatchEvent(.securityAlert(message: "本机设备公钥与账号记录不一致，已忽略该设备。"))
                continue
            }
            let isSelf = parsed.isSelf || localKey || localId
            if !isSelf {
                if !identityStore.checkAndRecordTofu(deviceId: parsed.id, publicKeyHex: parsed.publicKeyHex) {
                    dispatchEvent(.securityAlert(message: "设备 \(parsed.name) 的身份密钥发生变更，已阻止连接。"))
                    continue
                }
            }
            result.append(AccountDevice(
                id: parsed.id,
                publicKey: parsed.publicKey,
                name: parsed.name,
                os: parsed.os,
                online: parsed.online,
                receiving: parsed.receiving,
                requirePassword: parsed.requirePassword,
                accessMode: parsed.accessMode,
                lastSeen: parsed.lastSeen,
                isSelf: isSelf
            ))
        }
        setCachedDevices(result)
        // 更新完 TOFU 公钥表后立即同步 Peers 给 Go 侧，确保公网 dial 可用。
        sendSettings()
        return result
    }

    private func startRefreshLoop() {
        let timer = DispatchSource.makeTimerSource(queue: DispatchQueue.global(qos: .utility))
        timer.schedule(deadline: .now() + Self.refreshIntervalSeconds, repeating: Self.refreshIntervalSeconds)
        timer.setEventHandler { [weak self] in
            guard let self = self else { return }
            Task { _ = await self.refreshTokenIfNeeded(force: false) }
        }
        timer.resume()
        stateLock.lock()
        refreshTimer = timer
        stateLock.unlock()
    }

    private static func isSessionInvalidCode(_ code: String) -> Bool {
        code == "invalid_token" || code == "session_revoked" || code == "unauthorized"
    }

    private static func offlineText(_ code: String) -> String {
        switch code {
        case "clock_skew": return "设备系统时间与服务器偏差过大，请同步本机系统时间后重试。"
        case "certificate": return "无法验证服务器证书。请检查网络或联系管理员更新证书。"
        case "enroll": return "无法接入服务器，请检查一次性接入码。"
        case "revoked": return "服务器已撤销本机的接入权限。"
        case "address": return "账号服务配置无效，请检查网络或更新应用。"
        default: return "账号服务连接失败，请检查网络。"
        }
    }

    private static func sanitizeCloudToken(_ text: String, fallback: String) -> String {
        let trimmed = text.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty, trimmed.count <= 64 else { return fallback }
        return trimmed.allSatisfy { $0.isLetter || $0.isNumber || $0 == "_" || $0 == "-" } ? trimmed : fallback
    }

    private static func sanitizeCloudMessage(_ text: String) -> String {
        let trimmed = text.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty else { return "账号服务请求失败" }
        if trimmed.contains("://") || trimmed.contains("@") || SessionMetrics.containsEndpointLeak(trimmed) {
            return "账号服务请求失败"
        }
        return String(trimmed.prefix(200))
    }

    /// 解析后端 `protocol.AuthResponse` 嵌套结构（顶层 hub/access_token/refresh_token，user 与 device 为嵌套对象）。
    static func parseAuthData(_ raw: Any) -> AuthData? {
        guard let dict = raw as? [String: Any] else { return nil }
        let user = dict["user"] as? [String: Any]
        let device = dict["device"] as? [String: Any]
        let hub = (dict["hub"] as? String) ?? ""
        let accessToken = (dict["access_token"] as? String) ?? ""
        let refreshToken = (dict["refresh_token"] as? String) ?? ""
        let deviceId = (device?["id"] as? String)?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
        guard !hub.isEmpty,
              !accessToken.isEmpty,
              !refreshToken.isEmpty,
              isValidDeviceId(deviceId) else { return nil }
        return AuthData(
            hub: hub,
            userId: (user?["id"] as? String) ?? "",
            email: (user?["email"] as? String) ?? "",
            nickname: (user?["nickname"] as? String) ?? "",
            deviceId: deviceId,
            deviceName: (device?["name"] as? String) ?? "",
            accessToken: accessToken,
            accessExpires: (dict["access_expires"] as? NSNumber)?.int64Value ?? 0,
            refreshToken: refreshToken,
            refreshExpires: (dict["refresh_expires"] as? NSNumber)?.int64Value ?? 0
        )
    }

    /// 解析后端 `protocol.DeviceSummary` JSON（公钥字段为 Base64 编码的 `"pub"`）。
    static func parseAccountDevice(_ dict: [String: Any]) -> AccountDevice? {
        let id = (dict["id"] as? String)?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
        guard isValidDeviceId(id),
              let keyB64 = dict["pub"] as? String,
              let key = Data(base64Encoded: keyB64), key.count == ProtocolConstants.ed25519PublicKeyBytes else { return nil }
        let name = (dict["name"] as? String)?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
        let rawMode = (dict["access_mode"] as? String)?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
        return AccountDevice(
            id: id,
            publicKey: key,
            name: name.isEmpty ? "设备" : name,
            os: (dict["os"] as? NSNumber)?.intValue ?? 0,
            online: (dict["online"] as? Bool) ?? false,
            receiving: (dict["receiving"] as? Bool) ?? true,
            requirePassword: (dict["require_password"] as? Bool) ?? false,
            accessMode: rawMode.isEmpty ? AccessModes.direct : rawMode,
            lastSeen: (dict["last_seen"] as? NSNumber)?.int64Value ?? 0,
            isSelf: (dict["self"] as? Bool) ?? false
        )
    }
}

private extension ApiResult {
    func mapVoid() -> ApiResult<Void> {
        switch self {
        case .success: return .success(())
        case .failure(let code, let message): return .failure(code: code, message: message)
        }
    }
}
