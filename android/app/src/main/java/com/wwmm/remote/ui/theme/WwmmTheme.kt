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
    val segmentTrack: Color,
    val segmentSelected: Color,
    val sidebarBg: Color,
    val ghostHover: Color,
    val badgeStatus: Color,
    val border: Color,
    val borderCard: Color,
    val borderInput: Color,
    val borderSelected: Color,
    val textPrimary: Color,
    val cardTitle: Color,
    val controlText: Color,
    val controlLabel: Color,
    val textSecondary: Color,
    val textMuted: Color,
    val primary: Color,
    val buttonPrimary: Color,
    val onPrimary: Color,
    val switchThumb: Color,
    val lanBadgeBg: Color,
    val lanBadgeFg: Color,
    val p2pBadgeBg: Color,
    val p2pBadgeFg: Color,
    val relayBadgeBg: Color,
    val relayBadgeFg: Color,
    val dangerBg: Color,
    val dangerFg: Color,
    val dangerSolid: Color,
    val dangerSoftBorder: Color,
    val onlineDot: Color,
    val offlineDot: Color,
    val isDark: Boolean
) {
    val sliderActive get() = if (isDark) Color(0xFF74ABFF) else primary
    val sliderTrack get() = if (isDark) Color(0xFF304057) else ghostHover
    val sliderValueBg get() = if (isDark) Color(0xFF2D4973) else surfaceSelected
}

/** 浅色主题色板。 */
val LightWwmmColors = WwmmColors(
    windowBg = Color(0xFFEFF3F9),
    surface = Color(0xFFFFFFFF),
    surfaceElevated = Color(0xFFF8FAFE),
    surfaceSelected = Color(0xFFE7F0FF),
    segmentTrack = Color(0xFFF6F8FC),
    segmentSelected = Color(0xFFFFFFFF),
    sidebarBg = Color(0xFFE9EFF7),
    ghostHover = Color(0xFFDFE7F3),
    badgeStatus = Color(0xFFE5ECF5),
    border = Color(0xFFD5DFEC),
    borderCard = Color(0xFFD9E2EE),
    borderInput = Color(0xFFC3CEDF),
    borderSelected = Color(0xFF79A5F3),
    textPrimary = Color(0xFF182842),
    cardTitle = Color(0xFF152640),
    controlText = Color(0xFF182842),
    controlLabel = Color(0xFF4E6079),
    textSecondary = Color(0xFF4E6079),
    textMuted = Color(0xFF627087),
    primary = Color(0xFF205BCD),
    buttonPrimary = Color(0xFF205BCD),
    onPrimary = Color(0xFFFFFFFF),
    switchThumb = Color(0xFFFFFFFF),
    lanBadgeBg = Color(0xFFDDF5EC),
    lanBadgeFg = Color(0xFF106047),
    p2pBadgeBg = Color(0xFFE4EFFF),
    p2pBadgeFg = Color(0xFF205BCD),
    relayBadgeBg = Color(0xFFFFF1D9),
    relayBadgeFg = Color(0xFF8D5100),
    dangerBg = Color(0xFFFFE9ED),
    dangerFg = Color(0xFFA62C43),
    dangerSolid = Color(0xFFC34748),
    dangerSoftBorder = Color(0xFFF3BCC5),
    onlineDot = Color(0xFF0B8766),
    offlineDot = Color(0xFF68768C),
    isDark = false
)

/** 深色主题色板。 */
val DarkWwmmColors = WwmmColors(
    windowBg = Color(0xFF141E2F),
    surface = Color(0xFF202C40),
    surfaceElevated = Color(0xFF26354B),
    surfaceSelected = Color(0xFF223E64),
    segmentTrack = Color(0xFF26354B),
    segmentSelected = Color(0xFF223E64),
    sidebarBg = Color(0xFF101928),
    ghostHover = Color(0xFF26354B),
    badgeStatus = Color(0xFF304059),
    border = Color(0xFF304057),
    borderCard = Color(0xFF394960),
    borderInput = Color(0xFF4E6079),
    borderSelected = Color(0xFF578BD8),
    textPrimary = Color(0xFFEAF1FC),
    cardTitle = Color(0xFFF2F6FD),
    controlText = Color(0xFFF2F6FD),
    controlLabel = Color(0xFFC9D8EF),
    textSecondary = Color(0xFFB3C2D8),
    textMuted = Color(0xFF93A5C0),
    primary = Color(0xFF96C4FF),
    buttonPrimary = Color(0xFF3163CA),
    onPrimary = Color(0xFFFFFFFF),
    switchThumb = Color(0xFFEDF3FC),
    lanBadgeBg = Color(0xFF1B433F),
    lanBadgeFg = Color(0xFFA2EFD4),
    p2pBadgeBg = Color(0xFF293F62),
    p2pBadgeFg = Color(0xFF96C4FF),
    relayBadgeBg = Color(0xFF473620),
    relayBadgeFg = Color(0xFFFFCA83),
    dangerBg = Color(0xFF4A2637),
    dangerFg = Color(0xFFFFB6C4),
    dangerSolid = Color(0xFFC34748),
    dangerSoftBorder = Color(0xFF783B4A),
    onlineDot = Color(0xFF63E0B4),
    offlineDot = Color(0xFFA5AFBE),
    isDark = true
)

val LocalWwmmColors = staticCompositionLocalOf { LightWwmmColors }

/** 将语义色板映射为 Material3 ColorScheme，保证系统组件与自定义组件观感一致。 */
private fun WwmmColors.toColorScheme(): ColorScheme {
    val scheme = if (isDark) darkColorScheme() else lightColorScheme()
    return scheme.copy(
        primary = primary,
        onPrimary = if (isDark) windowBg else onPrimary,
        primaryContainer = surfaceSelected,
        onPrimaryContainer = textPrimary,
        secondary = primary,
        onSecondary = onPrimary,
        secondaryContainer = surfaceSelected,
        onSecondaryContainer = textPrimary,
        background = windowBg,
        onBackground = textPrimary,
        surface = surface,
        surfaceContainer = surface,
        surfaceContainerHigh = surface,
        surfaceContainerHighest = surfaceElevated,
        onSurface = textPrimary,
        surfaceVariant = surfaceElevated,
        onSurfaceVariant = textSecondary,
        outline = borderCard,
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
