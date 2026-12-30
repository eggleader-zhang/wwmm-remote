package agent

import (
	"bytes"
	"context"
	"crypto/ed25519"
	"crypto/rand"
	"crypto/tls"
	"crypto/x509"
	"encoding/base64"
	"encoding/binary"
	"encoding/json"
	"encoding/pem"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"net/url"
	"strings"
	"sync"
	"testing"
	"time"

	p "github.com/eggleader-zhang/wwmm-remote/network/internal/protocol"
)

// accountPeer 是账号测试使用的内存 IO，线程安全地缓存事件并支持按条件等待。
type accountPeer struct {
	*Client
	key     ed25519.PrivateKey
	mu      sync.Mutex
	events  []Event
	signal  chan struct{}
	packets chan frame
}

func newTestKey(t *testing.T) (ed25519.PublicKey, ed25519.PrivateKey) {
	t.Helper()
	pub, priv, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	return pub, priv
}

func newAccountPeer(t *testing.T, priv ed25519.PrivateKey) *accountPeer {
	t.Helper()
	d := &accountPeer{key: priv, signal: make(chan struct{}, 1), packets: make(chan frame, 256)}
	d.Client = New(d)
	d.allowLocal = true
	d.localFilter = func(ip net.IP) bool { return ip.IsLoopback() }
	ctx, cancel := context.WithCancel(t.Context())
	t.Cleanup(cancel)
	go d.Run(ctx)
	return d
}

func (d *accountPeer) Sign(data []byte) ([]byte, error) {
	return ed25519.Sign(d.key, append([]byte(p.Domain), data...)), nil
}

func (d *accountPeer) Notify(e Event) {
	d.mu.Lock()
	d.events = append(d.events, e)
	d.mu.Unlock()
	select {
	case d.signal <- struct{}{}:
	default:
	}
}

func (d *accountPeer) Deliver(sid string, k byte, data []byte) {
	if k > p.Media {
		return
	}
	select {
	case d.packets <- frame{sid: sid, channel: k, data: append([]byte(nil), data...)}:
	default:
	}
}

func (d *accountPeer) waitWhere(t *testing.T, desc string, timeout time.Duration, match func(Event) bool) Event {
	t.Helper()
	deadline := time.Now().Add(timeout)
	for {
		d.mu.Lock()
		for i, e := range d.events {
			if match(e) {
				d.events = append(d.events[:i], d.events[i+1:]...)
				d.mu.Unlock()
				return e
			}
		}
		d.mu.Unlock()
		remain := time.Until(deadline)
		if remain <= 0 {
			t.Fatalf("等待 %s 超时", desc)
		}
		timer := time.NewTimer(remain)
		select {
		case <-d.signal:
			if !timer.Stop() {
				select {
				case <-timer.C:
				default:
				}
			}
		case <-timer.C:
			t.Fatalf("等待 %s 超时", desc)
		}
	}
}

func (d *accountPeer) waitOp(t *testing.T, op string) Event {
	t.Helper()
	return d.waitWhere(t, op, 12*time.Second, func(e Event) bool { return e.Op == op })
}

func (d *accountPeer) call(t *testing.T, cmd Command) Event {
	t.Helper()
	if cmd.ReqID == "" {
		cmd.ReqID = p.Random(8)
	}
	if !d.Submit(cmd) {
		t.Fatalf("提交命令 %s 失败", cmd.Op)
	}
	return d.waitWhere(t, cmd.Op+" 响应", 15*time.Second, func(e Event) bool {
		return e.Op == "response" && e.ReqID == cmd.ReqID
	})
}

func (d *accountPeer) waitDevices(t *testing.T, desc string, match func([]p.DeviceSummary) bool) []p.DeviceSummary {
	t.Helper()
	var result []p.DeviceSummary
	d.waitWhere(t, desc, 15*time.Second, func(e Event) bool {
		if e.Op != "devices" {
			return false
		}
		var list []p.DeviceSummary
		if json.Unmarshal(e.Data, &list) != nil {
			return false
		}
		if match != nil && !match(list) {
			return false
		}
		result = list
		return true
	})
	return result
}

type accountTestServer struct {
	hub        *mockHub
	server     *httptest.Server
	root       string
	httpClient *http.Client
}

func startAccountServer(t *testing.T) *accountTestServer {
	t.Helper()
	hub := newMockHub()
	cfg, root, err := newMockTLSConfig()
	if err != nil {
		t.Fatal(err)
	}
	server := httptest.NewUnstartedServer(hub)
	server.TLS = cfg
	server.StartTLS()
	ctx, cancel := context.WithCancel(t.Context())
	go hub.Run(ctx)
	t.Cleanup(func() {
		cancel()
		server.Close()
	})
	der, err := base64.StdEncoding.DecodeString(root)
	if err != nil {
		t.Fatal(err)
	}
	cert, err := x509.ParseCertificate(der)
	if err != nil {
		t.Fatal(err)
	}
	pool := x509.NewCertPool()
	pool.AddCert(cert)
	httpClient := &http.Client{Transport: &http.Transport{
		TLSClientConfig: &tls.Config{RootCAs: pool, MinVersion: tls.VersionTLS13},
	}}
	return &accountTestServer{hub: hub, server: server, root: root, httpClient: httpClient}
}

