import SwiftUI

/// 登录 / 注册 / 重置密码页（对应 Penpot `iOS · 05`）：含“暂不登录，仅使用局域网”跳过入口。
struct AuthView: View {
    enum Mode: String, CaseIterable, Identifiable {
        case login = "登录"
        case register = "注册"
        case reset = "重置密码"
        var id: String { rawValue }
    }

    @Environment(\.colorScheme) private var colorScheme
    @Environment(\.dismiss) private var dismiss
    @ObservedObject var identityStore: DeviceIdentityStore
    @ObservedObject var networkBridge: NetworkBridge
    let onDone: () -> Void

    @State private var mode: Mode = .login
    @State private var email = ""
    @State private var password = ""
    @State private var code = ""
    @State private var nickname = ""
    @State private var errorMessage: String?
    @State private var infoMessage: String?
    @State private var busy = false
    @State private var cooldown = 0
    @State private var timer: Timer?

    private var palette: WwmmPalette { .resolve(colorScheme) }

    var body: some View {
        NavigationStack {
            ScrollView {
                VStack(spacing: 18) {
                    VStack(spacing: 6) {
                        Image(systemName: "desktopcomputer")
                            .font(.system(size: 38))
                            .foregroundColor(palette.accent)
                        Text("WWMM Remote 账号")
                            .font(.system(size: 20, weight: .bold))
                            .foregroundColor(palette.text)
                        Text("登录后可跨网络访问你的 macOS / Windows 电脑")
                            .font(.system(size: 13))
                            .foregroundColor(palette.secondary)
                    }
                    .padding(.top, 8)

                    Picker("操作", selection: $mode) {
                        ForEach(Mode.allCases) { m in
                            Text(m.rawValue).tag(m)
                        }
                    }
                    .pickerStyle(.segmented)

                    WwmmCard(palette: palette) {
                        VStack(spacing: 12) {
                            TextField("邮箱地址", text: $email)
                                .textInputAutocapitalization(.never)
                                .keyboardType(.emailAddress)
                                .autocorrectionDisabled()
                                .textFieldStyle(.roundedBorder)

                            if mode == .register {
                                TextField("昵称（可选）", text: $nickname)
                                    .textFieldStyle(.roundedBorder)
                            }

                            if mode == .register || mode == .reset {
                                HStack(spacing: 8) {
                                    TextField("邮箱验证码", text: $code)
                                        .keyboardType(.numberPad)
                                        .textFieldStyle(.roundedBorder)
                                    Button(cooldown > 0 ? "\(cooldown)s" : "发送验证码") {
                                        sendCode()
                                    }
                                    .buttonStyle(WwmmButtonStyle(kind: .secondary, palette: palette, compact: true))
                                    .disabled(cooldown > 0 || busy || email.trimmingCharacters(in: .whitespaces).isEmpty)
                                }
                            }

                            SecureField(mode == .reset ? "新密码" : "密码", text: $password)
                                .textFieldStyle(.roundedBorder)

                            if let err = errorMessage {
                                Text(err)
                                    .font(.system(size: 13))
                                    .foregroundColor(palette.danger)
                                    .frame(maxWidth: .infinity, alignment: .leading)
                            }
                            if let info = infoMessage {
                                Text(info)
                                    .font(.system(size: 13))
                                    .foregroundColor(palette.online)
                                    .frame(maxWidth: .infinity, alignment: .leading)
                            }

                            Button(busy ? "处理中…" : mode.rawValue) {
                                submit()
                            }
                            .buttonStyle(WwmmButtonStyle(kind: .primary, palette: palette))
                            .frame(maxWidth: .infinity)
                            .disabled(busy)
                        }
                    }

                    Button("暂不登录，仅使用局域网") {
                        dismiss()
                        onDone()
                    }
                    .buttonStyle(WwmmButtonStyle(kind: .ghost, palette: palette))
                }
                .padding(20)
            }
            .background(palette.window.ignoresSafeArea())
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .topBarTrailing) {
                    Button("关闭") { dismiss() }
                }
            }
            .onDisappear {
                timer?.invalidate()
                timer = nil
            }
        }
    }

    private func sendCode() {
        let trimmedEmail = email.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmedEmail.isEmpty else { return }
        busy = true
        errorMessage = nil
        infoMessage = nil
        let purpose = mode == .register ? "register" : "reset"
        Task {
            let res = await networkBridge.sendEmailCode(email: trimmedEmail, purpose: purpose)
            busy = false
            switch res {
            case .success:
                infoMessage = "验证码已发送，请查收邮箱。"
                startCooldown()
            case .failure(_, let msg):
                errorMessage = msg
            }
        }
    }

    private func startCooldown() {
        cooldown = 60
        timer?.invalidate()
        timer = Timer.scheduledTimer(withTimeInterval: 1, repeats: true) { t in
            if cooldown > 0 {
                cooldown -= 1
            } else {
                t.invalidate()
            }
        }
    }

    private func submit() {
        let trimmedEmail = email.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmedEmail.isEmpty, !password.isEmpty else {
            errorMessage = "请填写邮箱和密码"
            return
        }
        busy = true
        errorMessage = nil
        infoMessage = nil
        let deviceName = identityStore.localDeviceName()
        Task {
            switch mode {
            case .login:
                let res = await networkBridge.login(email: trimmedEmail, password: password, deviceName: deviceName)
                busy = false
                switch res {
                case .success:
                    dismiss()
                    onDone()
                case .failure(_, let msg):
                    errorMessage = msg
                }
            case .register:
                let res = await networkBridge.register(
                    email: trimmedEmail,
                    password: password,
                    code: code.trimmingCharacters(in: .whitespaces),
                    nickname: nickname.trimmingCharacters(in: .whitespaces),
                    deviceName: deviceName
                )
                busy = false
                switch res {
                case .success:
                    dismiss()
                    onDone()
                case .failure(_, let msg):
                    errorMessage = msg
                }
            case .reset:
                let res = await networkBridge.resetPassword(
                    email: trimmedEmail,
                    code: code.trimmingCharacters(in: .whitespaces),
                    newPassword: password
                )
                busy = false
                switch res {
                case .success:
                    infoMessage = "密码已重置，请使用新密码登录。"
                    mode = .login
                case .failure(_, let msg):
                    errorMessage = msg
                }
            }
        }
    }
}
