package com.wwmm.remote.core

import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.flow.Flow
import kotlinx.coroutines.flow.SharingStarted
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.combine
import kotlinx.coroutines.flow.flowOf
import kotlinx.coroutines.flow.stateIn

/**
 * 融合后的统一设备视图。
 *
 * 唯一主键为 64 位小写十六进制 Ed25519 公钥 [publicKeyHex]。
 * 同一台电脑即使同时通过局域网 mDNS 与账号在线出现，也只会生成一条记录。
 */
data class MergedDevice(
    val publicKeyHex: String,
    val publicKey: ByteArray,
    val name: String,
    val os: String?,
    val lanDevice: LanDevice?,
    val lanPaired: Boolean,
    val accountDevice: AccountDevice?,
    val isDualChannel: Boolean,
    val canConnect: Boolean,
    val accessMode: String,
    val lastSeen: Long,
    val pairedPeer: PairedPeer? = null
) {
    val lanOnline: Boolean get() = lanDevice != null
    val accountOnline: Boolean get() = accountDevice?.online == true

    /** 局域网在线但尚未配对且无账号在线，需要输入 8 位配对码。 */
    val needsLanPairing: Boolean
        get() = lanOnline && !lanPaired && !accountOnline

    override fun equals(other: Any?): Boolean {
        if (this === other) return true
        if (other !is MergedDevice) return false
        return publicKeyHex == other.publicKeyHex && publicKey.contentEquals(other.publicKey) &&
            name == other.name && os == other.os && lanDevice == other.lanDevice &&
            lanPaired == other.lanPaired && accountDevice == other.accountDevice &&
            isDualChannel == other.isDualChannel && canConnect == other.canConnect &&
            accessMode == other.accessMode && lastSeen == other.lastSeen && pairedPeer == other.pairedPeer
    }

    override fun hashCode(): Int {
        var result = publicKeyHex.hashCode()
        result = 31 * result + publicKey.contentHashCode()
        result = 31 * result + name.hashCode()
        result = 31 * result + (os?.hashCode() ?: 0)
        result = 31 * result + (lanDevice?.hashCode() ?: 0)
        result = 31 * result + lanPaired.hashCode()
        result = 31 * result + (accountDevice?.hashCode() ?: 0)
        result = 31 * result + isDualChannel.hashCode()
        result = 31 * result + canConnect.hashCode()
        result = 31 * result + accessMode.hashCode()
        result = 31 * result + lastSeen.hashCode()
        result = 31 * result + (pairedPeer?.hashCode() ?: 0)
        return result
    }
}

/**
 * 32 字节 Ed25519 公钥融合去重仓库。
 *
 * 合并三类来源：
 * 1. 局域网 mDNS 发现设备（[LanDiscovery.devices]）；
 * 2. 本地已配对设备（[DeviceIdentityStore.state] 的 pairedPeers）；
 * 3. 同账号设备目录（[NetworkBridge.accountDevices]）。
 *
 * 排序规则：
 * 1. 在线设备：局域网 + 账号双通道 > 局域网已配对在线 > 账号远程在线；
 * 2. 局域网待配对设备；
 * 3. 离线设备（已配对或账号离线设备）。
 * 同优先级按名称（不区分大小写）、最后活跃时间降序、公钥字典序稳定排序。
 */
