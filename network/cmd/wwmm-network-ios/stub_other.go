//go:build !cgo || (!ios && !darwin)

package main

// 非 Darwin 或关闭 CGO 时的占位入口，确保全仓库 go vet/build 不报错。
func main() {}
