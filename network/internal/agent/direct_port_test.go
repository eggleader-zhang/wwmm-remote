package agent

import (
	"bytes"
	"context"
	"crypto/ed25519"
	"net"
	"strconv"
	"strings"
	"sync"
	"testing"
	"time"

	p "github.com/eggleader-zhang/wwmm-remote/network/internal/protocol"
)

// freeUDPPort 通过系统分配并立即释放一个空闲 UDP 端口，供固定端口用例使用。
func freeUDPPort(t *testing.T) int {
	t.Helper()
	conn, err := net.ListenUDP("udp", &net.UDPAddr{Port: 0})
	if err != nil {
		t.Fatal(err)
	}
	port := conn.LocalAddr().(*net.UDPAddr).Port
	_ = conn.Close()
	return port
}

// updatePeer 在保留固定端口配置的前提下更新对端信任、接收与中继设置。
func updatePeer(d, o *testPeer, receive, relay bool, publicPort, localPort int, publicHost string) {
	d.Submit(Command{
		Op:         "settings",
		Peers:      map[string][]byte{o.id: o.key.Public().(ed25519.PublicKey)},
		Receive:    receive,
		Relay:      relay,
		PublicPort: publicPort,
		LocalPort:  localPort,
		PublicHost: publicHost,
	})
}

// linkPeers 配置双端信任并等待在线状态，确保 settings 中的固定端口字段被保留。
func linkPeers(t *testing.T, a, b *testPeer, aPort, aLocal int, aHost string, bPort, bLocal int, bHost string) {
	t.Helper()
	updatePeer(b, a, true, false, bPort, bLocal, bHost)
	for {
		updatePeer(a, b, true, false, aPort, aLocal, aHost)
		if a.wait(t, "presence").Online {
			return
		}
		time.Sleep(100 * time.Millisecond)
	}
}

// waitRoute 从事件通道等待连接成功事件并校验路径类型。
func waitRoute(t *testing.T, d *testPeer, want string) Event {
	t.Helper()
	e := d.wait(t, "connected")
	if e.Route != want {
		t.Fatalf("预期路径 %s，实际 %s", want, e.Route)
	}
	return e
}

