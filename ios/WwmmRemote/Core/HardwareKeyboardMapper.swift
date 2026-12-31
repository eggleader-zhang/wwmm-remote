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
    /// 桌面端 src/input_keys.cpp 明确支持的额外扩展 HID Usage（苹果全尺寸/日文键盘）。
    private static let extraSupportedUsages: Set<Int> = [
        103, 104, 105, 106, 107, 108, 109, 110, 111, 112, 113, 114, 115,
        133, 135, 136, 137, 138, 139, 145
    ]

    /// 校验是否为桌面端输入协议支持的 HID Keyboard/Keypad Page Usage。
    /// 明确剔除桌面端不支持的 `0x32`（50），避免按下触发被控端断开连接。
    static func isSupportedHidUsage(_ usage: Int) -> Bool {
        if usage == 0x32 { return false }
        if (0x04...0x65).contains(usage) || (0xE0...0xE7).contains(usage) {
            return true
        }
        return extraSupportedUsages.contains(usage)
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
    /// - 统一使用 `macKeyboard = false`，避免连 Windows 被控端直接断连以及在 macOS 上互换 Cmd/Opt；
    /// - 按 `down` 准确置位或清除当前修饰键自身位图，防止松键永久卡键。
    static func map(
        usageCode: Int,
        modifierFlags: UIKeyModifierFlags,
        peerOs: Int,
        down: Bool = true
    ) -> MappedKeyEvent? {
        // ISO 键盘的 #/~ 键（0x32）桌面端键码表未收录，兼容映射到反斜杠键（0x31）。
        let normalizedUsage = (usageCode == 0x32) ? HidKeys.keyBackslash : usageCode
        guard isSupportedHidUsage(normalizedUsage) else { return nil }
        let isRightMod = (0xE4...0xE7).contains(normalizedUsage) ? normalizedUsage : nil
        let isSelfMod = (0xE0...0xE7).contains(normalizedUsage)
        var mods = modifierMask(
            control: modifierFlags.contains(.control),
            shift: modifierFlags.contains(.shift),
            alternate: modifierFlags.contains(.alternate),
            command: modifierFlags.contains(.command),
            rightKeyUsage: isRightMod
        )
        if isSelfMod {
            let bitMask = 1 << (normalizedUsage - 0xE0)
            if down {
                mods |= bitMask
            } else {
                mods &= ~bitMask
            }
        }
        _ = peerOs
        return MappedKeyEvent(
            hidUsage: normalizedUsage,
            letter: logicalLetter(for: normalizedUsage),
            mods: mods,
            macKeyboard: false
        )
    }
}
