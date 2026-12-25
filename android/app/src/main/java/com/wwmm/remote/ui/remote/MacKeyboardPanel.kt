package com.wwmm.remote.ui.remote

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.gestures.awaitEachGesture
import androidx.compose.foundation.gestures.awaitFirstDown
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxScope
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.hapticfeedback.HapticFeedbackType
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalHapticFeedback
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.wwmm.remote.core.DesktopOs
import com.wwmm.remote.core.HidKeys
import com.wwmm.remote.ui.input.RemotePointerState
import kotlinx.coroutines.launch

/** 修饰键粘滞锁存状态：关闭 / 单击一次性锁存 / 双击长锁。 */
private enum class ModifierLatchState { OFF, ONE_SHOT, LOCKED }

/** 键盘上的四个逻辑修饰键。 */
private enum class LogicalModifier(val symbol: String, val label: String) {
    SHIFT("⇧", "shift"),
    CONTROL("^", "control"),
    OPTION("⌥", "option"),
    COMMAND("⌘", "command")
}

/**
 * 1:1 立体物理质感 macOS 6 行全键盘面板：
 * - 深纯黑键盘底槽 #08090B，6 行弹性 weight(1f) 自适应高度；
 * - 每颗键帽具备底部 1.5dp 暗影厚度、纵向渐变顶面、1dp 冷白镜面顶部高光、
 *   四周微框 #464C58 以及按下物理下沉 1dp + 顶光收暗 + 触觉反馈；
 * - 支持 shift / control / option / command 粘滞锁存（单击一次性、双击长锁）；
 * - 当可用高度 < 300dp 时自动启用紧凑模式，确保 6 行全键盘绝不溢出裁切。
 */
