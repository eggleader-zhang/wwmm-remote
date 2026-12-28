package com.wwmm.remote.ui.screens

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Close
import androidx.compose.material.icons.filled.Devices
import androidx.compose.material.icons.filled.Refresh
import androidx.compose.material.icons.filled.Settings
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.NavigationBar
import androidx.compose.material3.NavigationBarItem
import androidx.compose.material3.NavigationBarItemDefaults
import androidx.compose.material3.Switch
import androidx.compose.material3.SwitchDefaults
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.wwmm.remote.AppContainer
import com.wwmm.remote.core.AccountPhase
import com.wwmm.remote.core.ApiResult
import com.wwmm.remote.core.DesktopAccess
import com.wwmm.remote.core.MergedDevice
import com.wwmm.remote.core.ReleaseInfo
import com.wwmm.remote.core.TouchMode
import com.wwmm.remote.core.UpdateState
import com.wwmm.remote.core.VideoQuality
import com.wwmm.remote.ui.components.AccessModeBadge
import com.wwmm.remote.ui.components.OutlineBox
import com.wwmm.remote.ui.components.OsIcon
import com.wwmm.remote.ui.components.SectionTitle
import com.wwmm.remote.ui.components.SegmentedOptions
import com.wwmm.remote.ui.components.SettingRow
import com.wwmm.remote.ui.components.StatusDot
import com.wwmm.remote.ui.components.WwmmBadge
import com.wwmm.remote.ui.components.WwmmCard
import com.wwmm.remote.ui.components.WwmmDivider
import com.wwmm.remote.ui.components.WwmmGhostButton
import com.wwmm.remote.ui.components.WwmmPrimaryButton
import com.wwmm.remote.ui.components.WwmmSecondaryButton
import com.wwmm.remote.ui.dialogs.LanPairingDialog
import com.wwmm.remote.ui.foldable.DevicePosture
import com.wwmm.remote.ui.theme.LocalWwmmColors
import kotlinx.coroutines.launch

/** 设备是否允许“仅观看桌面”连接（不发送输入事件）。 */
private fun MergedDevice.canViewOnly(): Boolean {
    val lanView = lanPaired && lanDevice != null && lanDevice.desktop != DesktopAccess.INCOMPATIBLE
    val accountView = accountOnline && accountDevice?.receiving == true
    return lanView || accountView
}

/**
 * 首页：顶部品牌栏 + 融合去重设备列表。
 * - 直板机 / 折叠屏外屏（CompactPhone）：单栏设备列表 + 底部“可控设备 / 账号与设置”双 Tab；
 * - 折叠屏展开 / 平板（ExpandedFoldable）：左侧约 340dp 导航与设备列表，右侧设备详情与主控面板。
 */
