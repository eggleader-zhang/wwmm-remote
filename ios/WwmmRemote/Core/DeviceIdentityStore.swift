import Combine
import Foundation
import Security
import UIKit

/// 持久化非敏感状态快照（配对记录、TOFU 公钥表与偏好设置）。
private struct NonSensitiveState: Codable {
    var pairedPeers: [String: PairedPeer] = [:]
    var tofuKeys: [String: String] = [:]
    var preferences: UserPreferences = UserPreferences()
}

/// Keychain / 敏感存储读取结果：严格区分不存在与暂时不可用，避免覆盖本机私钥。
enum SecretReadResult: Equatable {
    case found(Data)
    case notFound
    case unavailable(OSStatus)
}

/// 敏感凭据存储抽象：生产环境使用 Keychain，单元测试使用内存实现。
protocol SecretStorage: AnyObject {
    func read(key: String) -> Data?
    func readResult(key: String) -> SecretReadResult
    func write(key: String, data: Data)
    func remove(key: String)
}

extension SecretStorage {
    func readResult(key: String) -> SecretReadResult {
        if let data = read(key: key) {
            return .found(data)
        }
        return .notFound
    }
}

/// 基于 iOS Keychain（AfterFirstUnlockThisDeviceOnly）的敏感凭据存储。
final class KeychainSecretStorage: SecretStorage {
    private let service: String
    private let fallbackLock = NSLock()
    // 仅在未签名模拟器返回 errSecMissingEntitlement (-34018) 时提供内存兜底，避免启动崩溃。
    private var memoryFallback: [String: Data] = [:]

    init(service: String = "com.wwmm.remote.ios.identity") {
        self.service = service
    }

    func read(key: String) -> Data? {
        if case .found(let data) = readResult(key: key) {
            return data
        }
        return nil
    }

    func readResult(key: String) -> SecretReadResult {
        let query: [String: Any] = [
            kSecClass as String: kSecClassGenericPassword,
            kSecAttrService as String: service,
            kSecAttrAccount as String: key,
            kSecReturnData as String: true,
            kSecMatchLimit as String: kSecMatchLimitOne
        ]
        var result: AnyObject?
        let status = SecItemCopyMatching(query as CFDictionary, &result)
        if status == errSecSuccess, let data = result as? Data {
            return .found(data)
        }
        if status == errSecItemNotFound {
            return .notFound
        }
        if status == errSecMissingEntitlement {
            fallbackLock.lock()
            defer { fallbackLock.unlock() }
            if let data = memoryFallback[key] {
                return .found(data)
            }
            return .notFound
        }
        // 如设备首次解锁前触发 errSecInteractionNotAllowed，不可当作未创建覆盖身份。
        return .unavailable(status)
    }

    func write(key: String, data: Data) {
        let baseQuery: [String: Any] = [
            kSecClass as String: kSecClassGenericPassword,
            kSecAttrService as String: service,
            kSecAttrAccount as String: key
        ]
        let attrs: [String: Any] = [
            kSecValueData as String: data,
            kSecAttrAccessible as String: kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly
        ]
        var status = SecItemUpdate(baseQuery as CFDictionary, attrs as CFDictionary)
        if status == errSecItemNotFound {
            var addQuery = baseQuery
            addQuery[kSecValueData as String] = data
            addQuery[kSecAttrAccessible as String] = kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly
            status = SecItemAdd(addQuery as CFDictionary, nil)
        }
        if status == errSecMissingEntitlement {
            fallbackLock.lock()
            memoryFallback[key] = data
            fallbackLock.unlock()
        }
    }

    func remove(key: String) {
        let query: [String: Any] = [
            kSecClass as String: kSecClassGenericPassword,
            kSecAttrService as String: service,
            kSecAttrAccount as String: key
        ]
        let status = SecItemDelete(query as CFDictionary)
        if status == errSecMissingEntitlement {
            fallbackLock.lock()
            memoryFallback.removeValue(forKey: key)
            fallbackLock.unlock()
        }
    }
}

