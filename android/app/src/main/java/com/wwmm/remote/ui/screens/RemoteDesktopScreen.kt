package com.wwmm.remote.ui.screens

import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import androidx.activity.compose.BackHandler
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.slideInHorizontally
import androidx.compose.animation.slideOutHorizontally
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.focusable
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.WindowInsetsSides
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.only
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawing
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.windowInsetsPadding
import androidx.compose.foundation.layout.wrapContentSize
import androidx.compose.material3.SnackbarHost
import androidx.compose.material3.SnackbarHostState
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.saveable.listSaver
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clipToBounds
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.input.key.onKeyEvent
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.layout.onSizeChanged
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.IntSize
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.viewinterop.AndroidView
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.wwmm.remote.AppContainer
import com.wwmm.remote.core.FileTransferStatus
import com.wwmm.remote.core.HidKeys
import com.wwmm.remote.core.RemoteSessionController
import com.wwmm.remote.core.RemoteSessionUiState
import com.wwmm.remote.core.SessionNotice
import com.wwmm.remote.core.SessionPhase
import com.wwmm.remote.ui.dialogs.AccessPasswordDialog
import com.wwmm.remote.ui.dialogs.BusyTakeoverDialog
import com.wwmm.remote.ui.foldable.DevicePosture
import com.wwmm.remote.ui.foldable.LocalIsHalfOpenedAny
import com.wwmm.remote.ui.foldable.computeWideFoldableCompact
import com.wwmm.remote.ui.input.AndroidKeyMapper
import com.wwmm.remote.ui.input.NormalizedPoint
import com.wwmm.remote.ui.input.RemotePointerState
import com.wwmm.remote.ui.input.RemoteZoomState
import com.wwmm.remote.ui.input.computeVideoViewport
import com.wwmm.remote.ui.input.detectRemoteViewerGestures
import com.wwmm.remote.ui.input.zoomedViewport
import com.wwmm.remote.ui.remote.BottomConsoleMode
import com.wwmm.remote.ui.remote.BottomConsoleTopBar
import com.wwmm.remote.ui.remote.MacKeyboardPanel
import com.wwmm.remote.ui.remote.MultiTouchTrackpadPanel
import com.wwmm.remote.ui.remote.OppoConsolePalette
import com.wwmm.remote.ui.remote.OppoFloatingDock
import com.wwmm.remote.ui.remote.PhoneImePanel
import com.wwmm.remote.ui.remote.RemoteConnectingOverlay
import com.wwmm.remote.ui.remote.RemoteControlCenterContent
import com.wwmm.remote.ui.remote.RemoteInterruptedView
import com.wwmm.remote.ui.remote.RouteMonitorPill
import com.wwmm.remote.ui.remote.ShortcutGridPanel
import com.wwmm.remote.ui.remote.VirtualMouseOverlay
import com.wwmm.remote.ui.theme.LocalWwmmColors
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlin.math.roundToInt

/**
 * 沉浸式远程桌面页面：
 * - 绑定共享 [RemoteSessionController]，SurfaceView 通过 SurfaceHolder.Callback 热切换输出面；
 * - 无论直板机横/竖屏、折叠屏展开态还是弯折悬停态，统一采用 OPPO 风格全屏交互：
 *   全屏画面 + 左上角路径监控胶囊 + 右下角可拖动悬浮胶囊 Dock + 可选拟物鼠标 + 右侧控制中心抽屉；
 *   打开底部面板时上方画面自适应缩小，使用同一布局树动态调整高度，零断连重建 SurfaceView；
 * - 折叠屏弯折稳定约 300ms 后自动弹出下半屏面板（默认电脑键盘，记住上次模式）；
 * - 覆盖 Connecting / WaitingApproval / PasswordRequired / Viewing / Interrupted 全状态。
 */
