package agent

import (
	"context"
	"errors"
	"net"
	"net/netip"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"time"

	p "github.com/eggleader-zhang/wwmm-remote/network/internal/protocol"
	"github.com/pion/ice/v4"
	rtc "github.com/pion/webrtc/v4"
)

var reserved = func() []netip.Prefix {
	var result []netip.Prefix
	for _, s := range strings.Fields("0.0.0.0/8 100.64.0.0/10 192.0.0.0/24 192.0.2.0/24 192.88.99.0/24 198.18.0.0/15 198.51.100.0/24 203.0.113.0/24 240.0.0.0/4 2001::/23 2001:db8::/32 2002::/16 3fff::/20") {
		result = append(result, netip.MustParsePrefix(s))
	}
	return result
}()

// staticPortFoundation 是本机固定公网端口候选的统一 foundation 标识，用于双端精准识别路径类型。
const staticPortFoundation = "wwmmport"

// staticPortPriority 高于常规 host 候选（最高优先级 2130706431），确保固定端口候选优先被尝试。
const staticPortPriority = "2130706431"

// directPortConfig 保存单次直连会话使用的固定端口配置快照，避免与主事件循环的 settings 更新产生竞争。
type directPortConfig struct {
	publicPort int
	localPort  int
	publicHost string
}

// directPortConfig 返回当前有效的固定端口配置；仅中继模式或未配置合法公网端口时返回零值。
func (a *Client) directPortConfig() directPortConfig {
	if a == nil || a.config.Relay {
		return directPortConfig{}
	}
	port := cleanPort(a.config.PublicPort)
	if port == 0 {
		return directPortConfig{}
	}
	return directPortConfig{
		publicPort: port,
		localPort:  cleanPort(a.config.LocalPort),
		publicHost: cleanPublicHost(a.config.PublicHost),
	}
}

func public(ip net.IP) bool {
	addr, ok := netip.AddrFromSlice(ip)
	if !ok {
		return false
	}
	addr = addr.Unmap()
	if !addr.IsGlobalUnicast() || addr.IsPrivate() || addr.Is6() && addr.As16()[0]&0xe0 != 0x20 {
		return false
	}
	for _, r := range reserved {
		if r.Contains(addr) {
			return false
		}
	}
	return true
}

// 只交换真实 UDP 映射或公网地址，移除 ICE 携带的内网关联地址和扩展。
// 远端的 SDP 同样必须满足此格式，且 ICE 本身再次过滤实际探测地址。
func description(raw string, local bool) string {
	var lines []string
	for _, line := range strings.Split(raw, "\r\n") {
		if strings.HasPrefix(line, "a=candidate:") {
			f := strings.Fields(line)
			if len(f) < 8 || len(f[0]) <= len("a=candidate:") || !strings.EqualFold(f[2], "udp") || f[6] != "typ" || (f[7] != "host" && f[7] != "srflx") {
				continue
			}
			ip := net.ParseIP(f[4])
			port, err := strconv.Atoi(f[5])
			// 严格校验 IP 与端口范围，避免非法候选或注入内容进入协商 SDP。
			if ip == nil || err != nil || port < 1 || port > 65535 || (!local && !public(ip)) {
				continue
			}
			line = strings.Join(f[:8], " ")
		}
		lines = append(lines, line)
	}
	return strings.Join(lines, "\r\n")
}
func validDescription(raw string, local bool) bool {
	if len(raw) > 32768 || raw == "" || description(raw, local) != raw || !strings.Contains(raw, "a=fingerprint:sha-256 ") || strings.Count(raw, "m=") != 1 {
		return false
	}
	for _, l := range strings.Split(raw, "\r\n") {
		if strings.ContainsAny(l, "\r\n\x00") || strings.TrimSpace(l) != l {
			return false
		}
		if strings.HasPrefix(l, "c=") && l != "c=IN IP4 0.0.0.0" && l != "c=IN IP6 ::" {
			return false
		}
		if strings.HasPrefix(l, "a=") && strings.Contains(strings.ToLower(l), "candidate:") && !strings.HasPrefix(l, "a=candidate:") {
			return false
		}
	}
	return true
}

