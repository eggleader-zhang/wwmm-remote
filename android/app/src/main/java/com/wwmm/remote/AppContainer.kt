package com.wwmm.remote

import android.content.Context
import com.wwmm.remote.core.AppUpdater
import com.wwmm.remote.core.DeviceIdentityStore
import com.wwmm.remote.core.DeviceRepository
import com.wwmm.remote.core.LanDiscovery
import com.wwmm.remote.core.LanPairing
import com.wwmm.remote.core.NetworkBridge
import com.wwmm.remote.core.RemoteSessionController
import com.wwmm.remote.core.UserPreferences
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.distinctUntilChanged
import kotlinx.coroutines.flow.map
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicLong

/** 全局安全告警事件（带自增 ID，便于 UI 区分连续同类告警）。 */
data class SafetyAlert(val id: Long, val message: String)

/**
 * 应用级依赖容器（单例）。
 *
 * 统一持有身份加密仓库、局域网发现/配对、公网辅助进程桥接、融合设备仓库与远控会话控制器；
 * 主入口与远程桌面 Activity 共用同一个 [remoteSessionController] 实例，
 * 从而保证折叠屏展开、合盖外屏与半折悬停切换时远控会话零断连。
 */
class AppContainer private constructor(context: Context) {
    companion object {
        @Volatile
        private var instance: AppContainer? = null

        /** 获取进程级单例；首次调用时创建并返回。 */
        fun get(context: Context): AppContainer {
            val appContext = context.applicationContext
            return instance ?: synchronized(this) {
                instance ?: AppContainer(appContext).also { instance = it }
            }
        }
    }

    private val appContext: Context = context.applicationContext
    private val appScope = CoroutineScope(SupervisorJob() + Dispatchers.Default)
    private val started = AtomicBoolean(false)
    private val alertCounter = AtomicLong(0)

    val identityStore: DeviceIdentityStore = DeviceIdentityStore.forContext(appContext)
    val lanDiscovery: LanDiscovery = LanDiscovery(appContext, identityStore, appScope)
    val lanPairing: LanPairing = LanPairing(identityStore)
    val networkBridge: NetworkBridge = NetworkBridge(appContext, identityStore)
    val deviceRepository: DeviceRepository = DeviceRepository(
        lanDiscovery = lanDiscovery,
        identityStore = identityStore,
        networkBridge = networkBridge,
        scope = appScope
    )
    val remoteSessionController: RemoteSessionController =
        RemoteSessionController(identityStore, networkBridge, devices = deviceRepository.devices)
    // 在线更新引擎单例：启动后静默检查一次，失败不弹窗打扰用户。
    val appUpdater: AppUpdater = AppUpdater(appContext)

    /** 云端账号服务是否已配置；未配置时不展示任何错误端点信息。 */
    private val _cloudConfigured = MutableStateFlow(false)
    val cloudConfigured: StateFlow<Boolean> = _cloudConfigured.asStateFlow()

    /** 全局安全告警状态；UI 弹窗读取并确认后调用 [dismissSafetyAlert] 清除。 */
    private val _safetyAlert = MutableStateFlow<SafetyAlert?>(null)
    val safetyAlert: StateFlow<SafetyAlert?> = _safetyAlert.asStateFlow()

    /**
     * 应用启动后异步初始化：加载身份、同步用户偏好、启停局域网发现、启动公网辅助进程，
     * 并订阅全局安全告警。所有外部依赖调用均安全捕获异常，不因网络或后台状态导致 UI 崩溃。
     */
    fun start() {
        if (!started.compareAndSet(false, true)) return
        // 先订阅告警流，避免初始化阶段遗漏公钥 TOFU 变更等安全提示。
        appScope.launch {
            networkBridge.securityAlerts.collect { publishSafetyAlert(it) }
        }
        appScope.launch {
            remoteSessionController.safetyAlerts.collect { publishSafetyAlert(it) }
        }
        appScope.launch {
            runCatching { identityStore.load() }
            val prefs = identityStore.snapshot().preferences
            // 身份加载完成后将持久化偏好同步到已创建的会话控制器。
            remoteSessionController.setTouchMode(prefs.defaultTouchMode)
            runCatching { remoteSessionController.setClipboardSyncEnabled(prefs.autoClipboard) }
            applyLanDiscovery(prefs.lanDiscoveryEnabled)
            runCatching { networkBridge.start() }
            runCatching { _cloudConfigured.value = networkBridge.cloudStatus() }
            // 登录状态变化不影响局域网发现开关，始终按用户偏好实时启停。
            identityStore.state
                .map { it.preferences.lanDiscoveryEnabled }
                .distinctUntilChanged()
                .collect { enabled -> applyLanDiscovery(enabled) }
        }
        // 应用启动后静默检查一次 GitHub Releases 更新（失败保持静默）。
        runCatching { appUpdater.checkSilently() }
    }

    /** 更新用户偏好并持久化到加密身份仓库。 */
    suspend fun updatePreferences(transform: (UserPreferences) -> UserPreferences) {
        identityStore.updatePreferences(transform)
    }

    /** 安全启停局域网发现，避免系统 NsdManager 异常冒泡导致崩溃。 */
    private fun applyLanDiscovery(enabled: Boolean) {
        runCatching {
            if (enabled) lanDiscovery.start() else lanDiscovery.stop()
        }
    }

    private fun publishSafetyAlert(message: String) {
        val clean = message.trim().take(300)
        if (clean.isEmpty()) return
        _safetyAlert.value = SafetyAlert(alertCounter.incrementAndGet(), clean)
    }

    /** 确认并关闭当前安全告警（仅当 ID 匹配时清除，避免误清后续新告警）。 */
    fun dismissSafetyAlert(id: Long) {
        _safetyAlert.update { current -> if (current?.id == id) null else current }
    }
}