@Composable
fun RemoteDesktopScreen(
    container: AppContainer,
    posture: DevicePosture,
    onExit: () -> Unit,
    foldHalfOpened: Boolean = false
) {
    val colors = LocalWwmmColors.current
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    val controller = container.remoteSessionController
    val uiState by controller.uiState.collectAsStateWithLifecycle()
    val identity by container.identityStore.state.collectAsStateWithLifecycle()
    val fileStatus by controller.fileStatus.collectAsStateWithLifecycle()
    // Activity 因系统配置重建时仅保留落点，绝不恢复按下状态。
    fun pointerAt(point: NormalizedPoint) =
        RemotePointerState(controller, point) { container.identityStore.snapshot().preferences }
    val pointerState = rememberSaveable(
        controller,
        saver = listSaver(
            save = { listOf(it.x, it.y) },
            restore = { pointerAt(NormalizedPoint(it[0], it[1])) }
        )
    ) { pointerAt(NormalizedPoint.Center) }
    LaunchedEffect(uiState.phase) {
        if (uiState.phase != SessionPhase.Viewing) pointerState.clearHeldInput()
    }
    val zoomState = remember(controller) { RemoteZoomState() }
    val snackbarHostState = remember { SnackbarHostState() }
    val rootFocusRequester = remember { FocusRequester() }
    val clipboardManager = remember(context) {
        context.getSystemService(Context.CLIPBOARD_SERVICE) as? ClipboardManager
    }
    val localHalfOpened = LocalIsHalfOpenedAny.current
    val isHalfOpened = foldHalfOpened || localHalfOpened

    var rootSize by remember { mutableStateOf(IntSize.Zero) }
    var monitorExpanded by rememberSaveable { mutableStateOf(false) }
    var drawerOpen by rememberSaveable { mutableStateOf(false) }
    var bottomPanelOpen by rememberSaveable { mutableStateOf(false) }
    // 记住用户上次选择的底部面板模式，默认“电脑键盘”。
    var bottomModeName by rememberSaveable {
        mutableStateOf(BottomConsoleMode.COMPUTER_KEYBOARD.name)
    }
    val bottomMode = remember(bottomModeName) {
        runCatching { BottomConsoleMode.valueOf(bottomModeName) }
            .getOrDefault(BottomConsoleMode.COMPUTER_KEYBOARD)
    }
    var mouseEnabled by rememberSaveable { mutableStateOf(false) }
    // 本次弯折持续期间用户是否已手动收起面板；收起后不再自动强制弹出，展开后重置。
    var collapsedDuringBend by rememberSaveable { mutableStateOf(false) }
    var sawActivePhase by remember { mutableStateOf(false) }

    val phoneKeyboardActive = bottomPanelOpen && bottomMode == BottomConsoleMode.PHONE_KEYBOARD

    fun showMessage(message: String) {
        if (message.isBlank()) return
        scope.launch {
            snackbarHostState.currentSnackbarData?.dismiss()
            snackbarHostState.showSnackbar(message)
        }
    }

    fun cancelBusyAndExit() {
        controller.cancelBusyConfirm()
        onExit()
    }

    fun disconnectAndExit() {
        controller.disconnect()
        onExit()
    }

    /** 切换底部面板模式：切换到触控板时强制关闭并隐藏悬浮拟物鼠标。 */
    fun selectBottomMode(mode: BottomConsoleMode) {
        bottomModeName = mode.name
        if (mode == BottomConsoleMode.TRACKPAD) {
            mouseEnabled = false
        }
    }

    /** 打开底部面板并按需切换模式。 */
    fun openBottomPanel(mode: BottomConsoleMode? = null) {
        if (mode != null) selectBottomMode(mode)
        bottomPanelOpen = true
        if (bottomMode == BottomConsoleMode.TRACKPAD) mouseEnabled = false
    }

    /** 收起底部面板；弯折期间记录手动收起以抑制反复自动弹出。 */
    fun collapseBottomPanel(manual: Boolean = true) {
        bottomPanelOpen = false
        if (manual && isHalfOpened) collapsedDuringBend = true
    }

    /** 胶囊按钮语义：同模式已打开则收起，否则打开并切到该模式。 */
    fun toggleBottomPanelForMode(mode: BottomConsoleMode) {
        if (bottomPanelOpen && bottomMode == mode) {
            collapseBottomPanel(manual = true)
        } else {
            openBottomPanel(mode)
        }
    }

    /** 鼠标开关：触控板模式强制关闭拟物鼠标；开启鼠标时退出触控板模式确保鼠标可见。 */
    fun toggleMouseOverlay() {
        if (!mouseEnabled && bottomMode == BottomConsoleMode.TRACKPAD) {
            if (bottomPanelOpen && !isHalfOpened) collapseBottomPanel()
            selectBottomMode(BottomConsoleMode.COMPUTER_KEYBOARD)
        }
        mouseEnabled = !mouseEnabled
    }

    // 收到远端剪贴板文本时安全写入 Android 系统剪贴板。
    LaunchedEffect(controller) {
        controller.clipboardText.collect { text ->
            runCatching {
                clipboardManager?.setPrimaryClip(
                    ClipData.newPlainText("WWMM Remote", text)
                )
            }
            showMessage("已接收远端剪贴板内容。")
        }
    }
    // 会话提示与文件传输通知统一以 Snackbar 轻提示。
    LaunchedEffect(controller) {
        controller.notices.collect { notice ->
            when (notice) {
                is SessionNotice.Info -> showMessage(notice.message)
                is SessionNotice.FileTransfer -> showMessage(notice.status.notice)
                is SessionNotice.ClipboardReceived -> Unit // 已由 clipboardText 流程提示
            }
        }
    }
    // 用户主动断开回到 Idle 后自动退出查看页。
    LaunchedEffect(uiState.phase) {
        if (uiState.phase != SessionPhase.Idle) {
            sawActivePhase = true
        } else if (sawActivePhase) {
            onExit()
        }
    }
    // 折叠屏弯折保持稳定约 300ms 后自动弹出下半屏面板；展开后重置手动收起标记。
    LaunchedEffect(isHalfOpened, uiState.phase) {
        if (isHalfOpened) {
            if (uiState.phase == SessionPhase.Viewing) {
                delay(300)
                if (isHalfOpened && uiState.phase == SessionPhase.Viewing && !collapsedDuringBend) {
                    bottomPanelOpen = true
                    if (bottomMode == BottomConsoleMode.TRACKPAD) mouseEnabled = false
                }
            }
        } else {
            collapsedDuringBend = false
        }
    }
    // 重新获取根焦点以接收外接硬件键盘事件；系统输入法面板打开时让出焦点。
    LaunchedEffect(uiState.phase, phoneKeyboardActive) {
        if (uiState.phase == SessionPhase.Viewing && !phoneKeyboardActive) {
            runCatching { rootFocusRequester.requestFocus() }
        }
    }

    BackHandler {
        when {
            uiState.phase == SessionPhase.Viewing && drawerOpen -> drawerOpen = false
            uiState.phase == SessionPhase.Viewing && bottomPanelOpen -> collapseBottomPanel(manual = true)
            else -> {
                when (uiState.phase) {
                    is SessionPhase.BusyConfirm -> cancelBusyAndExit()
                    is SessionPhase.Viewing,
                    is SessionPhase.Connecting,
                    is SessionPhase.WaitingApproval,
                    is SessionPhase.PasswordRequired -> disconnectAndExit()
                    else -> onExit()
                }
            }
        }
    }

    fun pushLocalClipboard() {
        val text = runCatching {
            val clip = clipboardManager?.primaryClip
            if (clip == null || clip.itemCount == 0) {
                null
            } else {
                clip.getItemAt(0).coerceToText(context)?.toString()
            }
        }.getOrNull()
        if (text.isNullOrEmpty()) {
            showMessage("本机剪贴板为空，无法推送。")
            return
        }
        scope.launch {
            if (controller.sendClipboardText(text)) {
                showMessage("已推送本机剪贴板到远端。")
            }
        }
    }

    Box(
        modifier = Modifier
            .fillMaxSize()
            .background(colors.windowBg)
            .onSizeChanged { rootSize = it }
            .focusRequester(rootFocusRequester)
            .focusable()
            .onKeyEvent { event ->
                if (uiState.phase != SessionPhase.Viewing || phoneKeyboardActive) {
                    return@onKeyEvent false
                }
                val native = event.nativeKeyEvent
                val action = native.action
                if (action != android.view.KeyEvent.ACTION_DOWN &&
                    action != android.view.KeyEvent.ACTION_UP
                ) {
                    return@onKeyEvent false
                }
                val usage = AndroidKeyMapper.hidUsageFor(native.keyCode) ?: return@onKeyEvent false
                val letter = AndroidKeyMapper.letterFor(native.keyCode)
                val rawMods = AndroidKeyMapper.modifiersFromMetaState(native.metaState)
                val modBit = HidKeys.modifierBit(usage)
                val mods = if (modBit != 0) rawMods and modBit.inv() else rawMods
                val down = action == android.view.KeyEvent.ACTION_DOWN
                scope.launch { controller.sendKey(down, usage, letter, mods) }
                true
            }
    ) {
        when (val phase = uiState.phase) {
            SessionPhase.Idle,
            SessionPhase.Connecting -> {
                RemoteConnectingOverlay(
                    deviceName = uiState.deviceName,
                    waitingApproval = false,
                    onCancel = {
                        if (phase != SessionPhase.Idle) controller.disconnect()
                        onExit()
                    }
                )
            }
            SessionPhase.WaitingApproval -> {
                RemoteConnectingOverlay(
                    deviceName = uiState.deviceName,
                    waitingApproval = true,
                    onCancel = { disconnectAndExit() }
                )
            }
            is SessionPhase.BusyConfirm -> {
                Box(Modifier.fillMaxSize().background(colors.windowBg))
                BusyTakeoverDialog(
                    deviceName = phase.deviceName,
                    holderName = phase.holderName,
                    onConfirm = controller::confirmForceConnect,
                    onCancel = ::cancelBusyAndExit
                )
            }
            is SessionPhase.PasswordRequired -> {
                Box(
                    modifier = Modifier
                        .fillMaxSize()
                        .background(colors.windowBg),
                    contentAlignment = Alignment.Center
                ) {
                    Text(
                        text = "需要访问验证",
                        color = colors.textSecondary,
                        fontSize = 14.sp
                    )
                }
                AccessPasswordDialog(
                    deviceName = uiState.deviceName,
                    mode = phase.mode,
                    retryAfterError = phase.retryAfterError,
                    onSubmit = { secret, remember ->
                        controller.submitAccessPassword(secret, remember)
                    },
                    onCancel = { disconnectAndExit() }
                )
            }
            SessionPhase.Viewing -> {
                DesktopViewingContent(
                    container = container,
                    controller = controller,
                    uiState = uiState,
                    fileStatus = fileStatus,
                    naturalScroll = identity.preferences.naturalScroll,
                    onNaturalScrollChange = { enabled ->
                        scope.launch { container.updatePreferences { it.copy(naturalScroll = enabled) } }
                    },
                    posture = posture,
                    pointerState = pointerState,
                    zoomState = zoomState,
                    monitorExpanded = monitorExpanded,
                    onToggleMonitor = { monitorExpanded = !monitorExpanded },
                    drawerOpen = drawerOpen,
                    onOpenDrawer = { drawerOpen = true },
                    onCloseDrawer = { drawerOpen = false },
                    bottomPanelOpen = bottomPanelOpen,
                    bottomMode = bottomMode,
                    onSelectBottomMode = { selectBottomMode(it) },
                    onCollapseBottomPanel = { collapseBottomPanel(manual = true) },
                    onToggleKeyboardDock = { toggleBottomPanelForMode(BottomConsoleMode.COMPUTER_KEYBOARD) },
                    onToggleTrackpadDock = { toggleBottomPanelForMode(BottomConsoleMode.TRACKPAD) },
                    mouseEnabled = mouseEnabled,
                    onToggleMouse = { toggleMouseOverlay() },
                    onDisconnect = { disconnectAndExit() },
                    onPushClipboard = { pushLocalClipboard() },
                    rootSize = rootSize,
                    onShowMessage = { showMessage(it) }
                )
            }
            is SessionPhase.Interrupted -> {
                RemoteInterruptedView(
                    reason = phase.reason,
                    canRetry = phase.canRetry,
                    onRetry = { controller.retry() },
                    onBack = {
                        controller.disconnect()
                        onExit()
                    }
                )
            }
        }

        SnackbarHost(
            hostState = snackbarHostState,
            modifier = Modifier
                .align(Alignment.BottomCenter)
                .navigationBarsPadding()
                .padding(
                    start = 16.dp,
                    end = 16.dp,
                    bottom = when {
                        bottomPanelOpen -> 300.dp
                        posture is DevicePosture.TabletopFoldable -> 10.dp
                        else -> 104.dp
                    }
                )
        )
    }
}

