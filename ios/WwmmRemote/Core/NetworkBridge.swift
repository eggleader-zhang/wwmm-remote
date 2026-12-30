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
    private let workQueue = DispatchQueue(label: "com.wwmm.remote.ios.network", qos: .userInitiated)
    private let stateLock = NSLock()
    private var handle: Int64 = 0
    private var started = false
    private var syncedRelayOnly: Bool?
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

    init(identityStore: DeviceIdentityStore) {
        self.identityStore = identityStore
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
        started = true
        let selfPtr = Unmanaged.passUnretained(self).toOpaque()
        let h = wwmm_net_create(selfPtr, wwmmEventCallback, wwmmDeliverCallback)
        handle = h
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
                    self.startAccountSession(profile)
                }
            }
        }
    }

    /// 幂等停止网络实例并等待所有在途 C 回调退出。
    func stop() {
        refreshTimer?.cancel()
        refreshTimer = nil

        stateLock.lock()
        let h = handle
        handle = 0
        started = false
        let callbacks = pending
        pending.removeAll()
        let timers = pendingTimers
        pendingTimers.removeAll()
        stateLock.unlock()

        timers.values.forEach { $0.cancel() }
        callbacks.values.forEach { $0(.failure(code: "closed", message: "网络连接已关闭")) }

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
        dispatchEvent(.channelData(sid: sid, channel: channel, data: data))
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
            let profile = auth.toProfile(relayOnly: false)
            identityStore.updateAccount(profile)
            startAccountSession(profile)
            return .success(auth)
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
            let profile = auth.toProfile(relayOnly: identityStore.snapshot().account?.relayOnly ?? false)
            identityStore.updateAccount(profile)
            startAccountSession(profile)
            return .success(auth)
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
        guard let current = identityStore.snapshot().account, current.refreshToken == profile.refreshToken else {
            return .failure(code: "invalid_token", message: "账号登录已失效，请重新登录")
        }
        switch res {
        case .failure(let code, let message):
            if Self.isSessionInvalidCode(code) {
                clearLocalAccountSession("账号登录已失效，请重新登录")
            }
            return .failure(code: code, message: message)
        case .success(let raw):
            guard let auth = Self.parseAuthData(raw) else {
                return .failure(code: "server_error", message: "账号服务响应异常")
            }
            identityStore.updateAccount(auth.toProfile(relayOnly: current.relayOnly))
            _ = sendJson([
                "Op": "token.update",
                "AccessToken": auth.accessToken
            ])
            sendSettings()
            return .success(auth)
        }
    }

    func logout() async -> ApiResult<Void> {
        let profile = identityStore.snapshot().account
        var res: ApiResult<Void> = .success(())
        if let token = profile?.accessToken, !token.isEmpty {
            res = (await request(op: "account.logout", extra: ["AccessToken": token])).mapVoid()
        }
        if let current = identityStore.snapshot().account, current.refreshToken != profile?.refreshToken {
            return res
        }
        clearLocalAccountSession("账号已退出登录。")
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
        let res = (await request(op: "account.deleteAccount", extra: [
            "AccessToken": profile.accessToken,
            "Password": password
        ])).mapVoid()
        switch res {
        case .success:
            if identityStore.snapshot().account?.refreshToken == profile.refreshToken {
                clearLocalAccountSession("账号已永久注销。")
            }
        case .failure(let code, _):
            if code == "session_revoked" && identityStore.snapshot().account?.refreshToken == profile.refreshToken {
                clearLocalAccountSession("账号登录已失效，请重新登录")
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
            let updated = Self.parseAccountDevice(dict)
            if let dev = updated {
                DispatchQueue.main.async { [weak self] in
                    guard let self = self else { return }
                    self.accountDevices = self.accountDevices.map { $0.id == deviceId ? dev : $0 }
                }
                return .success(dev)
            }
            if let existing = accountDevices.first(where: { $0.id == deviceId }) {
                let name = (dict["name"] as? String)?.trimmingCharacters(in: .whitespacesAndNewlines)
                let patched = AccountDevice(
                    id: existing.id,
                    publicKey: existing.publicKey,
                    name: (name?.isEmpty == false ? name! : existing.name),
                    os: existing.os,
                    online: (dict["online"] as? Bool) ?? existing.online,
                    receiving: (dict["receiving"] as? Bool) ?? existing.receiving,
                    requirePassword: existing.requirePassword,
                    accessMode: (dict["access_mode"] as? String) ?? existing.accessMode,
                    lastSeen: existing.lastSeen,
                    isSelf: existing.isSelf
                )
                DispatchQueue.main.async { [weak self] in
                    guard let self = self else { return }
                    self.accountDevices = self.accountDevices.map { $0.id == deviceId ? patched : $0 }
                }
                return .success(patched)
            }
            return .failure(code: "server_error", message: "账号服务响应异常")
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
            DispatchQueue.main.async { [weak self] in
                self?.accountDevices.removeAll { $0.id == deviceId }
            }
        }
        return res
    }

    func setRelayOnly(_ relayOnly: Bool) {
        guard identityStore.snapshot().hasAccount else { return }
        identityStore.setRelayOnly(relayOnly)
        sendSettings()
    }

    // ============================ 呼叫与通道读写 ============================

    func dial(
        targetId: String,
        targetKey: Data,
        control: Bool,
        forceRelay: Bool = false,
        forceTakeover: Bool = false
    ) -> String? {
        guard isValidDeviceId(targetId), targetKey.count == 32,
              let relayOnly = identityStore.snapshot().account?.relayOnly else { return nil }
        if syncedRelayOnly != relayOnly {
            sendSettings()
        }
        let sid = Self.randomSessionId()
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
              sid.count == 32 else { return false }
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
                    buf.bindMemory(to: UInt8.self).baseAddress,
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

    private func startAccountSession(_ profile: AccountProfile) {
        let pub = identityStore.publicKey()
        guard pub.count == 32 else { return }
        syncedRelayOnly = profile.relayOnly
        publishAccountState(AccountConnectionState(phase: .connecting, message: "正在连接账号服务…"))
        _ = sendJson([
            "Op": "start",
            "AccessToken": profile.accessToken,
            "DeviceID": profile.deviceId,
            "ID": profile.deviceId,
            "Key": pub.base64EncodedString(),
            "Platform": iosAgentPlatform,
            "Receive": false,
            "Relay": profile.relayOnly
        ])
    }

    private func sendSettings() {
        guard let profile = identityStore.snapshot().account else { return }
        syncedRelayOnly = profile.relayOnly
        _ = sendJson([
            "Op": "settings",
            "Receive": false,
            "Relay": profile.relayOnly
        ])
    }

    private func clearLocalAccountSession(_ notice: String) {
        _ = sendJson(["Op": "logout"])
        identityStore.clearAccount()
        syncedRelayOnly = nil
        DispatchQueue.main.async { [weak self] in
            self?.accountDevices = []
            self?.accountState = AccountConnectionState(phase: .loggedOut, message: "")
            self?.lastNotice = notice
        }
    }

    private func publishAccountState(_ state: AccountConnectionState) {
        DispatchQueue.main.async { [weak self] in
            self?.accountState = state
        }
    }

    private func sendJson(_ dict: [String: Any]) -> Bool {
        guard let data = try? JSONSerialization.data(withJSONObject: dict) else { return false }
        stateLock.lock()
        let h = handle
        stateLock.unlock()
        guard h > 0 else { return false }
        let code = data.withUnsafeBytes { buf in
            wwmm_net_submit_json(h, buf.bindMemory(to: UInt8.self).baseAddress, Int32(data.count))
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
            var resumed = false
            let finish: (ApiResult<Any>) -> Void = { [weak self] result in
                self?.stateLock.lock()
                if resumed {
                    self?.stateLock.unlock()
                    return
                }
                resumed = true
                self?.pending.removeValue(forKey: reqId)
                let timer = self?.pendingTimers.removeValue(forKey: reqId)
                self?.stateLock.unlock()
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

    private func handleRawEvent(_ data: Data) {
        guard let obj = (try? JSONSerialization.jsonObject(with: data)) as? [String: Any],
              let op = obj["Op"] as? String else { return }

        // 响应带 ReqID 的异步 REST 请求
        if let reqId = obj["ReqID"] as? String, !reqId.isEmpty {
            stateLock.lock()
            let cb = pending[reqId]
            stateLock.unlock()
            if let cb = cb {
                let ok = (obj["OK"] as? Bool) ?? false
                if ok {
                    let payload = obj["Data"] ?? NSNull()
                    cb(.success(payload))
                } else {
                    let code = (obj["Code"] as? String) ?? "error"
                    let message = (obj["Message"] as? String) ?? "请求失败"
                    cb(.failure(code: code, message: message))
                }
                return
            }
        }

        switch op {
        case "sign":
            guard let digestB64 = obj["Digest"] as? String,
                  let digest = Data(base64Encoded: digestB64),
                  digest.starts(with: Data(ProtocolConstants.signDomain.utf8)),
                  let sig = identityStore.sign(digest) else { return }
            _ = sendJson([
                "Op": "signed",
                "Digest": digestB64,
                "Signature": sig.base64EncodedString()
            ])

        case "status", "online":
            let online = (obj["Online"] as? Bool) ?? (op == "online")
            if identityStore.snapshot().hasAccount {
                publishAccountState(AccountConnectionState(
                    phase: online ? .online : .offline,
                    message: online ? "已连接" : "正在重连…"
                ))
            }

        case "devices":
            if let dataAny = obj["Data"] as? [[String: Any]] {
                _ = processDevices(dataAny)
            }

        case "error":
            let message = (obj["Message"] as? String) ?? ""
            if message == "revoked" {
                Task { _ = await self.refreshTokenIfNeeded(force: true) }
            } else if !message.isEmpty {
                publishAccountState(AccountConnectionState(phase: .error, message: message))
            }

        case "connected":
            guard let sid = obj["SID"] as? String,
                  let route = obj["Route"] as? String,
                  Self.isValidRoute(route),
                  let keyB64 = obj["Key"] as? String,
                  let peerKey = Data(base64Encoded: keyB64),
                  peerKey.count == 32,
                  let bindB64 = obj["Digest"] as? String,
                  let binding = Data(base64Encoded: bindB64),
                  binding.count == 32 else { return }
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
            let sid = (obj["SID"] as? String) ?? ""
            let msg = (obj["Message"] as? String) ?? ""
            let holder = (obj["Holder"] as? String) ?? ""
            dispatchEvent(.ended(sid: sid, message: msg, holder: holder))

        case "dataLost":
            let sid = (obj["SID"] as? String) ?? ""
            dispatchEvent(.dataLost(sid: sid))

        default:
            break
        }
    }

    private func processDevices(_ rawList: [[String: Any]]) -> [AccountDevice] {
        var result: [AccountDevice] = []
        for item in rawList {
            guard let dev = Self.parseAccountDevice(item) else { continue }
            if !dev.isSelf {
                if !identityStore.checkAndRecordTofu(deviceId: dev.id, publicKeyHex: dev.publicKeyHex) {
                    dispatchEvent(.securityAlert(message: "设备 \(dev.name) 的身份密钥发生变更，已阻止连接。"))
                    continue
                }
            }
            result.append(dev)
        }
        DispatchQueue.main.async { [weak self] in
            self?.accountDevices = result
        }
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
        refreshTimer = timer
    }

    private static func isSessionInvalidCode(_ code: String) -> Bool {
        code == "invalid_token" || code == "session_revoked" || code == "unauthorized"
    }

    private static func parseAuthData(_ raw: Any) -> AuthData? {
        guard let dict = raw as? [String: Any],
              let hub = dict["hub"] as? String,
              let userId = dict["user_id"] as? String,
              let email = dict["email"] as? String,
              let deviceId = dict["device_id"] as? String,
              let accessToken = dict["access_token"] as? String,
              let refreshToken = dict["refresh_token"] as? String else { return nil }
        return AuthData(
            hub: hub,
            userId: userId,
            email: email,
            nickname: (dict["nickname"] as? String) ?? "",
            deviceId: deviceId,
            deviceName: (dict["device_name"] as? String) ?? "",
            accessToken: accessToken,
            accessExpires: (dict["access_expires"] as? NSNumber)?.int64Value ?? 0,
            refreshToken: refreshToken,
            refreshExpires: (dict["refresh_expires"] as? NSNumber)?.int64Value ?? 0
        )
    }

    private static func parseAccountDevice(_ dict: [String: Any]) -> AccountDevice? {
        guard let id = dict["id"] as? String, isValidDeviceId(id),
              let keyB64 = dict["public_key"] as? String,
              let key = Data(base64Encoded: keyB64), key.count == 32 else { return nil }
        let name = (dict["name"] as? String)?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
        return AccountDevice(
            id: id,
            publicKey: key,
            name: name.isEmpty ? "设备" : name,
            os: (dict["os"] as? NSNumber)?.intValue ?? 0,
            online: (dict["online"] as? Bool) ?? false,
            receiving: (dict["receiving"] as? Bool) ?? false,
            requirePassword: (dict["require_password"] as? Bool) ?? false,
            accessMode: (dict["access_mode"] as? String) ?? AccessModes.direct,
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