@Composable
fun MacKeyboardPanel(
    pointerState: RemotePointerState,
    peerOs: Int,
    modifier: Modifier = Modifier
) {
    val scope = rememberCoroutineScope()
    var latches by remember { mutableStateOf(mapOf<LogicalModifier, ModifierLatchState>()) }
    var lastTapTimes by remember { mutableStateOf(mapOf<LogicalModifier, Long>()) }
    var capsLockOn by remember { mutableStateOf(false) }

    fun latchOf(modifierKey: LogicalModifier): ModifierLatchState =
        latches[modifierKey] ?: ModifierLatchState.OFF

    fun activeModifierMask(): Int {
        var mask = 0
        if (latchOf(LogicalModifier.SHIFT) != ModifierLatchState.OFF) mask = mask or HidKeys.MOD_LEFT_SHIFT
        if (latchOf(LogicalModifier.CONTROL) != ModifierLatchState.OFF) mask = mask or HidKeys.MOD_LEFT_CTRL
        if (latchOf(LogicalModifier.OPTION) != ModifierLatchState.OFF) mask = mask or HidKeys.MOD_LEFT_ALT
        if (latchOf(LogicalModifier.COMMAND) != ModifierLatchState.OFF) mask = mask or HidKeys.MOD_LEFT_GUI
        return mask
    }

    /** 触发普通键后自动释放一次性锁存修饰键，长锁修饰键继续保持。 */
    fun clearOneShotModifiers() {
        if (latches.values.any { it == ModifierLatchState.ONE_SHOT }) {
            latches = latches.mapValues { (_, value) ->
                if (value == ModifierLatchState.ONE_SHOT) ModifierLatchState.OFF else value
            }
        }
    }

    fun sendKey(usage: Int, letter: Char? = null) {
        val mods = activeModifierMask()
        scope.launch { pointerState.pressKeyWithMods(usage, letter, mods) }
        clearOneShotModifiers()
    }

    /** 修饰键点击：单击锁存并亮蓝边框，双击切换长锁，再次点击解锁。 */
    fun toggleModifier(modifierKey: LogicalModifier) {
        val current = latchOf(modifierKey)
        val now = System.currentTimeMillis()
        val last = lastTapTimes[modifierKey] ?: 0L
        val isDoubleTap = last > 0L && now - last <= 320L
        val next = when {
            isDoubleTap -> if (current == ModifierLatchState.LOCKED) {
                ModifierLatchState.OFF
            } else {
                ModifierLatchState.LOCKED
            }
            current == ModifierLatchState.OFF -> ModifierLatchState.ONE_SHOT
            else -> ModifierLatchState.OFF
        }
        latches = latches + (modifierKey to next)
        lastTapTimes = lastTapTimes + (modifierKey to if (isDoubleTap) 0L else now)
    }

    fun toggleCapsLock() {
        capsLockOn = !capsLockOn
        scope.launch { pointerState.pressKeyWithMods(HidKeys.KEY_CAPS_LOCK, null, 0) }
    }

    val ejectUsage = if (peerOs == DesktopOs.MACOS) {
        // macOS 上 ⏏ 辅助发送 ForwardDelete（Delete Usage）。
        HidKeys.KEY_DELETE
    } else {
        // Windows 上 ⏏ 直接发送 Delete。
        HidKeys.KEY_DELETE
    }

    BoxWithConstraints(
        modifier = modifier
            .fillMaxSize()
            .background(OppoConsolePalette.KeyboardWell)
    ) {
        val compact = maxHeight < 300.dp
        val rowGap = if (compact) 2.dp else 3.dp
        val keyGap = if (compact) 2.dp else 3.dp
        val horizontalPadding = if (compact) 3.dp else 5.dp
        val verticalPadding = if (compact) 2.dp else 4.dp

        Column(
            modifier = Modifier
                .fillMaxSize()
                .padding(horizontal = horizontalPadding, vertical = verticalPadding),
            verticalArrangement = Arrangement.spacedBy(rowGap)
        ) {
            // ==================== 第 1 行：esc + F1..F12 + ⏏ ====================
            Row(
                modifier = Modifier.weight(1f).fillMaxWidth(),
                horizontalArrangement = Arrangement.spacedBy(keyGap)
            ) {
                MacKeycap(
                    modifier = Modifier.weight(1.15f).fillMaxHeight(),
                    compact = compact,
                    onPress = { sendKey(HidKeys.KEY_ESC) }
                ) {
                    FunctionKeyLabel("esc", alignEnd = false, compact = compact)
                }
                for (index in 0 until 12) {
                    MacKeycap(
                        modifier = Modifier.weight(1f).fillMaxHeight(),
                        compact = compact,
                        onPress = { sendKey(HidKeys.KEY_F1 + index) }
                    ) {
                        CenteredKeyLabel("F${index + 1}", compact = compact, small = true)
                    }
                }
                MacKeycap(
                    modifier = Modifier.weight(1.15f).fillMaxHeight(),
                    compact = compact,
                    onPress = { sendKey(ejectUsage) }
                ) {
                    EjectVector(modifier = Modifier.align(Alignment.Center).size(if (compact) 9.dp else 11.dp))
                }
            }

            // ==================== 第 2 行：数字与符号行 + delete ====================
            Row(
                modifier = Modifier.weight(1f).fillMaxWidth(),
                horizontalArrangement = Arrangement.spacedBy(keyGap)
            ) {
                MacKeycap(
                    modifier = Modifier.weight(1f).fillMaxHeight(),
                    compact = compact,
                    onPress = { sendKey(HidKeys.KEY_GRAVE) }
                ) {
                    DoubleLineKeyLabel("~", "`", compact = compact)
                }
                val numberSymbols = listOf(
                    "!" to "1", "@" to "2", "#" to "3", "$" to "4", "%" to "5",
                    "^" to "6", "&" to "7", "*" to "8", "(" to "9", ")" to "0"
                )
                numberSymbols.forEachIndexed { index, (top, bottom) ->
                    val usage = if (index == 9) HidKeys.KEY_0 else HidKeys.KEY_1 + index
                    MacKeycap(
                        modifier = Modifier.weight(1f).fillMaxHeight(),
                        compact = compact,
                        onPress = { sendKey(usage) }
                    ) {
                        DoubleLineKeyLabel(top, bottom, compact = compact)
                    }
                }
                MacKeycap(
                    modifier = Modifier.weight(1f).fillMaxHeight(),
                    compact = compact,
                    onPress = { sendKey(HidKeys.KEY_MINUS) }
                ) {
                    DoubleLineKeyLabel("_", "-", compact = compact)
                }
                MacKeycap(
                    modifier = Modifier.weight(1f).fillMaxHeight(),
                    compact = compact,
                    onPress = { sendKey(HidKeys.KEY_EQUAL) }
                ) {
                    DoubleLineKeyLabel("+", "=", compact = compact)
                }
                MacKeycap(
                    modifier = Modifier.weight(1.55f).fillMaxHeight(),
                    compact = compact,
                    onPress = { sendKey(HidKeys.KEY_BACKSPACE) }
                ) {
                    FunctionKeyLabel("delete", alignEnd = true, compact = compact)
                }
            }

            // ==================== 第 3 行：tab + QWERTY + 括号 ====================
            Row(
                modifier = Modifier.weight(1f).fillMaxWidth(),
                horizontalArrangement = Arrangement.spacedBy(keyGap)
            ) {
                MacKeycap(
                    modifier = Modifier.weight(1.55f).fillMaxHeight(),
                    compact = compact,
                    onPress = { sendKey(HidKeys.KEY_TAB) }
                ) {
                    FunctionKeyLabel("tab", alignEnd = false, compact = compact)
                }
                val qwerty = listOf('Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P')
                qwerty.forEach { letter ->
                    MacKeycap(
                        modifier = Modifier.weight(1f).fillMaxHeight(),
                        compact = compact,
                        onPress = { sendKey(HidKeys.letterUsage(letter), letter) }
                    ) {
                        CenteredKeyLabel(letter.toString(), compact = compact)
                    }
                }
                MacKeycap(
                    modifier = Modifier.weight(1f).fillMaxHeight(),
                    compact = compact,
                    onPress = { sendKey(HidKeys.KEY_LEFT_BRACKET) }
                ) {
                    DoubleLineKeyLabel("{", "[", compact = compact)
                }
                MacKeycap(
                    modifier = Modifier.weight(1f).fillMaxHeight(),
                    compact = compact,
                    onPress = { sendKey(HidKeys.KEY_RIGHT_BRACKET) }
                ) {
                    DoubleLineKeyLabel("}", "]", compact = compact)
                }
                MacKeycap(
                    modifier = Modifier.weight(1f).fillMaxHeight(),
                    compact = compact,
                    onPress = { sendKey(HidKeys.KEY_BACKSLASH) }
                ) {
                    DoubleLineKeyLabel("|", "\\", compact = compact)
                }
            }

            // ==================== 第 4 行：caps lock + ASDFGHJKL + 分号引号 + return ====================
            Row(
                modifier = Modifier.weight(1f).fillMaxWidth(),
                horizontalArrangement = Arrangement.spacedBy(keyGap)
            ) {
                MacKeycap(
                    modifier = Modifier.weight(1.8f).fillMaxHeight(),
                    compact = compact,
                    onPress = { toggleCapsLock() }
                ) {
                    FunctionKeyLabel("caps lock", alignEnd = false, compact = compact)
                    // caps lock 左上角指示圆点：激活亮绿 #34C759。
                    Box(
                        modifier = Modifier
                            .align(Alignment.TopStart)
                            .padding(start = if (compact) 3.dp else 5.dp, top = if (compact) 3.dp else 5.dp)
                            .size(if (compact) 4.dp else 5.dp)
                            .clip(CircleShape)
                            .background(
                                if (capsLockOn) OppoConsolePalette.CapsGreen else Color(0xFF3A3F49)
                            )
                    )
                }
                val homeRow = listOf('A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L')
                homeRow.forEach { letter ->
                    MacKeycap(
                        modifier = Modifier.weight(1f).fillMaxHeight(),
                        compact = compact,
                        onPress = { sendKey(HidKeys.letterUsage(letter), letter) }
                    ) {
                        CenteredKeyLabel(letter.toString(), compact = compact)
                        // F / J 键底部物理盲打定位小横杠。
                        if (letter == 'F' || letter == 'J') {
                            Box(
                                modifier = Modifier
                                    .align(Alignment.BottomCenter)
                                    .padding(bottom = if (compact) 2.dp else 4.dp)
                                    .width(if (compact) 6.dp else 8.dp)
                                    .height(1.5.dp)
                                    .clip(RoundedCornerShape(999.dp))
                                    .background(Color(0xCCDDE3EC))
                            )
                        }
                    }
                }
                MacKeycap(
                    modifier = Modifier.weight(1f).fillMaxHeight(),
                    compact = compact,
                    onPress = { sendKey(HidKeys.KEY_SEMICOLON) }
                ) {
                    DoubleLineKeyLabel(":", ";", compact = compact)
                }
                MacKeycap(
                    modifier = Modifier.weight(1f).fillMaxHeight(),
                    compact = compact,
                    onPress = { sendKey(HidKeys.KEY_APOSTROPHE) }
                ) {
                    DoubleLineKeyLabel("\"", "'", compact = compact)
                }
                MacKeycap(
                    modifier = Modifier.weight(1.8f).fillMaxHeight(),
                    compact = compact,
                    onPress = { sendKey(HidKeys.KEY_ENTER) }
                ) {
                    FunctionKeyLabel("return", alignEnd = true, compact = compact)
                }
            }

            // ==================== 第 5 行：shift + ZXCVBNM + 标点 + shift ====================
            Row(
                modifier = Modifier.weight(1f).fillMaxWidth(),
                horizontalArrangement = Arrangement.spacedBy(keyGap)
            ) {
                MacKeycap(
                    modifier = Modifier.weight(2.25f).fillMaxHeight(),
                    compact = compact,
                    latch = latchOf(LogicalModifier.SHIFT),
                    onPress = { toggleModifier(LogicalModifier.SHIFT) }
                ) {
                    FunctionKeyLabel("shift", alignEnd = false, compact = compact)
                }
                val bottomLetters = listOf('Z', 'X', 'C', 'V', 'B', 'N', 'M')
                bottomLetters.forEach { letter ->
                    MacKeycap(
                        modifier = Modifier.weight(1f).fillMaxHeight(),
                        compact = compact,
                        onPress = { sendKey(HidKeys.letterUsage(letter), letter) }
                    ) {
                        CenteredKeyLabel(letter.toString(), compact = compact)
                    }
                }
                MacKeycap(
                    modifier = Modifier.weight(1f).fillMaxHeight(),
                    compact = compact,
                    onPress = { sendKey(HidKeys.KEY_COMMA) }
                ) {
                    DoubleLineKeyLabel("<", ",", compact = compact)
                }
                MacKeycap(
                    modifier = Modifier.weight(1f).fillMaxHeight(),
                    compact = compact,
                    onPress = { sendKey(HidKeys.KEY_PERIOD) }
                ) {
                    DoubleLineKeyLabel(">", ".", compact = compact)
                }
                MacKeycap(
                    modifier = Modifier.weight(1f).fillMaxHeight(),
                    compact = compact,
                    onPress = { sendKey(HidKeys.KEY_SLASH) }
                ) {
                    DoubleLineKeyLabel("?", "/", compact = compact)
                }
                MacKeycap(
                    modifier = Modifier.weight(2.25f).fillMaxHeight(),
                    compact = compact,
                    latch = latchOf(LogicalModifier.SHIFT),
                    onPress = { toggleModifier(LogicalModifier.SHIFT) }
                ) {
                    FunctionKeyLabel("shift", alignEnd = true, compact = compact)
                }
            }

            // ==================== 第 6 行：control / option / command / space / command / option ====================
            Row(
                modifier = Modifier.weight(1f).fillMaxWidth(),
                horizontalArrangement = Arrangement.spacedBy(keyGap)
            ) {
                MacKeycap(
                    modifier = Modifier.weight(1.3f).fillMaxHeight(),
                    compact = compact,
                    latch = latchOf(LogicalModifier.CONTROL),
                    onPress = { toggleModifier(LogicalModifier.CONTROL) }
                ) {
                    SymbolNameKeyLabel(
                        symbol = LogicalModifier.CONTROL.symbol,
                        name = LogicalModifier.CONTROL.label,
                        symbolAtTopEnd = true,
                        compact = compact
                    )
                }
                MacKeycap(
                    modifier = Modifier.weight(1.3f).fillMaxHeight(),
                    compact = compact,
                    latch = latchOf(LogicalModifier.OPTION),
                    onPress = { toggleModifier(LogicalModifier.OPTION) }
                ) {
                    SymbolNameKeyLabel(
                        symbol = LogicalModifier.OPTION.symbol,
                        name = LogicalModifier.OPTION.label,
                        symbolAtTopEnd = true,
                        compact = compact
                    )
                }
                MacKeycap(
                    modifier = Modifier.weight(1.45f).fillMaxHeight(),
                    compact = compact,
                    latch = latchOf(LogicalModifier.COMMAND),
                    onPress = { toggleModifier(LogicalModifier.COMMAND) }
                ) {
                    SymbolNameKeyLabel(
                        symbol = LogicalModifier.COMMAND.symbol,
                        name = LogicalModifier.COMMAND.label,
                        symbolAtTopEnd = true,
                        compact = compact
                    )
                }
                MacKeycap(
                    modifier = Modifier.weight(5.2f).fillMaxHeight(),
                    compact = compact,
                    onPress = { sendKey(HidKeys.KEY_SPACE) }
                ) {
                    // 空格键保持干净无丝印。
                }
                MacKeycap(
                    modifier = Modifier.weight(1.45f).fillMaxHeight(),
                    compact = compact,
                    latch = latchOf(LogicalModifier.COMMAND),
                    onPress = { toggleModifier(LogicalModifier.COMMAND) }
                ) {
                    SymbolNameKeyLabel(
                        symbol = LogicalModifier.COMMAND.symbol,
                        name = LogicalModifier.COMMAND.label,
                        symbolAtTopEnd = false,
                        compact = compact
                    )
                }
                MacKeycap(
                    modifier = Modifier.weight(1.3f).fillMaxHeight(),
                    compact = compact,
                    latch = latchOf(LogicalModifier.OPTION),
                    onPress = { toggleModifier(LogicalModifier.OPTION) }
                ) {
                    SymbolNameKeyLabel(
                        symbol = LogicalModifier.OPTION.symbol,
                        name = LogicalModifier.OPTION.label,
                        symbolAtTopEnd = false,
                        compact = compact
                    )
                }
            }
        }
    }
}

