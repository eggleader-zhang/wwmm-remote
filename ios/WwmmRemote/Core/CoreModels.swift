import Foundation

/// 桌面端 DesktopOS 枚举值（src/probe_message.h）：macOS = 1，Windows = 2，Android = 3，iOS = 4。
enum DesktopOs {
    static let macOS = 1
    static let windows = 2
    static let android = 3
    static let ios = 4

    /// 判断是否为仅主控端移动设备（Android / iOS）。
    static func isControllerOnly(_ os: Int) -> Bool {
        os == android || os == ios
    }

    static func name(_ os: Int) -> String {
        switch os {
        case macOS: return "macOS"
        case windows: return "Windows"
        case android: return "Android"
        case ios: return "iOS"
        default: return ""
        }
    }

    static func fromName(_ name: String) -> Int {
        switch name {
        case "macOS": return macOS
        case "Windows": return windows
        case "Android": return android
        case "iOS": return ios
        default: return 0
        }
    }
}

/// iOS 客户端接入信令与桌面请求使用的统一平台编号（iOS = 4）。
let iosAgentPlatform = DesktopOs.ios

/// 账号访问模式字符串（network/internal/protocol/wire.go）。
enum AccessModes {
    static let direct = "direct"
    static let fixedPassword = "fixed_password"
    static let oneTimePassword = "one_time_password"

    static func isValid(_ mode: String) -> Bool {
        mode == direct || mode == fixedPassword || mode == oneTimePassword
    }
}

/// 触控模式：默认使用触控板相对模式，可切换为直接触控。
enum TouchMode: String, Codable, CaseIterable, Identifiable {
    case trackpad
    case directTouch

    var id: String { rawValue }
    var label: String {
        switch self {
        case .trackpad: return "触控板"
        case .directTouch: return "直接触控"
        }
    }
}

/// 画质枚举，rawValue 严格对齐协议中的 qint8 线值。
enum VideoQuality: Int8, Codable, CaseIterable, Comparable, Identifiable {
    case hd = -1
    case fullHD = 0
    case qhd = 1
    case uhd = 2

    var id: Int8 { rawValue }
    var label: String {
        switch self {
        case .hd: return "720p"
        case .fullHD: return "1080p"
        case .qhd: return "1440p"
        case .uhd: return "4K"
        }
    }

    static func < (lhs: VideoQuality, rhs: VideoQuality) -> Bool {
        lhs.rawValue < rhs.rawValue
    }

    static func fromWire(_ value: Int8) -> VideoQuality? {
        VideoQuality(rawValue: value)
    }
}

/// 视频编码器。
enum VideoCodec: Int, Codable, CaseIterable, Identifiable {
    case h264 = 0
    case hevc = 1

    var id: Int { rawValue }
    var label: String {
        switch self {
        case .h264: return "H.264"
        case .hevc: return "H.265"
        }
    }
}

/// 协议 Format 单字节标识（Avc420 = 0，Hevc420 = 1，Hevc444 = 2）。
enum VideoFormat: UInt8, Comparable {
    case avc420 = 0
    case hevc420 = 1
    case hevc444 = 2

    var codec: VideoCodec {
        switch self {
        case .avc420: return .h264
        case .hevc420, .hevc444: return .hevc
        }
    }

    static func < (lhs: VideoFormat, rhs: VideoFormat) -> Bool {
        lhs.rawValue < rhs.rawValue
    }
}

/// 支持的码率上限档位（Mbps，0 表示自动）。
let supportedBitrateLimitsMbps = [0, 4, 8, 15, 30]

func isValidBitrateLimitMbps(_ mbps: Int) -> Bool {
    supportedBitrateLimitsMbps.contains(mbps)
}

func bitrateLimitLabel(_ mbps: Int) -> String {
    mbps > 0 ? "\(mbps)M" : "自动"
}

/// 支持的目标帧率档位。
let supportedFrameRates = [30, 60, 120]

