package agent

import (
	"errors"
	"net"
	"net/netip"
	"syscall"
	"testing"

	"golang.org/x/sys/windows"
)

func TestDirectWindowsInterfaceIndex(t *testing.T) {
	// 每个字节都不同，覆盖 IPv4 的字节序转换和 IPv6 的原值写入。
	if level, value := directInterfaceOption(0x01020304, false); level != windows.IPPROTO_IP || value != 0x04030201 {
		t.Fatalf("IPv4 接口选项错误：level=%d value=%08x", level, value)
	}
	if level, value := directInterfaceOption(0x01020304, true); level != windows.IPPROTO_IPV6 || value != 0x01020304 {
		t.Fatalf("IPv6 接口选项错误：level=%d value=%08x", level, value)
	}
	for _, index := range []int{-1, 0} {
		if err := bindDirectInterface(0, index, false); !errors.Is(err, windows.WSAEINVAL) {
			t.Fatalf("无效接口索引 %d 未在操作套接字之前被拒绝：%v", index, err)
		}
	}
}

func TestDirectWindowsAdapterSelection(t *testing.T) {
	const ethernet = windows.IF_TYPE_ETHERNET_CSMACD
	for _, tc := range []struct {
		name         string
		kind, tunnel uint32
		flags        uint8
		bus          string
		want         bool
	}{
		{"有线", ethernet, 0, 1, "", true},
		{"仅报告物理连接器", ethernet, 0, 4, "", true},
		{"无线", windows.IF_TYPE_IEEE80211, 0, 5, "", true},
		{"虚拟无线接口", windows.IF_TYPE_IEEE80211, 0, 0, "", false},
		{"虚拟机的模拟网卡", ethernet, 0, 0, "PCI", true},
		{"虚拟机的合成网卡", ethernet, 0, 0, "VMBUS", true},
		{"软件以太网", ethernet, 0, 0, "ROOT", false},
		{"来源不明", ethernet, 0, 0, "", false},
		{"隧道", windows.IF_TYPE_TUNNEL, 0, 1, "", false},
		{"经过封装的以太网", ethernet, 13, 1, "", false},
		{"点到点", windows.IF_TYPE_PPP, 0, 1, "", false},
		{"回环", windows.IF_TYPE_SOFTWARE_LOOPBACK, 0, 1, "", false},
		{"过滤器", ethernet, 0, 3, "PCI", false},
		{"媒介已断开", ethernet, 0, 17, "PCI", false},
		{"软件端点", ethernet, 0, 129, "PCI", false},
	} {
		t.Run(tc.name, func(t *testing.T) {
			row := windows.MibIfRow2{
				Type: tc.kind, TunnelType: tc.tunnel,
				InterfaceAndOperStatusFlags: tc.flags, OperStatus: windows.IfOperStatusUp,
			}
			bus := func(windows.GUID) string {
				if tc.kind != ethernet || tc.flags != 0 || tc.tunnel != 0 || row.OperStatus != windows.IfOperStatusUp {
					t.Fatal("已能从接口信息判断网卡类型，不应查询注册表")
				}
				return tc.bus
			}
			if got := directAdapterAllowed(&row, bus); got != tc.want {
				t.Fatalf("选卡结果 %t，预期 %t", got, tc.want)
			}
			row.OperStatus = windows.IfOperStatusDown
			if directAdapterAllowed(&row, bus) {
				t.Fatal("不能选用已停用的网卡")
			}
		})
	}
}

// 其他程序已独占所有 IPv4 接口时，固定映射不能抢占任一具体地址。
func TestDirectWindowsWildcardExclusive(t *testing.T) {
	var cfg net.ListenConfig
	cfg.Control = func(_, _ string, raw syscall.RawConn) error {
		var optionErr error
		if err := raw.Control(func(fd uintptr) {
			optionErr = windows.SetsockoptInt(windows.Handle(fd), windows.SOL_SOCKET, directExclusiveAddrUse, 1)
		}); err != nil {
			return err
		}
		return optionErr
	}
	first, err := cfg.ListenPacket(t.Context(), "udp4", "0.0.0.0:0")
	if err != nil {
		t.Fatal(err)
	}
	defer first.Close()
	interfaces, err := net.Interfaces()
	if err != nil {
		t.Fatal(err)
	}
	var addr directAddress
	for _, iface := range interfaces {
		if iface.Flags&net.FlagLoopback != 0 && iface.Flags&net.FlagUp != 0 {
			addr = directAddress{ip: netip.MustParseAddr("127.0.0.1"), index: iface.Index}
			break
		}
	}
	if addr.index == 0 {
		t.Skip("系统未启用回环接口")
	}
	if other, err := addr.listen(t.Context(), first.LocalAddr().(*net.UDPAddr).Port); err == nil {
		other.Close()
		t.Fatal("已独占的通配地址被回环套接字重复绑定")
	} else if !errors.Is(err, windows.WSAEADDRINUSE) && !errors.Is(err, windows.WSAEACCES) {
		t.Fatalf("通配绑定失败原因异常：%v", err)
	}
}

func TestDirectWindowsSocketExclusive(t *testing.T) {
	// 直接测试 Winsock 选项，仅绑定本机回环，不依赖实际网络和管理员权限。
	interfaces, err := net.Interfaces()
	if err != nil {
		t.Fatal(err)
	}
	for _, iface := range interfaces {
		if iface.Flags&net.FlagLoopback == 0 || iface.Flags&net.FlagUp == 0 {
			continue
		}
		if directInterfaceAllowed(iface) {
			t.Fatal("生产选卡不能包含回环接口")
		}
		for _, network := range []string{"udp4", "udp6"} {
			t.Run(network, func(t *testing.T) {
				ip := netip.MustParseAddr("127.0.0.1")
				if network == "udp6" {
					ip = netip.IPv6Loopback()
				}
				address := directAddress{ip: ip, index: iface.Index}
				first, err := address.listen(t.Context(), 0)
				if err != nil {
					if network == "udp6" && (errors.Is(err, windows.WSAEAFNOSUPPORT) || errors.Is(err, windows.WSAEADDRNOTAVAIL)) {
						t.Skip("当前系统未启用 IPv6 回环")
					}
					t.Fatal(err)
				}
				defer first.Close()
				// 第二个套接字即便显式要求复用，也不能抢占已绑定的地址和端口。
				var config net.ListenConfig
				config.Control = func(_, _ string, raw syscall.RawConn) error {
					var optionErr error
					if err := raw.Control(func(fd uintptr) {
						optionErr = windows.SetsockoptInt(windows.Handle(fd), windows.SOL_SOCKET, windows.SO_REUSEADDR, 1)
					}); err != nil {
						return err
					}
					return optionErr
				}
				second, err := config.ListenPacket(t.Context(), network, first.LocalAddr().String())
				if err == nil {
					second.Close()
					t.Fatal("固定 UDP 地址被其他套接字重复绑定")
				}
				if !errors.Is(err, windows.WSAEADDRINUSE) && !errors.Is(err, windows.WSAEACCES) {
					t.Fatalf("重复绑定失败原因异常：%v", err)
				}
			})
		}
		return
	}
	t.Skip("当前系统未启用回环接口")
}
