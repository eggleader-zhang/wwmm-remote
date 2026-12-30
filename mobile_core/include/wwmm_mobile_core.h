// WWMM Remote 跨端移动原生核心 C ABI 头文件（Android JNI 与 iOS Swift 共用）。
// 仅依赖标准 C11 头文件，可直接通过 module.modulemap 暴露给 Swift。

#ifndef WWMM_MOBILE_CORE_H
#define WWMM_MOBILE_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// TLS 1.3 RPK 与 SPAKE2+ v1 状态机返回值约定。
#define WWMM_STATUS_CONTINUE 0
#define WWMM_STATUS_READY 1
#define WWMM_STATUS_AUTH_REJECTED (-1)
#define WWMM_STATUS_ERROR (-2)

// 由 C 核心分配的字节缓冲区，使用完毕后须调用 wwmm_bytes_free 清理并释放。
typedef struct {
    uint8_t *data;
    size_t len;
} wwmm_bytes_t;

// 由 C 核心分配的 PCM16 采样缓冲区，使用完毕后须调用 wwmm_pcm16_free 释放。
typedef struct {
    int16_t *data;
    size_t len;
} wwmm_pcm16_t;

// 清理敏感字节并释放缓冲区内存。
void wwmm_bytes_free(wwmm_bytes_t buf);
// 释放 PCM16 采样缓冲区内存。
void wwmm_pcm16_free(wwmm_pcm16_t buf);

// ============================ Ed25519 身份与签名 ============================

// 生成 32 字节 Ed25519 随机种子。
bool wwmm_ed25519_generate_seed(uint8_t out_seed[32]);
// 从 32 字节种子派生 32 字节 Ed25519 公钥。
bool wwmm_ed25519_public_key(const uint8_t seed[32], uint8_t out_pub[32]);
// 使用 32 字节种子对消息生成 64 字节 Ed25519 签名。
bool wwmm_ed25519_sign(const uint8_t seed[32], const uint8_t *msg, size_t msg_len, uint8_t out_sig[64]);
// 校验 32 字节公钥编码与 64 字节 Ed25519 签名。
bool wwmm_ed25519_verify(const uint8_t pub[32], const uint8_t *msg, size_t msg_len, const uint8_t sig[64]);

// ============================ TLS 1.3 Raw Public Key 会话 ============================

// 创建 TLS 1.3 RPK 内存 BIO 会话；成功返回 >0 句柄，失败返回 0。
// expected_peer 与 binding 为空时传 NULL/0；非空时长度必须为 32。
int64_t wwmm_tls_create(
    const uint8_t seed[32],
    const uint8_t *expected_peer,
    size_t expected_peer_len,
    const uint8_t *binding,
    size_t binding_len,
    bool is_server);

// 喂入对端 TLS 密文并驱动握手/解密，返回 WWMM_STATUS_*。
int32_t wwmm_tls_feed(int64_t handle, const uint8_t *wire, size_t wire_len);
// 取出并清空待发送给对端的 TLS 密文。
wwmm_bytes_t wwmm_tls_drain_outgoing(int64_t handle);
// 取出并清空已解密的应用层明文。
wwmm_bytes_t wwmm_tls_read_clear(int64_t handle);
// 写入应用层明文；握手未就绪或会话已终止时返回 false。
bool wwmm_tls_write_clear(int64_t handle, const uint8_t *clear, size_t clear_len);
// 导出 TLS keying material；has_explicit_context 为 false 时沿用会话 binding。
bool wwmm_tls_export_keying_material(
    int64_t handle,
    const char *label,
    const uint8_t *context,
    size_t context_len,
    bool has_explicit_context,
    size_t out_len,
    wwmm_bytes_t *out);
