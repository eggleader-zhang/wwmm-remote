import Combine
import dnssd
import Foundation
import Network

/// DNSServiceResolve 单次解析上下文（仅在 LanDiscovery.queue 串行访问，通过 passRetained 管理引用计数防 UAF）。
private final class ResolveContext {
    let serviceId: String
    let interfaceIndex: UInt32
    let ownKey: String
    var fallbackAttrs: [String: String]
    var ref: DNSServiceRef?
    var timeoutWorkItem: DispatchWorkItem?
    weak var owner: LanDiscovery?
    var finished = false
    var retainedForCallback = false

    init(
        serviceId: String,
        interfaceIndex: UInt32,
        ownKey: String,
        fallbackAttrs: [String: String],
        owner: LanDiscovery
    ) {
        self.serviceId = serviceId
        self.interfaceIndex = interfaceIndex
        self.ownKey = ownKey
        self.fallbackAttrs = fallbackAttrs
        self.owner = owner
    }

    /// 必须在 LanDiscovery.queue 上调用，幂等释放超时任务、DNSServiceRef 及回调持有的引用。
    func cancelOnQueue() {
        guard !finished else { return }
        finished = true
        timeoutWorkItem?.cancel()
        timeoutWorkItem = nil
        if let sdRef = ref {
            ref = nil
            DNSServiceRefDeallocate(sdRef)
        }
        if retainedForCallback {
            retainedForCallback = false
            Unmanaged.passUnretained(self).release()
        }
    }
}

/// 仅限 LanDiscovery.queue 串行访问的可变状态容器，确保 deinit 不跨线程触碰任何字典。
private final class DiscoveryQueueState {
    var browser: NWBrowser?
    var entriesByServiceId: [String: LanDevice] = [:]
    var resolvedPorts: [String: Int] = [:]
    var activeResolvers: [String: ResolveContext] = [:]

    func tearDownOnQueue() {
        browser?.cancel()
        browser = nil
        let resolvers = Array(activeResolvers.values)
        activeResolvers.removeAll()
        for ctx in resolvers {
            ctx.cancelOnQueue()
        }
        entriesByServiceId.removeAll()
        resolvedPorts.removeAll()
    }
}

/// DNSServiceResolve 顶层 C 回调：此时运行在 LanDiscovery.queue 上。
private func wwmmDnsServiceResolveReply(
    _ sdRef: DNSServiceRef?,
    _ flags: DNSServiceFlags,
    _ interfaceIndex: UInt32,
    _ errorCode: DNSServiceErrorType,
    _ fullName: UnsafePointer<CChar>?,
    _ hostTarget: UnsafePointer<CChar>?,
    _ rawPort: UInt16,
    _ txtLen: UInt16,
    _ txtRecord: UnsafePointer<UInt8>?,
    _ context: UnsafeMutableRawPointer?
) {
    guard let context else { return }
    let ctx = Unmanaged<ResolveContext>.fromOpaque(context).takeUnretainedValue()
    guard !ctx.finished else { return }

    var resolvedPort: Int?
    var mergedAttrs = ctx.fallbackAttrs

    if errorCode == kDNSServiceErr_NoError {
        // DNS-SD 回调传入的端口为网络字节序（大端），必须转换为主机字节序。
        let port = Int(UInt16(bigEndian: rawPort))
        if (1...65535).contains(port) {
            resolvedPort = port
        }
        if txtLen > 0, let txtPtr = txtRecord {
            let txtData = Data(bytes: txtPtr, count: Int(txtLen))
            let parsedTxt = LanDiscovery.parseDnsSdTxtData(txtData)
            for (k, v) in parsedTxt {
                mergedAttrs[k] = v
            }
        }
    }

    let owner = ctx.owner
    owner?.finishResolve(ctx: ctx, port: resolvedPort, attrs: mergedAttrs)
    if owner == nil {
        ctx.cancelOnQueue()
    }
}

/// 局域网 Bonjour 服务发现（_wwmm-remote._tcp）。
/// 使用 Apple Network 框架 NWBrowser 浏览服务，配合 dnssd 的 DNSServiceResolve +
/// DNSServiceSetDispatchQueue 在同一 GCD 串行队列直接解析 SRV 端口与 TXT 记录。
final class LanDiscovery: ObservableObject {
    private static let maxCachedServices = 256
    private static let maxActiveResolvers = 32

    private let identityStore: DeviceIdentityStore
    private let queue = DispatchQueue(label: "com.wwmm.remote.ios.discovery")
    private let qState = DiscoveryQueueState()

    @Published private(set) var devices: [LanDevice] = []
    @Published private(set) var statusMessage: String?

    init(identityStore: DeviceIdentityStore) {
        self.identityStore = identityStore
    }

