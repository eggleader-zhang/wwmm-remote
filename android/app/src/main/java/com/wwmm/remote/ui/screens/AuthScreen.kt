package com.wwmm.remote.ui.screens

import androidx.activity.compose.BackHandler
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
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
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.wwmm.remote.AppContainer
import com.wwmm.remote.core.ApiResult
import com.wwmm.remote.core.sanitizeDeviceName
import com.wwmm.remote.ui.components.OutlineBox
import com.wwmm.remote.ui.components.SegmentedOptions
import com.wwmm.remote.ui.components.WwmmTextField
import com.wwmm.remote.ui.theme.LocalWwmmColors
import com.wwmm.remote.ui.theme.actionElevation
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch

/** 简单邮箱格式校验（仅用于本地输入校验，不涉及任何服务器地址）。 */
private fun isValidEmail(text: String): Boolean =
    Regex("""^[^@\s]+@[^@\s]+\.[^@\s]+$""").matches(text.trim())

/** 6 位数字验证码校验。 */
private fun isValidEmailCode(code: String): Boolean =
    code.length == 6 && code.all { it in '0'..'9' }

/**
 * 账号登录 / 注册 / 重置密码页面。
 *
 * 安全红线：本页面绝不出现任何服务器地址、域名、端口输入框或端点提示，
 * 所有账号通信均通过本机 Go 辅助进程完成；底部始终提供跳过登录、仅使用局域网发现的返回入口。
 */
