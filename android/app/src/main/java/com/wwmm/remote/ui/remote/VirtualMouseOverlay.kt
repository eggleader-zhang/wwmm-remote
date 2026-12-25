package com.wwmm.remote.ui.remote

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.gestures.awaitEachGesture
import androidx.compose.foundation.gestures.awaitFirstDown
import androidx.compose.foundation.gestures.detectDragGestures
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.IntSize
import androidx.compose.ui.unit.dp
import com.wwmm.remote.ui.input.RemotePointerState
import kotlinx.coroutines.coroutineScope
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlin.math.roundToInt

/** 拟物鼠标尺寸常量（dp）：宽 86 × 高 166。 */
private val MOUSE_WIDTH_DP = 86.dp
private val MOUSE_HALF_WIDTH_DP = 43.dp
private val MOUSE_HEIGHT_DP = 166.dp
private val MOUSE_TOP_BUTTON_HEIGHT_DP = 72.dp

/**
 * 半透明磨砂拟物虚拟鼠标（1:1 复刻 OPPO 互联风格）：
 * - 约 86 × 166dp，顶部左右键分栏 + 微妙白线分割 + 中央竖条胶囊滚轮 +
 *   中下部三条抓握横纹机身 + 左上方白边黑箭头指针；
 * - 拖动机身：移动鼠标组件并同步发送远端相对光标移动；
 * - 左键半区：单击/双击左键、长按按住拖动（松手抬起左键）；
 * - 右键半区：轻点发送远端右键点击；
 * - 中央滚轮区：上下/左右滑动发送平滑滚轮，轻点发送中键（button = 2）。
 */
