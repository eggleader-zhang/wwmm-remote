package com.wwmm.remote.ui.remote

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.awaitEachGesture
import androidx.compose.foundation.gestures.awaitFirstDown
import androidx.compose.foundation.gestures.detectDragGestures
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Close
import androidx.compose.material.icons.filled.ContentCopy
import androidx.compose.material.icons.filled.Info
import androidx.compose.material.icons.filled.Keyboard
import androidx.compose.material.icons.filled.Lock
import androidx.compose.material.icons.filled.Monitor
import androidx.compose.material.icons.filled.Refresh
import androidx.compose.material.icons.filled.Settings
import androidx.compose.material.icons.filled.VolumeOff
import androidx.compose.material.icons.filled.VolumeUp
import androidx.compose.material.icons.filled.Warning
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.OutlinedTextFieldDefaults
import androidx.compose.material3.Switch
import androidx.compose.material3.SwitchDefaults
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.input.key.Key
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.LocalSoftwareKeyboardController
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.IntSize
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.wwmm.remote.core.ConnectionRouteKind
import com.wwmm.remote.core.FileTransferStatus
import com.wwmm.remote.core.HidKeys
import com.wwmm.remote.core.RemoteSessionController
import com.wwmm.remote.core.RemoteSessionUiState
import com.wwmm.remote.core.SessionMetrics
import com.wwmm.remote.core.SUPPORTED_BITRATE_LIMITS_MBPS
import com.wwmm.remote.core.TouchMode
import com.wwmm.remote.core.VideoCodec
import com.wwmm.remote.core.VideoQuality
import com.wwmm.remote.core.bitrateLimitLabel
import com.wwmm.remote.ui.components.SegmentedOptions
import com.wwmm.remote.ui.components.SettingRow
import com.wwmm.remote.ui.components.SmallActionButton
import com.wwmm.remote.ui.components.StatusDot
import com.wwmm.remote.ui.components.WwmmBadge
import com.wwmm.remote.ui.input.RemotePointerState
import com.wwmm.remote.ui.input.RemoteZoomState
import com.wwmm.remote.ui.input.detectRemoteViewerGestures
import com.wwmm.remote.ui.theme.LocalWwmmColors
import com.wwmm.remote.ui.theme.wwmmElevation
import kotlinx.coroutines.launch
import java.util.Locale
import kotlin.math.roundToInt

// ============================ 路径监控胶囊与详情卡片 ============================

/**
 * 左上角四类路径监控胶囊：局域网直连（绿）/ 互联网 P2P 直连与固定端口直连（蓝）/
 * 互联网加密中继（琥珀）。
 * 指标文本全部经过 [SessionMetrics.sanitized] 脱敏，绝不展示任何 IP、域名或端口。
 */