@Composable
fun HomeScreen(
    container: AppContainer,
    posture: DevicePosture,
    onOpenAuth: () -> Unit,
    onConnect: (MergedDevice, Boolean) -> Unit,
    updateState: UpdateState = UpdateState.Idle,
    onOpenUpdateDialog: () -> Unit = {}
) {
    val colors = LocalWwmmColors.current
    val scope = rememberCoroutineScope()
    val devices by container.deviceRepository.devices.collectAsStateWithLifecycle()
    val identity by container.identityStore.state.collectAsStateWithLifecycle()
    val accountState by container.networkBridge.accountState.collectAsStateWithLifecycle()
    val lanDevices by container.lanDiscovery.devices.collectAsStateWithLifecycle()

    val hasAccount = identity.hasAccount
    val account = identity.account
    val expanded = posture is DevicePosture.ExpandedFoldable
    var selectedTab by rememberSaveable { mutableIntStateOf(0) }
    var selectedDeviceKey by rememberSaveable { mutableStateOf<String?>(null) }
    // 折叠屏双栏设置中心当前选中的设置分组。
    var settingsSectionName by rememberSaveable {
        mutableStateOf(SettingsSection.ACCOUNT_DEVICES.name)
    }
    var pairingDevice by remember { mutableStateOf<com.wwmm.remote.core.LanDevice?>(null) }
    var showAddressPairing by remember { mutableStateOf(false) }
    var refreshBusy by remember { mutableStateOf(false) }
    var refreshMessage by remember { mutableStateOf<String?>(null) }
    // 记录用户在本机已关闭的新版本横幅版本号，关闭后对同一版本不再重复提示。
    var dismissedUpdateTag by rememberSaveable { mutableStateOf<String?>(null) }

    val selectedDevice = devices.firstOrNull { it.publicKeyHex == selectedDeviceKey }
        ?: devices.firstOrNull()
    val availableRelease = updateState.availableReleaseInfo()
    val settingsSection = SettingsSection.values()
        .firstOrNull { it.name == settingsSectionName }
        ?: SettingsSection.ACCOUNT_DEVICES

    fun refreshAccountDevices() {
        if (refreshBusy) return
        if (!hasAccount) {
            refreshMessage = "登录账号后可刷新同账号设备列表。"
            return
        }
        refreshBusy = true
        refreshMessage = null
        scope.launch {
            val result = container.networkBridge.fetchDevices()
            refreshBusy = false
            refreshMessage = when (result) {
                is ApiResult.Success -> "设备列表已刷新。"
                is ApiResult.Failure -> result.message.ifBlank { "刷新设备失败。" }
            }
        }
    }

    fun openPairing(device: MergedDevice) {
        val lan = device.lanDevice
        if (lan != null) {
            pairingDevice = lan
        } else {
            showAddressPairing = true
        }
    }

    fun handleCardClick(device: MergedDevice) {
        if (device.needsLanPairing) {
            selectedDeviceKey = device.publicKeyHex
            openPairing(device)
            return
        }
        if (expanded) {
            selectedDeviceKey = device.publicKeyHex
        } else if (device.canConnect) {
            onConnect(device, false)
        } else {
            refreshMessage = "设备当前不可连接，请检查在线状态或配对情况。"
        }
    }

    Column(
        modifier = Modifier
            .fillMaxSize()
            .background(colors.windowBg)
    ) {
        // ==================== 顶部栏 ====================
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .background(colors.windowBg)
                .statusBarsPadding()
                .padding(horizontal = 16.dp, vertical = 10.dp),
            verticalAlignment = Alignment.CenterVertically
        ) {
            Text(
                text = "WWMM Remote",
                color = colors.textPrimary,
                fontSize = 16.sp,
                fontWeight = FontWeight.Bold,
                modifier = Modifier.weight(1f)
            )
            HomeStatusCapsule(
                hasAccount = hasAccount,
                accountPhase = accountState.phase,
                lanEnabled = identity.preferences.lanDiscoveryEnabled
            )
            Spacer(Modifier.width(10.dp))
            if (hasAccount) {
                Box(
                    modifier = Modifier
                        .size(34.dp)
                        .clip(CircleShape)
                        .background(colors.surface)
                        .border(1.dp, colors.borderCard, CircleShape)
                        .clickable { selectedTab = 1 },
                    contentAlignment = Alignment.Center
                ) {
                    Text(
                        text = accountInitial(account?.nickname.orEmpty(), account?.email.orEmpty()),
                        color = colors.primary,
                        fontWeight = FontWeight.Bold,
                        fontSize = 14.sp
                    )
                }
            } else {
                Box(
                    modifier = Modifier
                        .clip(RoundedCornerShape(999.dp))
                        .background(colors.surfaceSelected)
                        .clickable(onClick = onOpenAuth)
                        .padding(horizontal = 12.dp, vertical = 6.dp),
                    contentAlignment = Alignment.Center
                ) {
                    Text(
                        text = "登录",
                        color = colors.primary,
                        fontSize = 12.sp,
                        fontWeight = FontWeight.SemiBold
                    )
                }
            }
        }
        Box(
            modifier = Modifier
                .fillMaxWidth()
                .height(1.dp)
                .background(colors.border)
        )

        // ==================== 首页顶部轻量新版本横幅 ====================
        if (availableRelease != null && dismissedUpdateTag != availableRelease.tagName) {
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .background(colors.surfaceSelected)
                    .clickable { onOpenUpdateDialog() }
                    .padding(start = 16.dp, end = 6.dp, top = 7.dp, bottom = 7.dp),
                verticalAlignment = Alignment.CenterVertically
            ) {
                Text(
                    text = "发现新版本 v${availableRelease.version} · 查看更新",
                    color = colors.primary,
                    fontSize = 12.sp,
                    fontWeight = FontWeight.SemiBold,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                    modifier = Modifier.weight(1f)
                )
                IconButton(
                    onClick = { dismissedUpdateTag = availableRelease.tagName },
                    modifier = Modifier.size(28.dp)
                ) {
                    Icon(
                        imageVector = Icons.Filled.Close,
                        contentDescription = "关闭新版本提示",
                        tint = colors.textSecondary,
                        modifier = Modifier.size(15.dp)
                    )
                }
            }
            Box(
                modifier = Modifier
                    .fillMaxWidth()
                    .height(1.dp)
                    .background(colors.border)
            )
        }

        // ==================== 主内容区 ====================
        if (expanded) {
            Row(modifier = Modifier.fillMaxSize()) {
                // 左侧栏：sidebarBg 语义底 + 顶部“可控设备 / 账号与设置”分段切换器。
                Column(
                    modifier = Modifier
                        .width(340.dp)
                        .fillMaxHeight()
                        .background(colors.sidebarBg)
                        .padding(horizontal = 12.dp, vertical = 10.dp)
                ) {
                    SegmentedOptions(
                        options = listOf("可控设备", "账号与设置"),
                        selectedIndex = selectedTab,
                        onSelect = { selectedTab = it },
                        modifier = Modifier.fillMaxWidth()
                    )
                    Spacer(Modifier.height(10.dp))
                    if (selectedTab == 0) {
                        DeviceListSection(
                            container = container,
                            devices = devices,
                            hasAccount = hasAccount,
                            selectedKey = selectedDevice?.publicKeyHex,
                            refreshBusy = refreshBusy,
                            refreshMessage = refreshMessage,
                            lanDiscoveryEnabled = identity.preferences.lanDiscoveryEnabled,
                            onRefresh = { refreshAccountDevices() },
                            onOpenAuth = onOpenAuth,
                            onOpenAddressPairing = { showAddressPairing = true },
                            onDeviceClick = { handleCardClick(it) },
                            onControl = { onConnect(it, false) },
                            onViewOnly = { onConnect(it, true) },
                            expanded = true,
                            modifier = Modifier.weight(1f)
                        )
                    } else {
                        // 折叠屏双栏设置中心：左侧只展示 4 个分组导航条目，右侧展示对应详情。
                        Column(
                            modifier = Modifier
                                .weight(1f)
                                .fillMaxWidth()
                                .verticalScroll(rememberScrollState())
                        ) {
                            SectionTitle("设置")
                            Spacer(Modifier.height(6.dp))
                            SettingsSectionNavList(
                                container = container,
                                updateState = updateState,
                                selectedSection = settingsSection,
                                onSelect = { settingsSectionName = it.name }
                            )
                        }
                    }
                }
                Box(
                    modifier = Modifier
                        .width(1.dp)
                        .fillMaxHeight()
                        .background(colors.border)
                )
                if (selectedTab == 0) {
                    // 右侧设备详情与主控面板
                    DeviceDetailPanel(
                        container = container,
                        device = selectedDevice,
                        onConnect = onConnect,
                        onOpenPairing = { openPairing(it) },
                        modifier = Modifier
                            .weight(1f)
                            .fillMaxHeight()
                            .background(colors.surface)
                    )
                } else {
                    // 右侧设置详情面板：复用 AccountSettingsScreen 抽出的分组详情组件。
                    Column(
                        modifier = Modifier
                            .weight(1f)
                            .fillMaxHeight()
                            .background(colors.surface)
                    ) {
                        Column(
                            modifier = Modifier
                                .fillMaxWidth()
                                .padding(horizontal = 20.dp, vertical = 16.dp)
                        ) {
                            Text(
                                text = settingsSection.title,
                                color = colors.textPrimary,
                                fontSize = 20.sp,
                                fontWeight = FontWeight.Bold
                            )
                            Spacer(Modifier.height(4.dp))
                            Text(
                                text = settingsSection.subtitle,
                                color = colors.textSecondary,
                                fontSize = 12.sp
                            )
                        }
                        WwmmDivider()
                        SettingsSectionDetail(
                            container = container,
                            section = settingsSection,
                            updateState = updateState,
                            onOpenAuth = onOpenAuth,
                            onOpenUpdateDialog = onOpenUpdateDialog,
                            twoPane = true,
                            showAccountSummary = settingsSection == SettingsSection.ACCOUNT_DEVICES,
                            modifier = Modifier
                                .weight(1f)
                                .fillMaxWidth()
                        )
                    }
                }
            }
        } else {
            Box(
                modifier = Modifier
                    .weight(1f)
                    .fillMaxWidth()
            ) {
                if (selectedTab == 0) {
                    DeviceListSection(
                        container = container,
                        devices = devices,
                        hasAccount = hasAccount,
                        selectedKey = null,
                        refreshBusy = refreshBusy,
                        refreshMessage = refreshMessage,
                        lanDiscoveryEnabled = identity.preferences.lanDiscoveryEnabled,
                        onRefresh = { refreshAccountDevices() },
                        onOpenAuth = onOpenAuth,
                        onOpenAddressPairing = { showAddressPairing = true },
                        onDeviceClick = { handleCardClick(it) },
                        onControl = { onConnect(it, false) },
                        onViewOnly = { onConnect(it, true) },
                        expanded = false,
                        modifier = Modifier.fillMaxSize()
                    )
                } else {
                    AccountSettingsScreen(
                        container = container,
                        modifier = Modifier.fillMaxSize(),
                        onOpenAuth = onOpenAuth,
                        updateState = updateState,
                        onOpenUpdateDialog = onOpenUpdateDialog
                    )
                }
            }
            // 底部双 Tab 导航栏
            NavigationBar(
                containerColor = colors.surface,
                contentColor = colors.primary,
                tonalElevation = 0.dp
            ) {
                val itemColors = NavigationBarItemDefaults.colors(
                    selectedIconColor = colors.primary,
                    selectedTextColor = colors.primary,
                    indicatorColor = colors.surfaceSelected,
                    unselectedIconColor = colors.textSecondary,
                    unselectedTextColor = colors.textSecondary
                )
                NavigationBarItem(
                    selected = selectedTab == 0,
                    onClick = { selectedTab = 0 },
                    icon = { Icon(Icons.Filled.Devices, contentDescription = "可控设备") },
                    label = { Text("可控设备", fontSize = 11.sp) },
                    colors = itemColors
                )
                NavigationBarItem(
                    selected = selectedTab == 1,
                    onClick = { selectedTab = 1 },
                    icon = {
                        Box {
                            Icon(Icons.Filled.Settings, contentDescription = "账号与设置")
                            if (availableRelease != null) {
                                Box(
                                    modifier = Modifier
                                        .align(Alignment.TopEnd)
                                        .size(7.dp)
                                        .clip(CircleShape)
                                        .background(colors.dangerSolid)
                                )
                            }
                        }
                    },
                    label = { Text("账号与设置", fontSize = 11.sp) },
                    colors = itemColors
                )
            }
        }
    }

    // 配对弹窗：针对指定局域网设备或按地址配对
    val pairing = pairingDevice
    if (pairing != null) {
        LanPairingDialog(
            container = container,
            targetDevice = pairing,
            onDismiss = { pairingDevice = null },
            onPaired = {
                refreshMessage = "配对成功，可开始连接。"
                pairingDevice = null
            }
        )
    }
    if (showAddressPairing) {
        LanPairingDialog(
            container = container,
            targetDevice = null,
            onDismiss = { showAddressPairing = false },
            onPaired = {
                refreshMessage = "局域网设备已配对，已加入设备列表。"
                showAddressPairing = false
            }
        )
    }
}

