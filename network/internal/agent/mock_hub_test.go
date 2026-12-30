package agent

import (
	"bytes"
	"context"
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/tls"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/base64"
	"encoding/json"
	"errors"
	"fmt"
	"math/big"
	"net"
	"net/http"
	"sort"
	"strings"
	"sync"
	"sync/atomic"
	"time"
	"unicode/utf8"

	"github.com/coder/websocket"
	"github.com/coder/websocket/wsjson"
	p "github.com/eggleader-zhang/wwmm-remote/network/internal/protocol"
)

// mockHub 是仅用于测试的纯内存信令与密文转发桩，不包含数据库、账号与限流逻辑。
type mockHub struct {
	id      string
	mu      sync.Mutex
	codes   map[string]mockCode
	devices map[string]*mockDevice
	byKey   map[string]string

	leases     map[string]*mockClient
	rooms      map[string]*mockRoom
	tickets    map[string]mockTicket
	challenges map[string]time.Time
	forwarded  atomic.Int64

	// 账号体系测试状态，全部保存在内存中，不依赖数据库或外部邮件服务。
	users          map[string]*mockUser
	usersByEmail   map[string]*mockUser
	accountDevices map[string]*mockAccountDevice
	accountByPub   map[string]string
	sessions       map[string]*mockSession
	accessTokens   map[string]string
	refreshTokens  map[string]string
	emailCodes     map[string]*mockEmailCode
}

type mockCode struct {
	expires time.Time
	used    []byte
}

type mockDevice struct {
	id       string
	key      []byte
	disabled bool
}

type mockClient struct {
	id              string
	key             []byte
	out             chan p.Envelope
	end             context.CancelFunc
	receive         bool
	openUntil       time.Time
	account         bool
	userID          string
	sessionID       string
	silent          bool
	accessMode      string
	requirePassword bool
}

type mockUser struct {
	id        string
	email     string
	nickname  string
	password  string
	disabled  bool
	createdAt int64
}

type mockAccountDevice struct {
	id              string
	userID          string
	pub             []byte
	name            string
	os              int
	receiving       bool
	requirePassword bool
	accessMode      string
	disabled        bool
	createdAt       int64
	lastSeen        int64
}

type mockSession struct {
	id             string
	userID         string
	deviceID       string
	pub            []byte
	accessToken    string
	refreshToken   string
	accessExpires  time.Time
	refreshExpires time.Time
	revoked        bool
}

type mockEmailCode struct {
	email    string
	purpose  string
	code     string
	issuedAt time.Time
	expires  time.Time
	used     bool
	attempts int
}

type mockRoom struct {
	sides    [2]*mockClient
	invite   p.Message
	ctx      context.Context
	cancel   context.CancelFunc
	created  time.Time
	ready    bool
	active   bool
	direct   bool
	channels [4]*mockBridge
}

type mockTicket struct {
	room    *mockRoom
	side    int
	channel byte
	expires time.Time
}

type mockBridge struct {
	sockets    [2]*websocket.Conn
	joined     chan struct{}
	joinedOnce sync.Once
	ctx        context.Context
	cancel     context.CancelFunc
}

var errMockDenied = errors.New("接入被拒绝")

func newMockHub() *mockHub {
	return &mockHub{
		id:             p.Random(16),
		codes:          map[string]mockCode{},
		devices:        map[string]*mockDevice{},
		byKey:          map[string]string{},
		leases:         map[string]*mockClient{},
		rooms:          map[string]*mockRoom{},
		tickets:        map[string]mockTicket{},
		challenges:     map[string]time.Time{},
		users:          map[string]*mockUser{},
		usersByEmail:   map[string]*mockUser{},
		accountDevices: map[string]*mockAccountDevice{},
		accountByPub:   map[string]string{},
		sessions:       map[string]*mockSession{},
		accessTokens:   map[string]string{},
		refreshTokens:  map[string]string{},
		emailCodes:     map[string]*mockEmailCode{},
	}
}

// Issue 生成一次性接入码，返回值与正式存储接口保持一致。
func (s *mockHub) Issue(ttl time.Duration) (string, error) {
	code := p.Random(16)
	s.mu.Lock()
	s.codes[string(p.Hash([]byte(code)))] = mockCode{expires: time.Now().Add(ttl)}
	s.mu.Unlock()
	return code, nil
}

// Disable 封禁已登记设备；设备不存在时返回错误。
func (s *mockHub) Disable(id string) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	d, ok := s.devices[id]
	if !ok {
		return errMockDenied
	}
	d.disabled = true
	return nil
}

func (s *mockHub) Forwarded() int64 { return s.forwarded.Load() }

func (s *mockHub) allowedLocked(id string, key []byte) bool {
	d := s.devices[id]
	return d != nil && !d.disabled && bytes.Equal(d.key, key)
}

func (s *mockHub) registerLocked(code string, key []byte) (string, error) {
	if len(code) != 32 || len(key) != 32 {
		return "", errMockDenied
	}
	digest := string(p.Hash([]byte(code)))
	rec, ok := s.codes[digest]
	if !ok || !time.Now().Before(rec.expires) {
		return "", errMockDenied
	}
	if rec.used == nil {
		rec.used = append([]byte(nil), key...)
		s.codes[digest] = rec
	} else if !bytes.Equal(rec.used, key) {
		return "", errMockDenied
	}
	if id, ok := s.byKey[string(key)]; ok {
		if s.devices[id].disabled {
			return "", errMockDenied
		}
		return id, nil
	}
	for i := 0; i < 10; i++ {
		n, err := rand.Int(rand.Reader, big.NewInt(1000000000000))
		if err != nil {
			return "", err
		}
		id := fmt.Sprintf("%012d", n.Int64())
		if _, exists := s.devices[id]; exists {
			continue
		}
		s.devices[id] = &mockDevice{id: id, key: append([]byte(nil), key...)}
		s.byKey[string(key)] = id
		return id, nil
	}
	return "", errMockDenied
}

func (s *mockHub) challenge() p.Message {
	return p.Message{Op: "challenge", Hub: s.id, Nonce: p.Random(24), Expires: time.Now().Add(30 * time.Second).Unix()}
}

func (s *mockHub) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Cache-Control", "no-store")
	if r.TLS == nil || r.Header.Get("Origin") != "" {
		w.WriteHeader(403)
		return
	}
	if r.URL.Path == "/test/code" {
		s.testCode(w, r)
		return
	}
	if r.TLS == nil || r.URL.RawQuery != "" || r.Header.Get("Origin") != "" {
		w.WriteHeader(403)
		return
	}
	switch r.URL.Path {
	case "/v1/enroll":
		s.enroll(w, r)
	case "/v1/signal":
		s.signal(w, r)
	case "/v1/relay":
		s.relay(w, r)
	case "/v1/auth/challenge":
		s.authChallenge(w, r)
	case "/v1/auth/send-code":
		s.authSendCode(w, r)
	case "/v1/auth/register":
		s.authRegister(w, r)
	case "/v1/auth/login":
		s.authLogin(w, r)
	case "/v1/auth/reset-password":
		s.authResetPassword(w, r)
	case "/v1/auth/refresh":
		s.authRefresh(w, r)
	case "/v1/auth/logout":
		s.authLogout(w, r)
	case "/v1/auth/account":
		s.authAccount(w, r)
	case "/v1/auth/me":
		s.authMe(w, r)
	case "/v1/devices":
		s.devicesList(w, r)
	default:
		if strings.HasPrefix(r.URL.Path, "/v1/devices/") {
			s.deviceAction(w, r)
		} else {
			w.WriteHeader(404)
		}
	}
}

