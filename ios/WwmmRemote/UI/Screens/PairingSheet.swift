import SwiftUI
import UIKit

enum PairingSheetMode: Identifiable, Hashable {
    case discover(preselectedId: String? = nil)
    case byAddress

    static let discover = PairingSheetMode.discover(preselectedId: nil)

    var id: String {
        switch self {
        case .discover(let pre): return "discover-\(pre ?? "")"
        case .byAddress: return "byAddress"
        }
    }

    var isDiscover: Bool {
        if case .discover = self { return true }
        return false
    }
}

/// 局域网配对弹窗：支持 Bonjour 发现列表配对（含预选与权限提示）与按 IP/端口配对。
struct PairingSheet: View {
    private enum Tab: Hashable {
        case discover
        case byAddress
    }

    @Environment(\.colorScheme) private var colorScheme
    @Environment(\.dismiss) private var dismiss
    @ObservedObject var lanDiscovery: LanDiscovery
    let lanPairing: LanPairing

    @State private var tab: Tab
    @State private var selectedDeviceId: String?
    @State private var host = ""
    @State private var port = "47989"
    @State private var code = ""
    @State private var busy = false
    @State private var feedback: String?
    @State private var succeeded = false
    @State private var pairTask: Task<Void, Never>?

    init(lanDiscovery: LanDiscovery, lanPairing: LanPairing, initialMode: PairingSheetMode) {
        self.lanDiscovery = lanDiscovery
        self.lanPairing = lanPairing
        switch initialMode {
        case .discover(let preId):
            self._tab = State(initialValue: .discover)
            self._selectedDeviceId = State(initialValue: preId)
        case .byAddress:
            self._tab = State(initialValue: .byAddress)
            self._selectedDeviceId = State(initialValue: nil)
        }
    }

    private var palette: WwmmPalette { .resolve(colorScheme) }

    private var selectedDevice: LanDevice? {
        guard let id = selectedDeviceId else { return nil }
        return lanDiscovery.devices.first { $0.id == id }
    }

    var body: some View {
        NavigationStack {
            ScrollView {
                VStack(spacing: 16) {
                    Picker("配对方式", selection: $tab) {
                        Text("局域网发现").tag(Tab.discover)
                        Text("按地址配对").tag(Tab.byAddress)
                    }
                    .pickerStyle(.segmented)
                    .disabled(busy)

                    if tab == .discover {
                        discoverSection
                    } else {
                        addressSection
                    }

                    codeInputSection

                    if let fb = feedback {
                        Text(fb)
                            .font(.system(size: 13))
                            .foregroundStyle(succeeded ? palette.online : palette.danger)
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
                        .disabled(busy)
                }
            }
            .interactiveDismissDisabled(busy)
            .onDisappear {
                pairTask?.cancel()
                pairTask = nil
            }
        }
    }

    private var discoverSection: some View {
        WwmmCard(palette: palette) {
            if let status = lanDiscovery.statusMessage, !status.isEmpty {
                VStack(spacing: 10) {
                    Image(systemName: "network.slash")
                        .font(.system(size: 24))
                        .foregroundStyle(palette.danger)
                    Text(status)
                        .font(.system(size: 13))
                        .foregroundStyle(palette.secondary)
                        .multilineTextAlignment(.center)
                    Button("前往系统设置") {
                        if let url = URL(string: UIApplication.openSettingsURLString) {
                            UIApplication.shared.open(url)
                        }
                    }
                    .buttonStyle(WwmmButtonStyle(kind: .secondary, palette: palette, compact: true))
                }
                .frame(maxWidth: .infinity)
                .padding(.vertical, 10)
            } else if lanDiscovery.devices.isEmpty {
                VStack(spacing: 8) {
                    ProgressView()
                    Text("正在扫描局域网内的 WWMM Remote 电脑…")
                        .font(.system(size: 13))
                        .foregroundStyle(palette.secondary)
                }
                .frame(maxWidth: .infinity)
                .padding(.vertical, 12)
            } else {
                VStack(spacing: 8) {
                    ForEach(lanDiscovery.devices) { device in
                        Button {
                            selectedDeviceId = device.id
                        } label: {
                            HStack(spacing: 10) {
                                PlatformIcon(os: DesktopOs.fromName(device.os), color: palette.accent)
                                VStack(alignment: .leading, spacing: 2) {
                                    Text(device.name)
                                        .font(.system(size: 15, weight: .semibold))
                                        .foregroundStyle(palette.text)
                                    Text("\(device.os) · 局域网")
                                        .font(.system(size: 12))
                                        .foregroundStyle(palette.secondary)
                                }
                                Spacer()
                                if selectedDeviceId == device.id {
                                    Image(systemName: "checkmark.circle.fill")
                                        .foregroundStyle(palette.accent)
                                }
                            }
                            .padding(8)
                            .background(selectedDeviceId == device.id ? palette.selected : .clear)
                            .clipShape(RoundedRectangle(cornerRadius: 10, style: .continuous))
                        }
                        .disabled(busy)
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
                    .disabled(busy)
                TextField("端口", text: $port)
                    .keyboardType(.numberPad)
                    .textFieldStyle(.roundedBorder)
                    .disabled(busy)
            }
        }
    }

    private var codeInputSection: some View {
        WwmmCard(palette: palette) {
            VStack(alignment: .leading, spacing: 6) {
                Text("8 位数字配对码")
                    .font(.system(size: 13, weight: .medium))
                    .foregroundStyle(palette.secondary)
                TextField("请输入电脑上显示的 8 位配对码", text: $code)
                    .font(.system(size: 18, weight: .semibold, design: .monospaced))
                    .keyboardType(.numberPad)
                    .textFieldStyle(.roundedBorder)
                    .disabled(busy)
            }
        }
    }

    private var canSubmit: Bool {
        guard ProtocolConstants.isValidPairCode(code.trimmingCharacters(in: .whitespacesAndNewlines)) else { return false }
        if tab == .discover { return selectedDevice != nil }
        let cleanHost = LanPairing.stripIpv6Brackets(host)
        let parsedPort = Int(port.trimmingCharacters(in: .whitespacesAndNewlines)) ?? 0
        return isValidNumericIp(cleanHost) && (1...65535).contains(parsedPort)
    }

    private func performPair() {
        let trimmedCode = code.trimmingCharacters(in: .whitespacesAndNewlines)
        let cleanHost = LanPairing.stripIpv6Brackets(host)
        let parsedPort = Int(port.trimmingCharacters(in: .whitespacesAndNewlines)) ?? 0
        busy = true
        feedback = nil
        succeeded = false
        pairTask?.cancel()
        pairTask = Task {
            let result: PairingResult
            if tab == .discover, let target = selectedDevice {
                result = await lanPairing.pair(device: target, code: trimmedCode)
            } else {
                result = await lanPairing.pairByAddress(
                    host: cleanHost,
                    port: parsedPort,
                    code: trimmedCode
                )
            }
            guard !Task.isCancelled else { return }
            busy = false
            succeeded = result.success
            feedback = result.message
            if result.success {
                try? await Task.sleep(nanoseconds: 600_000_000)
                guard !Task.isCancelled else { return }
                dismiss()
            }
        }
    }
}