@Composable
fun RouteMonitorPill(
    stats: SessionMetrics,
    expanded: Boolean,
    onToggle: () -> Unit,
    modifier: Modifier = Modifier
) {
    val colors = LocalWwmmColors.current
    val safe = stats.sanitized()
    val (bg, fg) = when (safe.routeKind) {
        ConnectionRouteKind.LAN_DIRECT -> colors.lanBadgeBg to colors.lanBadgeFg
        ConnectionRouteKind.INTERNET_DIRECT_PORT -> colors.p2pBadgeBg to colors.p2pBadgeFg
        ConnectionRouteKind.INTERNET_P2P -> colors.p2pBadgeBg to colors.p2pBadgeFg
        ConnectionRouteKind.INTERNET_RELAY -> colors.relayBadgeBg to colors.relayBadgeFg
    }
    Column(modifier = modifier) {
        Row(
            modifier = Modifier
                .clip(RoundedCornerShape(999.dp))
                .background(bg.copy(alpha = 0.96f))
                .border(1.dp, fg.copy(alpha = 0.28f), RoundedCornerShape(999.dp))
                .clickable(onClick = onToggle)
                .padding(horizontal = 11.dp, vertical = 7.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(6.dp)
        ) {
            Box(
                modifier = Modifier
                    .size(7.dp)
                    .clip(CircleShape)
                    .background(fg)
            )
            Text(
                text = safe.routeLabel.ifBlank { safe.routeKind.label },
                color = fg,
                fontSize = 11.sp,
                fontWeight = FontWeight.SemiBold,
                maxLines = 1
            )
            Text(
                text = "·",
                color = fg.copy(alpha = 0.7f),
                fontSize = 11.sp
            )
            Text(
                text = buildString {
                    append(safe.rttMs?.let { "RTT $it ms" } ?: "RTT -- ms")
                    append(" · ")
                    append("${safe.fps} FPS")
                },
                color = fg,
                fontSize = 11.sp,
                fontFamily = FontFamily.Monospace,
                fontWeight = FontWeight.Medium,
                maxLines = 1
            )
        }
        if (expanded) {
            Spacer(Modifier.height(6.dp))
            MonitorDetailsCard(stats = safe)
        }
    }
}

/** 精简实时监控卡片：协议、加密、帧率、码率、画质与音频状态。 */
@Composable
fun MonitorDetailsCard(stats: SessionMetrics, modifier: Modifier = Modifier) {
    val colors = LocalWwmmColors.current
    val safe = stats.sanitized()
    Column(
        modifier = modifier
            .width(236.dp)
            .wwmmElevation(colors, 12.dp)
            .clip(RoundedCornerShape(12.dp))
            .background(colors.surface)
            .border(1.dp, colors.borderCard, RoundedCornerShape(12.dp))
            .padding(horizontal = 12.dp, vertical = 10.dp),
        verticalArrangement = Arrangement.spacedBy(5.dp)
    ) {
        Text(
            text = "实时连接监控",
            color = colors.controlText,
            fontSize = 12.sp,
            lineHeight = 16.sp,
            fontWeight = FontWeight.SemiBold
        )
        MonitorRow("连接路径", safe.routeLabel.ifBlank { safe.routeKind.label })
        MonitorRow("传输协议", safe.tlsVersion.ifBlank { "TLS 1.3" })
        MonitorRow("加密套件", safe.cipherSuite.ifBlank { "—" })
        MonitorRow("实时帧率", "${safe.fps} FPS")
        MonitorRow("当前编码", if (safe.videoCodec == VideoCodec.HEVC) "H.265" else "H.264")
        val bitrateText = String.format(Locale.ROOT, "%.1f Mbps", safe.videoBitrateMbps)
        val bitrateWithLimit = if (safe.bitrateLimitMbps > 0) {
            "$bitrateText (上限 ${bitrateLimitLabel(safe.bitrateLimitMbps)})"
        } else {
            bitrateText
        }
        MonitorRow("视频码率", bitrateWithLimit)
        MonitorRow("目标画质", "${safe.quality.label} · 目标 ${safe.frameRate} fps")
        MonitorRow("音频状态", if (safe.audioEnabled) "已开启" else "已关闭")
    }
}

@Composable
private fun MonitorRow(label: String, value: String) {
    val colors = LocalWwmmColors.current
    Row(verticalAlignment = Alignment.CenterVertically) {
        Text(
            text = label,
            color = colors.controlLabel,
            fontSize = 11.sp,
            lineHeight = 15.sp,
            modifier = Modifier.width(64.dp)
        )
        Text(
            text = value,
            color = colors.controlText,
            fontSize = 11.sp,
            lineHeight = 15.sp,
            fontFamily = FontFamily.Monospace,
            fontWeight = FontWeight.Medium,
            maxLines = 1,
            overflow = TextOverflow.Ellipsis,
            modifier = Modifier.weight(1f)
        )
    }
}

// ============================ 可拖动悬浮球 ============================

/**
 * 边缘可拖动半透明悬浮球：默认停靠右侧边缘，拖动后自动吸附最近左右边缘，点击展开/收起控制中心抽屉。
 */
@Composable
fun FloatingControlBall(
    containerSize: IntSize,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    rightInsetPx: Float = 0f
) {
    if (containerSize.width <= 0 || containerSize.height <= 0) return
    val colors = LocalWwmmColors.current
    val density = LocalDensity.current
    val ballPx = with(density) { 48.dp.toPx() }
    val margin = with(density) { 10.dp.toPx() }
    // rightInsetPx 用于控制中心抽屉展开时把悬浮球停在抽屉左缘外侧，保证仍可点击收起抽屉。
    val maxX = (containerSize.width - ballPx - margin - rightInsetPx).coerceAtLeast(margin)
    val maxY = (containerSize.height - ballPx - margin).coerceAtLeast(margin)
    val currentOnClick by rememberUpdatedState(onClick)

    fun clamp(pos: Offset): Offset = Offset(
        pos.x.coerceIn(margin, maxX),
        pos.y.coerceIn(margin, maxY)
    )
    fun snap(pos: Offset): Offset {
        val targetX = if (pos.x + ballPx / 2f < containerSize.width / 2f) margin else maxX
        return Offset(targetX, pos.y.coerceIn(margin, maxY))
    }

    var position by remember { mutableStateOf<Offset?>(null) }
    var wasInset by remember { mutableStateOf(false) }
    LaunchedEffect(containerSize, rightInsetPx) {
        val existing = position
        val insetActive = rightInsetPx > 0f
        position = when {
            existing == null -> Offset(
                if (insetActive) maxX else containerSize.width - ballPx - margin,
                ((containerSize.height - ballPx) / 2f).coerceIn(margin, maxY)
            ).let { clamp(it) }
            insetActive -> clamp(Offset(maxX, existing.y))
            wasInset -> snap(clamp(existing))
            else -> clamp(existing)
        }
        wasInset = insetActive
    }
    val pos = position ?: return
    Box(modifier = modifier.fillMaxSize()) {
        Box(
            modifier = Modifier
                .offset { IntOffset(pos.x.roundToInt(), pos.y.roundToInt()) }
                .size(48.dp)
                .clip(CircleShape)
                .background(colors.buttonPrimary.copy(alpha = 0.78f))
                .border(1.dp, colors.onPrimary.copy(alpha = 0.35f), CircleShape)
                .pointerInput(containerSize, rightInsetPx) {
                    detectDragGestures(
                        onDrag = { change, dragAmount ->
                            change.consume()
                            position = clamp((position ?: pos) + dragAmount)
                        },
                        onDragEnd = {
                            position = position?.let { snap(it) }
                        },
                        onDragCancel = {
                            position = position?.let { snap(it) }
                        }
                    )
                }
                .clickable { currentOnClick() },
            contentAlignment = Alignment.Center
        ) {
            Icon(
                imageVector = Icons.Filled.Settings,
                contentDescription = "展开或收起远程控制中心",
                tint = colors.onPrimary,
                modifier = Modifier.size(22.dp)
            )
        }
    }
}

// ============================ 控制中心内容（抽屉 / 掌上本内联共用） ============================

/**
 * 远程控制中心内容：触控模式、画质、帧率、多显示器、声音、剪贴板、文件传输、
 * 画面适应复位、锁定远端屏与安全断开。抽屉与掌上笔记本 Tab 3 共用同一实现。
 */
@Composable
fun RemoteControlCenterContent(
    controller: RemoteSessionController,
    pointerState: RemotePointerState,
    uiState: RemoteSessionUiState,
    fileStatus: FileTransferStatus,
    naturalScroll: Boolean,
    onNaturalScrollChange: (Boolean) -> Unit,
    onResetView: () -> Unit,
    onPushClipboard: () -> Unit,
    modifier: Modifier = Modifier,
    showDisconnect: Boolean = true,
    onDisconnect: (() -> Unit)? = null,
    onCloseHeader: (() -> Unit)? = null
) {
    val colors = LocalWwmmColors.current
    val scope = rememberCoroutineScope()
    val safeStats = uiState.stats.sanitized()
    val selectedQualityIndex = when (safeStats.quality) {
        VideoQuality.HD -> 0
        VideoQuality.FULL_HD -> 1
        VideoQuality.QHD -> 2
        VideoQuality.UHD -> 3
    }
    val selectedFpsIndex = when (safeStats.frameRate) {
        30 -> 0
        120 -> 2
        else -> 1
    }
    Column(
        modifier = modifier
            .verticalScroll(rememberScrollState())
            .padding(horizontal = 14.dp, vertical = 12.dp),
        verticalArrangement = Arrangement.spacedBy(10.dp)
    ) {
        if (onCloseHeader != null) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text(
                    text = "远程控制中心",
                    color = colors.textPrimary,
                    fontSize = 16.sp,
                    fontWeight = FontWeight.Bold,
                    modifier = Modifier.weight(1f)
                )
                IconButton(onClick = onCloseHeader) {
                    Icon(
                        imageVector = Icons.Filled.Close,
                        contentDescription = "关闭控制中心",
                        tint = colors.textSecondary
                    )
                }
            }
        }
        ControlSection("触控模式") {
            SegmentedOptions(
                options = listOf("虚拟触控板", "触屏直点"),
                selectedIndex = if (uiState.touchMode == TouchMode.DIRECT_TOUCH) 1 else 0,
                onSelect = { index ->
                    controller.setTouchMode(
                        if (index == 1) TouchMode.DIRECT_TOUCH else TouchMode.TRACKPAD
                    )
                },
                modifier = Modifier.fillMaxWidth()
            )
            SettingRow(
                title = "按照自然滚动方向",
                subtitle = "按 iPhone 方式滚动 · 全端生效",
                trailing = {
                    Switch(
                        checked = naturalScroll,
                        onCheckedChange = onNaturalScrollChange,
                        colors = overlaySwitchColors()
                    )
                }
            )
        }
        ControlSection("画质") {
            SegmentedOptions(
                options = listOf("720p", "1080p", "1440p", "4K"),
                selectedIndex = selectedQualityIndex,
                onSelect = { index ->
                    val quality = when (index) {
                        0 -> VideoQuality.HD
                        1 -> VideoQuality.FULL_HD
                        2 -> VideoQuality.QHD
                        else -> VideoQuality.UHD
                    }
                    scope.launch { controller.chooseQuality(quality) }
                },
                enabled = !uiState.viewOnly,
                modifier = Modifier.fillMaxWidth()
            )
            if (uiState.viewOnly) {
                Text(
                    text = "仅观看模式下不可调整远端画质。",
                    color = colors.textMuted,
                    fontSize = 11.sp
                )
            }
        }
        ControlSection("帧率") {
            SegmentedOptions(
                options = listOf("30 fps", "60 fps", "120 fps"),
                selectedIndex = selectedFpsIndex,
                onSelect = { index ->
                    val fps = when (index) {
                        0 -> 30
                        2 -> 120
                        else -> 60
                    }
                    scope.launch { controller.chooseFrameRate(fps) }
                },
                modifier = Modifier.fillMaxWidth()
            )
        }
        ControlSection("编码") {
            SegmentedOptions(
                options = listOf("H.264", "H.265"),
                selectedIndex = if (uiState.videoCodec == VideoCodec.HEVC) 1 else 0,
                onSelect = { index ->
                    val codec = if (index == 1) VideoCodec.HEVC else VideoCodec.H264
                    scope.launch { controller.chooseVideoCodec(codec) }
                },
                enabled = uiState.hevcSupported && !uiState.viewOnly,
                modifier = Modifier.fillMaxWidth()
            )
            when {
                !uiState.hevcSupported -> Text(
                    text = "当前设备或对端暂不支持 H.265",
                    color = colors.textMuted,
                    fontSize = 11.sp
                )
                uiState.viewOnly -> Text(
                    text = "仅观看模式下不可切换编码。",
                    color = colors.textMuted,
                    fontSize = 11.sp
                )
                else -> Text(
                    text = "优先使用硬件 H.265 解码，设备不支持时自动回退 H.264",
                    color = colors.controlLabel,
                    lineHeight = 15.sp,
                    fontSize = 11.sp
                )
            }
        }
        ControlSection("码率上限") {
            val bitrateIndex = SUPPORTED_BITRATE_LIMITS_MBPS
                .indexOf(uiState.bitrateLimitMbps)
                .takeIf { it >= 0 } ?: 0
            SegmentedOptions(
                options = SUPPORTED_BITRATE_LIMITS_MBPS.map { bitrateLimitLabel(it) },
                selectedIndex = bitrateIndex,
                onSelect = { index ->
                    val mbps = SUPPORTED_BITRATE_LIMITS_MBPS.getOrNull(index) ?: 0
                    scope.launch { controller.chooseBitrateLimitMbps(mbps) }
                },
                enabled = uiState.bitrateControlSupported,
                modifier = Modifier.fillMaxWidth()
            )
            Text(
                text = if (uiState.bitrateControlSupported) {
                    "“自动”按画质/帧率/编码动态调节；公网受限时可手动封顶"
                } else {
                    "对端版本暂不支持手动调节码率上限"
                },
                color = if (uiState.bitrateControlSupported) colors.controlLabel else colors.textMuted,
                lineHeight = 15.sp,
                fontSize = 11.sp
            )
        }
        ControlSection("远端显示器") {
            if (uiState.remoteDisplays.isEmpty()) {
                Text(
                    text = "当前设备为单显示器或尚未上报显示器列表。",
                    color = colors.textSecondary,
                    fontSize = 12.sp
                )
            } else {
                Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
                    uiState.remoteDisplays.forEach { display ->
                        val selected = display.id == safeStats.selectedDisplayId
                        Row(
                            modifier = Modifier
                                .fillMaxWidth()
                                .clip(RoundedCornerShape(9.dp))
                                .background(if (selected) colors.surfaceSelected else colors.surfaceElevated)
                                .border(
                                    1.dp,
                                    if (selected) colors.borderSelected else colors.border,
                                    RoundedCornerShape(9.dp)
                                )
                                .clickable(enabled = !selected) {
                                    scope.launch { controller.chooseDisplay(display.id) }
                                }
                                .padding(horizontal = 10.dp, vertical = 8.dp),
                            verticalAlignment = Alignment.CenterVertically
                        ) {
                            StatusDot(
                                online = selected,
                                size = 8.dp,
                                modifier = Modifier.background(
                                    if (selected) colors.primary else colors.offlineDot,
                                    CircleShape
                                )
                            )
                            Spacer(Modifier.width(8.dp))
                            Column(modifier = Modifier.weight(1f)) {
                                Text(
                                    text = display.name.ifBlank { "显示器" } +
                                        if (display.primary) " · 主显示器" else "",
                                    color = colors.textPrimary,
                                    fontSize = 12.sp,
                                    fontWeight = if (selected) FontWeight.SemiBold else FontWeight.Normal,
                                    maxLines = 1,
                                    overflow = TextOverflow.Ellipsis
                                )
                                Text(
                                    text = "${display.width} × ${display.height}",
                                    color = colors.textSecondary,
                                    fontSize = 11.sp,
                                    fontFamily = FontFamily.Monospace
                                )
                            }
                            if (selected) {
                                WwmmBadge("当前", colors.p2pBadgeBg, colors.p2pBadgeFg)
                            }
                        }
                    }
                }
            }
        }
        ControlSection("音频与剪贴板") {
            SettingRow(
                title = "远程声音",
                subtitle = "接收远端系统音频",
                trailing = {
                    Switch(
                        checked = safeStats.audioEnabled,
                        onCheckedChange = { enabled ->
                            scope.launch { controller.setAudioEnabled(enabled) }
                        },
                        colors = overlaySwitchColors()
                    )
                }
            )
            SettingRow(
                title = "剪贴板同步",
                subtitle = "文字剪贴板双向同步",
                trailing = {
                    Switch(
                        checked = uiState.clipboardSyncEnabled,
                        onCheckedChange = { enabled ->
                            scope.launch { controller.setClipboardSyncEnabled(enabled) }
                        },
                        colors = overlaySwitchColors()
                    )
                }
            )
            SmallActionButton(
                text = "推送本机剪贴板到远端",
                onClick = onPushClipboard,
                modifier = Modifier.fillMaxWidth()
            )
        }
        ControlSection("文件传输") {
            if (fileStatus.active) {
                Column(
                    modifier = Modifier
                        .fillMaxWidth()
                        .clip(RoundedCornerShape(10.dp))
                        .background(colors.surfaceElevated)
                        .border(1.dp, colors.border, RoundedCornerShape(10.dp))
                        .padding(10.dp),
                    verticalArrangement = Arrangement.spacedBy(6.dp)
                ) {
                    Row(verticalAlignment = Alignment.CenterVertically) {
                        Column(modifier = Modifier.weight(1f)) {
                            Text(
                                text = fileStatus.name.ifBlank { "文件传输" },
                                color = colors.textPrimary,
                                fontSize = 12.sp,
                                fontWeight = FontWeight.Medium,
                                maxLines = 1,
                                overflow = TextOverflow.Ellipsis
                            )
                            val total = fileStatus.totalBytes
                            val progressText = if (total > 0L) {
                                "${formatBytes(fileStatus.transferredBytes)} / ${formatBytes(total)}"
                            } else {
                                "准备中…"
                            }
                            Text(
                                text = progressText,
                                color = colors.textSecondary,
                                fontSize = 11.sp,
                                fontFamily = FontFamily.Monospace
                            )
                        }
                        SmallActionButton(
                            text = "取消",
                            danger = true,
                            onClick = { scope.launch { controller.cancelFileTransfer() } }
                        )
                    }
                    val fraction = if (fileStatus.totalBytes > 0L) {
                        (fileStatus.transferredBytes.toFloat() / fileStatus.totalBytes.toFloat())
                            .coerceIn(0f, 1f)
                    } else 0f
                    LinearProgressIndicator(
                        progress = { fraction },
                        modifier = Modifier.fillMaxWidth().height(4.dp).clip(RoundedCornerShape(999.dp)),
                        color = colors.primary,
                        trackColor = colors.border
                    )
                    if (fileStatus.notice.isNotBlank()) {
                        Text(
                            text = fileStatus.notice,
                            color = colors.textSecondary,
                            fontSize = 11.sp
                        )
                    }
                }
            } else {
                Text(
                    text = fileStatus.notice.ifBlank { "暂无进行中的文件传输。" },
                    color = colors.textSecondary,
                    fontSize = 12.sp
                )
            }
        }
        ControlSection("画面与安全") {
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.spacedBy(8.dp)
            ) {
                OutlinedButton(
                    onClick = onResetView,
                    modifier = Modifier.weight(1f),
                    shape = RoundedCornerShape(9.dp)
                ) {
                    Text("画面适应", fontSize = 12.sp)
                }
                OutlinedButton(
                    onClick = {
                        scope.launch { controller.lockRemoteScreen() }
                    },
                    enabled = !uiState.viewOnly,
                    modifier = Modifier.weight(1f),
                    shape = RoundedCornerShape(9.dp)
                ) {
                    Text("锁定远端屏", fontSize = 12.sp)
                }
            }
            if (showDisconnect && onDisconnect != null) {
                Button(
                    onClick = onDisconnect,
                    modifier = Modifier.fillMaxWidth().height(42.dp),
                    shape = RoundedCornerShape(9.dp),
                    colors = ButtonDefaults.buttonColors(
                        containerColor = colors.dangerBg,
                        contentColor = colors.dangerFg
                    )
                ) {
                    Text("安全断开会话", fontWeight = FontWeight.SemiBold)
                }
            }
        }
        Spacer(Modifier.height(6.dp))
    }
}

