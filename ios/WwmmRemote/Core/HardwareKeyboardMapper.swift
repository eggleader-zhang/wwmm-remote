import Foundation
import UIKit

/// 映射后的 USB HID 键盘事件（直接对接 InputEncoder.packKey）。
struct MappedKeyEvent: Equatable {
    let hidUsage: Int
    let letter: Character?
    let mods: Int
    let macKeyboard: Bool
}

/// iPadOS Magic Keyboard 与外接蓝牙键盘的 USB HID 映射器。
enum HardwareKeyboardMapper {
    /// 校验是否为桌面端输入协议支持的 HID Keyboard/Keypad Page Usage。
    static func isSupportedHidUsage(_ usage: Int) -> Bool {
        (0x04...0x65).contains(usage) || (0xE0...0xE7).contains(usage)
    }

    /// 字母键 A..Z（4..29）返回对应逻辑大写 ASCII 字母，其余返回 nil。
    static func logicalLetter(for hidUsage: Int) -> Character? {
        guard (HidKeys.keyA...(HidKeys.keyA + 25)).contains(hidUsage) else { return nil }
        let scalar = UnicodeScalar(65 + (hidUsage - HidKeys.keyA))!
        return Character(scalar)
    }

    /// 根据修饰键布尔状态构建 8 位 HidKeys 修饰位图；若当前按键本身是右修饰键则保留对应高位。
    static func modifierMask(
        control: Bool,
        shift: Bool,
        alternate: Bool,
        command: Bool,
        rightKeyUsage: Int? = nil
    ) -> Int {
        var mods = 0
        if control {
            mods |= (rightKeyUsage == 0xE4) ? HidKeys.modRightCtrl : HidKeys.modLeftCtrl
        }
        if shift {
            mods |= (rightKeyUsage == 0xE5) ? HidKeys.modRightShift : HidKeys.modLeftShift
        }
        if alternate {
            mods |= (rightKeyUsage == 0xE6) ? HidKeys.modRightAlt : HidKeys.modLeftAlt
        }
        if command {
            mods |= (rightKeyUsage == 0xE7) ? HidKeys.modRightGui : HidKeys.modLeftGui
        }
        return mods
    }

    /// 将 UIKit `UIKey.keyCode` 与修饰键标志映射为协议按键事件。
    /// Apple 硬件键盘保持 `macKeyboard = true` 语义，由被控端统一处理 Command/Control 差异。
    static func map(usageCode: Int, modifierFlags: UIKeyModifierFlags, peerOs: Int) -> MappedKeyEvent? {
        guard isSupportedHidUsage(usageCode) else { return nil }
        let isRightMod = (0xE4...0xE7).contains(usageCode) ? usageCode : nil
        let isSelfMod = (0xE0...0xE7).contains(usageCode)
        var mods = modifierMask(
            control: modifierFlags.contains(.control),
            shift: modifierFlags.contains(.shift),
            alternate: modifierFlags.contains(.alternate),
            command: modifierFlags.contains(.command),
            rightKeyUsage: isRightMod
        )
        // 若当前按下的就是某个修饰键本身，确保其自身位图在按下事件中已置位。
        if isSelfMod {
            mods |= 1 << (usageCode - 0xE0)
        }
        _ = peerOs
        return MappedKeyEvent(
            hidUsage: usageCode,
            letter: logicalLetter(for: usageCode),
            mods: mods,
            macKeyboard: true
        )
    }
}
