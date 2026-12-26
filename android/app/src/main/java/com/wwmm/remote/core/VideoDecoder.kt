package com.wwmm.remote.core

import android.media.MediaCodec
import android.media.MediaCodecList
import android.media.MediaFormat
import android.os.Build
import android.view.Surface
import java.nio.ByteBuffer

/**
 * Android MediaCodec 低延迟视频硬解封装（video/avc 与 video/hevc）。
 *
 * 关键特性：
 * - 自动解析并缓存 Annex-B 访问单元中的 SPS/PPS/VPS 配置帧；
 * - 编解码器、配置帧或分辨率变化时自动重建解码器并注入最新配置；
 * - 支持 [setSurface] 运行时切换输出 Surface：优先使用 API 23+ 的
 *   `MediaCodec.setOutputSurface`，失败或无解码器时无缝销毁重建并保留配置帧注入，
 *   保证折叠屏展开/悬停切换 SurfaceView 时画面平滑恢复；
 * - 所有公开方法线程安全；decode 应在专门媒体线程调用，避免阻塞主线程。
 */
class VideoDecoder(
    initialCodec: VideoCodec = VideoCodec.H264,
    surface: Surface? = null,
    private val onFrameRendered: (() -> Unit)? = null,
    /** 解码器创建、配置或解码失败时通知上层（供 HEVC 自动降级）。 */
    private val onCodecError: ((VideoCodec, Throwable) -> Unit)? = null
) : AutoCloseable {
    companion object {
        /**
         * 探测本机是否存在支持 HEVC（video/hevc）的解码器，优先硬件加速解码器。
         * 纯 JVM 单元测试缺少 Android 媒体框架时捕获 Throwable 并安全返回 false。
         */
        fun supportsHevcDecoding(): Boolean {
            return try {
                val infos = MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos
                var hasSoftwareDecoder = false
                for (info in infos) {
                    if (info == null || info.isEncoder) continue
                    val types = info.supportedTypes
                    if (types.none { it.equals(MediaFormat.MIMETYPE_VIDEO_HEVC, ignoreCase = true) }) continue
                    // API 29 以下没有硬件加速标记，保守视为可用候选。
                    if (Build.VERSION.SDK_INT < Build.VERSION_CODES.Q) return true
                    val hardware = runCatching { info.isHardwareAccelerated }.getOrElse {
                        runCatching { !info.isSoftwareOnly }.getOrDefault(true)
                    }
                    if (hardware) return true
                    hasSoftwareDecoder = true
                }
                hasSoftwareDecoder
            } catch (_: Throwable) {
                false
            }
        }
    }

    private val lock = Any()
    private var requestedCodec: VideoCodec = initialCodec
    private var currentSurface: Surface? = surface
    private var mediaCodec: MediaCodec? = null
    private var configuredCodec: VideoCodec? = null
    private var configuredWidth: Int = 1920
    private var configuredHeight: Int = 1080
    private var sps: ByteArray? = null
    private var pps: ByteArray? = null
    private var vps: ByteArray? = null
    private var closed = false
    private val bufferInfo = MediaCodec.BufferInfo()
    private val firstFrame = FirstFrameRecovery()

    /** 当前是否已创建并启动解码器。 */
    val isConfigured: Boolean
        get() = synchronized(lock) { mediaCodec != null }

    /** 最近一次解析到的视频显示尺寸（输出格式变化时更新）。 */
    val videoWidth: Int
        get() = synchronized(lock) { configuredWidth }
    val videoHeight: Int
        get() = synchronized(lock) { configuredHeight }

    /**
     * 运行时切换输出 Surface。
     * Surface 为 null 时释放解码器但保留最新 SPS/PPS/VPS，后续传入新 Surface 会立即重建并注入配置。
     */
    fun setSurface(surface: Surface?) {
        synchronized(lock) {
            if (closed) return
            if (currentSurface === surface) return
            currentSurface = surface
            val codec = mediaCodec
            if (codec != null && surface != null) {
                try {
                    codec.setOutputSurface(surface)
                    // 热切换保留了解码器的参考帧。新输出面若迟迟没有画面，仍需主动刷新。
                    val hasReference = !firstFrame.needsKeyframe
                    firstFrame.restart()
                    if (hasReference) firstFrame.keyframeQueued()
                    return
                } catch (_: Throwable) {
                    // 部分设备在解码器运行中拒绝切换输出面，回退到重建路径。
                }
            }
            rebuildLocked(surface)
        }
    }

    /**
     * 解码一个已重组的 Annex-B 访问单元。
     * @param frame 由 [RtpVideoAssembler] 输出的访问单元
     */
    fun decode(frame: AssembledVideoFrame) {
        val timestampUs = (frame.timestamp and 0xffffffffL) * 1_000_000L / 90_000L
        decode(frame.annexB, frame.codec, frame.keyframe, timestampUs)
    }

    /**
     * 解码 Annex-B 访问单元；自动提取配置帧并在格式/编解码器变化时重建。
     */
    fun decode(annexB: ByteArray, codec: VideoCodec, keyframe: Boolean, timestampUs: Long) {
        synchronized(lock) {
            if (closed || annexB.isEmpty()) return
            if (!keyframe && (firstFrame.needsKeyframe || requestedCodec != codec)) return
            val configChanged = updateConfigLocked(annexB, codec)
            val codecChanged = requestedCodec != codec
            requestedCodec = codec
            if (configChanged || codecChanged) {
                rebuildLocked(currentSurface)
            } else if (mediaCodec == null && currentSurface != null) {
                rebuildLocked(currentSurface)
            }
            val mc = mediaCodec ?: return
            val inputIndex = try {
                mc.dequeueInputBuffer(10_000L)
            } catch (error: Throwable) {
                notifyCodecError(codec, error)
                rebuildLocked(currentSurface)
                return
            }
            if (inputIndex < 0) {
                // 输入缓冲暂时不可用，先排空输出缓冲并返回。
                drainOutputLocked(mc)
                return
            }
            val inputBuffer: ByteBuffer = mc.getInputBuffer(inputIndex) ?: return
            inputBuffer.clear()
            if (annexB.size > inputBuffer.capacity()) {
                // 输入缓冲不足时只排空输出并跳过本帧，避免越界写入。
                mc.queueInputBuffer(inputIndex, 0, 0, timestampUs, 0)
                drainOutputLocked(mc)
                return
            }
            inputBuffer.put(annexB)
            val flags = if (keyframe) MediaCodec.BUFFER_FLAG_KEY_FRAME else 0
            try {
                mc.queueInputBuffer(inputIndex, 0, annexB.size, timestampUs, flags)
                if (keyframe) firstFrame.keyframeQueued()
            } catch (error: Throwable) {
                notifyCodecError(codec, error)
                rebuildLocked(currentSurface)
                return
            }
            drainOutputLocked(mc)
        }
    }

    /** 清空解码器内部缓冲（例如显示器切换后等待关键帧时调用）。 */
    fun flush() {
        synchronized(lock) {
            if (closed) return
            firstFrame.restart()
            val mc = mediaCodec ?: return
            runCatching { mc.flush() }.onFailure { rebuildLocked(currentSurface) }
        }
    }

    /** 缺片已确定不可恢复时重新等待关键帧，后续依赖帧不能不断推迟下一次请求。 */
    internal fun onVideoLoss() {
        synchronized(lock) {
            if (!closed && !firstFrame.needsKeyframe) flush()
        }
    }

    /** 静态桌面可能只送一帧，不能依赖下一次 decode 才取出已完成的首帧。 */
    internal fun firstFrameRetryDue(): Boolean = synchronized(lock) {
        if (closed || currentSurface == null || !firstFrame.awaitingOutput) return false
        if (!firstFrame.needsKeyframe) mediaCodec?.let { drainOutputLocked(it) }
        firstFrame.requestDue()
    }

    override fun close() {
        val mc: MediaCodec?
        synchronized(lock) {
            if (closed) return
            closed = true
            mc = mediaCodec
            mediaCodec = null
            configuredCodec = null
            sps = null
            pps = null
            vps = null
        }
        releaseCodec(mc)
    }

    private fun releaseCodec(mc: MediaCodec?) {
        if (mc == null) return
        runCatching { mc.stop() }
        runCatching { mc.release() }
    }

    /** 解析配置帧并更新缓存；返回配置是否发生变化。 */
    private fun updateConfigLocked(annexB: ByteArray, codec: VideoCodec): Boolean {
        var changed = false
        if (codec != requestedCodec) {
            // 编解码器变化后旧参数集失效，等待新码流重新注入。
            sps = null
            pps = null
            vps = null
            changed = true
        }
        for (nal in AnnexB.split(annexB)) {
            if (nal.isEmpty()) continue
            if (codec == VideoCodec.H264) {
                if ((nal[0].toInt() and 0x80) != 0) continue
                when (nal[0].toInt() and 0x1f) {
                    7 -> if (sps == null || !sps!!.contentEquals(nal)) {
                        sps = nal.copyOf()
                        changed = true
                    }
                    8 -> if (pps == null || !pps!!.contentEquals(nal)) {
                        pps = nal.copyOf()
                        changed = true
                    }
                }
            } else {
                if (nal.size < 2) continue
                val type = (nal[0].toInt() ushr 1) and 0x3f
                when (type) {
                    32 -> if (vps == null || !vps!!.contentEquals(nal)) {
                        vps = nal.copyOf()
                        changed = true
                    }
                    33 -> if (sps == null || !sps!!.contentEquals(nal)) {
                        sps = nal.copyOf()
                        changed = true
                    }
                    34 -> if (pps == null || !pps!!.contentEquals(nal)) {
                        pps = nal.copyOf()
                        changed = true
                    }
                }
            }
        }
        return changed
    }

    /** 销毁并重建解码器，保留缓存配置帧与当前 Surface。 */
    private fun rebuildLocked(surface: Surface?) {
        firstFrame.restart()
        val old = mediaCodec
        mediaCodec = null
        configuredCodec = null
        releaseCodec(old)
        if (surface == null || closed) return
        val codec = requestedCodec
        val format = try {
            buildFormatLocked(codec)
        } catch (error: Throwable) {
            notifyCodecError(codec, error)
            return
        }
        val created = try {
            MediaCodec.createDecoderByType(codec.mimeType)
        } catch (error: Throwable) {
            notifyCodecError(codec, error)
            null
        } ?: return
        try {
            created.configure(format, surface, null, 0)
            created.start()
            mediaCodec = created
            configuredCodec = codec
        } catch (error: Throwable) {
            releaseCodec(created)
            notifyCodecError(codec, error)
        }
    }

    private fun buildFormatLocked(codec: VideoCodec): MediaFormat {
        val format = MediaFormat.createVideoFormat(codec.mimeType, configuredWidth, configuredHeight)
        format.setInteger(MediaFormat.KEY_MAX_INPUT_SIZE, 1024 * 1024)
        if (Build.VERSION.SDK_INT >= 30) {
            runCatching { format.setInteger(MediaFormat.KEY_LOW_LATENCY, 1) }
        }
        if (codec == VideoCodec.H264) {
            sps?.let { format.setByteBuffer("csd-0", ByteBuffer.wrap(withStartCode(it))) }
            pps?.let { format.setByteBuffer("csd-1", ByteBuffer.wrap(withStartCode(it))) }
        } else {
            val combined = java.io.ByteArrayOutputStream()
            vps?.let { combined.write(withStartCode(it)) }
            sps?.let { combined.write(withStartCode(it)) }
            pps?.let { combined.write(withStartCode(it)) }
            if (combined.size() > 0) {
                format.setByteBuffer("csd-0", ByteBuffer.wrap(combined.toByteArray()))
            }
        }
        return format
    }

    private fun withStartCode(nal: ByteArray): ByteArray = AnnexB.START_CODE + nal

    /** 通知上层编解码器错误；回调异常不得影响解码线程。 */
    private fun notifyCodecError(codec: VideoCodec, error: Throwable) {
        val callback = onCodecError ?: return
        runCatching { callback(codec, error) }
    }

    private fun drainOutputLocked(mc: MediaCodec) {
        var rendered = false
        while (true) {
            val index = try {
                mc.dequeueOutputBuffer(bufferInfo, 0L)
            } catch (error: Throwable) {
                notifyCodecError(configuredCodec ?: requestedCodec, error)
                return
            }
            when {
                index >= 0 -> {
                    // Surface 模式输出的是不透明的图像，不能拿字节数判断能否渲染。
                    val nonImage = MediaCodec.BUFFER_FLAG_CODEC_CONFIG or MediaCodec.BUFFER_FLAG_END_OF_STREAM
                    val image = bufferInfo.flags and nonImage == 0
                    try {
                        mc.releaseOutputBuffer(index, image)
                    } catch (error: Throwable) {
                        notifyCodecError(configuredCodec ?: requestedCodec, error)
                        rebuildLocked(currentSurface)
                        return
                    }
                    if (image) {
                        firstFrame.frameRendered()
                        rendered = true
                    }
                }
                index == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED -> {
                    val output = runCatching { mc.outputFormat }.getOrNull()
                    val width = output?.getInteger(MediaFormat.KEY_WIDTH, configuredWidth) ?: configuredWidth
                    val height = output?.getInteger(MediaFormat.KEY_HEIGHT, configuredHeight) ?: configuredHeight
                    if (width > 0 && height > 0) {
                        configuredWidth = width
                        configuredHeight = height
                    }
                }
                index == MediaCodec.INFO_TRY_AGAIN_LATER -> break
                else -> break
            }
        }
        if (rendered) {
            runCatching { onFrameRendered?.invoke() }
        }
    }
}
