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

    func testLanDiscoveryParseDnsSdTxtDataAndDeduplication() {
        let pk = String(repeating: "cd", count: 32)
        let keyData = Data(hexString: pk)!
        let encodedName = Data("办公 MacBook".utf8).base64UrlNoPadding
        let entries = [
            "v=2",
            "pk=\(pk)",
            "name=\(encodedName)",
            "os=macOS",
            "addr=192.168.1.25",
            "desk=3",
            "input=1",
            "invalidNoEquals",
            "=emptyKey"
        ]
        var txtBytes = Data()
        for entry in entries {
            let bytes = Data(entry.utf8)
            txtBytes.append(UInt8(bytes.count))
            txtBytes.append(bytes)
        }
        let parsed = LanDiscovery.parseDnsSdTxtData(txtBytes)
        XCTAssertNil(parsed["port"])
        XCTAssertNil(parsed["invalidNoEquals"])
        let dev = LanDiscovery.parseTxtRecord(parsed, port: 47989)
        XCTAssertNotNil(dev)
        XCTAssertEqual(dev?.name, "办公 MacBook")
        XCTAssertEqual(dev?.port, 47989)
        XCTAssertEqual(dev?.address, "192.168.1.25")
        XCTAssertEqual(dev?.desktop, .control)

        // 截断或异常字节应安全结束，不崩溃
        var truncated = txtBytes
        truncated.append(20)
        truncated.append(contentsOf: [0x61, 0x3D, 0x31])
        XCTAssertEqual(LanDiscovery.parseDnsSdTxtData(truncated)["pk"], pk)

        // 同公钥多网卡/协议端点去重：IPv4 优先于 fe80 链路本地 IPv6，eth 优先于 wifi
        let linkLocal = LanDevice(publicKey: keyData, name: "办公 MacBook", os: "macOS", address: "fe80::1", port: 47989, linkHint: "eth", lastSeen: 200)
        let wifiIpv4 = LanDevice(publicKey: keyData, name: "办公 MacBook", os: "macOS", address: "192.168.1.25", port: 47989, linkHint: "wifi", lastSeen: 100)
        let ethIpv4 = LanDevice(publicKey: keyData, name: "办公 MacBook", os: "macOS", address: "192.168.1.26", port: 47989, linkHint: "eth", lastSeen: 90)
        let deduped = LanDiscovery.selectPreferredDevices([linkLocal, wifiIpv4, ethIpv4])
        XCTAssertEqual(deduped.count, 1)
        XCTAssertEqual(deduped.first?.address, "192.168.1.26")
        XCTAssertEqual(deduped.first?.linkHint, "eth")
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
        func makeHeader(seq: UInt16, first: Bool, last: Bool, key: Bool) -> Data {
            let pkt = Data([
                0x90, last ? 0xE0 : 0x60,
                UInt8((seq >> 8) & 0xFF), UInt8(seq & 0xFF),
                0x00, 0x01, 0x5F, 0x90, // ts=90000
                0x57, 0x56, 0x4D, 0x33, // SSRC="WVM3"
                0xBE, 0xDE, 0x00, 0x01, // RFC 8285 1-byte ext
                0x10,
                (first ? 0x80 : 0) | (last ? 0x40 : 0) | (key ? 0x20 : 0),
                0x00, 0x00
            ])
            return pkt
        }
        // 缺少 SPS/PPS 的裸 IDR 关键帧必须被严格丢弃，防花屏
        var incomplete = makeHeader(seq: 1, first: true, last: true, key: true)
        incomplete.append(Data([0x65, 0x88, 0x84, 0x01]))
        XCTAssertTrue(RtpVideoAssembler().push(incomplete).isEmpty)

        // 使用 STAP-A 打包 SPS + PPS + IDR 的完整 H.264 关键帧应正常重组
        let sps = Data([0x67, 0x42, 0xE0, 0x1E])
        let pps = Data([0x68, 0xCE, 0x38, 0x80])
        let idr = Data([0x65, 0x88, 0x84, 0x01])
        var stap = Data([24])
        for nal in [sps, pps, idr] {
            stap.append(u16BE(nal.count))
            stap.append(nal)
        }
        var fullKey = makeHeader(seq: 2, first: true, last: true, key: true)
        fullKey.append(stap)
        let assembler = RtpVideoAssembler()
        let frames = assembler.push(fullKey)
        XCTAssertEqual(frames.count, 1)
        XCTAssertTrue(frames[0].keyframe)
        var expected = Data()
        for nal in [sps, pps, idr] {
            expected.append(Data([0, 0, 0, 1]))
            expected.append(nal)
        }
        XCTAssertEqual(frames[0].annexB, expected)
    }

    func testParseHostReplyRejectsRequestOpsAndEnforcesInternetV23() {
        // 客户端请求码 'c'/'v' 不得被误解析为主机回复
        let clientReq = Data([UInt8(ascii: "c"), 0x00, 0x01, 4])
        XCTAssertNil(RemoteProtocol.parseHostReply(clientReq, internet: false, interactive: true))

        // 公网会话低于 v23 应拒绝
        let wanLegacy = Data([UInt8(ascii: "a"), 1, 22, 1, 0, 0, 0, 60])
        XCTAssertNil(RemoteProtocol.parseHostReply(wanLegacy, internet: true, interactive: true))

        // 公网合法 v23 应答
        let wanV23 = Data([UInt8(ascii: "a"), 1, 23, 1, 0, 0, 0, 60])
        if case .ready(_, let peerOs, _, _, _, _, let fps, _, _, _, _, _, _, _, _, _, _, _, _, _, _, let stopReason)? =
            RemoteProtocol.parseHostReply(wanV23, internet: true, interactive: true, expectedFormatLimit: .avc420, expectedQualityLimit: .fullHD, expectedFrameRateLimit: 60) {
            XCTAssertEqual(peerOs, DesktopOs.macOS)
            XCTAssertEqual(fps, 60)
            XCTAssertTrue(stopReason)
        } else {
            XCTFail("合法公网 v23 回复解析失败")
        }

        // RTCP Receiver Report 长度固定为 32 字节（PT=201）
        let rr = RemoteProtocol.buildReceiverReport(fractionLost: 10, cumulativeLost: 42, highestSequence: 1234, jitter: 5)
        XCTAssertEqual(rr.count, 32)
        XCTAssertEqual(rr[1], 201)

        // RTCP APP 实时指针包长度必须严格为 28 字节（含末尾 2B \0\0 填充），否则桌面端会静默丢弃
        let move14 = InputEncoder.packMove(fence: 1, sequence: 2, x: 100, y: 200)
        let pointerRtcp = RemoteProtocol.buildPointerRtcp(move14)
        XCTAssertEqual(pointerRtcp?.count, 28)
        XCTAssertEqual(pointerRtcp?.suffix(2), Data([0, 0]))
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
        // 常见合法显示器名如 "MacBook.local" 或 "Display.HD" 不应被误杀
        XCTAssertFalse(SessionMetrics.containsEndpointLeak("Display.HD"))
    }
}