func (s *mockHub) enroll(w http.ResponseWriter, r *http.Request) {
	if r.Method == http.MethodGet {
		v := s.challenge()
		s.mu.Lock()
		s.challenges[v.Nonce] = time.Unix(v.Expires, 0)
		s.mu.Unlock()
		json.NewEncoder(w).Encode(v)
		return
	}
	var e p.Enroll
	if r.Method != http.MethodPost || json.NewDecoder(http.MaxBytesReader(w, r.Body, 4096)).Decode(&e) != nil {
		w.WriteHeader(400)
		return
	}
	m := e.Proof
	s.mu.Lock()
	expires := s.challenges[m.Nonce]
	delete(s.challenges, m.Nonce)
	s.mu.Unlock()
	if m.Op != "enroll" || time.Now().After(expires) || !bytes.Equal(m.Peer, p.Hash([]byte(e.Code))) || !m.Valid(s.id) {
		w.WriteHeader(403)
		return
	}
	s.mu.Lock()
	id, err := s.registerLocked(e.Code, m.Key)
	s.mu.Unlock()
	if err != nil {
		w.WriteHeader(403)
		return
	}
	json.NewEncoder(w).Encode(p.Identity{Hub: s.id, ID: id})
}

func (s *mockHub) signal(w http.ResponseWriter, r *http.Request) {
	headerToken := mockBearer(r.Header.Get("Authorization"))
	ws, err := websocket.Accept(w, r, nil)
	if err != nil {
		return
	}
	defer ws.CloseNow()
	ws.SetReadLimit(4096)
	ctx, cancel := context.WithCancel(r.Context())
	defer cancel()
	auth, done := context.WithTimeout(ctx, 8*time.Second)
	defer done()
	challenge := s.challenge()
	var proof p.Message
	if wsjson.Write(auth, ws, challenge) != nil || wsjson.Read(auth, ws, &proof) != nil || proof.Op != "auth" ||
		proof.Nonce != challenge.Nonce || !proof.Valid(s.id) {
		return
	}
	// 访问令牌可来自 Authorization Bearer 头或 proof.Body，两者均缺失时保持旧接入码模式。
	token := headerToken
	if token == "" {
		token = proof.Body
	}
	s.mu.Lock()
	account := false
	var userID, sessionID, accessMode string
	var receive, requirePassword bool
	if token == "" {
		if !s.allowedLocked(proof.From, proof.Key) {
			s.mu.Unlock()
			_ = wsjson.Write(auth, ws, p.Envelope{Message: p.Message{Op: "revoked"}})
			return
		}
	} else {
		sess, user, dev, ok := s.accountSessionByTokenLocked(token)
		if !ok || sess.deviceID != proof.From || !bytes.Equal(dev.pub, proof.Key) ||
			user.disabled || dev.disabled || sess.revoked || time.Now().After(sess.accessExpires) || time.Now().After(sess.refreshExpires) {
			s.mu.Unlock()
			_ = wsjson.Write(auth, ws, p.Envelope{Message: p.Message{Op: "revoked"}})
			return
		}
		dev.lastSeen = time.Now().Unix()
		account = true
		userID = sess.userID
		sessionID = sess.id
		receive = dev.receiving
		accessMode, requirePassword = mockNormalizeAccessMode(dev.accessMode, dev.requirePassword)
	}
	c := &mockClient{
		id:              proof.From,
		key:             append([]byte(nil), proof.Key...),
		out:             make(chan p.Envelope, 64),
		end:             cancel,
		account:         account,
		userID:          userID,
		sessionID:       sessionID,
		receive:         receive,
		accessMode:      accessMode,
		requirePassword: requirePassword,
	}
	if old := s.leases[c.id]; old != nil {
		old.end()
		old.silent = true
		s.removeLocked(old, true)
	}
	// 同一个已认证身份重连信令时，恢复其现有会话的停止与撤销通知。
	for _, room := range s.rooms {
		for i, prev := range room.sides {
			if prev.id == c.id && bytes.Equal(prev.key, c.key) && room.active {
				room.sides[i] = c
			}
		}
	}
	s.leases[c.id] = c
	c.send(p.Message{Op: "online", From: c.id, Hub: s.id})
	if c.account {
		s.broadcastDevicesLocked(c.userID)
	}
	s.mu.Unlock()
	defer func() { s.mu.Lock(); defer s.mu.Unlock(); s.removeLocked(c, false) }()
	ws.SetReadLimit(p.MaxSignal)
	go func() {
		defer cancel()
		for {
			select {
			case <-ctx.Done():
				return
			case e := <-c.out:
				timed, end := context.WithTimeout(ctx, 5*time.Second)
				err := wsjson.Write(timed, ws, e)
				end()
				if err != nil {
					return
				}
			}
		}
	}()
	for {
		var m p.Message
		if wsjson.Read(ctx, ws, &m) != nil || m.From != c.id || !bytes.Equal(c.key, m.Key) || !m.Valid(s.id) {
			return
		}
		s.mu.Lock()
		if s.leases[c.id] != c {
			s.mu.Unlock()
			return
		}
		s.route(c, m)
		s.mu.Unlock()
	}
}

func (c *mockClient) emit(e p.Envelope) {
	select {
	case c.out <- e:
	default:
		c.end()
	}
}

func (c *mockClient) send(m p.Message) { c.emit(p.Envelope{Message: m}) }