class DeviceRepository(
    lanDevicesFlow: Flow<List<LanDevice>>,
    identityStateFlow: Flow<IdentityState>,
    accountDevicesFlow: Flow<List<AccountDevice>>,
    scope: CoroutineScope
) {
    val devices: StateFlow<List<MergedDevice>> =
        combine(lanDevicesFlow, identityStateFlow, accountDevicesFlow) { lan, identity, account ->
            merge(
                lanDevices = lan,
                pairedPeers = identity.pairedPeers,
                accountDevices = account,
                selfPublicKeyHex = identity.publicKeyHex.takeIf { it.length == 64 }
            )
        }.stateIn(scope, SharingStarted.Eagerly, emptyList())

    /** 业务层便捷构造：直接接入发现、身份仓库与网络桥接。 */
    constructor(
        lanDiscovery: LanDiscovery?,
        identityStore: DeviceIdentityStore,
        networkBridge: NetworkBridge?,
        scope: CoroutineScope
    ) : this(
        lanDevicesFlow = lanDiscovery?.devices ?: flowOf(emptyList()),
        identityStateFlow = identityStore.state,
        accountDevicesFlow = networkBridge?.accountDevices ?: flowOf(emptyList()),
        scope = scope
    )

    companion object {
        private const val CATEGORY_DUAL = 0
        private const val CATEGORY_LAN_PAIRED = 1
        private const val CATEGORY_ACCOUNT_ONLINE = 2
        private const val CATEGORY_LAN_PENDING = 3
        private const val CATEGORY_OFFLINE = 4

        /**
         * 纯函数合并入口，便于单元测试验证去重、过滤与排序规则。
         */
        fun merge(
            lanDevices: List<LanDevice> = emptyList(),
            pairedPeers: Map<String, PairedPeer> = emptyMap(),
            accountDevices: List<AccountDevice> = emptyList(),
            selfPublicKeyHex: String? = null,
            selfPublicKey: ByteArray? = null
        ): List<MergedDevice> {
            val selfHex = selfPublicKeyHex?.takeIf { isValidPublicKeyHex(it) }
                ?: selfPublicKey?.takeIf { it.size == 32 }?.toHexLower()

            // 局域网来源按公钥去重；同一公钥多条记录优先选择能力更强、最后发现时间更晚者。
            val lanByKey = LinkedHashMap<String, LanDevice>()
            for (device in lanDevices) {
                if (device.publicKey.size != 32) continue
                val key = device.publicKey.toHexLower()
                if (key == selfHex) continue
                val existing = lanByKey[key]
                if (existing == null || preferLan(device, existing)) lanByKey[key] = device
            }

            val pairedByKey = LinkedHashMap<String, PairedPeer>()
            for ((key, peer) in pairedPeers) {
                if (!isValidPublicKeyHex(key) || key == selfHex) continue
                pairedByKey[key] = peer
            }

            // 账号来源按公钥去重；同一公钥在多设备记录中优先保留在线记录。
            val accountByKey = LinkedHashMap<String, AccountDevice>()
            for (device in accountDevices) {
                if (device.publicKey.size != 32) continue
                // Android 与 iOS 仅作为主控端，过滤同账号下的纯主控移动设备，不展示在首页「可控设备」列表中。
                if (DesktopOs.isControllerOnly(device.os)) continue
                val key = device.publicKey.toHexLower()
                if (key == selfHex || device.self) continue
                val existing = accountByKey[key]
                if (existing == null || preferAccount(device, existing)) accountByKey[key] = device
            }

            val allKeys = LinkedHashSet<String>()
            allKeys += lanByKey.keys
            allKeys += pairedByKey.keys
            allKeys += accountByKey.keys

            val merged = allKeys.map { key ->
                val lan = lanByKey[key]
                val paired = pairedByKey[key]
                val account = accountByKey[key]
                val lanPaired = paired != null
                val accountOnline = account?.online == true
                val lanOnline = lan != null
                val isDual = lanOnline && accountOnline
                val name = lan?.name?.takeIf { it.isNotBlank() }
                    ?: paired?.name?.takeIf { it.isNotBlank() }
                    ?: account?.name?.takeIf { it.isNotBlank() }
                    ?: "WWMM Remote"
                val os = lan?.os?.takeIf { it.isNotBlank() }
                    ?: account?.let { DesktopOs.name(it.os).takeIf { value -> value.isNotEmpty() } }
                val accessMode = when {
                    account != null -> account.accessMode.ifEmpty { AccessModes.DIRECT }
                    lanPaired -> AccessModes.DIRECT
                    else -> ""
                }
                val canConnect = (lanOnline && lanPaired && lan.desktop != DesktopAccess.INCOMPATIBLE) ||
                    (accountOnline && account.receiving)
                val lastSeen = maxOf(
                    account?.lastSeen ?: 0L,
                    lan?.lastSeen ?: 0L
                )
                val publicKey = when {
                    lan != null && lan.publicKey.size == 32 -> lan.publicKey.copyOf()
                    account != null && account.publicKey.size == 32 -> account.publicKey.copyOf()
                    else -> parsePublicKeyHex(key) ?: ByteArray(0)
                }
                MergedDevice(
                    publicKeyHex = key,
                    publicKey = publicKey,
                    name = name,
                    os = os,
                    lanDevice = lan,
                    lanPaired = lanPaired,
                    accountDevice = account,
                    isDualChannel = isDual,
                    canConnect = canConnect,
                    accessMode = accessMode,
                    lastSeen = lastSeen,
                    pairedPeer = paired
                )
            }

            return merged.sortedWith(compareBy<MergedDevice> { category(it) }
                .thenBy { stableNameKey(it.name) }
                .thenByDescending { it.lastSeen }
                .thenBy { it.publicKeyHex })
        }

        private fun category(device: MergedDevice): Int {
            val lanOnline = device.lanDevice != null
            val accountOnline = device.accountDevice?.online == true
            return when {
                lanOnline && accountOnline -> CATEGORY_DUAL
                lanOnline && device.lanPaired -> CATEGORY_LAN_PAIRED
                accountOnline -> CATEGORY_ACCOUNT_ONLINE
                lanOnline && !device.lanPaired -> CATEGORY_LAN_PENDING
                else -> CATEGORY_OFFLINE
            }
        }

        private fun preferLan(candidate: LanDevice, existing: LanDevice): Boolean {
            val candidateVersion = candidate.desktopVersion
            val existingVersion = existing.desktopVersion
            if (candidateVersion != existingVersion) return candidateVersion > existingVersion
            if (candidate.lastSeen != existing.lastSeen) return candidate.lastSeen > existing.lastSeen
            return candidate.address < existing.address
        }

        private fun preferAccount(candidate: AccountDevice, existing: AccountDevice): Boolean {
            if (candidate.online != existing.online) return candidate.online
            if (candidate.lastSeen != existing.lastSeen) return candidate.lastSeen > existing.lastSeen
            return candidate.id < existing.id
        }
    }
}
