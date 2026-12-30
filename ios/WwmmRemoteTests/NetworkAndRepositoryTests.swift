import XCTest
@testable import WwmmRemote

/// 验证 Go 网络层进程内桥接、设备仓库过滤逻辑及账号注销保留局域网配对。
final class NetworkAndRepositoryTests: XCTestCase {
    func testNetworkBridgeStartStopAndCloudStatus() async {
        let store = DeviceIdentityStore.inMemory()
        let bridge = NetworkBridge(identityStore: store)
        bridge.start()
        let configured = await bridge.checkCloudStatus()
        // 未注入 -ldflags 时应安全返回 false 而不是崩溃
        XCTAssertFalse(configured)
        bridge.stop()
        bridge.stop() // 幂等
    }

    func testDeviceRepositoryFiltersMobileControllers() {
        let macKey = Data(repeating: 0x01, count: 32)
        let androidKey = Data(repeating: 0x02, count: 32)
        let iosKey = Data(repeating: 0x03, count: 32)

        let accounts = [
            AccountDevice(id: "100000000001", publicKey: macKey, name: "MacBook Pro", os: DesktopOs.macOS, online: true, receiving: true, requirePassword: false, accessMode: AccessModes.direct, lastSeen: 0, isSelf: false),
            AccountDevice(id: "100000000002", publicKey: androidKey, name: "Pixel", os: DesktopOs.android, online: true, receiving: false, requirePassword: false, accessMode: AccessModes.direct, lastSeen: 0, isSelf: false),
            AccountDevice(id: "100000000003", publicKey: iosKey, name: "iPhone", os: DesktopOs.ios, online: true, receiving: false, requirePassword: false, accessMode: AccessModes.direct, lastSeen: 0, isSelf: false)
        ]

        let merged = DeviceRepository.merge(pairedPeers: [:], lanDevices: [], accountDevices: accounts)
        XCTAssertEqual(merged.count, 1)
        XCTAssertEqual(merged.first?.name, "MacBook Pro")
        XCTAssertEqual(merged.first?.os, "macOS")
    }

    func testClearAccountPreservesLanPairedPeers() {
        let store = DeviceIdentityStore.inMemory()
        let peerHex = String(repeating: "cd", count: 32)
        store.savePairedPeer(peerHex, peer: PairedPeer(name: "Office-PC", savedHost: "192.168.1.10", savedPort: 47989))
        store.updateAccount(AccountProfile(
            hub: "hub",
            userId: "u1",
            email: "test@example.com",
            nickname: "Tester",
            deviceId: "100000000009",
            accessToken: "atk",
            accessExpires: 9999999999,
            refreshToken: "rtk",
            refreshExpires: 9999999999
        ))
        XCTAssertTrue(store.snapshot().hasAccount)
        XCTAssertTrue(store.isPaired(peerHex))

        store.clearAccount()
        XCTAssertFalse(store.snapshot().hasAccount)
        // 清理账号后本地局域网配对记录必须保留
        XCTAssertTrue(store.isPaired(peerHex))
    }
}
