package hub

import (
	"net"

	"github.com/pion/stun/v4"
	"golang.org/x/time/rate"
)

// 只处理同一来源的 STUN 绑定请求，不提供 TURN 分配、代发或更换回包地址的功能。
// 默认关闭，独立于 HTTPS 监听。总速率和请求大小均有上限。
func ServeSTUN(conn *net.UDPConn) error {
	limit := rate.NewLimiter(128, 256)
	var buf [513]byte
	for {
		n, addr, err := conn.ReadFromUDP(buf[:])
		if err != nil {
			return err
		}
		if n > 512 || !stun.IsMessage(buf[:n]) || !limit.Allow() {
			continue
		}
		request := &stun.Message{Raw: buf[:n]}
		if request.Decode() != nil || request.Type != stun.BindingRequest || int(request.Length)+20 != n {
			continue
		}
		if request.Contains(stun.AttrFingerprint) && stun.Fingerprint.Check(request) != nil {
			continue
		}
		response, err := stun.Build(request, stun.BindingSuccess, &stun.XORMappedAddress{IP: addr.IP, Port: addr.Port})
		if err == nil {
			_, _ = conn.WriteToUDP(response.Raw, addr)
		}
	}
}
