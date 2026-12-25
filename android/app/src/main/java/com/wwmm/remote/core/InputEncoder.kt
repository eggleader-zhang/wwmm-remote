package com.wwmm.remote.core

/**
 * 桌面输入事件编码器。
 *
 * 与桌面端 `src/desktop_input.cpp` 的 `packInput()` 逐字节保持一致：
 * 消息以 ASCII `'I'` 开头，第二字节为事件类型（KeyDown=0、KeyUp=1、Text=2、
 * Move=3、ButtonDown=4、ButtonUp=5、Wheel=6、Reset=7、SwitchApp=8），
 * 仅 Key/Button/Wheel 事件在 macKeyboard 为真时置位 0x80。
 * 所有多字节整数均为大端序。
 */
object InputEncoder {
    const val PREFIX = 0x49 // 'I'

    const val KIND_KEY_DOWN = 0
    const val KIND_KEY_UP = 1
    const val KIND_TEXT = 2
    const val KIND_MOVE = 3
    const val KIND_BUTTON_DOWN = 4
    const val KIND_BUTTON_UP = 5
    const val KIND_WHEEL = 6
    const val KIND_RESET = 7
    const val KIND_SWITCH_APP = 8

    const val MAC_KEYBOARD_FLAG = 0x80

    /** 单条文字输入帧的 UTF-8 负载上限，保证整帧不超过协议 255 字节限制。 */
    const val TEXT_CHUNK_MAX_BYTES = 200

    const val MAX_FRAME_BYTES = 255

    /** 鼠标移动事件（14 字节），fence/sequence 为 32 位无符号序号。 */
    fun packMove(fence: Int, sequence: Int, x: Int, y: Int): ByteArray {
        require(x in 0..0xffff && y in 0..0xffff) { "坐标必须为 16 位无符号定点数" }
        return ByteArray(14).also { out ->
            out[0] = PREFIX.toByte()
            out[1] = KIND_MOVE.toByte()
            writeU32Be(out, 2, fence)
            writeU32Be(out, 6, sequence)
            writeU16Be(out, 10, x)
            writeU16Be(out, 12, y)
        }
    }

    /** 鼠标按键事件（12 字节）。button 对应 MouseButton 1..5。 */
    fun packButton(
        down: Boolean,
        sequence: Int,
        x: Int,
        y: Int,
        mods: Int,
        button: Int
    ): ByteArray {
        require(x in 0..0xffff && y in 0..0xffff) { "坐标必须为 16 位无符号定点数" }
        require(button in 1..5) { "鼠标按键必须为 1..5" }
        return ByteArray(12).also { out ->
            out[0] = PREFIX.toByte()
            out[1] = (if (down) KIND_BUTTON_DOWN else KIND_BUTTON_UP).toByte()
            writeU32Be(out, 2, sequence)
            writeU16Be(out, 6, x)
            writeU16Be(out, 8, y)
            out[10] = (mods and 0xff).toByte()
            out[11] = button.toByte()
        }
    }

    /** 滚轮事件（16 字节）；pixels 为 true 时 dx/dy 表示像素滚动，否则为格数。 */
    fun packWheel(
        sequence: Int,
        x: Int,
        y: Int,
        mods: Int,
        pixels: Boolean,
        dx: Int,
        dy: Int
    ): ByteArray {
        require(x in 0..0xffff && y in 0..0xffff) { "坐标必须为 16 位无符号定点数" }
        require(dx in Short.MIN_VALUE..Short.MAX_VALUE && dy in Short.MIN_VALUE..Short.MAX_VALUE) {
            "滚轮增量必须为 16 位有符号数"
        }
        return ByteArray(16).also { out ->
            out[0] = PREFIX.toByte()
            out[1] = KIND_WHEEL.toByte()
            writeU32Be(out, 2, sequence)
            writeU16Be(out, 6, x)
            writeU16Be(out, 8, y)
            out[10] = (mods and 0xff).toByte()
            out[11] = if (pixels) 1 else 0
            writeU16Be(out, 12, dx and 0xffff)
            writeU16Be(out, 14, dy and 0xffff)
        }
    }

