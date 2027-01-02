package agent

import (
	"bytes"
	"context"
	"crypto/tls"
	"crypto/x509"
	"encoding/json"
	"errors"
	"io"
	"net"
	"net/http"
	"net/url"
	"strings"
	"sync"
	"sync/atomic"
	"time"
	"unicode"
	"unicode/utf8"

	"github.com/coder/websocket"
	"github.com/coder/websocket/wsjson"
	p "github.com/eggleader-zhang/wwmm-remote/network/internal/protocol"
)

const pendingInviteTimeout = 12 * time.Second

type signal struct {
	source *websocket.Conn
	p.Envelope
	err error
}
type Client struct {
	io                         IO
	http                       *http.Client
	baseTransport              *http.Transport
	tlsMu                      sync.Mutex
	tlsErr                     error
	tlsApplied                 string
	tlsClient                  *http.Client
	ctx                        context.Context
	config                     Command
	commands                   chan Command
	signals                    chan signal
	results                    chan result
	ws       *websocket.Conn
	wsCancel context.CancelFunc
	current  atomic.Pointer[call]
	callsMu  sync.RWMutex
	calls    map[string]*call
	seen     map[string]time.Time
	pendingPresence            []string
	presenceAt                 time.Time
	retry, heartbeat, lastSeen time.Time
	backoff                    time.Duration
	localFilter                func(net.IP) bool
	allowLocal                 bool // 仅由同包的离线测试设置，进程命令不提供绕过地址检查的选项。
	stun                       string

	// 抢占邀请只由主事件循环维护，宿主停止旧会话后才能放行。
	pendingInvite         *p.Message
	pendingInviteDeadline time.Time

	// 以下连接状态供中继等后台协程安全读取，避免与主事件循环写配置产生数据竞争。
	stateMu      sync.RWMutex
	baseURL      string
	stateAccount bool
	stateToken   string

	// 账号模式状态仅由主事件循环维护。
	accountMode  bool
	accountPeers map[string][]byte

	// 仅由同包单元测试与测试夹具注入，生产进程命令无法设置这些字段。
	testEndpoint string
	testCAB64    string
	now          func() time.Time // 仅由同包单元测试注入，用于模拟本机时钟偏差。
}

// nowTime 返回当前时间，测试注入 now 时优先使用注入值。
func (a *Client) nowTime() time.Time {
	if a != nil && a.now != nil {
		return a.now()
	}
	return time.Now()
}

func New(h IO) *Client {
	cfg, err := buildTLSConfig("")
	if err != nil {
		// 内置根证书损坏时拒绝信任任何系统根证书，具体请求返回统一脱敏网络错误。
		cfg = &tls.Config{MinVersion: tls.VersionTLS13, RootCAs: x509.NewCertPool()}
	}
	baseTransport := &http.Transport{
		TLSClientConfig:       cfg,
		TLSHandshakeTimeout:   6 * time.Second,
		ResponseHeaderTimeout: 6 * time.Second,
		IdleConnTimeout:       30 * time.Second,
	}
	httpClient := &http.Client{
		Transport: baseTransport,
		CheckRedirect: func(*http.Request, []*http.Request) error {
			return http.ErrUseLastResponse
		},
	}
	return &Client{
		io:            h,
		http:          httpClient,
		baseTransport: baseTransport,
		tlsErr:        err,
		commands:      make(chan Command, 64),
		signals:       make(chan signal, 64),
		results:       make(chan result, 32),
		calls:         map[string]*call{},
		seen:          map[string]time.Time{},
		accountPeers:  map[string][]byte{},
	}
}

// cleanPort 清洗固定端口配置：合法范围为 1024..65535，其余值一律视为未启用。
func cleanPort(port int) int {
	if port < 1024 || port > 65535 {
		return 0
	}
	return port
}

