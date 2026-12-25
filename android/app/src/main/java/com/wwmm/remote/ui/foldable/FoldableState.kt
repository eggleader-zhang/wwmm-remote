package com.wwmm.remote.ui.foldable

import android.app.Activity
import android.content.Context
import android.content.ContextWrapper
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.runtime.staticCompositionLocalOf
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.unit.dp
import androidx.window.layout.FoldingFeature
import androidx.window.layout.WindowInfoTracker
import kotlin.math.roundToInt

/**
 * 纯数据铰链矩形（像素坐标，窗口坐标系）。
 *
 * 刻意不复用 `android.graphics.Rect`，确保 JVM 单元测试不依赖 Android stub 实现。
 */
data class HingeRect(
    val left: Int,
    val top: Int,
    val right: Int,
    val bottom: Int
)

/** 折叠铰链方向。 */
enum class HingeOrientation { HORIZONTAL, VERTICAL }

/** 折叠铰链状态。 */
enum class HingeState { FLAT, HALF_OPENED }

/** 窗口布局信息中与姿态判定相关的简化折叠特征。 */
data class HingeInfo(
    val bounds: HingeRect,
    val orientation: HingeOrientation,
    val state: HingeState,
    val isSeparating: Boolean
)

/**
 * 设备窗口姿态：
 * - [CompactPhone]：直板机或折叠屏合盖外屏（宽 < 600dp 或未展开）；
 * - [ExpandedFoldable]：折叠屏展开态或平板（宽 >= 600dp 且非半折横铰链）；
 * - [TabletopFoldable]：折叠屏半折悬停（HALF_OPENED + 水平铰链），自动切换“掌上笔记本”。
 */
sealed interface DevicePosture {
    data object CompactPhone : DevicePosture
    data object ExpandedFoldable : DevicePosture
    data class TabletopFoldable(
        val hingeBoundsPx: HingeRect,
        val hingeTopFraction: Float,
        val isSeparating: Boolean,
        // 阔折叠宽屏矮高态：宽高比 >= 1.28 或下半屏高度 < 310dp 时为 true。
        val isWideFoldable: Boolean = false,
        // 下半屏可用高度（dp），用于紧凑键盘/触控板布局判定。
        val lowerHeightDp: Float = 0f
    ) : DevicePosture
}

/** 展开态 / 平板的宽度阈值（dp）。 */
const val EXPANDED_WIDTH_DP = 600f

/** 阔折叠宽屏比例阈值：宽度 / 高度 >= 1.28 视为宽屏矮高形态。 */
const val WIDE_FOLDABLE_ASPECT_RATIO = 1.28f

/** 阔折叠矮高下限阈值（dp）：下半屏高度低于该值时启用紧凑布局。 */
const val WIDE_FOLDABLE_LOWER_HEIGHT_DP = 310f

/**
 * 通过 CompositionLocal 向远程桌面页面暴露“任意方向铰链是否处于半开态”。
 * 即使竖折呈 VERTICAL 铰链，只要物理铰链半开即返回 true。
 */
val LocalIsHalfOpenedAny = staticCompositionLocalOf { false }

/**
 * 纯函数：列表中只要存在半开（HALF_OPENED）状态的铰链即返回 true，
 * 不区分 VERTICAL / HORIZONTAL 方向，便于折叠屏自动横屏与掌上笔记本判定。
 */
fun isAnyHalfOpened(hinges: List<HingeInfo>): Boolean =
    hinges.any { it.state == HingeState.HALF_OPENED }

/**
 * 纯函数：判定是否进入阔折叠宽屏矮高状态。
 * - 传入有效 [heightDp] 时，宽度 / 高度 >= 1.28 判定为宽屏；
 * - 下半屏高度 [lowerHeightDp] 位于 (0, 310) dp 区间判定为矮高；
 * - 其余普通折叠屏/直板机返回 false。
 *
 * @param widthDp 当前窗口宽度（dp）
 * @param lowerHeightDp 下半屏可用高度（dp）；未知或非正数时不参与判定
 * @param heightDp 当前窗口高度（dp）；<= 0 时退化为仅按下半屏高度判定
 */
fun computeWideFoldableCompact(
    widthDp: Float,
    lowerHeightDp: Float = 0f,
    heightDp: Float = 0f
): Boolean {
    val wideAspect = heightDp > 0f && widthDp > 0f &&
        widthDp / heightDp >= WIDE_FOLDABLE_ASPECT_RATIO
    val shortLower = lowerHeightDp > 0f && lowerHeightDp < WIDE_FOLDABLE_LOWER_HEIGHT_DP
    return wideAspect || shortLower
}

/**
 * 纯函数姿态判定，供界面与 JVM 单元测试共用。
 *
 * @param widthDp 当前窗口宽度（dp）
 * @param heightDp 当前窗口高度（dp）
 * @param hinges 窗口内全部折叠特征
 * @param windowHeightPx 当前窗口高度（像素），用于计算铰链上沿占比；<=0 时按 0.5 兜底
 */