// 测试 1：SDP 固定端口候选注入、去重、优先级与 validDescription 安全校验。
func TestDirectPortCandidateInjection(t *testing.T) {
	raw := "v=0\r\n" +
		"o=- 1 2 IN IP4 127.0.0.1\r\n" +
		"s=-\r\n" +
		"t=0 0\r\n" +
		"a=fingerprint:sha-256 00:11\r\n" +
		"m=application 9 UDP/DTLS/SCTP webrtc-datachannel\r\n" +
		"c=IN IP4 0.0.0.0\r\n" +
		"a=candidate:1 1 udp 2122260223 192.168.1.10 4444 typ host\r\n" +
		"a=candidate:2 1 udp 1686052607 8.8.8.8 5555 typ srflx raddr 192.168.1.10 rport 4444\r\n" +
		"a=candidate:3 1 udp 1686052607 8.8.8.8 6666 typ srflx raddr 192.168.1.10 rport 4445\r\n"
	// 生产模式只提取去重后的公网 srflx 地址。
	ips := extractStaticIPs(raw, false)
	if len(ips) != 1 || !ips[0].Equal(net.ParseIP("8.8.8.8")) {
		t.Fatalf("srflx 地址提取或去重错误: %v", ips)
	}
	filtered := description(raw, false)
	if strings.Contains(filtered, "192.168.1.10") {
		t.Fatalf("私网 host 候选不应保留: %s", filtered)
	}
	// 重复 IP 与已有 srflx 应去重，固定端口候选必须排在 srflx 之前。
	result, injected := injectStaticCandidates(filtered, []net.IP{
		net.ParseIP("8.8.8.8"), net.ParseIP("8.8.8.8"), net.ParseIP("1.1.1.1"),
	}, 40000, false)
	if !injected || !validDescription(result, false) {
		t.Fatalf("注入结果无效: %s", result)
	}
	lines := strings.Split(result, "\r\n")
	firstCandidate := ""
	for _, line := range lines {
		if strings.HasPrefix(line, "a=candidate:") {
			firstCandidate = line
			break
		}
	}
	if !strings.HasPrefix(firstCandidate, "a=candidate:wwmmport ") {
		t.Fatalf("注入候选未排在候选行最前: %s", firstCandidate)
	}
	if strings.Count(result, "a=candidate:wwmmport ") != 2 {
		t.Fatalf("固定端口候选去重错误: %s", result)
	}
	if !strings.Contains(result, "a=candidate:wwmmport 1 udp 2130706431 8.8.8.8 40000 typ host") ||
		!strings.Contains(result, "a=candidate:wwmmport 1 udp 2130706431 1.1.1.1 40000 typ host") {
		t.Fatalf("固定端口候选内容错误: %s", result)
	}
	if strings.Index(result, "a=candidate:wwmmport ") > strings.Index(result, "typ srflx") {
		t.Fatalf("固定端口候选未排在 srflx 之前: %s", result)
	}
	if !strings.Contains(result, "8.8.8.8 5555 typ srflx") || !strings.Contains(result, "8.8.8.8 6666 typ srflx") {
		t.Fatalf("原有 srflx 候选被破坏: %s", result)
	}
	// 重复注入应幂等且不产生同 ip:port 重复行。
	again, ok := injectStaticCandidates(result, []net.IP{net.ParseIP("8.8.8.8")}, 40000, false)
	if !ok || strings.Count(again, "a=candidate:wwmmport ") != 1 {
		t.Fatalf("重复注入未去重: %s", again)
	}
	// 同 ip:port 的 host 候选应被最高优先级 wwmmport 行替换，避免重复行。
	localRaw := "v=0\r\n" +
		"o=- 1 2 IN IP4 127.0.0.1\r\n" +
		"s=-\r\n" +
		"t=0 0\r\n" +
		"a=fingerprint:sha-256 00:11\r\n" +
		"m=application 9 UDP/DTLS/SCTP webrtc-datachannel\r\n" +
		"c=IN IP4 0.0.0.0\r\n" +
		"a=candidate:1 1 udp 2122260223 127.0.0.1 40000 typ host\r\n"
	localIPs := extractStaticIPs(localRaw, true)
	if len(localIPs) != 1 || !localIPs[0].Equal(net.ParseIP("127.0.0.1")) {
		t.Fatalf("测试模式 host 回退提取错误: %v", localIPs)
	}
	replaced, ok := injectStaticCandidates(localRaw, localIPs, 40000, true)
	if !ok || !validDescription(replaced, true) {
		t.Fatalf("测试模式注入无效: %s", replaced)
	}
	if strings.Count(replaced, "127.0.0.1 40000") != 1 ||
		!strings.Contains(replaced, "a=candidate:wwmmport 1 udp 2130706431 127.0.0.1 40000 typ host") {
		t.Fatalf("同 ip:port host 未正确替换: %s", replaced)
	}
	// srflx 恰好与 PublicPort 同 IP 同端口时仍需注入 wwmmport，移除重复行并保留其他端口 srflx 兜底。
	samePortRaw := "v=0\r\n" +
		"o=- 1 2 IN IP4 127.0.0.1\r\n" +
		"s=-\r\n" +
		"t=0 0\r\n" +
		"a=fingerprint:sha-256 00:11\r\n" +
		"m=application 9 UDP/DTLS/SCTP webrtc-datachannel\r\n" +
		"c=IN IP4 0.0.0.0\r\n" +
		"a=candidate:4 1 udp 1686052607 9.9.9.9 40000 typ srflx\r\n" +
		"a=candidate:5 1 udp 1686052607 9.9.9.9 5555 typ srflx\r\n"
	samePortIPs := extractStaticIPs(samePortRaw, false)
	if len(samePortIPs) != 1 || !samePortIPs[0].Equal(net.ParseIP("9.9.9.9")) {
		t.Fatalf("同端口 srflx 地址提取错误: %v", samePortIPs)
	}
	samePortResult, ok := injectStaticCandidates(samePortRaw, samePortIPs, 40000, false)
	if !ok || !validDescription(samePortResult, false) {
		t.Fatalf("同端口 srflx 场景注入失败: %s", samePortResult)
	}
	samePortLines := strings.Split(samePortResult, "\r\n")
	samePortFirst := ""
	for _, line := range samePortLines {
		if strings.HasPrefix(line, "a=candidate:") {
			samePortFirst = line
			break
		}
	}
	if !strings.HasPrefix(samePortFirst, "a=candidate:wwmmport 1 udp 2130706431 9.9.9.9 40000 typ host") {
		t.Fatalf("同端口 srflx 场景首条候选不是 wwmmport: %s", samePortFirst)
	}
	if strings.Count(samePortResult, "9.9.9.9 40000") != 1 {
		t.Fatalf("同 ip:port 出现重复候选行: %s", samePortResult)
	}
	if !strings.Contains(samePortResult, "a=candidate:5 1 udp 1686052607 9.9.9.9 5555 typ srflx") {
		t.Fatalf("其他端口 srflx 兜底候选未保留: %s", samePortResult)
	}

	base := "v=0\r\n" +
		"o=- 1 2 IN IP4 127.0.0.1\r\n" +
		"s=-\r\n" +
		"t=0 0\r\n" +
		"a=fingerprint:sha-256 00:11\r\n" +
		"m=application 9 UDP/DTLS/SCTP webrtc-datachannel\r\n" +
		"c=IN IP4 0.0.0.0\r\n"
	with := func(line string) string { return base + line }
	if !validDescription(with("a=candidate:1 1 udp 2122260223 8.8.8.8 40000 typ host\r\n"), false) {
		t.Fatal("合法公网候选应通过校验")
	}
	for name, line := range map[string]string{
		"私网地址":   "a=candidate:1 1 udp 2122260223 192.168.1.2 40000 typ host\r\n",
		"保留地址":   "a=candidate:1 1 udp 2122260223 198.51.100.2 40000 typ host\r\n",
		"端口为零":   "a=candidate:1 1 udp 2122260223 8.8.8.8 0 typ host\r\n",
		"端口越界":   "a=candidate:1 1 udp 2122260223 8.8.8.8 70000 typ host\r\n",
		"端口非数字":  "a=candidate:1 1 udp 2122260223 8.8.8.8 abc typ host\r\n",
		"非法 IP":  "a=candidate:1 1 udp 2122260223 not-an-ip 40000 typ host\r\n",
		"非 UDP":  "a=candidate:1 1 tcp 2122260223 8.8.8.8 40000 typ host\r\n",
		"非 host": "a=candidate:1 1 udp 2122260223 8.8.8.8 40000 typ relay\r\n",
		"扩展字段注入": "a=candidate:1 1 udp 2122260223 8.8.8.8 40000 typ host raddr 1.2.3.4\r\n",
		"候选前缀注入": "a=evil candidate:1 1 udp 2122260223 8.8.8.8 40000 typ host\r\n",
		"连接地址注入": "c=IN IP4 10.0.0.1\r\n",
	} {
		if validDescription(with(line), false) {
			t.Fatalf("%s 应被拒绝", name)
		}
	}
}

