package com.wwmm.remote.ui.input

import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import com.wwmm.remote.core.HidKeys
import com.wwmm.remote.core.RemoteSessionController

/**
 * 远程桌面输入状态持有者：
 * - 维护归一化虚拟指针坐标（0..65535）与轻量平滑，供触控板/掌上本操控台共享；
 * - 封装左/右键按压、滚轮、文字、组合键与粘滞修饰键逻辑；
 * - 所有发送均委托共享的 [RemoteSessionController]，不直接操作网络。
 */
class RemotePointerState(private val controller: RemoteSessionController) {
    /** 虚拟指针归一化 X 坐标。 */
    var x by mutableIntStateOf(NormalizedPoint.Center.x)
        private set

    /** 虚拟指针归一化 Y 坐标。 */
    var y by mutableIntStateOf(NormalizedPoint.Center.y)
        private set

    /** 触控板灵敏度（轻度提升，办公场景移动距离适中）。 */
    var sensitivity by mutableFloatStateOf(1.15f)

    /** 左键是否处于按住状态（触控板双击拖拽或操控台“左键”按钮）。 */
    var leftHeld by mutableStateOf(false)
        private set

    /** 粘滞修饰键位图（Ctrl/Alt/Shift/Meta）。 */
    var stickyMods by mutableIntStateOf(0)
        private set

    private var smoothDx = 0f
    private var smoothDy = 0f

    /** 复位本地虚拟指针到画面中心（不发送远端事件）。 */
    fun resetVirtualPointer() {
        x = NormalizedPoint.Center.x
        y = NormalizedPoint.Center.y
        smoothDx = 0f
        smoothDy = 0f
    }

    /** 触屏直点：按绝对坐标移动并发送远端指针移动事件。 */
    suspend fun moveAbsolute(point: NormalizedPoint) {
        x = point.x
        y = point.y
        controller.sendPointerMove(x, y)
    }

    /** 虚拟触控板：相对位移经轻度低通平滑后叠加到虚拟指针并发送移动事件。 */
    suspend fun moveRelative(dxPx: Float, dyPx: Float, areaWidthPx: Float, areaHeightPx: Float) {
        if (areaWidthPx <= 0f || areaHeightPx <= 0f) return
        // 轻度平滑：保留上一帧小部分速度，抑制手指抖动但保持跟手。
        smoothDx = smoothDx * 0.25f + dxPx * 0.75f
        smoothDy = smoothDy * 0.25f + dyPx * 0.75f
        val next = trackpadMoveNormalized(
            currentX = x,
            currentY = y,
            deltaX = smoothDx,
            deltaY = smoothDy,
            touchpadWidth = areaWidthPx,
            touchpadHeight = areaHeightPx,
            sensitivity = sensitivity
        )
        if (next.x == x && next.y == y) return
        x = next.x
        y = next.y
        controller.sendPointerMove(x, y)
    }

    /** 在指定位置（默认当前虚拟指针位置）发送一次按键点击。button=1 左键，2 右键。 */
    suspend fun click(button: Int = 1, point: NormalizedPoint? = null) {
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
    suspend fun buttonDown(button: Int = 1) {
        if (button == 1) leftHeld = true
        controller.sendPointerButton(true, x, y, button)
    }

    /** 释放鼠标按键。 */
    suspend fun buttonUp(button: Int = 1) {
        if (button == 1) leftHeld = false
        controller.sendPointerButton(false, x, y, button)
    }

    /** 发送滚轮事件；pixels=true 表示像素滚动。 */
    suspend fun wheel(dx: Int, dy: Int, point: NormalizedPoint? = null) {
        val px = point?.x ?: x
        val py = point?.y ?: y
        if (point != null) {
            x = px
            y = py
        }
        controller.sendPointerWheel(px, py, dx, dy, pixels = true)
    }

    /** 带修饰键的滚轮事件（用于触控板双指捏合缩放：Cmd/Ctrl + 垂直滚轮）。 */
    suspend fun wheelWithMods(dx: Int, dy: Int, mods: Int, point: NormalizedPoint? = null) {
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
