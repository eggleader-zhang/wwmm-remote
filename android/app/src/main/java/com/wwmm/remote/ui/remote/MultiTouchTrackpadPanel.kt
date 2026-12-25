package com.wwmm.remote.ui.remote

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.awaitEachGesture
import androidx.compose.foundation.gestures.awaitFirstDown
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.rounded.Undo
import androidx.compose.material.icons.rounded.ContentCopy
import androidx.compose.material.icons.rounded.ContentCut
import androidx.compose.material.icons.rounded.ContentPaste
import androidx.compose.material.icons.rounded.MoreHoriz
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Icon
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.input.pointer.PointerInputChange
import androidx.compose.ui.input.pointer.PointerInputScope
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.wwmm.remote.core.HidKeys
import com.wwmm.remote.ui.input.RemotePointerState
import com.wwmm.remote.ui.input.classifyThreeFingerSwipe
import com.wwmm.remote.ui.input.mapPinchZoomWheel
import com.wwmm.remote.ui.input.mapThreeFingerGesture
import com.wwmm.remote.ui.input.primaryShortcutModifier
import kotlinx.coroutines.coroutineScope
import kotlinx.coroutines.launch
import kotlin.math.abs

/**
 * 触控板模式面板：
 * - 左侧 5 枚快捷按钮：复制 / 剪切 / 粘贴 / 撤销 / 更多（切至快捷键 Tab），
 *   按被控端系统自动发送 Cmd 或 Ctrl 组合键；阔折叠矮高屏（可用高度 < 300dp）自动切换为紧凑 2 列；
 * - 中央超大磨砂深炭灰实体触控板（16dp 圆角、顶部微高光边与凹槽内边框），右上角纯矢量 ⓘ 手势指南按钮；
 * - 完整支持单指/双指/三指多点触控手势，并按 macOS / Windows 映射三指快捷键与捏合缩放。
 */