/** 提取当前更新状态中可用于首页横幅提示的发布信息。 */
private fun UpdateState.availableReleaseInfo(): ReleaseInfo? = when (this) {
    is UpdateState.Available -> info
    is UpdateState.Downloading -> info
    is UpdateState.ReadyToInstall -> info
    else -> null
}

/** 账号昵称/邮箱首字母。 */
private fun accountInitial(nickname: String, email: String): String {
    val source = nickname.trim().ifBlank { email.trim() }
    return source.takeIf { it.isNotEmpty() }?.substring(0, 1)?.uppercase() ?: "我"
}

/** 顶部云端 / 局域网在线状态胶囊：永不展示任何服务器地址、域名或端口。 */
@Composable
private fun HomeStatusCapsule(
    hasAccount: Boolean,
    accountPhase: AccountPhase,
    lanEnabled: Boolean
) {
    val colors = LocalWwmmColors.current
    when {
        hasAccount && accountPhase == AccountPhase.ONLINE -> WwmmBadge(
            text = "云端在线",
            background = colors.lanBadgeBg,
            foreground = colors.lanBadgeFg,
            leadingDotColor = colors.lanBadgeFg
        )
        hasAccount && accountPhase == AccountPhase.CONNECTING -> WwmmBadge(
            text = "云端连接中",
            background = colors.p2pBadgeBg,
            foreground = colors.p2pBadgeFg,
            leadingDotColor = colors.p2pBadgeFg
        )
        hasAccount -> WwmmBadge(
            text = "账号离线",
            background = colors.relayBadgeBg,
            foreground = colors.relayBadgeFg,
            leadingDotColor = colors.relayBadgeFg
        )
        lanEnabled -> WwmmBadge(
            text = "局域网在线",
            background = colors.lanBadgeBg,
            foreground = colors.lanBadgeFg,
            leadingDotColor = colors.lanBadgeFg
        )
        else -> WwmmBadge(
            text = "局域网已关闭",
            background = colors.surfaceElevated,
            foreground = colors.textSecondary,
            leadingDotColor = colors.offlineDot
        )
    }
}