// 读取已协商的 TLS 版本与密码套件名称。
bool wwmm_tls_info(int64_t handle, char *version_buf, size_t version_cap, char *cipher_buf, size_t cipher_cap);
// 握手就绪后读取对端 32 字节 Ed25519 公钥。
bool wwmm_tls_peer_key(int64_t handle, uint8_t out_peer[32]);
// 销毁 TLS 会话句柄（线程安全，若有在途调用将等待其结束后释放）。
void wwmm_tls_destroy(int64_t handle);

// ============================ SPAKE2+ v1 局域网配对会话 ============================

// 创建 SPAKE2+ v1 配对会话；code8 必须为 8 位 ASCII 数字字符串。
int64_t wwmm_spake_create(const char *code8, const uint8_t server_key[32], bool is_server);
// 喂入对端握手/应用密文并推进状态机，返回 WWMM_STATUS_*。
int32_t wwmm_spake_step(int64_t handle, const uint8_t *incoming, size_t incoming_len);
// 取出并清空待发送的 TLS 密文。
wwmm_bytes_t wwmm_spake_drain(int64_t handle);
// 取出并清空已解密的应用层明文。
wwmm_bytes_t wwmm_spake_read_clear(int64_t handle);
// 在已建立的 SPAKE2+ 通道内写入应用层明文。
bool wwmm_spake_write_clear(int64_t handle, const uint8_t *clear, size_t clear_len);
// 握手成功后导出 32 字节配对绑定值。
bool wwmm_spake_export_binding(int64_t handle, uint8_t out_binding[32]);
// 销毁 SPAKE2+ 会话句柄。
void wwmm_spake_destroy(int64_t handle);

// ============================ libsrtp2 音视频加解密 ============================

// 创建指定 SSRC 的 SRTP/SRTCP 会话（AES-CM-128 + HMAC-SHA1-80，window_size=1024）。
int64_t wwmm_srtp_create(const uint8_t key30[30], uint32_t ssrc);
// 保护出站 RTP 包（内部预留 SRTP_MAX_TRAILER_LEN 空间）。
bool wwmm_srtp_protect_rtp(int64_t handle, const uint8_t *packet, size_t packet_len, wwmm_bytes_t *out);
// 解密入站 SRTP RTP 包。
bool wwmm_srtp_unprotect_rtp(int64_t handle, const uint8_t *packet, size_t packet_len, wwmm_bytes_t *out);
// 保护出站 RTCP 包（内部预留 SRTP_MAX_TRAILER_LEN + 4 空间）。
bool wwmm_srtp_protect_rtcp(int64_t handle, const uint8_t *packet, size_t packet_len, wwmm_bytes_t *out);
// 解密入站 SRTCP 包。
bool wwmm_srtp_unprotect_rtcp(int64_t handle, const uint8_t *packet, size_t packet_len, wwmm_bytes_t *out);
// 销毁 SRTP 会话句柄。
void wwmm_srtp_destroy(int64_t handle);

// ============================ libopus 音频解码 ============================

// 创建 Opus 解码器（支持 8/12/16/24/48 kHz，1 或 2 声道）。
int64_t wwmm_opus_decoder_create(int32_t sample_rate, int32_t channels);
// 解码单个 Opus 包；packet 为 NULL 或 packet_len 为 0 时执行 PLC 丢包隐藏。
bool wwmm_opus_decode(
    int64_t handle,
    const uint8_t *packet,
    size_t packet_len,
    int32_t max_frame_samples,
    wwmm_pcm16_t *out);
// 销毁 Opus 解码器句柄。
void wwmm_opus_decoder_destroy(int64_t handle);

// ============================ PBKDF2-SHA256 ============================

// 计算 PBKDF2-HMAC-SHA256 派生密钥，输出长度上限为 1 MiB。
bool wwmm_pbkdf2_sha256(
    const uint8_t *secret,
    size_t secret_len,
    const uint8_t *salt,
    size_t salt_len,
    int32_t iterations,
    size_t key_len,
    wwmm_bytes_t *out);

#ifdef __cplusplus
} // extern "C"
#endif

#endif // WWMM_MOBILE_CORE_H
