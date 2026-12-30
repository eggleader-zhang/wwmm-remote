package com.wwmm.remote.ui.screens

import androidx.activity.compose.BackHandler
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.RadioButton
import androidx.compose.material3.RadioButtonDefaults
import androidx.compose.material3.Switch
import androidx.compose.material3.SwitchDefaults
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.PasswordVisualTransformation
import androidx.compose.ui.text.input.VisualTransformation
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.wwmm.remote.AppContainer
import com.wwmm.remote.BuildConfig
import com.wwmm.remote.core.AccountDevice
import com.wwmm.remote.core.AccountPhase
import com.wwmm.remote.core.ApiResult
import com.wwmm.remote.core.DesktopOs
import com.wwmm.remote.core.PointerSpeed
import com.wwmm.remote.core.ReleaseInfo
import com.wwmm.remote.core.SUPPORTED_BITRATE_LIMITS_MBPS
import com.wwmm.remote.core.TouchMode
import com.wwmm.remote.core.UpdateState
import com.wwmm.remote.core.VideoCodec
import com.wwmm.remote.core.VideoQuality
import com.wwmm.remote.core.bitrateLimitLabel
import com.wwmm.remote.core.isValidDeviceName
import com.wwmm.remote.ui.components.AccessModeBadge
import com.wwmm.remote.ui.components.OutlineBox
import com.wwmm.remote.ui.components.OsIcon
import com.wwmm.remote.ui.components.PointerSpeedSlider
import com.wwmm.remote.ui.components.SectionTitle
import com.wwmm.remote.ui.components.SegmentedOptions
import com.wwmm.remote.ui.components.SettingRow
import com.wwmm.remote.ui.components.StatusDot
import com.wwmm.remote.ui.components.WwmmBadge
import com.wwmm.remote.ui.components.WwmmCard
import com.wwmm.remote.ui.components.WwmmDangerSoftButton
import com.wwmm.remote.ui.components.WwmmDangerSolidButton
import com.wwmm.remote.ui.components.WwmmDivider
import com.wwmm.remote.ui.components.WwmmGhostButton
import com.wwmm.remote.ui.components.WwmmNavRow
import com.wwmm.remote.ui.components.WwmmPasswordToggle
import com.wwmm.remote.ui.components.WwmmPrimaryButton
import com.wwmm.remote.ui.components.WwmmSecondaryButton
import com.wwmm.remote.ui.components.WwmmTextField
import com.wwmm.remote.ui.dialogs.LanPairingDialog
import com.wwmm.remote.ui.theme.LocalWwmmColors
import kotlinx.coroutines.launch

/** 账号与设置页的四个功能分组，供直板机总览、二级详情与折叠屏双栏导航共用。 */
enum class SettingsSection(
    val title: String,
    val subtitle: String
) {
    ACCOUNT_DEVICES(
        title = "账号与远程设备",
        subtitle = "同账号设备管理、P2P / 中继策略"
    ),
    LAN_PAIRING(
        title = "局域网与配对",
        subtitle = "局域网自动发现、按地址配对与信任设备"
    ),
    REMOTE_PREFS(
        title = "远控默认偏好",
        subtitle = "触控模式、指针速度、画面、声音与剪贴板"
    ),
    ABOUT_UPDATE(
        title = "关于与检查更新",
        subtitle = "端到端加密远程桌面客户端"
    )
}

/** 将画质枚举映射为导航摘要使用的清晰度文案。 */
private fun VideoQuality.summaryLabel(): String = when (this) {
    VideoQuality.HD -> "720p"
    VideoQuality.FULL_HD -> "1080p"
    VideoQuality.QHD -> "1440p"
    VideoQuality.UHD -> "4K"
}

/**
 * 账号与设置页（直板机模式）：
 * - 一级总览：账号摘要卡片 + “功能与偏好设置”四条整行导航；
 * - 二级详情：顶部返回栏 + 分组详情，支持系统返回键回到总览。
 * 折叠屏展开态在 HomeScreen 中直接复用 [SettingsSectionNavList] 与 [SettingsSectionDetail]。
 */
@Composable
fun AccountSettingsScreen(
    container: AppContainer,
    modifier: Modifier = Modifier,
    onOpenAuth: () -> Unit,
    updateState: UpdateState = UpdateState.Idle,
    onOpenUpdateDialog: () -> Unit = {}
) {
    val colors = LocalWwmmColors.current
    // 二级详情分组以名称持久化，旋转或进程重建后仍停留在同一分组。
    var detailName by rememberSaveable { mutableStateOf<String?>(null) }
    val detailSection = detailName?.let { name ->
        SettingsSection.values().firstOrNull { it.name == name }
    }
    // 二级详情挂载系统返回键拦截，退回一级总览。
    BackHandler(enabled = detailSection != null) { detailName = null }

    if (detailSection == null) {
        SettingsOverviewContent(
            container = container,
            updateState = updateState,
            onOpenAuth = onOpenAuth,
            onSelectSection = { detailName = it.name },
            modifier = modifier
        )
    } else {
        val activeSection = detailSection
        Column(
            modifier = modifier
                .fillMaxWidth()
                .background(colors.windowBg)
        ) {
            // 二级详情顶部返回栏：左置统一 Ghost 返回按钮，右侧展示分组标题与说明。
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(start = 8.dp, end = 14.dp, top = 8.dp, bottom = 8.dp),
                verticalAlignment = Alignment.CenterVertically
            ) {
                WwmmGhostButton(
                    text = "‹ 返回",
                    onClick = { detailName = null }
                )
                Spacer(Modifier.width(4.dp))
                Column(modifier = Modifier.weight(1f)) {
                    Text(
                        text = activeSection.title,
                        color = colors.textPrimary,
                        fontSize = 16.sp,
                        fontWeight = FontWeight.Bold,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis
                    )
                    Text(
                        text = activeSection.subtitle,
                        color = colors.textSecondary,
                        fontSize = 11.sp,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis
                    )
                }
            }
            WwmmDivider()
            SettingsSectionDetail(
                container = container,
                section = activeSection,
                updateState = updateState,
                onOpenAuth = onOpenAuth,
                onOpenUpdateDialog = onOpenUpdateDialog,
                modifier = Modifier
                    .weight(1f)
                    .fillMaxWidth()
            )
        }
    }
}

