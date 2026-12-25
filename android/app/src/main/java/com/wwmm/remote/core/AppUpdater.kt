package com.wwmm.remote.core

import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.Build
import android.provider.Settings
import androidx.core.content.FileProvider
import com.wwmm.remote.BuildConfig
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.contentOrNull
import java.io.File
import java.io.IOException
import java.net.HttpURLConnection
import java.net.URL
import java.security.MessageDigest
import java.util.Locale

/** 在线更新来源常量：与桌面端发版仓库和资产命名保持完全一致。 */
const val UPDATE_REPO = "eggleader-zhang/wwmm-remote"
const val UPDATE_APK_ASSET = "WWMM-Remote.apk"
const val UPDATE_CHECKSUM_ASSET = "SHA256SUMS.txt"
const val UPDATE_API_LATEST_URL =
    "https://api.github.com/repos/$UPDATE_REPO/releases/latest"
const val UPDATE_RELEASES_LATEST_URL =
    "https://github.com/$UPDATE_REPO/releases/latest"
const val UPDATE_DOWNLOAD_BASE_URL =
    "https://github.com/$UPDATE_REPO/releases/download"

/** 远端发布信息（来自 GitHub API 或重定向兜底通道）。 */
data class ReleaseInfo(
    val tagName: String,
    val version: String,
    val changelog: String,
    val htmlUrl: String,
    val apkUrl: String,
    val checksumUrl: String = ""
) {
    /** 与 GitHub API 字段 body 对齐的更新日志别名。 */
    val body: String get() = changelog
}

/** 在线更新状态机。 */
sealed interface UpdateState {
    data object Idle : UpdateState
    data object Checking : UpdateState
    data object UpToDate : UpdateState
    data class Available(val info: ReleaseInfo) : UpdateState
    data class Downloading(
        val info: ReleaseInfo,
        val progress: Float,
        val downloadedBytes: Long,
        val totalBytes: Long
    ) : UpdateState
    data class ReadyToInstall(val info: ReleaseInfo, val apkFile: File) : UpdateState
    data class Error(val message: String) : UpdateState
}

/** 解析后的语义化版本：数字段 + 可选预发布标识列表。 */
private data class ParsedVersion(
    val core: List<Int>,
    val prerelease: List<String>?
)

/** 解析形如 v3.2.0 / 3.2.0-beta.1 的版本串；非法时返回 null。 */
private fun parseVersion(raw: String): ParsedVersion? {
    var text = raw.trim()
    if (text.isEmpty()) return null
    if (text.startsWith("v") || text.startsWith("V")) text = text.substring(1)
    // 忽略构建元数据（+build）。
    text = text.substringBefore('+')
    if (text.isEmpty()) return null
    val dashIndex = text.indexOf('-')
    val corePart = if (dashIndex >= 0) text.substring(0, dashIndex) else text
    val prePart = if (dashIndex >= 0) text.substring(dashIndex + 1) else null
    if (corePart.isEmpty() || !Regex("""^\d+(\.\d+)*$""").matches(corePart)) return null
    val core = corePart.split('.').map { it.toIntOrNull() ?: return null }
    val prerelease = if (prePart == null) {
        null
    } else {
        val parts = prePart.split('.').filter { it.isNotEmpty() }
        if (parts.isEmpty()) return null
        parts
    }
    return ParsedVersion(core, prerelease)
}

/** 语义化版本比较：返回负数 / 0 / 正数。 */
private fun compareVersions(remote: ParsedVersion, current: ParsedVersion): Int {
    val maxCore = maxOf(remote.core.size, current.core.size)
    for (i in 0 until maxCore) {
        val a = remote.core.getOrElse(i) { 0 }
        val b = current.core.getOrElse(i) { 0 }
        if (a != b) return a.compareTo(b)
    }
    val aPre = remote.prerelease
    val bPre = current.prerelease
    if (aPre == null && bPre == null) return 0
    // 正式版高于同核心号的预发布版。
    if (aPre == null) return 1
    if (bPre == null) return -1
    val maxPre = maxOf(aPre.size, bPre.size)
    for (i in 0 until maxPre) {
        if (i >= aPre.size) return -1
        if (i >= bPre.size) return 1
        val x = aPre[i]
        val y = bPre[i]
        val xn = x.toIntOrNull()
        val yn = y.toIntOrNull()
        when {
            xn != null && yn != null -> if (xn != yn) return xn.compareTo(yn)
            xn != null -> return -1 // 数字标识优先级低于字母标识
            yn != null -> return 1
            else -> {
                val cmp = x.compareTo(y)
                if (cmp != 0) return cmp
            }
        }
    }
    return 0
}