// usableStaticIP 校验并规范化固定端口候选使用的地址：生产模式仅接受公网单播，离线测试模式额外允许回环地址。
func usableStaticIP(ip net.IP, local bool) (net.IP, bool) {
	if ip == nil {
		return nil, false
	}
	addr, ok := netip.AddrFromSlice(ip)
	if !ok {
		return nil, false
	}
	addr = addr.Unmap()
	normalized := net.IP(append([]byte(nil), addr.AsSlice()...))
	if public(normalized) {
		return normalized, true
	}
	if local && addr.IsLoopback() {
		return normalized, true
	}
	return nil, false
}

// literalLoopback 仅匹配 127.0.0.1 / ::1，用于离线测试时从本机 host 候选回退提取固定端口地址。
func literalLoopback(ip net.IP) (net.IP, bool) {
	addr, ok := netip.AddrFromSlice(ip)
	if !ok {
		return nil, false
	}
	addr = addr.Unmap()
	if addr.String() != "127.0.0.1" && addr.String() != "::1" {
		return nil, false
	}
	return net.IP(append([]byte(nil), addr.AsSlice()...)), true
}

// candidateAddrKey 规范化 IP:Port 键，IPv4 映射地址与 IPv6 压缩格式统一比较。
func candidateAddrKey(host string, port int) string {
	if addr, err := netip.ParseAddr(strings.TrimSpace(host)); err == nil {
		addr = addr.Unmap().WithZone("")
		host = addr.String()
	}
	return net.JoinHostPort(host, strconv.Itoa(port))
}

// resolveStaticIPs 解析自定义公网 IP 或 DDNS 域名，域名查询最多等待 1.2 秒并过滤非法地址。
func resolveStaticIPs(ctx context.Context, host string, local bool) []net.IP {
	host = strings.TrimSpace(host)
	if host == "" {
		return nil
	}
	if ip := net.ParseIP(host); ip != nil {
		if normalized, ok := usableStaticIP(ip, local); ok {
			return []net.IP{normalized}
		}
		return nil
	}
	if ctx == nil {
		ctx = context.Background()
	}
	lookupCtx, cancel := context.WithTimeout(ctx, 1200*time.Millisecond)
	defer cancel()
	addrs, err := net.DefaultResolver.LookupIPAddr(lookupCtx, host)
	if err != nil {
		return nil
	}
	seen := map[string]struct{}{}
	var result []net.IP
	for _, item := range addrs {
		normalized, ok := usableStaticIP(item.IP, local)
		if !ok {
			continue
		}
		key := normalized.String()
		if _, dup := seen[key]; dup {
			continue
		}
		seen[key] = struct{}{}
		result = append(result, normalized)
	}
	return result
}

// extractStaticIPs 从本端已收集的 SDP 候选中提取固定端口要宣告的公网 IP。
// 生产模式优先使用 srflx 公网地址；离线测试无 srflx 时允许回退到本机 127.0.0.1 / ::1。
func extractStaticIPs(raw string, local bool) []net.IP {
	seenSrflx := map[string]struct{}{}
	seenHost := map[string]struct{}{}
	var srflx, hosts []net.IP
	for _, line := range strings.Split(raw, "\r\n") {
		if !strings.HasPrefix(line, "a=candidate:") {
			continue
		}
		f := strings.Fields(line)
		if len(f) < 8 || f[6] != "typ" {
			continue
		}
		ip := net.ParseIP(f[4])
		if ip == nil {
			continue
		}
		switch f[7] {
		case "srflx":
			if normalized, ok := usableStaticIP(ip, local); ok {
				key := normalized.String()
				if _, dup := seenSrflx[key]; !dup {
					seenSrflx[key] = struct{}{}
					srflx = append(srflx, normalized)
				}
			}
		case "host":
			if local {
				if normalized, ok := literalLoopback(ip); ok {
					key := normalized.String()
					if _, dup := seenHost[key]; !dup {
						seenHost[key] = struct{}{}
						hosts = append(hosts, normalized)
					}
				}
			}
		}
	}
	if len(srflx) != 0 {
		return srflx
	}
	return hosts
}

