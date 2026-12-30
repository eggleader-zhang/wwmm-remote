import GameController
import SwiftUI
import UIKit

/// iPadOS 硬件键鼠与指针锁定（prefersPointerLocked）原生承载层。
/// - 锁定态：通过 GCMouse 读取相对位移、左右/中键与滚轮，屏蔽系统光标；
/// - 非锁定态：通过 UIHoverGestureRecognizer、右键点击与滚轮 Pan 手势适配 Magic Keyboard 触控板；
/// - 实体键盘：通过 pressesBegan / pressesEnded / pressesCancelled 直接透传 USB HID 按键。
struct HardwareInputSurface: UIViewControllerRepresentable {
    let controller: RemoteSessionController
    let active: Bool
    let pointerLocked: Bool
    let onPointerLockChanged: (Bool) -> Void

    func makeUIViewController(context: Context) -> HardwareInputViewController {
        let vc = HardwareInputViewController()
        vc.controller = controller
        vc.onPointerLockChanged = onPointerLockChanged
        vc.updateState(active: active, pointerLocked: pointerLocked)
        return vc
    }

    func updateUIViewController(_ uiViewController: HardwareInputViewController, context: Context) {
        uiViewController.controller = controller
        uiViewController.onPointerLockChanged = onPointerLockChanged
        uiViewController.updateState(active: active, pointerLocked: pointerLocked)
    }
}

final class HardwareInputViewController: UIViewController {
    weak var controller: RemoteSessionController?
    var onPointerLockChanged: ((Bool) -> Void)?

    private var inputActive = false
    private var wantPointerLock = false
    private var attachedMouse: GCMouseInput?
    private var resignObserver: NSObjectProtocol?
    private var mouseConnectObserver: NSObjectProtocol?

    override var canBecomeFirstResponder: Bool { inputActive }

    override var prefersPointerLocked: Bool {
        inputActive && wantPointerLock
    }

    override func viewDidLoad() {
        super.viewDidLoad()
        view.backgroundColor = .clear
        view.isOpaque = false
        setupRecognizers()

        resignObserver = NotificationCenter.default.addObserver(
            forName: UIApplication.willResignActiveNotification,
            object: nil,
            queue: .main
        ) { [weak self] _ in
            // Stage Manager 切换窗口或退后台时立刻复位按键，防止远端卡键。
            self?.controller?.sendReset()
            self?.detachMouseHandlers()
        }

        mouseConnectObserver = NotificationCenter.default.addObserver(
            forName: .GCMouseDidConnect,
            object: nil,
            queue: .main
        ) { [weak self] _ in
            guard let self = self else { return }
            self.syncMouseHandlers()
        }
    }

    override func viewDidAppear(_ animated: Bool) {
        super.viewDidAppear(animated)
        if inputActive {
            becomeFirstResponder()
            setNeedsUpdateOfPrefersPointerLocked()
            syncMouseHandlers()
        }
    }

    override func viewWillDisappear(_ animated: Bool) {
        super.viewWillDisappear(animated)
        controller?.sendReset()
        detachMouseHandlers()
    }

    deinit {
        detachMouseHandlers()
        if let token = resignObserver { NotificationCenter.default.removeObserver(token) }
        if let token = mouseConnectObserver { NotificationCenter.default.removeObserver(token) }
    }

    func updateState(active: Bool, pointerLocked: Bool) {
        let changed = (inputActive != active) || (wantPointerLock != pointerLocked)
        inputActive = active
        wantPointerLock = pointerLocked
        guard changed else { return }
        if active {
            if isViewLoaded && view.window != nil && !isFirstResponder {
                becomeFirstResponder()
            }
        } else {
            controller?.sendReset()
            if isFirstResponder { resignFirstResponder() }
        }
        setNeedsUpdateOfPrefersPointerLocked()
        syncMouseHandlers()
        onPointerLockChanged?(active && pointerLocked)
    }

    // ============================ 触控板 / 鼠标非锁定手势 ============================