@Composable
private fun ControlSection(title: String, content: @Composable () -> Unit) {
    val colors = LocalWwmmColors.current
    Column(
        modifier = Modifier
            .fillMaxWidth()
            .wwmmElevation(colors, 12.dp)
            .clip(RoundedCornerShape(12.dp))
            .background(colors.surface)
            .border(1.dp, colors.borderCard, RoundedCornerShape(12.dp))
            .padding(10.dp),
        verticalArrangement = Arrangement.spacedBy(7.dp)
    ) {
        Text(
            text = title,
            color = colors.controlText,
            fontSize = 13.sp,
            lineHeight = 17.sp,
            fontWeight = FontWeight.SemiBold,
            letterSpacing = 0.3.sp
        )
        content()
    }
}

private fun formatBytes(bytes: Long): String {
    if (bytes < 1024L) return "$bytes B"
    val kb = bytes / 1024.0
    if (kb < 1024.0) return String.format(Locale.ROOT, "%.1f KB", kb)
    val mb = kb / 1024.0
    return String.format(Locale.ROOT, "%.1f MB", mb)
}

// ============================ 普通模式底部办公快捷条 ============================

/**
 * 底部可收起办公快捷组合键条：Esc、Tab、Ctrl/Alt/Shift/⌘/Win 粘滞修饰键、
 * 常用组合键、方向键与系统键盘输入框入口。
 */