/** 设备列表区（含刷新按钮、空态引导与融合去重设备卡片）。 */
@Composable
private fun DeviceListSection(
    container: AppContainer,
    devices: List<MergedDevice>,
    hasAccount: Boolean,
    selectedKey: String?,
    refreshBusy: Boolean,
    refreshMessage: String?,
    lanDiscoveryEnabled: Boolean,
    onRefresh: () -> Unit,
    onOpenAuth: () -> Unit,
    onOpenAddressPairing: () -> Unit,
    onDeviceClick: (MergedDevice) -> Unit,
    onControl: (MergedDevice) -> Unit,
    onViewOnly: (MergedDevice) -> Unit,
    expanded: Boolean,
    modifier: Modifier = Modifier
) {
    val colors = LocalWwmmColors.current
    Column(modifier = modifier) {
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .padding(horizontal = 12.dp, vertical = 8.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(6.dp)
        ) {
            SectionTitle(
                text = "可控设备（${devices.size}）",
                modifier = Modifier.weight(1f)
            )
            // 常驻“+ 配对”入口：打开按局域网地址/配对码配对弹窗。
            WwmmSecondaryButton(
                text = "+ 配对",
                onClick = onOpenAddressPairing,
                fontSize = 12.sp,
                contentPadding = PaddingValues(horizontal = 10.dp, vertical = 7.dp)
            )
            // 常驻“刷新”轻量入口：刷新期间展示转圈并禁用重复点击。
            WwmmGhostButton(
                text = "刷新",
                onClick = onRefresh,
                loading = refreshBusy,
                loadingText = "刷新中…",
                leadingIcon = if (refreshBusy) null else Icons.Filled.Refresh,
                tint = if (hasAccount) colors.primary else colors.textSecondary,
                fontSize = 12.sp,
                contentPadding = PaddingValues(horizontal = 8.dp, vertical = 7.dp)
            )
        }
        val message = refreshMessage
        if (!message.isNullOrBlank()) {
            Text(
                text = message,
                color = colors.textSecondary,
                fontSize = 11.sp,
                modifier = Modifier.padding(horizontal = 16.dp, vertical = 2.dp)
            )
        }
        if (devices.isEmpty()) {
            Column(
                modifier = Modifier
                    .fillMaxSize()
                    .verticalScroll(rememberScrollState())
                    .padding(horizontal = 16.dp, vertical = 12.dp),
                verticalArrangement = Arrangement.Center,
                horizontalAlignment = Alignment.CenterHorizontally
            ) {
                WwmmCard(modifier = Modifier.fillMaxWidth()) {
                    Column(
                        modifier = Modifier.fillMaxWidth(),
                        horizontalAlignment = Alignment.CenterHorizontally
                    ) {
                        OsIcon(os = null, size = 52.dp, iconSize = 28.dp)
                        Spacer(Modifier.height(12.dp))
                        if (!hasAccount) {
                            Text(
                                text = "暂无可控设备",
                                color = colors.textPrimary,
                                fontSize = 16.sp,
                                fontWeight = FontWeight.Bold
                            )
                            Spacer(Modifier.height(6.dp))
                            Text(
                                text = if (lanDiscoveryEnabled) {
                                    "正在局域网中搜索设备，你也可以登录账号同步远程设备，或直接按局域网地址配对。"
                                } else {
                                    "局域网自动发现已关闭。可登录账号同步远程设备，或开启局域网发现后配对。"
                                },
                                color = colors.textSecondary,
                                fontSize = 12.sp,
                                lineHeight = 18.sp
                            )
                            Spacer(Modifier.height(14.dp))
                            WwmmPrimaryButton(
                                text = "登录账号同步远程设备",
                                onClick = onOpenAuth,
                                modifier = Modifier.fillMaxWidth().height(42.dp),
                                fontSize = 13.sp
                            )
                            Spacer(Modifier.height(8.dp))
                            WwmmSecondaryButton(
                                text = "按局域网地址配对",
                                onClick = onOpenAddressPairing,
                                modifier = Modifier.fillMaxWidth().height(42.dp),
                                fontSize = 13.sp
                            )
                        } else {
                            Text(
                                text = "暂无同账号设备",
                                color = colors.textPrimary,
                                fontSize = 16.sp,
                                fontWeight = FontWeight.Bold
                            )
                            Spacer(Modifier.height(6.dp))
                            Text(
                                text = "请确认其他电脑已登录同一账号并开启接收，然后点击刷新。",
                                color = colors.textSecondary,
                                fontSize = 12.sp,
                                lineHeight = 18.sp
                            )
                            Spacer(Modifier.height(14.dp))
                            WwmmPrimaryButton(
                                text = "刷新设备列表",
                                onClick = onRefresh,
                                loading = refreshBusy,
                                loadingText = "刷新中…",
                                modifier = Modifier.fillMaxWidth().height(42.dp),
                                fontSize = 13.sp
                            )
                            Spacer(Modifier.height(8.dp))
                            WwmmSecondaryButton(
                                text = "按局域网地址配对",
                                onClick = onOpenAddressPairing,
                                modifier = Modifier.fillMaxWidth().height(42.dp),
                                fontSize = 13.sp
                            )
                        }
                    }
                }
            }
        } else {
            Column(
                modifier = Modifier
                    .fillMaxSize()
                    .verticalScroll(rememberScrollState())
                    .padding(horizontal = 12.dp, vertical = 4.dp),
                verticalArrangement = Arrangement.spacedBy(8.dp)
            ) {
                devices.forEach { device ->
                    DeviceCard(
                        device = device,
                        selected = expanded && device.publicKeyHex == selectedKey,
                        canViewOnly = device.canViewOnly(),
                        onClick = { onDeviceClick(device) },
                        onControl = { onControl(device) },
                        onViewOnly = { onViewOnly(device) }
                    )
                }
                Spacer(Modifier.height(8.dp))
            }
        }
    }
}