    /**
     * 键盘按键事件（5 字节）。
     * @param hidUsage USB HID Keyboard/Keypad Page Usage（如 A=4、Backspace=42、左 Ctrl=224）
     * @param letter 逻辑字母大写 ASCII（'A'..'Z'，仅快捷键重映射使用），其余为 0
     * @param mods 修饰键位图（低四位左修饰，高四位右修饰）
     * @param macKeyboard 是否以 macOS 键盘语义发送
     */
    fun packKey(
        down: Boolean,
        hidUsage: Int,
        letter: Int,
        mods: Int,
        macKeyboard: Boolean = false
    ): ByteArray {
        require(hidUsage in 0..255) { "HID Usage 超出范围" }
        require(letter == 0 || letter in 'A'.code..'Z'.code) { "letter 必须为 0 或大写 ASCII 字母" }
        val kind = if (down) KIND_KEY_DOWN else KIND_KEY_UP
        return ByteArray(5).also { out ->
            out[0] = PREFIX.toByte()
            out[1] = (kind or (if (macKeyboard) MAC_KEYBOARD_FLAG else 0)).toByte()
            out[2] = hidUsage.toByte()
            out[3] = letter.toByte()
            out[4] = (mods and 0xff).toByte()
        }
    }

    /** 便于调用方直接传 Char 的按键编码重载。 */
    fun packKey(
        down: Boolean,
        hidUsage: Int,
        letter: Char?,
        mods: Int,
        macKeyboard: Boolean = false
    ): ByteArray = packKey(down, hidUsage, letter?.uppercaseChar()?.code ?: 0, mods, macKeyboard)

    /**
     * 文字输入编码：按 UTF-8 码点边界自动分片，每片负载不超过 [TEXT_CHUNK_MAX_BYTES] 字节，
     * 与桌面端 `inputTextChunks` 一致地丢弃 NUL 字符。文本为空时返回空列表。
     */
    fun packText(text: String): List<ByteArray> {
        val chunks = mutableListOf<ByteArray>()
        var current = java.io.ByteArrayOutputStream()
        var index = 0
        while (index < text.length) {
            val codePoint = text.codePointAt(index)
            index += Character.charCount(codePoint)
            if (codePoint == 0) continue
            val encoded = String(Character.toChars(codePoint)).toByteArray(Charsets.UTF_8)
            if (current.size() > 0 && current.size() + encoded.size > TEXT_CHUNK_MAX_BYTES) {
                chunks += frame(KIND_TEXT, current.toByteArray())
                current = java.io.ByteArrayOutputStream()
            }
            current.write(encoded)
        }
        if (current.size() > 0) chunks += frame(KIND_TEXT, current.toByteArray())
        return chunks
    }

    /** `packText` 的别名，语义更直观。 */
    fun packTextChunks(text: String): List<ByteArray> = packText(text)

    /** 编码单片文字（不自动分片）；用于调用方已验证负载不超过 200 字节的场景。 */
    fun packTextFrame(text: String): ByteArray {
        val bytes = text.toByteArray(Charsets.UTF_8).filter { it != 0.toByte() }.toByteArray()
        require(bytes.size <= TEXT_CHUNK_MAX_BYTES) { "单片文字超过 $TEXT_CHUNK_MAX_BYTES 字节" }
        return frame(KIND_TEXT, bytes)
    }

    /** 输入状态复位事件（6 字节）。 */
    fun packReset(sequence: Int): ByteArray = ByteArray(6).also { out ->
        out[0] = PREFIX.toByte()
        out[1] = KIND_RESET.toByte()
        writeU32Be(out, 2, sequence)
    }

    /** 切换应用事件（2 字节，无负载）。 */
    fun packSwitchApp(): ByteArray = byteArrayOf(PREFIX.toByte(), KIND_SWITCH_APP.toByte())

    private fun frame(kind: Int, payload: ByteArray): ByteArray {
        val out = ByteArray(2 + payload.size)
        out[0] = PREFIX.toByte()
        out[1] = kind.toByte()
        payload.copyInto(out, 2)
        return out
    }
}

/**
 * 常用 USB HID Usage 与修饰键常量（与 `src/input_keys.cpp` 一致）。
 * 修饰键位图：bit0=LCTRL, bit1=LSHIFT, bit2=LALT, bit3=LGUI,
 * bit4=RCTRL, bit5=RSHIFT, bit6=RALT, bit7=RGUI。
 */
object HidKeys {
    // 修饰键位图及组合别名
    const val MOD_LEFT_CTRL = 0x01
    const val MOD_LEFT_SHIFT = 0x02
    const val MOD_LEFT_ALT = 0x04
    const val MOD_LEFT_GUI = 0x08
    const val MOD_RIGHT_CTRL = 0x10
    const val MOD_RIGHT_SHIFT = 0x20
    const val MOD_RIGHT_ALT = 0x40
    const val MOD_RIGHT_GUI = 0x80
    const val MOD_CTRL = 0x11
    const val MOD_SHIFT = 0x22
    const val MOD_ALT = 0x44
    const val MOD_GUI = 0x88