@Composable
fun RemoteShortcutBar(
    pointerState: RemotePointerState,
    keyboardInputVisible: Boolean,
    onToggleKeyboardInput: () -> Unit,
    modifier: Modifier = Modifier
) {
    val colors = LocalWwmmColors.current
    val scope = rememberCoroutineScope()
    var collapsed by remember { mutableStateOf(false) }
    Column(
        modifier = modifier
            .clip(RoundedCornerShape(14.dp))
            .background(colors.surface.copy(alpha = 0.95f))
            .border(1.dp, colors.border, RoundedCornerShape(14.dp))
            .padding(horizontal = 8.dp, vertical = 6.dp)
    ) {
        Row(
            modifier = Modifier.fillMaxWidth(),
            verticalAlignment = Alignment.CenterVertically
        ) {
            if (collapsed) {
                ShortcutBarButton(
                    label = "办公快捷键",
                    leadingIcon = Icons.Filled.Keyboard,
                    onClick = { collapsed = false }
                )
                Spacer(Modifier.weight(1f))
            } else {
                Text(
                    text = "办公快捷键",
                    color = colors.textSecondary,
                    fontSize = 10.sp,
                    modifier = Modifier.padding(start = 4.dp).weight(1f)
                )
                IconButton(
                    onClick = { collapsed = true },
                    modifier = Modifier.size(26.dp)
                ) {
                    Icon(
                        imageVector = Icons.Filled.Close,
                        contentDescription = "收起办公快捷键",
                        tint = colors.textSecondary,
                        modifier = Modifier.size(14.dp)
                    )
                }
            }
        }
        if (!collapsed) {
            Spacer(Modifier.height(3.dp))
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .horizontalScroll(rememberScrollState()),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(5.dp)
            ) {
                ShortcutBarButton("Esc", onClick = {
                    scope.launch { pointerState.pressKey(HidKeys.KEY_ESC) }
                })
                ShortcutBarButton("Tab", onClick = {
                    scope.launch { pointerState.pressKey(HidKeys.KEY_TAB) }
                })
                StickyModifierButton("Ctrl", RemotePointerState.MOD_CTRL, pointerState, scope)
                StickyModifierButton("Alt", RemotePointerState.MOD_ALT, pointerState, scope)
                StickyModifierButton("Shift", RemotePointerState.MOD_SHIFT, pointerState, scope)
                StickyModifierButton("⌘/Win", RemotePointerState.MOD_META, pointerState, scope)
                ShortcutBarButton("Ctrl+C", onClick = {
                    scope.launch { pointerState.sendShortcut("Ctrl+C") }
                })
                ShortcutBarButton("Ctrl+V", onClick = {
                    scope.launch { pointerState.sendShortcut("Ctrl+V") }
                })
                ShortcutBarButton("Ctrl+Z", onClick = {
                    scope.launch { pointerState.sendShortcut("Ctrl+Z") }
                })
                ShortcutBarButton("Alt+Tab", onClick = {
                    scope.launch { pointerState.sendShortcut("Alt+Tab") }
                })
                ShortcutBarButton("←", onClick = {
                    scope.launch { pointerState.pressKey(HidKeys.KEY_LEFT) }
                })
                ShortcutBarButton("↑", onClick = {
                    scope.launch { pointerState.pressKey(HidKeys.KEY_UP) }
                })
                ShortcutBarButton("↓", onClick = {
                    scope.launch { pointerState.pressKey(HidKeys.KEY_DOWN) }
                })
                ShortcutBarButton("→", onClick = {
                    scope.launch { pointerState.pressKey(HidKeys.KEY_RIGHT) }
                })
                ShortcutBarButton(
                    label = "系统键盘",
                    leadingIcon = Icons.Filled.Keyboard,
                    active = keyboardInputVisible,
                    onClick = onToggleKeyboardInput
                )
            }
        }
    }
}