func (s *mockHub) route(c *mockClient, m p.Message) {
	fail := func() { c.send(p.Message{Op: "unavailable", SID: m.SID}) }
	switch m.Op {
	case "ping":
		c.send(p.Message{Op: "pong"})
		return
	case "policy":
		if c.account && strings.HasPrefix(strings.TrimSpace(m.Body), "{") {
			var cfg struct {
				Receive         *bool   `json:"receive"`
				RequirePassword *bool   `json:"require_password"`
				AccessMode      *string `json:"access_mode"`
			}
			if json.Unmarshal([]byte(m.Body), &cfg) != nil {
				return
			}
			mode, req, err := mockResolveAccessMode(c.accessMode, cfg.AccessMode, cfg.RequirePassword)
			if err != nil {
				return
			}
			if cfg.Receive != nil {
				c.receive = *cfg.Receive
			}
			c.accessMode, c.requirePassword = mode, req
		} else {
			// 旧设备和简单字符串策略保持原有语义，不改动账号设备的访问验证模式。
			c.receive = m.Body == "receive"
		}
		if !c.receive {
			c.openUntil = time.Time{}
		}
		if c.account {
			if d := s.accountDevices[c.id]; d != nil && d.userID == c.userID {
				d.receiving = c.receive
				d.accessMode = c.accessMode
				d.requirePassword = c.requirePassword
				d.lastSeen = time.Now().Unix()
			}
			s.broadcastDevicesLocked(c.userID)
		}
		return
	case "window":
		c.openUntil = time.Time{}
		if m.Body == "open" && c.receive {
			c.openUntil = time.Now().Add(120 * time.Second)
		}
		return
	case "presence":
		target := s.leases[m.To]
		msg := p.Message{Op: "presence", To: m.To}
		allowed := target != nil && target.receive && bytes.Equal(target.key, m.Peer)
		if allowed && (c.account || target.account) {
			allowed = c.account && target.account && c.userID == target.userID
		}
		if allowed {
			msg.Body = "online"
		}
		c.send(msg)
		return
	}
	if !p.ValidSID(m.SID) {
		return
	}
	other := s.leases[m.To]
	roomID := m.SID
	room := s.rooms[roomID]
	if m.Op == "invite" {
		if other == nil || other == c || !other.receive || room != nil || !p.ValidKind(m.Kind) || m.Gen != 1 ||
			(m.Kind == "pair" && (c.account || other.account)) ||
			((c.account || other.account) && (!c.account || !other.account || c.userID != other.userID)) ||
			(m.Kind == "pair" && (time.Now().After(other.openUntil) || m.Direct)) ||
			(m.Kind != "pair" && !bytes.Equal(other.key, m.Peer)) {
			fail()
			return
		}
		for _, existing := range s.rooms {
			if (existing.sides[0] == other || existing.sides[1] == other || existing.sides[0] == c || existing.sides[1] == c) && !existing.active {
				fail()
				return
			}
		}
		ctx, cancel := context.WithCancel(context.Background())
		room = &mockRoom{invite: m, sides: [2]*mockClient{c, other}, ctx: ctx, cancel: cancel, created: time.Now()}
		s.rooms[roomID] = room
		other.send(m)
		return
	}
	if room == nil {
		return
	}
	side := 0
	if room.sides[1] == c {
		side = 1
	}
	if room.sides[side] != c || room.sides[1-side].id != m.To {
		return
	}
	peer := room.sides[1-side]
	if m.Op == "stop" || m.Op == "deny" {
		peer.send(m)
		s.closeLocked(room)
		return
	}
	if other != peer || m.Kind != room.invite.Kind || !bytes.Equal(m.Peer, peer.key) {
		return
	}
	if m.Op == "ready" && !room.ready && side == 1 && m.Body == room.invite.Hash() {
		room.ready = true
		for role, device := range room.sides {
			e := p.Envelope{Message: m}
			if role == 1 {
				e.Message = p.Message{Op: "reserved", SID: m.SID}
			}
			for k := p.Control; k <= p.Media; k++ {
				if k != p.Control && m.Kind == "pair" {
					break
				}
				token := p.Random(32)
				s.tickets[token] = mockTicket{room: room, side: role, channel: k, expires: time.Now().Add(30 * time.Second)}
				e.Tickets = append(e.Tickets, token)
			}
			device.emit(e)
		}
		return
	}
	if !room.ready {
		return
	}
	switch m.Op {
	case "offer", "answer", "direct", "commit", "ack":
		if m.Op == "ack" && side == 1 && !room.active {
			room.active = true
			room.direct = m.Gen == 1
			if room.direct {
				for token, t := range s.tickets {
					if t.room == room {
						delete(s.tickets, token)
					}
				}
			}
		}
		peer.send(m)
	}
}

func (s *mockHub) closeLocked(room *mockRoom) {
	room.cancel()
	delete(s.rooms, room.invite.SID)
	for token, t := range s.tickets {
		if t.room == room {
			delete(s.tickets, token)
		}
	}
}

func (s *mockHub) removeLocked(c *mockClient, forced bool) {
	if s.leases[c.id] == c {
		delete(s.leases, c.id)
	}
	for _, room := range s.rooms {
		if (room.sides[0] == c || room.sides[1] == c) && (forced || !room.active) {
			for _, side := range room.sides {
				if side != c {
					op := "unavailable"
					if forced {
						op = "withdrawn"
					}
					side.send(p.Message{Op: op, SID: room.invite.SID})
				}
			}
			s.closeLocked(room)
		}
	}
	if c.account && !c.silent {
		// 账号连接上下线后向同账号其余在线设备广播最新目录。
		s.broadcastDevicesLocked(c.userID)
	}
}

func (s *mockHub) bind(b p.Bind, ws *websocket.Conn) (*mockBridge, *mockRoom, int) {
	s.mu.Lock()
	defer s.mu.Unlock()
	t, ok := s.tickets[b.Ticket]
	if !ok || time.Now().After(t.expires) || b.Channel != t.channel || b.SID != t.room.invite.SID {
		return nil, nil, 0
	}
	room := t.room
	if !room.active || room.direct || room.ctx.Err() != nil || s.leases[room.sides[t.side].id] != room.sides[t.side] {
		return nil, nil, 0
	}
	delete(s.tickets, b.Ticket)
	v := room.channels[b.Channel]
	if v == nil {
		ctx, cancel := context.WithCancel(room.ctx)
		v = &mockBridge{joined: make(chan struct{}), ctx: ctx, cancel: cancel}
		room.channels[b.Channel] = v
	}
	v.sockets[t.side] = ws
	if v.sockets[1-t.side] != nil {
		v.joinedOnce.Do(func() { close(v.joined) })
	}
	return v, room, t.side
}

func (s *mockHub) relay(w http.ResponseWriter, r *http.Request) {
	ws, err := websocket.Accept(w, r, nil)
	if err != nil {
		return
	}
	defer ws.CloseNow()
	ws.SetReadLimit(1024)
	auth, end := context.WithTimeout(r.Context(), 6*time.Second)
	defer end()
	var b p.Bind
	if wsjson.Read(auth, ws, &b) != nil {
		return
	}
	v, room, side := s.bind(b, ws)
	if v == nil {
		return
	}
	defer v.cancel()
	if b.Channel != p.Data {
		defer room.cancel()
	}
	select {
	case <-auth.Done():
		return
	case <-v.ctx.Done():
		return
	case <-v.joined:
	}
	// 两端均已绑定后才转发二进制密文。
	ws.SetReadLimit(16384)
	peer := v.sockets[1-side]
	for {
		kind, data, err := ws.Read(v.ctx)
		if err != nil || kind != websocket.MessageBinary || len(data) == 0 {
			return
		}
		timed, cancel := context.WithTimeout(v.ctx, 5*time.Second)
		err = peer.Write(timed, kind, data)
		cancel()
		if err != nil {
			return
		}
		s.forwarded.Add(int64(len(data)))
	}
}

// mockBearer 解析 Authorization 中的 Bearer 令牌。
func mockBearer(header string) string {
	value := strings.TrimSpace(header)
	if len(value) > 7 && strings.EqualFold(value[:7], "Bearer ") {
		return strings.TrimSpace(value[7:])
	}
	return ""
}

// mockNormalizeEmail 归一化邮箱；仅用于内存测试桩，规则与后端保持一致的关键边界。
func mockNormalizeEmail(raw string) (string, error) {
	if strings.ContainsAny(raw, "\r\n") {
		return "", errMockDenied
	}
	for _, r := range raw {
		if r < 0x20 || r == 0x7f {
			return "", errMockDenied
		}
	}
	email := strings.ToLower(strings.TrimSpace(raw))
	if email == "" || len(email) > 254 || strings.Count(email, "@") != 1 || strings.ContainsAny(email, " \t") {
		return "", errMockDenied
	}
	parts := strings.SplitN(email, "@", 2)
	if parts[0] == "" || parts[1] == "" || !strings.Contains(parts[1], ".") {
		return "", errMockDenied
	}
	return email, nil
}

