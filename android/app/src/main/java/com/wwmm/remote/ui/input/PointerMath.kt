package com.wwmm.remote.ui.input

import kotlin.math.min
import kotlin.math.roundToInt

/**
 * 根据「按照自然滚动方向」开关解析最终发送给远端的滚轮增量。
 * 手机端三处滚动入口传入的原始增量沿用传统取反符号（手指上滑对应 dy > 0），
 * 开启自然滚动后将其翻转为与手指滑动同向（手指上滑 dy < 0，远端内容跟随手指上移，
 * 对齐 iPhone 与 macOS 触控板习惯，且对 macOS / Windows 被控端均生效）。
 */
fun resolveScrollDelta(dx: Int, dy: Int, naturalScroll: Boolean): Pair<Int, Int> =
    if (naturalScroll) -dx to -dy else dx to dy

/** 协议归一化指针坐标（16 位无符号定点数 0..65535）。 */
data class NormalizedPoint(val x: Int, val y: Int) {
    companion object {
        const val MAX = 65535
        val Center = NormalizedPoint(32768, 32768)
    }
}

/** 远端画面在本地容器中的 letterbox 居中缩放可视区域（像素单位）。 */
data class VideoViewport(
    val left: Float,
    val top: Float,
    val width: Float,
    val height: Float
) {
    val right: Float get() = left + width
    val bottom: Float get() = top + height
}

/**
 * 计算远端画面在容器内保持纵横比居中缩放后的可视矩形（letterbox）。
 * 视频分辨率未知或参数非法时退化为填满整个容器。
 */
fun computeVideoViewport(
    containerWidth: Float,
    containerHeight: Float,
    videoWidth: Int,
    videoHeight: Int
): VideoViewport {
    if (containerWidth <= 0f || containerHeight <= 0f) {
        return VideoViewport(0f, 0f, 0f, 0f)
    }
    if (videoWidth <= 0 || videoHeight <= 0) {
        return VideoViewport(0f, 0f, containerWidth, containerHeight)
    }
    val scale = min(containerWidth / videoWidth.toFloat(), containerHeight / videoHeight.toFloat())
    val width = videoWidth * scale
    val height = videoHeight * scale
    val left = (containerWidth - width) / 2f
    val top = (containerHeight - height) / 2f
    return VideoViewport(left, top, width, height)
}

/**
 * 触屏直点绝对坐标换算：把容器内触点映射到远端画面 letterbox 区域并归一化至 0..65535。
 * 触点落在黑边外时钳制到最近边缘，避免产生非法坐标。
 */
fun directTouchToNormalized(
    localX: Float,
    localY: Float,
    viewport: VideoViewport
): NormalizedPoint {
    if (viewport.width <= 0f || viewport.height <= 0f) return NormalizedPoint.Center
    val nx = ((localX - viewport.left) / viewport.width).coerceIn(0f, 1f)
    val ny = ((localY - viewport.top) / viewport.height).coerceIn(0f, 1f)
    return NormalizedPoint(
        x = (nx * NormalizedPoint.MAX).roundToInt().coerceIn(0, NormalizedPoint.MAX),
        y = (ny * NormalizedPoint.MAX).roundToInt().coerceIn(0, NormalizedPoint.MAX)
    )
}

/**
 * 虚拟触控板单指相对移动换算：按触控区宽高把像素位移映射为归一化位移并叠加到当前指针位置。
 *
 * @param currentX 当前归一化 X（0..65535）
 * @param currentY 当前归一化 Y（0..65535）
 * @param deltaX 触控区本帧水平位移（像素，右为正）
 * @param deltaY 触控区本帧垂直位移（像素，下为正）
 * @param touchpadWidth 触控区宽度（像素）
 * @param touchpadHeight 触控区高度（像素）
 * @param sensitivity 灵敏度倍率（默认 1.0）
 */
fun trackpadMoveNormalized(
    currentX: Int,
    currentY: Int,
    deltaX: Float,
    deltaY: Float,
    touchpadWidth: Float,
    touchpadHeight: Float,
    sensitivity: Float = 1f
): NormalizedPoint {
    if (touchpadWidth <= 0f || touchpadHeight <= 0f) {
        return NormalizedPoint(
            currentX.coerceIn(0, NormalizedPoint.MAX),
            currentY.coerceIn(0, NormalizedPoint.MAX)
        )
    }
    val dx = deltaX / touchpadWidth * NormalizedPoint.MAX * sensitivity
    // 横屏和半折时下方面板可能非常矮，限制纵向增益，避免轻划就跨越整屏。
    val effectiveHeight = maxOf(touchpadHeight, touchpadWidth * 0.5f)
    val dy = deltaY / effectiveHeight * NormalizedPoint.MAX * sensitivity
    return NormalizedPoint(
        x = (currentX + dx).roundToInt().coerceIn(0, NormalizedPoint.MAX),
        y = (currentY + dy).roundToInt().coerceIn(0, NormalizedPoint.MAX)
    )
}

/**
 * 本地画布缩放/平移后的有效视频视口：
 * 放大时以容器中心为基准扩展视口并叠加本地平移偏移，用于直点坐标映射保持一致。
 */
fun zoomedViewport(
    base: VideoViewport,
    containerWidth: Float,
    containerHeight: Float,
    zoom: Float,
    panX: Float,
    panY: Float
): VideoViewport {
    val safeZoom = zoom.coerceIn(1f, 4f)
    if (safeZoom <= 1f) return base
    val centerX = containerWidth / 2f
    val centerY = containerHeight / 2f
    val width = base.width * safeZoom
    val height = base.height * safeZoom
    val left = centerX - width / 2f + panX
    val top = centerY - height / 2f + panY
    return VideoViewport(left, top, width, height)
}