/// 连接路径类型与界面文案（严禁暴露服务器地址或端口）。
enum ConnectionRouteKind: String, Equatable {
    case lanDirect
    case internetDirectPort
    case internetP2P
    case internetRelay

    var label: String {
        switch self {
        case .lanDirect: return "局域网直连"
        case .internetDirectPort: return "互联网 · 固定端口直连"
        case .internetP2P: return "互联网 · P2P 直连"
        case .internetRelay: return "互联网 · 加密中继"
        }
    }
}

/// 远端显示器条目。
struct RemoteDisplay: Identifiable, Equatable {
    let id: UInt64
    let name: String
    let width: Int
    let height: Int
    let primary: Bool
}

/// 桌面端 DesktopAccess 枚举（src/discovery.h）。
enum DesktopAccess: Equatable {
    case incompatible
    case unspecified
    case viewOnly
    case control
}

/// 局域网 mDNS 发现的桌面设备。
struct LanDevice: Identifiable, Equatable {
    let publicKey: Data
    let name: String
    let os: String
    let address: String
    let port: Int
    var desktop: DesktopAccess = .unspecified
    var extendedDesktop = false
    var richMedia = false
    var adaptiveVideo = false
    var macKeyboard = false
    var cursorVisibility = false
    var rttProbe = false
    var frameRateControl = false
    var hevc = false
    var hevc444 = false
    var codecNegotiation = false
    var cursorShape = false
    var capsLockState = false
    var initialMediaPrefs = false
    var stopReason = false
    var desk = ""
    var input = ""
    var linkHint: String?
    /// mDNS 解析出的网卡索引，用于 `fe80::` 链路本地 IPv6 连接设置 sin6_scope_id。
    var interfaceIndex: UInt32 = 0
    var lastSeen: Int64 = 0

    var id: String { publicKeyHex }
    var publicKeyHex: String { publicKey.hexLower }

    /// 与桌面端 desktopVersion() 完全一致的能力版本换算。
    var desktopVersion: Int {
        if stopReason { return 23 }
        if initialMediaPrefs { return 22 }
        if capsLockState { return 21 }
        if cursorShape { return 20 }
        if !extendedDesktop { return 0 }
        if !richMedia { return 12 }
        if !adaptiveVideo { return 13 }
        if !cursorVisibility { return macKeyboard ? 15 : 14 }
        if !rttProbe { return 16 }
        if !frameRateControl { return 17 }
        if codecNegotiation || hevc { return 19 }
        return 18
    }

    func canRequestDesktop(withInput: Bool) -> Bool {
        desktop != .incompatible && (!withInput || desktop != .viewOnly)
    }
}

/// 单台账号设备摘要（对应 protocol.DeviceSummary）。
struct AccountDevice: Identifiable, Equatable {
    let id: String
    let publicKey: Data
    let name: String
    let os: Int
    let online: Bool
    let receiving: Bool
    let requirePassword: Bool
    let accessMode: String
    let lastSeen: Int64
    let isSelf: Bool

    var publicKeyHex: String { publicKey.hexLower }
}

/// 账号登录资料（敏感令牌存 Keychain）。
struct AccountProfile: Codable, Equatable {
    var hub: String
    var userId: String
    var email: String
    var nickname: String
    var deviceId: String
    var accessToken: String
    var accessExpires: Int64
    var refreshToken: String
    var refreshExpires: Int64
    var relayOnly: Bool = false
}

/// 登录/注册/刷新返回的数据。
struct AuthData: Equatable {
    let hub: String
    let userId: String
    let email: String
    let nickname: String
    let deviceId: String
    let deviceName: String
    let accessToken: String
    let accessExpires: Int64
    let refreshToken: String
    let refreshExpires: Int64

    func toProfile(relayOnly: Bool) -> AccountProfile {
        AccountProfile(
            hub: hub,
            userId: userId,
            email: email,
            nickname: nickname,
            deviceId: deviceId,
            accessToken: accessToken,
            accessExpires: accessExpires,
            refreshToken: refreshToken,
            refreshExpires: refreshExpires,
            relayOnly: relayOnly
        )
    }
}

