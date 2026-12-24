# WWMM Remote 桌面端网络辅助进程

`network/` 仅包含桌面客户端随附的网络辅助进程 `wwmm-network` 与公共线协议 `internal/protocol`，后端服务端代码已拆分为独立私有仓库。

## 目录结构

- `cmd/wwmm-network`：受 Qt 桌面端管理的辅助进程，通过匿名管道承载信令、直连与中继密文转发。
- `internal/agent`：桌面端辅助进程实现，测试使用纯内存信令桩，不依赖数据库或外部服务。
- `internal/protocol`：客户端与自建服务共用的线协议字段、消息签名与设备摘要结构。

## 验证

在本目录执行：

```sh
# 校验依赖、静态检查、竞态测试与跨平台静态编译
go mod verify
go vet ./...
go test -race ./...
CGO_ENABLED=0 go build -mod=readonly -trimpath -o wwmm-network ./cmd/wwmm-network
```

桌面项目的 `ctest --test-dir build --output-on-failure` 包含客户端辅助进程与临时 HTTPS 测试桩的离屏集成测试。
