#include "trusted_channel.h"
#include <QScopeGuard>
#include <QTimer>
#include <QtEndian>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/mem.h>

namespace wwmm
{
namespace {
bool isCertificateRejection()
{
    const auto error = ERR_peek_last_error();
    if (ERR_GET_LIB(error) != ERR_LIB_SSL)
        return false;
    switch (ERR_GET_REASON(error)) {
    case SSL_R_CERTIFICATE_VERIFY_FAILED:
    case SSL_R_PEER_DID_NOT_RETURN_A_CERTIFICATE:
    case SSL_R_SSLV3_ALERT_NO_CERTIFICATE:
    case SSL_R_SSLV3_ALERT_BAD_CERTIFICATE:
    case SSL_R_SSLV3_ALERT_UNSUPPORTED_CERTIFICATE:
    case SSL_R_SSLV3_ALERT_CERTIFICATE_REVOKED:
    case SSL_R_SSLV3_ALERT_CERTIFICATE_EXPIRED:
    case SSL_R_SSLV3_ALERT_CERTIFICATE_UNKNOWN:
    case SSL_R_TLSV1_ALERT_UNKNOWN_CA:
    case SSL_R_TLSV1_ALERT_ACCESS_DENIED:
#ifdef SSL_R_TLSV1_ALERT_CERTIFICATE_REQUIRED
    case SSL_R_TLSV1_ALERT_CERTIFICATE_REQUIRED:
#endif
#ifdef SSL_R_INVALID_RAW_PUBLIC_KEY
    case SSL_R_INVALID_RAW_PUBLIC_KEY:
#endif
        return true;
    default:
        return false;
    }
}
}

TrustedChannel::TrustedChannel(QIODevice *socket, DeviceStore &store, QByteArray expected, QObject *parent,
                               Mode mode, QByteArray binding, bool server)
    : QObject(parent), socket_(socket), tcp_(qobject_cast<QTcpSocket *>(socket)), binding_(std::move(binding)),
      server_(server), store_(store), expected_(std::move(expected)), mode_(mode)
{
    socket->setParent(this);
    connect(socket, &QIODevice::readyRead, this, &TrustedChannel::pump);
    auto lost = [this] { stop(tr("桌面连接已断开。"), true); };
    if (tcp_) {
        tcp_->setReadBufferSize(32768);
        connect(tcp_, &QTcpSocket::disconnected, this, lost);
        connect(tcp_, &QTcpSocket::errorOccurred, this, lost);
    } else {
        connect(socket, &QIODevice::readChannelFinished, this, lost);
    }
    QTimer::singleShot(7000, this, [this] {
        if (!bound_)
            stop(tr("设备身份验证超时。"), true);
    });
}

TrustedChannel::~TrustedChannel()
{
    OPENSSL_cleanse(clear_.data(), size_t(clear_.size()));
}

ssl_verify_result_t TrustedChannel::verify(SSL *ssl, uint8_t *alert)
{
    auto *self = static_cast<TrustedChannel *>(SSL_get_app_data(ssl));
    EVP_PKEY *key = SSL_get0_peer_rpk(ssl);
    QByteArray raw(32, '\0');
    size_t size = 32;
    if (!self || !key || EVP_PKEY_id(key) != EVP_PKEY_ED25519 ||
        !EVP_PKEY_get_raw_public_key(key, reinterpret_cast<uint8_t *>(raw.data()), &size) || size != 32 ||
        !self->store_.peers().contains(raw) || (!self->expected_.isEmpty() && raw != self->expected_)) {
        if (self)
            self->authRejected_ = true;
        *alert = SSL_AD_ACCESS_DENIED;
        return ssl_verify_invalid;
    }
    self->peer_ = raw;
    return ssl_verify_ok;
}

void TrustedChannel::start()
{
    if (ended_ || tls_)
        return;
    bssl::UniquePtr<SSL_CTX> ctx(SSL_CTX_new(TLS_method()));
    constexpr uint8_t rawKey = TLSEXT_cert_type_rpk;
    constexpr uint16_t signature = SSL_SIGN_ED25519;
    if (!ctx || !SSL_CTX_set_min_proto_version(ctx.get(), TLS1_3_VERSION) ||
        !SSL_CTX_set_max_proto_version(ctx.get(), TLS1_3_VERSION) ||
        !SSL_CTX_set1_accepted_peer_cert_types(ctx.get(), &rawKey, 1) ||
        !SSL_CTX_set_signing_algorithm_prefs(ctx.get(), &signature, 1) ||
        !SSL_CTX_set_verify_algorithm_prefs(ctx.get(), &signature, 1) || !store_.addTlsIdentity(ctx.get()))
        return stop(tr("无法初始化本机桌面身份。"));
    SSL_CTX_set_options(ctx.get(), SSL_OP_NO_TICKET);
    SSL_CTX_set_session_cache_mode(ctx.get(), SSL_SESS_CACHE_OFF);
    SSL_CTX_set_custom_verify(ctx.get(), SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, verify);
    tls_.reset(SSL_new(ctx.get()));
    bssl::UniquePtr<BIO> in(BIO_new(BIO_s_mem())), out(BIO_new(BIO_s_mem()));
    if (!tls_ || !in || !out)
        return stop(tr("无法创建加密桌面连接。"));
    BIO_set_mem_eof_return(in.get(), -1);
    SSL_set_bio(tls_.get(), in.release(), out.release());
    SSL_set_app_data(tls_.get(), this);
    if (!tcp_ && (binding_.size() != 32 || expected_.size() != 32))
        return stop(tr("公网会话绑定信息无效。"));
    if (tcp_)
        tcp_->setSocketOption(QAbstractSocket::LowDelayOption, 1);
    if (server_ || mode_ == Mode::DataServer || (mode_ == Mode::Control && expected_.isEmpty()))
        SSL_set_accept_state(tls_.get());
    else {
        SSL_set_connect_state(tls_.get());
        if (tcp_ && mode_ == Mode::Control && socket_->write("WMV3", 4) != 4)
            return stop(tr("无法发送桌面请求。"));
    }
    pump();
}

bool TrustedChannel::flush()
{
    auto *out = SSL_get_wbio(tls_.get());
    char block[4096];
    while (BIO_pending(out)) {
        int n = BIO_read(out, block, sizeof(block));
        if (n <= 0 || socket_->bytesToWrite() > (mode_ == Mode::Control ? 32768 : 98304) ||
            socket_->write(block, n) != n)
            return false;
    }
    return true;
}

void TrustedChannel::pump()
{
    if (!tls_ || ended_)
        return;
    auto wire = socket_->readAll();
    if ((!ready_ && wire.size() > 65536 - handshakeBytes_) ||
        (!wire.isEmpty() && BIO_write(SSL_get_rbio(tls_.get()), wire.data(), int(wire.size())) != wire.size()))
        return stop(tr("桌面协议数据无效。"));
    if (!ready_) {
        handshakeBytes_ += int(wire.size());
        ERR_clear_error();
        int ret = SSL_do_handshake(tls_.get());
        auto err = SSL_get_error(tls_.get(), ret);
        if (ret != 1 && err != SSL_ERROR_WANT_READ) {
            if (authRejected_ || isCertificateRejection())
                return stop(tr("双方设备身份验证失败，请检查配对记录。"));
            return stop(tr("桌面连接已断开。"), true);
        }
        if (!flush())
            return stop(tr("桌面连接已断开。"), true);
        if (ret != 1)
            return;
        if (peer_.isEmpty() || !store_.peers().contains(peer_))
            return stop(tr("设备信任已撤销。"));
        ready_ = true;
        if (!tcp_) {
            // 在设备双向 TLS 内核对信令摘要，防止中继串联不同会话、路由或代次。
            if (!send("wan/1" + binding_))
                return stop(tr("无法绑定公网会话。"));
        } else {
            bound_ = true;
            emit authenticated();
        }
    }
    char buf[4096];
    const auto wipe = qScopeGuard([&] { OPENSSL_cleanse(buf, sizeof(buf)); });
    const int prefix = mode_ == Mode::Control ? 1 : 2;
    while (!ended_) {
        ERR_clear_error();
        int n = SSL_read(tls_.get(), buf, sizeof(buf));
        if (n <= 0) {
            // TLS 1.3 客户端可能在本地握手完成后才收到服务端拒绝。
            if (SSL_get_error(tls_.get(), n) != SSL_ERROR_WANT_READ)
                stop(isCertificateRejection() ? tr("双方设备身份验证失败，请检查配对记录。")
                                              : tr("桌面连接已关闭。"));
            return;
        }
        clear_.append(buf, n);
        while (clear_.size() >= prefix && !ended_) {
            const int len = prefix == 1 ? quint8(clear_[0]) : qFromBigEndian<quint16>(clear_.constData());
            if (len == 0 || len > maxDataFrame)
                return stop(tr("桌面协议消息无效。"));
            if (clear_.size() < prefix + len)
                break;
            const auto frame = clear_.mid(prefix, len);
            OPENSSL_cleanse(clear_.data(), size_t(prefix + len));
            clear_.remove(0, prefix + len);
            if (!bound_) {
                if (frame != "wan/1" + binding_)
                    return stop(tr("公网会话身份校验失败。"));
                bound_ = true;
                emit authenticated();
            } else {
                emit message(frame);
            }
        }
    }
}

bool TrustedChannel::send(const QByteArray &message)
{
    if (!ready_ || ended_ || message.isEmpty() ||
        message.size() > (mode_ == Mode::Control ? 255 : maxDataFrame))
        return false;
    QByteArray data(mode_ == Mode::Control ? 1 : 2, char(message.size()));
    if (mode_ != Mode::Control)
        qToBigEndian(quint16(message.size()), data.data());
    data += message;
    if (SSL_write(tls_.get(), data.constData(), int(data.size())) != data.size() || !flush())
        return false;
    // Hand the record to the TCP stack in this event, including when the GUI is busy painting.
    if (tcp_) tcp_->flush();
    return !ended_;
}

QString TrustedChannel::tlsVersion() const
{
    return ready_ ? QString::fromLatin1(SSL_get_version(tls_.get())).replace("TLSv", "TLS ") : QString{};
}

QString TrustedChannel::cipherSuite() const
{
    const auto *cipher = ready_ ? SSL_get_current_cipher(tls_.get()) : nullptr;
    return cipher ? QString::fromLatin1(SSL_CIPHER_get_name(cipher)) : QString{};
}

QByteArray TrustedChannel::mediaKeys(bool audio) const
{
    const QByteArrayView label = audio ? QByteArrayView("EXPORTER-WWMM-system-audio-v1")
                                       : QByteArrayView("EXPORTER-WWMM-desktop-v3-SRTP");
    QByteArray keys(audio ? 30 : 60, '\0');
    if (!ready_ || ended_ ||
        !SSL_export_keying_material(tls_.get(), reinterpret_cast<uint8_t *>(keys.data()), keys.size(),
                                    label.data(), size_t(label.size()),
                                    reinterpret_cast<const uint8_t *>(binding_.constData()), binding_.size(),
                                    binding_.isEmpty() ? 0 : 1)) {
        OPENSSL_cleanse(keys.data(), size_t(keys.size()));
        return {};
    }
    return keys;
}

void TrustedChannel::finish(const QByteArray &lastMessage)
{
    if (ended_ || !send(lastMessage)) {
        deleteLater();
        return;
    }
    ended_ = true;
    socket_->disconnect(this);
    SSL_shutdown(tls_.get());
    flush();
    if (tcp_) {
        connect(tcp_, &QTcpSocket::disconnected, this, &QObject::deleteLater);
        tcp_->disconnectFromHost();
    } else {
        socket_->close();
    }
    QTimer::singleShot(1000, this, &QObject::deleteLater);
}

void TrustedChannel::stop(const QString &reason, bool transportLost)
{
    if (ended_)
        return;
    ended_ = true;
    socket_->disconnect(this);
    // 本端拒绝时先发送 TLS 告警，避免对端只收到 TCP 断开。
    if (authRejected_ && flush() && tcp_)
        tcp_->flush();
    if (tcp_) tcp_->abort();
    else socket_->close();
    emit closed(reason, transportLost);
}
} // namespace wwmm
