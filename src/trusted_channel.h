#pragma once
#include "device_store.h"
#include <QTcpSocket>
#include <openssl/ssl.h>

namespace wwmm
{
class TrustedChannel final : public QObject
{
    Q_OBJECT
public:
  enum class Mode { Control, DataClient, DataServer };
  TrustedChannel(QIODevice *socket, DeviceStore &store, QByteArray expectedHost, QObject *parent,
                 Mode mode = Mode::Control, QByteArray binding = {}, bool server = false);
  ~TrustedChannel() override;

  qint64 pendingBytes() const { return socket_->bytesToWrite(); }
  QString tlsVersion() const;
  QString cipherSuite() const;

  static constexpr int maxDataFrame = 16384 + 64;
  void start();
  void stop(const QString &reason, bool transportLost = false);
  void finish(const QByteArray &lastMessage);
  bool send(const QByteArray &message);
  QByteArray mediaKeys(bool audio = false) const;
  const QByteArray &peerKey() const { return peer_; }
signals:
    void authenticated();
    void message(const QByteArray &data);
    void closed(const QString &reason, bool transportLost);

private:
    static ssl_verify_result_t verify(SSL *ssl, uint8_t *alert);
    bool flush();
    void pump();
    QIODevice *socket_;
    QTcpSocket *tcp_;
    QByteArray binding_;
    bool server_, bound_ = false;
    DeviceStore &store_;
    QByteArray expected_, peer_, clear_;
    bssl::UniquePtr<SSL> tls_;
    bool ready_ = false, ended_ = false;
    bool authRejected_ = false;
    Mode mode_;
    int handshakeBytes_ = 0;
};
} // namespace wwmm
