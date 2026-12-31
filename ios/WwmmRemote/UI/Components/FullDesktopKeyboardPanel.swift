import SwiftUI

/// 半折悬停态全尺寸 5 行桌面键盘黏滞修饰键状态（可独立单元测试）。
struct StickyModifierState: Equatable {
    private(set) var ctrl = false
    private(set) var alt = false
    private(set) var shift = false
    private(set) var gui = false

    /// 当前激活修饰键对应的 8 位 HidKeys 位图。
    var activeMask: Int {
        var mask = 0
        if ctrl { mask |= HidKeys.modLeftCtrl }
        if shift { mask |= HidKeys.modLeftShift }
        if alt { mask |= HidKeys.modLeftAlt }
        if gui { mask |= HidKeys.modLeftGui }
        return mask
    }

    /// 切换某个修饰键的黏滞激活状态。
    mutating func toggle(_ modifierBit: Int) {
        switch modifierBit {
        case HidKeys.modLeftCtrl: ctrl.toggle()
        case HidKeys.modLeftShift: shift.toggle()
        case HidKeys.modLeftAlt: alt.toggle()
        case HidKeys.modLeftGui: gui.toggle()
        default: break
        }
    }

    func isActive(_ modifierBit: Int) -> Bool {
        switch modifierBit {
        case HidKeys.modLeftCtrl: return ctrl
        case HidKeys.modLeftShift: return shift
        case HidKeys.modLeftAlt: return alt
        case HidKeys.modLeftGui: return gui
        default: return false
        }
    }

    /// 普通键发送完毕后消耗并清空已激活的黏滞修饰键。
    mutating func consumeAfterKey() -> Int {
        let mask = activeMask
        ctrl = false
        alt = false
        shift = false
        gui = false
        return mask
    }
}

/// 单个桌面键盘键帽定义。
struct DesktopKeyCap: Identifiable, Equatable {
    let id: String
    let label: String
    let usage: Int
    let letter: Character?
    let widthWeight: CGFloat
    let modifierBit: Int?

    init(
        _ label: String,
        usage: Int,
        letter: Character? = nil,
        weight: CGFloat = 1.0,
        modifierBit: Int? = nil
    ) {
        self.id = "\(usage)-\(label)"
        self.label = label
        self.usage = usage
        self.letter = letter
        self.widthWeight = weight
        self.modifierBit = modifierBit
    }
}

