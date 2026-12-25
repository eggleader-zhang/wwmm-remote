// WWMM Remote Android NDK 原生核心：
// 1) Ed25519 身份与签名；
// 2) BoringSSL TLS 1.3 Raw Public Key 内存 BIO 会话（对齐 src/trusted_channel.cpp）；
// 3) BoringSSL TLS 1.3 SPAKE2+ v1 局域网配对内存 BIO 会话（对齐 src/pair_session.cpp）；
// 4) libsrtp2 SRTP/SRTCP 加解密（对齐 src/video_link.cpp）与 libopus 解码；
// 5) PBKDF2-SHA256 辅助。
//
// 安全与稳定性约定：
// - JNI 局部引用按需创建并及时释放，不保留跨调用引用；
// - 所有含私钥/种子/会话密钥/明文的缓冲区在离开作用域或销毁时用 OPENSSL_cleanse 清理；
// - 原生句柄存入带互斥锁的注册表，调用期间持有 shared_ptr，避免并发销毁造成 use-after-free。

#include <jni.h>
#include <android/log.h>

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
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace wwmm_android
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

/** 复制 Java byte[] 到 C++ 缓冲区；null 视为空数组。 */
static bool copyByteArray(JNIEnv *env, jbyteArray array, std::vector<uint8_t> &out)
{
    out.clear();
    if (array == nullptr)
        return true;
    const jsize length = env->GetArrayLength(array);
    if (length < 0)
        return false;
    out.resize(static_cast<size_t>(length));
    if (length > 0)
    {
        env->GetByteArrayRegion(array, 0, length, reinterpret_cast<jbyte *>(out.data()));
        if (env->ExceptionCheck())
        {
            wipeVector(out);
            return false;
        }
    }
    return true;
}

/** 创建 Java byte[]；失败时清理局部引用并返回 nullptr。 */
static jbyteArray newByteArray(JNIEnv *env, const uint8_t *data, size_t length)
{
    if (length > static_cast<size_t>(std::numeric_limits<jsize>::max()))
        return nullptr;
    jbyteArray result = env->NewByteArray(static_cast<jsize>(length));
    if (result == nullptr)
        return nullptr;
    if (length > 0)
    {
        env->SetByteArrayRegion(result, 0, static_cast<jsize>(length),
                                reinterpret_cast<const jbyte *>(data));
        if (env->ExceptionCheck())
        {
            env->DeleteLocalRef(result);
            return nullptr;
        }
    }
    return result;
}

static jbyteArray newByteArrayFromVector(JNIEnv *env, const std::vector<uint8_t> &value)
{
    return newByteArray(env, value.data(), value.size());
}

static jbyteArray emptyByteArray(JNIEnv *env)
{
    return newByteArray(env, nullptr, 0);
}

/** 复制并创建 byte[]，随后清理本地缓冲。 */
static jbyteArray newSecureByteArray(JNIEnv *env, std::vector<uint8_t> &value)
{
    jbyteArray result = newByteArray(env, value.data(), value.size());
    wipeVector(value);
    return result;
}

/** 读取 Java String 为 UTF-8 字节串（协议标签/配对码均为 ASCII）。 */
static bool jstringToUtf8(JNIEnv *env, jstring value, std::string &out)
{
    out.clear();
    if (value == nullptr)
        return false;
    const char *chars = env->GetStringUTFChars(value, nullptr);
    if (chars == nullptr)
        return false;
    out.assign(chars);
    env->ReleaseStringUTFChars(value, chars);
    return true;
}

/** 构造 [String, String] 数组，释放所有临时局部引用。 */
static jobjectArray newStringPair(JNIEnv *env, const std::string &first, const std::string &second)
{
    jclass stringClass = env->FindClass("java/lang/String");
    if (stringClass == nullptr)
        return nullptr;
    jstring a = env->NewStringUTF(first.c_str());
    jstring b = env->NewStringUTF(second.c_str());
    jobjectArray result = nullptr;
    if (a != nullptr && b != nullptr)
    {
        result = env->NewObjectArray(2, stringClass, nullptr);
        if (result != nullptr)
        {
            env->SetObjectArrayElement(result, 0, a);
            env->SetObjectArrayElement(result, 1, b);
            if (env->ExceptionCheck())
            {
                env->DeleteLocalRef(result);
                result = nullptr;
            }
        }
    }
    if (a != nullptr)
        env->DeleteLocalRef(a);
    if (b != nullptr)
        env->DeleteLocalRef(b);
    env->DeleteLocalRef(stringClass);
    return result;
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
    jlong add(std::shared_ptr<T> value)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (next_ <= 0)
            next_ = 1;
        while (table_.find(next_) != table_.end())
            ++next_;
        const jlong id = next_++;
        table_.emplace(id, std::move(value));
        return id;
    }

    std::shared_ptr<T> find(jlong id)
    {
        if (id <= 0)
            return nullptr;
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = table_.find(id);
        return it == table_.end() ? nullptr : it->second;
    }

    std::shared_ptr<T> remove(jlong id)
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
    std::unordered_map<jlong, std::shared_ptr<T>> table_;
    jlong next_ = 1;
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

