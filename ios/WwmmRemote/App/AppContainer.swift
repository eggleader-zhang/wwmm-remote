import Combine
import Foundation

/// 应用级依赖注入容器：统一管理身份仓库、网络桥接、局域网发现、配对、外设监测与会话控制器。
final class AppContainer: ObservableObject {
    let identityStore: DeviceIdentityStore
    let networkBridge: NetworkBridge
    let lanDiscovery: LanDiscovery
    let lanPairing: LanPairing
    let repository: DeviceRepository
    let hardwareInputMonitor: HardwareInputMonitor
    let sessionController: RemoteSessionController

    init() {
        let store = DeviceIdentityStore()
        let bridge = NetworkBridge(identityStore: store)
        let discovery = LanDiscovery(identityStore: store)
        let pairing = LanPairing(identityStore: store)
        let repo = DeviceRepository(identityStore: store, lanDiscovery: discovery, networkBridge: bridge)
        let hwMonitor = HardwareInputMonitor()
        let session = RemoteSessionController(identityStore: store, networkBridge: bridge)

        self.identityStore = store
        self.networkBridge = bridge
        self.lanDiscovery = discovery
        self.lanPairing = pairing
        self.repository = repo
        self.hardwareInputMonitor = hwMonitor
        self.sessionController = session
    }

    func startServices() {
        networkBridge.start()
        lanDiscovery.start()
        hardwareInputMonitor.refreshCurrentDevices()
    }
}
