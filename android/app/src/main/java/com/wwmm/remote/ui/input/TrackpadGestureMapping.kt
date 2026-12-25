package com.wwmm.remote.ui.input

import com.wwmm.remote.core.DesktopOs
import com.wwmm.remote.core.HidKeys

/** 三指滑动手势方向（用于触控板调度中心 / 任务视图 / 切换桌面空间）。 */
enum class ThreeFingerDirection { UP, DOWN, LEFT, RIGHT }

/** 单个键盘组合键描述：主键 HID Usage、修饰位与可选逻辑大写字母。 */
data class GestureKeyCombo(
    val usage: Int,
    val mods: Int = 0,
    val letter: Char? = null
)

/** 滚轮事件描述：水平/垂直增量与修饰键掩码。 */
data class GestureWheelAction(
    val dx: Int,
    val dy: Int,
    val mods: Int
)

/**
 * 纯函数：按被控端系统把三指滑动映射为桌面快捷键。
 * - 三指上滑：macOS Ctrl+↑ / Windows Win+Tab；
 * - 三指下滑：macOS Ctrl+↓ / Windows Win+D；
 * - 三指左滑：macOS Ctrl+← / Windows Ctrl+Win+←；
 * - 三指右滑：macOS Ctrl+→ / Windows Ctrl+Win+→。
 */
fun mapThreeFingerGesture(direction: ThreeFingerDirection, peerOs: Int): GestureKeyCombo {
    val mac = peerOs == DesktopOs.MACOS
    return when (direction) {
        ThreeFingerDirection.UP -> if (mac) {
            GestureKeyCombo(HidKeys.KEY_UP, HidKeys.MOD_LEFT_CTRL)
        } else {
            GestureKeyCombo(HidKeys.KEY_TAB, HidKeys.MOD_LEFT_GUI)
        }
        ThreeFingerDirection.DOWN -> if (mac) {
            GestureKeyCombo(HidKeys.KEY_DOWN, HidKeys.MOD_LEFT_CTRL)
        } else {
            GestureKeyCombo(HidKeys.KEY_D, HidKeys.MOD_LEFT_GUI, 'D')
        }
        ThreeFingerDirection.LEFT -> if (mac) {
            GestureKeyCombo(HidKeys.KEY_LEFT, HidKeys.MOD_LEFT_CTRL)
        } else {
            GestureKeyCombo(HidKeys.KEY_LEFT, HidKeys.MOD_LEFT_CTRL or HidKeys.MOD_LEFT_GUI)
        }
        ThreeFingerDirection.RIGHT -> if (mac) {
            GestureKeyCombo(HidKeys.KEY_RIGHT, HidKeys.MOD_LEFT_CTRL)
        } else {
            GestureKeyCombo(HidKeys.KEY_RIGHT, HidKeys.MOD_LEFT_CTRL or HidKeys.MOD_LEFT_GUI)
        }
    }
}

/** 纯函数：根据双指位移方向判定是否为三指滑动方向；位移过小时返回 null。 */
fun classifyThreeFingerSwipe(dx: Float, dy: Float, threshold: Float = 40f): ThreeFingerDirection? {
    if (kotlin.math.abs(dx) < threshold && kotlin.math.abs(dy) < threshold) return null
    return if (kotlin.math.abs(dx) >= kotlin.math.abs(dy)) {
        if (dx > 0f) ThreeFingerDirection.RIGHT else ThreeFingerDirection.LEFT
    } else {
        if (dy > 0f) ThreeFingerDirection.DOWN else ThreeFingerDirection.UP
    }
}

/** 纯函数：双指捏合缩放的修饰键掩码（macOS 为 Command，Windows 为 Ctrl）。 */
fun zoomModifierMask(peerOs: Int): Int =
    if (peerOs == DesktopOs.MACOS) HidKeys.MOD_LEFT_GUI else HidKeys.MOD_LEFT_CTRL

/**
 * 纯函数：把双指捏合/张开的距离变化映射为“修饰键 + 垂直滚轮”。
 * delta > 0 表示张开（放大，滚轮向上）；delta < 0 表示捏合（缩小，滚轮向下）。
 */
fun mapPinchZoomWheel(delta: Float, peerOs: Int): GestureWheelAction {
    val scaled = (delta * 0.5f).toInt()
    return GestureWheelAction(dx = 0, dy = scaled, mods = zoomModifierMask(peerOs))
}

/** 纯函数：按被控端系统选择复制/粘贴等常用快捷键的修饰键掩码。 */
fun primaryShortcutModifier(peerOs: Int): Int =
    if (peerOs == DesktopOs.MACOS) HidKeys.MOD_LEFT_GUI else HidKeys.MOD_LEFT_CTRL
