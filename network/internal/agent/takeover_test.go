package agent

import (
	"bytes"
	"crypto/ed25519"
	"net/http/httptest"
	"strings"
	"testing"
	"time"

	p "github.com/eggleader-zhang/wwmm-remote/network/internal/protocol"
)

// 使用独立登记的三台设备，便于单独控制被叫对第三台设备的信任。
func takeoverPeers(t *testing.T, trustC bool) (a, b, c *testPeer) {
	t.Helper()
	hub := newMockHub()
	// 内存网络仍执行完整的 TLS、信令签名和中继转发。
	srv := httptest.NewTestServer(t, hub)
	go hub.Run(t.Context())
	peer := func() *testPeer {
		pub, priv := newTestKey(t)
		d := &testPeer{key: priv, events: make(chan Event, 64), packets: make(chan frame, 128)}
		d.Client = New(d)
		d.http = srv.Client()
		code, err := hub.Issue(time.Minute)
		if err != nil {
			t.Fatal(err)
		}
		go d.Run(t.Context())
		d.Submit(Command{Op: "start", URL: "https://example.com", Code: code, Key: pub, Platform: 1})
		d.id = d.wait(t, "registered").ID
		d.wait(t, "online")
		return d
	}
	a, b, c = peer(), peer(), peer()
	peers := map[string][]byte{a.id: a.key.Public().(ed25519.PublicKey)}
	if trustC {
		peers[c.id] = c.key.Public().(ed25519.PublicKey)
	}
	b.Submit(Command{Op: "settings", Receive: true})
	b.Submit(Command{Op: "window", Open: true})
	b.Submit(Command{Op: "settings", Receive: true, Relay: true, Peers: peers})
	// 同一信令连接的查询响应保证服务端已经处理接收策略和配对窗口。
	b.wait(t, "presence")
	a.trust(b, false, true)
	c.trust(b, false, true)
	return
}

func takeoverDial(from, to *testPeer, kind string, force bool) string {
	sid := p.Random(16)
	from.Submit(Command{Op: "dial", ID: to.id, SID: sid, Kind: kind, Force: force})
	return sid
}

func checkInvite(t *testing.T, b, from *testPeer, sid string, force bool) {
	t.Helper()
	if e := b.wait(t, "invite"); e.SID != sid || !e.Host || e.ID != from.id || e.Force != force {
		t.Fatalf("邀请不匹配：%+v", e)
	}
}

func checkEnded(t *testing.T, d *testPeer, sid, reason, holder string) {
	t.Helper()
	if e := d.wait(t, "ended"); e.SID != sid || e.Message != reason || e.Holder != holder {
		t.Fatalf("预期 %s 结束为 %q，持有者 %q，收到 %+v", sid, reason, holder, e)
	}
}

func checkTraffic(t *testing.T, a, b *testPeer, sid string) {
	t.Helper()
	for _, dir := range [][2]*testPeer{{a, b}, {b, a}} {
		data := []byte(p.Random(16))
		dir[0].Write(sid, p.Control, data)
		select {
		case f := <-dir[1].packets:
			if f.sid != sid || f.channel != p.Control || !bytes.Equal(f.data, data) {
				t.Fatalf("会话 %s 密文不匹配", sid)
			}
		case <-time.After(3 * time.Second):
			t.Fatalf("会话 %s 收包超时", sid)
		}
	}
}

func acceptTakeoverCall(t *testing.T, a, b *testPeer, sid string) {
	t.Helper()
	b.Submit(Command{Op: "allow", SID: sid})
	for _, d := range []*testPeer{a, b} {
		if e := d.wait(t, "connected"); e.SID != sid {
			t.Fatalf("连接了错误的会话：%+v", e)
		}
	}
	checkTraffic(t, a, b, sid)
}

