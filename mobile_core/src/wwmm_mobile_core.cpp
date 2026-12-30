// WWMM Remote 跨端移动原生核心实现（无 JNI/Android/iOS 平台依赖）：
// 1) Ed25519 身份与签名；
// 2) BoringSSL TLS 1.3 Raw Public Key 内存 BIO 会话（对齐 src/trusted_channel.cpp）；
// 3) BoringSSL TLS 1.3 SPAKE2+ v1 局域网配对内存 BIO 会话（对齐 src/pair_session.cpp）；
// 4) libsrtp2 SRTP/SRTCP 加解密（对齐 src/video_link.cpp）与 libopus 解码；
// 5) PBKDF2-SHA256 辅助。
//
// 安全与稳定性约定：
// - 所有含私钥/种子/会话密钥/明文的缓冲区在离开作用域或销毁时用 OPENSSL_cleanse 清理；
// - 原生句柄存入带互斥锁的注册表，调用期间持有 shared_ptr，避免并发销毁造成 use-after-free；
// - 所有 C ABI 入口均捕获 C++ 异常，绝不跨越 C/Swift/JNI 边界。

#include "wwmm_mobile_core.h"

#include <openssl/curve25519.h>
#include <openssl/crypto.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/mem.h>
#include <openssl/rand.h>
#include <openssl/ssl.h>