/**
 * 纯函数：判断远端版本是否比当前版本更新。
 * 正确支持 v 前缀、多段数字对比、预发布后缀（3.2.0-beta.1 < 3.2.0）以及非法串兜底。
 */
fun isNewerVersion(remote: String, current: String): Boolean {
    val remoteVersion = parseVersion(remote) ?: return false
    val currentVersion = parseVersion(current) ?: return false
    return compareVersions(remoteVersion, currentVersion) > 0
}

/** 读取 JSON 对象中的字符串字段，非字符串时返回空串。 */
private fun JsonObject.stringField(name: String): String =
    (this[name] as? JsonPrimitive)?.contentOrNull.orEmpty()

/** 根据 tag 构造发布信息与资产下载直链。 */
private fun releaseInfoForTag(tag: String, htmlUrl: String = ""): ReleaseInfo {
    val cleanTag = tag.trim()
    val version = cleanTag.removePrefix("v").removePrefix("V")
    val base = "$UPDATE_DOWNLOAD_BASE_URL/$cleanTag"
    return ReleaseInfo(
        tagName = cleanTag,
        version = version,
        changelog = "",
        htmlUrl = htmlUrl.ifBlank { "https://github.com/$UPDATE_REPO/releases/tag/$cleanTag" },
        apkUrl = "$base/$UPDATE_APK_ASSET",
        checksumUrl = "$base/$UPDATE_CHECKSUM_ASSET"
    )
}

/**
 * 纯函数：解析 GitHub Releases latest JSON，提取版本号、更新日志、发布页与 APK 资产直链。
 * 无法解析或缺少 tag_name 时返回 null。
 */
fun parseReleaseJson(jsonText: String): ReleaseInfo? {
    val root = runCatching { Json.parseToJsonElement(jsonText) }.getOrNull() as? JsonObject
        ?: return null
    val tag = root.stringField("tag_name").trim()
    if (tag.isEmpty()) return null
    val body = root.stringField("body")
    val htmlUrl = root.stringField("html_url")
    var apkUrl = ""
    var checksumUrl = ""
    val assets = root["assets"] as? JsonArray
    assets?.forEach { element ->
        val obj = element as? JsonObject ?: return@forEach
        val name = obj.stringField("name")
        val url = obj.stringField("browser_download_url")
        if (name == UPDATE_APK_ASSET && url.isNotBlank()) apkUrl = url
        if (name == UPDATE_CHECKSUM_ASSET && url.isNotBlank()) checksumUrl = url
    }
    val fallback = releaseInfoForTag(tag, htmlUrl)
    return ReleaseInfo(
        tagName = tag,
        version = fallback.version,
        changelog = body,
        htmlUrl = fallback.htmlUrl,
        apkUrl = apkUrl.ifBlank { fallback.apkUrl },
        checksumUrl = checksumUrl.ifBlank { fallback.checksumUrl }
    )
}

/** 纯函数：从 GitHub Releases 重定向后的最终 URL 中提取 tag（如 v3.2.0）。 */
fun parseTagFromRedirectUrl(url: String): String? {
    val match = Regex("""/releases/tag/([^/?#]+)""").find(url) ?: return null
    val tag = match.groupValues.getOrNull(1)?.trim().orEmpty()
    return tag.takeIf { it.isNotEmpty() }
}