/** 直板机一级总览：账号摘要卡片 + 四个设置分组导航卡片。 */
@Composable
private fun SettingsOverviewContent(
    container: AppContainer,
    updateState: UpdateState,
    onOpenAuth: () -> Unit,
    onSelectSection: (SettingsSection) -> Unit,
    modifier: Modifier = Modifier
) {
    Column(
        modifier = modifier
            .fillMaxWidth()
            .verticalScroll(rememberScrollState())
            .padding(horizontal = 14.dp, vertical = 12.dp)
    ) {
        SectionTitle("账号状态")
        Spacer(Modifier.height(8.dp))
        AccountSummaryCard(
            container = container,
            onOpenAuth = onOpenAuth
        )
        Spacer(Modifier.height(16.dp))
        SectionTitle("功能与偏好设置")
        Spacer(Modifier.height(8.dp))
        WwmmCard(modifier = Modifier.fillMaxWidth(), contentPadding = 10.dp) {
            SettingsSectionNavList(
                container = container,
                updateState = updateState,
                selectedSection = null,
                onSelect = onSelectSection
            )
        }
        Spacer(Modifier.height(20.dp))
    }
}

/** 账号摘要卡片：已登录显示头像/昵称/邮箱/在线徽标与刷新/退出，未登录显示登录引导。 */
@Composable
private fun AccountSummaryCard(
    container: AppContainer,
    onOpenAuth: () -> Unit,
    modifier: Modifier = Modifier
) {
    val colors = LocalWwmmColors.current
    val scope = rememberCoroutineScope()
    val identity by container.identityStore.state.collectAsStateWithLifecycle()
    val accountState by container.networkBridge.accountState.collectAsStateWithLifecycle()
    val account = identity.account
    val hasAccount = identity.hasAccount
    var feedback by remember { mutableStateOf<String?>(null) }
    var feedbackError by remember { mutableStateOf(false) }
    var refreshBusy by remember { mutableStateOf(false) }
    var logoutBusy by remember { mutableStateOf(false) }

    WwmmCard(modifier = modifier.fillMaxWidth()) {
        Column(modifier = Modifier.fillMaxWidth()) {
            if (hasAccount && account != null) {
                Row(verticalAlignment = Alignment.CenterVertically) {
                    Box(
                        modifier = Modifier
                            .size(42.dp)
                            .clip(CircleShape)
                            .background(colors.surfaceSelected),
                        contentAlignment = Alignment.Center
                    ) {
                        Text(
                            text = initialOf(account.nickname, account.email),
                            color = colors.primary,
                            fontWeight = FontWeight.Bold,
                            fontSize = 17.sp
                        )
                    }
                    Spacer(Modifier.width(10.dp))
                    Column(modifier = Modifier.weight(1f)) {
                        Text(
                            text = account.nickname.ifBlank { "WWMM 用户" },
                            color = colors.textPrimary,
                            fontSize = 15.sp,
                            fontWeight = FontWeight.SemiBold,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis
                        )
                        Text(
                            text = account.email,
                            color = colors.textSecondary,
                            fontSize = 12.sp,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis
                        )
                    }
                    AccountStateBadge(accountState.phase)
                }
                if (accountState.message.isNotBlank() &&
                    (accountState.phase == AccountPhase.OFFLINE || accountState.phase == AccountPhase.ERROR)
                ) {
                    Spacer(Modifier.height(6.dp))
                    Text(
                        text = accountState.message,
                        color = colors.relayBadgeFg,
                        fontSize = 11.sp
                    )
                }
                Spacer(Modifier.height(10.dp))
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.spacedBy(8.dp)
                ) {
                    WwmmSecondaryButton(
                        text = "刷新设备",
                        onClick = {
                            if (refreshBusy) return@WwmmSecondaryButton
                            refreshBusy = true
                            feedback = null
                            scope.launch {
                                val result = container.networkBridge.fetchDevices()
                                refreshBusy = false
                                when (result) {
                                    is ApiResult.Success -> {
                                        feedback = "设备列表已刷新。"
                                        feedbackError = false
                                    }
                                    is ApiResult.Failure -> {
                                        feedback = result.message.ifBlank { "刷新设备失败。" }
                                        feedbackError = true
                                    }
                                }
                            }
                        },
                        loading = refreshBusy,
                        loadingText = "刷新中…",
                        modifier = Modifier.weight(1f).height(40.dp),
                        fontSize = 12.sp
                    )
                    WwmmDangerSoftButton(
                        text = "退出登录",
                        onClick = {
                            if (logoutBusy) return@WwmmDangerSoftButton
                            logoutBusy = true
                            scope.launch {
                                runCatching { container.networkBridge.logout() }
                                logoutBusy = false
                                feedback = "账号已退出登录。"
                                feedbackError = false
                            }
                        },
                        loading = logoutBusy,
                        loadingText = "退出中…",
                        modifier = Modifier.weight(1f).height(40.dp),
                        fontSize = 12.sp
                    )
                }
            } else {
                Column(modifier = Modifier.fillMaxWidth()) {
                    Text(
                        text = "尚未登录账号",
                        color = colors.textPrimary,
                        fontSize = 15.sp,
                        fontWeight = FontWeight.SemiBold
                    )
                    Spacer(Modifier.height(2.dp))
                    Text(
                        text = "登录后可同步同账号远程设备，局域网直连仍可正常使用。",
                        color = colors.textSecondary,
                        fontSize = 12.sp,
                        lineHeight = 16.sp
                    )
                }
                Spacer(Modifier.height(10.dp))
                WwmmPrimaryButton(
                    text = "登录或注册账号",
                    onClick = onOpenAuth,
                    modifier = Modifier.fillMaxWidth().height(40.dp),
                    fontSize = 13.sp
                )
            }
            val message = feedback
            if (message != null) {
                Spacer(Modifier.height(8.dp))
                Text(
                    text = message,
                    color = if (feedbackError) colors.dangerFg else colors.lanBadgeFg,
                    fontSize = 12.sp
                )
            }
        }
    }
}

/**
 * 四个设置分组的整行导航列表（复用组件）：
 * - 左侧显示分组标题、副标题与实时摘要值；
 * - [selectedSection] 不为空时展示折叠屏双栏选中的高亮描边态。
 */