/**
 * 立体物理质感键帽：
 * 底部 1.5dp 暗影厚度 + 纵向渐变顶面 + 顶部冷白镜面高光 + 四周微框；
 * 按下物理下沉 1dp、顶光收暗并触发轻触觉反馈。
 */
@Composable
private fun MacKeycap(
    modifier: Modifier = Modifier,
    compact: Boolean,
    latch: ModifierLatchState = ModifierLatchState.OFF,
    onPress: () -> Unit,
    content: @Composable BoxScope.() -> Unit
) {
    val haptic = LocalHapticFeedback.current
    val currentOnPress by rememberUpdatedState(onPress)
    var pressed by remember { mutableStateOf(false) }
    val shape = RoundedCornerShape(if (compact) 4.dp else 5.dp)
    val innerShape = RoundedCornerShape(if (compact) 3.5.dp else 4.5.dp)
    val accented = latch != ModifierLatchState.OFF
    val locked = latch == ModifierLatchState.LOCKED
    val borderColor = if (accented) OppoConsolePalette.AccentBlue else OppoConsolePalette.KeyBorder
    val borderWidth = if (locked) 1.5.dp else 1.dp

    val gradientColors = when {
        pressed -> listOf(Color(0xFF1E2127), Color(0xFF17191E), Color(0xFF121418))
        locked -> listOf(Color(0xFF23324B), Color(0xFF1B283E), Color(0xFF151E2F))
        accented -> listOf(Color(0xFF28364E), Color(0xFF1E2A40), Color(0xFF171F30))
        else -> listOf(
            OppoConsolePalette.KeyTop,
            OppoConsolePalette.KeyMiddle,
            OppoConsolePalette.KeyBottom
        )
    }

    Box(
        modifier = modifier
            .graphicsLayer {
                // 按下时物理下沉 1dp。
                translationY = if (pressed) 1.dp.toPx() else 0f
            }
            .clip(shape)
            // 外层纯黑底：底部露出 1.5dp 形成物理暗影厚度。
            .background(Color(0xFF040507))
            .border(borderWidth, borderColor, shape)
            .pointerInput(Unit) {
                awaitEachGesture {
                    val down = awaitFirstDown(requireUnconsumed = false)
                    down.consume()
                    pressed = true
                    haptic.performHapticFeedback(HapticFeedbackType.LongPress)
                    currentOnPress()
                    try {
                        while (true) {
                            val event = awaitPointerEvent()
                            if (event.changes.none { it.pressed }) break
                        }
                    } finally {
                        pressed = false
                    }
                }
            }
    ) {
        // 顶面：距底 1.5dp 露出暗影层。
        Box(
            modifier = Modifier
                .fillMaxSize()
                .padding(bottom = 1.5.dp)
                .clip(innerShape)
                .background(Brush.verticalGradient(colors = gradientColors))
                .border(0.75.dp, Color(0x80464C58), innerShape)
        ) {
            // 顶部 1dp 冷白镜面倒角高光（按下时收暗）。
            Box(
                modifier = Modifier
                    .align(Alignment.TopCenter)
                    .fillMaxWidth()
                    .height(1.dp)
                    .background(
                        OppoConsolePalette.KeyHighlight.copy(
                            alpha = if (pressed) 0.07f else 0.22f
                        )
                    )
            )
            content()
            // 长锁修饰键右下角蓝色圆点，与一次性锁存（仅蓝边框）视觉区分。
            if (locked) {
                Box(
                    modifier = Modifier
                        .align(Alignment.BottomEnd)
                        .padding(end = if (compact) 3.dp else 4.dp, bottom = if (compact) 3.dp else 4.dp)
                        .size(if (compact) 4.dp else 5.dp)
                        .clip(CircleShape)
                        .background(OppoConsolePalette.AccentBlue)
                )
            }
        }
    }
}

