#include "cursor_shape.h"
#include <QCryptographicHash>
#include <QtEndian>

namespace wwmm {
namespace {
constexpr qsizetype definitionSize = 21;
constexpr qsizetype chunkHeaderSize = 11;
constexpr qsizetype activationSize = 10;

bool validDefinition(const CursorShape &shape, qsizetype pngBytes)
{
    return shape.width > 0 && shape.height > 0 && shape.width <= cursorShapeMaxDimension &&
           shape.height <= cursorShapeMaxDimension && shape.hotX < shape.width && shape.hotY < shape.height &&
           shape.scaleMilli >= cursorShapeMinScale && shape.scaleMilli <= cursorShapeMaxScale &&
           pngBytes > 0 && pngBytes <= cursorShapeMaxPngBytes;
}

void writeGeometry(const CursorShape &shape, char *data)
{
    qToBigEndian(shape.width, data);
    qToBigEndian(shape.height, data + 2);
    qToBigEndian(shape.hotX, data + 4);
    qToBigEndian(shape.hotY, data + 6);
    qToBigEndian(shape.scaleMilli, data + 8);
}
} // 匿名命名空间

bool CursorShape::isValid() const
{
    return !visible || validDefinition(*this, png.size());
}

quint64 computeCursorShapeHash(const CursorShape &shape)
{
    char geometry[10];
    writeGeometry(shape, geometry);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(QByteArrayView(geometry, sizeof(geometry)));
    hash.addData(shape.png);
    return qFromBigEndian<quint64>(hash.resultView().data());
}

bool isCursorShapeFrame(QByteArrayView frame)
{
    return !frame.isEmpty() && (frame.front() == 'm' || frame.front() == 'n' || frame.front() == 'M');
}

QList<QByteArray> encodeCursorShape(const CursorShape &shape, bool cached)
{
    if (!shape.visible)
        return {QByteArray("M\0", 2)};
    if (!shape.isValid() || (!cached && shape.hash != computeCursorShapeHash(shape)))
        return {};

    QList<QByteArray> frames;
    if (!cached) {
        QByteArray definition(definitionSize, 'm');
        qToBigEndian(shape.hash, definition.data() + 1);
        writeGeometry(shape, definition.data() + 9);
        qToBigEndian(quint16(shape.png.size()), definition.data() + 19);
        frames.append(std::move(definition));

        for (qsizetype offset = 0; offset < shape.png.size(); offset += cursorShapeChunkBytes) {
            QByteArray chunk(chunkHeaderSize, 'n');
            qToBigEndian(shape.hash, chunk.data() + 1);
            qToBigEndian(quint16(offset), chunk.data() + 9);
            chunk.append(shape.png.constData() + offset, qMin(cursorShapeChunkBytes, shape.png.size() - offset));
            frames.append(std::move(chunk));
        }
    }
    QByteArray activate(activationSize, 'M');
    activate[1] = 1;
    qToBigEndian(shape.hash, activate.data() + 2);
    frames.append(std::move(activate));
    return frames;
}

std::optional<CursorShape> CursorShapeReceiver::receive(QByteArrayView frame)
{
    if (!isCursorShapeFrame(frame))
        return std::nullopt;
    const auto *data = frame.data();
    if (frame.front() == 'm') {
        pending_.reset();
        if (frame.size() == definitionSize) {
            CursorShape shape;
            shape.hash = qFromBigEndian<quint64>(data + 1);
            shape.width = qFromBigEndian<quint16>(data + 9);
            shape.height = qFromBigEndian<quint16>(data + 11);
            shape.hotX = qFromBigEndian<quint16>(data + 13);
            shape.hotY = qFromBigEndian<quint16>(data + 15);
            shape.scaleMilli = qFromBigEndian<quint16>(data + 17);
            total_ = qFromBigEndian<quint16>(data + 19);
            if (validDefinition(shape, total_)) {
                shape.png.reserve(total_);
                pending_ = std::move(shape);
            }
        }
    } else if (frame.front() == 'n') {
        const auto bytes = frame.size() - chunkHeaderSize;
        if (!pending_ || bytes <= 0 || bytes > cursorShapeChunkBytes ||
            qFromBigEndian<quint64>(data + 1) != pending_->hash ||
            qFromBigEndian<quint16>(data + 9) != pending_->png.size() || bytes > total_ - pending_->png.size()) {
            pending_.reset();
            return std::nullopt;
        }
        pending_->png.append(data + chunkHeaderSize, bytes);
        if (pending_->png.size() == total_) {
            if (pending_->hash == computeCursorShapeHash(*pending_)) {
                const auto hash = pending_->hash;
                cache_.insert(hash, std::move(*pending_));
            }
            pending_.reset();
        }
    } else {
        if (pending_) {
            pending_.reset();
            return std::nullopt;
        }
        if (frame.size() == 2 && data[1] == 0) {
            CursorShape hidden;
            hidden.visible = false;
            return hidden;
        }
        if (frame.size() == activationSize && data[1] == 1)
            if (const auto *shape = cache_.find(qFromBigEndian<quint64>(data + 2)))
                return *shape;
    }
    return std::nullopt;
}

void CursorShapeReceiver::clear()
{
    pending_.reset();
    cache_.clear();
}
} // wwmm 命名空间
