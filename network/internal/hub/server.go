// Package hub 仅处理定向信令与按票据绑定的密文转发。管理命令直接操作本地数据库。
package hub

import (
	"bytes"
	"context"
	"encoding/json"
	"net"
	"net/http"
	"sync"
	"sync/atomic"
	"time"

	"github.com/coder/websocket"
	"github.com/coder/websocket/wsjson"
	p "github.com/eggleader-zhang/wwmm-remote/network/internal/protocol"
	"golang.org/x/time/rate"
)

type Config struct {
	MaxSessions    int
	BytesPerSecond int
	MaxBytes       int64
}
type client struct {
	id        string
	key       []byte
	out       chan p.Envelope
	end       context.CancelFunc
	openUntil time.Time
	last      time.Time
	receive   bool
	limit     *rate.Limiter
	invites   *rate.Limiter
	incoming  *rate.Limiter
}
type room struct {
	sides                 [2]*client
	invite                p.Message
	ctx                   context.Context
	close                 context.CancelFunc
	created               time.Time
	ready, active, direct bool
	detached              time.Time
	channels              [4]*bridge
	bytes                 atomic.Int64
	limit                 *rate.Limiter
}
type ticket struct {
	room    *room
	side    int
	channel byte
	expires time.Time
}
type source struct {
	limit *rate.Limiter
	last  time.Time
}
type Server struct {
	db         *Store
	config     Config
	mu         sync.Mutex
	leases     map[string]*client
	rooms      map[string]*room
	tickets    map[string]ticket
	challenges map[string]time.Time
	sources    map[string]source
	forwarded  atomic.Int64
}

func New(db *Store, cfg Config) *Server {
	if cfg.MaxSessions <= 0 {
		cfg.MaxSessions = 64
	}
	if cfg.BytesPerSecond <= 0 {
		cfg.BytesPerSecond = 16 << 20
	}
	if cfg.MaxBytes <= 0 {
		cfg.MaxBytes = 32 << 30
	}
	return &Server{db: db, config: cfg, leases: map[string]*client{}, rooms: map[string]*room{}, tickets: map[string]ticket{}, challenges: map[string]time.Time{}, sources: map[string]source{}}
}
func (s *Server) Forwarded() int64 { return s.forwarded.Load() }
func (s *Server) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Cache-Control", "no-store")
	ip, _, _ := net.SplitHostPort(r.RemoteAddr)
	s.mu.Lock()
	v, ok := s.sources[ip]
	if !ok && len(s.sources) < 4096 {
		v.limit = rate.NewLimiter(5, 48)
	}
	if v.limit == nil || !v.limit.Allow() {
		s.mu.Unlock()
		w.WriteHeader(429)
		return
	}
	v.last = time.Now()
	s.sources[ip] = v
	s.mu.Unlock()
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
func (s *Server) challenge() p.Message {
	return p.Message{Op: "challenge", Hub: s.db.ID, Nonce: p.Random(24), Expires: time.Now().Add(30 * time.Second).Unix()}
}
func (s *Server) enroll(w http.ResponseWriter, r *http.Request) {
	if r.Method == http.MethodGet {
		v := s.challenge()
		s.mu.Lock()
		if len(s.challenges) >= 4096 {
			s.mu.Unlock()
			w.WriteHeader(429)
			return
		}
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
	if m.Op != "enroll" || time.Now().After(expires) || !bytes.Equal(m.Peer, p.Hash([]byte(e.Code))) || !m.Valid(s.db.ID) {
		w.WriteHeader(403)
		return
	}
	id, err := s.db.register(e.Code, m.Key)
	if err != nil {
		w.WriteHeader(403)
		return
	}
	json.NewEncoder(w).Encode(p.Identity{Hub: s.db.ID, ID: id})
}
func (s *Server) signal(w http.ResponseWriter, r *http.Request) {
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
		proof.Nonce != challenge.Nonce || !proof.Valid(s.db.ID) {
		return
	}
	if !s.db.allowed(proof.From, proof.Key) {
		_ = wsjson.Write(auth, ws, p.Envelope{Message: p.Message{Op: "revoked"}})
		return
	}
	c := &client{id: proof.From, key: proof.Key, out: make(chan p.Envelope, 64), end: cancel, last: time.Now(), limit: rate.NewLimiter(12, 80), invites: rate.NewLimiter(1, 10), incoming: rate.NewLimiter(2, 12)}
	s.mu.Lock()
	if old := s.leases[c.id]; old != nil {
		old.end()
		s.removeLocked(old, true)
	}
	// 同一个已认证身份重连信令时，恢复其现有会话的停止与撤销通知。
	for _, r := range s.rooms {
		for i, prev := range r.sides {
			if prev.id == c.id && bytes.Equal(prev.key, c.key) && r.active {
				r.sides[i] = c
			}
		}
	}
	s.leases[c.id] = c
	c.send(p.Message{Op: "online", From: c.id, Hub: s.db.ID})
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
		if wsjson.Read(ctx, ws, &m) != nil || !c.limit.Allow() || m.From != c.id || !bytes.Equal(c.key, m.Key) || !m.Valid(s.db.ID) {
			return
		}
		s.mu.Lock()
		if s.leases[c.id] != c {
			s.mu.Unlock()
			return
		}
		c.last = time.Now()
		s.route(c, m)
		s.mu.Unlock()
	}
}
func (c *client) emit(e p.Envelope) {
	select {
	case c.out <- e:
	default:
		c.end()
	}
}
func (c *client) send(m p.Message) { c.emit(p.Envelope{Message: m}) }
func (s *Server) route(c *client, m p.Message) {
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
		// 请求者必须同时提供已配对设备的完整公钥，服务不提供公开目录。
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
	a := s.rooms[roomID]
	if m.Op == "invite" {
		if !c.invites.Allow() || other == nil || other == c || !other.receive || a != nil || !p.ValidKind(m.Kind) || m.Gen != 1 ||
			(m.Kind == "pair" && (time.Now().After(other.openUntil) || m.Direct)) ||
			(m.Kind != "pair" && !bytes.Equal(other.key, m.Peer)) || !other.incoming.Allow() || len(s.rooms) >= s.config.MaxSessions {
			fail()
			return
		}
		for _, r := range s.rooms {
			if (r.sides[0] == other || r.sides[1] == other || r.sides[0] == c || r.sides[1] == c) && !r.active {
				fail()
				return
			}
		}
		ctx, cancel := context.WithCancel(context.Background())
		a = &room{invite: m, sides: [2]*client{c, other}, ctx: ctx, close: cancel, created: time.Now(), limit: rate.NewLimiter(rate.Limit(s.config.BytesPerSecond), 65536)}
		s.rooms[roomID] = a
		other.send(m)
		return
	}
	if a == nil {
		return
	}
	side := 0
	if a.sides[1] == c {
		side = 1
	}
	if a.sides[side] != c || a.sides[1-side].id != m.To {
		return
	}
	peer := a.sides[1-side]
	if m.Op == "stop" || m.Op == "deny" {
		peer.send(m)
		s.closeLocked(a)
		return
	}
	if other != peer || m.Kind != a.invite.Kind || !bytes.Equal(m.Peer, peer.key) {
		return
	}
	if m.Op == "ready" && !a.ready && side == 1 && m.Body == a.invite.Hash() {
		a.ready = true
		for role, device := range a.sides {
			e := p.Envelope{Message: m}
			if role == 1 {
				e.Message = p.Message{Op: "reserved", SID: m.SID}
			}
			for k := p.Control; k <= p.Media; k++ {
				if k != p.Control && m.Kind == "pair" {
					break
				}
				token := p.Random(32)
				s.tickets[token] = ticket{a, role, k, time.Now().Add(30 * time.Second)}
				e.Tickets = append(e.Tickets, token)
			}
			device.emit(e)
		}
		return
	}
	if !a.ready {
		return
	}
	switch m.Op {
	case "offer", "answer", "direct", "commit", "ack":
		if m.Op == "ack" && side == 1 && !a.active {
			a.active = true
			a.direct = m.Gen == 1
			if a.direct {
				for token, t := range s.tickets {
					if t.room == a {
						delete(s.tickets, token)
					}
				}
			}
		}
		peer.send(m)
	}
}
func (s *Server) closeLocked(a *room) {
	a.close()
	delete(s.rooms, a.invite.SID)
	for token, t := range s.tickets {
		if t.room == a {
			delete(s.tickets, token)
		}
	}
}
func (s *Server) removeLocked(c *client, forced bool) {
	if s.leases[c.id] == c {
		delete(s.leases, c.id)
	}
	for _, a := range s.rooms {
		if (a.sides[0] == c || a.sides[1] == c) && (forced || !a.active) {
			for _, side := range a.sides {
				if side != c {
					op := "unavailable"
					if forced {
						op = "withdrawn"
					}
					side.send(p.Message{Op: op, SID: a.invite.SID})
				}
			}
			s.closeLocked(a)
		}
	}
}

