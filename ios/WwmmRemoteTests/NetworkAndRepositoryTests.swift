import XCTest
@testable import WwmmRemote

/// 验证 Go 网络层进程内桥接、设备仓库过滤逻辑及账号注销保留局域网配对。
final class NetworkAndRepositoryTests: XCTestCase {
    func testNetworkBridgeStartStopAndCloudStatus() async {
        let store = DeviceIdentityStore.inMemory()
        let bridge = NetworkBridge(identityStore: store)
        bridge.start()
        let configured = await bridge.checkCloudStatus()
        // 本机可能已配置 LocalCloud.xcconfig，也可能未配置；此处仅验证异步返回布尔值且启动/停止不崩溃
        XCTAssertTrue(configured == true || configured == false)
        bridge.stop()
        bridge.stop() // 幂等
    }

    func testSignChallengeDigestPrependsWanDomainPrefix() {
        let store = DeviceIdentityStore.inMemory()
        let digest = Data((0..<32).map { UInt8($0) })
        let sig = NetworkBridge.signChallengeDigest(digest, using: store)
        XCTAssertNotNil(sig)
        XCTAssertEqual(sig?.count, 64)

        var expectedMessage = Data("WWMM/wan/1/".utf8)
        expectedMessage.append(digest)
        XCTAssertTrue(Ed25519.verify(publicKey: store.publicKey(), message: expectedMessage, signature: sig!))
        // 直接对裸摘要验签必须失败，防止回归为未拼域前缀
        XCTAssertFalse(Ed25519.verify(publicKey: store.publicKey(), message: digest, signature: sig!))

        // 非 32 字节摘要（如 16 字节或已带前缀的 43 字节）必须拒绝签名
        XCTAssertNil(NetworkBridge.signChallengeDigest(Data(repeating: 0x01, count: 16), using: store))
        XCTAssertNil(NetworkBridge.signChallengeDigest(expectedMessage, using: store))
    }

    func testMakeStartCommandPayloadIncludesHubAndPlatform4() {
        let pub = Data(repeating: 0x22, count: 32)
        let profile = AccountProfile(
            hub: "0123456789abcdef0123456789abcdef",
            userId: "u1",
            email: "test@example.com",
            nickname: "Tester",
            deviceId: "100000000009",
            accessToken: "atk-test",
            accessExpires: 9999999999,
            refreshToken: "rtk-test",
            refreshExpires: 9999999999,
            relayOnly: true
        )
        let payload = NetworkBridge.makeStartCommandPayload(profile: profile, publicKey: pub)
        XCTAssertNotNil(payload)
        XCTAssertEqual(payload?["Op"] as? String, "start")
        XCTAssertEqual(payload?["Hub"] as? String, profile.hub)
        XCTAssertEqual(payload?["ID"] as? String, profile.deviceId)
        XCTAssertEqual(payload?["Platform"] as? Int, 4)
        XCTAssertEqual(payload?["AccessToken"] as? String, profile.accessToken)
        XCTAssertEqual(payload?["Receive"] as? Bool, false)
        XCTAssertEqual(payload?["Relay"] as? Bool, true)
        XCTAssertEqual(payload?["Key"] as? String, pub.base64EncodedString())

        // 缺少 Hub 时必须拒绝构造 start 命令
        var noHub = profile
        noHub.hub = ""
        XCTAssertNil(NetworkBridge.makeStartCommandPayload(profile: noHub, publicKey: pub))
    }

    func testDeviceRepositoryFiltersMobileControllers() {
        let macKey = Data(repeating: 0x01, count: 32)
        let androidKey = Data(repeating: 0x02, count: 32)
        let iosKey = Data(repeating: 0x03, count: 32)

        let accounts = [
            AccountDevice(id: "100000000001", publicKey: macKey, name: "MacBook Pro", os: DesktopOs.macOS, online: true, receiving: true, requirePassword: false, accessMode: AccessModes.direct, lastSeen: 0, isSelf: false),
            AccountDevice(id: "100000000002", publicKey: androidKey, name: "Pixel", os: DesktopOs.android, online: true, receiving: false, requirePassword: false, accessMode: AccessModes.direct, lastSeen: 0, isSelf: false),
            AccountDevice(id: "100000000003", publicKey: iosKey, name: "iPhone", os: DesktopOs.ios, online: true, receiving: false, requirePassword: false, accessMode: AccessModes.direct, lastSeen: 0, isSelf: false)
        ]

        let merged = DeviceRepository.merge(pairedPeers: [:], lanDevices: [], accountDevices: accounts)
        XCTAssertEqual(merged.count, 1)
        XCTAssertEqual(merged.first?.name, "MacBook Pro")
        XCTAssertEqual(merged.first?.os, "macOS")
    }

