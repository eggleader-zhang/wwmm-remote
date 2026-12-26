package agent

import (
	"context"
	"net"
	"net/netip"
	"strconv"
	"strings"
	"syscall"
	"time"

	"github.com/pion/ice/v4"
)

const stunGatherTimeout = 900 * time.Millisecond

// 每张网卡使用自己的收发套接字。多路复用器统一负责关闭全部端口。
type directSockets struct {
	*ice.MultiUDPMuxDefault
	listeners []*ice.UniversalUDPMuxDefault
}

type directAddress struct {
	ip    netip.Addr
	index int
}

func directAddresses(local bool) []directAddress {
	// 离线夹具只使用 IPv4 回环，既不接触真实网卡，也不依赖双栈映射行为。
	if local {
		return []directAddress{{ip: netip.MustParseAddr("127.0.0.1")}}
	}
	interfaces, err := net.Interfaces()
	if err != nil {
		return nil
	}
	var result []directAddress
	seen := make(map[netip.Addr]bool)
	for _, iface := range interfaces {
		if iface.Index <= 0 || iface.Flags&net.FlagUp == 0 || iface.Flags&(net.FlagLoopback|net.FlagPointToPoint) != 0 || !directInterfaceAllowed(iface) {
			continue
		}
		addrs, err := iface.Addrs()
		if err != nil {
			continue
		}
		for _, a := range addrs {
			prefix, err := netip.ParsePrefix(a.String())
			if err != nil {
				continue
			}
			ip := prefix.Addr().Unmap()
			if !ip.IsGlobalUnicast() || seen[ip] {
				continue
			}
			seen[ip] = true
			result = append(result, directAddress{ip, iface.Index})
		}
	}
	return result
}

// 在 bind 之前指定出口。只绑定源 IP 仍可能由虚拟网卡接管回包。
func (a directAddress) listen(ctx context.Context, port int) (*net.UDPConn, error) {
	network := "udp4"
	if a.ip.Is6() {
		network = "udp6"
	}
	var cfg net.ListenConfig
	if a.index > 0 {
		cfg.Control = func(_, _ string, raw syscall.RawConn) error {
			var bindErr error
			if err := raw.Control(func(fd uintptr) { bindErr = bindDirectInterface(fd, a.index, a.ip.Is6()) }); err != nil {
				return err
			}
			return bindErr
		}
	}
	packet, err := cfg.ListenPacket(ctx, network, net.JoinHostPort(a.ip.String(), strconv.Itoa(port)))
	if err != nil {
		return nil, err
	}
	return packet.(*net.UDPConn), nil
}

func listenDirect(ctx context.Context, addresses []directAddress, port int) *directSockets {
	var muxes []ice.UDPMux
	sockets := &directSockets{}
	for _, a := range addresses {
		conn, err := a.listen(ctx, port)
		if err != nil {
			continue
		}
		mux := ice.NewUniversalUDPMuxDefault(ice.UniversalUDPMuxParams{UDPConn: conn})
		sockets.listeners = append(sockets.listeners, mux)
		muxes = append(muxes, mux)
	}
	if len(muxes) == 0 {
		return nil
	}
	sockets.MultiUDPMuxDefault = ice.NewMultiUDPMuxDefault(muxes...)
	return sockets
}

// Pion 的普通 srflx 探测使用临时端口，出口可能与路由器映射不同。
// 固定端口在原套接字上并行探测，保留 Pion 自身的自动打洞候选。
func (s *directSockets) publicIPs(ctx context.Context, stun string) []net.IP {
	endpoint, ok := strings.CutPrefix(stun, "stun:")
	if !ok {
		return nil
	}
	host, service, err := net.SplitHostPort(endpoint)
	if err != nil {
		return nil
	}
	port, err := strconv.ParseUint(service, 10, 16)
	if err != nil || port == 0 {
		return nil
	}
	ctx, cancel := context.WithTimeout(ctx, stunGatherTimeout)
	defer cancel()
	servers, err := net.DefaultResolver.LookupNetIP(ctx, "ip", host)
	if err != nil {
		return nil
	}
	replies := make(chan net.IP, len(s.listeners))
	pending := 0
	for _, listener := range s.listeners {
		v4 := listener.LocalAddr().(*net.UDPAddr).IP.To4() != nil
		for _, server := range servers {
			if server.Unmap().Is4() != v4 {
				continue
			}
			dest := net.UDPAddrFromAddrPort(netip.AddrPortFrom(server.Unmap(), uint16(port)))
			pending++
			go func() {
				mapped, err := listener.GetXORMappedAddrContext(ctx, dest, stunGatherTimeout)
				if err != nil || mapped == nil || !public(mapped.IP) {
					replies <- nil
					return
				}
				// 端口转发可与 NAT 分配的出站端口不同，只采纳地址。
				replies <- mapped.IP
			}()
			break
		}
	}
	var ips []net.IP
	for range pending {
		select {
		case ip := <-replies:
			if ip != nil {
				ips = append(ips, ip)
			}
		case <-ctx.Done():
			return ips
		}
	}
	return ips
}