// 信令短时离线时保留已有通道。封禁由独立巡检执行，避免依赖客户端继续心跳。
func (s *Server) Run(ctx context.Context) {
	ticker := time.NewTicker(3 * time.Second)
	defer ticker.Stop()
	for {
		select {
		case <-ctx.Done():
			s.mu.Lock()
			for _, c := range s.leases {
				c.end()
			}
			for _, r := range s.rooms {
				r.close()
			}
			s.mu.Unlock()
			return
		case now := <-ticker.C:
			s.sweep(now)
		}
	}
}
func (s *Server) sweep(now time.Time) {
	s.mu.Lock()
	defer s.mu.Unlock()
	for k, v := range s.sources {
		if now.Sub(v.last) > time.Minute {
			delete(s.sources, k)
		}
	}
	for k, v := range s.challenges {
		if now.After(v) {
			delete(s.challenges, k)
		}
	}
	for k, t := range s.tickets {
		if now.After(t.expires) {
			delete(s.tickets, k)
		}
	}
	for _, c := range s.leases {
		if !s.db.allowed(c.id, c.key) {
			c.send(p.Message{Op: "revoked"})
			s.removeLocked(c, true)
			time.AfterFunc(200*time.Millisecond, c.end)
		} else if now.Sub(c.last) > 60*time.Second {
			c.end()
		}
	}
	for _, a := range s.rooms {
		expired := !a.active && now.Sub(a.created) > 30*time.Second
		if a.active && a.channels[p.Control] == nil {
			if !a.direct {
				expired = now.Sub(a.created) > 45*time.Second
			} else if s.leases[a.sides[0].id] != a.sides[0] || s.leases[a.sides[1].id] != a.sides[1] {
				if a.detached.IsZero() {
					a.detached = now
				}
				expired = now.Sub(a.detached) > 60*time.Second
			} else {
				a.detached = time.Time{}
			}
		}
		if a.active && (!s.db.allowed(a.sides[0].id, a.sides[0].key) || !s.db.allowed(a.sides[1].id, a.sides[1].key)) {
			for _, side := range a.sides {
				side.send(p.Message{Op: "withdrawn", SID: a.invite.SID})
			}
			expired = true
		}
		if expired || a.ctx.Err() != nil {
			s.closeLocked(a)
		}
	}
}