func TestTakeoverBusyAndForce(t *testing.T) {
	a, b, c := takeoverPeers(t, true)
	old := takeoverDial(a, b, "control", false)
	checkInvite(t, b, a, old, false)
	acceptTakeoverCall(t, a, b, old)
	sid := takeoverDial(c, b, "control", false)
	checkEnded(t, c, sid, "busy", "")
	checkTraffic(t, a, b, old)

	for _, op := range []string{"deny", "stop"} {
		sid = takeoverDial(c, b, "control", true)
		checkInvite(t, b, c, sid, true)
		b.Submit(Command{Op: "allow", SID: sid})
		b.Submit(Command{Op: op, SID: sid, Reason: "busy:MacBook"})
		if op == "deny" {
			checkEnded(t, c, sid, "busy", "MacBook")
		} else {
			checkEnded(t, c, sid, "closed", "")
		}
		checkTraffic(t, a, b, old)
	}

	sid = takeoverDial(c, b, "control", true)
	checkInvite(t, b, c, sid, true)
	checkTraffic(t, a, b, old)
	b.Submit(Command{Op: "stop", SID: old, Reason: "preempted"})
	checkEnded(t, b, old, "preempted", "")
	acceptTakeoverCall(t, c, b, sid)
	checkEnded(t, a, old, "preempted", "")
	b.Submit(Command{Op: "stop", SID: old})
	b.Submit(Command{Op: "deny", SID: sid, Reason: "busy"})
	b.Submit(Command{Op: "stop", SID: sid, TransportLost: true, Reason: "preempted"})
	checkEnded(t, c, sid, "transport", "")
}

func TestTakeoverLocalBusy(t *testing.T) {
	_, b, c := takeoverPeers(t, true)
	for _, tc := range []struct {
		reason, holder string
		force          bool
	}{
		{"busy:MacBook", "MacBook", false},
		{"bu\x00sy:Mac\x7f\nBook\xff" + strings.Repeat("界", 40), "MacBook�" + strings.Repeat("界", 35), true},
	} {
		sid := takeoverDial(c, b, "view", tc.force)
		checkInvite(t, b, c, sid, tc.force)
		b.Submit(Command{Op: "deny", SID: sid, Reason: tc.reason})
		checkEnded(t, b, sid, "closed", "")
		checkEnded(t, c, sid, "busy", tc.holder)
	}
	if got := cleanSignalText("\u0085" + strings.Repeat("界", 41)); got != strings.Repeat("界", 40) {
		t.Fatalf("清洗结果不符：%q", got)
	}
}

func TestTakeoverPrivacy(t *testing.T) {
	for _, tc := range []struct {
		name, oldKind, newKind string
		trust                  bool
	}{
		{"untrusted", "control", "control", false},
		{"pairing", "pair", "control", true},
		{"incomingPair", "control", "pair", true},
	} {
		t.Run(tc.name, func(t *testing.T) {
			a, b, c := takeoverPeers(t, tc.trust)
			old := takeoverDial(a, b, tc.oldKind, tc.oldKind == "pair")
			checkInvite(t, b, a, old, false)
			acceptTakeoverCall(t, a, b, old)
			for _, force := range []bool{false, true} {
				sid := takeoverDial(c, b, tc.newKind, force)
				checkEnded(t, c, sid, "closed", "")
				checkTraffic(t, a, b, old)
			}
			b.Submit(Command{Op: "stop", SID: old})
			checkEnded(t, b, old, "closed", "")
		})
	}
}

func TestTakeoverPendingTimeout(t *testing.T) {
	// 不启动事件循环，由测试独占状态并推进时钟。
	d := &testPeer{events: make(chan Event, 4)}
	d.Client = New(d)
	d.ctx = t.Context()
	d.newCall(p.Message{SID: p.Random(16), Kind: "control"}, true, "", nil)
	old := d.current.Load()
	defer old.cancel()
	old.active = true
	pub, _ := newTestKey(t)
	local, _ := newTestKey(t)
	d.config = Command{Key: local, Receive: true, Peers: map[string][]byte{"peer": pub}}
	inv := p.Message{SID: p.Random(16), From: "peer", Key: pub, Peer: local, Kind: "control", Gen: 1, Body: "force"}
	d.incoming(inv)
	inv.SID = p.Random(16)
	before := time.Now()
	d.incoming(inv)
	deadline := d.pendingInviteDeadline
	if d.pendingInvite == nil || d.pendingInvite.SID != inv.SID || deadline.Before(before.Add(12*time.Second)) || deadline.After(time.Now().Add(12*time.Second)) {
		t.Fatal("替换邀请或设置超时失败")
	}
	d.tick(deadline.Add(-time.Nanosecond))
	if d.pendingInvite == nil {
		t.Fatal("待决邀请提前过期")
	}
	d.tick(deadline)
	if d.pendingInvite != nil || !d.pendingInviteDeadline.IsZero() || d.current.Load() != old || old.ctx.Err() != nil {
		t.Fatal("超时未清理待决邀请或误停原会话")
	}
}

