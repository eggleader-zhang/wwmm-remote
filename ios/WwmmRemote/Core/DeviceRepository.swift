import Combine
import Foundation

/// 合并局域网发现、本地已配对与账号设备，生成可控桌面列表。
/// 自动过滤 Android (3) 与 iOS (4) 等仅主控端移动设备。
final class DeviceRepository: ObservableObject {
    @Published private(set) var devices: [MergedDevice] = []
    private var cancellables = Set<AnyCancellable>()

    init(
        identityStore: DeviceIdentityStore,
        lanDiscovery: LanDiscovery,
        networkBridge: NetworkBridge
    ) {
        Publishers.CombineLatest3(
            identityStore.$snapshotState,
            lanDiscovery.$devices,
            networkBridge.$accountDevices
        )
        .map { snapshot, lanList, accountList in
            Self.merge(
                pairedPeers: snapshot.pairedPeers,
                lanDevices: lanList,
                accountDevices: accountList
            )
        }
        .receive(on: DispatchQueue.main)
        .assign(to: &$devices)
    }

    /// 纯函数合并与过滤规则，供 XCTest 直接验证。
    static func merge(
        pairedPeers: [String: PairedPeer],
        lanDevices: [LanDevice],
        accountDevices: [AccountDevice]
    ) -> [MergedDevice] {
        var lanByKey: [String: LanDevice] = [:]
        for lan in lanDevices {
            lanByKey[lan.publicKeyHex] = lan
        }
        var accountByKey: [String: AccountDevice] = [:]
        for dev in accountDevices {
            // 排除本机及所有仅主控端移动设备（Android=3, iOS=4）。
            if dev.isSelf || DesktopOs.isControllerOnly(dev.os) {
                continue
            }
            accountByKey[dev.publicKeyHex] = dev
        }

        let allKeys = Set(pairedPeers.keys)
            .union(lanByKey.keys)
            .union(accountByKey.keys)

        var merged: [MergedDevice] = []
        merged.reserveCapacity(allKeys.count)

        for keyHex in allKeys {
            guard let pub = Data(hexString: keyHex), pub.count == 32 else { continue }
            let lan = lanByKey[keyHex]
            let paired = pairedPeers[keyHex]
            let account = accountByKey[keyHex]

            let name = lan?.name ?? account?.name ?? paired?.name ?? "电脑"
            let os: String
            if let lanOs = lan?.os, !lanOs.isEmpty {
                os = lanOs
            } else if let accOs = account?.os {
                os = DesktopOs.name(accOs)
            } else {
                os = ""
            }
            merged.append(MergedDevice(
                publicKey: pub,
                name: name,
                os: os,
                lanDevice: lan,
                pairedPeer: paired,
                accountDevice: account
            ))
        }

        return merged.sorted { lhs, rhs in
            if lhs.isOnline != rhs.isOnline { return lhs.isOnline && !rhs.isOnline }
            if lhs.isLanAvailable != rhs.isLanAvailable { return lhs.isLanAvailable && !rhs.isLanAvailable }
            return lhs.name.localizedStandardCompare(rhs.name) == .orderedAscending
        }
    }
}
