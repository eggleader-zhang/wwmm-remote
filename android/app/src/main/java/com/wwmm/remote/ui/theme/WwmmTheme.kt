package com.wwmm.remote.ui.theme

import android.content.Context
import android.content.ContextWrapper
import android.graphics.Color as AndroidColor
import android.os.Build
import androidx.activity.ComponentActivity
import androidx.activity.SystemBarStyle
import androidx.activity.enableEdgeToEdge
import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.material3.ColorScheme
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.lightColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.Immutable
import androidx.compose.runtime.remember
import androidx.compose.runtime.staticCompositionLocalOf
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalView
import androidx.core.view.WindowCompat

/**
 * WWMM Remote 双主题语义色板（严格对齐 Penpot Design Tokens）。
 *
 * 所有界面组件统一通过 [LocalWwmmColors] 取色，避免散落硬编码色值；
 * Material3 组件的默认色通过 [toColorScheme] 映射到同一语义色。
 */
@Immutable
data class WwmmColors(
    val windowBg: Color,
    val surface: Color,
    val surfaceElevated: Color,
    val surfaceSelected: Color,
    val border: Color,
    val borderSelected: Color,
    val textPrimary: Color,
    val textSecondary: Color,
    val textMuted: Color,
    val primary: Color,
    val onPrimary: Color,
    val lanBadgeBg: Color,
    val lanBadgeFg: Color,
    val p2pBadgeBg: Color,
    val p2pBadgeFg: Color,
    val relayBadgeBg: Color,
    val relayBadgeFg: Color,
    val dangerBg: Color,
    val dangerFg: Color,
    val onlineDot: Color,
    val offlineDot: Color,
    val isDark: Boolean
)

/** 浅色主题色板。 */
val LightWwmmColors = WwmmColors(
    windowBg = Color(0xFFF2F4F8),
    surface = Color(0xFFFFFFFF),
    surfaceElevated = Color(0xFFF8F9FB),
    surfaceSelected = Color(0xFFDCE7F6),
    border = Color(0xFFD9DFE7),
    borderSelected = Color(0xFF9FB8D8),
    textPrimary = Color(0xFF1F2A3C),
    textSecondary = Color(0xFF5B6678),
    textMuted = Color(0xFF758092),
    primary = Color(0xFF245DB7),
    onPrimary = Color(0xFFFFFFFF),
    lanBadgeBg = Color(0xFFDCEFE6),
    lanBadgeFg = Color(0xFF20734B),
    p2pBadgeBg = Color(0xFFDCE8FA),
    p2pBadgeFg = Color(0xFF1E54AD),
    relayBadgeBg = Color(0xFFFBF0D9),
    relayBadgeFg = Color(0xFFA46A0B),
    dangerBg = Color(0xFFFBE8EB),
    dangerFg = Color(0xFFAC3540),
    onlineDot = Color(0xFF27854E),
    offlineDot = Color(0xFF9AA6B8),
    isDark = false
)

/** 深色主题色板。 */
val DarkWwmmColors = WwmmColors(
    windowBg = Color(0xFF161A21),
    surface = Color(0xFF212630),
    surfaceElevated = Color(0xFF282D36),
    surfaceSelected = Color(0xFF2B3B54),
    border = Color(0xFF3A4252),
    borderSelected = Color(0xFF617A9C),
    textPrimary = Color(0xFFE8EDF5),
    textSecondary = Color(0xFF9AA6B8),
    textMuted = Color(0xFF7F8A9C),
    primary = Color(0xFF5E9BFF),
    onPrimary = Color(0xFF0E1726),
    lanBadgeBg = Color(0xFF1E3B31),
    lanBadgeFg = Color(0xFF78CFAC),
    p2pBadgeBg = Color(0xFF223552),
    p2pBadgeFg = Color(0xFF8DB8FF),
    relayBadgeBg = Color(0xFF3F3119),
    relayBadgeFg = Color(0xFFF0BD65),
    dangerBg = Color(0xFF472C35),
    dangerFg = Color(0xFFFFB6BD),
    onlineDot = Color(0xFF79DDA4),
    offlineDot = Color(0xFF6A7485),
    isDark = true
)