    deinit {
        // 绝不在 deinit 调用线程直接读写队列内字典，统一交回串行队列幂等清理。
        let state = qState
        queue.async {
            state.tearDownOnQueue()
        }
    }

    /// 按 RFC 6763 解析 DNS-SD 原始 TXT 字节流（1 字节长度前缀 + 内容）。
    static func parseDnsSdTxtData(_ data: Data) -> [String: String] {
        var result: [String: String] = [:]
        var offset = data.startIndex
        let end = data.endIndex
        while offset < end {
            let entryLen = Int(data[offset])
            offset = data.index(after: offset)
            if entryLen == 0 {
                continue
            }
            guard end - offset >= entryLen else {
                // 数据被截断时安全终止，避免越界崩溃。
                break
            }
            let entryEnd = offset + entryLen
            let entry = data[offset..<entryEnd]
            offset = entryEnd

            guard let eqIndex = entry.firstIndex(of: UInt8(ascii: "=")) else {
                continue
            }
            let keyData = entry[entry.startIndex..<eqIndex]
            guard !keyData.isEmpty, let key = String(data: keyData, encoding: .utf8) else {
                continue
            }
            let valueStart = entry.index(after: eqIndex)
            let valueData = entry[valueStart..<entry.endIndex]
            if let value = String(data: valueData, encoding: .utf8) {
                result[key] = value
            }
        }
        return result
    }

    /// 对同一台电脑的多个网卡/协议端点按 publicKeyHex 去重并择优保留最可达端点：
    /// 1. IPv4 > 非链路本地 IPv6 > 链路本地 IPv6 (fe80:)
    /// 2. linkHint: eth > wifi > 其他
    /// 3. lastSeen 较新优先
    static func selectPreferredDevices(_ candidates: [LanDevice]) -> [LanDevice] {
        var bestByKey: [String: LanDevice] = [:]
        for device in candidates {
            let key = device.publicKeyHex
            if let existing = bestByKey[key] {
                if isBetterCandidate(device, than: existing) {
                    bestByKey[key] = device
                }
            } else {
                bestByKey[key] = device
            }
        }
        return bestByKey.values.sorted {
            $0.name.localizedStandardCompare($1.name) == .orderedAscending
        }
    }

    private static func isBetterCandidate(_ lhs: LanDevice, than rhs: LanDevice) -> Bool {
        let lhsControl = lhs.canRequestDesktop(withInput: true) ? 1 : 0
        let rhsControl = rhs.canRequestDesktop(withInput: true) ? 1 : 0
        if lhsControl != rhsControl {
            return lhsControl > rhsControl
        }
        if lhs.desktopVersion != rhs.desktopVersion {
            return lhs.desktopVersion > rhs.desktopVersion
        }
        let lhsAddrRank = addressPriority(lhs.address)
        let rhsAddrRank = addressPriority(rhs.address)
        if lhsAddrRank != rhsAddrRank {
            return lhsAddrRank > rhsAddrRank
        }
        let lhsLinkRank = linkPriority(lhs.linkHint)
        let rhsLinkRank = linkPriority(rhs.linkHint)
        if lhsLinkRank != rhsLinkRank {
            return lhsLinkRank > rhsLinkRank
        }
        return lhs.lastSeen > rhs.lastSeen
    }

    private static func addressPriority(_ address: String) -> Int {
        if !address.contains(":") {
            return 3
        }
        if !address.lowercased().hasPrefix("fe80:") {
            return 2
        }
        return 1
    }

    private static func linkPriority(_ hint: String?) -> Int {
        switch hint {
        case "eth": return 3
        case "wifi": return 2
        default: return 1
        }
    }

