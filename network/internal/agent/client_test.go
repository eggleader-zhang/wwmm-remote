package agent

import (
	"bytes"
	"context"
	"crypto/ed25519"
	"crypto/rand"
	"crypto/tls"
	"crypto/x509"
	"net"
	"net/http"
	"net/http/httptest"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"github.com/eggleader-zhang/wwmm-remote/network/internal/hub"
	p "github.com/eggleader-zhang/wwmm-remote/network/internal/protocol"
)

type testPeer struct {
	*Client
	key     ed25519.PrivateKey
	id      string
	events  chan Event
	packets chan frame
}

func (d *testPeer) Sign(data []byte) ([]byte, error) {
	return ed25519.Sign(d.key, append([]byte(p.Domain), data...)), nil
}
func (d *testPeer) Notify(e Event) { d.events <- e }
func (d *testPeer) Deliver(sid string, k byte, data []byte) {
	if k <= 3 {
		d.packets <- frame{sid, k, data}
	}
}
func (d *testPeer) wait(t *testing.T, want string) Event {
	t.Helper()
	timeout := time.After(12 * time.Second)
	for {
		select {
		case <-timeout:
			t.Fatalf("预期 %s 超时", want)
		case e := <-d.events:
			if e.Op == want {
				return e
			}
			if e.Op != "presence" && !(want == "ended" && e.Op == "dataLost") {
				t.Fatalf("预期 %s 收到 %s %s", want, e.Op, e.Message)
			}
		}
	}
}
func setup(t *testing.T, local bool) (*testPeer, *testPeer, *hub.Server, *hub.Store) {
	t.Helper()
	db, e := hub.Open(filepath.Join(t.TempDir(), "hub.db"))
	if e != nil {
		t.Fatal(e)
	}
	t.Cleanup(func() { db.Close() })
	h := hub.New(db, hub.Config{})
	ts := httptest.NewTLSServer(h)
	t.Cleanup(ts.Close)
	ctx, end := context.WithCancel(t.Context())
	t.Cleanup(end)
	go h.Run(ctx)
	peer := func() *testPeer {
		pub, priv, _ := ed25519.GenerateKey(rand.Reader)
		d := &testPeer{key: priv, events: make(chan Event, 64), packets: make(chan frame, 128)}
		d.Client = New(d)
		d.allowLocal = local
		d.localFilter = func(ip net.IP) bool { return local && ip.IsLoopback() }
		pool := x509.NewCertPool()
		pool.AddCert(ts.Certificate())
		d.http.Transport = &http.Transport{TLSClientConfig: &tls.Config{RootCAs: pool, MinVersion: tls.VersionTLS13}}
		code, e := db.Issue(time.Minute)
		if e != nil {
			t.Fatal(e)
		}
		go d.Run(ctx)
		d.Submit(Command{Op: "start", URL: ts.URL, Code: code, Key: pub, Platform: 1})
		d.id = d.wait(t, "registered").ID
		if !p.ValidID(d.id) || d.wait(t, "online").ID != d.id {
			t.Fatal("登记设备错误")
		}
		return d
	}
	a, b := peer(), peer()
	return a, b, h, db
}
func (d *testPeer) trust(o *testPeer, receive, relay bool) {
	d.Submit(Command{Op: "settings", Peers: map[string][]byte{o.id: o.key.Public().(ed25519.PublicKey)}, Receive: receive, Relay: relay})
}
func TestNetwork(t *testing.T) {
	for _, mode := range []string{"relay", "direct", "fallback"} {
		t.Run(mode, func(t *testing.T) {
			a, b, h, _ := setup(t, mode != "fallback")
			b.trust(a, true, mode == "relay")
			a.trust(b, true, false)
			for !a.wait(t, "presence").Online {
				a.trust(b, true, false)
				time.Sleep(100 * time.Millisecond)
			}
			sid := p.Random(16)
			a.Submit(Command{Op: "dial", SID: sid, Kind: "control", ID: b.id})
			m := b.wait(t, "invite")
			if m.SID != sid || !m.Host || m.ID != a.id {
				t.Fatal("邀请身份错误")
			}
			b.Submit(Command{Op: "allow", SID: sid})
			c := a.wait(t, "connected")
			d := b.wait(t, "connected")
			if c.Route != d.Route || c.Route == "direct" && mode != "direct" || c.Route != "direct" && mode == "direct" || !bytes.Equal(c.Digest, d.Digest) || len(c.Digest) != 32 {
				t.Fatal("路径或会话摘要不符", c.Route, d.Route)
			}
			for k := p.Control; k <= p.Media; k++ {
				for _, s := range []*testPeer{a, b} {
					dst := a
					if s == a {
						dst = b
					}
					raw := []byte{0, k, 1, 2, 3}
					s.Write(sid, k, raw)
					select {
					case f := <-dst.packets:
						if f.channel != k || f.sid != sid || !bytes.Equal(raw, f.data) {
							t.Fatal("数据不匹配")
						}
					case <-time.After(4 * time.Second):
						t.Fatal("未收到数据", k)
					}
				}
			}
			if mode == "direct" && h.Forwarded() != 0 || mode != "direct" && h.Forwarded() == 0 {
				t.Fatal("中继计数与实际路线不符")
			}
			a.Submit(Command{Op: "stop", SID: sid})
			a.wait(t, "ended")
			if b.wait(t, "ended").Message != "closed" {
				t.Fatal("主动关闭不能触发自动重连")
			}
		})
	}
}
func TestPairingWindow(t *testing.T) {
	a, b, _, _ := setup(t, true)
	sid := p.Random(16)
	a.Submit(Command{Op: "dial", SID: sid, Kind: "pair", ID: b.id})
	if a.wait(t, "ended").Message != "unavailable" {
		t.Fatal("接收默认关闭")
	}
	b.Submit(Command{Op: "settings", Receive: true})
	b.Submit(Command{Op: "window", Open: true})
	a.trust(b, false, false)
	for !a.wait(t, "presence").Online {
		a.trust(b, false, false)
		time.Sleep(100 * time.Millisecond)
	}
	sid = p.Random(16)
	a.Submit(Command{Op: "dial", SID: sid, Kind: "pair", ID: b.id})
	b.wait(t, "invite")
	b.Submit(Command{Op: "allow", SID: sid})
	if a.wait(t, "connected").Route != "relay" || b.wait(t, "connected").Route != "relay" {
		t.Fatal("配对不应建立直连")
	}
}
func TestUntrustedCertificate(t *testing.T) {
	ts := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		t.Error("不应向未受信任的服务发送接入码")
	}))
	defer ts.Close()
	pub, private, _ := ed25519.GenerateKey(rand.Reader)
	d := &testPeer{key: private, events: make(chan Event, 8)}
	d.Client = New(d)
	go d.Run(t.Context())
	d.Submit(Command{Op: "start", URL: ts.URL, Code: p.Random(16), Key: pub, Platform: 1})
	if d.wait(t, "offline").Message != "certificate" {
		t.Fatal("未拒绝未知服务端证书")
	}
}