    private func setupRecognizers() {
        let hover = UIHoverGestureRecognizer(target: self, action: #selector(handleHover(_:)))
        view.addGestureRecognizer(hover)

        let leftClick = UITapGestureRecognizer(target: self, action: #selector(handleLeftClick(_:)))
        leftClick.allowedTouchTypes = []
        leftClick.buttonMaskRequired = .primary
        view.addGestureRecognizer(leftClick)

        let rightClick = UITapGestureRecognizer(target: self, action: #selector(handleRightClick(_:)))
        rightClick.allowedTouchTypes = []
        rightClick.buttonMaskRequired = .secondary
        view.addGestureRecognizer(rightClick)

        let scroll = UIPanGestureRecognizer(target: self, action: #selector(handleScroll(_:)))
        scroll.allowedTouchTypes = []
        scroll.allowedScrollTypesMask = [.continuous, .discrete]
        view.addGestureRecognizer(scroll)
    }

    @objc private func handleHover(_ recognizer: UIHoverGestureRecognizer) {
        guard inputActive, !wantPointerLock, let ctrl = controller else { return }
        let loc = recognizer.location(in: view)
        let norm = normalizedPoint(at: loc)
        ctrl.moveCursor(normalized: norm)
    }

    @objc private func handleLeftClick(_ recognizer: UITapGestureRecognizer) {
        guard inputActive, !wantPointerLock, let ctrl = controller else { return }
        let norm = normalizedPoint(at: recognizer.location(in: view))
        ctrl.sendMouseButton(down: true, button: 1, normalized: norm)
        ctrl.sendMouseButton(down: false, button: 1, normalized: norm)
    }

    @objc private func handleRightClick(_ recognizer: UITapGestureRecognizer) {
        guard inputActive, !wantPointerLock, let ctrl = controller else { return }
        let norm = normalizedPoint(at: recognizer.location(in: view))
        ctrl.sendMouseButton(down: true, button: 2, normalized: norm)
        ctrl.sendMouseButton(down: false, button: 2, normalized: norm)
    }

    @objc private func handleScroll(_ recognizer: UIPanGestureRecognizer) {
        guard inputActive, !wantPointerLock, let ctrl = controller else { return }
        let delta = recognizer.translation(in: view)
        recognizer.setTranslation(.zero, in: view)
        if abs(delta.x) > 0.5 || abs(delta.y) > 0.5 {
            ctrl.sendWheel(dx: Int(delta.x.rounded()), dy: Int(delta.y.rounded()), pixels: true)
        }
    }

    private func normalizedPoint(at location: CGPoint) -> CGPoint {
        guard let ctrl = controller else { return CGPoint(x: 0.5, y: 0.5) }
        let rect = videoContentRect(
            containerSize: view.bounds.size,
            videoWidth: ctrl.uiState.videoWidth,
            videoHeight: ctrl.uiState.videoHeight
        )
        let nx = (location.x - rect.minX) / max(1, rect.width)
        let ny = (location.y - rect.minY) / max(1, rect.height)
        return CGPoint(x: max(0, min(1, nx)), y: max(0, min(1, ny)))
    }

    // ============================ 指针锁定 GCMouse 相对位移 ============================

    private func syncMouseHandlers() {
        guard inputActive && wantPointerLock else {
            detachMouseHandlers()
            return
        }
        guard let mouseInput = GCMouse.current?.mouseInput ?? GCMouse.mice().first?.mouseInput else {
            detachMouseHandlers()
            return
        }
        if attachedMouse === mouseInput { return }
        detachMouseHandlers()
        attachedMouse = mouseInput

        mouseInput.mouseMovedHandler = { [weak self] _, deltaX, deltaY in
            guard let self = self, self.inputActive && self.wantPointerLock, let ctrl = self.controller else { return }
            let size = self.view.bounds.size
            // GCMouse 的 Y 轴向上为正，远程桌面坐标向下为正，需取反。
            ctrl.moveCursorRelative(dx: CGFloat(deltaX), dy: CGFloat(-deltaY), containerSize: size)
        }
        mouseInput.leftButton.pressedChangedHandler = { [weak self] _, _, pressed in
            guard let self = self, self.inputActive && self.wantPointerLock else { return }
            self.controller?.sendMouseButton(down: pressed, button: 1)
        }
        mouseInput.rightButton?.pressedChangedHandler = { [weak self] _, _, pressed in
            guard let self = self, self.inputActive && self.wantPointerLock else { return }
            self.controller?.sendMouseButton(down: pressed, button: 2)
        }
        mouseInput.middleButton?.pressedChangedHandler = { [weak self] _, _, pressed in
            guard let self = self, self.inputActive && self.wantPointerLock else { return }
            self.controller?.sendMouseButton(down: pressed, button: 3)
        }
        mouseInput.scroll.valueChangedHandler = { [weak self] _, xValue, yValue in
            guard let self = self, self.inputActive && self.wantPointerLock else { return }
            let dx = Int((xValue * 18).rounded())
            let dy = Int((yValue * 18).rounded())
            if dx != 0 || dy != 0 {
                self.controller?.sendWheel(dx: dx, dy: dy, pixels: true)
            }
        }
    }

    private func detachMouseHandlers() {
        guard let mouseInput = attachedMouse else { return }
        mouseInput.mouseMovedHandler = nil
        mouseInput.leftButton.pressedChangedHandler = nil
        mouseInput.rightButton?.pressedChangedHandler = nil
        mouseInput.middleButton?.pressedChangedHandler = nil
        mouseInput.scroll.valueChangedHandler = nil
        attachedMouse = nil
    }

    // ============================ 实体键盘 USB HID 透传 ============================

    override func pressesBegan(_ presses: Set<UIPress>, with event: UIPressesEvent?) {
        guard inputActive, let ctrl = controller else {
            super.pressesBegan(presses, with: event)
            return
        }
        var unhandled = Set<UIPress>()
        for press in presses {
            if let key = press.key,
               let mapped = HardwareKeyboardMapper.map(
                usageCode: Int(key.keyCode.rawValue),
                modifierFlags: key.modifierFlags,
                peerOs: ctrl.uiState.peerOs
               ) {
                ctrl.sendKey(
                    down: true,
                    usage: mapped.hidUsage,
                    letter: mapped.letter,
                    mods: mapped.mods,
                    macKeyboard: mapped.macKeyboard
                )
            } else {
                unhandled.insert(press)
            }
        }
        if !unhandled.isEmpty {
            super.pressesBegan(unhandled, with: event)
        }
    }

    override func pressesEnded(_ presses: Set<UIPress>, with event: UIPressesEvent?) {
        guard inputActive, let ctrl = controller else {
            super.pressesEnded(presses, with: event)
            return
        }
        var unhandled = Set<UIPress>()
        for press in presses {
            if let key = press.key,
               let mapped = HardwareKeyboardMapper.map(
                usageCode: Int(key.keyCode.rawValue),
                modifierFlags: key.modifierFlags,
                peerOs: ctrl.uiState.peerOs
               ) {
                ctrl.sendKey(
                    down: false,
                    usage: mapped.hidUsage,
                    letter: mapped.letter,
                    mods: mapped.mods,
                    macKeyboard: mapped.macKeyboard
                )
            } else {
                unhandled.insert(press)
            }
        }
        if !unhandled.isEmpty {
            super.pressesEnded(unhandled, with: event)
        }
    }

    override func pressesCancelled(_ presses: Set<UIPress>, with event: UIPressesEvent?) {
        pressesEnded(presses, with: event)
    }
}
