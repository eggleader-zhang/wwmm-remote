import Combine
import Foundation
import SwiftUI
import UIKit

/// 应用级依赖注入容器：统一管理身份仓库、网络桥接、局域网发现、配对、外设监测与会话控制器。
/// 通过转发关键安全告警与前后台生命周期，确保所有 Scene 行为一致。
final class AppContainer: ObservableObject, NetworkBridgeListener {
    let identityStore: DeviceIdentityStore
    let networkBridge: NetworkBridge
    let lanDiscovery: LanDiscovery
    let lanPairing: LanPairing
    let repository: DeviceRepository
    let hardwareInputMonitor: HardwareInputMonitor
    let sessionController: RemoteSessionController

    @Published var securityAlertMessage: String?
    private var started = false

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
        bridge.addListener(self)
    }

    deinit {
        networkBridge.removeListener(self)
    }

    func startServices() {
        guard !started else { return }
        started = true
        networkBridge.start()
        lanDiscovery.start()
        hardwareInputMonitor.refreshCurrentDevices()
    }

    /// 响应前后台切换：退后台暂停扫描并复位输入，回前台恢复扫描、外设快照与令牌巡检。
    func handleScenePhase(_ phase: ScenePhase) {
        switch phase {
        case .active:
            startServices()
            lanDiscovery.start()
            hardwareInputMonitor.refreshCurrentDevices()
            Task { _ = await networkBridge.refreshTokenIfNeeded(force: false) }
        case .background:
            sessionController.sendReset()
            lanDiscovery.stop()
            UIApplication.shared.isIdleTimerDisabled = false
        case .inactive:
            sessionController.sendReset()
        @unknown default:
            break
        }
    }

    func networkBridge(_ bridge: NetworkBridge, didReceive event: NetworkEvent) {
        if case .securityAlert(let msg) = event {
            DispatchQueue.main.async { [weak self] in
                self?.securityAlertMessage = msg
            }
        }
    }
}