/** 单台融合设备卡片：OS 图标、名称、在线圆点、来源徽标与访问模式标签。 */
@Composable
private fun DeviceCard(
    device: MergedDevice,
    selected: Boolean,
    canViewOnly: Boolean,
    onClick: () -> Unit,
    onControl: () -> Unit,
    onViewOnly: () -> Unit
) {
    val colors = LocalWwmmColors.current
    val online = device.lanOnline || device.accountOnline
    WwmmCard(
        modifier = Modifier.fillMaxWidth(),
        selected = selected,
        onClick = onClick,
        contentPadding = 12.dp
    ) {
        Column(modifier = Modifier.fillMaxWidth()) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                OsIcon(os = device.os, size = 42.dp, iconSize = 22.dp)
                Spacer(Modifier.width(11.dp))
                Column(modifier = Modifier.weight(1f)) {
                    Row(verticalAlignment = Alignment.CenterVertically) {
                        StatusDot(online = online, size = 9.dp)
                        Spacer(Modifier.width(6.dp))
                        Text(
                            text = device.name,
                            color = if (online) colors.cardTitle else colors.textMuted,
                            fontSize = 14.sp,
                            fontWeight = FontWeight.Bold,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis,
                            modifier = Modifier.weight(1f, fill = false)
                        )
                    }
                    Spacer(Modifier.height(5.dp))
                    Row(
                        horizontalArrangement = Arrangement.spacedBy(6.dp),
                        verticalAlignment = Alignment.CenterVertically
                    ) {
                        SourceBadges(device)
                        if (device.accessMode.isNotBlank() && !device.needsLanPairing) {
                            AccessModeBadge(device.accessMode)
                        }
                    }
                }
            }
            if (device.needsLanPairing) {
                Spacer(Modifier.height(8.dp))
                Text(
                    text = "需要输入 8 位配对码完成局域网信任配对",
                    color = colors.relayBadgeFg,
                    fontSize = 11.sp
                )
                Spacer(Modifier.height(8.dp))
                WwmmDivider()
                Spacer(Modifier.height(8.dp))
                WwmmSecondaryButton(
                    text = "输入 8 位配对码",
                    onClick = onClick,
                    modifier = Modifier.fillMaxWidth().height(38.dp),
                    fontSize = 12.sp
                )
            } else if (device.canConnect || canViewOnly) {
                Spacer(Modifier.height(8.dp))
                WwmmDivider()
                Spacer(Modifier.height(8.dp))
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                    verticalAlignment = Alignment.CenterVertically
                ) {
                    if (canViewOnly) {
                        WwmmSecondaryButton(
                            text = "仅查看",
                            onClick = onViewOnly,
                            modifier = Modifier.weight(1f).height(38.dp),
                            fontSize = 12.sp
                        )
                    }
                    if (device.canConnect) {
                        // 远程控制按钮权重更大，视觉层级高于“仅查看”。
                        WwmmPrimaryButton(
                            text = "远程控制",
                            onClick = onControl,
                            modifier = Modifier
                                .weight(if (canViewOnly) 1.4f else 1f)
                                .height(38.dp),
                            fontSize = 12.sp
                        )
                    }
                }
            }
        }
    }
}

