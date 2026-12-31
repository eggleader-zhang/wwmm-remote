import SwiftUI

/// 账号与远程访问管理页（对应 Penpot `iOS · 03` 与 `iOS · 04` 永久注销账号弹窗）。
struct AccountSettingsView: View {
    @Environment(\.colorScheme) private var colorScheme
    @Environment(\.dismiss) private var dismiss
    @ObservedObject var identityStore: DeviceIdentityStore
    @ObservedObject var networkBridge: NetworkBridge

    @State private var busy = false
    @State private var refreshing = false
    @State private var statusMessage: String?
    @State private var statusIsError = false
    @State private var showLogoutConfirm = false
    @State private var showDeleteSheet = false
    @State private var shouldDismissAfterDelete = false
    @State private var deletePassword = ""
    @State private var deleteError: String?
    @State private var deleting = false
    @State private var renamingDevice: AccountDevice?
    @State private var renameText = ""
    @State private var unbindingDevice: AccountDevice?

    private var palette: WwmmPalette { .resolve(colorScheme) }

    var body: some View {
        ScrollView {
            VStack(spacing: 16) {
                if let profile = identityStore.snapshotState.account {
                    accountCard(profile)
                    devicesSection
                    dangerZoneCard
                } else if shouldDismissAfterDelete {
                    // 注销弹窗退场期间显示进度态，避免闪烁“当前未登录账号”。
                    ProgressView()
                        .frame(maxWidth: .infinity, minHeight: 160)
                } else {
                    WwmmCard(palette: palette) {
                        Text("当前未登录账号。")
                            .foregroundStyle(palette.secondary)
                    }
                }
                if let status = statusMessage {
                    Text(status)
                        .font(.system(size: 13))
                        .foregroundStyle(statusIsError ? palette.danger : palette.secondary)
                        .frame(maxWidth: .infinity, alignment: .leading)
                }
            }
            .padding(16)
        }
        .background(palette.window.ignoresSafeArea())
        .navigationTitle("账号与设备")
        .navigationBarTitleDisplayMode(.inline)
        .task {
            await refreshDevices()
        }
        .sheet(isPresented: $showDeleteSheet, onDismiss: {
            if shouldDismissAfterDelete {
                shouldDismissAfterDelete = false
                dismiss()
            }
        }) {
            deleteAccountSheet
        }
        .confirmationDialog("确定要退出当前账号吗？", isPresented: $showLogoutConfirm, titleVisibility: .visible) {
            Button("退出登录", role: .destructive) {
                performLogout()
            }
            Button("取消", role: .cancel) {}
        } message: {
            Text("退出后将断开远程访问会话，但本地局域网配对记录会被保留。")
        }
        .alert("解绑设备", isPresented: Binding(
            get: { unbindingDevice != nil },
            set: { if !$0 { unbindingDevice = nil } }
        )) {
            Button("取消", role: .cancel) { unbindingDevice = nil }
            Button("确认解绑", role: .destructive) {
                if let dev = unbindingDevice {
                    unbindingDevice = nil
                    performUnbind(dev)
                }
            }
        } message: {
            if let dev = unbindingDevice {
                Text("确定要从账号解绑「\(dev.name)」吗？解绑后该设备需重新登录才能远程访问。")
            }
        }
        .alert("重命名设备", isPresented: Binding(
            get: { renamingDevice != nil },
            set: { if !$0 { renamingDevice = nil } }
        )) {
            TextField("新名称", text: $renameText)
            Button("取消", role: .cancel) { renamingDevice = nil }
            Button("保存") {
                if let dev = renamingDevice {
                    let next = renameText.trimmingCharacters(in: .whitespacesAndNewlines)
                    renamingDevice = nil
                    guard !next.isEmpty else {
                        statusMessage = "设备名称不能为空。"
                        statusIsError = true
                        return
                    }
                    Task {
                        let res = await networkBridge.renameDevice(deviceId: dev.id, newName: next)
                        switch res {
                        case .success:
                            statusMessage = nil
                            statusIsError = false
                        case .failure(_, let msg):
                            statusMessage = msg
                            statusIsError = true
                        }
                    }
                }
            }
        }
    }

