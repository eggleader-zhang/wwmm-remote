package agent

import (
	"math/bits"
	"net"
	"strings"

	"golang.org/x/sys/windows"
	"golang.org/x/sys/windows/registry"
)

// Windows SDK 的 ws2ipdef.h 对 IP_UNICAST_IF 和 IPV6_UNICAST_IF 使用相同编号。
const (
	directUnicastIF        = 31
	directExclusiveAddrUse = ^windows.SO_REUSEADDR
)

func bindDirectInterface(fd uintptr, index int, ipv6 bool) error {
	if index <= 0 || int(uint32(index)) != index {
		return windows.WSAEINVAL
	}
	// 仅限固定端口的 Control 回调，在 bind 之前阻止其他套接字抢占该地址。
	socket := windows.Handle(fd)
	if err := windows.SetsockoptInt(socket, windows.SOL_SOCKET, directExclusiveAddrUse, 1); err != nil {
		return err
	}
	level, value := directInterfaceOption(uint32(index), ipv6)
	return windows.SetsockoptInt(socket, level, directUnicastIF, int(value))
}

func directInterfaceOption(index uint32, ipv6 bool) (int, uint32) {
	// Winsock 的 IPv4 接口索引用网络字节序，IPv6 则直接使用主机序。
	if ipv6 {
		return windows.IPPROTO_IPV6, index
	}
	return windows.IPPROTO_IP, bits.ReverseBytes32(index)
}

func directInterfaceAllowed(iface net.Interface) bool {
	if iface.Index <= 0 || int(uint32(iface.Index)) != iface.Index || iface.Flags&net.FlagUp == 0 ||
		iface.Flags&(net.FlagLoopback|net.FlagPointToPoint) != 0 {
		return false
	}
	row := windows.MibIfRow2{InterfaceIndex: uint32(iface.Index)}
	if windows.GetIfEntry2Ex(windows.MibIfEntryNormalWithoutStatistics, &row) != nil {
		return false
	}
	return directAdapterAllowed(&row, directAdapterBus)
}

func directAdapterAllowed(row *windows.MibIfRow2, bus func(windows.GUID) string) bool {
	// MIB_IF_ROW2.InterfaceAndOperStatusFlags 的位序由 netioapi.h 定义。
	const (
		hardware     = 1 << 0
		filter       = 1 << 1
		connector    = 1 << 2
		disconnected = 1 << 4
		endpoint     = 1 << 7
	)
	flags := row.InterfaceAndOperStatusFlags
	if row.OperStatus != windows.IfOperStatusUp || row.TunnelType != 0 ||
		flags&(filter|disconnected|endpoint) != 0 ||
		(row.Type != windows.IF_TYPE_ETHERNET_CSMACD && row.Type != windows.IF_TYPE_IEEE80211) {
		return false
	}
	// 驱动已报告硬件接口或物理连接器时，直接采用系统信息，不再查设备总线。
	if flags&(hardware|connector) != 0 {
		return true
	}
	// 少数来宾以太网驱动不设置这两个标志。仅对此类接口查询设备总线，
	// 兼容 Hyper-V 合成网卡和模拟 PCI 网卡，同时排除普通软件 TAP 网卡。
	if row.Type != windows.IF_TYPE_ETHERNET_CSMACD {
		return false
	}
	switch bus(row.InterfaceGuid) {
	case "PCI", "USB", "VMBUS", "XENVIF", "XENBUS":
		return true
	}
	return false
}

func directAdapterBus(guid windows.GUID) string {
	const adapters = `SYSTEM\CurrentControlSet\Control\Network\{4D36E972-E325-11CE-BFC1-08002BE10318}\`
	key, err := registry.OpenKey(registry.LOCAL_MACHINE, adapters+guid.String()+`\Connection`, registry.QUERY_VALUE)
	if err != nil {
		return ""
	}
	defer key.Close()
	id, _, err := key.GetStringValue("PnpInstanceID")
	if err != nil {
		return ""
	}
	bus, device, ok := strings.Cut(id, `\`)
	if !ok || device == "" {
		return ""
	}
	return strings.ToUpper(bus)
}