@Composable
fun SettingsSectionNavList(
    container: AppContainer,
    updateState: UpdateState = UpdateState.Idle,
    selectedSection: SettingsSection? = null,
    onSelect: (SettingsSection) -> Unit,
    modifier: Modifier = Modifier
) {
    val identity by container.identityStore.state.collectAsStateWithLifecycle()
    val accountDevices by container.networkBridge.accountDevices.collectAsStateWithLifecycle()
    val prefs = identity.preferences
    val hasNewVersion = updateState.availableReleaseInfo() != null

    Column(
        modifier = modifier.fillMaxWidth(),
        verticalArrangement = Arrangement.spacedBy(2.dp)
    ) {
        SettingsSection.values().forEach { section ->
            val trailingText = when (section) {
                SettingsSection.ACCOUNT_DEVICES -> "${accountDevices.size} 台"
                SettingsSection.LAN_PAIRING -> if (prefs.lanDiscoveryEnabled) "已开启" else "已关闭"
                SettingsSection.REMOTE_PREFS -> prefs.preferredQuality.summaryLabel()
                SettingsSection.ABOUT_UPDATE -> "v${BuildConfig.VERSION_NAME}"
            }
            WwmmNavRow(
                title = section.title,
                subtitle = section.subtitle,
                trailingText = trailingText,
                selected = selectedSection == section,
                showUpdateDot = section == SettingsSection.ABOUT_UPDATE && hasNewVersion,
                onClick = { onSelect(section) }
            )
        }
    }
}

/**
 * 单个设置分组的完整详情内容（复用组件）：
 * 直板机二级详情与折叠屏右侧详情面板共同复用，避免两套界面逻辑分叉。
 */
