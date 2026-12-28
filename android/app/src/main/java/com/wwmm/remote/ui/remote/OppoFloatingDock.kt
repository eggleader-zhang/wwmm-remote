package com.wwmm.remote.ui.remote

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.detectDragGestures
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.Keyboard
import androidx.compose.material.icons.rounded.Mouse
import androidx.compose.material.icons.rounded.TouchApp
import androidx.compose.material3.Icon
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.IntSize
import androidx.compose.ui.unit.dp
import kotlin.math.roundToInt

/** 悬浮胶囊 Dock 尺寸常量（dp）。 */
private val DOCK_HEIGHT_DP = 52.dp
private val DOCK_BUTTON_SIZE_DP = 40.dp
private val DOCK_HORIZONTAL_PADDING_DP = 6.dp
private val DOCK_BUTTON_GAP_DP = 4.dp
// 4 颗 40dp 按钮 + 3 段 4dp 间距 + 左右各 6dp 内边距 = 184dp。
private val DOCK_WIDTH_DP = 184.dp

/**
 * 右下角 OPPO 风格毛玻璃悬浮胶囊 Dock：
 * - 高 52dp 深半透明底 #1A1D24（约 88% 不透明度）+ 细白高光描边，可自由拖拽并自动吸附最近边缘安全区；
 * - 内置 4 颗 40dp 圆形纯矢量按钮：鼠标开关、键盘、触控板、更多（⋮ 打开右侧控制中心侧边栏）；
 * - 激活态填充亮蓝 #1E80FF；全部图标均使用 Compose 矢量图标 / Canvas 绘制，绝不使用 emoji。
 */
@Composable
fun OppoFloatingDock(
    containerSize: IntSize,
    mouseEnabled: Boolean,
    keyboardActive: Boolean,
    trackpadActive: Boolean,
    drawerOpen: Boolean,
    onToggleMouse: () -> Unit,
    onToggleKeyboard: () -> Unit,
    onToggleTrackpad: () -> Unit,
    onToggleMore: () -> Unit,
    modifier: Modifier = Modifier,
    rightInsetPx: Float = 0f
) {
    if (containerSize.width <= 0 || containerSize.height <= 0) return
    val density = LocalDensity.current
    val margin = with(density) { 12.dp.toPx() }
    val dockWidthPx = with(density) {
        DOCK_WIDTH_DP.toPx()
    }
    val dockHeightPx = with(density) { DOCK_HEIGHT_DP.toPx() }
    val maxX = (containerSize.width - dockWidthPx - margin - rightInsetPx).coerceAtLeast(margin)
    val maxY = (containerSize.height - dockHeightPx - margin).coerceAtLeast(margin)

    fun clamp(position: Offset): Offset = Offset(
        position.x.coerceIn(margin, maxX),
        position.y.coerceIn(margin, maxY)
    )

    // 松手后吸附到最近的左/右/上/下边缘安全区。
    fun snap(position: Offset): Offset {
        val clamped = clamp(position)
        val distanceLeft = clamped.x - margin
        val distanceRight = maxX - clamped.x
        val distanceTop = clamped.y - margin
        val distanceBottom = maxY - clamped.y
        val minDistance = minOf(distanceLeft, distanceRight, distanceTop, distanceBottom)
        return when (minDistance) {
            distanceLeft -> Offset(margin, clamped.y)
            distanceRight -> Offset(maxX, clamped.y)
            distanceTop -> Offset(clamped.x, margin)
            else -> Offset(clamped.x, maxY)
        }
    }

    // 未拖动时始终贴合当前右下角。面板收起、旋转或系统导航区变化都不保留旧像素位置。
    var position by remember { mutableStateOf<Offset?>(null) }
    var wasInset by remember { mutableStateOf(false) }
    LaunchedEffect(containerSize, rightInsetPx) {
        val existing = position
        val insetActive = rightInsetPx > 0f
        position = when {
            existing == null -> null
            insetActive -> clamp(Offset(maxX, existing.y))
            wasInset -> snap(existing)
            else -> clamp(existing)
        }
        wasInset = insetActive
    }
    val currentPosition = position ?: Offset(maxX, maxY)

    val currentToggleMouse by rememberUpdatedState(onToggleMouse)
    val currentToggleKeyboard by rememberUpdatedState(onToggleKeyboard)
    val currentToggleTrackpad by rememberUpdatedState(onToggleTrackpad)
    val currentToggleMore by rememberUpdatedState(onToggleMore)

    Box(modifier = modifier.fillMaxSize()) {
        Row(
            modifier = Modifier
                .offset { IntOffset(currentPosition.x.roundToInt(), currentPosition.y.roundToInt()) }
                .width(DOCK_WIDTH_DP)
                .height(DOCK_HEIGHT_DP)
                .clip(RoundedCornerShape(999.dp))
                .background(OppoConsolePalette.DockBg)
                .border(1.dp, OppoConsolePalette.DockHighlight, RoundedCornerShape(999.dp))
                .pointerInput(containerSize, rightInsetPx) {
                    detectDragGestures(
                        onDrag = { change, dragAmount ->
                            change.consume()
                            position = clamp((position ?: currentPosition) + dragAmount)
                        },
                        onDragEnd = {
                            position = position?.let { snap(it) }
                        },
                        onDragCancel = {
                            position = position?.let { snap(it) }
                        }
                    )
                }
                .padding(horizontal = DOCK_HORIZONTAL_PADDING_DP),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(DOCK_BUTTON_GAP_DP)
        ) {
            DockCircleButton(
                icon = Icons.Rounded.Mouse,
                contentDescription = if (mouseEnabled) "隐藏半透明拟物鼠标" else "显示半透明拟物鼠标",
                active = mouseEnabled,
                onClick = { currentToggleMouse() }
            )
            DockCircleButton(
                icon = Icons.Rounded.Keyboard,
                contentDescription = "打开或收起电脑键盘面板",
                active = keyboardActive,
                onClick = { currentToggleKeyboard() }
            )
            DockCircleButton(
                icon = Icons.Rounded.TouchApp,
                contentDescription = "打开或收起触控板面板",
                active = trackpadActive,
                onClick = { currentToggleTrackpad() }
            )
            // 更多（⋮）：展开/收起右侧远程控制中心侧边栏。
            Box(
                modifier = Modifier
                    .size(DOCK_BUTTON_SIZE_DP)
                    .clip(CircleShape)
                    .background(if (drawerOpen) OppoConsolePalette.AccentBlue else Color.Transparent)
                    .clickable { currentToggleMore() },
                contentAlignment = Alignment.Center
            ) {
                MoreDotsVector(
                    tint = Color.White,
                    modifier = Modifier.size(18.dp)
                )
            }
        }
    }
}

/** Dock 内单颗 40dp 圆形纯矢量按钮（激活态填充亮蓝）。 */
@Composable
private fun DockCircleButton(
    icon: ImageVector,
    contentDescription: String,
    active: Boolean,
    onClick: () -> Unit
) {
    Box(
        modifier = Modifier
            .size(DOCK_BUTTON_SIZE_DP)
            .clip(CircleShape)
            .background(if (active) OppoConsolePalette.AccentBlue else Color.Transparent)
            .clickable(onClick = onClick),
        contentAlignment = Alignment.Center
    ) {
        Icon(
            imageVector = icon,
            contentDescription = contentDescription,
            tint = Color.White,
            modifier = Modifier.size(21.dp)
        )
    }
}