// 测试 2：被控端固定端口端到端直连，双端上报 direct_port，离线释放且可立即重新绑定。
func TestDirectPortEndToEnd(t *testing.T) {
	a, b, _ := setup(t, true)
	port := freeUDPPort(t)
	// 建立会话前端口应由系统空闲，确认不会常驻监听。
	idle, err := net.ListenUDP("udp", &net.UDPAddr{Port: port})
	if err != nil {
		t.Fatalf("空闲检查失败: %v", err)
	}
	_ = idle.Close()
	linkPeers(t, a, b, 0, 0, "", port, 0, "")
	sid := p.Random(16)
	a.Submit(Command{Op: "dial", SID: sid, Kind: "control", ID: b.id})
	b.wait(t, "invite")
	b.Submit(Command{Op: "allow", SID: sid})
	ca := waitRoute(t, a, "direct_port")
	cb := waitRoute(t, b, "direct_port")
	if len(ca.Digest) != 32 || !bytes.Equal(ca.Digest, cb.Digest) {
		t.Fatal("双端会话摘要不一致")
	}
	// 会话期间固定端口确实被本机占用。
	if busy, e := net.ListenUDP("udp", &net.UDPAddr{Port: port}); e == nil {
		_ = busy.Close()
		t.Fatal("会话期间固定端口未绑定")
	}
	raw := []byte{1, 2, 3, 4}
	a.Write(sid, p.Control, raw)
	select {
	case f := <-b.packets:
		if f.channel != p.Control || f.sid != sid || !bytes.Equal(f.data, raw) {
			t.Fatal("固定端口直连数据不匹配")
		}
	case <-time.After(4 * time.Second):
		t.Fatal("固定端口直连未收到数据")
	}
	a.Submit(Command{Op: "stop", SID: sid})
	a.wait(t, "ended")
	if b.wait(t, "ended").Message != "closed" {
		t.Fatal("主动关闭不能触发自动重连")
	}
	// 会话关闭后立即释放固定端口，可重新绑定。
	reuse, err := net.ListenUDP("udp", &net.UDPAddr{Port: port})
	if err != nil {
		t.Fatalf("会话关闭后固定端口未释放: %v", err)
	}
	_ = reuse.Close()
}