@Composable
private fun StickyModifierButton(
    label: String,
    mask: Int,
    pointerState: RemotePointerState,
    scope: kotlinx.coroutines.CoroutineScope
) {
    val active = pointerState.stickyMods and mask != 0
    ShortcutBarButton(
        label = label,
        active = active,
        onClick = { pointerState.toggleStickyModifier(mask) }
    )
}

/** 办公快捷条小按钮（支持粘滞修饰键高亮态）。 */
@Composable
fun ShortcutBarButton(
    label: String,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    active: Boolean = false,
    leadingIcon: ImageVector? = null,
    compact: Boolean = false
) {
    val colors = LocalWwmmColors.current
    Row(
        modifier = modifier
            .clip(RoundedCornerShape(8.dp))
            .background(if (active) colors.surfaceSelected else colors.surfaceElevated)
            .border(
                1.dp,
                if (active) colors.borderSelected else colors.border,
                RoundedCornerShape(8.dp)
            )
            .clickable(onClick = onClick)
            .padding(
                horizontal = if (compact) 9.dp else 10.dp,
                vertical = if (compact) 8.dp else 7.dp
            ),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(4.dp)
    ) {
        if (leadingIcon != null) {
            Icon(
                imageVector = leadingIcon,
                contentDescription = label,
                tint = if (active) colors.primary else colors.textSecondary,
                modifier = Modifier.size(14.dp)
            )
        }
        Text(
            text = label,
            color = if (active) colors.primary else colors.textPrimary,
            fontSize = if (compact) 11.sp else 12.sp,
            fontWeight = if (active) FontWeight.SemiBold else FontWeight.Medium,
            maxLines = 1
        )
    }
}

// ============================ 系统输入法文字输入面板 ============================

/**
 * 系统输入法文字输入面板：支持直接输入中文/英文并通过 sendText 发送到远端。
 */
@Composable
fun TextInputPanel(
    pointerState: RemotePointerState,
    onClose: () -> Unit,
    modifier: Modifier = Modifier
) {
    val colors = LocalWwmmColors.current
    val scope = rememberCoroutineScope()
    var text by remember { mutableStateOf("") }
    val focusRequester = remember { FocusRequester() }
    val keyboardController = LocalSoftwareKeyboardController.current
    LaunchedEffect(Unit) {
        runCatching {
            focusRequester.requestFocus()
            keyboardController?.show()
        }
    }

    fun sendText() {
        val value = text
        if (value.isEmpty()) return
        scope.launch {
            pointerState.sendText(value)
            text = ""
        }
    }

    Row(
        modifier = modifier
            .fillMaxWidth()
            .clip(RoundedCornerShape(14.dp))
            .background(colors.surface.copy(alpha = 0.98f))
            .border(1.dp, colors.borderSelected, RoundedCornerShape(14.dp))
            .padding(10.dp)
            .imePadding(),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(8.dp)
    ) {
        OutlinedTextField(
            value = text,
            onValueChange = { text = it },
            modifier = Modifier.weight(1f).focusRequester(focusRequester),
            placeholder = { Text("输入文字发送到远端（支持中文）", fontSize = 12.sp) },
            singleLine = true,
            textStyle = TextStyle(fontSize = 14.sp),
            keyboardOptions = KeyboardOptions(imeAction = ImeAction.Send),
            keyboardActions = KeyboardActions(onSend = { sendText() }),
            shape = RoundedCornerShape(10.dp),
            colors = OutlinedTextFieldDefaults.colors(
                focusedTextColor = colors.textPrimary,
                unfocusedTextColor = colors.textPrimary,
                focusedBorderColor = colors.borderSelected,
                unfocusedBorderColor = colors.border,
                cursorColor = colors.primary,
                focusedContainerColor = colors.surfaceElevated,
                unfocusedContainerColor = colors.surfaceElevated
            )
        )
        Button(
            onClick = { sendText() },
            enabled = text.isNotEmpty(),
            modifier = Modifier.height(46.dp),
            shape = RoundedCornerShape(10.dp),
            colors = ButtonDefaults.buttonColors(
                containerColor = colors.buttonPrimary,
                contentColor = colors.onPrimary
            )
        ) {
            Text("发送", fontSize = 13.sp, fontWeight = FontWeight.SemiBold)
        }
        IconButton(onClick = onClose) {
            Icon(
                imageVector = Icons.Filled.Close,
                contentDescription = "关闭文字输入",
                tint = colors.textSecondary
            )
        }
    }
}

// ============================ 折叠屏半折“掌上笔记本” ============================

/**
 * 铰链安全带紧凑快捷条（置于折痕下沿，避开折痕触摸盲区）：
 * 切屏、声音开关、监控详情切换、锁定远端屏、断开会话。
 */
