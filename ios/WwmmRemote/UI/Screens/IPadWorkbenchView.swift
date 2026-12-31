import SwiftUI

/// iPadOS 无折痕双栏工作台（对应 Penpot `iPad · 12` Light/Dark）：
/// 适配 iPad 横竖屏大窗口与 Stage Manager 动态缩放，支持多列自适应设备卡片网格。
struct IPadWorkbenchView: View {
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
    @ObservedObject var identityStore: DeviceIdentityStore
    @ObservedObject var networkBridge: NetworkBridge
    @ObservedObject var lanDiscovery: LanDiscovery
    @ObservedObject var repository: DeviceRepository
    @ObservedObject var hardwareInputMonitor: HardwareInputMonitor

    let onConnect: (MergedDevice, Bool) -> Void
    let onOpenAuth: () -> Void
    let onOpenPairing: (PairingSheetMode) -> Void

    @State private var selection: Section? = .allDevices

    private var palette: WwmmPalette { .resolve(colorScheme) }

    var body: some View {
        NavigationSplitView {
            sidebar
        } detail: {
            detailContent
                .id(selection ?? .allDevices)
                .background(WwmmAmbientBackdrop(palette: palette))
        }
        .navigationSplitViewStyle(.balanced)
    }

    private var sidebar: some View {
        List(selection: $selection) {
            SwiftUI.Section {
                HStack(spacing: 10) {
                    Image(systemName: "display.2")
                        .font(.system(size: 20, weight: .semibold))
                        .foregroundStyle(palette.accent)
                    VStack(alignment: .leading, spacing: 3) {
                        Text("WWMM Remote")
                            .font(.system(size: 16, weight: .bold))
                            .foregroundStyle(palette.text)
                        Text("iPad 工作台")
                            .font(.system(size: 10, weight: .semibold))
                            .foregroundStyle(palette.accent)
                            .padding(.horizontal, 7)
                            .padding(.vertical, 2)
                            .wwmmGlassCapsule(tint: palette.iosBadgeBg.opacity(0.65), interactive: false)
                    }
                }
                .padding(.vertical, 4)
            }

            SwiftUI.Section("导航") {
                ForEach(Section.allCases) { sec in
                    Label(sec.rawValue, systemImage: sec.icon)
                        .tag(sec)
                }
            }

            SwiftUI.Section("外设状态") {
                HStack {
                    Image(systemName: "keyboard")
                        .foregroundStyle(hardwareInputMonitor.hasHardwareKeyboard ? palette.online : palette.muted)
                    Text(hardwareInputMonitor.hasHardwareKeyboard ? "实体键盘已连接" : "未连接实体键盘")
                        .font(.system(size: 12))
                        .foregroundStyle(palette.secondary)
                }
                HStack {
                    Image(systemName: "computermouse")
                        .foregroundStyle(hardwareInputMonitor.hasHardwarePointer ? palette.online : palette.muted)
                    Text(hardwareInputMonitor.hasHardwarePointer ? "外接指针已连接" : "未连接外接指针")
                        .font(.system(size: 12))
                        .foregroundStyle(palette.secondary)
                }
            }
        }
        .navigationTitle("WWMM")
        .safeAreaInset(edge: .bottom) {
            GlassEffectContainer(spacing: 8) {
                VStack(spacing: 8) {
                    if !identityStore.snapshotState.hasAccount {
                        Button {
                            onOpenAuth()
                        } label: {
                            Label("登录账号", systemImage: "person.badge.plus")
                                .frame(maxWidth: .infinity)
                        }
                        .buttonStyle(WwmmButtonStyle(kind: .secondary, palette: palette, compact: true))
                    }
                    Button {
                        onOpenPairing(.discover)
                    } label: {
                        Label("配对电脑", systemImage: "plus")
                            .frame(maxWidth: .infinity)
                    }
                    .buttonStyle(WwmmButtonStyle(kind: .primary, palette: palette, compact: true))
                }
            }
            .padding(14)
        }
    }

    @ViewBuilder
    private var detailContent: some View {
        switch selection ?? .allDevices {
        case .allDevices:
            allDevicesGrid
        case .discovery:
            discoveryGrid
        case .account:
            if identityStore.snapshotState.hasAccount {
                AccountSettingsView(identityStore: identityStore, networkBridge: networkBridge)
            } else {
                VStack(spacing: 14) {
                    Image(systemName: "icloud")
                        .font(.system(size: 40))
                        .foregroundStyle(palette.muted)
                    Text("尚未登录账号")
                        .font(.system(size: 18, weight: .semibold))
                        .foregroundStyle(palette.text)
                    Text("登录账号后即可跨网络访问你的 macOS 与 Windows 电脑，或继续仅使用局域网直连。")
                        .font(.system(size: 13))
                        .foregroundStyle(palette.secondary)
                        .multilineTextAlignment(.center)
                        .frame(maxWidth: 360)
                    Button("登录或注册") { onOpenAuth() }
                        .buttonStyle(WwmmButtonStyle(kind: .primary, palette: palette))
                }
                .frame(maxWidth: .infinity, maxHeight: .infinity)
                .navigationTitle("账号与设备")
            }
        case .settings:
            SettingsContentView(
                identityStore: identityStore,
                networkBridge: networkBridge,
                hardwareInputMonitor: hardwareInputMonitor,
                onOpenAuth: onOpenAuth
            )
            .navigationTitle("设置")
        }
    }

