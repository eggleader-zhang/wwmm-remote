import SwiftUI

enum PairingSheetMode: Identifiable {
    case discover
    case byAddress

    var id: Int { self == .discover ? 0 : 1 }
}

/// 局域网配对弹窗：支持 Bonjour 发现列表配对与按 IP/端口配对。
struct PairingSheet: View {
    @Environment(\.colorScheme) private var colorScheme
    @Environment(\.dismiss) private var dismiss
    @ObservedObject var lanDiscovery: LanDiscovery
    let lanPairing: LanPairing
    @State var mode: PairingSheetMode

    @State private var selectedDevice: LanDevice?
    @State private var host = ""
    @State private var port = "47989"
    @State private var code = ""
    @State private var busy = false
    @State private var feedback: String?
    @State private var succeeded = false

    private var palette: WwmmPalette { .resolve(colorScheme) }

    var body: some View {
        NavigationStack {
            ScrollView {
                VStack(spacing: 16) {
                    Picker("配对方式", selection: $mode) {
                        Text("局域网发现").tag(PairingSheetMode.discover)
                        Text("按地址配对").tag(PairingSheetMode.byAddress)
                    }
                    .pickerStyle(.segmented)

                    if mode == .discover {
                        discoverSection
                    } else {
                        addressSection
                    }

                    codeInputSection

                    if let fb = feedback {
                        Text(fb)
                            .font(.system(size: 13))
                            .foregroundColor(succeeded ? palette.online : palette.danger)
                            .frame(maxWidth: .infinity, alignment: .leading)
                    }

                    Button(busy ? "配对中…" : "开始配对") {
                        performPair()
                    }
                    .buttonStyle(WwmmButtonStyle(kind: .primary, palette: palette))
                    .frame(maxWidth: .infinity)
                    .disabled(busy || !canSubmit)
                }
                .padding(18)
            }
            .background(palette.window.ignoresSafeArea())
            .navigationTitle("配对电脑")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .topBarTrailing) {
                    Button("关闭") { dismiss() }
                }
            }
        }
    }

    private var discoverSection: some View {
        WwmmCard(palette: palette) {
            if lanDiscovery.devices.isEmpty {
                VStack(spacing: 8) {
                    ProgressView()
                    Text("正在扫描局域网内的 WWMM Remote 电脑…")
                        .font(.system(size: 13))
                        .foregroundColor(palette.secondary)
                }
                .frame(maxWidth: .infinity)
                .padding(.vertical, 12)
            } else {
                VStack(spacing: 8) {
                    ForEach(lanDiscovery.devices) { device in
                        Button {
                            selectedDevice = device
                        } label: {
                            HStack(spacing: 10) {
                                PlatformIcon(os: DesktopOs.fromName(device.os), color: palette.accent)
                                VStack(alignment: .leading, spacing: 2) {
                                    Text(device.name)
                                        .font(.system(size: 15, weight: .semibold))
                                        .foregroundColor(palette.text)
                                    Text("\(device.os) · 局域网")
                                        .font(.system(size: 12))
                                        .foregroundColor(palette.secondary)
                                }
                                Spacer()
                                if selectedDevice?.id == device.id {
                                    Image(systemName: "checkmark.circle.fill")
                                        .foregroundColor(palette.accent)
                                }
                            }
                            .padding(8)
                            .background(selectedDevice?.id == device.id ? palette.selected : .clear)
                            .clipShape(RoundedRectangle(cornerRadius: 10, style: .continuous))
                        }
                    }
                }
            }
        }
    }

    private var addressSection: some View {
        WwmmCard(palette: palette) {
            VStack(spacing: 10) {
                TextField("设备 IPv4 / IPv6 地址", text: $host)
                    .keyboardType(.numbersAndPunctuation)
                    .textInputAutocapitalization(.never)
                    .autocorrectionDisabled()
                    .textFieldStyle(.roundedBorder)
                TextField("端口", text: $port)
                    .keyboardType(.numberPad)
                    .textFieldStyle(.roundedBorder)
            }
        }
    }

    private var codeInputSection: some View {
        WwmmCard(palette: palette) {
            VStack(alignment: .leading, spacing: 6) {
                Text("8 位数字配对码")
                    .font(.system(size: 13, weight: .medium))
                    .foregroundColor(palette.secondary)
                TextField("请输入电脑上显示的 8 位配对码", text: $code)
                    .font(.system(size: 18, weight: .semibold, design: .monospaced))
                    .keyboardType(.numberPad)
                    .textFieldStyle(.roundedBorder)
            }
        }
    }

    private var canSubmit: Bool {
        guard ProtocolConstants.isValidPairCode(code.trimmingCharacters(in: .whitespaces)) else { return false }
        if mode == .discover { return selectedDevice != nil }
        return !host.trimmingCharacters(in: .whitespaces).isEmpty && (Int(port) ?? 0) > 0
    }

    private func performPair() {
        let trimmedCode = code.trimmingCharacters(in: .whitespaces)
        busy = true
        feedback = nil
        succeeded = false
        Task {
            let result: PairingResult
            if mode == .discover, let target = selectedDevice {
                result = await lanPairing.pair(device: target, code: trimmedCode)
            } else {
                result = await lanPairing.pairByAddress(
                    host: host.trimmingCharacters(in: .whitespaces),
                    port: Int(port) ?? 0,
                    code: trimmedCode
                )
            }
            busy = false
            succeeded = result.success
            feedback = result.message
            if result.success {
                try? await Task.sleep(nanoseconds: 600_000_000)
                dismiss()
            }
        }
    }
}