/// 本地已配对的局域网设备记录。
struct PairedPeer: Codable, Equatable {
    var name: String
    var savedHost: String
    var savedPort: Int
    var pairedAt: Int64

    init(name: String, savedHost: String = "", savedPort: Int = 0, pairedAt: Int64 = Int64(Date().timeIntervalSince1970)) {
        self.name = name
        self.savedHost = savedHost
        self.savedPort = savedPort
        self.pairedAt = pairedAt
    }
}

/// 用户偏好设置（向后兼容旧版持久化 JSON）。
struct UserPreferences: Codable, Equatable {
    var preferredQuality: VideoQuality = .fullHD
    var preferredFps: Int = 60
    var preferredCodec: VideoCodec = .hevc
    var preferredBitrateMbps: Int = 0
    var autoAudio: Bool = false
    var defaultTouchMode: TouchMode = .trackpad
    var autoClipboard: Bool = true
    var deviceName: String = ""
    /// 外接键鼠接入时自动隐藏虚拟快捷键栏与软键盘栏。
    var autoHideVirtualControlsWithHardwareInput: Bool = true
    /// 外接鼠标/触控板接入时在远控会话中默认启用指针锁定相对模式。
    var preferPointerLock: Bool = true
    /// 按照自然滚动方向映射触控板与滚轮滚动（对齐桌面端与 Android v3.4.3+）。
    var naturalScroll: Bool = true

    enum CodingKeys: String, CodingKey {
        case preferredQuality
        case preferredFps
        case preferredCodec
        case preferredBitrateMbps
        case autoAudio
        case defaultTouchMode
        case autoClipboard
        case deviceName
        case autoHideVirtualControlsWithHardwareInput
        case preferPointerLock
        case naturalScroll
    }

    init() {}

    init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        preferredQuality = try c.decodeIfPresent(VideoQuality.self, forKey: .preferredQuality) ?? .fullHD
        preferredFps = try c.decodeIfPresent(Int.self, forKey: .preferredFps) ?? 60
        preferredCodec = try c.decodeIfPresent(VideoCodec.self, forKey: .preferredCodec) ?? .hevc
        preferredBitrateMbps = try c.decodeIfPresent(Int.self, forKey: .preferredBitrateMbps) ?? 0
        autoAudio = try c.decodeIfPresent(Bool.self, forKey: .autoAudio) ?? false
        defaultTouchMode = try c.decodeIfPresent(TouchMode.self, forKey: .defaultTouchMode) ?? .trackpad
        autoClipboard = try c.decodeIfPresent(Bool.self, forKey: .autoClipboard) ?? true
        deviceName = try c.decodeIfPresent(String.self, forKey: .deviceName) ?? ""
        autoHideVirtualControlsWithHardwareInput =
            try c.decodeIfPresent(Bool.self, forKey: .autoHideVirtualControlsWithHardwareInput) ?? true
        preferPointerLock = try c.decodeIfPresent(Bool.self, forKey: .preferPointerLock) ?? true
        naturalScroll = try c.decodeIfPresent(Bool.self, forKey: .naturalScroll) ?? true
    }
}

/// 首页展示用的合并设备模型（仅含可控桌面设备，排除 Android/iOS）。
struct MergedDevice: Identifiable, Equatable {
    let publicKey: Data
    let name: String
    let os: String
    let lanDevice: LanDevice?
    let pairedPeer: PairedPeer?
    let accountDevice: AccountDevice?