// cleanPublicHost 清洗自定义公网主机名：仅去除首尾空白，超长或含空白/控制字符时清空。
func cleanPublicHost(host string) string {
	host = strings.TrimSpace(host)
	if host == "" || len(host) > 253 {
		return ""
	}
	for _, r := range host {
		if unicode.IsSpace(r) || unicode.IsControl(r) {
			return ""
		}
	}
	return host
}
func (a *Client) Submit(c Command) bool {
	select {
	case a.commands <- c:
		return true
	default:
		return false
	}
}
func (a *Client) syncCurrentLocked() {
	var picked *call
	for _, c := range a.calls {
		if c.host || c.invite.Kind == "pair" {
			picked = c
			break
		}
		if picked == nil {
			picked = c
		}
	}
	a.current.Store(picked)
}
func (a *Client) addCall(c *call) {
	a.callsMu.Lock()
	if a.calls == nil {
		a.calls = map[string]*call{}
	}
	a.calls[c.invite.SID] = c
	a.syncCurrentLocked()
	a.callsMu.Unlock()
}
func (a *Client) getCall(sid string) *call {
	a.callsMu.RLock()
	c := a.calls[sid]
	a.callsMu.RUnlock()
	return c
}
func (a *Client) hasCall(c *call) bool {
	if c == nil {
		return false
	}
	a.callsMu.RLock()
	ok := a.calls[c.invite.SID] == c
	a.callsMu.RUnlock()
	return ok
}
func (a *Client) removeCall(sid string) *call {
	a.callsMu.Lock()
	c := a.calls[sid]
	if c != nil {
		delete(a.calls, sid)
		a.syncCurrentLocked()
	}
	a.callsMu.Unlock()
	return c
}
func (a *Client) callSnapshot() []*call {
	a.callsMu.RLock()
	list := make([]*call, 0, len(a.calls))
	for _, c := range a.calls {
		list = append(list, c)
	}
	a.callsMu.RUnlock()
	return list
}
func (a *Client) hostOrPairCall() *call {
	a.callsMu.RLock()
	defer a.callsMu.RUnlock()
	for _, c := range a.calls {
		if c.host || c.invite.Kind == "pair" {
			return c
		}
	}
	return nil
}
func (a *Client) hasPairCall() bool {
	a.callsMu.RLock()
	defer a.callsMu.RUnlock()
	for _, c := range a.calls {
		if c.invite.Kind == "pair" {
			return true
		}
	}
	return false
}
func (a *Client) hasNegotiatingCall() bool {
	a.callsMu.RLock()
	defer a.callsMu.RUnlock()
	for _, c := range a.calls {
		if !c.active {
			return true
		}
	}
	return false
}
func (a *Client) hasOutboundPeer(id string) bool {
	a.callsMu.RLock()
	defer a.callsMu.RUnlock()
	for _, c := range a.calls {
		if !c.host && c.other == id {
			return true
		}
	}
	return false
}
func (a *Client) Write(sid string, k byte, data []byte) {
	if k < p.Control || k > p.Media {
		return
	}
	if c := a.getCall(sid); c != nil {
		c.enqueue(k, data)
	}
}
func (a *Client) Run(ctx context.Context) {
	a.ctx = ctx
	tick := time.NewTicker(100 * time.Millisecond)
	defer tick.Stop()
	defer func() {
		for _, c := range a.callSnapshot() {
			c.cancel()
		}
		if a.wsCancel != nil {
			a.wsCancel()
		}
		if a.ws != nil {
			a.ws.CloseNow()
		}
		a.http.CloseIdleConnections()
		a.tlsMu.Lock()
		if a.tlsClient != nil && a.tlsClient != a.http {
			a.tlsClient.CloseIdleConnections()
		}
		a.tlsMu.Unlock()
	}()
	for {
		select {
		case <-ctx.Done():
			return
		case m := <-a.commands:
			a.command(m)
		case s := <-a.signals:
			if a.ws != s.source {
				continue
			}
			if s.err != nil {
				a.disconnect(s.err)
				continue
			}
			a.lastSeen = time.Now()
			a.handle(s.Envelope)
		case ev := <-a.results:
			if a.hasCall(ev.c) {
				a.result(ev)
			}
		case now := <-tick.C:
			a.tick(now)
		}
	}
}
func (a *Client) tick(now time.Time) {
	if a.pendingInvite != nil && !now.Before(a.pendingInviteDeadline) {
		a.rejectPending("")
	}
	for _, c := range a.callSnapshot() {
		if !c.lostAt.IsZero() {
			if now.After(c.lostAt) {
				a.finishCall(c, "transport", true)
			}
		} else if !c.active {
			if now.After(c.deadline) {
				a.finishCall(c, "timeout", true)
			} else if !c.host && c.trying && !c.committed && now.After(c.directUntil) {
				a.commit(c, false)
			}
		}
	}
	if a.ws == nil {
		if a.config.ID != "" && !a.retry.IsZero() && now.After(a.retry) {
			a.connect()
		}
		return
	}
	// 单次只签一个在线查询。128 台设备也能在下一次心跳前完成，且不会阻塞协商。
	if len(a.pendingPresence) != 0 && !now.Before(a.presenceAt) {
		id := a.pendingPresence[0]
		a.pendingPresence = a.pendingPresence[1:]
		a.presenceAt = now.Add(90 * time.Millisecond)
		if key := a.config.Peers[id]; len(key) == 32 {
			a.send(p.Message{Op: "presence", To: id, Peer: key})
		}
	}
	if now.Sub(a.lastSeen) > 60*time.Second {
		a.disconnect(errors.New("连接超时"))
		return
	}
	if now.Sub(a.heartbeat) > 20*time.Second {
		a.heartbeat = now
		a.send(p.Message{Op: "ping"})
		a.refresh()
		for id, t := range a.seen {
			if now.After(t) {
				delete(a.seen, id)
			}
		}
	}
}
func (a *Client) command(m Command) {
	switch m.Op {
	case "start":
		if a.config.URL != "" {
			return
		}
		endpoint := a.effectiveEndpoint(m.URL)
		u, err := url.Parse(endpoint)
		schemeOK := err == nil && u != nil && u.Scheme == "https"
		// 仅当测试夹具通过 testEndpoint 注入明文本地地址时放宽到 http，生产内置地址不接受降级。
		if !schemeOK && err == nil && u != nil && u.Scheme == "http" && strings.TrimSpace(a.testEndpoint) != "" &&
			strings.TrimRight(endpoint, "/") == strings.TrimRight(strings.TrimSpace(a.testEndpoint), "/") {
			schemeOK = true
		}
		if !schemeOK || u.Hostname() == "" || u.User != nil || u.Opaque != "" || u.RawQuery != "" || u.Fragment != "" || u.Path != "" && u.Path != "/" || len(m.Key) != 32 || m.Platform < 1 || m.Platform > 4 {
			a.io.Notify(Event{Op: "error", Message: "address"})
			return
		}
		m.URL = u.Scheme + "://" + u.Host
		a.stun = "stun:" + u.Hostname() + ":3478"
		if strings.Contains(u.Hostname(), ":") {
			a.stun = "stun:[" + u.Hostname() + "]:3478"
		}
		if m.Peers == nil {
			m.Peers = map[string][]byte{}
		}
		// 固定公网端口配置先清洗再保存，非法端口与主机名统一退化为未启用。
		m.PublicPort = cleanPort(m.PublicPort)
		m.LocalPort = cleanPort(m.LocalPort)
		m.PublicHost = cleanPublicHost(m.PublicHost)
		a.accountMode = m.AccessToken != ""
		a.accountPeers = map[string][]byte{}
		a.setConnectionState(m.URL, a.accountMode, m.AccessToken)
		a.retry = time.Time{}
		a.backoff = 0
		a.pendingPresence = nil
		a.seen = map[string]time.Time{}
		a.config = m
		a.connect()
	case "settings":
		peers := m.Peers
		checkPeers := m.Peers
		if a.accountMode {
			// 账号模式下设备目录由服务端实时推送，settings 不得覆盖已同步的同账号设备公钥。
			merged := make(map[string][]byte, len(m.Peers)+len(a.accountPeers))
			for id, key := range m.Peers {
				merged[id] = key
			}
			for id, key := range a.accountPeers {
				merged[id] = append([]byte(nil), key...)
			}
			peers = merged
			checkPeers = merged
			if m.AccessMode != "" {
				a.config.AccessMode = m.AccessMode
			}
		}
		a.config.Peers = peers
		a.config.Receive = m.Receive
		a.config.Relay = m.Relay
		// settings 同样接收并覆盖固定端口配置；Relay 模式下由 directPortConfig 忽略这些配置。
		a.config.PublicPort = cleanPort(m.PublicPort)
		a.config.LocalPort = cleanPort(m.LocalPort)
		a.config.PublicHost = cleanPublicHost(m.PublicHost)
		for _, c := range a.callSnapshot() {
			if c.host && !m.Receive || c.invite.Kind != "pair" && !bytes.Equal(checkPeers[c.other], c.key) {
				a.finishCall(c, "revoked", true)
			}
		}
		if a.ws != nil {
			a.policy()
			a.refresh()
		}
	case "window":
		if a.ws != nil {
			body := "closed"
			if m.Open && a.config.Receive {
				body = "open"
			}
			a.send(p.Message{Op: "window", Body: body})
		}
	case "dial":
		a.dial(m)
	case "allow":
		if a.hostOrPairCall() == nil && a.pendingInvite != nil && a.pendingInvite.SID == m.SID {
			inv := *a.pendingInvite
			// 等待期间接收策略或账号设备目录可能已更新。
			if !a.canReceive(inv) || !time.Now().Before(a.pendingInviteDeadline) {
				a.rejectPending("")
				return
			}
			a.clearPending()
			a.newCall(inv, true, inv.From, inv.Key)
		}
		if c := a.getCall(m.SID); c != nil && c.host && c.ready.Op == "" {
			a.answer(c)
		}
	case "deny":
		reason := cleanSignalText(m.Reason)
		if a.pendingInvite != nil && a.pendingInvite.SID == m.SID {
			a.rejectPending(reason)
		} else if c := a.getCall(m.SID); c != nil && c.host && c.ready.Op == "" {
			a.removeCall(c.invite.SID)
			a.deny(c.invite, reason)
			a.endCall(c, "closed", "")
		}
	case "stop":
		if m.SID != "" && a.pendingInvite != nil && a.pendingInvite.SID == m.SID {
			a.rejectPending("")
			return
		}
		if c := a.getCall(m.SID); c != nil {
			reason := "closed"
			if m.TransportLost {
				reason = "transport"
			} else if m.Reason == "preempted" {
				reason = "preempted"
			}
			a.finishCall(c, reason, true)
		}
	case "token.update":
		a.updateToken(m.AccessToken)
	case "disconnect":
		a.shutdown()
	case "cloud.status":
		configured := a.effectiveEndpoint("") != ""
		data, _ := json.Marshal(map[string]bool{"configured": configured})
		a.io.Notify(Event{Op: "response", ReqID: m.ReqID, OK: true, Data: data})
	case "account.sendCode", "account.register", "account.login", "account.resetPassword", "account.refresh", "account.logout", "account.deleteAccount", "account.me", "account.devices", "account.patchDevice", "account.deleteDevice":
		a.startAccountCommand(m)
	}
}
func (a *Client) policy() {
	if a.accountMode {
		mode := a.config.AccessMode
		if mode == "" {
			mode = p.AccessDirect
		}
		body, _ := json.Marshal(struct {
			Receive         bool   `json:"receive"`
			AccessMode      string `json:"access_mode"`
			RequirePassword bool   `json:"require_password"`
		}{Receive: a.config.Receive, AccessMode: mode, RequirePassword: mode != p.AccessDirect})
		a.send(p.Message{Op: "policy", Body: string(body)})
		return
	}
	body := "off"
	if a.config.Receive {
		body = "receive"
	}
	a.send(p.Message{Op: "policy", Body: body})
}
func (a *Client) refresh() {
	a.pendingPresence = a.pendingPresence[:0]
	for id, key := range a.config.Peers {
		// 账号目录分别通告在线和接收状态；旧 presence 仅表示能否接收连接。
		if _, inDirectory := a.accountPeers[id]; inDirectory {
			continue
		}
		if p.ValidID(id) && len(key) == 32 {
			a.pendingPresence = append(a.pendingPresence, id)
		}
	}
}