/** 纯函数：从 SHA256SUMS.txt 文本中匹配目标资产文件名的 SHA-256（小写十六进制）。 */
fun parseSha256Sums(text: String, assetName: String): String? {
    val hashPattern = Regex("""^[0-9a-fA-F]{64}$""")
    for (line in text.lineSequence()) {
        val trimmed = line.trim()
        if (trimmed.isEmpty() || trimmed.startsWith("#")) continue
        val tokens = trimmed.split(Regex("""\s+"""))
        if (tokens.size < 2) continue
        val hash = tokens[0]
        if (!hashPattern.matches(hash)) continue
        val rawName = tokens[1].trimStart('*').trim()
        val name = rawName.substringAfterLast('/')
        if (name == assetName) return hash.lowercase(Locale.ROOT)
    }
    return null
}

/**
 * 应用内在线更新引擎：
 * - 双通道查询（GitHub API 优先，403/429 或不可达时通过 releases/latest 重定向兜底）；
 * - 流式下载 APK 至 cacheDir/updates/，必要时校验 SHA-256；
 * - 通过 FileProvider 唤起系统安装器并处理未知来源安装权限引导。
 */
class AppUpdater(private val context: Context) {
    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.IO)

    private val _state = MutableStateFlow<UpdateState>(UpdateState.Idle)
    val state: StateFlow<UpdateState> = _state.asStateFlow()

    private var checkJob: Job? = null
    private var downloadJob: Job? = null

    @Volatile
    private var activeDownloadConnection: HttpURLConnection? = null

    /** 当前安装包版本号（由三端统一构建脚本注入）。 */
    val currentVersion: String
        get() = BuildConfig.VERSION_NAME

    /** 手动检查更新：失败时进入 Error 状态由弹窗提示重试。 */
    fun checkForUpdates() {
        startCheck(silent = false)
    }

    /** 静默检查更新：失败不打扰用户，状态回落 Idle。 */
    fun checkSilently() {
        startCheck(silent = true)
    }

    private fun startCheck(silent: Boolean) {
        if (checkJob?.isActive == true || downloadJob?.isActive == true) return
        _state.value = UpdateState.Checking
        checkJob = scope.launch {
            try {
                val info = fetchLatestRelease() ?: throw IOException("无法获取更新信息。")
                val remoteVersion = info.tagName.ifBlank { info.version }
                if (isNewerVersion(remoteVersion, currentVersion)) {
                    _state.value = UpdateState.Available(info)
                } else {
                    _state.value = UpdateState.UpToDate
                }
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (error: Throwable) {
                if (silent) {
                    _state.value = UpdateState.Idle
                } else {
                    _state.value = UpdateState.Error(
                        error.message?.trim()?.takeIf { it.isNotEmpty() }
                            ?: "检查更新失败，请检查网络后重试。"
                    )
                }
            }
        }
    }

    /** 双通道查询最新发布信息。 */
    private fun fetchLatestRelease(): ReleaseInfo? {
        val apiText = runCatching { readText(UPDATE_API_LATEST_URL) }.getOrNull()
        if (apiText != null) {
            parseReleaseJson(apiText)?.let { return it }
        }
        // API 限流、不可达或解析失败时，兜底跟踪 releases/latest 重定向 URL。
        return fetchReleaseFromRedirect()
    }

    /** 跟踪 releases/latest 重定向，从最终 URL 的 /releases/tag/<tag> 解析版本并构造直链。 */
    private fun fetchReleaseFromRedirect(): ReleaseInfo? {
        var current = URL(UPDATE_RELEASES_LATEST_URL)
        repeat(6) {
            val connection = (current.openConnection() as? HttpURLConnection) ?: return null
            connection.instanceFollowRedirects = false
            connection.requestMethod = "GET"
            connection.connectTimeout = 10_000
            connection.readTimeout = 10_000
            connection.setRequestProperty("User-Agent", USER_AGENT)
            connection.setRequestProperty("Accept", "text/html,application/xhtml+xml")
            try {
                val code = connection.responseCode
                if (code in 300..399) {
                    val location = connection.getHeaderField("Location") ?: return null
                    current = URL(current, location)
                    parseTagFromRedirectUrl(current.toString())?.let { tag ->
                        return releaseInfoForTag(tag, current.toString())
                    }
                } else if (code in 200..299) {
                    val finalUrl = connection.url.toString()
                    val tag = parseTagFromRedirectUrl(finalUrl)
                        ?: parseTagFromRedirectUrl(current.toString())
                        ?: return null
                    return releaseInfoForTag(tag, finalUrl)
                } else {
                    return null
                }
            } finally {
                runCatching { connection.disconnect() }
            }
        }
        return null
    }

    /** 构造带超时与 UA 的 HttpURLConnection。 */
    private fun openConnection(url: URL): HttpURLConnection {
        val connection = (url.openConnection() as? HttpURLConnection)
            ?: throw IOException("不支持的下载地址。")
        connection.requestMethod = "GET"
        connection.connectTimeout = 10_000
        connection.readTimeout = 15_000
        connection.instanceFollowRedirects = true
        connection.setRequestProperty("User-Agent", USER_AGENT)
        connection.setRequestProperty("Accept", "application/octet-stream,text/plain,*/*")
        return connection
    }

    /** 读取远程 UTF-8 文本，非 2xx 响应抛出 IOException。 */
    private fun readText(url: String): String {
        val connection = openConnection(URL(url))
        try {
            val code = connection.responseCode
            if (code !in 200..299) throw IOException("HTTP $code")
            connection.inputStream.use { input ->
                return input.readBytes().toString(Charsets.UTF_8)
            }
        } finally {
            runCatching { connection.disconnect() }
        }
    }

    /**
     * 下载更新 APK：
     * 先创建 cacheDir/updates/ 并清理旧 APK，流式写入临时文件并持续回调进度；
     * 下载完成后若能获取校验文件且包含目标资产校验值，则计算 SHA-256 并比对。
     */
    fun downloadUpdate(info: ReleaseInfo) {
        if (downloadJob?.isActive == true) return
        checkJob?.cancel()
        val version = info.version.ifBlank {
            info.tagName.removePrefix("v").removePrefix("V")
        }.ifBlank { "latest" }
        downloadJob = scope.launch {
            val dir = File(context.cacheDir, "updates")
            runCatching { dir.mkdirs() }
            // 清理历史安装包与临时文件，避免缓存目录堆积。
            runCatching {
                dir.listFiles()?.forEach { file ->
                    if (file.isFile && (file.name.endsWith(".apk") || file.name.endsWith(".part"))) {
                        file.delete()
                    }
                }
            }
            val target = File(dir, "WWMM-Remote-$version.apk")
            val temp = File(dir, target.name + ".part")
            var connection: HttpURLConnection? = null
            try {
                connection = openConnection(URL(info.apkUrl))
                activeDownloadConnection = connection
                val code = connection.responseCode
                if (code !in 200..299) throw IOException("下载失败（HTTP $code）。")
                val total = connection.contentLengthLong.takeIf { it > 0L } ?: 0L
                _state.value = UpdateState.Downloading(info, 0f, 0L, total)
                connection.inputStream.use { input ->
                    temp.outputStream().use { output ->
                        val buffer = ByteArray(8192)
                        var downloaded = 0L
                        var lastUpdate = 0L
                        while (isActive) {
                            val read = input.read(buffer)
                            if (read < 0) break
                            if (read == 0) continue
                            output.write(buffer, 0, read)
                            downloaded += read
                            val now = System.currentTimeMillis()
                            if (now - lastUpdate >= 80L || (total > 0L && downloaded >= total)) {
                                lastUpdate = now
                                val progress = if (total > 0L) {
                                    (downloaded.toFloat() / total.toFloat()).coerceIn(0f, 1f)
                                } else {
                                    0f
                                }
                                _state.value = UpdateState.Downloading(
                                    info = info,
                                    progress = progress,
                                    downloadedBytes = downloaded,
                                    totalBytes = total
                                )
                            }
                        }
                    }
                }
                if (!isActive) return@launch
                // 若校验文件可获取且包含目标资产，则强制校验 SHA-256。
                val expected = runCatching { fetchChecksum(info) }.getOrNull()
                if (!expected.isNullOrBlank()) {
                    val actual = sha256OfFile(temp)
                    if (!actual.equals(expected, ignoreCase = true)) {
                        temp.delete()
                        _state.value = UpdateState.Error("安装包完整性校验失败，请重新下载。")
                        return@launch
                    }
                }
                if (target.exists()) target.delete()
                if (!temp.renameTo(target)) {
                    temp.copyTo(target, overwrite = true)
                    temp.delete()
                }
                _state.value = UpdateState.ReadyToInstall(info, target)
            } catch (cancelled: CancellationException) {
                runCatching { temp.delete() }
                _state.value = UpdateState.Available(info)
                throw cancelled
            } catch (error: Throwable) {
                runCatching { temp.delete() }
                if (!isActive) {
                    _state.value = UpdateState.Available(info)
                    return@launch
                }
                _state.value = UpdateState.Error(
                    error.message?.trim()?.takeIf { it.isNotEmpty() }
                        ?: "下载失败，请稍后重试。"
                )
            } finally {
                activeDownloadConnection = null
                runCatching { connection?.disconnect() }
            }
        }
    }

    /** 取消下载并清理临时文件，状态回到可重新下载的 Available。 */
    fun cancelDownload() {
        activeDownloadConnection?.let { runCatching { it.disconnect() } }
        downloadJob?.cancel()
    }

    /** 读取并解析 SHA256SUMS.txt，匹配目标 APK 的校验值；失败或缺失返回 null。 */
    private fun fetchChecksum(info: ReleaseInfo): String? {
        if (info.checksumUrl.isBlank()) return null
        val text = runCatching { readText(info.checksumUrl) }.getOrNull() ?: return null
        return parseSha256Sums(text, UPDATE_APK_ASSET)
    }

    /** 计算文件 SHA-256 小写十六进制字符串。 */
    private fun sha256OfFile(file: File): String {
        val digest = MessageDigest.getInstance("SHA-256")
        file.inputStream().use { input ->
            val buffer = ByteArray(8192)
            while (true) {
                val read = input.read(buffer)
                if (read < 0) break
                if (read > 0) digest.update(buffer, 0, read)
            }
        }
        return digest.digest().joinToString("") { byte -> "%02x".format(byte.toInt() and 0xff) }
    }

    /** Android 8+ 检查是否已授予“安装未知应用”权限。 */
    fun canRequestPackageInstalls(): Boolean =
        Build.VERSION.SDK_INT < Build.VERSION_CODES.O ||
            context.packageManager.canRequestPackageInstalls()

    /** 引导跳转系统“安装未知应用”授权页。 */
    fun openInstallPermissionSettings(): Boolean = runCatching {
        val intent = Intent(
            Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES,
            Uri.parse("package:${context.packageName}")
        ).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
        context.startActivity(intent)
        true
    }.getOrDefault(false)

    /**
     * 通过 FileProvider 唤起系统安装器。
     * 未授予未知来源安装权限时自动跳转授权设置并返回 false。
     */
    fun installApk(apkFile: File): Boolean {
        if (!apkFile.isFile) {
            _state.value = UpdateState.Error("安装包不存在，请重新下载。")
            return false
        }
        if (!canRequestPackageInstalls()) {
            openInstallPermissionSettings()
            return false
        }
        return runCatching {
            val uri = FileProvider.getUriForFile(
                context,
                "${context.packageName}.fileprovider",
                apkFile
            )
            val intent = Intent(Intent.ACTION_VIEW).apply {
                setDataAndType(uri, "application/vnd.android.package-archive")
                addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_ACTIVITY_NEW_TASK)
            }
            context.startActivity(intent)
            true
        }.onFailure { error ->
            _state.value = UpdateState.Error(
                error.message?.trim()?.takeIf { it.isNotEmpty() } ?: "无法唤起系统安装器。"
            )
        }.getOrDefault(false)
    }

    /** 浏览器打开 APK 直链兜底下载。 */
    fun openInBrowser(info: ReleaseInfo): Boolean = runCatching {
        val intent = Intent(Intent.ACTION_VIEW, Uri.parse(info.apkUrl))
            .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
        context.startActivity(intent)
        true
    }.getOrDefault(false)

    companion object {
        private const val USER_AGENT = "WWMM-Remote-Android"
    }
}
