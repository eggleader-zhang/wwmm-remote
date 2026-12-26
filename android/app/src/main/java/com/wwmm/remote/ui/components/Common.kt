package com.wwmm.remote.ui.components

import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Computer
import androidx.compose.material.icons.filled.DesktopWindows
import androidx.compose.material.icons.filled.LaptopMac
import androidx.compose.material.icons.filled.PhoneAndroid
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.OutlinedTextFieldDefaults
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.wwmm.remote.AppContainer
import com.wwmm.remote.core.AccessModes
import com.wwmm.remote.core.ConnectionRouteKind
import com.wwmm.remote.core.DesktopOs
import com.wwmm.remote.ui.theme.LocalWwmmColors
import com.wwmm.remote.ui.theme.WwmmElevation
import com.wwmm.remote.ui.theme.wwmmElevation

/** 通用圆角卡片容器：通过语义色板控制背景、描边与选中态。 */
@Composable
fun WwmmCard(
    modifier: Modifier = Modifier,
    selected: Boolean = false,
    onClick: (() -> Unit)? = null,
    contentPadding: Dp = 14.dp,
    content: @Composable () -> Unit
) {
    val colors = LocalWwmmColors.current
    val shape = RoundedCornerShape(12.dp)
    val fill = if (selected) colors.surfaceSelected else colors.surface
    val layer = if (selected) WwmmElevation.Active else WwmmElevation.Card
    var boxModifier = modifier
        .wwmmElevation(colors, 12.dp, layer, fill)
        .clip(shape)
        .background(fill)
        .border(1.dp, if (selected) colors.borderSelected else colors.borderCard, shape)
    if (onClick != null) boxModifier = boxModifier.clickable(onClick = onClick)
    Box(modifier = boxModifier.padding(contentPadding)) {
        content()
    }
}

