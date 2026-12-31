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
    @State private var activeTask: Task<Void, Never>?
    @State private var cooldownTask: Task<Void, Never>?

    private var palette: WwmmPalette { .resolve(colorScheme) }

    var body: some View {
        NavigationStack {
            ScrollView {
                VStack(spacing: 18) {
                    VStack(spacing: 6) {
                        Image(systemName: "desktopcomputer")
                            .font(.system(size: 38))
                            .foregroundStyle(palette.accent)
                        Text("WWMM Remote 账号")
                            .font(.system(size: 20, weight: .bold))
                            .foregroundStyle(palette.text)
                        Text("登录后可跨网络访问你的 macOS / Windows 电脑")
                            .font(.system(size: 13))
                            .foregroundStyle(palette.secondary)
                    }
                    .padding(.top, 8)

                    Picker("操作", selection: $mode) {
                        ForEach(Mode.allCases) { m in
                            Text(m.rawValue).tag(m)
                        }
                    }
                    .pickerStyle(.segmented)
                    .disabled(busy)

                    WwmmCard(palette: palette) {
                        VStack(spacing: 12) {
                            TextField("邮箱地址", text: $email)
                                .textContentType(.emailAddress)
                                .textInputAutocapitalization(.never)
                                .keyboardType(.emailAddress)
                                .autocorrectionDisabled()
                                .textFieldStyle(.roundedBorder)
                                .disabled(busy)

                            if mode == .register {
                                TextField("昵称（可选）", text: $nickname)
                                    .textContentType(.nickname)
                                    .textFieldStyle(.roundedBorder)
                                    .disabled(busy)
                            }

                            if mode == .register || mode == .reset {
                                HStack(spacing: 8) {
                                    TextField("邮箱验证码", text: $code)
                                        .textContentType(.oneTimeCode)
                                        .keyboardType(.numberPad)
                                        .textFieldStyle(.roundedBorder)
                                        .disabled(busy)
                                    Button(cooldown > 0 ? "\(cooldown)s" : "发送验证码") {
                                        sendCode()
                                    }
                                    .buttonStyle(WwmmButtonStyle(kind: .secondary, palette: palette, compact: true))
                                    .disabled(cooldown > 0 || busy || email.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
                                }
                            }

                            SecureField(mode == .reset ? "新密码" : "密码", text: $password)
                                .textContentType(mode == .login ? .password : .newPassword)
                                .textFieldStyle(.roundedBorder)
                                .disabled(busy)
                                .onSubmit { if !busy { submit() } }

                            if let err = errorMessage {
                                Text(err)
                                    .font(.system(size: 13))
                                    .foregroundStyle(palette.danger)
                                    .frame(maxWidth: .infinity, alignment: .leading)
                            }
                            if let info = infoMessage {
                                Text(info)
                                    .font(.system(size: 13))
                                    .foregroundStyle(palette.online)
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
                        onDone()
                    }
                    .buttonStyle(WwmmButtonStyle(kind: .ghost, palette: palette))
                    .disabled(busy)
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
            .onChange(of: mode) { _, _ in
                errorMessage = nil
                infoMessage = nil
                code = ""
            }
            .onDisappear {
                activeTask?.cancel()
                activeTask = nil
                cooldownTask?.cancel()
                cooldownTask = nil
            }
        }
    }

    private func sendCode() {
        let trimmedEmail = email.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmedEmail.isEmpty else { return }
        busy = true
        errorMessage = nil
        infoMessage = nil
        // 严格对齐后端/Android/桌面端验证码用途标识："reset_password"。
        let purpose = mode == .register ? "register" : "reset_password"
        activeTask?.cancel()
        activeTask = Task {
            let res = await networkBridge.sendEmailCode(email: trimmedEmail, purpose: purpose)
            guard !Task.isCancelled else { return }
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
        cooldownTask?.cancel()
        cooldown = 60
        cooldownTask = Task {
            while !Task.isCancelled && cooldown > 0 {
                try? await Task.sleep(nanoseconds: 1_000_000_000)
                guard !Task.isCancelled else { return }
                cooldown -= 1
            }
        }
    }

    private func submit() {
        let trimmedEmail = email.trimmingCharacters(in: .whitespacesAndNewlines)
        let trimmedCode = code.trimmingCharacters(in: .whitespacesAndNewlines)
        let trimmedNickname = nickname.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmedEmail.isEmpty, !password.isEmpty else {
            errorMessage = "请填写邮箱和密码"
            return
        }
        if (mode == .register || mode == .reset) && trimmedCode.isEmpty {
            errorMessage = "请填写邮箱验证码"
            return
        }
        busy = true
        errorMessage = nil
        infoMessage = nil
        let deviceName = identityStore.localDeviceName()
        let currentMode = mode
        activeTask?.cancel()
        activeTask = Task {
            switch currentMode {
            case .login:
                let res = await networkBridge.login(email: trimmedEmail, password: password, deviceName: deviceName)
                guard !Task.isCancelled else { return }
                busy = false
                switch res {
                case .success:
                    onDone()
                case .failure(_, let msg):
                    errorMessage = msg
                }
            case .register:
                let res = await networkBridge.register(
                    email: trimmedEmail,
                    password: password,
                    code: trimmedCode,
                    nickname: trimmedNickname,
                    deviceName: deviceName
                )
                guard !Task.isCancelled else { return }
                busy = false
                switch res {
                case .success:
                    onDone()
                case .failure(_, let msg):
                    errorMessage = msg
                }
            case .reset:
                let res = await networkBridge.resetPassword(
                    email: trimmedEmail,
                    code: trimmedCode,
                    newPassword: password
                )
                guard !Task.isCancelled else { return }
                busy = false
                switch res {
                case .success:
                    mode = .login
                    infoMessage = "密码已重置，请使用新密码登录。"
                case .failure(_, let msg):
                    errorMessage = msg
                }
            }
        }
    }
}