// setConnectionState 更新供后台协程读取的连接快照。
func (a *Client) setConnectionState(base string, account bool, token string) {
	a.stateMu.Lock()
	a.baseURL = base
	a.stateAccount = account
	a.stateToken = token
	a.stateMu.Unlock()
}

// connectionSnapshot 返回当前端点、账号态与访问令牌的一致快照。
func (a *Client) connectionSnapshot() (string, bool, string) {
	a.stateMu.RLock()
	defer a.stateMu.RUnlock()
	return a.baseURL, a.stateAccount, a.stateToken
}

// updateToken 加锁更新访问令牌，并在断线重连等待期间立即触发重连。
func (a *Client) updateToken(token string) {
	a.stateMu.Lock()
	a.config.AccessToken = token
	if a.accountMode {
		a.stateToken = token
	}
	a.stateMu.Unlock()
	if a.accountMode && a.config.ID != "" && a.ws == nil {
		a.retry = time.Time{}
		a.backoff = 0
		a.connect()
	}
}

// closeWS 取消当前信令连接上下文并关闭 WSS，重复调用安全。
func (a *Client) closeWS() {
	if a.wsCancel != nil {
		a.wsCancel()
		a.wsCancel = nil
	}
	if a.ws != nil {
		a.ws.CloseNow()
		a.ws = nil
	}
}

