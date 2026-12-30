import SwiftUI

@main
struct WwmmRemoteApp: App {
    @StateObject private var container = AppContainer()
    @State private var showSettings = false
    @State private var showAuth = false
    @State private var pairingMode: PairingSheetMode?

    var body: some Scene {
        WindowGroup {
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
            .onAppear {
                container.startServices()
            }
            .sheet(isPresented: $showSettings) {
                SettingsView(
                    identityStore: container.identityStore,
                    networkBridge: container.networkBridge,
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
                RemoteViewerView(controller: container.sessionController)
            }
        }
    }
}
