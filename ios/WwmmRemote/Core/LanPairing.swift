import Foundation

/// 局域网配对结果。
struct PairingResult: Equatable {
    let success: Bool
    let peerName: String
    let peerPublicKeyHex: String
    let message: String

    static func ok(peerName: String, peerKeyHex: String) -> PairingResult {
        PairingResult(success: true, peerName: peerName, peerPublicKeyHex: peerKeyHex, message: "已保存 \(peerName) 的设备身份。")
    }

    static func fail(_ message: String) -> PairingResult {
        PairingResult(success: false, peerName: "", peerPublicKeyHex: "", message: message)
    }
}

/// 局域网 SPAKE2+ v1 配对客户端（严格对齐 src/pair_session.cpp 与 Android LanPairing.kt）。
final class LanPairing {
    private static let wmp2Prefix = Data("WMP2".utf8)
    private static let probePrefix1 = Data([0x57, 0x57, 0x4D, 0x4D, 0x01, 0x01, 0x00, 0x00])
    private static let probePrefix2 = Data([0x57, 0x57, 0x4D, 0x4D, 0x01, 0x02])
    private static let endpointTag = Data("WWMMep01".utf8)
    private static let maxFrameBytes = 192
    private static let probeTimeoutMs = 3000
    private static let pairTimeoutMs = 12000

    private let identityStore: DeviceIdentityStore

    init(identityStore: DeviceIdentityStore) {
        self.identityStore = identityStore
    }

    func pair(device: LanDevice, code: String) async -> PairingResult {
        guard ProtocolConstants.isValidPairCode(code) else {
            return .fail("请输入 8 位数字配对码。")
        }
        guard device.publicKey.count == 32 else {
            return .fail("设备身份公钥无效。")
        }
        guard device.publicKey != identityStore.publicKey() else {
            return .fail("不能与本机配对。")
        }
        return await withCheckedContinuation { cont in
            DispatchQueue.global(qos: .userInitiated).async {
                cont.resume(returning: self.pairOverTcp(host: device.address, port: device.port, code: code, serverKey: device.publicKey))
            }
        }
    }

    func pairByAddress(host: String, port: Int, code: String) async -> PairingResult {
        guard ProtocolConstants.isValidPairCode(code) else {
            return .fail("请输入 8 位数字配对码。")
        }
        guard (1...65535).contains(port), isValidNumericIp(host) else {
            return .fail("请检查设备地址、端口与 8 位配对码。")
        }
        return await withCheckedContinuation { cont in
            DispatchQueue.global(qos: .userInitiated).async {
                let probe = self.queryEndpoint(host: host, port: port)
                guard let serverKey = probe.serverKey else {
                    cont.resume(returning: .fail(probe.message))
                    return
                }
                guard serverKey != self.identityStore.publicKey() else {
                    cont.resume(returning: .fail("不能与本机配对。"))
                    return
                }
                cont.resume(returning: self.pairOverTcp(host: host, port: port, code: code, serverKey: serverKey))
            }
        }
    }

    // ============================ 端点探测 ============================

    private func queryEndpoint(host: String, port: Int) -> (serverKey: Data?, message: String) {
        var nonce = Data(count: 16)
        nonce.replaceSubrange(0..<Self.endpointTag.count, with: Self.endpointTag)
        var tail = [UInt8](repeating: 0, count: 8)
        _ = SecRandomCopyBytes(kSecRandomDefault, tail.count, &tail)
        nonce.replaceSubrange(8..<16, with: tail)

        let fd = BsdSocket.connectTcp(host: host, port: port, timeoutMs: Self.probeTimeoutMs)
        guard fd >= 0 else { return (nil, "无法连接到目标地址，请核对地址、端口并确认对方在线。") }
        defer { BsdSocket.close(fd) }

        let request = Self.probePrefix1 + nonce
        guard BsdSocket.writeAll(fd, request) else {
            return (nil, "发送探测请求失败。")
        }
        let deadline = BsdSocket.deadline(afterMs: Self.probeTimeoutMs)
        guard let header = BsdSocket.readExact(fd, count: 24, deadline: deadline),
              header.prefix(6) == Self.probePrefix2 else {
            return (nil, "对方未返回有效的 WWMM Remote 响应，请核对地址和端口。")
        }
        let os = Int(header[header.startIndex + 6])
        guard os == DesktopOs.macOS || os == DesktopOs.windows else {
            return (nil, "对方未返回有效的 WWMM Remote 响应。")
        }
        let extra = Int(header[header.startIndex + 7])
        guard extra == 0 || extra == 1 || extra == 33,
              header.subdata(in: (header.startIndex + 8)..<(header.startIndex + 24)) == nonce else {
            return (nil, "对方未返回有效的 WWMM Remote 响应。")
        }
        guard extra == 33,
              let ext = BsdSocket.readExact(fd, count: 33, deadline: deadline) else {
            return (nil, "对方未开启配对码，请让对方生成后重试。")
        }
        return (ext.subdata(in: (ext.startIndex + 1)..<(ext.startIndex + 33)), "")
    }

