import SwiftUI

/// 半折悬停态下半屏控制台容器：顶部切换「精准触控板 / 5 行桌面键盘」并提供常用会话快捷操作。
struct TabletopConsolePane: View {
    @Environment(\.colorScheme) private var colorScheme
    @ObservedObject var controller: RemoteSessionController
    var naturalScroll: Bool = true
    @State private var activeTab: TabletopConsoleTab = .trackpad

    private var palette: WwmmPalette { .resolve(colorScheme) }

    var body: some View {
        VStack(spacing: 10) {
            HStack(spacing: 10) {
                Picker("控制台模式", selection: $activeTab) {
                    ForEach(TabletopConsoleTab.allCases) { tab in
                        Text(tab.rawValue).tag(tab)
                    }
                }
                .pickerStyle(.segmented)

                GlassEffectContainer(spacing: 6) {
                    HStack(spacing: 6) {
                        Button {
                            controller.setAudioEnabled(!controller.uiState.stats.audioEnabled)
                        } label: {
                            Image(systemName: controller.uiState.stats.audioEnabled ? "speaker.wave.2.fill" : "speaker.slash")
                                .font(.system(size: 14))
                                .foregroundStyle(controller.uiState.stats.audioEnabled ? palette.accent : palette.secondary)
                                .frame(width: 36, height: 36)
                                .glassEffect(.regular.interactive(), in: .circle)
                        }
                        .disabled(!controller.uiState.audioSupported)
                        .opacity(controller.uiState.audioSupported ? 1.0 : 0.45)
                        .accessibilityLabel(controller.uiState.stats.audioEnabled ? "关闭系统声音" : "开启系统声音")

                        Button {
                            controller.lockRemoteScreen()
                        } label: {
                            Image(systemName: "lock.display")
                                .font(.system(size: 14))
                                .foregroundStyle(palette.secondary)
                                .frame(width: 36, height: 36)
                                .glassEffect(.regular.interactive(), in: .circle)
                        }
                        .accessibilityLabel("锁定远端屏幕")

                        Button {
                            controller.disconnect()
                        } label: {
                            Image(systemName: "xmark")
                                .font(.system(size: 13, weight: .bold))
                                .foregroundStyle(.white)
                                .frame(width: 36, height: 36)
                                .glassEffect(.regular.tint(palette.dangerSolid).interactive(), in: .circle)
                        }
                        .accessibilityLabel("断开连接")
                    }
                }
            }
            .padding(.horizontal, 12)
            .padding(.top, 10)

            Group {
                if activeTab == .trackpad {
                    TabletopTrackpadConsole(controller: controller, naturalScroll: naturalScroll)
                } else {
                    FullDesktopKeyboardPanel(controller: controller)
                }
            }
            .frame(maxWidth: .infinity, maxHeight: .infinity)
        }
        .background(palette.window)
    }
}