func (s *accountTestServer) latestCode(t *testing.T, email string) string {
	t.Helper()
	normalized := strings.ToLower(strings.TrimSpace(email))
	resp, err := s.httpClient.Get(s.server.URL + "/test/code?email=" + url.QueryEscape(normalized))
	if err != nil {
		t.Fatalf("读取测试验证码失败：%v", err)
	}
	defer resp.Body.Close()
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("读取测试验证码状态异常：%d", resp.StatusCode)
	}
	var out struct {
		Code string `json:"code"`
	}
	if err := json.NewDecoder(resp.Body).Decode(&out); err != nil {
		t.Fatal(err)
	}
	if out.Code == "" {
		t.Fatal("测试验证码为空")
	}
	return out.Code
}

func useServerTLS(peer *accountPeer, srv *accountTestServer) {
	peer.testEndpoint = srv.server.URL
	peer.testCAB64 = srv.root
}

func sendCode(t *testing.T, peer *accountPeer, email, purpose string) {
	t.Helper()
	ev := peer.call(t, Command{Op: "account.sendCode", Email: email, Purpose: purpose})
	if !ev.OK {
		t.Fatalf("发送验证码失败：%s %s", ev.Code, ev.Message)
	}
}

func registerAccount(t *testing.T, peer *accountPeer, srv *accountTestServer, email, password, deviceName string, pub ed25519.PublicKey) p.AuthResponse {
	t.Helper()
	sendCode(t, peer, email, "register")
	code := srv.latestCode(t, email)
	ev := peer.call(t, Command{
		Op: "account.register", Email: email, Password: password, Code: code,
		Nickname: "测试用户", Name: deviceName, Platform: 1, Key: pub,
	})
	if !ev.OK {
		t.Fatalf("注册失败：%s %s", ev.Code, ev.Message)
	}
	var auth p.AuthResponse
	if err := json.Unmarshal(ev.Data, &auth); err != nil {
		t.Fatal(err)
	}
	if !p.ValidID(auth.Device.ID) || len(auth.AccessToken) != 64 || len(auth.RefreshToken) != 64 {
		t.Fatalf("注册响应异常：%+v", auth)
	}
	return auth
}

func loginAccount(t *testing.T, peer *accountPeer, email, password, deviceName string, pub ed25519.PublicKey) p.AuthResponse {
	t.Helper()
	ev := peer.call(t, Command{
		Op: "account.login", Email: email, Password: password,
		Name: deviceName, Platform: 1, Key: pub,
	})
	if !ev.OK {
		t.Fatalf("登录失败：%s %s", ev.Code, ev.Message)
	}
	var auth p.AuthResponse
	if err := json.Unmarshal(ev.Data, &auth); err != nil {
		t.Fatal(err)
	}
	return auth
}

func startAccountPeer(t *testing.T, peer *accountPeer, pub ed25519.PublicKey, auth p.AuthResponse, receive, relay bool) {
	t.Helper()
	if !peer.Submit(Command{
		Op: "start", Key: pub, Platform: 1, ID: auth.Device.ID, Hub: auth.Hub,
		AccessToken: auth.AccessToken, Receive: receive, Relay: relay,
	}) {
		t.Fatal("提交 start 命令失败")
	}
	ev := peer.waitWhere(t, "online", 12*time.Second, func(e Event) bool {
		return e.Op == "online" && e.ID == auth.Device.ID
	})
	if ev.Hub != auth.Hub {
		t.Fatal("online 事件 Hub 不匹配")
	}
}

func deviceBySummaryID(list []p.DeviceSummary, id string) (p.DeviceSummary, bool) {
	for _, d := range list {
		if d.ID == id {
			return d, true
		}
	}
	return p.DeviceSummary{}, false
}

func TestBuiltInCAPinning(t *testing.T) {
	srv := startAccountServer(t)
	_, priv := newTestKey(t)

	t.Run("trusted extra CA", func(t *testing.T) {
		peer := newAccountPeer(t, priv)
		useServerTLS(peer, srv)
		ev := peer.call(t, Command{Op: "account.sendCode", Email: "pin-ok@example.com", Purpose: "register"})
		if !ev.OK {
			t.Fatalf("信任匹配根 CA 仍失败：%s %s", ev.Code, ev.Message)
		}
	})

	t.Run("built-in CA injection", func(t *testing.T) {
		oldEndpoint, oldCA := builtInEndpoint, builtInCAB64
		t.Cleanup(func() {
			builtInEndpoint, builtInCAB64 = oldEndpoint, oldCA
		})
		builtInEndpoint = srv.server.URL
		builtInCAB64 = srv.root
		peer := newAccountPeer(t, priv)
		ev := peer.call(t, Command{Op: "account.sendCode", Email: "pin-builtin@example.com", Purpose: "register"})
		if !ev.OK {
			t.Fatalf("内置 CA 注入信任失败：%s %s", ev.Code, ev.Message)
		}
		// 根 CA 同时支持 PEM base64，且最低版本必须为 TLS 1.3。
		der, err := base64.StdEncoding.DecodeString(srv.root)
		if err != nil {
			t.Fatal(err)
		}
		pemB64 := base64.StdEncoding.EncodeToString(pem.EncodeToMemory(&pem.Block{Type: "CERTIFICATE", Bytes: der}))
		cfg, err := buildTLSConfig(pemB64)
		if err != nil || cfg.MinVersion != tls.VersionTLS13 || cfg.RootCAs == nil {
			t.Fatalf("PEM 根证书解析异常：%v %+v", err, cfg)
		}
		if _, err := buildTLSConfig("!!!invalid!!!"); err == nil {
			t.Fatal("非法 base64 根证书应返回错误")
		}
	})

	t.Run("untrusted CA", func(t *testing.T) {
		_, wrongRoot, err := newMockTLSConfig()
		if err != nil {
			t.Fatal(err)
		}
		peer := newAccountPeer(t, priv)
		peer.testEndpoint = srv.server.URL
		peer.testCAB64 = wrongRoot
		ev := peer.call(t, Command{Op: "account.sendCode", Email: "pin-bad@example.com", Purpose: "register"})
		if ev.OK || ev.Code != "network_error" || ev.Message != "无法连接账号服务，请检查网络" {
			t.Fatalf("未信任 CA 应返回脱敏网络错误：%+v", ev)
		}
		raw, _ := json.Marshal(ev)
		for _, secret := range []string{srv.server.URL, srv.server.Listener.Addr().String(), "127.0.0.1", "https://", "://"} {
			if strings.Contains(string(raw), secret) {
				t.Fatalf("错误事件泄露地址信息 %q：%s", secret, raw)
			}
		}
	})
}

