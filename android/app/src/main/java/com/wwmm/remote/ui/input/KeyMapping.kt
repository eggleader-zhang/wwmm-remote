package com.wwmm.remote.ui.input

import android.view.KeyEvent
import com.wwmm.remote.core.HidKeys

/**
 * 外接蓝牙/USB 硬件键盘的 Android KeyEvent → USB HID Usage 映射。
 * 覆盖常见字母、数字、编辑导航、功能键与左右修饰键，供远控页面透传至 controller.sendKey。
 */
object AndroidKeyMapper {

    /** 映射 Android 键码到 USB HID Usage；无法映射返回 null。 */
    fun hidUsageFor(keyCode: Int): Int? {
        if (keyCode in KeyEvent.KEYCODE_A..KeyEvent.KEYCODE_Z) {
            return HidKeys.KEY_A + (keyCode - KeyEvent.KEYCODE_A)
        }
        if (keyCode in KeyEvent.KEYCODE_0..KeyEvent.KEYCODE_9) {
            val digit = keyCode - KeyEvent.KEYCODE_0
            return if (digit == 0) HidKeys.KEY_0 else HidKeys.KEY_1 + (digit - 1)
        }
        if (keyCode in KeyEvent.KEYCODE_F1..KeyEvent.KEYCODE_F12) {
            return HidKeys.KEY_F1 + (keyCode - KeyEvent.KEYCODE_F1)
        }
        return when (keyCode) {
            KeyEvent.KEYCODE_ENTER, KeyEvent.KEYCODE_NUMPAD_ENTER -> HidKeys.KEY_ENTER
            KeyEvent.KEYCODE_DEL -> HidKeys.KEY_BACKSPACE
            KeyEvent.KEYCODE_FORWARD_DEL -> HidKeys.KEY_DELETE
            KeyEvent.KEYCODE_TAB -> HidKeys.KEY_TAB
            KeyEvent.KEYCODE_SPACE -> HidKeys.KEY_SPACE
            KeyEvent.KEYCODE_ESCAPE -> HidKeys.KEY_ESC
            KeyEvent.KEYCODE_DPAD_LEFT -> HidKeys.KEY_LEFT
            KeyEvent.KEYCODE_DPAD_RIGHT -> HidKeys.KEY_RIGHT
            KeyEvent.KEYCODE_DPAD_UP -> HidKeys.KEY_UP
            KeyEvent.KEYCODE_DPAD_DOWN -> HidKeys.KEY_DOWN
            KeyEvent.KEYCODE_MOVE_HOME, KeyEvent.KEYCODE_HOME -> HidKeys.KEY_HOME
            KeyEvent.KEYCODE_MOVE_END -> HidKeys.KEY_END
            KeyEvent.KEYCODE_PAGE_UP -> HidKeys.KEY_PAGE_UP
            KeyEvent.KEYCODE_PAGE_DOWN -> HidKeys.KEY_PAGE_DOWN
            KeyEvent.KEYCODE_INSERT -> HidKeys.KEY_INSERT
            KeyEvent.KEYCODE_CAPS_LOCK -> HidKeys.KEY_CAPS_LOCK
            KeyEvent.KEYCODE_MINUS -> HidKeys.KEY_MINUS
            KeyEvent.KEYCODE_EQUALS -> HidKeys.KEY_EQUAL
            KeyEvent.KEYCODE_LEFT_BRACKET -> HidKeys.KEY_LEFT_BRACKET
            KeyEvent.KEYCODE_RIGHT_BRACKET -> HidKeys.KEY_RIGHT_BRACKET
            KeyEvent.KEYCODE_BACKSLASH -> HidKeys.KEY_BACKSLASH
            KeyEvent.KEYCODE_SEMICOLON -> HidKeys.KEY_SEMICOLON
            KeyEvent.KEYCODE_APOSTROPHE -> HidKeys.KEY_APOSTROPHE
            KeyEvent.KEYCODE_GRAVE -> HidKeys.KEY_GRAVE
            KeyEvent.KEYCODE_COMMA -> HidKeys.KEY_COMMA
            KeyEvent.KEYCODE_PERIOD -> HidKeys.KEY_PERIOD
            KeyEvent.KEYCODE_SLASH -> HidKeys.KEY_SLASH
            KeyEvent.KEYCODE_CTRL_LEFT -> HidKeys.USAGE_LEFT_CTRL
            KeyEvent.KEYCODE_CTRL_RIGHT -> HidKeys.USAGE_RIGHT_CTRL
            KeyEvent.KEYCODE_SHIFT_LEFT -> HidKeys.USAGE_LEFT_SHIFT
            KeyEvent.KEYCODE_SHIFT_RIGHT -> HidKeys.USAGE_RIGHT_SHIFT
            KeyEvent.KEYCODE_ALT_LEFT -> HidKeys.USAGE_LEFT_ALT
            KeyEvent.KEYCODE_ALT_RIGHT -> HidKeys.USAGE_RIGHT_ALT
            KeyEvent.KEYCODE_META_LEFT -> HidKeys.USAGE_LEFT_GUI
            KeyEvent.KEYCODE_META_RIGHT -> HidKeys.USAGE_RIGHT_GUI
            else -> null
        }
    }

    /** 字母键对应的逻辑大写字母；非字母键返回 null。 */
    fun letterFor(keyCode: Int): Char? {
        if (keyCode in KeyEvent.KEYCODE_A..KeyEvent.KEYCODE_Z) {
            return ('A' + (keyCode - KeyEvent.KEYCODE_A))
        }
        return null
    }

    /** 从 Android metaState 提取常用左修饰键位图。 */
    fun modifiersFromMetaState(metaState: Int): Int {
        var mods = 0
        if (metaState and KeyEvent.META_CTRL_ON != 0) mods = mods or HidKeys.MOD_LEFT_CTRL
        if (metaState and KeyEvent.META_ALT_ON != 0) mods = mods or HidKeys.MOD_LEFT_ALT
        if (metaState and KeyEvent.META_SHIFT_ON != 0) mods = mods or HidKeys.MOD_LEFT_SHIFT
        if (metaState and KeyEvent.META_META_ON != 0) mods = mods or HidKeys.MOD_LEFT_GUI
        return mods
    }
}