/** 居中单行丝印（字母/F 键）。 */
@Composable
private fun BoxScope.CenteredKeyLabel(text: String, compact: Boolean, small: Boolean = false) {
    Text(
        text = text,
        color = OppoConsolePalette.TextPrimary,
        fontSize = when {
            small && compact -> 6.5.sp
            small -> 8.sp
            compact -> 10.sp
            else -> 13.sp
        },
        fontWeight = FontWeight.Medium,
        maxLines = 1,
        modifier = Modifier.align(Alignment.Center)
    )
}

/** 左功能键左下对齐 / 右功能键右下对齐丝印。 */
@Composable
private fun BoxScope.FunctionKeyLabel(text: String, alignEnd: Boolean, compact: Boolean) {
    Box(
        modifier = Modifier
            .fillMaxSize()
            .padding(
                start = if (alignEnd) 0.dp else if (compact) 3.dp else 5.dp,
                end = if (alignEnd) if (compact) 3.dp else 5.dp else 0.dp,
                bottom = if (compact) 2.dp else 4.dp
            ),
        contentAlignment = if (alignEnd) Alignment.BottomEnd else Alignment.BottomStart
    ) {
        Text(
            text = text,
            color = OppoConsolePalette.TextPrimary,
            fontSize = if (compact) 7.sp else 9.sp,
            fontWeight = FontWeight.Medium,
            maxLines = 1
        )
    }
}

