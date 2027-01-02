package agent

import (
	"context"
	"encoding/binary"
	"sync/atomic"
	"time"

	"github.com/coder/websocket"
	"github.com/coder/websocket/wsjson"
	p "github.com/eggleader-zhang/wwmm-remote/network/internal/protocol"
)

type result struct {
	c        *call
	op, body string
}
type call struct {
	ctx                             context.Context
	cancel                          context.CancelFunc
	a                               *Client
	invite, ready, commit           p.Message
	other                           string
	key                             []byte
	host, trying, committed, active bool
	deadline, directUntil, lostAt   time.Time
	tickets                         []string
	link                            *directLink
	localUp, remoteUp               bool
	staticPort                      bool
	outgoing                        [4]chan []byte
	mediaReady                      atomic.Bool
	started                         chan struct{}
	relay                           [4]*websocket.Conn
}

func (a *Client) newCall(invite p.Message, host bool, other string, key []byte) {
	ctx, end := context.WithCancel(a.ctx)
	c := &call{ctx: ctx, cancel: end, a: a, host: host, other: other, key: key, invite: invite, deadline: time.Now().Add(16 * time.Second), started: make(chan struct{})}
	c.outgoing[p.Control] = make(chan []byte, 64)
	c.outgoing[p.Media] = make(chan []byte, 256)
	c.outgoing[p.Data] = make(chan []byte, 32)
	a.addCall(c)
}
func (c *call) message(op, body string) p.Message {
	return p.Message{Op: op, Body: body, To: c.other, Peer: c.key, Kind: c.invite.Kind, SID: c.invite.SID, Gen: 1}
}
func (c *call) report(op, body string) {
	select {
	case <-c.ctx.Done():
	case c.a.results <- result{c, op, body}:
	}
}
func (c *call) deliver(k byte, data []byte) {
	select {
	case <-c.ctx.Done():
		return
	case <-c.started:
	}
	if len(data) == 0 || len(data) > 16384 || k == p.Media && len(data) > 2048 {
		c.report("lost", "")
		return
	}
	c.a.io.Deliver(c.invite.SID, k, data)
}
func (c *call) enqueue(k byte, data []byte) {
	// 读取匿名管道与协商在不同协程，媒体队列须等路径确定后才可用。
	if k == p.Media && !c.mediaReady.Load() {
		return
	}
	select {
	case c.outgoing[k] <- data:
	default:
		if k != p.Media {
			c.report("lost", "")
		}
	}
}
func (c *call) pump(k byte, send func([]byte) error) {
	for {
		select {
		case <-c.ctx.Done():
			return
		case b := <-c.outgoing[k]:
			if err := send(b); err != nil {
				c.failed(k)
				return
			}
			if k != p.Media {
				var n [4]byte
				binary.BigEndian.PutUint32(n[:], uint32(len(b)))
				c.a.io.Deliver(c.invite.SID, k+3, n[:])
			}
		}
	}
}
func (c *call) failed(k byte) {
	if k == p.Data {
		c.report("dataLost", "")
	} else {
		c.report("lost", "")
	}
}
func (a *Client) prepare(c *call) {
	if len(c.tickets) != 3 && !(c.invite.Kind == "pair" && len(c.tickets) == 1) {
		a.finishCall(c, "identity", true)
		return
	}
	c.trying = c.invite.Direct && c.ready.Direct && c.invite.Kind != "pair" && !a.config.Relay
	if !c.trying {
		if !c.host {
			a.commit(c, false)
		}
		return
	}
	c.directUntil = time.Now().Add(3 * time.Second)
	d, err := newDirect(c, a.stun, a.allowLocal)
	if err != nil {
		if !c.host {
			a.commit(c, false)
		}
		return
	}
	c.link = d
	if !c.host {
		go d.describe("")
	}
}
func (a *Client) commit(c *call, direct bool) {
	if c.committed || c.host {
		return
	}
	m := c.message("commit", c.ready.Hash())
	m.Direct = direct
	if !direct {
		m.Gen = 2
		if c.link != nil {
			c.link.close()
		}
	}
	if a.sign(&m) != nil {
		a.finishCall(c, "identity", true)
		return
	}
	c.committed = true
	c.commit = m
	c.deadline = time.Now().Add(7 * time.Second)
	if !a.write(m) {
		a.finishCall(c, "offline", false)
	}
}
func (a *Client) negotiate(c *call, m p.Message) {
	if c.ready.Op == "" || c.active {
		return
	}
	switch m.Op {
	case "offer", "answer":
		if !c.trying || c.committed || c.link == nil || m.Gen != 1 || c.host != (m.Op == "offer") || m.Nonce != c.ready.Hash() {
			return
		}
		if !validDescription(m.Body, a.allowLocal) {
			a.finishCall(c, "identity", true)
			return
		}
		if c.host {
			go c.link.describe(m.Body)
		} else {
			go c.link.accept(m.Body)
		}
	case "direct":
		if c.host || !c.trying || m.Body != c.ready.Hash() || m.Gen != 1 {
			return
		}
		c.remoteUp = true
		if c.localUp {
			a.commit(c, true)
		}
	case "commit":
		if !c.host || c.committed || m.Body != c.ready.Hash() ||
			m.Direct && (!c.trying || !c.localUp || m.Gen != 1) || !m.Direct && m.Gen != 2 {
			return
		}
		c.committed = true
		c.commit = m
		if !m.Direct && c.link != nil {
			c.link.close()
		}
		ack := c.message("ack", m.Hash())
		ack.Gen = m.Gen
		if a.send(ack) {
			a.connectPath(c)
		}
	case "ack":
		if c.host || !c.committed || m.Gen != c.commit.Gen || m.Body != c.commit.Hash() {
			return
		}
		a.connectPath(c)
	}
}
func (a *Client) connectPath(c *call) {
	if c.commit.Direct {
		a.activate(c)
		return
	}
	c.deadline = time.Now().Add(5 * time.Second)
	go c.connectRelay()
}
func (a *Client) result(r result) {
	c := r.c
	switch r.op {
	case "offer", "answer":
		if c.committed || !c.trying {
			return
		}
		m := c.message(r.op, r.body)
		m.Nonce = c.ready.Hash()
		a.send(m)
	case "direct", "direct_port":
		if c.committed || !c.trying {
			return
		}
		c.staticPort = r.op == "direct_port"
		c.localUp = true
		if c.host {
			a.send(c.message("direct", c.ready.Hash()))
		} else if c.remoteUp {
			a.commit(c, true)
		}
	case "iceFailed":
		if !c.committed {
			if !c.host {
				a.commit(c, false)
			}
		} else if c.commit.Direct {
			c.lost()
		}
	case "relay":
		if !c.active {
			a.activate(c)
		}
	case "lost":
		c.lost()
	case "dataLost":
		a.io.Notify(Event{Op: "dataLost", SID: c.invite.SID})
	}
}

