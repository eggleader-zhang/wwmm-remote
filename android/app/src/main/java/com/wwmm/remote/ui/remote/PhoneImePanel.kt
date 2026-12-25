package com.wwmm.remote.ui.remote

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.OutlinedTextFieldDefaults
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalSoftwareKeyboardController
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.wwmm.remote.core.HidKeys
import com.wwmm.remote.ui.input.RemotePointerState
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch

/**
 * 手机键盘模式：保留统一顶栏，下方提供精简干净的系统输入法承载条。
 * 自动请求焦点并拉起系统输入法；输入文字通过 controller.sendText(text) 确认发送到远端，
 * 同时提供退格键与回车键透传按钮。
 */
@Composable
fun PhoneImePanel(
    pointerState: RemotePointerState,
    modifier: Modifier = Modifier
) {
    val scope = rememberCoroutineScope()
    var text by remember { mutableStateOf("") }
    val focusRequester = remember { FocusRequester() }
    val keyboardController = LocalSoftwareKeyboardController.current

    // 面板出现时自动获取焦点并拉起系统软键盘。
    LaunchedEffect(Unit) {
        delay(120)
        runCatching {
            focusRequester.requestFocus()
            keyboardController?.show()
        }
    }

    fun sendText() {
        val value = text
        if (value.isEmpty()) return
        scope.launch {
            pointerState.sendText(value)
            text = ""
        }
    }

    BoxWithConstraints(
        modifier = modifier
            .fillMaxSize()
            .background(OppoConsolePalette.PanelBg)
    ) {
        val compact = maxHeight < 300.dp
        val horizontalPadding = if (compact) 8.dp else 12.dp
        val verticalPadding = if (compact) 6.dp else 10.dp
        Column(
            modifier = Modifier
                .fillMaxSize()
                .padding(horizontal = horizontalPadding, vertical = verticalPadding),
            verticalArrangement = Arrangement.spacedBy(if (compact) 6.dp else 10.dp)
        ) {
            if (!compact) {
                Text(
                    text = "系统输入法已就绪，输入文字后确认发送即可上屏到远端。",
                    color = OppoConsolePalette.TextSecondary,
                    fontSize = 11.sp
                )
            }
            Row(
                modifier = Modifier.fillMaxWidth(),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(if (compact) 6.dp else 8.dp)
            ) {
                OutlinedTextField(
                    value = text,
                    onValueChange = { text = it },
                    modifier = Modifier
                        .weight(1f)
                        .focusRequester(focusRequester),
                    placeholder = {
                        Text(
                            text = "输入文字发送到远端（支持中文）",
                            fontSize = if (compact) 11.sp else 12.sp,
                            color = OppoConsolePalette.TextSecondary
                        )
                    },
                    singleLine = true,
                    textStyle = TextStyle(
                        fontSize = if (compact) 13.sp else 14.sp,
                        color = OppoConsolePalette.TextPrimary
                    ),
                    keyboardOptions = KeyboardOptions(imeAction = ImeAction.Send),
                    keyboardActions = KeyboardActions(onSend = { sendText() }),
                    shape = RoundedCornerShape(10.dp),
                    colors = OutlinedTextFieldDefaults.colors(
                        focusedTextColor = OppoConsolePalette.TextPrimary,
                        unfocusedTextColor = OppoConsolePalette.TextPrimary,
                        focusedBorderColor = OppoConsolePalette.AccentBlue,
                        unfocusedBorderColor = Color(0xFF3A404B),
                        cursorColor = OppoConsolePalette.AccentBlue,
                        focusedContainerColor = Color(0xFF1C2027),
                        unfocusedContainerColor = Color(0xFF1C2027)
                    )
                )
                Button(
                    onClick = { sendText() },
                    enabled = text.isNotEmpty(),
                    modifier = Modifier.height(if (compact) 42.dp else 46.dp),
                    shape = RoundedCornerShape(10.dp),
                    colors = ButtonDefaults.buttonColors(
                        containerColor = OppoConsolePalette.AccentBlue,
                        contentColor = Color.White,
                        disabledContainerColor = Color(0xFF2A2E36),
                        disabledContentColor = OppoConsolePalette.TextSecondary
                    )
                ) {
                    Text(
                        text = "发送",
                        fontSize = if (compact) 12.sp else 13.sp,
                        fontWeight = FontWeight.SemiBold
                    )
                }
            }
            Row(
                modifier = Modifier.fillMaxWidth(),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(if (compact) 6.dp else 8.dp)
            ) {
                OutlinedButton(
                    onClick = {
                        scope.launch {
                            pointerState.pressKeyWithMods(HidKeys.KEY_BACKSPACE, null, 0)
                        }
                    },
                    modifier = Modifier
                        .weight(1f)
                        .height(if (compact) 38.dp else 42.dp)
                        .clip(RoundedCornerShape(10.dp))
                        .background(Color(0xFF1C2027))
                        .border(1.dp, Color(0xFF3A404B), RoundedCornerShape(10.dp)),
                    shape = RoundedCornerShape(10.dp)
                ) {
                    Text(
                        text = "退格",
                        color = OppoConsolePalette.TextPrimary,
                        fontSize = if (compact) 12.sp else 13.sp
                    )
                }
                OutlinedButton(
                    onClick = {
                        scope.launch {
                            pointerState.pressKeyWithMods(HidKeys.KEY_ENTER, null, 0)
                        }
                    },
                    modifier = Modifier
                        .weight(1f)
                        .height(if (compact) 38.dp else 42.dp)
                        .clip(RoundedCornerShape(10.dp))
                        .background(Color(0xFF1C2027))
                        .border(1.dp, Color(0xFF3A404B), RoundedCornerShape(10.dp)),
                    shape = RoundedCornerShape(10.dp)
                ) {
                    Text(
                        text = "回车",
                        color = OppoConsolePalette.TextPrimary,
                        fontSize = if (compact) 12.sp else 13.sp
                    )
                }
                Spacer(Modifier.width(2.dp))
            }
        }
    }
}