    // 字母键 A..Z 对应 4..29
    const val KEY_A = 4
    const val KEY_B = 5
    const val KEY_C = 6
    const val KEY_D = 7
    const val KEY_E = 8
    const val KEY_F = 9
    const val KEY_G = 10
    const val KEY_H = 11
    const val KEY_I = 12
    const val KEY_J = 13
    const val KEY_K = 14
    const val KEY_L = 15
    const val KEY_M = 16
    const val KEY_N = 17
    const val KEY_O = 18
    const val KEY_P = 19
    const val KEY_Q = 20
    const val KEY_R = 21
    const val KEY_S = 22
    const val KEY_T = 23
    const val KEY_U = 24
    const val KEY_V = 25
    const val KEY_W = 26
    const val KEY_X = 27
    const val KEY_Y = 28
    const val KEY_Z = 29

    // 数字与符号键
    const val KEY_1 = 30
    const val KEY_2 = 31
    const val KEY_3 = 32
    const val KEY_4 = 33
    const val KEY_5 = 34
    const val KEY_6 = 35
    const val KEY_7 = 36
    const val KEY_8 = 37
    const val KEY_9 = 38
    const val KEY_0 = 39
    const val KEY_MINUS = 45
    const val KEY_EQUAL = 46
    const val KEY_LEFT_BRACKET = 47
    const val KEY_RIGHT_BRACKET = 48
    const val KEY_BACKSLASH = 49
    const val KEY_SEMICOLON = 51
    const val KEY_APOSTROPHE = 52
    const val KEY_GRAVE = 53
    const val KEY_COMMA = 54
    const val KEY_PERIOD = 55
    const val KEY_SLASH = 56

    // 编辑与导航键
    const val KEY_ENTER = 40
    const val KEY_ESC = 41
    const val KEY_BACKSPACE = 42
    const val KEY_TAB = 43
    const val KEY_SPACE = 44
    const val KEY_CAPS_LOCK = 57
    const val KEY_F1 = 58
    const val KEY_F2 = 59
    const val KEY_F3 = 60
    const val KEY_F4 = 61
    const val KEY_F5 = 62
    const val KEY_F6 = 63
    const val KEY_F7 = 64
    const val KEY_F8 = 65
    const val KEY_F9 = 66
    const val KEY_F10 = 67
    const val KEY_F11 = 68
    const val KEY_F12 = 69
    const val KEY_PRINT_SCREEN = 70
    const val KEY_SCROLL_LOCK = 71
    const val KEY_PAUSE = 72
    const val KEY_INSERT = 73
    const val KEY_HOME = 74
    const val KEY_PAGE_UP = 75
    const val KEY_DELETE = 76
    const val KEY_END = 77
    const val KEY_PAGE_DOWN = 78
    const val KEY_RIGHT = 79
    const val KEY_LEFT = 80
    const val KEY_DOWN = 81
    const val KEY_UP = 82

    // 修饰键 Usage（左/右）
    const val USAGE_LEFT_CTRL = 224
    const val USAGE_LEFT_SHIFT = 225
    const val USAGE_LEFT_ALT = 226
    const val USAGE_LEFT_GUI = 227
    const val USAGE_RIGHT_CTRL = 228
    const val USAGE_RIGHT_SHIFT = 229
    const val USAGE_RIGHT_ALT = 230
    const val USAGE_RIGHT_GUI = 231

    /** 字母 A..Z 对应的 HID Usage。 */
    fun letterUsage(letter: Char): Int {
        val upper = letter.uppercaseChar()
        require(upper in 'A'..'Z') { "仅支持 A..Z 字母" }
        return KEY_A + (upper - 'A')
    }

    /** HID Usage 对应修饰键位（非修饰键返回 0）。 */
    fun modifierBit(usage: Int): Int =
        if (usage in USAGE_LEFT_CTRL..USAGE_RIGHT_GUI) 1 shl (usage - USAGE_LEFT_CTRL) else 0
}

/** 单个快捷键描述：主键 HID Usage、修饰键掩码与可选逻辑大写字母。 */
data class ShortcutKey(
    val usage: Int,
    val mods: Int = 0,
    val letter: Char? = null
)

/** 常用办公快捷键映射表（用于 Android 外接键盘/快捷栏发送桌面组合键）。 */
object DesktopShortcuts {
    private fun key(usage: Int, mods: Int = 0, letter: Char? = null) =
        ShortcutKey(usage, mods, letter)

    private fun letterKey(letter: Char, mods: Int) =
        ShortcutKey(HidKeys.letterUsage(letter), mods, letter)