/**
 * 画面观看态内容：
 * 始终保持同一个顶部画面容器与 SurfaceView 节点，仅通过 Column 动态调整底部面板可见性/高度，
 * 在直板、展开、弯折悬停与底部面板开关切换时避免销毁重建输出 Surface（零断连）。
 */
@Composable
private fun DesktopViewingContent(
    container: AppContainer,
    controller: RemoteSessionController,
    uiState: RemoteSessionUiState,
    fileStatus: FileTransferStatus,
    naturalScroll: Boolean,
    onNaturalScrollChange: (Boolean) -> Unit,
    posture: DevicePosture,
    pointerState: RemotePointerState,
    zoomState: RemoteZoomState,
    monitorExpanded: Boolean,
    onToggleMonitor: () -> Unit,
    drawerOpen: Boolean,
    onOpenDrawer: () -> Unit,
    onCloseDrawer: () -> Unit,
    bottomPanelOpen: Boolean,
    bottomMode: BottomConsoleMode,
    onSelectBottomMode: (BottomConsoleMode) -> Unit,
    onCollapseBottomPanel: () -> Unit,
    onToggleKeyboardDock: () -> Unit,
    onToggleTrackpadDock: () -> Unit,
    mouseEnabled: Boolean,
    onToggleMouse: () -> Unit,
    onDisconnect: () -> Unit,
    onPushClipboard: () -> Unit,
    rootSize: IntSize,
    onShowMessage: (String) -> Unit
) {
    val colors = LocalWwmmColors.current
    val density = LocalDensity.current
    val scope = rememberCoroutineScope()
    val tabletop = posture as? DevicePosture.TabletopFoldable
    var videoAreaSize by remember { mutableStateOf(IntSize.Zero) }

    val rootWidthDp = if (rootSize.width > 0) with(density) { rootSize.width.toDp() } else 360.dp
    val rootHeightDp = if (rootSize.height > 0) with(density) { rootSize.height.toDp() } else 800.dp
    val tabletopLowerHeight = tabletop?.lowerHeightDp ?: 0f
    val wideCompact = computeWideFoldableCompact(
        widthDp = rootWidthDp.value,
        lowerHeightDp = tabletopLowerHeight,
        heightDp = rootHeightDp.value
    )
    // 底部面板高度：手机键盘模式收紧为顶栏 + 精简输入代理条，避免系统输入法弹出后挤压远控画面；
    // 弯折态贴合下半屏可用高度；宽屏矮高/横屏自动收窄；普通竖屏约占 42%。
    val panelHeight: Dp = when {
        bottomMode == BottomConsoleMode.PHONE_KEYBOARD -> 152.dp
        tabletop != null && tabletop.lowerHeightDp > 0f ->
            tabletop.lowerHeightDp.dp.coerceIn(170.dp, 340.dp)
        wideCompact || rootHeightDp < 480.dp ->
            (rootHeightDp * 0.5f).coerceIn(190.dp, 320.dp)
        else ->
            (rootHeightDp * 0.42f).coerceIn(260.dp, 340.dp)
    }
    val panelCompact = panelHeight < 300.dp

    val baseViewport = computeVideoViewport(
        containerWidth = videoAreaSize.width.toFloat(),
        containerHeight = videoAreaSize.height.toFloat(),
        videoWidth = uiState.videoWidth,
        videoHeight = uiState.videoHeight
    )
    val effectiveViewport = zoomedViewport(
        base = baseViewport,
        containerWidth = videoAreaSize.width.toFloat(),
        containerHeight = videoAreaSize.height.toFloat(),
        zoom = zoomState.zoom,
        panX = zoomState.pan.x,
        panY = zoomState.pan.y
    )
    val viewportState = rememberUpdatedState(effectiveViewport)
    val drawerWidthPx = if (rootSize.width > 0) {
        (rootSize.width * 0.86f).coerceAtMost(with(density) { 340.dp.toPx() })
    } else {
        with(density) { 332.dp.toPx() }
    }
    val drawerWidthDp = with(density) { drawerWidthPx.toDp() }

    Box(modifier = Modifier.fillMaxSize()) {
        Column(
            modifier = Modifier
                .fillMaxSize()
                .imePadding()
        ) {
            // ==================== 顶部画面区域（始终保持同一 SurfaceView 节点） ====================
            Box(
                modifier = Modifier
                    .weight(1f)
                    .fillMaxWidth()
                    .clipToBounds()
                    .background(Color.Black)
                    .onSizeChanged { videoAreaSize = it }
            ) {
                if (effectiveViewport.width > 0f && effectiveViewport.height > 0f) {
                    val widthDp = with(density) { effectiveViewport.width.toDp() }
                    val heightDp = with(density) { effectiveViewport.height.toDp() }
                    Box(
                        modifier = Modifier
                            .offset {
                                IntOffset(
                                    effectiveViewport.left.roundToInt(),
                                    effectiveViewport.top.roundToInt()
                                )
                            }
                            // 缩放后允许视频超出父容器，由外层裁切，坐标映射与画面使用同一视口。
                            .wrapContentSize(Alignment.TopStart, unbounded = true)
                            .width(widthDp)
                            .height(heightDp)
                    ) {
                        RemoteVideoSurface(
                            controller = controller,
                            modifier = Modifier.fillMaxSize()
                        )
                        LocalCursor(controller, pointerState)
                    }
                }

                // 全屏手势输入层（直板/展开/弯折统一可用）。
                Box(
                    modifier = Modifier
                        .fillMaxSize()
                        .pointerInput(uiState.touchMode) {
                            detectRemoteViewerGestures(
                                touchMode = uiState.touchMode,
                                pointerState = pointerState,
                                viewportState = viewportState,
                                zoomState = zoomState,
                                allowPinch = true
                            )
                        }
                )

                // 左上角路径监控胶囊。
                RouteMonitorPill(
                    stats = uiState.stats,
                    expanded = monitorExpanded,
                    onToggle = onToggleMonitor,
                    modifier = Modifier
                        .align(Alignment.TopStart)
                        .statusBarsPadding()
                        .padding(start = 12.dp, top = 10.dp)
                )

                // 只给悬浮控件预留系统导航区，避免三键导航挡住鼠标和触控板入口。
                val insets = if (bottomPanelOpen) {
                    WindowInsets.safeDrawing.only(WindowInsetsSides.Top + WindowInsetsSides.Horizontal)
                } else WindowInsets.safeDrawing
                BoxWithConstraints(Modifier.fillMaxSize().windowInsetsPadding(insets)) {
                    val controlsSize = IntSize(constraints.maxWidth, constraints.maxHeight)
                    // 可选半透明拟物鼠标：仅鼠标开关开启且非触控板模式显示。
                    if (mouseEnabled && bottomMode != BottomConsoleMode.TRACKPAD) {
                        VirtualMouseOverlay(
                            containerSize = controlsSize,
                            pointerState = pointerState,
                            modifier = Modifier.fillMaxSize()
                        )
                    }

                    // 右下角可拖动毛玻璃悬浮胶囊 Dock（控制中心抽屉展开时隐藏，由抽屉自身关闭按钮/返回键收起）。
                    if (!drawerOpen) {
                        OppoFloatingDock(
                            containerSize = controlsSize,
                            mouseEnabled = mouseEnabled,
                            keyboardActive = bottomPanelOpen && bottomMode == BottomConsoleMode.COMPUTER_KEYBOARD,
                            trackpadActive = bottomPanelOpen && bottomMode == BottomConsoleMode.TRACKPAD,
                            drawerOpen = drawerOpen,
                            onToggleMouse = onToggleMouse,
                            onToggleKeyboard = onToggleKeyboardDock,
                            onToggleTrackpad = onToggleTrackpadDock,
                            onToggleMore = { if (drawerOpen) onCloseDrawer() else onOpenDrawer() },
                            modifier = Modifier.fillMaxSize()
                        )
                    }
                }
            }

            // ==================== 底部统一控制台面板 ====================
            if (bottomPanelOpen) {
                Box(
                    modifier = Modifier
                        .fillMaxWidth()
                        .height(panelHeight)
                        .background(OppoConsolePalette.PanelBg)
                ) {
                    Column(
                        modifier = Modifier
                            .fillMaxSize()
                            .navigationBarsPadding()
                    ) {
                        BottomConsoleTopBar(
                            mode = bottomMode,
                            onSelectMode = onSelectBottomMode,
                            onArrowPress = { usage ->
                                scope.launch {
                                    pointerState.pressKeyWithMods(usage, null, 0)
                                }
                            },
                            onCollapse = onCollapseBottomPanel,
                            compact = panelCompact
                        )
                        Box(
                            modifier = Modifier
                                .weight(1f)
                                .fillMaxWidth()
                        ) {
                            when (bottomMode) {
                                BottomConsoleMode.COMPUTER_KEYBOARD -> MacKeyboardPanel(
                                    pointerState = pointerState,
                                    peerOs = uiState.peerOs,
                                    modifier = Modifier.fillMaxSize()
                                )
                                BottomConsoleMode.PHONE_KEYBOARD -> PhoneImePanel(
                                    pointerState = pointerState,
                                    modifier = Modifier.fillMaxSize()
                                )
                                BottomConsoleMode.TRACKPAD -> MultiTouchTrackpadPanel(
                                    pointerState = pointerState,
                                    peerOs = uiState.peerOs,
                                    onOpenShortcuts = {
                                        onSelectBottomMode(BottomConsoleMode.SHORTCUTS)
                                    },
                                    modifier = Modifier.fillMaxSize()
                                )
                                BottomConsoleMode.SHORTCUTS -> ShortcutGridPanel(
                                    pointerState = pointerState,
                                    peerOs = uiState.peerOs,
                                    modifier = Modifier.fillMaxSize()
                                )
                            }
                        }
                    }
                }
            }
        }

        // ==================== 右侧远程控制中心侧边栏抽屉（完整保留原有功能） ====================
        AnimatedVisibility(
            visible = drawerOpen,
            enter = slideInHorizontally(initialOffsetX = { it }),
            exit = slideOutHorizontally(targetOffsetX = { it }),
            modifier = Modifier.align(Alignment.CenterEnd)
        ) {
            Box(
                modifier = Modifier
                    .fillMaxHeight()
                    .width(drawerWidthDp)
                    .background(colors.surface)
                    .border(1.dp, colors.border)
                    .statusBarsPadding()
                    .navigationBarsPadding()
            ) {
                RemoteControlCenterContent(
                    controller = controller,
                    pointerState = pointerState,
                    uiState = uiState,
                    fileStatus = fileStatus,
                    naturalScroll = naturalScroll,
                    onNaturalScrollChange = onNaturalScrollChange,
                    onResetView = {
                        zoomState.reset()
                        onShowMessage("已复位画面缩放。")
                    },
                    onPushClipboard = onPushClipboard,
                    showDisconnect = true,
                    onDisconnect = onDisconnect,
                    onCloseHeader = onCloseDrawer,
                    modifier = Modifier.fillMaxSize()
                )
            }
        }
    }
}