    // ============================ SPAKE2+ 配对握手 ============================

    private func pairOverTcp(host: String, port: Int, code: String, serverKey: Data) -> PairingResult {
        let fd = BsdSocket.connectTcp(host: host, port: port, timeoutMs: 5000)
        guard fd >= 0 else { return .fail("配对连接中断，请确认对方已开启配对。") }
        defer { BsdSocket.close(fd) }

        let deadline = BsdSocket.deadline(afterMs: Self.pairTimeoutMs)
        guard BsdSocket.writeAll(fd, Self.wmp2Prefix) else {
            return .fail("无法发送配对握手前缀。")
        }

        let ownPub = identityStore.publicKey()
        guard ownPub.count == 32,
              let session = SpakePairingSession.create(code8: code, serverKey: serverKey, isServer: false) else {
            return .fail("无法验证配对码。")
        }
        defer { session.close() }

        var status = session.step(Data())
        guard status >= 0, flushDrain(session, fd: fd) else {
            return .fail("配对验证未通过，请核对设备和配对码。")
        }
        while status == SpakePairingSession.stepContinue {
            guard let chunk = BsdSocket.readSome(fd, deadline: deadline) else {
                return .fail("配对连接超时。")
            }
            status = session.step(chunk)
            guard status >= 0, flushDrain(session, fd: fd) else {
                return .fail("配对验证未通过，请核对设备和配对码。")
            }
        }
        guard status == SpakePairingSession.stepReady,
              let binding = session.exportBinding(),
              binding.count == ProtocolConstants.pairingBindingBytes else {
            return .fail("配对验证未通过，请核对设备和配对码。")
        }

        let localName = sanitizeDeviceName(identityStore.localDeviceName(), fallback: "iPhone")
        let nameBytes = Data(localName.utf8)
        let signedPayload = buildProofMessage(role: "C", binding: binding, clientKey: ownPub, serverKey: serverKey, nameBytes: nameBytes)
        guard let sig = identityStore.sign(signedPayload), sig.count == 64 else {
            return .fail("设备签名失败。")
        }
        var proof = Data([UInt8(ascii: "C")])
        proof.append(ownPub)
        proof.append(nameBytes)
        proof.append(sig)
        guard (98...160).contains(proof.count), sendTlsFrame(session, fd: fd, payload: proof) else {
            return .fail("发送身份证明失败。")
        }

        var clearBuffer = Data()
        var nextRole: UInt8 = UInt8(ascii: "S")
        var peerName = ""
        while true {
            guard let incoming = BsdSocket.readSome(fd, deadline: deadline) else {
                return .fail("配对连接超时。")
            }
            let step = session.step(incoming)
            guard step >= 0, flushDrain(session, fd: fd) else {
                return .fail("配对验证未通过，请核对设备和配对码。")
            }
            clearBuffer.append(session.readClear())
            while clearBuffer.count >= 2 {
                let len = Int(clearBuffer.readU16BE(0))
                guard len > 0, len <= Self.maxFrameBytes else {
                    return .fail("配对消息无效。")
                }
                guard clearBuffer.count >= 2 + len else { break }
                let frame = clearBuffer.subdata(in: (clearBuffer.startIndex + 2)..<(clearBuffer.startIndex + 2 + len))
                clearBuffer.removeSubrange(clearBuffer.startIndex..<(clearBuffer.startIndex + 2 + len))
                guard let first = frame.first, first == nextRole else {
                    return .fail("配对握手顺序无效。")
                }
                if nextRole == UInt8(ascii: "S") {
                    guard let verifiedName = verifyServerProof(frame, binding: binding, ownPub: ownPub, serverKey: serverKey) else {
                        return .fail("配对验证未通过，请核对设备和配对码。")
                    }
                    peerName = verifiedName
                    guard sendTlsFrame(session, fd: fd, payload: Data([UInt8(ascii: "A")])) else {
                        return .fail("发送确认消息失败。")
                    }
                    nextRole = UInt8(ascii: "D")
                } else {
                    guard frame.count == 1 else {
                        return .fail("配对确认消息无效。")
                    }
                    let peerHex = serverKey.hexLower
                    identityStore.savePairedPeer(peerHex, peer: PairedPeer(name: peerName, savedHost: host, savedPort: port))
                    return .ok(peerName: peerName, peerKeyHex: peerHex)
                }
            }
        }
    }

