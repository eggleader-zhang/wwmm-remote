package com.wwmm.remote.core

import android.graphics.Bitmap
import android.graphics.BitmapFactory
import java.nio.ByteBuffer
import java.security.MessageDigest

/** 光标图片与热点都使用被控端物理像素，scaleMilli 为被控端设备像素比的千分值。 */
data class CursorShape<T>(val image: T, val hotX: Int, val hotY: Int, val scaleMilli: Int)

internal fun decodeCursorPng(bytes: ByteArray, width: Int, height: Int): Bitmap? {
    // 先读图片头，避免按不可信的 PNG 内部尺寸分配像素缓冲。
    val bounds = BitmapFactory.Options().apply { inJustDecodeBounds = true }
    BitmapFactory.decodeByteArray(bytes, 0, bytes.size, bounds)
    if (bounds.outMimeType != "image/png" || bounds.outWidth != width || bounds.outHeight != height) return null
    return BitmapFactory.decodeByteArray(bytes, 0, bytes.size)?.takeIf { it.width == width && it.height == height }
}

/** 与桌面端 cursor_shape.cpp 对齐。每次握手创建独立的接收器，控制通道按序解包。 */
internal class CursorShapeReceiver<T : Any>(
    private val decode: (ByteArray, Int, Int) -> T?
) {
    private class Definition(
        val id: Long, val geometry: ByteArray, val width: Int, val height: Int,
        val hotX: Int, val hotY: Int, val scale: Int, val png: ByteArray, var offset: Int = 0
    )

    private val cache = object : LinkedHashMap<Long, CursorShape<T>>(64, 0.75f, true) {
        override fun removeEldestEntry(eldest: MutableMap.MutableEntry<Long, CursorShape<T>>?) = size > 64
    }
    private var pending: Definition? = null
    private var waitingSince = System.nanoTime()
    var current: CursorShape<T>? = null
        private set

    /** 明确隐藏也是一次有效的激活。仅首个状态或未完成的形状传输需要超时保护。 */
    fun timedOut(now: Long): Boolean = waitingSince != 0L && now - waitingSince >= 3_000_000_000L

    /** 返回 false 表示双方缓存或帧内容不一致，应在本次会话切回视频内光标。 */
    fun receive(frame: ByteArray): Boolean {
        if (frame.isEmpty()) return false
        val data = ByteBuffer.wrap(frame)
        fun u16() = data.short.toInt() and 0xffff
        when (data.get().toInt().toChar()) {
            'm' -> {
                if (pending != null || frame.size != 21) return false
                val id = data.long
                val width = u16()
                val height = u16()
                val hotX = u16()
                val hotY = u16()
                val scale = u16()
                val length = u16()
                if (width !in 1..128 || height !in 1..128 || hotX >= width || hotY >= height ||
                    scale !in 500..4000 || length !in 1..32768) return false
                pending = Definition(id, frame.copyOfRange(9, 19), width, height, hotX, hotY, scale, ByteArray(length))
                if (waitingSince == 0L) waitingSince = System.nanoTime()
            }
            'n' -> {
                val part = pending ?: return false
                val length = frame.size - 11
                if (length !in 1..244 || data.long != part.id || u16() != part.offset ||
                    length > part.png.size - part.offset) return false
                data.get(part.png, part.offset, length)
                part.offset += length
                if (part.offset == part.png.size) {
                    pending = null
                    val hash = MessageDigest.getInstance("SHA-256")
                    hash.update(part.geometry)
                    if (ByteBuffer.wrap(hash.digest(part.png)).long != part.id) return false
                    val image = decode(part.png, part.width, part.height) ?: return false
                    cache[part.id] = CursorShape(image, part.hotX, part.hotY, part.scale)
                }
            }
            'M' -> {
                if (pending != null) return false
                current = when {
                    frame.size == 2 && data.get().toInt() == 0 -> null
                    frame.size == 10 && data.get().toInt() == 1 -> cache[data.long] ?: return false
                    else -> return false
                }
                waitingSince = 0L
            }
            else -> return false
        }
        return true
    }
}