// mockValidAccessMode 判断访问模式是否为三种合法枚举之一。
func mockValidAccessMode(mode string) bool {
	return mode == p.AccessDirect || mode == p.AccessFixedPassword || mode == p.AccessOneTimePassword
}

// mockNormalizeAccessMode 兼容空值或异常数据，保证模式与 require_password 一致。
func mockNormalizeAccessMode(mode string, requirePassword bool) (string, bool) {
	if !mockValidAccessMode(mode) {
		if requirePassword {
			mode = p.AccessFixedPassword
		} else {
			mode = p.AccessDirect
		}
	}
	return mode, mode != p.AccessDirect
}

// mockResolveAccessMode 按显式 access_mode 优先、其次 require_password、否则保持原值的规则计算策略。
func mockResolveAccessMode(current string, accessMode *string, requirePassword *bool) (string, bool, error) {
	if accessMode != nil {
		if !mockValidAccessMode(*accessMode) {
			return "", false, errMockDenied
		}
		return *accessMode, *accessMode != p.AccessDirect, nil
	}
	if requirePassword != nil {
		if *requirePassword {
			return p.AccessFixedPassword, true, nil
		}
		return p.AccessDirect, false, nil
	}
	mode, req := mockNormalizeAccessMode(current, false)
	return mode, req, nil
}

func mockWriteJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	_ = json.NewEncoder(w).Encode(v)
}

func mockWriteError(w http.ResponseWriter, status int, code, message string) {
	mockWriteJSON(w, status, struct {
		Code  string `json:"code"`
		Error string `json:"error"`
	}{Code: code, Error: message})
}

func mockDecodeJSON(w http.ResponseWriter, r *http.Request, maxBytes int64, v any) bool {
	r.Body = http.MaxBytesReader(w, r.Body, maxBytes)
	if err := json.NewDecoder(r.Body).Decode(v); err != nil {
		mockWriteError(w, http.StatusBadRequest, "invalid_request", "请求格式错误")
		return false
	}
	return true
}

func mockDeviceName(raw string) (string, error) {
	name := strings.TrimSpace(raw)
	if n := utf8.RuneCountInString(name); n < 1 || n > 64 {
		return "", errMockDenied
	}
	return name, nil
}

func (s *mockHub) nextAccountDeviceIDLocked() (string, error) {
	for i := 0; i < 20; i++ {
		n, err := rand.Int(rand.Reader, big.NewInt(1000000000000))
		if err != nil {
			return "", err
		}
		id := fmt.Sprintf("%012d", n.Int64())
		if _, ok := s.devices[id]; ok {
			continue
		}
		if _, ok := s.accountDevices[id]; ok {
			continue
		}
		return id, nil
	}
	return "", errMockDenied
}

func (s *mockHub) userSummary(u *mockUser) p.UserSummary {
	return p.UserSummary{ID: u.id, Email: u.email, Nickname: u.nickname, Disabled: u.disabled, CreatedAt: u.createdAt}
}

func (s *mockHub) deviceOnlineLocked(d *mockAccountDevice) bool {
	c := s.leases[d.id]
	return c != nil && c.account && c.userID == d.userID && bytes.Equal(c.key, d.pub)
}

func (s *mockHub) accountDeviceSummaryLocked(d *mockAccountDevice, selfID string) p.DeviceSummary {
	mode, req := mockNormalizeAccessMode(d.accessMode, d.requirePassword)
	return p.DeviceSummary{
		ID:              d.id,
		Pub:             append([]byte(nil), d.pub...),
		Name:            d.name,
		OS:              d.os,
		Online:          s.deviceOnlineLocked(d),
		Receiving:       d.receiving,
		RequirePassword: req,
		AccessMode:      mode,
		LastSeen:        d.lastSeen,
		Self:            d.id == selfID,
	}
}

func (s *mockHub) userDevicesLocked(userID, selfID string, includeDisabled bool) []p.DeviceSummary {
	var devices []*mockAccountDevice
	for _, d := range s.accountDevices {
		if d.userID == userID && (includeDisabled || !d.disabled) {
			devices = append(devices, d)
		}
	}
	sort.SliceStable(devices, func(i, j int) bool {
		if devices[i].name != devices[j].name {
			return devices[i].name < devices[j].name
		}
		return devices[i].id < devices[j].id
	})
	list := make([]p.DeviceSummary, 0, len(devices))
	for _, d := range devices {
		list = append(list, s.accountDeviceSummaryLocked(d, selfID))
	}
	return list
}

func (s *mockHub) broadcastDevicesLocked(userID string) {
	if userID == "" {
		return
	}
	list := s.userDevicesLocked(userID, "", false)
	body, err := json.Marshal(list)
	if err != nil {
		return
	}
	msg := p.Message{Op: "devices", Hub: s.id, Body: string(body)}
	for _, c := range s.leases {
		if c.account && c.userID == userID {
			c.send(msg)
		}
	}
}

// lookupAccessLocked 按访问令牌查找账号会话，区分无效令牌与已吊销会话。
func (s *mockHub) lookupAccessLocked(token string) (*mockSession, *mockUser, *mockAccountDevice, string) {
	sid, ok := s.accessTokens[token]
	if !ok {
		return nil, nil, nil, "invalid_token"
	}
	sess := s.sessions[sid]
	if sess == nil {
		return nil, nil, nil, "invalid_token"
	}
	if sess.revoked {
		return sess, nil, nil, "session_revoked"
	}
	now := time.Now()
	if now.After(sess.accessExpires) || now.After(sess.refreshExpires) {
		return sess, nil, nil, "invalid_token"
	}
	user := s.users[sess.userID]
	dev := s.accountDevices[sess.deviceID]
	if user == nil || dev == nil || user.disabled || dev.disabled || dev.userID != sess.userID || !bytes.Equal(dev.pub, sess.pub) {
		sess.revoked = true
		return sess, nil, nil, "session_revoked"
	}
	return sess, user, dev, ""
}

func (s *mockHub) accountSessionByTokenLocked(token string) (*mockSession, *mockUser, *mockAccountDevice, bool) {
	sess, user, dev, code := s.lookupAccessLocked(token)
	if code != "" {
		return sess, nil, nil, false
	}
	return sess, user, dev, true
}

func (s *mockHub) accountForRequestLocked(r *http.Request) (*mockSession, *mockUser, *mockAccountDevice, int, string, string) {
	token := mockBearer(r.Header.Get("Authorization"))
	if token == "" {
		return nil, nil, nil, http.StatusUnauthorized, "invalid_token", "缺少或无效的访问令牌"
	}
	sess, user, dev, code := s.lookupAccessLocked(token)
	switch code {
	case "":
		return sess, user, dev, 0, "", ""
	case "session_revoked":
		return sess, nil, nil, http.StatusUnauthorized, "session_revoked", "会话已失效，请重新登录"
	default:
		return nil, nil, nil, http.StatusUnauthorized, "invalid_token", "访问令牌无效或已过期"
	}
}