@Composable
fun MultiTouchTrackpadPanel(
    pointerState: RemotePointerState,
    peerOs: Int,
    onOpenShortcuts: () -> Unit,
    modifier: Modifier = Modifier
) {
    val scope = rememberCoroutineScope()
    var showGestureGuide by remember { mutableStateOf(false) }
    val shortcutMods = primaryShortcutModifier(peerOs)

    BoxWithConstraints(
        modifier = modifier
            .fillMaxSize()
            .background(OppoConsolePalette.PanelBg)
    ) {
        val compact = maxHeight < 300.dp
        val padding = if (compact) 5.dp else 8.dp
        val gap = if (compact) 5.dp else 8.dp
        Row(
            modifier = Modifier
                .fillMaxSize()
                .padding(padding),
            horizontalArrangement = Arrangement.spacedBy(gap)
        ) {
            // ==================== 左侧 5 枚快捷按钮 ====================
            if (compact) {
                // 紧凑模式：2 列 × 3 行排布，全部 5 个按钮一屏全显无需滚动。
                Column(
                    modifier = Modifier
                        .width(148.dp)
                        .fillMaxHeight(),
                    verticalArrangement = Arrangement.spacedBy(gap)
                ) {
                    Row(
                        modifier = Modifier.weight(1f).fillMaxWidth(),
                        horizontalArrangement = Arrangement.spacedBy(gap)
                    ) {
                        TrackpadQuickButton(
                            icon = Icons.Rounded.ContentCopy,
                            label = "复制",
                            compact = true,
                            modifier = Modifier.weight(1f).fillMaxHeight(),
                            onClick = {
                                scope.launch {
                                    pointerState.pressKeyWithMods(HidKeys.KEY_C, 'C', shortcutMods)
                                }
                            }
                        )
                        TrackpadQuickButton(
                            icon = Icons.Rounded.ContentCut,
                            label = "剪切",
                            compact = true,
                            modifier = Modifier.weight(1f).fillMaxHeight(),
                            onClick = {
                                scope.launch {
                                    pointerState.pressKeyWithMods(HidKeys.KEY_X, 'X', shortcutMods)
                                }
                            }
                        )
                    }
                    Row(
                        modifier = Modifier.weight(1f).fillMaxWidth(),
                        horizontalArrangement = Arrangement.spacedBy(gap)
                    ) {
                        TrackpadQuickButton(
                            icon = Icons.Rounded.ContentPaste,
                            label = "粘贴",
                            compact = true,
                            modifier = Modifier.weight(1f).fillMaxHeight(),
                            onClick = {
                                scope.launch {
                                    pointerState.pressKeyWithMods(HidKeys.KEY_V, 'V', shortcutMods)
                                }
                            }
                        )
                        TrackpadQuickButton(
                            icon = Icons.AutoMirrored.Rounded.Undo,
                            label = "撤销",
                            compact = true,
                            modifier = Modifier.weight(1f).fillMaxHeight(),
                            onClick = {
                                scope.launch {
                                    pointerState.pressKeyWithMods(HidKeys.KEY_Z, 'Z', shortcutMods)
                                }
                            }
                        )
                    }
                    Row(
                        modifier = Modifier.weight(1f).fillMaxWidth(),
                        horizontalArrangement = Arrangement.spacedBy(gap)
                    ) {
                        TrackpadQuickButton(
                            icon = Icons.Rounded.MoreHoriz,
                            label = "更多",
                            compact = true,
                            modifier = Modifier.weight(1f).fillMaxHeight(),
                            onClick = onOpenShortcuts
                        )
                        Spacer(Modifier.weight(1f))
                    }
                }
            } else {
                // 常规模式：左侧单列 5 枚胶囊按钮。
                Column(
                    modifier = Modifier
                        .width(108.dp)
                        .fillMaxHeight(),
                    verticalArrangement = Arrangement.spacedBy(6.dp)
                ) {
                    TrackpadQuickButton(
                        icon = Icons.Rounded.ContentCopy,
                        label = "复制",
                        compact = false,
                        modifier = Modifier.weight(1f).fillMaxWidth(),
                        onClick = {
                            scope.launch {
                                pointerState.pressKeyWithMods(HidKeys.KEY_C, 'C', shortcutMods)
                            }
                        }
                    )
                    TrackpadQuickButton(
                        icon = Icons.Rounded.ContentCut,
                        label = "剪切",
                        compact = false,
                        modifier = Modifier.weight(1f).fillMaxWidth(),
                        onClick = {
                            scope.launch {
                                pointerState.pressKeyWithMods(HidKeys.KEY_X, 'X', shortcutMods)
                            }
                        }
                    )
                    TrackpadQuickButton(
                        icon = Icons.Rounded.ContentPaste,
                        label = "粘贴",
                        compact = false,
                        modifier = Modifier.weight(1f).fillMaxWidth(),
                        onClick = {
                            scope.launch {
                                pointerState.pressKeyWithMods(HidKeys.KEY_V, 'V', shortcutMods)
                            }
                        }
                    )
                    TrackpadQuickButton(
                        icon = Icons.AutoMirrored.Rounded.Undo,
                        label = "撤销",
                        compact = false,
                        modifier = Modifier.weight(1f).fillMaxWidth(),
                        onClick = {
                            scope.launch {
                                pointerState.pressKeyWithMods(HidKeys.KEY_Z, 'Z', shortcutMods)
                            }
                        }
                    )
                    TrackpadQuickButton(
                        icon = Icons.Rounded.MoreHoriz,
                        label = "更多",
                        compact = false,
                        modifier = Modifier.weight(1f).fillMaxWidth(),
                        onClick = onOpenShortcuts
                    )
                }
            }

            // ==================== 中央超大磨砂实体触控板 ====================
            Box(
                modifier = Modifier
                    .weight(1f)
                    .fillMaxHeight()
                    .clip(RoundedCornerShape(16.dp))
                    .background(
                        Brush.verticalGradient(
                            colors = listOf(
                                Color(0xFF2B2E35),
                                Color(0xFF202329),
                                Color(0xFF15171C)
                            )
                        )
                    )
                    .border(1.dp, Color(0xFF4A505C), RoundedCornerShape(16.dp))
            ) {
                // 底层手势识别层：info 按钮位于其上，避免点击指南按钮误触发触控板手势。
                Box(
                    modifier = Modifier
                        .matchParentSize()
                        .pointerInput(pointerState, peerOs) {
                        detectMultiTouchTrackpad(pointerState, peerOs)
                    }
                )
                // 凹槽内边框质感。
                Box(
                    modifier = Modifier
                        .fillMaxSize()
                        .padding(4.dp)
                        .border(1.dp, Color(0x22FFFFFF), RoundedCornerShape(12.dp))
                )
                // 顶部微高光边。
                Box(
                    modifier = Modifier
                        .align(Alignment.TopCenter)
                        .padding(horizontal = 14.dp)
                        .fillMaxWidth()
                        .height(1.dp)
                        .background(Color(0x44FFFFFF))
                )
                // 中央低对比度手势提示文案。
                Column(
                    modifier = Modifier.align(Alignment.Center),
                    horizontalAlignment = Alignment.CenterHorizontally
                ) {
                    Text(
                        text = "触控板",
                        color = Color(0x66FFFFFF),
                        fontSize = if (compact) 11.sp else 13.sp,
                        fontWeight = FontWeight.Medium
                    )
                    if (!compact) {
                        Spacer(Modifier.height(4.dp))
                        Text(
                            text = "单指移动 · 双指滚动/右键 · 三指切换桌面",
                            color = Color(0x4DFFFFFF),
                            fontSize = 10.sp
                        )
                    }
                }
                // 右上角纯矢量 ⓘ 手势指南按钮。
                Box(
                    modifier = Modifier
                        .align(Alignment.TopEnd)
                        .padding(if (compact) 5.dp else 8.dp)
                        .size(if (compact) 24.dp else 28.dp)
                        .clip(CircleShape)
                        .background(Color(0x33101418))
                        .border(1.dp, Color(0x55FFFFFF), CircleShape)
                        .clickable { showGestureGuide = true }
                        .semantics { contentDescription = "查看多点触控手势指南" },
                    contentAlignment = Alignment.Center
                ) {
                    InfoCircleVector(
                        tint = Color.White,
                        modifier = Modifier.size(if (compact) 14.dp else 16.dp)
                    )
                }
            }
        }
    }

    if (showGestureGuide) {
        TrackpadGestureGuideDialog(onDismiss = { showGestureGuide = false })
    }
}