val LocalWwmmColors = staticCompositionLocalOf { LightWwmmColors }

/** 将语义色板映射为 Material3 ColorScheme，保证系统组件与自定义组件观感一致。 */
private fun WwmmColors.toColorScheme(): ColorScheme {
    val scheme = if (isDark) darkColorScheme() else lightColorScheme()
    return scheme.copy(
        primary = primary,
        onPrimary = onPrimary,
        primaryContainer = surfaceSelected,
        onPrimaryContainer = textPrimary,
        secondary = primary,
        onSecondary = onPrimary,
        secondaryContainer = surfaceSelected,
        onSecondaryContainer = textPrimary,
        background = windowBg,
        onBackground = textPrimary,
        surface = surface,
        onSurface = textPrimary,
        surfaceVariant = surfaceElevated,
        onSurfaceVariant = textSecondary,
        outline = border,
        outlineVariant = border,
        error = dangerFg,
        onError = onPrimary,
        errorContainer = dangerBg,
        onErrorContainer = dangerFg
    )
}

/**
 * 应用双主题容器：跟随系统深浅色自动切换，并同步暴露自定义语义色板。
 */
@Composable
fun WwmmTheme(
    darkTheme: Boolean = isSystemInDarkTheme(),
    content: @Composable () -> Unit
) {
    val colors = if (darkTheme) DarkWwmmColors else LightWwmmColors
    // 实时同步系统状态栏/导航栏样式，保证冷启动与运行中切换深浅色模式时图标对比度正确。
    SystemBarsEffect(darkTheme = darkTheme)
    CompositionLocalProvider(LocalWwmmColors provides colors) {
        MaterialTheme(
            colorScheme = colors.toColorScheme(),
            content = content
        )
    }
}

/** 从 Context 链中查找宿主 ComponentActivity，供系统栏样式同步使用。 */
private tailrec fun Context.findComponentActivity(): ComponentActivity? = when (this) {
    is ComponentActivity -> this
    is ContextWrapper -> baseContext.findComponentActivity()
    else -> null
}

/**
 * 系统栏外观同步副作用：
 * - 通过 enableEdgeToEdge 为宿主 Activity 设置与当前主题匹配的状态栏/导航栏样式；
 * - 通过 WindowInsetsControllerCompat 显式同步浅色/深色图标；
 * - Android 10+ 关闭系统导航栏对比度强制蒙层，并保持状态栏/导航栏底色透明，
 *   使三键导航栏底色与页面背景无缝融合，避免深色模式下出现偏白底条。
 */
@Composable
fun SystemBarsEffect(darkTheme: Boolean) {
    val context = LocalContext.current
    val view = LocalView.current
    val activity = remember(context) { context.findComponentActivity() }

    DisposableEffect(darkTheme, activity, view) {
        val host = activity
        if (host != null) {
            val window = host.window
            val transparent = AndroidColor.TRANSPARENT
            val statusBarStyle = if (darkTheme) {
                SystemBarStyle.dark(transparent)
            } else {
                SystemBarStyle.light(transparent, transparent)
            }
            val navigationBarStyle = if (darkTheme) {
                SystemBarStyle.dark(transparent)
            } else {
                SystemBarStyle.light(transparent, transparent)
            }
            // 按当前深浅色主题重新应用 edge-to-edge 样式；configChanges 不重建时也可以实时刷新。
            host.enableEdgeToEdge(
                statusBarStyle = statusBarStyle,
                navigationBarStyle = navigationBarStyle
            )
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                // 关闭三键导航栏的系统对比度蒙层，避免深色背景上出现偏白底条。
                window.isNavigationBarContrastEnforced = false
            }
            @Suppress("DEPRECATION")
            run {
                // 显式透明底色，配合页面背景无缝延伸到系统栏区域。
                window.statusBarColor = transparent
                window.navigationBarColor = transparent
            }
            val controller = WindowCompat.getInsetsController(window, view)
            controller.isAppearanceLightStatusBars = !darkTheme
            controller.isAppearanceLightNavigationBars = !darkTheme
        }
        onDispose { }
    }
}