@Composable
fun SettingsSectionDetail(
    container: AppContainer,
    section: SettingsSection,
    updateState: UpdateState = UpdateState.Idle,
    onOpenAuth: () -> Unit = {},
    onOpenUpdateDialog: () -> Unit = {},
    modifier: Modifier = Modifier,
    twoPane: Boolean = false,
    showAccountSummary: Boolean = false
) {
    val colors = LocalWwmmColors.current
    val scope = rememberCoroutineScope()
    val identity by container.identityStore.state.collectAsStateWithLifecycle()
    val accountDevices by container.networkBridge.accountDevices.collectAsStateWithLifecycle()
    val lanDevices by container.lanDiscovery.devices.collectAsStateWithLifecycle()
    val prefs = identity.preferences
    val account = identity.account
    val hasAccount = identity.hasAccount
    val hasNewVersion = updateState.availableReleaseInfo() != null

    // 分组切换时重置操作反馈与弹窗目标，避免跨分组残留状态。
    var feedback by remember(section) { mutableStateOf<String?>(null) }
    var feedbackError by remember(section) { mutableStateOf(false) }
    var renameTarget by remember(section) { mutableStateOf<AccountDevice?>(null) }
    var renameText by remember(section) { mutableStateOf("") }
    var renameBusy by remember(section) { mutableStateOf(false) }
    var unbindTarget by remember(section) { mutableStateOf<AccountDevice?>(null) }
    var removePeerHex by remember(section) { mutableStateOf<String?>(null) }
    var showAddressPairing by remember(section) { mutableStateOf(false) }
    var showDeleteAccount by remember(section) { mutableStateOf(false) }
    var deletePassword by remember(section) { mutableStateOf("") }
    var deletePasswordVisible by remember(section) { mutableStateOf(false) }
    var deleteError by remember(section) { mutableStateOf<String?>(null) }
    var deleteBusy by remember(section) { mutableStateOf(false) }

    Column(
        modifier = modifier
            .fillMaxWidth()
            .verticalScroll(rememberScrollState())
            .padding(horizontal = 14.dp, vertical = 12.dp)
    ) {
        // 统一操作反馈条：错误使用危险前景色，成功使用局域网成功绿。
        val message = feedback
        if (!message.isNullOrBlank()) {
            OutlineBox(
                modifier = Modifier.fillMaxWidth(),
                selected = !feedbackError
            ) {
                Text(
                    text = message,
                    color = if (feedbackError) colors.dangerFg else colors.lanBadgeFg,
                    fontSize = 12.sp,
                    lineHeight = 17.sp
                )
            }
            Spacer(Modifier.height(10.dp))
        }

        when (section) {
            SettingsSection.ACCOUNT_DEVICES -> {
                // 折叠屏没有独立总览页，在“账号与远程设备”详情顶部补充账号摘要入口，保留登录/退出能力。
                if (showAccountSummary) {
                    Spacer(Modifier.height(4.dp))
                    SectionTitle("账号状态")
                    Spacer(Modifier.height(8.dp))
                    AccountSummaryCard(
                        container = container,
                        onOpenAuth = onOpenAuth
                    )
                    Spacer(Modifier.height(16.dp))
                }
                SectionTitle("账号设备管理")
                Spacer(Modifier.height(8.dp))
                if (hasAccount) {
                    if (accountDevices.isEmpty()) {
                        WwmmCard(modifier = Modifier.fillMaxWidth()) {
                            Text(
                                text = "暂无同账号设备，点击上方“刷新设备”获取最新列表。",
                                color = colors.textSecondary,
                                fontSize = 12.sp
                            )
                        }
                    } else {
                        Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                            accountDevices.forEach { device ->
                                AccountDeviceRow(
                                    device = device,
                                    onRename = {
                                        renameTarget = device
                                        renameText = device.name
                                    },
                                    onUnbind = { unbindTarget = device }
                                )
                            }
                        }
                    }
                } else {
                    WwmmCard(modifier = Modifier.fillMaxWidth()) {
                        Text(
                            text = "登录账号后可查看、重命名或解绑同账号设备。",
                            color = colors.textSecondary,
                            fontSize = 12.sp
                        )
                    }
                }

                Spacer(Modifier.height(16.dp))
                SectionTitle("远程连接策略")
                Spacer(Modifier.height(8.dp))
                WwmmCard(modifier = Modifier.fillMaxWidth(), contentPadding = 10.dp) {
                    Column(modifier = Modifier.fillMaxWidth()) {
                        val relayOnly = account?.relayOnly ?: false
                        RouteStrategyOption(
                            title = "优先 P2P 直连（推荐）",
                            subtitle = "直连失败时自动切换加密中继，延迟更低。",
                            selected = !relayOnly,
                            enabled = hasAccount,
                            onClick = {
                                scope.launch {
                                    if (!container.networkBridge.setRelayOnly(false)) return@launch
                                    feedback = "连接策略已更新：优先 P2P 直连。"
                                    feedbackError = false
                                }
                            }
                        )
                        RouteStrategyOption(
                            title = "仅使用加密中继",
                            subtitle = "始终通过加密中继转发，不尝试 P2P 直连。",
                            selected = relayOnly,
                            enabled = hasAccount,
                            onClick = {
                                scope.launch {
                                    if (!container.networkBridge.setRelayOnly(true)) return@launch
                                    feedback = "连接策略已更新：仅使用加密中继。"
                                    feedbackError = false
                                }
                            }
                        )
                        if (!hasAccount) {
                            Text(
                                text = "登录账号后可修改远程连接策略。",
                                color = colors.textMuted,
                                fontSize = 11.sp,
                                modifier = Modifier.padding(horizontal = 4.dp, vertical = 4.dp)
                            )
                        }
                    }
                }

                // 危险操作区：永久注销账号入口，对齐 Penpot「Android · 14 账号与远程设备」。
                if (hasAccount) {
                    Spacer(Modifier.height(16.dp))
                    SectionTitle("危险操作")
                    Spacer(Modifier.height(8.dp))
                    androidx.compose.material3.Surface(
                        modifier = Modifier.fillMaxWidth(),
                        color = colors.dangerBg,
                        shape = RoundedCornerShape(12.dp),
                        border = BorderStroke(1.dp, colors.dangerSoftBorder)
                    ) {
                        Column(
                            modifier = Modifier
                                .fillMaxWidth()
                                .padding(14.dp),
                            verticalArrangement = Arrangement.spacedBy(8.dp)
                        ) {
                            Text(
                                text = "永久注销账号",
                                color = colors.dangerFg,
                                fontSize = 13.sp,
                                fontWeight = FontWeight.SemiBold
                            )
                            Text(
                                text = "永久删除云端账号与绑定关系，本地保存的局域网配对记录保留，不受影响。",
                                color = colors.dangerFg,
                                fontSize = 11.sp,
                                lineHeight = 16.sp
                            )
                            WwmmDangerSoftButton(
                                text = "永久注销账号…",
                                onClick = {
                                    deletePassword = ""
                                    deletePasswordVisible = false
                                    deleteError = null
                                    deleteBusy = false
                                    showDeleteAccount = true
                                },
                                modifier = Modifier.fillMaxWidth().height(38.dp),
                                fontSize = 12.sp
                            )
                        }
                    }
                }
            }

            SettingsSection.LAN_PAIRING -> {
                SectionTitle("局域网与配对设置")
                Spacer(Modifier.height(8.dp))
                WwmmCard(modifier = Modifier.fillMaxWidth()) {
                    Column(modifier = Modifier.fillMaxWidth()) {
                        SettingRow(
                            title = "局域网自动发现",
                            subtitle = if (prefs.lanDiscoveryEnabled) {
                                "正在发现局域网设备（当前 ${lanDevices.size} 台）"
                            } else {
                                "已关闭，不会在局域网内发现或暴露本机。"
                            },
                            trailing = {
                                Switch(
                                    checked = prefs.lanDiscoveryEnabled,
                                    onCheckedChange = { enabled ->
                                        scope.launch {
                                            container.updatePreferences {
                                                it.copy(lanDiscoveryEnabled = enabled)
                                            }
                                        }
                                    },
                                    colors = appSwitchColors()
                                )
                            }
                        )
                        Spacer(Modifier.height(6.dp))
                        WwmmSecondaryButton(
                            text = "按局域网地址配对…",
                            onClick = { showAddressPairing = true },
                            modifier = Modifier.fillMaxWidth().height(40.dp),
                            fontSize = 13.sp
                        )
                        Spacer(Modifier.height(12.dp))
                        Text(
                            text = "已配对的局域网设备",
                            color = colors.textPrimary,
                            fontSize = 13.sp,
                            fontWeight = FontWeight.SemiBold
                        )
                        Spacer(Modifier.height(6.dp))
                        if (identity.pairedPeers.isEmpty()) {
                            Text(
                                text = "暂无已配对的局域网设备。",
                                color = colors.textSecondary,
                                fontSize = 12.sp
                            )
                        } else {
                            Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
                                identity.pairedPeers.forEach { (hex, peer) ->
                                    Row(
                                        modifier = Modifier
                                            .fillMaxWidth()
                                            .clip(RoundedCornerShape(9.dp))
                                            .background(colors.surfaceElevated)
                                            .padding(horizontal = 10.dp, vertical = 8.dp),
                                        verticalAlignment = Alignment.CenterVertically
                                    ) {
                                        Column(modifier = Modifier.weight(1f)) {
                                            Text(
                                                text = peer.name,
                                                color = colors.textPrimary,
                                                fontSize = 13.sp,
                                                fontWeight = FontWeight.Medium,
                                                maxLines = 1,
                                                overflow = TextOverflow.Ellipsis
                                            )
                                            Text(
                                                text = "已信任 · 局域网直连",
                                                color = colors.textSecondary,
                                                fontSize = 11.sp
                                            )
                                        }
                                        WwmmDangerSoftButton(
                                            text = "移除信任",
                                            onClick = { removePeerHex = hex },
                                            fontSize = 12.sp,
                                            contentPadding = PaddingValues(
                                                horizontal = 10.dp,
                                                vertical = 6.dp
                                            )
                                        )
                                    }
                                }
                            }
                        }
                    }
                }
            }

            SettingsSection.REMOTE_PREFS -> {
                val pictureOptions: @Composable () -> Unit = {
                    Column {
                        val qualityOptions = listOf("720p", "1080p", "1440p", "4K")
                        val qualityIndex = when (prefs.preferredQuality) {
                            VideoQuality.HD -> 0
                            VideoQuality.FULL_HD -> 1
                            VideoQuality.QHD -> 2
                            VideoQuality.UHD -> 3
                        }
                        PreferenceOptions(
                            label = "默认画质",
                            twoPane = twoPane,
                            options = qualityOptions,
                            selectedIndex = qualityIndex,
                            onSelect = { index ->
                                val quality = when (index) {
                                    0 -> VideoQuality.HD
                                    1 -> VideoQuality.FULL_HD
                                    2 -> VideoQuality.QHD
                                    else -> VideoQuality.UHD
                                }
                                scope.launch {
                                    container.updatePreferences { it.copy(preferredQuality = quality) }
                                }
                            }
                        )
                        Spacer(Modifier.height(if (twoPane) 6.dp else 10.dp))
                        val fpsOptions = listOf("30 fps", "60 fps", "120 fps")
                        val fpsIndex = when (prefs.preferredFps) {
                            30 -> 0
                            120 -> 2
                            else -> 1
                        }
                        PreferenceOptions(
                            label = "默认帧率",
                            twoPane = twoPane,
                            options = fpsOptions,
                            selectedIndex = fpsIndex,
                            onSelect = { index ->
                                val fps = when (index) {
                                    0 -> 30
                                    2 -> 120
                                    else -> 60
                                }
                                scope.launch {
                                    container.updatePreferences { it.copy(preferredFps = fps) }
                                }
                            }
                        )
                        Spacer(Modifier.height(if (twoPane) 6.dp else 10.dp))
                        val codecOptions = listOf("H.264", "H.265")
                        val codecIndex = if (prefs.preferredCodec == VideoCodec.HEVC) 1 else 0
                        PreferenceOptions(
                            label = "默认编码",
                            twoPane = twoPane,
                            options = codecOptions,
                            selectedIndex = codecIndex,
                            onSelect = { index ->
                                val codec = if (index == 1) VideoCodec.HEVC else VideoCodec.H264
                                scope.launch {
                                    container.updatePreferences { it.copy(preferredCodec = codec) }
                                }
                            }
                        )
                        Spacer(Modifier.height(if (twoPane) 6.dp else 10.dp))
                        val bitrateOptions = SUPPORTED_BITRATE_LIMITS_MBPS.map { bitrateLimitLabel(it) }
                        val bitrateIndex = SUPPORTED_BITRATE_LIMITS_MBPS
                            .indexOf(prefs.preferredBitrateMbps)
                            .takeIf { it >= 0 } ?: 0
                        PreferenceOptions(
                            label = "码率上限",
                            twoPane = twoPane,
                            options = bitrateOptions,
                            selectedIndex = bitrateIndex,
                            onSelect = { index ->
                                val mbps = SUPPORTED_BITRATE_LIMITS_MBPS.getOrNull(index) ?: 0
                                scope.launch {
                                    container.updatePreferences {
                                        it.copy(preferredBitrateMbps = mbps)
                                    }
                                }
                            }
                        )
                    }
                }
                WwmmCard(Modifier.fillMaxWidth()) {
                    Column {
                        val touchOptions = listOf("虚拟触控板", "触屏直点")
                        PreferenceOptions(
                            label = "默认触控模式",
                            twoPane = twoPane,
                            stackOnPhone = true,
                            options = touchOptions,
                            selectedIndex = if (prefs.defaultTouchMode == TouchMode.DIRECT_TOUCH) 1 else 0,
                            onSelect = { index ->
                                val mode = if (index == 1) TouchMode.DIRECT_TOUCH else TouchMode.TRACKPAD
                                scope.launch {
                                    container.updatePreferences { it.copy(defaultTouchMode = mode) }
                                    container.remoteSessionController.setTouchMode(mode)
                                }
                            }
                        )
                        Spacer(Modifier.height(6.dp))
                        PointerSpeedSlider("触控板灵敏度", prefs.trackpadSpeed, PointerSpeed.TRACKPAD) { speed ->
                            scope.launch { container.updatePreferences { it.copy(trackpadSpeed = speed) } }
                        }
                        Spacer(Modifier.height(6.dp))
                        PointerSpeedSlider("虚拟鼠标灵敏度", prefs.virtualMouseSpeed, PointerSpeed.MOUSE) { speed ->
                            scope.launch { container.updatePreferences { it.copy(virtualMouseSpeed = speed) } }
                        }
                        Spacer(Modifier.height(6.dp))
                        if (!twoPane) {
                            Text(
                                "分别调整移动和拖拽速度。滚动、捏合和直点不受影响。",
                                color = colors.textSecondary, fontSize = 11.sp, lineHeight = 16.sp
                            )
                        }
                        WwmmDivider()
                        SettingRow(
                            title = "按照自然滚动方向",
                            subtitle = "按 iPhone 与 macOS 触控板方式自然滚动（对 macOS / Windows 均生效）",
                            trailing = {
                                Switch(
                                    checked = prefs.naturalScroll,
                                    onCheckedChange = { enabled ->
                                        scope.launch {
                                            container.updatePreferences { it.copy(naturalScroll = enabled) }
                                        }
                                    },
                                    colors = appSwitchColors()
                                )
                            }
                        )
                        if (twoPane) pictureOptions()
                    }
                }
                if (!twoPane) {
                    Spacer(Modifier.height(12.dp))
                    WwmmCard(Modifier.fillMaxWidth()) { pictureOptions() }
                }
                Spacer(Modifier.height(12.dp))
                WwmmCard(Modifier.fillMaxWidth()) {
                    Column {
                        SettingRow(
                            title = "自动开启声音",
                            subtitle = "建立会话后自动接收远端系统音频",
                            trailing = {
                                Switch(
                                    checked = prefs.autoAudio,
                                    onCheckedChange = { enabled ->
                                        scope.launch {
                                            container.updatePreferences { it.copy(autoAudio = enabled) }
                                        }
                                    },
                                    colors = appSwitchColors()
                                )
                            }
                        )
                        WwmmDivider()
                        SettingRow(
                            title = "自动同步剪贴板",
                            subtitle = "会话就绪后自动启用文字剪贴板双向同步",
                            trailing = {
                                Switch(
                                    checked = prefs.autoClipboard,
                                    onCheckedChange = { enabled ->
                                        scope.launch {
                                            container.updatePreferences {
                                                it.copy(autoClipboard = enabled)
                                            }
                                        }
                                    },
                                    colors = appSwitchColors()
                                )
                            }
                        )
                    }
                }
            }

            SettingsSection.ABOUT_UPDATE -> {
                Row(verticalAlignment = Alignment.CenterVertically) {
                    SectionTitle("关于与检查更新")
                    if (hasNewVersion) {
                        Spacer(Modifier.width(6.dp))
                        Box(
                            modifier = Modifier
                                .size(7.dp)
                                .clip(CircleShape)
                                .background(colors.dangerSolid)
                        )
                    }
                }
                Spacer(Modifier.height(8.dp))
                WwmmCard(modifier = Modifier.fillMaxWidth()) {
                    Column(modifier = Modifier.fillMaxWidth()) {
                        Row(verticalAlignment = Alignment.CenterVertically) {
                            Text(
                                text = "WWMM Remote",
                                color = colors.textPrimary,
                                fontSize = 15.sp,
                                fontWeight = FontWeight.Bold
                            )
                            if (hasNewVersion) {
                                Spacer(Modifier.width(7.dp))
                                Box(
                                    modifier = Modifier
                                        .size(7.dp)
                                        .clip(CircleShape)
                                        .background(colors.dangerSolid)
                                )
                            }
                        }
                        Spacer(Modifier.height(2.dp))
                        Text(
                            text = "当前版本 v${BuildConfig.VERSION_NAME}",
                            color = colors.textSecondary,
                            fontSize = 12.sp
                        )
                        Spacer(Modifier.height(4.dp))
                        Text(
                            text = updateState.statusLabel(),
                            color = if (hasNewVersion) colors.primary else colors.textSecondary,
                            fontSize = 12.sp,
                            fontWeight = if (hasNewVersion) FontWeight.SemiBold else FontWeight.Normal
                        )
                        Spacer(Modifier.height(6.dp))
                        Text(
                            text = "端到端加密的局域网与互联网远程桌面客户端。",
                            color = colors.textMuted,
                            fontSize = 11.sp
                        )
                        Spacer(Modifier.height(10.dp))
                        WwmmSecondaryButton(
                            text = "检查更新",
                            onClick = {
                                // 已有新版本或正在下载时直接打开弹窗；其余状态先触发手动在线检查。
                                when (updateState) {
                                    is UpdateState.Available,
                                    is UpdateState.Downloading,
                                    is UpdateState.ReadyToInstall -> onOpenUpdateDialog()
                                    else -> {
                                        container.appUpdater.checkForUpdates()
                                        onOpenUpdateDialog()
                                    }
                                }
                            },
                            modifier = Modifier.fillMaxWidth().height(40.dp),
                            fontSize = 13.sp
                        )
                    }
                }
            }
        }
        Spacer(Modifier.height(20.dp))
    }

    // 重命名设备弹窗：L2 取消 + L1 保存。
    val rename = renameTarget
    if (rename != null) {
        var renameError by remember(rename.id) { mutableStateOf<String?>(null) }
        AlertDialog(
            onDismissRequest = { if (!renameBusy) renameTarget = null },
            containerColor = colors.surface,
            title = { Text("重命名设备", fontWeight = FontWeight.Bold) },
            text = {
                Column {
                    WwmmTextField(
                        value = renameText,
                        onValueChange = {
                            renameText = it
                            renameError = null
                        },
                        label = "设备名称",
                        singleLine = true,
                        isError = renameError != null,
                        supportingText = renameError,
                        modifier = Modifier.fillMaxWidth(),
                        enabled = !renameBusy
                    )
                }
            },
            confirmButton = {
                WwmmPrimaryButton(
                    text = "保存",
                    loading = renameBusy,
                    loadingText = "保存中…",
                    onClick = {
                        if (renameBusy) return@WwmmPrimaryButton
                        val name = renameText.trim()
                        if (!isValidDeviceName(name)) {
                            renameError = "设备名称不能为空，且不超过 63 个字节。"
                        } else {
                            renameBusy = true
                            scope.launch {
                                val result = container.networkBridge.renameDevice(rename.id, name)
                                renameBusy = false
                                when (result) {
                                    is ApiResult.Success -> {
                                        feedback = "设备名称已更新。"
                                        feedbackError = false
                                        renameTarget = null
                                    }
                                    is ApiResult.Failure -> {
                                        feedback = result.message.ifBlank { "重命名失败。" }
                                        feedbackError = true
                                        renameTarget = null
                                    }
                                }
                            }
                        }
                    }
                )
            },
            dismissButton = {
                WwmmSecondaryButton(
                    text = "取消",
                    onClick = { if (!renameBusy) renameTarget = null },
                    enabled = !renameBusy
                )
            }
        )
    }

    // 解绑设备确认弹窗：L2 取消 + L4 Danger Solid 确认解绑。
    val unbind = unbindTarget
    if (unbind != null) {
        AlertDialog(
            onDismissRequest = { unbindTarget = null },
            containerColor = colors.surface,
            title = { Text("解绑设备", fontWeight = FontWeight.Bold) },
            text = {
                Text("确定将“${unbind.name}”从当前账号解绑吗？解绑后该设备将不再出现在账号设备列表中。")
            },
            confirmButton = {
                WwmmDangerSolidButton(
                    text = "确认解绑",
                    onClick = {
                        unbindTarget = null
                        scope.launch {
                            val result = container.networkBridge.unbindDevice(unbind.id)
                            when (result) {
                                is ApiResult.Success -> {
                                    feedback = "设备已解绑。"
                                    feedbackError = false
                                }
                                is ApiResult.Failure -> {
                                    feedback = result.message.ifBlank { "解绑失败。" }
                                    feedbackError = true
                                }
                            }
                        }
                    }
                )
            },
            dismissButton = {
                WwmmSecondaryButton(
                    text = "取消",
                    onClick = { unbindTarget = null }
                )
            }
        )
    }

    // 永久注销账号二次确认弹窗，对齐 Penpot「Android · 15 永久注销账号确认弹窗」。
    if (showDeleteAccount) {
        val currentEmail = account?.email.orEmpty()
        AlertDialog(
            onDismissRequest = { if (!deleteBusy) showDeleteAccount = false },
            containerColor = colors.surface,
            title = {
                Row(
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(8.dp)
                ) {
                    Text("确认永久注销账号？", fontWeight = FontWeight.Bold, color = colors.textPrimary)
                    WwmmBadge(
                        text = "不可恢复",
                        background = colors.dangerBg,
                        foreground = colors.dangerFg
                    )
                }
            },
            text = {
                Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
                    androidx.compose.material3.Surface(
                        modifier = Modifier.fillMaxWidth(),
                        color = colors.dangerBg,
                        shape = RoundedCornerShape(8.dp),
                        border = BorderStroke(1.dp, colors.dangerSoftBorder)
                    ) {
                        Column(
                            modifier = Modifier.padding(horizontal = 10.dp, vertical = 8.dp),
                            verticalArrangement = Arrangement.spacedBy(4.dp)
                        ) {
                            Text(
                                text = if (currentEmail.isNotBlank()) {
                                    "• 永久删除云端账号（$currentEmail）及资料"
                                } else {
                                    "• 永久删除云端账号及个人资料"
                                },
                                color = colors.dangerFg,
                                fontSize = 11.sp,
                                lineHeight = 16.sp
                            )
                            Text(
                                text = "• 立即解绑全部 ${accountDevices.size} 台设备并断开跨网会话",
                                color = colors.dangerFg,
                                fontSize = 11.sp,
                                lineHeight = 16.sp
                            )
                            Text(
                                text = "• 本地保存的局域网配对记录保留，不受影响",
                                color = colors.dangerFg,
                                fontSize = 11.sp,
                                lineHeight = 16.sp
                            )
                        }
                    }
                    Text(
                        text = "请输入当前账号密码以确认注销",
                        color = colors.textSecondary,
                        fontSize = 12.sp
                    )
                    WwmmTextField(
                        value = deletePassword,
                        onValueChange = {
                            deletePassword = it
                            if (deleteError != null) deleteError = null
                        },
                        label = "当前账号密码",
                        placeholder = "请输入当前账号密码",
                        singleLine = true,
                        visualTransformation = if (deletePasswordVisible) {
                            VisualTransformation.None
                        } else {
                            PasswordVisualTransformation()
                        },
                        trailingIcon = {
                            WwmmPasswordToggle(
                                visible = deletePasswordVisible,
                                onToggle = { deletePasswordVisible = !deletePasswordVisible }
                            )
                        },
                        enabled = !deleteBusy
                    )
                    val err = deleteError
                    if (!err.isNullOrBlank()) {
                        Text(
                            text = err,
                            color = colors.dangerFg,
                            fontSize = 12.sp
                        )
                    }
                }
            },
            confirmButton = {
                WwmmDangerSolidButton(
                    text = "确认永久注销",
                    loading = deleteBusy,
                    loadingText = "注销中…",
                    onClick = {
                        if (deleteBusy) return@WwmmDangerSolidButton
                        if (deletePassword.isEmpty()) {
                            deleteError = "请输入当前账号密码"
                            return@WwmmDangerSolidButton
                        }
                        deleteBusy = true
                        deleteError = null
                        scope.launch {
                            val result = container.networkBridge.deleteAccount(deletePassword)
                            deleteBusy = false
                            when (result) {
                                is ApiResult.Success -> {
                                    showDeleteAccount = false
                                    deletePassword = ""
                                    feedback = "账号已永久注销。"
                                    feedbackError = false
                                }
                                is ApiResult.Failure -> {
                                    if (result.code == "session_revoked") {
                                        showDeleteAccount = false
                                        feedback = result.message.ifBlank { "账号登录已失效，请重新登录。" }
                                        feedbackError = true
                                    } else {
                                        deleteError = result.message.ifBlank { "注销账号失败，请稍后重试。" }
                                    }
                                }
                            }
                        }
                    }
                )
            },
            dismissButton = {
                WwmmSecondaryButton(
                    text = "取消",
                    enabled = !deleteBusy,
                    onClick = { showDeleteAccount = false }
                )
            }
        )
    }

    // 移除信任确认弹窗：L2 取消 + L4 Danger Solid 确认移除。
    val removeHex = removePeerHex
    if (removeHex != null) {
        val peer = identity.pairedPeers[removeHex]
        AlertDialog(
            onDismissRequest = { removePeerHex = null },
            containerColor = colors.surface,
            title = { Text("移除信任", fontWeight = FontWeight.Bold) },
            text = {
                Text("移除对“${peer?.name ?: "该设备"}”的局域网信任后，下次连接需要重新输入配对码。")
            },
            confirmButton = {
                WwmmDangerSolidButton(
                    text = "确认移除",
                    onClick = {
                        removePeerHex = null
                        scope.launch {
                            container.identityStore.removePairedPeer(removeHex)
                            feedback = "已移除该局域网设备的信任。"
                            feedbackError = false
                        }
                    }
                )
            },
            dismissButton = {
                WwmmSecondaryButton(
                    text = "取消",
                    onClick = { removePeerHex = null }
                )
            }
        )
    }

    if (showAddressPairing) {
        LanPairingDialog(
            container = container,
            targetDevice = null,
            onDismiss = { showAddressPairing = false },
            onPaired = {
                feedback = "局域网设备已配对并保存信任。"
                feedbackError = false
            }
        )
    }
}

