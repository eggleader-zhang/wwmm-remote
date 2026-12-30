// WWMM Remote Android NDK JNI 薄包装层：
// 所有密码学、TLS 1.3 RPK、SPAKE2+ v1、SRTP/SRTCP、Opus 解码与 PBKDF2-SHA256
// 均委托给跨端共享核心 mobile_core（wwmm_mobile_core.h），本文件仅负责 JNI 类型转换、
// 局部引用管理、异常边界与敏感内存清零。

#include "wwmm_mobile_core.h"

#include <jni.h>
#include <openssl/crypto.h>

#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace wwmm_android
{
namespace
{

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

/** 离开作用域时清零并释放 wwmm_bytes_t。 */
struct BytesGuard
{
    wwmm_bytes_t buf{nullptr, 0};
    explicit BytesGuard(wwmm_bytes_t value = {nullptr, 0}) : buf(value) {}
    ~BytesGuard() { wwmm_bytes_free(buf); }
    BytesGuard(const BytesGuard &) = delete;
    BytesGuard &operator=(const BytesGuard &) = delete;
};

/** 离开作用域时释放 wwmm_pcm16_t。 */
struct PcmGuard
{
    wwmm_pcm16_t buf{nullptr, 0};
    explicit PcmGuard(wwmm_pcm16_t value = {nullptr, 0}) : buf(value) {}
    ~PcmGuard() { wwmm_pcm16_free(buf); }
    PcmGuard(const PcmGuard &) = delete;
    PcmGuard &operator=(const PcmGuard &) = delete;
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
    if (length > 0 && data != nullptr)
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

static jbyteArray emptyByteArray(JNIEnv *env)
{
    return newByteArray(env, nullptr, 0);
}

/** 读取 Java String 为 UTF-8 字节串。 */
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

/** 构造 [String, String] 数组并释放所有临时局部引用。 */
static jobjectArray newStringPair(JNIEnv *env, const char *first, const char *second)
{
    jclass stringClass = env->FindClass("java/lang/String");
    if (stringClass == nullptr)
        return nullptr;
    jstring a = env->NewStringUTF(first == nullptr ? "" : first);
    jstring b = env->NewStringUTF(second == nullptr ? "" : second);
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

/** 把 wwmm_bytes_t 转为 Java byte[] 并立即清理释放原生缓冲。 */
static jbyteArray moveBytesToJni(JNIEnv *env, wwmm_bytes_t buf, bool emptyOnNull)
{
    BytesGuard guard{buf};
    if (guard.buf.data == nullptr || guard.buf.len == 0)
        return emptyOnNull ? emptyByteArray(env) : nullptr;
    return newByteArray(env, guard.buf.data, guard.buf.len);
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
        if (!wwmm_ed25519_generate_seed(seed))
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
        if (!wwmm_ed25519_public_key(seed.data(), publicKey))
            return nullptr;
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
        uint8_t signature[64] = {};
        ScopeWipe wipeSig(signature, sizeof(signature));
        const uint8_t *msgData = message.empty() ? nullptr : message.data();
        if (!wwmm_ed25519_sign(seed.data(), msgData, message.size(), signature))
            return nullptr;
        return newByteArray(env, signature, sizeof(signature));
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
            return JNI_FALSE;
        if (!copyByteArray(env, signatureArray, signature))
        {
            wipeVector(message);
            return JNI_FALSE;
        }
        ScopeWipe wipeMessage(message.data(), message.size());
        if (publicKey.size() != 32 || signature.size() != 64)
            return JNI_FALSE;
        const uint8_t *msgData = message.empty() ? nullptr : message.data();
        return wwmm_ed25519_verify(publicKey.data(), msgData, message.size(), signature.data())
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

        return static_cast<jlong>(wwmm_tls_create(
            seed.data(),
            expectedPeer.empty() ? nullptr : expectedPeer.data(),
            expectedPeer.size(),
            binding.empty() ? nullptr : binding.data(),
            binding.size(),
            isServer == JNI_TRUE));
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
        std::vector<uint8_t> wire;
        if (!copyByteArray(env, wireArray, wire))
            return WWMM_STATUS_ERROR;
        const uint8_t *data = wire.empty() ? nullptr : wire.data();
        return static_cast<jint>(wwmm_tls_feed(static_cast<int64_t>(handle), data, wire.size()));
    }
    catch (...)
    {
        return WWMM_STATUS_ERROR;
    }
}

extern "C" JNIEXPORT jbyteArray JNICALL
Java_com_wwmm_remote_core_NativeCore_tlsDrainOutgoing(JNIEnv *env, jclass, jlong handle)
{
    try
    {
        return moveBytesToJni(env, wwmm_tls_drain_outgoing(static_cast<int64_t>(handle)), true);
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
        return moveBytesToJni(env, wwmm_tls_read_clear(static_cast<int64_t>(handle)), true);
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
        std::vector<uint8_t> clear;
        if (!copyByteArray(env, clearArray, clear))
            return JNI_FALSE;
        ScopeWipe wipeClear(clear.data(), clear.size());
        const uint8_t *data = clear.empty() ? nullptr : clear.data();
        return wwmm_tls_write_clear(static_cast<int64_t>(handle), data, clear.size())
                   ? JNI_TRUE
                   : JNI_FALSE;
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
        std::string label;
        if (!jstringToUtf8(env, labelString, label) || label.empty() || length <= 0)
            return nullptr;
        std::vector<uint8_t> context;
        const bool hasExplicitContext = contextArray != nullptr;
        if (hasExplicitContext && !copyByteArray(env, contextArray, context))
            return nullptr;
        wwmm_bytes_t exported{nullptr, 0};
        const uint8_t *ctxData = context.empty() ? nullptr : context.data();
        if (!wwmm_tls_export_keying_material(
                static_cast<int64_t>(handle),
                label.c_str(),
                ctxData,
                context.size(),
                hasExplicitContext,
                static_cast<size_t>(length),
                &exported))
            return nullptr;
        return moveBytesToJni(env, exported, false);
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
        char version[64] = {};
        char cipher[128] = {};
        if (!wwmm_tls_info(static_cast<int64_t>(handle), version, sizeof(version), cipher, sizeof(cipher)))
            return newStringPair(env, "", "");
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
        uint8_t peer[32] = {};
        ScopeWipe wipePeer(peer, sizeof(peer));
        if (!wwmm_tls_peer_key(static_cast<int64_t>(handle), peer))
            return nullptr;
        return newByteArray(env, peer, sizeof(peer));
    }
    catch (...)
    {
        return nullptr;
    }
}

extern "C" JNIEXPORT void JNICALL
Java_com_wwmm_remote_core_NativeCore_tlsDestroy(JNIEnv *, jclass, jlong handle)
{
    wwmm_tls_destroy(static_cast<int64_t>(handle));
}

// ============================ SPAKE2+ v1 配对会话 ============================

extern "C" JNIEXPORT jlong JNICALL
Java_com_wwmm_remote_core_NativeCore_spakeCreate(
    JNIEnv *env, jclass, jstring codeString, jbyteArray serverKeyArray, jboolean isServer)
{
    try
    {
        std::string code;
        if (!jstringToUtf8(env, codeString, code))
            return 0;
        std::vector<uint8_t> serverKey;
        if (!copyByteArray(env, serverKeyArray, serverKey) || serverKey.size() != 32)
            return 0;
        return static_cast<jlong>(
            wwmm_spake_create(code.c_str(), serverKey.data(), isServer == JNI_TRUE));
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
        std::vector<uint8_t> incoming;
        if (!copyByteArray(env, incomingArray, incoming))
            return WWMM_STATUS_ERROR;
        const uint8_t *data = incoming.empty() ? nullptr : incoming.data();
        return static_cast<jint>(
            wwmm_spake_step(static_cast<int64_t>(handle), data, incoming.size()));
    }
    catch (...)
    {
        return WWMM_STATUS_ERROR;
    }
}

extern "C" JNIEXPORT jbyteArray JNICALL
Java_com_wwmm_remote_core_NativeCore_spakeDrain(JNIEnv *env, jclass, jlong handle)
{
    try
    {
        return moveBytesToJni(env, wwmm_spake_drain(static_cast<int64_t>(handle)), true);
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
        return moveBytesToJni(env, wwmm_spake_read_clear(static_cast<int64_t>(handle)), true);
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
        std::vector<uint8_t> clear;
        if (!copyByteArray(env, clearArray, clear))
            return JNI_FALSE;
        ScopeWipe wipeClear(clear.data(), clear.size());
        const uint8_t *data = clear.empty() ? nullptr : clear.data();
        return wwmm_spake_write_clear(static_cast<int64_t>(handle), data, clear.size())
                   ? JNI_TRUE
                   : JNI_FALSE;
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
        uint8_t binding[32] = {};
        ScopeWipe wipeBinding(binding, sizeof(binding));
        if (!wwmm_spake_export_binding(static_cast<int64_t>(handle), binding))
            return nullptr;
        return newByteArray(env, binding, sizeof(binding));
    }
    catch (...)
    {
        return nullptr;
    }
}

extern "C" JNIEXPORT void JNICALL
Java_com_wwmm_remote_core_NativeCore_spakeDestroy(JNIEnv *, jclass, jlong handle)
{
    wwmm_spake_destroy(static_cast<int64_t>(handle));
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
        if (key.size() != 30)
            return 0;
        return static_cast<jlong>(wwmm_srtp_create(key.data(), static_cast<uint32_t>(ssrc)));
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
        std::vector<uint8_t> packet;
        if (!copyByteArray(env, packetArray, packet) || packet.empty())
            return nullptr;
        wwmm_bytes_t out{nullptr, 0};
        if (!wwmm_srtp_unprotect_rtp(static_cast<int64_t>(handle), packet.data(), packet.size(), &out))
            return nullptr;
        return moveBytesToJni(env, out, true);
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
        std::vector<uint8_t> packet;
        if (!copyByteArray(env, packetArray, packet))
            return nullptr;
        wwmm_bytes_t out{nullptr, 0};
        const uint8_t *data = packet.empty() ? nullptr : packet.data();
        if (!wwmm_srtp_protect_rtcp(static_cast<int64_t>(handle), data, packet.size(), &out))
            return nullptr;
        return moveBytesToJni(env, out, true);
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
        std::vector<uint8_t> packet;
        if (!copyByteArray(env, packetArray, packet) || packet.empty())
            return nullptr;
        wwmm_bytes_t out{nullptr, 0};
        if (!wwmm_srtp_unprotect_rtcp(static_cast<int64_t>(handle), packet.data(), packet.size(), &out))
            return nullptr;
        return moveBytesToJni(env, out, true);
    }
    catch (...)
    {
        return nullptr;
    }
}

extern "C" JNIEXPORT void JNICALL
Java_com_wwmm_remote_core_NativeCore_srtpDestroy(JNIEnv *, jclass, jlong handle)
{
    wwmm_srtp_destroy(static_cast<int64_t>(handle));
}

// ============================ libopus 48kHz 解码 ============================

extern "C" JNIEXPORT jlong JNICALL
Java_com_wwmm_remote_core_NativeCore_opusDecoderCreate(
    JNIEnv *, jclass, jint sampleRate, jint channels)
{
    return static_cast<jlong>(wwmm_opus_decoder_create(
        static_cast<int32_t>(sampleRate), static_cast<int32_t>(channels)));
}

extern "C" JNIEXPORT jshortArray JNICALL
Java_com_wwmm_remote_core_NativeCore_opusDecode(
    JNIEnv *env, jclass, jlong handle, jbyteArray packetArray, jint maxFrameSamples)
{
    try
    {
        if (maxFrameSamples <= 0)
            return nullptr;
        std::vector<uint8_t> packet;
        if (!copyByteArray(env, packetArray, packet))
            return nullptr;
        PcmGuard guard;
        const uint8_t *data = packet.empty() ? nullptr : packet.data();
        if (!wwmm_opus_decode(
                static_cast<int64_t>(handle),
                data,
                packet.size(),
                static_cast<int32_t>(maxFrameSamples),
                &guard.buf))
            return nullptr;
        if (guard.buf.len > static_cast<size_t>(std::numeric_limits<jsize>::max()))
            return nullptr;
        jshortArray result = env->NewShortArray(static_cast<jsize>(guard.buf.len));
        if (result == nullptr)
            return nullptr;
        if (guard.buf.len > 0 && guard.buf.data != nullptr)
        {
            env->SetShortArrayRegion(result, 0, static_cast<jsize>(guard.buf.len), guard.buf.data);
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
    wwmm_opus_decoder_destroy(static_cast<int64_t>(handle));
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
        if (iterations <= 0 || keyLen <= 0)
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
        wwmm_bytes_t derived{nullptr, 0};
        const uint8_t *secretData = secret.empty() ? nullptr : secret.data();
        const uint8_t *saltData = salt.empty() ? nullptr : salt.data();
        if (!wwmm_pbkdf2_sha256(
                secretData, secret.size(),
                saltData, salt.size(),
                static_cast<int32_t>(iterations),
                static_cast<size_t>(keyLen),
                &derived))
            return nullptr;
        return moveBytesToJni(env, derived, false);
    }
    catch (...)
    {
        return nullptr;
    }
}

} // namespace wwmm_android
