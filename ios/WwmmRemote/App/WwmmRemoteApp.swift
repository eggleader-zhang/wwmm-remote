import SwiftUI

@main
struct WwmmRemoteApp: App {
    @Environment(\.horizontalSizeClass) private var horizontalSizeClass
    @StateObject private var container = AppContainer()
    @State private var foldPosture: FoldPosture = .flat
    @State private var showSettings = false
    @State private var showAuth = false
    @State private var pairingMode: PairingSheetMode?

    var body: some Scene {
        WindowGroup {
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
                            container.sessionController.connect(to: device, viewOnly: viewOnly)
                        },
                        onOpenAuth: { showAuth = true },
                        onOpenPairing: { mode in pairingMode = mode }
                    )
                } else if horizontalSizeClass == .regular {
                    IPadWorkbenchView(
                        identityStore: container.identityStore,
                        networkBridge: container.networkBridge,
                        lanDiscovery: container.lanDiscovery,
                        repository: container.repository,
                        hardwareInputMonitor: container.hardwareInputMonitor,
                        onConnect: { device, viewOnly in
                            container.sessionController.connect(to: device, viewOnly: viewOnly)
                        },
                        onOpenAuth: { showAuth = true },
                        onOpenPairing: { mode in pairingMode = mode }
                    )
                } else {
                    HomeView(
                        identityStore: container.identityStore,
                        networkBridge: container.networkBridge,
                        lanDiscovery: container.lanDiscovery,
                        repository: container.repository,
                        onConnect: { device, viewOnly in
                            container.sessionController.connect(to: device, viewOnly: viewOnly)
                        },
                        onOpenSettings: { showSettings = true },
                        onOpenAuth: { showAuth = true },
                        onOpenPairing: { mode in pairingMode = mode }
                    )
                }
            }
            .observeFoldPosture($foldPosture)
            .onAppear {
                container.startServices()
            }
            .sheet(isPresented: $showSettings) {
                SettingsView(
                    identityStore: container.identityStore,
                    networkBridge: container.networkBridge,
                    hardwareInputMonitor: container.hardwareInputMonitor,
                    onOpenAuth: { showAuth = true }
                )
            }
            .sheet(isPresented: $showAuth) {
                AuthView(
                    identityStore: container.identityStore,
                    networkBridge: container.networkBridge,
                    onDone: {}
                )
            }
            .sheet(item: $pairingMode) { mode in
                PairingSheet(
                    lanDiscovery: container.lanDiscovery,
                    lanPairing: container.lanPairing,
                    mode: mode
                )
            }
            .fullScreenCover(isPresented: Binding(
                get: { container.sessionController.uiState.phase != .idle },
                set: { presented in
                    if !presented { container.sessionController.disconnect() }
                }
            )) {
                RemoteViewerView(
                    controller: container.sessionController,
                    identityStore: container.identityStore,
                    hardwareInputMonitor: container.hardwareInputMonitor,
                    initialFoldPosture: foldPosture
                )
            }
        }
    }
}
