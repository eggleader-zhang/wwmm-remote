import GameController
import SwiftUI
import UIKit

/// iPadOS 硬件键鼠与指针锁定（prefersPointerLocked）原生承载层。
/// - 锁定态：通过 GCMouse 读取相对位移、左右/中/侧键与滚轮，监听真实 UIPointerLockState；
/// - 非锁定态：通过 UIHoverGestureRecognizer、支持拖拽与修饰键的间接点击手势及滚轮适配 Magic Keyboard 触控板；
/// - 实体键盘：维护 8 位 heldModifiers 状态并通过 pressesBegan / pressesEnded / pressesCancelled 透传 USB HID 按键；
/// - 生命周期：绑定当前 windowScene 激活/失活通知与 GCMouse 断开通知，恢复前台自动重绑外设与第一响应者。
struct HardwareInputSurface: UIViewControllerRepresentable {
    let controller: RemoteSessionController
    let active: Bool
    let pointerLocked: Bool
    let naturalScroll: Bool
    let onPointerLockChanged: (Bool) -> Void

    func makeUIViewController(context: Context) -> HardwareInputViewController {
        let vc = HardwareInputViewController()
        vc.controller = controller
        vc.onPointerLockChanged = onPointerLockChanged
        vc.updateState(active: active, pointerLocked: pointerLocked, naturalScroll: naturalScroll)
        return vc
    }

    func updateUIViewController(_ uiViewController: HardwareInputViewController, context: Context) {
        uiViewController.controller = controller
        uiViewController.onPointerLockChanged = onPointerLockChanged
        uiViewController.updateState(active: active, pointerLocked: pointerLocked, naturalScroll: naturalScroll)
    }
}

/// 承载视图：仅负责在挂入 window 后触发恢复输入与外设重绑。
private final class HardwareInputHostView: UIView {
    var onDidMoveToWindow: (() -> Void)?

    override func didMoveToWindow() {
        super.didMoveToWindow()
        if window != nil {
            onDidMoveToWindow?()
        }
    }
}

final class HardwareInputViewController: UIViewController, UIGestureRecognizerDelegate {
    weak var controller: RemoteSessionController?
    var onPointerLockChanged: ((Bool) -> Void)?

    private var inputActive = false
    private var wantPointerLock = false
    private var naturalScroll = true
    private var attachedMouse: GCMouseInput?
    private var heldModifiers = 0
    private var scrollRemainderX: CGFloat = 0
    private var scrollRemainderY: CGFloat = 0
    private var lastDirectDragLocation: CGPoint?
    private var directDragStartLocation: CGPoint?
    private var directTapRecognizer: UITapGestureRecognizer?
    private var directPanRecognizer: UIPanGestureRecognizer?
    private var observers: [NSObjectProtocol] = []
    private var lastReportedLocked: Bool?

    override var canBecomeFirstResponder: Bool { inputActive }

    override var prefersPointerLocked: Bool {
        inputActive && wantPointerLock
    }

    override func loadView() {
        let rootView = HardwareInputHostView()
        rootView.onDidMoveToWindow = { [weak self] in
            self?.restoreInputIfNeeded()
        }
        view = rootView
    }

    override func viewDidLoad() {
        super.viewDidLoad()
        view.backgroundColor = .clear
        view.isOpaque = false
        setupRecognizers()
        registerNotifications()
    }

    override func viewDidAppear(_ animated: Bool) {
        super.viewDidAppear(animated)
        restoreInputIfNeeded()
    }

    override func viewWillDisappear(_ animated: Bool) {
        super.viewWillDisappear(animated)
        resetHeldInput()
        detachMouseHandlers()
    }

    deinit {
        detachMouseHandlers()
        for token in observers {
            NotificationCenter.default.removeObserver(token)
        }
    }

