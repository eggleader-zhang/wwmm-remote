import CoreGraphics
import SwiftUI

/// 折叠屏设备物理形态模型（iOS 26.0 通用，折痕/铰链传感器 API 需 iOS 27.1+，无私有 API）。
enum FoldPosture: Equatable {
    /// 直板手机、无折痕 iPad 或完全闭合的外屏。
    case flat
    /// 展开态存在垂直 `.division` 折痕（左导航 / 折痕隔离带 / 右内容）。
    case bookSplit(divisionFrame: CGRect)
    /// 半折悬停态存在水平 `.division` 折痕（上半屏画面 / 下半屏控制台）。
    case tabletop(divisionFrame: CGRect, angleDegrees: Double?)
}

/// 半折悬停态下半屏控制台标签。
enum TabletopConsoleTab: String, CaseIterable, Identifiable {
    case trackpad = "精准触控板"
    case desktopKeyboard = "5 行桌面键盘"

    var id: String { rawValue }
    var icon: String {
        switch self {
        case .trackpad: return "hand.draw"
        case .desktopKeyboard: return "keyboard"
        }
    }
}

/// 折叠屏布局判定纯函数集合（供真机传感器桥接与单元测试共同复用）。
enum FoldableLayoutPolicy {
    /// 根据容器尺寸、`.division` 折痕区域与铰链开合状态判定设备形态。
    static func classify(
        containerSize: CGSize,
        divisionFrames: [CGRect],
        hingeIsPartiallyOpen: Bool,
        hingeAngleDegrees: Double?
    ) -> FoldPosture {
        guard containerSize.width > 0, containerSize.height > 0 else { return .flat }
        let containerRect = CGRect(origin: .zero, size: containerSize)
        // 裁剪至容器边界并过滤无面积或噪音区域，避免返回未裁剪的越界折痕。
        let clippedFrames = divisionFrames.compactMap { frame -> CGRect? in
            let clipped = frame.intersection(containerRect)
            guard !clipped.isNull,
                  (clipped.width > 0 || clipped.height > 0),
                  max(clipped.width, clipped.height) > 20 else { return nil }
            return clipped
        }
        guard let division = clippedFrames.max(by: { max($0.width, $0.height) < max($1.width, $1.height) }) else {
            return .flat
        }

        let isHorizontalCrease = division.width > division.height
        if isHorizontalCrease {
            let angleInTabletopRange: Bool
            if let deg = hingeAngleDegrees {
                angleInTabletopRange = (45.0...155.0).contains(deg)
            } else {
                angleInTabletopRange = false
            }
            if hingeIsPartiallyOpen || angleInTabletopRange {
                return .tabletop(divisionFrame: division, angleDegrees: hingeAngleDegrees)
            }
            return .flat
        }

        // 垂直折痕须位于容器中部（25%..75%），避免贴边安全区误判为双栏分屏。
        let centerRatio = division.midX / containerSize.width
        if (0.25...0.75).contains(centerRatio) {
            return .bookSplit(divisionFrame: division)
        }
        return .flat
    }

    /// 计算展开态垂直折痕双栏的左栏、折痕隔离带与右栏宽度，保持隔离带紧贴真实物理折痕不发生偏移。
    static func bookColumnsWidth(
        containerWidth: CGFloat,
        divisionFrame: CGRect
    ) -> (leading: CGFloat, creaseGap: CGFloat, trailing: CGFloat) {
        let total = max(0, containerWidth)
        let crease = max(12, min(total, divisionFrame.width))
        let remaining = max(0, total - crease)
        var leading = max(0, min(remaining, divisionFrame.minX))
        var trailing = max(0, remaining - leading)
        let sum = leading + trailing
        if sum > 0 && abs(sum - remaining) > 0.5 {
            let ratio = leading / sum
            leading = remaining * ratio
            trailing = remaining - leading
        }
        return (leading, crease, trailing)
    }

    /// 判断远程桌面查看器是否应切换至半折悬停分屏控制台。
    static func shouldUseTabletopViewer(
        posture: FoldPosture,
        viewOnly: Bool,
        hasHardwareInput: Bool,
        autoHideVirtualControls: Bool
    ) -> Bool {
        guard case .tabletop = posture else { return false }
        guard !viewOnly else { return false }
        if hasHardwareInput && autoHideVirtualControls {
            return false
        }
        return true
    }
}

/// 在 SwiftUI 视图上订阅折叠屏折痕与铰链变化（低于 iOS 27.1 自动回退为 `.flat`）。
/// 使用 @ViewBuilder 替代 AnyView，保证视图树 diff 稳定性。
extension View {
    @ViewBuilder
    func observeFoldPosture(_ posture: Binding<FoldPosture>) -> some View {
        if #available(iOS 27.1, *) {
            modifier(FoldPostureObserverModifier(posture: posture))
        } else {
            self
        }
    }
}

@available(iOS 27.1, *)
private struct FoldPostureObserverModifier: ViewModifier {
    @Binding var posture: FoldPosture

    @State private var hingePartiallyOpen: Bool
    @State private var hingeAngleDegrees: Double?
    @State private var containerSize: CGSize = .zero
    @State private var divisionFrames: [CGRect] = []

    init(posture: Binding<FoldPosture>) {
        self._posture = posture
        // 依据初始 posture 预填充铰链状态，防止悬停态打开查看器时 onAppear 立即冲回 .flat。
        switch posture.wrappedValue {
        case .tabletop(let frame, let angle):
            self._hingePartiallyOpen = State(initialValue: true)
            self._hingeAngleDegrees = State(initialValue: angle)
            self._divisionFrames = State(initialValue: [frame])
        case .bookSplit(let frame):
            self._hingePartiallyOpen = State(initialValue: false)
            self._hingeAngleDegrees = State(initialValue: nil)
            self._divisionFrames = State(initialValue: [frame])
        case .flat:
            self._hingePartiallyOpen = State(initialValue: false)
            self._hingeAngleDegrees = State(initialValue: nil)
            self._divisionFrames = State(initialValue: [])
        }
    }

    func body(content: Content) -> some View {
        content
            .background(
                GeometryReader { proxy in
                    Color.clear
                        .onAppear {
                            updateGeometry(from: proxy)
                        }
                        .onChange(of: proxy.size) { _, _ in
                            updateGeometry(from: proxy)
                        }
                        .onChange(of: proxy.reservedRegions(kind: .division, options: .includeInactive)) { _, _ in
                            updateGeometry(from: proxy)
                        }
                }
            )
            .onHingeChange { _, newContext in
                if let hinge = newContext.hinge {
                    hingePartiallyOpen = (hinge.status == .partiallyOpen)
                    hingeAngleDegrees = hinge.angle.degrees
                } else {
                    hingePartiallyOpen = false
                    hingeAngleDegrees = nil
                }
                recomputePosture()
            }
    }

    private func updateGeometry(from proxy: GeometryProxy) {
        containerSize = proxy.size
        let active = proxy.reservedRegions(kind: .division).filter(\.isActive).map(\.frame)
        if !active.isEmpty {
            divisionFrames = active
        } else {
            divisionFrames = proxy.reservedRegions(kind: .division, options: .includeInactive).map(\.frame)
        }
        recomputePosture()
    }

    private func recomputePosture() {
        let next = FoldableLayoutPolicy.classify(
            containerSize: containerSize,
            divisionFrames: divisionFrames,
            hingeIsPartiallyOpen: hingePartiallyOpen,
            hingeAngleDegrees: hingeAngleDegrees
        )
        if posture != next {
            posture = next
        }
    }
}