func TestCloudStatusAndRedaction(t *testing.T) {
	oldEndpoint, oldCA := builtInEndpoint, builtInCAB64
	t.Cleanup(func() {
		builtInEndpoint, builtInCAB64 = oldEndpoint, oldCA
	})
	builtInEndpoint, builtInCAB64 = "", ""
	_, priv := newTestKey(t)
	peer := newAccountPeer(t, priv)

	ev := peer.call(t, Command{Op: "cloud.status"})
	if !ev.OK || string(ev.Data) != `{"configured":false}` {
		t.Fatalf("未配置状态异常：%+v %s", ev, ev.Data)
	}
	ev = peer.call(t, Command{Op: "account.sendCode", Email: "none@example.com", Purpose: "register"})
	if ev.OK || ev.Code != "not_configured" || ev.Message != "未配置账号服务" {
		t.Fatalf("未配置账号服务错误异常：%+v", ev)
	}

	peer.testEndpoint = "https://192.0.2.10:8443"
	ev = peer.call(t, Command{Op: "cloud.status"})
	if !ev.OK || string(ev.Data) != `{"configured":true}` {
		t.Fatalf("已配置状态异常：%+v %s", ev, ev.Data)
	}
	raw, _ := json.Marshal(ev)
	for _, secret := range []string{"192.0.2.10", "8443", "https://"} {
		if strings.Contains(string(raw), secret) {
			t.Fatalf("状态事件泄露端点信息 %q：%s", secret, raw)
		}
	}

	peer.testEndpoint = ""
	builtInEndpoint = "https://198.51.100.7:9443"
	ev = peer.call(t, Command{Op: "cloud.status"})
	if !ev.OK || string(ev.Data) != `{"configured":true}` {
		t.Fatalf("内置端点状态异常：%+v %s", ev, ev.Data)
	}
	raw, _ = json.Marshal(ev)
	for _, secret := range []string{"198.51.100.7", "9443", "https://"} {
		if strings.Contains(string(raw), secret) {
			t.Fatalf("内置端点被泄露 %q：%s", secret, raw)
		}
	}
}

func TestAccountFlowAndConcurrentCommands(t *testing.T) {
	srv := startAccountServer(t)
	pub, priv := newTestKey(t)
	peer := newAccountPeer(t, priv)
	useServerTLS(peer, srv)

	const email = "User@Example.COM"
	const normalized = "user@example.com"
	auth := registerAccount(t, peer, srv, email, "secret-pass-123", "主设备", pub)
	if auth.User.Email != normalized || !auth.Device.Self || auth.Hub != srv.hub.id {
		t.Fatalf("注册响应字段异常：%+v", auth)
	}

	ev := peer.call(t, Command{Op: "account.me", AccessToken: auth.AccessToken})
	if !ev.OK {
		t.Fatalf("获取 me 失败：%s %s", ev.Code, ev.Message)
	}
	var info p.AccountInfo
	if err := json.Unmarshal(ev.Data, &info); err != nil {
		t.Fatal(err)
	}
	if info.User.Email != normalized || info.Device.ID != auth.Device.ID {
		t.Fatalf("me 响应异常：%+v", info)
	}

	ev = peer.call(t, Command{Op: "account.refresh", RefreshToken: auth.RefreshToken})
	if !ev.OK {
		t.Fatalf("刷新令牌失败：%s %s", ev.Code, ev.Message)
	}
	var refreshed p.AuthResponse
	if err := json.Unmarshal(ev.Data, &refreshed); err != nil {
		t.Fatal(err)
	}
	if refreshed.AccessToken == auth.AccessToken || refreshed.RefreshToken == auth.RefreshToken {
		t.Fatal("刷新后令牌未轮换")
	}
	ev = peer.call(t, Command{Op: "account.me", AccessToken: auth.AccessToken})
	if ev.OK || ev.Code != "invalid_token" {
		t.Fatalf("旧 access_token 应失效：%+v", ev)
	}

	ev = peer.call(t, Command{Op: "account.logout", AccessToken: refreshed.AccessToken})
	if !ev.OK {
		t.Fatalf("退出登录失败：%s %s", ev.Code, ev.Message)
	}

	sendCode(t, peer, email, "reset_password")
	resetCode := srv.latestCode(t, email)
	ev = peer.call(t, Command{Op: "account.resetPassword", Email: email, Code: resetCode, NewPassword: "new-pass-456"})
	if !ev.OK {
		t.Fatalf("重置密码失败：%s %s", ev.Code, ev.Message)
	}

	// 旧密码应被拒绝，且错误响应不得泄露地址。
	ev = peer.call(t, Command{Op: "account.login", Email: email, Password: "secret-pass-123", Name: "主设备", Platform: 1, Key: pub})
	if ev.OK || ev.Code != "invalid_credentials" || ev.Message != "邮箱或密码错误" {
		t.Fatalf("旧密码登录错误响应异常：%+v", ev)
	}
	raw, _ := json.Marshal(ev)
	if strings.Contains(string(raw), srv.server.URL) || strings.Contains(string(raw), "127.0.0.1") {
		t.Fatalf("登录错误泄露端点信息：%s", raw)
	}

	login := loginAccount(t, peer, email, "new-pass-456", "主设备", pub)
	if login.User.ID != auth.User.ID || login.Device.ID != auth.Device.ID {
		t.Fatalf("重新登录复用身份异常：%+v", login)
	}

	// 并发发起账号命令，验证 ReqID 响应匹配与并发签名安全。
	const concurrent = 6
	cmds := make([]Command, concurrent)
	for i := range cmds {
		cmds[i] = Command{
			Op: "account.login", ReqID: fmt.Sprintf("concurrent-%d-%s", i, p.Random(4)),
			Email: email, Password: "new-pass-456", Name: fmt.Sprintf("并发设备-%d", i), Platform: 1, Key: pub,
		}
		if !peer.Submit(cmds[i]) {
			t.Fatal("提交并发登录命令失败")
		}
	}
	for _, cmd := range cmds {
		reqID := cmd.ReqID
		ev := peer.waitWhere(t, "并发登录响应 "+reqID, 15*time.Second, func(e Event) bool {
			return e.Op == "response" && e.ReqID == reqID
		})
		if !ev.OK {
			t.Fatalf("并发登录失败：%s %s", ev.Code, ev.Message)
		}
	}
}

