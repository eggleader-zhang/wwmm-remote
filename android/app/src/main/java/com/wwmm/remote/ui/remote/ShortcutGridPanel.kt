package com.wwmm.remote.ui.remote

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.lazy.grid.GridCells
import androidx.compose.foundation.lazy.grid.LazyVerticalGrid
import androidx.compose.foundation.lazy.grid.items
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.rounded.Redo
import androidx.compose.material.icons.automirrored.rounded.Undo
import androidx.compose.material.icons.rounded.Apps
import androidx.compose.material.icons.rounded.ContentCopy
import androidx.compose.material.icons.rounded.ContentCut
import androidx.compose.material.icons.rounded.ContentPaste
import androidx.compose.material.icons.rounded.Dashboard
import androidx.compose.material.icons.rounded.Lock
import androidx.compose.material.icons.rounded.PhotoCamera
import androidx.compose.material.icons.rounded.Save
import androidx.compose.material.icons.rounded.Search
import androidx.compose.material.icons.rounded.SelectAll
import androidx.compose.material3.Icon
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.hapticfeedback.HapticFeedbackType
import androidx.compose.ui.platform.LocalHapticFeedback
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.wwmm.remote.core.DesktopOs
import com.wwmm.remote.core.HidKeys
import com.wwmm.remote.ui.input.GestureKeyCombo
import com.wwmm.remote.ui.input.RemotePointerState
import com.wwmm.remote.ui.input.primaryShortcutModifier
import kotlinx.coroutines.launch

/** 快捷键面板单个办公快捷操作描述。 */
private data class OfficeShortcutCard(
    val id: String,
    val label: String,
    val hint: String,
    val icon: ImageVector,
    val combo: GestureKeyCombo
)

/** 按被控端系统生成高频办公组合键卡片数据。 */
private fun buildOfficeShortcuts(peerOs: Int): List<OfficeShortcutCard> {
    val mac = peerOs == DesktopOs.MACOS
    val primary = primaryShortcutModifier(peerOs)
    val commandOrCtrl = if (mac) "⌘" else "Ctrl"
    val comboWord = if (mac) "⌘" else "Win"
    return listOf(
        OfficeShortcutCard(
            id = "select_all",
            label = "全选",
            hint = "$commandOrCtrl + A",
            icon = Icons.Rounded.SelectAll,
            combo = GestureKeyCombo(HidKeys.KEY_A, primary, 'A')
        ),
        OfficeShortcutCard(
            id = "copy",
            label = "复制",
            hint = "$commandOrCtrl + C",
            icon = Icons.Rounded.ContentCopy,
            combo = GestureKeyCombo(HidKeys.KEY_C, primary, 'C')
        ),
        OfficeShortcutCard(
            id = "paste",
            label = "粘贴",
            hint = "$commandOrCtrl + V",
            icon = Icons.Rounded.ContentPaste,
            combo = GestureKeyCombo(HidKeys.KEY_V, primary, 'V')
        ),
        OfficeShortcutCard(
            id = "cut",
            label = "剪切",
            hint = "$commandOrCtrl + X",
            icon = Icons.Rounded.ContentCut,
            combo = GestureKeyCombo(HidKeys.KEY_X, primary, 'X')
        ),
        OfficeShortcutCard(
            id = "undo",
            label = "撤销",
            hint = "$commandOrCtrl + Z",
            icon = Icons.AutoMirrored.Rounded.Undo,
            combo = GestureKeyCombo(HidKeys.KEY_Z, primary, 'Z')
        ),
        OfficeShortcutCard(
            id = "redo",
            label = "重做",
            hint = if (mac) "⌘ + ⇧ + Z" else "Ctrl + Y",
            icon = Icons.AutoMirrored.Rounded.Redo,
            combo = if (mac) {
                GestureKeyCombo(HidKeys.KEY_Z, HidKeys.MOD_LEFT_GUI or HidKeys.MOD_LEFT_SHIFT, 'Z')
            } else {
                GestureKeyCombo(HidKeys.KEY_Y, HidKeys.MOD_LEFT_CTRL, 'Y')
            }
        ),
        OfficeShortcutCard(
            id = "save",
            label = "保存",
            hint = "$commandOrCtrl + S",
            icon = Icons.Rounded.Save,
            combo = GestureKeyCombo(HidKeys.KEY_S, primary, 'S')
        ),
        OfficeShortcutCard(
            id = "find",
            label = "查找",
            hint = "$commandOrCtrl + F",
            icon = Icons.Rounded.Search,
            combo = GestureKeyCombo(HidKeys.KEY_F, primary, 'F')
        ),
        OfficeShortcutCard(
            id = "switch_app",
            label = "切换应用",
            hint = if (mac) "⌘ + Tab" else "Alt + Tab",
            icon = Icons.Rounded.Apps,
            combo = if (mac) {
                GestureKeyCombo(HidKeys.KEY_TAB, HidKeys.MOD_LEFT_GUI)
            } else {
                GestureKeyCombo(HidKeys.KEY_TAB, HidKeys.MOD_LEFT_ALT)
            }
        ),
        OfficeShortcutCard(
            id = "mission_control",
            label = if (mac) "调度中心" else "任务视图",
            hint = if (mac) "Ctrl + ↑" else "Win + Tab",
            icon = Icons.Rounded.Dashboard,
            combo = if (mac) {
                GestureKeyCombo(HidKeys.KEY_UP, HidKeys.MOD_LEFT_CTRL)
            } else {
                GestureKeyCombo(HidKeys.KEY_TAB, HidKeys.MOD_LEFT_GUI)
            }
        ),
        OfficeShortcutCard(
            id = "screenshot",
            label = "截屏",
            hint = if (mac) "⌘ + ⇧ + 3" else "Win + Shift + S",
            icon = Icons.Rounded.PhotoCamera,
            combo = if (mac) {
                GestureKeyCombo(HidKeys.KEY_3, HidKeys.MOD_LEFT_GUI or HidKeys.MOD_LEFT_SHIFT)
            } else {
                GestureKeyCombo(HidKeys.KEY_S, HidKeys.MOD_LEFT_GUI or HidKeys.MOD_LEFT_SHIFT, 'S')
            }
        ),
        OfficeShortcutCard(
            id = "lock",
            label = "锁屏",
            hint = if (mac) "⌃ + ⌘ + Q" else "$comboWord + L",
            icon = Icons.Rounded.Lock,
            combo = if (mac) {
                GestureKeyCombo(
                    HidKeys.KEY_Q,
                    HidKeys.MOD_LEFT_CTRL or HidKeys.MOD_LEFT_GUI,
                    'Q'
                )
            } else {
                GestureKeyCombo(HidKeys.KEY_L, HidKeys.MOD_LEFT_GUI, 'L')
            }
        )
    )
}

