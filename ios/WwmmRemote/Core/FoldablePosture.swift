import CoreGraphics
import SwiftUI

/// 折叠屏设备物理形态模型（iOS 17+ 通用，无私有 API）。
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
        // 过滤无面积或越出容器边界的噪音区域。
        let validFrames = divisionFrames.filter { frame in
            let clipped = frame.intersection(containerRect)
            return !clipped.isNull && (clipped.width > 0 || clipped.height > 0) && max(clipped.width, clipped.height) > 20
        }
        guard let division = validFrames.max(by: { max($0.width, $0.height) < max($1.width, $1.height) }) else {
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

    /// 计算展开态垂直折痕双栏的左栏、折痕隔离带与右栏宽度，确保极窄屏幕不出现负值或溢出。
    static func bookColumnsWidth(
        containerWidth: CGFloat,
        divisionFrame: CGRect
    ) -> (leading: CGFloat, creaseGap: CGFloat, trailing: CGFloat) {
        let total = max(0, containerWidth)
        let crease = max(12, min(total, divisionFrame.width))
        let remaining = max(0, total - crease)
        var leading = max(0, divisionFrame.minX)
        var trailing = max(0, total - divisionFrame.maxX)
        let sum = leading + trailing
        if sum > 0 && abs(sum - remaining) > 0.5 {
            let ratio = leading / sum
            leading = remaining * ratio
            trailing = remaining - leading
        } else if sum == 0 {
            leading = remaining * 0.5
            trailing = remaining - leading
        }
        if remaining >= 400 {
            let minPane: CGFloat = 200
            if leading < minPane {
                leading = minPane
                trailing = remaining - leading
            } else if trailing < minPane {
                trailing = minPane
                leading = remaining - trailing
            }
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
extension View {
    func observeFoldPosture(_ posture: Binding<FoldPosture>) -> some View {
        if #available(iOS 27.1, *) {
            return AnyView(modifier(FoldPostureObserverModifier(posture: posture)))
        } else {
            return AnyView(self)
        }
    }
}

@available(iOS 27.1, *)
private struct FoldPostureObserverModifier: ViewModifier {
    @Binding var posture: FoldPosture

    @State private var hingePartiallyOpen = false
    @State private var hingeAngleDegrees: Double?
    @State private var containerSize: CGSize = .zero
    @State private var divisionFrames: [CGRect] = []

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
                        .onChange(of: proxy.reservedRegions(kind: .division)) { _, _ in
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
            // 某些模拟器/系统过渡帧下 active 尚未切换，结合 hinge 状态兼容读取全部 division 区域。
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