// injectStaticCandidates 将最高优先级的固定端口 host 候选插入到 SDP 候选行最前面。
// 同一 ip:port 若已有 host 候选会被替换，srflx 候选保留且不重复插入同地址。
func injectStaticCandidates(sdp string, ips []net.IP, publicPort int, local bool) (string, bool) {
	if publicPort < 1024 || publicPort > 65535 || len(ips) == 0 {
		return sdp, false
	}
	lines := strings.Split(sdp, "\r\n")
	// 第一步：移除旧的 wwmmport 注入行，保证重复注入幂等。
	kept := make([]string, 0, len(lines))
	for _, line := range lines {
		if strings.HasPrefix(line, "a=candidate:") {
			f := strings.Fields(line)
			if len(f) >= 8 && strings.HasPrefix(f[0], "a=candidate:") {
				if strings.TrimPrefix(f[0], "a=candidate:") == staticPortFoundation {
					continue
				}
			}
		}
		kept = append(kept, line)
	}
	var injectedLines []string
	injectedKeys := map[string]struct{}{}
	for _, ip := range ips {
		normalized, ok := usableStaticIP(ip, local)
		if !ok {
			continue
		}
		key := candidateAddrKey(normalized.String(), publicPort)
		if _, dup := injectedKeys[key]; dup {
			continue
		}
		// 即使已有同 ip:port 的 srflx/host 候选（如同端口静态 SNAT 映射），也必须注入 wwmmport 行，
		// 否则本端 injected 为 false、对端收不到固定端口候选，双端将无法识别为 direct_port。
		injectedKeys[key] = struct{}{}
		injectedLines = append(injectedLines, "a=candidate:"+staticPortFoundation+" 1 udp "+staticPortPriority+" "+
			normalized.String()+" "+strconv.Itoa(publicPort)+" typ host")
	}
	if len(injectedLines) == 0 {
		return sdp, false
	}
	// 第二步：移除与注入行同 ip:port 的原有候选（host/srflx 均替换），避免重复同时保留其他端口 srflx 兜底。
	out := make([]string, 0, len(kept)+len(injectedLines))
	for _, line := range kept {
		if strings.HasPrefix(line, "a=candidate:") {
			f := strings.Fields(line)
			if len(f) >= 8 {
				if port, err := strconv.Atoi(f[5]); err == nil {
					key := candidateAddrKey(f[4], port)
					if _, replace := injectedKeys[key]; replace {
						continue
					}
				}
			}
		}
		out = append(out, line)
	}
	insertAt := len(out)
	for i, line := range out {
		if strings.HasPrefix(line, "a=candidate:") {
			insertAt = i
			break
		}
	}
	if insertAt == len(out) && len(out) > 0 && out[len(out)-1] == "" {
		insertAt--
	}
	result := make([]string, 0, len(out)+len(injectedLines))
	result = append(result, out[:insertAt]...)
	result = append(result, injectedLines...)
	result = append(result, out[insertAt:]...)
	return strings.Join(result, "\r\n"), true
}

// staticCandidateKeys 解析 SDP 中所有 foundation == wwmmport 的规范化 ip:port 集合。
func staticCandidateKeys(sdp string) map[string]struct{} {
	result := map[string]struct{}{}
	for _, line := range strings.Split(sdp, "\r\n") {
		if !strings.HasPrefix(line, "a=candidate:") {
			continue
		}
		f := strings.Fields(line)
		if len(f) < 8 || strings.TrimPrefix(f[0], "a=candidate:") != staticPortFoundation {
			continue
		}
		if !strings.EqualFold(f[2], "udp") || f[6] != "typ" || (f[7] != "host" && f[7] != "srflx") {
			continue
		}
		if net.ParseIP(f[4]) == nil {
			continue
		}
		port, err := strconv.Atoi(f[5])
		if err != nil || port < 1 || port > 65535 {
			continue
		}
		result[candidateAddrKey(f[4], port)] = struct{}{}
	}
	return result
}