// TestAccountAndroidPlatform 验证平台号 3（Android）可以正常注册、登录并启动信令连接。
func TestAccountAndroidPlatform(t *testing.T) {
	srv := startAccountServer(t)
	const email = "android-platform@example.com"
	const password = "android-pass-123"
	pub, priv := newTestKey(t)
	peer := newAccountPeer(t, priv)
	useServerTLS(peer, srv)

	sendCode(t, peer, email, "register")
	code := srv.latestCode(t, email)
	ev := peer.call(t, Command{
		Op: "account.register", Email: email, Password: password, Code: code,
		Nickname: "安卓用户", Name: "Android 手机", Platform: 3, Key: pub,
	})
	if !ev.OK {
		t.Fatalf("Android 平台注册失败：%s %s", ev.Code, ev.Message)
	}
	var auth p.AuthResponse
	if err := json.Unmarshal(ev.Data, &auth); err != nil {
		t.Fatal(err)
	}
	if auth.Device.OS != 3 {
		t.Fatalf("注册响应平台号异常：%d", auth.Device.OS)
	}

	ev = peer.call(t, Command{
		Op: "account.login", Email: email, Password: password,
		Name: "Android 手机", Platform: 3, Key: pub,
	})
	if !ev.OK {
		t.Fatalf("Android 平台登录失败：%s %s", ev.Code, ev.Message)
	}
	var login p.AuthResponse
	if err := json.Unmarshal(ev.Data, &login); err != nil {
		t.Fatal(err)
	}
	if login.Device.OS != 3 || login.Device.ID != auth.Device.ID {
		t.Fatalf("登录响应平台号或设备身份异常：%+v", login.Device)
	}

	// start 校验同样应接受 Android 平台号并正常返回在线事件。
	if !peer.Submit(Command{
		Op: "start", Key: pub, Platform: 3, ID: login.Device.ID, Hub: login.Hub,
		AccessToken: login.AccessToken, Receive: true, Relay: false,
	}) {
		t.Fatal("提交 Android 平台 start 命令失败")
	}
	online := peer.waitWhere(t, "Android 平台设备上线", 12*time.Second, func(e Event) bool {
		return e.Op == "online" && e.ID == login.Device.ID
	})
	if online.Hub != login.Hub {
		t.Fatalf("online 事件 Hub 不匹配：%+v", online)
	}
}

// TestAccountIOSPlatform 验证平台号 4（iOS）可以正常注册、登录、保持仅主控并启动信令连接。
func TestAccountIOSPlatform(t *testing.T) {
	srv := startAccountServer(t)
	const email = "ios-platform@example.com"
	const password = "ios-pass-123"
	pub, priv := newTestKey(t)
	peer := newAccountPeer(t, priv)
	useServerTLS(peer, srv)

	sendCode(t, peer, email, "register")
	code := srv.latestCode(t, email)
	ev := peer.call(t, Command{
		Op: "account.register", Email: email, Password: password, Code: code,
		Nickname: "iOS 用户", Name: "iPhone Duo", Platform: 4, Key: pub,
	})
	if !ev.OK {
		t.Fatalf("iOS 平台注册失败：%s %s", ev.Code, ev.Message)
	}
	var auth p.AuthResponse
	if err := json.Unmarshal(ev.Data, &auth); err != nil {
		t.Fatal(err)
	}
	if auth.Device.OS != 4 || auth.Device.Receiving {
		t.Fatalf("iOS 注册应返回 os=4 且 receiving=false，实际 %+v", auth.Device)
	}

	ev = peer.call(t, Command{
		Op: "account.login", Email: email, Password: password,
		Name: "iPad Pro", Platform: 4, Key: pub,
	})
	if !ev.OK {
		t.Fatalf("iOS 平台登录失败：%s %s", ev.Code, ev.Message)
	}
	var login p.AuthResponse
	if err := json.Unmarshal(ev.Data, &login); err != nil {
		t.Fatal(err)
	}
	if login.Device.OS != 4 || login.Device.ID != auth.Device.ID || login.Device.Receiving {
		t.Fatalf("iOS 登录响应异常：%+v", login.Device)
	}

	if !peer.Submit(Command{
		Op: "start", Key: pub, Platform: 4, ID: login.Device.ID, Hub: login.Hub,
		AccessToken: login.AccessToken, Receive: false, Relay: false,
	}) {
		t.Fatal("提交 iOS 平台 start 命令失败")
	}
	online := peer.waitWhere(t, "iOS 平台设备上线", 12*time.Second, func(e Event) bool {
		return e.Op == "online" && e.ID == login.Device.ID
	})
	if online.Hub != login.Hub {
		t.Fatalf("online 事件 Hub 不匹配：%+v", online)
	}
}