/** 触控板左侧快捷按钮（纯矢量图标 + 中文标签）。 */
@Composable
private fun TrackpadQuickButton(
    icon: ImageVector,
    label: String,
    compact: Boolean,
    modifier: Modifier = Modifier,
    onClick: () -> Unit
) {
    val shape = RoundedCornerShape(if (compact) 10.dp else 12.dp)
    Column(
        modifier = modifier
            .clip(shape)
            .background(Color(0xFF1C2027))
            .border(1.dp, Color(0xFF353B46), shape)
            .clickable(onClick = onClick)
            .padding(horizontal = if (compact) 2.dp else 4.dp, vertical = if (compact) 3.dp else 4.dp),
        horizontalAlignment = Alignment.CenterHorizontally,
        verticalArrangement = Arrangement.Center
    ) {
        Icon(
            imageVector = icon,
            contentDescription = label,
            tint = Color.White,
            modifier = Modifier.size(if (compact) 16.dp else 19.dp)
        )
        Spacer(Modifier.height(if (compact) 1.dp else 3.dp))
        Text(
            text = label,
            color = OppoConsolePalette.TextSecondary,
            fontSize = if (compact) 8.sp else 10.sp,
            fontWeight = FontWeight.Medium,
            maxLines = 1
        )
    }
}

/** 纯矢量 ⓘ 圆形信息图标。 */
@Composable
private fun InfoCircleVector(tint: Color, modifier: Modifier = Modifier) {
    Canvas(modifier = modifier) {
        val radius = size.minDimension / 2f
        val center = Offset(size.width / 2f, size.height / 2f)
        drawCircle(
            color = tint,
            radius = radius - 1.dp.toPx(),
            center = center,
            style = Stroke(width = size.minDimension * 0.10f)
        )
        // 字母 i 的圆点与竖线。
        drawCircle(
            color = tint,
            radius = radius * 0.12f,
            center = Offset(center.x, center.y - radius * 0.42f)
        )
        drawLine(
            color = tint,
            start = Offset(center.x, center.y - radius * 0.10f),
            end = Offset(center.x, center.y + radius * 0.45f),
            strokeWidth = size.minDimension * 0.13f,
            cap = StrokeCap.Round
        )
    }
}