/// 内存敏感存储（供 XCTest 单元测试使用）。
final class InMemorySecretStorage: SecretStorage {
    private let lock = NSLock()
    private var map: [String: Data] = [:]

    func read(key: String) -> Data? {
        lock.lock()
        defer { lock.unlock() }
        return map[key]
    }

    func write(key: String, data: Data) {
        lock.lock()
        map[key] = data
        lock.unlock()
    }

    func remove(key: String) {
        lock.lock()
        map.removeValue(forKey: key)
        lock.unlock()
    }
}

/// 设备身份、配对信任库、账号凭据与用户偏好管理器。
/// - 32B Ed25519 私钥种子、账号双令牌、记住的固定密码均保存在 Keychain；
/// - 退出/注销账号仅清除账号凭据与 TOFU 表，严格保留局域网配对记录（pairedPeers）。
final class DeviceIdentityStore: ObservableObject {
    struct Snapshot: Equatable {
        var publicKeyHex: String
        var account: AccountProfile?
        var pairedPeers: [String: PairedPeer]
        var deviceKeyTofu: [String: String]
        var preferences: UserPreferences
        var hasAccount: Bool { account != nil }
    }

    private enum Keys {
        static let seed = "ed25519_seed"
        static let account = "account_profile"
        static let savedPasswordPrefix = "saved_pwd_"
        static let stateDefaults = "wwmm_identity_state_v1"
    }

    private let lock = NSLock()
    private let secrets: SecretStorage
    private let defaults: UserDefaults?
    private let encoder = JSONEncoder()
    private let decoder = JSONDecoder()

    private var seedBytes: Data
    private var publicKeyBytes: Data
    private var accountProfile: AccountProfile?
    private var state: NonSensitiveState

    @Published private(set) var snapshotState: Snapshot

    init(secrets: SecretStorage = KeychainSecretStorage(), defaults: UserDefaults? = .standard) {
        self.secrets = secrets
        self.defaults = defaults

        // 读取或生成设备 Ed25519 身份种子；Keychain 暂时不可用时绝不覆盖已有身份。
        switch secrets.readResult(key: Keys.seed) {
        case .found(let existing) where existing.count == ProtocolConstants.ed25519SeedBytes:
            if let pub = Ed25519.publicKey(fromSeed: existing) {
                seedBytes = existing
                publicKeyBytes = pub
            } else {
                seedBytes = Data()
                publicKeyBytes = Data()
            }
        case .found, .notFound:
            var generated = Ed25519.generateSeed()
            if generated == nil {
                var random = [UInt8](repeating: 0, count: ProtocolConstants.ed25519SeedBytes)
                if SecRandomCopyBytes(kSecRandomDefault, random.count, &random) == errSecSuccess {
                    generated = Data(random)
                }
            }
            if let newSeed = generated,
               newSeed.count == ProtocolConstants.ed25519SeedBytes,
               let newPub = Ed25519.publicKey(fromSeed: newSeed) {
                secrets.write(key: Keys.seed, data: newSeed)
                seedBytes = newSeed
                publicKeyBytes = newPub
            } else {
                // 生成失败绝不将全零私钥写入 Keychain。
                seedBytes = Data()
                publicKeyBytes = Data()
            }
        case .unavailable:
            // Keychain 暂不可读时仅保留空运行态，避免覆盖真实已保存的身份种子。
            seedBytes = Data()
            publicKeyBytes = Data()
        }

        // 读取账号资料。
        if let accountData = secrets.read(key: Keys.account),
           let profile = try? JSONDecoder().decode(AccountProfile.self, from: accountData) {
            accountProfile = profile
        } else {
            accountProfile = nil
        }

        // 读取非敏感状态。
        if let raw = defaults?.data(forKey: Keys.stateDefaults),
           let loaded = try? JSONDecoder().decode(NonSensitiveState.self, from: raw) {
            state = loaded
        } else {
            state = NonSensitiveState()
        }

        if state.preferences.deviceName.isEmpty {
            state.preferences.deviceName = Self.defaultDeviceName()
        }

        snapshotState = Snapshot(
            publicKeyHex: publicKeyBytes.hexLower,
            account: accountProfile,
            pairedPeers: state.pairedPeers,
            deviceKeyTofu: state.tofuKeys,
            preferences: state.preferences
        )
    }