    var id: String { publicKeyHex }
    var publicKeyHex: String { publicKey.hexLower }
    var isPaired: Bool { pairedPeer != nil }
    var isLanAvailable: Bool { lanDevice != nil }
    var isAccountOnline: Bool {
        guard let dev = accountDevice else { return false }
        return dev.online && !dev.isSelf && dev.receiving
    }
    var isOnline: Bool { isLanAvailable || isAccountOnline }
    var canControl: Bool {
        if let lan = lanDevice, isPaired, lan.canRequestDesktop(withInput: true) { return true }
        return isAccountOnline
    }
    var canViewOnly: Bool {
        if let lan = lanDevice, isPaired, lan.canRequestDesktop(withInput: false) { return true }
        return isAccountOnline
    }
    var pathSummary: String {
        if isLanAvailable && isPaired && isAccountOnline { return "局域网 · 公网" }
        if isLanAvailable && isPaired { return "局域网直连" }
        if isAccountOnline { return "账号在线" }
        if isLanAvailable { return "局域网可配对" }
        if accountDevice != nil { return "离线" }
        if pairedPeer != nil { return "已配对（离线）" }
        return "未配对"
    }
}

/// 账号长连阶段。
enum AccountPhase: Equatable {
    case loggedOut
    case connecting
    case online
    case offline
    case error
}

/// 账号长连状态快照（不含任何服务器地址、IP 或端口）。
struct AccountConnectionState: Equatable {
    var phase: AccountPhase = .loggedOut
    var message: String = ""
}

/// REST 接口调用结果。
enum ApiResult<T> {
    case success(T)
    case failure(code: String, message: String)

    var isSuccess: Bool {
        if case .success = self { return true }
        return false
    }
}

/// 会话状态机。
enum SessionPhase: Equatable {
    case idle
    case connecting
    case waitingApproval
    case busyConfirm(deviceName: String, holderName: String)
    case passwordRequired(mode: String, retryAfterError: Bool)
    case viewing
    case interrupted(reason: String, canRetry: Bool)
}

/// 会话指标（严禁包含任何中继 IP、域名或端口）。
struct SessionMetrics: Equatable {
    var routeKind: ConnectionRouteKind = .lanDirect
    var routeLabel: String = ConnectionRouteKind.lanDirect.label
    var tlsVersion: String = ""
    var cipherSuite: String = ""
    var rttMs: Int?
    var fps: Int = 0
    var videoBitrateMbps: Double = 0.0
    var quality: VideoQuality = .fullHD
    var frameRate: Int = 60
    var videoCodec: VideoCodec = .h264
    var hevcSupported: Bool = false
    var bitrateLimitMbps: Int = 0
    var bitrateControlSupported: Bool = false
    var audioEnabled: Bool = false
    var remoteDisplays: [RemoteDisplay] = []
    var selectedDisplayId: UInt64?

    func sanitized() -> SessionMetrics {
        var copy = self
        if copy.routeLabel.trimmingCharacters(in: .whitespaces).isEmpty || Self.containsEndpointLeak(copy.routeLabel) {
            copy.routeLabel = copy.routeKind.label
        }
        if Self.containsEndpointLeak(copy.tlsVersion) { copy.tlsVersion = "" }
        if Self.containsEndpointLeak(copy.cipherSuite) { copy.cipherSuite = "" }
        copy.remoteDisplays = copy.remoteDisplays.map { display in
            Self.containsEndpointLeak(display.name)
                ? RemoteDisplay(id: display.id, name: "显示器", width: display.width, height: display.height, primary: display.primary)
                : display
        }
        return copy
    }

    func hasEndpointLeak() -> Bool {
        Self.containsEndpointLeak(routeLabel)
            || Self.containsEndpointLeak(tlsVersion)
            || Self.containsEndpointLeak(cipherSuite)
            || remoteDisplays.contains { Self.containsEndpointLeak($0.name) }
    }

    func formatSummary() -> String {
        let safe = sanitized()
        var parts = [safe.routeLabel]
        if let rtt = safe.rttMs { parts.append("\(rtt)ms") }
        parts.append("\(safe.fps) FPS")
        parts.append(safe.videoCodec.label)
        let bitrateText = String(format: "%.1f Mbps", safe.videoBitrateMbps)
        parts.append(safe.bitrateLimitMbps > 0 ? "\(bitrateText) (上限 \(bitrateLimitLabel(safe.bitrateLimitMbps)))" : bitrateText)
        return parts.joined(separator: " · ")
    }

