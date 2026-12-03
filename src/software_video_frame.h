#pragma once
#include <QRect>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <span>

namespace wwmm {
enum class SoftwarePixelFormat { NV12, IYUV, RGB32 };

inline QRect softwareDisplayArea(QSize coded, QSize picture, QRect minimum, QRect geometric)
{
    const QRect bounds(QPoint{}, coded);
    for (const auto &area : {minimum, geometric})
        if (!area.isEmpty() && bounds.contains(area))
            return {area.topLeft(), area.size().boundedTo(picture)};
    return {QPoint{}, picture.boundedTo(coded)};
}

struct SoftwareVideoFrame {
    SoftwarePixelFormat format;
    QSize coded;
    QRect visible;
    int stride;

    // 输入从第一块平面的最低地址开始，输出只含可见像素，按从上到下的顺序排列。
    bool copyBgra(std::span<const quint8> bytes, std::span<quint8> output) const
    {
        if (coded.isEmpty() || visible.isEmpty() || !QRect(QPoint{}, coded).contains(visible) ||
            quint64(visible.width()) * visible.height() > output.size() / 4)
            return false;
        const bool rgb = format == SoftwarePixelFormat::RGB32, nv12 = format == SoftwarePixelFormat::NV12;
        const qint64 pitch = std::abs(qint64(stride));
        const qint64 chromaWidth = (qint64(coded.width()) + 1) / 2;
        const qint64 chromaHeight = (qint64(coded.height()) + 1) / 2;
        const qint64 chromaPitch = nv12 ? pitch : (pitch + 1) / 2;
        const qint64 lumaBytes = pitch * coded.height(), planeBytes = chromaPitch * chromaHeight;
        const qint64 rowBytes = qint64(coded.width()) * (rgb ? 4 : 1);
        const qint64 chromaRowBytes = chromaWidth * (nv12 ? 2 : 1);
        // 最后一行的对齐字节可能不计入有效数据长度。
        const qint64 required = rgb ? lumaBytes - pitch + rowBytes :
            lumaBytes + (nv12 ? 0 : planeBytes) + planeBytes - chromaPitch + chromaRowBytes;
        if (pitch < rowBytes || (!rgb && chromaPitch < chromaRowBytes) || quint64(required) > bytes.size())
            return false;
        auto rowOffset = [&](qint64 y, qint64 rows, qint64 rowPitch) {
            return (stride < 0 ? rows - 1 - y : y) * rowPitch;
        };
        auto channel = [](int fixed) { return quint8(std::clamp((fixed + 128) >> 8, 0, 255)); };
        for (int row = 0; row < visible.height(); ++row) {
            const int y = visible.y() + row;
            const auto *luma = bytes.data() + rowOffset(y, coded.height(), pitch);
            auto *dst = output.data() + size_t(row) * visible.width() * 4;
            if (rgb) {
                std::memcpy(dst, luma + size_t(visible.x()) * 4, size_t(visible.width()) * 4);
                continue;
            }
            const auto *u = bytes.data() + lumaBytes + rowOffset(y / 2, chromaHeight, chromaPitch);
            const auto *v = u + (nv12 ? 1 : planeBytes);
            for (int x = visible.left(); x <= visible.right(); ++x, dst += 4) {
                const int uv = (x / 2) * (nv12 ? 2 : 1);
                const int l = 298 * (luma[x] - 16), cb = u[uv] - 128, cr = v[uv] - 128;
                dst[0] = channel(l + 541 * cb);
                dst[1] = channel(l - 55 * cb - 136 * cr);
                dst[2] = channel(l + 459 * cr);
                dst[3] = 255;
            }
        }
        return true;
    }
};
}