/** 双字符键上下居中双行丝印。 */
@Composable
private fun BoxScope.DoubleLineKeyLabel(top: String, bottom: String, compact: Boolean) {
    Column(
        modifier = Modifier.align(Alignment.Center),
        horizontalAlignment = Alignment.CenterHorizontally,
        verticalArrangement = Arrangement.Center
    ) {
        Text(
            text = top,
            color = OppoConsolePalette.TextPrimary,
            fontSize = if (compact) 6.5.sp else 8.sp,
            lineHeight = if (compact) 7.sp else 9.sp,
            fontWeight = FontWeight.Normal,
            maxLines = 1
        )
        Text(
            text = bottom,
            color = OppoConsolePalette.TextPrimary.copy(alpha = 0.88f),
            fontSize = if (compact) 8.5.sp else 10.5.sp,
            lineHeight = if (compact) 9.sp else 11.sp,
            fontWeight = FontWeight.Medium,
            maxLines = 1
        )
    }
}

/**
 * 底行修饰键丝印：
 * 左半 control/option/command：符号在右上、名称在左下；
 * 右半 command/option：符号在左上、名称在左下。
 */
@Composable
private fun BoxScope.SymbolNameKeyLabel(
    symbol: String,
    name: String,
    symbolAtTopEnd: Boolean,
    compact: Boolean
) {
    Box(modifier = Modifier.fillMaxSize()) {
        Text(
            text = symbol,
            color = OppoConsolePalette.TextPrimary,
            fontSize = if (compact) 8.sp else 10.sp,
            fontWeight = FontWeight.Medium,
            maxLines = 1,
            modifier = Modifier
                .align(if (symbolAtTopEnd) Alignment.TopEnd else Alignment.TopStart)
                .padding(
                    start = if (symbolAtTopEnd) 0.dp else if (compact) 3.dp else 4.dp,
                    end = if (symbolAtTopEnd) if (compact) 3.dp else 4.dp else 0.dp,
                    top = if (compact) 2.dp else 3.dp
                )
        )
        Text(
            text = name,
            color = OppoConsolePalette.TextPrimary,
            fontSize = if (compact) 7.sp else 8.5.sp,
            fontWeight = FontWeight.Medium,
            maxLines = 1,
            modifier = Modifier
                .align(Alignment.BottomStart)
                .padding(
                    start = if (compact) 3.dp else 4.dp,
                    bottom = if (compact) 2.dp else 3.dp
                )
        )
    }
}

/** 右上角 ⏏ 键纯白矢量图标：上三角 + 下横杠。 */
@Composable
private fun EjectVector(modifier: Modifier = Modifier) {
    Canvas(modifier = modifier) {
        val w = size.width
        val h = size.height
        val triangle = Path().apply {
            moveTo(w * 0.5f, h * 0.08f)
            lineTo(w * 0.94f, h * 0.60f)
            lineTo(w * 0.06f, h * 0.60f)
            close()
        }
        drawPath(path = triangle, color = Color.White)
        drawRect(
            color = Color.White,
            topLeft = Offset(w * 0.08f, h * 0.72f),
            size = androidx.compose.ui.geometry.Size(w * 0.84f, h * 0.16f)
        )
    }
}
