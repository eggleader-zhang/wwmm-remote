package com.wwmm.remote.core

/** 仅已建立的会话有恢复预算。验证、拒绝和用户操作都不能触发后台重复呼叫。 */
internal class SessionRecovery {
    private var attempts = 0
    var forceRelay = false
        private set

    fun nextDelay(
        phase: SessionPhase,
        route: ConnectionRouteKind,
        transportLost: Boolean,
        viewingNanos: Long
    ): Long? {
        if (!transportLost) return null
        when (phase) {
            SessionPhase.Viewing -> {
                if (viewingNanos >= 30_000_000_000L) attempts = 0
                forceRelay = route != ConnectionRouteKind.LAN_DIRECT
            }
            SessionPhase.Connecting -> if (attempts == 0) return null
            else -> return null
        }
        return when (attempts++) {
            0 -> 750L
            1 -> 1750L
            2 -> 3500L
            else -> null
        }
    }
}

/** 重连必须匹配原公钥和当前信任关系。可刷新局域网地址，但不能凭旧地址重新联系已移除的设备。 */
internal fun MergedDevice.recoveryTarget(
    devices: List<MergedDevice>,
    identity: IdentityState,
    accountOnline: Boolean,
    originalUser: String?,
    viewOnly: Boolean
): MergedDevice? {
    val latest = devices.firstOrNull {
        it.publicKeyHex == publicKeyHex && it.publicKey.contentEquals(publicKey)
    } ?: return null
    val paired = lanPaired && latest.lanPaired && publicKeyHex in identity.pairedPeers
    val account = latest.accountDevice?.takeIf {
        accountOnline && originalUser != null && identity.account?.userId == originalUser &&
            it.id == accountDevice?.id && it.publicKey.contentEquals(publicKey) && !it.self && it.online && it.receiving
    }
    val lan = latest.lanDevice?.takeIf {
        (paired || account != null) && it.publicKey.contentEquals(publicKey) && it.canRequestDesktop(!viewOnly)
    }
    if (lan == null && account == null) return null
    return latest.copy(lanDevice = lan, accountDevice = account)
}
