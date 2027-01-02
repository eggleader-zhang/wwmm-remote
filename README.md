<div align="center">

<img src="platform/icons/wwmm.png" alt="WWMM Remote" width="88" />

# WWMM Remote

**低延迟、端到端加密的跨平台远程桌面。局域网零账号直连，跨网支持同账号直连与加密中继。**

[![Latest Release](https://img.shields.io/github/v/release/eggleader-zhang/wwmm-remote?style=flat-square&label=Release)](https://github.com/eggleader-zhang/wwmm-remote/releases/latest)
[![Platforms](https://img.shields.io/badge/Platform-macOS%20arm64%20%7C%20Windows%20x64%20%7C%20Android%20arm64%20%7C%20iOS%20%2F%20iPadOS-2f80ed?style=flat-square)](https://github.com/eggleader-zhang/wwmm-remote/releases/latest)
[![License: MITNC-1.0](https://img.shields.io/badge/License-MITNC--1.0-red?style=flat-square)](LICENSE)

[核心特性](#核心特性) · [下载安装](#下载安装) · [快速开始](#快速开始) · [技术架构](#技术架构) · [从源码构建](#从源码构建) · [版本记录](#版本记录) · [许可协议](#许可协议)

</div>

---

## 核心特性

### 高性能低延迟串流
- **全链路硬件编解码**：支持 H.264、H.265，兼容的桌面设备间支持 **H.265 4:4:4**；画质覆盖 `720p` / `1080p` / `1440p` / **`4K`（16:9 `3840×2160` 与 16:10 `3840×2400`）**，帧率支持 `30` / `60` / `120 fps`，码率上限支持自动或 `4` / `8` / `15` / `30 Mbps`。
- **原生显示与音频**：macOS 采用 ScreenCaptureKit + VideoToolbox + Metal，Windows 采用 DXGI / WGC + Media Foundation + D3D11，移动端通过 VideoToolbox / MediaCodec 硬件解码；系统声音使用 Opus 传输。
- **自适应弱网恢复**：内置 RTT、抖动、丢包率与码率趋势监控，支持动态码率调整与丢包关键帧恢复。

### 局域网零账号与跨网多路径
- **局域网即开即用**：基于 DNS-SD 自动发现与 8 位配对码配对，无需注册账号；支持跨网段及 Tailscale / WireGuard / EasyTier 等虚拟组网按地址直连（默认端口 `52183`）。
- **同账号跨网融合**：登录同一账号后自动融合局域网与公网设备（按设备公钥去重），移动端仅出现在账号设备管理中，不混入可控电脑列表。
- **智能选路**：优先局域网直连，其次互联网固定端口直连或 P2P 直连，必要时回退加密中继；支持目标设备被占用时的确认强制接管。

### 桌面与移动端深度适配
- **虚拟显示器与无屏主机**：Apple Silicon Mac 支持合盖使用虚拟屏与 `1920×1200`（`3840×2400` 2×）HiDPI；Windows 安装版支持 IddCx 虚拟显示驱动及锁屏/安全桌面会话接回。
- **完整协作能力**：多显示器切换、双向文字剪贴板（桌面端另支持截图同步、文件/文件夹拖放队列与断点续传）、远端 Caps Lock 状态同步、自然滚动方向开关与设备级参数记忆。
- **移动端原生体验**：Android 支持直板机与折叠屏（双栏设置、悬停态触控板/键盘）、本地光标绘制与形状同步、触控板/虚拟鼠标独立灵敏度调节；iOS / iPadOS 采用原生 SwiftUI + Metal + VideoToolbox，支持 iPad 外接键鼠、非锁定态触控/指针共存与指针锁定。

### 端到端安全模型
- 首次配对采用 **TLS 1.3 + SPAKE2+** 绑定 **Ed25519** 设备身份；控制与数据通道全程 **TLS 1.3**，音视频流使用 **SRTP** 加密。
- 账号远程访问提供三种本机端到端验证模式：**免密码直连**、**固定安全密码**、**一次性动态码**（6 位数字，5 分钟或验证后刷新），密码与动态码均不上传服务端；支持带密码二次校验的永久注销账号。
- 本地凭据由系统安全机制保护（macOS 钥匙串、Windows DPAPI、Android Keystore、iOS 钥匙串）。

### 历史性能基线

以下数据来自 Apple M3 Pro 局域网滚动文档测试（`1080p` / `60 fps` / H.264 硬编硬解 / Metal 呈现，连续运行 10 分钟、共 36,000 帧）：

| 指标 | 实测结果 |
| --- | --- |
| 端到端呈现延迟 | 中位数 `23.16 ms`，P95 `40.30 ms`（解码输出 P95 `16.3–17.1 ms`） |
| 文字清晰度 | 亮度 PSNR `46.5–49.9 dB`，高对比边缘 MAE `1.17–1.61 / 255` |
| 常驻物理内存 | 共享端约 `41 MiB`，查看端约 `148 MiB` |

更多设计取舍与测试方法见 [技术选型与验收标准](docs/technical-selection.md) 及基准源码 [desktop-video-bench.mm](research/desktop-video-bench.mm)。

---

## 下载安装

前往 [GitHub Releases](https://github.com/eggleader-zhang/wwmm-remote/releases/latest) 获取最新预构建安装包。被控端需为桌面电脑，移动端仅作为主控端。

| 平台 | 系统与架构要求 | 分发形式 | 支持角色 |
| --- | --- | --- | --- |
| macOS | macOS 14.4+，Apple Silicon | `WWMM-Remote.dmg` | 主控 / 被控 |
| Windows 安装版 | Windows 10 / 11，x64 | `WWMM-Remote-Setup.exe` | 主控 / 被控（含会话服务与虚拟显示驱动） |
| Windows 便携版 | Windows 10 / 11，x64 | `WWMM-Remote-Portable.exe` | 主控 / 被控（免安装单文件） |
| Android | Android 8.0+，`arm64-v8a` | `WWMM-Remote.apk` | 仅主控（直板机 / 折叠屏） |
| iOS / iPadOS | iOS / iPadOS 26.0+，`arm64` | 暂需从源码通过 Xcode 构建 | 仅主控（iPhone / iPad） |

<details>
<summary><b>Windows 便携版与各端更新说明</b></summary>

- **Windows 便携版**：双击即用，适合临时协助；退出托盘后自动清理运行文件。设备身份、配对与偏好独立保存在当前 Windows 用户目录下，删除或拷贝 EXE 不会清除/带走凭据（共用电脑使用后建议先退出账号并移除配对）。如需锁屏接回或虚拟显示器驱动，请使用安装版。
- **桌面端更新**：在「设置 → 关于与更新」或托盘菜单检查更新；便携版支持在可写目录下原地校验、替换并重启。
- **Android 更新**：在「账号与设置 → 关于与检查更新」下载并校验 APK 后安装。从早期测试签名包升级的用户请参阅 [v3.3.0 升级提示](docs/releases/v3.3.0.md)。卸载应用会清除本地身份与配对记录。
- **iOS / iPadOS**：当前版本仅支持通过 Xcode 本地签名安装或 TestFlight 分发，不包含应用内更新检查。

</details>

---

## 快速开始

### 1. 首次权限准备
- **macOS（被控端）**：前往「设置 → 权限与诊断」授予**屏幕录制**与**辅助功能**权限，并允许本地网络访问。
- **Windows（被控端）**：允许应用通过防火墙通信；如需接回锁屏会话或使用无屏虚拟显示器，请使用安装版并启用 WWMM Remote Host 服务 / 虚拟显示驱动。

### 2. 局域网零账号配对
1. 在被控电脑点击「`+ 配对` → 生成本机配对码」（8 位数字，120 秒有效，最多尝试 5 次），按需勾选是否允许今后免确认直连。
2. 在主控电脑卡片点击「配对」，或在移动端输入 8 位配对码即可完成绑定。
3. 跨私有网段或虚拟组网（Tailscale / WireGuard / EasyTier）时，在两端「设置 → 常规与网络」开启「允许跨网段和虚拟组网连接」，并通过「按地址配对」填写被控端可达地址（仅填 IP 时默认端口 `52183`）。

### 3. 同账号跨网访问
1. 在被控电脑「设置 → 账号与远程访问」登录邮箱账号，开启「允许同账号设备控制本机」，并选择本机访问验证方式（免密码直连 / 固定安全密码 / 一次性动态码）。
2. 在主控端登录同一账号即可直接发起连接。

| 连接路径 | 说明 | 优先级 |
| --- | --- | :---: |
| 局域网直连 | 同网段自动发现或已保存私有地址直连（不受「仅用加密中继」影响） | 1 |
| 互联网固定端口直连 | 需在被控电脑配置固定 UDP 端口并完成路由器端口转发 / DDNS | 2 |
| 互联网 P2P 直连 | 默认自动打洞协商，通常无需手动配置端口 | 3 |
| 加密中继 | 直连未成功时自动回退，或勾选「仅用加密中继」强制使用 | 4 |

<details>
<summary><b>桌面常用快捷键</b></summary>

| 操作 | 快捷键 |
| --- | --- |
| 打开设置中心 | macOS `⌘,` |
| 进入 / 退出全屏 | macOS `⌘⇧F` / Windows `Ctrl+Shift+F` |
| 切换远端显示器 | `Ctrl+PageUp` / `Ctrl+PageDown` |
| Windows 控 Mac 时释放键盘接管 | `Ctrl+Alt+Shift+F12` |

> Windows 控制 Mac 时默认将 `Alt` 映射为 `⌘`、`Win` 映射为 `⌥`；顶栏「大写」按钮可查看与切换远端 Caps Lock 状态。

</details>

<details>
<summary><b>常见问题排查</b></summary>

| 现象 | 排查建议 |
| --- | --- |
| 找不到局域网电脑 | 检查被控端「常规与网络 → 允许局域网发现本机」开关与系统本地网络/防火墙权限，或使用「权限与诊断 → 局域网连接检测」。 |
| 账号设备无法连接 | 确认双方登录同一账号、被控端在线且允许接收；直连不稳定时可临时开启「仅通过加密中继连接」对比测试。 |
| 已连接但无画面 | 检查被控端录屏权限及 UDP 放行；弱网下可先降至 `720P` / `30 fps` 并限制码率上限；Android 解码异常可切回 H.264。 |
| 会话途中断开 | 公网直连中断后客户端会自动尝试经中继重连（可随时取消），重连仍需通过本机访问验证。 |

</details>

---

## 技术架构

| 模块 | 目录 | 核心技术栈 |
| --- | --- | --- |
| 桌面客户端 | [`src/`](src/) | C++20、Qt 6.8+ Widgets（发布包使用 Qt 6.12.1） |
| macOS 平台层 | [`platform/macos/`](platform/macos/) | ScreenCaptureKit、VideoToolbox、Metal、CGVirtualDisplay |
| Windows 平台层 | [`platform/windows/`](platform/windows/) | DXGI / WGC、Media Foundation、D3D11、IddCx、Winlogon 会话服务 |
| Android 主控端 | [`android/`](android/) | Kotlin、Jetpack Compose、MediaCodec、NDK / JNI |
| iOS / iPadOS 主控端 | [`ios/`](ios/) | Swift 5.9、SwiftUI、VideoToolbox、Metal、GameController |
| 移动加密与媒体核心 | [`mobile_core/`](mobile_core/) | C11 / C++20、BoringSSL、libSRTP、Opus（Android 与 iOS 共用） |
| 公网辅助进程与线协议 | [`network/`](network/README.md) | Go 1.27+（桌面/Android 子进程、iOS 进程内 XCFramework） |
| 安装与自动更新器 | [`installer/`](installer/) | Go 更新与便携版原地替换逻辑 |

```text
.
├── src/                # 桌面端会话、协议、控制中心与查看器
├── platform/           # macOS / Windows 原生采集、渲染、输入、虚拟屏与图标
├── android/            # Android / 折叠屏主控端工程
├── ios/                # iOS / iPadOS 主控端工程与 XcodeGen 配置
├── mobile_core/        # Android / iOS 共用的原生加密与媒体核心
├── network/            # Go 公网辅助进程与公共线协议
├── installer/          # 安装包与便携版更新器
├── scripts/            # 本地验证、依赖构建、打包签名与发布脚本
├── tests/              # 桌面端与脚本自动化测试
└── docs/               # 技术选型、签名规范与各版本发布说明
```

---

## 从源码构建

> 本仓库包含四端客户端、移动共享核心、公网辅助进程与更新器；**账号与中继服务端位于独立私有仓库**。仅使用局域网功能时无需任何服务端配置。
>
> 若需启用账号与公网连接，请通过环境变量或对应构建配置提供 `WWMM_CLOUD_ENDPOINT`；使用自建根证书时可选填 `WWMM_CLOUD_CA_FILE` 或 `WWMM_CLOUD_CA_B64`。三端版本号均以根目录 [CMakeLists.txt](CMakeLists.txt) 为单一事实源。

### macOS（Apple Silicon）
依赖：CMake ≥ 3.24、Ninja、Xcode Command Line Tools、Go ≥ 1.27、Qt ≥ 6.8（含 `Core`/`Gui`/`Widgets`/`Network`/`Concurrent`/`Test`）。

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="$PWD/.deps/qt-6.12.1-macos"
cmake --build build
ctest --test-dir build --output-on-failure
cmake --install build --prefix "$PWD/build/dist"
open "build/dist/WWMM Remote.app"
```

### Windows x64（PowerShell / MSVC x64 Native Tools）
```powershell
$qtKit = "C:\Qt\6.12.1\msvc2022_64"
$env:Path = "$qtKit\bin;$env:Path"
cmake -S . -B build-windows -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_PREFIX_PATH=$qtKit"
cmake --build build-windows
ctest --test-dir build-windows --output-on-failure
cmake --install build-windows --prefix "$PWD/build-windows/dist"
& ".\build-windows\dist\bin\WWMM Remote.exe"
```

> 首次 CMake 配置会通过 `FetchContent` 拉取并校验固定版本的 BoringSSL、WebRTC 传输子集、Abseil、libSRTP 与 Opus；离线构建可配合 `-DFETCHCONTENT_SOURCE_DIR_*` 与 `-DFETCHCONTENT_FULLY_DISCONNECTED=ON`。

### Android
依赖：JDK 17 / 21、Go ≥ 1.27、Android SDK `compileSdk 35`（`minSdk 26`）、Build Tools `35.0.0`（本机仅装更高版本时自动适配）、NDK `27.3.13750724`、SDK CMake `3.31.6`。

```sh
cd android
sh gradlew :app:assembleDebug :app:testDebugUnitTest   # Windows 使用 gradlew.bat
```

### iOS / iPadOS
依赖：macOS + Xcode（含 iOS 26 SDK）、CMake ≥ 3.24、Go ≥ 1.27。可选复制 [ios/LocalCloud.xcconfig.example](ios/LocalCloud.xcconfig.example) 为 `ios/LocalCloud.xcconfig`（已被 `.gitignore` 忽略）填写账号服务配置。

```sh
# 1. 构建并校验双切片 XCFramework（WwmmCore + WwmmNetwork）
python3 scripts/build_ios_deps.py --verify

# 2. 运行 iOS 模拟器单元测试（跳过已最新 XCFramework 的重复同步可加 WWMM_SKIP_NETWORK_SYNC=1）
xcodebuild test \
  -project ios/WwmmRemote.xcodeproj \
  -scheme WwmmRemote \
  -destination 'platform=iOS Simulator,name=iPhone 17'
```

### 本地验证与发布 CI

在仓库根目录执行全平台本地检查（覆盖桌面端 CMake/CTest、Go `network/` 校验与竞态测试、更新器测试、便携版脚本测试以及 Android Debug 构建与单测）：

```sh
python3 scripts/test_local.py
```

`Release packages` 工作流仅在发布相关改动推送至 `main` 且同时更新了 `CMakeLists.txt` 版本号与对应的 `docs/releases/v<版本>.md` 时自动运行一次；单独推送标签不会触发构建。签名与校验细节见 [发布签名配置](docs/release-signing.md)。

<details>
<summary><b>系统级集成测试与视频基准（可选）</b></summary>

```sh
# 真实局域网回环、原生 DNS-SD 发现与系统密钥库集成测试
WWMM_TEST_DESKTOP_LAN=1 WWMM_TEST_NATIVE_DNSSD=1 WWMM_TEST_SYSTEM_VAULT=1 \
  ctest --test-dir build --output-on-failure --repeat until-fail:3

# macOS 视频画质、呈现延迟与 10 分钟双进程内存基准
./build/wwmm_video_bench --lan
./build/wwmm_video_bench --present --lan
./build/wwmm_video_bench --split 600 --lan
```

</details>

---

## 版本记录

- [v3.4.8](docs/releases/v3.4.8.md) — 修复 Windows 无头/RDP 会话切换后无法接入与卡等待首帧问题，新增桌面端同时控制多台电脑支持。
- [v3.4.7](docs/releases/v3.4.7.md) — 虚拟显示器新增 4:3 分组适配 iPad Pro 无黑边全屏，全端画质档位文案统一为 720P / 1080P / 2K / 4K 并全面适配 16:9 / 16:10 / 4:3。
- [v3.4.6](docs/releases/v3.4.6.md) — 修复 Windows 控 Windows 解锁后卡顿与会话服务身份校验断连，合入 iOS 三轮审查与协议对齐修复。
- [v3.4.5](docs/releases/v3.4.5.md) — 虚拟显示器新增 16:9 / 16:10 4K 分辨率与 macOS 16:10 HiDPI，支持 iOS 平台标识与永久注销账号。
- [v3.4.4](docs/releases/v3.4.4.md) — 修复 Windows 控 macOS 时触摸板双指滚动方向反转。
- [v3.4.3](docs/releases/v3.4.3.md) — 新增「按照自然滚动方向」开关与被占用设备强制接管。
- [v3.4.2](docs/releases/v3.4.2.md) — 新增 Windows 单文件便携版及原地自动更新。
- [v3.4.1](docs/releases/v3.4.1.md) — Android 本地光标绘制、独立灵敏度调节与三端重连改进。
- [v3.4.0](docs/releases/v3.4.0.md) — 统一多端常用操作、桌面设置中心与折叠屏双栏布局。
- [v3.0.0](docs/releases/v3.0.0.md) — 引入同账号跨网访问、直连/中继选路与局域网设备融合。

更多历史版本请参阅 [完整发布记录](docs/releases/)。

---

## 许可协议

本项目采用 [MIT + NO CLAUDE License (MITNC-1.0)](LICENSE)，SPDX 标识为 `LicenseRef-MITNC-1.0`。
