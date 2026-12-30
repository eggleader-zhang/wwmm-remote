import Foundation

/// 桌面输入事件编码器：与桌面端 src/desktop_input.cpp 及 Android InputEncoder.kt 逐字节对齐。
enum InputEncoder {
    static let prefix: UInt8 = 0x49 // 'I'

    static let kindKeyDown: UInt8 = 0
    static let kindKeyUp: UInt8 = 1
    static let kindText: UInt8 = 2
    static let kindMove: UInt8 = 3
    static let kindButtonDown: UInt8 = 4
    static let kindButtonUp: UInt8 = 5
    static let kindWheel: UInt8 = 6
    static let kindReset: UInt8 = 7
    static let kindSwitchApp: UInt8 = 8

    static let macKeyboardFlag: UInt8 = 0x80
    static let textChunkMaxBytes = 200
    static let maxFrameBytes = 255

    /// 鼠标移动事件（14 字节）。
    static func packMove(fence: UInt32, sequence: UInt32, x: Int, y: Int) -> Data {
        let cx = UInt16(max(0, min(0xFFFF, x)))
        let cy = UInt16(max(0, min(0xFFFF, y)))
        var out = Data([prefix, kindMove])
        out.append(u32BE(fence))
        out.append(u32BE(sequence))
        out.append(Data.u16BE(cx))
        out.append(Data.u16BE(cy))
        return out
    }

    /// 鼠标按键事件（12 字节）；button 为 1..5。
    static func packButton(down: Bool, sequence: UInt32, x: Int, y: Int, mods: Int = 0, button: Int = 1) -> Data {
        let cx = UInt16(max(0, min(0xFFFF, x)))
        let cy = UInt16(max(0, min(0xFFFF, y)))
        let btn = UInt8(max(1, min(5, button)))
        var out = Data([prefix, down ? kindButtonDown : kindButtonUp])
        out.append(u32BE(sequence))
        out.append(Data.u16BE(cx))
        out.append(Data.u16BE(cy))
        out.append(UInt8(mods & 0xFF))
        out.append(btn)
        return out
    }

    /// 滚轮事件（16 字节）。
    static func packWheel(
        sequence: UInt32,
        x: Int,
        y: Int,
        mods: Int = 0,
        pixels: Bool = false,
        dx: Int,
        dy: Int
    ) -> Data {
        let cx = UInt16(max(0, min(0xFFFF, x)))
        let cy = UInt16(max(0, min(0xFFFF, y)))
        let cdx = Int16(max(Int(Int16.min), min(Int(Int16.max), dx)))
        let cdy = Int16(max(Int(Int16.min), min(Int(Int16.max), dy)))
        var out = Data([prefix, kindWheel])
        out.append(u32BE(sequence))
        out.append(Data.u16BE(cx))
        out.append(Data.u16BE(cy))
        out.append(UInt8(mods & 0xFF))
        out.append(pixels ? 1 : 0)
        out.append(Data.u16BE(UInt16(bitPattern: cdx)))
        out.append(Data.u16BE(UInt16(bitPattern: cdy)))
        return out
    }

    /// 键盘按键事件（5 字节）。
    static func packKey(down: Bool, hidUsage: Int, letter: Character? = nil, mods: Int = 0, macKeyboard: Bool = false) -> Data {
        let kind = (down ? kindKeyDown : kindKeyUp) | (macKeyboard ? macKeyboardFlag : 0)
        let letterByte: UInt8
        if let ch = letter, let ascii = ch.uppercased().first?.asciiValue, ascii >= 65 && ascii <= 90 {
            letterByte = ascii
        } else {
            letterByte = 0
        }
        return Data([prefix, kind, UInt8(hidUsage & 0xFF), letterByte, UInt8(mods & 0xFF)])
    }

    /// 按 UTF-8 标量边界拆分文字帧，丢弃 NUL 字符，每片负载不超过 200 字节。
    static func packText(_ text: String) -> [Data] {
        var chunks: [Data] = []
        var current = Data()
        for scalar in text.unicodeScalars where scalar.value != 0 {
            let encoded = Data(String(scalar).utf8)
            if !current.isEmpty && current.count + encoded.count > textChunkMaxBytes {
                chunks.append(Data([prefix, kindText]) + current)
                current = Data()
            }
            current.append(encoded)
        }
        if !current.isEmpty {
            chunks.append(Data([prefix, kindText]) + current)
        }
        return chunks
    }

    /// 输入状态复位事件（6 字节）。
    static func packReset(sequence: UInt32) -> Data {
        Data([prefix, kindReset]) + u32BE(sequence)
    }

    /// 切换应用事件（2 字节）。
    static func packSwitchApp() -> Data {
        Data([prefix, kindSwitchApp])
    }
}

