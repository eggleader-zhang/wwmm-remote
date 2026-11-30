#pragma once

#include <QByteArray>
#include <QCache>
#include <QList>
#include <QMetaType>
#include <optional>
#include <utility>

namespace wwmm {
inline constexpr quint16 cursorShapeMaxDimension = 128;
inline constexpr qsizetype cursorShapeMaxPngBytes = 32768;
inline constexpr quint16 cursorShapeMinScale = 500, cursorShapeMaxScale = 4000;
inline constexpr qsizetype cursorShapeCacheLimit = 64;
inline constexpr qsizetype cursorShapeChunkBytes = 244;

struct CursorShape {
    bool visible = true;
    quint64 hash = 0;
    quint16 width = 0, height = 0, hotX = 0, hotY = 0, scaleMilli = 1000;
    QByteArray png;

    bool isValid() const;
    bool operator==(const CursorShape &) const = default;
};

quint64 computeCursorShapeHash(const CursorShape &shape);
bool isCursorShapeFrame(QByteArrayView frame);
QList<QByteArray> encodeCursorShape(const CursorShape &shape, bool cached = false);

template <typename Key, typename Value> class CursorShapeCache {
  public:
    const Value *find(const Key &key) const { return values_.object(key); }
    void insert(const Key &key, Value value) { values_.insert(key, new Value(std::move(value))); }
    void clear() { values_.clear(); }

  private:
    QCache<Key, Value> values_{cursorShapeCacheLimit};
};

class CursorShapeReceiver {
  public:
    std::optional<CursorShape> receive(QByteArrayView frame);
    void clear();

  private:
    CursorShapeCache<quint64, CursorShape> cache_;
    std::optional<CursorShape> pending_;
    qsizetype total_ = 0;
};
} // wwmm 命名空间

Q_DECLARE_METATYPE(wwmm::CursorShape)
