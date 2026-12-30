import SwiftUI

/// iOS 设置总览（对应 Penpot `iOS · 02`）。
/// TestFlight / App Store 合规红线：严禁包含任何应用内检查更新或下载安装包入口。
struct SettingsView: View {
    @Environment(\.colorScheme) private var colorScheme
    @Environment(\.dismiss) private var dismiss
    @ObservedObject var identityStore: DeviceIdentityStore
    @ObservedObject var networkBridge: NetworkBridge
    let onOpenAuth: () -> Void

    @State private var copiedKey = false

    private var palette: WwmmPalette { .resolve(colorScheme) }

    private var appVersion: String {
        let short = Bundle.main.infoDictionary?["CFBundleShortVersionString"] as? String ?? "3.4.4"
        return "v\(short)"
    }

    var body: some View {
        NavigationStack {
            List {
                Section("账号与远程访问") {
                    if let profile = identityStore.snapshotState.account {
                        NavigationLink {
                            AccountSettingsView(identityStore: identityStore, networkBridge: networkBridge)
                        } label: {
                            HStack(spacing: 12) {
                                Image(systemName: "person.crop.circle.fill")
                                    .font(.system(size: 24))
                                    .foregroundColor(palette.accent)
                                VStack(alignment: .leading, spacing: 2) {
                                    Text(profile.nickname.isEmpty ? "已登录账号" : profile.nickname)
                                        .font(.system(size: 15, weight: .semibold))
                                    Text(profile.email)
                                        .font(.system(size: 12))
                                        .foregroundColor(.secondary)
                                }
                            }
                        }
                    } else {
                        Button {
                            dismiss()
                            onOpenAuth()
                        } label: {
                            Label("登录或注册账号", systemImage: "person.badge.plus")
                                .foregroundColor(palette.accent)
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

                    Picker("默认触控模式", selection: Binding(
                        get: { identityStore.snapshotState.preferences.defaultTouchMode },
                        set: { value in identityStore.updatePreferences { $0.defaultTouchMode = value } }
                    )) {
                        ForEach(TouchMode.allCases) { mode in
                            Text(mode.label).tag(mode)
                        }
                    }

                    Toggle("自动同步剪贴板", isOn: Binding(
                        get: { identityStore.snapshotState.preferences.autoClipboard },
                        set: { value in identityStore.updatePreferences { $0.autoClipboard = value } }
                    ))
                }

                Section("本机设备与关于") {
                    HStack {
                        Text("设备名称")
                        Spacer()
                        Text(identityStore.localDeviceName())
                            .foregroundColor(.secondary)
                    }
                    HStack {
                        Text("设备平台")
                        Spacer()
                        WwmmBadge(text: "iOS", background: palette.iosBadgeBg, foreground: palette.iosBadgeFg)
                    }
                    Button {
                        UIPasteboard.general.string = identityStore.publicKeyHex()
                        copiedKey = true
                    } label: {
                        HStack {
                            Text("公钥指纹")
                                .foregroundColor(palette.text)
                            Spacer()
                            Text(copiedKey ? "已复制" : String(identityStore.publicKeyHex().prefix(16)) + "…")
                                .font(.system(.caption, design: .monospaced))
                                .foregroundColor(.secondary)
                        }
                    }
                    HStack {
                        Text("版本")
                        Spacer()
                        Text(appVersion)
                            .foregroundColor(.secondary)
                    }
                }
            }
            .scrollContentBackground(.hidden)
            .background(palette.window)
            .navigationTitle("设置")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .topBarTrailing) {
                    Button("完成") { dismiss() }
                }
            }
        }
    }
}