    private func registerNotifications() {
        let nc = NotificationCenter.default
        observers.append(nc.addObserver(forName: UIScene.willDeactivateNotification, object: nil, queue: .main) { [weak self] note in
            guard let self = self, self.matchesScene(note.object) else { return }
            self.resetHeldInput()
            self.detachMouseHandlers()
            self.reportActualPointerLock(false)
        })
        observers.append(nc.addObserver(forName: UIScene.didActivateNotification, object: nil, queue: .main) { [weak self] note in
            guard let self = self, self.matchesScene(note.object) else { return }
            self.restoreInputIfNeeded()
        })
        observers.append(nc.addObserver(forName: .GCMouseDidConnect, object: nil, queue: .main) { [weak self] _ in
            guard let self = self,
                  self.view.window?.windowScene?.activationState == .foregroundActive else { return }
            self.syncMouseHandlers()
        })
        observers.append(nc.addObserver(forName: .GCMouseDidDisconnect, object: nil, queue: .main) { [weak self] note in
            guard let self = self else { return }
            if let disconnected = note.object as? GCMouse, disconnected.mouseInput === self.attachedMouse {
                self.detachMouseHandlers()
            }
            self.syncMouseHandlers()
        })
        observers.append(nc.addObserver(forName: UIPointerLockState.didChangeNotification, object: nil, queue: .main) { [weak self] note in
            // 严格按 UIPointerLockState.h 约定从 userInfo[UIPointerLockState.sceneUserInfoKey] 取场景匹配。
            guard let self = self,
                  let scene = note.userInfo?[UIPointerLockState.sceneUserInfoKey] as? UIScene,
                  self.matchesScene(scene) else { return }
            let actual = self.view.window?.windowScene?.pointerLockState?.isLocked ?? false
            self.reportActualPointerLock(actual)
        })
    }

    private func matchesScene(_ object: Any?) -> Bool {
        guard let myScene = view.window?.windowScene,
              let objScene = object as? UIScene else { return false }
        return myScene === objScene
    }

    private func restoreInputIfNeeded() {
        guard inputActive else { return }
        if isViewLoaded && view.window != nil && !isFirstResponder {
            becomeFirstResponder()
        }
        setNeedsUpdateOfPrefersPointerLocked()
        syncMouseHandlers()
        let actual = view.window?.windowScene?.pointerLockState?.isLocked ?? false
        reportActualPointerLock(actual)
    }

    private func resetHeldInput() {
        heldModifiers = 0
        scrollRemainderX = 0
        scrollRemainderY = 0
        controller?.sendReset()
    }

    private func reportActualPointerLock(_ locked: Bool) {
        guard lastReportedLocked != locked else { return }
        lastReportedLocked = locked
        // 异步回传状态，严禁在 updateUIViewController 内同步修改 SwiftUI @State。
        DispatchQueue.main.async { [weak self] in
            self?.onPointerLockChanged?(locked)
        }
    }

