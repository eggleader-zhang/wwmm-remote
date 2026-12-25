package com.wwmm.remote.ui.remote

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.awaitEachGesture
import androidx.compose.foundation.gestures.awaitFirstDown
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.hapticfeedback.HapticFeedbackType
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalHapticFeedback
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.wwmm.remote.core.HidKeys
import kotlinx.coroutines.coroutineScope
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch

/** 底部统一控制台四个面板模式。 */
enum class BottomConsoleMode(val label: String) {
    COMPUTER_KEYBOARD("电脑键盘"),
    PHONE_KEYBOARD("手机键盘"),
    TRACKPAD("触控板"),
    SHORTCUTS("快捷键")
}

/** 纯矢量方向键箭头方向。 */
enum class VectorArrowDirection { UP, DOWN, LEFT, RIGHT }

/** OPPO 风格底部控制台统一顶栏色板。 */
object OppoConsolePalette {
    val PanelBg = Color(0xFF0E1014)
    val TopBarBg = Color(0xFF14161B)
    val TabSelected = Color(0xFF1E80FF)
    val TabUnselected = Color(0xFF23252A)
    val TextPrimary = Color(0xFFF2F4F7)
    val TextSecondary = Color(0xFFA7ADB8)
    val KeyboardWell = Color(0xFF08090B)
    val KeyTop = Color(0xFF292D34)
    val KeyMiddle = Color(0xFF1F2228)
    val KeyBottom = Color(0xFF17191E)
    val KeyBorder = Color(0xFF464C58)
    val KeyHighlight = Color(0xFFE8EEF8)
    val AccentBlue = Color(0xFF1E80FF)
    val CapsGreen = Color(0xFF34C759)
    val DockBg = Color(0xE01A1D24)
    val DockHighlight = Color(0x40FFFFFF)
}

/**
 * 底部统一控制台顶栏：
 * - 左侧 4 枚胶囊切换 电脑键盘 / 手机键盘 / 触控板 / 快捷键；
 * - 右侧 4 枚纯白矢量三角方向键（支持点按与长按连发）+ 最右矢量 ⌄ 收起面板；
 * - 阔折叠矮高屏紧凑模式下高度收至 38dp 并缩小内边距与字号。
 */
@Composable
fun BottomConsoleTopBar(
    mode: BottomConsoleMode,
    onSelectMode: (BottomConsoleMode) -> Unit,
    onArrowPress: (Int) -> Unit,
    onCollapse: () -> Unit,
    modifier: Modifier = Modifier,
    compact: Boolean = false
) {
    val barHeight = if (compact) 38.dp else 46.dp
    val horizontalPadding = if (compact) 5.dp else 8.dp
    val tabTextSize = if (compact) 9.sp else 10.sp
    val tabVerticalPadding = if (compact) 4.dp else 6.dp
    Row(
        modifier = modifier
            .fillMaxWidth()
            .height(barHeight)
            .background(OppoConsolePalette.TopBarBg)
            .padding(horizontal = horizontalPadding),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(if (compact) 3.dp else 5.dp)
    ) {
        // 左侧 4 枚模式切换胶囊
        Row(
            modifier = Modifier.weight(1f),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(if (compact) 3.dp else 5.dp)
        ) {
            BottomConsoleMode.entries.forEach { item ->
                val selected = item == mode
                Box(
                    modifier = Modifier
                        .weight(1f)
                        .clip(RoundedCornerShape(999.dp))
                        .background(
                            if (selected) OppoConsolePalette.TabSelected
                            else OppoConsolePalette.TabUnselected
                        )
                        .then(
                            if (selected) {
                                Modifier.border(
                                    1.dp,
                                    Color(0x66FFFFFF),
                                    RoundedCornerShape(999.dp)
                                )
                            } else {
                                Modifier
                            }
                        )
                        .clickable { onSelectMode(item) }
                        .padding(vertical = tabVerticalPadding),
                    contentAlignment = Alignment.Center
                ) {
                    Text(
                        text = item.label,
                        color = if (selected) Color.White else OppoConsolePalette.TextSecondary,
                        fontSize = tabTextSize,
                        fontWeight = if (selected) FontWeight.SemiBold else FontWeight.Normal,
                        maxLines = 1
                    )
                }
            }
        }
        // 右侧纯白矢量方向键（点按 + 长按连发）
        ArrowRepeatButton(
            direction = VectorArrowDirection.UP,
            usage = HidKeys.KEY_UP,
            compact = compact,
            onArrowPress = onArrowPress
        )
        ArrowRepeatButton(
            direction = VectorArrowDirection.DOWN,
            usage = HidKeys.KEY_DOWN,
            compact = compact,
            onArrowPress = onArrowPress
        )
        ArrowRepeatButton(
            direction = VectorArrowDirection.LEFT,
            usage = HidKeys.KEY_LEFT,
            compact = compact,
            onArrowPress = onArrowPress
        )
        ArrowRepeatButton(
            direction = VectorArrowDirection.RIGHT,
            usage = HidKeys.KEY_RIGHT,
            compact = compact,
            onArrowPress = onArrowPress
        )
        // 最右矢量 ⌄ 收起面板按钮
        Box(
            modifier = Modifier
                .size(if (compact) 28.dp else 32.dp)
                .clip(CircleShape)
                .background(Color(0xFF23252A))
                .clickable(onClick = onCollapse)
                .semantics { contentDescription = "收起底部面板" },
            contentAlignment = Alignment.Center
        ) {
            CollapseChevron(
                tint = Color.White,
                modifier = Modifier.size(if (compact) 14.dp else 16.dp)
            )
        }
    }
}