func (s *mockHub) clientAllowedLocked(c *mockClient) bool {
	if c.account {
		sess := s.sessions[c.sessionID]
		if sess == nil || sess.revoked {
			return false
		}
		now := time.Now()
		if now.After(sess.accessExpires) || now.After(sess.refreshExpires) {
			return false
		}
		user := s.users[c.userID]
		dev := s.accountDevices[c.id]
		return user != nil && !user.disabled && dev != nil && !dev.disabled &&
			dev.userID == c.userID && sess.deviceID == c.id && sess.userID == c.userID && bytes.Equal(dev.pub, c.key)
	}
	return s.allowedLocked(c.id, c.key)
}

// kickLocked 向匹配的账号连接发送 revoked、移除租约并广播受影响账号的最新设备目录。
func (s *mockHub) kickLocked(match func(*mockClient) bool) {
	var kicked []*mockClient
	affected := map[string]bool{}
	for _, c := range s.leases {
		if c.account && match(c) {
			c.silent = true
			c.send(p.Message{Op: "revoked"})
			if c.userID != "" {
				affected[c.userID] = true
			}
			kicked = append(kicked, c)
		}
	}
	for _, c := range kicked {
		s.removeLocked(c, true)
		time.AfterFunc(200*time.Millisecond, c.end)
	}
	for userID := range affected {
		s.broadcastDevicesLocked(userID)
	}
}

// bindAccountDeviceLocked 绑定或复用设备公钥；跨账号换绑时踢断旧账号在线连接并吊销旧会话。
func (s *mockHub) bindAccountDeviceLocked(userID string, proof p.Message, name string, os int) (*mockAccountDevice, error) {
	if id, ok := s.accountByPub[string(proof.Key)]; ok {
		if d := s.accountDevices[id]; d != nil {
			if d.disabled {
				return nil, errMockDenied
			}
			if d.userID != userID {
				oldUser := d.userID
				d.userID = userID
				for _, sess := range s.sessions {
					if sess.deviceID == d.id {
						sess.revoked = true
					}
				}
				if c := s.leases[d.id]; c != nil && c.account {
					c.silent = true
					c.send(p.Message{Op: "revoked"})
					s.removeLocked(c, true)
					time.AfterFunc(200*time.Millisecond, c.end)
				}
				s.broadcastDevicesLocked(oldUser)
			}
			d.name = name
			d.os = os
			d.lastSeen = time.Now().Unix()
			return d, nil
		}
	}
	id, err := s.nextAccountDeviceIDLocked()
	if err != nil {
		return nil, err
	}
	now := time.Now().Unix()
	d := &mockAccountDevice{
		id:              id,
		userID:          userID,
		pub:             append([]byte(nil), proof.Key...),
		name:            name,
		os:              os,
		receiving:       os != 4,
		requirePassword: false,
		accessMode:      p.AccessDirect,
		createdAt:       now,
		lastSeen:        now,
	}
	s.accountDevices[id] = d
	s.accountByPub[string(d.pub)] = id
	return d, nil
}

func (s *mockHub) issueSessionLocked(userID string, dev *mockAccountDevice) *mockSession {
	now := time.Now()
	sess := &mockSession{
		id:             p.Random(16),
		userID:         userID,
		deviceID:       dev.id,
		pub:            append([]byte(nil), dev.pub...),
		accessToken:    p.Random(32),
		refreshToken:   p.Random(32),
		accessExpires:  now.Add(2 * time.Hour),
		refreshExpires: now.Add(24 * time.Hour),
	}
	s.sessions[sess.id] = sess
	s.accessTokens[sess.accessToken] = sess.id
	s.refreshTokens[sess.refreshToken] = sess.id
	return sess
}

func (s *mockHub) authResponseLocked(user *mockUser, sess *mockSession, dev *mockAccountDevice) p.AuthResponse {
	return p.AuthResponse{
		Hub:            s.id,
		User:           s.userSummary(user),
		Device:         s.accountDeviceSummaryLocked(dev, dev.id),
		AccessToken:    sess.accessToken,
		AccessExpires:  sess.accessExpires.Unix(),
		RefreshToken:   sess.refreshToken,
		RefreshExpires: sess.refreshExpires.Unix(),
	}
}

// verifyBindProof 校验并一次性消耗账号绑定 challenge，区分签名失败与时钟偏差。
func (s *mockHub) verifyBindProof(email string, proof p.Message) (string, string) {
	s.mu.Lock()
	expires, ok := s.challenges[proof.Nonce]
	if ok {
		delete(s.challenges, proof.Nonce)
	}
	s.mu.Unlock()
	if proof.Op != "bind" || !ok || time.Now().After(expires) ||
		!bytes.Equal(proof.Peer, p.Hash([]byte(email))) || !proof.ValidSignature(s.id) {
		return "invalid_proof", "设备签名校验失败"
	}
	if !proof.ValidWindow(time.Now().Unix()) {
		return "clock_skew", "设备系统时间与服务器偏差过大，请同步本机系统时间后重试"
	}
	return "", ""
}

func (s *mockHub) emailCodeKey(email, purpose string) string {
	return email + "\x00" + purpose
}

func (s *mockHub) checkEmailCodeLocked(email, purpose, code string) (string, string) {
	rec := s.emailCodes[s.emailCodeKey(email, purpose)]
	if rec == nil || rec.used {
		return "invalid_code", "验证码无效"
	}
	if time.Now().After(rec.expires) {
		rec.used = true
		return "code_expired", "验证码已过期"
	}
	if strings.TrimSpace(code) != rec.code {
		rec.attempts++
		if rec.attempts >= 5 {
			rec.used = true
		}
		return "invalid_code", "验证码无效"
	}
	rec.used = true
	delete(s.emailCodes, s.emailCodeKey(email, purpose))
	return "", ""
}

func (s *mockHub) testCode(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodGet {
		mockWriteError(w, http.StatusMethodNotAllowed, "method_not_allowed", "不支持的请求方法")
		return
	}
	email := strings.ToLower(strings.TrimSpace(r.URL.Query().Get("email")))
	if email == "" {
		mockWriteError(w, http.StatusBadRequest, "invalid_email", "邮箱格式不正确")
		return
	}
	s.mu.Lock()
	var latest *mockEmailCode
	for _, rec := range s.emailCodes {
		if rec.email == email && (latest == nil || rec.issuedAt.After(latest.issuedAt)) {
			latest = rec
		}
	}
	var code, purpose string
	if latest != nil {
		code, purpose = latest.code, latest.purpose
	}
	s.mu.Unlock()
	if code == "" {
		mockWriteError(w, http.StatusNotFound, "code_not_found", "验证码不存在")
		return
	}
	mockWriteJSON(w, http.StatusOK, struct {
		Email   string `json:"email"`
		Purpose string `json:"purpose"`
		Code    string `json:"code"`
	}{Email: email, Purpose: purpose, Code: code})
}

func (s *mockHub) authChallenge(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodGet {
		mockWriteError(w, http.StatusMethodNotAllowed, "method_not_allowed", "不支持的请求方法")
		return
	}
	v := s.challenge()
	s.mu.Lock()
	if len(s.challenges) >= 4096 {
		s.mu.Unlock()
		mockWriteError(w, http.StatusTooManyRequests, "too_many_requests", "请求过多，请稍后再试")
		return
	}
	s.challenges[v.Nonce] = time.Unix(v.Expires, 0)
	s.mu.Unlock()
	mockWriteJSON(w, http.StatusOK, struct {
		Op      string `json:"op"`
		Hub     string `json:"hub"`
		Nonce   string `json:"nonce"`
		Expires int64  `json:"expires"`
	}{Op: v.Op, Hub: v.Hub, Nonce: v.Nonce, Expires: v.Expires})
}

