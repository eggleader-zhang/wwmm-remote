import SwiftUI

/// iPhone Duo 展开态防折痕双栏首页（对应 Penpot `iPhone Duo · 07` & `08`）：
/// 严格读取垂直 `.division` 折痕安全隔离带，不在物理折痕上放置任何文案或可点击控件。
struct FoldableHomeView: View {
    enum Section: String, CaseIterable, Identifiable {
        case allDevices = "全部电脑"
        case discovery = "局域网发现"
        case account = "账号与设备"
        case settings = "设置"

        var id: String { rawValue }
        var icon: String {
            switch self {
            case .allDevices: return "desktopcomputer"
            case .discovery: return "wave.3.right"
            case .account: return "person.crop.circle"
            case .settings: return "gearshape"
            }
        }
    }

    @Environment(\.colorScheme) private var colorScheme
    let divisionFrame: CGRect
    @ObservedObject var identityStore: DeviceIdentityStore
    @ObservedObject var networkBridge: NetworkBridge
    @ObservedObject var lanDiscovery: LanDiscovery
    @ObservedObject var repository: DeviceRepository
    @ObservedObject var hardwareInputMonitor: HardwareInputMonitor

    let onConnect: (MergedDevice, Bool) -> Void
    let onOpenAuth: () -> Void
    let onOpenPairing: (PairingSheetMode) -> Void

    @State private var selection: Section = .allDevices

    private var palette: WwmmPalette { .resolve(colorScheme) }

    var body: some View {
        GeometryReader { geo in
            let cols = FoldableLayoutPolicy.bookColumnsWidth(
                containerWidth: geo.size.width,
                divisionFrame: divisionFrame
            )
            HStack(spacing: 0) {
                leadingPane
                    .frame(width: cols.leading, height: geo.size.height)

                // 折痕安全隔离带：严禁放置可点击控件或文字。
                Color.clear
                    .frame(width: cols.creaseGap, height: geo.size.height)
                    .overlay(
                        Rectangle()
                            .fill(palette.divider.opacity(0.55))
                            .frame(width: 1)
                    )

                NavigationStack {
                    trailingPane
                        .background(WwmmAmbientBackdrop(palette: palette))
                }
                .id(selection)
                .frame(width: cols.trailing, height: geo.size.height)
            }
            .background(WwmmAmbientBackdrop(palette: palette))
        }
    }

    private var leadingPane: some View {
        VStack(alignment: .leading, spacing: 14) {
            HStack(spacing: 10) {
                Image(systemName: "rectangle.split.2x1")
                    .font(.system(size: 20, weight: .semibold))
                    .foregroundStyle(palette.accent)
                VStack(alignment: .leading, spacing: 2) {
                    Text("WWMM Remote")
                        .font(.system(size: 17, weight: .bold))
                        .foregroundStyle(palette.text)
                    Text("Duo 展开模式")
                        .font(.system(size: 10, weight: .semibold))
                        .foregroundStyle(palette.iosBadgeFg)
                        .padding(.horizontal, 7)
                        .padding(.vertical, 2)
                        .wwmmGlassCapsule(tint: palette.iosBadgeBg.opacity(0.7), interactive: false)
                }
            }
            .padding(.top, 8)

            accountMiniCard

            GlassEffectContainer(spacing: 6) {
                VStack(spacing: 6) {
                    ForEach(Section.allCases) { sec in
                        let active = (selection == sec)
                        Button {
                            selection = sec
                        } label: {
                            HStack(spacing: 10) {
                                Image(systemName: sec.icon)
                                    .font(.system(size: 15, weight: .medium))
                                    .frame(width: 22)
                                Text(sec.rawValue)
                                    .font(.system(size: 15, weight: active ? .semibold : .regular))
                                Spacer()
                            }
                            .foregroundStyle(active ? palette.accent : palette.text)
                            .padding(.horizontal, 12)
                            .padding(.vertical, 10)
                            .contentShape(RoundedRectangle(cornerRadius: 12, style: .continuous))
                            .modifier(OptionalGlassSelectionModifier(active: active, tint: palette.selected))
                        }
                    }
                }
            }

            Spacer()

            Button {
                onOpenPairing(.discover)
            } label: {
                Label("配对电脑", systemImage: "plus")
                    .frame(maxWidth: .infinity)
            }
            .buttonStyle(WwmmButtonStyle(kind: .primary, palette: palette, compact: true))
        }
        .padding(16)
        .background(palette.surface.opacity(0.45))
    }