#include <srtp.h>
#include <opus.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace wwmm_mobile_core
{
namespace
{
// 与桌面端一致的 SPAKE2+ 局域网配对参数。
constexpr uint8_t kSpakeContext[] = "WWMM Remote LAN pairing v2";
constexpr uint8_t kSpakeClientId[] = "pairing-client";
constexpr char kSpakeExporter[] = "EXPORTER-WWMM-pairing-v2";

// 与桌面端一致的握手输入上限（src/trusted_channel.cpp / src/pair_session.cpp）。
constexpr int kTlsMaxHandshakeBytes = 65536;
constexpr int kSpakeMaxHandshakeBytes = 98304;

/** 离开作用域时清理敏感内存。 */
struct ScopeWipe
{
    void *data;
    size_t size;
    ScopeWipe(void *ptr, size_t len) : data(ptr), size(len) {}
    ~ScopeWipe()
    {
        if (data != nullptr && size > 0)
            OPENSSL_cleanse(data, size);
    }
    ScopeWipe(const ScopeWipe &) = delete;
    ScopeWipe &operator=(const ScopeWipe &) = delete;
};

static void wipeVector(std::vector<uint8_t> &value)
{
    if (!value.empty())
        OPENSSL_cleanse(value.data(), value.size());
    value.clear();
}

/** 分配并复制 C 字节缓冲区；空数据返回 {nullptr, 0}。 */
static wwmm_bytes_t copyToBytes(const uint8_t *data, size_t len)
{
    wwmm_bytes_t out{nullptr, 0};
    if (len == 0 || data == nullptr)
        return out;
    auto *ptr = static_cast<uint8_t *>(std::malloc(len));
    if (ptr == nullptr)
        return out;
    std::memcpy(ptr, data, len);
    out.data = ptr;
    out.len = len;
    return out;
}

/** 安全复制 C 字符串到调用方提供的固定缓冲区。 */
static void copyStringToBuffer(const std::string &src, char *dst, size_t cap)
{
    if (dst == nullptr || cap == 0)
        return;
    const size_t n = std::min(src.size(), cap - 1);
    if (n > 0)
        std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

/** 与 TrustedChannel::isCertificateRejection 严格一致的身份拒绝判定。 */
static bool isCertificateRejectionError()
{
    const uint32_t error = ERR_peek_last_error();
    if (ERR_GET_LIB(error) != ERR_LIB_SSL)
        return false;
    switch (ERR_GET_REASON(error))
    {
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

/** SPAKE2+ 配对码/认证失败在 BoringSSL 中表现为握手解码/解密错误或对应告警。 */
static bool isSpakeAuthRejectionError()
{
    const uint32_t error = ERR_peek_last_error();
    if (ERR_GET_LIB(error) != ERR_LIB_SSL)
        return false;
    switch (ERR_GET_REASON(error))
    {
    case SSL_R_DECODE_ERROR:
    case SSL_R_DECRYPTION_FAILED:
    case SSL_R_DECRYPTION_FAILED_OR_BAD_RECORD_MAC:
    case SSL_R_PAKE_EXHAUSTED:
    case SSL_R_PEER_PAKE_MISMATCH:
    case SSL_R_INVALID_SPAKE2PLUSV1_VALUE:
    case SSL_R_SSLV3_ALERT_HANDSHAKE_FAILURE:
    case SSL_R_SSLV3_ALERT_BAD_RECORD_MAC:
    case SSL_R_TLSV1_ALERT_DECRYPTION_FAILED:
    case SSL_R_SSLV3_ALERT_ILLEGAL_PARAMETER:
    case SSL_R_TLSV1_ALERT_DECODE_ERROR:
    case SSL_R_TLSV1_ALERT_DECRYPT_ERROR:
    case SSL_R_TLSV1_ALERT_ACCESS_DENIED:
        return true;
    default:
        return false;
    }
}

/**
 * 与桌面端 DeviceStore::verify 一致：校验 Ed25519 公钥编码，
 * 按大端比较排除非规范编码与全部小阶点。
 */
static bool validEd25519PublicKeyEncoding(const uint8_t *key)
{
    std::array<uint8_t, 32> normalized{};
    std::memcpy(normalized.data(), key, normalized.size());
    normalized[31] &= 0x7f;
    std::reverse(normalized.begin(), normalized.end());

    static const std::array<uint8_t, 32> one = [] {
        std::array<uint8_t, 32> value{};
        value[31] = 0x01;
        return value;
    }();
    static const std::array<uint8_t, 32> minusOne = {
        0x7f, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
        0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
        0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
        0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xec};
    static const std::array<uint8_t, 32> orderEightY = {
        0x05, 0xfc, 0x53, 0x6d, 0x88, 0x02, 0x38, 0xb1,
        0x39, 0x33, 0xc6, 0xd3, 0x05, 0xac, 0xdf, 0xd5,
        0xf0, 0x98, 0xef, 0xf2, 0x89, 0xf4, 0xc3, 0x45,
        0xb0, 0x27, 0xb2, 0xc2, 0x8f, 0x95, 0xe8, 0x26};
    static const std::array<uint8_t, 32> negOrderEightY = {
        0x7a, 0x03, 0xac, 0x92, 0x77, 0xfd, 0xc7, 0x4e,
        0xc6, 0xcc, 0x39, 0x2c, 0xfa, 0x53, 0x20, 0x2a,
        0x0f, 0x67, 0x10, 0x0d, 0x76, 0x0b, 0x3c, 0xba,
        0x4f, 0xd8, 0x4d, 0x3d, 0x70, 0x6a, 0x17, 0xc7};
    const auto compare = [&normalized](const std::array<uint8_t, 32> &other) {
        return std::memcmp(normalized.data(), other.data(), normalized.size());
    };
    return compare(one) > 0 && compare(minusOne) < 0 &&
           compare(orderEightY) != 0 && compare(negOrderEightY) != 0;
}

/** 线程安全句柄注册表：调用方持有 shared_ptr，销毁与在途调用互不干扰。 */
template <typename T>
class HandleTable
{
  public:
    int64_t add(std::shared_ptr<T> value)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (next_ <= 0)
            next_ = 1;
        while (table_.find(next_) != table_.end())
            ++next_;
        const int64_t id = next_++;
        table_.emplace(id, std::move(value));
        return id;
    }

    std::shared_ptr<T> find(int64_t id)
    {
        if (id <= 0)
            return nullptr;
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = table_.find(id);
        return it == table_.end() ? nullptr : it->second;
    }

    std::shared_ptr<T> remove(int64_t id)
    {
        if (id <= 0)
            return nullptr;
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = table_.find(id);
        if (it == table_.end())
            return nullptr;
        auto result = std::move(it->second);
        table_.erase(it);
        return result;
    }

  private:
    std::mutex mutex_;
    std::unordered_map<int64_t, std::shared_ptr<T>> table_;
    int64_t next_ = 1;
};

/** TLS 1.3 RPK 会话状态；BIO 所有权已交给 SSL，析构只需 SSL_free。 */
struct TlsSession
{
    SSL_CTX *ctx = nullptr;
    SSL *ssl = nullptr;
    std::vector<uint8_t> expectedPeer;
    std::vector<uint8_t> binding;
    std::vector<uint8_t> peerKey;
    std::vector<uint8_t> outgoing;
    std::vector<uint8_t> clear;
    std::vector<uint8_t> pendingWrite;
    bool ready = false;
    bool authRejected = false;
    bool rejected = false;
    bool fatal = false;
    bool closedByPeer = false;
    int handshakeBytes = 0;
    std::mutex mutex;

    ~TlsSession()
    {
        if (ssl != nullptr)
        {
            SSL_free(ssl);
            ssl = nullptr;
        }
        if (ctx != nullptr)
        {
            SSL_CTX_free(ctx);
            ctx = nullptr;
        }
        wipeVector(expectedPeer);
        wipeVector(binding);
        wipeVector(peerKey);
        wipeVector(outgoing);
        wipeVector(clear);
        wipeVector(pendingWrite);
    }
};

/** TLS 1.3 SPAKE2+ 配对会话状态。 */
struct SpakeSession
{
    SSL_CTX *ctx = nullptr;
    SSL *ssl = nullptr;
    std::vector<uint8_t> outgoing;
    std::vector<uint8_t> clear;
    std::vector<uint8_t> binding;
    std::vector<uint8_t> pendingWrite;
    bool secured = false;
    bool rejected = false;
    bool fatal = false;
    bool closedByPeer = false;
    int bytesIn = 0;
    std::mutex mutex;

    ~SpakeSession()
    {
        if (ssl != nullptr)
        {
            SSL_free(ssl);
            ssl = nullptr;
        }
        if (ctx != nullptr)
        {
            SSL_CTX_free(ctx);
            ctx = nullptr;
        }
        wipeVector(outgoing);
        wipeVector(clear);
        wipeVector(binding);
        wipeVector(pendingWrite);
    }
};

struct SrtpSession
{
    srtp_t ctx = nullptr;
    std::mutex mutex;

    ~SrtpSession()
    {
        if (ctx != nullptr)
        {
            srtp_dealloc(ctx);
            ctx = nullptr;
        }
    }
};

struct OpusSession
{
    OpusDecoder *decoder = nullptr;
    int sampleRate = 0;
    int channels = 0;
    std::mutex mutex;

    ~OpusSession()
    {
        if (decoder != nullptr)
        {
            opus_decoder_destroy(decoder);
            decoder = nullptr;
        }
    }
};

// 全局原生句柄表：每个 handle 为 int64_t 非零正整数 ID。
HandleTable<TlsSession> g_tlsSessions;
HandleTable<SpakeSession> g_spakeSessions;
HandleTable<SrtpSession> g_srtpSessions;
HandleTable<OpusSession> g_opusDecoders;

/** 把 wbio 中待发密文追加到 outgoing 队列（调用方已持有会话锁）。 */
static void drainWbio(SSL *ssl, std::vector<uint8_t> &outgoing)
{
    if (ssl == nullptr)
        return;
    BIO *wbio = SSL_get_wbio(ssl);
    if (wbio == nullptr)
        return;
    char buffer[4096];
    while (BIO_pending(wbio) > 0)
    {
        const int n = BIO_read(wbio, buffer, static_cast<int>(sizeof(buffer)));
        if (n <= 0)
            break;
        outgoing.insert(outgoing.end(), buffer, buffer + n);
    }
}

/** 自定义 RPK 验证回调：只接受 Ed25519 RPK，并按需比对 expectedPeer。 */
static ssl_verify_result_t verifyPeerRpk(SSL *ssl, uint8_t *alert)
{
    auto *session = static_cast<TlsSession *>(SSL_get_app_data(ssl));
    EVP_PKEY *key = SSL_get0_peer_rpk(ssl);
    uint8_t raw[32] = {};
    ScopeWipe wipeRaw(raw, sizeof(raw));
    size_t size = sizeof(raw);
    bool ok = session != nullptr && key != nullptr &&
              EVP_PKEY_id(key) == EVP_PKEY_ED25519 &&
              EVP_PKEY_get_raw_public_key(key, raw, &size) == 1 &&
              size == sizeof(raw);
    if (ok && !session->expectedPeer.empty())
    {
        ok = session->expectedPeer.size() == sizeof(raw) &&
             CRYPTO_memcmp(raw, session->expectedPeer.data(), sizeof(raw)) == 0;
    }
    if (!ok)
    {
        if (session != nullptr)
            session->authRejected = true;
        *alert = SSL_AD_ACCESS_DENIED;
        return ssl_verify_invalid;
    }
    session->peerKey.assign(raw, raw + sizeof(raw));
    return ssl_verify_ok;
}

enum class PumpStatus
{
    Ok,
    Closed,
    Rejected,
    Error
};

/** 读取 TLS 会话中的全部可用明文（调用方持有会话锁）。 */
static PumpStatus pumpTlsReads(TlsSession &session)
{
    uint8_t buffer[16384];
    ScopeWipe wipe(buffer, sizeof(buffer));
    int wantWriteRetries = 0;
    while (true)
    {
        ERR_clear_error();
        const int n = SSL_read(session.ssl, buffer, static_cast<int>(sizeof(buffer)));
        if (n > 0)
        {
            session.clear.insert(session.clear.end(), buffer, buffer + n);
            continue;
        }
        const int error = SSL_get_error(session.ssl, n);
        if (error == SSL_ERROR_WANT_READ)
        {
            drainWbio(session.ssl, session.outgoing);
            return PumpStatus::Ok;
        }
        if (error == SSL_ERROR_WANT_WRITE)
        {
            drainWbio(session.ssl, session.outgoing);
            if (++wantWriteRetries < 4)
                continue;
            return PumpStatus::Ok;
        }
        if (error == SSL_ERROR_ZERO_RETURN)
        {
            session.closedByPeer = true;
            drainWbio(session.ssl, session.outgoing);
            return PumpStatus::Closed;
        }
        drainWbio(session.ssl, session.outgoing);
        if (session.authRejected || isCertificateRejectionError())
        {
            session.rejected = true;
            return PumpStatus::Rejected;
        }
        session.fatal = true;
        return PumpStatus::Error;
    }
}

/** 读取 SPAKE2+ 会话中的全部可用明文（调用方持有会话锁）。 */
static PumpStatus pumpSpakeReads(SpakeSession &session)
{
    uint8_t buffer[16384];
    ScopeWipe wipe(buffer, sizeof(buffer));
    int wantWriteRetries = 0;
    while (true)
    {
        ERR_clear_error();
        const int n = SSL_read(session.ssl, buffer, static_cast<int>(sizeof(buffer)));
        if (n > 0)
        {
            session.clear.insert(session.clear.end(), buffer, buffer + n);
            continue;
        }
        const int error = SSL_get_error(session.ssl, n);
        if (error == SSL_ERROR_WANT_READ)
        {
            drainWbio(session.ssl, session.outgoing);
            return PumpStatus::Ok;
        }
        if (error == SSL_ERROR_WANT_WRITE)
        {
            drainWbio(session.ssl, session.outgoing);
            if (++wantWriteRetries < 4)
                continue;
            return PumpStatus::Ok;
        }
        if (error == SSL_ERROR_ZERO_RETURN)
        {
            session.closedByPeer = true;
            drainWbio(session.ssl, session.outgoing);
            return PumpStatus::Closed;
        }
        drainWbio(session.ssl, session.outgoing);
        if (isSpakeAuthRejectionError())
        {
            session.rejected = true;
            return PumpStatus::Rejected;
        }
        session.fatal = true;
        return PumpStatus::Error;
    }
}

/**
 * 刷新 TLS 待写队列；遇到 WANT_WRITE/WANT_READ 时保留剩余明文，
 * 由后续 feed/writeClear 继续刷新，避免数据丢失。
 */
static bool flushTlsPendingWrites(TlsSession &session)
{
    size_t offset = 0;
    int wantWriteRetries = 0;
    while (offset < session.pendingWrite.size())
    {
        ERR_clear_error();
        const size_t remaining = session.pendingWrite.size() - offset;
        const int chunk = static_cast<int>(
            std::min<size_t>(remaining, static_cast<size_t>(std::numeric_limits<int>::max())));
        const int n = SSL_write(session.ssl, session.pendingWrite.data() + offset, chunk);
        if (n > 0)
        {
            offset += static_cast<size_t>(n);
            wantWriteRetries = 0;
            drainWbio(session.ssl, session.outgoing);
            continue;
        }
        const int error = SSL_get_error(session.ssl, n);
        drainWbio(session.ssl, session.outgoing);
        if (error == SSL_ERROR_WANT_WRITE)
        {
            if (++wantWriteRetries >= 8)
                break;
            continue;
        }
        if (error == SSL_ERROR_WANT_READ)
            break;
        if (session.authRejected || isCertificateRejectionError())
            session.rejected = true;
        session.fatal = true;
        wipeVector(session.pendingWrite);
        return false;
    }
    if (offset > 0)
    {
        if (offset >= session.pendingWrite.size())
        {
            wipeVector(session.pendingWrite);
        }
        else
        {
            OPENSSL_cleanse(session.pendingWrite.data(), offset);
            std::memmove(session.pendingWrite.data(),
                         session.pendingWrite.data() + offset,
                         session.pendingWrite.size() - offset);
            session.pendingWrite.resize(session.pendingWrite.size() - offset);
        }
    }
    return true;
}

/** 刷新 SPAKE2+ 待写队列，逻辑与 TLS 版本一致。 */
static bool flushSpakePendingWrites(SpakeSession &session)
{
    size_t offset = 0;
    int wantWriteRetries = 0;
    while (offset < session.pendingWrite.size())
    {
        ERR_clear_error();
        const size_t remaining = session.pendingWrite.size() - offset;
        const int chunk = static_cast<int>(
            std::min<size_t>(remaining, static_cast<size_t>(std::numeric_limits<int>::max())));
        const int n = SSL_write(session.ssl, session.pendingWrite.data() + offset, chunk);
        if (n > 0)
        {
            offset += static_cast<size_t>(n);
            wantWriteRetries = 0;
            drainWbio(session.ssl, session.outgoing);
            continue;
        }
        const int error = SSL_get_error(session.ssl, n);
        drainWbio(session.ssl, session.outgoing);
        if (error == SSL_ERROR_WANT_WRITE)
        {
            if (++wantWriteRetries >= 8)
                break;
            continue;
        }
        if (error == SSL_ERROR_WANT_READ)
            break;
        if (isSpakeAuthRejectionError())
            session.rejected = true;
        session.fatal = true;
        wipeVector(session.pendingWrite);
        return false;
    }
    if (offset > 0)
    {
        if (offset >= session.pendingWrite.size())
        {
            wipeVector(session.pendingWrite);
        }
        else
        {
            OPENSSL_cleanse(session.pendingWrite.data(), offset);
            std::memmove(session.pendingWrite.data(),
                         session.pendingWrite.data() + offset,
                         session.pendingWrite.size() - offset);
            session.pendingWrite.resize(session.pendingWrite.size() - offset);
        }
    }
    return true;
}

/** 全局仅执行一次 srtp_init()。 */
static bool ensureSrtpInitialized()
{
    static std::once_flag once;
    static srtp_err_status_t status = srtp_err_status_ok;
    std::call_once(once, [] { status = srtp_init(); });
    return status == srtp_err_status_ok;
}

} // namespace
} // namespace wwmm_mobile_core

using namespace wwmm_mobile_core;

extern "C" {

void wwmm_bytes_free(wwmm_bytes_t buf)
{
    if (buf.data != nullptr)
    {
        if (buf.len > 0)
            OPENSSL_cleanse(buf.data, buf.len);
        std::free(buf.data);
    }
}

void wwmm_pcm16_free(wwmm_pcm16_t buf)
{
    if (buf.data != nullptr)
        std::free(buf.data);
}

// ============================ Ed25519 身份与签名 ============================

bool wwmm_ed25519_generate_seed(uint8_t out_seed[32])
{
    try
    {
        if (out_seed == nullptr)
            return false;
        return RAND_bytes(out_seed, 32) == 1;
    }
    catch (...)
    {
        return false;
    }
}

bool wwmm_ed25519_public_key(const uint8_t seed[32], uint8_t out_pub[32])
{
    try
    {
        if (seed == nullptr || out_pub == nullptr)
            return false;
        uint8_t privateKey[64] = {};
        ScopeWipe wipePrivate(privateKey, sizeof(privateKey));
        ED25519_keypair_from_seed(out_pub, privateKey, seed);
        return true;
    }
    catch (...)
    {
        return false;
    }
}

bool wwmm_ed25519_sign(const uint8_t seed[32], const uint8_t *msg, size_t msg_len, uint8_t out_sig[64])
{
    try
    {
        if (seed == nullptr || out_sig == nullptr)
            return false;
        if (msg_len > 0 && msg == nullptr)
            return false;
        uint8_t publicKey[32] = {};
        uint8_t privateKey[64] = {};
        ScopeWipe wipePrivate(privateKey, sizeof(privateKey));
        ED25519_keypair_from_seed(publicKey, privateKey, seed);
        const uint8_t *messageData =
            msg_len == 0 ? reinterpret_cast<const uint8_t *>("") : msg;
        return ED25519_sign(out_sig, messageData, msg_len, privateKey) == 1;
    }
    catch (...)
    {
        return false;
    }
}

bool wwmm_ed25519_verify(const uint8_t pub[32], const uint8_t *msg, size_t msg_len, const uint8_t sig[64])
{
    try
    {
        if (pub == nullptr || sig == nullptr)
            return false;
        if (msg_len > 0 && msg == nullptr)
            return false;
        if (!validEd25519PublicKeyEncoding(pub))
            return false;
        const uint8_t *messageData =
            msg_len == 0 ? reinterpret_cast<const uint8_t *>("") : msg;
        return ED25519_verify(messageData, msg_len, sig, pub) == 1;
    }
    catch (...)
    {
        return false;
    }
}

// ============================ TLS 1.3 RPK 会话 ============================

int64_t wwmm_tls_create(
    const uint8_t seed[32],
    const uint8_t *expected_peer,
    size_t expected_peer_len,
    const uint8_t *binding,
    size_t binding_len,
    bool is_server)
{
    try
    {
        if (seed == nullptr)
            return 0;
        if (expected_peer_len > 0 && (expected_peer == nullptr || expected_peer_len != 32))
            return 0;
        if (binding_len > 0 && (binding == nullptr || binding_len != 32))
            return 0;

        auto session = std::make_shared<TlsSession>();
        if (expected_peer_len == 32)
            session->expectedPeer.assign(expected_peer, expected_peer + 32);
        if (binding_len == 32)
            session->binding.assign(binding, binding + 32);

        session->ctx = SSL_CTX_new(TLS_method());
        if (session->ctx == nullptr)
            return 0;

        bssl::UniquePtr<EVP_PKEY> privateKey(
            EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, nullptr, seed, 32));
        bssl::UniquePtr<SSL_CREDENTIAL> credential(
            privateKey ? SSL_CREDENTIAL_new_raw_public_key(privateKey.get()) : nullptr);
        constexpr uint8_t rawKeyType = TLSEXT_cert_type_rpk;
        constexpr uint16_t signatureAlgorithm = SSL_SIGN_ED25519;
        if (!privateKey || !credential ||
            !SSL_CTX_set_min_proto_version(session->ctx, TLS1_3_VERSION) ||
            !SSL_CTX_set_max_proto_version(session->ctx, TLS1_3_VERSION) ||
            !SSL_CTX_set1_accepted_peer_cert_types(session->ctx, &rawKeyType, 1) ||
            !SSL_CTX_set_signing_algorithm_prefs(session->ctx, &signatureAlgorithm, 1) ||
            !SSL_CTX_set_verify_algorithm_prefs(session->ctx, &signatureAlgorithm, 1) ||
            !SSL_CTX_add1_credential(session->ctx, credential.get()))
            return 0;

        SSL_CTX_set_options(session->ctx, SSL_OP_NO_TICKET);
        SSL_CTX_set_session_cache_mode(session->ctx, SSL_SESS_CACHE_OFF);
        SSL_CTX_set_custom_verify(
            session->ctx, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, verifyPeerRpk);

        session->ssl = SSL_new(session->ctx);
        if (session->ssl == nullptr)
            return 0;
        bssl::UniquePtr<BIO> input(BIO_new(BIO_s_mem()));
        bssl::UniquePtr<BIO> output(BIO_new(BIO_s_mem()));
        if (!input || !output)
            return 0;
        BIO_set_mem_eof_return(input.get(), -1);
        SSL_set_bio(session->ssl, input.release(), output.release());
        SSL_set_app_data(session->ssl, session.get());
        if (is_server)
            SSL_set_accept_state(session->ssl);
        else
            SSL_set_connect_state(session->ssl);
        return g_tlsSessions.add(session);
    }
    catch (...)
    {
        return 0;
    }
}

int32_t wwmm_tls_feed(int64_t handle, const uint8_t *wire, size_t wire_len)
{
    try
    {
        auto session = g_tlsSessions.find(handle);
        if (!session)
            return WWMM_STATUS_ERROR;
        if (wire_len > 0 && wire == nullptr)
            return WWMM_STATUS_ERROR;
        std::lock_guard<std::mutex> lock(session->mutex);
        if (session->rejected)
            return WWMM_STATUS_AUTH_REJECTED;
        if (session->fatal || session->closedByPeer)
            return WWMM_STATUS_ERROR;
        if (wire_len > 0)
        {
            if (wire_len > static_cast<size_t>(std::numeric_limits<int>::max()))
            {
                session->fatal = true;
                return WWMM_STATUS_ERROR;
            }
            if (!session->ready &&
                session->handshakeBytes + static_cast<int>(wire_len) > kTlsMaxHandshakeBytes)
            {
                session->fatal = true;
                return WWMM_STATUS_ERROR;
            }
            const int written = BIO_write(SSL_get_rbio(session->ssl), wire,
                                          static_cast<int>(wire_len));
            if (written != static_cast<int>(wire_len))
            {
                session->fatal = true;
                return WWMM_STATUS_ERROR;
            }
            if (!session->ready)
                session->handshakeBytes += static_cast<int>(wire_len);
        }
        if (!session->ready)
        {
            ERR_clear_error();
            const int ret = SSL_do_handshake(session->ssl);
            const int error = SSL_get_error(session->ssl, ret);
            drainWbio(session->ssl, session->outgoing);
            if (ret != 1)
            {
                if (error == SSL_ERROR_WANT_READ || error == SSL_ERROR_WANT_WRITE)
                    return WWMM_STATUS_CONTINUE;
                if (session->authRejected || isCertificateRejectionError())
                {
                    session->rejected = true;
                    return WWMM_STATUS_AUTH_REJECTED;
                }
                session->fatal = true;
                return WWMM_STATUS_ERROR;
            }
            session->ready = true;
        }
        const PumpStatus status = pumpTlsReads(*session);
        drainWbio(session->ssl, session->outgoing);
        if (!session->pendingWrite.empty() && !flushTlsPendingWrites(*session))
            return WWMM_STATUS_ERROR;
        if (status == PumpStatus::Rejected)
            return WWMM_STATUS_AUTH_REJECTED;
        if (status == PumpStatus::Error || status == PumpStatus::Closed)
            return WWMM_STATUS_ERROR;
        return WWMM_STATUS_READY;
    }
    catch (...)
    {
        return WWMM_STATUS_ERROR;
    }
}

wwmm_bytes_t wwmm_tls_drain_outgoing(int64_t handle)
{
    try
    {
        auto session = g_tlsSessions.find(handle);
        if (!session)
            return {nullptr, 0};
        std::vector<uint8_t> outgoing;
        {
            std::lock_guard<std::mutex> lock(session->mutex);
            outgoing.swap(session->outgoing);
        }
        wwmm_bytes_t out = copyToBytes(outgoing.data(), outgoing.size());
        wipeVector(outgoing);
        return out;
    }
    catch (...)
    {
        return {nullptr, 0};
    }
}

wwmm_bytes_t wwmm_tls_read_clear(int64_t handle)
{
    try
    {
        auto session = g_tlsSessions.find(handle);
        if (!session)
            return {nullptr, 0};
        std::vector<uint8_t> clear;
        {
            std::lock_guard<std::mutex> lock(session->mutex);
            clear.swap(session->clear);
        }
        wwmm_bytes_t out = copyToBytes(clear.data(), clear.size());
        wipeVector(clear);
        return out;
    }
    catch (...)
    {
        return {nullptr, 0};
    }
}

bool wwmm_tls_write_clear(int64_t handle, const uint8_t *clear, size_t clear_len)
{
    try
    {
        auto session = g_tlsSessions.find(handle);
        if (!session)
            return false;
        if (clear_len > 0 && clear == nullptr)
            return false;
        std::lock_guard<std::mutex> lock(session->mutex);
        if (!session->ready || session->rejected || session->fatal || session->closedByPeer)
            return false;
        if (clear_len == 0)
            return true;
        session->pendingWrite.insert(session->pendingWrite.end(), clear, clear + clear_len);
        if (!flushTlsPendingWrites(*session))
            return false;
        drainWbio(session->ssl, session->outgoing);
        return true;
    }
    catch (...)
    {
        return false;
    }
}

bool wwmm_tls_export_keying_material(
    int64_t handle,
    const char *label,
    const uint8_t *context,
    size_t context_len,
    bool has_explicit_context,
    size_t out_len,
    wwmm_bytes_t *out)
{
    try
    {
        if (out == nullptr)
            return false;
        *out = {nullptr, 0};
        auto session = g_tlsSessions.find(handle);
        if (!session || label == nullptr || label[0] == '\0')
            return false;
        if (out_len == 0 || out_len > 65535)
            return false;
        if (has_explicit_context && context_len > 0 && context == nullptr)
            return false;
        const size_t labelLen = std::strlen(label);
        std::vector<uint8_t> exported(out_len, 0);
        {
            std::lock_guard<std::mutex> lock(session->mutex);
            if (!session->ready || session->rejected || session->fatal || session->closedByPeer)
            {
                wipeVector(exported);
                return false;
            }
            // 显式传入 context 时严格使用传入值；否则沿用会话 binding，
            // 与桌面端 TrustedChannel::mediaKeys 保持一致。
            const uint8_t *actualCtx = nullptr;
            size_t actualCtxLen = 0;
            if (has_explicit_context)
            {
                actualCtx = context_len > 0 ? context : nullptr;
                actualCtxLen = context_len;
            }
            else if (!session->binding.empty())
            {
                actualCtx = session->binding.data();
                actualCtxLen = session->binding.size();
            }
            const int useContext = actualCtxLen > 0 ? 1 : 0;
            ERR_clear_error();
            if (!SSL_export_keying_material(
                    session->ssl, exported.data(), exported.size(),
                    label, labelLen,
                    actualCtx, actualCtxLen, useContext))
            {
                wipeVector(exported);
                return false;
            }
        }
        *out = copyToBytes(exported.data(), exported.size());
        wipeVector(exported);
        return out->data != nullptr;
    }
    catch (...)
    {
        return false;
    }
}

bool wwmm_tls_info(int64_t handle, char *version_buf, size_t version_cap, char *cipher_buf, size_t cipher_cap)
{
    try
    {
        if (version_buf != nullptr && version_cap > 0)
            version_buf[0] = '\0';
        if (cipher_buf != nullptr && cipher_cap > 0)
            cipher_buf[0] = '\0';
        auto session = g_tlsSessions.find(handle);
        if (!session)
            return false;
        std::string version;
        std::string cipher;
        {
            std::lock_guard<std::mutex> lock(session->mutex);
            if (!session->ready || session->ssl == nullptr)
                return false;
            if (const char *name = SSL_get_version(session->ssl))
            {
                version = name;
                if (version.rfind("TLSv", 0) == 0)
                    version.replace(0, 4, "TLS ");
            }
            if (const SSL_CIPHER *current = SSL_get_current_cipher(session->ssl))
            {
                if (const char *name = SSL_CIPHER_get_name(current))
                    cipher = name;
            }
        }
        copyStringToBuffer(version, version_buf, version_cap);
        copyStringToBuffer(cipher, cipher_buf, cipher_cap);
        return true;
    }
    catch (...)
    {
        return false;
    }
}

bool wwmm_tls_peer_key(int64_t handle, uint8_t out_peer[32])
{
    try
    {
        if (out_peer == nullptr)
            return false;
        auto session = g_tlsSessions.find(handle);
        if (!session)
            return false;
        std::lock_guard<std::mutex> lock(session->mutex);
        if (!session->ready || session->peerKey.size() != 32)
            return false;
        std::memcpy(out_peer, session->peerKey.data(), 32);
        return true;
    }
    catch (...)
    {
        return false;
    }
}

void wwmm_tls_destroy(int64_t handle)
{
    // remove 返回的 shared_ptr 在离开作用域时析构；若有在途调用会等其结束后再释放。
    g_tlsSessions.remove(handle);
}

// ============================ SPAKE2+ v1 配对会话 ============================

int64_t wwmm_spake_create(const char *code8, const uint8_t server_key[32], bool is_server)
{
    try
    {
        if (code8 == nullptr || server_key == nullptr)
            return 0;
        const size_t codeLen = std::strlen(code8);
        if (codeLen != 8)
            return 0;
        for (size_t i = 0; i < 8; ++i)
        {
            const unsigned char c = static_cast<unsigned char>(code8[i]);
            if (c < '0' || c > '9')
                return 0;
        }

        struct Secrets
        {
            uint8_t w0[32];
            uint8_t w1[32];
            uint8_t registrationRecord[65];
            ~Secrets() { OPENSSL_cleanse(this, sizeof(*this)); }
        } secret{};
        uint8_t password[8] = {};
        ScopeWipe wipePassword(password, sizeof(password));
        std::memcpy(password, code8, sizeof(password));
        if (!SSL_spake2plusv1_register(
                secret.w0, secret.w1, secret.registrationRecord,
                password, sizeof(password),
                kSpakeClientId, sizeof(kSpakeClientId) - 1,
                server_key, 32))
            return 0;

        // 与桌面端 pairingContext 一致：服务端 rate_limit=5，客户端 error_limit=1；
        // server_identity 即 server_key 原始 32 字节。
        bssl::UniquePtr<SSL_CREDENTIAL> credential(
            is_server
                ? SSL_CREDENTIAL_new_spake2plusv1_server(
                      kSpakeContext, sizeof(kSpakeContext) - 1,
                      kSpakeClientId, sizeof(kSpakeClientId) - 1,
                      server_key, 32, 5,
                      secret.w0, sizeof(secret.w0),
                      secret.registrationRecord, sizeof(secret.registrationRecord))
                : SSL_CREDENTIAL_new_spake2plusv1_client(
                      kSpakeContext, sizeof(kSpakeContext) - 1,
                      kSpakeClientId, sizeof(kSpakeClientId) - 1,
                      server_key, 32, 1,
                      secret.w0, sizeof(secret.w0),
                      secret.w1, sizeof(secret.w1)));
        if (!credential)
            return 0;

        auto session = std::make_shared<SpakeSession>();
        session->ctx = SSL_CTX_new(TLS_method());
        if (session->ctx == nullptr ||
            !SSL_CTX_set_min_proto_version(session->ctx, TLS1_3_VERSION) ||
            !SSL_CTX_set_max_proto_version(session->ctx, TLS1_3_VERSION) ||
            !SSL_CTX_add1_credential(session->ctx, credential.get()))
            return 0;
        SSL_CTX_set_session_cache_mode(session->ctx, SSL_SESS_CACHE_OFF);
        SSL_CTX_set_options(session->ctx, SSL_OP_NO_TICKET);

        session->ssl = SSL_new(session->ctx);
        if (session->ssl == nullptr)
            return 0;
        bssl::UniquePtr<BIO> input(BIO_new(BIO_s_mem()));
        bssl::UniquePtr<BIO> output(BIO_new(BIO_s_mem()));
        if (!input || !output)
            return 0;
        BIO_set_mem_eof_return(input.get(), -1);
        SSL_set_bio(session->ssl, input.release(), output.release());
        if (is_server)
            SSL_set_accept_state(session->ssl);
        else
            SSL_set_connect_state(session->ssl);
        return g_spakeSessions.add(session);
    }
    catch (...)
    {
        return 0;
    }
}

int32_t wwmm_spake_step(int64_t handle, const uint8_t *incoming, size_t incoming_len)
{
    try
    {
        auto session = g_spakeSessions.find(handle);
        if (!session)
            return WWMM_STATUS_ERROR;
        if (incoming_len > 0 && incoming == nullptr)
            return WWMM_STATUS_ERROR;
        std::lock_guard<std::mutex> lock(session->mutex);
        if (session->rejected)
            return WWMM_STATUS_AUTH_REJECTED;
        if (session->fatal || session->closedByPeer)
            return WWMM_STATUS_ERROR;
        if (incoming_len > 0)
        {
            if (incoming_len > static_cast<size_t>(std::numeric_limits<int>::max()) ||
                session->bytesIn + static_cast<int>(incoming_len) > kSpakeMaxHandshakeBytes)
            {
                session->fatal = true;
                return WWMM_STATUS_ERROR;
            }
            const int written = BIO_write(SSL_get_rbio(session->ssl), incoming,
                                          static_cast<int>(incoming_len));
            if (written != static_cast<int>(incoming_len))
            {
                session->fatal = true;
                return WWMM_STATUS_ERROR;
            }
            session->bytesIn += static_cast<int>(incoming_len);
        }
        if (!session->secured)
        {
            ERR_clear_error();
            const int ret = SSL_do_handshake(session->ssl);
            const int error = SSL_get_error(session->ssl, ret);
            drainWbio(session->ssl, session->outgoing);
            if (ret != 1)
            {
                if (error == SSL_ERROR_WANT_READ || error == SSL_ERROR_WANT_WRITE)
                    return WWMM_STATUS_CONTINUE;
                if (isSpakeAuthRejectionError())
                {
                    session->rejected = true;
                    return WWMM_STATUS_AUTH_REJECTED;
                }
                session->fatal = true;
                return WWMM_STATUS_ERROR;
            }
            std::vector<uint8_t> binding(32, 0);
            ERR_clear_error();
            // 严格对齐 src/pair_session.cpp：label 为 EXPORTER-WWMM-pairing-v2，
            // context 为 nullptr / 0，use_context=0。
            if (!SSL_export_keying_material(
                    session->ssl, binding.data(), binding.size(),
                    kSpakeExporter, sizeof(kSpakeExporter) - 1, nullptr, 0, 0))
            {
                wipeVector(binding);
                session->fatal = true;
                return WWMM_STATUS_ERROR;
            }
            session->binding = std::move(binding);
            session->secured = true;
        }
        const PumpStatus status = pumpSpakeReads(*session);
        drainWbio(session->ssl, session->outgoing);
        if (!session->pendingWrite.empty() && !flushSpakePendingWrites(*session))
            return WWMM_STATUS_ERROR;
        if (status == PumpStatus::Rejected)
            return WWMM_STATUS_AUTH_REJECTED;
        if (status == PumpStatus::Error || status == PumpStatus::Closed)
            return WWMM_STATUS_ERROR;
        return WWMM_STATUS_READY;
    }
    catch (...)
    {
        return WWMM_STATUS_ERROR;
    }
}

wwmm_bytes_t wwmm_spake_drain(int64_t handle)
{
    try
    {
        auto session = g_spakeSessions.find(handle);
        if (!session)
            return {nullptr, 0};
        std::vector<uint8_t> outgoing;
        {
            std::lock_guard<std::mutex> lock(session->mutex);
            outgoing.swap(session->outgoing);
        }
        wwmm_bytes_t out = copyToBytes(outgoing.data(), outgoing.size());
        wipeVector(outgoing);
        return out;
    }
    catch (...)
    {
        return {nullptr, 0};
    }
}

wwmm_bytes_t wwmm_spake_read_clear(int64_t handle)
{
    try
    {
        auto session = g_spakeSessions.find(handle);
        if (!session)
            return {nullptr, 0};
        std::vector<uint8_t> clear;
        {
            std::lock_guard<std::mutex> lock(session->mutex);
            clear.swap(session->clear);
        }
        wwmm_bytes_t out = copyToBytes(clear.data(), clear.size());
        wipeVector(clear);
        return out;
    }
    catch (...)
    {
        return {nullptr, 0};
    }
}

bool wwmm_spake_write_clear(int64_t handle, const uint8_t *clear, size_t clear_len)
{
    try
    {
        auto session = g_spakeSessions.find(handle);
        if (!session)
            return false;
        if (clear_len > 0 && clear == nullptr)
            return false;
        std::lock_guard<std::mutex> lock(session->mutex);
        if (!session->secured || session->rejected || session->fatal || session->closedByPeer)
            return false;
        if (clear_len == 0)
            return true;
        session->pendingWrite.insert(session->pendingWrite.end(), clear, clear + clear_len);
        if (!flushSpakePendingWrites(*session))
            return false;
        drainWbio(session->ssl, session->outgoing);
        return true;
    }
    catch (...)
    {
        return false;
    }
}

bool wwmm_spake_export_binding(int64_t handle, uint8_t out_binding[32])
{
    try
    {
        if (out_binding == nullptr)
            return false;
        auto session = g_spakeSessions.find(handle);
        if (!session)
            return false;
        std::lock_guard<std::mutex> lock(session->mutex);
        if (!session->secured || session->binding.size() != 32)
            return false;
        std::memcpy(out_binding, session->binding.data(), 32);
        return true;
    }
    catch (...)
    {
        return false;
    }
}

void wwmm_spake_destroy(int64_t handle)
{
    g_spakeSessions.remove(handle);
}

// ============================ libsrtp2 音视频加解密 ============================

int64_t wwmm_srtp_create(const uint8_t key30[30], uint32_t ssrc)
{
    try
    {
        if (key30 == nullptr || !ensureSrtpInitialized())
            return 0;
        uint8_t keyCopy[30] = {};
        ScopeWipe wipeKey(keyCopy, sizeof(keyCopy));
        std::memcpy(keyCopy, key30, sizeof(keyCopy));

        auto session = std::make_shared<SrtpSession>();
        srtp_policy_t policy{};
        srtp_crypto_policy_set_rtp_default(&policy.rtp);
        srtp_crypto_policy_set_rtcp_default(&policy.rtcp);
        policy.ssrc.type = ssrc_specific;
        policy.ssrc.value = ssrc;
        policy.key = keyCopy;
        policy.window_size = 1024;
        if (srtp_create(&session->ctx, &policy) != srtp_err_status_ok)
            return 0;
        return g_srtpSessions.add(session);
    }
    catch (...)
    {
        return 0;
    }
}

bool wwmm_srtp_protect_rtp(int64_t handle, const uint8_t *packet, size_t packet_len, wwmm_bytes_t *out)
{
    try
    {
        if (out == nullptr)
            return false;
        *out = {nullptr, 0};
        auto session = g_srtpSessions.find(handle);
        if (!session || (packet_len > 0 && packet == nullptr))
            return false;
        if (packet_len > static_cast<size_t>(std::numeric_limits<int>::max()) - SRTP_MAX_TRAILER_LEN)
            return false;
        // 预留认证标签空间。
        std::vector<uint8_t> buf(packet_len + SRTP_MAX_TRAILER_LEN, 0);
        if (packet_len > 0)
            std::memcpy(buf.data(), packet, packet_len);
        int length = static_cast<int>(packet_len);
        std::lock_guard<std::mutex> lock(session->mutex);
        if (srtp_protect(session->ctx, buf.data(), &length) != srtp_err_status_ok)
            return false;
        if (length < 0 || static_cast<size_t>(length) > buf.size())
            return false;
        *out = copyToBytes(buf.data(), static_cast<size_t>(length));
        return static_cast<size_t>(length) == 0 || out->data != nullptr;
    }
    catch (...)
    {
        return false;
    }
}

bool wwmm_srtp_unprotect_rtp(int64_t handle, const uint8_t *packet, size_t packet_len, wwmm_bytes_t *out)
{
    try
    {
        if (out == nullptr)
            return false;
        *out = {nullptr, 0};
        auto session = g_srtpSessions.find(handle);
        if (!session || packet == nullptr || packet_len == 0)
            return false;
        if (packet_len > static_cast<size_t>(std::numeric_limits<int>::max()))
            return false;
        std::vector<uint8_t> buf(packet, packet + packet_len);
        std::lock_guard<std::mutex> lock(session->mutex);
        int length = static_cast<int>(buf.size());
        if (srtp_unprotect(session->ctx, buf.data(), &length) != srtp_err_status_ok)
            return false;
        if (length < 0 || static_cast<size_t>(length) > buf.size())
            return false;
        *out = copyToBytes(buf.data(), static_cast<size_t>(length));
        return static_cast<size_t>(length) == 0 || out->data != nullptr;
    }
    catch (...)
    {
        return false;
    }
}

bool wwmm_srtp_protect_rtcp(int64_t handle, const uint8_t *packet, size_t packet_len, wwmm_bytes_t *out)
{
    try
    {
        if (out == nullptr)
            return false;
        *out = {nullptr, 0};
        auto session = g_srtpSessions.find(handle);
        if (!session || (packet_len > 0 && packet == nullptr))
            return false;
        if (packet_len >
            static_cast<size_t>(std::numeric_limits<int>::max()) - SRTP_MAX_TRAILER_LEN - 4)
            return false;
        // 预留认证标签与 RTCP 加密前缀空间，严格对齐桌面端 seal()。
        std::vector<uint8_t> buf(packet_len + SRTP_MAX_TRAILER_LEN + 4, 0);
        if (packet_len > 0)
            std::memcpy(buf.data(), packet, packet_len);
        int length = static_cast<int>(packet_len);
        std::lock_guard<std::mutex> lock(session->mutex);
        if (srtp_protect_rtcp(session->ctx, buf.data(), &length) != srtp_err_status_ok)
            return false;
        if (length < 0 || static_cast<size_t>(length) > buf.size())
            return false;
        *out = copyToBytes(buf.data(), static_cast<size_t>(length));
        return static_cast<size_t>(length) == 0 || out->data != nullptr;
    }
    catch (...)
    {
        return false;
    }
}

bool wwmm_srtp_unprotect_rtcp(int64_t handle, const uint8_t *packet, size_t packet_len, wwmm_bytes_t *out)
{
    try
    {
        if (out == nullptr)
            return false;
        *out = {nullptr, 0};
        auto session = g_srtpSessions.find(handle);
        if (!session || packet == nullptr || packet_len == 0)
            return false;
        if (packet_len > static_cast<size_t>(std::numeric_limits<int>::max()))
            return false;
        std::vector<uint8_t> buf(packet, packet + packet_len);
        std::lock_guard<std::mutex> lock(session->mutex);
        int length = static_cast<int>(buf.size());
        if (srtp_unprotect_rtcp(session->ctx, buf.data(), &length) != srtp_err_status_ok)
            return false;
        if (length < 0 || static_cast<size_t>(length) > buf.size())
            return false;
        *out = copyToBytes(buf.data(), static_cast<size_t>(length));
        return static_cast<size_t>(length) == 0 || out->data != nullptr;
    }
    catch (...)
    {
        return false;
    }
}

void wwmm_srtp_destroy(int64_t handle)
{
    g_srtpSessions.remove(handle);
}

// ============================ libopus 音频解码 ============================

int64_t wwmm_opus_decoder_create(int32_t sample_rate, int32_t channels)
{
    try
    {
        if (channels < 1 || channels > 2)
            return 0;
        const bool validRate = sample_rate == 8000 || sample_rate == 12000 ||
                               sample_rate == 16000 || sample_rate == 24000 ||
                               sample_rate == 48000;
        if (!validRate)
            return 0;
        int error = OPUS_OK;
        OpusDecoder *decoder = opus_decoder_create(sample_rate, channels, &error);
        if (decoder == nullptr || error != OPUS_OK)
        {
            if (decoder != nullptr)
                opus_decoder_destroy(decoder);
            return 0;
        }
        auto session = std::make_shared<OpusSession>();
        session->decoder = decoder;
        session->sampleRate = sample_rate;
        session->channels = channels;
        return g_opusDecoders.add(session);
    }
    catch (...)
    {
        return 0;
    }
}

bool wwmm_opus_decode(
    int64_t handle,
    const uint8_t *packet,
    size_t packet_len,
    int32_t max_frame_samples,
    wwmm_pcm16_t *out)
{
    try
    {
        if (out == nullptr)
            return false;
        *out = {nullptr, 0};
        auto session = g_opusDecoders.find(handle);
        if (!session || max_frame_samples <= 0)
            return false;
        // Opus 单包最大 120ms；限制输出帧长上限避免异常分配。
        const int maxAllowed = session->sampleRate * 120 / 1000;
        if (max_frame_samples > maxAllowed)
            return false;
        if (packet_len > 0 && packet == nullptr)
            return false;
        if (packet_len > static_cast<size_t>(std::numeric_limits<int>::max()))
            return false;
        const size_t totalSamples =
            static_cast<size_t>(max_frame_samples) * static_cast<size_t>(session->channels);
        std::vector<opus_int16> pcm(totalSamples, 0);
        const unsigned char *data = (packet == nullptr || packet_len == 0) ? nullptr : packet;
        const int dataLength = data == nullptr ? 0 : static_cast<int>(packet_len);
        std::lock_guard<std::mutex> lock(session->mutex);
        // 空包走 opus_decode(decoder, nullptr, 0, ...) 的 PLC 丢包隐藏路径。
        const int decoded = opus_decode(
            session->decoder, data, dataLength, pcm.data(), max_frame_samples, 0);
        if (decoded < 0 || decoded > max_frame_samples)
            return false;
        const size_t outputSamples =
            static_cast<size_t>(decoded) * static_cast<size_t>(session->channels);
        if (outputSamples == 0)
            return true;
        const size_t byteSize = outputSamples * sizeof(int16_t);
        auto *buf = static_cast<int16_t *>(std::malloc(byteSize));
        if (buf == nullptr)
            return false;
        std::memcpy(buf, pcm.data(), byteSize);
        out->data = buf;
        out->len = outputSamples;
        return true;
    }
    catch (...)
    {
        return false;
    }
}

void wwmm_opus_decoder_destroy(int64_t handle)
{
    g_opusDecoders.remove(handle);
}

// ============================ PBKDF2-SHA256 ============================

bool wwmm_pbkdf2_sha256(
    const uint8_t *secret,
    size_t secret_len,
    const uint8_t *salt,
    size_t salt_len,
    int32_t iterations,
    size_t key_len,
    wwmm_bytes_t *out)
{
    try
    {
        if (out == nullptr)
            return false;
        *out = {nullptr, 0};
        if ((secret_len > 0 && secret == nullptr) || (salt_len > 0 && salt == nullptr))
            return false;
        if (iterations <= 0 || key_len == 0 || key_len > (1 << 20))
            return false;
        const char *password =
            secret_len == 0 ? "" : reinterpret_cast<const char *>(secret);
        std::vector<uint8_t> derived(key_len, 0);
        const int ok = PKCS5_PBKDF2_HMAC(
            password, secret_len,
            salt_len == 0 ? nullptr : salt, salt_len,
            static_cast<uint32_t>(iterations), EVP_sha256(),
            key_len, derived.data());
        if (ok != 1)
        {
            wipeVector(derived);
            return false;
        }
        *out = copyToBytes(derived.data(), derived.size());
        wipeVector(derived);
        return out->data != nullptr;
    }
    catch (...)
    {
        return false;
    }
}

} // extern "C"