// shutdown 处理显式 disconnect 命令：结束呼叫、关闭连接并回到空闲态，可重复调用。
func (a *Client) shutdown() {
	a.rejectPending("")
	a.finishAll("closed", true)
	a.closeWS()
	a.stateMu.Lock()
	a.config = Command{}
	a.accountMode = false
	a.accountPeers = nil
	a.baseURL = ""
	a.stateAccount = false
	a.stateToken = ""
	a.stateMu.Unlock()
	a.retry = time.Time{}
	a.backoff = 0
	a.pendingPresence = nil
	a.presenceAt = time.Time{}
	a.heartbeat = time.Time{}
	a.lastSeen = time.Time{}
	a.seen = map[string]time.Time{}
	a.stun = ""
}

func (a *Client) sign(m *p.Message) error {
	m.Key = a.config.Key
	m.Hub = a.config.Hub
	m.From = a.config.ID
	m.Platform = a.config.Platform
	m.Expires = time.Now().Add(30 * time.Second).Unix()
	if m.Nonce == "" {
		m.Nonce = p.Random(16)
	}
	var e error
	m.Signature, e = a.io.Sign(m.Digest())
	if e == nil && !m.Valid(a.config.Hub) {
		e = errors.New("设备签名不匹配")
	}
	return e
}
func (a *Client) request(ctx context.Context, method string, body any, out any) error {
	var rd io.Reader
	if body != nil {
		d, _ := json.Marshal(body)
		rd = bytes.NewReader(d)
	}
	req, e := http.NewRequestWithContext(ctx, method, a.config.URL+"/v1/enroll", rd)
	if e != nil {
		return e
	}
	req.Header.Set("Content-Type", "application/json")
	client, e := a.httpClient()
	if e != nil {
		return e
	}
	resp, e := client.Do(req)
	if e != nil {
		return e
	}
	defer resp.Body.Close()
	if resp.StatusCode != 200 {
		return errors.New("接入失败")
	}
	return json.NewDecoder(io.LimitReader(resp.Body, 4096)).Decode(out)
}
func (a *Client) enroll(ctx context.Context) error {
	var ch p.Message
	if e := a.request(ctx, "GET", nil, &ch); e != nil {
		return e
	}
	if ch.Op != "challenge" || len(ch.Nonce) != 48 || !p.ValidSID(ch.Hub) {
		return errors.New("无效实例")
	}
	a.config.Hub = ch.Hub
	m := p.Message{Op: "enroll", Nonce: ch.Nonce, Peer: p.Hash([]byte(a.config.Code))}
	if e := a.sign(&m); e != nil {
		return e
	}
	var id p.Identity
	if e := a.request(ctx, "POST", p.Enroll{Proof: m, Code: a.config.Code}, &id); e != nil {
		return e
	}
	if id.Hub != a.config.Hub || !p.ValidID(id.ID) {
		return errors.New("无效设备号")
	}
	a.config.ID = id.ID
	a.config.Code = ""
	a.io.Notify(Event{Op: "registered", ID: id.ID, Hub: id.Hub})
	return nil
}
func (a *Client) open(ctx context.Context, path string) (*websocket.Conn, error) {
	base, account, token := a.connectionSnapshot()
	if base == "" {
		return nil, errors.New("尚未配置服务地址")
	}
	var root string
	switch {
	case strings.HasPrefix(base, "https://"):
		root = "wss://" + strings.TrimPrefix(base, "https://")
	case strings.HasPrefix(base, "http://"):
		root = "ws://" + strings.TrimPrefix(base, "http://")
	default:
		return nil, errors.New("服务地址无效")
	}
	client, err := a.httpClient()
	if err != nil {
		return nil, err
	}
	opts := &websocket.DialOptions{HTTPClient: client}
	if account && token != "" {
		opts.HTTPHeader = http.Header{"Authorization": []string{"Bearer " + token}}
	}
	ws, _, e := websocket.Dial(ctx, root+"/v1/"+path, opts)
	return ws, e
}
func (a *Client) connect() {
	ctx, cancel := context.WithTimeout(a.ctx, 12*time.Second)
	defer cancel()
	if !a.accountMode && a.config.ID == "" {
		if e := a.enroll(ctx); e != nil {
			a.config.Code = ""
			a.disconnect(e)
			return
		}
	}
	_, account, token := a.connectionSnapshot()
	if a.accountMode && token == "" {
		a.disconnect(errors.New("认证失败"))
		return
	}
	ws, e := a.open(ctx, "signal")
	if e != nil {
		a.disconnect(e)
		return
	}
	ws.SetReadLimit(p.MaxSignal)
	var ch p.Message
	if wsjson.Read(ctx, ws, &ch) != nil || ch.Op != "challenge" || len(ch.Nonce) != 48 || ch.Hub != a.config.Hub {
		ws.CloseNow()
		a.disconnect(errors.New("实例已改变"))
		return
	}
	// 建连前先比对本机时间与服务器 challenge 过期时间，避免时钟偏差被误报为签名失败。
	if ch.Expires > 0 {
		if diff := a.nowTime().Add(30*time.Second).Unix() - ch.Expires; diff < -maxClockSkewSeconds || diff > maxClockSkewSeconds {
			ws.CloseNow()
			a.disconnect(errClockSkew)
			return
		}
	}
	proof := p.Message{Op: "auth", Nonce: ch.Nonce}
	if a.accountMode || account {
		proof.Body = token
	}
	if a.sign(&proof) != nil || wsjson.Write(ctx, ws, proof) != nil {
		ws.CloseNow()
		a.disconnect(errors.New("认证失败"))
		return
	}
	wsCtx, wsCancel := context.WithCancel(a.ctx)
	a.ws = ws
	a.wsCancel = wsCancel
	a.lastSeen = time.Now()
	a.heartbeat = a.lastSeen
	go func() {
		for {
			var e p.Envelope
			err := wsjson.Read(wsCtx, ws, &e)
			if err != nil {
				if wsCtx.Err() != nil {
					return
				}
				select {
				case a.signals <- signal{ws, e, err}:
				case <-a.ctx.Done():
				}
				return
			}
			select {
			case a.signals <- signal{ws, e, err}:
			case <-wsCtx.Done():
				return
			}
		}
	}()
}
func (a *Client) disconnect(err error) {
	a.clearPending()
	a.closeWS()
	for _, c := range a.callSnapshot() {
		if !c.active {
			a.finishCall(c, "offline", false)
		}
	}
	code := "offline"
	var unknown x509.UnknownAuthorityError
	var invalid x509.CertificateInvalidError
	var mismatch x509.HostnameError
	if errors.Is(err, errClockSkew) {
		code = "clock_skew"
	} else if errors.As(err, &unknown) || errors.As(err, &invalid) || errors.As(err, &mismatch) {
		code = "certificate"
	} else if a.config.ID == "" && !a.accountMode {
		code = "enroll"
	}
	a.io.Notify(Event{Op: "offline", Message: code})
	if a.backoff == 0 {
		a.backoff = time.Second
	} else {
		a.backoff = min(30*time.Second, a.backoff*2)
	}
	a.retry = time.Now().Add(a.backoff)
}
func (a *Client) write(m p.Message) bool {
	if a.ws == nil {
		return false
	}
	ctx, cancel := context.WithTimeout(a.ctx, 4*time.Second)
	defer cancel()
	if e := wsjson.Write(ctx, a.ws, m); e != nil {
		a.disconnect(e)
		return false
	}
	return true
}
func (a *Client) send(m p.Message) bool {
	if a.ws == nil || a.sign(&m) != nil {
		return false
	}
	return a.write(m)
}
func (a *Client) handle(e p.Envelope) {
	m := e.Message
	switch m.Op {
	case "devices":
		if !a.accountMode || (a.config.Hub != "" && m.Hub != a.config.Hub) {
			return
		}
		var list []p.DeviceSummary
		if json.Unmarshal([]byte(m.Body), &list) != nil {
			return
		}
		next := make(map[string][]byte, len(list))
		for _, d := range list {
			if d.ID != "" && d.ID != a.config.ID && len(d.Pub) == 32 {
				next[d.ID] = append([]byte(nil), d.Pub...)
			}
		}
		if a.config.Peers == nil {
			a.config.Peers = map[string][]byte{}
		}
		// 清理已不在账号设备目录中的旧设备公钥，同时保留调用方手工配置的其他对端。
		for id := range a.accountPeers {
			if _, ok := next[id]; !ok {
				delete(a.config.Peers, id)
			}
		}
		for id, key := range next {
			a.config.Peers[id] = key
		}
		a.accountPeers = next
		a.refresh()
		a.io.Notify(Event{Op: "devices", Data: json.RawMessage(append([]byte(nil), m.Body...))})
		return
	case "online":
		if m.From != a.config.ID || m.Hub != a.config.Hub {
			return
		}
		a.backoff = 0
		a.policy()
		a.refresh()
		a.io.Notify(Event{Op: "online", ID: a.config.ID, Hub: a.config.Hub})
		return
	case "presence":
		// 目录同步前发出的旧查询也可能在快照之后返回，不得覆盖账号在线状态。
		if _, inDirectory := a.accountPeers[m.To]; inDirectory {
			return
		}
		if len(a.config.Peers[m.To]) == 32 {
			a.io.Notify(Event{Op: "presence", ID: m.To, Online: m.Body == "online"})
		}
		return
	case "pong":
		return
	case "revoked":
		a.clearPending()
		a.finishAll("revoked", false)
		a.io.Notify(Event{Op: "error", Message: "revoked"})
		return
	case "unavailable", "reserved", "withdrawn":
		if m.Op != "reserved" && a.pendingInvite != nil && a.pendingInvite.SID == m.SID {
			a.clearPending()
			return
		}
		if c := a.getCall(m.SID); c != nil {
			if m.Op == "withdrawn" || m.Op == "unavailable" {
				a.finishCall(c, m.Op, false)
			} else if c.host && c.ready.Op != "" && c.tickets == nil {
				c.tickets = e.Tickets
				a.prepare(c)
			}
		}
		return
	}
	if !m.Valid(a.config.Hub) || m.To != a.config.ID || !p.ValidSID(m.SID) || !p.ValidID(m.From) || m.From == m.To || m.Platform < 1 || m.Platform > 4 {
		return
	}
	if m.Op == "invite" {
		a.incoming(m)
		return
	}
	c := a.getCall(m.SID)
	if c == nil || m.From != c.other || m.Kind != c.invite.Kind {
		return
	}
	// 配对发起端在收到 ready 前还没有对方公钥，此时仅准许取消原来的请求。
	preCancel := c.host && c.invite.Kind == "pair" && m.Op == "stop" && len(m.Peer) == 0
	if !preCancel && !bytes.Equal(m.Peer, a.config.Key) {
		return
	}
	if len(c.key) > 0 && !bytes.Equal(c.key, m.Key) {
		a.finishCall(c, "identity", true)
		return
	}
	switch m.Op {
	case "stop", "deny":
		switch {
		case m.Body == "busy":
			a.finishCall(c, "busy", false)
		case strings.HasPrefix(m.Body, "busy:"):
			a.finishCallWithHolder(c, "busy", cleanSignalText(strings.TrimPrefix(m.Body, "busy:")), false)
		case m.Body == "preempted", m.Body == "transport":
			a.finishCall(c, m.Body, false)
		default:
			a.finishCall(c, "closed", false)
		}
	case "ready":
		if c.host || c.ready.Op != "" || m.Body != c.invite.Hash() || m.Gen != 1 {
			return
		}
		c.key = m.Key
		c.ready = m
		c.tickets = e.Tickets
		a.prepare(c)
	default:
		a.negotiate(c, m)
	}
}
func (a *Client) finishCall(c *call, reason string, notify bool) {
	a.finishCallWithHolder(c, reason, "", notify)
}
func (a *Client) finishCallWithHolder(c *call, reason, holder string, notify bool) {
	if c == nil {
		return
	}
	removed := a.removeCall(c.invite.SID)
	if removed == nil {
		return
	}
	if notify {
		a.send(removed.message("stop", reason))
	}
	a.endCall(removed, reason, holder)
}
func (a *Client) finishAll(reason string, notify bool) {
	for _, c := range a.callSnapshot() {
		a.finishCall(c, reason, notify)
	}
}
func (a *Client) endCall(c *call, reason, holder string) {
	c.cancel()
	if c.link != nil {
		// 结束会话时同步关闭直连资源，确保固定 UDP 端口在上报 ended 前已经释放。
		c.link.close()
	}
	a.io.Notify(Event{Op: "ended", SID: c.invite.SID, Kind: c.invite.Kind, Host: c.host, Message: reason, Holder: holder})
}
func (a *Client) dial(m Command) {
	fail := func() { a.io.Notify(Event{Op: "ended", SID: m.SID, Message: "unavailable"}) }
	if a.ws == nil || !p.ValidID(m.ID) || m.ID == a.config.ID || !p.ValidSID(m.SID) || !p.ValidKind(m.Kind) ||
		a.getCall(m.SID) != nil || a.hasPairCall() || a.hasNegotiatingCall() {
		fail()
		return
	}
	if m.Kind == "pair" {
		if len(a.callSnapshot()) > 0 {
			fail()
			return
		}
	} else if a.hasOutboundPeer(m.ID) {
		fail()
		return
	}
	key := a.config.Peers[m.ID]
	if m.Kind != "pair" && len(key) != 32 {
		fail()
		return
	}
	v := p.Message{Op: "invite", SID: m.SID, Kind: m.Kind, To: m.ID, Peer: key, Gen: 1, Direct: m.Kind != "pair" && !m.Relay && !a.config.Relay}
	if m.Force && m.Kind != "pair" {
		v.Body = "force"
	}
	if a.sign(&v) != nil || !a.write(v) {
		fail()
		return
	}
	a.newCall(v, false, m.ID, key)
}

