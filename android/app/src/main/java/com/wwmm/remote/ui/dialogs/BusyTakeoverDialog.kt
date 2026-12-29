package com.wwmm.remote.ui.dialogs

import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.width
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.wwmm.remote.core.sanitizeDeviceName
import com.wwmm.remote.ui.components.OutlineBox
import com.wwmm.remote.ui.components.WwmmBadge
import com.wwmm.remote.ui.components.WwmmDangerSolidButton
import com.wwmm.remote.ui.components.WwmmSecondaryButton
import com.wwmm.remote.ui.theme.LocalWwmmColors

private val urlScheme = Regex("""[a-zA-Z][a-zA-Z0-9+.-]*://""")
private val ipv4 = Regex("""\b(?:\d{1,3}\.){3}\d{1,3}\b""")
private val ipv6 = Regex("""(?:[0-9a-f]{0,4}:){2,7}[0-9a-f]{0,4}""", RegexOption.IGNORE_CASE)
private val hostPort = Regex("""\S+:\d+""")
private val publicDomain = Regex(
    """(?:[a-z0-9-]+\.){2,}[a-z]{2,}|[a-z0-9-]+\.(?:com|net|org|cn|io|dev|app|me|co|edu|gov)""",
    RegexOption.IGNORE_CASE
)
private val separators = Regex("""\s+""")

/** 仅在判定地址时归一化标点，保留设备名中的缩写、空格和本地名称后缀。 */
internal fun sanitizeTakeoverDisplayName(raw: String, fallback: String): String {
    val name = sanitizeDeviceName(raw, "")
    if (name.isBlank()) return fallback
    val normalized = name.replace('。', '.').replace('．', '.').replace('：', ':')
    if (urlScheme.containsMatchIn(normalized) || ipv4.containsMatchIn(normalized)) return fallback
    for (token in normalized.split(separators)) {
        if (hostPort.matches(token)) return fallback
        val host = token.substringBefore('/').removeSurrounding("[", "]").trimEnd('.')
        if (ipv6.matches(host.substringBefore('%'))) return fallback
        if (!host.endsWith(".local", ignoreCase = true) && publicDomain.matches(host)) return fallback
    }
    return name
}

@Composable
fun BusyTakeoverDialog(
    deviceName: String,
    holderName: String,
    onConfirm: () -> Unit,
    onCancel: () -> Unit
) {
    val colors = LocalWwmmColors.current
    val device = sanitizeTakeoverDisplayName(deviceName, fallback = "远程设备")
    val holder = sanitizeTakeoverDisplayName(holderName, fallback = "")
    AlertDialog(
        onDismissRequest = onCancel,
        containerColor = colors.surface,
        titleContentColor = colors.textPrimary,
        textContentColor = colors.textSecondary,
        title = {
            Row(verticalAlignment = Alignment.CenterVertically) {
                WwmmBadge(text = "占用中", background = colors.relayBadgeBg, foreground = colors.relayBadgeFg)
                Spacer(Modifier.width(8.dp))
                Text("设备已被连接", fontWeight = FontWeight.Bold)
            }
        },
        text = {
            Column(Modifier.fillMaxWidth()) {
                OutlineBox(Modifier.fillMaxWidth()) {
                    Text(
                        text = if (holder.isBlank()) "「$device」当前已与其他设备建立连接"
                            else "「$device」当前正与「$holder」建立连接",
                        color = colors.textPrimary,
                        fontSize = 14.sp,
                        fontWeight = FontWeight.SemiBold
                    )
                }
                Spacer(Modifier.height(12.dp))
                Text(
                    "强制连接将会立即断开对方当前的远程会话，对方会收到被接管提示且不会自动重连。是否继续？",
                    fontSize = 14.sp,
                    lineHeight = 21.sp
                )
            }
        },
        dismissButton = { WwmmSecondaryButton("取消", onCancel) },
        confirmButton = { WwmmDangerSolidButton("强制连接", onConfirm) }
    )
}