    private func buildProofMessage(role: String, binding: Data, clientKey: Data, serverKey: Data, nameBytes: Data) -> Data {
        var out = Data(ProtocolConstants.pairingProofPrefix.utf8)
        out.append(Data(role.utf8))
        out.append(binding)
        out.append(clientKey)
        out.append(serverKey)
        out.append(nameBytes)
        return out
    }

    private func verifyServerProof(_ frame: Data, binding: Data, ownPub: Data, serverKey: Data) -> String? {
        guard (98...160).contains(frame.count),
              frame[frame.startIndex] == UInt8(ascii: "S") else { return nil }
        let s = frame.startIndex
        let key = frame.subdata(in: (s + 1)..<(s + 33))
        let nameLen = frame.count - 97
        guard nameLen > 0, key == serverKey, key != ownPub else { return nil }
        let nameBytes = frame.subdata(in: (s + 33)..<(s + 33 + nameLen))
        let sig = frame.subdata(in: (frame.endIndex - 64)..<frame.endIndex)
        guard let name = nameBytes.strictUTF8String(), isValidDeviceName(name) else { return nil }
        let signed = buildProofMessage(role: "S", binding: binding, clientKey: ownPub, serverKey: serverKey, nameBytes: nameBytes)
        return Ed25519.verify(publicKey: serverKey, message: signed, signature: sig) ? name : nil
    }

    private func flushDrain(_ session: SpakePairingSession, fd: Int32) -> Bool {
        let out = session.drain()
        return out.isEmpty || BsdSocket.writeAll(fd, out)
    }

    private func sendTlsFrame(_ session: SpakePairingSession, fd: Int32, payload: Data) -> Bool {
        let framed = u16BE(payload.count) + payload
        return session.writeClear(framed) && flushDrain(session, fd: fd)
    }
}

/// 轻量 BSD Socket 封装，供局域网配对与局域网直连 TLS/UDP 复用。
enum BsdSocket {
    static func deadline(afterMs ms: Int) -> UInt64 {
        DispatchTime.now().uptimeNanoseconds + UInt64(max(0, ms)) * 1_000_000
    }