    static func inMemory() -> DeviceIdentityStore {
        DeviceIdentityStore(secrets: InMemorySecretStorage(), defaults: nil)
    }

    private static func defaultDeviceName() -> String {
        if Thread.isMainThread {
            let model = UIDevice.current.name
            return sanitizeDeviceName(model.isEmpty ? "iPhone" : model, fallback: "iPhone")
        }
        return "iPhone"
    }

    func snapshot() -> Snapshot {
        lock.lock()
        defer { lock.unlock() }
        return Snapshot(
            publicKeyHex: publicKeyBytes.hexLower,
            account: accountProfile,
            pairedPeers: state.pairedPeers,
            deviceKeyTofu: state.tofuKeys,
            preferences: state.preferences
        )
    }

    func seed() -> Data {
        lock.lock()
        defer { lock.unlock() }
        return seedBytes
    }

    func publicKey() -> Data {
        lock.lock()
        defer { lock.unlock() }
        return publicKeyBytes
    }

    func publicKeyHex() -> String {
        lock.lock()
        defer { lock.unlock() }
        return publicKeyBytes.hexLower
    }

    func localDeviceName() -> String {
        lock.lock()
        defer { lock.unlock() }
        return sanitizeDeviceName(state.preferences.deviceName, fallback: "iPhone")
    }

    func sign(_ message: Data) -> Data? {
        lock.lock()
        let seed = seedBytes
        lock.unlock()
        return Ed25519.sign(seed: seed, message: message)
    }

    // ============================ 账号管理 ============================

    func updateAccount(_ profile: AccountProfile) {
        lock.lock()
        accountProfile = profile
        if let data = try? encoder.encode(profile) {
            secrets.write(key: Keys.account, data: data)
        }
        let next = makeSnapshotLocked()
        lock.unlock()
        publish(next)
    }

    func setRelayOnly(_ relayOnly: Bool) {
        lock.lock()
        guard var profile = accountProfile else {
            lock.unlock()
            return
        }
        profile.relayOnly = relayOnly
        accountProfile = profile
        if let data = try? encoder.encode(profile) {
            secrets.write(key: Keys.account, data: data)
        }
        let next = makeSnapshotLocked()
        lock.unlock()
        publish(next)
    }

    /// 清除账号登录态与 TOFU 记录，但严格保留本地局域网配对记录（pairedPeers）。
    func clearAccount() {
        lock.lock()
        accountProfile = nil
        secrets.remove(key: Keys.account)
        state.tofuKeys.removeAll()
        persistStateLocked()
        let next = makeSnapshotLocked()
        lock.unlock()
        publish(next)
    }

    // ============================ TOFU 公钥校验 ============================

    /// 仅清理 TOFU 公钥表（跨账号切换时调用，防止旧账号设备公钥污染新账号）。
    func clearTofu() {
        lock.lock()
        guard !state.tofuKeys.isEmpty else {
            lock.unlock()
            return
        }
        state.tofuKeys.removeAll()
        persistStateLocked()
        let next = makeSnapshotLocked()
        lock.unlock()
        publish(next)
    }

    /// 校验同账号设备公钥是否发生变更；首次记录返回 true，变更返回 false。
    func checkAndRecordTofu(deviceId: String, publicKeyHex: String) -> Bool {
        guard !deviceId.isEmpty, isValidPublicKeyHex(publicKeyHex) else { return false }
        lock.lock()
        defer { lock.unlock() }
        if let saved = state.tofuKeys[deviceId] {
            return saved == publicKeyHex
        }
        state.tofuKeys[deviceId] = publicKeyHex
        persistStateLocked()
        return true
    }

