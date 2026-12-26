package com.wwmm.remote.ui.dialogs

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Visibility
import androidx.compose.material.icons.filled.VisibilityOff
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Checkbox
import androidx.compose.material3.CheckboxDefaults
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.input.PasswordVisualTransformation
import androidx.compose.ui.text.input.VisualTransformation
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.wwmm.remote.core.AccessModes
import com.wwmm.remote.ui.components.AccessModeBadge
import com.wwmm.remote.ui.components.OutlineBox
import com.wwmm.remote.ui.components.WwmmTextField
import com.wwmm.remote.ui.theme.LocalWwmmColors

/**
 * 访问验证弹窗：
 * - 固定安全密码：显示“记住此设备的安全密码”勾选框（默认勾选），输错时显示错误提示；
 * - 一次性动态密码：不显示记住开关，并明确提示本次使用后立即作废。
 */
@Composable
fun AccessPasswordDialog(
    deviceName: String,
    mode: String,
    retryAfterError: Boolean,
    onSubmit: (secret: String, remember: Boolean) -> Unit,
    onCancel: () -> Unit
) {
    val colors = LocalWwmmColors.current
    val oneTime = mode == AccessModes.ONE_TIME_PASSWORD
    var secret by rememberSaveable(mode) { mutableStateOf("") }
    var remember by rememberSaveable(mode) { mutableStateOf(true) }
    var showSecret by rememberSaveable(mode) { mutableStateOf(false) }
    var localError by rememberSaveable(mode) { mutableStateOf<String?>(null) }
    // 服务端重新要求验证（密码错误）时清空输入并提示错误。
    LaunchedEffect(retryAfterError, mode) {
        if (retryAfterError) {
            secret = ""
            localError = if (oneTime) "动态密码错误或已失效，请重新输入。" else "安全密码错误，请重新输入。"
        }
    }

    val errorText = localError ?: if (retryAfterError) {
        if (oneTime) "动态密码错误或已失效，请重新输入。" else "安全密码错误，请重新输入。"
    } else null

    AlertDialog(
        onDismissRequest = onCancel,
        containerColor = colors.surface,
        titleContentColor = colors.textPrimary,
        textContentColor = colors.textSecondary,
        title = { Text("访问验证", fontWeight = FontWeight.Bold) },
        text = {
            Column(modifier = Modifier.fillMaxWidth()) {
                OutlineBox(modifier = Modifier.fillMaxWidth()) {
                    Column(modifier = Modifier.fillMaxWidth()) {
                        Text(
                            text = deviceName.ifBlank { "远程设备" },
                            color = colors.textPrimary,
                            fontSize = 14.sp,
                            fontWeight = FontWeight.SemiBold
                        )
                        Spacer(Modifier.height(6.dp))
                        AccessModeBadge(mode = mode)
                    }
                }
                Spacer(Modifier.height(12.dp))
                if (oneTime) {
                    Text(
                        text = "一次性动态密码，本次使用后立即作废",
                        color = colors.relayBadgeFg,
                        fontSize = 12.sp,
                        lineHeight = 16.sp
                    )
                    Spacer(Modifier.height(8.dp))
                }
                WwmmTextField(
                    value = secret,
                    onValueChange = {
                        secret = it
                        localError = null
                    },
                    label = if (oneTime) "一次性动态码" else "访问密码",
                    modifier = Modifier.fillMaxWidth(),
                    placeholder = if (oneTime) "请输入动态密码" else "请输入安全密码",
                    isError = errorText != null,
                    supportingText = errorText,
                    visualTransformation = if (oneTime) {
                        VisualTransformation.None
                    } else if (showSecret) {
                        VisualTransformation.None
                    } else {
                        PasswordVisualTransformation()
                    },
                    keyboardOptions = KeyboardOptions(
                        keyboardType = if (oneTime) KeyboardType.Number else KeyboardType.Password,
                        imeAction = ImeAction.Done
                    ),
                    keyboardActions = KeyboardActions(
                        onDone = {
                            val trimmed = if (oneTime) secret.trim() else secret
                            if (trimmed.isEmpty()) {
                                localError = if (oneTime) "请输入一次性动态码。" else "请输入访问密码。"
                            } else {
                                onSubmit(trimmed, !oneTime && remember)
                            }
                        }
                    ),
                    textStyle = if (oneTime) {
                        TextStyle(
                            fontFamily = FontFamily.Monospace,
                            fontWeight = FontWeight.SemiBold,
                            fontSize = 18.sp,
                            letterSpacing = 4.sp,
                            textAlign = TextAlign.Center
                        )
                    } else {
                        TextStyle(fontSize = 15.sp)
                    },
                    trailingIcon = if (oneTime) {
                        null
                    } else {
                        {
                            IconButton(onClick = { showSecret = !showSecret }) {
                                Icon(
                                    imageVector = if (showSecret) Icons.Filled.VisibilityOff else Icons.Filled.Visibility,
                                    contentDescription = if (showSecret) "隐藏密码" else "显示密码",
                                    tint = colors.textSecondary
                                )
                            }
                        }
                    }
                )
                if (!oneTime) {
                    Spacer(Modifier.height(6.dp))
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.Start
                    ) {
                        Checkbox(
                            checked = remember,
                            onCheckedChange = { remember = it },
                            colors = CheckboxDefaults.colors(
                                checkedColor = colors.buttonPrimary,
                                uncheckedColor = colors.borderSelected,
                                checkmarkColor = colors.onPrimary
                            )
                        )
                        Text(
                            text = "记住此设备的安全密码",
                            color = colors.textPrimary,
                            fontSize = 13.sp,
                            modifier = Modifier.padding(start = 2.dp)
                        )
                    }
                    Text(
                        text = "密码仅加密保存在本机，用于下次自动验证。",
                        color = colors.textMuted,
                        fontSize = 11.sp,
                        modifier = Modifier.padding(bottom = 4.dp)
                    )
                }
            }
        },
        confirmButton = {
            TextButton(
                onClick = {
                    val trimmed = if (oneTime) secret.trim() else secret
                    if (trimmed.isEmpty()) {
                        localError = if (oneTime) "请输入一次性动态码。" else "请输入访问密码。"
                    } else if (oneTime && trimmed.length < 4) {
                        localError = "请输入完整的动态密码。"
                    } else {
                        onSubmit(trimmed, !oneTime && remember)
                    }
                }
            ) {
                Text("验证", fontWeight = FontWeight.SemiBold)
            }
        },
        dismissButton = {
            TextButton(onClick = onCancel) {
                Text("取消")
            }
        }
    )
}
