import SwiftUI

/// 全屏远程桌面查看器（统一支持 iPhone 直板、iPad Magic Keyboard 与 iPhone Duo 半折悬停态）：
/// - 统一 `.ignoresSafeArea()` 视频与触控/虚拟光标/外接指针坐标系，避免安全区偏移；
/// - 移除双击四连击冗余手势，三态 pointerLockOverride 修复指针锁定按钮；
/// - 支持动态 120Hz ProMotion 帧率、远程 CapsLock 指示、Toast 轻提示与按协商能力展示菜单。
struct RemoteViewerView: View {
    @Environment(\.colorScheme) private var colorScheme
    @ObservedObject var controller: RemoteSessionController
    @ObservedObject var identityStore: DeviceIdentityStore
    @ObservedObject var hardwareInputMonitor: HardwareInputMonitor

    @State private var foldPosture: FoldPosture
    @State private var toolbarVisible = true
    @State private var showShortcutBar = false
    @State private var showTextInput = false
    @State private var textInput = ""
    @State private var lastDragLocation: CGPoint?
    @State private var pointerLockOverride: Bool?
    @State private var activePointerLockState = false

    init(
        controller: RemoteSessionController,
        identityStore: DeviceIdentityStore,
        hardwareInputMonitor: HardwareInputMonitor,
        initialFoldPosture: FoldPosture = .flat
    ) {
        self.controller = controller
        self.identityStore = identityStore
        self.hardwareInputMonitor = hardwareInputMonitor
        self._foldPosture = State(initialValue: initialFoldPosture)
    }

    private var palette: WwmmPalette { .resolve(colorScheme) }

    private var preferences: UserPreferences {
        identityStore.snapshotState.preferences
    }

    private var shouldLockPointer: Bool {
        let wantLock = pointerLockOverride ?? preferences.preferPointerLock
        return HardwareInputPolicy.shouldLockPointer(
            isViewing: controller.uiState.phase == .viewing,
            viewOnly: controller.uiState.viewOnly,
            hasHardwarePointer: hardwareInputMonitor.hasHardwarePointer,
            preferPointerLock: wantLock,
            userUnlockedManually: false
        )
    }

    private var hideVirtualControls: Bool {
        HardwareInputPolicy.shouldHideVirtualControls(
            hasHardwareInput: hardwareInputMonitor.hasAnyHardwareInput,
            autoHideEnabled: preferences.autoHideVirtualControlsWithHardwareInput
        )
    }

    private var showLocalCursor: Bool {
        HardwareInputPolicy.shouldShowLocalVirtualCursor(
            isViewing: controller.uiState.phase == .viewing,
            viewOnly: controller.uiState.viewOnly,
            touchMode: controller.uiState.touchMode,
            pointerLocked: activePointerLockState,
            hasHardwarePointer: hardwareInputMonitor.hasHardwarePointer
        )
    }

    private var useTabletopSplit: Bool {
        FoldableLayoutPolicy.shouldUseTabletopViewer(
            posture: foldPosture,
            viewOnly: controller.uiState.viewOnly,
            hasHardwareInput: hardwareInputMonitor.hasAnyHardwareInput,
            autoHideVirtualControls: preferences.autoHideVirtualControlsWithHardwareInput
        )
    }