func (s *mockHub) authSendCode(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		mockWriteError(w, http.StatusMethodNotAllowed, "method_not_allowed", "不支持的请求方法")
		return
	}
	var req struct {
		Email   string `json:"email"`
		Purpose string `json:"purpose"`
	}
	if !mockDecodeJSON(w, r, 8192, &req) {
		return
	}
	email, err := mockNormalizeEmail(req.Email)
	if err != nil {
		mockWriteError(w, http.StatusBadRequest, "invalid_email", "邮箱格式不正确")
		return
	}
	if req.Purpose != "register" && req.Purpose != "reset_password" {
		mockWriteError(w, http.StatusBadRequest, "invalid_purpose", "验证码用途无效")
		return
	}
	s.mu.Lock()
	user := s.usersByEmail[email]
	if req.Purpose == "register" && user != nil {
		s.mu.Unlock()
		mockWriteError(w, http.StatusConflict, "email_exists", "该邮箱已注册")
		return
	}
	if req.Purpose == "reset_password" && user == nil {
		s.mu.Unlock()
		mockWriteError(w, http.StatusNotFound, "account_not_found", "账号不存在")
		return
	}
	n, err := rand.Int(rand.Reader, big.NewInt(1000000))
	if err != nil {
		s.mu.Unlock()
		mockWriteError(w, http.StatusInternalServerError, "internal_error", "服务暂时不可用")
		return
	}
	code := fmt.Sprintf("%06d", n.Int64())
	now := time.Now()
	s.emailCodes[s.emailCodeKey(email, req.Purpose)] = &mockEmailCode{
		email: email, purpose: req.Purpose, code: code, issuedAt: now, expires: now.Add(5 * time.Minute),
	}
	s.mu.Unlock()
	mockWriteJSON(w, http.StatusOK, map[string]bool{"ok": true})
}

func (s *mockHub) authRegister(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		mockWriteError(w, http.StatusMethodNotAllowed, "method_not_allowed", "不支持的请求方法")
		return
	}
	var req struct {
		Email    string `json:"email"`
		Password string `json:"password"`
		Code     string `json:"code"`
		Nickname string `json:"nickname"`
		Device   struct {
			Name  string    `json:"name"`
			OS    int       `json:"os"`
			Proof p.Message `json:"proof"`
		} `json:"device"`
	}
	if !mockDecodeJSON(w, r, 32768, &req) {
		return
	}
	email, err := mockNormalizeEmail(req.Email)
	if err != nil {
		mockWriteError(w, http.StatusBadRequest, "invalid_email", "邮箱格式不正确")
		return
	}
	if len(req.Password) < 8 || len(req.Password) > 128 {
		mockWriteError(w, http.StatusBadRequest, "invalid_password", "密码长度需为 8~128 位")
		return
	}
	name, err := mockDeviceName(req.Device.Name)
	if err != nil {
		mockWriteError(w, http.StatusBadRequest, "invalid_device_name", "设备名长度需为 1~64 个字符")
		return
	}
	if req.Device.OS < 1 || req.Device.OS > 4 {
		mockWriteError(w, http.StatusBadRequest, "invalid_device_os", "设备系统类型无效")
		return
	}
	if code, msg := s.verifyBindProof(email, req.Device.Proof); code != "" {
		mockWriteError(w, http.StatusForbidden, code, msg)
		return
	}
	s.mu.Lock()
	if s.usersByEmail[email] != nil {
		s.mu.Unlock()
		mockWriteError(w, http.StatusConflict, "email_exists", "该邮箱已注册")
		return
	}
	if code, msg := s.checkEmailCodeLocked(email, "register", req.Code); code != "" {
		s.mu.Unlock()
		mockWriteError(w, http.StatusBadRequest, code, msg)
		return
	}
	user := &mockUser{id: p.Random(16), email: email, nickname: strings.TrimSpace(req.Nickname), password: req.Password, createdAt: time.Now().Unix()}
	s.users[user.id] = user
	s.usersByEmail[email] = user
	dev, err := s.bindAccountDeviceLocked(user.id, req.Device.Proof, name, req.Device.OS)
	if err != nil {
		delete(s.users, user.id)
		delete(s.usersByEmail, email)
		s.mu.Unlock()
		mockWriteError(w, http.StatusForbidden, "device_disabled", "该设备已被禁用或解绑")
		return
	}
	sess := s.issueSessionLocked(user.id, dev)
	resp := s.authResponseLocked(user, sess, dev)
	s.broadcastDevicesLocked(user.id)
	s.mu.Unlock()
	mockWriteJSON(w, http.StatusOK, resp)
}

func (s *mockHub) authLogin(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		mockWriteError(w, http.StatusMethodNotAllowed, "method_not_allowed", "不支持的请求方法")
		return
	}
	var req struct {
		Email    string `json:"email"`
		Password string `json:"password"`
		Device   struct {
			Name  string    `json:"name"`
			OS    int       `json:"os"`
			Proof p.Message `json:"proof"`
		} `json:"device"`
	}
	if !mockDecodeJSON(w, r, 32768, &req) {
		return
	}
	email, err := mockNormalizeEmail(req.Email)
	if err != nil {
		mockWriteError(w, http.StatusBadRequest, "invalid_email", "邮箱格式不正确")
		return
	}
	name, err := mockDeviceName(req.Device.Name)
	if err != nil {
		mockWriteError(w, http.StatusBadRequest, "invalid_device_name", "设备名长度需为 1~64 个字符")
		return
	}
	if req.Device.OS < 1 || req.Device.OS > 4 {
		mockWriteError(w, http.StatusBadRequest, "invalid_device_os", "设备系统类型无效")
		return
	}
	if code, msg := s.verifyBindProof(email, req.Device.Proof); code != "" {
		mockWriteError(w, http.StatusForbidden, code, msg)
		return
	}
	s.mu.Lock()
	user := s.usersByEmail[email]
	if user == nil || user.password != req.Password {
		s.mu.Unlock()
		mockWriteError(w, http.StatusUnauthorized, "invalid_credentials", "邮箱或密码错误")
		return
	}
	if user.disabled {
		s.mu.Unlock()
		mockWriteError(w, http.StatusForbidden, "account_disabled", "账号已被禁用")
		return
	}
	dev, err := s.bindAccountDeviceLocked(user.id, req.Device.Proof, name, req.Device.OS)
	if err != nil {
		s.mu.Unlock()
		mockWriteError(w, http.StatusForbidden, "device_disabled", "该设备已被禁用或解绑")
		return
	}
	sess := s.issueSessionLocked(user.id, dev)
	resp := s.authResponseLocked(user, sess, dev)
	s.broadcastDevicesLocked(user.id)
	s.mu.Unlock()
	mockWriteJSON(w, http.StatusOK, resp)
}

