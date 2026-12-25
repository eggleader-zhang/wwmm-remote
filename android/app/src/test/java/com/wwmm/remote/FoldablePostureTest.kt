package com.wwmm.remote

import com.wwmm.remote.ui.foldable.DevicePosture
import com.wwmm.remote.ui.foldable.HingeInfo
import com.wwmm.remote.ui.foldable.HingeOrientation
import com.wwmm.remote.ui.foldable.HingeRect
import com.wwmm.remote.ui.foldable.HingeState
import com.wwmm.remote.ui.foldable.computePosture
import com.wwmm.remote.ui.foldable.tabletopHingeBottomFraction
import com.wwmm.remote.ui.input.NormalizedPoint
import com.wwmm.remote.ui.input.computeVideoViewport
import com.wwmm.remote.ui.input.directTouchToNormalized
import com.wwmm.remote.ui.input.trackpadMoveNormalized
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * 折叠屏多形态姿态判定与指针坐标换算纯函数测试。
 */
class FoldablePostureTest {

    @Test
    fun compactWidthIsCompactPhone() {
        assertEquals(DevicePosture.CompactPhone, computePosture(widthDp = 360f, heightDp = 780f))
        assertEquals(DevicePosture.CompactPhone, computePosture(widthDp = 599f, heightDp = 900f))
    }

    @Test
    fun expandedWidthWithoutHingeIsExpandedFoldable() {
        assertEquals(
            DevicePosture.ExpandedFoldable,
            computePosture(widthDp = 600f, heightDp = 900f)
        )
        assertEquals(
            DevicePosture.ExpandedFoldable,
            computePosture(widthDp = 840f, heightDp = 1000f, hinges = emptyList())
        )
    }

    @Test
    fun horizontalHalfOpenedHingeProducesTabletopFoldable() {
        val hinge = HingeInfo(
            bounds = HingeRect(left = 0, top = 450, right = 800, bottom = 470),
            orientation = HingeOrientation.HORIZONTAL,
            state = HingeState.HALF_OPENED,
            isSeparating = true
        )
        val posture = computePosture(
            widthDp = 800f,
            heightDp = 900f,
            hinges = listOf(hinge),
            windowHeightPx = 900
        )
        assertTrue(posture is DevicePosture.TabletopFoldable)
        posture as DevicePosture.TabletopFoldable
        assertEquals(HingeRect(0, 450, 800, 470), posture.hingeBoundsPx)
        assertEquals(0.5f, posture.hingeTopFraction, 0.0001f)
        assertTrue(posture.isSeparating)
        assertEquals(470f / 900f, tabletopHingeBottomFraction(posture), 0.0001f)
    }

    @Test
    fun verticalBookHalfOpenedHingeStaysExpandedFoldable() {
        val hinge = HingeInfo(
            bounds = HingeRect(left = 398, top = 0, right = 402, bottom = 900),
            orientation = HingeOrientation.VERTICAL,
            state = HingeState.HALF_OPENED,
            isSeparating = true
        )
        assertEquals(
            DevicePosture.ExpandedFoldable,
            computePosture(
                widthDp = 800f,
                heightDp = 900f,
                hinges = listOf(hinge),
                windowHeightPx = 900
            )
        )
    }

    @Test
    fun flatHorizontalHingeIsExpandedNotTabletop() {
        val hinge = HingeInfo(
            bounds = HingeRect(left = 0, top = 450, right = 800, bottom = 460),
            orientation = HingeOrientation.HORIZONTAL,
            state = HingeState.FLAT,
            isSeparating = false
        )
        assertEquals(
            DevicePosture.ExpandedFoldable,
            computePosture(
                widthDp = 800f,
                heightDp = 900f,
                hinges = listOf(hinge),
                windowHeightPx = 900
            )
        )
    }