func TestPeerIdentityAndRevocation(t *testing.T) {
	a, b, h, db := setup(t, true)
	b.trust(a, true, false)
	other, _, _ := ed25519.GenerateKey(rand.Reader)
	a.Submit(Command{Op: "settings", Peers: map[string][]byte{b.id: other}})
	if a.wait(t, "presence").Online {
		t.Fatal("错误公钥获得在线状态")
	}
	a.Submit(Command{Op: "dial", SID: p.Random(16), Kind: "view", ID: b.id})
	if a.wait(t, "ended").Message != "unavailable" {
		t.Fatal("错误公钥发起了请求")
	}
	a.trust(b, false, false)
	if !a.wait(t, "presence").Online {
		t.Fatal("未能恢复正确身份")
	}
	sid := p.Random(16)
	a.Submit(Command{Op: "dial", SID: sid, Kind: "view", ID: b.id})
	b.wait(t, "invite")
	b.Submit(Command{Op: "allow", SID: sid})
	if a.wait(t, "connected").Route != "direct" || b.wait(t, "connected").Route != "direct" {
		t.Fatal("未建立直连")
	}
	if err := db.Disable(b.id); err != nil {
		t.Fatal(err)
	}
	if a.wait(t, "ended").Message != "withdrawn" || b.wait(t, "ended").Message != "revoked" || h.Forwarded() != 0 {
		t.Fatal("封禁未撤销双方直连")
	}
}

func TestPrivacy(t *testing.T) {
	for _, v := range []string{"127.0.0.1", "::1", "192.168.1.1", "fc00::1", "169.254.1.1", "100.64.0.5", "::ffff:10.0.0.1", "224.0.0.1", "fe80::1", "198.51.100.2"} {
		if public(net.ParseIP(v)) {
			t.Error(v)
		}
	}
	s := "a=candidate:1 1 udp 111 10.0.0.1 234 typ host\r\na=candidate:2 1 udp 112 8.8.8.8 5555 typ srflx raddr 10.0.0.1 rport 995\r\n"
	if out := description(s, false); strings.Contains(out, "10.0.0.1") || !strings.Contains(out, "8.8.8.8") {
		t.Fatal(out)
	}
}
