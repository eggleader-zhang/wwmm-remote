package agent

import (
	"net"
	"testing"

	"golang.org/x/sys/unix"
)

func TestDirectDarwinInterface(t *testing.T) {
	for name, want := range map[string]bool{"en0": true, "en14": true, "utun9": false, "awdl0": false, "lo0": false, "en": false, "en1x": false} {
		if directInterfaceAllowed(net.Interface{Name: name}) != want {
			t.Errorf("网卡 %q 筛选错误", name)
		}
	}
	// 用回环接口检查内核实际保存的索引，无需访问公网。
	iface, err := net.InterfaceByName("lo0")
	if err != nil {
		t.Fatal(err)
	}
	addr := directAddresses(true)[0]
	addr.index = iface.Index
	conn, err := addr.listen(t.Context(), 0)
	if err != nil {
		t.Fatal(err)
	}
	defer conn.Close()
	raw, err := conn.SyscallConn()
	if err != nil {
		t.Fatal(err)
	}
	var index int
	var readErr error
	if err := raw.Control(func(fd uintptr) { index, readErr = unix.GetsockoptInt(int(fd), unix.IPPROTO_IP, unix.IP_BOUND_IF) }); err != nil {
		t.Fatal(err)
	}
	if readErr != nil || index != iface.Index {
		t.Fatalf("网卡索引错误：%d，%v", index, readErr)
	}
}