/** 支持点按与长按连发的方向键按钮。 */
@Composable
private fun ArrowRepeatButton(
    direction: VectorArrowDirection,
    usage: Int,
    compact: Boolean,
    onArrowPress: (Int) -> Unit
) {
    val haptic = LocalHapticFeedback.current
    val currentOnPress by rememberUpdatedState(onArrowPress)
    Box(
        modifier = Modifier
            .size(if (compact) 28.dp else 32.dp)
            .clip(CircleShape)
            .background(Color(0xFF23252A))
            .semantics { contentDescription = "方向键" }
            .pointerInput(usage) {
                coroutineScope {
                    awaitEachGesture {
                        val down = awaitFirstDown(requireUnconsumed = false)
                        down.consume()
                        haptic.performHapticFeedback(HapticFeedbackType.LongPress)
                        currentOnPress(usage)
                        val repeatJob = launch {
                            // 长按约 380ms 后开始以 75ms 间隔连续发送方向键。
                            delay(380)
                            while (true) {
                                currentOnPress(usage)
                                delay(75)
                            }
                        }
                        try {
                            while (true) {
                                val event = awaitPointerEvent()
                                if (event.changes.none { it.pressed }) break
                            }
                        } finally {
                            repeatJob.cancel()
                        }
                    }
                }
            },
        contentAlignment = Alignment.Center
    ) {
        TriangleVector(
            direction = direction,
            tint = Color.White,
            modifier = Modifier.size(if (compact) 10.dp else 12.dp)
        )
    }
}

/** 纯矢量三角方向图标（Canvas Path 绘制，绝不使用 emoji）。 */
@Composable
fun TriangleVector(
    direction: VectorArrowDirection,
    tint: Color,
    modifier: Modifier = Modifier
) {
    Canvas(modifier = modifier) {
        val w = size.width
        val h = size.height
        val path = Path().apply {
            when (direction) {
                VectorArrowDirection.UP -> {
                    moveTo(w / 2f, 0f)
                    lineTo(w, h)
                    lineTo(0f, h)
                    close()
                }
                VectorArrowDirection.DOWN -> {
                    moveTo(0f, 0f)
                    lineTo(w, 0f)
                    lineTo(w / 2f, h)
                    close()
                }
                VectorArrowDirection.LEFT -> {
                    moveTo(0f, h / 2f)
                    lineTo(w, 0f)
                    lineTo(w, h)
                    close()
                }
                VectorArrowDirection.RIGHT -> {
                    moveTo(w, h / 2f)
                    lineTo(0f, 0f)
                    lineTo(0f, h)
                    close()
                }
            }
        }
        drawPath(path = path, color = tint)
    }
}

/** 纯矢量 ⌄ 收起箭头。 */
@Composable
fun CollapseChevron(tint: Color, modifier: Modifier = Modifier) {
    Canvas(modifier = modifier) {
        val w = size.width
        val h = size.height
        val path = Path().apply {
            moveTo(w * 0.15f, h * 0.35f)
            lineTo(w * 0.5f, h * 0.7f)
            lineTo(w * 0.85f, h * 0.35f)
        }
        drawPath(
            path = path,
            color = tint,
            style = Stroke(width = (size.minDimension * 0.16f).coerceAtLeast(1.5f), cap = StrokeCap.Round)
        )
    }
}

/** 纯矢量 ⋮ 更多按钮图标。 */
@Composable
fun MoreDotsVector(tint: Color, modifier: Modifier = Modifier) {
    Canvas(modifier = modifier) {
        val r = size.minDimension * 0.11f
        val cx = size.width / 2f
        val positions = listOf(size.height * 0.2f, size.height * 0.5f, size.height * 0.8f)
        positions.forEach { cy ->
            drawCircle(color = tint, radius = r, center = Offset(cx, cy))
        }
    }
}
