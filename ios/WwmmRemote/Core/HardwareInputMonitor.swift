import Combine
import Foundation
import GameController

/// 外接键鼠交互策略纯函数集合，供查看器与单元测试共同复用。
enum HardwareInputPolicy {
    /// 外接键鼠接入且开启自动隐藏时，隐藏虚拟快捷键条与软键盘条。
    static func shouldHideVirtualControls(hasHardwareInput: Bool, autoHideEnabled: Bool) -> Bool {
        hasHardwareInput && autoHideEnabled
    }

    /// 判断当前是否应请求 iPadOS 指针锁定（相对位移模式）。
    static func shouldLockPointer(
        isViewing: Bool,
        viewOnly: Bool,
        hasHardwarePointer: Bool,
        preferPointerLock: Bool,
        userUnlockedManually: Bool
    ) -> Bool {
        isViewing && !viewOnly && hasHardwarePointer && preferPointerLock && !userUnlockedManually
    }

    /// 判断是否应叠加绘制本地虚拟光标（避免与系统悬停光标或指针锁定产生双光标）。
    static func shouldShowLocalVirtualCursor(
        isViewing: Bool,
        viewOnly: Bool,
        touchMode: TouchMode,
        pointerLocked: Bool,
        hasHardwarePointer: Bool
    ) -> Bool {
        isViewing && !viewOnly && touchMode == .trackpad && !pointerLocked && !hasHardwarePointer
    }
}

/// 监测 Magic Keyboard、蓝牙键盘及外接鼠标/触控板连接状态。
final class HardwareInputMonitor: ObservableObject {
    @Published private(set) var hasHardwareKeyboard: Bool = false
    @Published private(set) var hasHardwarePointer: Bool = false

    private var observers: [NSObjectProtocol] = []

    var hasAnyHardwareInput: Bool {
        hasHardwareKeyboard || hasHardwarePointer
    }

    init() {
        refreshCurrentDevices()
        let center = NotificationCenter.default
        let names: [Notification.Name] = [
            .GCKeyboardDidConnect,
            .GCKeyboardDidDisconnect,
            .GCMouseDidConnect,
            .GCMouseDidDisconnect
        ]
        for name in names {
            let token = center.addObserver(forName: name, object: nil, queue: .main) { [weak self] _ in
                self?.refreshCurrentDevices()
            }
            observers.append(token)
        }
    }

    deinit {
        let center = NotificationCenter.default
        for token in observers {
            center.removeObserver(token)
        }
    }

    /// 主动刷新外设连接快照。
    func refreshCurrentDevices() {
        let kb = GCKeyboard.coalesced != nil
        let mouse = !GCMouse.mice().isEmpty
        if Thread.isMainThread {
            hasHardwareKeyboard = kb
            hasHardwarePointer = mouse
        } else {
            DispatchQueue.main.async { [weak self] in
                self?.hasHardwareKeyboard = kb
                self?.hasHardwarePointer = mouse
            }
        }
    }
}
