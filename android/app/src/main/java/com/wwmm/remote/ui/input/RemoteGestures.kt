package com.wwmm.remote.ui.input

import androidx.compose.foundation.gestures.awaitEachGesture
import androidx.compose.foundation.gestures.awaitFirstDown
import androidx.compose.runtime.State
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.input.pointer.PointerInputScope
import com.wwmm.remote.core.TouchMode
import kotlinx.coroutines.coroutineScope
import kotlinx.coroutines.launch
import kotlin.math.abs

/**
 * 本地画布视口缩放/平移状态：
 * 双指捏合时以捏合中心为锚点更新缩放与平移，实现本地画布视口缩放；
 * 不改变远端分辨率与会话状态，可通过“画面适应”一键复位。
 */
class RemoteZoomState {
    var zoom by mutableFloatStateOf(1f)
        private set
    var pan by mutableStateOf(Offset.Zero)
        private set

    /** 复位到 1x 居中适应画面。 */
    fun reset() {
        zoom = 1f
        pan = Offset.Zero
    }

    /**
     * 应用相对缩放变化 [scaleChange] 并以 [centroid] 为锚点保持画面内容不漂移。
     * @param center 本地容器中心（像素）
     */
    fun applyPinch(scaleChange: Float, centroid: Offset, center: Offset) {
        if (scaleChange <= 0f || scaleChange.isNaN()) return
        val nextZoom = (zoom * scaleChange).coerceIn(1f, 4f)
        val actual = nextZoom / zoom
        if (abs(actual - 1f) < 0.0001f) return
        val cRel = centroid - center
        pan = pan + (cRel - pan) * (1f - actual)
        zoom = nextZoom
        if (nextZoom <= 1.0001f) {
            zoom = 1f
            pan = Offset.Zero
        }
    }
}

/**
 * 远程桌面画布手势识别：
 * - 虚拟触控板：单指相对移动、单指轻点左键、双击按住拖拽左键、双指轻点右键、双指滑动滚轮、双指捏合缩放；
 * - 触屏直点：单指按下/拖动/抬起按 letterbox 视口精确映射为绝对坐标，双指轻点右键、双指滑动滚轮与捏合缩放。
 *
 * 使用低层指针事件而非组合手势检测器，确保双指轻点/滚动/捏合之间不互相抢占。
 */
