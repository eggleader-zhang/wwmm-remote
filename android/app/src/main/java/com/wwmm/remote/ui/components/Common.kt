package com.wwmm.remote.ui.components

import androidx.compose.foundation.LocalIndication
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.interaction.collectIsPressedAsState
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.defaultMinSize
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
import androidx.compose.material.icons.filled.PhoneIphone
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.OutlinedTextFieldDefaults
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.remember
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.TextUnit
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.wwmm.remote.AppContainer
import com.wwmm.remote.core.AccessModes
import com.wwmm.remote.core.ConnectionRouteKind
import com.wwmm.remote.core.DesktopOs
import com.wwmm.remote.ui.theme.LocalWwmmColors
import com.wwmm.remote.ui.theme.WwmmElevation
import com.wwmm.remote.ui.theme.actionElevation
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

/** 设备系统图标（macOS / Windows / Android / iOS / 未知）。 */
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
        DesktopOs.name(DesktopOs.IOS) -> Icons.Filled.PhoneIphone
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

/**
 * 按钮家族统一底层：负责圆角、描边、按压反馈、加载转圈与禁用态绘制。
 * 所有公开按钮组件均通过语义色板传入具体颜色，不在此处硬编码浅/深色值。
 */
@Composable
private fun WwmmButtonSurface(
    text: String,
    onClick: () -> Unit,
    modifier: Modifier,
    containerColor: Color,
    contentColor: Color,
    borderColor: Color?,
    cornerRadius: Dp,
    enabled: Boolean,
    loading: Boolean,
    loadingText: String,
    leadingIcon: ImageVector?,
    fontSize: TextUnit,
    fontWeight: FontWeight,
    contentPadding: PaddingValues,
    withElevation: Boolean = false,
    pressedColor: Color? = null
) {
    val colors = LocalWwmmColors.current
    val interactionSource = remember { MutableInteractionSource() }
    val pressed by interactionSource.collectIsPressedAsState()
    // loading 期间保留可用视觉态但禁止重复点击，避免重复提交。
    val clickable = enabled && !loading
    val shape = RoundedCornerShape(cornerRadius)
    // 先绘制外阴影再裁切圆角与背景，避免 clip 提前裁掉 actionElevation 的外阴影。
    var boxModifier = modifier
        .defaultMinSize(minHeight = 36.dp)
        .then(
            if (withElevation && clickable) {
                Modifier.actionElevation(colors, cornerRadius)
            } else {
                Modifier
            }
        )
        .clip(shape)
        .background(
            if (pressedColor != null && pressed && clickable) pressedColor else containerColor
        )
    if (borderColor != null) {
        boxModifier = boxModifier.border(1.dp, borderColor, shape)
    }
    boxModifier = boxModifier.clickable(
        enabled = clickable,
        role = Role.Button,
        interactionSource = interactionSource,
        indication = LocalIndication.current,
        onClick = onClick
    )
    Box(
        modifier = boxModifier.padding(contentPadding),
        contentAlignment = Alignment.Center
    ) {
        Row(
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.Center
        ) {
            if (loading) {
                CircularProgressIndicator(
                    modifier = Modifier.size(15.dp),
                    strokeWidth = 2.dp,
                    color = contentColor
                )
                Spacer(Modifier.width(6.dp))
            } else if (leadingIcon != null) {
                Icon(
                    imageVector = leadingIcon,
                    contentDescription = null,
                    tint = contentColor,
                    modifier = Modifier.size(16.dp)
                )
                Spacer(Modifier.width(6.dp))
            }
            Text(
                text = if (loading) loadingText else text,
                color = contentColor,
                fontSize = fontSize,
                fontWeight = fontWeight,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis
            )
        }
    }
}

/** L1 Primary Solid：实心蓝底白字主操作按钮（圆角 9dp）。 */
@Composable
fun WwmmPrimaryButton(
    text: String,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    enabled: Boolean = true,
    loading: Boolean = false,
    loadingText: String = text,
    leadingIcon: ImageVector? = null,
    fontSize: TextUnit = 13.sp,
    contentPadding: PaddingValues = PaddingValues(horizontal = 14.dp, vertical = 10.dp)
) {
    val colors = LocalWwmmColors.current
    WwmmButtonSurface(
        text = text,
        onClick = onClick,
        modifier = modifier,
        containerColor = if (enabled) colors.buttonPrimary else colors.buttonPrimary.copy(alpha = 0.45f),
        contentColor = colors.onPrimary.copy(alpha = if (enabled) 1f else 0.78f),
        borderColor = null,
        cornerRadius = 9.dp,
        enabled = enabled,
        loading = loading,
        loadingText = loadingText,
        leadingIcon = leadingIcon,
        fontSize = fontSize,
        fontWeight = FontWeight.SemiBold,
        contentPadding = contentPadding,
        withElevation = true
    )
}

