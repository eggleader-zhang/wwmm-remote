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

    /// 计算对齐桌面端与 Android v3.4.3+ 的滚轮方向增量（支持自然滚动开关）。
    /// 当 `naturalScroll == false` 时，对水平和垂直滚动分量取反，保持与传统滚轮一致。
    static func resolveScrollDelta(rawDx: Int, rawDy: Int, naturalScroll: Bool) -> (dx: Int, dy: Int) {
        if naturalScroll {
            return (rawDx, rawDy)
        }
        return (-rawDx, -rawDy)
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
    static let keyB = 5
    static let keyC = 6
    static let keyD = 7
    static let keyE = 8
    static let keyF = 9
    static let keyG = 10
    static let keyH = 11
    static let keyI = 12
    static let keyJ = 13
    static let keyK = 14
    static let keyL = 15
    static let keyM = 16
    static let keyN = 17
    static let keyO = 18
    static let keyP = 19
    static let keyQ = 20
    static let keyR = 21
    static let keyS = 22
    static let keyT = 23
    static let keyU = 24
    static let keyV = 25
    static let keyW = 26
    static let keyX = 27
    static let keyY = 28
    static let keyZ = 29

    // 数字与符号键
    static let key1 = 30
    static let key2 = 31
    static let key3 = 32
    static let key4 = 33
    static let key5 = 34
    static let key6 = 35
    static let key7 = 36
    static let key8 = 37
    static let key9 = 38
    static let key0 = 39
    static let keyEnter = 40
    static let keyEsc = 41
    static let keyBackspace = 42
    static let keyTab = 43
    static let keySpace = 44
    static let keyMinus = 45
    static let keyEqual = 46
    static let keyLeftBracket = 47
    static let keyRightBracket = 48
    static let keyBackslash = 49
    static let keySemicolon = 51
    static let keyApostrophe = 52
    static let keyGrave = 53
    static let keyComma = 54
    static let keyPeriod = 55
    static let keySlash = 56
    static let keyCapsLock = 57
    static let keyF1 = 58
    static let keyF2 = 59
    static let keyF3 = 60
    static let keyF4 = 61
    static let keyF5 = 62
    static let keyF6 = 63
    static let keyF7 = 64
    static let keyF8 = 65
    static let keyF9 = 66
    static let keyF10 = 67
    static let keyF11 = 68
    static let keyF12 = 69
    static let keyPrintScreen = 70
    static let keyScrollLock = 71
    static let keyPause = 72
    static let keyInsert = 73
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
    static let usageRightCtrl = 228
    static let usageRightShift = 229
    static let usageRightAlt = 230
    static let usageRightGui = 231

    static func modifierBit(for usage: Int) -> Int? {
        guard (usageLeftCtrl...usageRightGui).contains(usage) else { return nil }
        return 1 << (usage - usageLeftCtrl)
    }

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
        "Insert": ShortcutKey(HidKeys.keyInsert),
        "CapsLock": ShortcutKey(HidKeys.keyCapsLock),
        "Space": ShortcutKey(HidKeys.keySpace),
        "Home": ShortcutKey(HidKeys.keyHome),
        "End": ShortcutKey(HidKeys.keyEnd),
        "PageUp": ShortcutKey(HidKeys.keyPageUp),
        "PageDown": ShortcutKey(HidKeys.keyPageDown),
        "Left": ShortcutKey(HidKeys.keyLeft),
        "Right": ShortcutKey(HidKeys.keyRight),
        "Up": ShortcutKey(HidKeys.keyUp),
        "Down": ShortcutKey(HidKeys.keyDown),
        "Ctrl+C": ShortcutKey(HidKeys.keyC, mods: HidKeys.modLeftCtrl, letter: "C"),
        "Ctrl+V": ShortcutKey(HidKeys.keyV, mods: HidKeys.modLeftCtrl, letter: "V"),
        "Ctrl+X": ShortcutKey(HidKeys.keyX, mods: HidKeys.modLeftCtrl, letter: "X"),
        "Ctrl+Z": ShortcutKey(HidKeys.keyZ, mods: HidKeys.modLeftCtrl, letter: "Z"),
        "Ctrl+Y": ShortcutKey(HidKeys.keyY, mods: HidKeys.modLeftCtrl, letter: "Y"),
        "Ctrl+F": ShortcutKey(HidKeys.keyF, mods: HidKeys.modLeftCtrl, letter: "F"),
        "Ctrl+A": ShortcutKey(HidKeys.keyA, mods: HidKeys.modLeftCtrl, letter: "A"),
        "Ctrl+S": ShortcutKey(HidKeys.keyS, mods: HidKeys.modLeftCtrl, letter: "S"),
        "Cmd+C": ShortcutKey(HidKeys.keyC, mods: HidKeys.modLeftGui, letter: "C"),
        "Cmd+V": ShortcutKey(HidKeys.keyV, mods: HidKeys.modLeftGui, letter: "V"),
        "Cmd+X": ShortcutKey(HidKeys.keyX, mods: HidKeys.modLeftGui, letter: "X"),
        "Cmd+Z": ShortcutKey(HidKeys.keyZ, mods: HidKeys.modLeftGui, letter: "Z"),
        "Cmd+F": ShortcutKey(HidKeys.keyF, mods: HidKeys.modLeftGui, letter: "F"),
        "Cmd+A": ShortcutKey(HidKeys.keyA, mods: HidKeys.modLeftGui, letter: "A"),
        "Cmd+S": ShortcutKey(HidKeys.keyS, mods: HidKeys.modLeftGui, letter: "S"),
        "Alt+Tab": ShortcutKey(HidKeys.keyTab, mods: HidKeys.modLeftAlt),
        "Alt+F4": ShortcutKey(HidKeys.keyF4, mods: HidKeys.modLeftAlt),
        "Cmd+Tab": ShortcutKey(HidKeys.keyTab, mods: HidKeys.modLeftGui),
        "Cmd+Space": ShortcutKey(HidKeys.keySpace, mods: HidKeys.modLeftGui),
        "F1": ShortcutKey(HidKeys.keyF1),
        "F2": ShortcutKey(HidKeys.keyF2),
        "F3": ShortcutKey(HidKeys.keyF3),
        "F4": ShortcutKey(HidKeys.keyF4),
        "F5": ShortcutKey(HidKeys.keyF5),
        "F6": ShortcutKey(HidKeys.keyF6),
        "F7": ShortcutKey(HidKeys.keyF7),
        "F8": ShortcutKey(HidKeys.keyF8),
        "F9": ShortcutKey(HidKeys.keyF9),
        "F10": ShortcutKey(HidKeys.keyF10),
        "F11": ShortcutKey(HidKeys.keyF11),
        "F12": ShortcutKey(HidKeys.keyF12)
    ]

    private static let lowercasedIndex: [String: ShortcutKey] = Dictionary(
        uniqueKeysWithValues: all.map { ($0.key.lowercased(), $0.value) }
    )

    static func byName(_ name: String) -> ShortcutKey? {
        all[name] ?? lowercasedIndex[name.lowercased()]
    }
}
