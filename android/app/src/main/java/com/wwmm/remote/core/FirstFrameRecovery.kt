package com.wwmm.remote.core

/**
 * 一次解码启动只接受关键帧作为起点。送入解码器和解码器吐出可显示画面是两个事件，
 * 中间允许继续喂入依赖帧，但只有后者才停止重试。由 VideoDecoder 的锁保护。
 */
internal class FirstFrameRecovery(nowNanos: Long = System.nanoTime()) {
    private companion object {
        const val INITIAL_WAIT_NS = 400_000_000L
        const val MAX_WAIT_NS = 2_000_000_000L
    }

    var needsKeyframe = true
        private set
    var awaitingOutput = true
        private set

    private var waitNanos = INITIAL_WAIT_NS
    private var sinceNanos = nowNanos

    fun restart(nowNanos: Long = System.nanoTime()) {
        needsKeyframe = true
        awaitingOutput = true
        waitNanos = INITIAL_WAIT_NS
        sinceNanos = nowNanos
    }

    fun keyframeQueued() {
        needsKeyframe = false
    }

    fun frameRendered() {
        if (!needsKeyframe) awaitingOutput = false
    }

    /** 首次丢失或解码器迟迟未出图时逐步退避，静止桌面也能在丢失反馈后继续恢复。 */
    fun requestDue(nowNanos: Long = System.nanoTime()): Boolean {
        if (!awaitingOutput || nowNanos - sinceNanos < waitNanos) return false
        sinceNanos = nowNanos
        waitNanos = (waitNanos * 2).coerceAtMost(MAX_WAIT_NS)
        return true
    }
}