@Composable
fun TabletopHingeBar(
    controller: RemoteSessionController,
    uiState: RemoteSessionUiState,
    monitorExpanded: Boolean,
    onToggleMonitor: () -> Unit,
    onDisconnect: () -> Unit,
    modifier: Modifier = Modifier
) {
    val colors = LocalWwmmColors.current
    val scope = rememberCoroutineScope()
    val stats = uiState.stats.sanitized()
    val displays = uiState.remoteDisplays
    val canCycleDisplay = displays.size > 1
    Row(
        modifier = modifier
            .fillMaxWidth()
            .height(46.dp)
            .background(colors.surface)
            .padding(horizontal = 8.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.SpaceEvenly
    ) {
        HingeBarAction(
            icon = Icons.Filled.Monitor,
            label = "切屏",
            enabled = canCycleDisplay,
            onClick = {
                if (!canCycleDisplay) return@HingeBarAction
                val currentIndex = displays.indexOfFirst { it.id == stats.selectedDisplayId }
                val next = displays[(currentIndex + 1 + displays.size) % displays.size]
                scope.launch { controller.chooseDisplay(next.id) }
            }
        )
        HingeBarAction(
            icon = if (stats.audioEnabled) Icons.Filled.VolumeUp else Icons.Filled.VolumeOff,
            label = if (stats.audioEnabled) "声音开" else "声音关",
            onClick = {
                scope.launch { controller.setAudioEnabled(!stats.audioEnabled) }
            }
        )
        HingeBarAction(
            icon = Icons.Filled.Info,
            label = "监控",
            active = monitorExpanded,
            onClick = onToggleMonitor
        )
        HingeBarAction(
            icon = Icons.Filled.Lock,
            label = "锁屏",
            enabled = !uiState.viewOnly,
            onClick = { scope.launch { controller.lockRemoteScreen() } }
        )
        HingeBarAction(
            icon = Icons.Filled.Close,
            label = "断开",
            danger = true,
            onClick = onDisconnect
        )
    }
}

@Composable
private fun HingeBarAction(
    icon: ImageVector,
    label: String,
    onClick: () -> Unit,
    enabled: Boolean = true,
    active: Boolean = false,
    danger: Boolean = false
) {
    val colors = LocalWwmmColors.current
    val tint = when {
        !enabled -> colors.textMuted
        danger -> colors.dangerFg
        active -> colors.primary
        else -> colors.textPrimary
    }
    Column(
        modifier = Modifier
            .clip(RoundedCornerShape(8.dp))
            .clickable(enabled = enabled, onClick = onClick)
            .padding(horizontal = 8.dp, vertical = 4.dp),
        horizontalAlignment = Alignment.CenterHorizontally
    ) {
        Icon(
            imageVector = icon,
            contentDescription = label,
            tint = tint,
            modifier = Modifier.size(17.dp)
        )
        Text(
            text = label,
            color = tint,
            fontSize = 9.sp,
            fontWeight = if (active) FontWeight.SemiBold else FontWeight.Normal,
            maxLines = 1
        )
    }
}

/**
 * 折叠屏半折悬停下半屏操控台：
 * 顶部高频办公快捷键；中部按底部三段 Tab 切换
 * “虚拟触控板 / 系统与桌面键盘 / 画质·多屏·传输”。
 */
@Composable
fun TabletopLowerConsole(
    controller: RemoteSessionController,
    pointerState: RemotePointerState,
    uiState: RemoteSessionUiState,
    fileStatus: FileTransferStatus,
    naturalScroll: Boolean,
    onNaturalScrollChange: (Boolean) -> Unit,
    onResetView: () -> Unit,
    onPushClipboard: () -> Unit,
    modifier: Modifier = Modifier
) {
    val colors = LocalWwmmColors.current
    val scope = rememberCoroutineScope()
    var tab by remember { mutableIntStateOf(0) }
    Column(
        modifier = modifier
            .fillMaxSize()
            .background(colors.windowBg)
            .padding(horizontal = 10.dp, vertical = 6.dp)
    ) {
        // 顶部一行高频办公快捷键
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .horizontalScroll(rememberScrollState()),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(5.dp)
        ) {
            ShortcutBarButton("Esc", compact = true, onClick = {
                scope.launch { pointerState.pressKey(HidKeys.KEY_ESC) }
            })
            ShortcutBarButton("Tab", compact = true, onClick = {
                scope.launch { pointerState.pressKey(HidKeys.KEY_TAB) }
            })
            StickyModifierButton("Ctrl", RemotePointerState.MOD_CTRL, pointerState, scope)
            StickyModifierButton("Alt", RemotePointerState.MOD_ALT, pointerState, scope)
            StickyModifierButton("Shift", RemotePointerState.MOD_SHIFT, pointerState, scope)
            ShortcutBarButton("Ctrl+C", compact = true, onClick = {
                scope.launch { pointerState.sendShortcut("Ctrl+C") }
            })
            ShortcutBarButton("Ctrl+V", compact = true, onClick = {
                scope.launch { pointerState.sendShortcut("Ctrl+V") }
            })
            StickyModifierButton("Win/⌘", RemotePointerState.MOD_META, pointerState, scope)
        }
        Spacer(Modifier.height(6.dp))

        // 中部内容区
        Box(modifier = Modifier.weight(1f).fillMaxWidth()) {
            when (tab) {
                0 -> TabletopTouchpadTab(
                    pointerState = pointerState,
                    modifier = Modifier.fillMaxSize()
                )
                1 -> TabletopKeyboardTab(
                    pointerState = pointerState,
                    modifier = Modifier.fillMaxSize()
                )
                else -> RemoteControlCenterContent(
                    controller = controller,
                    pointerState = pointerState,
                    uiState = uiState,
                    fileStatus = fileStatus,
                    naturalScroll = naturalScroll,
                    onNaturalScrollChange = onNaturalScrollChange,
                    onResetView = onResetView,
                    onPushClipboard = onPushClipboard,
                    showDisconnect = false,
                    modifier = Modifier.fillMaxSize()
                )
            }
        }
        Spacer(Modifier.height(6.dp))
        // 底部三段 Tab
        SegmentedOptions(
            options = listOf("虚拟触控板", "系统与桌面键盘", "画质·多屏·传输"),
            selectedIndex = tab,
            onSelect = { tab = it },
            modifier = Modifier.fillMaxWidth()
        )
    }
}

