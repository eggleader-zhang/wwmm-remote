package agent

import (
	"bytes"
	"context"
	"crypto/rand"
	"encoding/json"
	"errors"
	"fmt"
	"math/big"
	"net/http"
	"sync"
	"sync/atomic"
	"time"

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
	id        string
	key       []byte
	out       chan p.Envelope
	end       context.CancelFunc
	receive   bool
	openUntil time.Time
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
		id:         p.Random(16),
		codes:      map[string]mockCode{},
		devices:    map[string]*mockDevice{},
		byKey:      map[string]string{},
		leases:     map[string]*mockClient{},
		rooms:      map[string]*mockRoom{},
		tickets:    map[string]mockTicket{},
		challenges: map[string]time.Time{},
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
	default:
		w.WriteHeader(404)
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
	s.mu.Lock()
	allowed := s.allowedLocked(proof.From, proof.Key)
	s.mu.Unlock()
	if !allowed {
		_ = wsjson.Write(auth, ws, p.Envelope{Message: p.Message{Op: "revoked"}})
		return
	}
	c := &mockClient{id: proof.From, key: proof.Key, out: make(chan p.Envelope, 64), end: cancel}
	s.mu.Lock()
	if old := s.leases[c.id]; old != nil {
		old.end()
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
		c.receive = m.Body == "receive"
		if !c.receive {
			c.openUntil = time.Time{}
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
		if target != nil && target.receive && bytes.Equal(target.key, m.Peer) {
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
		if !s.allowedLocked(c.id, c.key) {
			c.send(p.Message{Op: "revoked"})
			s.removeLocked(c, true)
			time.AfterFunc(200*time.Millisecond, c.end)
		}
	}
	for _, room := range s.rooms {
		expired := room.ctx.Err() != nil || !room.active && now.Sub(room.created) > 30*time.Second
		if room.active {
			for _, side := range room.sides {
				if !s.allowedLocked(side.id, side.key) {
					expired = true
				}
			}
		}
		if expired {
			s.closeLocked(room)
		}
	}
}