    private static let patterns: [NSRegularExpression] = [
        #"(?i)\b(?:https?|wss?|stun|turn)://"#,
        #"\b(?:\d{1,3}\.){3}\d{1,3}\b"#,
        #"(?i)(?:\[[0-9a-f:]+\]|\b[0-9a-f]{1,4}:[0-9a-f:]{2,}\b)"#,
        #"(?i)\b[a-z0-9][a-z0-9.-]*:\d{2,5}\b"#
    ].compactMap { try? NSRegularExpression(pattern: $0) }

    static func containsEndpointLeak(_ text: String) -> Bool {
        let trimmed = text.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty else { return false }
        let range = NSRange(trimmed.startIndex..<trimmed.endIndex, in: trimmed)
        return patterns.contains { $0.firstMatch(in: trimmed, range: range) != nil }
    }
}

/// 远程会话界面状态快照。
struct RemoteSessionUiState: Equatable {
    var phase: SessionPhase = .idle
    var routeKind: ConnectionRouteKind = .lanDirect
    var stats: SessionMetrics = SessionMetrics()
    var viewOnly: Bool = false
    var touchMode: TouchMode = .trackpad
    var clipboardSyncEnabled: Bool = true
    var videoCodec: VideoCodec = .h264
    var hevcSupported: Bool = false
    var bitrateLimitMbps: Int = 0
    var bitrateControlSupported: Bool = false
    var frameRateSupported: Bool = false
    var audioSupported: Bool = false
    var remoteCapsLock: Bool?
    var remoteDisplays: [RemoteDisplay] = []
    var deviceName: String = ""
    var peerOs: Int = 0
    var videoWidth: Int = 0
    var videoHeight: Int = 0
}

// ============================ 校验与字节编码工具 ============================

func isValidDeviceId(_ id: String) -> Bool {
    id.count == 12 && id.allSatisfy { $0.isASCII && $0.isNumber }
}

func isValidPublicKeyHex(_ hex: String) -> Bool {
    hex.count == 64 && hex.allSatisfy { ch in
        (ch >= "0" && ch <= "9") || (ch >= "a" && ch <= "f")
    }
}

func isValidSessionId(_ sid: String) -> Bool {
    sid.count == 32 && sid.allSatisfy { ch in
        (ch >= "0" && ch <= "9") || (ch >= "a" && ch <= "f")
    }
}

func isValidDeviceName(_ name: String) -> Bool {
    let trimmed = name.trimmingCharacters(in: .whitespacesAndNewlines)
    guard !trimmed.isEmpty else { return false }
    let utf8Count = name.utf8.count
    guard utf8Count >= 1 && utf8Count <= 63 else { return false }
    return !name.unicodeScalars.contains { s in
        s.value < 0x20 || s.value == 0x7F || (0x80...0x9F).contains(s.value)
    }
}

func sanitizeDeviceName(_ raw: String, fallback: String = "iPhone") -> String {
    let filtered = raw.unicodeScalars
        .filter { $0.value >= 0x20 && $0.value != 0x7F && !(0x80...0x9F).contains($0.value) }
        .map(Character.init)
    let cleaned = String(filtered).trimmingCharacters(in: .whitespacesAndNewlines)
    let base = cleaned.isEmpty ? fallback : cleaned
    var out = ""
    for ch in base {
        if (out + String(ch)).utf8.count > 63 { break }
        out.append(ch)
    }
    return out.isEmpty ? fallback : out
}

