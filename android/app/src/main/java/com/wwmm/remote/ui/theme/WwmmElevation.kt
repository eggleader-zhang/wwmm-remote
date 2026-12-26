package com.wwmm.remote.ui.theme

import android.graphics.Paint
import android.os.Build
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.drawWithCache
import androidx.compose.ui.draw.shadow
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.drawscope.drawIntoCanvas
import androidx.compose.ui.graphics.nativeCanvas
import androidx.compose.ui.graphics.toArgb
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp

/** Penpot 的三种投影只参与绘制，保留控件测量、点击区域和焦点顺序。 */
internal enum class WwmmElevation { Card, Active, Action }

internal fun Modifier.wwmmElevation(
    colors: WwmmColors,
    radius: Dp,
    layer: WwmmElevation = WwmmElevation.Card,
    fill: Color = colors.surface
): Modifier {
    // Android 8 的硬件画布不支持任意图形的阴影层，回退到平台轮廓阴影。
    if (Build.VERSION.SDK_INT < Build.VERSION_CODES.P) {
        return shadow(2.dp, RoundedCornerShape(radius), clip = false)
    }
    return drawWithCache {
        val dark = colors.isDark
        val offset = if (layer == WwmmElevation.Card && !dark) 1.dp else 2.dp
        val blur = when (layer) {
            WwmmElevation.Card -> if (dark) 5.dp else 4.dp
            WwmmElevation.Active -> 7.dp
            WwmmElevation.Action -> 4.dp
        }
        val tint = when (layer) {
            WwmmElevation.Card -> if (dark) Color(0x38050B19) else Color(0x0D233F70)
            WwmmElevation.Active -> if (dark) Color(0x54061329) else Color(0x1D205BCD)
            WwmmElevation.Action -> if (dark) Color(0x40040E25) else Color(0x24164BAF)
        }
        val paint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            color = fill.toArgb()
            setShadowLayer(blur.toPx(), 0f, offset.toPx(), tint.toArgb())
        }
        val corner = radius.toPx()
        onDrawBehind {
            drawIntoCanvas {
                it.nativeCanvas.drawRoundRect(0f, 0f, size.width, size.height, corner, corner, paint)
            }
        }
    }
}

internal fun Modifier.actionElevation(colors: WwmmColors, radius: Dp, enabled: Boolean = true) =
    if (enabled) wwmmElevation(colors, radius, WwmmElevation.Action, colors.buttonPrimary) else this
