import Combine
import Foundation
import Network

/// 局域网 Bonjour 服务发现（_wwmm-remote._tcp）。
/// 使用 Apple Network 框架 NWBrowser 发现并解析桌面端广播的 TXT 记录。
final class LanDiscovery: ObservableObject {
    private let identityStore: DeviceIdentityStore
    private let queue = DispatchQueue(label: "com.wwmm.remote.ios.discovery")
    private var browser: NWBrowser?
    private var devicesByKey: [String: LanDevice] = [:]

    @Published private(set) var devices: [LanDevice] = []

    init(identityStore: DeviceIdentityStore) {
        self.identityStore = identityStore
    }

    deinit {
        stop()
    }

    /// 纯函数解析 TXT 记录，规则严格对齐 src/discovery.cpp 与 Android LanDiscovery。
    static func parseTxtRecord(
        _ attributes: [String: String],
        port: Int,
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
            lastSeen: now
        )
    }

    func start() {
        queue.async { [weak self] in
            guard let self = self, self.browser == nil else { return }
            let params = NWParameters()
            params.includePeerToPeer = true
            let descriptor = NWBrowser.Descriptor.bonjourWithTXTRecord(type: ProtocolConstants.bonjourServiceType, domain: "local.")
            let b = NWBrowser(for: descriptor, using: params)
            b.browseResultsChangedHandler = { [weak self] results, _ in
                self?.handleResults(results)
            }
            b.start(queue: self.queue)
            self.browser = b
        }
    }

    func stop() {
        queue.async { [weak self] in
            self?.browser?.cancel()
            self?.browser = nil
        }
    }

    private func handleResults(_ results: Set<NWBrowser.Result>) {
        let ownKey = identityStore.publicKeyHex()
        var next: [String: LanDevice] = [:]
        for result in results {
            guard case let .bonjour(txt) = result.metadata else { continue }
            var attrs: [String: String] = [:]
            for key in txt.dictionary.keys {
                if let value = txt.dictionary[key] {
                    attrs[key] = value
                }
            }
            let port = Self.extractPort(from: attrs) ?? 0
            if let device = Self.parseTxtRecord(attrs, port: port, excludePublicKeyHex: ownKey) {
                next[device.publicKeyHex] = device
            } else {
                // 若 TXT 中未携带 port，尝试通过 NetService / 端点解析端口
                resolvePortFallback(result: result, attrs: attrs, ownKey: ownKey)
            }
        }
        if !next.isEmpty || devicesByKey.isEmpty {
            devicesByKey.merge(next) { _, new in new }
            let validKeys = Set(next.keys)
            if !validKeys.isEmpty {
                devicesByKey = devicesByKey.filter { validKeys.contains($0.key) || Int64(Date().timeIntervalSince1970) - $0.value.lastSeen < 15 }
            } else {
                devicesByKey.removeAll()
            }
            publish()
        }
    }

    private func resolvePortFallback(result: NWBrowser.Result, attrs: [String: String], ownKey: String) {
        guard case let .service(name, type, domain, _) = result.endpoint else { return }
        let service = NetService(domain: domain, type: type, name: name)
        service.resolve(withTimeout: 3.0)
        DispatchQueue.global(qos: .utility).asyncAfter(deadline: .now() + 3.2) { [weak self] in
            let port = service.port
            service.stop()
            guard port > 0, let self = self else { return }
            self.queue.async {
                if let device = Self.parseTxtRecord(attrs, port: port, excludePublicKeyHex: ownKey) {
                    self.devicesByKey[device.publicKeyHex] = device
                    self.publish()
                }
            }
        }
    }

    private static func extractPort(from attrs: [String: String]) -> Int? {
        if let raw = attrs["port"], let p = Int(raw), (1...65535).contains(p) {
            return p
        }
        return nil
    }

    private func publish() {
        let sorted = devicesByKey.values.sorted { $0.name.localizedStandardCompare($1.name) == .orderedAscending }
        DispatchQueue.main.async { [weak self] in
            self?.devices = sorted
        }
    }
}