@Composable
fun VirtualMouseOverlay(
    containerSize: IntSize,
    pointerState: RemotePointerState,
    modifier: Modifier = Modifier
) {
    if (containerSize.width <= 0 || containerSize.height <= 0) return
    val density = LocalDensity.current
    val scope = rememberCoroutineScope()
    val mouseWidthPx = with(density) { MOUSE_WIDTH_DP.toPx() }
    val mouseHeightPx = with(density) { MOUSE_HEIGHT_DP.toPx() }
    val margin = with(density) { 8.dp.toPx() }
    val topButtonHeightPx = with(density) { MOUSE_TOP_BUTTON_HEIGHT_DP.toPx() }
    val maxX = (containerSize.width - mouseWidthPx - margin).coerceAtLeast(margin)
    val maxY = (containerSize.height - mouseHeightPx - margin).coerceAtLeast(margin)

    fun clamp(position: Offset): Offset = Offset(
        position.x.coerceIn(margin, maxX),
        position.y.coerceIn(margin, maxY)
    )

    var position by remember { mutableStateOf<Offset?>(null) }
    LaunchedEffect(containerSize) {
        val defaultY = (maxY - with(density) { 66.dp.toPx() }).coerceIn(margin, maxY)
        position = position?.let { clamp(it) } ?: clamp(Offset(maxX, defaultY))
    }
    val currentPosition = position ?: return

    val areaWidth = containerSize.width.toFloat()
    val areaHeight = containerSize.height.toFloat()
    val mouseShape = RoundedCornerShape(
        topStart = 40.dp,
        topEnd = 40.dp,
        bottomStart = 30.dp,
        bottomEnd = 30.dp
    )

    Box(modifier = modifier.fillMaxSize()) {
        Box(
            modifier = Modifier
                .offset { IntOffset(currentPosition.x.roundToInt(), currentPosition.y.roundToInt()) }
                .size(MOUSE_WIDTH_DP, MOUSE_HEIGHT_DP)
                .graphicsLayer {
                    // 轻微透明叠加营造磨砂拟物悬浮质感。
                    alpha = 0.96f
                }
                .clip(mouseShape)
                .background(
                    Brush.verticalGradient(
                        colors = listOf(
                            Color(0x8CE4E9F2),
                            Color(0x5C9AA2B0),
                            Color(0x6B5B6270),
                            Color(0x8A3F454F)
                        )
                    )
                )
                .border(1.dp, Color(0x80FFFFFF), mouseShape)
        ) {
            // 鼠标主体视觉：顶部按钮横向分割线、中央竖直分割线与滚轮。
            Box(
                modifier = Modifier
                    .align(Alignment.TopCenter)
                    .offset { IntOffset(0, with(density) { 14.dp.toPx() }.roundToInt()) }
                    .width(1.dp)
                    .height(MOUSE_TOP_BUTTON_HEIGHT_DP - 14.dp)
                    .background(Color(0x40FFFFFF))
            )
            Box(
                modifier = Modifier
                    .align(Alignment.TopCenter)
                    .offset { IntOffset(0, topButtonHeightPx.roundToInt()) }
                    .fillMaxWidth()
                    .height(1.dp)
                    .background(Color(0x33FFFFFF))
            )
            // 中央竖条胶囊滚轮。
            Box(
                modifier = Modifier
                    .align(Alignment.TopCenter)
                    .offset { IntOffset(0, with(density) { 17.dp.toPx() }.roundToInt()) }
                    .width(10.dp)
                    .height(38.dp)
                    .clip(RoundedCornerShape(999.dp))
                    .background(
                        Brush.verticalGradient(
                            colors = listOf(
                                Color(0xCC2A2E36),
                                Color(0xCC14161B),
                                Color(0xCC2E323A)
                            )
                        )
                    )
                    .border(1.dp, Color(0x66FFFFFF), RoundedCornerShape(999.dp)),
                contentAlignment = Alignment.Center
            ) {
                // 滚轮中部细高光刻线。
                Box(
                    modifier = Modifier
                        .width(1.dp)
                        .height(16.dp)
                        .background(Color(0x55FFFFFF))
                )
            }
            // 中下部三条抓握横纹机身。
            repeat(3) { index ->
                Box(
                    modifier = Modifier
                        .align(Alignment.TopCenter)
                        .offset {
                            IntOffset(0, with(density) { (104 + index * 10).dp.toPx() }.roundToInt())
                        }
                        .width(28.dp)
                        .height(2.dp)
                        .clip(RoundedCornerShape(999.dp))
                        .background(Color(0x52FFFFFF))
                )
            }
            // 左上方精致白边黑箭头指针。
            PointerArrow(
                modifier = Modifier
                    .align(Alignment.TopStart)
                    .offset(x = 7.dp, y = 9.dp)
                    .size(25.dp, 29.dp)
            )

            // ==================== 机身拖动区（中下部） ====================
            Box(
                modifier = Modifier
                    .align(Alignment.BottomCenter)
                    .fillMaxWidth()
                    .height(MOUSE_HEIGHT_DP - MOUSE_TOP_BUTTON_HEIGHT_DP)
                    .pointerInput(containerSize) {
                        detectDragGestures { change, dragAmount ->
                            change.consume()
                            position = clamp((position ?: currentPosition) + dragAmount)
                            if (areaWidth > 0f && areaHeight > 0f) {
                                scope.launch {
                                    pointerState.moveRelative(
                                        dxPx = dragAmount.x,
                                        dyPx = dragAmount.y,
                                        areaWidthPx = areaWidth,
                                        areaHeightPx = areaHeight
                                    )
                                }
                            }
                        }
                    }
            )

            // ==================== 顶部左半区：左键（单击 / 双击 / 长按拖动） ====================
            Box(
                modifier = Modifier
                    .align(Alignment.TopStart)
                    .width(MOUSE_HALF_WIDTH_DP)
                    .height(MOUSE_TOP_BUTTON_HEIGHT_DP)
                    .pointerInput(containerSize) {
                        coroutineScope {
                            awaitEachGesture {
                                val down = awaitFirstDown(requireUnconsumed = false)
                                down.consume()
                                var lastPosition = down.position
                                var longPressed = false
                                var released = false
                                val longPressJob = launch {
                                    delay(360)
                                    if (!released) {
                                        longPressed = true
                                        pointerState.buttonDown(1)
                                    }
                                }
                                try {
                                    while (!released) {
                                        val event = awaitPointerEvent()
                                        val change = event.changes.firstOrNull { it.id == down.id }
                                            ?: event.changes.firstOrNull()
                                        if (change == null || !change.pressed) {
                                            released = true
                                            break
                                        }
                                        if (longPressed) {
                                            val delta = change.position - lastPosition
                                            if (delta != Offset.Zero && areaWidth > 0f && areaHeight > 0f) {
                                                launch {
                                                    pointerState.moveRelative(
                                                        dxPx = delta.x,
                                                        dyPx = delta.y,
                                                        areaWidthPx = areaWidth,
                                                        areaHeightPx = areaHeight
                                                    )
                                                }
                                            }
                                            change.consume()
                                        }
                                        lastPosition = change.position
                                    }
                                } finally {
                                    longPressJob.cancel()
                                    if (longPressed) {
                                        launch { pointerState.buttonUp(1) }
                                    } else {
                                        // 轻点左键：立即发送一次左键点击，连续两次即双击左键。
                                        launch { pointerState.click(button = 1) }
                                    }
                                }
                            }
                        }
                    }
            )

            // ==================== 顶部右半区：右键轻点 ====================
            Box(
                modifier = Modifier
                    .align(Alignment.TopEnd)
                    .width(MOUSE_HALF_WIDTH_DP)
                    .height(MOUSE_TOP_BUTTON_HEIGHT_DP)
                    .pointerInput(pointerState) {
                        detectTapGestures {
                            scope.launch { pointerState.click(button = 2) }
                        }
                    }
            )

            // ==================== 中央滚轮区：滑动滚轮 / 轻点中键 ====================
            Box(
                modifier = Modifier
                    .align(Alignment.TopCenter)
                    .offset { IntOffset(0, with(density) { 12.dp.toPx() }.roundToInt()) }
                    .width(24.dp)
                    .height(52.dp)
                    .pointerInput(containerSize) {
                        coroutineScope {
                            awaitEachGesture {
                                val down = awaitFirstDown(requireUnconsumed = false)
                                down.consume()
                                var lastPosition = down.position
                                var moved = false
                                var accumX = 0f
                                var accumY = 0f
                                while (true) {
                                    val event = awaitPointerEvent()
                                    val change = event.changes.firstOrNull { it.id == down.id }
                                        ?: event.changes.firstOrNull()
                                    if (change == null || !change.pressed) break
                                    val delta = change.position - lastPosition
                                    if (delta != Offset.Zero) {
                                        if ((change.position - down.position).getDistance() > 6f) {
                                            moved = true
                                        }
                                        if (moved) {
                                            accumX += delta.x
                                            accumY += delta.y
                                            // 手指滑动方向取反，与桌面滚轮方向保持一致。
                                            val sendX = (-accumX).toInt()
                                            val sendY = (-accumY).toInt()
                                            if (sendX != 0 || sendY != 0) {
                                                accumX += sendX
                                                accumY += sendY
                                                launch { pointerState.wheel(sendX, sendY) }
                                            }
                                        }
                                    }
                                    lastPosition = change.position
                                    change.consume()
                                }
                                if (!moved) {
                                    // 按需求约定：轻点滚轮区发送中键（button = 2）。
                                    launch { pointerState.click(button = 2) }
                                }
                            }
                        }
                    }
            )
        }
    }
}

/** 左上方纯矢量白边黑箭头指针。 */
@Composable
private fun PointerArrow(modifier: Modifier = Modifier) {
    Canvas(modifier = modifier) {
        val w = size.width
        val h = size.height
        val arrow = Path().apply {
            moveTo(w * 0.06f, h * 0.04f)
            lineTo(w * 0.06f, h * 0.80f)
            lineTo(w * 0.28f, h * 0.60f)
            lineTo(w * 0.43f, h * 0.96f)
            lineTo(w * 0.59f, h * 0.89f)
            lineTo(w * 0.44f, h * 0.55f)
            lineTo(w * 0.74f, h * 0.48f)
            close()
        }
        drawPath(path = arrow, color = Color.Black)
        drawPath(
            path = arrow,
            color = Color.White,
            style = Stroke(width = size.minDimension * 0.075f)
        )
    }
}