type directLink struct {
	pc     *rtc.PeerConnection
	call   *call
	dc     [4]*rtc.DataChannel
	opened atomic.Int32
	once   sync.Once
	remote sync.Once
	local  bool

	// 固定端口配置快照与资源句柄；仅在构造时写入，关闭时只读，避免并发数据竞争。
	port      directPortConfig
	sockets   *directSockets
	stun      string
	boundPort int

	// 路径识别状态：本端是否实际注入固定端口候选、是否命中固定端口直连，以及远端 wwmmport 地址集合。
	injected   atomic.Bool
	staticPort atomic.Bool
	remoteMu   sync.RWMutex
	remoteKey  map[string]struct{}
}

func newDirect(c *call, stun string, local bool) (*directLink, error) {
	port := c.a.directPortConfig()
	var settings rtc.SettingEngine
	settings.SetNetworkTypes([]rtc.NetworkType{rtc.NetworkTypeUDP4, rtc.NetworkTypeUDP6})
	settings.SetICEMulticastDNSMode(ice.MulticastDNSModeDisabled)
	settings.SetSTUNGatherTimeout(stunGatherTimeout)
	settings.SetICETimeouts(3*time.Second, 6*time.Second, time.Second)
	settings.SetSCTPMaxMessageSize(16384)
	if c.a.localFilter != nil {
		settings.SetIPFilter(c.a.localFilter)
	}
	if local {
		settings.SetIncludeLoopbackCandidate(true)
	} else {
		settings.SetRemoteIPFilter(public)
	}
	// 仅在会话建立时按需绑定本机固定 UDP 端口；端口被占用或权限不足时优雅降级为随机端口打洞。
	var sockets *directSockets
	listenPort := port.localPort
	if listenPort == 0 {
		listenPort = port.publicPort
	}
	if port.publicPort != 0 {
		sockets = listenDirect(c.ctx, directAddresses(local), listenPort)
		if sockets != nil {
			settings.SetICEUDPMux(sockets)
		} else {
			port = directPortConfig{}
			listenPort = 0
		}
	}
	cfg := rtc.Configuration{}
	if stun != "" && !local {
		cfg.ICEServers = []rtc.ICEServer{{URLs: []string{stun}}}
	}
	pc, err := rtc.NewAPI(rtc.WithSettingEngine(settings)).NewPeerConnection(cfg)
	if err != nil {
		if sockets != nil {
			_ = sockets.Close()
		}
		return nil, err
	}
	d := &directLink{pc: pc, call: c, local: local, port: port, sockets: sockets, boundPort: listenPort, stun: stun}
	pc.OnConnectionStateChange(func(s rtc.PeerConnectionState) {
		if s == rtc.PeerConnectionStateFailed || s == rtc.PeerConnectionStateDisconnected {
			c.report("iceFailed", "")
		}
	})
	for k := p.Control; k <= p.Media; k++ {
		index := k
		id, ordered, negotiated := uint16(k), k != p.Media, true
		init := &rtc.DataChannelInit{ID: &id, Ordered: &ordered, Negotiated: &negotiated}
		if !ordered {
			zero := uint16(0)
			init.MaxRetransmits = &zero
		}
		dc, e := pc.CreateDataChannel([]string{"", "control", "data", "media"}[k], init)
		if e != nil {
			pc.Close()
			if sockets != nil {
				_ = sockets.Close()
			}
			return nil, e
		}
		d.dc[k] = dc
		dc.OnOpen(func() {
			if d.opened.Add(1) == 3 {
				// 只有三条通道都已就绪且 ICE 实际选出可用 UDP 候选对，才允许提交直连。
				pair, err := pc.SCTP().Transport().ICETransport().GetSelectedCandidatePair()
				if err != nil || pair == nil || pair.Local == nil || pair.Remote == nil ||
					pair.Local.Protocol != rtc.ICEProtocolUDP || pair.Remote.Protocol != rtc.ICEProtocolUDP ||
					(!local && !public(net.ParseIP(pair.Remote.Address))) {
					c.report("iceFailed", "")
					return
				}
				// 远端命中我方 wwmmport 候选，或本端固定端口注入成功且选中本机 host 候选端口，
				// 均说明本轮实际经由固定公网端口直连。
				static := d.remoteHit(pair.Remote.Address, int(pair.Remote.Port))
				if !static && d.injected.Load() && d.boundPort != 0 &&
					int(pair.Local.Port) == d.boundPort && pair.Local.Typ == rtc.ICECandidateTypeHost {
					static = true
				}
				if static {
					d.staticPort.Store(true)
					c.report("direct_port", "")
				} else {
					c.report("direct", "")
				}
			}
		})
		dc.OnClose(func() {
			if index != p.Data {
				c.report("iceFailed", "")
			} else if d.opened.Load() == 3 {
				select {
				case <-c.started:
					if c.commit.Direct {
						c.report("dataLost", "")
					}
				default:
				}
			}
		})
		dc.OnMessage(func(m rtc.DataChannelMessage) {
			if !m.IsString {
				select {
				case <-c.started:
					if c.commit.Direct {
						c.deliver(index, m.Data)
					}
				case <-c.ctx.Done():
				}
			}
		})
	}
	go func() { <-c.ctx.Done(); d.close() }()
	return d, nil
}
func (d *directLink) close() {
	d.once.Do(func() {
		// 先同步释放固定端口复用器与底层 UDP 连接，确保会话结束后端口立即可被重新绑定。
		if d.sockets != nil {
			_ = d.sockets.Close()
		}
		go d.pc.Close()
	})
}

