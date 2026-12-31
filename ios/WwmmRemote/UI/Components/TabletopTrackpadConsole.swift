import SwiftUI

/// 半折悬停态下半屏精准触控板控制台（对应 Penpot `iPhone Duo · 09`）：
/// - 大面积相对位移触控板（矮屏限制纵向增益，支持拖拽锁定）；
/// - 右侧独立垂直滚动条（支持自然滚动偏好与亚像素余数累积）；
/// - 底部左 / 中 / 右三颗按精确权重分配宽度的实体感鼠标按键。
struct TabletopTrackpadConsole: View {
    @Environment(\.colorScheme) private var colorScheme
    @ObservedObject var controller: RemoteSessionController
    var naturalScroll: Bool = true

    @State private var lastDragLocation: CGPoint?
    @State private var lastScrollY: CGFloat?
    @State private var scrollRemainderY: CGFloat = 0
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
            lastDragLocation = nil
            lastScrollY = nil
            scrollRemainderY = 0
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
                            .strokeBorder(dragLocked ? palette.primary : palette.border, lineWidth: dragLocked ? 1.5 : 1)
                    )

                VStack(spacing: 6) {
                    Image(systemName: dragLocked ? "lock.fill" : "hand.draw")
                        .font(.system(size: 24))
                        .foregroundStyle(dragLocked ? palette.accent : palette.muted.opacity(0.65))
                    Text(dragLocked ? "拖拽锁定中 · 移动选区或窗口" : "单指移动 · 轻点左键 · 右侧滑条滚动")
                        .font(.system(size: 12))
                        .foregroundStyle(palette.muted)
                }
                .allowsHitTesting(false)

                // 右上角拖拽锁定快捷开关（深色模式使用 palette.primary 保证白字对比度）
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
                            .foregroundStyle(dragLocked ? .white : palette.secondary)
                            .padding(.horizontal, 10)
                            .padding(.vertical, 6)
                            .glassEffect(.regular.tint(dragLocked ? palette.primary : nil).interactive(), in: .capsule)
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
                            // 矮屏保护：限制纵向归一化灵敏度，防止下半屏高度过小时光标飞蹿。
                            let effHeight = max(geo.size.height, geo.size.width * 0.5)
                            controller.moveCursorRelative(
                                dx: dx,
                                dy: dy,
                                containerSize: CGSize(width: geo.size.width, height: effHeight)
                            )
                        }
                        lastDragLocation = value.location
                    }
                    .onEnded { value in
                        let distance = hypot(value.translation.width, value.translation.height)
                        // 移除重复的 TapGesture(count: 2)，避免一次双击被发送成四连击。
                        if distance < 7 && !dragLocked {
                            controller.sendMouseButton(down: true, button: 1)
                            controller.sendMouseButton(down: false, button: 1)
                        }
                        lastDragLocation = nil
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
                        .strokeBorder(palette.border, lineWidth: 1)
                )
            VStack(spacing: 8) {
                Image(systemName: "chevron.up")
                    .font(.system(size: 11, weight: .semibold))
                    .foregroundStyle(palette.muted)
                Capsule()
                    .fill(palette.muted.opacity(0.35))
                    .frame(width: 4, height: 42)
                Image(systemName: "chevron.down")
                    .font(.system(size: 11, weight: .semibold))
                    .foregroundStyle(palette.muted)
            }
            .allowsHitTesting(false)
        }
        .frame(width: 44)
        .contentShape(RoundedRectangle(cornerRadius: 14, style: .continuous))
        .gesture(
            DragGesture(minimumDistance: 0)
                .onChanged { value in
                    if let lastY = lastScrollY {
                        scrollRemainderY += (value.location.y - lastY) * 2.2
                        let step = Int(scrollRemainderY.rounded(.towardZero))
                        if step != 0 {
                            scrollRemainderY -= CGFloat(step)
                            let resolved = InputEncoder.resolveScrollDelta(rawDx: 0, rawDy: step, naturalScroll: naturalScroll)
                            controller.sendWheel(dx: resolved.dx, dy: resolved.dy, pixels: true)
                        }
                    }
                    lastScrollY = value.location.y
                }
                .onEnded { _ in
                    lastScrollY = nil
                    scrollRemainderY = 0
                }
        )
        .accessibilityLabel("垂直滚动条")
    }

    private var mouseButtonsRow: some View {
        GeometryReader { geo in
            let spacing: CGFloat = 10
            let weights: [CGFloat] = [1.4, 0.7, 1.0]
            let totalWeight = weights.reduce(0, +)
            let usable = max(0, geo.size.width - spacing * 2)
            HStack(spacing: spacing) {
                mouseButton(title: "左键", button: 1)
                    .frame(width: usable * (weights[0] / totalWeight), height: geo.size.height)
                mouseButton(title: "中键", button: 3)
                    .frame(width: usable * (weights[1] / totalWeight), height: geo.size.height)
                mouseButton(title: "右键", button: 2)
                    .frame(width: usable * (weights[2] / totalWeight), height: geo.size.height)
            }
        }
        .frame(height: 50)
    }

    private func mouseButton(title: String, button: Int) -> some View {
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
                .foregroundStyle(palette.text)
                .frame(maxWidth: .infinity, maxHeight: .infinity)
                .background(palette.surface)
                .clipShape(RoundedRectangle(cornerRadius: 12, style: .continuous))
                .overlay(
                    RoundedRectangle(cornerRadius: 12, style: .continuous)
                        .strokeBorder(palette.border, lineWidth: 1)
                )
        }
    }
}
