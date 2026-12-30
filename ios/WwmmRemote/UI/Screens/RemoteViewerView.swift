import SwiftUI

/// 全屏远程桌面查看器（对应 Penpot `iOS · 06` 横屏与竖屏自适应）：
/// - Metal 零拷贝 NV12 渲染；
/// - 触控板相对手势与直接触控手势切换；
/// - 可收起控制栏、显示器/画质/帧率/编码/码率上限调节、音频开关、系统输入法桥接与快捷键条。
struct RemoteViewerView: View {
    @Environment(\.colorScheme) private var colorScheme
    @ObservedObject var controller: RemoteSessionController

    @State private var toolbarVisible = true
    @State private var showShortcutBar = false
    @State private var showTextInput = false
    @State private var textInput = ""
    @State private var lastDragLocation: CGPoint?
    @State private var dragStartAt: Date?

    private var palette: WwmmPalette { .resolve(colorScheme) }

    var body: some View {
        ZStack {
            Color(hex: 0x0C121D).ignoresSafeArea()

            GeometryReader { geo in
                ZStack {
                    MetalVideoView(frameStore: controller.frameStore)
                        .ignoresSafeArea()

                    if !controller.uiState.viewOnly && controller.uiState.touchMode == .trackpad && controller.uiState.phase == .viewing {
                        virtualCursor(in: geo.size)
                    }

                    if controller.uiState.phase == .viewing && !controller.uiState.viewOnly {
                        gestureLayer(size: geo.size)
                    }
                }
            }

            if controller.uiState.phase == .viewing {
                VStack {
                    if toolbarVisible {
                        topControlBar
                            .padding(.horizontal, 12)
                            .padding(.top, 8)
                    } else {
                        HStack {
                            Spacer()
                            Button {
                                withAnimation(.easeInOut(duration: 0.2)) { toolbarVisible = true }
                            } label: {
                                HStack(spacing: 6) {
                                    Circle().fill(palette.online).frame(width: 7, height: 7)
                                    Text(controller.uiState.stats.formatSummary())
                                        .font(.system(size: 11, weight: .medium, design: .monospaced))
                                        .foregroundColor(.white)
                                }
                                .padding(.horizontal, 10)
                                .padding(.vertical, 6)
                                .background(Color.black.opacity(0.65))
                                .clipShape(Capsule())
                            }
                            .padding(.top, 8)
                            .padding(.trailing, 12)
                        }
                    }

                    Spacer()

                    if showTextInput {
                        textInputBar
                            .padding(.horizontal, 12)
                            .padding(.bottom, 6)
                    }

                    if showShortcutBar && !controller.uiState.viewOnly {
                        shortcutBar
                            .padding(.horizontal, 12)
                            .padding(.bottom, 10)
                    }
                }
            } else {
                SessionOverlayView(controller: controller)
            }
        }
        .statusBarHidden(controller.uiState.phase == .viewing && !toolbarVisible)
        .onChange(of: controller.uiState.phase) { _, next in
            if next == .idle {
                showShortcutBar = false
                showTextInput = false
            }
        }
    }

