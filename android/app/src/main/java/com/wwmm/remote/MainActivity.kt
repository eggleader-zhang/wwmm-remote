package com.wwmm.remote

import android.content.res.Configuration
import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.wwmm.remote.ui.components.SafetyAlertHost
import com.wwmm.remote.ui.dialogs.UpdateDialog
import com.wwmm.remote.ui.foldable.DevicePostureProvider
import com.wwmm.remote.ui.screens.AuthScreen
import com.wwmm.remote.ui.screens.HomeScreen
import com.wwmm.remote.ui.theme.WwmmTheme

/**
 * 应用主入口：承载双主题、折叠屏姿态监听与主导航（Home / Auth）。
 *
 * 与 [RemoteDesktopActivity] 共享同一 [AppContainer] 中的远控会话控制器；
 * 全局安全告警弹窗通过 [SafetyAlertHost] 在任意页面提示。
 */
class MainActivity : ComponentActivity() {
    // 记录系统配置：Activity 因 configChanges 不重建时，仍可在运行中响应 uiMode 深浅色切换。
    private var configurationState by mutableStateOf<Configuration?>(null)

    override fun onCreate(savedInstanceState: Bundle?) {
        enableEdgeToEdge()
        super.onCreate(savedInstanceState)
        configurationState = Configuration(resources.configuration)
        val container = AppContainer.get(applicationContext)
        setContent {
            // 以实时配置为准，同时保留 isSystemInDarkTheme() 作为兜底。
            val darkTheme = configurationState?.isNightMode() ?: isSystemInDarkTheme()
            WwmmTheme(darkTheme = darkTheme) {
                Box(modifier = Modifier.fillMaxSize()) {
                    MainNavigation(container)
                    SafetyAlertHost(container)
                }
            }
        }
    }

    override fun onConfigurationChanged(newConfig: Configuration) {
        super.onConfigurationChanged(newConfig)
        configurationState = Configuration(newConfig)
    }
}

/** 判断系统配置是否处于深色模式。 */
private fun Configuration.isNightMode(): Boolean =
    (uiMode and Configuration.UI_MODE_NIGHT_MASK) == Configuration.UI_MODE_NIGHT_YES

@Composable
private fun MainNavigation(container: AppContainer) {
    val context = LocalContext.current
    var route by rememberSaveable { mutableStateOf("home") }
    val updateState by container.appUpdater.state.collectAsStateWithLifecycle()
    var showUpdateDialog by rememberSaveable { mutableStateOf(false) }
    DevicePostureProvider { posture ->
        when (route) {
            "auth" -> AuthScreen(
                container = container,
                onBack = { route = "home" },
                onAuthenticated = { route = "home" }
            )
            else -> HomeScreen(
                container = container,
                posture = posture,
                updateState = updateState,
                onOpenUpdateDialog = { showUpdateDialog = true },
                onOpenAuth = { route = "auth" },
                onConnect = { device, viewOnly ->
                    RemoteDesktopActivity.launch(context, device, viewOnly)
                }
            )
        }
    }
    // 协调首页横幅与“关于与检查更新”入口，统一展示在线更新弹窗。
    if (showUpdateDialog) {
        UpdateDialog(
            state = updateState,
            onDismiss = { showUpdateDialog = false },
            onCheckAgain = { container.appUpdater.checkForUpdates() },
            onDownload = { info -> container.appUpdater.downloadUpdate(info) },
            onCancelDownload = { container.appUpdater.cancelDownload() },
            onInstall = { apkFile -> container.appUpdater.installApk(apkFile) },
            onOpenBrowser = { info -> container.appUpdater.openInBrowser(info) },
            onOpenInstallPermissionSettings = {
                container.appUpdater.openInstallPermissionSettings()
            },
            canInstallProvider = { container.appUpdater.canRequestPackageInstalls() }
        )
    }
}