/** 融合来源徽标：局域网 + 账号同机 / 远程在线 / 局域网 · 待配对 / 离线。 */
@Composable
private fun SourceBadges(device: MergedDevice) {
    val colors = LocalWwmmColors.current
    Row(horizontalArrangement = Arrangement.spacedBy(5.dp)) {
        when {
            device.isDualChannel -> {
                WwmmBadge("局域网", colors.lanBadgeBg, colors.lanBadgeFg)
                WwmmBadge("账号同机", colors.p2pBadgeBg, colors.p2pBadgeFg)
            }
            device.lanOnline && device.lanPaired -> {
                WwmmBadge("局域网", colors.lanBadgeBg, colors.lanBadgeFg)
            }
            device.lanOnline && device.needsLanPairing -> {
                WwmmBadge("局域网 · 待配对", colors.badgeStatus, colors.textSecondary)
            }
            device.accountOnline -> {
                WwmmBadge("远程在线", colors.p2pBadgeBg, colors.p2pBadgeFg)
            }
            else -> {
                WwmmBadge("离线", colors.badgeStatus, colors.textMuted)
            }
        }
    }
}

/** 折叠屏展开态右侧设备详情与主控面板。 */
@Composable
private fun DeviceDetailPanel(
    container: AppContainer,
    device: MergedDevice?,
    onConnect: (MergedDevice, Boolean) -> Unit,
    onOpenPairing: (MergedDevice) -> Unit,
    modifier: Modifier = Modifier
) {
    val colors = LocalWwmmColors.current
    val scope = rememberCoroutineScope()
    val identity by container.identityStore.state.collectAsStateWithLifecycle()
    val prefs = identity.preferences

    if (device == null) {
        Box(modifier = modifier, contentAlignment = Alignment.Center) {
            Column(horizontalAlignment = Alignment.CenterHorizontally) {
                OsIcon(os = null, size = 56.dp, iconSize = 30.dp)
                Spacer(Modifier.height(12.dp))
                Text(
                    text = "选择左侧设备查看详情",
                    color = colors.textSecondary,
                    fontSize = 14.sp
                )
            }
        }
        return
    }

    val online = device.lanOnline || device.accountOnline
    val canViewOnly = device.canViewOnly()
    val viewOnlyLocked = device.lanDevice?.desktop == DesktopAccess.VIEW_ONLY &&
        !device.accountOnline

    Column(
        modifier = modifier
            .verticalScroll(rememberScrollState())
            .padding(horizontal = 20.dp, vertical = 18.dp)
    ) {
        // 设备头部
        Row(verticalAlignment = Alignment.CenterVertically) {
            OsIcon(os = device.os, size = 56.dp, iconSize = 30.dp)
            Spacer(Modifier.width(14.dp))
            Column(modifier = Modifier.weight(1f)) {
                Row(verticalAlignment = Alignment.CenterVertically) {
                    StatusDot(online = online, size = 10.dp)
                    Spacer(Modifier.width(7.dp))
                    Text(
                        text = device.name,
                        color = colors.textPrimary,
                        fontSize = 22.sp,
                        fontWeight = FontWeight.Bold,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis
                    )
                }
                Spacer(Modifier.height(7.dp))
                Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    SourceBadges(device)
                    if (device.accessMode.isNotBlank() && !device.needsLanPairing) {
                        AccessModeBadge(device.accessMode)
                    }
                }
            }
        }
        Spacer(Modifier.height(16.dp))

        // 连接选路说明
        WwmmCard(modifier = Modifier.fillMaxWidth()) {
            Column(modifier = Modifier.fillMaxWidth()) {
                Text(
                    text = "连接方式",
                    color = colors.textPrimary,
                    fontSize = 13.sp,
                    fontWeight = FontWeight.SemiBold
                )
                Spacer(Modifier.height(5.dp))
                Text(
                    text = "优先局域网，不通自动切互联网",
                    color = colors.lanBadgeFg,
                    fontSize = 13.sp,
                    fontWeight = FontWeight.Medium
                )
                Spacer(Modifier.height(4.dp))
                Text(
                    text = when {
                        device.isDualChannel -> "当前同时发现局域网与账号远程通道，将优先走局域网直连。"
                        device.lanOnline && device.lanPaired -> "当前设备在局域网内且已配对，将直接建立加密直连。"
                        device.lanOnline && !device.lanPaired -> "当前设备在局域网内但尚未配对，需要先输入 8 位配对码。"
                        device.accountOnline -> "当前未发现局域网直连通道，将通过互联网自动选择 P2P 直连或加密中继。"
                        else -> "设备当前离线，请确认对端电脑已开机并开启接收。"
                    },
                    color = colors.textSecondary,
                    fontSize = 12.sp,
                    lineHeight = 17.sp
                )
                Spacer(Modifier.height(8.dp))
                Row(
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(8.dp)
                ) {
                    Text(
                        text = "当前访问验证模式",
                        color = colors.textSecondary,
                        fontSize = 12.sp
                    )
                    AccessModeBadge(
                        mode = if (device.needsLanPairing) "" else device.accessMode.ifBlank { "direct" }
                    )
                }
            }
        }
        Spacer(Modifier.height(12.dp))

        // 连接前快捷偏好
        SectionTitle("连接前快捷偏好")
        Spacer(Modifier.height(8.dp))
        WwmmCard(modifier = Modifier.fillMaxWidth()) {
            Column(modifier = Modifier.fillMaxWidth()) {
                SettingRow(
                    title = "自动开启声音",
                    subtitle = "会话建立后自动接收远端系统音频",
                    trailing = {
                        Switch(
                            checked = prefs.autoAudio,
                            onCheckedChange = { enabled ->
                                scope.launch {
                                    container.updatePreferences { it.copy(autoAudio = enabled) }
                                }
                            },
                            colors = detailSwitchColors()
                        )
                    }
                )
                SettingRow(
                    title = "剪贴板同步",
                    subtitle = "自动同步远端与本机文字剪贴板",
                    trailing = {
                        Switch(
                            checked = prefs.autoClipboard,
                            onCheckedChange = { enabled ->
                                scope.launch {
                                    container.updatePreferences { it.copy(autoClipboard = enabled) }
                                }
                            },
                            colors = detailSwitchColors()
                        )
                    }
                )
                Spacer(Modifier.height(6.dp))
                Text(
                    text = "默认触控模式",
                    color = colors.textPrimary,
                    fontSize = 13.sp,
                    fontWeight = FontWeight.Medium
                )
                Spacer(Modifier.height(6.dp))
                SegmentedOptions(
                    options = listOf("虚拟触控板", "触屏直点"),
                    selectedIndex = if (prefs.defaultTouchMode == TouchMode.DIRECT_TOUCH) 1 else 0,
                    onSelect = { index ->
                        val mode = if (index == 1) TouchMode.DIRECT_TOUCH else TouchMode.TRACKPAD
                        scope.launch {
                            container.updatePreferences { it.copy(defaultTouchMode = mode) }
                            container.remoteSessionController.setTouchMode(mode)
                        }
                    },
                    modifier = Modifier.fillMaxWidth()
                )
                Spacer(Modifier.height(10.dp))
                Text(
                    text = "目标画质与帧率",
                    color = colors.textPrimary,
                    fontSize = 13.sp,
                    fontWeight = FontWeight.Medium
                )
                Spacer(Modifier.height(6.dp))
                SegmentedOptions(
                    options = listOf("720p", "1080p", "1440p", "4K"),
                    selectedIndex = when (prefs.preferredQuality) {
                        VideoQuality.HD -> 0
                        VideoQuality.FULL_HD -> 1
                        VideoQuality.QHD -> 2
                        VideoQuality.UHD -> 3
                    },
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
                    },
                    modifier = Modifier.fillMaxWidth()
                )
                Spacer(Modifier.height(6.dp))
                SegmentedOptions(
                    options = listOf("30 fps", "60 fps", "120 fps"),
                    selectedIndex = when (prefs.preferredFps) {
                        30 -> 0
                        120 -> 2
                        else -> 1
                    },
                    onSelect = { index ->
                        val fps = when (index) {
                            0 -> 30
                            2 -> 120
                            else -> 60
                        }
                        scope.launch {
                            container.updatePreferences { it.copy(preferredFps = fps) }
                        }
                    },
                    modifier = Modifier.fillMaxWidth()
                )
            }
        }
        Spacer(Modifier.height(16.dp))

        // 主操作按钮
        if (device.needsLanPairing) {
            WwmmPrimaryButton(
                text = "输入 8 位配对码",
                onClick = { onOpenPairing(device) },
                modifier = Modifier.fillMaxWidth().height(48.dp),
                fontSize = 15.sp
            )
        } else {
            if (viewOnlyLocked) {
                Text(
                    text = "该设备当前仅允许观看桌面。",
                    color = colors.relayBadgeFg,
                    fontSize = 12.sp,
                    modifier = Modifier.padding(bottom = 8.dp)
                )
            }
            if (!online) {
                Text(
                    text = "设备当前离线，无法发起远程连接。",
                    color = colors.textMuted,
                    fontSize = 12.sp,
                    modifier = Modifier.padding(bottom = 8.dp)
                )
            }
            WwmmPrimaryButton(
                text = "开始远程控制",
                onClick = { onConnect(device, false) },
                enabled = device.canConnect,
                modifier = Modifier.fillMaxWidth().height(50.dp),
                fontSize = 15.sp
            )
            Spacer(Modifier.height(10.dp))
            WwmmSecondaryButton(
                text = "仅观看桌面",
                onClick = { onConnect(device, true) },
                enabled = canViewOnly,
                modifier = Modifier.fillMaxWidth().height(46.dp),
                fontSize = 14.sp
            )
        }
        Spacer(Modifier.height(12.dp))
        OutlineBox(modifier = Modifier.fillMaxWidth()) {
            Text(
                text = "端到端加密连接。会话建立过程中可能需要输入对端访问密码或等待对端确认。",
                color = colors.textSecondary,
                fontSize = 11.sp,
                lineHeight = 16.sp
            )
        }
    }
}

@Composable
private fun detailSwitchColors() = SwitchDefaults.colors(
    checkedThumbColor = LocalWwmmColors.current.switchThumb,
    checkedTrackColor = LocalWwmmColors.current.buttonPrimary,
    uncheckedThumbColor = LocalWwmmColors.current.textSecondary,
    uncheckedTrackColor = LocalWwmmColors.current.border,
    uncheckedBorderColor = LocalWwmmColors.current.border
)
