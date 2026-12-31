import CoreGraphics
import XCTest
@testable import WwmmRemote

/// 验证 iPhone Duo 折叠屏形态判定、折痕隔离带宽度、悬停控制台切换与 5 行桌面键盘完整性。
final class FoldableTests: XCTestCase {
    func testFoldPostureClassification() {
        let flatSize = CGSize(width: 840, height: 960)
        // 无折痕 -> .flat（直板/iPad/外屏）
        XCTAssertEqual(
            FoldableLayoutPolicy.classify(
                containerSize: flatSize,
                divisionFrames: [],
                hingeIsPartiallyOpen: false,
                hingeAngleDegrees: nil
            ),
            .flat
        )

        // 垂直居中折痕 -> .bookSplit
        let verticalCrease = CGRect(x: 410, y: 0, width: 20, height: 960)
        XCTAssertEqual(
            FoldableLayoutPolicy.classify(
                containerSize: flatSize,
                divisionFrames: [verticalCrease],
                hingeIsPartiallyOpen: false,
                hingeAngleDegrees: 180
            ),
            .bookSplit(divisionFrame: verticalCrease)
        )

        // 水平折痕 + 半折角度 110° -> .tabletop
        let horizontalCrease = CGRect(x: 0, y: 470, width: 840, height: 20)
        XCTAssertEqual(
            FoldableLayoutPolicy.classify(
                containerSize: flatSize,
                divisionFrames: [horizontalCrease],
                hingeIsPartiallyOpen: true,
                hingeAngleDegrees: 110
            ),
            .tabletop(divisionFrame: horizontalCrease, angleDegrees: 110)
        )

        // 水平折痕但完全展开 180° 且非半折 -> .flat（不误触发悬停控制台）
        XCTAssertEqual(
            FoldableLayoutPolicy.classify(
                containerSize: flatSize,
                divisionFrames: [horizontalCrease],
                hingeIsPartiallyOpen: false,
                hingeAngleDegrees: 180
            ),
            .flat
        )
    }

    func testBookColumnsWidthAndNarrowFallback() {
        let cols = FoldableLayoutPolicy.bookColumnsWidth(
            containerWidth: 840,
            divisionFrame: CGRect(x: 410, y: 0, width: 20, height: 960)
        )
        XCTAssertEqual(cols.leading, 410)
        XCTAssertEqual(cols.creaseGap, 20)
        XCTAssertEqual(cols.trailing, 410)

        // 窄屏偏置折痕保持隔离带紧贴物理折痕位置，不强行偏移掩盖折痕
        let narrow = FoldableLayoutPolicy.bookColumnsWidth(
            containerWidth: 500,
            divisionFrame: CGRect(x: 40, y: 0, width: 16, height: 900)
        )
        XCTAssertEqual(narrow.leading, 40)
        XCTAssertEqual(narrow.creaseGap, 16)
        XCTAssertEqual(narrow.trailing, 444)
        XCTAssertEqual(narrow.leading + narrow.creaseGap + narrow.trailing, 500, accuracy: 0.5)
    }

    func testFoldPostureBoundaries() {
        let size = CGSize(width: 800, height: 1000)
        // 垂直折痕过于靠边（< 25% 或 > 75%）不应误判为 bookSplit
        XCTAssertEqual(FoldableLayoutPolicy.classify(containerSize: size, divisionFrames: [CGRect(x: 10, y: 0, width: 20, height: 1000)], hingeIsPartiallyOpen: false, hingeAngleDegrees: nil), .flat)
        XCTAssertEqual(FoldableLayoutPolicy.classify(containerSize: size, divisionFrames: [CGRect(x: 750, y: 0, width: 20, height: 1000)], hingeIsPartiallyOpen: false, hingeAngleDegrees: nil), .flat)
        // 水平折痕角度边界 44° / 45° / 155° / 156°
        let hCrease = CGRect(x: 0, y: 490, width: 800, height: 20)
        XCTAssertEqual(FoldableLayoutPolicy.classify(containerSize: size, divisionFrames: [hCrease], hingeIsPartiallyOpen: false, hingeAngleDegrees: 44), .flat)
        XCTAssertEqual(FoldableLayoutPolicy.classify(containerSize: size, divisionFrames: [hCrease], hingeIsPartiallyOpen: false, hingeAngleDegrees: 45), .tabletop(divisionFrame: hCrease, angleDegrees: 45))
        XCTAssertEqual(FoldableLayoutPolicy.classify(containerSize: size, divisionFrames: [hCrease], hingeIsPartiallyOpen: false, hingeAngleDegrees: 155), .tabletop(divisionFrame: hCrease, angleDegrees: 155))
        XCTAssertEqual(FoldableLayoutPolicy.classify(containerSize: size, divisionFrames: [hCrease], hingeIsPartiallyOpen: false, hingeAngleDegrees: 156), .flat)
    }

