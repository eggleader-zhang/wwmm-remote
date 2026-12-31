import Foundation
import WwmmCore

/// 将 wwmm_bytes_t 安全拷贝为 Swift Data 并立即清理释放原生缓冲。
private func takeBytes(_ buf: wwmm_bytes_t) -> Data {
    defer { wwmm_bytes_free(buf) }
    guard let ptr = buf.data, buf.len > 0 else { return Data() }
    return Data(bytes: ptr, count: buf.len)
}

/// 将 wwmm_pcm16_t 安全拷贝为 [Int16] 并立即释放原生缓冲。
private func takePcm16(_ buf: wwmm_pcm16_t) -> [Int16] {
    defer { wwmm_pcm16_free(buf) }
    guard let ptr = buf.data, buf.len > 0 else { return [] }
    return Array(UnsafeBufferPointer(start: ptr, count: buf.len))
}

/// Ed25519 身份与签名封装（底层统一复用 WwmmCore）。
enum Ed25519 {
    static func generateSeed() -> Data? {
        var seed = [UInt8](repeating: 0, count: ProtocolConstants.ed25519SeedBytes)
        let ok = wwmm_ed25519_generate_seed(&seed)
        return ok ? Data(seed) : nil
    }

    static func publicKey(fromSeed seed: Data) -> Data? {
        guard seed.count == ProtocolConstants.ed25519SeedBytes else { return nil }
        var pub = [UInt8](repeating: 0, count: ProtocolConstants.ed25519PublicKeyBytes)
        let ok = seed.withUnsafeBytes { seedBuf in
            wwmm_ed25519_public_key(seedBuf.bindMemory(to: UInt8.self).baseAddress, &pub)
        }
        return ok ? Data(pub) : nil
    }

    static func sign(seed: Data, message: Data) -> Data? {
        guard seed.count == ProtocolConstants.ed25519SeedBytes else { return nil }
        var sig = [UInt8](repeating: 0, count: ProtocolConstants.ed25519SignatureBytes)
        let ok = seed.withUnsafeBytes { seedBuf in
            message.withUnsafeBytes { msgBuf in
                wwmm_ed25519_sign(
                    seedBuf.bindMemory(to: UInt8.self).baseAddress,
                    msgBuf.bindMemory(to: UInt8.self).baseAddress,
                    message.count,
                    &sig
                )
            }
        }
        return ok ? Data(sig) : nil
    }

    static func verify(publicKey: Data, message: Data, signature: Data) -> Bool {
        guard publicKey.count == ProtocolConstants.ed25519PublicKeyBytes,
              signature.count == ProtocolConstants.ed25519SignatureBytes else { return false }
        return publicKey.withUnsafeBytes { pubBuf in
            message.withUnsafeBytes { msgBuf in
                signature.withUnsafeBytes { sigBuf in
                    wwmm_ed25519_verify(
                        pubBuf.bindMemory(to: UInt8.self).baseAddress,
                        msgBuf.bindMemory(to: UInt8.self).baseAddress,
                        message.count,
                        sigBuf.bindMemory(to: UInt8.self).baseAddress
                    )
                }
            }
        }
    }
}

/// PBKDF2-HMAC-SHA256 辅助。
enum Pbkdf2Sha256 {
    static func derive(secret: Data, salt: Data, iterations: Int32, keyLength: Int) -> Data? {
        var out = wwmm_bytes_t(data: nil, len: 0)
        let ok = secret.withUnsafeBytes { secretBuf in
            salt.withUnsafeBytes { saltBuf in
                wwmm_pbkdf2_sha256(
                    secretBuf.bindMemory(to: UInt8.self).baseAddress,
                    secret.count,
                    saltBuf.bindMemory(to: UInt8.self).baseAddress,
                    salt.count,
                    iterations,
                    keyLength,
                    &out
                )
            }
        }
        let data = takeBytes(out)
        return ok ? data : nil
    }
}

/// TLS 1.3 Raw Public Key (Ed25519 RPK) 内存 BIO 会话封装。
final class TlsRpkSession {
    static let feedContinue: Int32 = WWMM_STATUS_CONTINUE
    static let feedReady: Int32 = WWMM_STATUS_READY
    static let feedIdentityRejected: Int32 = WWMM_STATUS_AUTH_REJECTED
    static let feedError: Int32 = WWMM_STATUS_ERROR

    private let lock = NSLock()
    private var handle: Int64

    private init(handle: Int64) {
        self.handle = handle
    }

    static func create(
        seed: Data,
        expectedPeerKey: Data? = nil,
        binding: Data? = nil,
        isServer: Bool
    ) -> TlsRpkSession? {
        guard seed.count == 32 else { return nil }
        if let peer = expectedPeerKey, !peer.isEmpty, peer.count != 32 { return nil }
        if let bind = binding, !bind.isEmpty, bind.count != 32 { return nil }
        let peerData = expectedPeerKey ?? Data()
        let bindData = binding ?? Data()
        let h: Int64 = seed.withUnsafeBytes { seedBuf in
            peerData.withUnsafeBytes { peerBuf in
                bindData.withUnsafeBytes { bindBuf in
                    wwmm_tls_create(
                        seedBuf.baseAddress?.assumingMemoryBound(to: UInt8.self),
                        peerData.isEmpty ? nil : peerBuf.baseAddress?.assumingMemoryBound(to: UInt8.self),
                        peerData.count,
                        bindData.isEmpty ? nil : bindBuf.baseAddress?.assumingMemoryBound(to: UInt8.self),
                        bindData.count,
                        isServer
                    )
                }
            }
        }
        return h > 0 ? TlsRpkSession(handle: h) : nil
    }