/** 提取当前更新状态中可提示的新版本发布信息。 */
private fun UpdateState.availableReleaseInfo(): ReleaseInfo? = when (this) {
    is UpdateState.Available -> info
    is UpdateState.Downloading -> info
    is UpdateState.ReadyToInstall -> info
    else -> null
}

/** 生成“关于与检查更新”卡片中的在线检查状态文案。 */
private fun UpdateState.statusLabel(): String = when (this) {
    UpdateState.Idle -> "尚未检查在线更新"
    UpdateState.Checking -> "正在检查更新…"
    UpdateState.UpToDate -> "已是最新版本"
    is UpdateState.Available -> "发现新版本 v${info.version}"
    is UpdateState.Downloading -> "正在下载 v${info.version} · ${(progress * 100f).toInt()}%"
    is UpdateState.ReadyToInstall -> "新版本 v${info.version} 已下载，等待安装"
    is UpdateState.Error -> "检查失败：$message"
}

/** 账号昵称或邮箱首字母（用于头像与列表）。 */
private fun initialOf(nickname: String, email: String): String {
    val source = nickname.trim().ifBlank { email.trim() }
    if (source.isEmpty()) return "我"
    return source.substring(0, 1).uppercase()
}

/** 账号在线状态小胶囊（不包含任何服务器端点信息）。 */
@Composable
private fun AccountStateBadge(phase: AccountPhase) {
    val colors = LocalWwmmColors.current
    when (phase) {
        AccountPhase.ONLINE -> WwmmBadge(
            text = "云端在线",
            background = colors.lanBadgeBg,
            foreground = colors.lanBadgeFg,
            leadingDotColor = colors.lanBadgeFg
        )
        AccountPhase.CONNECTING -> WwmmBadge(
            text = "连接中",
            background = colors.p2pBadgeBg,
            foreground = colors.p2pBadgeFg,
            leadingDotColor = colors.p2pBadgeFg
        )
        AccountPhase.OFFLINE, AccountPhase.ERROR -> WwmmBadge(
            text = "账号离线",
            background = colors.relayBadgeBg,
            foreground = colors.relayBadgeFg,
            leadingDotColor = colors.relayBadgeFg
        )
        AccountPhase.LOGGED_OUT -> WwmmBadge(
            text = "未登录",
            background = colors.surfaceElevated,
            foreground = colors.textSecondary
        )
    }
}

