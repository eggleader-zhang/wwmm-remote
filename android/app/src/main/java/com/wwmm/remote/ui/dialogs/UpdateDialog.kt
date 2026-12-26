package com.wwmm.remote.ui.dialogs

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.LifecycleEventObserver
import androidx.lifecycle.compose.LocalLifecycleOwner
import com.wwmm.remote.BuildConfig
import com.wwmm.remote.core.UpdateState
import com.wwmm.remote.ui.theme.LocalWwmmColors
import java.util.Locale

/**
 * 在线更新弹窗：覆盖检查中、已是最新、发现新版本（版本号 + 更新日志 + 下载/浏览器下载）、
 * 下载中（进度条 + 百分比 + 已下载/总大小 + 取消）、准备安装（未知来源权限引导 + 立即安装）与失败重试。
 */
@Composable
fun UpdateDialog(
    state: UpdateState,
    onDismiss: () -> Unit,
    onCheckAgain: () -> Unit,
    onDownload: (com.wwmm.remote.core.ReleaseInfo) -> Unit,
    onCancelDownload: () -> Unit,
    onInstall: (java.io.File) -> Unit,
    onOpenBrowser: (com.wwmm.remote.core.ReleaseInfo) -> Unit,
    onOpenInstallPermissionSettings: () -> Unit,
    canInstallProvider: () -> Boolean,
    modifier: Modifier = Modifier
) {
    val colors = LocalWwmmColors.current
    // 监听生命周期 ON_RESUME，用户从系统未知来源授权页返回后刷新权限状态。
    val lifecycleOwner = LocalLifecycleOwner.current
    var resumeTick by remember { mutableIntStateOf(0) }
    DisposableEffect(lifecycleOwner) {
        val observer = LifecycleEventObserver { _, event ->
            if (event == Lifecycle.Event.ON_RESUME) resumeTick++
        }
        lifecycleOwner.lifecycle.addObserver(observer)
        onDispose { lifecycleOwner.lifecycle.removeObserver(observer) }
    }
    val canInstall = remember(resumeTick, state) { canInstallProvider() }

    val title: String = when (state) {
        UpdateState.Idle -> "检查更新"
        UpdateState.Checking -> "检查更新"
        UpdateState.UpToDate -> "已是最新版本"
        is UpdateState.Available -> "发现新版本 v${state.info.version}"
        is UpdateState.Downloading -> "正在下载更新"
        is UpdateState.ReadyToInstall -> "准备安装更新"
        is UpdateState.Error -> "更新失败"
    }

    val dismissAllowed = state !is UpdateState.Downloading && state !is UpdateState.Checking

    AlertDialog(
        onDismissRequest = { if (dismissAllowed) onDismiss() },
        modifier = modifier,
        containerColor = colors.surface,
        title = {
            Text(
                text = title,
                color = colors.textPrimary,
                fontWeight = FontWeight.Bold
            )
        },
        text = {
            Column(
                modifier = Modifier.fillMaxWidth(),
                verticalArrangement = Arrangement.spacedBy(10.dp)
            ) {
                when (state) {
                    UpdateState.Idle -> {
                        Text(
                            text = "当前版本 v${BuildConfig.VERSION_NAME}，点击检查即可从 GitHub Releases 获取最新版本。",
                            color = colors.textSecondary,
                            fontSize = 13.sp,
                            lineHeight = 19.sp
                        )
                    }
                    UpdateState.Checking -> {
                        Row(
                            verticalAlignment = Alignment.CenterVertically,
                            horizontalArrangement = Arrangement.spacedBy(10.dp)
                        ) {
                            CircularProgressIndicator(
                                modifier = Modifier.size(20.dp),
                                strokeWidth = 2.dp,
                                color = colors.primary
                            )
                            Text(
                                text = "正在检查更新…",
                                color = colors.textPrimary,
                                fontSize = 13.sp
                            )
                        }
                    }
                    UpdateState.UpToDate -> {
                        Text(
                            text = "当前已是最新版本 v${BuildConfig.VERSION_NAME}。",
                            color = colors.textPrimary,
                            fontSize = 13.sp
                        )
                        Text(
                            text = "无需更新，感谢使用 WWMM Remote。",
                            color = colors.textSecondary,
                            fontSize = 12.sp
                        )
                    }
                    is UpdateState.Available -> {
                        Text(
                            text = "当前版本 v${BuildConfig.VERSION_NAME} → 最新版本 v${state.info.version}",
                            color = colors.textSecondary,
                            fontSize = 12.sp
                        )
                        val changelog = state.info.changelog.trim()
                        if (changelog.isNotEmpty()) {
                            Text(
                                text = "更新日志",
                                color = colors.textPrimary,
                                fontSize = 12.sp,
                                fontWeight = FontWeight.SemiBold
                            )
                            Text(
                                text = changelog,
                                color = colors.textSecondary,
                                fontSize = 12.sp,
                                lineHeight = 18.sp,
                                modifier = Modifier
                                    .fillMaxWidth()
                                    .heightIn(max = 220.dp)
                                    .verticalScroll(rememberScrollState())
                            )
                        }
                    }
                    is UpdateState.Downloading -> {
                        val percent = (state.progress * 100f).toInt().coerceIn(0, 100)
                        Text(
                            text = "正在下载 v${state.info.version}",
                            color = colors.textPrimary,
                            fontSize = 13.sp
                        )
                        LinearProgressIndicator(
                            progress = { state.progress.coerceIn(0f, 1f) },
                            modifier = Modifier
                                .fillMaxWidth()
                                .height(6.dp)
                                .clip(androidx.compose.foundation.shape.RoundedCornerShape(999.dp)),
                            color = colors.primary,
                            trackColor = colors.border
                        )
                        Text(
                            text = "$percent% · ${formatBytes(state.downloadedBytes)} / ${
                                if (state.totalBytes > 0L) formatBytes(state.totalBytes) else "未知大小"
                            }",
                            color = colors.textSecondary,
                            fontSize = 12.sp
                        )
                        Text(
                            text = "下载完成后将自动校验 SHA-256 完整性。",
                            color = colors.textMuted,
                            fontSize = 11.sp
                        )
                    }
                    is UpdateState.ReadyToInstall -> {
                        Text(
                            text = "v${state.info.version} 已下载并校验完成，可以安装。",
                            color = colors.textPrimary,
                            fontSize = 13.sp
                        )
                        if (android.os.Build.VERSION.SDK_INT >= android.os.Build.VERSION_CODES.O && !canInstall) {
                            Text(
                                text = "系统尚未允许本应用安装未知来源应用，请先开启权限后再安装。",
                                color = colors.relayBadgeFg,
                                fontSize = 12.sp,
                                lineHeight = 18.sp
                            )
                            OutlinedButton(
                                onClick = onOpenInstallPermissionSettings,
                                modifier = Modifier.fillMaxWidth(),
                                shape = androidx.compose.foundation.shape.RoundedCornerShape(10.dp)
                            ) {
                                Text("开启未知来源安装权限", fontSize = 13.sp)
                            }
                        } else {
                            Text(
                                text = "点击“立即安装”将唤起系统安装器完成升级。",
                                color = colors.textSecondary,
                                fontSize = 12.sp
                            )
                        }
                    }
                    is UpdateState.Error -> {
                        Text(
                            text = state.message,
                            color = colors.dangerFg,
                            fontSize = 13.sp,
                            lineHeight = 19.sp
                        )
                        Text(
                            text = "当前版本 v${BuildConfig.VERSION_NAME}",
                            color = colors.textMuted,
                            fontSize = 11.sp
                        )
                    }
                }
            }
        },
        confirmButton = {
            when (state) {
                UpdateState.Idle -> {
                    Button(
                        onClick = onCheckAgain,
                        shape = androidx.compose.foundation.shape.RoundedCornerShape(10.dp),
                        colors = ButtonDefaults.buttonColors(
                            containerColor = colors.buttonPrimary,
                            contentColor = colors.onPrimary
                        )
                    ) {
                        Text("检查更新")
                    }
                }
                UpdateState.Checking -> {
                    TextButton(onClick = {}, enabled = false) {
                        Text("请稍候")
                    }
                }
                UpdateState.UpToDate -> {
                    TextButton(onClick = onDismiss) {
                        Text("关闭")
                    }
                }
                is UpdateState.Available -> {
                    Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        OutlinedButton(
                            onClick = { onOpenBrowser(state.info) },
                            shape = androidx.compose.foundation.shape.RoundedCornerShape(10.dp)
                        ) {
                            Text("浏览器下载", fontSize = 12.sp)
                        }
                        Button(
                            onClick = { onDownload(state.info) },
                            shape = androidx.compose.foundation.shape.RoundedCornerShape(10.dp),
                            colors = ButtonDefaults.buttonColors(
                                containerColor = colors.buttonPrimary,
                                contentColor = colors.onPrimary
                            )
                        ) {
                            Text("立即下载安装", fontSize = 12.sp)
                        }
                    }
                }
                is UpdateState.Downloading -> {
                    TextButton(onClick = onCancelDownload) {
                        Text("取消下载", color = colors.dangerFg)
                    }
                }
                is UpdateState.ReadyToInstall -> {
                    Button(
                        onClick = { onInstall(state.apkFile) },
                        shape = androidx.compose.foundation.shape.RoundedCornerShape(10.dp),
                        colors = ButtonDefaults.buttonColors(
                            containerColor = colors.buttonPrimary,
                            contentColor = colors.onPrimary
                        )
                    ) {
                        Text("立即安装")
                    }
                }
                is UpdateState.Error -> {
                    Button(
                        onClick = onCheckAgain,
                        shape = androidx.compose.foundation.shape.RoundedCornerShape(10.dp),
                        colors = ButtonDefaults.buttonColors(
                            containerColor = colors.buttonPrimary,
                            contentColor = colors.onPrimary
                        )
                    ) {
                        Text("重试")
                    }
                }
            }
        },
        dismissButton = {
            when (state) {
                UpdateState.Idle,
                UpdateState.Checking,
                UpdateState.UpToDate -> Unit
                is UpdateState.Available -> {
                    TextButton(onClick = onDismiss) {
                        Text("稍后")
                    }
                }
                is UpdateState.Downloading -> Unit
                is UpdateState.ReadyToInstall -> {
                    TextButton(onClick = onDismiss) {
                        Text("稍后安装")
                    }
                }
                is UpdateState.Error -> {
                    TextButton(onClick = onDismiss) {
                        Text("关闭")
                    }
                }
            }
        }
    )
}

/** 格式化下载字节数。 */
private fun formatBytes(bytes: Long): String {
    if (bytes < 1024L) return "$bytes B"
    val kb = bytes / 1024.0
    if (kb < 1024.0) return String.format(Locale.ROOT, "%.1f KB", kb)
    val mb = kb / 1024.0
    return String.format(Locale.ROOT, "%.2f MB", mb)
}