    deinit { close() }

    func close() {
        lock.lock()
        let h = handle
        handle = 0
        lock.unlock()
        if h > 0 { wwmm_tls_destroy(h) }
    }

    func feed(_ wire: Data) -> Int32 {
        lock.lock()
        defer { lock.unlock() }
        guard handle > 0 else { return Self.feedError }
        return wire.withUnsafeBytes { buf in
            wwmm_tls_feed(handle, buf.bindMemory(to: UInt8.self).baseAddress, wire.count)
        }
    }

    func drainOutgoing() -> Data {
        lock.lock()
        defer { lock.unlock() }
        guard handle > 0 else { return Data() }
        return takeBytes(wwmm_tls_drain_outgoing(handle))
    }

    func readClear() -> Data {
        lock.lock()
        defer { lock.unlock() }
        guard handle > 0 else { return Data() }
        return takeBytes(wwmm_tls_read_clear(handle))
    }

    func writeClear(_ clear: Data) -> Bool {
        lock.lock()
        defer { lock.unlock() }
        guard handle > 0 else { return false }
        return clear.withUnsafeBytes { buf in
            wwmm_tls_write_clear(handle, buf.bindMemory(to: UInt8.self).baseAddress, clear.count)
        }
    }

    /// 导出 TLS keying material；context 为 nil 时沿用会话 binding。
    func exportKeyingMaterial(label: String, context: Data? = nil, length: Int) -> Data? {
        lock.lock()
        defer { lock.unlock() }
        guard handle > 0 else { return nil }
        var out = wwmm_bytes_t(data: nil, len: 0)
        let hasExplicit = context != nil
        let ctxData = context ?? Data()
        let ok = label.withCString { cLabel in
            ctxData.withUnsafeBytes { ctxBuf in
                wwmm_tls_export_keying_material(
                    handle,
                    cLabel,
                    hasExplicit && !ctxData.isEmpty ? ctxBuf.bindMemory(to: UInt8.self).baseAddress : nil,
                    ctxData.count,
                    hasExplicit,
                    length,
                    &out
                )
            }
        }
        let data = takeBytes(out)
        return ok ? data : nil
    }

    func info() -> (version: String, cipher: String) {
        lock.lock()
        defer { lock.unlock() }
        guard handle > 0 else { return ("", "") }
        var ver = [CChar](repeating: 0, count: 64)
        var cipher = [CChar](repeating: 0, count: 128)
        guard wwmm_tls_info(handle, &ver, ver.count, &cipher, cipher.count) else {
            return ("", "")
        }
        return (String(cString: ver), String(cString: cipher))
    }

    func peerKey() -> Data? {
        lock.lock()
        defer { lock.unlock() }
        guard handle > 0 else { return nil }
        var peer = [UInt8](repeating: 0, count: 32)
        return wwmm_tls_peer_key(handle, &peer) ? Data(peer) : nil
    }
}

/// TLS 1.3 SPAKE2+ v1 局域网配对会话封装。
final class SpakePairingSession {
    static let stepContinue: Int32 = WWMM_STATUS_CONTINUE
    static let stepReady: Int32 = WWMM_STATUS_READY
    static let stepAuthRejected: Int32 = WWMM_STATUS_AUTH_REJECTED
    static let stepError: Int32 = WWMM_STATUS_ERROR

    private let lock = NSLock()
    private var handle: Int64

    private init(handle: Int64) {
        self.handle = handle
    }

    static func create(code8: String, serverKey: Data, isServer: Bool) -> SpakePairingSession? {
        guard serverKey.count == 32 else { return nil }
        let h: Int64 = code8.withCString { cCode in
            serverKey.withUnsafeBytes { keyBuf in
                wwmm_spake_create(cCode, keyBuf.bindMemory(to: UInt8.self).baseAddress, isServer)
            }
        }
        return h > 0 ? SpakePairingSession(handle: h) : nil
    }

    deinit { close() }

    func close() {
        lock.lock()
        let h = handle
        handle = 0
        lock.unlock()
        if h > 0 { wwmm_spake_destroy(h) }
    }

    func step(_ incoming: Data) -> Int32 {
        lock.lock()
        defer { lock.unlock() }
        guard handle > 0 else { return Self.stepError }
        return incoming.withUnsafeBytes { buf in
            wwmm_spake_step(handle, buf.bindMemory(to: UInt8.self).baseAddress, incoming.count)
        }
    }

    func drain() -> Data {
        lock.lock()
        defer { lock.unlock() }
        guard handle > 0 else { return Data() }
        return takeBytes(wwmm_spake_drain(handle))
    }

