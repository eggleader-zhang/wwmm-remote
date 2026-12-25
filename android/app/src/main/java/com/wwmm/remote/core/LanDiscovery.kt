package com.wwmm.remote.core

import android.content.Context
import android.net.nsd.NsdManager
import android.net.nsd.NsdServiceInfo
import android.net.wifi.WifiManager
import android.os.Build
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.launch
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import java.net.Inet6Address
import java.net.InetAddress
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.Executors

/** 桌面端 DesktopAccess 枚举，取值含义与 src/discovery.h 一致。 */
enum class DesktopAccess {
    INCOMPATIBLE,
    UNSPECIFIED,
    VIEW_ONLY,
    CONTROL
}

/**
 * 局域网 mDNS 发现的桌面设备。
 *
 * 字段映射严格对齐 `src/discovery.cpp` 的 TXT 记录解析：
 * `v`、`pk`、`name`、`os`、`addr`、`desk`、`input`、`office`、`media`、
 * `adapt`、`mackeys`、`cursor`、`rtt`、`fps`、`hevc`、`yuv444`、
 * `cshape`、`capslock`、`qinit`、`stopr`、`link`。
 */
data class LanDevice(
    val publicKey: ByteArray,
    val name: String,
    val os: String,
    val address: String,
    val port: Int,
    val desktop: DesktopAccess = DesktopAccess.UNSPECIFIED,
    val extendedDesktop: Boolean = false,
    val richMedia: Boolean = false,
    val adaptiveVideo: Boolean = false,
    val macKeyboard: Boolean = false,
    val cursorVisibility: Boolean = false,
    val rttProbe: Boolean = false,
    val frameRateControl: Boolean = false,
    val hevc: Boolean = false,
    val hevc444: Boolean = false,
    val codecNegotiation: Boolean = false,
    val cursorShape: Boolean = false,
    val capsLockState: Boolean = false,
    val initialMediaPrefs: Boolean = false,
    val stopReason: Boolean = false,
    val desk: String = "",
    val input: String = "",
    val linkHint: String? = null,
    val lastSeen: Long = 0L
) {
    val publicKeyHex: String get() = publicKey.toHexLower()

    /** TXT 原始字段别名。 */
    val office: Boolean get() = extendedDesktop
    val media: Boolean get() = richMedia
    val qinit: Boolean get() = initialMediaPrefs
    val stopr: Boolean get() = stopReason

    /** 与桌面端 desktopVersion() 完全一致的能力版本换算。 */
    val desktopVersion: Int
        get() = when {
            stopReason -> 23
            initialMediaPrefs -> 22
            capsLockState -> 21
            cursorShape -> 20
            !extendedDesktop -> 0
            !richMedia -> 12
            !adaptiveVideo -> 13
            !cursorVisibility -> if (macKeyboard) 15 else 14
            !rttProbe -> 16
            !frameRateControl -> 17
            codecNegotiation || hevc -> 19
            else -> 18
        }

    /** 是否允许发起桌面请求。 */
    fun canRequestDesktop(withInput: Boolean): Boolean =
        desktop != DesktopAccess.INCOMPATIBLE && (!withInput || desktop != DesktopAccess.VIEW_ONLY)

    override fun equals(other: Any?): Boolean {
        if (this === other) return true
        if (other !is LanDevice) return false
        return publicKey.contentEquals(other.publicKey) && name == other.name && os == other.os &&
            address == other.address && port == other.port && desktop == other.desktop &&
            extendedDesktop == other.extendedDesktop && richMedia == other.richMedia &&
            adaptiveVideo == other.adaptiveVideo && macKeyboard == other.macKeyboard &&
            cursorVisibility == other.cursorVisibility && rttProbe == other.rttProbe &&
            frameRateControl == other.frameRateControl && hevc == other.hevc &&
            hevc444 == other.hevc444 && codecNegotiation == other.codecNegotiation &&
            cursorShape == other.cursorShape && capsLockState == other.capsLockState &&
            initialMediaPrefs == other.initialMediaPrefs && stopReason == other.stopReason &&
            desk == other.desk && input == other.input && linkHint == other.linkHint &&
            lastSeen == other.lastSeen
    }

    override fun hashCode(): Int {
        var result = publicKey.contentHashCode()
        result = 31 * result + name.hashCode()
        result = 31 * result + os.hashCode()
        result = 31 * result + address.hashCode()
        result = 31 * result + port
        result = 31 * result + desktop.hashCode()
        result = 31 * result + extendedDesktop.hashCode()
        result = 31 * result + richMedia.hashCode()
        result = 31 * result + adaptiveVideo.hashCode()
        result = 31 * result + macKeyboard.hashCode()
        result = 31 * result + cursorVisibility.hashCode()
        result = 31 * result + rttProbe.hashCode()
        result = 31 * result + frameRateControl.hashCode()
        result = 31 * result + hevc.hashCode()
        result = 31 * result + hevc444.hashCode()
        result = 31 * result + codecNegotiation.hashCode()
        result = 31 * result + cursorShape.hashCode()
        result = 31 * result + capsLockState.hashCode()
        result = 31 * result + initialMediaPrefs.hashCode()
        result = 31 * result + stopReason.hashCode()
        result = 31 * result + desk.hashCode()
        result = 31 * result + input.hashCode()
        result = 31 * result + (linkHint?.hashCode() ?: 0)
        result = 31 * result + lastSeen.hashCode()
        return result
    }
}

