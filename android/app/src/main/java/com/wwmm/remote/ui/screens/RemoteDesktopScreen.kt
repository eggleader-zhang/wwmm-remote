package com.wwmm.remote.ui.screens

import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import androidx.activity.compose.BackHandler
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.slideInHorizontally
import androidx.compose.animation.slideOutHorizontally
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.focusable
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.SnackbarHost
import androidx.compose.material3.SnackbarHostState
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clipToBounds
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.graphics.Color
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
import com.wwmm.remote.ui.foldable.DevicePosture
import com.wwmm.remote.ui.foldable.tabletopHingeBottomFraction
import com.wwmm.remote.ui.input.AndroidKeyMapper
import com.wwmm.remote.ui.input.RemotePointerState
import com.wwmm.remote.ui.input.RemoteZoomState
import com.wwmm.remote.ui.input.computeVideoViewport
import com.wwmm.remote.ui.input.detectRemoteViewerGestures
import com.wwmm.remote.ui.input.zoomedViewport
import com.wwmm.remote.ui.remote.FloatingControlBall
import com.wwmm.remote.ui.remote.RemoteConnectingOverlay
import com.wwmm.remote.ui.remote.RemoteControlCenterContent
import com.wwmm.remote.ui.remote.RemoteInterruptedView
import com.wwmm.remote.ui.remote.RemoteShortcutBar
import com.wwmm.remote.ui.remote.RouteMonitorPill
import com.wwmm.remote.ui.remote.TabletopHingeBar
import com.wwmm.remote.ui.remote.TabletopLowerConsole
import com.wwmm.remote.ui.remote.TextInputPanel
import com.wwmm.remote.ui.theme.LocalWwmmColors
import kotlinx.coroutines.launch
import kotlin.math.roundToInt

/**
 * 沉浸式远程桌面页面：
 * - 绑定共享 [RemoteSessionController]，SurfaceView 通过 SurfaceHolder.Callback 热切换输出面；
 * - 直板/展开态：全屏画面 + 手势输入 + 路径监控胶囊 + 悬浮球 + 控制中心抽屉 + 办公快捷键条；
 * - 半折悬停态（TabletopFoldable）：上半屏无遮挡画面，铰链安全带快捷条，下半屏“掌上笔记本”操控台；
 * - 覆盖 Connecting / WaitingApproval / PasswordRequired / Viewing / Interrupted 全状态。
 */