    @ViewBuilder
    private var accountMiniCard: some View {
        if let profile = identityStore.snapshotState.account {
            WwmmCard(palette: palette) {
                HStack(spacing: 8) {
                    StatusDot(online: networkBridge.accountState.phase == .online, palette: palette)
                    VStack(alignment: .leading, spacing: 2) {
                        Text(profile.nickname.isEmpty ? profile.email : profile.nickname)
                            .font(.system(size: 13, weight: .semibold))
                            .foregroundStyle(palette.text)
                            .lineLimit(1)
                        Text(networkBridge.accountState.phase == .online ? "已连接远程服务" : "等待重连")
                            .font(.system(size: 11))
                            .foregroundStyle(palette.secondary)
                    }
                }
            }
        } else {
            WwmmCard(palette: palette) {
                VStack(alignment: .leading, spacing: 8) {
                    Text("仅局域网模式")
                        .font(.system(size: 13, weight: .semibold))
                        .foregroundStyle(palette.text)
                    Button("登录账号") { onOpenAuth() }
                        .buttonStyle(WwmmButtonStyle(kind: .secondary, palette: palette, compact: true))
                }
            }
        }
    }

    @ViewBuilder
    private var trailingPane: some View {
        switch selection {
        case .allDevices:
            ScrollView {
                VStack(spacing: 12) {
                    if repository.devices.isEmpty {
                        WwmmCard(palette: palette) {
                            VStack(spacing: 10) {
                                Image(systemName: "desktopcomputer.trianglebadge.exclamationmark")
                                    .font(.system(size: 32))
                                    .foregroundStyle(palette.muted)
                                Text("暂无可连接的电脑")
                                    .font(.system(size: 15, weight: .semibold))
                                    .foregroundStyle(palette.text)
                                Button("按地址配对") { onOpenPairing(.byAddress) }
                                    .buttonStyle(WwmmButtonStyle(kind: .secondary, palette: palette, compact: true))
                            }
                            .frame(maxWidth: .infinity)
                            .padding(.vertical, 16)
                        }
                    } else {
                        ForEach(repository.devices) { device in
                            deviceCard(device)
                        }
                    }
                }
                .padding(16)
            }
            .navigationTitle("全部电脑")
            .navigationBarTitleDisplayMode(.inline)
        case .discovery:
            ScrollView {
                VStack(spacing: 12) {
                    if let status = lanDiscovery.statusMessage, !status.isEmpty {
                        WwmmCard(palette: palette, borderColor: palette.dangerSoftBorder) {
                            HStack(spacing: 10) {
                                Image(systemName: "network.slash")
                                    .foregroundStyle(palette.danger)
                                Text(status)
                                    .font(.system(size: 13))
                                    .foregroundStyle(palette.secondary)
                                Spacer()
                                Button("系统设置") {
                                    if let url = URL(string: UIApplication.openSettingsURLString) {
                                        UIApplication.shared.open(url)
                                    }
                                }
                                .buttonStyle(WwmmButtonStyle(kind: .secondary, palette: palette, compact: true))
                            }
                        }
                    } else if lanDiscovery.devices.isEmpty {
                        WwmmCard(palette: palette) {
                            HStack(spacing: 10) {
                                ProgressView()
                                Text("正在扫描局域网电脑…")
                                    .font(.system(size: 13))
                                    .foregroundStyle(palette.secondary)
                            }
                        }
                    } else {
                        ForEach(lanDiscovery.devices) { lan in
                            WwmmCard(palette: palette) {
                                HStack(spacing: 10) {
                                    PlatformIcon(os: DesktopOs.fromName(lan.os), color: palette.accent)
                                    VStack(alignment: .leading, spacing: 2) {
                                        Text(lan.name)
                                            .font(.system(size: 15, weight: .semibold))
                                            .foregroundStyle(palette.text)
                                        Text("\(lan.os) · 局域网已发现")
                                            .font(.system(size: 12))
                                            .foregroundStyle(palette.secondary)
                                    }
                                    Spacer()
                                    let alreadyPaired = identityStore.isPaired(lan.publicKeyHex)
                                    if alreadyPaired {
                                        WwmmBadge(text: "已配对", background: palette.selected, foreground: palette.accent)
                                    } else {
                                        Button("配对") { onOpenPairing(.discover(preselectedId: lan.id)) }
                                            .buttonStyle(WwmmButtonStyle(kind: .secondary, palette: palette, compact: true))
                                    }
                                }
                            }
                        }
                    }
                }
                .padding(16)
            }
            .navigationTitle("局域网发现")
            .navigationBarTitleDisplayMode(.inline)
        case .account:
            if identityStore.snapshotState.hasAccount {
                AccountSettingsView(identityStore: identityStore, networkBridge: networkBridge)
            } else {
                VStack(spacing: 12) {
                    Image(systemName: "icloud")
                        .font(.system(size: 36))
                        .foregroundStyle(palette.muted)
                    Text("尚未登录账号")
                        .font(.system(size: 16, weight: .semibold))
                        .foregroundStyle(palette.text)
                    Button("登录或注册") { onOpenAuth() }
                        .buttonStyle(WwmmButtonStyle(kind: .primary, palette: palette))
                }
                .frame(maxWidth: .infinity, maxHeight: .infinity)
                .navigationTitle("账号与设备")
                .navigationBarTitleDisplayMode(.inline)
            }
        case .settings:
            SettingsContentView(
                identityStore: identityStore,
                networkBridge: networkBridge,
                hardwareInputMonitor: hardwareInputMonitor,
                onOpenAuth: onOpenAuth
            )
            .navigationTitle("设置")
            .navigationBarTitleDisplayMode(.inline)
        }
    }

