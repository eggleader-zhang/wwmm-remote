import SwiftUI

/// 会话连接状态、访问密码验证、占用接管与中断重试覆盖层。
struct SessionOverlayView: View {
    @Environment(\.colorScheme) private var colorScheme
    @ObservedObject var controller: RemoteSessionController
    @State private var password = ""
    @State private var remember = true

    private var palette: WwmmPalette { .resolve(colorScheme) }

    var body: some View {
        ZStack {
            if controller.uiState.phase != .idle {
                WwmmAmbientBackdrop(palette: palette)
                    .opacity(0.92)
            }
            switch controller.uiState.phase {
            case .connecting:
                statusCard(
                    title: "正在连接 \(controller.uiState.deviceName)…",
                    subtitle: "正在建立加密通道",
                    showProgress: true,
                    primaryTitle: nil,
                    primaryAction: nil
                )
            case .waitingApproval:
                statusCard(
                    title: "等待对方同意",
                    subtitle: "请在电脑端确认本次远程请求",
                    showProgress: true,
                    primaryTitle: nil,
                    primaryAction: nil
                )
            case .passwordRequired(let mode, let retry):
                passwordCard(mode: mode, retry: retry)
            case .busyConfirm(let deviceName, let holderName):
                VStack(spacing: 14) {
                    Image(systemName: "person.2.fill")
                        .font(.system(size: 32))
                        .foregroundStyle(palette.accent)
                    Text("\(deviceName) 当前正被控制")
                        .font(.system(size: 17, weight: .semibold))
                        .foregroundStyle(palette.text)
                    Text(holderName.isEmpty ? "另一台设备正在连接，是否强制接管？" : "当前持有者：\(holderName)。是否强制接管？")
                        .font(.system(size: 13))
                        .foregroundStyle(palette.secondary)
                        .multilineTextAlignment(.center)
                    GlassEffectContainer(spacing: 10) {
                        HStack(spacing: 10) {
                            Button("取消") { controller.disconnect() }
                                .buttonStyle(WwmmButtonStyle(kind: .secondary, palette: palette))
                                .frame(maxWidth: .infinity)
                            Button("强制接管") { controller.reconnect(forceTakeover: true) }
                                .buttonStyle(WwmmButtonStyle(kind: .danger, palette: palette))
                                .frame(maxWidth: .infinity)
                        }
                    }
                }
                .padding(22)
                .frame(maxWidth: 400)
                .wwmmGlassRounded(cornerRadius: 22)
                .padding(24)
            case .interrupted(let reason, let canRetry):
                statusCard(
                    title: "会话已中断",
                    subtitle: reason,
                    showProgress: false,
                    primaryTitle: canRetry ? "重试连接" : nil,
                    primaryAction: canRetry ? { controller.reconnect() } : nil
                )
            default:
                EmptyView()
            }
        }
    }

    private func statusCard(
        title: String,
        subtitle: String,
        showProgress: Bool,
        primaryTitle: String?,
        primaryAction: (() -> Void)?
    ) -> some View {
        VStack(spacing: 14) {
            if showProgress {
                ProgressView()
                    .scaleEffect(1.2)
            } else {
                Image(systemName: "wifi.exclamationmark")
                    .font(.system(size: 32))
                    .foregroundStyle(palette.danger)
            }
            Text(title)
                .font(.system(size: 17, weight: .semibold))
                .foregroundStyle(palette.text)
                .multilineTextAlignment(.center)
            Text(subtitle)
                .font(.system(size: 13))
                .foregroundStyle(palette.secondary)
                .multilineTextAlignment(.center)
            GlassEffectContainer(spacing: 10) {
                HStack(spacing: 10) {
                    Button("返回") { controller.disconnect() }
                        .buttonStyle(WwmmButtonStyle(kind: .secondary, palette: palette))
                        .frame(maxWidth: .infinity)
                    if let pTitle = primaryTitle, let pAction = primaryAction {
                        Button(pTitle, action: pAction)
                            .buttonStyle(WwmmButtonStyle(kind: .primary, palette: palette))
                            .frame(maxWidth: .infinity)
                    }
                }
            }
        }
        .padding(22)
        .frame(maxWidth: 400)
        .wwmmGlassRounded(cornerRadius: 22)
        .padding(24)
    }

    private func passwordCard(mode: String, retry: Bool) -> some View {
        VStack(alignment: .leading, spacing: 14) {
            Text(mode == AccessModes.oneTimePassword ? "输入一次性访问密码" : "输入固定访问密码")
                .font(.system(size: 17, weight: .semibold))
                .foregroundStyle(palette.text)
            if retry {
                Text("密码不正确，请重试。")
                    .font(.system(size: 13))
                    .foregroundStyle(palette.danger)
            }
            SecureField("访问密码", text: $password)
                .textFieldStyle(.roundedBorder)
                .onSubmit {
                    guard !password.isEmpty else { return }
                    controller.submitAccessPassword(password, remember: remember)
                    password = ""
                }
            if mode == AccessModes.fixedPassword {
                Toggle("记住此电脑的访问密码", isOn: $remember)
                    .font(.system(size: 13))
            }
            GlassEffectContainer(spacing: 10) {
                HStack(spacing: 10) {
                    Button("取消") { controller.disconnect() }
                        .buttonStyle(WwmmButtonStyle(kind: .secondary, palette: palette))
                        .frame(maxWidth: .infinity)
                    Button("验证并连接") {
                        controller.submitAccessPassword(password, remember: remember)
                        password = ""
                    }
                    .buttonStyle(WwmmButtonStyle(kind: .primary, palette: palette))
                    .frame(maxWidth: .infinity)
                    .disabled(password.isEmpty)
                }
            }
        }
        .padding(22)
        .frame(maxWidth: 400)
        .wwmmGlassRounded(cornerRadius: 22)
        .padding(24)
    }
}
