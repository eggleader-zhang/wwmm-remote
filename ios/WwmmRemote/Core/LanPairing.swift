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
        let cleanHost = Self.stripIpv6Brackets(device.address)
        return await withCancellationAwarePair { cancelFlag in
            self.pairOverTcp(
                host: cleanHost,
                port: device.port,
                scopeId: device.interfaceIndex,
                code: code,
                serverKey: device.publicKey,
                cancelFlag: cancelFlag
            )
        }
    }

    func pairByAddress(host: String, port: Int, code: String) async -> PairingResult {
        guard ProtocolConstants.isValidPairCode(code) else {
            return .fail("请输入 8 位数字配对码。")
        }
        let cleanHost = Self.stripIpv6Brackets(host)
        guard (1...65535).contains(port), isValidNumericIp(cleanHost) else {
            return .fail("请检查设备地址、端口与 8 位配对码。")
        }
        return await withCancellationAwarePair { cancelFlag in
            let probe = self.queryEndpoint(host: cleanHost, port: port, scopeId: 0)
            if cancelFlag.isCancelled { return .fail("配对已取消。") }
            guard let serverKey = probe.serverKey else {
                return .fail(probe.message)
            }
            guard serverKey != self.identityStore.publicKey() else {
                return .fail("不能与本机配对。")
            }
            return self.pairOverTcp(
                host: cleanHost,
                port: port,
                scopeId: 0,
                code: code,
                serverKey: serverKey,
                cancelFlag: cancelFlag
            )
        }
    }

    /// 去除 IPv6 字面量首尾方括号（如 `[fe80::1]` -> `fe80::1`）。
    static func stripIpv6Brackets(_ raw: String) -> String {
        var trimmed = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        if trimmed.hasPrefix("[") && trimmed.hasSuffix("]") && trimmed.count > 2 {
            trimmed.removeFirst()
            trimmed.removeLast()
        }
        return trimmed
    }

    private final class CancelFlag {
        private let lock = NSLock()
        private var cancelled = false
        private var activeFd: Int32 = -1

        var isCancelled: Bool {
            lock.lock()
            defer { lock.unlock() }
            return cancelled
        }

        func setFd(_ fd: Int32) {
            lock.lock()
            activeFd = fd
            let shouldClose = cancelled && fd >= 0
            lock.unlock()
            if shouldClose {
                BsdSocket.shutdown(fd)
            }
        }

        func cancel() {
            lock.lock()
            cancelled = true
            let fd = activeFd
            lock.unlock()
            if fd >= 0 {
                BsdSocket.shutdown(fd)
            }
        }
    }

    private func withCancellationAwarePair(_ work: @escaping (CancelFlag) -> PairingResult) async -> PairingResult {
        let cancelFlag = CancelFlag()
        return await withTaskCancellationHandler {
            await withCheckedContinuation { cont in
                DispatchQueue.global(qos: .userInitiated).async {
                    cont.resume(returning: work(cancelFlag))
                }
            }
        } onCancel: {
            cancelFlag.cancel()
        }
    }

    // ============================ 端点探测 ============================

    private func queryEndpoint(host: String, port: Int, scopeId: UInt32) -> (serverKey: Data?, message: String) {
        var nonce = Data(count: 16)
        nonce.replaceSubrange(0..<Self.endpointTag.count, with: Self.endpointTag)
        var tail = [UInt8](repeating: 0, count: 8)
        _ = SecRandomCopyBytes(kSecRandomDefault, tail.count, &tail)
        nonce.replaceSubrange(8..<16, with: tail)

        let fd = BsdSocket.connectTcp(host: host, port: port, timeoutMs: Self.probeTimeoutMs, scopeId: scopeId)
        guard fd >= 0 else { return (nil, "无法连接到目标地址，请核对地址、端口并确认对方在线。") }
        defer { BsdSocket.close(fd) }

        let deadline = BsdSocket.deadline(afterMs: Self.probeTimeoutMs)
        let request = Self.probePrefix1 + nonce
        guard BsdSocket.writeAll(fd, request, deadline: deadline) else {
            return (nil, "发送探测请求失败。")
        }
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
        guard extra == 33 else {
            return (nil, "对方未开启配对码，请让对方生成后重试。")
        }
        guard let ext = BsdSocket.readExact(fd, count: 33, deadline: deadline) else {
            return (nil, "读取配对身份超时或连接中断，请重试。")
        }
        return (ext.subdata(in: (ext.startIndex + 1)..<(ext.startIndex + 33)), "")
    }

    // ============================ SPAKE2+ 配对握手 ============================

    private func pairOverTcp(
        host: String,
        port: Int,
        scopeId: UInt32,
        code: String,
        serverKey: Data,
        cancelFlag: CancelFlag
    ) -> PairingResult {
        if cancelFlag.isCancelled { return .fail("配对已取消。") }
        let fd = BsdSocket.connectTcp(host: host, port: port, timeoutMs: 5000, scopeId: scopeId)
        guard fd >= 0 else { return .fail("配对连接中断，请确认对方已开启配对。") }
        cancelFlag.setFd(fd)
        defer {
            cancelFlag.setFd(-1)
            BsdSocket.close(fd)
        }

        let deadline = BsdSocket.deadline(afterMs: Self.pairTimeoutMs)
        guard BsdSocket.writeAll(fd, Self.wmp2Prefix, deadline: deadline) else {
            return .fail("无法发送配对握手前缀。")
        }

        let ownPub = identityStore.publicKey()
        guard ownPub.count == 32,
              let session = SpakePairingSession.create(code8: code, serverKey: serverKey, isServer: false) else {
            return .fail("无法验证配对码。")
        }
        defer { session.close() }

        var status = session.step(Data())
        guard status >= 0, flushDrain(session, fd: fd, deadline: deadline) else {
            return .fail("配对验证未通过，请核对设备和配对码。")
        }
        while status == SpakePairingSession.stepContinue {
            if cancelFlag.isCancelled { return .fail("配对已取消。") }
            guard let chunk = BsdSocket.readSome(fd, deadline: deadline) else {
                return .fail("配对连接超时。")
            }
            status = session.step(chunk)
            guard status >= 0, flushDrain(session, fd: fd, deadline: deadline) else {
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
        guard (98...160).contains(proof.count), sendTlsFrame(session, fd: fd, payload: proof, deadline: deadline) else {
            return .fail("发送身份证明失败。")
        }

        // 握手刚就绪时也可能与服务端明文粘包，先消费残留明文缓冲。
        var clearBuffer = session.readClear()
        var nextRole: UInt8 = UInt8(ascii: "S")
        var peerName = ""
        var stepFailed = false
        while true {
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
                    guard sendTlsFrame(session, fd: fd, payload: Data([UInt8(ascii: "A")]), deadline: deadline) else {
                        return .fail("发送确认消息失败。")
                    }
                    nextRole = UInt8(ascii: "D")
                } else {
                    guard frame.count == 1 else {
                        return .fail("配对确认消息无效。")
                    }
                    if cancelFlag.isCancelled { return .fail("配对已取消。") }
                    let peerHex = serverKey.hexLower
                    identityStore.savePairedPeer(peerHex, peer: PairedPeer(name: peerName, savedHost: host, savedPort: port))
                    return .ok(peerName: peerName, peerKeyHex: peerHex)
                }
            }

            if stepFailed {
                return .fail("配对验证未通过，请核对设备和配对码。")
            }
            if cancelFlag.isCancelled { return .fail("配对已取消。") }
            guard let incoming = BsdSocket.readSome(fd, deadline: deadline) else {
                return .fail("配对连接超时。")
            }
            let step = session.step(incoming)
            // 先取出已解密的明文再判断 step < 0，统一交给外层循环消费完整帧（包含 'D' + close_notify 同包场景）。
            clearBuffer.append(session.readClear())
            if step >= 0 {
                _ = flushDrain(session, fd: fd, deadline: deadline)
            } else {
                stepFailed = true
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

    private func flushDrain(_ session: SpakePairingSession, fd: Int32, deadline: UInt64) -> Bool {
        let out = session.drain()
        return out.isEmpty || BsdSocket.writeAll(fd, out, deadline: deadline)
    }

    private func sendTlsFrame(_ session: SpakePairingSession, fd: Int32, payload: Data, deadline: UInt64) -> Bool {
        let framed = u16BE(payload.count) + payload
        return session.writeClear(framed) && flushDrain(session, fd: fd, deadline: deadline)
    }
}

/// 轻量 BSD Socket 封装，供局域网配对与局域网直连 TLS/UDP 复用（支持 IPv4 / IPv6 与精确超时）。
enum BsdSocket {
    static func deadline(afterMs ms: Int) -> UInt64 {
        DispatchTime.now().uptimeNanoseconds + UInt64(max(0, ms)) * 1_000_000
    }

    static func isIpv6Address(_ host: String) -> Bool {
        var addr6 = in6_addr()
        return host.withCString { inet_pton(AF_INET6, $0, &addr6) } == 1
    }

    private static func pollWithRetry(fd: Int32, events: Int16, deadline: UInt64) -> Int32 {
        while true {
            let now = DispatchTime.now().uptimeNanoseconds
            if now >= deadline { return 0 }
            let remMs = Int32(max(1, min(Int64(Int32.max), Int64((deadline - now) / 1_000_000))))
            var pfd = pollfd(fd: fd, events: events, revents: 0)
            let pr = poll(&pfd, 1, remMs)
            if pr < 0 && errno == EINTR { continue }
            return pr
        }
    }

    static func connectTcp(host: String, port: Int, timeoutMs: Int, scopeId: UInt32 = 0) -> Int32 {
        guard (1...65535).contains(port) else { return -1 }
        var addr4 = in_addr()
        var addr6 = in6_addr()
        let isV4 = host.withCString { inet_pton(AF_INET, $0, &addr4) } == 1
        let isV6 = !isV4 && host.withCString { inet_pton(AF_INET6, $0, &addr6) } == 1
        guard isV4 || isV6 else { return -1 }

        let fd = socket(isV4 ? AF_INET : AF_INET6, SOCK_STREAM, IPPROTO_TCP)
        guard fd >= 0 else { return -1 }

        var noSigPipe: Int32 = 1
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &noSigPipe, socklen_t(MemoryLayout<Int32>.size))
        var noDelay: Int32 = 1
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &noDelay, socklen_t(MemoryLayout<Int32>.size))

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
            sa6.sin6_scope_id = scopeId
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
            let dl = deadline(afterMs: timeoutMs)
            let pr = pollWithRetry(fd: fd, events: Int16(POLLOUT), deadline: dl)
            if pr <= 0 {
                close(fd)
                return -1
            }
            var soErr: Int32 = 0
            var soLen = socklen_t(MemoryLayout<Int32>.size)
            if getsockopt(fd, SOL_SOCKET, SO_ERROR, &soErr, &soLen) != 0 || soErr != 0 {
                close(fd)
                return -1
            }
        }
        _ = fcntl(fd, F_SETFL, flags)
        return fd
    }

    static func writeAll(_ fd: Int32, _ data: Data, deadline: UInt64? = nil) -> Bool {
        guard !data.isEmpty else { return true }
        let effectiveDeadline = deadline ?? self.deadline(afterMs: 5000)
        var offset = 0
        return data.withUnsafeBytes { buf in
            guard let base = buf.baseAddress else { return true }
            while offset < data.count {
                let pr = pollWithRetry(fd: fd, events: Int16(POLLOUT), deadline: effectiveDeadline)
                if pr <= 0 { return false }
                let n = send(fd, base.advanced(by: offset), data.count - offset, 0)
                if n > 0 {
                    offset += n
                } else if n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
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
            let pr = pollWithRetry(fd: fd, events: Int16(POLLIN), deadline: dl)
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

    static func shutdown(_ fd: Int32) {
        if fd >= 0 {
            _ = Darwin.shutdown(fd, SHUT_RDWR)
        }
    }

    static func close(_ fd: Int32) {
        if fd >= 0 {
            _ = Darwin.close(fd)
        }
    }

    /// 创建本地 UDP 套接字（按需 IPv4 / IPv6 并扩容接收缓冲至 4MB 防 4K 丢包），返回 (fd, localPort)。
    static func bindUdpAny(ipv6: Bool = false) -> (fd: Int32, port: Int)? {
        let fd = socket(ipv6 ? AF_INET6 : AF_INET, SOCK_DGRAM, IPPROTO_UDP)
        guard fd >= 0 else { return nil }

        // 对齐桌面端 VideoLink 扩大 UDP 接收缓冲，降低 4K 关键帧内核丢包率。
        var rcvBuf: Int32 = 4 * 1024 * 1024
        setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvBuf, socklen_t(MemoryLayout<Int32>.size))

        if ipv6 {
            var v6Only: Int32 = 0
            setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &v6Only, socklen_t(MemoryLayout<Int32>.size))
            var sa6 = sockaddr_in6()
            sa6.sin6_len = UInt8(MemoryLayout<sockaddr_in6>.size)
            sa6.sin6_family = sa_family_t(AF_INET6)
            sa6.sin6_port = 0
            sa6.sin6_addr = in6addr_any
            let ok = withUnsafePointer(to: &sa6) {
                $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                    bind(fd, $0, socklen_t(MemoryLayout<sockaddr_in6>.size))
                }
            }
            guard ok == 0 else {
                close(fd)
                return nil
            }
            var len = socklen_t(MemoryLayout<sockaddr_in6>.size)
            var actual = sockaddr_in6()
            let gok = withUnsafeMutablePointer(to: &actual) {
                $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                    getsockname(fd, $0, &len)
                }
            }
            guard gok == 0 else {
                close(fd)
                return nil
            }
            return (fd, Int(UInt16(bigEndian: actual.sin6_port)))
        } else {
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
    }

    static func sendUdp(_ fd: Int32, host: String, port: Int, data: Data, scopeId: UInt32 = 0) {
        guard (1...65535).contains(port), !data.isEmpty else { return }
        var addr4 = in_addr()
        if host.withCString({ inet_pton(AF_INET, $0, &addr4) }) == 1 {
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
            return
        }
        var addr6 = in6_addr()
        if host.withCString({ inet_pton(AF_INET6, $0, &addr6) }) == 1 {
            var sa6 = sockaddr_in6()
            sa6.sin6_len = UInt8(MemoryLayout<sockaddr_in6>.size)
            sa6.sin6_family = sa_family_t(AF_INET6)
            sa6.sin6_port = UInt16(port).bigEndian
            sa6.sin6_addr = addr6
            sa6.sin6_scope_id = scopeId
            data.withUnsafeBytes { buf in
                guard let base = buf.baseAddress else { return }
                _ = withUnsafePointer(to: &sa6) {
                    $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                        sendto(fd, base, data.count, 0, $0, socklen_t(MemoryLayout<sockaddr_in6>.size))
                    }
                }
            }
        }
    }
}