/** macOS / Windows 多点触控手势对照弹窗。 */
@Composable
private fun TrackpadGestureGuideDialog(onDismiss: () -> Unit) {
    AlertDialog(
        onDismissRequest = onDismiss,
        containerColor = Color(0xFF1B1F26),
        title = {
            Text(
                text = "多点触控手势指南",
                color = OppoConsolePalette.TextPrimary,
                fontWeight = FontWeight.Bold
            )
        },
        text = {
            Column(
                modifier = Modifier
                    .verticalScroll(rememberScrollState()),
                verticalArrangement = Arrangement.spacedBy(8.dp)
            ) {
                GuideRow("单指移动 / 轻点", "移动光标 / 左键单击")
                GuideRow("单指双击按住拖动", "左键按下拖拽并松手释放")
                GuideRow("双指轻点", "右键单击")
                GuideRow("双指上下 / 左右滑动", "平滑滚轮")
                GuideRow("双指捏合 / 张开", "macOS: ⌘ + 滚轮 · Windows: Ctrl + 滚轮")
                GuideRow("三指上滑", "macOS: Ctrl + ↑ · Windows: Win + Tab")
                GuideRow("三指下滑", "macOS: Ctrl + ↓ · Windows: Win + D")
                GuideRow("三指左 / 右滑", "macOS: Ctrl + ←/→ · Windows: Ctrl + Win + ←/→")
            }
        },
        confirmButton = {
            TextButton(onClick = onDismiss) {
                Text("知道了", color = OppoConsolePalette.AccentBlue)
            }
        }
    )
}

@Composable
private fun GuideRow(gesture: String, action: String) {
    Column {
        Text(
            text = gesture,
            color = OppoConsolePalette.TextPrimary,
            fontSize = 12.sp,
            fontWeight = FontWeight.SemiBold
        )
        Text(
            text = action,
            color = OppoConsolePalette.TextSecondary,
            fontSize = 11.sp,
            lineHeight = 16.sp
        )
    }
}

/** 计算多点触控质心。 */
private fun centroidOf(changes: List<PointerInputChange>): Offset =
    changes.fold(Offset.Zero) { acc, change -> acc + change.position } /
        changes.size.coerceAtLeast(1).toFloat()

/** 计算前两指间距。 */
private fun spanOf(changes: List<PointerInputChange>): Float {
    if (changes.size < 2) return 0f
    return (changes[0].position - changes[1].position).getDistance()
}

/**
 * 多点触控触控板手势识别：
 * - 单指移动光标、轻点左键、双击按住拖拽；
 * - 双指轻点右键、双指滑动滚轮、双指捏合缩放（按 peerOs 发送 Cmd/Ctrl + 滚轮）；
 * - 三指上/下/左/右滑按被控端系统发送调度中心 / 显示桌面 / 切换桌面空间快捷键。
 */