/** 光标与视频共享缩放、平移和裁切范围。只在绘制阶段读取位置，避免逐帧重组视频。 */
@Composable
private fun LocalCursor(controller: RemoteSessionController, pointer: RemotePointerState) {
    val shape by controller.cursorShape.collectAsStateWithLifecycle()
    val cursor = shape ?: return
    val image = remember(cursor.image) { cursor.image.asImageBitmap() }
    Canvas(Modifier.fillMaxSize().clipToBounds()) {
        val scale = density * 1000f / cursor.scaleMilli
        val width = (image.width * scale).roundToInt().coerceAtLeast(1)
        val height = (image.height * scale).roundToInt().coerceAtLeast(1)
        val left = pointer.x * ((size.width - 1f) / NormalizedPoint.MAX) - cursor.hotX * scale
        val top = pointer.y * ((size.height - 1f) / NormalizedPoint.MAX) - cursor.hotY * scale
        drawImage(
            image = image,
            dstOffset = IntOffset(left.roundToInt(), top.roundToInt()),
            dstSize = IntSize(width, height)
        )
    }
}

/**
 * 远端视频输出 SurfaceView 封装：
 * 仅在 SurfaceHolder.Callback 中把新 Surface 热切换给共享控制器，
 * 不重建解码会话，折叠/旋转/展开过程中连接保持不断。
 */
@Composable
private fun RemoteVideoSurface(
    controller: RemoteSessionController,
    modifier: Modifier = Modifier
) {
    AndroidView(
        modifier = modifier,
        factory = { context ->
            android.view.SurfaceView(context).apply {
                holder.addCallback(object : android.view.SurfaceHolder.Callback {
                    override fun surfaceCreated(holder: android.view.SurfaceHolder) {
                        controller.setSurface(holder.surface)
                    }

                    override fun surfaceChanged(
                        holder: android.view.SurfaceHolder,
                        format: Int,
                        width: Int,
                        height: Int
                    ) {
                        controller.setSurface(holder.surface)
                    }

                    override fun surfaceDestroyed(holder: android.view.SurfaceHolder) {
                        controller.setSurface(null)
                    }
                })
            }
        }
    )
}
