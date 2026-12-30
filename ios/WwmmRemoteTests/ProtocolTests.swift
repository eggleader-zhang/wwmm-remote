import XCTest
@testable import WwmmRemote

/// 验证跨端协议字节一致性、iOS 平台号 4、TXT 解析、RTP 重组与脱敏规则。
final class ProtocolTests: XCTestCase {
    func testDesktopOsIosConstants() {
        XCTAssertEqual(DesktopOs.macOS, 1)
        XCTAssertEqual(DesktopOs.windows, 2)
        XCTAssertEqual(DesktopOs.android, 3)
        XCTAssertEqual(DesktopOs.ios, 4)
        XCTAssertEqual(iosAgentPlatform, 4)
        XCTAssertTrue(DesktopOs.isControllerOnly(DesktopOs.android))
        XCTAssertTrue(DesktopOs.isControllerOnly(DesktopOs.ios))
        XCTAssertFalse(DesktopOs.isControllerOnly(DesktopOs.macOS))
        XCTAssertFalse(DesktopOs.isControllerOnly(DesktopOs.windows))
        XCTAssertEqual(DesktopOs.name(DesktopOs.ios), "iOS")
    }

    func testLanDiscoveryParseTxtRecord() {
        let pk = String(repeating: "ab", count: 32)
        let encodedName = Data("我的Mac".utf8).base64UrlNoPadding
        let attrs: [String: String] = [
            "v": "2",
            "pk": pk,
            "name": encodedName,
            "os": "macOS",
            "addr": "192.168.1.25",
            "desk": "3",
            "input": "1",
            "office": "1",
            "media": "13",
            "adapt": "1",
            "cursor": "1",
            "rtt": "1",
            "fps": "1",
            "hevc": "1",
            "cshape": "1",
            "capslock": "1",
            "qinit": "1",
            "stopr": "1"
        ]
        let dev = LanDiscovery.parseTxtRecord(attrs, port: 47989)
        XCTAssertNotNil(dev)
        XCTAssertEqual(dev?.name, "我的Mac")
        XCTAssertEqual(dev?.os, "macOS")
        XCTAssertEqual(dev?.desktop, .control)
        XCTAssertEqual(dev?.desktopVersion, 23)
        XCTAssertTrue(dev?.hevc == true)

        // 自身公钥应被排除
        XCTAssertNil(LanDiscovery.parseTxtRecord(attrs, port: 47989, excludePublicKeyHex: pk))
        // iOS/Android 非桌面端不应通过 TXT 解析
        var badOs = attrs
        badOs["os"] = "iOS"
        XCTAssertNil(LanDiscovery.parseTxtRecord(badOs, port: 47989))
    }

    func testViewerRequestUsesIosPlatform4() {
        let opts = RemoteProtocol.ViewerRequestOptions(
            interactive: true,
            internet: false,
            localUdpPort: 50000
        )
        let frame = RemoteProtocol.buildViewerRequest(opts)
        XCTAssertEqual(frame.first, UInt8(ascii: "c"))
        XCTAssertEqual(frame.readU16BE(1), 50000)
        // 平台号位于局域网 UDP 端口后的第 4 字节（索引 3）
        XCTAssertEqual(frame[3], UInt8(DesktopOs.ios))
        XCTAssertEqual(frame[4], 23)
    }

    func testInputEncoderFrames() {
        let move = InputEncoder.packMove(fence: 7, sequence: 9, x: 1024, y: 2048)
        XCTAssertEqual(move.count, 14)
        XCTAssertEqual(move[0], UInt8(ascii: "I"))
        XCTAssertEqual(move[1], InputEncoder.kindMove)
        XCTAssertEqual(move.readU32BE(2), 7)
        XCTAssertEqual(move.readU32BE(6), 9)
        XCTAssertEqual(move.readU16BE(10), 1024)
        XCTAssertEqual(move.readU16BE(12), 2048)

        let chunks = InputEncoder.packText(String(repeating: "中", count: 90))
        XCTAssertGreaterThan(chunks.count, 1)
        for chunk in chunks {
            XCTAssertLessThanOrEqual(chunk.count, 2 + InputEncoder.textChunkMaxBytes)
        }
    }

    func testRtpVideoAssemblerSingleNalKeyframe() {
        var packet = Data([
            0x90, 0xE0, 0x00, 0x01, // V=2, X=1, M=1, PT=96 (H264), seq=1
            0x00, 0x01, 0x5F, 0x90, // ts=90000
            0x57, 0x56, 0x4D, 0x33, // SSRC="WVM3"
            0xBE, 0xDE, 0x00, 0x01, // RFC 8285 1-byte ext
            0x10, 0xE0, 0x00, 0x00  // S=1, E=1, I=1
        ])
        packet.append(Data([0x65, 0x88, 0x84, 0x01])) // H.264 IDR NAL
        let assembler = RtpVideoAssembler()
        let frames = assembler.push(packet)
        XCTAssertEqual(frames.count, 1)
        XCTAssertTrue(frames[0].keyframe)
        XCTAssertEqual(frames[0].annexB, Data([0x00, 0x00, 0x00, 0x01, 0x65, 0x88, 0x84, 0x01]))
    }

    func testSessionMetricsSanitization() {
        let dirty = SessionMetrics(
            routeKind: .internetRelay,
            routeLabel: "wss://relay.example.com:8443",
            tlsVersion: "192.168.1.1",
            cipherSuite: "TLS_AES_256_GCM_SHA384",
            remoteDisplays: [RemoteDisplay(id: 1, name: "10.0.0.1:47989", width: 1920, height: 1080, primary: true)]
        )
        XCTAssertTrue(dirty.hasEndpointLeak())
        let clean = dirty.sanitized()
        XCTAssertFalse(clean.hasEndpointLeak())
        XCTAssertEqual(clean.routeLabel, ConnectionRouteKind.internetRelay.label)
        XCTAssertEqual(clean.remoteDisplays.first?.name, "显示器")
    }
}