    func readClear() -> Data {
        lock.lock()
        defer { lock.unlock() }
        guard handle > 0 else { return Data() }
        return takeBytes(wwmm_spake_read_clear(handle))
    }

    func writeClear(_ clear: Data) -> Bool {
        lock.lock()
        defer { lock.unlock() }
        guard handle > 0 else { return false }
        return clear.withUnsafeBytes { buf in
            wwmm_spake_write_clear(handle, buf.bindMemory(to: UInt8.self).baseAddress, clear.count)
        }
    }

    func exportBinding() -> Data? {
        lock.lock()
        defer { lock.unlock() }
        guard handle > 0 else { return nil }
        var binding = [UInt8](repeating: 0, count: 32)
        return wwmm_spake_export_binding(handle, &binding) ? Data(binding) : nil
    }
}

/// libsrtp2 会话封装（单 SSRC，AES-CM-128 + HMAC-SHA1-80）。
final class SrtpSession {
    private let lock = NSLock()
    private var handle: Int64

    private init(handle: Int64) {
        self.handle = handle
    }

    static func create(key30: Data, ssrc: UInt32) -> SrtpSession? {
        guard key30.count == ProtocolConstants.srtpKeyBytes else { return nil }
        let h = key30.withUnsafeBytes { buf in
            wwmm_srtp_create(buf.bindMemory(to: UInt8.self).baseAddress, ssrc)
        }
        return h > 0 ? SrtpSession(handle: h) : nil
    }

    deinit { close() }

    func close() {
        lock.lock()
        let h = handle
        handle = 0
        lock.unlock()
        if h > 0 { wwmm_srtp_destroy(h) }
    }

    func protectRtp(_ packet: Data) -> Data? {
        lock.lock()
        defer { lock.unlock() }
        guard handle > 0 else { return nil }
        var out = wwmm_bytes_t(data: nil, len: 0)
        let ok = packet.withUnsafeBytes { buf in
            wwmm_srtp_protect_rtp(handle, buf.bindMemory(to: UInt8.self).baseAddress, packet.count, &out)
        }
        let data = takeBytes(out)
        return ok ? data : nil
    }

    func unprotectRtp(_ packet: Data) -> Data? {
        lock.lock()
        defer { lock.unlock() }
        guard handle > 0, !packet.isEmpty else { return nil }
        var out = wwmm_bytes_t(data: nil, len: 0)
        let ok = packet.withUnsafeBytes { buf in
            wwmm_srtp_unprotect_rtp(handle, buf.bindMemory(to: UInt8.self).baseAddress, packet.count, &out)
        }
        let data = takeBytes(out)
        return ok ? data : nil
    }

    func protectRtcp(_ packet: Data) -> Data? {
        lock.lock()
        defer { lock.unlock() }
        guard handle > 0 else { return nil }
        var out = wwmm_bytes_t(data: nil, len: 0)
        let ok = packet.withUnsafeBytes { buf in
            wwmm_srtp_protect_rtcp(handle, buf.bindMemory(to: UInt8.self).baseAddress, packet.count, &out)
        }
        let data = takeBytes(out)
        return ok ? data : nil
    }

    func unprotectRtcp(_ packet: Data) -> Data? {
        lock.lock()
        defer { lock.unlock() }
        guard handle > 0, !packet.isEmpty else { return nil }
        var out = wwmm_bytes_t(data: nil, len: 0)
        let ok = packet.withUnsafeBytes { buf in
            wwmm_srtp_unprotect_rtcp(handle, buf.bindMemory(to: UInt8.self).baseAddress, packet.count, &out)
        }
        let data = takeBytes(out)
        return ok ? data : nil
    }
}

/// Opus 音频解码器封装（默认 48kHz 双声道 PCM16）。
final class OpusAudioDecoder {
    private let lock = NSLock()
    private var handle: Int64

    private init(handle: Int64) {
        self.handle = handle
    }

    static func create(
        sampleRate: Int32 = ProtocolConstants.opusSampleRate,
        channels: Int32 = ProtocolConstants.opusChannels
    ) -> OpusAudioDecoder? {
        let h = wwmm_opus_decoder_create(sampleRate, channels)
        return h > 0 ? OpusAudioDecoder(handle: h) : nil
    }

    deinit { close() }

    func close() {
        lock.lock()
        let h = handle
        handle = 0
        lock.unlock()
        if h > 0 { wwmm_opus_decoder_destroy(h) }
    }

    /// 解码单个 Opus 包；packet 为空时执行 PLC 丢包隐藏。
    func decode(_ packet: Data, maxFrameSamples: Int32 = ProtocolConstants.opusFrameSamples) -> [Int16]? {
        lock.lock()
        defer { lock.unlock() }
        guard handle > 0 else { return nil }
        var out = wwmm_pcm16_t(data: nil, len: 0)
        let ok = packet.withUnsafeBytes { buf in
            wwmm_opus_decode(
                handle,
                packet.isEmpty ? nil : buf.bindMemory(to: UInt8.self).baseAddress,
                packet.count,
                maxFrameSamples,
                &out
            )
        }
        let samples = takePcm16(out)
        return ok ? samples : nil
    }
}
