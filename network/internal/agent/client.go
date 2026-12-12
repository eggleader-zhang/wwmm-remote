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
	"sync/atomic"
	"time"

	"github.com/coder/websocket"
	"github.com/coder/websocket/wsjson"
	p "github.com/eggleader-zhang/wwmm-remote/network/internal/protocol"
)

type signal struct {
	source *websocket.Conn
	p.Envelope
	err error
}
type Client struct {
	io                         IO
	http                       *http.Client
	ctx                        context.Context
	config                     Command
	commands                   chan Command
	signals                    chan signal
	results                    chan result
	ws                         *websocket.Conn
	current                    atomic.Pointer[call]
	seen                       map[string]time.Time
	pendingPresence            []string
	presenceAt                 time.Time
	retry, heartbeat, lastSeen time.Time
	backoff                    time.Duration
	localFilter                func(net.IP) bool
	allowLocal                 bool // 仅由同包的离线测试设置，进程命令不提供绕过地址检查的选项。
	stun                       string
}

func New(h IO) *Client {
	return &Client{io: h, commands: make(chan Command, 64), signals: make(chan signal, 64), results: make(chan result, 32), seen: map[string]time.Time{},
		http: &http.Client{Transport: &http.Transport{TLSClientConfig: &tls.Config{MinVersion: tls.VersionTLS13}, TLSHandshakeTimeout: 6 * time.Second, ResponseHeaderTimeout: 6 * time.Second, IdleConnTimeout: 30 * time.Second}, CheckRedirect: func(*http.Request, []*http.Request) error { return http.ErrUseLastResponse }}}
}
func (a *Client) Submit(c Command) bool {
	select {
	case a.commands <- c:
		return true
	default:
		return false
	}
}
func (a *Client) Write(sid string, k byte, data []byte) {
	if c := a.current.Load(); c != nil && c.invite.SID == sid && k >= p.Control && k <= p.Media {
		c.enqueue(k, data)
	}
}
func (a *Client) Run(ctx context.Context) {
	a.ctx = ctx
	tick := time.NewTicker(100 * time.Millisecond)
	defer tick.Stop()
	defer func() {
		if c := a.current.Load(); c != nil {
			c.cancel()
		}
		if a.ws != nil {
			a.ws.CloseNow()
		}
		a.http.CloseIdleConnections()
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
			if a.current.Load() == ev.c {
				a.result(ev)
			}
		case now := <-tick.C:
			a.tick(now)
		}
	}
}
func (a *Client) tick(now time.Time) {
	if c := a.current.Load(); c != nil && !c.lostAt.IsZero() {
		if now.After(c.lostAt) {
			a.finish("transport", true)
		}
	} else if c != nil && !c.active {
		if now.After(c.deadline) {
			a.finish("timeout", true)
		} else if !c.host && c.trying && !c.committed && now.After(c.directUntil) {
			a.commit(c, false)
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
		u, err := url.Parse(m.URL)
		if err != nil || u.Scheme != "https" || u.Hostname() == "" || u.User != nil || u.Opaque != "" || u.RawQuery != "" || u.Fragment != "" || u.Path != "" && u.Path != "/" || len(m.Key) != 32 || m.Platform < 1 || m.Platform > 2 {
			a.io.Notify(Event{Op: "error", Message: "address"})
			return
		}
		m.URL = "https://" + u.Host
		a.stun = "stun:" + u.Hostname() + ":3478"
		if strings.Contains(u.Hostname(), ":") {
			a.stun = "stun:[" + u.Hostname() + "]:3478"
		}
		a.config = m
		a.connect()
	case "settings":
		a.config.Peers = m.Peers
		a.config.Receive = m.Receive
		a.config.Relay = m.Relay
		if c := a.current.Load(); c != nil && (c.host && !m.Receive || c.invite.Kind != "pair" && !bytes.Equal(m.Peers[c.other], c.key)) {
			a.finish("revoked", true)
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
		if c := a.current.Load(); c != nil && c.host && c.invite.SID == m.SID && c.ready.Op == "" {
			a.answer(c)
		}
	case "stop":
		if c := a.current.Load(); c != nil && c.invite.SID == m.SID {
			reason := "closed"
			if m.TransportLost {
				reason = "transport"
			}
			a.finish(reason, true)
		}
	}
}
func (a *Client) policy() {
	body := "off"
	if a.config.Receive {
		body = "receive"
	}
	a.send(p.Message{Op: "policy", Body: body})
}
func (a *Client) refresh() {
	a.pendingPresence = a.pendingPresence[:0]
	for id, key := range a.config.Peers {
		if p.ValidID(id) && len(key) == 32 {
			a.pendingPresence = append(a.pendingPresence, id)
		}
	}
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
	resp, e := a.http.Do(req)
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
	ws, _, e := websocket.Dial(ctx, "wss"+a.config.URL[5:]+"/v1/"+path, &websocket.DialOptions{HTTPClient: a.http})
	return ws, e
}
func (a *Client) connect() {
	ctx, cancel := context.WithTimeout(a.ctx, 12*time.Second)
	defer cancel()
	if a.config.ID == "" {
		if e := a.enroll(ctx); e != nil {
			a.config.Code = ""
			a.disconnect(e)
			return
		}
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
	proof := p.Message{Op: "auth", Nonce: ch.Nonce}
	if a.sign(&proof) != nil || wsjson.Write(ctx, ws, proof) != nil {
		ws.CloseNow()
		a.disconnect(errors.New("认证失败"))
		return
	}
	a.ws = ws
	a.lastSeen = time.Now()
	a.heartbeat = a.lastSeen
	go func() {
		for {
			var e p.Envelope
			err := wsjson.Read(a.ctx, ws, &e)
			select {
			case a.signals <- signal{ws, e, err}:
			case <-a.ctx.Done():
				return
			}
			if err != nil {
				return
			}
		}
	}()
}
func (a *Client) disconnect(err error) {
	if a.ws != nil {
		a.ws.CloseNow()
		a.ws = nil
	}
	if c := a.current.Load(); c != nil && !c.active {
		a.finish("offline", false)
	}
	code := "offline"
	var unknown x509.UnknownAuthorityError
	var invalid x509.CertificateInvalidError
	var mismatch x509.HostnameError
	if errors.As(err, &unknown) || errors.As(err, &invalid) || errors.As(err, &mismatch) {
		code = "certificate"
	} else if a.config.ID == "" {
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
		if len(a.config.Peers[m.To]) == 32 {
			a.io.Notify(Event{Op: "presence", ID: m.To, Online: m.Body == "online"})
		}
		return
	case "pong":
		return
	case "revoked":
		a.finish("revoked", false)
		a.io.Notify(Event{Op: "error", Message: "revoked"})
		return
	case "unavailable", "reserved", "withdrawn":
		if c := a.current.Load(); c != nil && c.invite.SID == m.SID {
			if m.Op == "withdrawn" || m.Op == "unavailable" {
				a.finish(m.Op, false)
			} else if c.host && c.ready.Op != "" && c.tickets == nil {
				c.tickets = e.Tickets
				a.prepare(c)
			}
		}
		return
	}
	if !m.Valid(a.config.Hub) || m.To != a.config.ID || !p.ValidSID(m.SID) || !p.ValidID(m.From) || m.From == m.To || m.Platform < 1 || m.Platform > 2 {
		return
	}
	if m.Op == "invite" {
		a.incoming(m)
		return
	}
	c := a.current.Load()
	if c == nil || c.invite.SID != m.SID || m.From != c.other || m.Kind != c.invite.Kind {
		return
	}
	// 配对发起端在收到 ready 前还没有对方公钥，此时仅准许取消原来的请求。
	preCancel := c.host && c.invite.Kind == "pair" && m.Op == "stop" && len(m.Peer) == 0
	if !preCancel && !bytes.Equal(m.Peer, a.config.Key) {
		return
	}
	if len(c.key) > 0 && !bytes.Equal(c.key, m.Key) {
		a.finish("identity", true)
		return
	}
	switch m.Op {
	case "stop", "deny":
		if m.Body == "transport" {
			a.finish("transport", false)
		} else {
			a.finish("closed", false)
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
func (a *Client) finish(reason string, notify bool) {
	c := a.current.Swap(nil)
	if c == nil {
		return
	}
	if notify {
		a.send(c.message("stop", reason))
	}
	c.cancel()
	a.io.Notify(Event{Op: "ended", SID: c.invite.SID, Kind: c.invite.Kind, Host: c.host, Message: reason})
}
func (a *Client) dial(m Command) {
	fail := func() { a.io.Notify(Event{Op: "ended", SID: m.SID, Message: "unavailable"}) }
	if a.current.Load() != nil || a.ws == nil || !p.ValidID(m.ID) || m.ID == a.config.ID || !p.ValidSID(m.SID) || !p.ValidKind(m.Kind) {
		fail()
		return
	}
	key := a.config.Peers[m.ID]
	if m.Kind != "pair" && len(key) != 32 {
		fail()
		return
	}
	v := p.Message{Op: "invite", SID: m.SID, Kind: m.Kind, To: m.ID, Peer: key, Gen: 1, Direct: m.Kind != "pair" && !m.Relay && !a.config.Relay}
	if a.sign(&v) != nil || !a.write(v) {
		fail()
		return
	}
	a.newCall(v, false, m.ID, key)
}
func (a *Client) incoming(m p.Message) {
	if !p.ValidKind(m.Kind) || m.Gen != 1 {
		return
	}
	if _, used := a.seen[m.SID]; used {
		return
	}
	a.seen[m.SID] = time.Now().Add(time.Minute)
	allowed := m.Kind == "pair" && !m.Direct || m.Kind != "pair" && bytes.Equal(a.config.Peers[m.From], m.Key) && bytes.Equal(m.Peer, a.config.Key)
	if !allowed || !a.config.Receive || a.current.Load() != nil {
		a.send(p.Message{Op: "deny", SID: m.SID, To: m.From, Kind: m.Kind, Peer: m.Key})
		return
	}
	a.newCall(m, true, m.From, m.Key)
	a.io.Notify(Event{Op: "invite", SID: m.SID, ID: m.From, Kind: m.Kind, Host: true, Key: m.Key, Platform: m.Platform})
}
func (a *Client) answer(c *call) {
	m := c.message("ready", c.invite.Hash())
	m.Direct = c.invite.Direct && !a.config.Relay
	if a.sign(&m) != nil || !a.write(m) {
		a.finish("offline", false)
		return
	}
	c.ready = m
}