// 模拟对端直接发送未经清洗的签名正文，独立验证接收端的长度和字符限制。
func TestTakeoverSignedHolder(t *testing.T) {
	pub, priv := newTestKey(t)
	local, _ := newTestKey(t)
	d := &testPeer{events: make(chan Event, 1)}
	d.Client = New(d)
	d.ctx = t.Context()
	d.config = Command{ID: "123456789012", Key: local, Hub: p.Random(16)}
	m := p.Message{
		Op: "stop", SID: p.Random(16), Kind: "control", From: "123456789013", To: d.config.ID,
		Hub: d.config.Hub, Key: pub, Peer: local, Platform: 1, Expires: time.Now().Add(30 * time.Second).Unix(),
		Body: "busy:\x00\u0085" + strings.Repeat("界", 41),
	}
	m.Signature = ed25519.Sign(priv, append([]byte(p.Domain), m.Digest()...))
	d.newCall(p.Message{SID: m.SID, Kind: m.Kind}, false, m.From, pub)
	d.handle(p.Envelope{Message: m})
	checkEnded(t, d, m.SID, "busy", strings.Repeat("界", 40))
}

func TestConcurrentOutboundCalls(t *testing.T) {
	hub := newMockHub()
	srv := httptest.NewTestServer(t, hub)
	go hub.Run(t.Context())
	peer := func() *testPeer {
		pub, priv := newTestKey(t)
		d := &testPeer{key: priv, events: make(chan Event, 64), packets: make(chan frame, 128)}
		d.Client = New(d)
		d.http = srv.Client()
		code, err := hub.Issue(time.Minute)
		if err != nil {
			t.Fatal(err)
		}
		go d.Run(t.Context())
		d.Submit(Command{Op: "start", URL: "https://example.com", Code: code, Key: pub, Platform: 1})
		d.id = d.wait(t, "registered").ID
		d.wait(t, "online")
		return d
	}
	ctrl, host1, host2 := peer(), peer(), peer()
	ctrlPub := ctrl.key.Public().(ed25519.PublicKey)
	host1.Submit(Command{Op: "settings", Receive: true, Relay: true, Peers: map[string][]byte{ctrl.id: ctrlPub}})
	host1.wait(t, "presence")
	host2.Submit(Command{Op: "settings", Receive: true, Relay: true, Peers: map[string][]byte{ctrl.id: ctrlPub}})
	host2.wait(t, "presence")
	ctrl.Submit(Command{Op: "settings", Receive: false, Relay: true, Peers: map[string][]byte{
		host1.id: host1.key.Public().(ed25519.PublicKey),
		host2.id: host2.key.Public().(ed25519.PublicKey),
	}})
	ctrl.wait(t, "presence")
	ctrl.wait(t, "presence")

	sid1 := takeoverDial(ctrl, host1, "control", false)
	checkInvite(t, host1, ctrl, sid1, false)
	acceptTakeoverCall(t, ctrl, host1, sid1)

	// 已控制第一台时，允许继续并发控制第二台不同主机。
	sid2 := takeoverDial(ctrl, host2, "control", false)
	checkInvite(t, host2, ctrl, sid2, false)
	acceptTakeoverCall(t, ctrl, host2, sid2)

	// 两条会话同时收发密文互不干扰。
	checkTraffic(t, ctrl, host1, sid1)
	checkTraffic(t, ctrl, host2, sid2)

	// 不允许对同一台已连接主机重复拨号。
	dup := takeoverDial(ctrl, host1, "control", false)
	checkEnded(t, ctrl, dup, "unavailable", "")

	// 关闭第一台会话，不影响第二台继续通信。
	ctrl.Submit(Command{Op: "stop", SID: sid1})
	checkEnded(t, ctrl, sid1, "closed", "")
	checkEnded(t, host1, sid1, "closed", "")
	checkTraffic(t, ctrl, host2, sid2)

	ctrl.Submit(Command{Op: "stop", SID: sid2})
	checkEnded(t, ctrl, sid2, "closed", "")
	checkEnded(t, host2, sid2, "closed", "")
}
