import SwiftUI
import UIKit

@main
struct WwmmRemoteApp: App {
    @StateObject private var container = AppContainer()

    var body: some Scene {
        WindowGroup {
            RootSceneView(
                container: container,
                sessionController: container.sessionController,
                networkBridge: container.networkBridge
            )
        }
    }
}

/// 每个 Scene 独立的根视图：
/// - 正确读取窗口级 horizontalSizeClass 与 scenePhase；
/// - 直接订阅 sessionController 确保 .fullScreenCover 随连接状态可靠弹出与关闭；
/// - 合并单一 ActiveSheet 消除 Sheet 切换竞态与多窗口串扰；
/// - 全局弹出安全告警（TOFU 密钥变更）与账号状态提示。
private struct RootSceneView: View {
    private enum ActiveSheet: Identifiable {
        case settings
        case auth
        case pairing(PairingSheetMode)

        var id: String {
            switch self {
            case .settings: return "settings"
            case .auth: return "auth"
            case .pairing(let mode): return "pairing-\(mode.id)"
            }
        }
    }

    @Environment(\.horizontalSizeClass) private var horizontalSizeClass
    @Environment(\.scenePhase) private var scenePhase
    @ObservedObject var container: AppContainer
    @ObservedObject var sessionController: RemoteSessionController
    @ObservedObject var networkBridge: NetworkBridge

    @State private var foldPosture: FoldPosture = .flat
    @State private var activeSheet: ActiveSheet?
    @State private var pendingSheetAfterDismiss: ActiveSheet?

    var body: some View {
        Group {
            if case .bookSplit(let divisionFrame) = foldPosture {
                FoldableHomeView(
                    divisionFrame: divisionFrame,
                    identityStore: container.identityStore,
                    networkBridge: container.networkBridge,
                    lanDiscovery: container.lanDiscovery,
                    repository: container.repository,
                    hardwareInputMonitor: container.hardwareInputMonitor,
                    onConnect: { device, viewOnly in
                        sessionController.connect(to: device, viewOnly: viewOnly)
                    },
                    onOpenAuth: { presentSheet(.auth) },
                    onOpenPairing: { mode in presentSheet(.pairing(mode)) }
                )
            } else if horizontalSizeClass == .regular {
                IPadWorkbenchView(
                    identityStore: container.identityStore,
                    networkBridge: container.networkBridge,
                    lanDiscovery: container.lanDiscovery,
                    repository: container.repository,
                    hardwareInputMonitor: container.hardwareInputMonitor,
                    onConnect: { device, viewOnly in
                        sessionController.connect(to: device, viewOnly: viewOnly)
                    },
                    onOpenAuth: { presentSheet(.auth) },
                    onOpenPairing: { mode in presentSheet(.pairing(mode)) }
                )
            } else {
                HomeView(
                    identityStore: container.identityStore,
                    networkBridge: container.networkBridge,
                    lanDiscovery: container.lanDiscovery,
                    repository: container.repository,
                    onConnect: { device, viewOnly in
                        sessionController.connect(to: device, viewOnly: viewOnly)
                    },
                    onOpenSettings: { presentSheet(.settings) },
                    onOpenAuth: { presentSheet(.auth) },
                    onOpenPairing: { mode in presentSheet(.pairing(mode)) }
                )
            }
        }
        .observeFoldPosture($foldPosture)
        .onAppear {
            container.startServices()
        }
        .onChange(of: scenePhase) { _, newPhase in
            container.handleScenePhase(newPhase)
        }
        .onChange(of: sessionController.uiState.phase) { _, phase in
            // 远控观看期间保持屏幕常亮，退出后恢复自动息屏；进入查看器时清空待弹 Sheet。
            UIApplication.shared.isIdleTimerDisabled = (phase == .viewing)
            if phase != .idle {
                pendingSheetAfterDismiss = nil
            }
        }
        .sheet(item: $activeSheet, onDismiss: {
            if let next = pendingSheetAfterDismiss {
                pendingSheetAfterDismiss = nil
                if sessionController.uiState.phase == .idle {
                    activeSheet = next
                }
            }
        }) { sheet in
            switch sheet {
            case .settings:
                SettingsView(
                    identityStore: container.identityStore,
                    networkBridge: container.networkBridge,
                    hardwareInputMonitor: container.hardwareInputMonitor,
                    onOpenAuth: {
                        // 等设置页退场动画结束后再弹出登录页，防止 Sheet 切换被 UIKit 丢弃。
                        pendingSheetAfterDismiss = .auth
                        activeSheet = nil
                    },
                    onDismissParent: {
                        activeSheet = nil
                    }
                )
            case .auth:
                AuthView(
                    identityStore: container.identityStore,
                    networkBridge: container.networkBridge,
                    onDone: { activeSheet = nil }
                )
            case .pairing(let mode):
                PairingSheet(
                    lanDiscovery: container.lanDiscovery,
                    lanPairing: container.lanPairing,
                    initialMode: mode
                )
            }
        }
        .fullScreenCover(isPresented: Binding(
            get: { sessionController.uiState.phase != .idle },
            set: { presented in
                if !presented { sessionController.disconnect() }
            }
        )) {
            RemoteViewerView(
                controller: sessionController,
                identityStore: container.identityStore,
                hardwareInputMonitor: container.hardwareInputMonitor,
                initialFoldPosture: foldPosture
            )
        }
        .alert(
            "安全告警",
            isPresented: Binding(
                get: { container.securityAlertMessage != nil },
                set: { if !$0 { container.securityAlertMessage = nil } }
            )
        ) {
            Button("知道了", role: .cancel) {
                container.securityAlertMessage = nil
            }
        } message: {
            Text(container.securityAlertMessage ?? "")
        }
        .alert(
            "账号提示",
            isPresented: Binding(
                get: { networkBridge.lastNotice != nil },
                set: { if !$0 { networkBridge.clearLastNotice() } }
            )
        ) {
            Button("知道了", role: .cancel) {
                networkBridge.clearLastNotice()
            }
        } message: {
            Text(networkBridge.lastNotice ?? "")
        }
    }

    private func presentSheet(_ sheet: ActiveSheet) {
        if activeSheet != nil {
            pendingSheetAfterDismiss = sheet
            activeSheet = nil
        } else {
            activeSheet = sheet
        }
    }
}