@Composable
fun RemoteDesktopScreen(
    container: AppContainer,
    posture: DevicePosture,
    onExit: () -> Unit
) {
    val colors = LocalWwmmColors.current
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    val controller = container.remoteSessionController
    val uiState by controller.uiState.collectAsStateWithLifecycle()
    val fileStatus by controller.fileStatus.collectAsStateWithLifecycle()
    val pointerState = remember(controller) { RemotePointerState(controller) }
    val zoomState = remember(controller) { RemoteZoomState() }
    val snackbarHostState = remember { SnackbarHostState() }
    val rootFocusRequester = remember { FocusRequester() }
    val clipboardManager = remember(context) {
        context.getSystemService(Context.CLIPBOARD_SERVICE) as? ClipboardManager
    }

    var rootSize by remember { mutableStateOf(IntSize.Zero) }
    var monitorExpanded by rememberSaveable { mutableStateOf(false) }
    var drawerOpen by rememberSaveable { mutableStateOf(false) }
    var imeInputVisible by rememberSaveable { mutableStateOf(false) }
    var sawActivePhase by remember { mutableStateOf(false) }

    fun showMessage(message: String) {
        if (message.isBlank()) return
        scope.launch {
            snackbarHostState.currentSnackbarData?.dismiss()
            snackbarHostState.showSnackbar(message)
        }
    }

    fun disconnectAndExit() {
        controller.disconnect()
        onExit()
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
    // 重新获取根焦点以接收外接硬件键盘事件；输入法输入面板打开时让出焦点。
    LaunchedEffect(uiState.phase, imeInputVisible) {
        if (uiState.phase == SessionPhase.Viewing && !imeInputVisible) {
            runCatching { rootFocusRequester.requestFocus() }
        }
    }

    BackHandler {
        if (drawerOpen) {
            drawerOpen = false
        } else {
            when (uiState.phase) {
                is SessionPhase.Viewing,
                is SessionPhase.Connecting,
                is SessionPhase.WaitingApproval,
                is SessionPhase.PasswordRequired -> disconnectAndExit()
                else -> onExit()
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
            controller.sendClipboardText(text)
            showMessage("已推送本机剪贴板到远端。")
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
                if (uiState.phase != SessionPhase.Viewing || imeInputVisible) return@onKeyEvent false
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
                    posture = posture,
                    pointerState = pointerState,
                    zoomState = zoomState,
                    monitorExpanded = monitorExpanded,
                    onToggleMonitor = { monitorExpanded = !monitorExpanded },
                    drawerOpen = drawerOpen,
                    onOpenDrawer = { drawerOpen = true },
                    onCloseDrawer = { drawerOpen = false },
                    imeInputVisible = imeInputVisible,
                    onToggleImeInput = { imeInputVisible = !imeInputVisible },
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
                    bottom = if (posture is DevicePosture.TabletopFoldable) 10.dp else 104.dp
                )
        )
    }
}

/**
 * 画面观看态内容：始终保持同一个 SurfaceView 节点（仅调整布局矩形），
 * 在直板 / 展开 / 半折悬停切换时避免销毁重建输出 Surface。
 */
@Composable
private fun DesktopViewingContent(
    container: AppContainer,
    controller: RemoteSessionController,
    uiState: RemoteSessionUiState,
    fileStatus: FileTransferStatus,
    posture: DevicePosture,
    pointerState: RemotePointerState,
    zoomState: RemoteZoomState,
    monitorExpanded: Boolean,
    onToggleMonitor: () -> Unit,
    drawerOpen: Boolean,
    onOpenDrawer: () -> Unit,
    onCloseDrawer: () -> Unit,
    imeInputVisible: Boolean,
    onToggleImeInput: () -> Unit,
    onDisconnect: () -> Unit,
    onPushClipboard: () -> Unit,
    rootSize: IntSize,
    onShowMessage: (String) -> Unit
) {
    val colors = LocalWwmmColors.current
    val density = LocalDensity.current
    val tabletop = posture as? DevicePosture.TabletopFoldable
    val isTabletop = tabletop != null
    var videoContainerSize by remember { mutableStateOf(IntSize.Zero) }

    val totalHeightDp: Dp = with(density) { rootSize.height.toDp() }
    val safeTotalHeight = if (totalHeightDp > 1.dp) totalHeightDp else 800.dp
    val upperHeight = if (tabletop != null) {
        safeTotalHeight * tabletop.hingeTopFraction
    } else null
    val creaseHeight: Dp = if (tabletop != null) {
        val bottomFraction = tabletopHingeBottomFraction(tabletop)
        val diff = (bottomFraction - tabletop.hingeTopFraction).coerceAtLeast(0.008f)
        (safeTotalHeight * diff).coerceAtLeast(4.dp)
    } else 0.dp

    val baseViewport = computeVideoViewport(
        containerWidth = videoContainerSize.width.toFloat(),
        containerHeight = videoContainerSize.height.toFloat(),
        videoWidth = uiState.videoWidth,
        videoHeight = uiState.videoHeight
    )
    val effectiveViewport = if (isTabletop) {
        baseViewport
    } else {
        zoomedViewport(
            base = baseViewport,
            containerWidth = videoContainerSize.width.toFloat(),
            containerHeight = videoContainerSize.height.toFloat(),
            zoom = zoomState.zoom,
            panX = zoomState.pan.x,
            panY = zoomState.pan.y
        )
    }
    val viewportState = rememberUpdatedState(effectiveViewport)
    val drawerWidthPx = if (rootSize.width > 0) {
        (rootSize.width * 0.86f).coerceAtMost(with(density) { 340.dp.toPx() })
    } else {
        with(density) { 332.dp.toPx() }
    }
    val drawerWidthDp = with(density) { drawerWidthPx.toDp() }

    Box(modifier = Modifier.fillMaxSize()) {
        // ==================== 远程画面区域（始终保持同一 SurfaceView 节点） ====================
        Box(
            modifier = Modifier
                .then(
                    if (upperHeight != null) {
                        Modifier
                            .fillMaxWidth()
                            .height(upperHeight)
                            .align(Alignment.TopCenter)
                    } else {
                        Modifier.fillMaxSize()
                    }
                )
                .clipToBounds()
                .background(Color.Black)
                .onSizeChanged { videoContainerSize = it }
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
                        .width(widthDp)
                        .height(heightDp)
                ) {
                    RemoteVideoSurface(
                        controller = controller,
                        modifier = Modifier.fillMaxSize()
                    )
                }
            }
        }

        // ==================== 普通模式：全屏手势输入层 ====================
        if (!isTabletop) {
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
        }

        // ==================== 半折悬停模式：铰链安全带 + 下半屏操控台 ====================
        if (tabletop != null && upperHeight != null) {
            Column(modifier = Modifier.fillMaxSize()) {
                Spacer(Modifier.height(upperHeight))
                // 折痕避让安全带：不放置可交互控件，避免误触与遮挡。
                Box(
                    modifier = Modifier
                        .fillMaxWidth()
                        .height(creaseHeight)
                        .background(colors.surfaceElevated.copy(alpha = 0.55f))
                )
                TabletopHingeBar(
                    controller = controller,
                    uiState = uiState,
                    monitorExpanded = monitorExpanded,
                    onToggleMonitor = onToggleMonitor,
                    onDisconnect = onDisconnect
                )
                TabletopLowerConsole(
                    controller = controller,
                    pointerState = pointerState,
                    uiState = uiState,
                    fileStatus = fileStatus,
                    onResetView = {
                        zoomState.reset()
                        pointerState.resetVirtualPointer()
                    },
                    onPushClipboard = onPushClipboard,
                    modifier = Modifier
                        .weight(1f)
                        .fillMaxWidth()
                        .navigationBarsPadding()
                )
            }
        }

        // ==================== 左上角三类路径监控胶囊 ====================
        RouteMonitorPill(
            stats = uiState.stats,
            expanded = monitorExpanded,
            onToggle = onToggleMonitor,
            modifier = Modifier
                .align(Alignment.TopStart)
                .statusBarsPadding()
                .padding(start = 12.dp, top = 10.dp)
        )

        // ==================== 普通模式悬浮球 / 快捷条 / 控制中心抽屉 ====================
        if (!isTabletop) {
            FloatingControlBall(
                containerSize = rootSize,
                onClick = {
                    if (drawerOpen) onCloseDrawer() else onOpenDrawer()
                },
                modifier = Modifier.fillMaxSize(),
                rightInsetPx = if (drawerOpen) drawerWidthPx else 0f
            )
            Column(
                modifier = Modifier
                    .align(Alignment.BottomCenter)
                    .fillMaxWidth()
                    .navigationBarsPadding()
                    .padding(horizontal = 8.dp, vertical = 6.dp),
                horizontalAlignment = Alignment.CenterHorizontally
            ) {
                if (imeInputVisible) {
                    TextInputPanel(
                        pointerState = pointerState,
                        onClose = onToggleImeInput,
                        modifier = Modifier
                            .fillMaxWidth()
                            .widthIn(max = 640.dp)
                    )
                    Spacer(Modifier.height(6.dp))
                }
                RemoteShortcutBar(
                    pointerState = pointerState,
                    keyboardInputVisible = imeInputVisible,
                    onToggleKeyboardInput = onToggleImeInput,
                    modifier = Modifier
                        .fillMaxWidth()
                        .widthIn(max = 720.dp)
                )
            }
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
                        onResetView = {
                            zoomState.reset()
                            pointerState.resetVirtualPointer()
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
