package com.wwmm.remote.ui.dialogs

import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.text.AnnotatedString
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.input.OffsetMapping
import androidx.compose.ui.text.input.TransformedText
import androidx.compose.ui.text.input.VisualTransformation
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.wwmm.remote.AppContainer
import com.wwmm.remote.core.LanDevice
import com.wwmm.remote.core.LanDiscovery
import com.wwmm.remote.core.ProtocolConstants
import com.wwmm.remote.ui.components.OutlineBox
import com.wwmm.remote.ui.components.WwmmPrimaryButton
import com.wwmm.remote.ui.components.WwmmSecondaryButton
import com.wwmm.remote.ui.components.WwmmTextField
import com.wwmm.remote.ui.theme.LocalWwmmColors
import kotlinx.coroutines.launch

/** 8 位配对码显示转换：纯数字按 XXXX-XXXX 形式展示，同时兼容直接输入 8 位数字。 */
private class PairCodeVisualTransformation : VisualTransformation {
    override fun filter(text: AnnotatedString): TransformedText {
        val digits = text.text.filter { it.isDigit() }.take(8)
        val formatted = if (digits.length > 4) {
            digits.substring(0, 4) + "-" + digits.substring(4)
        } else {
            digits
        }
        val mapping = object : OffsetMapping {
            override fun originalToTransformed(offset: Int): Int {
                val safe = offset.coerceIn(0, digits.length)
                return if (safe <= 4) safe else safe + 1
            }

            override fun transformedToOriginal(offset: Int): Int {
                val safe = offset.coerceIn(0, formatted.length)
                return if (safe <= 4) safe else (safe - 1).coerceAtMost(digits.length)
            }
        }
        return TransformedText(AnnotatedString(formatted), mapping)
    }
}

/**
 * 局域网配对弹窗：
 * - [targetDevice] 非空：针对 mDNS 发现的指定局域网设备输入 8 位配对码；
 * - [targetDevice] 为空：按局域网地址配对（输入局域网主机 IP、端口与 8 位配对码）。
 * 支持 XXXX-XXXX 或 8 位纯数字输入，统一使用 ProtocolConstants.isValidPairCode 校验。
 */
