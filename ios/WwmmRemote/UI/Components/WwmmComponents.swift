import SwiftUI

/// 统一内容卡片容器（遵循 Apple HIG：主内容卡片保持不透明高对比，避免多层玻璃叠加）。
struct WwmmCard<Content: View>: View {
    let palette: WwmmPalette
    var borderColor: Color?
    @ViewBuilder let content: () -> Content

    var body: some View {
        content()
            .padding(14)
            .frame(maxWidth: .infinity, alignment: .leading)
            .background(palette.surface)
            .overlay(
                RoundedRectangle(cornerRadius: 18, style: .continuous)
                    .stroke(borderColor ?? palette.border, lineWidth: 1)
            )
            .clipShape(RoundedRectangle(cornerRadius: 18, style: .continuous))
    }
}

/// 柔光环境背景层：为顶栏/底栏/悬浮按钮的 iOS 26 液态玻璃折射提供细腻色彩层次。
struct WwmmAmbientBackdrop: View {
    @Environment(\.colorScheme) private var colorScheme
    let palette: WwmmPalette

    var body: some View {
        ZStack {
            palette.window
            GeometryReader { geo in
                let isDark = (colorScheme == .dark)
                Circle()
                    .fill(
                        RadialGradient(
                            colors: [
                                palette.primary.opacity(isDark ? 0.24 : 0.14),
                                .clear
                            ],
                            center: .center,
                            startRadius: 10,
                            endRadius: max(geo.size.width, geo.size.height) * 0.55
                        )
                    )
                    .frame(width: geo.size.width * 1.1, height: geo.size.width * 1.1)
                    .position(x: geo.size.width * 0.85, y: geo.size.height * 0.08)

                Circle()
                    .fill(
                        RadialGradient(
                            colors: [
                                palette.online.opacity(isDark ? 0.14 : 0.10),
                                .clear
                            ],
                            center: .center,
                            startRadius: 10,
                            endRadius: max(geo.size.width, geo.size.height) * 0.5
                        )
                    )
                    .frame(width: geo.size.width * 0.95, height: geo.size.width * 0.95)
                    .position(x: geo.size.width * 0.12, y: geo.size.height * 0.92)
            }
        }
        .ignoresSafeArea()
        .allowsHitTesting(false)
    }
}

/// 平台与状态徽标。
struct WwmmBadge: View {
    let text: String
    let background: Color
    let foreground: Color

    var body: some View {
        Text(text)
            .font(.system(size: 11, weight: .semibold))
            .foregroundColor(foreground)
            .padding(.horizontal, 7)
            .padding(.vertical, 3)
            .background(background)
            .clipShape(Capsule())
    }
}

/// 设备平台图标（区分 macOS / Windows / Android / iOS）。
struct PlatformIcon: View {
    let os: Int
    let color: Color

    var body: some View {
        Image(systemName: symbolName)
            .font(.system(size: 18, weight: .medium))
            .foregroundColor(color)
            .frame(width: 36, height: 36)
            .background(color.opacity(0.12))
            .clipShape(RoundedRectangle(cornerRadius: 10, style: .continuous))
    }

    private var symbolName: String {
        switch os {
        case DesktopOs.macOS: return "desktopcomputer"
        case DesktopOs.windows: return "pc"
        case DesktopOs.android: return "smartphone"
        case DesktopOs.ios: return "iphone"
        default: return "display"
        }
    }
}

/// 仅主控端与 iOS 专属蓝色徽标组合。
struct AccountDeviceBadges: View {
    let os: Int
    let palette: WwmmPalette

    var body: some View {
        HStack(spacing: 6) {
            if os == DesktopOs.ios {
                WwmmBadge(text: "iOS", background: palette.iosBadgeBg, foreground: palette.iosBadgeFg)
                WwmmBadge(text: "仅主控", background: palette.button, foreground: palette.muted)
            } else if os == DesktopOs.android {
                WwmmBadge(text: "Android", background: palette.button, foreground: palette.secondary)
                WwmmBadge(text: "仅主控", background: palette.button, foreground: palette.muted)
            } else if os == DesktopOs.macOS {
                WwmmBadge(text: "macOS", background: palette.button, foreground: palette.secondary)
            } else if os == DesktopOs.windows {
                WwmmBadge(text: "Windows", background: palette.button, foreground: palette.secondary)
            }
        }
    }
}

/// 在线状态圆点。
struct StatusDot: View {
    let online: Bool
    let palette: WwmmPalette

    var body: some View {
        Circle()
            .fill(online ? palette.online : palette.muted.opacity(0.5))
            .frame(width: 8, height: 8)
    }
}