    static func connectTcp(host: String, port: Int, timeoutMs: Int) -> Int32 {
        var addr4 = in_addr()
        var addr6 = in6_addr()
        let isV4 = host.withCString { inet_pton(AF_INET, $0, &addr4) } == 1
        let isV6 = !isV4 && host.withCString { inet_pton(AF_INET6, $0, &addr6) } == 1
        guard isV4 || isV6 else { return -1 }

        let fd = socket(isV4 ? AF_INET : AF_INET6, SOCK_STREAM, IPPROTO_TCP)
        guard fd >= 0 else { return -1 }

        // 禁止 SIGPIPE，避免远端断连杀死进程。
        var noSigPipe: Int32 = 1
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &noSigPipe, socklen_t(MemoryLayout<Int32>.size))
        var noDelay: Int32 = 1
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &noDelay, socklen_t(MemoryLayout<Int32>.size))

        // 非阻塞 connect + poll 实现精确连接超时。
        let flags = fcntl(fd, F_GETFL, 0)
        _ = fcntl(fd, F_SETFL, flags | O_NONBLOCK)

        var res: Int32 = -1
        if isV4 {
            var sa = sockaddr_in()
            sa.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
            sa.sin_family = sa_family_t(AF_INET)
            sa.sin_port = UInt16(port).bigEndian
            sa.sin_addr = addr4
            res = withUnsafePointer(to: &sa) {
                $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                    connect(fd, $0, socklen_t(MemoryLayout<sockaddr_in>.size))
                }
            }
        } else {
            var sa6 = sockaddr_in6()
            sa6.sin6_len = UInt8(MemoryLayout<sockaddr_in6>.size)
            sa6.sin6_family = sa_family_t(AF_INET6)
            sa6.sin6_port = UInt16(port).bigEndian
            sa6.sin6_addr = addr6
            res = withUnsafePointer(to: &sa6) {
                $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                    connect(fd, $0, socklen_t(MemoryLayout<sockaddr_in6>.size))
                }
            }
        }

        if res != 0 && errno != EINPROGRESS {
            close(fd)
            return -1
        }
        if res != 0 {
            var pfd = pollfd(fd: fd, events: Int16(POLLOUT), revents: 0)
            let pr = poll(&pfd, 1, Int32(max(1, timeoutMs)))
            if pr <= 0 {
                close(fd)
                return -1
            }
            var soErr: Int32 = 0
            var soLen = socklen_t(MemoryLayout<Int32>.size)
            getsockopt(fd, SOL_SOCKET, SO_ERROR, &soErr, &soLen)
            if soErr != 0 {
                close(fd)
                return -1
            }
        }
        _ = fcntl(fd, F_SETFL, flags)
        return fd
    }

    static func writeAll(_ fd: Int32, _ data: Data) -> Bool {
        var offset = 0
        return data.withUnsafeBytes { buf in
            guard let base = buf.baseAddress else { return true }
            while offset < data.count {
                let n = send(fd, base.advanced(by: offset), data.count - offset, 0)
                if n > 0 {
                    offset += n
                } else if n < 0 && errno == EINTR {
                    continue
                } else {
                    return false
                }
            }
            return true
        }
    }

    static func readSome(_ fd: Int32, deadline: UInt64?, maxBytes: Int = 8192) -> Data? {
        if let dl = deadline {
            let now = DispatchTime.now().uptimeNanoseconds
            if now >= dl { return nil }
            let remMs = Int32(max(1, (dl - now) / 1_000_000))
            var pfd = pollfd(fd: fd, events: Int16(POLLIN), revents: 0)
            let pr = poll(&pfd, 1, remMs)
            if pr <= 0 { return nil }
        }
        var buf = [UInt8](repeating: 0, count: maxBytes)
        while true {
            let n = recv(fd, &buf, buf.count, 0)
            if n > 0 {
                return Data(buf[0..<n])
            }
            if n < 0 && errno == EINTR { continue }
            return nil
        }
    }

    static func readExact(_ fd: Int32, count: Int, deadline: UInt64) -> Data? {
        var out = Data()
        out.reserveCapacity(count)
        while out.count < count {
            guard let chunk = readSome(fd, deadline: deadline, maxBytes: count - out.count) else {
                return nil
            }
            out.append(chunk)
        }
        return out
    }

    static func close(_ fd: Int32) {
        if fd >= 0 {
            _ = Darwin.close(fd)
        }
    }

    /// 创建本地 UDP 套接字并返回 (fd, localPort)。
    static func bindUdpAny() -> (fd: Int32, port: Int)? {
        let fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP)
        guard fd >= 0 else { return nil }
        var sa = sockaddr_in()
        sa.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
        sa.sin_family = sa_family_t(AF_INET)
        sa.sin_port = 0
        sa.sin_addr = in_addr(s_addr: INADDR_ANY)
        let ok = withUnsafePointer(to: &sa) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                bind(fd, $0, socklen_t(MemoryLayout<sockaddr_in>.size))
            }
        }
        guard ok == 0 else {
            close(fd)
            return nil
        }
        var len = socklen_t(MemoryLayout<sockaddr_in>.size)
        var actual = sockaddr_in()
        let gok = withUnsafeMutablePointer(to: &actual) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                getsockname(fd, $0, &len)
            }
        }
        guard gok == 0 else {
            close(fd)
            return nil
        }
        return (fd, Int(UInt16(bigEndian: actual.sin_port)))
    }

    static func sendUdp(_ fd: Int32, host: String, port: Int, data: Data) {
        var addr4 = in_addr()
        guard port > 0, host.withCString({ inet_pton(AF_INET, $0, &addr4) }) == 1 else { return }
        var sa = sockaddr_in()
        sa.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
        sa.sin_family = sa_family_t(AF_INET)
        sa.sin_port = UInt16(port).bigEndian
        sa.sin_addr = addr4
        data.withUnsafeBytes { buf in
            guard let base = buf.baseAddress else { return }
            _ = withUnsafePointer(to: &sa) {
                $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                    sendto(fd, base, data.count, 0, $0, socklen_t(MemoryLayout<sockaddr_in>.size))
                }
            }
        }
    }
}