    /// 纯函数解析 TXT 记录，规则严格对齐 src/discovery.cpp 与 Android LanDiscovery。
    static func parseTxtRecord(
        _ attributes: [String: String],
        port: Int,
        interfaceIndex: UInt32 = 0,
        excludePublicKeyHex: String? = nil,
        now: Int64 = Int64(Date().timeIntervalSince1970)
    ) -> LanDevice? {
        guard (1...65535).contains(port) else { return nil }
        guard attributes["v"] == "2" else { return nil }
        guard let pk = attributes["pk"], isValidPublicKeyHex(pk), let key = Data(hexString: pk) else { return nil }
        if let exclude = excludePublicKeyHex, pk == exclude { return nil }
        guard let encodedName = attributes["name"],
              let nameBytes = Data(base64UrlNoPadding: encodedName),
              let name = nameBytes.strictUTF8String(),
              Data(name.utf8).base64UrlNoPadding == encodedName,
              isValidDeviceName(name) else { return nil }
        guard let os = attributes["os"], os == "macOS" || os == "Windows" else { return nil }
        guard let addr = attributes["addr"], isValidNumericIp(addr) else { return nil }

        let desk = attributes["desk"]?.trimmingCharacters(in: .whitespaces) ?? ""
        let input = attributes["input"]?.trimmingCharacters(in: .whitespaces) ?? ""
        let desktop: DesktopAccess
        if !desk.isEmpty && desk != "3" {
            desktop = .incompatible
        } else if input == "1" {
            desktop = .control
        } else if !desk.isEmpty || !input.isEmpty {
            desktop = .viewOnly
        } else {
            desktop = .unspecified
        }

        let hevcVal = attributes["hevc"]
        let hevcEnabled = hevcVal == "1"
        return LanDevice(
            publicKey: key,
            name: name,
            os: os,
            address: addr,
            port: port,
            desktop: desktop,
            extendedDesktop: attributes["office"] == "1",
            richMedia: attributes["media"] == "13",
            adaptiveVideo: attributes["adapt"] == "1",
            macKeyboard: attributes["mackeys"] == "1",
            cursorVisibility: attributes["cursor"] == "1",
            rttProbe: attributes["rtt"] == "1",
            frameRateControl: attributes["fps"] == "1",
            hevc: hevcEnabled,
            hevc444: hevcEnabled && attributes["yuv444"] == "1",
            codecNegotiation: hevcVal == "0" || hevcVal == "1",
            cursorShape: attributes["cshape"] == "1",
            capsLockState: attributes["capslock"] == "1",
            initialMediaPrefs: attributes["qinit"] == "1",
            stopReason: attributes["stopr"] == "1",
            desk: desk,
            input: input,
            linkHint: attributes["link"],
            interfaceIndex: interfaceIndex,
            lastSeen: now
        )
    }

    func start() {
        queue.async { [weak self] in
            guard let self = self, self.qState.browser == nil else { return }
            let params = NWParameters()
            params.includePeerToPeer = true
            let descriptor = NWBrowser.Descriptor.bonjourWithTXTRecord(
                type: ProtocolConstants.bonjourServiceType,
                domain: "local."
            )
            let b = NWBrowser(for: descriptor, using: params)
            b.stateUpdateHandler = { [weak self] state in
                self?.handleBrowserState(state)
            }
            b.browseResultsChangedHandler = { [weak self] results, _ in
                self?.handleResults(results)
            }
            b.start(queue: self.queue)
            self.qState.browser = b
        }
    }

    func stop() {
        queue.async { [weak self] in
            guard let self = self else { return }
            self.qState.tearDownOnQueue()
            self.publish()
            self.publishStatus(nil)
        }
    }

    private func handleBrowserState(_ state: NWBrowser.State) {
        switch state {
        case .ready:
            publishStatus(nil)
        case .waiting(let error):
            if case let .dns(dnsCode) = error, dnsCode == kDNSServiceErr_PolicyDenied || dnsCode == kDNSServiceErr_NoAuth {
                publishStatus("请在系统设置「隐私与安全性 → 本地网络」中允许 WWMM Remote。")
            } else {
                publishStatus("局域网发现等待中：\(error.localizedDescription)")
            }
        case .failed(let error):
            // 失败时清空 browser 引用，确保用户授权或回前台后调用 start() 可以恢复扫描。
            qState.browser?.cancel()
            qState.browser = nil
            if case let .dns(dnsCode) = error, dnsCode == kDNSServiceErr_PolicyDenied || dnsCode == kDNSServiceErr_NoAuth {
                publishStatus("请在系统设置「隐私与安全性 → 本地网络」中允许 WWMM Remote。")
            } else {
                publishStatus("局域网发现暂不可用：\(error.localizedDescription)")
            }
        case .cancelled:
            qState.browser = nil
            publishStatus(nil)
        default:
            break
        }
    }

