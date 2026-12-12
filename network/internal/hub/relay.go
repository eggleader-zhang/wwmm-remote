package hub

import (
	"context"
	"net/http"
	"time"

	"github.com/coder/websocket"
	"github.com/coder/websocket/wsjson"
	p "github.com/eggleader-zhang/wwmm-remote/network/internal/protocol"
)

type bridge struct {
	sockets [2]*websocket.Conn
	joined  chan struct{}
	ctx     context.Context
	close   context.CancelFunc
}

func (s *Server) bind(b p.Bind, ws *websocket.Conn) (*bridge, *room, int) {
	s.mu.Lock()
	defer s.mu.Unlock()
	t, ok := s.tickets[b.Ticket]
	if !ok || time.Now().After(t.expires) || b.Channel != t.channel || b.SID != t.room.invite.SID {
		return nil, nil, 0
	}
	a := t.room
	if !a.active || a.direct || a.ctx.Err() != nil || s.leases[a.sides[t.side].id] != a.sides[t.side] {
		return nil, nil, 0
	}
	delete(s.tickets, b.Ticket)
	v := a.channels[b.Channel]
	if v == nil {
		ctx, end := context.WithCancel(a.ctx)
		v = &bridge{joined: make(chan struct{}), ctx: ctx, close: end}
		a.channels[b.Channel] = v
	}
	v.sockets[t.side] = ws
	if v.sockets[1-t.side] != nil {
		close(v.joined)
	}
	return v, a, t.side
}
func (s *Server) relay(w http.ResponseWriter, r *http.Request) {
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
	v, a, side := s.bind(b, ws)
	if v == nil {
		return
	}
	defer v.close()
	if b.Channel != p.Data {
		defer a.close()
	}
	select {
	case <-auth.Done():
		return
	case <-v.ctx.Done():
		return
	case <-v.joined:
	}
	// 两端均已绑定后才转发二进制密文。避免额外的无界排队和 WebSocket 压缩。
	ws.SetReadLimit(16384)
	peer := v.sockets[1-side]
	for {
		kind, data, err := ws.Read(v.ctx)
		if err != nil || kind != websocket.MessageBinary || len(data) == 0 {
			return
		}
		if a.bytes.Add(int64(len(data))) > s.config.MaxBytes {
			a.close()
			return
		}
		timed, cancel := context.WithTimeout(v.ctx, 5*time.Second)
		err = a.limit.WaitN(timed, len(data))
		if err == nil {
			err = peer.Write(timed, kind, data)
		}
		cancel()
		if err != nil {
			return
		}
		s.forwarded.Add(int64(len(data)))
	}
}