    val ESC = key(HidKeys.KEY_ESC)
    val TAB = key(HidKeys.KEY_TAB)
    val ENTER = key(HidKeys.KEY_ENTER)
    val BACKSPACE = key(HidKeys.KEY_BACKSPACE)
    val DELETE = key(HidKeys.KEY_DELETE)
    val HOME = key(HidKeys.KEY_HOME)
    val END = key(HidKeys.KEY_END)
    val PAGE_UP = key(HidKeys.KEY_PAGE_UP)
    val PAGE_DOWN = key(HidKeys.KEY_PAGE_DOWN)
    val INSERT = key(HidKeys.KEY_INSERT)
    val CAPS_LOCK = key(HidKeys.KEY_CAPS_LOCK)
    val SPACE = key(HidKeys.KEY_SPACE)
    val LEFT = key(HidKeys.KEY_LEFT)
    val RIGHT = key(HidKeys.KEY_RIGHT)
    val UP = key(HidKeys.KEY_UP)
    val DOWN = key(HidKeys.KEY_DOWN)
    val F1 = key(HidKeys.KEY_F1)
    val F2 = key(HidKeys.KEY_F2)
    val F3 = key(HidKeys.KEY_F3)
    val F4 = key(HidKeys.KEY_F4)
    val F5 = key(HidKeys.KEY_F5)
    val F6 = key(HidKeys.KEY_F6)
    val F7 = key(HidKeys.KEY_F7)
    val F8 = key(HidKeys.KEY_F8)
    val F9 = key(HidKeys.KEY_F9)
    val F10 = key(HidKeys.KEY_F10)
    val F11 = key(HidKeys.KEY_F11)
    val F12 = key(HidKeys.KEY_F12)

    val CTRL = key(HidKeys.USAGE_LEFT_CTRL, HidKeys.MOD_LEFT_CTRL)
    val ALT = key(HidKeys.USAGE_LEFT_ALT, HidKeys.MOD_LEFT_ALT)
    val SHIFT = key(HidKeys.USAGE_LEFT_SHIFT, HidKeys.MOD_LEFT_SHIFT)
    val META = key(HidKeys.USAGE_LEFT_GUI, HidKeys.MOD_LEFT_GUI)
    val COMMAND = META

    val CTRL_C = letterKey('C', HidKeys.MOD_CTRL)
    val CTRL_V = letterKey('V', HidKeys.MOD_CTRL)
    val CTRL_X = letterKey('X', HidKeys.MOD_CTRL)
    val CTRL_Z = letterKey('Z', HidKeys.MOD_CTRL)
    val CTRL_A = letterKey('A', HidKeys.MOD_CTRL)
    val CTRL_S = letterKey('S', HidKeys.MOD_CTRL)
    val CTRL_F = letterKey('F', HidKeys.MOD_CTRL)
    val CTRL_Y = letterKey('Y', HidKeys.MOD_CTRL)
    val ALT_TAB = key(HidKeys.KEY_TAB, HidKeys.MOD_ALT)
    val ALT_F4 = key(HidKeys.KEY_F4, HidKeys.MOD_ALT)
    val META_TAB = key(HidKeys.KEY_TAB, HidKeys.MOD_GUI)
    val META_SPACE = key(HidKeys.KEY_SPACE, HidKeys.MOD_GUI)

    /** 名称到快捷键的映射（大小写不敏感查询）。 */
    val all: Map<String, ShortcutKey> = mapOf(
        "Esc" to ESC, "Tab" to TAB, "Enter" to ENTER, "Backspace" to BACKSPACE,
        "Delete" to DELETE, "Home" to HOME, "End" to END, "PageUp" to PAGE_UP,
        "PageDown" to PAGE_DOWN, "Insert" to INSERT, "CapsLock" to CAPS_LOCK, "Space" to SPACE,
        "Left" to LEFT, "Right" to RIGHT, "Up" to UP, "Down" to DOWN,
        "F1" to F1, "F2" to F2, "F3" to F3, "F4" to F4, "F5" to F5, "F6" to F6,
        "F7" to F7, "F8" to F8, "F9" to F9, "F10" to F10, "F11" to F11, "F12" to F12,
        "Ctrl" to CTRL, "Alt" to ALT, "Shift" to SHIFT, "Meta" to META, "Command" to COMMAND,
        "Ctrl+C" to CTRL_C, "Ctrl+V" to CTRL_V, "Ctrl+X" to CTRL_X, "Ctrl+Z" to CTRL_Z,
        "Ctrl+A" to CTRL_A, "Ctrl+S" to CTRL_S, "Ctrl+F" to CTRL_F, "Ctrl+Y" to CTRL_Y,
        "Alt+Tab" to ALT_TAB, "Alt+F4" to ALT_F4, "Meta+Tab" to META_TAB, "Meta+Space" to META_SPACE
    )

    private val lookup = all.entries.associate { (name, value) -> name.lowercase() to value }

    /** 按名称查询快捷键，未找到返回 null。 */
    fun byName(name: String): ShortcutKey? = lookup[name.lowercase()]
}
