package agent

import (
	"context"
	"net"
	"net/netip"
	"testing"
	"time"

	"github.com/pion/stun/v4"
)

// 本地 STUN 桩确认探测确实从固定端口发出，且映射端口可以和配置不同。
func TestDirectFixedSocketSTUN(t *testing.T) {
	server, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		t.Fatal(err)
	}
	defer server.Close()
	port := freeUDPPort(t)
	sockets := listenDirect(t.Context(), directAddresses(true), port)
	if sockets == nil {
		t.Fatal("未绑定固定端口")
	}
	defer sockets.Close()
	replies := make(chan []net.IP, 1)
	go func() { replies <- sockets.publicIPs(t.Context(), "stun:"+server.LocalAddr().String()) }()
	if err := server.SetReadDeadline(time.Now().Add(2 * time.Second)); err != nil {
		t.Fatal(err)
	}
	buf := make([]byte, 512)
	n, source, err := server.ReadFromUDP(buf)
	if err != nil {
		t.Fatal(err)
	}
	if source.Port != port || !source.IP.IsLoopback() {
		t.Fatalf("探测未使用固定端口：%v", source)
	}
	request := stun.Message{Raw: buf[:n]}
	if err := request.Decode(); err != nil || request.Type != stun.BindingRequest {
		t.Fatal("STUN 请求无效")
	}
	ip := net.IPv4(1, 1, 1, 1)
	answer := stun.MustBuild(stun.BindingSuccess, stun.NewTransactionIDSetter(request.TransactionID), stun.XORMappedAddress{IP: ip, Port: 9000})
	if _, err := server.WriteToUDP(answer.Raw, source); err != nil {
		t.Fatal(err)
	}
	if got := <-replies; len(got) != 1 || !got[0].Equal(ip) {
		t.Fatalf("未获得固定端口的公网地址：%v", got)
	}
}

func TestDirectPerAddressBindingAndClose(t *testing.T) {
	// 同一个地址被占用时其余监听必须继续工作，结束后所有已绑定地址均可立即重用。
	occupied, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		t.Fatal(err)
	}
	defer occupied.Close()
	port := occupied.LocalAddr().(*net.UDPAddr).Port
	addresses := []directAddress{{ip: netip.MustParseAddr("127.0.0.1")}, {ip: netip.IPv6Loopback()}}
	test, err := addresses[1].listen(t.Context(), port)
	if err != nil {
		t.Skipf("当前系统无法独立监听 IPv6 回环：%v", err)
	}
	test.Close()
	sockets := listenDirect(t.Context(), addresses, port)
	if sockets == nil {
		t.Fatal("单个地址失败不应放弃其余监听")
	}
	defer sockets.Close()
	got := sockets.GetListenAddresses()
	if len(got) != 1 || !got[0].(*net.UDPAddr).IP.Equal(net.IPv6loopback) {
		t.Fatalf("绑定地址异常：%v", got)
	}
	ctx, cancel := context.WithCancel(t.Context())
	cancel()
	if len(sockets.publicIPs(ctx, "stun:[::1]:3478")) != 0 {
		t.Fatal("取消后不应返回映射")
	}
	if err := sockets.Close(); err != nil {
		t.Fatal(err)
	}
	reuse, err := addresses[1].listen(t.Context(), port)
	if err != nil {
		t.Fatal("监听未释放", err)
	}
	reuse.Close()
}

func TestDirectRelayOnlyDoesNotListen(t *testing.T) {
	c := &Client{config: Command{Relay: true, PublicPort: 52184, LocalPort: 52185, PublicHost: "example.org"}}
	if c.directPortConfig() != (directPortConfig{}) {
		t.Fatal("仅中继时不应启用固定端口")
	}
}
