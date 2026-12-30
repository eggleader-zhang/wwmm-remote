import SwiftUI

/// iOS 首页（对应 Penpot `iOS · 01`）：可控桌面设备列表、配对入口、账号与设置入口。
struct HomeView: View {
    @Environment(\.colorScheme) private var colorScheme
    @ObservedObject var identityStore: DeviceIdentityStore
    @ObservedObject var networkBridge: NetworkBridge
    @ObservedObject var lanDiscovery: LanDiscovery
    @ObservedObject var repository: DeviceRepository
    let onConnect: (MergedDevice, Bool) -> Void
    let onOpenSettings: () -> Void
    let onOpenAuth: () -> Void
    let onOpenPairing: (PairingSheetMode) -> Void

    private var palette: WwmmPalette { .resolve(colorScheme) }

    var body: some View {
        NavigationStack {
            ZStack {
                palette.window.ignoresSafeArea()
                ScrollView {
                    VStack(spacing: 14) {
                        accountBanner
                        if repository.devices.isEmpty {
                            emptyState
                        } else {
                            ForEach(repository.devices) { device in
                                deviceCard(device)
                            }
                        }
                    }
                    .padding(16)
                }
            }
            .navigationTitle("WWMM Remote")
            .toolbar {
                ToolbarItem(placement: .topBarLeading) {
                    Button {
                        onOpenSettings()
                    } label: {
                        Image(systemName: "gearshape")
                            .foregroundColor(palette.text)
                    }
                    .accessibilityLabel("设置")
                }
                ToolbarItem(placement: .topBarTrailing) {
                    Menu {
                        Button {
                            onOpenPairing(.discover)
                        } label: {
                            Label("配对局域网设备", systemImage: "wave.3.right")
                        }
                        Button {
                            onOpenPairing(.byAddress)
                        } label: {
                            Label("按地址配对", systemImage: "number")
                        }
                    } label: {
                        HStack(spacing: 4) {
                            Image(systemName: "plus")
                            Text("配对")
                        }
                        .font(.system(size: 14, weight: .semibold))
                        .foregroundColor(palette.accent)
                    }
                }
            }
        }
    }

    @ViewBuilder
    private var accountBanner: some View {
        if let profile = identityStore.snapshotState.account {
            WwmmCard(palette: palette) {
                HStack(spacing: 12) {
                    Image(systemName: "person.crop.circle.fill")
                        .font(.system(size: 28))
                        .foregroundColor(palette.accent)
                    VStack(alignment: .leading, spacing: 2) {
                        Text(profile.nickname.isEmpty ? profile.email : profile.nickname)
                            .font(.system(size: 15, weight: .semibold))
                            .foregroundColor(palette.text)
                        HStack(spacing: 6) {
                            StatusDot(online: networkBridge.accountState.phase == .online, palette: palette)
                            Text(accountStatusText)
                                .font(.system(size: 12))
                                .foregroundColor(palette.secondary)
                        }
                    }
                    Spacer()
                    Button("管理") { onOpenSettings() }
                        .buttonStyle(WwmmButtonStyle(kind: .ghost, palette: palette, compact: true))
                }
            }
        } else {
            WwmmCard(palette: palette) {
                HStack(spacing: 12) {
                    Image(systemName: "icloud")
                        .font(.system(size: 24))
                        .foregroundColor(palette.muted)
                    VStack(alignment: .leading, spacing: 2) {
                        Text("仅局域网模式")
                            .font(.system(size: 14, weight: .semibold))
                            .foregroundColor(palette.text)
                        Text("登录账号即可跨网远程连接电脑")
                            .font(.system(size: 12))
                            .foregroundColor(palette.secondary)
                    }
                    Spacer()
                    Button("登录") { onOpenAuth() }
                        .buttonStyle(WwmmButtonStyle(kind: .secondary, palette: palette, compact: true))
                }
            }
        }
    }

    private var accountStatusText: String {
        switch networkBridge.accountState.phase {
        case .online: return "远程服务已连接"
        case .connecting: return "正在连接…"
        case .offline: return "已离线，等待重连"
        case .error: return networkBridge.accountState.message.isEmpty ? "连接异常" : networkBridge.accountState.message
        case .loggedOut: return "未登录"
        }
    }

    private var emptyState: some View {
        WwmmCard(palette: palette) {
            VStack(spacing: 12) {
                Image(systemName: "desktopcomputer.trianglebadge.exclamationmark")
                    .font(.system(size: 36))
                    .foregroundColor(palette.muted)
                Text("暂无可连接的电脑")
                    .font(.system(size: 16, weight: .semibold))
                    .foregroundColor(palette.text)
                Text("请确保电脑端 WWMM Remote 已开启接收，并在同一局域网下配对，或登录同一个账号。")
                    .font(.system(size: 13))
                    .foregroundColor(palette.secondary)
                    .multilineTextAlignment(.center)
                HStack(spacing: 10) {
                    Button("配对设备") { onOpenPairing(.discover) }
                        .buttonStyle(WwmmButtonStyle(kind: .primary, palette: palette, compact: true))
                    if !identityStore.snapshotState.hasAccount {
                        Button("登录账号") { onOpenAuth() }
                            .buttonStyle(WwmmButtonStyle(kind: .secondary, palette: palette, compact: true))
                    }
                }
            }
            .frame(maxWidth: .infinity)
            .padding(.vertical, 18)
        }
    }

    private func deviceCard(_ device: MergedDevice) -> some View {
        WwmmCard(palette: palette) {
            VStack(alignment: .leading, spacing: 12) {
                HStack(spacing: 12) {
                    PlatformIcon(os: DesktopOs.fromName(device.os), color: palette.accent)
                    VStack(alignment: .leading, spacing: 4) {
                        Text(device.name)
                            .font(.system(size: 16, weight: .semibold))
                            .foregroundColor(palette.text)
                            .lineLimit(1)
                        HStack(spacing: 6) {
                            StatusDot(online: device.isOnline, palette: palette)
                            Text(device.pathSummary)
                                .font(.system(size: 12))
                                .foregroundColor(palette.secondary)
                            if !device.os.isEmpty {
                                Text("· \(device.os)")
                                    .font(.system(size: 12))
                                    .foregroundColor(palette.muted)
                            }
                        }
                    }
                    Spacer()
                    if device.isPaired {
                        Menu {
                            Button(role: .destructive) {
                                identityStore.removePairedPeer(device.publicKeyHex)
                            } label: {
                                Label("移除配对记录", systemImage: "trash")
                            }
                        } label: {
                            Image(systemName: "ellipsis")
                                .foregroundColor(palette.muted)
                                .padding(8)
                        }
                    }
                }
                HStack(spacing: 10) {
                    Button("远程控制") {
                        onConnect(device, false)
                    }
                    .buttonStyle(WwmmButtonStyle(kind: .primary, palette: palette, compact: true))
                    .disabled(!device.canControl)

                    Button("仅观看") {
                        onConnect(device, true)
                    }
                    .buttonStyle(WwmmButtonStyle(kind: .secondary, palette: palette, compact: true))
                    .disabled(!device.canViewOnly)

                    Spacer()
                }
            }
        }
    }
}