suspend fun PointerInputScope.detectRemoteViewerGestures(
    touchMode: TouchMode,
    pointerState: RemotePointerState,
    viewportState: State<VideoViewport>?,
    zoomState: RemoteZoomState?,
    allowPinch: Boolean = true
) = coroutineScope {
    val touchSlop = viewConfiguration.touchSlop
    var lastTapTime = 0L
    var lastTapPos = Offset.Zero
    awaitEachGesture {
        val down = awaitFirstDown(requireUnconsumed = false)
        val startTime = System.currentTimeMillis()
        var lastSinglePos = down.position
        var singleMoved = false
        var multiTouch = false
        var directButtonDown = false
        var doubleTapDrag = false

        // 触控板双击：第二次按下立即按住左键，随后移动即拖拽选中文本/窗口。
        if (touchMode == TouchMode.TRACKPAD) {
            val dt = startTime - lastTapTime
            if (dt in 0..350 && (down.position - lastTapPos).getDistance() < 56f) {
                doubleTapDrag = true
                lastTapTime = 0L
                launch { pointerState.buttonDown(1) }
            }
        }
        // 触屏直点：按下即定位并按住左键，移动时持续更新绝对坐标。
        if (touchMode == TouchMode.DIRECT_TOUCH) {
            val viewport = viewportState?.value
            if (viewport != null) {
                launch {
                    pointerState.moveAbsolute(
                        directTouchToNormalized(down.position.x, down.position.y, viewport)
                    )
                }
            }
            launch { pointerState.buttonDown(1) }
            directButtonDown = true
        }

        var multiPointerDownTime = 0L
        var multiMoved = false
        var multiMode = 0 // 0=未锁定 1=滚动 2=捏合
        var lastCentroid = Offset.Zero
        var lastDistance = 0f
        var wheelAccumX = 0f
        var wheelAccumY = 0f

        try {
            while (true) {
                val event = awaitPointerEvent()
                val active = event.changes.filter { it.pressed }
                val anyPressed = active.isNotEmpty()
                if (!anyPressed) {
                    val upTime = System.currentTimeMillis()
                    if (!multiTouch) {
                        if (touchMode == TouchMode.DIRECT_TOUCH) {
                            if (directButtonDown) {
                                val viewport = viewportState?.value
                                if (viewport != null) {
                                    launch {
                                        pointerState.moveAbsolute(
                                            directTouchToNormalized(
                                                lastSinglePos.x,
                                                lastSinglePos.y,
                                                viewport
                                            )
                                        )
                                    }
                                }
                                launch { pointerState.buttonUp(1) }
                                directButtonDown = false
                            }
                        } else if (doubleTapDrag) {
                            launch { pointerState.buttonUp(1) }
                            doubleTapDrag = false
                        } else if (!singleMoved && upTime - startTime < 320) {
                            // 单指轻点：在虚拟指针当前位置产生左键单击。
                            launch { pointerState.click(button = 1) }
                            lastTapTime = upTime
                            lastTapPos = down.position
                        }
                    } else if (multiMode == 0 && !multiMoved && upTime - multiPointerDownTime < 380) {
                        // 双指轻点：右键单击（直点模式下落在双指中心映射坐标）。
                        val point = if (touchMode == TouchMode.DIRECT_TOUCH) {
                            viewportState?.value?.let { viewport ->
                                directTouchToNormalized(lastCentroid.x, lastCentroid.y, viewport)
                            }
                        } else null
                        launch { pointerState.click(button = 2, point = point) }
                    }
                    break
                }

                // 第二根手指加入：从单指交互切换为双指交互，先释放已按下的左键避免卡键。
                if (!multiTouch && active.size >= 2) {
                    multiTouch = true
                    multiPointerDownTime = System.currentTimeMillis()
                    multiMoved = false
                    multiMode = 0
                    lastCentroid = active.fold(Offset.Zero) { acc, change -> acc + change.position } /
                        active.size.toFloat()
                    lastDistance = (active[0].position - active[1].position).getDistance()
                    if (directButtonDown) {
                        launch { pointerState.buttonUp(1) }
                        directButtonDown = false
                    }
                    if (doubleTapDrag) {
                        launch { pointerState.buttonUp(1) }
                        doubleTapDrag = false
                    }
                }

                if (multiTouch) {
                    if (active.size >= 2) {
                        val centroid = active.fold(Offset.Zero) { acc, change -> acc + change.position } /
                            active.size.toFloat()
                        val distance = (active[0].position - active[1].position).getDistance()
                        val centroidDelta = centroid - lastCentroid
                        if (centroidDelta.getDistance() > 5f) multiMoved = true
                        if (multiMode == 0) {
                            val ratio = if (lastDistance > 0f) distance / lastDistance else 1f
                            val distanceDiff = abs(distance - lastDistance)
                            if (allowPinch && zoomState != null && lastDistance > 0f &&
                                distanceDiff > 16f && (ratio > 1.08f || ratio < 0.925f)
                            ) {
                                multiMode = 2
                            } else if (centroidDelta.getDistance() > 3f) {
                                multiMode = 1
                            }
                        }
                        when (multiMode) {
                            1 -> {
                                // 双指滑动 → 滚轮：反向取位移（手指上滑对应滚轮向上）。
                                wheelAccumX += -centroidDelta.x
                                wheelAccumY += -centroidDelta.y
                                val sendX = wheelAccumX.toInt()
                                val sendY = wheelAccumY.toInt()
                                if (sendX != 0 || sendY != 0) {
                                    launch { pointerState.wheel(sendX, sendY) }
                                    wheelAccumX -= sendX
                                    wheelAccumY -= sendY
                                }
                            }
                            2 -> {
                                val target = zoomState
                                if (target != null && lastDistance > 0f && distance > 0f) {
                                    target.applyPinch(
                                        scaleChange = distance / lastDistance,
                                        centroid = centroid,
                                        center = Offset(size.width / 2f, size.height / 2f)
                                    )
                                }
                            }
                        }
                        lastCentroid = centroid
                        lastDistance = distance
                        active.forEach { it.consume() }
                    }
                } else {
                    val change = event.changes.firstOrNull { it.id == down.id }
                        ?: event.changes.firstOrNull()
                    if (change != null && change.pressed) {
                        val delta = change.position - lastSinglePos
                        if (delta != Offset.Zero) {
                            if (touchMode == TouchMode.DIRECT_TOUCH) {
                                val viewport = viewportState?.value
                                if (viewport != null) {
                                    launch {
                                        pointerState.moveAbsolute(
                                            directTouchToNormalized(
                                                change.position.x,
                                                change.position.y,
                                                viewport
                                            )
                                        )
                                    }
                                }
                                if ((change.position - down.position).getDistance() > touchSlop) {
                                    singleMoved = true
                                }
                            } else {
                                if (!singleMoved &&
                                    (change.position - down.position).getDistance() > touchSlop
                                ) {
                                    singleMoved = true
                                }
                                if (singleMoved) {
                                    launch {
                                        pointerState.moveRelative(
                                            dxPx = delta.x,
                                            dyPx = delta.y,
                                            areaWidthPx = size.width.toFloat(),
                                            areaHeightPx = size.height.toFloat()
                                        )
                                    }
                                }
                            }
                            lastSinglePos = change.position
                            change.consume()
                        }
                    }
                }
            }
        } finally {
            // 手势被系统取消时兜底释放本地按住的鼠标按键，避免远端出现“粘键”。
            if (directButtonDown) launch { pointerState.buttonUp(1) }
            if (doubleTapDrag) launch { pointerState.buttonUp(1) }
        }
    }
}