    private func virtualCursor(in size: CGSize) -> some View {
        let rect = videoContentRect(containerSize: size, videoWidth: controller.uiState.videoWidth, videoHeight: controller.uiState.videoHeight)
        let x = rect.minX + rect.width * controller.cursorNormalized.x
        let y = rect.minY + rect.height * controller.cursorNormalized.y
        return Image(systemName: "cursorarrow")
            .font(.system(size: 18, weight: .bold))
            .foregroundColor(.white)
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
                                controller.moveCursorRelative(dx: dx * 1.4, dy: dy * 1.4, containerSize: size)
                            } else {
                                dragStartAt = Date()
                            }
                            lastDragLocation = value.location
                        } else {
                            let pt = normalizedPoint(at: value.location, containerSize: size)
                            if dragStartAt == nil {
                                dragStartAt = Date()
                                controller.moveCursor(normalized: pt)
                            } else {
                                controller.moveCursor(normalized: pt)
                            }
                        }
                    }
                    .onEnded { value in
                        let dist = hypot(value.translation.width, value.translation.height)
                        let isTap = dist < 8
                        if isTap {
                            if controller.uiState.touchMode == .directTouch {
                                let pt = normalizedPoint(at: value.location, containerSize: size)
                                controller.sendMouseButton(down: true, button: 1, normalized: pt)
                                controller.sendMouseButton(down: false, button: 1, normalized: pt)
                            } else {
                                controller.sendMouseButton(down: true, button: 1)
                                controller.sendMouseButton(down: false, button: 1)
                            }
                        }
                        lastDragLocation = nil
                        dragStartAt = nil
                    }
            )
            .simultaneousGesture(
                TapGesture(count: 2).onEnded {
                    controller.sendMouseButton(down: true, button: 1)
                    controller.sendMouseButton(down: false, button: 1)
                    controller.sendMouseButton(down: true, button: 1)
                    controller.sendMouseButton(down: false, button: 1)
                }
            )
    }

    private func normalizedPoint(at location: CGPoint, containerSize: CGSize) -> CGPoint {
        let rect = videoContentRect(
            containerSize: containerSize,
            videoWidth: controller.uiState.videoWidth,
            videoHeight: controller.uiState.videoHeight
        )
        let nx = (location.x - rect.minX) / max(1, rect.width)
        let ny = (location.y - rect.minY) / max(1, rect.height)
        return CGPoint(x: max(0, min(1, nx)), y: max(0, min(1, ny)))
    }

    private var topControlBar: some View {
        HStack(spacing: 8) {
            Button {
                controller.disconnect()
            } label: {
                Image(systemName: "xmark")
                    .foregroundColor(.white)
                    .frame(width: 30, height: 30)
                    .background(Color.red.opacity(0.75))
                    .clipShape(Circle())
            }

            VStack(alignment: .leading, spacing: 1) {
                Text(controller.uiState.deviceName)
                    .font(.system(size: 13, weight: .semibold))
                    .foregroundColor(.white)
                    .lineLimit(1)
                Text(controller.uiState.stats.formatSummary())
                    .font(.system(size: 10, design: .monospaced))
                    .foregroundColor(.white.opacity(0.82))
                    .lineLimit(1)
            }

            Spacer()

            if !controller.uiState.viewOnly {
                Button {
                    showTextInput.toggle()
                } label: {
                    Image(systemName: "character.cursor.ibeam")
                        .foregroundColor(showTextInput ? palette.accent : .white)
                }
                .padding(6)

                Button {
                    withAnimation { showShortcutBar.toggle() }
                } label: {
                    Image(systemName: "keyboard")
                        .foregroundColor(showShortcutBar ? palette.accent : .white)
                }
                .padding(6)
            }

            Menu {
                // 触控模式
                if !controller.uiState.viewOnly {
                    Picker("触控模式", selection: Binding(
                        get: { controller.uiState.touchMode },
                        set: { controller.setTouchMode($0) }
                    )) {
                        ForEach(TouchMode.allCases) { m in Text(m.label).tag(m) }
                    }
                    Button {
                        controller.sendMouseButton(down: true, button: 2)
                        controller.sendMouseButton(down: false, button: 2)
                    } label: { Label("发送鼠标右键", systemImage: "computermouse") }
                }

                // 显示器切换
                if controller.uiState.remoteDisplays.count > 1 {
                    Menu("切换显示器") {
                        ForEach(controller.uiState.remoteDisplays) { disp in
                            Button(disp.name) { controller.chooseDisplay(disp.id) }
                        }
                    }
                }

                // 画质 / 帧率 / 编码 / 码率
                Menu("画质 (\(controller.uiState.stats.quality.label))") {
                    ForEach(VideoQuality.allCases) { q in
                        Button(q.label) { controller.setQuality(q) }
                    }
                }
                Menu("帧率 (\(controller.uiState.stats.frameRate) FPS)") {
                    ForEach(supportedFrameRates, id: \.self) { fps in
                        Button("\(fps) FPS") { controller.setFrameRate(fps) }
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

                // 音频开关
                Button {
                    controller.setAudioEnabled(!controller.uiState.stats.audioEnabled)
                } label: {
                    Label(
                        controller.uiState.stats.audioEnabled ? "关闭系统声音" : "开启系统声音",
                        systemImage: controller.uiState.stats.audioEnabled ? "speaker.wave.2.fill" : "speaker.slash"
                    )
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
                    .foregroundColor(.white)
                    .padding(6)
            }
        }
        .padding(.horizontal, 12)
        .padding(.vertical, 8)
        .background(Color.black.opacity(0.68))
        .clipShape(RoundedRectangle(cornerRadius: 14, style: .continuous))
    }

    private var textInputBar: some View {
        HStack(spacing: 8) {
            TextField("输入文字发送到远端…", text: $textInput)
                .textFieldStyle(.roundedBorder)
                .onSubmit { flushTextInput() }
            Button("发送") { flushTextInput() }
                .buttonStyle(WwmmButtonStyle(kind: .primary, palette: palette, compact: true))
                .disabled(textInput.isEmpty)
        }
        .padding(8)
        .background(Color.black.opacity(0.75))
        .clipShape(RoundedRectangle(cornerRadius: 12, style: .continuous))
    }

    private var shortcutBar: some View {
        let items: [(String, String)] = [
            ("Esc", "Esc"),
            ("Tab", "Tab"),
            ("Enter", "Enter"),
            ("退格", "Backspace"),
            ("⌘C", "Cmd+C"),
            ("⌘V", "Cmd+V"),
            ("⌘Z", "Cmd+Z"),
            ("Ctrl+C", "Ctrl+C"),
            ("Ctrl+V", "Ctrl+V"),
            ("Alt+Tab", "Alt+Tab"),
            ("←", "Left"),
            ("↑", "Up"),
            ("↓", "Down"),
            ("→", "Right")
        ]
        return ScrollView(.horizontal, showsIndicators: false) {
            HStack(spacing: 8) {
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
        .padding(.vertical, 8)
        .padding(.horizontal, 6)
        .background(Color.black.opacity(0.72))
        .clipShape(RoundedRectangle(cornerRadius: 12, style: .continuous))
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
            .foregroundColor(.white)
            .padding(.horizontal, 11)
            .padding(.vertical, 7)
            .background(Color.white.opacity(0.16))
            .clipShape(RoundedRectangle(cornerRadius: 8, style: .continuous))
    }
}