    func removeTofu(deviceId: String) {
        lock.lock()
        state.tofuKeys.removeValue(forKey: deviceId)
        persistStateLocked()
        lock.unlock()
    }

    // ============================ 局域网配对记录 ============================

    func savePairedPeer(_ publicKeyHex: String, peer: PairedPeer) {
        guard isValidPublicKeyHex(publicKeyHex) else { return }
        var sanitized = peer
        sanitized.name = sanitizeDeviceName(peer.name, fallback: "电脑")
        lock.lock()
        state.pairedPeers[publicKeyHex] = sanitized
        persistStateLocked()
        let next = makeSnapshotLocked()
        lock.unlock()
        publish(next)
    }

    /// 局域网直连成功后更新已保存的主机地址与端口。
    func updatePairedEndpoint(_ publicKeyHex: String, host: String, port: Int) {
        guard isValidPublicKeyHex(publicKeyHex), isValidNumericIp(host), (1...65535).contains(port) else { return }
        lock.lock()
        guard var existing = state.pairedPeers[publicKeyHex] else {
            lock.unlock()
            return
        }
        guard existing.savedHost != host || existing.savedPort != port else {
            lock.unlock()
            return
        }
        existing.savedHost = host
        existing.savedPort = port
        state.pairedPeers[publicKeyHex] = existing
        persistStateLocked()
        let next = makeSnapshotLocked()
        lock.unlock()
        publish(next)
    }

    func removePairedPeer(_ publicKeyHex: String) {
        lock.lock()
        state.pairedPeers.removeValue(forKey: publicKeyHex)
        secrets.remove(key: Keys.savedPasswordPrefix + publicKeyHex)
        persistStateLocked()
        let next = makeSnapshotLocked()
        lock.unlock()
        publish(next)
    }

    func isPaired(_ publicKeyHex: String) -> Bool {
        lock.lock()
        defer { lock.unlock() }
        return state.pairedPeers[publicKeyHex] != nil
    }

    // ============================ 固定密码记忆 ============================

    func savedPassword(for publicKeyHex: String) -> String? {
        guard isValidPublicKeyHex(publicKeyHex) else { return nil }
        lock.lock()
        defer { lock.unlock() }
        guard let data = secrets.read(key: Keys.savedPasswordPrefix + publicKeyHex) else { return nil }
        return String(data: data, encoding: .utf8)
    }

    func savePassword(_ password: String, for publicKeyHex: String) {
        guard isValidPublicKeyHex(publicKeyHex) else { return }
        lock.lock()
        defer { lock.unlock() }
        if password.isEmpty {
            secrets.remove(key: Keys.savedPasswordPrefix + publicKeyHex)
        } else if let data = password.data(using: .utf8) {
            secrets.write(key: Keys.savedPasswordPrefix + publicKeyHex, data: data)
        }
    }

    // ============================ 用户偏好 ============================

    func updatePreferences(_ transform: (inout UserPreferences) -> Void) {
        lock.lock()
        transform(&state.preferences)
        persistStateLocked()
        let next = makeSnapshotLocked()
        lock.unlock()
        publish(next)
    }

    private func persistStateLocked() {
        guard let defaults = defaults, let raw = try? encoder.encode(state) else { return }
        defaults.set(raw, forKey: Keys.stateDefaults)
    }

    private func makeSnapshotLocked() -> Snapshot {
        Snapshot(
            publicKeyHex: publicKeyBytes.hexLower,
            account: accountProfile,
            pairedPeers: state.pairedPeers,
            deviceKeyTofu: state.tofuKeys,
            preferences: state.preferences
        )
    }

    private func publish(_ next: Snapshot) {
        if Thread.isMainThread {
            snapshotState = next
        } else {
            // 在主线程重新拉取最新快照，避免后台旧快照晚到达覆盖主线程的新状态。
            DispatchQueue.main.async { [weak self] in
                guard let self = self else { return }
                self.snapshotState = self.snapshot()
            }
        }
    }
}