// setRemoteStatic 记录对端 SDP 中所有 wwmmport 候选地址，供选中候选对后识别路径类型。
func (d *directLink) setRemoteStatic(sdp string) {
	keys := staticCandidateKeys(sdp)
	d.remoteMu.Lock()
	d.remoteKey = keys
	d.remoteMu.Unlock()
}

// remoteHit 判断远端候选地址是否命中对端宣告的 wwmmport 候选集合。
func (d *directLink) remoteHit(host string, port int) bool {
	key := candidateAddrKey(host, port)
	d.remoteMu.RLock()
	_, ok := d.remoteKey[key]
	d.remoteMu.RUnlock()
	return ok
}
func (d *directLink) accept(s string) {
	d.remote.Do(func() {
		d.setRemoteStatic(s)
		if d.pc.SetRemoteDescription(rtc.SessionDescription{Type: rtc.SDPTypeAnswer, SDP: s}) != nil {
			d.call.report("iceFailed", "")
		}
	})
}
func (d *directLink) describe(offer string) {
	if offer == "" {
		d.generate("")
		return
	}
	d.remote.Do(func() {
		d.setRemoteStatic(offer)
		d.generate(offer)
	})
}
func (d *directLink) generate(offer string) {
	pc := d.pc
	var desc rtc.SessionDescription
	var err error
	op := "offer"
	if offer == "" {
		desc, err = pc.CreateOffer(nil)
	} else {
		op = "answer"
		err = pc.SetRemoteDescription(rtc.SessionDescription{Type: rtc.SDPTypeOffer, SDP: offer})
		if err == nil {
			desc, err = pc.CreateAnswer(nil)
		}
	}
	gather := rtc.GatheringCompletePromise(pc)
	if err != nil || pc.SetLocalDescription(desc) != nil {
		d.call.report("iceFailed", "")
		return
	}
	// 与 ICE 收集共用协商窗口，避免多网卡或 DDNS 查询串行占用直连期限。
	var discovery chan []net.IP
	if d.sockets != nil && (d.port.publicHost != "" || !d.local && d.stun != "") {
		discovery = make(chan []net.IP, 1)
		go func() {
			if d.port.publicHost != "" {
				discovery <- resolveStaticIPs(d.call.ctx, d.port.publicHost, d.local)
			} else {
				discovery <- d.sockets.publicIPs(d.call.ctx, d.stun)
			}
		}()
	}
	select {
	case <-gather:
	case <-d.call.ctx.Done():
		return
	}
	v := pc.LocalDescription()
	if v == nil {
		return
	}
	s := description(v.SDP, d.local)
	injected := false
	if d.sockets != nil {
		var ips []net.IP
		if discovery != nil {
			select {
			case ips = <-discovery:
			case <-d.call.ctx.Done():
				return
			}
		}
		if len(ips) == 0 && d.port.publicHost == "" {
			ips = extractStaticIPs(v.SDP, d.local)
		}
		// 注入最高优先级固定端口候选的同时保留原有 srflx 候选，映射失效时可同轮自动回退到常规打洞。
		s, injected = injectStaticCandidates(s, ips, d.port.publicPort, d.local)
	}
	if !validDescription(s, d.local) || !strings.Contains(s, "a=candidate:") {
		d.call.report("iceFailed", "")
		return
	}
	if injected {
		d.injected.Store(true)
	}
	d.call.report(op, s)
}