func (s *mockHub) authResetPassword(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		mockWriteError(w, http.StatusMethodNotAllowed, "method_not_allowed", "不支持的请求方法")
		return
	}
	var req struct {
		Email       string `json:"email"`
		Code        string `json:"code"`
		NewPassword string `json:"new_password"`
	}
	if !mockDecodeJSON(w, r, 16384, &req) {
		return
	}
	email, err := mockNormalizeEmail(req.Email)
	if err != nil {
		mockWriteError(w, http.StatusBadRequest, "invalid_email", "邮箱格式不正确")
		return
	}
	if len(req.NewPassword) < 8 || len(req.NewPassword) > 128 {
		mockWriteError(w, http.StatusBadRequest, "invalid_password", "密码长度需为 8~128 位")
		return
	}
	s.mu.Lock()
	user := s.usersByEmail[email]
	if user == nil {
		s.mu.Unlock()
		mockWriteError(w, http.StatusNotFound, "account_not_found", "账号不存在")
		return
	}
	if code, msg := s.checkEmailCodeLocked(email, "reset_password", req.Code); code != "" {
		s.mu.Unlock()
		mockWriteError(w, http.StatusBadRequest, code, msg)
		return
	}
	user.password = req.NewPassword
	for _, sess := range s.sessions {
		if sess.userID == user.id {
			sess.revoked = true
		}
	}
	s.kickLocked(func(c *mockClient) bool { return c.account && c.userID == user.id })
	s.mu.Unlock()
	mockWriteJSON(w, http.StatusOK, map[string]bool{"ok": true})
}

func (s *mockHub) authRefresh(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		mockWriteError(w, http.StatusMethodNotAllowed, "method_not_allowed", "不支持的请求方法")
		return
	}
	var req struct {
		RefreshToken string `json:"refresh_token"`
	}
	if !mockDecodeJSON(w, r, 8192, &req) {
		return
	}
	s.mu.Lock()
	sid, ok := s.refreshTokens[strings.TrimSpace(req.RefreshToken)]
	if !ok {
		s.mu.Unlock()
		mockWriteError(w, http.StatusUnauthorized, "invalid_token", "刷新令牌无效")
		return
	}
	sess := s.sessions[sid]
	if sess == nil || sess.revoked {
		s.mu.Unlock()
		mockWriteError(w, http.StatusUnauthorized, "session_revoked", "会话已失效，请重新登录")
		return
	}
	if time.Now().After(sess.refreshExpires) {
		sess.revoked = true
		s.mu.Unlock()
		mockWriteError(w, http.StatusUnauthorized, "session_revoked", "会话已失效，请重新登录")
		return
	}
	user := s.users[sess.userID]
	dev := s.accountDevices[sess.deviceID]
	if user == nil || dev == nil || user.disabled || dev.disabled || dev.userID != sess.userID || !bytes.Equal(dev.pub, sess.pub) {
		sess.revoked = true
		s.mu.Unlock()
		mockWriteError(w, http.StatusUnauthorized, "session_revoked", "会话已失效，请重新登录")
		return
	}
	delete(s.accessTokens, sess.accessToken)
	delete(s.refreshTokens, sess.refreshToken)
	now := time.Now()
	sess.accessToken = p.Random(32)
	sess.refreshToken = p.Random(32)
	sess.accessExpires = now.Add(2 * time.Hour)
	sess.refreshExpires = now.Add(24 * time.Hour)
	s.accessTokens[sess.accessToken] = sess.id
	s.refreshTokens[sess.refreshToken] = sess.id
	resp := s.authResponseLocked(user, sess, dev)
	s.mu.Unlock()
	mockWriteJSON(w, http.StatusOK, resp)
}

func (s *mockHub) authLogout(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		mockWriteError(w, http.StatusMethodNotAllowed, "method_not_allowed", "不支持的请求方法")
		return
	}
	s.mu.Lock()
	sess, _, _, status, code, msg := s.accountForRequestLocked(r)
	if status != 0 {
		s.mu.Unlock()
		mockWriteError(w, status, code, msg)
		return
	}
	sess.revoked = true
	s.kickLocked(func(c *mockClient) bool { return c.account && c.sessionID == sess.id })
	s.mu.Unlock()
	mockWriteJSON(w, http.StatusOK, map[string]bool{"ok": true})
}

func (s *mockHub) authAccount(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodDelete {
		mockWriteError(w, http.StatusMethodNotAllowed, "method_not_allowed", "不支持的请求方法")
		return
	}
	var req struct {
		Password string `json:"password"`
	}
	if !mockDecodeJSON(w, r, 8192, &req) {
		return
	}
	s.mu.Lock()
	_, user, _, status, code, msg := s.accountForRequestLocked(r)
	if status != 0 {
		s.mu.Unlock()
		mockWriteError(w, status, code, msg)
		return
	}
	if req.Password == "" {
		s.mu.Unlock()
		mockWriteError(w, http.StatusBadRequest, "invalid_request", "请输入当前账号密码")
		return
	}
	if user.password != req.Password {
		s.mu.Unlock()
		mockWriteError(w, http.StatusForbidden, "invalid_password", "当前密码不正确")
		return
	}
	for id, dev := range s.accountDevices {
		if dev.userID == user.id {
			delete(s.accountByPub, string(dev.pub))
			delete(s.accountDevices, id)
		}
	}
	for sid, sess := range s.sessions {
		if sess.userID == user.id {
			delete(s.accessTokens, sess.accessToken)
			delete(s.refreshTokens, sess.refreshToken)
			delete(s.sessions, sid)
		}
	}
	for key := range s.emailCodes {
		if strings.HasPrefix(key, user.email+"|") {
			delete(s.emailCodes, key)
		}
	}
	s.kickLocked(func(c *mockClient) bool { return c.account && c.userID == user.id })
	delete(s.usersByEmail, user.email)
	delete(s.users, user.id)
	s.mu.Unlock()
	mockWriteJSON(w, http.StatusOK, map[string]bool{"ok": true})
}

func (s *mockHub) authMe(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodGet {
		mockWriteError(w, http.StatusMethodNotAllowed, "method_not_allowed", "不支持的请求方法")
		return
	}
	s.mu.Lock()
	_, user, dev, status, code, msg := s.accountForRequestLocked(r)
	if status != 0 {
		s.mu.Unlock()
		mockWriteError(w, status, code, msg)
		return
	}
	info := p.AccountInfo{Hub: s.id, User: s.userSummary(user), Device: s.accountDeviceSummaryLocked(dev, dev.id)}
	s.mu.Unlock()
	mockWriteJSON(w, http.StatusOK, info)
}

func (s *mockHub) devicesList(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodGet {
		mockWriteError(w, http.StatusMethodNotAllowed, "method_not_allowed", "不支持的请求方法")
		return
	}
	s.mu.Lock()
	_, user, authDev, status, code, msg := s.accountForRequestLocked(r)
	if status != 0 {
		s.mu.Unlock()
		mockWriteError(w, status, code, msg)
		return
	}
	list := s.userDevicesLocked(user.id, authDev.id, false)
	s.mu.Unlock()
	mockWriteJSON(w, http.StatusOK, list)
}

func (s *mockHub) deviceAction(w http.ResponseWriter, r *http.Request) {
	deviceID := strings.TrimPrefix(r.URL.Path, "/v1/devices/")
	if deviceID == "" || strings.Contains(deviceID, "/") || !p.ValidID(deviceID) {
		mockWriteError(w, http.StatusNotFound, "device_not_found", "设备不存在")
		return
	}
	switch r.Method {
	case http.MethodPatch:
		s.devicePatch(w, r, deviceID)
	case http.MethodDelete:
		s.deviceDelete(w, r, deviceID)
	default:
		mockWriteError(w, http.StatusMethodNotAllowed, "method_not_allowed", "不支持的请求方法")
	}
}

