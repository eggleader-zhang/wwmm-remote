package com.wwmm.remote.core

import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.FlowPreview
import kotlinx.coroutines.Job
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.debounce
import kotlinx.coroutines.launch

/**
 * 每次握手对应一组序列号。移动只保留最新坐标，独立于视频和可靠通道的写入速度。
 * 与桌面端一致，静止 35ms 后通过控制通道补发同一帧。序号相同，主机可直接去重。
 */
@OptIn(FlowPreview::class)
internal class PointerSender(
    private val scope: CoroutineScope,
    sendFast: suspend (ByteArray) -> Unit,
    private val sendReliable: suspend (ByteArray) -> Unit
) {
    private val latest = MutableStateFlow<ByteArray?>(null)
    private var lastWrite: Job? = null
    private var sequence = 0
    private var fence = 0

    init {
        scope.launch {
            latest.collect { frame -> if (frame != null) sendFast(frame) }
        }
        scope.launch {
            latest.debounce(35L).collect { frame ->
                if (frame != null && latest.value === frame) enqueue(frame, settle = true).join()
            }
        }
    }

    @Synchronized
    fun move(x: Int, y: Int) {
        latest.value = InputEncoder.packMove(fence, ++sequence, x.coerceIn(0, 0xffff), y.coerceIn(0, 0xffff))
    }

    /** 按键、滚轮和复位都会截断上一段移动，防止延迟补包把指针拉回旧位置。 */
    @Synchronized
    fun boundary(encode: (Int) -> ByteArray): Job {
        latest.value = null
        fence = ++sequence
        return enqueue(encode(fence))
    }

    /** 交给会话协程按顺序写入。手势识别器取消时仍能发出抬键，会话结束则整组取消。 */
    @Synchronized
    private fun enqueue(frame: ByteArray, settle: Boolean = false): Job {
        val previous = lastWrite
        return scope.launch {
            previous?.join()
            if (!settle || latest.value === frame) sendReliable(frame)
        }.also { lastWrite = it }
    }
}
