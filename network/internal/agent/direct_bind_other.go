//go:build !darwin && !windows

package agent

import "net"

// 其他平台按本地地址分别监听，不要求绑定设备的额外系统权限。
func directInterfaceAllowed(iface net.Interface) bool            { return true }
func bindDirectInterface(fd uintptr, index int, ipv6 bool) error { return nil }