    private func deviceCard(_ device: MergedDevice) -> some View {
        WwmmCard(palette: palette) {
            VStack(alignment: .leading, spacing: 10) {
                HStack(spacing: 10) {
                    PlatformIcon(os: DesktopOs.fromName(device.os), color: palette.accent)
                    VStack(alignment: .leading, spacing: 3) {
                        Text(device.name)
                            .font(.system(size: 15, weight: .semibold))
                            .foregroundStyle(palette.text)
                            .lineLimit(1)
                        HStack(spacing: 6) {
                            StatusDot(online: device.isOnline, palette: palette)
                            Text(device.pathSummary)
                                .font(.system(size: 12))
                                .foregroundStyle(palette.secondary)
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
                                .foregroundStyle(palette.muted)
                                .padding(8)
                        }
                    }
                }
                HStack(spacing: 10) {
                    Button("远程控制") { onConnect(device, false) }
                        .buttonStyle(WwmmButtonStyle(kind: .primary, palette: palette, compact: true))
                        .disabled(!device.canControl)
                    Button("仅观看") { onConnect(device, true) }
                        .buttonStyle(WwmmButtonStyle(kind: .secondary, palette: palette, compact: true))
                        .disabled(!device.canViewOnly)
                }
            }
        }
    }
}

/// 仅对选中项应用液态玻璃选中态，避免未选中导航项产生视觉噪音。
private struct OptionalGlassSelectionModifier: ViewModifier {
    let active: Bool
    let tint: Color

    func body(content: Content) -> some View {
        if active {
            content.wwmmGlassRounded(cornerRadius: 12, tint: tint, interactive: true)
        } else {
            content
        }
    }
}
