package agent

import (
	"net"
	"strconv"
	"strings"

	"golang.org/x/sys/unix"
)

// macOS 的以太网、无线局域网和雷雳网卡均以 en 加编号命名。
// 固定端口只服务路由器映射，不向 utun、共享热点或点对点设备绑定。
func directInterfaceAllowed(iface net.Interface) bool {
	suffix, ok := strings.CutPrefix(iface.Name, "en")
	_, err := strconv.ParseUint(suffix, 10, 32)
	return ok && err == nil
}

func bindDirectInterface(fd uintptr, index int, ipv6 bool) error {
	if ipv6 {
		return unix.SetsockoptInt(int(fd), unix.IPPROTO_IPV6, unix.IPV6_BOUND_IF, index)
	}
	return unix.SetsockoptInt(int(fd), unix.IPPROTO_IP, unix.IP_BOUND_IF, index)
}
