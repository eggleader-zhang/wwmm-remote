import UIKit
import XCTest
@testable import WwmmRemote

/// 验证 iPadOS Magic Keyboard 键位映射、指针锁定策略与偏好设置向后兼容。
final class HardwareInputTests: XCTestCase {
    func testKeyboardMapperLettersAndSpecialKeys() {
        let keyA = HardwareKeyboardMapper.map(usageCode: HidKeys.keyA, modifierFlags: [.command], peerOs: DesktopOs.macOS)
        XCTAssertEqual(keyA?.hidUsage, HidKeys.keyA)
        XCTAssertEqual(keyA?.letter, "A")
        XCTAssertEqual(keyA?.mods, HidKeys.modLeftGui)
        // 统一使用 macKeyboard = false，防止连 Windows 被踢断连及 macOS 上 Cmd/Opt 互换
        XCTAssertFalse(keyA?.macKeyboard ?? true)

        let enter = HardwareKeyboardMapper.map(usageCode: HidKeys.keyEnter, modifierFlags: [.control, .shift], peerOs: DesktopOs.windows)
        XCTAssertEqual(enter?.hidUsage, HidKeys.keyEnter)
        XCTAssertNil(enter?.letter)
        XCTAssertEqual(enter?.mods, HidKeys.modLeftCtrl | HidKeys.modLeftShift)
        XCTAssertFalse(enter?.macKeyboard ?? true)

        // 右修饰键按下置位、抬起清零自身掩码，杜绝松键卡键
        let rightGuiDown = HardwareKeyboardMapper.map(usageCode: 0xE7, modifierFlags: [.command], peerOs: DesktopOs.macOS, down: true)
        XCTAssertEqual(rightGuiDown?.mods, HidKeys.modRightGui)
        let rightGuiUp = HardwareKeyboardMapper.map(usageCode: 0xE7, modifierFlags: [.command], peerOs: DesktopOs.macOS, down: false)
        XCTAssertEqual(rightGuiUp?.mods, 0)

        // ISO 键 0x32 不在桌面端键码表中，必须拒绝直传或映射为反斜杠
        XCTAssertFalse(HardwareKeyboardMapper.isSupportedHidUsage(0x32))
        XCTAssertEqual(HardwareKeyboardMapper.map(usageCode: 0x32, modifierFlags: [], peerOs: DesktopOs.macOS)?.hidUsage, HidKeys.keyBackslash)

        // 苹果全尺寸扩展键码（如 F13=104）应受支持
        XCTAssertTrue(HardwareKeyboardMapper.isSupportedHidUsage(104))

        // 越界 usage 必须被拒绝
        XCTAssertNil(HardwareKeyboardMapper.map(usageCode: 0x00, modifierFlags: [], peerOs: DesktopOs.macOS))
        XCTAssertNil(HardwareKeyboardMapper.map(usageCode: 0xFF, modifierFlags: [], peerOs: DesktopOs.macOS))
    }

    func testScrollDeltaNaturalAndTraditional() {
        XCTAssertEqual(InputEncoder.resolveScrollDelta(rawDx: 3, rawDy: -5, naturalScroll: true).dx, 3)
        XCTAssertEqual(InputEncoder.resolveScrollDelta(rawDx: 3, rawDy: -5, naturalScroll: true).dy, -5)
        XCTAssertEqual(InputEncoder.resolveScrollDelta(rawDx: 3, rawDy: -5, naturalScroll: false).dx, -3)
        XCTAssertEqual(InputEncoder.resolveScrollDelta(rawDx: 3, rawDy: -5, naturalScroll: false).dy, 5)
    }

    func testHardwareInputPolicyRules() {
        // 自动隐藏虚拟控件
        XCTAssertTrue(HardwareInputPolicy.shouldHideVirtualControls(hasHardwareInput: true, autoHideEnabled: true))
        XCTAssertFalse(HardwareInputPolicy.shouldHideVirtualControls(hasHardwareInput: true, autoHideEnabled: false))
        XCTAssertFalse(HardwareInputPolicy.shouldHideVirtualControls(hasHardwareInput: false, autoHideEnabled: true))

        // 指针锁定策略
        XCTAssertTrue(HardwareInputPolicy.shouldLockPointer(
            isViewing: true, viewOnly: false, hasHardwarePointer: true, preferPointerLock: true, userUnlockedManually: false
        ))
        XCTAssertFalse(HardwareInputPolicy.shouldLockPointer(
            isViewing: true, viewOnly: true, hasHardwarePointer: true, preferPointerLock: true, userUnlockedManually: false
        ))
        XCTAssertFalse(HardwareInputPolicy.shouldLockPointer(
            isViewing: true, viewOnly: false, hasHardwarePointer: true, preferPointerLock: true, userUnlockedManually: true
        ))
        XCTAssertFalse(HardwareInputPolicy.shouldLockPointer(
            isViewing: true, viewOnly: false, hasHardwarePointer: false, preferPointerLock: true, userUnlockedManually: false
        ))

        // 防止双光标
        XCTAssertTrue(HardwareInputPolicy.shouldShowLocalVirtualCursor(
            isViewing: true, viewOnly: false, touchMode: .trackpad, pointerLocked: false, hasHardwarePointer: false
        ))
        XCTAssertFalse(HardwareInputPolicy.shouldShowLocalVirtualCursor(
            isViewing: true, viewOnly: false, touchMode: .trackpad, pointerLocked: true, hasHardwarePointer: true
        ))
        XCTAssertFalse(HardwareInputPolicy.shouldShowLocalVirtualCursor(
            isViewing: true, viewOnly: false, touchMode: .trackpad, pointerLocked: false, hasHardwarePointer: true
        ))
        XCTAssertFalse(HardwareInputPolicy.shouldShowLocalVirtualCursor(
            isViewing: true, viewOnly: false, touchMode: .directTouch, pointerLocked: false, hasHardwarePointer: false
        ))
    }

    func testUserPreferencesBackwardCompatibility() throws {
        // 模拟第 4 批旧版持久化 JSON（缺少第 5 批新增字段）
        let legacyJson = Data("""
        {
          "preferredQuality": 1,
          "preferredFps": 120,
          "preferredCodec": 1,
          "defaultTouchMode": "directTouch",
          "autoClipboard": false,
          "deviceName": "My iPad"
        }
        """.utf8)
        let decoded = try JSONDecoder().decode(UserPreferences.self, from: legacyJson)
        XCTAssertEqual(decoded.preferredQuality, .qhd)
        XCTAssertEqual(decoded.preferredFps, 120)
        XCTAssertEqual(decoded.preferredCodec, .hevc)
        XCTAssertEqual(decoded.defaultTouchMode, .directTouch)
        XCTAssertFalse(decoded.autoClipboard)
        XCTAssertEqual(decoded.deviceName, "My iPad")
        // 新字段默认值为 true
        XCTAssertTrue(decoded.autoHideVirtualControlsWithHardwareInput)
        XCTAssertTrue(decoded.preferPointerLock)
    }
}