// 测试 3：本地固定端口被占用时优雅降级为随机端口常规直连。
func TestDirectPortOccupiedFallbackDirect(t *testing.T) {
	a, b, _ := setup(t, true)
	port := freeUDPPort(t)
	hold, err := net.ListenUDP("udp", &net.UDPAddr{Port: port})
	if err != nil {
		t.Fatal(err)
	}
	defer hold.Close()
	linkPeers(t, a, b, 0, 0, "", port, 0, "")
	sid := p.Random(16)
	a.Submit(Command{Op: "dial", SID: sid, Kind: "control", ID: b.id})
	b.wait(t, "invite")
	b.Submit(Command{Op: "allow", SID: sid})
	waitRoute(t, a, "direct")
	waitRoute(t, b, "direct")
	raw := []byte{9, 8, 7}
	b.Write(sid, p.Control, raw)
	select {
	case f := <-a.packets:
		if f.channel != p.Control || !bytes.Equal(f.data, raw) {
			t.Fatal("降级直连数据不匹配")
		}
	case <-time.After(4 * time.Second):
		t.Fatal("降级直连未收到数据")
	}
	a.Submit(Command{Op: "stop", SID: sid})
	a.wait(t, "ended")
	b.wait(t, "ended")
}

type captureIO struct {
	mu     sync.Mutex
	events []Event
}

func (c *captureIO) Sign([]byte) ([]byte, error) { return nil, nil }
func (c *captureIO) Notify(e Event) {
	c.mu.Lock()
	c.events = append(c.events, e)
	c.mu.Unlock()
}
func (c *captureIO) Deliver(string, byte, []byte) {}

// newTestDirectLink 构造不接入信令的直连会话，用于直接校验 SDP 注入与端口绑定行为。
func newTestDirectLink(t *testing.T, publicPort, localPort int, publicHost string) (*directLink, *Client) {
	t.Helper()
	ctx, cancel := context.WithCancel(context.Background())
	io := &captureIO{}
	client := &Client{io: io, results: make(chan result, 8), allowLocal: true}
	client.localFilter = func(ip net.IP) bool { return ip.IsLoopback() }
	client.config = Command{PublicPort: publicPort, LocalPort: localPort, PublicHost: publicHost}
	call := &call{ctx: ctx, cancel: cancel, a: client, started: make(chan struct{})}
	d, err := newDirect(call, "", true)
	if err != nil {
		cancel()
		t.Fatal(err)
	}
	t.Cleanup(func() {
		cancel()
		d.close()
	})
	return d, client
}

