package main

import (
	"os"
	"runtime"
	"strconv"

	"github.com/eggleader-zhang/wwmm-remote/network/internal/agent"
	"github.com/wlynxg/anet"
)

// 不带 CGO 时 anet 无法识别系统版本。Android 11 起普通应用不能再通过
// net.Interfaces 枚举网卡，必须在 Pion 初始化前切换到兼容路径。
func needsAndroidInterfaceCompat(sdk string) bool {
	level, err := strconv.Atoi(sdk)
	return err == nil && level >= 30
}

func main() {
	if runtime.GOOS == "android" && needsAndroidInterfaceCompat(os.Getenv("WWMM_ANDROID_SDK_INT")) {
		// anet 接收 Android 主版本号而非 SDK 级别，11 代表 11 及以上。
		anet.SetAndroidVersion(11)
	}
	pipe := agent.Pipe{In: os.Stdin, Out: os.Stdout}
	_ = pipe.Run()
}