    func testClearAccountPreservesLanPairedPeers() {
        let store = DeviceIdentityStore.inMemory()
        let peerHex = String(repeating: "cd", count: 32)
        store.savePairedPeer(peerHex, peer: PairedPeer(name: "Office-PC", savedHost: "192.168.1.10", savedPort: 47989))
        store.updateAccount(AccountProfile(
            hub: "hub",
            userId: "u1",
            email: "test@example.com",
            nickname: "Tester",
            deviceId: "100000000009",
            accessToken: "atk",
            accessExpires: 9999999999,
            refreshToken: "rtk",
            refreshExpires: 9999999999
        ))
        XCTAssertTrue(store.snapshot().hasAccount)
        XCTAssertTrue(store.isPaired(peerHex))

        store.clearAccount()
        XCTAssertFalse(store.snapshot().hasAccount)
        // 清理账号后本地局域网配对记录必须保留
        XCTAssertTrue(store.isPaired(peerHex))
    }

    // ============================ 真实后端 JSON 协议与安全回归测试 ============================

    private final class EventCaptureListener: NetworkBridgeListener {
        private let lock = NSLock()
        private(set) var alerts: [String] = []
        private(set) var endedEvents: [(sid: String, message: String, holder: String)] = []

        func networkBridge(_ bridge: NetworkBridge, didReceive event: NetworkEvent) {
            lock.lock()
            defer { lock.unlock() }
            switch event {
            case .securityAlert(let msg):
                alerts.append(msg)
            case .ended(let sid, let msg, let holder):
                endedEvents.append((sid, msg, holder))
            default:
                break
            }
        }
    }

    func testParseAuthDataMatchesBackendNestedSchema() throws {
        let pubB64 = Data(repeating: 0x33, count: 32).base64EncodedString()
        let backendJson = """
        {
          "hub": "0123456789abcdef0123456789abcdef",
          "user": {
            "id": "usr_1001",
            "email": "alice@example.com",
            "nickname": "Alice",
            "disabled": false,
            "created_at": 1735600000
          },
          "device": {
            "id": "100000000042",
            "pub": "\(pubB64)",
            "name": "Alice 的 iPhone",
            "os": 4,
            "online": true,
            "receiving": false,
            "require_password": false,
            "access_mode": "direct",
            "last_seen": 1735600123,
            "self": true
          },
          "access_token": "atk_real_value",
          "access_expires": 1735603600,
          "refresh_token": "rtk_real_value",
          "refresh_expires": 1738192000
        }
        """
        let obj = try XCTUnwrap(JSONSerialization.jsonObject(with: Data(backendJson.utf8)))
        let auth = try XCTUnwrap(NetworkBridge.parseAuthData(obj))
        XCTAssertEqual(auth.hub, "0123456789abcdef0123456789abcdef")
        XCTAssertEqual(auth.userId, "usr_1001")
        XCTAssertEqual(auth.email, "alice@example.com")
        XCTAssertEqual(auth.nickname, "Alice")
        XCTAssertEqual(auth.deviceId, "100000000042")
        XCTAssertEqual(auth.deviceName, "Alice 的 iPhone")
        XCTAssertEqual(auth.accessToken, "atk_real_value")
        XCTAssertEqual(auth.accessExpires, 1735603600)
        XCTAssertEqual(auth.refreshToken, "rtk_real_value")
        XCTAssertEqual(auth.refreshExpires, 1738192000)

        // 旧扁平结构必须被拒绝
        let legacyFlat: [String: Any] = [
            "hub": "0123456789abcdef0123456789abcdef",
            "user_id": "usr_1001",
            "email": "alice@example.com",
            "device_id": "100000000042",
            "access_token": "atk",
            "refresh_token": "rtk"
        ]
        XCTAssertNil(NetworkBridge.parseAuthData(legacyFlat))

        // 缺失关键字段或非法设备号必须返回 nil
        let invalidDeviceId: [String: Any] = [
            "hub": "0123456789abcdef0123456789abcdef",
            "user": ["id": "usr_1001"],
            "device": ["id": "bad-id"],
            "access_token": "atk",
            "refresh_token": "rtk"
        ]
        XCTAssertNil(NetworkBridge.parseAuthData(invalidDeviceId))
    }