/** L2 Secondary Outlined：浅底描边次操作按钮（圆角 9dp）。 */
@Composable
fun WwmmSecondaryButton(
    text: String,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    enabled: Boolean = true,
    loading: Boolean = false,
    loadingText: String = text,
    leadingIcon: ImageVector? = null,
    fontSize: TextUnit = 13.sp,
    contentPadding: PaddingValues = PaddingValues(horizontal = 14.dp, vertical = 10.dp)
) {
    val colors = LocalWwmmColors.current
    WwmmButtonSurface(
        text = text,
        onClick = onClick,
        modifier = modifier,
        containerColor = if (enabled) colors.surface else colors.surfaceElevated,
        contentColor = if (enabled) colors.textPrimary else colors.textMuted,
        borderColor = if (enabled) colors.borderCard else colors.border,
        cornerRadius = 9.dp,
        enabled = enabled,
        loading = loading,
        loadingText = loadingText,
        leadingIcon = leadingIcon,
        fontSize = fontSize,
        fontWeight = FontWeight.Medium,
        contentPadding = contentPadding
    )
}

/** L3 Ghost：透明背景轻量按钮，按压时使用 ghostHover 语义底色反馈（圆角 8dp）。 */
@Composable
fun WwmmGhostButton(
    text: String,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    enabled: Boolean = true,
    loading: Boolean = false,
    loadingText: String = text,
    leadingIcon: ImageVector? = null,
    tint: Color? = null,
    fontSize: TextUnit = 13.sp,
    contentPadding: PaddingValues = PaddingValues(horizontal = 12.dp, vertical = 8.dp)
) {
    val colors = LocalWwmmColors.current
    val activeTint = tint ?: colors.primary
    WwmmButtonSurface(
        text = text,
        onClick = onClick,
        modifier = modifier,
        containerColor = Color.Transparent,
        contentColor = if (enabled) activeTint else colors.textMuted,
        borderColor = null,
        cornerRadius = 8.dp,
        enabled = enabled,
        loading = loading,
        loadingText = loadingText,
        leadingIcon = leadingIcon,
        fontSize = fontSize,
        fontWeight = FontWeight.Medium,
        contentPadding = contentPadding,
        pressedColor = if (enabled) colors.ghostHover else null
    )
}

/** L4 Danger Soft：浅红底描边危险按钮，用于卡片内解绑/退出登录等操作（圆角 9dp）。 */
@Composable
fun WwmmDangerSoftButton(
    text: String,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    enabled: Boolean = true,
    loading: Boolean = false,
    loadingText: String = text,
    leadingIcon: ImageVector? = null,
    fontSize: TextUnit = 13.sp,
    contentPadding: PaddingValues = PaddingValues(horizontal = 14.dp, vertical = 10.dp)
) {
    val colors = LocalWwmmColors.current
    WwmmButtonSurface(
        text = text,
        onClick = onClick,
        modifier = modifier,
        containerColor = if (enabled) colors.dangerBg else colors.surfaceElevated,
        contentColor = if (enabled) colors.dangerFg else colors.textMuted,
        borderColor = if (enabled) colors.dangerSoftBorder else colors.border,
        cornerRadius = 9.dp,
        enabled = enabled,
        loading = loading,
        loadingText = loadingText,
        leadingIcon = leadingIcon,
        fontSize = fontSize,
        fontWeight = FontWeight.Medium,
        contentPadding = contentPadding
    )
}

/** L4 Danger Solid：实心红底白字高危确认按钮，用于二次确认弹窗（圆角 9dp）。 */
@Composable
fun WwmmDangerSolidButton(
    text: String,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    enabled: Boolean = true,
    loading: Boolean = false,
    loadingText: String = text,
    leadingIcon: ImageVector? = null,
    fontSize: TextUnit = 13.sp,
    contentPadding: PaddingValues = PaddingValues(horizontal = 14.dp, vertical = 10.dp)
) {
    val colors = LocalWwmmColors.current
    WwmmButtonSurface(
        text = text,
        onClick = onClick,
        modifier = modifier,
        containerColor = if (enabled) colors.dangerSolid else colors.dangerSolid.copy(alpha = 0.45f),
        contentColor = colors.onPrimary.copy(alpha = if (enabled) 1f else 0.78f),
        borderColor = null,
        cornerRadius = 9.dp,
        enabled = enabled,
        loading = loading,
        loadingText = loadingText,
        leadingIcon = leadingIcon,
        fontSize = fontSize,
        fontWeight = FontWeight.SemiBold,
        contentPadding = contentPadding
    )
}

