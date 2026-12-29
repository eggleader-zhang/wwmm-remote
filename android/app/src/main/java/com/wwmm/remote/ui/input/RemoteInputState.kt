package com.wwmm.remote.ui.input

import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import com.wwmm.remote.core.HidKeys
import com.wwmm.remote.core.RemoteSessionController
import com.wwmm.remote.core.UserPreferences

/**
 * 远程桌面输入状态持有者：
 * - 维护归一化虚拟指针坐标（0..65535），供虚拟鼠标和两种触控板共享；
 * - 封装左/右键按压、滚轮、文字、组合键与粘滞修饰键逻辑；
 * - 所有发送均委托共享的 [RemoteSessionController]，不直接操作网络。
 */
class RemotePointerState(
    private val controller: RemoteSessionController,
    initial: NormalizedPoint = NormalizedPoint.Center,
    private val preferences: () -> UserPreferences
) {
    /** 虚拟指针归一化 X 坐标。 */
    var x by mutableIntStateOf(initial.x)
        private set

    /** 虚拟指针归一化 Y 坐标。 */
    var y by mutableIntStateOf(initial.y)
        private set

    /** 左键是否处于按住状态（触控板双击拖拽或操控台“左键”按钮）。 */
    var leftHeld by mutableStateOf(false)
        private set

    /** 粘滞修饰键位图（Ctrl/Alt/Shift/Meta）。 */
    var stickyMods by mutableIntStateOf(0)
        private set

    /** 会话中断时只清除按压状态，重连同一台电脑后沿用上次落点。 */
    fun clearHeldInput() {
        leftHeld = false
        stickyMods = 0
    }

    /** 触屏直点：按绝对坐标移动并发送远端指针移动事件。 */
    fun moveAbsolute(point: NormalizedPoint) {
        x = point.x
        y = point.y
        controller.sendPointerMove(x, y)
    }

    /** 先在手势线程更新落点，再通知发送协程。不同手势间不继承速度。 */
    fun moveRelative(
        dxPx: Float, dyPx: Float, areaWidthPx: Float, areaHeightPx: Float, virtualMouse: Boolean = false
    ) {
        val prefs = preferences()
        val percent = if (virtualMouse) prefs.virtualMouseSpeed else prefs.trackpadSpeed
        val next = trackpadMoveNormalized(
            currentX = x,
            currentY = y,
            deltaX = dxPx,
            deltaY = dyPx,
            touchpadWidth = areaWidthPx,
            touchpadHeight = areaHeightPx,
            sensitivity = percent / 100f
        )
        if (next.x == x && next.y == y) return
        x = next.x
        y = next.y
        controller.sendPointerMove(x, y)
    }

    /** 在指定位置（默认当前虚拟指针位置）发送一次按键点击。button=1 左键，2 右键。 */
    fun click(button: Int = 1, point: NormalizedPoint? = null) {
        val px: Int
        val py: Int
        if (point != null) {
            x = point.x
            y = point.y
            px = point.x
            py = point.y
        } else {
            px = x
            py = y
        }
        controller.sendPointerButton(true, px, py, button)
        controller.sendPointerButton(false, px, py, button)
    }

    /** 按住鼠标按键（用于左键拖拽选中文本/窗口）。 */
    fun buttonDown(button: Int = 1) {
        if (button == 1) leftHeld = true
        controller.sendPointerButton(true, x, y, button)
    }

    /** 释放鼠标按键。 */
    fun buttonUp(button: Int = 1) {
        if (button == 1) leftHeld = false
        controller.sendPointerButton(false, x, y, button)
    }

    /** 发送滚轮事件；pixels=true 表示像素滚动。 */
    fun wheel(dx: Int, dy: Int, point: NormalizedPoint? = null) {
        val px = point?.x ?: x
        val py = point?.y ?: y
        if (point != null) {
            x = px
            y = py
        }
        val (outX, outY) = resolveScrollDelta(dx, dy, preferences().naturalScroll)
        controller.sendPointerWheel(px, py, outX, outY, pixels = true)
    }

    /** 带修饰键的滚轮事件（用于触控板双指捏合缩放：Cmd/Ctrl + 垂直滚轮）。 */
    fun wheelWithMods(dx: Int, dy: Int, mods: Int, point: NormalizedPoint? = null) {
        val px = point?.x ?: x
        val py = point?.y ?: y
        if (point != null) {
            x = px
            y = py
        }
        controller.sendPointerWheel(px, py, dx, dy, pixels = true, mods = mods)
    }

    /** 切换粘滞修饰键（Ctrl/Alt/Shift/Meta 的位掩码）。 */
    fun toggleStickyModifier(mask: Int) {
        stickyMods = stickyMods xor mask
    }

    /** 清除全部粘滞修饰键。 */
    fun clearStickyModifiers() {
        stickyMods = 0
    }

    /**
     * 发送单个按键：若存在粘滞修饰键，则按“修饰键按下 → 主键按下/抬起 → 修饰键释放”的顺序发送，
     * 并在发送后自动清除粘滞修饰键，符合移动端办公快捷输入习惯。
     */
    suspend fun pressKey(usage: Int, letter: Char? = null, extraMods: Int = 0) {
        val mods = stickyMods or extraMods
        if (mods == 0) {
            controller.sendKey(true, usage, letter, 0)
            controller.sendKey(false, usage, letter, 0)
            return
        }
        var held = 0
        val pressed = mutableListOf<Int>()
        for (bit in 0 until 8) {
            val mask = 1 shl bit
            if (mods and mask != 0) {
                held = held or mask
                controller.sendKey(true, 224 + bit, null, held)
                pressed += bit
            }
        }
        controller.sendKey(true, usage, letter, mods)
        controller.sendKey(false, usage, letter, mods)
        for (bit in pressed.asReversed()) {
            val mask = 1 shl bit
            held = held and mask.inv()
            controller.sendKey(false, 224 + bit, null, held)
        }
        if (stickyMods != 0) stickyMods = 0
    }

    /**
     * 显式按指定修饰位发送单键组合（不读写粘滞修饰键状态）：
     * 供新全尺寸键盘面板的独立修饰键锁存逻辑与跨平台快捷键面板调用。
     */
    suspend fun pressKeyWithMods(usage: Int, letter: Char? = null, mods: Int = 0) {
        if (mods == 0) {
            controller.sendKey(true, usage, letter, 0)
            controller.sendKey(false, usage, letter, 0)
            return
        }
        var held = 0
        val pressed = mutableListOf<Int>()
        for (bit in 0 until 8) {
            val mask = 1 shl bit
            if (mods and mask != 0) {
                held = held or mask
                controller.sendKey(true, 224 + bit, null, held)
                pressed += bit
            }
        }
        controller.sendKey(true, usage, letter, mods)
        controller.sendKey(false, usage, letter, mods)
        for (bit in pressed.asReversed()) {
            val mask = 1 shl bit
            held = held and mask.inv()
            controller.sendKey(false, 224 + bit, null, held)
        }
    }

    /** 发送预设组合快捷键（Esc/Tab/Ctrl+C/Ctrl+V/Alt+Tab 等），并清除粘滞修饰键。 */
    suspend fun sendShortcut(name: String) {
        controller.sendShortcut(name)
        if (stickyMods != 0) stickyMods = 0
    }

    /** 发送系统输入法输入的文本（中文/英文等）。 */
    suspend fun sendText(text: String) {
        controller.sendText(text)
    }

    /** 常用修饰键掩码常量，便于界面按钮引用。 */
    companion object {
        val MOD_CTRL = HidKeys.MOD_LEFT_CTRL
        val MOD_ALT = HidKeys.MOD_LEFT_ALT
        val MOD_SHIFT = HidKeys.MOD_LEFT_SHIFT
        val MOD_META = HidKeys.MOD_LEFT_GUI
    }
}
