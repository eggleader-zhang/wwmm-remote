#include "session_transport.h"
#include <QtEndian>
#include <cstring>

namespace wwmm {
SessionStream::SessionStream(Writer send, QObject *parent) : QIODevice(parent), writer_(std::move(send))
{
    open(ReadWrite | Unbuffered);
}
void SessionStream::receive(const QByteArray &wire)
{
    if (!isOpen())
        return;
    if (wire.size() > 98304 - input_.size())
        return interrupt();
    input_ += wire;
    emit readyRead();
}
void SessionStream::drained(qint64 n)
{
    n = qBound(qint64(0), n, pending_);
    pending_ -= n;
    if (n > 0)
        emit bytesWritten(n);
}
void SessionStream::interrupt()
{
    if (isOpen()) {
        close();
        emit readChannelFinished();
    }
}
qint64 SessionStream::readData(char *data, qint64 size)
{
    const auto n = qMin<qint64>(size, input_.size());
    if (n)
        std::memcpy(data, input_.constData(), size_t(n));
    input_.remove(0, n);
    return n;
}
qint64 SessionStream::writeData(const char *data, qint64 size)
{
    if (size > 8192 || pending_ + size > 131072 || !writer_(QByteArray(data, size)))
        return -1;
    pending_ += size;
    return size;
}
SessionTransport::SessionTransport(ConnectionInfo info, Writer writer, QObject *parent)
    : QObject(parent), info_(std::move(info)), writer_(std::move(writer)) {}
SessionStream *SessionTransport::openControl()
{
    if (control_ || stopped_)
        return nullptr;
    control_ = new SessionStream([this, guard = QPointer(this)](const QByteArray &v) {
        return guard && !stopped_ && writer_(1, v);
    }, this);
    return control_;
}
SessionStream *SessionTransport::openData(const QByteArray &token)
{
    if (token.size() != 16 || stopped_)
        return nullptr;
    // 锁屏、解锁分别销毁与重建数据 TLS，旧绑定的迟到字节不能交给新通道。
    disableData();
    token_ = token;
    data_ = new SessionStream([this, token, guard = QPointer(this)](const QByteArray &v) {
        return guard && !stopped_ && token_ == token && writer_(2, token + v);
    }, this);
    return data_;
}
void SessionTransport::deliver(quint8 type, const QByteArray &wire)
{
    if (stopped_)
        return;
    if (type == 1 && control_)
        control_->receive(wire);
    else if (type == 2 && data_ && wire.size() > 16 && wire.startsWith(token_))
        data_->receive(wire.sliced(16));
    else if (type == 3 && wire.size() <= 2048)
        emit mediaReceived(wire);
    else if (type == 4 && control_ && wire.size() == 4)
        control_->drained(qFromBigEndian<quint32>(wire.constData()));
    else if (type == 5 && data_ && wire.size() == 4)
        data_->drained(qint64(qFromBigEndian<quint32>(wire.constData())) - 16);
}
void SessionTransport::sendMedia(const QByteArray &wire)
{
    if (!stopped_ && wire.size() <= 2048)
        writer_(3, wire);
}
void SessionTransport::disableData()
{
    token_.clear();
    if (data_)
        data_->interrupt();
    data_.clear();
}
void SessionTransport::finish(bool lost)
{
    if (stopped_)
        return;
    stopped_ = true;
    emit finished(lost);
    if (control_)
        control_->interrupt();
    disableData();
}
} // namespace wwmm