@Composable
fun AuthScreen(
    container: AppContainer,
    onBack: () -> Unit,
    onAuthenticated: () -> Unit
) {
    val colors = LocalWwmmColors.current
    val scope = rememberCoroutineScope()
    val context = LocalContext.current
    val cloudConfigured by container.cloudConfigured.collectAsStateWithLifecycle()
    BackHandler(onBack = onBack)

    var tab by rememberSaveable { mutableIntStateOf(0) }
    val tabs = listOf("登录", "注册", "重置密码")
    val deviceName = remember {
        sanitizeDeviceName(android.os.Build.MODEL.orEmpty(), "Android")
    }

    // 登录表单
    var loginEmail by rememberSaveable { mutableStateOf("") }
    var loginPassword by rememberSaveable { mutableStateOf("") }
    var loginBusy by remember { mutableStateOf(false) }

    // 注册表单
    var registerEmail by rememberSaveable { mutableStateOf("") }
    var registerCode by rememberSaveable { mutableStateOf("") }
    var registerPassword by rememberSaveable { mutableStateOf("") }
    var registerNickname by rememberSaveable { mutableStateOf("") }
    var registerBusy by remember { mutableStateOf(false) }
    var registerCodeBusy by remember { mutableStateOf(false) }
    var registerCountdown by remember { mutableIntStateOf(0) }

    // 重置密码表单
    var resetEmail by rememberSaveable { mutableStateOf("") }
    var resetCode by rememberSaveable { mutableStateOf("") }
    var resetPassword by rememberSaveable { mutableStateOf("") }
    var resetBusy by remember { mutableStateOf(false) }
    var resetCodeBusy by remember { mutableStateOf(false) }
    var resetCountdown by remember { mutableIntStateOf(0) }

    var feedback by remember { mutableStateOf<String?>(null) }
    var feedbackError by remember { mutableStateOf(false) }

    // 倒计时协程：每秒递减直到 0，避免重复发送验证码。
    LaunchedEffect(registerCountdown) {
        if (registerCountdown > 0) {
            delay(1000)
            registerCountdown -= 1
        }
    }
    LaunchedEffect(resetCountdown) {
        if (resetCountdown > 0) {
            delay(1000)
            resetCountdown -= 1
        }
    }
    LaunchedEffect(tab) {
        feedback = null
        feedbackError = false
    }

    fun applyEmailCodeResult(result: ApiResult<Unit>, forReset: Boolean) {
        if (result is ApiResult.Success) {
            feedback = "验证码已发送，请查收邮箱。"
            feedbackError = false
            if (forReset) resetCountdown = 60 else registerCountdown = 60
        } else if (result is ApiResult.Failure) {
            feedback = result.message.ifBlank { "验证码发送失败，请稍后重试。" }
            feedbackError = true
        }
    }

    Box(
        modifier = Modifier
            .fillMaxSize()
            .background(colors.windowBg)
            // 顶部避让状态栏、底部避让手势/三键导航栏，并在输入法弹出时整体收缩到键盘上方。
            .statusBarsPadding()
            .navigationBarsPadding()
            .imePadding()
    ) {
        Column(
            modifier = Modifier
                .fillMaxSize()
                .widthIn(max = 520.dp)
                .align(Alignment.TopCenter)
                .padding(horizontal = 18.dp)
                // 在系统栏安全区之外再保留适度内容留白，避免说明文字贴近导航栏边缘。
                .padding(top = 12.dp, bottom = 18.dp)
        ) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                IconButton(onClick = onBack) {
                    Text(
                        text = "‹",
                        color = colors.textPrimary,
                        fontSize = 30.sp,
                        lineHeight = 30.sp,
                        fontWeight = FontWeight.Light
                    )
                }
                Column {
                    Text(
                        text = "WWMM Remote 账号",
                        color = colors.textPrimary,
                        fontSize = 20.sp,
                        fontWeight = FontWeight.Bold
                    )
                    Text(
                        text = "登录后可同步同账号远程设备",
                        color = colors.textSecondary,
                        fontSize = 12.sp
                    )
                }
            }
            Spacer(Modifier.height(14.dp))
            SegmentedOptions(
                options = tabs,
                selectedIndex = tab,
                onSelect = { tab = it },
                modifier = Modifier.fillMaxWidth()
            )
            Spacer(Modifier.height(14.dp))
            if (!cloudConfigured) {
                OutlineBox(modifier = Modifier.fillMaxWidth()) {
                    Text(
                        text = "当前版本未配置云端账号服务。你仍可继续使用局域网发现与直连；如需同步远程设备，请确认账号服务已启用。",
                        color = colors.relayBadgeFg,
                        fontSize = 12.sp,
                        lineHeight = 17.sp
                    )
                }
                Spacer(Modifier.height(12.dp))
            }
            Column(
                modifier = Modifier
                    .weight(1f)
                    .verticalScroll(rememberScrollState())
            ) {
                when (tab) {
                    0 -> {
                        // 登录
                        WwmmTextField(
                            value = loginEmail,
                            onValueChange = { loginEmail = it; feedback = null },
                            label = "邮箱",
                            placeholder = "请输入注册邮箱",
                            modifier = Modifier.fillMaxWidth(),
                            enabled = !loginBusy,
                            keyboardOptions = KeyboardOptions(
                                keyboardType = KeyboardType.Email,
                                imeAction = ImeAction.Next
                            )
                        )
                        Spacer(Modifier.height(10.dp))
                        var loginShowPassword by rememberSaveable { mutableStateOf(false) }
                        WwmmTextField(
                            value = loginPassword,
                            onValueChange = { loginPassword = it; feedback = null },
                            label = "密码",
                            placeholder = "请输入密码",
                            modifier = Modifier.fillMaxWidth(),
                            enabled = !loginBusy,
                            visualTransformation = if (loginShowPassword) {
                                VisualTransformation.None
                            } else {
                                PasswordVisualTransformation()
                            },
                            keyboardOptions = KeyboardOptions(
                                keyboardType = KeyboardType.Password,
                                imeAction = ImeAction.Done
                            ),
                            keyboardActions = KeyboardActions(onDone = {
                                if (!loginBusy) {
                                    val email = loginEmail.trim()
                                    when {
                                        !isValidEmail(email) -> {
                                            feedback = "请输入有效的邮箱地址。"
                                            feedbackError = true
                                        }
                                        loginPassword.isEmpty() -> {
                                            feedback = "请输入密码。"
                                            feedbackError = true
                                        }
                                        else -> {
                                            loginBusy = true
                                            scope.launch {
                                                val result = container.networkBridge.login(
                                                    email = email,
                                                    password = loginPassword,
                                                    deviceName = deviceName
                                                )
                                                loginBusy = false
                                                when (result) {
                                                    is ApiResult.Success -> {
                                                        loginPassword = ""
                                                        onAuthenticated()
                                                    }
                                                    is ApiResult.Failure -> {
                                                        feedback = result.message.ifBlank {
                                                            "登录失败，请检查邮箱和密码。"
                                                        }
                                                        feedbackError = true
                                                    }
                                                }
                                            }
                                        }
                                    }
                                }
                            }),
                            trailingIcon = {
                                TextButton(onClick = { loginShowPassword = !loginShowPassword }) {
                                    Text(
                                        if (loginShowPassword) "隐藏" else "显示",
                                        fontSize = 12.sp
                                    )
                                }
                            }
                        )
                        Spacer(Modifier.height(16.dp))
                        Button(
                            onClick = {
                                if (loginBusy) return@Button
                                val email = loginEmail.trim()
                                when {
                                    !isValidEmail(email) -> {
                                        feedback = "请输入有效的邮箱地址。"
                                        feedbackError = true
                                    }
                                    loginPassword.isEmpty() -> {
                                        feedback = "请输入密码。"
                                        feedbackError = true
                                    }
                                    else -> {
                                        loginBusy = true
                                        scope.launch {
                                            val result = container.networkBridge.login(
                                                email = email,
                                                password = loginPassword,
                                                deviceName = deviceName
                                            )
                                            loginBusy = false
                                            when (result) {
                                                is ApiResult.Success -> {
                                                    loginPassword = ""
                                                    onAuthenticated()
                                                }
                                                is ApiResult.Failure -> {
                                                    feedback = result.message.ifBlank {
                                                        "登录失败，请检查邮箱和密码。"
                                                    }
                                                    feedbackError = true
                                                }
                                            }
                                        }
                                    }
                                }
                            },
                            enabled = !loginBusy,
                            modifier = Modifier.fillMaxWidth().height(46.dp).actionElevation(colors, 10.dp, !loginBusy),
                            shape = RoundedCornerShape(10.dp),
                            colors = ButtonDefaults.buttonColors(
                                containerColor = colors.buttonPrimary,
                                contentColor = colors.onPrimary
                            )
                        ) {
                            if (loginBusy) {
                                CircularProgressIndicator(
                                    modifier = Modifier.size(18.dp),
                                    strokeWidth = 2.dp,
                                    color = colors.onPrimary
                                )
                                Spacer(Modifier.size(8.dp))
                                Text("登录中…")
                            } else {
                                Text("登录", fontWeight = FontWeight.SemiBold)
                            }
                        }
                    }

                    1 -> {
                        // 注册
                        WwmmTextField(
                            value = registerEmail,
                            onValueChange = { registerEmail = it; feedback = null },
                            label = "邮箱",
                            placeholder = "请输入邮箱",
                            modifier = Modifier.fillMaxWidth(),
                            enabled = !registerBusy,
                            keyboardOptions = KeyboardOptions(
                                keyboardType = KeyboardType.Email,
                                imeAction = ImeAction.Next
                            )
                        )
                        Spacer(Modifier.height(10.dp))
                        Row(
                            modifier = Modifier.fillMaxWidth(),
                            verticalAlignment = Alignment.Top
                        ) {
                            WwmmTextField(
                                value = registerCode,
                                onValueChange = { raw ->
                                    registerCode = raw.filter { it.isDigit() }.take(6)
                                    feedback = null
                                },
                                label = "6 位验证码",
                                placeholder = "000000",
                                modifier = Modifier.weight(1f),
                                enabled = !registerBusy,
                                keyboardOptions = KeyboardOptions(
                                    keyboardType = KeyboardType.Number,
                                    imeAction = ImeAction.Next
                                ),
                                textStyle = TextStyle(
                                    fontFamily = FontFamily.Monospace,
                                    fontWeight = FontWeight.SemiBold,
                                    fontSize = 17.sp,
                                    letterSpacing = 3.sp,
                                    textAlign = TextAlign.Center
                                )
                            )
                            Spacer(Modifier.size(8.dp))
                            OutlinedButton(
                                onClick = {
                                    if (registerCodeBusy || registerCountdown > 0) return@OutlinedButton
                                    val email = registerEmail.trim()
                                    if (!isValidEmail(email)) {
                                        feedback = "请输入有效的邮箱地址。"
                                        feedbackError = true
                                        return@OutlinedButton
                                    }
                                    registerCodeBusy = true
                                    scope.launch {
                                        val result = container.networkBridge.sendEmailCode(email, "register")
                                        registerCodeBusy = false
                                        applyEmailCodeResult(result, forReset = false)
                                    }
                                },
                                enabled = !registerBusy && !registerCodeBusy && registerCountdown == 0,
                                modifier = Modifier.padding(top = 6.dp).height(54.dp),
                                shape = RoundedCornerShape(10.dp)
                            ) {
                                Text(
                                    text = when {
                                        registerCodeBusy -> "发送中…"
                                        registerCountdown > 0 -> "${registerCountdown}s 后重发"
                                        else -> "获取验证码"
                                    },
                                    fontSize = 12.sp,
                                    maxLines = 1
                                )
                            }
                        }
                        Spacer(Modifier.height(10.dp))
                        var registerShowPassword by rememberSaveable { mutableStateOf(false) }
                        WwmmTextField(
                            value = registerPassword,
                            onValueChange = { registerPassword = it; feedback = null },
                            label = "密码",
                            placeholder = "请设置 8~128 位登录密码",
                            modifier = Modifier.fillMaxWidth(),
                            enabled = !registerBusy,
                            visualTransformation = if (registerShowPassword) {
                                VisualTransformation.None
                            } else {
                                PasswordVisualTransformation()
                            },
                            keyboardOptions = KeyboardOptions(
                                keyboardType = KeyboardType.Password,
                                imeAction = ImeAction.Next
                            ),
                            trailingIcon = {
                                TextButton(onClick = { registerShowPassword = !registerShowPassword }) {
                                    Text(
                                        if (registerShowPassword) "隐藏" else "显示",
                                        fontSize = 12.sp
                                    )
                                }
                            }
                        )
                        Spacer(Modifier.height(10.dp))
                        WwmmTextField(
                            value = registerNickname,
                            onValueChange = { registerNickname = it; feedback = null },
                            label = "昵称（可选）",
                            placeholder = "展示在设备列表中的昵称",
                            modifier = Modifier.fillMaxWidth(),
                            enabled = !registerBusy,
                            keyboardOptions = KeyboardOptions(imeAction = ImeAction.Done)
                        )
                        Spacer(Modifier.height(16.dp))
                        Button(
                            onClick = {
                                if (registerBusy) return@Button
                                val email = registerEmail.trim()
                                val code = registerCode.trim()
                                when {
                                    !isValidEmail(email) -> {
                                        feedback = "请输入有效的邮箱地址。"
                                        feedbackError = true
                                    }
                                    !isValidEmailCode(code) -> {
                                        feedback = "请输入 6 位邮箱验证码。"
                                        feedbackError = true
                                    }
                                    registerPassword.isEmpty() -> {
                                        feedback = "请输入要设置的密码。"
                                        feedbackError = true
                                    }
                                    else -> {
                                        registerBusy = true
                                        scope.launch {
                                            val result = container.networkBridge.register(
                                                email = email,
                                                password = registerPassword,
                                                code = code,
                                                nickname = registerNickname.trim(),
                                                deviceName = deviceName
                                            )
                                            registerBusy = false
                                            when (result) {
                                                is ApiResult.Success -> {
                                                    registerPassword = ""
                                                    registerCode = ""
                                                    onAuthenticated()
                                                }
                                                is ApiResult.Failure -> {
                                                    feedback = result.message.ifBlank {
                                                        "注册失败，请稍后重试。"
                                                    }
                                                    feedbackError = true
                                                }
                                            }
                                        }
                                    }
                                }
                            },
                            enabled = !registerBusy,
                            modifier = Modifier.fillMaxWidth().height(46.dp).actionElevation(colors, 10.dp, !registerBusy),
                            shape = RoundedCornerShape(10.dp),
                            colors = ButtonDefaults.buttonColors(
                                containerColor = colors.buttonPrimary,
                                contentColor = colors.onPrimary
                            )
                        ) {
                            if (registerBusy) {
                                CircularProgressIndicator(
                                    modifier = Modifier.size(18.dp),
                                    strokeWidth = 2.dp,
                                    color = colors.onPrimary
                                )
                                Spacer(Modifier.size(8.dp))
                                Text("注册中…")
                            } else {
                                Text("注册并登录", fontWeight = FontWeight.SemiBold)
                            }
                        }
                    }

                    else -> {
                        // 重置密码
                        WwmmTextField(
                            value = resetEmail,
                            onValueChange = { resetEmail = it; feedback = null },
                            label = "注册邮箱",
                            placeholder = "请输入注册邮箱",
                            modifier = Modifier.fillMaxWidth(),
                            enabled = !resetBusy,
                            keyboardOptions = KeyboardOptions(
                                keyboardType = KeyboardType.Email,
                                imeAction = ImeAction.Next
                            )
                        )
                        Spacer(Modifier.height(10.dp))
                        Row(
                            modifier = Modifier.fillMaxWidth(),
                            verticalAlignment = Alignment.Top
                        ) {
                            WwmmTextField(
                                value = resetCode,
                                onValueChange = { raw ->
                                    resetCode = raw.filter { it.isDigit() }.take(6)
                                    feedback = null
                                },
                                label = "6 位验证码",
                                placeholder = "000000",
                                modifier = Modifier.weight(1f),
                                enabled = !resetBusy,
                                keyboardOptions = KeyboardOptions(
                                    keyboardType = KeyboardType.Number,
                                    imeAction = ImeAction.Next
                                ),
                                textStyle = TextStyle(
                                    fontFamily = FontFamily.Monospace,
                                    fontWeight = FontWeight.SemiBold,
                                    fontSize = 17.sp,
                                    letterSpacing = 3.sp,
                                    textAlign = TextAlign.Center
                                )
                            )
                            Spacer(Modifier.size(8.dp))
                            OutlinedButton(
                                onClick = {
                                    if (resetCodeBusy || resetCountdown > 0) return@OutlinedButton
                                    val email = resetEmail.trim()
                                    if (!isValidEmail(email)) {
                                        feedback = "请输入有效的注册邮箱。"
                                        feedbackError = true
                                        return@OutlinedButton
                                    }
                                    resetCodeBusy = true
                                    scope.launch {
                                        val result = container.networkBridge.sendEmailCode(email, "reset_password")
                                        resetCodeBusy = false
                                        applyEmailCodeResult(result, forReset = true)
                                    }
                                },
                                enabled = !resetBusy && !resetCodeBusy && resetCountdown == 0,
                                modifier = Modifier.padding(top = 6.dp).height(54.dp),
                                shape = RoundedCornerShape(10.dp)
                            ) {
                                Text(
                                    text = when {
                                        resetCodeBusy -> "发送中…"
                                        resetCountdown > 0 -> "${resetCountdown}s 后重发"
                                        else -> "获取验证码"
                                    },
                                    fontSize = 12.sp,
                                    maxLines = 1
                                )
                            }
                        }
                        Spacer(Modifier.height(10.dp))
                        var resetShowPassword by rememberSaveable { mutableStateOf(false) }
                        WwmmTextField(
                            value = resetPassword,
                            onValueChange = { resetPassword = it; feedback = null },
                            label = "新密码",
                            placeholder = "请设置 8~128 位新密码",
                            modifier = Modifier.fillMaxWidth(),
                            enabled = !resetBusy,
                            visualTransformation = if (resetShowPassword) {
                                VisualTransformation.None
                            } else {
                                PasswordVisualTransformation()
                            },
                            keyboardOptions = KeyboardOptions(
                                keyboardType = KeyboardType.Password,
                                imeAction = ImeAction.Done
                            ),
                            trailingIcon = {
                                TextButton(onClick = { resetShowPassword = !resetShowPassword }) {
                                    Text(
                                        if (resetShowPassword) "隐藏" else "显示",
                                        fontSize = 12.sp
                                    )
                                }
                            }
                        )
                        Spacer(Modifier.height(16.dp))
                        Button(
                            onClick = {
                                if (resetBusy) return@Button
                                val email = resetEmail.trim()
                                val code = resetCode.trim()
                                when {
                                    !isValidEmail(email) -> {
                                        feedback = "请输入有效的注册邮箱。"
                                        feedbackError = true
                                    }
                                    !isValidEmailCode(code) -> {
                                        feedback = "请输入 6 位邮箱验证码。"
                                        feedbackError = true
                                    }
                                    resetPassword.isEmpty() -> {
                                        feedback = "请输入新密码。"
                                        feedbackError = true
                                    }
                                    else -> {
                                        resetBusy = true
                                        scope.launch {
                                            val result = container.networkBridge.resetPassword(
                                                email = email,
                                                code = code,
                                                newPassword = resetPassword
                                            )
                                            resetBusy = false
                                            when (result) {
                                                is ApiResult.Success -> {
                                                    loginEmail = email
                                                    resetCode = ""
                                                    resetPassword = ""
                                                    loginPassword = ""
                                                    feedback = "密码重置成功，请使用新密码登录。"
                                                    feedbackError = false
                                                    tab = 0
                                                }
                                                is ApiResult.Failure -> {
                                                    feedback = result.message.ifBlank {
                                                        "重置密码失败，请稍后重试。"
                                                    }
                                                    feedbackError = true
                                                }
                                            }
                                        }
                                    }
                                }
                            },
                            enabled = !resetBusy,
                            modifier = Modifier.fillMaxWidth().height(46.dp).actionElevation(colors, 10.dp, !resetBusy),
                            shape = RoundedCornerShape(10.dp),
                            colors = ButtonDefaults.buttonColors(
                                containerColor = colors.buttonPrimary,
                                contentColor = colors.onPrimary
                            )
                        ) {
                            if (resetBusy) {
                                CircularProgressIndicator(
                                    modifier = Modifier.size(18.dp),
                                    strokeWidth = 2.dp,
                                    color = colors.onPrimary
                                )
                                Spacer(Modifier.size(8.dp))
                                Text("重置中…")
                            } else {
                                Text("确认重置", fontWeight = FontWeight.SemiBold)
                            }
                        }
                    }
                }
                val message = feedback
                if (message != null) {
                    Spacer(Modifier.height(12.dp))
                    OutlineBox(
                        modifier = Modifier.fillMaxWidth(),
                        selected = !feedbackError
                    ) {
                        Text(
                            text = message,
                            color = if (feedbackError) colors.dangerFg else colors.lanBadgeFg,
                            fontSize = 13.sp,
                            lineHeight = 18.sp
                        )
                    }
                }
                Spacer(Modifier.height(16.dp))
            }
            Spacer(Modifier.height(8.dp))
            OutlinedButton(
                onClick = onBack,
                modifier = Modifier.fillMaxWidth().height(46.dp),
                shape = RoundedCornerShape(10.dp)
            ) {
                Text(
                    text = "暂不登录，仅使用局域网发现",
                    color = colors.textPrimary,
                    fontWeight = FontWeight.Medium
                )
            }
            Spacer(Modifier.height(6.dp))
            Text(
                text = "账号仅用于同步同账号设备，局域网直连无需登录。",
                color = colors.textMuted,
                fontSize = 11.sp,
                modifier = Modifier.fillMaxWidth(),
                textAlign = TextAlign.Center
            )
        }
    }
}