// TestAccountDeleteAccount 验证永久注销账号命令的错误密码保留与成功清理闭环。
func TestAccountDeleteAccount(t *testing.T) {
	srv := startAccountServer(t)
	const email = "delete-client@example.com"
	const password = "delete-pass-123"
	pub, priv := newTestKey(t)
	peer := newAccountPeer(t, priv)
	useServerTLS(peer, srv)

	auth := registerAccount(t, peer, srv, email, password, "待注销设备", pub)
	if !peer.Submit(Command{
		Op: "start", Key: pub, Platform: 1, ID: auth.Device.ID, Hub: auth.Hub,
		AccessToken: auth.AccessToken, Receive: true, Relay: false,
	}) {
		t.Fatal("提交 start 失败")
	}
	peer.waitWhere(t, "设备上线", 12*time.Second, func(e Event) bool {
		return e.Op == "online" && e.ID == auth.Device.ID
	})

	// 错误密码应返回 invalid_password 且保持登录态有效。
	ev := peer.call(t, Command{Op: "account.deleteAccount", AccessToken: auth.AccessToken, Password: "wrong-password"})
	if ev.OK || ev.Code != "invalid_password" {
		t.Fatalf("错误密码注销应返回 invalid_password，实际 %+v", ev)
	}
	me := peer.call(t, Command{Op: "account.me", AccessToken: auth.AccessToken})
	if !me.OK {
		t.Fatalf("密码错误时会话不应失效：%+v", me)
	}

	// 正确密码注销成功后应收到 revoked 且旧令牌失效，原邮箱可重新注册。
	ev = peer.call(t, Command{Op: "account.deleteAccount", AccessToken: auth.AccessToken, Password: password})
	if !ev.OK {
		t.Fatalf("正确密码注销应成功：%+v", ev)
	}
	peer.waitWhere(t, "注销后收到 revoked", 12*time.Second, func(e Event) bool {
		return e.Op == "error" && e.Message == "revoked"
	})
	me = peer.call(t, Command{Op: "account.me", AccessToken: auth.AccessToken})
	if me.OK {
		t.Fatalf("注销后原 access token 应已失效：%+v", me)
	}
	_ = registerAccount(t, peer, srv, email, "new-pass-456", "重新注册设备", pub)
}

func setupTwoAccountPeers(t *testing.T, srv *accountTestServer, email, password, nameA, nameB string, start, relay bool) (*accountPeer, *accountPeer, ed25519.PublicKey, ed25519.PublicKey, p.AuthResponse, p.AuthResponse) {
	t.Helper()
	pubA, privA := newTestKey(t)
	pubB, privB := newTestKey(t)
	a := newAccountPeer(t, privA)
	b := newAccountPeer(t, privB)
	useServerTLS(a, srv)
	useServerTLS(b, srv)
	authA := registerAccount(t, a, srv, email, password, nameA, pubA)
	authB := loginAccount(t, b, email, password, nameB, pubB)
	if start {
		startAccountPeer(t, a, pubA, authA, true, relay)
		startAccountPeer(t, b, pubB, authB, true, relay)
		check := func(list []p.DeviceSummary) bool {
			da, okA := deviceBySummaryID(list, authA.Device.ID)
			db, okB := deviceBySummaryID(list, authB.Device.ID)
			return okA && okB && da.Online && db.Online
		}
		a.waitDevices(t, "A 双设备在线", check)
		b.waitDevices(t, "B 双设备在线", check)
	}
	return a, b, pubA, pubB, authA, authB
}

func TestAccountPresenceDoesNotOverrideReceivingDisabled(t *testing.T) {
	// 直接驱动事件循环的两个处理函数，固定目录快照和旧 presence 回包的到达顺序。
	peer := &accountPeer{signal: make(chan struct{}, 1)}
	a := New(peer)
	a.accountMode = true
	device := p.DeviceSummary{ID: "123456789012", Pub: bytes.Repeat([]byte{1}, 32), Online: true, Receiving: false}
	body, err := json.Marshal([]p.DeviceSummary{device})
	if err != nil {
		t.Fatal(err)
	}
	a.handle(p.Envelope{Message: p.Message{Op: "devices", Body: string(body)}})
	if len(a.pendingPresence) != 0 {
		t.Error("账号目录已包含在线状态，不应再发旧模式的可接收性查询")
	}
	presence := p.Envelope{Message: p.Message{Op: "presence", To: device.ID}}
	a.handle(presence)
	if len(peer.events) != 1 || peer.events[0].Op != "devices" {
		t.Fatal("迟到的不可接收通知不应把在线设备标为离线")
	}

	// 切换回旧接入码模式后，在线探测和结果投递仍按原协议执行。
	a.shutdown()
	a.config.Peers = map[string][]byte{device.ID: device.Pub}
	a.refresh()
	a.handle(presence)
	if len(a.pendingPresence) != 1 || len(peer.events) != 2 || peer.events[1].Op != "presence" || peer.events[1].Online {
		t.Fatal("旧模式的可接收性查询失效")
	}
}

