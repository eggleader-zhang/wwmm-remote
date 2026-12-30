// mobile_core 宿主机单元测试：覆盖 Ed25519、TLS 1.3 RPK、SPAKE2+ v1、
// SRTP/SRTCP、Opus 解码/PLC 与 PBKDF2-SHA256 RFC 6070 测试向量。

#include "wwmm_mobile_core.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace
{

int g_failures = 0;

void check(bool cond, const char *expr, int line)
{
    if (!cond)
    {
        std::fprintf(stderr, "失败 [L%d]: %s\n", line, expr);
        ++g_failures;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

struct BytesGuard
{
    wwmm_bytes_t buf{nullptr, 0};
    ~BytesGuard() { wwmm_bytes_free(buf); }
};

struct PcmGuard
{
    wwmm_pcm16_t buf{nullptr, 0};
    ~PcmGuard() { wwmm_pcm16_free(buf); }
};

bool eqBytes(const wwmm_bytes_t &a, const wwmm_bytes_t &b)
{
    if (a.len != b.len)
        return false;
    return a.len == 0 || std::memcmp(a.data, b.data, a.len) == 0;
}

void testEd25519()
{
    uint8_t seed[32]{};
    uint8_t pub[32]{};
    uint8_t sig[64]{};
    CHECK(wwmm_ed25519_generate_seed(seed));
    CHECK(wwmm_ed25519_public_key(seed, pub));
    const char *msg = "wwmm-mobile-core-ed25519-test";
    const size_t msgLen = std::strlen(msg);
    CHECK(wwmm_ed25519_sign(seed, reinterpret_cast<const uint8_t *>(msg), msgLen, sig));
    CHECK(wwmm_ed25519_verify(pub, reinterpret_cast<const uint8_t *>(msg), msgLen, sig));

    // 篡改签名必须拒绝。
    sig[0] ^= 0x01;
    CHECK(!wwmm_ed25519_verify(pub, reinterpret_cast<const uint8_t *>(msg), msgLen, sig));
    sig[0] ^= 0x01;

    // 篡改消息必须拒绝。
    const char *tampered = "wwmm-mobile-core-ed25519-tesT";
    CHECK(!wwmm_ed25519_verify(pub, reinterpret_cast<const uint8_t *>(tampered), msgLen, sig));

    // 全零/小阶点公钥编码必须拒绝。
    uint8_t lowOrder[32]{};
    lowOrder[0] = 0x01;
    CHECK(!wwmm_ed25519_verify(lowOrder, reinterpret_cast<const uint8_t *>(msg), msgLen, sig));
}

bool driveTlsHandshake(int64_t client, int64_t server, int32_t *outClientStatus, int32_t *outServerStatus)
{
    int32_t cStatus = wwmm_tls_feed(client, nullptr, 0);
    int32_t sStatus = WWMM_STATUS_CONTINUE;
    for (int round = 0; round < 32; ++round)
    {
        BytesGuard cOut{wwmm_tls_drain_outgoing(client)};
        if (cOut.buf.len > 0)
            sStatus = wwmm_tls_feed(server, cOut.buf.data, cOut.buf.len);
        BytesGuard sOut{wwmm_tls_drain_outgoing(server)};
        if (sOut.buf.len > 0)
            cStatus = wwmm_tls_feed(client, sOut.buf.data, sOut.buf.len);
        if (cStatus == WWMM_STATUS_READY && sStatus == WWMM_STATUS_READY)
            break;
        if (cStatus < 0 || sStatus < 0)
            break;
    }
    *outClientStatus = cStatus;
    *outServerStatus = sStatus;
    return cStatus == WWMM_STATUS_READY && sStatus == WWMM_STATUS_READY;
}

void testTlsRpk()
{
    uint8_t cSeed[32]{}, sSeed[32]{};
    uint8_t cPub[32]{}, sPub[32]{};
    uint8_t binding[32]{};
    CHECK(wwmm_ed25519_generate_seed(cSeed));
    CHECK(wwmm_ed25519_generate_seed(sSeed));
    CHECK(wwmm_ed25519_public_key(cSeed, cPub));
    CHECK(wwmm_ed25519_public_key(sSeed, sPub));
    for (size_t i = 0; i < sizeof(binding); ++i)
        binding[i] = static_cast<uint8_t>(i + 1);

    // 正常握手（双方互pin公钥 + binding）。
    int64_t client = wwmm_tls_create(cSeed, sPub, 32, binding, 32, false);
    int64_t server = wwmm_tls_create(sSeed, cPub, 32, binding, 32, true);
    CHECK(client > 0 && server > 0);

    int32_t cStatus = 0, sStatus = 0;
    CHECK(driveTlsHandshake(client, server, &cStatus, &sStatus));

    char version[64]{}, cipher[128]{};
    CHECK(wwmm_tls_info(client, version, sizeof(version), cipher, sizeof(cipher)));
    CHECK(std::string(version) == "TLS 1.3");
    CHECK(cipher[0] != '\0');

    uint8_t peerPub[32]{};
    CHECK(wwmm_tls_peer_key(client, peerPub));
    CHECK(std::memcmp(peerPub, sPub, 32) == 0);
    CHECK(wwmm_tls_peer_key(server, peerPub));
    CHECK(std::memcmp(peerPub, cPub, 32) == 0);

    // 应用层双向明文收发。
    const std::string ping = "hello-from-client";
    const std::string pong = "hello-from-server";
    CHECK(wwmm_tls_write_clear(client, reinterpret_cast<const uint8_t *>(ping.data()), ping.size()));
    BytesGuard cWire{wwmm_tls_drain_outgoing(client)};
    CHECK(cWire.buf.len > 0);
    CHECK(wwmm_tls_feed(server, cWire.buf.data, cWire.buf.len) == WWMM_STATUS_READY);
    BytesGuard sClear{wwmm_tls_read_clear(server)};
    CHECK(std::string(reinterpret_cast<const char *>(sClear.buf.data), sClear.buf.len) == ping);

    CHECK(wwmm_tls_write_clear(server, reinterpret_cast<const uint8_t *>(pong.data()), pong.size()));
    BytesGuard sWire{wwmm_tls_drain_outgoing(server)};
    CHECK(sWire.buf.len > 0);
    CHECK(wwmm_tls_feed(client, sWire.buf.data, sWire.buf.len) == WWMM_STATUS_READY);
    BytesGuard cClear{wwmm_tls_read_clear(client)};
    CHECK(std::string(reinterpret_cast<const char *>(cClear.buf.data), cClear.buf.len) == pong);

    // 默认沿用 binding 导出的 keying material 必须两端一致，且与显式空 context 不同。
    BytesGuard cKey, sKey, cKeyExplicit, sKeyExplicit, cKeyNoCtx;
    CHECK(wwmm_tls_export_keying_material(client, "EXPORTER-WWMM-media", nullptr, 0, false, 60, &cKey.buf));
    CHECK(wwmm_tls_export_keying_material(server, "EXPORTER-WWMM-media", nullptr, 0, false, 60, &sKey.buf));
    CHECK(eqBytes(cKey.buf, sKey.buf));

    CHECK(wwmm_tls_export_keying_material(client, "EXPORTER-WWMM-media", binding, 32, true, 60, &cKeyExplicit.buf));
    CHECK(wwmm_tls_export_keying_material(server, "EXPORTER-WWMM-media", binding, 32, true, 60, &sKeyExplicit.buf));
    CHECK(eqBytes(cKey.buf, cKeyExplicit.buf));
    CHECK(eqBytes(cKeyExplicit.buf, sKeyExplicit.buf));

    CHECK(wwmm_tls_export_keying_material(client, "EXPORTER-WWMM-media", nullptr, 0, true, 60, &cKeyNoCtx.buf));
    CHECK(!eqBytes(cKey.buf, cKeyNoCtx.buf));

    wwmm_tls_destroy(client);
    wwmm_tls_destroy(server);

    // 期望公钥不匹配时必须返回 WWMM_STATUS_AUTH_REJECTED。
    uint8_t wrongSeed[32]{}, wrongPub[32]{};
    CHECK(wwmm_ed25519_generate_seed(wrongSeed));
    CHECK(wwmm_ed25519_public_key(wrongSeed, wrongPub));
    int64_t badClient = wwmm_tls_create(cSeed, wrongPub, 32, nullptr, 0, false);
    int64_t badServer = wwmm_tls_create(sSeed, cPub, 32, nullptr, 0, true);
    CHECK(!driveTlsHandshake(badClient, badServer, &cStatus, &sStatus));
    CHECK(cStatus == WWMM_STATUS_AUTH_REJECTED || sStatus == WWMM_STATUS_AUTH_REJECTED);
    wwmm_tls_destroy(badClient);
    wwmm_tls_destroy(badServer);
}

bool driveSpakeHandshake(int64_t client, int64_t server, int32_t *outClientStatus, int32_t *outServerStatus)
{
    int32_t cStatus = wwmm_spake_step(client, nullptr, 0);
    int32_t sStatus = WWMM_STATUS_CONTINUE;
    for (int round = 0; round < 32; ++round)
    {
        BytesGuard cOut{wwmm_spake_drain(client)};
        if (cOut.buf.len > 0)
            sStatus = wwmm_spake_step(server, cOut.buf.data, cOut.buf.len);
        BytesGuard sOut{wwmm_spake_drain(server)};
        if (sOut.buf.len > 0)
            cStatus = wwmm_spake_step(client, sOut.buf.data, sOut.buf.len);
        if (cStatus == WWMM_STATUS_READY && sStatus == WWMM_STATUS_READY)
            break;
        if (cStatus < 0 || sStatus < 0)
            break;
    }
    *outClientStatus = cStatus;
    *outServerStatus = sStatus;
    return cStatus == WWMM_STATUS_READY && sStatus == WWMM_STATUS_READY;
}

void testSpake2Plus()
{
    uint8_t sSeed[32]{}, sPub[32]{};
    CHECK(wwmm_ed25519_generate_seed(sSeed));
    CHECK(wwmm_ed25519_public_key(sSeed, sPub));

    // 正确配对码握手并校验绑定值与密文通信。
    int64_t server = wwmm_spake_create("12345678", sPub, true);
    int64_t client = wwmm_spake_create("12345678", sPub, false);
    CHECK(server > 0 && client > 0);
    int32_t cStatus = 0, sStatus = 0;
    CHECK(driveSpakeHandshake(client, server, &cStatus, &sStatus));

    uint8_t cBinding[32]{}, sBinding[32]{};
    CHECK(wwmm_spake_export_binding(client, cBinding));
    CHECK(wwmm_spake_export_binding(server, sBinding));
    CHECK(std::memcmp(cBinding, sBinding, 32) == 0);

    const std::string msg = "pair-payload-ok";
    CHECK(wwmm_spake_write_clear(client, reinterpret_cast<const uint8_t *>(msg.data()), msg.size()));
    BytesGuard cWire{wwmm_spake_drain(client)};
    CHECK(wwmm_spake_step(server, cWire.buf.data, cWire.buf.len) == WWMM_STATUS_READY);
    BytesGuard sClear{wwmm_spake_read_clear(server)};
    CHECK(std::string(reinterpret_cast<const char *>(sClear.buf.data), sClear.buf.len) == msg);

    wwmm_spake_destroy(client);
    wwmm_spake_destroy(server);

    // 错误配对码必须拒绝。
    int64_t badServer = wwmm_spake_create("12345678", sPub, true);
    int64_t badClient = wwmm_spake_create("87654321", sPub, false);
    CHECK(!driveSpakeHandshake(badClient, badServer, &cStatus, &sStatus));
    CHECK(cStatus == WWMM_STATUS_AUTH_REJECTED || sStatus == WWMM_STATUS_AUTH_REJECTED);
    wwmm_spake_destroy(badClient);
    wwmm_spake_destroy(badServer);

    // 非法配对码格式必须创建失败。
    CHECK(wwmm_spake_create("1234", sPub, true) == 0);
    CHECK(wwmm_spake_create("1234abcd", sPub, true) == 0);
}

void testSrtp()
{
    uint8_t key[30]{};
    for (size_t i = 0; i < sizeof(key); ++i)
        key[i] = static_cast<uint8_t>(0xA0 + i);
    constexpr uint32_t ssrc = 0x11223344u;
    int64_t tx = wwmm_srtp_create(key, ssrc);
    int64_t rx = wwmm_srtp_create(key, ssrc);
    CHECK(tx > 0 && rx > 0);

    // 构造最小合法 RTP 包（V=2, PT=96, seq=1, ts=90000, SSRC=0x11223344 + payload）。
    std::vector<uint8_t> rtp = {
        0x80, 0x60, 0x00, 0x01,
        0x00, 0x01, 0x5f, 0x90,
        0x11, 0x22, 0x33, 0x44,
        0xde, 0xad, 0xbe, 0xef, 0x01, 0x02, 0x03, 0x04
    };
    BytesGuard protectedRtp, unprotectedRtp, badRtp;
    CHECK(wwmm_srtp_protect_rtp(tx, rtp.data(), rtp.size(), &protectedRtp.buf));
    CHECK(protectedRtp.buf.len > rtp.size());
    CHECK(wwmm_srtp_unprotect_rtp(rx, protectedRtp.buf.data, protectedRtp.buf.len, &unprotectedRtp.buf));
    CHECK(unprotectedRtp.buf.len == rtp.size());
    CHECK(std::memcmp(unprotectedRtp.buf.data, rtp.data(), rtp.size()) == 0);

    // 篡改密文必须解密失败。
    protectedRtp.buf.data[protectedRtp.buf.len - 1] ^= 0xff;
    CHECK(!wwmm_srtp_unprotect_rtp(rx, protectedRtp.buf.data, protectedRtp.buf.len, &badRtp.buf));

    // 构造最小 RTCP RR 包（V=2, PT=201, len=1 -> 8 字节, SSRC=0x11223344）。
    std::vector<uint8_t> rtcp = {
        0x80, 0xc9, 0x00, 0x01,
        0x11, 0x22, 0x33, 0x44
    };
    BytesGuard protectedRtcp, unprotectedRtcp;
    CHECK(wwmm_srtp_protect_rtcp(tx, rtcp.data(), rtcp.size(), &protectedRtcp.buf));
    CHECK(protectedRtcp.buf.len > rtcp.size());
    CHECK(wwmm_srtp_unprotect_rtcp(rx, protectedRtcp.buf.data, protectedRtcp.buf.len, &unprotectedRtcp.buf));
    CHECK(unprotectedRtcp.buf.len == rtcp.size());
    CHECK(std::memcmp(unprotectedRtcp.buf.data, rtcp.data(), rtcp.size()) == 0);

    wwmm_srtp_destroy(tx);
    wwmm_srtp_destroy(rx);
}

void testOpus()
{
    CHECK(wwmm_opus_decoder_create(44100, 2) == 0);
    CHECK(wwmm_opus_decoder_create(48000, 3) == 0);

    int64_t dec = wwmm_opus_decoder_create(48000, 2);
    CHECK(dec > 0);
    // 空包 PLC 丢包隐藏：48kHz 20ms = 960 samples/ch，双声道共 1920 个 int16_t 采样。
    PcmGuard pcm;
    CHECK(wwmm_opus_decode(dec, nullptr, 0, 960, &pcm.buf));
    CHECK(pcm.buf.len == 960 * 2);
    // 超出 120ms 上限必须拒绝。
    PcmGuard invalidPcm;
    CHECK(!wwmm_opus_decode(dec, nullptr, 0, 48000, &invalidPcm.buf));
    wwmm_opus_decoder_destroy(dec);
}

void testPbkdf2()
{
    // RFC 6070（PBKDF2-HMAC-SHA256 经典测试向量：password="password", salt="salt", c=1, dkLen=32）。
    const std::string password = "password";
    const std::string salt = "salt";
    const std::array<uint8_t, 32> expected = {
        0x12, 0x0f, 0xb6, 0xcf, 0xfc, 0xf8, 0xb3, 0x2c,
        0x43, 0xe7, 0x22, 0x52, 0x56, 0xc4, 0xf8, 0x37,
        0xa8, 0x65, 0x48, 0xc9, 0x2c, 0xcc, 0x35, 0x48,
        0x08, 0x05, 0x98, 0x7c, 0xb7, 0x0b, 0xe1, 0x7b
    };
    BytesGuard out;
    CHECK(wwmm_pbkdf2_sha256(
        reinterpret_cast<const uint8_t *>(password.data()), password.size(),
        reinterpret_cast<const uint8_t *>(salt.data()), salt.size(),
        1, expected.size(), &out.buf));
    CHECK(out.buf.len == expected.size());
    CHECK(std::memcmp(out.buf.data, expected.data(), expected.size()) == 0);
}

} // namespace

int main()
{
    testEd25519();
    testTlsRpk();
    testSpake2Plus();
    testSrtp();
    testOpus();
    testPbkdf2();
    if (g_failures > 0)
    {
        std::fprintf(stderr, "mobile_core 测试失败：%d 项未通过\n", g_failures);
        return 1;
    }
    std::printf("mobile_core 全部 6 组单元测试通过\n");
    return 0;
}