/** 语义色标徽标（来源、访问模式、连接路径等）。 */
@Composable
fun WwmmBadge(
    text: String,
    background: Color,
    foreground: Color,
    modifier: Modifier = Modifier,
    leadingDotColor: Color? = null,
    monospace: Boolean = false
) {
    Row(
        modifier = modifier
            .clip(RoundedCornerShape(999.dp))
            .background(background)
            .padding(horizontal = 9.dp, vertical = 4.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(5.dp)
    ) {
        if (leadingDotColor != null) {
            Box(
                modifier = Modifier
                    .size(6.dp)
                    .clip(CircleShape)
                    .background(leadingDotColor)
            )
        }
        Text(
            text = text,
            color = foreground,
            fontSize = 11.sp,
            fontWeight = FontWeight.Medium,
            maxLines = 1,
            overflow = TextOverflow.Ellipsis,
            fontFamily = if (monospace) androidx.compose.ui.text.font.FontFamily.Monospace else null
        )
    }
}

/** 在线状态圆点（绿/灰）。 */
@Composable
fun StatusDot(online: Boolean, size: Dp = 9.dp, modifier: Modifier = Modifier) {
    val colors = LocalWwmmColors.current
    Box(
        modifier = modifier
            .size(size)
            .clip(CircleShape)
            .background(if (online) colors.onlineDot else colors.offlineDot)
    )
}

/** 设备系统图标（macOS / Windows / Android / 未知）。 */
@Composable
fun OsIcon(
    os: String?,
    modifier: Modifier = Modifier,
    size: Dp = 40.dp,
    iconSize: Dp = 22.dp
) {
    val colors = LocalWwmmColors.current
    val isAndroid = os == DesktopOs.name(DesktopOs.ANDROID)
    val vector: ImageVector = when (os) {
        DesktopOs.name(DesktopOs.MACOS) -> Icons.Filled.LaptopMac
        DesktopOs.name(DesktopOs.WINDOWS) -> Icons.Filled.DesktopWindows
        DesktopOs.name(DesktopOs.ANDROID) -> Icons.Filled.PhoneAndroid
        else -> Icons.Filled.Computer
    }
    Box(
        modifier = modifier
            .size(size)
            .clip(RoundedCornerShape(8.dp))
            .background(if (isAndroid) colors.lanBadgeBg else colors.p2pBadgeBg),
        contentAlignment = Alignment.Center
    ) {
        Icon(
            imageVector = vector,
            contentDescription = os ?: "桌面设备",
            tint = if (isAndroid) colors.lanBadgeFg else colors.primary,
            modifier = Modifier.size(iconSize)
        )
    }
}

/** 访问验证模式徽标：免密码 / 安全密码 / 动态密码。 */
@Composable
fun AccessModeBadge(mode: String, modifier: Modifier = Modifier) {
    val colors = LocalWwmmColors.current
    val (label, bg, fg) = when (mode) {
        AccessModes.FIXED_PASSWORD -> Triple("安全密码", colors.relayBadgeBg, colors.relayBadgeFg)
        AccessModes.ONE_TIME_PASSWORD -> Triple("动态密码", colors.relayBadgeBg, colors.relayBadgeFg)
        AccessModes.DIRECT -> Triple("免密码", colors.lanBadgeBg, colors.lanBadgeFg)
        else -> Triple("待确认", colors.surfaceElevated, colors.textSecondary)
    }
    WwmmBadge(text = label, background = bg, foreground = fg, modifier = modifier)
}

/** 连接路径徽标（四类颜色严格对应主题 Token，固定端口直连沿用蓝色直连主题）。 */
@Composable
fun RouteKindBadge(kind: ConnectionRouteKind, modifier: Modifier = Modifier) {
    val colors = LocalWwmmColors.current
    val (bg, fg) = when (kind) {
        ConnectionRouteKind.LAN_DIRECT -> colors.lanBadgeBg to colors.lanBadgeFg
        ConnectionRouteKind.INTERNET_DIRECT_PORT -> colors.p2pBadgeBg to colors.p2pBadgeFg
        ConnectionRouteKind.INTERNET_P2P -> colors.p2pBadgeBg to colors.p2pBadgeFg
        ConnectionRouteKind.INTERNET_RELAY -> colors.relayBadgeBg to colors.relayBadgeFg
    }
    WwmmBadge(
        text = kind.label,
        background = bg,
        foreground = fg,
        leadingDotColor = fg,
        modifier = modifier
    )
}

/** 分区标题。 */
@Composable
fun SectionTitle(text: String, modifier: Modifier = Modifier) {
    val colors = LocalWwmmColors.current
    Text(
        text = text,
        color = colors.textSecondary,
        fontSize = 12.sp,
        fontWeight = FontWeight.SemiBold,
        letterSpacing = 0.4.sp,
        modifier = modifier
    )
}

/** 自定义分段单选控件（避免依赖实验性 Chip API）。 */
@Composable
fun SegmentedOptions(
    options: List<String>,
    selectedIndex: Int,
    onSelect: (Int) -> Unit,
    modifier: Modifier = Modifier,
    enabled: Boolean = true
) {
    val colors = LocalWwmmColors.current
    Row(
        modifier = modifier
            .clip(RoundedCornerShape(10.dp))
            .background(colors.segmentTrack)
            .border(1.dp, colors.borderCard, RoundedCornerShape(10.dp))
            .padding(3.dp),
        horizontalArrangement = Arrangement.spacedBy(3.dp)
    ) {
        options.forEachIndexed { index, label ->
            val selected = index == selectedIndex
            Box(
                modifier = Modifier
                    .weight(1f)
                    .then(
                        if (selected) Modifier.wwmmElevation(colors, 8.dp, fill = colors.segmentSelected)
                        else Modifier
                    )
                    .clip(RoundedCornerShape(8.dp))
                    .background(if (selected) colors.segmentSelected else Color.Transparent)
                    .then(
                        if (selected) Modifier.border(1.dp, colors.borderSelected, RoundedCornerShape(8.dp))
                        else Modifier
                    )
                    .clickable(enabled = enabled) { onSelect(index) }
                    .padding(horizontal = if (options.size >= 5) 4.dp else 8.dp, vertical = 7.dp),
                contentAlignment = Alignment.Center
            ) {
                Text(
                    text = label,
                    color = if (selected) colors.primary else colors.controlLabel,
                    fontSize = 12.sp,
                    lineHeight = 16.sp,
                    fontWeight = if (selected) FontWeight.SemiBold else FontWeight.Normal,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis
                )
            }
        }
    }
}

/** 统一的语义色 OutlinedTextField 封装。 */
@Composable
fun WwmmTextField(
    value: String,
    onValueChange: (String) -> Unit,
    label: String,
    modifier: Modifier = Modifier,
    placeholder: String? = null,
    singleLine: Boolean = true,
    enabled: Boolean = true,
    isError: Boolean = false,
    supportingText: String? = null,
    visualTransformation: androidx.compose.ui.text.input.VisualTransformation =
        androidx.compose.ui.text.input.VisualTransformation.None,
    keyboardOptions: androidx.compose.foundation.text.KeyboardOptions =
        androidx.compose.foundation.text.KeyboardOptions.Default,
    keyboardActions: androidx.compose.foundation.text.KeyboardActions =
        androidx.compose.foundation.text.KeyboardActions.Default,
    textStyle: androidx.compose.ui.text.TextStyle = MaterialTheme.typography.bodyMedium,
    trailingIcon: (@Composable () -> Unit)? = null
) {
    val colors = LocalWwmmColors.current
    OutlinedTextField(
        value = value,
        onValueChange = onValueChange,
        modifier = modifier,
        enabled = enabled,
        label = { Text(label) },
        placeholder = placeholder?.let { { Text(it, color = colors.textMuted) } },
        singleLine = singleLine,
        isError = isError,
        supportingText = supportingText?.let { { Text(it) } },
        visualTransformation = visualTransformation,
        keyboardOptions = keyboardOptions,
        keyboardActions = keyboardActions,
        textStyle = textStyle,
        trailingIcon = trailingIcon,
        shape = RoundedCornerShape(10.dp),
        colors = OutlinedTextFieldDefaults.colors(
            focusedTextColor = colors.textPrimary,
            unfocusedTextColor = colors.textPrimary,
            disabledTextColor = colors.textMuted,
            focusedBorderColor = colors.primary,
            unfocusedBorderColor = colors.borderInput,
            disabledBorderColor = colors.border,
            errorBorderColor = colors.dangerFg,
            focusedLabelColor = colors.primary,
            unfocusedLabelColor = colors.textSecondary,
            cursorColor = colors.primary,
            focusedContainerColor = colors.surface,
            unfocusedContainerColor = colors.surface,
            disabledContainerColor = colors.surfaceElevated,
            errorContainerColor = colors.surface
        )
    )
}

/** 带标题与说明的设置行容器。 */
@Composable
fun SettingRow(
    title: String,
    modifier: Modifier = Modifier,
    subtitle: String? = null,
    trailing: (@Composable () -> Unit)? = null
) {
    val colors = LocalWwmmColors.current
    Row(
        modifier = modifier
            .fillMaxWidth()
            .padding(vertical = 6.dp),
        verticalAlignment = Alignment.CenterVertically
    ) {
        Column(modifier = Modifier.weight(1f)) {
            Text(
                text = title,
                color = colors.textPrimary,
                fontSize = 14.sp,
                fontWeight = FontWeight.Medium
            )
            if (!subtitle.isNullOrBlank()) {
                Spacer(Modifier.height(2.dp))
                Text(
                    text = subtitle,
                    color = colors.textSecondary,
                    fontSize = 12.sp,
                    lineHeight = 16.sp
                )
            }
        }
        if (trailing != null) {
            Spacer(Modifier.width(10.dp))
            trailing()
        }
    }
}

/** 行内小按钮（次要操作）。 */
@Composable
fun SmallActionButton(
    text: String,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    enabled: Boolean = true,
    danger: Boolean = false
) {
    val colors = LocalWwmmColors.current
    val bg = if (danger) colors.dangerBg else colors.surfaceElevated
    val fg = when {
        !enabled -> colors.textMuted
        danger -> colors.dangerFg
        else -> colors.textPrimary
    }
    Box(
        modifier = modifier
            .clip(RoundedCornerShape(8.dp))
            .background(bg)
            .border(1.dp, if (danger) colors.dangerFg.copy(alpha = 0.35f) else colors.borderCard, RoundedCornerShape(8.dp))
            .clickable(enabled = enabled, onClick = onClick)
            .padding(horizontal = 10.dp, vertical = 6.dp),
        contentAlignment = Alignment.Center
    ) {
        Text(
            text = text,
            color = fg,
            fontSize = 12.sp,
            fontWeight = FontWeight.Medium,
            maxLines = 1
        )
    }
}

/** 全局安全告警弹窗宿主：订阅 AppContainer.safetyAlert 并在任意页面弹出确认框。 */
@Composable
fun SafetyAlertHost(container: AppContainer) {
    val alert by container.safetyAlert.collectAsStateWithLifecycle()
    val current = alert ?: return
    AlertDialog(
        onDismissRequest = { container.dismissSafetyAlert(current.id) },
        title = { Text("安全提醒") },
        text = { Text(current.message) },
        confirmButton = {
            TextButton(onClick = { container.dismissSafetyAlert(current.id) }) {
                Text("我知道了")
            }
        }
    )
}

/** 读取应用上下文的便捷 Composable（供弹窗等场景复用）。 */
@Composable
fun rememberAppContext(): android.content.Context {
    val context = LocalContext.current
    return context.applicationContext
}

/** 横向分隔线。 */
@Composable
fun WwmmDivider(modifier: Modifier = Modifier) {
    val colors = LocalWwmmColors.current
    Box(
        modifier = modifier
            .fillMaxWidth()
            .height(1.dp)
            .background(colors.border)
    )
}

/** 通用描边容器（用于弹窗内部卡片）。 */
@Composable
fun OutlineBox(
    modifier: Modifier = Modifier,
    selected: Boolean = false,
    content: @Composable () -> Unit
) {
    val colors = LocalWwmmColors.current
    val shape = RoundedCornerShape(12.dp)
    Box(
        modifier = modifier
            .clip(shape)
            .background(if (selected) colors.surfaceSelected else colors.surfaceElevated)
            .border(1.dp, if (selected) colors.borderSelected else colors.border, shape)
            .padding(12.dp)
    ) {
        content()
    }
}