    private var allDevicesGrid: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 16) {
                if repository.devices.isEmpty {
                    WwmmCard(palette: palette) {
                        VStack(spacing: 12) {
                            Image(systemName: "desktopcomputer.trianglebadge.exclamationmark")
                                .font(.system(size: 38))
                                .foregroundStyle(palette.muted)
                            Text("暂无可连接的电脑")
                                .font(.system(size: 17, weight: .semibold))
                                .foregroundStyle(palette.text)
                            Text("请在同一局域网配对电脑，或登录同一账号以同步远程桌面。")
                                .font(.system(size: 13))
                                .foregroundStyle(palette.secondary)
                            HStack(spacing: 10) {
                                Button("配对局域网设备") { onOpenPairing(.discover) }
                                    .buttonStyle(WwmmButtonStyle(kind: .primary, palette: palette, compact: true))
                                Button("按地址配对") { onOpenPairing(.byAddress) }
                                    .buttonStyle(WwmmButtonStyle(kind: .secondary, palette: palette, compact: true))
                            }
                        }
                        .frame(maxWidth: .infinity)
                        .padding(.vertical, 24)
                    }
                } else {
                    LazyVGrid(columns: [GridItem(.adaptive(minimum: 290), spacing: 14)], spacing: 14) {
                        ForEach(repository.devices) { device in
                            deviceCard(device)
                        }
                    }
                }
            }
            .padding(20)
        }
        .navigationTitle("全部电脑")
        .toolbar {
            ToolbarItem(placement: .topBarTrailing) {
                Menu {
                    Button { onOpenPairing(.discover) } label: {
                        Label("配对局域网设备", systemImage: "wave.3.right")
                    }
                    Button { onOpenPairing(.byAddress) } label: {
                        Label("按地址配对", systemImage: "number")
                    }
                } label: {
                    Label("配对", systemImage: "plus")
                }
            }
        }
    }

    private var discoveryGrid: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 14) {
                if let status = lanDiscovery.statusMessage, !status.isEmpty {
                    WwmmCard(palette: palette, borderColor: palette.dangerSoftBorder) {
                        HStack(spacing: 12) {
                            Image(systemName: "network.slash")
                                .foregroundStyle(palette.danger)
                            Text(status)
                                .font(.system(size: 14))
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
                        HStack(spacing: 12) {
                            ProgressView()
                            Text("正在通过 Bonjour 扫描局域网内的 WWMM Remote 电脑…")
                                .font(.system(size: 14))
                                .foregroundStyle(palette.secondary)
                        }
                        .padding(.vertical, 12)
                    }
                } else {
                    LazyVGrid(columns: [GridItem(.adaptive(minimum: 290), spacing: 14)], spacing: 14) {
                        ForEach(lanDiscovery.devices) { lan in
                            WwmmCard(palette: palette) {
                                HStack(spacing: 12) {
                                    PlatformIcon(os: DesktopOs.fromName(lan.os), color: palette.accent)
                                    VStack(alignment: .leading, spacing: 3) {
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
            }
            .padding(20)
        }
        .navigationTitle("局域网发现")
        .toolbar {
            ToolbarItem(placement: .topBarTrailing) {
                Button("按地址配对") { onOpenPairing(.byAddress) }
            }
        }
    }

    private func deviceCard(_ device: MergedDevice) -> some View {
        WwmmCard(palette: palette) {
            VStack(alignment: .leading, spacing: 14) {
                HStack(spacing: 12) {
                    PlatformIcon(os: DesktopOs.fromName(device.os), color: palette.accent)
                    VStack(alignment: .leading, spacing: 4) {
                        Text(device.name)
                            .font(.system(size: 16, weight: .semibold))
                            .foregroundStyle(palette.text)
                            .lineLimit(1)
                        HStack(spacing: 6) {
                            StatusDot(online: device.isOnline, palette: palette)
                            Text(device.pathSummary)
                                .font(.system(size: 12))
                                .foregroundStyle(palette.secondary)
                            if !device.os.isEmpty {
                                Text("· \(device.os)")
                                    .font(.system(size: 12))
                                    .foregroundStyle(palette.muted)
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
                    Spacer()
                }
            }
        }
    }
}
