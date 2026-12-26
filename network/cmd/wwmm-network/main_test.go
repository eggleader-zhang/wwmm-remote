package main

import "testing"

func TestAndroidInterfaceCompat(t *testing.T) {
	for _, test := range []struct {
		sdk  string
		want bool
	}{
		{"", false}, {"invalid", false}, {"-1", false}, {"11", false},
		{"26", false}, {"29", false}, {"30", true}, {"31", true}, {"37", true},
	} {
		if got := needsAndroidInterfaceCompat(test.sdk); got != test.want {
			t.Errorf("SDK %q 的网卡兼容模式为 %t，预期为 %t", test.sdk, got, test.want)
		}
	}
}