// 全局原生句柄表：每个 handle 为 Long 型非零 ID。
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
 * 由后续 tlsFeed/tlsWriteClear 继续刷新，避免数据丢失。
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

// ============================ Ed25519 身份与签名 ============================

extern "C" JNIEXPORT jbyteArray JNICALL
Java_com_wwmm_remote_core_NativeCore_ed25519GenerateSeed(JNIEnv *env, jclass)
{
    try
    {
        uint8_t seed[32] = {};
        ScopeWipe wipe(seed, sizeof(seed));
        if (RAND_bytes(seed, sizeof(seed)) != 1)
            return emptyByteArray(env);
        return newByteArray(env, seed, sizeof(seed));
    }
    catch (...)
    {
        return emptyByteArray(env);
    }
}

extern "C" JNIEXPORT jbyteArray JNICALL
Java_com_wwmm_remote_core_NativeCore_ed25519PublicKey(JNIEnv *env, jclass, jbyteArray seedArray)
{
    try
    {
        std::vector<uint8_t> seed;
        if (!copyByteArray(env, seedArray, seed))
            return nullptr;
        ScopeWipe wipeSeed(seed.data(), seed.size());
        if (seed.size() != 32)
            return nullptr;
        uint8_t publicKey[32] = {};
        uint8_t privateKey[64] = {};
        ScopeWipe wipePrivate(privateKey, sizeof(privateKey));
        ED25519_keypair_from_seed(publicKey, privateKey, seed.data());
        return newByteArray(env, publicKey, sizeof(publicKey));
    }
    catch (...)
    {
        return nullptr;
    }
}