// 媒体的在途字节包含已发送但尚未确认的分片。按 36 Mbps 的关键帧发送节奏，
// 约 15 ms 就能填满 64 KiB。为直连媒体留出约 58 ms，不改变控制和文件通道的预算。
const directMediaWindow = 256 << 10

type mediaDataChannel interface {
	BufferedAmount() uint64
	SetBufferedAmountLowThreshold(uint64)
	OnBufferedAmountLow(func())
	Send([]byte) error
}

// 仅暂停媒体发送协程，不阻塞共用管道的读取。积压时保留手头的分片，
// 等到低水位再继续，不把未发送的关键帧分片当成发送成功。
func directMediaSender(ctx context.Context, dc mediaDataChannel) func([]byte) error {
	drained := make(chan struct{}, 1)
	dc.SetBufferedAmountLowThreshold(directMediaWindow * 3 / 4)
	dc.OnBufferedAmountLow(func() {
		select {
		case drained <- struct{}{}:
		default:
		}
	})
	return func(b []byte) error {
		if dc.BufferedAmount() > directMediaWindow {
			// 回调只在跨越阈值时触发。定时复查可避免通知滞后或丢失导致假超时。
			check := time.NewTicker(25 * time.Millisecond)
			defer check.Stop()
			until := time.Now().Add(5 * time.Second)
			for dc.BufferedAmount() > directMediaWindow {
				if time.Now().After(until) {
					return errors.New("直连媒体发送超时")
				}
				select {
				case <-ctx.Done():
					return ctx.Err()
				case <-check.C:
				case <-drained:
				}
			}
		}
		if err := ctx.Err(); err != nil {
			return err
		}
		return dc.Send(b)
	}
}

func (d *directLink) start() {
	go d.call.pump(p.Media, directMediaSender(d.call.ctx, d.dc[p.Media]))
	for k := p.Control; k <= p.Data; k++ {
		dc := d.dc[k]
		go d.call.pump(k, func(b []byte) error {
			// 文件通道与媒体共享 SCTP 的发送窗口，限制排队以保留控制带宽。
			until := time.Now().Add(5 * time.Second)
			for dc.BufferedAmount() > 65536 {
				if time.Now().After(until) {
					return errors.New("直连发送超时")
				}
				select {
				case <-d.call.ctx.Done():
					return d.call.ctx.Err()
				case <-time.After(2 * time.Millisecond):
				}
			}
			return dc.Send(b)
		})
	}
}