    func testShouldUseTabletopViewer() {
        let tabletop = FoldPosture.tabletop(divisionFrame: CGRect(x: 0, y: 400, width: 800, height: 18), angleDegrees: 105)
        XCTAssertTrue(FoldableLayoutPolicy.shouldUseTabletopViewer(
            posture: tabletop, viewOnly: false, hasHardwareInput: false, autoHideVirtualControls: true
        ))
        XCTAssertFalse(FoldableLayoutPolicy.shouldUseTabletopViewer(
            posture: tabletop, viewOnly: true, hasHardwareInput: false, autoHideVirtualControls: true
        ))
        XCTAssertFalse(FoldableLayoutPolicy.shouldUseTabletopViewer(
            posture: tabletop, viewOnly: false, hasHardwareInput: true, autoHideVirtualControls: true
        ))
        XCTAssertTrue(FoldableLayoutPolicy.shouldUseTabletopViewer(
            posture: tabletop, viewOnly: false, hasHardwareInput: true, autoHideVirtualControls: false
        ))
        XCTAssertFalse(FoldableLayoutPolicy.shouldUseTabletopViewer(
            posture: .flat, viewOnly: false, hasHardwareInput: false, autoHideVirtualControls: true
        ))
    }

    func testStickyModifiersAndFullFiveRowKeyboard() {
        var mods = StickyModifierState()
        XCTAssertEqual(mods.activeMask, 0)
        mods.toggle(HidKeys.modLeftCtrl)
        mods.toggle(HidKeys.modLeftShift)
        XCTAssertEqual(mods.activeMask, HidKeys.modLeftCtrl | HidKeys.modLeftShift)
        XCTAssertTrue(mods.isActive(HidKeys.modLeftCtrl))
        let consumed = mods.consumeAfterKey()
        XCTAssertEqual(consumed, HidKeys.modLeftCtrl | HidKeys.modLeftShift)
        XCTAssertEqual(mods.activeMask, 0)

        // 5 行桌面键盘完整度与 HID 合法性校验
        let rows = FullDesktopKeyboardLayout.rows
        XCTAssertEqual(rows.count, 5)
        let allKeys = rows.flatMap { $0 }
        XCTAssertGreaterThanOrEqual(allKeys.count, 58)
        for cap in allKeys {
            XCTAssertTrue(HardwareKeyboardMapper.isSupportedHidUsage(cap.usage), "非法键位 usage: \(cap.label) (\(cap.usage))")
        }
        // 包含关键修饰键与方向键
        XCTAssertTrue(allKeys.contains { $0.label == "Esc" })
        XCTAssertTrue(allKeys.contains { $0.label == "Space" })
        XCTAssertTrue(allKeys.contains { $0.label == "Ctrl" })
        XCTAssertTrue(allKeys.contains { $0.label == "Cmd" })
        XCTAssertTrue(allKeys.contains { $0.label == "↑" })
        XCTAssertTrue(allKeys.contains { $0.label == "↓" })
        XCTAssertTrue(allKeys.contains { $0.label == "←" })
        XCTAssertTrue(allKeys.contains { $0.label == "→" })
    }
}