    private func accountCard(_ profile: AccountProfile) -> some View {
        WwmmCard(palette: palette) {
            HStack(spacing: 12) {
                Image(systemName: "person.crop.circle.fill")
                    .font(.system(size: 36))
                    .foregroundStyle(palette.accent)
                VStack(alignment: .leading, spacing: 3) {
                    Text(profile.nickname.isEmpty ? "我的账号" : profile.nickname)
                        .font(.system(size: 17, weight: .semibold))
                        .foregroundStyle(palette.text)
                    Text(profile.email)
                        .font(.system(size: 13))
                        .foregroundStyle(palette.secondary)
                }
                Spacer()
                WwmmBadge(
                    text: networkBridge.accountState.phase == .online ? "在线" : "离线",
                    background: networkBridge.accountState.phase == .online ? palette.online.opacity(0.16) : palette.button,
                    foreground: networkBridge.accountState.phase == .online ? palette.online : palette.muted
                )
            }
        }
    }

    private var devicesSection: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack {
                Text("账号绑定设备")
                    .font(.system(size: 13, weight: .semibold))
                    .foregroundStyle(palette.secondary)
                Spacer()
                if refreshing {
                    ProgressView()
                        .scaleEffect(0.8)
                } else {
                    Button("刷新") {
                        Task { await refreshDevices() }
                    }
                    .font(.system(size: 13))
                    .foregroundStyle(palette.accent)
                }
            }
            WwmmCard(palette: palette) {
                if networkBridge.accountDevices.isEmpty {
                    Text("暂无绑定设备记录")
                        .font(.system(size: 13))
                        .foregroundStyle(palette.muted)
                } else {
                    VStack(spacing: 12) {
                        ForEach(networkBridge.accountDevices) { dev in
                            HStack(spacing: 10) {
                                PlatformIcon(os: dev.os, color: dev.os == DesktopOs.ios ? palette.iosBadgeFg : palette.accent)
                                VStack(alignment: .leading, spacing: 4) {
                                    HStack(spacing: 6) {
                                        StatusDot(online: dev.online, palette: palette)
                                        Text(dev.name)
                                            .font(.system(size: 15, weight: .semibold))
                                            .foregroundStyle(palette.text)
                                        if dev.isSelf {
                                            WwmmBadge(text: "本机", background: palette.selected, foreground: palette.accent)
                                        }
                                    }
                                    HStack(spacing: 6) {
                                        AccountDeviceBadges(os: dev.os, palette: palette)
                                        if !DesktopOs.isControllerOnly(dev.os) {
                                            Text(dev.online ? (dev.receiving ? "可远程" : "在线未开放接收") : "离线")
                                                .font(.system(size: 11))
                                                .foregroundStyle(palette.muted)
                                        }
                                    }
                                }
                                Spacer()
                                Menu {
                                    Button("重命名") {
                                        renameText = dev.name
                                        renamingDevice = dev
                                    }
                                    if !dev.isSelf {
                                        Button("解绑", role: .destructive) {
                                            unbindingDevice = dev
                                        }
                                    }
                                } label: {
                                    Image(systemName: "ellipsis.circle")
                                        .foregroundStyle(palette.muted)
                                        .font(.system(size: 18))
                                }
                                .disabled(busy)
                            }
                            if dev.id != networkBridge.accountDevices.last?.id {
                                Divider().overlay(palette.divider)
                            }
                        }
                    }
                }
            }
        }
    }

    private var dangerZoneCard: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text("账号操作与危险区")
                .font(.system(size: 13, weight: .semibold))
                .foregroundStyle(palette.danger)
            WwmmCard(palette: palette, borderColor: palette.dangerSoftBorder) {
                VStack(alignment: .leading, spacing: 12) {
                    Text("退出登录会断开远程访问会话，但保留本地局域网配对。永久注销将立即删除云端账号与全部设备绑定，且无法恢复。")
                        .font(.system(size: 12))
                        .foregroundStyle(palette.secondary)
                    HStack(spacing: 10) {
                        Button("退出登录") {
                            showLogoutConfirm = true
                        }
                        .buttonStyle(WwmmButtonStyle(kind: .secondary, palette: palette, compact: true))
                        .disabled(busy || deleting)

                        Button("永久注销账号") {
                            deletePassword = ""
                            deleteError = nil
                            showDeleteSheet = true
                        }
                        .buttonStyle(WwmmButtonStyle(kind: .dangerSoft, palette: palette, compact: true))
                        .disabled(busy || deleting)
                    }
                }
            }
        }
    }

    private var deleteAccountSheet: some View {
        NavigationStack {
            VStack(alignment: .leading, spacing: 16) {
                WwmmCard(palette: palette, borderColor: palette.dangerSoftBorder) {
                    HStack(alignment: .top, spacing: 10) {
                        Image(systemName: "exclamationmark.triangle.fill")
                            .foregroundStyle(palette.dangerSolid)
                            .font(.system(size: 20))
                        VStack(alignment: .leading, spacing: 4) {
                            Text("此操作无法撤销")
                                .font(.system(size: 15, weight: .semibold))
                                .foregroundStyle(palette.danger)
                            Text("将永久删除你的云端账号、所有会话与远程绑定记录；本机已保存的局域网配对设备仍会被保留。")
                                .font(.system(size: 13))
                                .foregroundStyle(palette.secondary)
                        }
                    }
                }

                VStack(alignment: .leading, spacing: 6) {
                    Text("请输入当前账号密码以确认注销")
                        .font(.system(size: 13, weight: .medium))
                        .foregroundStyle(palette.secondary)
                    SecureField("当前密码", text: $deletePassword)
                        .textContentType(.password)
                        .textFieldStyle(.roundedBorder)
                        .disabled(deleting)
                }

                if let err = deleteError {
                    Text(err)
                        .font(.system(size: 13))
                        .foregroundStyle(palette.danger)
                }

                HStack(spacing: 12) {
                    Button("取消") {
                        showDeleteSheet = false
                    }
                    .buttonStyle(WwmmButtonStyle(kind: .secondary, palette: palette))
                    .frame(maxWidth: .infinity)
                    .disabled(deleting)

                    Button(deleting ? "正在注销…" : "确认永久注销") {
                        guard !deleting else { return }
                        if deletePassword.isEmpty {
                            deleteError = "请输入当前账号密码"
                            return
                        }
                        deleting = true
                        deleteError = nil
                        Task {
                            let res = await networkBridge.deleteAccount(password: deletePassword)
                            deleting = false
                            switch res {
                            case .success:
                                shouldDismissAfterDelete = true
                                showDeleteSheet = false
                            case .failure(_, let msg):
                                deleteError = msg
                            }
                        }
                    }
                    .buttonStyle(WwmmButtonStyle(kind: .danger, palette: palette))
                    .frame(maxWidth: .infinity)
                    .disabled(deleting)
                }
                Spacer()
            }
            .padding(20)
            .background(palette.window.ignoresSafeArea())
            .navigationTitle("永久注销账号")
            .navigationBarTitleDisplayMode(.inline)
        }
        .presentationDetents([.medium])
        .interactiveDismissDisabled(deleting)
    }

    private func refreshDevices() async {
        refreshing = true
        let res = await networkBridge.fetchDevices()
        refreshing = false
        switch res {
        case .success:
            statusMessage = nil
            statusIsError = false
        case .failure(_, let msg):
            statusMessage = msg
            statusIsError = true
        }
    }

    private func performLogout() {
        guard !busy else { return }
        busy = true
        Task {
            _ = await networkBridge.logout()
            busy = false
            dismiss()
        }
    }

    private func performUnbind(_ dev: AccountDevice) {
        busy = true
        Task {
            let res = await networkBridge.unbindDevice(deviceId: dev.id)
            busy = false
            switch res {
            case .success:
                statusMessage = nil
                statusIsError = false
            case .failure(_, let msg):
                statusMessage = msg
                statusIsError = true
            }
        }
    }
}