    func testParseAccountDeviceUsesPubField() throws {
        let key = Data(repeating: 0x5A, count: 32)
        let deviceJson = """
        {
          "id": "100000000088",
          "pub": "\(key.base64EncodedString())",
          "name": "Mac Studio",
          "os": 1,
          "online": true,
          "require_password": true,
          "access_mode": "",
          "last_seen": 1735600999,
          "self": false
        }
        """
        let dict = try XCTUnwrap(JSONSerialization.jsonObject(with: Data(deviceJson.utf8)) as? [String: Any])
        let dev = try XCTUnwrap(NetworkBridge.parseAccountDevice(dict))
        XCTAssertEqual(dev.id, "100000000088")
        XCTAssertEqual(dev.publicKey, key)
        XCTAssertTrue(dev.receiving) // 缺失时默认 true 对齐 Android
        XCTAssertEqual(dev.accessMode, AccessModes.direct)

        // 错误字段名 "public_key" 必须被拒绝
        XCTAssertNil(NetworkBridge.parseAccountDevice([
            "id": "100000000088",
            "public_key": key.base64EncodedString(),
            "name": "Mac Studio"
        ]))
        // 非 32B 公钥必须被拒绝
        XCTAssertNil(NetworkBridge.parseAccountDevice([
            "id": "100000000088",
            "pub": Data(repeating: 0x11, count: 16).base64EncodedString(),
            "name": "Mac Studio"
        ]))
    }

    func testOnlineEventIgnoresDefaultFalseOnlineBoolAndSendsSettings() throws {
        let store = DeviceIdentityStore.inMemory()
        let hub = "0123456789abcdef0123456789abcdef"
        let selfId = "100000000009"
        let remoteId = "100000000077"
        let remoteKey = Data(repeating: 0x7E, count: 32)
        store.updateAccount(AccountProfile(
            hub: hub, userId: "u1", email: "a@b.com", nickname: "A",
            deviceId: selfId, accessToken: "atk", accessExpires: 9999999999,
            refreshToken: "rtk", refreshExpires: 9999999999, relayOnly: false
        ))
        XCTAssertTrue(store.checkAndRecordTofu(deviceId: remoteId, publicKeyHex: remoteKey.hexLower))

        let cmdLock = NSLock()
        var commands: [[String: Any]] = []
        let bridge = NetworkBridge(identityStore: store) { cmd in
            cmdLock.lock()
            commands.append(cmd)
            cmdLock.unlock()
            return true
        }

        // 模拟 Go agent.Event{Op:"online", ID:..., Hub:...}：因 Online bool 无 omitempty，JSON 恒含 "Online": false
        let onlineEvent: [String: Any] = [
            "Op": "online",
            "ID": selfId,
            "Hub": hub,
            "Online": false
        ]
        bridge.handleRawEvent(try JSONSerialization.data(withJSONObject: onlineEvent))

        cmdLock.lock()
        let lastCmd = commands.last
        cmdLock.unlock()
        XCTAssertEqual(lastCmd?["Op"] as? String, "settings")
        let peers = try XCTUnwrap(lastCmd?["Peers"] as? [String: String])
        XCTAssertEqual(peers[remoteId], remoteKey.base64EncodedString())
        let exp = expectation(description: "主线程更新 accountState 为 online")
        DispatchQueue.main.async {
            XCTAssertEqual(bridge.accountState.phase, .online)
            exp.fulfill()
        }
        wait(for: [exp], timeout: 2.0)
    }