/**
 * 快捷键 Tab：高频办公组合键大卡片网格。
 * 自动按被控端系统切换 Command 或 Ctrl/Win 键位与中文标注，所有图标均为纯矢量。
 */
@Composable
fun ShortcutGridPanel(
    pointerState: RemotePointerState,
    peerOs: Int,
    modifier: Modifier = Modifier
) {
    val scope = rememberCoroutineScope()
    val haptic = LocalHapticFeedback.current
    val cards = buildOfficeShortcuts(peerOs)

    BoxWithConstraints(
        modifier = modifier
            .fillMaxSize()
            .background(OppoConsolePalette.PanelBg)
    ) {
        val compact = maxHeight < 300.dp
        val spacing = if (compact) 6.dp else 10.dp
        val columns = GridCells.Adaptive(minSize = if (compact) 108.dp else 142.dp)
        LazyVerticalGrid(
            columns = columns,
            modifier = Modifier.fillMaxSize(),
            contentPadding = androidx.compose.foundation.layout.PaddingValues(
                horizontal = if (compact) 6.dp else 10.dp,
                vertical = if (compact) 5.dp else 10.dp
            ),
            horizontalArrangement = Arrangement.spacedBy(spacing),
            verticalArrangement = Arrangement.spacedBy(spacing)
        ) {
            items(cards, key = { it.id }) { card ->
                ShortcutBigCard(
                    card = card,
                    compact = compact,
                    onClick = {
                        haptic.performHapticFeedback(HapticFeedbackType.LongPress)
                        scope.launch {
                            pointerState.pressKeyWithMods(
                                card.combo.usage,
                                card.combo.letter,
                                card.combo.mods
                            )
                        }
                    }
                )
            }
        }
    }
}

/** 高频办公组合键大卡片：纯矢量图标 + 中文操作名 + 组合键提示。 */
@Composable
private fun ShortcutBigCard(
    card: OfficeShortcutCard,
    compact: Boolean,
    onClick: () -> Unit
) {
    val shape = RoundedCornerShape(if (compact) 10.dp else 14.dp)
    Column(
        modifier = Modifier
            .fillMaxWidth()
            .height(if (compact) 62.dp else 86.dp)
            .clip(shape)
            .background(Color(0xFF1C2027))
            .border(1.dp, Color(0xFF353B46), shape)
            .clickable(onClick = onClick)
            .padding(horizontal = if (compact) 6.dp else 10.dp, vertical = if (compact) 5.dp else 9.dp),
        horizontalAlignment = Alignment.CenterHorizontally,
        verticalArrangement = Arrangement.Center
    ) {
        Icon(
            imageVector = card.icon,
            contentDescription = card.label,
            tint = Color.White,
            modifier = Modifier.size(if (compact) 18.dp else 24.dp)
        )
        Spacer(Modifier.height(if (compact) 2.dp else 5.dp))
        Text(
            text = card.label,
            color = OppoConsolePalette.TextPrimary,
            fontSize = if (compact) 10.sp else 12.sp,
            fontWeight = FontWeight.SemiBold,
            maxLines = 1,
            textAlign = TextAlign.Center
        )
        Text(
            text = card.hint,
            color = OppoConsolePalette.TextSecondary,
            fontSize = if (compact) 8.sp else 10.sp,
            maxLines = 1,
            textAlign = TextAlign.Center
        )
    }
}