    private func handleResults(_ results: Set<NWBrowser.Result>) {
        let ownKey = identityStore.publicKeyHex()
        var currentServiceIds = Set<String>()

        for result in results {
            guard currentServiceIds.count < Self.maxCachedServices else { break }
            guard case let .service(name, type, domain, interface) = result.endpoint else { continue }
            let interfaceIndex = UInt32(max(0, interface?.index ?? 0))
            let serviceId = "\(interfaceIndex)|\(name.lowercased())|\(type)|\(domain)"
            currentServiceIds.insert(serviceId)

            var nwAttrs: [String: String] = [:]
            if case let .bonjour(txt) = result.metadata {
                for key in txt.dictionary.keys {
                    if let value = txt.dictionary[key] {
                        nwAttrs[key] = value
                    }
                }
            }

            if let port = Self.extractPort(from: nwAttrs) ?? qState.resolvedPorts[serviceId],
               let device = Self.parseTxtRecord(nwAttrs, port: port, interfaceIndex: interfaceIndex, excludePublicKeyHex: ownKey) {
                qState.entriesByServiceId[serviceId] = device
                qState.resolvedPorts[serviceId] = port
                continue
            }

            // 在途解析时同步更新 fallbackAttrs，避免丢弃最新 TXT 记录。
            if let existing = qState.activeResolvers[serviceId] {
                for (k, v) in nwAttrs {
                    existing.fallbackAttrs[k] = v
                }
                continue
            }

            guard qState.activeResolvers.count < Self.maxActiveResolvers else { continue }
            startResolve(
                serviceId: serviceId,
                interfaceIndex: interfaceIndex,
                name: name,
                type: type,
                domain: domain,
                fallbackAttrs: nwAttrs,
                ownKey: ownKey
            )
        }

        // 清理已下线服务的缓存条目、端口记录与在途解析任务（先收集 key，避免遍历字典时就地修改）。
        let staleEntries = qState.entriesByServiceId.keys.filter { !currentServiceIds.contains($0) }
        for key in staleEntries {
            qState.entriesByServiceId.removeValue(forKey: key)
        }
        let stalePorts = qState.resolvedPorts.keys.filter { !currentServiceIds.contains($0) }
        for key in stalePorts {
            qState.resolvedPorts.removeValue(forKey: key)
        }
        let staleResolvers = qState.activeResolvers.keys.filter { !currentServiceIds.contains($0) }
        for key in staleResolvers {
            if let ctx = qState.activeResolvers.removeValue(forKey: key) {
                ctx.cancelOnQueue()
            }
        }

        publish()
    }

    private func startResolve(
        serviceId: String,
        interfaceIndex: UInt32,
        name: String,
        type: String,
        domain: String,
        fallbackAttrs: [String: String],
        ownKey: String
    ) {
        let ctx = ResolveContext(
            serviceId: serviceId,
            interfaceIndex: interfaceIndex,
            ownKey: ownKey,
            fallbackAttrs: fallbackAttrs,
            owner: self
        )
        qState.activeResolvers[serviceId] = ctx

        var sdRef: DNSServiceRef?
        // 通过 passRetained 持有 ctx 直至 cancelOnQueue 释放，彻底杜绝回调 UAF。
        let rawPtr = Unmanaged.passRetained(ctx).toOpaque()
        ctx.retainedForCallback = true
        let err = DNSServiceResolve(
            &sdRef,
            0,
            interfaceIndex,
            name,
            type,
            domain,
            wwmmDnsServiceResolveReply,
            rawPtr
        )
        guard err == kDNSServiceErr_NoError, let resolvedRef = sdRef else {
            qState.activeResolvers.removeValue(forKey: serviceId)
            ctx.cancelOnQueue()
            return
        }
        ctx.ref = resolvedRef

        let queueErr = DNSServiceSetDispatchQueue(resolvedRef, queue)
        guard queueErr == kDNSServiceErr_NoError else {
            qState.activeResolvers.removeValue(forKey: serviceId)
            ctx.cancelOnQueue()
            return
        }

        // 单次解析 5 秒超时清理，防止异常网络下悬挂 DNSServiceRef。
        let timeout = DispatchWorkItem { [weak self, weak ctx] in
            guard let self = self, let ctx = ctx else { return }
            self.finishResolve(ctx: ctx, port: nil, attrs: [:])
        }
        ctx.timeoutWorkItem = timeout
        queue.asyncAfter(deadline: .now() + 5.0, execute: timeout)
    }

    fileprivate func finishResolve(ctx: ResolveContext, port: Int?, attrs: [String: String]) {
        if let active = qState.activeResolvers[ctx.serviceId], active === ctx {
            qState.activeResolvers.removeValue(forKey: ctx.serviceId)
        }
        ctx.cancelOnQueue()

        guard let port, (1...65535).contains(port) else { return }
        qState.resolvedPorts[ctx.serviceId] = port
        if let device = Self.parseTxtRecord(
            attrs,
            port: port,
            interfaceIndex: ctx.interfaceIndex,
            excludePublicKeyHex: ctx.ownKey
        ) {
            qState.entriesByServiceId[ctx.serviceId] = device
            publish()
        }
    }

    private static func extractPort(from attrs: [String: String]) -> Int? {
        if let raw = attrs["port"], let p = Int(raw), (1...65535).contains(p) {
            return p
        }
        return nil
    }

    private func publish() {
        let sorted = Self.selectPreferredDevices(Array(qState.entriesByServiceId.values))
        DispatchQueue.main.async { [weak self] in
            self?.devices = sorted
        }
    }

    private func publishStatus(_ message: String?) {
        DispatchQueue.main.async { [weak self] in
            self?.statusMessage = message
        }
    }
}