/**
 * 局域网 mDNS 服务发现（_wwmm-remote._tcp）。
 *
 * - 使用 Android NsdManager 发现并解析服务，配合 WifiManager.MulticastLock 保证组播可达；
 * - API 34+ 使用 registerServiceInfoCallback 获取服务更新，旧版本用串行 resolveService 队列；
 * - 自动排除本机公钥；未登录账号时照常工作；
 * - stop() 释放 MulticastLock、注销所有回调并停止发现。
 */
class LanDiscovery(
    private val context: Context,
    private val identityStore: DeviceIdentityStore,
    coroutineScope: CoroutineScope? = null
) {
    companion object {
        const val SERVICE_TYPE = "_wwmm-remote._tcp."

        /**
         * 纯函数 TXT 解析入口，便于验证字段校验规则。
         * attributes 中所有值均为 UTF-8 解码后的字符串。
         */
        fun parseTxtRecord(
            attributes: Map<String, String>,
            port: Int,
            excludePublicKeyHex: String? = null,
            now: Long = System.currentTimeMillis()
        ): LanDevice? {
            if (port !in 1..65535) return null
            if (attributes["v"] != "2") return null
            val pk = attributes["pk"] ?: return null
            if (!isValidPublicKeyHex(pk)) return null
            val key = parsePublicKeyHex(pk) ?: return null
            if (excludePublicKeyHex != null && pk == excludePublicKeyHex) return null
            val encodedName = attributes["name"] ?: return null
            val nameBytes = decodeBase64UrlStrict(encodedName) ?: return null
            val name = decodeUtf8Strict(nameBytes) ?: return null
            if (name.toByteArray(Charsets.UTF_8).toBase64UrlNoPadding() != encodedName) return null
            if (!isValidDeviceName(name)) return null
            val os = attributes["os"] ?: return null
            if (os != "macOS" && os != "Windows") return null
            val addr = attributes["addr"] ?: return null
            if (!isValidNumericIp(addr)) return null
            val desk = attributes["desk"]?.trim().orEmpty()
            val input = attributes["input"]?.trim().orEmpty()
            val desktop = when {
                desk.isNotEmpty() && desk != "3" -> DesktopAccess.INCOMPATIBLE
                input == "1" -> DesktopAccess.CONTROL
                desk.isNotEmpty() || input.isNotEmpty() -> DesktopAccess.VIEW_ONLY
                else -> DesktopAccess.UNSPECIFIED
            }
            val hevcValue = attributes["hevc"]
            val hevcEnabled = hevcValue == "1"
            return LanDevice(
                publicKey = key,
                name = name,
                os = os,
                address = addr,
                port = port,
                desktop = desktop,
                extendedDesktop = attributes["office"] == "1",
                richMedia = attributes["media"] == "13",
                adaptiveVideo = attributes["adapt"] == "1",
                macKeyboard = attributes["mackeys"] == "1",
                cursorVisibility = attributes["cursor"] == "1",
                rttProbe = attributes["rtt"] == "1",
                frameRateControl = attributes["fps"] == "1",
                hevc = hevcEnabled,
                hevc444 = hevcEnabled && attributes["yuv444"] == "1",
                codecNegotiation = hevcValue == "0" || hevcValue == "1",
                cursorShape = attributes["cshape"] == "1",
                capsLockState = attributes["capslock"] == "1",
                initialMediaPrefs = attributes["qinit"] == "1",
                stopReason = attributes["stopr"] == "1",
                desk = desk,
                input = input,
                linkHint = attributes["link"],
                lastSeen = now
            )
        }

        /** 校验 IPv4/IPv6 数字地址字面量（不接受主机名、作用域 ID 或空白）。 */
        fun isValidNumericIp(literal: String): Boolean {
            if (literal.isEmpty() || literal.length > 45 || literal.any { it.isWhitespace() } || '%' in literal) {
                return false
            }
            val looksIpv4 = literal.all { it.isDigit() || it == '.' }
            val looksIpv6 = ':' in literal && literal.all { it.isDigit() || it in 'a'..'f' || it in 'A'..'F' || it == ':' || it == '.' }
            if (!looksIpv4 && !looksIpv6) return false
            return try {
                val address = InetAddress.getByName(literal)
                if (looksIpv4) {
                    literal.count { it == '.' } == 3 && literal.split('.').all { part ->
                        part.isNotEmpty() && part.length <= 3 && (part.toIntOrNull() ?: -1) in 0..255
                    }
                } else {
                    address is Inet6Address
                }
            } catch (_: Exception) {
                false
            }
        }
    }

    private val nsdManager: NsdManager =
        context.getSystemService(Context.NSD_SERVICE) as NsdManager
    private val wifiManager: WifiManager =
        context.applicationContext.getSystemService(Context.WIFI_SERVICE) as WifiManager
    private val internalScope = CoroutineScope(SupervisorJob() + Dispatchers.Default)
    private val callerScope = coroutineScope
    private val lock = Any()
    private val devicesByService = ConcurrentHashMap<String, LanDevice>()
    private val _devices = MutableStateFlow<List<LanDevice>>(emptyList())
    val devices: StateFlow<List<LanDevice>> = _devices.asStateFlow()

    private var multicastLock: WifiManager.MulticastLock? = null
    private var running = false
    private var ownPublicKeyHex: String = ""
    private var discoveryListener: NsdManager.DiscoveryListener? = null
    private var resolveExecutor: java.util.concurrent.ExecutorService? = null
    private var startJob: Job? = null
    private val api34Callbacks = ConcurrentHashMap<String, NsdManager.ServiceInfoCallback>()
    private val resolveQueue = ArrayDeque<NsdServiceInfo>()
    private var resolving = false

    /** 开始发现；重复调用安全。会先确保本机公钥已从加密仓库加载。 */
    fun start() {
        synchronized(lock) {
            if (running) return
            running = true
        }
        acquireMulticastLock()
        val scope = callerScope ?: internalScope
        startJob = scope.launch {
            val key = runCatching { identityStore.publicKeyHex() }.getOrDefault("")
            synchronized(lock) { ownPublicKeyHex = key }
            if (key.isNotEmpty() && synchronized(lock) { running }) startNsd()
        }
    }

    /** 停止发现并释放 MulticastLock 与所有系统回调。 */
    fun stop() {
        synchronized(lock) {
            if (!running) {
                releaseMulticastLock()
                return
            }
            running = false
        }
        startJob?.cancel()
        startJob = null
        val listener = discoveryListener
        discoveryListener = null
        if (listener != null) {
            runCatching { nsdManager.stopServiceDiscovery(listener) }
        }
        if (Build.VERSION.SDK_INT >= 34) {
            val callbacks = api34Callbacks.values.toList()
            api34Callbacks.clear()
            for (callback in callbacks) {
                runCatching { nsdManager.unregisterServiceInfoCallback(callback) }
            }
        }
        synchronized(lock) {
            resolveQueue.clear()
            resolving = false
        }
        resolveExecutor?.shutdownNow()
        resolveExecutor = null
        devicesByService.clear()
        _devices.value = emptyList()
        releaseMulticastLock()
    }

    private fun startNsd() {
        if (Build.VERSION.SDK_INT >= 34) {
            resolveExecutor = Executors.newSingleThreadExecutor()
        }
        val listener = object : NsdManager.DiscoveryListener {
            override fun onDiscoveryStarted(regType: String) {}
            override fun onDiscoveryStopped(serviceType: String) {}
            override fun onStartDiscoveryFailed(serviceType: String, errorCode: Int) {}
            override fun onStopDiscoveryFailed(serviceType: String, errorCode: Int) {}

            override fun onServiceFound(serviceInfo: NsdServiceInfo) {
                if (!synchronized(lock) { running }) return
                if (Build.VERSION.SDK_INT >= 34) {
                    registerServiceInfoCallback(serviceInfo)
                } else {
                    enqueueResolve(serviceInfo)
                }
            }

            override fun onServiceLost(serviceInfo: NsdServiceInfo) {
                removeService(serviceInfo.serviceName)
                if (Build.VERSION.SDK_INT >= 34) {
                    val callback = api34Callbacks.remove(serviceInfo.serviceName.lowercase())
                    if (callback != null) {
                        runCatching { nsdManager.unregisterServiceInfoCallback(callback) }
                    }
                }
            }
        }
        discoveryListener = listener
        try {
            nsdManager.discoverServices(SERVICE_TYPE, NsdManager.PROTOCOL_DNS_SD, listener)
        } catch (_: Throwable) {
            stop()
        }
    }

    private fun acquireMulticastLock() {
        synchronized(lock) {
            if (multicastLock?.isHeld == true) return
            val lock = wifiManager.createMulticastLock("wwmm-remote-discovery").apply {
                setReferenceCounted(false)
                acquire()
            }
            multicastLock = lock
        }
    }

    private fun releaseMulticastLock() {
        val held: WifiManager.MulticastLock?
        synchronized(lock) {
            held = multicastLock
            multicastLock = null
        }
        if (held != null) {
            runCatching { if (held.isHeld) held.release() }
        }
    }

    private fun enqueueResolve(serviceInfo: NsdServiceInfo) {
        synchronized(lock) {
            if (!running) return
            if (resolveQueue.size >= 64) return
            resolveQueue.addLast(serviceInfo)
            if (resolving) return
            resolving = true
        }
        drainResolveQueue()
    }

    private fun drainResolveQueue() {
        val next: NsdServiceInfo?
        synchronized(lock) {
            if (!running || resolveQueue.isEmpty()) {
                resolving = false
                return
            }
            next = resolveQueue.removeFirst()
        }
        val info = next ?: return
        try {
            @Suppress("DEPRECATION")
            nsdManager.resolveService(info, object : NsdManager.ResolveListener {
                override fun onResolveFailed(serviceInfo: NsdServiceInfo, errorCode: Int) {
                    finishResolve()
                }

                override fun onServiceResolved(resolved: NsdServiceInfo) {
                    handleResolved(resolved)
                    finishResolve()
                }
            })
        } catch (_: Throwable) {
            finishResolve()
        }
    }

    private fun finishResolve() {
        synchronized(lock) { resolving = false }
        drainResolveQueue()
    }

    private fun registerServiceInfoCallback(serviceInfo: NsdServiceInfo) {
        if (Build.VERSION.SDK_INT < 34) return
        val executor = resolveExecutor ?: return
        val key = serviceInfo.serviceName.lowercase()
        if (api34Callbacks.containsKey(key)) return
        val callback = object : NsdManager.ServiceInfoCallback {
            override fun onServiceUpdated(info: NsdServiceInfo) {
                handleResolved(info)
            }

            override fun onServiceLost() {
                removeService(serviceInfo.serviceName)
                api34Callbacks.remove(key)
            }

            override fun onServiceInfoCallbackUnregistered() {
                api34Callbacks.remove(key)
            }

            override fun onServiceInfoCallbackRegistrationFailed(errorCode: Int) {
                api34Callbacks.remove(key)
            }
        }
        api34Callbacks[key] = callback
        try {
            if (Build.VERSION.SDK_INT >= 34) {
                nsdManager.registerServiceInfoCallback(serviceInfo, executor, callback)
            }
        } catch (_: Throwable) {
            api34Callbacks.remove(key)
        }
    }

    private fun handleResolved(info: NsdServiceInfo) {
        if (!synchronized(lock) { running }) return
        val attributes = mutableMapOf<String, String>()
        for ((name, value) in info.attributes) {
            val decoded = decodeUtf8Strict(value) ?: return
            attributes[name] = decoded
        }
        val exclude = synchronized(lock) { ownPublicKeyHex }.takeIf { it.isNotEmpty() }
        val device = parseTxtRecord(attributes, info.port, exclude) ?: return
        val serviceKey = info.serviceName.lowercase()
        devicesByService[serviceKey] = device
        publishDevices()
    }

    private fun removeService(serviceName: String) {
        val serviceKey = serviceName.lowercase()
        if (devicesByService.remove(serviceKey) != null) publishDevices()
    }

    private fun publishDevices() {
        val exclude = synchronized(lock) { ownPublicKeyHex }
        val byKey = LinkedHashMap<String, LanDevice>()
        for (device in devicesByService.values) {
            if (exclude.isNotEmpty() && device.publicKeyHex == exclude) continue
            val existing = byKey[device.publicKeyHex]
            if (existing == null ||
                device.desktopVersion > existing.desktopVersion ||
                (device.desktopVersion == existing.desktopVersion && device.lastSeen > existing.lastSeen)
            ) {
                byKey[device.publicKeyHex] = device
            }
        }
        _devices.value = byKey.values.sortedWith(
            compareBy<LanDevice> { stableNameKey(it.name) }.thenBy { it.publicKeyHex }
        )
    }
}