// 信令和密文通道相互独立。立即停流，留出一个往返时间接收对方签名的主动结束，避免误重连。
func (c *call) lost() {
	if c.lostAt.IsZero() {
		c.cancel()
		c.lostAt = time.Now().Add(350 * time.Millisecond)
	}
}
func (a *Client) activate(c *call) {
	if !c.lostAt.IsZero() {
		return
	}
	c.active = true
	route := "relay"
	if c.commit.Direct {
		// 冷启动时 SCTP 需要几个往返来放大发送窗口。为直连预留约 885 KiB
		// 的满尺寸媒体分片，吸收大关键帧突发；中继仍使用原来的 256 个槽位。
		c.outgoing[p.Media] = make(chan []byte, 768)
		if c.staticPort || c.link != nil && c.link.staticPort.Load() {
			route = "direct_port"
		} else {
			route = "direct"
		}
		c.link.start()
	}
	c.mediaReady.Store(true)
	// 双方在内层 TLS 中再次核对同一份邀请、能力和唯一提交结果。
	binding := p.Hash([]byte(c.invite.Hash() + c.ready.Hash() + c.commit.Hash()))
	platform := c.ready.Platform
	if c.host {
		platform = c.invite.Platform
	}
	a.io.Notify(Event{Op: "connected", Route: route, Host: c.host, ID: c.other, Key: c.key, Platform: platform, Kind: c.invite.Kind, SID: c.invite.SID, Digest: binding})
	close(c.started)
}
func (c *call) connectRelay() {
	ctx, end := context.WithTimeout(c.ctx, 5*time.Second)
	defer end()
	for i, token := range c.tickets {
		k := byte(i + 1)
		ws, err := c.a.open(ctx, "relay")
		if err != nil {
			c.report("lost", "")
			return
		}
		ws.SetReadLimit(16384)
		go func() { <-c.ctx.Done(); ws.CloseNow() }()
		if wsjson.Write(ctx, ws, p.Bind{SID: c.invite.SID, Ticket: token, Channel: k}) != nil {
			c.report("lost", "")
			return
		}
		c.relay[k] = ws
	}
	for i := range c.tickets {
		k := byte(i + 1)
		ws := c.relay[k]
		go c.pump(k, func(data []byte) error {
			sub, cancel := context.WithTimeout(c.ctx, 5*time.Second)
			defer cancel()
			return ws.Write(sub, websocket.MessageBinary, data)
		})
		go func() {
			for {
				typ, msg, err := ws.Read(c.ctx)
				if err != nil || typ != websocket.MessageBinary {
					c.failed(k)
					return
				}
				c.deliver(k, msg)
			}
		}()
	}
	c.report("relay", "")
}