    func updateState(active: Bool, pointerLocked: Bool, naturalScroll: Bool) {
        self.naturalScroll = naturalScroll
        let changed = (inputActive != active) || (wantPointerLock != pointerLocked)
        inputActive = active
        wantPointerLock = pointerLocked
        if active && !changed {
            // 关闭文本输入框/菜单后确保重新拿回第一响应者。
            if isViewLoaded && view.window != nil && !isFirstResponder {
                becomeFirstResponder()
            }
            return
        }
        if active {
            if isViewLoaded && view.window != nil && !isFirstResponder {
                becomeFirstResponder()
            }
        } else {
            resetHeldInput()
            if isFirstResponder { resignFirstResponder() }
        }
        setNeedsUpdateOfPrefersPointerLocked()
        syncMouseHandlers()
        // 未挂入 windowScene 前绝不乐观假定指针锁定已成功。
        let actual = view.window?.windowScene?.pointerLockState?.isLocked ?? false
        reportActualPointerLock(actual)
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

        // 非锁定态间接指针左键按住拖拽（用于拖动窗口/框选文字）。
        let indirectDrag = UIPanGestureRecognizer(target: self, action: #selector(handleIndirectDrag(_:)))
        indirectDrag.allowedTouchTypes = [NSNumber(value: UITouch.TouchType.indirectPointer.rawValue)]
        indirectDrag.minimumNumberOfTouches = 1
        indirectDrag.maximumNumberOfTouches = 1
        indirectDrag.delegate = self
        view.addGestureRecognizer(indirectDrag)

        let scroll = UIPanGestureRecognizer(target: self, action: #selector(handleScroll(_:)))
        scroll.allowedTouchTypes = []
        scroll.allowedScrollTypesMask = [.continuous, .discrete]
        view.addGestureRecognizer(scroll)

        // 非锁定态下直接处理手指/Apple Pencil 触控，避免 hitTest 阶段 event.allTouches 为空导致吞首击。
        let directTouchTypes = [
            NSNumber(value: UITouch.TouchType.direct.rawValue),
            NSNumber(value: UITouch.TouchType.pencil.rawValue)
        ]
        let directTap = UITapGestureRecognizer(target: self, action: #selector(handleDirectTap(_:)))
        directTap.allowedTouchTypes = directTouchTypes
        directTap.delegate = self
        view.addGestureRecognizer(directTap)
        self.directTapRecognizer = directTap

        let directPan = UIPanGestureRecognizer(target: self, action: #selector(handleDirectPan(_:)))
        directPan.allowedTouchTypes = directTouchTypes
        directPan.minimumNumberOfTouches = 1
        directPan.maximumNumberOfTouches = 1
        directPan.delegate = self
        view.addGestureRecognizer(directPan)
        self.directPanRecognizer = directPan
    }

    func gestureRecognizer(_ gestureRecognizer: UIGestureRecognizer, shouldReceive touch: UITouch) -> Bool {
        if gestureRecognizer === directTapRecognizer || gestureRecognizer === directPanRecognizer {
            return inputActive && !wantPointerLock && (touch.type == .direct || touch.type == .pencil)
        }
        return true
    }

    func gestureRecognizer(_ gestureRecognizer: UIGestureRecognizer, shouldReceive event: UIEvent) -> Bool {
        // 仅在按下主按键（左键）时触发间接指针拖拽，避免右键/中键拖动误发送左键。
        if gestureRecognizer is UIPanGestureRecognizer,
           gestureRecognizer.allowedTouchTypes.contains(NSNumber(value: UITouch.TouchType.indirectPointer.rawValue)) {
            return event.buttonMask.isEmpty || event.buttonMask.contains(.primary)
        }
        return true
    }

    @objc private func handleDirectTap(_ recognizer: UITapGestureRecognizer) {
        guard inputActive, !wantPointerLock, let ctrl = controller else { return }
        if ctrl.uiState.touchMode == .trackpad {
            ctrl.sendMouseButton(down: true, button: 1)
            ctrl.sendMouseButton(down: false, button: 1)
        } else if let norm = normalizedPoint(at: recognizer.location(in: view), clampOutside: false) {
            ctrl.moveCursor(normalized: norm)
            ctrl.sendMouseButton(down: true, button: 1, normalized: norm)
            ctrl.sendMouseButton(down: false, button: 1, normalized: norm)
        }
    }

    @objc private func handleDirectPan(_ recognizer: UIPanGestureRecognizer) {
        guard inputActive, !wantPointerLock, let ctrl = controller else { return }
        let loc = recognizer.location(in: view)
        if ctrl.uiState.touchMode == .trackpad {
            switch recognizer.state {
            case .began:
                lastDirectDragLocation = loc
                directDragStartLocation = loc
            case .changed:
                if let last = lastDirectDragLocation {
                    let rect = videoContentRect(
                        containerSize: view.bounds.size,
                        videoWidth: ctrl.uiState.videoWidth,
                        videoHeight: ctrl.uiState.videoHeight
                    )
                    ctrl.moveCursorRelative(dx: (loc.x - last.x) * 1.4, dy: (loc.y - last.y) * 1.4, containerSize: rect.size)
                }
                lastDirectDragLocation = loc
            case .ended, .cancelled, .failed:
                if let start = directDragStartLocation, hypot(loc.x - start.x, loc.y - start.y) < 6 {
                    ctrl.sendMouseButton(down: true, button: 1)
                    ctrl.sendMouseButton(down: false, button: 1)
                }
                lastDirectDragLocation = nil
                directDragStartLocation = nil
            default:
                break
            }
        } else {
            guard let norm = normalizedPoint(at: loc, clampOutside: recognizer.state != .began) else { return }
            switch recognizer.state {
            case .began:
                ctrl.moveCursor(normalized: norm)
                ctrl.sendMouseButton(down: true, button: 1, normalized: norm)
            case .changed:
                ctrl.moveCursor(normalized: norm)
            case .ended, .cancelled, .failed:
                ctrl.sendMouseButton(down: false, button: 1, normalized: norm)
            default:
                break
            }
        }
    }

    @objc private func handleIndirectDrag(_ recognizer: UIPanGestureRecognizer) {
        guard inputActive, !wantPointerLock, let ctrl = controller else { return }
        guard let norm = normalizedPoint(at: recognizer.location(in: view), clampOutside: recognizer.state != .began) else { return }
        let mods = modifierMask(from: recognizer.modifierFlags)
        switch recognizer.state {
        case .began:
            ctrl.sendMouseButton(down: true, button: 1, mods: mods, normalized: norm)
        case .changed:
            ctrl.moveCursor(normalized: norm)
        case .ended, .cancelled, .failed:
            ctrl.sendMouseButton(down: false, button: 1, mods: mods, normalized: norm)
        default:
            break
        }
    }

    @objc private func handleHover(_ recognizer: UIHoverGestureRecognizer) {
        guard inputActive, !wantPointerLock, let ctrl = controller else { return }
        guard let norm = normalizedPoint(at: recognizer.location(in: view), clampOutside: false) else { return }
        ctrl.moveCursor(normalized: norm)
    }

    @objc private func handleLeftClick(_ recognizer: UITapGestureRecognizer) {
        guard inputActive, !wantPointerLock, let ctrl = controller else { return }
        guard let norm = normalizedPoint(at: recognizer.location(in: view), clampOutside: false) else { return }
        let mods = modifierMask(from: recognizer.modifierFlags)
        ctrl.sendMouseButton(down: true, button: 1, mods: mods, normalized: norm)
        ctrl.sendMouseButton(down: false, button: 1, mods: mods, normalized: norm)
    }

    @objc private func handleRightClick(_ recognizer: UITapGestureRecognizer) {
        guard inputActive, !wantPointerLock, let ctrl = controller else { return }
        guard let norm = normalizedPoint(at: recognizer.location(in: view), clampOutside: false) else { return }
        let mods = modifierMask(from: recognizer.modifierFlags)
        ctrl.sendMouseButton(down: true, button: 2, mods: mods, normalized: norm)
        ctrl.sendMouseButton(down: false, button: 2, mods: mods, normalized: norm)
    }

    @objc private func handleScroll(_ recognizer: UIPanGestureRecognizer) {
        guard inputActive, !wantPointerLock, let ctrl = controller else { return }
        let delta = recognizer.translation(in: view)
        recognizer.setTranslation(.zero, in: view)
        // 累积亚像素滚动余数，避免慢速双指滚动被丢弃。
        scrollRemainderX += delta.x
        scrollRemainderY += delta.y
        let rawDx = Int(scrollRemainderX.rounded(.towardZero))
        let rawDy = Int(scrollRemainderY.rounded(.towardZero))
        scrollRemainderX -= CGFloat(rawDx)
        scrollRemainderY -= CGFloat(rawDy)
        guard rawDx != 0 || rawDy != 0 else { return }
        let resolved = InputEncoder.resolveScrollDelta(rawDx: rawDx, rawDy: rawDy, naturalScroll: naturalScroll)
        let mods = modifierMask(from: recognizer.modifierFlags)
        ctrl.sendWheel(dx: resolved.dx, dy: resolved.dy, pixels: true, mods: mods)
    }

    private func modifierMask(from flags: UIKeyModifierFlags) -> Int {
        HardwareKeyboardMapper.modifierMask(
            control: flags.contains(.control),
            shift: flags.contains(.shift),
            alternate: flags.contains(.alternate),
            command: flags.contains(.command)
        )
    }

    private func normalizedPoint(at location: CGPoint, clampOutside: Bool) -> CGPoint? {
        guard let ctrl = controller else { return nil }
        let rect = videoContentRect(
            containerSize: view.bounds.size,
            videoWidth: ctrl.uiState.videoWidth,
            videoHeight: ctrl.uiState.videoHeight
        )
        if !clampOutside && !rect.contains(location) {
            return nil
        }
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
        guard let mouse = GCMouse.current ?? GCMouse.mice().first,
              let mouseInput = mouse.mouseInput else {
            detachMouseHandlers()
            return
        }
        if attachedMouse === mouseInput { return }
        detachMouseHandlers()
        mouse.handlerQueue = .main
        attachedMouse = mouseInput

        mouseInput.mouseMovedHandler = { [weak self] _, deltaX, deltaY in
            guard let self = self, self.inputActive && self.wantPointerLock, let ctrl = self.controller else { return }
            let rect = videoContentRect(
                containerSize: self.view.bounds.size,
                videoWidth: ctrl.uiState.videoWidth,
                videoHeight: ctrl.uiState.videoHeight
            )
            // 使用真实视频绘制区域归一化，避免黑边造成 X/Y 轴灵敏度不等比；GCMouse Y+ 向上需取反。
            ctrl.moveCursorRelative(dx: CGFloat(deltaX), dy: CGFloat(-deltaY), containerSize: rect.size)
        }
        mouseInput.leftButton.pressedChangedHandler = { [weak self] _, _, pressed in
            guard let self = self, self.inputActive && self.wantPointerLock else { return }
            self.controller?.sendMouseButton(down: pressed, button: 1, mods: self.heldModifiers)
        }
        mouseInput.rightButton?.pressedChangedHandler = { [weak self] _, _, pressed in
            guard let self = self, self.inputActive && self.wantPointerLock else { return }
            self.controller?.sendMouseButton(down: pressed, button: 2, mods: self.heldModifiers)
        }
        mouseInput.middleButton?.pressedChangedHandler = { [weak self] _, _, pressed in
            guard let self = self, self.inputActive && self.wantPointerLock else { return }
            self.controller?.sendMouseButton(down: pressed, button: 3, mods: self.heldModifiers)
        }
        if let aux = mouseInput.auxiliaryButtons {
            if aux.count > 0 {
                aux[0].pressedChangedHandler = { [weak self] _, _, pressed in
                    guard let self = self, self.inputActive && self.wantPointerLock else { return }
                    self.controller?.sendMouseButton(down: pressed, button: 4, mods: self.heldModifiers)
                }
            }
            if aux.count > 1 {
                aux[1].pressedChangedHandler = { [weak self] _, _, pressed in
                    guard let self = self, self.inputActive && self.wantPointerLock else { return }
                    self.controller?.sendMouseButton(down: pressed, button: 5, mods: self.heldModifiers)
                }
            }
        }
        mouseInput.scroll.valueChangedHandler = { [weak self] _, xValue, yValue in
            guard let self = self, self.inputActive && self.wantPointerLock else { return }
            let rawDx = Int((xValue * 4).rounded())
            let rawDy = Int((yValue * 4).rounded())
            if rawDx != 0 || rawDy != 0 {
                let resolved = InputEncoder.resolveScrollDelta(rawDx: rawDx, rawDy: rawDy, naturalScroll: self.naturalScroll)
                self.controller?.sendWheel(dx: resolved.dx, dy: resolved.dy, pixels: true, mods: self.heldModifiers)
            }
        }
    }

    private func detachMouseHandlers() {
        guard let mouseInput = attachedMouse else { return }
        mouseInput.mouseMovedHandler = nil
        mouseInput.leftButton.pressedChangedHandler = nil
        mouseInput.rightButton?.pressedChangedHandler = nil
        mouseInput.middleButton?.pressedChangedHandler = nil
        mouseInput.auxiliaryButtons?.forEach { $0.pressedChangedHandler = nil }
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
                peerOs: ctrl.uiState.peerOs,
                down: true
               ) {
                heldModifiers = mapped.mods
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
        let unhandled = handleKeyReleases(presses)
        if !unhandled.isEmpty {
            super.pressesEnded(unhandled, with: event)
        }
    }

    override func pressesCancelled(_ presses: Set<UIPress>, with event: UIPressesEvent?) {
        let unhandled = handleKeyReleases(presses)
        if !unhandled.isEmpty {
            super.pressesCancelled(unhandled, with: event)
        }
    }

    private func handleKeyReleases(_ presses: Set<UIPress>) -> Set<UIPress> {
        guard inputActive, let ctrl = controller else { return presses }
        var unhandled = Set<UIPress>()
        for press in presses {
            if let key = press.key,
               let mapped = HardwareKeyboardMapper.map(
                usageCode: Int(key.keyCode.rawValue),
                modifierFlags: key.modifierFlags,
                peerOs: ctrl.uiState.peerOs,
                down: false
               ) {
                heldModifiers = mapped.mods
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
        return unhandled
    }
}
