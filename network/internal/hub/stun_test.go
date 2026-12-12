package hub

import (
	"net"
	"testing"
	"time"

	"github.com/pion/stun/v4"
)

func TestBinding(t *testing.T) {
	server, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		t.Fatal(err)
	}
	defer server.Close()
	go ServeSTUN(server)
	c, err := net.DialUDP("udp4", nil, server.LocalAddr().(*net.UDPAddr))
	if err != nil {
		t.Fatal(err)
	}
	defer c.Close()
	c.SetDeadline(time.Now().Add(2 * time.Second))
	query := stun.MustBuild(stun.TransactionID, stun.BindingRequest)
	if _, err = c.Write(query.Raw); err != nil {
		t.Fatal(err)
	}
	var b [512]byte
	n, err := c.Read(b[:])
	if err != nil {
		t.Fatal(err)
	}
	answer := &stun.Message{Raw: b[:n]}
	var addr stun.XORMappedAddress
	if answer.Decode() != nil || answer.Type != stun.BindingSuccess || answer.TransactionID != query.TransactionID || addr.GetFrom(answer) != nil || addr.String() != c.LocalAddr().String() {
		t.Fatal("映射地址或事务不匹配")
	}
}