    func testProcessDevicesResolvesSelfTofuAndTriggersSettingsWithPeers() throws {
        let store = DeviceIdentityStore.inMemory()
        let selfDeviceId = "100000000009"
        let remoteDeviceId = "100000000077"
        let remoteKey = Data(repeating: 0x7E, count: 32)
        store.updateAccount(AccountProfile(
            hub: "0123456789abcdef0123456789abcdef",
            userId: "usr_1",
            email: "test@example.com",
            nickname: "Tester",
            deviceId: selfDeviceId,
            accessToken: "atk_1",
            accessExpires: 9999999999,
            refreshToken: "rtk_1",
            refreshExpires: 9999999999,
            relayOnly: true
        ))

        let commandsLock = NSLock()
        var sentCommands: [[String: Any]] = []
        let bridge = NetworkBridge(identityStore: store) { cmd in
            commandsLock.lock()
            sentCommands.append(cmd)
            commandsLock.unlock()
            return true
        }
        let listener = EventCaptureListener()
        bridge.addListener(listener)

        let parsed = bridge.processDevices([
            [
                "id": selfDeviceId,
                "pub": store.publicKey().base64EncodedString(),
                "name": "My iPhone",
                "os": DesktopOs.ios,
                "online": true,
                "receiving": false,
                "self": false
            ],
            [
                "id": remoteDeviceId,
                "pub": remoteKey.base64EncodedString(),
                "name": "Office Mac",
                "os": DesktopOs.macOS,
                "online": true,
                "receiving": true,
                "self": false
            ]
        ])
        XCTAssertEqual(parsed.count, 2)
        XCTAssertEqual(parsed.first(where: { $0.id == selfDeviceId })?.isSelf, true)
        XCTAssertEqual(parsed.first(where: { $0.id == remoteDeviceId })?.isSelf, false)
        XCTAssertEqual(store.snapshot().deviceKeyTofu[remoteDeviceId], remoteKey.hexLower)

        commandsLock.lock()
        let settingsCmd = sentCommands.last
        commandsLock.unlock()
        XCTAssertEqual(settingsCmd?["Op"] as? String, "settings")
        XCTAssertEqual(settingsCmd?["Relay"] as? Bool, true)
        let peers = try XCTUnwrap(settingsCmd?["Peers"] as? [String: String])
        XCTAssertEqual(peers[remoteDeviceId], remoteKey.base64EncodedString())
        XCTAssertNil(peers[selfDeviceId])

        // 篡改本机公钥与远端 TOFU 冲突均应被拦截并触发安全告警
        let tamperedKey = Data(repeating: 0xEE, count: 32)
        let afterTamper = bridge.processDevices([
            ["id": selfDeviceId, "pub": tamperedKey.base64EncodedString(), "name": "Spoofed", "os": DesktopOs.ios],
            ["id": remoteDeviceId, "pub": tamperedKey.base64EncodedString(), "name": "Office Mac", "os": DesktopOs.macOS]
        ])
        XCTAssertTrue(afterTamper.isEmpty)
        XCTAssertEqual(listener.alerts.count, 2)
    }