func (s *mockHub) devicePatch(w http.ResponseWriter, r *http.Request, deviceID string) {
	var req struct {
		Name            *string `json:"name"`
		Receiving       *bool   `json:"receiving"`
		RequirePassword *bool   `json:"require_password"`
		AccessMode      *string `json:"access_mode"`
	}
	if !mockDecodeJSON(w, r, 8192, &req) {
		return
	}
	s.mu.Lock()
	_, user, authDev, status, code, msg := s.accountForRequestLocked(r)
	if status != 0 {
		s.mu.Unlock()
		mockWriteError(w, status, code, msg)
		return
	}
	target := s.accountDevices[deviceID]
	if target == nil || target.userID != user.id {
		s.mu.Unlock()
		mockWriteError(w, http.StatusNotFound, "device_not_found", "设备不存在")
		return
	}
	if target.disabled {
		s.mu.Unlock()
		mockWriteError(w, http.StatusForbidden, "device_disabled", "设备已被禁用或解绑")
		return
	}
	if req.Name != nil {
		name, err := mockDeviceName(*req.Name)
		if err != nil {
			s.mu.Unlock()
			mockWriteError(w, http.StatusBadRequest, "invalid_device_name", "设备名长度需为 1~64 个字符")
			return
		}
		target.name = name
	}
	if req.Receiving != nil {
		target.receiving = *req.Receiving
	}
	mode, reqPassword, err := mockResolveAccessMode(target.accessMode, req.AccessMode, req.RequirePassword)
	if err != nil {
		s.mu.Unlock()
		mockWriteError(w, http.StatusBadRequest, "invalid_access_mode", "访问验证模式无效")
		return
	}
	target.accessMode = mode
	target.requirePassword = reqPassword
	if c := s.leases[target.id]; c != nil && c.account && c.userID == target.userID && bytes.Equal(c.key, target.pub) {
		c.receive = target.receiving
		c.accessMode = target.accessMode
		c.requirePassword = target.requirePassword
		if !c.receive {
			c.openUntil = time.Time{}
		}
	}
	summary := s.accountDeviceSummaryLocked(target, authDev.id)
	s.broadcastDevicesLocked(user.id)
	s.mu.Unlock()
	mockWriteJSON(w, http.StatusOK, summary)
}

func (s *mockHub) deviceDelete(w http.ResponseWriter, r *http.Request, deviceID string) {
	s.mu.Lock()
	_, user, _, status, code, msg := s.accountForRequestLocked(r)
	if status != 0 {
		s.mu.Unlock()
		mockWriteError(w, status, code, msg)
		return
	}
	target := s.accountDevices[deviceID]
	if target == nil || target.userID != user.id {
		s.mu.Unlock()
		mockWriteError(w, http.StatusNotFound, "device_not_found", "设备不存在")
		return
	}
	if target.disabled {
		s.mu.Unlock()
		mockWriteError(w, http.StatusForbidden, "device_disabled", "设备已被禁用或解绑")
		return
	}
	delete(s.accountDevices, target.id)
	delete(s.accountByPub, string(target.pub))
	for _, sess := range s.sessions {
		if sess.deviceID == target.id {
			sess.revoked = true
		}
	}
	s.kickLocked(func(c *mockClient) bool { return c.account && c.id == target.id })
	s.broadcastDevicesLocked(user.id)
	s.mu.Unlock()
	mockWriteJSON(w, http.StatusOK, map[string]bool{"ok": true})
}

// newMockTLSConfig 生成测试用自签根 CA 与服务端证书（TLS 1.3 + IP SAN 127.0.0.1），
// 返回 TLS 配置与根 CA 的 DER base64，供内置 CA 固定信任测试使用。
func newMockTLSConfig() (*tls.Config, string, error) {
	now := time.Now()
	caKey, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		return nil, "", err
	}
	caTemplate := &x509.Certificate{
		SerialNumber:          big.NewInt(1),
		Subject:               pkix.Name{CommonName: "WWMM Test Root CA"},
		NotBefore:             now.Add(-time.Hour),
		NotAfter:              now.Add(24 * time.Hour),
		IsCA:                  true,
		BasicConstraintsValid: true,
		KeyUsage:              x509.KeyUsageCertSign | x509.KeyUsageDigitalSignature,
	}
	caDER, err := x509.CreateCertificate(rand.Reader, caTemplate, caTemplate, &caKey.PublicKey, caKey)
	if err != nil {
		return nil, "", err
	}
	caCert, err := x509.ParseCertificate(caDER)
	if err != nil {
		return nil, "", err
	}
	leafKey, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		return nil, "", err
	}
	leafTemplate := &x509.Certificate{
		SerialNumber: big.NewInt(2),
		Subject:      pkix.Name{CommonName: "127.0.0.1"},
		NotBefore:    now.Add(-time.Hour),
		NotAfter:     now.Add(24 * time.Hour),
		KeyUsage:     x509.KeyUsageDigitalSignature,
		ExtKeyUsage:  []x509.ExtKeyUsage{x509.ExtKeyUsageServerAuth},
		IPAddresses:  []net.IP{net.ParseIP("127.0.0.1")},
	}
	leafDER, err := x509.CreateCertificate(rand.Reader, leafTemplate, caCert, &leafKey.PublicKey, caKey)
	if err != nil {
		return nil, "", err
	}
	cfg := &tls.Config{
		MinVersion: tls.VersionTLS13,
		Certificates: []tls.Certificate{{
			Certificate: [][]byte{leafDER},
			PrivateKey:  leafKey,
		}},
	}
	return cfg, base64.StdEncoding.EncodeToString(caDER), nil
}

func (s *mockHub) Run(ctx context.Context) {
	ticker := time.NewTicker(500 * time.Millisecond)
	defer ticker.Stop()
	for {
		select {
		case <-ctx.Done():
			s.mu.Lock()
			for _, c := range s.leases {
				c.end()
			}
			for _, room := range s.rooms {
				room.cancel()
			}
			s.mu.Unlock()
			return
		case now := <-ticker.C:
			s.sweep(now)
		}
	}
}

func (s *mockHub) sweep(now time.Time) {
	s.mu.Lock()
	defer s.mu.Unlock()
	for nonce, expires := range s.challenges {
		if now.After(expires) {
			delete(s.challenges, nonce)
		}
	}
	for token, t := range s.tickets {
		if now.After(t.expires) {
			delete(s.tickets, token)
		}
	}
	for _, c := range s.leases {
		if !s.clientAllowedLocked(c) {
			c.send(p.Message{Op: "revoked"})
			s.removeLocked(c, true)
			time.AfterFunc(200*time.Millisecond, c.end)
		}
	}
	for _, room := range s.rooms {
		expired := room.ctx.Err() != nil || !room.active && now.Sub(room.created) > 30*time.Second
		if room.active {
			for _, side := range room.sides {
				if !s.clientAllowedLocked(side) {
					expired = true
				}
			}
		}
		if expired {
			s.closeLocked(room)
		}
	}
}
