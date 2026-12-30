import SwiftUI

/// 半折悬停态下半屏精准触控板控制台（对应 Penpot `iPhone Duo · 09`）：
/// - 大面积相对位移触控板，支持拖拽锁定；
/// - 右侧独立垂直滚动条；
/// - 底部左 / 中 / 右三颗宽大实体感鼠标按键。
struct TabletopTrackpadConsole: View {
    @Environment(\.colorScheme) private var colorScheme
    @ObservedObject var controller: RemoteSessionController

    @State private var lastDragLocation: CGPoint?
    @State private var lastScrollY: CGFloat?
    @State private var dragLocked = false

    private var palette: WwmmPalette { .resolve(colorScheme) }

    var body: some View {
        VStack(spacing: 10) {
            HStack(spacing: 10) {
                trackpadArea
                verticalScrollStrip
            }
            .frame(maxHeight: .infinity)

            mouseButtonsRow
        }
        .padding(.horizontal, 12)
        .padding(.bottom, 12)
        .onDisappear {
            if dragLocked {
                dragLocked = false
                controller.sendMouseButton(down: false, button: 1)
            }
        }
    }

    private var trackpadArea: some View {
        GeometryReader { geo in
            ZStack {
                RoundedRectangle(cornerRadius: 16, style: .continuous)
                    .fill(palette.surface)
                    .overlay(
                        RoundedRectangle(cornerRadius: 16, style: .continuous)
                            .stroke(dragLocked ? palette.accent : palette.border, lineWidth: dragLocked ? 1.5 : 1)
                    )

                VStack(spacing: 6) {
                    Image(systemName: dragLocked ? "lock.fill" : "hand.draw")
                        .font(.system(size: 24))
                        .foregroundColor(dragLocked ? palette.accent : palette.muted.opacity(0.65))
                    Text(dragLocked ? "拖拽锁定中 · 移动选区或窗口" : "单指移动 · 轻点左键 · 右侧滑条滚动")
                        .font(.system(size: 12))
                        .foregroundColor(palette.muted)
                }
                .allowsHitTesting(false)

                // 右上角拖拽锁定快捷开关
                VStack {
                    HStack {
                        Spacer()
                        Button {
                            dragLocked.toggle()
                            controller.sendMouseButton(down: dragLocked, button: 1)
                        } label: {
                            HStack(spacing: 4) {
                                Image(systemName: dragLocked ? "lock.fill" : "lock.open")
                                Text("拖拽")
                            }
                            .font(.system(size: 11, weight: .semibold))
                            .foregroundColor(dragLocked ? .white : palette.secondary)
                            .padding(.horizontal, 9)
                            .padding(.vertical, 5)
                            .background(dragLocked ? palette.accent : palette.button)
                            .clipShape(Capsule())
                        }
                        .padding(10)
                    }
                    Spacer()
                }
            }
            .contentShape(RoundedRectangle(cornerRadius: 16, style: .continuous))
            .gesture(
                DragGesture(minimumDistance: 0)
                    .onChanged { value in
                        if let last = lastDragLocation {
                            let dx = (value.location.x - last.x) * 1.55
                            let dy = (value.location.y - last.y) * 1.55
                            controller.moveCursorRelative(dx: dx, dy: dy, containerSize: geo.size)
                        }
                        lastDragLocation = value.location
                    }
                    .onEnded { value in
                        let distance = hypot(value.translation.width, value.translation.height)
                        if distance < 7 && !dragLocked {
                            controller.sendMouseButton(down: true, button: 1)
                            controller.sendMouseButton(down: false, button: 1)
                        }
                        lastDragLocation = nil
                    }
            )
            .simultaneousGesture(
                TapGesture(count: 2).onEnded {
                    guard !dragLocked else { return }
                    controller.sendMouseButton(down: true, button: 1)
                    controller.sendMouseButton(down: false, button: 1)
                    controller.sendMouseButton(down: true, button: 1)
                    controller.sendMouseButton(down: false, button: 1)
                }
            )
        }
    }

    private var verticalScrollStrip: some View {
        ZStack {
            RoundedRectangle(cornerRadius: 14, style: .continuous)
                .fill(palette.button)
                .overlay(
                    RoundedRectangle(cornerRadius: 14, style: .continuous)
                        .stroke(palette.border, lineWidth: 1)
                )
            VStack(spacing: 8) {
                Image(systemName: "chevron.up")
                    .font(.system(size: 11, weight: .semibold))
                    .foregroundColor(palette.muted)
                Capsule()
                    .fill(palette.muted.opacity(0.35))
                    .frame(width: 4, height: 42)
                Image(systemName: "chevron.down")
                    .font(.system(size: 11, weight: .semibold))
                    .foregroundColor(palette.muted)
            }
            .allowsHitTesting(false)
        }
        .frame(width: 44)
        .contentShape(RoundedRectangle(cornerRadius: 14, style: .continuous))
        .gesture(
            DragGesture(minimumDistance: 0)
                .onChanged { value in
                    if let lastY = lastScrollY {
                        let dy = (value.location.y - lastY) * 2.2
                        if abs(dy) >= 1 {
                            controller.sendWheel(dx: 0, dy: Int(dy.rounded()), pixels: true)
                        }
                    }
                    lastScrollY = value.location.y
                }
                .onEnded { _ in
                    lastScrollY = nil
                }
        )
        .accessibilityLabel("垂直滚动条")
    }

    private var mouseButtonsRow: some View {
        HStack(spacing: 10) {
            mouseButton(title: "左键", button: 1, weight: 1.4)
            mouseButton(title: "中键", button: 3, weight: 0.7)
            mouseButton(title: "右键", button: 2, weight: 1.0)
        }
        .frame(height: 50)
    }

    private func mouseButton(title: String, button: Int, weight: CGFloat) -> some View {
        Button {
            if button == 1 && dragLocked {
                dragLocked = false
                controller.sendMouseButton(down: false, button: 1)
            } else {
                controller.sendMouseButton(down: true, button: button)
                controller.sendMouseButton(down: false, button: button)
            }
        } label: {
            Text(title)
                .font(.system(size: 14, weight: .semibold))
                .foregroundColor(palette.text)
                .frame(maxWidth: .infinity, maxHeight: .infinity)
                .background(palette.surface)
                .overlay(
                    RoundedRectangle(cornerRadius: 12, style: .continuous)
                        .stroke(palette.border, lineWidth: 1)
                )
                .clipShape(RoundedRectangle(cornerRadius: 12, style: .continuous))
        }
        .frame(maxWidth: .infinity)
        .layoutPriority(Double(weight))
    }
}
