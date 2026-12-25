package com.wwmm.remote.core

import android.media.AudioAttributes
import android.media.AudioFormat
import android.media.AudioTrack
import android.os.Build

/**
 * 系统音频播放器。
 *
 * 使用 [NativeCore.opusDecoderCreate] 创建 48kHz 双声道 Opus 解码器，解码结果
 * 以 PCM16 写入低延迟 [AudioTrack]。所有公开方法均可在媒体接收线程调用，
 * 内部通过锁保护原生解码器与 AudioTrack 生命周期。
 */
class AudioPlayer(
    private val sampleRate: Int = ProtocolConstants.OPUS_SAMPLE_RATE,
    private val channels: Int = ProtocolConstants.OPUS_CHANNELS
) : AutoCloseable {
    companion object {
        private const val FRAME_SAMPLES = ProtocolConstants.OPUS_FRAME_SAMPLES
    }

    private val lock = Any()
    private var decoder: OpusDecoder? = null
    private var track: AudioTrack? = null
    private var started = false
    private var muted = false
    private var closed = false

    /** 启动播放（幂等）。 */
    fun start() {
        synchronized(lock) {
            if (closed) return
            if (decoder == null) decoder = OpusDecoder.create(sampleRate, channels)
            if (track == null) track = createTrack()
            val audioTrack = track ?: return
            if (!started) {
                runCatching { audioTrack.play() }
                started = true
            }
            if (muted) runCatching { audioTrack.pause() }
        }
    }

    /** 运行时静音/恢复；静音时暂停并清空缓冲，避免恢复后播放陈旧音频。 */
    fun setMuted(value: Boolean) {
        synchronized(lock) {
            if (closed) return
            if (muted == value) return
            muted = value
            val audioTrack = track ?: return
            if (value) {
                runCatching { audioTrack.pause() }
                runCatching { audioTrack.flush() }
            } else if (started) {
                runCatching { audioTrack.play() }
            }
        }
    }

    val isMuted: Boolean
        get() = synchronized(lock) { muted }

    /**
     * 解码并播放一个 Opus 包；空包可按 PLC 处理（由 OpusDecoder 调用 opus_decode(nullptr)）。
     * 必须在非主线程调用（AudioTrack.write 可能阻塞）。
     */
    fun playPacket(packet: ByteArray, maxFrameSamples: Int = FRAME_SAMPLES) {
        synchronized(lock) {
            if (closed || muted) return
            if (decoder == null) decoder = OpusDecoder.create(sampleRate, channels)
            if (track == null) track = createTrack()
            val audioTrack = track ?: return
            if (!started) {
                runCatching { audioTrack.play() }
                started = true
            }
            val pcm = decoder?.decode(packet, maxFrameSamples) ?: return
            if (pcm.isEmpty()) return
            runCatching { audioTrack.write(pcm, 0, pcm.size) }
        }
    }

    override fun close() {
        val toReleaseTrack: AudioTrack?
        val toCloseDecoder: OpusDecoder?
        synchronized(lock) {
            if (closed) return
            closed = true
            started = false
            toReleaseTrack = track
            track = null
            toCloseDecoder = decoder
            decoder = null
        }
        if (toReleaseTrack != null) {
            runCatching { toReleaseTrack.pause() }
            runCatching { toReleaseTrack.flush() }
            runCatching { toReleaseTrack.release() }
        }
        runCatching { toCloseDecoder?.close() }
    }

    private fun createTrack(): AudioTrack? {
        val channelMask = if (channels == 1) AudioFormat.CHANNEL_OUT_MONO else AudioFormat.CHANNEL_OUT_STEREO
        val minBuffer = AudioTrack.getMinBufferSize(sampleRate, channelMask, AudioFormat.ENCODING_PCM_16BIT)
        val bufferBytes = maxOf(minBuffer.takeIf { it > 0 } ?: 4096, FRAME_SAMPLES * channels * 2 * 4)
        val attributes = AudioAttributes.Builder()
            .setUsage(AudioAttributes.USAGE_MEDIA)
            .setContentType(AudioAttributes.CONTENT_TYPE_MOVIE)
            .build()
        val format = AudioFormat.Builder()
            .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
            .setSampleRate(sampleRate)
            .setChannelMask(channelMask)
            .build()
        return try {
            val builder = AudioTrack.Builder()
                .setAudioAttributes(attributes)
                .setAudioFormat(format)
                .setBufferSizeInBytes(bufferBytes)
                .setTransferMode(AudioTrack.MODE_STREAM)
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                builder.setPerformanceMode(AudioTrack.PERFORMANCE_MODE_LOW_LATENCY)
            }
            builder.build()
        } catch (_: Throwable) {
            try {
                AudioTrack.Builder()
                    .setAudioAttributes(attributes)
                    .setAudioFormat(format)
                    .setBufferSizeInBytes(bufferBytes)
                    .setTransferMode(AudioTrack.MODE_STREAM)
                    .build()
            } catch (_: Throwable) {
                null
            }
        }
    }
}