    var body: some View {
        ZStack {
            Group {
                if controller.uiState.phase == .viewing && useTabletopSplit {
                    if #available(iOS 27.1, *) {
                        ArrangementView {
                            tabletopPrimaryVideoPane
                        } secondary: {
                            TabletopConsolePane(controller: controller, naturalScroll: preferences.naturalScroll)
                        }
                        .arrangementViewStyle(.split)
                    } else {
                        standardViewerBody
                    }
                } else {
                    standardViewerBody
                }
            }

            if let toast = controller.toastMessage, !toast.isEmpty {
                VStack {
                    Spacer()
                    Text(toast)
                        .font(.system(size: 13, weight: .medium))
                        .foregroundStyle(.white)
                        .padding(.horizontal, 14)
                        .padding(.vertical, 8)
                        .glassEffect(.regular, in: .capsule)
                        .environment(\.colorScheme, .dark)
                        .padding(.bottom, 76)
                }
                .allowsHitTesting(false)
                .transition(.opacity)
            }
        }
        .observeFoldPosture($foldPosture)
        .statusBarHidden(controller.uiState.phase == .viewing && !toolbarVisible && !useTabletopSplit)
        .task(id: controller.toastMessage) {
            guard let msg = controller.toastMessage else { return }
            try? await Task.sleep(nanoseconds: 3_000_000_000)
            guard !Task.isCancelled else { return }
            if controller.toastMessage == msg {
                controller.toastMessage = nil
            }
        }
        .onChange(of: controller.uiState.phase) { _, next in
            if next == .idle {
                showShortcutBar = false
                showTextInput = false
                pointerLockOverride = nil
                activePointerLockState = false
            } else if next == .viewing && hideVirtualControls {
                showShortcutBar = false
                showTextInput = false
                withAnimation(.easeInOut(duration: 0.2)) { toolbarVisible = false }
            }
        }
        .onChange(of: hardwareInputMonitor.hasAnyHardwareInput) { _, hasInput in
            if hasInput && preferences.autoHideVirtualControlsWithHardwareInput && controller.uiState.phase == .viewing {
                showShortcutBar = false
                showTextInput = false
                withAnimation(.easeInOut(duration: 0.2)) { toolbarVisible = false }
            }
        }
    }

    private var tabletopPrimaryVideoPane: some View {
        ZStack(alignment: .topTrailing) {
            Color(hex: 0x0C121D).ignoresSafeArea()
            GeometryReader { geo in
                ZStack {
                    MetalVideoView(frameStore: controller.frameStore, targetFrameRate: controller.uiState.stats.frameRate)
                    if showLocalCursor {
                        virtualCursor(in: geo.size)
                    }
                    // 半折悬停态仍挂载实体键盘监听，不拦截上半屏展示。
                    if hardwareInputMonitor.hasHardwareKeyboard && !controller.uiState.viewOnly {
                        HardwareInputSurface(
                            controller: controller,
                            active: true,
                            pointerLocked: false,
                            naturalScroll: preferences.naturalScroll,
                            onPointerLockChanged: { _ in }
                        )
                        .allowsHitTesting(false)
                    }
                }
            }
            HStack(spacing: 6) {
                Circle().fill(palette.online).frame(width: 7, height: 7)
                Text("悬停模式 · \(controller.uiState.stats.formatSummary())")
                    .font(.system(size: 11, weight: .medium, design: .monospaced))
                    .foregroundStyle(.white)
                    .lineLimit(1)
            }
            .padding(.horizontal, 12)
            .padding(.vertical, 6)
            .glassEffect(.clear.interactive(), in: .capsule)
            .environment(\.colorScheme, .dark)
            .padding(10)
        }
    }

    private var standardViewerBody: some View {
        ZStack {
            Color(hex: 0x0C121D).ignoresSafeArea()

            // 将 .ignoresSafeArea() 提升至共享 GeometryReader，保证视频画面、虚拟光标、触控手势与外接指针严格同坐标系。
            GeometryReader { geo in
                ZStack {
                    MetalVideoView(frameStore: controller.frameStore, targetFrameRate: controller.uiState.stats.frameRate)

                    if showLocalCursor {
                        virtualCursor(in: geo.size)
                    }

                    if controller.uiState.phase == .viewing && !controller.uiState.viewOnly {
                        gestureLayer(size: geo.size)
                            .allowsHitTesting(!activePointerLockState)

                        // 非锁定态下由 HardwareInputSurface 统一区分直接触控与外接指针，避免 hitTest 竞争吞首击。
                        HardwareInputSurface(
                            controller: controller,
                            active: controller.uiState.phase == .viewing && !controller.uiState.viewOnly,
                            pointerLocked: shouldLockPointer,
                            naturalScroll: preferences.naturalScroll,
                            onPointerLockChanged: { locked in
                                activePointerLockState = locked
                            }
                        )
                        .allowsHitTesting(hardwareInputMonitor.hasHardwarePointer || shouldLockPointer || activePointerLockState)
                    }
                }
            }
            .ignoresSafeArea()

            if controller.uiState.phase == .viewing {
                VStack {
                    if toolbarVisible {
                        topControlBar
                            .padding(.horizontal, 12)
                            .padding(.top, 8)
                    } else {
                        collapsedStatusPill
                            .padding(.top, 8)
                            .padding(.trailing, 12)
                    }

                    Spacer()

                    if showTextInput && !hideVirtualControls {
                        textInputBar
                            .padding(.horizontal, 12)
                            .padding(.bottom, 6)
                    }

                    if showShortcutBar && !controller.uiState.viewOnly && !hideVirtualControls {
                        shortcutBar
                            .padding(.horizontal, 12)
                            .padding(.bottom, 10)
                    }
                }
            } else {
                SessionOverlayView(controller: controller)
            }
        }
    }

    private var collapsedStatusPill: some View {
        HStack {
            Spacer()
            Button {
                withAnimation(.easeInOut(duration: 0.2)) { toolbarVisible = true }
            } label: {
                HStack(spacing: 6) {
                    Circle().fill(palette.online).frame(width: 7, height: 7)
                    if activePointerLockState {
                        Image(systemName: "scope")
                            .font(.system(size: 11, weight: .semibold))
                            .foregroundStyle(WwmmPalette.dark.accent)
                    } else if hardwareInputMonitor.hasHardwareKeyboard {
                        Image(systemName: "keyboard")
                            .font(.system(size: 11))
                            .foregroundStyle(.white.opacity(0.9))
                    }
                    Text(controller.uiState.stats.formatSummary())
                        .font(.system(size: 11, weight: .medium, design: .monospaced))
                        .foregroundStyle(.white)
                }
                .padding(.horizontal, 12)
                .padding(.vertical, 7)
                .glassEffect(.clear.interactive(), in: .capsule)
                .environment(\.colorScheme, .dark)
            }
        }
    }

    private func virtualCursor(in size: CGSize) -> some View {
        let rect = videoContentRect(containerSize: size, videoWidth: controller.uiState.videoWidth, videoHeight: controller.uiState.videoHeight)
        let x = rect.minX + rect.width * controller.cursorNormalized.x
        let y = rect.minY + rect.height * controller.cursorNormalized.y
        return Image(systemName: "cursorarrow")
            .font(.system(size: 18, weight: .bold))
            .foregroundStyle(.white)
            .shadow(color: .black.opacity(0.8), radius: 2)
            .position(x: x, y: y)
            .allowsHitTesting(false)
    }

    private func gestureLayer(size: CGSize) -> some View {
        Color.clear
            .contentShape(Rectangle())
            .gesture(
                DragGesture(minimumDistance: 0)
                    .onChanged { value in
                        if controller.uiState.touchMode == .trackpad {
                            if let last = lastDragLocation {
                                let dx = value.location.x - last.x
                                let dy = value.location.y - last.y
                                let rect = videoContentRect(
                                    containerSize: size,
                                    videoWidth: controller.uiState.videoWidth,
                                    videoHeight: controller.uiState.videoHeight
                                )
                                controller.moveCursorRelative(dx: dx * 1.4, dy: dy * 1.4, containerSize: rect.size)
                            }
                            lastDragLocation = value.location
                        } else if let pt = normalizedPoint(at: value.location, containerSize: size) {
                            controller.moveCursor(normalized: pt)
                        }
                    }
                    .onEnded { value in
                        let dist = hypot(value.translation.width, value.translation.height)
                        // 移除重复的 TapGesture(count: 2)，避免一次双击发送成四连击。
                        if dist < 8 {
                            if controller.uiState.touchMode == .directTouch {
                                if let pt = normalizedPoint(at: value.location, containerSize: size) {
                                    controller.sendMouseButton(down: true, button: 1, normalized: pt)
                                    controller.sendMouseButton(down: false, button: 1, normalized: pt)
                                }
                            } else {
                                controller.sendMouseButton(down: true, button: 1)
                                controller.sendMouseButton(down: false, button: 1)
                            }
                        }
                        lastDragLocation = nil
                    }
            )
    }

    private func normalizedPoint(at location: CGPoint, containerSize: CGSize) -> CGPoint? {
        let rect = videoContentRect(
            containerSize: containerSize,
            videoWidth: controller.uiState.videoWidth,
            videoHeight: controller.uiState.videoHeight
        )
        guard rect.contains(location) else { return nil }
        let nx = (location.x - rect.minX) / max(1, rect.width)
        let ny = (location.y - rect.minY) / max(1, rect.height)
        return CGPoint(x: max(0, min(1, nx)), y: max(0, min(1, ny)))
    }

    private var topControlBar: some View {
        GlassEffectContainer(spacing: 8) {
            HStack(spacing: 8) {
                Button {
                    controller.disconnect()
                } label: {
                    Image(systemName: "xmark")
                        .font(.system(size: 13, weight: .bold))
                        .foregroundStyle(.white)
                        .frame(width: 38, height: 38)
                        .glassEffect(.regular.tint(palette.dangerSolid).interactive(), in: .circle)
                }
                .accessibilityLabel("断开连接")

                VStack(alignment: .leading, spacing: 1) {
                    HStack(spacing: 6) {
                        Circle()
                            .fill(palette.online)
                            .frame(width: 7, height: 7)
                        Text(controller.uiState.deviceName)
                            .font(.system(size: 13, weight: .semibold))
                            .foregroundStyle(.white)
                            .lineLimit(1)
                        if controller.uiState.remoteCapsLock == true {
                            Text("CAPS")
                                .font(.system(size: 9, weight: .bold, design: .monospaced))
                                .foregroundStyle(.white)
                                .padding(.horizontal, 5)
                                .padding(.vertical, 1)
                                .background(WwmmPalette.dark.primary)
                                .clipShape(Capsule())
                        }
                        if hardwareInputMonitor.hasAnyHardwareInput {
                            Text(activePointerLockState ? "指针已锁定" : "键鼠已接管")
                                .font(.system(size: 10, weight: .semibold))
                                .foregroundStyle(WwmmPalette.dark.accent)
                                .padding(.horizontal, 6)
                                .padding(.vertical, 2)
                                .background(Color.white.opacity(0.14))
                                .clipShape(Capsule())
                        }
                    }
                    Text(controller.uiState.stats.formatSummary())
                        .font(.system(size: 10, design: .monospaced))
                        .foregroundStyle(.white.opacity(0.82))
                        .lineLimit(1)
                }
                .padding(.horizontal, 14)
                .frame(height: 38)
                .glassEffect(.regular, in: .capsule)

                Spacer(minLength: 4)

                HStack(spacing: 2) {
                    if !controller.uiState.viewOnly && hardwareInputMonitor.hasHardwarePointer {
                        Button {
                            pointerLockOverride = !activePointerLockState
                        } label: {
                            Image(systemName: activePointerLockState ? "lock.fill" : "lock.open")
                                .foregroundStyle(activePointerLockState ? WwmmPalette.dark.accent : .white)
                                .frame(width: 32, height: 32)
                        }
                        .accessibilityLabel(activePointerLockState ? "释放指针锁定" : "锁定指针")
                    }

                    if !controller.uiState.viewOnly && !hideVirtualControls {
                        Button {
                            showTextInput.toggle()
                        } label: {
                            Image(systemName: "character.cursor.ibeam")
                                .foregroundStyle(showTextInput ? WwmmPalette.dark.accent : .white)
                                .frame(width: 32, height: 32)
                        }

                        Button {
                            withAnimation { showShortcutBar.toggle() }
                        } label: {
                            Image(systemName: "keyboard")
                                .foregroundStyle(showShortcutBar ? WwmmPalette.dark.accent : .white)
                                .frame(width: 32, height: 32)
                        }
                    }

                    Menu {
                        if !controller.uiState.viewOnly {
                            Picker("触控模式", selection: Binding(
                                get: { controller.uiState.touchMode },
                                set: { controller.setTouchMode($0) }
                            )) {
                                ForEach(TouchMode.allCases) { m in Text(m.label).tag(m) }
                            }
                            if hardwareInputMonitor.hasHardwarePointer {
                                Button {
                                    pointerLockOverride = !activePointerLockState
                                } label: {
                                    Label(
                                        activePointerLockState ? "释放指针锁定" : "启用指针锁定",
                                        systemImage: activePointerLockState ? "lock.open" : "scope"
                                    )
                                }
                            }
                            Button {
                                controller.sendMouseButton(down: true, button: 2)
                                controller.sendMouseButton(down: false, button: 2)
                            } label: { Label("发送鼠标右键", systemImage: "computermouse") }
                        }

                        if controller.uiState.remoteDisplays.count > 1 {
                            Menu("切换显示器") {
                                ForEach(controller.uiState.remoteDisplays) { disp in
                                    Button {
                                        controller.chooseDisplay(disp.id)
                                    } label: {
                                        if controller.uiState.stats.selectedDisplayId == disp.id {
                                            Label(disp.name, systemImage: "checkmark")
                                        } else {
                                            Text(disp.name)
                                        }
                                    }
                                }
                            }
                        }

                        if !controller.uiState.viewOnly {
                            Menu("画质 (\(controller.uiState.stats.quality.label))") {
                                ForEach(VideoQuality.allCases) { q in
                                    Button {
                                        controller.setQuality(q)
                                    } label: {
                                        if controller.uiState.stats.quality == q {
                                            Label(q.label, systemImage: "checkmark")
                                        } else {
                                            Text(q.label)
                                        }
                                    }
                                }
                            }
                        }
                        if controller.uiState.frameRateSupported {
                            Menu("帧率 (\(controller.uiState.stats.frameRate) FPS)") {
                                ForEach(supportedFrameRates, id: \.self) { fps in
                                    Button {
                                        controller.setFrameRate(fps)
                                    } label: {
                                        if controller.uiState.stats.frameRate == fps {
                                            Label("\(fps) FPS", systemImage: "checkmark")
                                        } else {
                                            Text("\(fps) FPS")
                                        }
                                    }
                                }
                            }
                        }
                        if controller.uiState.hevcSupported {
                            Menu("视频编码 (\(controller.uiState.videoCodec.label))") {
                                Button("H.264") { controller.setVideoCodec(.h264) }
                                Button("H.265") { controller.setVideoCodec(.hevc) }
                            }
                        }
                        if controller.uiState.bitrateControlSupported {
                            Menu("码率上限 (\(bitrateLimitLabel(controller.uiState.bitrateLimitMbps)))") {
                                ForEach(supportedBitrateLimitsMbps, id: \.self) { mbps in
                                    Button(bitrateLimitLabel(mbps)) { controller.setBitrateLimitMbps(mbps) }
                                }
                            }
                        }

                        if controller.uiState.audioSupported {
                            Button {
                                controller.setAudioEnabled(!controller.uiState.stats.audioEnabled)
                            } label: {
                                Label(
                                    controller.uiState.stats.audioEnabled ? "关闭系统声音" : "开启系统声音",
                                    systemImage: controller.uiState.stats.audioEnabled ? "speaker.wave.2.fill" : "speaker.slash"
                                )
                            }
                        }

                        if !controller.uiState.viewOnly {
                            Button {
                                controller.lockRemoteScreen()
                            } label: {
                                Label("锁定远端屏幕", systemImage: "lock.display")
                            }
                        }

                        Button {
                            withAnimation(.easeInOut(duration: 0.2)) { toolbarVisible = false }
                        } label: {
                            Label("收起工具栏", systemImage: "eye.slash")
                        }
                    } label: {
                        Image(systemName: "slider.horizontal.3")
                            .foregroundStyle(.white)
                            .frame(width: 32, height: 32)
                    }
                }
                .padding(.horizontal, 6)
                .frame(height: 38)
                .glassEffect(.regular.interactive(), in: .capsule)
            }
        }
        .environment(\.colorScheme, .dark)
    }

    private var textInputBar: some View {
        HStack(spacing: 8) {
            TextField("输入文字发送到远端…", text: $textInput)
                .textFieldStyle(.roundedBorder)
                .onSubmit { flushTextInput() }
            Button("发送") { flushTextInput() }
                .buttonStyle(WwmmButtonStyle(kind: .primary, palette: .dark, compact: true))
                .disabled(textInput.isEmpty)
        }
        .padding(10)
        .wwmmGlassRounded(cornerRadius: 18)
        .environment(\.colorScheme, .dark)
    }

    private var shortcutBar: some View {
        let isMac = (controller.uiState.peerOs != DesktopOs.windows)
        let items: [(String, String)] = isMac
            ? [
                ("Esc", "Esc"), ("Tab", "Tab"), ("Enter", "Enter"), ("退格", "Backspace"),
                ("⌘C", "Cmd+C"), ("⌘V", "Cmd+V"), ("⌘X", "Cmd+X"), ("⌘Z", "Cmd+Z"),
                ("⌘A", "Cmd+A"), ("⌘S", "Cmd+S"), ("⌘Tab", "Cmd+Tab"),
                ("←", "Left"), ("↑", "Up"), ("↓", "Down"), ("→", "Right")
            ]
            : [
                ("Esc", "Esc"), ("Tab", "Tab"), ("Enter", "Enter"), ("退格", "Backspace"),
                ("Ctrl+C", "Ctrl+C"), ("Ctrl+V", "Ctrl+V"), ("Ctrl+X", "Ctrl+X"), ("Ctrl+Z", "Ctrl+Z"),
                ("Ctrl+A", "Ctrl+A"), ("Ctrl+S", "Ctrl+S"), ("Alt+Tab", "Alt+Tab"),
                ("←", "Left"), ("↑", "Up"), ("↓", "Down"), ("→", "Right")
            ]
        return ScrollView(.horizontal, showsIndicators: false) {
            GlassEffectContainer(spacing: 6) {
                HStack(spacing: 6) {
                    Button("右键") {
                        controller.sendMouseButton(down: true, button: 2)
                        controller.sendMouseButton(down: false, button: 2)
                    }
                    .shortcutChipStyle()

                    ForEach(items, id: \.1) { title, shortcut in
                        Button(title) {
                            controller.sendShortcut(shortcut)
                        }
                        .shortcutChipStyle()
                    }
                }
                .padding(.horizontal, 4)
            }
        }
        .padding(.vertical, 8)
        .padding(.horizontal, 8)
        .wwmmGlassRounded(cornerRadius: 18)
        .environment(\.colorScheme, .dark)
    }

    private func flushTextInput() {
        let value = textInput
        guard !value.isEmpty else { return }
        controller.sendText(value)
        textInput = ""
    }
}

private extension View {
    func shortcutChipStyle() -> some View {
        self
            .font(.system(size: 13, weight: .medium))
            .foregroundStyle(.white)
            .padding(.horizontal, 12)
            .padding(.vertical, 7)
            .glassEffect(.clear.interactive(), in: .capsule)
    }
}