/// 常用 USB HID Usage 与修饰键位图。
enum HidKeys {
    static let modLeftCtrl = 0x01
    static let modLeftShift = 0x02
    static let modLeftAlt = 0x04
    static let modLeftGui = 0x08
    static let modRightCtrl = 0x10
    static let modRightShift = 0x20
    static let modRightAlt = 0x40
    static let modRightGui = 0x80
    static let modCtrl = 0x11
    static let modShift = 0x22
    static let modAlt = 0x44
    static let modGui = 0x88

    static let keyA = 4
    static let keyC = 6
    static let keyF = 9
    static let keyL = 15
    static let keyQ = 20
    static let keyS = 22
    static let keyV = 25
    static let keyX = 27
    static let keyY = 28
    static let keyZ = 29

    static let keyEnter = 40
    static let keyEsc = 41
    static let keyBackspace = 42
    static let keyTab = 43
    static let keySpace = 44
    static let keyCapsLock = 57
    static let keyF4 = 61
    static let keyHome = 74
    static let keyPageUp = 75
    static let keyDelete = 76
    static let keyEnd = 77
    static let keyPageDown = 78
    static let keyRight = 79
    static let keyLeft = 80
    static let keyDown = 81
    static let keyUp = 82

    static let usageLeftCtrl = 224
    static let usageLeftShift = 225
    static let usageLeftAlt = 226
    static let usageLeftGui = 227

    static func letterUsage(_ letter: Character) -> Int {
        guard let ascii = letter.uppercased().first?.asciiValue, ascii >= 65 && ascii <= 90 else {
            return 0
        }
        return keyA + Int(ascii - 65)
    }
}

/// 单个快捷键组合描述。
struct ShortcutKey: Equatable {
    let usage: Int
    let mods: Int
    let letter: Character?

    init(_ usage: Int, mods: Int = 0, letter: Character? = nil) {
        self.usage = usage
        self.mods = mods
        self.letter = letter
    }
}

/// 常用办公与系统快捷键映射表。
enum DesktopShortcuts {
    static let all: [String: ShortcutKey] = [
        "Esc": ShortcutKey(HidKeys.keyEsc),
        "Tab": ShortcutKey(HidKeys.keyTab),
        "Enter": ShortcutKey(HidKeys.keyEnter),
        "Backspace": ShortcutKey(HidKeys.keyBackspace),
        "Delete": ShortcutKey(HidKeys.keyDelete),
        "Space": ShortcutKey(HidKeys.keySpace),
        "Home": ShortcutKey(HidKeys.keyHome),
        "End": ShortcutKey(HidKeys.keyEnd),
        "Left": ShortcutKey(HidKeys.keyLeft),
        "Right": ShortcutKey(HidKeys.keyRight),
        "Up": ShortcutKey(HidKeys.keyUp),
        "Down": ShortcutKey(HidKeys.keyDown),
        "Ctrl+C": ShortcutKey(HidKeys.keyC, mods: HidKeys.modLeftCtrl, letter: "C"),
        "Ctrl+V": ShortcutKey(HidKeys.keyV, mods: HidKeys.modLeftCtrl, letter: "V"),
        "Ctrl+X": ShortcutKey(HidKeys.keyX, mods: HidKeys.modLeftCtrl, letter: "X"),
        "Ctrl+Z": ShortcutKey(HidKeys.keyZ, mods: HidKeys.modLeftCtrl, letter: "Z"),
        "Ctrl+A": ShortcutKey(HidKeys.keyA, mods: HidKeys.modLeftCtrl, letter: "A"),
        "Ctrl+S": ShortcutKey(HidKeys.keyS, mods: HidKeys.modLeftCtrl, letter: "S"),
        "Cmd+C": ShortcutKey(HidKeys.keyC, mods: HidKeys.modLeftGui, letter: "C"),
        "Cmd+V": ShortcutKey(HidKeys.keyV, mods: HidKeys.modLeftGui, letter: "V"),
        "Cmd+X": ShortcutKey(HidKeys.keyX, mods: HidKeys.modLeftGui, letter: "X"),
        "Cmd+Z": ShortcutKey(HidKeys.keyZ, mods: HidKeys.modLeftGui, letter: "Z"),
        "Cmd+A": ShortcutKey(HidKeys.keyA, mods: HidKeys.modLeftGui, letter: "A"),
        "Cmd+S": ShortcutKey(HidKeys.keyS, mods: HidKeys.modLeftGui, letter: "S"),
        "Alt+Tab": ShortcutKey(HidKeys.keyTab, mods: HidKeys.modLeftAlt),
        "Alt+F4": ShortcutKey(HidKeys.keyF4, mods: HidKeys.modLeftAlt),
        "Cmd+Tab": ShortcutKey(HidKeys.keyTab, mods: HidKeys.modLeftGui),
        "Cmd+Space": ShortcutKey(HidKeys.keySpace, mods: HidKeys.modLeftGui)
    ]

    static func byName(_ name: String) -> ShortcutKey? {
        all[name]
    }
}