// 测试 4：非对称映射端口、自定义 PublicHost（IP/域名解析/非法清洗）配置逻辑。
func TestDirectPortAsymmetricAndPublicHost(t *testing.T) {
	// 端口与主机名清洗规则。
	if cleanPort(1023) != 0 || cleanPort(1024) != 1024 || cleanPort(65535) != 65535 || cleanPort(65536) != 0 || cleanPort(-1) != 0 {
		t.Fatal("端口清洗规则错误")
	}
	if cleanPublicHost("  example.com  ") != "example.com" ||
		cleanPublicHost("bad host") != "" ||
		cleanPublicHost("bad\x00host") != "" ||
		cleanPublicHost(strings.Repeat("a", 254)) != "" ||
		cleanPublicHost(strings.Repeat("a", 253)) != strings.Repeat("a", 253) {
		t.Fatal("公网主机名清洗规则错误")
	}
	ctx := context.Background()
	if ips := resolveStaticIPs(ctx, "127.0.0.1", true); len(ips) != 1 || !ips[0].Equal(net.ParseIP("127.0.0.1")) {
		t.Fatalf("测试模式解析回环 IP 失败: %v", ips)
	}
	if ips := resolveStaticIPs(ctx, "127.0.0.1", false); len(ips) != 0 {
		t.Fatalf("生产模式不应接受回环 IP: %v", ips)
	}
	if ips := resolveStaticIPs(ctx, "8.8.8.8", false); len(ips) != 1 || !ips[0].Equal(net.ParseIP("8.8.8.8")) {
		t.Fatalf("生产模式解析公网 IP 失败: %v", ips)
	}
	if ips := resolveStaticIPs(ctx, "198.51.100.9", false); len(ips) != 0 {
		t.Fatalf("生产模式不应接受保留地址: %v", ips)
	}
	if ips := resolveStaticIPs(ctx, "localhost", true); len(ips) == 0 {
		t.Fatal("测试模式域名解析 localhost 失败")
	}
	for _, ip := range resolveStaticIPs(ctx, "localhost", false) {
		if !public(ip) {
			t.Fatalf("生产模式域名解析返回非法地址: %v", ip)
		}
	}

	publicPort := freeUDPPort(t)
	localPort := freeUDPPort(t)
	for localPort == publicPort {
		localPort = freeUDPPort(t)
	}
	// 外网端口与本地监听端口不同：实际监听 localPort，但 SDP 只宣告 PublicHost:publicPort。
	d, client := newTestDirectLink(t, publicPort, localPort, "127.0.0.1")
	if busy, err := net.ListenUDP("udp", &net.UDPAddr{Port: localPort}); err == nil {
		_ = busy.Close()
		t.Fatal("未绑定配置的本地监听端口")
	}
	d.generate("")
	select {
	case r := <-client.results:
		if r.op != "offer" {
			t.Fatalf("预期 offer，实际 %s", r.op)
		}
		if !validDescription(r.body, true) {
			t.Fatalf("生成的 offer 无效: %s", r.body)
		}
		want := "a=candidate:wwmmport 1 udp 2130706431 127.0.0.1 " + strconv.Itoa(publicPort) + " typ host"
		if !strings.Contains(r.body, want) {
			t.Fatalf("非对称映射未宣告公网端口: %s", r.body)
		}
		if strings.Contains(r.body, "a=candidate:wwmmport 1 udp 2130706431 127.0.0.1 "+strconv.Itoa(localPort)+" ") {
			t.Fatalf("不应宣告本地监听端口: %s", r.body)
		}
	case <-time.After(5 * time.Second):
		t.Fatal("等待 offer 超时")
	}
	// 会话关闭后本地端口应释放，公网端口本身从未被本机占用。
	d.close()
	reuse, err := net.ListenUDP("udp", &net.UDPAddr{Port: localPort})
	if err != nil {
		t.Fatalf("关闭后本地监听端口未释放: %v", err)
	}
	_ = reuse.Close()
	pub, err := net.ListenUDP("udp", &net.UDPAddr{Port: publicPort})
	if err != nil {
		t.Fatalf("公网端口不应被本地监听占用: %v", err)
	}
	_ = pub.Close()

	// 自定义 DDNS 域名解析后同样注入固定端口候选。
	domainPort := freeUDPPort(t)
	d2, client2 := newTestDirectLink(t, domainPort, 0, "localhost")
	d2.generate("")
	select {
	case r := <-client2.results:
		if r.op != "offer" {
			t.Fatalf("预期 offer，实际 %s", r.op)
		}
		if !strings.Contains(r.body, "a=candidate:wwmmport 1 udp 2130706431 ") ||
			!strings.Contains(r.body, strconv.Itoa(domainPort)+" typ host") ||
			!validDescription(r.body, true) {
			t.Fatalf("域名 PublicHost 注入失败: %s", r.body)
		}
	case <-time.After(5 * time.Second):
		t.Fatal("等待域名解析 offer 超时")
	}
	d2.close()
}

// 测试 5：固定端口不可达且无法直连打洞时，自动超时回退到中继。
func TestDirectPortFallbackRelay(t *testing.T) {
	a, b, h := setup(t, true)
	// 主控端只在回环监听，被控端没有可用候选，模拟无法打洞且不依赖运行器的实际网卡。
	b.localFilter = func(net.IP) bool { return false }
	port := freeUDPPort(t)
	linkPeers(t, a, b, port, 0, "127.0.0.1", 0, 0, "")
	sid := p.Random(16)
	start := time.Now()
	a.Submit(Command{Op: "dial", SID: sid, Kind: "control", ID: b.id})
	b.wait(t, "invite")
	b.Submit(Command{Op: "allow", SID: sid})
	ca := waitRoute(t, a, "relay")
	cb := waitRoute(t, b, "relay")
	if len(ca.Digest) != 32 || !bytes.Equal(ca.Digest, cb.Digest) {
		t.Fatal("中继会话摘要不一致")
	}
	if time.Since(start) < 2*time.Second {
		t.Fatal("应在固定端口直连超时后再回退中继")
	}
	raw := []byte{5, 6, 7}
	a.Write(sid, p.Control, raw)
	select {
	case f := <-b.packets:
		if f.channel != p.Control || !bytes.Equal(f.data, raw) {
			t.Fatal("中继回退数据不匹配")
		}
	case <-time.After(4 * time.Second):
		t.Fatal("中继回退未收到数据")
	}
	if h.Forwarded() == 0 {
		t.Fatal("未经过中继转发")
	}
	a.Submit(Command{Op: "stop", SID: sid})
	a.wait(t, "ended")
	b.wait(t, "ended")
	// 超时回退后固定端口资源必须已释放。
	reuse, err := net.ListenUDP("udp", &net.UDPAddr{Port: port})
	if err != nil {
		t.Fatalf("回退后固定端口未释放: %v", err)
	}
	_ = reuse.Close()
}