    @Test
    fun videoViewportLetterboxesAndCenters() {
        // 1000x1000 容器内放置 1920x1080 画面：宽 1000，高 562.5，上下居中偏移 218.75。
        val viewport = computeVideoViewport(
            containerWidth = 1000f,
            containerHeight = 1000f,
            videoWidth = 1920,
            videoHeight = 1080
        )
        assertEquals(0f, viewport.left, 0.001f)
        assertEquals(218.75f, viewport.top, 0.001f)
        assertEquals(1000f, viewport.width, 0.001f)
        assertEquals(562.5f, viewport.height, 0.001f)

        // 未知分辨率时退化为填满容器。
        val fallback = computeVideoViewport(800f, 600f, 0, 0)
        assertEquals(0f, fallback.left, 0.001f)
        assertEquals(0f, fallback.top, 0.001f)
        assertEquals(800f, fallback.width, 0.001f)
        assertEquals(600f, fallback.height, 0.001f)
    }

    @Test
    fun directTouchMapsInsideLetterboxAndClampsOutside() {
        val viewport = computeVideoViewport(1000f, 1000f, 1920, 1080)
        // 画面区域左上角与右下角。
        assertEquals(
            NormalizedPoint(0, 0),
            directTouchToNormalized(0f, 218.75f, viewport)
        )
        assertEquals(
            NormalizedPoint(65535, 65535),
            directTouchToNormalized(1000f, 781.25f, viewport)
        )
        // 画面中心映射为 0.5 * 65535 四舍五入 32768。
        assertEquals(
            NormalizedPoint(32768, 32768),
            directTouchToNormalized(500f, 500f, viewport)
        )
        // 上方黑边与下方黑边钳制到边缘。
        assertEquals(NormalizedPoint(32768, 0), directTouchToNormalized(500f, 10f, viewport))
        assertEquals(NormalizedPoint(32768, 65535), directTouchToNormalized(500f, 990f, viewport))
        // 左右越界钳制。
        assertEquals(NormalizedPoint(0, 32768), directTouchToNormalized(-50f, 500f, viewport))
        assertEquals(NormalizedPoint(65535, 32768), directTouchToNormalized(1200f, 500f, viewport))
    }

    @Test
    fun trackpadRelativeMoveScalesByAreaAndClamps() {
        val moved = trackpadMoveNormalized(
            currentX = 1000,
            currentY = 2000,
            deltaX = 100f,
            deltaY = 50f,
            touchpadWidth = 1000f,
            touchpadHeight = 500f,
            sensitivity = 1f
        )
        assertEquals(7554, moved.x)
        assertEquals(8554, moved.y)

        // 灵敏度与边界钳制：向极值之外移动不会溢出 0..65535。
        val clampedHigh = trackpadMoveNormalized(
            currentX = 65000,
            currentY = 65000,
            deltaX = 500f,
            deltaY = 500f,
            touchpadWidth = 1000f,
            touchpadHeight = 500f,
            sensitivity = 1f
        )
        assertEquals(NormalizedPoint(65535, 65535), clampedHigh)
        val clampedLow = trackpadMoveNormalized(
            currentX = 100,
            currentY = 100,
            deltaX = -500f,
            deltaY = -500f,
            touchpadWidth = 1000f,
            touchpadHeight = 500f,
            sensitivity = 1f
        )
        assertEquals(NormalizedPoint(0, 0), clampedLow)

        // 半灵敏度约等于位移减半。
        val half = trackpadMoveNormalized(
            currentX = 30000,
            currentY = 30000,
            deltaX = 100f,
            deltaY = 100f,
            touchpadWidth = 1000f,
            touchpadHeight = 1000f,
            sensitivity = 0.5f
        )
        assertEquals(30000 + 3277, half.x)
        assertEquals(30000 + 3277, half.y)

        // 非法触控区尺寸时保持原坐标。
        assertEquals(
            NormalizedPoint(1234, 5678),
            trackpadMoveNormalized(1234, 5678, 10f, 10f, 0f, 0f)
        )
    }
}
