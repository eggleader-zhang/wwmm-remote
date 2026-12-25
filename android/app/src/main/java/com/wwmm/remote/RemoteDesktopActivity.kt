package com.wwmm.remote

import android.content.Context
import android.content.Intent
import android.content.res.Configuration
import android.os.Bundle
import android.view.WindowManager
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import com.wwmm.remote.core.MergedDevice
import com.wwmm.remote.ui.components.SafetyAlertHost
import com.wwmm.remote.ui.foldable.DevicePostureProvider
import com.wwmm.remote.ui.foldable.findActivity
import com.wwmm.remote.ui.screens.RemoteDesktopScreen
import com.wwmm.remote.ui.theme.WwmmTheme

/**
 * 沉浸式远程桌面查看器入口。
 *
 * 与主入口共享应用级单例 [AppContainer] 中的 [com.wwmm.remote.core.RemoteSessionController]，
 * 折叠屏展开/合盖/半折悬停时仅更新窗口姿态与 SurfaceHolder 输出面，远控会话保持零断连。
 */
class RemoteDesktopActivity : ComponentActivity() {
    companion object {
        /** 发起远控会话并打开查看器：先切换共享会话状态，再启动 Activity。 */
        fun launch(context: Context, device: MergedDevice, viewOnly: Boolean) {
            val container = AppContainer.get(context)
            container.remoteSessionController.connect(device, viewOnly)
            context.startActivity(Intent(context, RemoteDesktopActivity::class.java))
        }
    }

    // 记录系统配置：折叠屏/旋转与 uiMode 切换均不重建 Activity，状态栏样式仍能实时同步。
    private var configurationState by mutableStateOf<Configuration?>(null)

    override fun onCreate(savedInstanceState: Bundle?) {
        enableEdgeToEdge()
        super.onCreate(savedInstanceState)
        configurationState = Configuration(resources.configuration)
        // 远控会话期间保持屏幕常亮。
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        val container = AppContainer.get(applicationContext)
        setContent {
            val darkTheme = configurationState?.isNightMode() ?: isSystemInDarkTheme()
            WwmmTheme(darkTheme = darkTheme) {
                RemoteDesktopRoot(container)
            }
        }
    }

    override fun onConfigurationChanged(newConfig: Configuration) {
        super.onConfigurationChanged(newConfig)
        configurationState = Configuration(newConfig)
    }

    override fun onDestroy() {
        window.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        super.onDestroy()
    }
}

/** 判断系统配置是否处于深色模式。 */
private fun Configuration.isNightMode(): Boolean =
    (uiMode and Configuration.UI_MODE_NIGHT_MASK) == Configuration.UI_MODE_NIGHT_YES

@Composable
private fun RemoteDesktopRoot(container: AppContainer) {
    val context = LocalContext.current
    Box(modifier = Modifier.fillMaxSize()) {
        DevicePostureProvider { posture ->
            RemoteDesktopScreen(
                container = container,
                posture = posture,
                onExit = { context.findActivity()?.finish() }
            )
        }
        SafetyAlertHost(container)
    }
}