/// 全尺寸 5 行桌面键盘布局（严格对应 Penpot `iPhone Duo · 10`）。
enum FullDesktopKeyboardLayout {
    static let rows: [[DesktopKeyCap]] = [
        // 第 1 行：Esc + `~ + 数字行 + 退格
        [
            DesktopKeyCap("Esc", usage: HidKeys.keyEsc, weight: 1.15),
            DesktopKeyCap("`", usage: HidKeys.keyGrave, weight: 0.9),
            DesktopKeyCap("1", usage: HidKeys.key1),
            DesktopKeyCap("2", usage: HidKeys.key2),
            DesktopKeyCap("3", usage: HidKeys.key3),
            DesktopKeyCap("4", usage: HidKeys.key4),
            DesktopKeyCap("5", usage: HidKeys.key5),
            DesktopKeyCap("6", usage: HidKeys.key6),
            DesktopKeyCap("7", usage: HidKeys.key7),
            DesktopKeyCap("8", usage: HidKeys.key8),
            DesktopKeyCap("9", usage: HidKeys.key9),
            DesktopKeyCap("0", usage: HidKeys.key0),
            DesktopKeyCap("-", usage: HidKeys.keyMinus),
            DesktopKeyCap("=", usage: HidKeys.keyEqual),
            DesktopKeyCap("⌫", usage: HidKeys.keyBackspace, weight: 1.45)
        ],
        // 第 2 行：Tab + Q..P + 符号
        [
            DesktopKeyCap("Tab", usage: HidKeys.keyTab, weight: 1.35),
            DesktopKeyCap("Q", usage: HidKeys.keyQ, letter: "Q"),
            DesktopKeyCap("W", usage: HidKeys.keyW, letter: "W"),
            DesktopKeyCap("E", usage: HidKeys.keyE, letter: "E"),
            DesktopKeyCap("R", usage: HidKeys.keyR, letter: "R"),
            DesktopKeyCap("T", usage: HidKeys.keyT, letter: "T"),
            DesktopKeyCap("Y", usage: HidKeys.keyY, letter: "Y"),
            DesktopKeyCap("U", usage: HidKeys.keyU, letter: "U"),
            DesktopKeyCap("I", usage: HidKeys.keyI, letter: "I"),
            DesktopKeyCap("O", usage: HidKeys.keyO, letter: "O"),
            DesktopKeyCap("P", usage: HidKeys.keyP, letter: "P"),
            DesktopKeyCap("[", usage: HidKeys.keyLeftBracket),
            DesktopKeyCap("]", usage: HidKeys.keyRightBracket),
            DesktopKeyCap("\\", usage: HidKeys.keyBackslash, weight: 1.15)
        ],
        // 第 3 行：Caps + A..L + 分号/引号 + Enter
        [
            DesktopKeyCap("Caps", usage: HidKeys.keyCapsLock, weight: 1.55),
            DesktopKeyCap("A", usage: HidKeys.keyA, letter: "A"),
            DesktopKeyCap("S", usage: HidKeys.keyS, letter: "S"),
            DesktopKeyCap("D", usage: HidKeys.keyD, letter: "D"),
            DesktopKeyCap("F", usage: HidKeys.keyF, letter: "F"),
            DesktopKeyCap("G", usage: HidKeys.keyG, letter: "G"),
            DesktopKeyCap("H", usage: HidKeys.keyH, letter: "H"),
            DesktopKeyCap("J", usage: HidKeys.keyJ, letter: "J"),
            DesktopKeyCap("K", usage: HidKeys.keyK, letter: "K"),
            DesktopKeyCap("L", usage: HidKeys.keyL, letter: "L"),
            DesktopKeyCap(";", usage: HidKeys.keySemicolon),
            DesktopKeyCap("'", usage: HidKeys.keyApostrophe),
            DesktopKeyCap("Enter", usage: HidKeys.keyEnter, weight: 1.85)
        ],
        // 第 4 行：Shift + Z..M + 标点 + ↑
        [
            DesktopKeyCap("Shift", usage: HidKeys.usageLeftShift, weight: 1.85, modifierBit: HidKeys.modLeftShift),
            DesktopKeyCap("Z", usage: HidKeys.keyZ, letter: "Z"),
            DesktopKeyCap("X", usage: HidKeys.keyX, letter: "X"),
            DesktopKeyCap("C", usage: HidKeys.keyC, letter: "C"),
            DesktopKeyCap("V", usage: HidKeys.keyV, letter: "V"),
            DesktopKeyCap("B", usage: HidKeys.keyB, letter: "B"),
            DesktopKeyCap("N", usage: HidKeys.keyN, letter: "N"),
            DesktopKeyCap("M", usage: HidKeys.keyM, letter: "M"),
            DesktopKeyCap(",", usage: HidKeys.keyComma),
            DesktopKeyCap(".", usage: HidKeys.keyPeriod),
            DesktopKeyCap("/", usage: HidKeys.keySlash),
            DesktopKeyCap("↑", usage: HidKeys.keyUp, weight: 1.35)
        ],
        // 第 5 行：Ctrl / Opt / Cmd / Space / 方向键
        [
            DesktopKeyCap("Ctrl", usage: HidKeys.usageLeftCtrl, weight: 1.3, modifierBit: HidKeys.modLeftCtrl),
            DesktopKeyCap("Opt", usage: HidKeys.usageLeftAlt, weight: 1.25, modifierBit: HidKeys.modLeftAlt),
            DesktopKeyCap("Cmd", usage: HidKeys.usageLeftGui, weight: 1.3, modifierBit: HidKeys.modLeftGui),
            DesktopKeyCap("Space", usage: HidKeys.keySpace, weight: 5.2),
            DesktopKeyCap("←", usage: HidKeys.keyLeft, weight: 1.15),
            DesktopKeyCap("↓", usage: HidKeys.keyDown, weight: 1.15),
            DesktopKeyCap("→", usage: HidKeys.keyRight, weight: 1.15)
        ]
    ]
}