extern "C" JNIEXPORT jbyteArray JNICALL
Java_com_wwmm_remote_core_NativeCore_ed25519Sign(
    JNIEnv *env, jclass, jbyteArray seedArray, jbyteArray messageArray)
{
    try
    {
        std::vector<uint8_t> seed;
        std::vector<uint8_t> message;
        if (!copyByteArray(env, seedArray, seed))
            return nullptr;
        if (!copyByteArray(env, messageArray, message))
        {
            wipeVector(seed);
            return nullptr;
        }
        ScopeWipe wipeSeed(seed.data(), seed.size());
        ScopeWipe wipeMessage(message.data(), message.size());
        if (seed.size() != 32)
            return nullptr;
        uint8_t publicKey[32] = {};
        uint8_t privateKey[64] = {};
        ScopeWipe wipePrivate(privateKey, sizeof(privateKey));
        ED25519_keypair_from_seed(publicKey, privateKey, seed.data());
        std::vector<uint8_t> signature(64, 0);
        const uint8_t *messageData =
            message.empty() ? reinterpret_cast<const uint8_t *>("") : message.data();
        if (ED25519_sign(signature.data(), messageData, message.size(), privateKey) != 1)
        {
            wipeVector(signature);
            return nullptr;
        }
        return newSecureByteArray(env, signature);
    }
    catch (...)
    {
        return nullptr;
    }
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_wwmm_remote_core_NativeCore_ed25519Verify(
    JNIEnv *env, jclass, jbyteArray publicKeyArray, jbyteArray messageArray, jbyteArray signatureArray)
{
    try
    {
        std::vector<uint8_t> publicKey;
        std::vector<uint8_t> message;
        std::vector<uint8_t> signature;
        if (!copyByteArray(env, publicKeyArray, publicKey))
            return JNI_FALSE;
        if (!copyByteArray(env, messageArray, message))
        {
            wipeVector(message);
            return JNI_FALSE;
        }
        if (!copyByteArray(env, signatureArray, signature))
        {
            wipeVector(message);
            return JNI_FALSE;
        }
        ScopeWipe wipeMessage(message.data(), message.size());
        if (publicKey.size() != 32 || signature.size() != 64 ||
            !validEd25519PublicKeyEncoding(publicKey.data()))
            return JNI_FALSE;
        const uint8_t *messageData =
            message.empty() ? reinterpret_cast<const uint8_t *>("") : message.data();
        return ED25519_verify(messageData, message.size(), signature.data(), publicKey.data()) == 1
                   ? JNI_TRUE
                   : JNI_FALSE;
    }
    catch (...)
    {
        return JNI_FALSE;
    }
}

// ============================ TLS 1.3 RPK 会话 ============================

extern "C" JNIEXPORT jlong JNICALL
Java_com_wwmm_remote_core_NativeCore_tlsCreate(
    JNIEnv *env, jclass, jbyteArray seedArray, jbyteArray expectedPeerArray,
    jbyteArray bindingArray, jboolean isServer)
{
    try
    {
        std::vector<uint8_t> seed;
        if (!copyByteArray(env, seedArray, seed))
            return 0;
        ScopeWipe wipeSeed(seed.data(), seed.size());
        if (seed.size() != 32)
            return 0;

        std::vector<uint8_t> expectedPeer;
        if (expectedPeerArray != nullptr && env->GetArrayLength(expectedPeerArray) > 0)
        {
            if (!copyByteArray(env, expectedPeerArray, expectedPeer) || expectedPeer.size() != 32)
                return 0;
        }
        std::vector<uint8_t> binding;
        if (bindingArray != nullptr && env->GetArrayLength(bindingArray) > 0)
        {
            if (!copyByteArray(env, bindingArray, binding) || binding.size() != 32)
                return 0;
        }

        auto session = std::make_shared<TlsSession>();
        session->expectedPeer = std::move(expectedPeer);
        session->binding = std::move(binding);
        session->ctx = SSL_CTX_new(TLS_method());
        if (session->ctx == nullptr)
            return 0;

        bssl::UniquePtr<EVP_PKEY> privateKey(
            EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, nullptr, seed.data(), 32));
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
        if (isServer == JNI_TRUE)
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

extern "C" JNIEXPORT jint JNICALL
Java_com_wwmm_remote_core_NativeCore_tlsFeed(JNIEnv *env, jclass, jlong handle, jbyteArray wireArray)
{
    try
    {
        auto session = g_tlsSessions.find(handle);
        if (!session)
            return -2;
        std::vector<uint8_t> wire;
        if (!copyByteArray(env, wireArray, wire))
            return -2;
        std::lock_guard<std::mutex> lock(session->mutex);
        if (session->rejected)
            return -1;
        if (session->fatal || session->closedByPeer)
            return -2;
        if (!wire.empty())
        {
            if (wire.size() > static_cast<size_t>(std::numeric_limits<int>::max()))
            {
                session->fatal = true;
                return -2;
            }
            if (!session->ready &&
                session->handshakeBytes + static_cast<int>(wire.size()) > kTlsMaxHandshakeBytes)
            {
                session->fatal = true;
                return -2;
            }
            const int written = BIO_write(SSL_get_rbio(session->ssl), wire.data(),
                                          static_cast<int>(wire.size()));
            if (written != static_cast<int>(wire.size()))
            {
                session->fatal = true;
                return -2;
            }
            if (!session->ready)
                session->handshakeBytes += static_cast<int>(wire.size());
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
                    return 0;
                if (session->authRejected || isCertificateRejectionError())
                {
                    session->rejected = true;
                    return -1;
                }
                session->fatal = true;
                return -2;
            }
            session->ready = true;
        }
        const PumpStatus status = pumpTlsReads(*session);
        drainWbio(session->ssl, session->outgoing);
        if (!session->pendingWrite.empty() && !flushTlsPendingWrites(*session))
            return -2;
        if (status == PumpStatus::Rejected)
            return -1;
        if (status == PumpStatus::Error || status == PumpStatus::Closed)
            return -2;
        return 1;
    }
    catch (...)
    {
        return -2;
    }
}

extern "C" JNIEXPORT jbyteArray JNICALL
Java_com_wwmm_remote_core_NativeCore_tlsDrainOutgoing(JNIEnv *env, jclass, jlong handle)
{
    try
    {
        auto session = g_tlsSessions.find(handle);
        if (!session)
            return emptyByteArray(env);
        std::vector<uint8_t> outgoing;
        {
            std::lock_guard<std::mutex> lock(session->mutex);
            outgoing.swap(session->outgoing);
        }
        jbyteArray result = newByteArrayFromVector(env, outgoing);
        wipeVector(outgoing);
        return result;
    }
    catch (...)
    {
        return emptyByteArray(env);
    }
}

extern "C" JNIEXPORT jbyteArray JNICALL
Java_com_wwmm_remote_core_NativeCore_tlsReadClear(JNIEnv *env, jclass, jlong handle)
{
    try
    {
        auto session = g_tlsSessions.find(handle);
        if (!session)
            return emptyByteArray(env);
        std::vector<uint8_t> clear;
        {
            std::lock_guard<std::mutex> lock(session->mutex);
            clear.swap(session->clear);
        }
        jbyteArray result = newByteArrayFromVector(env, clear);
        wipeVector(clear);
        return result;
    }
    catch (...)
    {
        return emptyByteArray(env);
    }
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_wwmm_remote_core_NativeCore_tlsWriteClear(
    JNIEnv *env, jclass, jlong handle, jbyteArray clearArray)
{
    try
    {
        auto session = g_tlsSessions.find(handle);
        if (!session)
            return JNI_FALSE;
        std::vector<uint8_t> clear;
        if (!copyByteArray(env, clearArray, clear))
            return JNI_FALSE;
        ScopeWipe wipeClear(clear.data(), clear.size());
        std::lock_guard<std::mutex> lock(session->mutex);
        if (!session->ready || session->rejected || session->fatal || session->closedByPeer)
            return JNI_FALSE;
        if (clear.empty())
            return JNI_TRUE;
        session->pendingWrite.insert(session->pendingWrite.end(), clear.begin(), clear.end());
        if (!flushTlsPendingWrites(*session))
            return JNI_FALSE;
        drainWbio(session->ssl, session->outgoing);
        return JNI_TRUE;
    }
    catch (...)
    {
        return JNI_FALSE;
    }
}

extern "C" JNIEXPORT jbyteArray JNICALL
Java_com_wwmm_remote_core_NativeCore_tlsExportKeyingMaterial(
    JNIEnv *env, jclass, jlong handle, jstring labelString, jbyteArray contextArray, jint length)
{
    try
    {
        auto session = g_tlsSessions.find(handle);
        if (!session)
            return nullptr;
        std::string label;
        if (!jstringToUtf8(env, labelString, label) || label.empty())
            return nullptr;
        if (length <= 0 || length > 65535)
            return nullptr;
        std::vector<uint8_t> context;
        if (contextArray != nullptr)
        {
            if (!copyByteArray(env, contextArray, context))
                return nullptr;
        }
        std::vector<uint8_t> exported(static_cast<size_t>(length), 0);
        {
            std::lock_guard<std::mutex> lock(session->mutex);
            if (!session->ready || session->rejected || session->fatal || session->closedByPeer)
            {
                wipeVector(exported);
                return nullptr;
            }
            // 显式传入 context 时严格使用传入值；context 为 null 时沿用会话 binding，
            // 与桌面端 TrustedChannel::mediaKeys 的 binding 上下文用法保持一致。
            const std::vector<uint8_t> &actualContext =
                contextArray == nullptr ? session->binding : context;
            const int useContext = actualContext.empty() ? 0 : 1;
            ERR_clear_error();
            if (!SSL_export_keying_material(
                    session->ssl, exported.data(), exported.size(),
                    label.data(), label.size(),
                    actualContext.empty() ? nullptr : actualContext.data(),
                    actualContext.size(), useContext))
            {
                wipeVector(exported);
                return nullptr;
            }
        }
        return newSecureByteArray(env, exported);
    }
    catch (...)
    {
        return nullptr;
    }
}

extern "C" JNIEXPORT jobjectArray JNICALL
Java_com_wwmm_remote_core_NativeCore_tlsInfo(JNIEnv *env, jclass, jlong handle)
{
    try
    {
        std::string version;
        std::string cipher;
        auto session = g_tlsSessions.find(handle);
        if (session)
        {
            std::lock_guard<std::mutex> lock(session->mutex);
            if (session->ready && session->ssl != nullptr)
            {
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
        }
        return newStringPair(env, version, cipher);
    }
    catch (...)
    {
        return newStringPair(env, "", "");
    }
}

extern "C" JNIEXPORT jbyteArray JNICALL
Java_com_wwmm_remote_core_NativeCore_tlsPeerKey(JNIEnv *env, jclass, jlong handle)
{
    try
    {
        auto session = g_tlsSessions.find(handle);
        if (!session)
            return nullptr;
        std::vector<uint8_t> peer;
        {
            std::lock_guard<std::mutex> lock(session->mutex);
            if (!session->ready || session->peerKey.size() != 32)
                return nullptr;
            peer = session->peerKey;
        }
        jbyteArray result = newByteArrayFromVector(env, peer);
        wipeVector(peer);
        return result;
    }
    catch (...)
    {
        return nullptr;
    }
}

extern "C" JNIEXPORT void JNICALL
Java_com_wwmm_remote_core_NativeCore_tlsDestroy(JNIEnv *, jclass, jlong handle)
{
    // remove 返回的 shared_ptr 在离开作用域时析构；若有在途调用会等其结束后再释放。
    g_tlsSessions.remove(handle);
}

// ============================ SPAKE2+ v1 配对会话 ============================

extern "C" JNIEXPORT jlong JNICALL
Java_com_wwmm_remote_core_NativeCore_spakeCreate(
    JNIEnv *env, jclass, jstring codeString, jbyteArray serverKeyArray, jboolean isServer)
{
    try
    {
        std::string code;
        if (!jstringToUtf8(env, codeString, code) || code.size() != 8)
            return 0;
        for (unsigned char c : code)
        {
            if (c < '0' || c > '9')
                return 0;
        }
        std::vector<uint8_t> serverKey;
        if (!copyByteArray(env, serverKeyArray, serverKey) || serverKey.size() != 32)
            return 0;

        struct Secrets
        {
            uint8_t w0[32];
            uint8_t w1[32];
            uint8_t registrationRecord[65];
            ~Secrets() { OPENSSL_cleanse(this, sizeof(*this)); }
        } secret{};
        std::vector<uint8_t> password(code.begin(), code.end());
        ScopeWipe wipePassword(password.data(), password.size());
        if (password.size() != 8 ||
            !SSL_spake2plusv1_register(
                secret.w0, secret.w1, secret.registrationRecord,
                password.data(), password.size(),
                kSpakeClientId, sizeof(kSpakeClientId) - 1,
                serverKey.data(), serverKey.size()))
            return 0;

        const bool server = isServer == JNI_TRUE;
        // 与桌面端 pairingContext 一致：服务端 rate_limit=5，客户端 error_limit=1；
        // server_identity 即 serverKey 原始 32 字节。
        bssl::UniquePtr<SSL_CREDENTIAL> credential(
            server
                ? SSL_CREDENTIAL_new_spake2plusv1_server(
                      kSpakeContext, sizeof(kSpakeContext) - 1,
                      kSpakeClientId, sizeof(kSpakeClientId) - 1,
                      serverKey.data(), serverKey.size(), 5,
                      secret.w0, sizeof(secret.w0),
                      secret.registrationRecord, sizeof(secret.registrationRecord))
                : SSL_CREDENTIAL_new_spake2plusv1_client(
                      kSpakeContext, sizeof(kSpakeContext) - 1,
                      kSpakeClientId, sizeof(kSpakeClientId) - 1,
                      serverKey.data(), serverKey.size(), 1,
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
        if (server)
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

extern "C" JNIEXPORT jint JNICALL
Java_com_wwmm_remote_core_NativeCore_spakeStep(
    JNIEnv *env, jclass, jlong handle, jbyteArray incomingArray)
{
    try
    {
        auto session = g_spakeSessions.find(handle);
        if (!session)
            return -2;
        std::vector<uint8_t> incoming;
        if (!copyByteArray(env, incomingArray, incoming))
            return -2;
        std::lock_guard<std::mutex> lock(session->mutex);
        if (session->rejected)
            return -1;
        if (session->fatal || session->closedByPeer)
            return -2;
        if (!incoming.empty())
        {
            if (incoming.size() > static_cast<size_t>(std::numeric_limits<int>::max()) ||
                session->bytesIn + static_cast<int>(incoming.size()) > kSpakeMaxHandshakeBytes)
            {
                session->fatal = true;
                return -2;
            }
            const int written = BIO_write(SSL_get_rbio(session->ssl), incoming.data(),
                                          static_cast<int>(incoming.size()));
            if (written != static_cast<int>(incoming.size()))
            {
                session->fatal = true;
                return -2;
            }
            session->bytesIn += static_cast<int>(incoming.size());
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
                    return 0;
                if (isSpakeAuthRejectionError())
                {
                    session->rejected = true;
                    return -1;
                }
                session->fatal = true;
                return -2;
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
                return -2;
            }
            session->binding = std::move(binding);
            session->secured = true;
        }
        const PumpStatus status = pumpSpakeReads(*session);
        drainWbio(session->ssl, session->outgoing);
        if (!session->pendingWrite.empty() && !flushSpakePendingWrites(*session))
            return -2;
        if (status == PumpStatus::Rejected)
            return -1;
        if (status == PumpStatus::Error || status == PumpStatus::Closed)
            return -2;
        return 1;
    }
    catch (...)
    {
        return -2;
    }
}

extern "C" JNIEXPORT jbyteArray JNICALL
Java_com_wwmm_remote_core_NativeCore_spakeDrain(JNIEnv *env, jclass, jlong handle)
{
    try
    {
        auto session = g_spakeSessions.find(handle);
        if (!session)
            return emptyByteArray(env);
        std::vector<uint8_t> outgoing;
        {
            std::lock_guard<std::mutex> lock(session->mutex);
            outgoing.swap(session->outgoing);
        }
        jbyteArray result = newByteArrayFromVector(env, outgoing);
        wipeVector(outgoing);
        return result;
    }
    catch (...)
    {
        return emptyByteArray(env);
    }
}

extern "C" JNIEXPORT jbyteArray JNICALL
Java_com_wwmm_remote_core_NativeCore_spakeReadClear(JNIEnv *env, jclass, jlong handle)
{
    try
    {
        auto session = g_spakeSessions.find(handle);
        if (!session)
            return emptyByteArray(env);
        std::vector<uint8_t> clear;
        {
            std::lock_guard<std::mutex> lock(session->mutex);
            clear.swap(session->clear);
        }
        jbyteArray result = newByteArrayFromVector(env, clear);
        wipeVector(clear);
        return result;
    }
    catch (...)
    {
        return emptyByteArray(env);
    }
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_wwmm_remote_core_NativeCore_spakeWriteClear(
    JNIEnv *env, jclass, jlong handle, jbyteArray clearArray)
{
    try
    {
        auto session = g_spakeSessions.find(handle);
        if (!session)
            return JNI_FALSE;
        std::vector<uint8_t> clear;
        if (!copyByteArray(env, clearArray, clear))
            return JNI_FALSE;
        ScopeWipe wipeClear(clear.data(), clear.size());
        std::lock_guard<std::mutex> lock(session->mutex);
        if (!session->secured || session->rejected || session->fatal || session->closedByPeer)
            return JNI_FALSE;
        if (clear.empty())
            return JNI_TRUE;
        session->pendingWrite.insert(session->pendingWrite.end(), clear.begin(), clear.end());
        if (!flushSpakePendingWrites(*session))
            return JNI_FALSE;
        drainWbio(session->ssl, session->outgoing);
        return JNI_TRUE;
    }
    catch (...)
    {
        return JNI_FALSE;
    }
}

extern "C" JNIEXPORT jbyteArray JNICALL
Java_com_wwmm_remote_core_NativeCore_spakeExportBinding(JNIEnv *env, jclass, jlong handle)
{
    try
    {
        auto session = g_spakeSessions.find(handle);
        if (!session)
            return nullptr;
        std::vector<uint8_t> binding;
        {
            std::lock_guard<std::mutex> lock(session->mutex);
            if (!session->secured || session->binding.size() != 32)
                return nullptr;
            binding = session->binding;
        }
        return newSecureByteArray(env, binding);
    }
    catch (...)
    {
        return nullptr;
    }
}

extern "C" JNIEXPORT void JNICALL
Java_com_wwmm_remote_core_NativeCore_spakeDestroy(JNIEnv *, jclass, jlong handle)
{
    g_spakeSessions.remove(handle);
}

// ============================ libsrtp2 音视频加解密 ============================

extern "C" JNIEXPORT jlong JNICALL
Java_com_wwmm_remote_core_NativeCore_srtpCreate(
    JNIEnv *env, jclass, jbyteArray keyArray, jint ssrc)
{
    try
    {
        std::vector<uint8_t> key;
        if (!copyByteArray(env, keyArray, key))
            return 0;
        ScopeWipe wipeKey(key.data(), key.size());
        if (key.size() != 30 || !ensureSrtpInitialized())
            return 0;

        auto session = std::make_shared<SrtpSession>();
        srtp_policy_t policy{};
        srtp_crypto_policy_set_rtp_default(&policy.rtp);
        srtp_crypto_policy_set_rtcp_default(&policy.rtcp);
        policy.ssrc.type = ssrc_specific;
        policy.ssrc.value = static_cast<uint32_t>(ssrc);
        policy.key = key.data();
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

extern "C" JNIEXPORT jbyteArray JNICALL
Java_com_wwmm_remote_core_NativeCore_srtpUnprotectRtp(
    JNIEnv *env, jclass, jlong handle, jbyteArray packetArray)
{
    try
    {
        auto session = g_srtpSessions.find(handle);
        if (!session)
            return nullptr;
        std::vector<uint8_t> packet;
        if (!copyByteArray(env, packetArray, packet) || packet.empty())
            return nullptr;
        if (packet.size() > static_cast<size_t>(std::numeric_limits<int>::max()))
            return nullptr;
        std::lock_guard<std::mutex> lock(session->mutex);
        int length = static_cast<int>(packet.size());
        if (srtp_unprotect(session->ctx, packet.data(), &length) != srtp_err_status_ok)
            return nullptr;
        if (length < 0 || static_cast<size_t>(length) > packet.size())
            return nullptr;
        return newByteArray(env, packet.data(), static_cast<size_t>(length));
    }
    catch (...)
    {
        return nullptr;
    }
}

extern "C" JNIEXPORT jbyteArray JNICALL
Java_com_wwmm_remote_core_NativeCore_srtpProtectRtcp(
    JNIEnv *env, jclass, jlong handle, jbyteArray packetArray)
{
    try
    {
        auto session = g_srtpSessions.find(handle);
        if (!session)
            return nullptr;
        std::vector<uint8_t> packet;
        if (!copyByteArray(env, packetArray, packet))
            return nullptr;
        const size_t originalSize = packet.size();
        if (originalSize >
            static_cast<size_t>(std::numeric_limits<int>::max()) - SRTP_MAX_TRAILER_LEN - 4)
            return nullptr;
        // 预留认证标签与 RTCP 加密前缀空间，严格对齐桌面端 seal()。
        packet.resize(originalSize + SRTP_MAX_TRAILER_LEN + 4);
        int length = static_cast<int>(originalSize);
        std::lock_guard<std::mutex> lock(session->mutex);
        if (srtp_protect_rtcp(session->ctx, packet.data(), &length) != srtp_err_status_ok)
            return nullptr;
        if (length < 0 || static_cast<size_t>(length) > packet.size())
            return nullptr;
        return newByteArray(env, packet.data(), static_cast<size_t>(length));
    }
    catch (...)
    {
        return nullptr;
    }
}

extern "C" JNIEXPORT jbyteArray JNICALL
Java_com_wwmm_remote_core_NativeCore_srtpUnprotectRtcp(
    JNIEnv *env, jclass, jlong handle, jbyteArray packetArray)
{
    try
    {
        auto session = g_srtpSessions.find(handle);
        if (!session)
            return nullptr;
        std::vector<uint8_t> packet;
        if (!copyByteArray(env, packetArray, packet) || packet.empty())
            return nullptr;
        if (packet.size() > static_cast<size_t>(std::numeric_limits<int>::max()))
            return nullptr;
        std::lock_guard<std::mutex> lock(session->mutex);
        int length = static_cast<int>(packet.size());
        if (srtp_unprotect_rtcp(session->ctx, packet.data(), &length) != srtp_err_status_ok)
            return nullptr;
        if (length < 0 || static_cast<size_t>(length) > packet.size())
            return nullptr;
        return newByteArray(env, packet.data(), static_cast<size_t>(length));
    }
    catch (...)
    {
        return nullptr;
    }
}

extern "C" JNIEXPORT void JNICALL
Java_com_wwmm_remote_core_NativeCore_srtpDestroy(JNIEnv *, jclass, jlong handle)
{
    g_srtpSessions.remove(handle);
}

// ============================ libopus 48kHz 解码 ============================

extern "C" JNIEXPORT jlong JNICALL
Java_com_wwmm_remote_core_NativeCore_opusDecoderCreate(
    JNIEnv *, jclass, jint sampleRate, jint channels)
{
    try
    {
        if (channels < 1 || channels > 2)
            return 0;
        const bool validRate = sampleRate == 8000 || sampleRate == 12000 ||
                               sampleRate == 16000 || sampleRate == 24000 ||
                               sampleRate == 48000;
        if (!validRate)
            return 0;
        int error = OPUS_OK;
        OpusDecoder *decoder = opus_decoder_create(sampleRate, channels, &error);
        if (decoder == nullptr || error != OPUS_OK)
        {
            if (decoder != nullptr)
                opus_decoder_destroy(decoder);
            return 0;
        }
        auto session = std::make_shared<OpusSession>();
        session->decoder = decoder;
        session->sampleRate = sampleRate;
        session->channels = channels;
        return g_opusDecoders.add(session);
    }
    catch (...)
    {
        return 0;
    }
}

extern "C" JNIEXPORT jshortArray JNICALL
Java_com_wwmm_remote_core_NativeCore_opusDecode(
    JNIEnv *env, jclass, jlong handle, jbyteArray packetArray, jint maxFrameSamples)
{
    try
    {
        auto session = g_opusDecoders.find(handle);
        if (!session)
            return nullptr;
        if (maxFrameSamples <= 0)
            return nullptr;
        // Opus 单包最大 120ms；限制输出帧长上限避免异常分配。
        const int maxAllowed = session->sampleRate * 120 / 1000;
        if (maxFrameSamples > maxAllowed)
            return nullptr;
        std::vector<uint8_t> packet;
        if (!copyByteArray(env, packetArray, packet))
            return nullptr;
        if (packet.size() > static_cast<size_t>(std::numeric_limits<int>::max()))
            return nullptr;
        const size_t totalSamples =
            static_cast<size_t>(maxFrameSamples) * static_cast<size_t>(session->channels);
        std::vector<opus_int16> pcm(totalSamples, 0);
        const unsigned char *data = packet.empty() ? nullptr : packet.data();
        const int dataLength = packet.empty() ? 0 : static_cast<int>(packet.size());
        std::lock_guard<std::mutex> lock(session->mutex);
        // 空包走 opus_decode(decoder, nullptr, 0, ...) 的 PLC 丢包隐藏路径。
        const int decoded = opus_decode(
            session->decoder, data, dataLength, pcm.data(), maxFrameSamples, 0);
        if (decoded < 0 || decoded > maxFrameSamples)
            return nullptr;
        const size_t outputSamples =
            static_cast<size_t>(decoded) * static_cast<size_t>(session->channels);
        if (outputSamples > static_cast<size_t>(std::numeric_limits<jsize>::max()))
            return nullptr;
        jshortArray result = env->NewShortArray(static_cast<jsize>(outputSamples));
        if (result == nullptr)
            return nullptr;
        if (outputSamples > 0)
        {
            env->SetShortArrayRegion(result, 0, static_cast<jsize>(outputSamples), pcm.data());
            if (env->ExceptionCheck())
            {
                env->DeleteLocalRef(result);
                return nullptr;
            }
        }
        return result;
    }
    catch (...)
    {
        return nullptr;
    }
}

extern "C" JNIEXPORT void JNICALL
Java_com_wwmm_remote_core_NativeCore_opusDecoderDestroy(JNIEnv *, jclass, jlong handle)
{
    g_opusDecoders.remove(handle);
}

// ============================ PBKDF2-SHA256 ============================

extern "C" JNIEXPORT jbyteArray JNICALL
Java_com_wwmm_remote_core_NativeCore_pbkdf2Sha256(
    JNIEnv *env, jclass, jbyteArray secretArray, jbyteArray saltArray,
    jint iterations, jint keyLen)
{
    try
    {
        if (secretArray == nullptr || saltArray == nullptr)
            return nullptr;
        if (iterations <= 0 || keyLen <= 0 || keyLen > (1 << 20))
            return nullptr;
        std::vector<uint8_t> secret;
        std::vector<uint8_t> salt;
        if (!copyByteArray(env, secretArray, secret))
            return nullptr;
        if (!copyByteArray(env, saltArray, salt))
        {
            wipeVector(secret);
            return nullptr;
        }
        ScopeWipe wipeSecret(secret.data(), secret.size());
        const char *password =
            secret.empty() ? "" : reinterpret_cast<const char *>(secret.data());
        std::vector<uint8_t> derived(static_cast<size_t>(keyLen), 0);
        const int ok = PKCS5_PBKDF2_HMAC(
            password, secret.size(),
            salt.empty() ? nullptr : salt.data(), salt.size(),
            static_cast<uint32_t>(iterations), EVP_sha256(),
            static_cast<size_t>(keyLen), derived.data());
        if (ok != 1)
        {
            wipeVector(derived);
            return nullptr;
        }
        return newSecureByteArray(env, derived);
    }
    catch (...)
    {
        return nullptr;
    }
}

} // namespace wwmm_android