func TestAccountDevicesBroadcastAndDisconnect(t *testing.T) {
	srv := startAccountServer(t)
	a, b, _, _, authA, authB := setupTwoAccountPeers(t, srv, "broadcast@example.com", "broadcast-pass-123", "A 设备", "B 设备", true, false)

	// 一方修改 settings.access_mode，双方都应实时收到 devices 广播且字段同步。
	a.Submit(Command{Op: "settings", Receive: true, Relay: false, AccessMode: p.AccessFixedPassword})
	checkMode := func(list []p.DeviceSummary) bool {
		d, ok := deviceBySummaryID(list, authA.Device.ID)
		return ok && d.AccessMode == p.AccessFixedPassword && d.RequirePassword
	}
	a.waitDevices(t, "A 收到 access_mode 广播", checkMode)
	b.waitDevices(t, "B 收到 access_mode 广播", checkMode)

	// 账号 PATCH 接口修改设备名称、接收开关与访问模式，并广播给所有在线设备。
	receiving := false
	ev := b.call(t, Command{
		Op: "account.patchDevice", AccessToken: authB.AccessToken,
		DeviceID: authA.Device.ID, Name: "A 改名设备", Receiving: &receiving, AccessMode: p.AccessOneTimePassword,
	})
	if !ev.OK {
		t.Fatalf("修改设备失败：%s %s", ev.Code, ev.Message)
	}
	var patched p.DeviceSummary
	if err := json.Unmarshal(ev.Data, &patched); err != nil {
		t.Fatal(err)
	}
	if patched.ID != authA.Device.ID || patched.Name != "A 改名设备" || patched.Receiving || patched.AccessMode != p.AccessOneTimePassword || !patched.RequirePassword {
		t.Fatalf("PATCH 响应异常：%+v", patched)
	}
	checkPatched := func(list []p.DeviceSummary) bool {
		d, ok := deviceBySummaryID(list, authA.Device.ID)
		return ok && d.Name == "A 改名设备" && d.Online && !d.Receiving && d.AccessMode == p.AccessOneTimePassword && d.RequirePassword
	}
	a.waitDevices(t, "A 收到 patch 广播", checkPatched)
	b.waitDevices(t, "B 收到 patch 广播", checkPatched)

	// 设备显式 disconnect 后，同账号另一台设备实时收到离线快照；重复 disconnect 幂等。
	a.Submit(Command{Op: "disconnect"})
	a.Submit(Command{Op: "disconnect"})
	b.waitDevices(t, "B 收到离线广播", func(list []p.DeviceSummary) bool {
		d, ok := deviceBySummaryID(list, authA.Device.ID)
		return ok && !d.Online
	})

	// 未授权调用 PATCH 返回统一 JSON 错误码。
	ev = b.call(t, Command{Op: "account.patchDevice", AccessToken: "deadbeef", DeviceID: authA.Device.ID, Name: "越权"})
	if ev.OK || ev.Code != "invalid_token" {
		t.Fatalf("无效令牌错误异常：%+v", ev)
	}
}

func TestAccountP2PAndRelay(t *testing.T) {
	for _, mode := range []string{"direct", "relay"} {
		t.Run(mode, func(t *testing.T) {
			srv := startAccountServer(t)
			relay := mode == "relay"
			a, b, _, _, authA, authB := setupTwoAccountPeers(t, srv, "connect@example.com", "connect-pass-123", "直连-A", "直连-B", true, relay)

			// 同账号设备无需手工传入 Peers，设备目录广播即可直接拨号。
			sid := p.Random(16)
			a.Submit(Command{Op: "dial", SID: sid, Kind: "control", ID: authB.Device.ID})
			inv := b.waitWhere(t, "invite", 12*time.Second, func(e Event) bool {
				return e.Op == "invite" && e.SID == sid
			})
			if !inv.Host || inv.ID != authA.Device.ID {
				t.Fatalf("邀请事件异常：%+v", inv)
			}
			b.Submit(Command{Op: "allow", SID: sid})
			ca := a.waitWhere(t, "A connected", 12*time.Second, func(e Event) bool {
				return e.Op == "connected" && e.SID == sid
			})
			cb := b.waitWhere(t, "B connected", 12*time.Second, func(e Event) bool {
				return e.Op == "connected" && e.SID == sid
			})
			if ca.Route != mode || cb.Route != mode || !bytes.Equal(ca.Digest, cb.Digest) || len(ca.Digest) != 32 {
				t.Fatalf("连接路径或摘要异常：%s %s", ca.Route, cb.Route)
			}
			for k := p.Control; k <= p.Media; k++ {
				for _, pair := range [][2]*accountPeer{{a, b}, {b, a}} {
					raw := []byte{0, k, 9, 8, 7}
					pair[0].Write(sid, k, raw)
					select {
					case f := <-pair[1].packets:
						if f.sid != sid || f.channel != k || !bytes.Equal(f.data, raw) {
							t.Fatalf("通道 %d 数据不匹配", k)
						}
					case <-time.After(4 * time.Second):
						t.Fatalf("通道 %d 未收到数据", k)
					}
				}
			}
			if relay && srv.hub.Forwarded() == 0 {
				t.Fatal("relay 模式未经过中继")
			}
			if !relay && srv.hub.Forwarded() != 0 {
				t.Fatal("direct 模式不应经过中继")
			}
			a.Submit(Command{Op: "stop", SID: sid})
			a.waitWhere(t, "A ended", 12*time.Second, func(e Event) bool { return e.Op == "ended" && e.SID == sid })
			ended := b.waitWhere(t, "B ended", 12*time.Second, func(e Event) bool { return e.Op == "ended" && e.SID == sid })
			if ended.Message != "closed" {
				t.Fatalf("对端结束原因异常：%s", ended.Message)
			}
			_ = authA
		})
	}
}