/** 掌上笔记本 · 虚拟触控板 Tab：超大触控区 + 独立左/右键按压按钮。 */
@Composable
private fun TabletopTouchpadTab(
    pointerState: RemotePointerState,
    modifier: Modifier = Modifier
) {
    val colors = LocalWwmmColors.current
    val scope = rememberCoroutineScope()
    Column(modifier = modifier) {
        Box(
            modifier = Modifier
                .weight(1f)
                .fillMaxWidth()
                .clip(RoundedCornerShape(14.dp))
                .background(colors.surface)
                .border(1.dp, colors.borderSelected, RoundedCornerShape(14.dp))
                .pointerInput(pointerState) {
                    detectRemoteViewerGestures(
                        touchMode = TouchMode.TRACKPAD,
                        pointerState = pointerState,
                        viewportState = null,
                        zoomState = null,
                        allowPinch = false
                    )
                },
            contentAlignment = Alignment.Center
        ) {
            Column(horizontalAlignment = Alignment.CenterHorizontally) {
                Text(
                    text = "虚拟触控板",
                    color = colors.textSecondary,
                    fontSize = 13.sp,
                    fontWeight = FontWeight.Medium
                )
                Spacer(Modifier.height(4.dp))
                Text(
                    text = "单指移动光标 · 轻点左键 · 双指轻点右键 · 双指滑动滚轮",
                    color = colors.textMuted,
                    fontSize = 11.sp,
                    textAlign = TextAlign.Center
                )
            }
        }
        Spacer(Modifier.height(8.dp))
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.spacedBy(10.dp)
        ) {
            PhysicalMouseButton(
                label = "左键",
                button = 1,
                pointerState = pointerState,
                modifier = Modifier.weight(1f)
            )
            PhysicalMouseButton(
                label = "右键",
                button = 2,
                pointerState = pointerState,
                modifier = Modifier.weight(1f)
            )
        }
    }
}

/** 实体感鼠标按键：按住期间发送 buttonDown 并允许触控板移动拖拽，抬起发送 buttonUp。 */
@Composable
private fun PhysicalMouseButton(
    label: String,
    button: Int,
    pointerState: RemotePointerState,
    modifier: Modifier = Modifier
) {
    val colors = LocalWwmmColors.current
    val scope = rememberCoroutineScope()
    var pressed by remember { mutableStateOf(false) }
    Box(
        modifier = modifier
            .height(58.dp)
            .clip(RoundedCornerShape(12.dp))
            .background(if (pressed) colors.surfaceSelected else colors.surface)
            .border(
                if (pressed) 1.5.dp else 1.dp,
                if (pressed) colors.borderSelected else colors.border,
                RoundedCornerShape(12.dp)
            )
            .pointerInput(button) {
                awaitEachGesture {
                    awaitFirstDown(requireUnconsumed = false)
                    pressed = true
                    scope.launch { pointerState.buttonDown(button) }
                    try {
                        while (true) {
                            val event = awaitPointerEvent()
                            if (event.changes.none { it.pressed }) break
                        }
                    } finally {
                        pressed = false
                        scope.launch { pointerState.buttonUp(button) }
                    }
                }
            },
        contentAlignment = Alignment.Center
    ) {
        Text(
            text = label,
            color = if (pressed) colors.primary else colors.textPrimary,
            fontSize = 15.sp,
            fontWeight = FontWeight.SemiBold
        )
    }
}

/** 掌上笔记本 · 系统与桌面键盘 Tab：文字输入框 + 方向/编辑/F1~F12 按键面板。 */
@Composable
private fun TabletopKeyboardTab(
    pointerState: RemotePointerState,
    modifier: Modifier = Modifier
) {
    val colors = LocalWwmmColors.current
    val scope = rememberCoroutineScope()
    var text by remember { mutableStateOf("") }
    val focusRequester = remember { FocusRequester() }
    val keyboardController = LocalSoftwareKeyboardController.current

    fun sendText() {
        val value = text
        if (value.isEmpty()) return
        scope.launch {
            pointerState.sendText(value)
            text = ""
        }
    }

    Column(
        modifier = modifier
            .verticalScroll(rememberScrollState())
            .padding(bottom = 6.dp),
        verticalArrangement = Arrangement.spacedBy(8.dp)
    ) {
        Row(
            modifier = Modifier.fillMaxWidth(),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(8.dp)
        ) {
            OutlinedTextField(
                value = text,
                onValueChange = { text = it },
                modifier = Modifier.weight(1f).focusRequester(focusRequester),
                placeholder = { Text("输入文字发送到远端（支持中文）", fontSize = 12.sp) },
                singleLine = true,
                textStyle = TextStyle(fontSize = 14.sp),
                keyboardOptions = KeyboardOptions(imeAction = ImeAction.Send),
                keyboardActions = KeyboardActions(onSend = { sendText() }),
                shape = RoundedCornerShape(10.dp),
                colors = OutlinedTextFieldDefaults.colors(
                    focusedTextColor = colors.textPrimary,
                    unfocusedTextColor = colors.textPrimary,
                    focusedBorderColor = colors.borderSelected,
                    unfocusedBorderColor = colors.border,
                    cursorColor = colors.primary,
                    focusedContainerColor = colors.surface,
                    unfocusedContainerColor = colors.surface
                )
            )
            Button(
                onClick = { sendText() },
                enabled = text.isNotEmpty(),
                modifier = Modifier.height(46.dp),
                shape = RoundedCornerShape(10.dp),
                colors = ButtonDefaults.buttonColors(
                    containerColor = colors.buttonPrimary,
                    contentColor = colors.onPrimary
                )
            ) {
                Text("发送", fontSize = 13.sp, fontWeight = FontWeight.SemiBold)
            }
        }

        // 方向键与编辑键
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.spacedBy(6.dp)
        ) {
            ConsoleKey("←", Modifier.weight(1f)) {
                scope.launch { pointerState.pressKey(HidKeys.KEY_LEFT) }
            }
            ConsoleKey("↑", Modifier.weight(1f)) {
                scope.launch { pointerState.pressKey(HidKeys.KEY_UP) }
            }
            ConsoleKey("↓", Modifier.weight(1f)) {
                scope.launch { pointerState.pressKey(HidKeys.KEY_DOWN) }
            }
            ConsoleKey("→", Modifier.weight(1f)) {
                scope.launch { pointerState.pressKey(HidKeys.KEY_RIGHT) }
            }
        }
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.spacedBy(6.dp)
        ) {
            ConsoleKey("Enter", Modifier.weight(1f)) {
                scope.launch { pointerState.pressKey(HidKeys.KEY_ENTER) }
            }
            ConsoleKey("Backspace", Modifier.weight(1f)) {
                scope.launch { pointerState.pressKey(HidKeys.KEY_BACKSPACE) }
            }
            ConsoleKey("Delete", Modifier.weight(1f)) {
                scope.launch { pointerState.pressKey(HidKeys.KEY_DELETE) }
            }
        }
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.spacedBy(6.dp)
        ) {
            ConsoleKey("Home", Modifier.weight(1f)) {
                scope.launch { pointerState.pressKey(HidKeys.KEY_HOME) }
            }
            ConsoleKey("End", Modifier.weight(1f)) {
                scope.launch { pointerState.pressKey(HidKeys.KEY_END) }
            }
            ConsoleKey("PageUp", Modifier.weight(1f)) {
                scope.launch { pointerState.pressKey(HidKeys.KEY_PAGE_UP) }
            }
            ConsoleKey("PageDown", Modifier.weight(1f)) {
                scope.launch { pointerState.pressKey(HidKeys.KEY_PAGE_DOWN) }
            }
        }

        // F1~F12 快捷按键面板（每行 6 个）
        (0 until 12).chunked(6).forEach { row ->
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.spacedBy(6.dp)
            ) {
                row.forEach { index ->
                    ConsoleKey("F${index + 1}", Modifier.weight(1f)) {
                        scope.launch {
                            pointerState.pressKey(HidKeys.KEY_F1 + index)
                        }
                    }
                }
            }
        }
    }
}