fun computePosture(
    widthDp: Float,
    heightDp: Float,
    hinges: List<HingeInfo> = emptyList(),
    windowHeightPx: Int = 0
): DevicePosture {
    // 直板机与折叠屏外屏：窗口宽度不足 600dp 时始终使用单栏布局。
    if (widthDp < EXPANDED_WIDTH_DP) return DevicePosture.CompactPhone
    val tabletop = hinges.firstOrNull { hinge ->
        hinge.state == HingeState.HALF_OPENED && hinge.orientation == HingeOrientation.HORIZONTAL
    }
    if (tabletop != null) {
        val fraction = if (windowHeightPx > 0) {
            (tabletop.bounds.top.toFloat() / windowHeightPx.toFloat()).coerceIn(0.15f, 0.85f)
        } else if (heightDp > 0f) {
            // 没有像素高度时退化为窗口内相对位置，仍保证判定结果稳定。
            (tabletop.bounds.top.toFloat() / (heightDp * 3f)).coerceIn(0.15f, 0.85f)
        } else {
            0.5f
        }
        // 下半屏可用高度按铰链上沿以下区域估算，并结合宽高比判定阔折叠矮高态。
        val lowerHeightDp = (heightDp * (1f - fraction)).coerceAtLeast(0f)
        val wideCompact = computeWideFoldableCompact(
            widthDp = widthDp,
            lowerHeightDp = lowerHeightDp,
            heightDp = heightDp
        )
        return DevicePosture.TabletopFoldable(
            hingeBoundsPx = tabletop.bounds,
            hingeTopFraction = fraction,
            isSeparating = tabletop.isSeparating,
            isWideFoldable = wideCompact,
            lowerHeightDp = lowerHeightDp
        )
    }
    // 垂直书本态半折与完全展开态均保持双栏 Master-Detail，不打断会话交互。
    return DevicePosture.ExpandedFoldable
}

/**
 * 计算半折姿态下铰链下沿占窗口高度的比例，用于在折痕下方布置操控台。
 * 若铰链像素信息不完整则回退为略大于上沿比例的保守值。
 */
fun tabletopHingeBottomFraction(posture: DevicePosture.TabletopFoldable): Float {
    val bounds = posture.hingeBoundsPx
    val topFraction = posture.hingeTopFraction
    if (bounds.top > 0 && bounds.bottom > bounds.top) {
        val ratio = bounds.bottom.toFloat() / bounds.top.toFloat()
        return (topFraction * ratio).coerceIn(topFraction, 0.92f)
    }
    return (topFraction + 0.03f).coerceIn(topFraction, 0.92f)
}

/** 将 AndroidX WindowManager 的 FoldingFeature 转为纯数据模型。 */
fun FoldingFeature.toHingeInfo(): HingeInfo {
    val orientation = when (this.orientation) {
        FoldingFeature.Orientation.HORIZONTAL -> HingeOrientation.HORIZONTAL
        else -> HingeOrientation.VERTICAL
    }
    val state = when (this.state) {
        FoldingFeature.State.HALF_OPENED -> HingeState.HALF_OPENED
        else -> HingeState.FLAT
    }
    return HingeInfo(
        bounds = HingeRect(bounds.left, bounds.top, bounds.right, bounds.bottom),
        orientation = orientation,
        state = state,
        isSeparating = isSeparating
    )
}

/** 从 Context 链中查找宿主 Activity，供 WindowInfoTracker 监听窗口布局。 */
tailrec fun Context.findActivity(): Activity? = when (this) {
    is Activity -> this
    is ContextWrapper -> baseContext.findActivity()
    else -> null
}

/**
 * 实时姿态提供器：监听 WindowInfoTracker 的 WindowLayoutInfo，并结合当前窗口约束计算 [DevicePosture]。
 * 使用 BoxWithConstraints 获取当前窗口实际宽高（dp），确保分屏/折叠/旋转时即时刷新。
 */
@Composable
fun DevicePostureProvider(
    modifier: Modifier = Modifier,
    content: @Composable (DevicePosture) -> Unit
) {
    val context = LocalContext.current
    val density = LocalDensity.current
    val activity = remember(context) { context.findActivity() }
    var hinges by remember { mutableStateOf<List<HingeInfo>>(emptyList()) }
    LaunchedEffect(activity) {
        val host = activity ?: return@LaunchedEffect
        runCatching {
            WindowInfoTracker.getOrCreate(context).windowLayoutInfo(host).collect { info ->
                hinges = info.displayFeatures
                    .filterIsInstance<FoldingFeature>()
                    .map { it.toHingeInfo() }
            }
        }
    }
    BoxWithConstraints(modifier = modifier.fillMaxSize()) {
        val widthDp = maxWidth.value
        val heightDp = maxHeight.value
        val windowHeightPx = with(density) { heightDp.dp.toPx() }.roundToInt()
        val posture = computePosture(
            widthDp = widthDp,
            heightDp = heightDp,
            hinges = hinges,
            windowHeightPx = windowHeightPx
        )
        // 只要任意方向铰链处于半开态即对外暴露 true，供自动横屏与底部面板联动使用。
        val isHalfOpenedAny = isAnyHalfOpened(hinges)
        CompositionLocalProvider(LocalIsHalfOpenedAny provides isHalfOpenedAny) {
            content(posture)
        }
    }
}
