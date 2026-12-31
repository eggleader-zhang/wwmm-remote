import SwiftUI

/// 可复用的设置内容列表（供 iPhone 弹窗设置与 iPad 双栏详情区共用）。
/// TestFlight / App Store 合规红线：严禁包含任何应用内检查更新或下载安装包入口。
struct SettingsContentView: View {
    @Environment(\.colorScheme) private var colorScheme
    @ObservedObject var identityStore: DeviceIdentityStore
    @ObservedObject var networkBridge: NetworkBridge
    @ObservedObject var hardwareInputMonitor: HardwareInputMonitor
    let onOpenAuth: () -> Void

    @State private var copiedKey = false
    @State private var copyResetTask: Task<Void, Never>?

    private var palette: WwmmPalette { .resolve(colorScheme) }

    private var appVersion: String {
        let short = Bundle.main.infoDictionary?["CFBundleShortVersionString"] as? String ?? "3.4.7"
        return "v\(short)"
    }

    var body: some View {
        List {
            Section("账号与远程访问") {
                if let profile = identityStore.snapshotState.account {
                    NavigationLink {
                        AccountSettingsView(identityStore: identityStore, networkBridge: networkBridge)
                    } label: {
                        HStack(spacing: 12) {
                            Image(systemName: "person.crop.circle.fill")
                                .font(.system(size: 24))
                                .foregroundStyle(palette.accent)
                            VStack(alignment: .leading, spacing: 2) {
                                Text(profile.nickname.isEmpty ? "已登录账号" : profile.nickname)
                                    .font(.system(size: 15, weight: .semibold))
                                Text(profile.email)
                                    .font(.system(size: 12))
                                    .foregroundStyle(.secondary)
                            }
                        }
                    }
                } else {
                    Button {
                        onOpenAuth()
                    } label: {
                        Label("登录或注册账号", systemImage: "person.badge.plus")
                            .foregroundStyle(palette.accent)
                    }
                }

                if identityStore.snapshotState.hasAccount {
                    Toggle("仅通过加密中继连接", isOn: Binding(
                        get: { identityStore.snapshotState.account?.relayOnly ?? false },
                        set: { networkBridge.setRelayOnly($0) }
                    ))
                }
            }

            Section("默认远程体验") {
                Picker("默认画质", selection: Binding(
                    get: { identityStore.snapshotState.preferences.preferredQuality },
                    set: { value in identityStore.updatePreferences { $0.preferredQuality = value } }
                )) {
                    ForEach(VideoQuality.allCases) { q in
                        Text(q.label).tag(q)
                    }
                }

                Picker("默认帧率", selection: Binding(
                    get: { identityStore.snapshotState.preferences.preferredFps },
                    set: { value in identityStore.updatePreferences { $0.preferredFps = value } }
                )) {
                    ForEach(supportedFrameRates, id: \.self) { fps in
                        Text("\(fps) FPS").tag(fps)
                    }
                }

                Picker("优先编码", selection: Binding(
                    get: { identityStore.snapshotState.preferences.preferredCodec },
                    set: { value in identityStore.updatePreferences { $0.preferredCodec = value } }
                )) {
                    ForEach(VideoCodec.allCases) { codec in
                        Text(codec.label).tag(codec)
                    }
                }

                Picker("默认码率上限", selection: Binding(
                    get: { identityStore.snapshotState.preferences.preferredBitrateMbps },
                    set: { value in identityStore.updatePreferences { $0.preferredBitrateMbps = value } }
                )) {
                    ForEach(supportedBitrateLimitsMbps, id: \.self) { mbps in
                        Text(bitrateLimitLabel(mbps)).tag(mbps)
                    }
                }

                Picker("默认触控模式", selection: Binding(
                    get: { identityStore.snapshotState.preferences.defaultTouchMode },
                    set: { value in identityStore.updatePreferences { $0.defaultTouchMode = value } }
                )) {
                    ForEach(TouchMode.allCases) { mode in
                        Text(mode.label).tag(mode)
                    }
                }

                Toggle("按照自然滚动方向", isOn: Binding(
                    get: { identityStore.snapshotState.preferences.naturalScroll },
                    set: { value in identityStore.updatePreferences { $0.naturalScroll = value } }
                ))

                Toggle("连接时自动开启系统声音", isOn: Binding(
                    get: { identityStore.snapshotState.preferences.autoAudio },
                    set: { value in identityStore.updatePreferences { $0.autoAudio = value } }
                ))
            }

            Section("外接键鼠与 iPad 体验") {
                Toggle("外接键鼠自动隐藏虚拟控件", isOn: Binding(
                    get: { identityStore.snapshotState.preferences.autoHideVirtualControlsWithHardwareInput },
                    set: { value in identityStore.updatePreferences { $0.autoHideVirtualControlsWithHardwareInput = value } }
                ))

                Toggle("外接鼠标默认启用指针锁定", isOn: Binding(
                    get: { identityStore.snapshotState.preferences.preferPointerLock },
                    set: { value in identityStore.updatePreferences { $0.preferPointerLock = value } }
                ))

                HStack {
                    Text("实体键盘")
                    Spacer()
                    Text(hardwareInputMonitor.hasHardwareKeyboard ? "已连接" : "未连接")
                        .foregroundStyle(hardwareInputMonitor.hasHardwareKeyboard ? palette.online : .secondary)
                }
                HStack {
                    Text("外接指针")
                    Spacer()
                    Text(hardwareInputMonitor.hasHardwarePointer ? "已连接" : "未连接")
                        .foregroundStyle(hardwareInputMonitor.hasHardwarePointer ? palette.online : .secondary)
                }
            }

            Section("本机设备与关于") {
                HStack {
                    Text("设备名称")
                    Spacer()
                    Text(identityStore.localDeviceName())
                        .foregroundStyle(.secondary)
                }
                HStack {
                    Text("设备平台")
                    Spacer()
                    WwmmBadge(text: "iOS", background: palette.iosBadgeBg, foreground: palette.iosBadgeFg)
                }
                Button {
                    UIPasteboard.general.string = identityStore.publicKeyHex()
                    copiedKey = true
                    copyResetTask?.cancel()
                    copyResetTask = Task {
                        try? await Task.sleep(nanoseconds: 2_000_000_000)
                        guard !Task.isCancelled else { return }
                        copiedKey = false
                    }
                } label: {
                    HStack {
                        Text("公钥指纹")
                            .foregroundStyle(palette.text)
                        Spacer()
                        Text(copiedKey ? "已复制" : String(identityStore.publicKeyHex().prefix(16)) + "…")
                            .font(.system(.caption, design: .monospaced))
                            .foregroundStyle(.secondary)
                    }
                }
                HStack {
                    Text("版本")
                    Spacer()
                    Text(appVersion)
                        .foregroundStyle(.secondary)
                }
            }
        }
        .scrollContentBackground(.hidden)
        .background(palette.window)
        .onDisappear {
            copyResetTask?.cancel()
            copyResetTask = nil
        }
    }
}

/// 弹窗版设置总览（对应 Penpot `iOS · 02`）。
struct SettingsView: View {
    @Environment(\.dismiss) private var dismiss
    @ObservedObject var identityStore: DeviceIdentityStore
    @ObservedObject var networkBridge: NetworkBridge
    @ObservedObject var hardwareInputMonitor: HardwareInputMonitor
    let onOpenAuth: () -> Void
    var onDismissParent: (() -> Void)? = nil

    var body: some View {
        NavigationStack {
            SettingsContentView(
                identityStore: identityStore,
                networkBridge: networkBridge,
                hardwareInputMonitor: hardwareInputMonitor,
                onOpenAuth: onOpenAuth
            )
            .navigationTitle("设置")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .topBarTrailing) {
                    Button("完成") {
                        if let onDismissParent {
                            onDismissParent()
                        } else {
                            dismiss()
                        }
                    }
                }
            }
        }
    }
}