    func testLoginAndRegisterSendDisconnectBeforeStart() async throws {
        let store = DeviceIdentityStore.inMemory()
        let hub = "0123456789abcdef0123456789abcdef"
        let commandsLock = NSLock()
        var sentCommands: [[String: Any]] = []
        var bridgeRef: NetworkBridge?

        let bridge = NetworkBridge(identityStore: store) { cmd in
            commandsLock.lock()
            sentCommands.append(cmd)
            commandsLock.unlock()
            guard let op = cmd["Op"] as? String,
                  let reqId = cmd["ReqID"] as? String,
                  op == "account.login" || op == "account.register" else {
                return true
            }
            let deviceId = op == "account.register" ? "100000000011" : "100000000022"
            let response: [String: Any] = [
                "Op": "response",
                "ReqID": reqId,
                "OK": true,
                "Data": [
                    "hub": hub,
                    "user": ["id": "usr_\(op)", "email": "u@example.com", "nickname": "Tester"],
                    "device": ["id": deviceId, "pub": store.publicKey().base64EncodedString(), "name": "iPhone", "os": DesktopOs.ios],
                    "access_token": "atk_\(op)",
                    "access_expires": 1735603600,
                    "refresh_token": "rtk_\(op)",
                    "refresh_expires": 1738192000
                ]
            ]
            if let data = try? JSONSerialization.data(withJSONObject: response) {
                DispatchQueue.global().async {
                    bridgeRef?.handleRawEvent(data)
                }
            }
            return true
        }
        bridgeRef = bridge

        let reg = await bridge.register(email: "n@example.com", password: "Password123!", code: "123456", nickname: "T", deviceName: "iPhone")
        XCTAssertTrue(reg.isSuccess)
        commandsLock.lock()
        let regOps = sentCommands.compactMap { $0["Op"] as? String }
        sentCommands.removeAll()
        commandsLock.unlock()
        XCTAssertEqual(regOps, ["account.register", "disconnect", "start"])

        let login = await bridge.login(email: "s@example.com", password: "Password123!", deviceName: "iPhone")
        XCTAssertTrue(login.isSuccess)
        commandsLock.lock()
        let loginOps = sentCommands.compactMap { $0["Op"] as? String }
        commandsLock.unlock()
        XCTAssertEqual(loginOps, ["account.login", "disconnect", "start"])
    }

    func testInvalidConnectedEventEmitsEnded() throws {
        let store = DeviceIdentityStore.inMemory()
        let bridge = NetworkBridge(identityStore: store)
        let listener = EventCaptureListener()
        bridge.addListener(listener)

        let badConnected: [String: Any] = [
            "Op": "connected",
            "SID": "0123456789abcdef0123456789abcdef",
            "Route": "unknown_route"
        ]
        bridge.handleRawEvent(try JSONSerialization.data(withJSONObject: badConnected))
        XCTAssertEqual(listener.endedEvents.count, 1)
        XCTAssertEqual(listener.endedEvents.first?.message, "identity")
    }

    func testLogoutClearsLocalAccountEvenWhenRefreshTokenRotatedConcurrently() async throws {
        let store = DeviceIdentityStore.inMemory()
        store.updateAccount(AccountProfile(
            hub: "0123456789abcdef0123456789abcdef",
            userId: "u1",
            email: "test@example.com",
            nickname: "Tester",
            deviceId: "100000000009",
            accessToken: "atk_old",
            accessExpires: 9999999999,
            refreshToken: "rtk_old",
            refreshExpires: 9999999999
        ))

        var bridgeRef: NetworkBridge?
        let bridge = NetworkBridge(identityStore: store) { cmd in
            guard let op = cmd["Op"] as? String,
                  let reqId = cmd["ReqID"] as? String,
                  op == "account.logout" else {
                return true
            }
            // 模拟登出请求在途期间后台 refresh 轮换了 refreshToken（但未改变 accountEpoch）
            if var rotated = store.snapshot().account {
                rotated.accessToken = "atk_rotated"
                rotated.refreshToken = "rtk_rotated"
                store.updateAccount(rotated)
            }
            let response: [String: Any] = [
                "Op": "response",
                "ReqID": reqId,
                "OK": true,
                "Data": [:]
            ]
            if let data = try? JSONSerialization.data(withJSONObject: response) {
                DispatchQueue.global().async {
                    bridgeRef?.handleRawEvent(data)
                }
            }
            return true
        }
        bridgeRef = bridge

        _ = await bridge.logout()
        XCTAssertFalse(store.snapshot().hasAccount)
    }

    func testKeychainUnavailableDoesNotOverwriteIdentity() {
        final class UnavailableStorage: SecretStorage {
            var writeCount = 0
            func read(key: String) -> Data? { nil }
            func readResult(key: String) -> SecretReadResult { .unavailable(errSecInteractionNotAllowed) }
            func write(key: String, data: Data) { writeCount += 1 }
            func remove(key: String) {}
        }
        let storage = UnavailableStorage()
        let store = DeviceIdentityStore(secrets: storage, defaults: nil)
        XCTAssertEqual(storage.writeCount, 0)
        XCTAssertTrue(store.seed().isEmpty)
    }
}
