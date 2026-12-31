import SwiftUI

/// WWMM Remote 浅色/深色双主题语义令牌（严格对齐 src/wwmm_theme.h 与 Penpot 工程令牌）。
struct WwmmPalette {
    let window: Color
    let surface: Color
    let text: Color
    let secondary: Color
    let border: Color
    let divider: Color
    let button: Color
    let pressed: Color
    let accent: Color
    let primary: Color
    let danger: Color
    let dangerFill: Color
    let dangerSolid: Color
    let dangerSoftBorder: Color
    let muted: Color
    let selected: Color
    let selectedBorder: Color
    let iosBadgeBg: Color
    let iosBadgeFg: Color
    let online: Color
    let isDark: Bool

    static let light = WwmmPalette(
        window: Color(hex: 0xEFF3F9),
        surface: Color(hex: 0xFFFFFF),
        text: Color(hex: 0x182842),
        secondary: Color(hex: 0x4E6079),
        border: Color(hex: 0xD9E2EE),
        divider: Color(hex: 0xD5DFEC),
        button: Color(hex: 0xF8FAFE),
        pressed: Color(hex: 0xD8E3F3),
        accent: Color(hex: 0x205BCD),
        primary: Color(hex: 0x205BCD),
        danger: Color(hex: 0xA62C43),
        dangerFill: Color(hex: 0xFFE9ED),
        dangerSolid: Color(hex: 0xC34748),
        dangerSoftBorder: Color(hex: 0xF3BCC5),
        muted: Color(hex: 0x627087),
        selected: Color(hex: 0xE7F0FF),
        selectedBorder: Color(hex: 0x79A5F3),
        iosBadgeBg: Color(hex: 0xE7F0FF),
        iosBadgeFg: Color(hex: 0x205BCD),
        online: Color(hex: 0x0B8766),
        isDark: false
    )

    static let dark = WwmmPalette(
        window: Color(hex: 0x141E2F),
        surface: Color(hex: 0x202C40),
        text: Color(hex: 0xF2F6FD),
        secondary: Color(hex: 0xC9D8EF),
        border: Color(hex: 0x394960),
        divider: Color(hex: 0x304057),
        button: Color(hex: 0x27374F),
        pressed: Color(hex: 0x394F70),
        accent: Color(hex: 0x96C4FF),
        primary: Color(hex: 0x3163CA),
        danger: Color(hex: 0xFFB6C4),
        dangerFill: Color(hex: 0x4A2637),
        dangerSolid: Color(hex: 0xC34748),
        dangerSoftBorder: Color(hex: 0x783B4A),
        muted: Color(hex: 0xB3C2D8),
        selected: Color(hex: 0x223E64),
        selectedBorder: Color(hex: 0x578BD8),
        iosBadgeBg: Color(hex: 0x223E64),
        iosBadgeFg: Color(hex: 0x96C4FF),
        online: Color(hex: 0x63E0B4),
        isDark: true
    )

    static func resolve(_ scheme: ColorScheme) -> WwmmPalette {
        scheme == .dark ? .dark : .light
    }
}

extension Color {
    init(hex: UInt32, alpha: Double = 1.0) {
        self.init(
            .sRGB,
            red: Double((hex >> 16) & 0xFF) / 255.0,
            green: Double((hex >> 8) & 0xFF) / 255.0,
            blue: Double(hex & 0xFF) / 255.0,
            opacity: alpha
        )
    }
}

/// 统一 4 级按钮体系（iOS 26 原生 Liquid Glass 胶囊按钮）。
struct WwmmButtonStyle: ButtonStyle {
    enum Kind {
        case primary
        case secondary
        case ghost
        case danger
        case dangerSoft
    }

    let kind: Kind
    let palette: WwmmPalette
    var compact: Bool = false

    func makeBody(configuration: Configuration) -> some View {
        WwmmButtonBody(kind: kind, palette: palette, compact: compact, configuration: configuration)
    }

    private struct WwmmButtonBody: View {
        @Environment(\.isEnabled) private var isEnabled
        let kind: Kind
        let palette: WwmmPalette
        let compact: Bool
        let configuration: Configuration

        var body: some View {
            let base = configuration.label
                .font(.system(size: compact ? 13 : 15, weight: .semibold))
                .foregroundStyle(isEnabled ? foreground : palette.muted)
                .padding(.horizontal, compact ? 14 : 18)
                .padding(.vertical, compact ? 8 : 11)
                .contentShape(Capsule())

            Group {
                if !isEnabled {
                    base
                        .background(palette.button.opacity(0.65))
                        .overlay(Capsule().strokeBorder(palette.border.opacity(0.65), lineWidth: 1))
                        .clipShape(Capsule())
                } else {
                    switch kind {
                    case .primary:
                        base.glassEffect(.regular.tint(palette.primary).interactive(), in: .capsule)
                    case .secondary:
                        base.glassEffect(.regular.interactive(), in: .capsule)
                    case .danger:
                        base.glassEffect(.regular.tint(palette.dangerSolid).interactive(), in: .capsule)
                    case .dangerSoft:
                        base.glassEffect(.regular.tint(palette.dangerFill).interactive(), in: .capsule)
                    case .ghost:
                        base
                            .background(configuration.isPressed ? palette.pressed.opacity(0.45) : .clear)
                            .clipShape(Capsule())
                    }
                }
            }
            .opacity(isEnabled ? (configuration.isPressed ? 0.92 : 1.0) : 0.6)
        }

        private var foreground: Color {
            switch kind {
            case .primary, .danger: return .white
            case .secondary: return palette.text
            case .ghost: return palette.accent
            case .dangerSoft: return palette.danger
            }
        }
    }
}

extension View {
    /// 应用原生 iOS 26 液态玻璃胶囊材质（导航按钮、悬浮状态胶囊、快捷操作）。
    func wwmmGlassCapsule(tint: Color? = nil, clear: Bool = false, interactive: Bool = true) -> some View {
        var glass: Glass = clear ? .clear : .regular
        if let tint {
            glass = glass.tint(tint)
        }
        if interactive {
            glass = glass.interactive()
        }
        return self.glassEffect(glass, in: .capsule)
    }

    /// 应用原生 iOS 26 液态玻璃圆角容器材质（悬浮工具栏、会话状态弹层）。
    func wwmmGlassRounded(cornerRadius: CGFloat = 18, tint: Color? = nil, clear: Bool = false, interactive: Bool = false) -> some View {
        var glass: Glass = clear ? .clear : .regular
        if let tint {
            glass = glass.tint(tint)
        }
        if interactive {
            glass = glass.interactive()
        }
        return self.glassEffect(glass, in: RoundedRectangle(cornerRadius: cornerRadius, style: .continuous))
    }
}
