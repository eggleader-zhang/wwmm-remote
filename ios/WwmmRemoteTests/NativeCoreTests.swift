import XCTest
@testable import WwmmRemote

/// 验证 iOS 侧直接调用 WwmmCore.xcframework 的全部密码学与媒体原语。
final class NativeCoreTests: XCTestCase {
    func testEd25519SignVerifyAndRejectTamper() {
        let seed = Ed25519.generateSeed()
        XCTAssertNotNil(seed)
        XCTAssertEqual(seed?.count, 32)
        let pub = Ed25519.publicKey(fromSeed: seed!)
        XCTAssertEqual(pub?.count, 32)
        let message = Data("wwmm-ios-ed25519-test".utf8)
        let sig = Ed25519.sign(seed: seed!, message: message)
        XCTAssertEqual(sig?.count, 64)
        XCTAssertTrue(Ed25519.verify(publicKey: pub!, message: message, signature: sig!))

        var badSig = sig!
        badSig[0] ^= 0x01
        XCTAssertFalse(Ed25519.verify(publicKey: pub!, message: message, signature: badSig))
    }

    func testTlsRpkHandshakeAndExportKeyingMaterial() {
        let cSeed = Ed25519.generateSeed()!
        let sSeed = Ed25519.generateSeed()!
        let cPub = Ed25519.publicKey(fromSeed: cSeed)!
        let sPub = Ed25519.publicKey(fromSeed: sSeed)!
        let binding = Data((1...32).map { UInt8($0) })

        let client = TlsRpkSession.create(seed: cSeed, expectedPeerKey: sPub, binding: binding, isServer: false)!
        let server = TlsRpkSession.create(seed: sSeed, expectedPeerKey: cPub, binding: binding, isServer: true)!
        defer {
            client.close()
            server.close()
        }

        var cStatus = client.feed(Data())
        var sStatus = TlsRpkSession.feedContinue
        for _ in 0..<24 {
            let cOut = client.drainOutgoing()
            if !cOut.isEmpty { sStatus = server.feed(cOut) }
            let sOut = server.drainOutgoing()
            if !sOut.isEmpty { cStatus = client.feed(sOut) }
            if cStatus == TlsRpkSession.feedReady && sStatus == TlsRpkSession.feedReady { break }
        }
        XCTAssertEqual(cStatus, TlsRpkSession.feedReady)
        XCTAssertEqual(sStatus, TlsRpkSession.feedReady)
        XCTAssertEqual(client.peerKey(), sPub)
        XCTAssertEqual(server.peerKey(), cPub)
        XCTAssertEqual(client.info().version, "TLS 1.3")

        let cKey = client.exportKeyingMaterial(label: ProtocolConstants.exporterDesktopSrtp, context: nil, length: 60)
        let sKey = server.exportKeyingMaterial(label: ProtocolConstants.exporterDesktopSrtp, context: nil, length: 60)
        XCTAssertEqual(cKey?.count, 60)
        XCTAssertEqual(cKey, sKey)
    }

    func testTlsRpkRejectsWrongPeerKeyAndBinding() throws {
        let cSeed = try XCTUnwrap(Ed25519.generateSeed())
        let sSeed = try XCTUnwrap(Ed25519.generateSeed())
        let wrongSeed = try XCTUnwrap(Ed25519.generateSeed())
        let cPub = try XCTUnwrap(Ed25519.publicKey(fromSeed: cSeed))
        let wrongPub = try XCTUnwrap(Ed25519.publicKey(fromSeed: wrongSeed))
        let binding = Data((1...32).map { UInt8($0) })

        let client = try XCTUnwrap(TlsRpkSession.create(seed: cSeed, expectedPeerKey: wrongPub, binding: binding, isServer: false))
        let server = try XCTUnwrap(TlsRpkSession.create(seed: sSeed, expectedPeerKey: cPub, binding: binding, isServer: true))
        defer { client.close(); server.close() }

        var cStatus = client.feed(Data())
        var sStatus = TlsRpkSession.feedContinue
        for _ in 0..<24 {
            let cOut = client.drainOutgoing()
            if !cOut.isEmpty { sStatus = server.feed(cOut) }
            let sOut = server.drainOutgoing()
            if !sOut.isEmpty { cStatus = client.feed(sOut) }
            if cStatus < 0 || sStatus < 0 { break }
        }
        XCTAssertLessThan(cStatus, 0)
        XCTAssertNil(TlsRpkSession.create(seed: cSeed, expectedPeerKey: Data(repeating: 1, count: 16), binding: nil, isServer: false))
    }

    func testSpake2PlusSuccessAndReject() {
        let sSeed = Ed25519.generateSeed()!
        let sPub = Ed25519.publicKey(fromSeed: sSeed)!

        func handshake(serverCode: String, clientCode: String) -> (Int32, Int32, Data?, Data?) {
            let server = SpakePairingSession.create(code8: serverCode, serverKey: sPub, isServer: true)!
            let client = SpakePairingSession.create(code8: clientCode, serverKey: sPub, isServer: false)!
            defer {
                server.close()
                client.close()
            }
            var cSt = client.step(Data())
            var sSt = SpakePairingSession.stepContinue
            for _ in 0..<24 {
                let cOut = client.drain()
                if !cOut.isEmpty { sSt = server.step(cOut) }
                let sOut = server.drain()
                if !sOut.isEmpty { cSt = client.step(sOut) }
                if (cSt == SpakePairingSession.stepReady && sSt == SpakePairingSession.stepReady) || cSt < 0 || sSt < 0 {
                    break
                }
            }
            return (cSt, sSt, client.exportBinding(), server.exportBinding())
        }

        let ok = handshake(serverCode: "12345678", clientCode: "12345678")
        XCTAssertEqual(ok.0, SpakePairingSession.stepReady)
        XCTAssertEqual(ok.1, SpakePairingSession.stepReady)
        XCTAssertNotNil(ok.2)
        XCTAssertEqual(ok.2, ok.3)

        let bad = handshake(serverCode: "12345678", clientCode: "87654321")
        XCTAssertTrue(bad.0 == SpakePairingSession.stepAuthRejected || bad.1 == SpakePairingSession.stepAuthRejected)
    }

    func testSrtpAndOpusAndPbkdf2() {
        let key = Data((0..<30).map { UInt8(0xA0 + $0) })
        let ssrc: UInt32 = 0x11223344
        let tx = SrtpSession.create(key30: key, ssrc: ssrc)!
        let rx = SrtpSession.create(key30: key, ssrc: ssrc)!
        defer { tx.close(); rx.close() }

        let rtp = Data([
            0x80, 0x60, 0x00, 0x01,
            0x00, 0x01, 0x5F, 0x90,
            0x11, 0x22, 0x33, 0x44,
            0xDE, 0xAD, 0xBE, 0xEF
        ])
        let sealed = tx.protectRtp(rtp)!
        XCTAssertGreaterThan(sealed.count, rtp.count)
        XCTAssertEqual(rx.unprotectRtp(sealed), rtp)

        let dec = OpusAudioDecoder.create()!
        defer { dec.close() }
        let plc = dec.decode(Data(), maxFrameSamples: 960)
        XCTAssertEqual(plc?.count, 960 * 2)

        // RFC 6070 测试向量
        let derived = Pbkdf2Sha256.derive(secret: Data("password".utf8), salt: Data("salt".utf8), iterations: 1, keyLength: 32)
        XCTAssertEqual(derived?.hexLower, "120fb6cffcf8b32c43e7225256c4f837a86548c92ccc35480805987cb70be17b")
    }
}