@Composable
private fun PreferenceOptions(
    label: String,
    twoPane: Boolean,
    options: List<String>,
    selectedIndex: Int,
    stackOnPhone: Boolean = false,
    onSelect: (Int) -> Unit
) {
    BoxWithConstraints(Modifier.fillMaxWidth()) {
        val labelWidth = if (twoPane) 108.dp else 72.dp
        val fontScale = LocalDensity.current.fontScale
        // 允许窄屏和大字号下分行，确保每一个完整档位都可见。
        val stacked = maxWidth < labelWidth + (options.size * (if (options.size >= 5) 44 else 59) * fontScale).dp ||
            (!twoPane && stackOnPhone)
        if (stacked) {
            Column {
                PreferenceLabel(label)
                Spacer(Modifier.height(6.dp))
                SegmentedOptions(options, selectedIndex, onSelect, Modifier.fillMaxWidth())
            }
        } else {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Box(Modifier.width(labelWidth)) { PreferenceLabel(label) }
                SegmentedOptions(options, selectedIndex, onSelect, Modifier.weight(1f))
            }
        }
    }
}

@Composable
private fun PreferenceLabel(text: String) {
    val colors = LocalWwmmColors.current
    Text(
        text = text,
        color = colors.controlText,
        fontSize = 13.sp,
        fontWeight = FontWeight.SemiBold
    )
}