/// 渲染全尺寸 5 行桌面键盘（支持黏滞修饰键高亮与自动组合释放）。
struct FullDesktopKeyboardPanel: View {
    @Environment(\.colorScheme) private var colorScheme
    @ObservedObject var controller: RemoteSessionController
    @State private var modifiers = StickyModifierState()

    private var palette: WwmmPalette { .resolve(colorScheme) }

    var body: some View {
        VStack(spacing: 6) {
            ForEach(Array(FullDesktopKeyboardLayout.rows.enumerated()), id: \.offset) { _, row in
                GeometryReader { geo in
                    let spacing: CGFloat = 4
                    let totalWeight = row.reduce(CGFloat(0)) { $0 + $1.widthWeight }
                    let usableWidth = max(0, geo.size.width - spacing * CGFloat(max(0, row.count - 1)))
                    HStack(spacing: spacing) {
                        ForEach(row) { cap in
                            let keyWidth = usableWidth * (cap.widthWeight / max(1, totalWeight))
                            keyButton(cap)
                                .frame(width: keyWidth, height: geo.size.height)
                        }
                    }
                }
            }
        }
        .padding(.horizontal, 10)
        .padding(.bottom, 12)
    }

    private func displayLabel(for cap: DesktopKeyCap) -> String {
        let isMac = controller.uiState.peerOs != DesktopOs.windows
        if cap.modifierBit == HidKeys.modLeftAlt { return isMac ? "Opt" : "Alt" }
        if cap.modifierBit == HidKeys.modLeftGui { return isMac ? "Cmd" : "Win" }
        return cap.label
    }

    private func keyButton(_ cap: DesktopKeyCap) -> some View {
        let isCaps = cap.usage == HidKeys.keyCapsLock
        let capsActive = isCaps && (controller.uiState.remoteCapsLock == true)
        let active = (cap.modifierBit.map { modifiers.isActive($0) } ?? false) || capsActive
        return Button {
            handleTap(cap)
        } label: {
            Text(displayLabel(for: cap))
                .font(.system(size: cap.label.count > 2 ? 12 : 14, weight: .semibold))
                .foregroundStyle(active ? .white : palette.text)
                .lineLimit(1)
                .minimumScaleFactor(0.75)
                .frame(maxWidth: .infinity, maxHeight: .infinity)
                .modifier(KeyCapSurfaceModifier(active: active, isModifier: cap.modifierBit != nil || isCaps, palette: palette))
        }
    }

    private func handleTap(_ cap: DesktopKeyCap) {
        if let bit = cap.modifierBit {
            modifiers.toggle(bit)
            return
        }
        let mods = modifiers.consumeAfterKey()
        var held = 0
        var pressedBits: [Int] = []
        for bit in 0..<8 {
            let mask = 1 << bit
            if (mods & mask) != 0 {
                held |= mask
                controller.sendKey(down: true, usage: 224 + bit, mods: held, macKeyboard: false)
                pressedBits.append(bit)
            }
        }
        controller.sendKey(down: true, usage: cap.usage, letter: cap.letter, mods: mods, macKeyboard: false)
        controller.sendKey(down: false, usage: cap.usage, letter: cap.letter, mods: mods, macKeyboard: false)
        for bit in pressedBits.reversed() {
            held &= ~(1 << bit)
            controller.sendKey(down: false, usage: 224 + bit, mods: held, macKeyboard: false)
        }
    }
}

/// 键盘键帽表面样式：普通键保持高对比不透明，激活态使用深浅高对比主色 palette.primary 液态玻璃。
private struct KeyCapSurfaceModifier: ViewModifier {
    let active: Bool
    let isModifier: Bool
    let palette: WwmmPalette

    func body(content: Content) -> some View {
        let shape = RoundedRectangle(cornerRadius: 8, style: .continuous)
        if active {
            content.glassEffect(.regular.tint(palette.primary).interactive(), in: shape)
        } else {
            content
                .background(isModifier ? palette.button : palette.surface)
                .clipShape(shape)
                .overlay(shape.strokeBorder(palette.border, lineWidth: 1))
        }
    }
}