func TestLogoutDisconnectAndSwitchAccount(t *testing.T) {
	srv := startAccountServer(t)
	pub, priv := newTestKey(t)
	peer := newAccountPeer(t, priv)
	useServerTLS(peer, srv)

	authA := registerAccount(t, peer, srv, "switch-a@example.com", "switch-pass-a", "切号设备", pub)
	startAccountPeer(t, peer, pub, authA, true, false)

	ev := peer.call(t, Command{Op: "account.logout", AccessToken: authA.AccessToken})
	if !ev.OK {
		t.Fatalf("退出登录失败：%s %s", ev.Code, ev.Message)
	}
	peer.Submit(Command{Op: "disconnect"})
	peer.Submit(Command{Op: "disconnect"})

	// 另一账号使用同一设备公钥重新注册并启动，验证 disconnect 后无需重启进程即可切换。
	authB := registerAccount(t, peer, srv, "switch-b@example.com", "switch-pass-b", "切号设备", pub)
	startAccountPeer(t, peer, pub, authB, true, false)
	ev = peer.call(t, Command{Op: "account.me", AccessToken: authB.AccessToken})
	if !ev.OK {
		t.Fatalf("切换账号后 me 失败：%s %s", ev.Code, ev.Message)
	}
	var info p.AccountInfo
	if err := json.Unmarshal(ev.Data, &info); err != nil {
		t.Fatal(err)
	}
	if info.User.Email != "switch-b@example.com" || info.Device.ID != authB.Device.ID {
		t.Fatalf("切换账号后身份异常：%+v", info)
	}
	// 旧账号令牌在换绑后应失效。
	ev = peer.call(t, Command{Op: "account.me", AccessToken: authA.AccessToken})
	if ev.OK {
		t.Fatal("旧账号令牌不应继续有效")
	}
	peer.Submit(Command{Op: "disconnect"})
}

func TestPipeSignConcurrent(t *testing.T) {
	inR, inW := io.Pipe()
	outR, outW := io.Pipe()
	pipe := &Pipe{In: inR, Out: outW}
	runDone := make(chan error, 1)
	go func() { runDone <- pipe.Run() }()
	responderDone := make(chan struct{})
	go func() {
		defer close(responderDone)
		defer inW.Close()
		for {
			var n uint32
			if err := binary.Read(outR, binary.BigEndian, &n); err != nil {
				return
			}
			if n < 1 || n > 1<<20 {
				return
			}
			body := make([]byte, n)
			if _, err := io.ReadFull(outR, body); err != nil {
				return
			}
			if body[0] != 0 {
				continue
			}
			var ev Event
			if json.Unmarshal(body[1:], &ev) != nil {
				return
			}
			if ev.Op != "sign" {
				continue
			}
			sig := bytes.Repeat(ev.Digest, 2)
			raw, _ := json.Marshal(Command{Op: "signed", Digest: ev.Digest, Signature: sig})
			frame := make([]byte, 5+len(raw))
			binary.BigEndian.PutUint32(frame, uint32(1+len(raw)))
			frame[4] = 0
			copy(frame[5:], raw)
			if _, err := inW.Write(frame); err != nil {
				return
			}
		}
	}()

	const count = 24
	var wg sync.WaitGroup
	errs := make(chan error, count)
	for i := 0; i < count; i++ {
		digest := p.Hash([]byte(fmt.Sprintf("并发签名-%d", i)))
		wg.Add(1)
		go func(digest []byte) {
			defer wg.Done()
			sig, err := pipe.Sign(digest)
			if err != nil {
				errs <- err
				return
			}
			if !bytes.Equal(sig, bytes.Repeat(digest, 2)) {
				errs <- fmt.Errorf("并发签名响应错配")
			}
		}(digest)
	}
	wg.Wait()
	close(errs)
	for err := range errs {
		t.Fatal(err)
	}
	// 关闭输出管道让应答协程退出并关闭输入写端，确保 Pipe.Run 结束且无遗留协程。
	_ = outW.Close()
	select {
	case <-runDone:
	case <-time.After(3 * time.Second):
		t.Fatal("Pipe.Run 未退出")
	}
	select {
	case <-responderDone:
	case <-time.After(3 * time.Second):
		t.Fatal("签名应答协程未退出")
	}
	_ = outR.Close()
	_ = inR.Close()
}