@Composable
private fun ConsoleKey(
    label: String,
    modifier: Modifier = Modifier,
    onClick: () -> Unit
) {
    val colors = LocalWwmmColors.current
    Box(
        modifier = modifier
            .height(40.dp)
            .clip(RoundedCornerShape(9.dp))
            .background(colors.surface)
            .border(1.dp, colors.border, RoundedCornerShape(9.dp))
            .clickable(onClick = onClick),
        contentAlignment = Alignment.Center
    ) {
        Text(
            text = label,
            color = colors.textPrimary,
            fontSize = 12.sp,
            fontWeight = FontWeight.Medium,
            maxLines = 1,
            overflow = TextOverflow.Ellipsis
        )
    }
}

// ============================ 连接中 / 等待确认 / 中断状态页 ============================

/** 连接与自动选路加载态 / 等待被控端确认态。 */
@Composable
fun RemoteConnectingOverlay(
    deviceName: String,
    waitingApproval: Boolean,
    onCancel: () -> Unit,
    modifier: Modifier = Modifier
) {
    val colors = LocalWwmmColors.current
    Box(
        modifier = modifier
            .fillMaxSize()
            .background(colors.windowBg),
        contentAlignment = Alignment.Center
    ) {
        Column(
            horizontalAlignment = Alignment.CenterHorizontally,
            modifier = Modifier.padding(horizontal = 32.dp)
        ) {
            CircularProgressIndicator(color = colors.primary, strokeWidth = 3.dp)
            Spacer(Modifier.height(18.dp))
            Text(
                text = if (waitingApproval) "等待被控端确认…" else "正在连接远程桌面…",
                color = colors.textPrimary,
                fontSize = 18.sp,
                fontWeight = FontWeight.Bold
            )
            if (deviceName.isNotBlank()) {
                Spacer(Modifier.height(6.dp))
                Text(
                    text = deviceName,
                    color = colors.textSecondary,
                    fontSize = 13.sp,
                    textAlign = TextAlign.Center
                )
            }
            Spacer(Modifier.height(12.dp))
            if (waitingApproval) {
                Text(
                    text = "请在被控电脑上确认本次远程连接。",
                    color = colors.textSecondary,
                    fontSize = 12.sp,
                    textAlign = TextAlign.Center
                )
            } else {
                Row(
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(6.dp)
                ) {
                    WwmmBadge("优先局域网", colors.lanBadgeBg, colors.lanBadgeFg)
                    Text("不通自动切互联网", color = colors.textMuted, fontSize = 11.sp)
                }
                Spacer(Modifier.height(8.dp))
                Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    WwmmBadge("P2P 直连", colors.p2pBadgeBg, colors.p2pBadgeFg)
                    WwmmBadge("加密中继", colors.relayBadgeBg, colors.relayBadgeFg)
                }
            }
            Spacer(Modifier.height(22.dp))
            OutlinedButton(
                onClick = onCancel,
                shape = RoundedCornerShape(10.dp)
            ) {
                Text("取消并返回", color = colors.textPrimary)
            }
        }
    }
}

/** 会话中断页：展示原因并提供重试连接与返回设备列表。 */
@Composable
fun RemoteInterruptedView(
    reason: String,
    canRetry: Boolean,
    onRetry: () -> Unit,
    onBack: () -> Unit,
    modifier: Modifier = Modifier
) {
    val colors = LocalWwmmColors.current
    Box(
        modifier = modifier
            .fillMaxSize()
            .background(colors.windowBg),
        contentAlignment = Alignment.Center
    ) {
        Column(
            horizontalAlignment = Alignment.CenterHorizontally,
            modifier = Modifier
                .padding(horizontal = 28.dp)
                .clip(RoundedCornerShape(16.dp))
                .background(colors.surface)
                .border(1.dp, colors.border, RoundedCornerShape(16.dp))
                .padding(24.dp)
        ) {
            Icon(
                imageVector = Icons.Filled.Warning,
                contentDescription = "连接已中断",
                tint = colors.dangerFg,
                modifier = Modifier.size(38.dp)
            )
            Spacer(Modifier.height(12.dp))
            Text(
                text = "远程会话已中断",
                color = colors.textPrimary,
                fontSize = 18.sp,
                fontWeight = FontWeight.Bold
            )
            Spacer(Modifier.height(8.dp))
            Text(
                text = reason.ifBlank { "桌面连接已断开。" },
                color = colors.textSecondary,
                fontSize = 13.sp,
                textAlign = TextAlign.Center,
                lineHeight = 19.sp
            )
            Spacer(Modifier.height(20.dp))
            if (canRetry) {
                Button(
                    onClick = onRetry,
                    modifier = Modifier.fillMaxWidth().height(44.dp),
                    shape = RoundedCornerShape(10.dp),
                    colors = ButtonDefaults.buttonColors(
                        containerColor = colors.buttonPrimary,
                        contentColor = colors.onPrimary
                    )
                ) {
                    Icon(
                        imageVector = Icons.Filled.Refresh,
                        contentDescription = null,
                        modifier = Modifier.size(16.dp)
                    )
                    Spacer(Modifier.width(6.dp))
                    Text("重试连接", fontWeight = FontWeight.SemiBold)
                }
                Spacer(Modifier.height(8.dp))
            }
            OutlinedButton(
                onClick = onBack,
                modifier = Modifier.fillMaxWidth().height(44.dp),
                shape = RoundedCornerShape(10.dp)
            ) {
                Text("返回设备列表", color = colors.textPrimary)
            }
        }
    }
}

@Composable
private fun overlaySwitchColors() = SwitchDefaults.colors(
    checkedThumbColor = LocalWwmmColors.current.switchThumb,
    checkedTrackColor = LocalWwmmColors.current.buttonPrimary,
    uncheckedThumbColor = LocalWwmmColors.current.textSecondary,
    uncheckedTrackColor = LocalWwmmColors.current.border,
    uncheckedBorderColor = LocalWwmmColors.current.border
)
