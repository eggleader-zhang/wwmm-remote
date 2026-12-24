#pragma once

#include <QIODevice>
#include <QPointer>
#include <QString>
#include <functional>

namespace wwmm {
// 数据流只接收当前会话的密文，保持上层 TLS 与底层传输的边界。
class SessionStream final : public QIODevice {
    Q_OBJECT
public:
    using Writer = std::function<bool(const QByteArray &)>;
    SessionStream(Writer send, QObject *parent);
    bool isSequential() const override { return true; }
    qint64 bytesAvailable() const override { return input_.size() + QIODevice::bytesAvailable(); }
    qint64 bytesToWrite() const override { return pending_; }
    void receive(const QByteArray &wire);
    void drained(qint64 n);
    void interrupt();

private:
    qint64 readData(char *data, qint64 size) override;
    qint64 writeData(const char *data, qint64 size) override;
    QByteArray input_;
    Writer writer_;
    qint64 pending_ = 0;
};

enum class ConnectionRoute { Local, Negotiating, Direct, Relay };
struct ConnectionInfo {
    ConnectionRoute route = ConnectionRoute::Local;
    QString service, peerId;
    QByteArray peerKey, sessionId, binding;
    bool host = false, control = false;
    int platform = 0;
    bool account = false;
    QString peerName;
    bool internet() const { return route != ConnectionRoute::Local; }
};

class SessionTransport final : public QObject {
    Q_OBJECT
public:
    using Writer = std::function<bool(quint8, const QByteArray &)>;
    SessionTransport(ConnectionInfo info, Writer writer, QObject *parent);
    const ConnectionInfo &info() const { return info_; }
    SessionStream *openControl();
    SessionStream *openData(const QByteArray &token);
    void deliver(quint8 type, const QByteArray &wire);
    void sendMedia(const QByteArray &wire);
    void disableData();
    void finish(bool lost = false);

signals:
    void mediaReceived(const QByteArray &wire);
    void finished(bool lost);

private:
    const ConnectionInfo info_;
    Writer writer_;
    QPointer<SessionStream> control_, data_;
    QByteArray token_;
    bool stopped_ = false;
};
} // namespace wwmm