/**
 * L3 整行导航条目：整行可点击，左侧圆点/图标 + 标题/副标题，右侧摘要 + 可选更新红点 + 箭头。
 * [selected] 为 true 时使用 surfaceSelected 背景与 borderSelected 描边，供折叠屏左侧导航复用。
 */
@Composable
fun WwmmNavRow(
    title: String,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    subtitle: String? = null,
    trailingText: String? = null,
    selected: Boolean = false,
    leadingIcon: ImageVector? = null,
    showUpdateDot: Boolean = false
) {
    val colors = LocalWwmmColors.current
    val shape = RoundedCornerShape(10.dp)
    Row(
        modifier = modifier
            .fillMaxWidth()
            .clip(shape)
            .background(if (selected) colors.surfaceSelected else Color.Transparent)
            .border(1.dp, if (selected) colors.borderSelected else Color.Transparent, shape)
            .clickable(role = Role.Button, onClick = onClick)
            .padding(horizontal = 12.dp, vertical = 11.dp),
        verticalAlignment = Alignment.CenterVertically
    ) {
        if (leadingIcon != null) {
            Box(
                modifier = Modifier
                    .size(28.dp)
                    .clip(RoundedCornerShape(8.dp))
                    .background(if (selected) colors.surface else colors.surfaceElevated),
                contentAlignment = Alignment.Center
            ) {
                Icon(
                    imageVector = leadingIcon,
                    contentDescription = null,
                    tint = if (selected) colors.primary else colors.textSecondary,
                    modifier = Modifier.size(17.dp)
                )
            }
            Spacer(Modifier.width(10.dp))
        } else {
            Box(
                modifier = Modifier
                    .size(7.dp)
                    .clip(CircleShape)
                    .background(if (selected) colors.primary else colors.borderSelected)
            )
            Spacer(Modifier.width(10.dp))
        }
        Column(modifier = Modifier.weight(1f)) {
            Text(
                text = title,
                color = colors.textPrimary,
                fontSize = 14.sp,
                fontWeight = if (selected) FontWeight.SemiBold else FontWeight.Medium,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis
            )
            if (!subtitle.isNullOrBlank()) {
                Spacer(Modifier.height(2.dp))
                Text(
                    text = subtitle,
                    color = colors.textSecondary,
                    fontSize = 12.sp,
                    lineHeight = 16.sp,
                    maxLines = 2,
                    overflow = TextOverflow.Ellipsis
                )
            }
        }
        if (!trailingText.isNullOrBlank()) {
            Spacer(Modifier.width(8.dp))
            Text(
                text = trailingText,
                color = colors.textSecondary,
                fontSize = 12.sp,
                maxLines = 1
            )
        }
        if (showUpdateDot) {
            Spacer(Modifier.width(6.dp))
            Box(
                modifier = Modifier
                    .size(7.dp)
                    .clip(CircleShape)
                    .background(colors.dangerSolid)
            )
        }
        Spacer(Modifier.width(6.dp))
        Text(
            text = "›",
            color = colors.textMuted,
            fontSize = 18.sp,
            fontWeight = FontWeight.Medium
        )
    }
}

/** 密码输入框尾部统一内联 Ghost 按钮，显示/隐藏密码。 */
@Composable
fun WwmmPasswordToggle(
    visible: Boolean,
    onToggle: () -> Unit,
    modifier: Modifier = Modifier,
    enabled: Boolean = true
) {
    val colors = LocalWwmmColors.current
    WwmmGhostButton(
        text = if (visible) "隐藏" else "显示",
        onClick = onToggle,
        modifier = modifier,
        enabled = enabled,
        tint = colors.textSecondary,
        fontSize = 12.sp,
        contentPadding = PaddingValues(horizontal = 8.dp, vertical = 6.dp)
    )
}

/** 行内小按钮（次要操作）：兼容既有调用并复用统一 L2/L4 按钮样式。 */
@Composable
fun SmallActionButton(
    text: String,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    enabled: Boolean = true,
    danger: Boolean = false
) {
    val compactPadding = PaddingValues(horizontal = 10.dp, vertical = 6.dp)
    if (danger) {
        WwmmDangerSoftButton(
            text = text,
            onClick = onClick,
            modifier = modifier,
            enabled = enabled,
            fontSize = 12.sp,
            contentPadding = compactPadding
        )
    } else {
        WwmmSecondaryButton(
            text = text,
            onClick = onClick,
            modifier = modifier,
            enabled = enabled,
            fontSize = 12.sp,
            contentPadding = compactPadding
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
            WwmmPrimaryButton(
                text = "我知道了",
                onClick = { container.dismissSafetyAlert(current.id) }
            )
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