// 按完整字符限制签名正文和宿主提示的字节数，非法编码由 range 替换为 U+FFFD。
func cleanSignalText(s string) string {
	var b strings.Builder
	for _, r := range s {
		if !unicode.IsPrint(r) {
			continue
		}
		if b.Len()+utf8.RuneLen(r) > 120 {
			break
		}
		b.WriteRune(r)
	}
	return b.String()
}

func (a *Client) deny(inv p.Message, reason string) {
	a.send(p.Message{Op: "deny", SID: inv.SID, To: inv.From, Kind: inv.Kind, Peer: inv.Key, Body: reason})
}

func (a *Client) clearPending() {
	a.pendingInvite = nil
	a.pendingInviteDeadline = time.Time{}
}

func (a *Client) rejectPending(reason string) {
	if inv := a.pendingInvite; inv != nil {
		a.clearPending()
		a.deny(*inv, reason)
	}
}

func (a *Client) canReceive(m p.Message) bool {
	allowed := m.Kind == "pair" && !m.Direct || m.Kind != "pair" && bytes.Equal(a.config.Peers[m.From], m.Key) && bytes.Equal(m.Peer, a.config.Key)
	return allowed && a.config.Receive
}

func (a *Client) incoming(m p.Message) {
	if !p.ValidKind(m.Kind) || m.Gen != 1 {
		return
	}
	if _, used := a.seen[m.SID]; used {
		return
	}
	a.seen[m.SID] = time.Now().Add(time.Minute)
	if !a.canReceive(m) {
		a.deny(m, "")
		return
	}
	force := m.Body == "force"
	existing := a.hostOrPairCall()
	if m.Kind == "pair" && (existing != nil || len(a.callSnapshot()) > 0) {
		a.deny(m, "")
		return
	}
	if existing != nil {
		if existing.invite.Kind == "pair" || m.Kind == "pair" {
			a.deny(m, "")
			return
		}
		if !force {
			a.deny(m, "busy")
			return
		}
		// 拒绝旧邀请时写入失败会断开信令，此时不能再挂起新邀请。
		ws := a.ws
		a.rejectPending("")
		if a.ws != ws {
			return
		}
		a.pendingInvite = &m
		a.pendingInviteDeadline = time.Now().Add(pendingInviteTimeout)
	} else {
		if a.hasNegotiatingCall() {
			a.deny(m, "")
			return
		}
		a.newCall(m, true, m.From, m.Key)
	}
	a.io.Notify(Event{Op: "invite", SID: m.SID, ID: m.From, Kind: m.Kind, Host: true, Key: m.Key, Platform: m.Platform, Force: force})
}
func (a *Client) answer(c *call) {
	m := c.message("ready", c.invite.Hash())
	m.Direct = c.invite.Direct && !a.config.Relay
	if a.sign(&m) != nil || !a.write(m) {
		a.finishCall(c, "offline", false)
		return
	}
	c.ready = m
}
