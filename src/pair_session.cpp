#include "pair_session.h"
#include <QScopeGuard>
#include <QTimer>
#include <QtEndian>
#include <openssl/err.h>
#include <openssl/mem.h>

namespace wwmm
{
struct PairCredentials {
    bssl::UniquePtr<SSL_CTX> tls;
    QByteArray serverIdentity;
    bool server;
    QByteArray binding;
};

namespace
{
auto bytes(const QByteArray &value)
{
    return reinterpret_cast<const uint8_t *>(value.constData());
}
constexpr uint8_t context[] = "WWMM Remote LAN pairing v2";
constexpr uint8_t clientId[] = "pairing-client";
constexpr char exporter[] = "EXPORTER-WWMM-pairing-v2";
const auto invalid = QT_TRANSLATE_NOOP("wwmm::PairSession", "配对验证未通过，请核对设备和配对码。");
} // namespace

bool validPairCode(const QString &code)
{
    if (code.size() != 8)
        return false;
    for (QChar c : code)
        if (c < u'0' || c > u'9')
            return false;
    return true;
}

PairContext pairingContext(const QString &code, const QByteArray &serverKey, bool server, const QByteArray &binding)
{
    if (serverKey.size() != 32 || !validPairCode(code) || (!binding.isEmpty() && binding.size() != 32))
        return {};
    auto pass = code.toLatin1();
    const auto wipePass = qScopeGuard([&] { OPENSSL_cleanse(pass.data(), size_t(pass.size())); });
    struct Secrets {
        uint8_t w0[32], w1[32], record[65];
        ~Secrets()
        {
            OPENSSL_cleanse(this, sizeof(*this));
        }
    } secret{};
    if (!SSL_spake2plusv1_register(secret.w0, secret.w1, secret.record, bytes(pass), pass.size(), clientId,
                                   sizeof(clientId) - 1, bytes(serverKey), serverKey.size()))
        return {};
    const auto label = binding.isEmpty() ? QByteArray(reinterpret_cast<const char *>(context), sizeof(context) - 1)
                                        : QByteArray("WWMM Remote WAN pairing v1") + binding;
    bssl::UniquePtr<SSL_CREDENTIAL> cred(
        server ? SSL_CREDENTIAL_new_spake2plusv1_server(
                     bytes(label), label.size(), clientId, sizeof(clientId) - 1, bytes(serverKey),
                     serverKey.size(), 5, secret.w0, sizeof(secret.w0), secret.record, sizeof(secret.record))
               : SSL_CREDENTIAL_new_spake2plusv1_client(
                     bytes(label), label.size(), clientId, sizeof(clientId) - 1, bytes(serverKey),
                     serverKey.size(), 1, secret.w0, sizeof(secret.w0), secret.w1, sizeof(secret.w1)));
    bssl::UniquePtr<SSL_CTX> ctx(SSL_CTX_new(TLS_method()));
    if (!ctx || !cred || !SSL_CTX_set_min_proto_version(ctx.get(), TLS1_3_VERSION) ||
        !SSL_CTX_set_max_proto_version(ctx.get(), TLS1_3_VERSION) ||
        !SSL_CTX_add1_credential(ctx.get(), cred.get()))
        return {};
    SSL_CTX_set_session_cache_mode(ctx.get(), SSL_SESS_CACHE_OFF);
    SSL_CTX_set_options(ctx.get(), SSL_OP_NO_TICKET);
    return std::make_shared<PairCredentials>(PairCredentials{std::move(ctx), serverKey, server, binding});
}

PairSession::PairSession(QIODevice *socket, const PairContext &ctx, DeviceStore &store, QString name,
                         QByteArray expected, Save save, QObject *parent)
    : QObject(parent), socket_(socket), context_(ctx->binding), tls_(SSL_new(ctx->tls.get())), store_(store), localName_(std::move(name)),
      expected_(std::move(expected)), serverIdentity_(ctx->serverIdentity), save_(std::move(save)), next_(ctx->server ? 'C' : 'S')
{
    if (tls_) {
        if (ctx->server)
            SSL_set_accept_state(tls_.get());
        else
            SSL_set_connect_state(tls_.get());
    }
    socket_->setParent(this);
    connect(socket_, &QIODevice::readyRead, this, &PairSession::pump);
    auto disconnected = [this] {
        if (!ended_)
            stop(tr("连接已断开，请重新配对。"));
        deleteLater();
    };
    if (auto *tcp = qobject_cast<QTcpSocket *>(socket)) {
        tcp->setReadBufferSize(65536);
        connect(tcp, &QTcpSocket::disconnected, this, disconnected);
        connect(tcp, &QTcpSocket::errorOccurred, this,
                [this] { stop(tr("配对连接中断，请确认对方已开启配对。")); });
    } else {
        connect(socket, &QIODevice::readChannelFinished, this, disconnected);
    }
    QTimer::singleShot(12000, this, [this] { stop(tr("配对连接超时。")); });
}

PairSession::~PairSession()
{
    OPENSSL_cleanse(binding_.data(), size_t(binding_.size()));
}

void PairSession::start()
{
    if (ended_ || (tls_ && SSL_get_rbio(tls_.get())))
        return;
    if (context_.isEmpty() != bool(qobject_cast<QTcpSocket *>(socket_)))
        return stop(tr(invalid));
    bssl::UniquePtr<BIO> input(BIO_new(BIO_s_mem())), output(BIO_new(BIO_s_mem()));
    if (!tls_ || !input || !output) {
        stop(tr("无法初始化加密连接。"));
        return;
    }
    BIO_set_mem_eof_return(input.get(), -1);
    SSL_set_bio(tls_.get(), input.release(), output.release());
    if (context_.isEmpty() && !SSL_is_server(tls_.get()) && socket_->write("WMP2", 4) != 4) {
        stop(tr("无法连接到对方。"));
        return;
    }
    pump();
}

bool PairSession::flush()
{
    char buffer[8192];
    auto *out = SSL_get_wbio(tls_.get());
    while (BIO_pending(out)) {
        const int n = BIO_read(out, buffer, sizeof(buffer));
        if (n <= 0 || socket_->write(buffer, n) != n)
            return false;
    }
    return true;
}

void PairSession::pump()
{
    if (ended_ || !tls_ || !SSL_get_rbio(tls_.get()))
        return;
    auto wire = socket_->readAll();
    if (wire.size() > 98304 - bytesIn_ || (!wire.isEmpty() && BIO_write(SSL_get_rbio(tls_.get()), wire.data(),
                                                                       int(wire.size())) != wire.size())) {
        stop(tr(invalid));
        return;
    }
    bytesIn_ += int(wire.size());
    if (!secured_) {
        ERR_clear_error();
        const int ret = SSL_do_handshake(tls_.get());
        const auto error = SSL_get_error(tls_.get(), ret);
        if (!flush()) {
            stop(tr(invalid));
            return;
        }
        if (ret != 1) {
            if (error != SSL_ERROR_WANT_READ)
                stop(tr(invalid));
            return;
        }
        binding_.resize(32);
        if (!SSL_export_keying_material(tls_.get(), reinterpret_cast<uint8_t *>(binding_.data()), 32,
                                        exporter, sizeof(exporter) - 1, nullptr, 0, 0)) {
            stop(tr(invalid));
            return;
        }
        secured_ = true;
        if (!SSL_is_server(tls_.get()) && !sendFrame(proof('C'))) {
            stop(tr(invalid));
            return;
        }
    }
    while (!ended_) {
        char buf[512];
        ERR_clear_error();
        const int n = SSL_read(tls_.get(), buf, sizeof(buf));
        if (n <= 0) {
            if (SSL_get_error(tls_.get(), n) != SSL_ERROR_WANT_READ)
                stop(tr(invalid));
            return;
        }
        plaintext_.append(buf, n);
        while (plaintext_.size() >= 2 && !ended_) {
            const auto size = qFromBigEndian<quint16>(plaintext_.constData());
            if (!size || size > 192) {
                stop(tr(invalid));
                return;
            }
            if (plaintext_.size() < size + 2)
                break;
            const auto frame = plaintext_.mid(2, size);
            plaintext_.remove(0, size + 2);
            if (!receiveFrame(frame)) {
                stop(tr(invalid));
                return;
            }
        }
    }
}

bool PairSession::sendFrame(const QByteArray &data)
{
    if (data.isEmpty() || data.size() > 192)
        return false;
    QByteArray framed(2, '\0');
    qToBigEndian<quint16>(quint16(data.size()), framed.data());
    framed += data;
    return SSL_write(tls_.get(), framed.constData(), int(framed.size())) == framed.size() && flush();
}

QByteArray PairSession::signedData(char role, const QByteArray &client, const QByteArray &server,
                                   const QByteArray &name) const
{
    QByteArray result;
    result.reserve(19 + binding_.size() + client.size() + server.size() + name.size());
    result.append("WWMM pair proof v2").append(context_).append(role).append(binding_).append(client).append(server).append(name);
    return result;
}
QByteArray PairSession::proof(char role) const
{
    const auto &own = store_.publicKey();
    const auto name = localName_.toUtf8();
    auto msg =
        role == 'C' ? signedData(role, own, serverIdentity_, name) : signedData(role, peerKey_, own, name);
    const auto signature = store_.sign(msg);
    OPENSSL_cleanse(msg.data(), size_t(msg.size()));
    return signature.size() == 64 ? QByteArray(1, role) + own + name + signature : QByteArray{};
}
bool PairSession::readProof(const QByteArray &frame, char role)
{
    if (frame.size() < 98 || frame.size() > 160)
        return false;
    const auto key = frame.mid(1, 32);
    const auto name = frame.mid(33, frame.size() - 97);
    const auto display = QString::fromUtf8(name);
    const auto &own = store_.publicKey();
    auto msg = role == 'C' ? signedData(role, key, own, name) : signedData(role, own, key, name);
    const auto wipe = qScopeGuard([&] { OPENSSL_cleanse(msg.data(), size_t(msg.size())); });
    // 探测返回的身份仅用于 SPAKE2+ 派生，双方公钥和名称都须通过本次 TLS 导出值绑定的签名验证。
    if (key == own || (!expected_.isEmpty() && key != expected_) || (role == 'S' && key != serverIdentity_) ||
        display.toUtf8() != name ||
        !validDeviceName(display) || !DeviceStore::verify(key, msg, frame.last(64)))
        return false;
    peerKey_ = key;
    peerName_ = display;
    return true;
}
bool PairSession::receiveFrame(const QByteArray &frame)
{
    if (frame[0] != next_)
        return false;
    if (next_ == 'C' || next_ == 'S') {
        if (!readProof(frame, next_))
            return false;
        const bool server = next_ == 'C';
        next_ = server ? 'A' : 'D';
        return sendFrame(server ? proof('S') : QByteArray("A"));
    }
    if (frame.size() != 1)
        return false;
    QString error;
    if (next_ == 'A' || next_ == 'D') {
        if (!save_(peerKey_, peerName_, error)) {
            stop(error);
            return false;
        }
        if (!context_.isEmpty()) {
            // 双方都写入待确认状态后再启用绑定，最后一步丢失时允许重新配对。
            const bool server = next_ == 'A';
            next_ = server ? 'F' : 'G';
            return sendFrame(server ? "D" : "F");
        }
        if (next_ == 'A' && !sendFrame("D"))
            return false;
    } else {
        if (!confirm_ || !confirm_(peerKey_, peerName_, error)) {
            stop(error);
            return false;
        }
        if (next_ == 'F' && !sendFrame("G"))
            return false;
    }
    end(true, tr("本机已保存 %1 的设备身份。").arg(peerName_));
    return true;
}
void PairSession::stop(const QString &reason)
{
    end(false, reason);
}
void PairSession::end(bool success, const QString &reason)
{
    if (ended_)
        return;
    ended_ = true;
    OPENSSL_cleanse(binding_.data(), size_t(binding_.size()));
    binding_.clear();
    if (success) {
        if (auto *tcp = qobject_cast<QTcpSocket *>(socket_))
            tcp->disconnectFromHost();
        else
            socket_->close();
        QTimer::singleShot(2000, this, &QObject::deleteLater);
    } else {
        if (auto *tcp = qobject_cast<QTcpSocket *>(socket_))
            tcp->abort();
        else
            socket_->close();
        deleteLater();
    }
    emit finished(success, reason);
}
} // namespace wwmm