func isValidNumericIp(_ literal: String) -> Bool {
    guard !literal.isEmpty, literal.count <= 45, !literal.contains(where: { $0.isWhitespace || $0 == "%" }) else {
        return false
    }
    var ipv4 = in_addr()
    if literal.withCString({ inet_pton(AF_INET, $0, &ipv4) }) == 1 {
        return true
    }
    var ipv6 = in6_addr()
    return literal.withCString({ inet_pton(AF_INET6, $0, &ipv6) }) == 1
}

extension Data {
    var hexLower: String {
        map { String(format: "%02x", $0) }.joined()
    }

    init?(hexString: String) {
        let chars = Array(hexString.utf8)
        guard chars.count % 2 == 0 else { return nil }
        var bytes = [UInt8]()
        bytes.reserveCapacity(chars.count / 2)
        for i in stride(from: 0, to: chars.count, by: 2) {
            guard let hi = Self.nibble(chars[i]), let lo = Self.nibble(chars[i + 1]) else { return nil }
            bytes.append((hi << 4) | lo)
        }
        self.init(bytes)
    }

    private static func nibble(_ b: UInt8) -> UInt8? {
        switch b {
        case 48...57: return b - 48
        case 65...70: return b - 55
        case 97...102: return b - 87
        default: return nil
        }
    }

    var base64UrlNoPadding: String {
        base64EncodedString()
            .replacingOccurrences(of: "+", with: "-")
            .replacingOccurrences(of: "/", with: "_")
            .replacingOccurrences(of: "=", with: "")
    }

    init?(base64UrlNoPadding: String) {
        guard !base64UrlNoPadding.contains("="),
              !base64UrlNoPadding.contains("+"),
              !base64UrlNoPadding.contains("/") else { return nil }
        var padded = base64UrlNoPadding
            .replacingOccurrences(of: "-", with: "+")
            .replacingOccurrences(of: "_", with: "/")
        let rem = padded.count % 4
        if rem == 2 { padded += "==" }
        else if rem == 3 { padded += "=" }
        else if rem != 0 { return nil }
        self.init(base64Encoded: padded)
    }

    func readU16BE(_ offset: Int) -> UInt16 {
        let b0 = UInt16(self[startIndex + offset])
        let b1 = UInt16(self[startIndex + offset + 1])
        return (b0 << 8) | b1
    }

    func readU32BE(_ offset: Int) -> UInt32 {
        let base = startIndex + offset
        return (UInt32(self[base]) << 24)
            | (UInt32(self[base + 1]) << 16)
            | (UInt32(self[base + 2]) << 8)
            | UInt32(self[base + 3])
    }

    func readI32BE(_ offset: Int) -> Int32 {
        Int32(bitPattern: readU32BE(offset))
    }

    func readU64BE(_ offset: Int) -> UInt64 {
        let hi = UInt64(readU32BE(offset))
        let lo = UInt64(readU32BE(offset + 4))
        return (hi << 32) | lo
    }

    static func u16BE(_ value: UInt16) -> Data {
        Data([UInt8((value >> 8) & 0xFF), UInt8(value & 0xFF)])
    }

    static func u32BE(_ value: UInt32) -> Data {
        Data([
            UInt8((value >> 24) & 0xFF),
            UInt8((value >> 16) & 0xFF),
            UInt8((value >> 8) & 0xFF),
            UInt8(value & 0xFF)
        ])
    }

    static func u64BE(_ value: UInt64) -> Data {
        u32BE(UInt32((value >> 32) & 0xFFFF_FFFF)) + u32BE(UInt32(value & 0xFFFF_FFFF))
    }

    /// 严格 UTF-8 解码（禁止替换非法字节）。
    func strictUTF8String() -> String? {
        guard let str = String(bytes: self, encoding: .utf8) else { return nil }
        return str.data(using: .utf8) == self ? str : nil
    }
}

func u16BE(_ value: Int) -> Data { Data.u16BE(UInt16(truncatingIfNeeded: value)) }
func u32BE(_ value: UInt32) -> Data { Data.u32BE(value) }
func u64BE(_ value: UInt64) -> Data { Data.u64BE(value) }