private suspend fun PointerInputScope.detectMultiTouchTrackpad(
    pointerState: RemotePointerState,
    peerOs: Int
) = coroutineScope {
    val touchSlop = viewConfiguration.touchSlop
    var lastTapTime = 0L
    var lastTapPos = Offset.Zero
    awaitEachGesture {
        val down = awaitFirstDown(requireUnconsumed = false)
        val startTime = System.currentTimeMillis()
        var lastSinglePos = down.position
        var singleMoved = false
        var maxPointers = 1
        var multiTouch = false
        var doubleTapDrag = false
        var multiPointerDownTime = 0L
        var multiMoved = false
        var multiMode = 0 // 0=未锁定 1=滚动 2=捏合
        var lastCentroid = Offset.Zero
        var lastSpan = 0f
        var wheelAccumX = 0f
        var wheelAccumY = 0f
        var pinchAccum = 0f
        var threeFingerStart: Offset? = null
        var threeFingerFired = false

        // 双击按住拖拽：第二次按下立即按住左键，随后移动即拖拽选中文本/窗口。
        if (startTime - lastTapTime in 0..350 &&
            (down.position - lastTapPos).getDistance() < 56f
        ) {
            doubleTapDrag = true
            lastTapTime = 0L
            launch { pointerState.buttonDown(1) }
        }

        try {
            while (true) {
                val event = awaitPointerEvent()
                val active = event.changes.filter { it.pressed }
                val pointerCount = active.size
                if (pointerCount > maxPointers) maxPointers = pointerCount

                if (active.isEmpty()) {
                    val upTime = System.currentTimeMillis()
                    if (!multiTouch) {
                        if (doubleTapDrag) {
                            launch { pointerState.buttonUp(1) }
                            doubleTapDrag = false
                        } else if (!singleMoved && upTime - startTime < 320) {
                            launch { pointerState.click(button = 1) }
                            lastTapTime = upTime
                            lastTapPos = down.position
                        }
                    } else if (maxPointers == 2) {
                        if (multiMode == 0 && !multiMoved && upTime - multiPointerDownTime < 380) {
                            // 双指轻点：右键单击。
                            launch { pointerState.click(button = 2) }
                        }
                    }
                    break
                }

                // 第二根手指加入：切换为多指手势，先释放可能按住的左键避免粘键。
                if (!multiTouch && pointerCount >= 2) {
                    multiTouch = true
                    multiPointerDownTime = System.currentTimeMillis()
                    multiMoved = false
                    multiMode = 0
                    lastCentroid = centroidOf(active)
                    lastSpan = spanOf(active)
                    if (doubleTapDrag) {
                        launch { pointerState.buttonUp(1) }
                        doubleTapDrag = false
                    }
                }

                if (multiTouch) {
                    if (pointerCount >= 3) {
                        // 三指手势：只识别滑动方向，触发一次对应系统快捷键。
                        val three = active.take(3)
                        val centroid = centroidOf(three)
                        val start = threeFingerStart ?: centroid.also { threeFingerStart = it }
                        if (!threeFingerFired) {
                            val delta = centroid - start
                            val direction = classifyThreeFingerSwipe(delta.x, delta.y, threshold = 44f)
                            if (direction != null) {
                                threeFingerFired = true
                                multiMoved = true
                                val combo = mapThreeFingerGesture(direction, peerOs)
                                launch {
                                    pointerState.pressKeyWithMods(combo.usage, combo.letter, combo.mods)
                                }
                            }
                        }
                        lastCentroid = centroid
                        lastSpan = spanOf(active)
                        active.forEach { it.consume() }
                    } else if (pointerCount == 2) {
                        val centroid = centroidOf(active)
                        val span = spanOf(active)
                        val centroidDelta = centroid - lastCentroid
                        if (maxPointers >= 3) {
                            // 三指减少为两指后重置基准，避免坐标跳变误触发滚动。
                            lastCentroid = centroid
                            lastSpan = span
                            active.forEach { it.consume() }
                        } else {
                            if (centroidDelta.getDistance() > 5f) multiMoved = true
                            if (multiMode == 0) {
                                val ratio = if (lastSpan > 0f) span / lastSpan else 1f
                                val spanDiff = abs(span - lastSpan)
                                if (lastSpan > 0f && span > 0f &&
                                    spanDiff > 10f && (ratio > 1.06f || ratio < 0.943f)
                                ) {
                                    multiMode = 2
                                } else if (centroidDelta.getDistance() > 3f) {
                                    multiMode = 1
                                }
                            }
                            when (multiMode) {
                                1 -> {
                                    // 双指滑动：手指移动方向取反为滚轮方向。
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
                                    // 双指捏合/张开：累积距离变化并映射为 修饰键 + 垂直滚轮。
                                    if (lastSpan > 0f && span > 0f) {
                                        pinchAccum += span - lastSpan
                                        val send = pinchAccum.toInt()
                                        if (abs(send) >= 3) {
                                            val action = mapPinchZoomWheel(send.toFloat(), peerOs)
                                            if (action.dx != 0 || action.dy != 0) {
                                                launch {
                                                    pointerState.wheelWithMods(
                                                        action.dx,
                                                        action.dy,
                                                        action.mods
                                                    )
                                                }
                                            }
                                            pinchAccum -= send
                                        }
                                    }
                                }
                            }
                            lastCentroid = centroid
                            lastSpan = span
                            active.forEach { it.consume() }
                        }
                    }
                } else {
                    val change = event.changes.firstOrNull { it.id == down.id }
                        ?: event.changes.firstOrNull()
                    if (change != null && change.pressed) {
                        val delta = change.position - lastSinglePos
                        if (delta != Offset.Zero) {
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
                            lastSinglePos = change.position
                            change.consume()
                        }
                    }
                }
            }
        } finally {
            // 手势被系统取消时兜底释放左键，避免远端粘键。
            if (doubleTapDrag) launch { pointerState.buttonUp(1) }
        }
    }
}
