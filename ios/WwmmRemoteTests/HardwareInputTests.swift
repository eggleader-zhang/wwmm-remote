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
        XCTAssertTrue(keyA?.macKeyboard == true)

        let enter = HardwareKeyboardMapper.map(usageCode: HidKeys.keyEnter, modifierFlags: [.control, .shift], peerOs: DesktopOs.windows)
        XCTAssertEqual(enter?.hidUsage, HidKeys.keyEnter)
        XCTAssertNil(enter?.letter)
        XCTAssertEqual(enter?.mods, HidKeys.modLeftCtrl | HidKeys.modLeftShift)
        XCTAssertTrue(enter?.macKeyboard == true)

        // 右修饰键本身按下时保留高位 bit
        let rightGui = HardwareKeyboardMapper.map(usageCode: 0xE7, modifierFlags: [.command], peerOs: DesktopOs.macOS)
        XCTAssertEqual(rightGui?.mods, HidKeys.modRightGui)

        // 越界 usage 必须被拒绝
        XCTAssertNil(HardwareKeyboardMapper.map(usageCode: 0x00, modifierFlags: [], peerOs: DesktopOs.macOS))
        XCTAssertNil(HardwareKeyboardMapper.map(usageCode: 0xFF, modifierFlags: [], peerOs: DesktopOs.macOS))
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