@Composable
private fun appSwitchColors() = SwitchDefaults.colors(
    checkedThumbColor = LocalWwmmColors.current.switchThumb,
    checkedTrackColor = LocalWwmmColors.current.buttonPrimary,
    uncheckedThumbColor = LocalWwmmColors.current.textSecondary,
    uncheckedTrackColor = LocalWwmmColors.current.border,
    uncheckedBorderColor = LocalWwmmColors.current.border
)

/** 同账号设备行：展示系统、在线状态、访问模式与统一 L2/L4 重命名/解绑操作。 */
@Composable
private fun AccountDeviceRow(
    device: AccountDevice,
    onRename: () -> Unit,
    onUnbind: () -> Unit
) {
    val colors = LocalWwmmColors.current
    WwmmCard(modifier = Modifier.fillMaxWidth(), contentPadding = 10.dp) {
        Column(modifier = Modifier.fillMaxWidth()) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                OsIcon(os = DesktopOs.name(device.os), size = 34.dp, iconSize = 18.dp)
                Spacer(Modifier.width(9.dp))
                Column(modifier = Modifier.weight(1f)) {
                    Row(verticalAlignment = Alignment.CenterVertically) {
                        StatusDot(online = device.online, size = 8.dp)
                        Spacer(Modifier.width(5.dp))
                        Text(
                            text = device.name,
                            color = colors.textPrimary,
                            fontSize = 14.sp,
                            fontWeight = FontWeight.SemiBold,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis,
                            modifier = Modifier.weight(1f, fill = false)
                        )
                        if (device.self) {
                            Spacer(Modifier.width(6.dp))
                            WwmmBadge(
                                text = "本机",
                                background = colors.surfaceSelected,
                                foreground = colors.primary
                            )
                        }
                    }
                    Spacer(Modifier.height(4.dp))
                    Row(
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(6.dp)
                    ) {
                        if (DesktopOs.isControllerOnly(device.os)) {
                            // Android 与 iOS 仅作为主控端，不展示无意义的被控密码模式。
                            WwmmBadge(
                                text = "仅主控",
                                background = colors.p2pBadgeBg,
                                foreground = colors.p2pBadgeFg
                            )
                        } else {
                            AccessModeBadge(device.accessMode)
                        }
                        Text(
                            text = if (device.online) "在线" else "离线",
                            color = if (device.online) colors.lanBadgeFg else colors.textMuted,
                            fontSize = 11.sp
                        )
                    }
                }
            }
            Spacer(Modifier.height(8.dp))
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.spacedBy(8.dp)
            ) {
                WwmmSecondaryButton(
                    text = "重命名",
                    onClick = onRename,
                    modifier = Modifier.weight(1f).height(36.dp),
                    fontSize = 12.sp
                )
                if (!device.self) {
                    WwmmDangerSoftButton(
                        text = "解绑",
                        onClick = onUnbind,
                        modifier = Modifier.weight(1f).height(36.dp),
                        fontSize = 12.sp
                    )
                }
            }
        }
    }
}