// fetchAuthChallenge 直接请求 mockHub 的账号 challenge，供绕过客户端的伪造请求用例使用。
func fetchAuthChallenge(t *testing.T, srv *accountTestServer) p.Message {
	t.Helper()
	resp, err := srv.httpClient.Get(srv.server.URL + "/v1/auth/challenge")
	if err != nil {
		t.Fatalf("获取 challenge 失败：%v", err)
	}
	defer resp.Body.Close()
	if resp.StatusCode != http.StatusOK {
		t.Fatalf("获取 challenge 状态异常：%d", resp.StatusCode)
	}
	var ch p.Message
	if err := json.NewDecoder(resp.Body).Decode(&ch); err != nil {
		t.Fatal(err)
	}
	return ch
}

// postBindRequest 直接向 mockHub 提交携带绑定证明的注册或登录请求，返回状态码与错误体。
func postBindRequest(t *testing.T, srv *accountTestServer, path, email string, proof p.Message) (int, cloudErrorBody) {
	t.Helper()
	body := map[string]any{
		"email":    email,
		"password": "secret-pass-123",
		"device": map[string]any{
			"name":  "时钟测试设备",
			"os":    1,
			"proof": proof,
		},
	}
	if path == "/v1/auth/register" {
		body["code"] = "123456"
		body["nickname"] = "测试用户"
	}
	raw, err := json.Marshal(body)
	if err != nil {
		t.Fatal(err)
	}
	resp, err := srv.httpClient.Post(srv.server.URL+path, "application/json", bytes.NewReader(raw))
	if err != nil {
		t.Fatalf("提交绑定请求失败：%v", err)
	}
	defer resp.Body.Close()
	var apiErr cloudErrorBody
	if err := json.NewDecoder(resp.Body).Decode(&apiErr); err != nil {
		t.Fatal(err)
	}
	return resp.StatusCode, apiErr
}

// TestAccountClockSkewDetection 验证本机时间比服务端慢或快 45 秒时，注册与登录均返回时钟偏差提示。
func TestAccountClockSkewDetection(t *testing.T) {
	srv := startAccountServer(t)
	const password = "secret-pass-123"
	cases := []struct {
		name   string
		offset time.Duration
	}{
		{"本机时间慢 45 秒", -45 * time.Second},
		{"本机时间快 45 秒", 45 * time.Second},
	}
	for i, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			pub, priv := newTestKey(t)
			peer := newAccountPeer(t, priv)
			useServerTLS(peer, srv)
			email := fmt.Sprintf("clock-skew-%d@example.com", i)

			sendCode(t, peer, email, "register")
			code := srv.latestCode(t, email)
			register := Command{
				Op: "account.register", Email: email, Password: password, Code: code,
				Nickname: "测试用户", Name: "时钟测试设备", Platform: 1, Key: pub,
			}

			// 注入本机时钟偏差：注册请求应在客户端被提前拦截，不依赖服务端签名校验。
			peer.now = func() time.Time { return time.Now().Add(tc.offset) }
			ev := peer.call(t, register)
			if ev.OK || ev.Code != "clock_skew" || ev.Message != clockSkewMessage {
				t.Fatalf("时钟偏差注册响应异常：%+v", ev)
			}

			// 恢复本机时钟后注册成功，供后续登录用例使用。
			peer.now = nil
			ev = peer.call(t, register)
			if !ev.OK {
				t.Fatalf("恢复时间后注册失败：%s %s", ev.Code, ev.Message)
			}

			login := Command{
				Op: "account.login", Email: email, Password: password,
				Name: "时钟测试设备", Platform: 1, Key: pub,
			}
			peer.now = func() time.Time { return time.Now().Add(tc.offset) }
			ev = peer.call(t, login)
			if ev.OK || ev.Code != "clock_skew" || ev.Message != clockSkewMessage {
				t.Fatalf("时钟偏差登录响应异常：%+v", ev)
			}

			// 恢复本机时钟后登录成功。
			peer.now = nil
			ev = peer.call(t, login)
			if !ev.OK {
				t.Fatalf("恢复时间后登录失败：%s %s", ev.Code, ev.Message)
			}
		})
	}
}

// TestMockHubRejectsOutOfWindowProof 验证签名合法但 Expires 超出有效窗口时，注册与登录返回 403 与 clock_skew。
func TestMockHubRejectsOutOfWindowProof(t *testing.T) {
	srv := startAccountServer(t)
	const email = "out-of-window@example.com"
	pub, priv := newTestKey(t)
	for _, tc := range []struct {
		name string
		path string
	}{
		{"注册", "/v1/auth/register"},
		{"登录", "/v1/auth/login"},
	} {
		t.Run(tc.name, func(t *testing.T) {
			ch := fetchAuthChallenge(t, srv)
			if ch.Op != "challenge" || ch.Hub != srv.hub.id || len(ch.Nonce) != 48 || ch.Expires <= 0 {
				t.Fatalf("challenge 响应异常：%+v", ch)
			}
			// 使用真实时间之外的过期值，签名本身仍然合法。
			proof := p.Message{
				Op:       "bind",
				Hub:      ch.Hub,
				Key:      pub,
				Peer:     p.Hash([]byte(email)),
				Platform: 1,
				Nonce:    ch.Nonce,
				Expires:  time.Now().Add(5 * time.Minute).Unix(),
			}
			proof.Signature = ed25519.Sign(priv, append([]byte(p.Domain), proof.Digest()...))

			status, apiErr := postBindRequest(t, srv, tc.path, email, proof)
			if status != http.StatusForbidden {
				t.Fatalf("超窗证明应返回 403，实际为 %d", status)
			}
			if apiErr.Code != "clock_skew" || apiErr.Error != clockSkewMessage {
				t.Fatalf("超窗证明错误响应异常：%+v", apiErr)
			}
		})
	}
}