@Composable
fun LanPairingDialog(
    container: AppContainer,
    targetDevice: LanDevice?,
    onDismiss: () -> Unit,
    onPaired: () -> Unit = {}
) {
    val colors = LocalWwmmColors.current
    val scope = rememberCoroutineScope()
    val byAddress = targetDevice == null
    var codeDigits by remember { mutableStateOf("") }
    var host by remember { mutableStateOf("") }
    var port by remember { mutableStateOf("") }
    var busy by remember { mutableStateOf(false) }
    var resultMessage by remember { mutableStateOf<String?>(null) }
    var resultSuccess by remember { mutableStateOf(false) }
    var localError by remember { mutableStateOf<String?>(null) }

    fun submit() {
        if (busy) return
        if (!ProtocolConstants.isValidPairCode(codeDigits)) {
            localError = "请输入 8 位数字配对码。"
            return
        }
        var portValue = 0
        if (byAddress) {
            val trimmedHost = host.trim()
            if (!LanDiscovery.isValidNumericIp(trimmedHost)) {
                localError = "请输入有效的局域网 IP 地址。"
                return
            }
            val parsedPort = port.trim().toIntOrNull()
            if (parsedPort == null || parsedPort !in 1..65535) {
                localError = "请输入 1~65535 的端口号。"
                return
            }
            portValue = parsedPort
        }
        localError = null
        resultMessage = null
        busy = true
        scope.launch {
            val result = runCatching {
                if (targetDevice != null) {
                    container.lanPairing.pair(targetDevice, codeDigits)
                } else {
                    container.lanPairing.pairByAddress(host.trim(), portValue, codeDigits)
                }
            }.getOrElse { throwable ->
                com.wwmm.remote.core.PairingResult.fail(throwable.message ?: "配对失败，请稍后重试。")
            }
            busy = false
            resultSuccess = result.success
            resultMessage = result.message.ifBlank {
                if (result.success) "配对成功。" else "配对失败，请检查配对码后重试。"
            }
            if (result.success) {
                codeDigits = ""
            }
        }
    }

    AlertDialog(
        onDismissRequest = { if (!busy) onDismiss() },
        containerColor = colors.surface,
        titleContentColor = colors.textPrimary,
        textContentColor = colors.textSecondary,
        title = {
            Text(
                text = if (byAddress) "按局域网地址配对" else "配对局域网设备",
                fontWeight = FontWeight.Bold
            )
        },
        text = {
            Column(modifier = Modifier.fillMaxWidth()) {
                if (targetDevice != null) {
                    OutlineBox(modifier = Modifier.fillMaxWidth()) {
                        Column {
                            Text(
                                text = targetDevice.name.ifBlank { "局域网设备" },
                                color = colors.textPrimary,
                                fontSize = 14.sp,
                                fontWeight = FontWeight.SemiBold
                            )
                            Spacer(Modifier.height(2.dp))
                            Text(
                                text = "请输入被配对电脑上显示的 8 位配对码。",
                                color = colors.textSecondary,
                                fontSize = 12.sp
                            )
                        }
                    }
                    Spacer(Modifier.height(12.dp))
                } else {
                    Text(
                        text = "仅用于同一局域网内直连配对，不经过任何云端服务器。",
                        color = colors.textSecondary,
                        fontSize = 12.sp,
                        lineHeight = 16.sp
                    )
                    Spacer(Modifier.height(10.dp))
                    WwmmTextField(
                        value = host,
                        onValueChange = {
                            host = it
                            localError = null
                        },
                        label = "局域网主机地址",
                        placeholder = "请输入局域网 IP 地址",
                        modifier = Modifier.fillMaxWidth(),
                        enabled = !busy,
                        keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Uri)
                    )
                    Spacer(Modifier.height(8.dp))
                    WwmmTextField(
                        value = port,
                        onValueChange = { raw ->
                            port = raw.filter { it.isDigit() }.take(5)
                            localError = null
                        },
                        label = "端口",
                        placeholder = "请输入端口号",
                        modifier = Modifier.fillMaxWidth(),
                        enabled = !busy,
                        keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number)
                    )
                    Spacer(Modifier.height(8.dp))
                }
                WwmmTextField(
                    value = codeDigits,
                    onValueChange = { raw ->
                        codeDigits = raw.filter { it.isDigit() }.take(8)
                        localError = null
                    },
                    label = "8 位配对码",
                    placeholder = "XXXX-XXXX",
                    modifier = Modifier.fillMaxWidth(),
                    enabled = !busy,
                    isError = localError != null,
                    supportingText = localError,
                    visualTransformation = PairCodeVisualTransformation(),
                    keyboardOptions = KeyboardOptions(
                        keyboardType = KeyboardType.Number,
                        imeAction = androidx.compose.ui.text.input.ImeAction.Done
                    ),
                    keyboardActions = androidx.compose.foundation.text.KeyboardActions(
                        onDone = { submit() }
                    ),
                    textStyle = TextStyle(
                        fontFamily = FontFamily.Monospace,
                        fontWeight = FontWeight.SemiBold,
                        fontSize = 18.sp,
                        letterSpacing = 3.sp,
                        textAlign = TextAlign.Center
                    )
                )
                if (busy) {
                    Spacer(Modifier.height(12.dp))
                    Row(verticalAlignment = Alignment.CenterVertically) {
                        CircularProgressIndicator(
                            modifier = Modifier.size(18.dp),
                            strokeWidth = 2.dp,
                            color = colors.primary
                        )
                        Spacer(Modifier.size(10.dp))
                        Text("正在安全配对…", color = colors.textSecondary, fontSize = 13.sp)
                    }
                }
                val message = resultMessage
                if (!busy && message != null) {
                    Spacer(Modifier.height(12.dp))
                    OutlineBox(modifier = Modifier.fillMaxWidth(), selected = resultSuccess) {
                        Text(
                            text = message,
                            color = if (resultSuccess) colors.lanBadgeFg else colors.dangerFg,
                            fontSize = 13.sp,
                            lineHeight = 18.sp
                        )
                    }
                }
            }
        },
        confirmButton = {
            if (resultSuccess) {
                WwmmPrimaryButton(
                    text = "完成",
                    onClick = {
                        onPaired()
                        onDismiss()
                    }
                )
            } else {
                WwmmPrimaryButton(
                    text = "开始配对",
                    onClick = { submit() },
                    loading = busy,
                    loadingText = "配对中…"
                )
            }
        },
        dismissButton = {
            WwmmSecondaryButton(
                text = "取消",
                onClick = onDismiss,
                enabled = !busy
            )
        }
    )
}