/** 连接策略单选行。 */
@Composable
private fun RouteStrategyOption(
    title: String,
    subtitle: String,
    selected: Boolean,
    enabled: Boolean,
    onClick: () -> Unit
) {
    val colors = LocalWwmmColors.current
    Row(
        modifier = Modifier
            .fillMaxWidth()
            .clip(RoundedCornerShape(9.dp))
            .clickable(enabled = enabled, onClick = onClick)
            .padding(vertical = 4.dp),
        verticalAlignment = Alignment.CenterVertically
    ) {
        RadioButton(
            selected = selected,
            onClick = onClick,
            enabled = enabled,
            colors = RadioButtonDefaults.colors(
                selectedColor = colors.primary,
                unselectedColor = colors.borderSelected,
                disabledSelectedColor = colors.primary.copy(alpha = 0.5f),
                disabledUnselectedColor = colors.border
            )
        )
        Column(modifier = Modifier.weight(1f)) {
            Text(
                text = title,
                color = if (enabled) colors.textPrimary else colors.textMuted,
                fontSize = 13.sp,
                fontWeight = FontWeight.Medium
            )
            Text(
                text = subtitle,
                color = colors.textSecondary,
                fontSize = 11.sp,
                lineHeight = 15.sp
            )
        }
    }
}
