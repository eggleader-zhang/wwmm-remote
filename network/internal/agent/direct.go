package agent

import (
	"errors"
	"net"
	"net/netip"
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
			if len(f) < 8 || !strings.EqualFold(f[2], "udp") || f[6] != "typ" || (f[7] != "host" && f[7] != "srflx") || (!local && !public(net.ParseIP(f[4]))) {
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

type directLink struct {
	pc     *rtc.PeerConnection
	call   *call
	dc     [4]*rtc.DataChannel
	opened atomic.Int32
	once   sync.Once
	remote sync.Once
	local  bool
}

func newDirect(c *call, stun string, local bool) (*directLink, error) {
	var settings rtc.SettingEngine
	settings.SetNetworkTypes([]rtc.NetworkType{rtc.NetworkTypeUDP4, rtc.NetworkTypeUDP6})
	settings.SetICEMulticastDNSMode(ice.MulticastDNSModeDisabled)
	settings.SetSTUNGatherTimeout(900 * time.Millisecond)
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
	cfg := rtc.Configuration{}
	if stun != "" && !local {
		cfg.ICEServers = []rtc.ICEServer{{URLs: []string{stun}}}
	}
	pc, err := rtc.NewAPI(rtc.WithSettingEngine(settings)).NewPeerConnection(cfg)
	if err != nil {
		return nil, err
	}
	d := &directLink{pc: pc, call: c, local: local}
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
				c.report("direct", "")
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
func (d *directLink) close() { d.once.Do(func() { go d.pc.Close() }) }
func (d *directLink) accept(s string) {
	d.remote.Do(func() {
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
	d.remote.Do(func() { d.generate(offer) })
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
	if !validDescription(s, d.local) || !strings.Contains(s, "a=candidate:") {
		d.call.report("iceFailed", "")
		return
	}
	d.call.report(op, s)
}
func (d *directLink) start() {
	for k := p.Control; k <= p.Media; k++ {
		index, dc := k, d.dc[k]
		go d.call.pump(index, func(b []byte) error {
			// 文件通道与媒体共享 SCTP 的发送窗口，限制排队以保留控制带宽。
			until := time.Now().Add(5 * time.Second)
			for dc.BufferedAmount() > 65536 {
				if index == p.Media {
					return nil
				}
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
