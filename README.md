<div align="center">

<img src="platform/icons/wwmm.png" alt="WWMM Remote" width="88" />

# WWMM Remote

**零账号 · 局域网优先 · 可选自建公网服务 · 端到端加密的 macOS / Windows 办公远程桌面**

基于 C++20 与 Qt 6 构建的原生轻量级远控工具，专为多屏办公、跨系统开发与低延迟局域网协作打磨。

[![Latest Release](https://img.shields.io/github/v/release/eggleader-zhang/wwmm-remote?style=flat-square&label=Release)](https://github.com/eggleader-zhang/wwmm-remote/releases/latest)
[![Platforms](https://img.shields.io/badge/Platform-macOS%20arm64%20%7C%20Windows%20x64-2f80ed?style=flat-square)](https://github.com/eggleader-zhang/wwmm-remote/releases/latest)
[![License](https://img.shields.io/github/license/eggleader-zhang/wwmm-remote?style=flat-square)](LICENSE)

[核心特性](#核心特性) · [安装与升级](#安装与升级) · [快速上手](#快速上手) · [快捷键与技巧](#快捷键与技巧) · [技术架构与安全](#技术架构与安全) · [从源码构建](#从源码构建) · [Code signing policy](#code-signing-policy)

</div>

---

## 为什么选择 WWMM Remote？

很多远程桌面工具强依赖云端账号、公网中转或商业订阅，在局域网办公时往往遇到限速、画质压缩发虚、Mac ↔ Windows 键位别扭、无屏主机或合盖 MacBook 无法采集等问题。

**WWMM Remote 默认在局域网内直连。需要跨网访问时，可以为两台设备接入同一台自建服务器。**

- **公网访问默认关闭**。局域网发现和连接不依赖外部服务器。启用后可选择优先直连或仅用加密中继。
- **为文字与代码清晰度优化**：原生 GPU 硬件编解码，支持最高 **4K 120 fps** 与 **H.265 4:4:4 全色度**，小字代码与表格边缘锐利清晰。
- **原生虚拟显示器与合盖远控**：Apple Silicon MacBook 合盖自动镜像至虚拟屏并保持唤醒；Windows x64 内置自研 IddCx 虚拟显示驱动，无显示器也能畅享多档高刷分辨率。
- **开源轻量**：C++20 + Qt 6 Widgets 原生构建，无 Electron 内存负担，MIT 协议开源，自动化 CI 构建与代码签名。

---

## 核心特性

### 1. 高清低延迟的办公画面
- **原生硬件管线**：macOS 采用 `ScreenCaptureKit + VideoToolbox + Metal`；Windows 采用 `DXGI Desktop Duplication + Media Foundation + D3D11`。
- **丰富编码与高刷支持**：支持 `H.265 (HEVC) 4:4:4`、`H.265`、`H.264` 硬件编解码；提供 `1080p / 1440p / 4K` 画质上限与 `30 / 60 / 120 fps` 帧率上限，遇网络拥塞或硬件限制自动平滑降级与回升。
- **局域网低抖动传输**：同网段自动优先有线链路，结合 WebRTC AIMD 码控、1 ms 平滑发包节拍与 NACK 优先重传；可随时开启连接信息浮窗查看实时延迟、抖动、丢包率与码率趋势。

### 2. 按需虚拟显示器与合盖办公
- **macOS（Apple Silicon）**：通过 `CGVirtualDisplay` 在共享期间按需创建与回收虚拟屏；MacBook 合盖且无外接显示器时自动镜像内置屏至虚拟屏，并支持在设置中开启合盖保持唤醒。
- **Windows x64**：内置自研 IddCx 虚拟显示驱动（安装时可选，也可在应用「设置 → 虚拟显示器」中按需安装/卸载），支持 `16:9` 与 `16:10`（含 `1440×900`、`1680×1050`、`1920×1200` 等）`60 / 120 Hz` 预设，共享结束自动拔出。

### 3. 专为 Mac ↔ Windows 互控打磨的细节
- **跨平台键位与中文输入**：Windows 控制 Mac 默认开启 `Alt = ⌘`、`Win = ⌥` 映射（可在设置中切换）；标准输入框支持本机中文输入法组词上屏，终端与系统快捷键走低延迟物理键码。
- **远端大写锁定（Caps Lock）指示灯**：交互控制窗口全屏按钮左侧实时同步显示远端系统的 Caps Lock 状态，一键点击即可切换并自动归还输入焦点。
- **动态同步远端光标**：本机指针直接呈现远端真实系统光标样式，也可按需关闭动态同步并独立控制本机/远程指针显示。
- **按设备记忆全部偏好**：每台已连接设备独立记住画质、帧率、编码、显示模式（适应窗口 / 原始 1:1 / 全屏）、窗口位置尺寸与远端显示器，重连即恢复；网络自动降级不会覆盖用户偏好。
- **声音、剪贴板与文件传输**：支持 Opus 系统声音同步（macOS ScreenCaptureKit / Windows WASAPI 回环）、双向文字与截图剪贴板（可设为连接时自动开启），以及多文件/文件夹拖拽排队发送与断点续传。

### 4. 清爽的多窗口与隐私保护体验
- **现代控制中心**：支持卡片视图与紧凑列表视图切换、深浅色自适应主题，双击或点击电源按钮一键直连。
- **独立多窗口协作**：控制中心与远程控制窗口完全解耦。Windows 下支持 `Alt+Tab` 独立切换且任务栏自动合并为同一应用组；macOS 将「设置」与「关于」融入顶部原生系统菜单栏，并由右上角状态栏图标常驻，随时呼出控制中心。
- **非侵入式被控提示条**：共享/被控时顶部显示可拖动的半透明隐私状态条，点击或拖动不抢前台焦点、不误弹窗口，支持一键静音、折叠与随时停止共享。

---

## 安装与升级

前往发布页下载对应平台安装包，安装包均支持完全离线安装：[下载最新版 (GitHub Releases)](https://github.com/eggleader-zhang/wwmm-remote/releases/latest)

| 平台 | 架构与系统要求 | 安装包 | 说明 |
| --- | --- | --- | --- |
| **macOS** | Apple Silicon (arm64)，macOS 14.4 及以上 | `WWMM-Remote.dmg` | 拖入「应用程序」即可；卸载只需从菜单栏退出后移至废纸篓 |
| **Windows** | x64，Windows 10 / 11 | `WWMM-Remote-Setup.exe` | 自带运行库，安装时可按需勾选虚拟显示驱动；可在系统「应用」中卸载 |

- **应用内更新**：在顶部「关于 → 检查更新…」或托盘/状态栏菜单即可直接检测并下载 GitHub Releases 最新版本；同样支持在离线环境下核验签名与构建号进行本地更新。[发布签名配置](docs/release-signing.md)
- **开机自启**：可在「设置 → 开机自动启动」或托盘菜单开启后台静默自启，保留所有已配对设备与免确认授权。

---

## 快速上手

1. **同一局域网发现与配对**
   - 在两台接入同一有线网络或 Wi-Fi 的电脑上打开 WWMM Remote。
   - 被控方点击控制中心右上角 **`+`** 生成 **8 位一次性配对码**（有效期 120 秒，最多尝试 5 次；可按需取消“允许持此配对码的设备以后免确认直连”）。
   - 主控方在控制中心选中该设备，输入 8 位配对码并按回车完成配对。
2. **跨网段或通过虚拟组网配对**
   - 两端接入同一私有路由网络或 EasyTier、Tailscale、WireGuard 等虚拟组网，在 **「设置 → 允许跨网段和虚拟组网连接」** 开启连接。此开关默认关闭，开启后会记住设置。
   - 被控方生成配对码，从配对码卡片选择组网地址并点击 **「复制地址」**。主控方点击 **「按地址配对」**，输入该地址和 8 位配对码。只输入 IP 时默认使用端口 `52183`。
   - 配对后会保存连接地址。设备在列表中显示「手动地址」时，可双击连接，也可用齿轮菜单的 **「设置连接地址…」** 修改或清除地址。
3. **首次授权（仅 macOS 被控端）**
   - 从顶部系统菜单栏打开 **「设置 → 权限检查…」**，按提示在「系统设置 → 隐私与安全性」中授予 **屏幕录制**、**辅助功能** 与 **本地网络** 权限。
4. **一键连接与高效操控**
   - 双击已配对设备卡片或点击卡片上的电源按钮即可进入远程控制；点击齿轮图标可切换只读查看、免确认直连、重新配对或撤销信任。
   - 在远控窗口顶部可切换多显示器页签、查看/切换远端大写锁定、发送快捷操作（锁屏、任务视图、切换应用、发送文件等），或点击「控制中心」调整画质、帧率、编码、缩放与声音。

---

### 跨网络访问（需两端使用包含此功能的版本）

1. 按[自建服务指南](network/README.md)部署服务。管理员给每台设备分别签发一次性接入码。
2. 两端在「设置 → 公网访问」填写同一 HTTPS 地址并接入。被控端另行打开「允许通过公网连接本机」。
3. 在被控端选择「公网配对 → 让对方连接」，生成 8 位临时配对码。主控端输入对方 12 位设备 ID 和配对码。
4. 点击设备连接。每次公网查看或控制都要被控端当场同意。局域网免确认、自动连接和自动剪贴板同步不适用于公网。

设备列表的「公网可用」表示对端已上线并开启接收。会话建立后，查看器显示实际使用的 P2P 直连或加密中继。希望避免与对端交换直连地址时，请在连接前选择「仅用中继」。

## Windows 被控端的锁屏与显示器

Windows 被控端升级至 2.6.0 时，按安装提示授权 WWMM Remote Host 服务，并在需要无人值守连接的设备上开启现有的免确认授权。运行 WWMM 的用户关闭微软远程桌面后，可以从 Mac 或 Windows 双击这台设备，在同一远控窗口手动解锁 Windows 并回到原用户桌面。被控端已经解锁时直接显示工作区。

虚拟屏自动模式会在无头机上使用已安装的 WWMM Virtual Display。接有实体显示器时，使用 Windows 原来的屏幕布局，可以在远控窗口顶部切换显示器。Windows 本机锁屏和跨用户访问隔离继续生效。

## 快捷键与技巧

| 场景 | 操作 / 快捷键 | 说明 |
| --- | --- | --- |
| 进入 / 退出全屏 | macOS `⌘⇧F` · Windows `Ctrl+Shift+F` | 仅本地响应不透传远端；全屏后可通过半透明悬浮球呼出完整控制中心 |
| 切换远端显示器 | `Ctrl+PageUp` / `Ctrl+PageDown` | 多屏共享时快速轮切远端屏幕，也可直接点击顶栏显示器页签 |
| 切换远端大写锁定 | 点击顶栏「大写」指示灯 | 绿灯表示远端大写锁定开启，点击即切换并自动交还打字焦点 |
| Windows 控 Mac 释放键盘 | `Ctrl+Alt+Shift+F12` | 启用 Mac 键位映射（`Alt=⌘`、`Win=⌥`）时可一键释放键盘接管 |
| 局域网连通排障 | 「设置 → 连接检测…」 | 支持 IPv4 / IPv6（含 `%接口`）TCP 直连与往返耗时检测 |
| 虚拟组网设备未出现在列表 | 「按地址配对」 | 使用对方的组网 IP 和配对码，后续可通过已保存的地址直连和重连 |

> 提示：若配对成功但等待画面超时，请确认被控端录屏权限已开启，并检查系统防火墙是否放行 WWMM Remote 在当前局域网收发 UDP 数据包。

---

## 技术架构与安全

### 安全设计
- **零信任配对**：首次配对使用固定版本 BoringSSL 的 **TLS 1.3 SPAKE2+**（RFC 9383），双方在加密通道内用 **Ed25519** 签署会话与公钥；配对码仅驻留内存。
- **系统级凭据保管**：macOS 将设备私钥与信任列表存储于系统**钥匙串（Keychain）**；Windows 使用当前用户的 **DPAPI** 加密并原子写入本地文件。
- **全链路端到端加密**：每次会话执行双向认证 **TLS 1.3** 握手并导出独立媒体密钥（RFC 8446 §7.5）；控制指令、剪贴板与文件走独立认证 TLS 连接，音视频流与高频鼠标移动由 **libSRTP** 加密传输。
- **局域网隔离**：仅在已连接的局域网接口广播 `_wwmm-remote._tcp.local.`（macOS Bonjour / Windows 原生 DNS-SD），跳过系统代理。

### 核心组件一览

| 模块 | macOS (Apple Silicon) | Windows (x64) |
| --- | --- | --- |
| 界面与核心 | C++20 / Qt 6 Widgets | C++20 / Qt 6 Widgets |
| 屏幕采集与渲染 | ScreenCaptureKit / Metal | DXGI Desktop Duplication / D3D11 |
| 硬件编解码 | VideoToolbox (H.264 / HEVC / 4:4:4) | Media Foundation (H.264 / HEVC / 4:4:4) |
| 虚拟显示器 | `CGVirtualDisplay` + 合盖镜像 | 自研 IddCx 虚拟显示驱动 |
| 系统音频 | ScreenCaptureKit + Opus / SRTP | WASAPI Loopback + Opus / SRTP |
| 传输与加密 | BoringSSL (TLS 1.3 / SPAKE2+) / libwebrtc RTP & AIMD / libSRTP | 同左 |

### 性能基线参考
在 Apple M3 Pro 上通过局域网接口连续 10 分钟、36,000 帧 1080p 60 fps 滚动文档实测（H.264 硬编硬解 + Metal 呈现）：
- **端到端视频呈现延迟**：中位数 `23.16 ms`（P95 `40.30 ms`），解码输出 P95 `16.3–17.1 ms`
- **文字清晰度**：亮度 PSNR `46.5–49.9 dB`，高对比文字边缘 MAE `1.17–1.61 / 255`
- **内存占用**：共享端常驻物理内存约 `41 MiB`，查看端约 `148 MiB`

更多设计细节与验收标准见 [技术选型与验收标准](docs/technical-selection.md) 及基准测试源码 [desktop-video-bench.mm](research/desktop-video-bench.mm)。

---

## 从源码构建

### 环境要求
- CMake ≥ 3.24、Ninja、C/C++20 工具链
- Go 1.27 或更高版本，用于构建随应用安装的公网辅助进程。离线构建前在 `network` 目录执行 `go mod download`。
- Qt ≥ 6.8 桌面 SDK（模块：`Core`、`Gui`、`Widgets`、`Network`、`Concurrent`，测试需要 `Test`；官方发布包使用 Qt 6.12.1）
- 首次配置通过 FetchContent 拉取并校验固定版本依赖：BoringSSL、WebRTC 传输子集、Abseil、libSRTP、Opus。离线构建可通过 `-DFETCHCONTENT_SOURCE_DIR_*` 指定本地源码目录并配合 `-DFETCHCONTENT_FULLY_DISCONNECTED=ON`。

### macOS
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

### 系统级集成测试与视频基准（可选）
```sh
# 启用真实局域网回环、原生 DNS-SD 发现与系统密钥库集成测试
WWMM_TEST_DESKTOP_LAN=1 WWMM_TEST_NATIVE_DNSSD=1 WWMM_TEST_SYSTEM_VAULT=1 \
  ctest --test-dir build --output-on-failure --repeat until-fail:3

# macOS 视频画质、呈现延迟与 10 分钟双进程内存基准
./build/wwmm_video_bench --lan
./build/wwmm_video_bench --present --lan
./build/wwmm_video_bench --split 600 --lan
```

---

## 版本记录

完整更新日志见 [`docs/releases/`](docs/releases/) 目录：

- [v2.7.4](docs/releases/v2.7.4.md) 被控端悬浮隐私栏支持屏幕内自由拖动、记住上次位置及上/左/右边缘自动隐藏与悬停呼出，保留折叠缩短功能。
- [v2.7.3](docs/releases/v2.7.3.md) 默认透传物理按键，修复切换应用后中文输入法失效的问题，避免 Windows 控制 Mac 时 Shift 误切本机输入法。
- [v2.7.2](docs/releases/v2.7.2.md) 改善跨网段和锁屏切换时的远控稳定性，修复 Windows 采集退出卡顿和 macOS 退出菜单频繁刷新。
- [v2.7.1](docs/releases/v2.7.1.md) 私有跨网段连接使用系统路由，改善 Surge 和 VPN 下的媒体连接，优化 macOS `⌘Q` 和按地址配对提示。
- [v2.7.0](docs/releases/v2.7.0.md) 支持 EasyTier、Tailscale、WireGuard 等私有组网和跨网段连接，可按 IP 配对、保存地址直连和断线重连。
- [v2.6.4](docs/releases/v2.6.4.md) 修复 macOS 查看端在虚拟屏上无法确认首帧和使用键鼠的问题，Windows 查看端缺少硬解时可自动切换到 H.264 软件播放。
- [v2.6.3](docs/releases/v2.6.3.md) 修复 Windows 锁屏键鼠输入失效和 macOS 查看端闪白，短暂重连时保留锁屏分辨率。
- [v2.6.2](docs/releases/v2.6.2.md) 修复普通用户接入 Windows 锁屏时的会话服务身份校验误报，校验失败时显示具体原因。
- [v2.6.1](docs/releases/v2.6.1.md) 改善 macOS 共享时的屏幕唤醒和合盖选屏，虚拟屏创建失败会自动重试，两端均可查看失败原因。
- [v2.6.0](docs/releases/v2.6.0.md) 支持从 macOS 和 Windows 接回 Windows 原用户桌面，并区分无头、单屏和多屏配置。
- **[v2.3.0](docs/releases/v2.3.0.md)** — 远端大写锁定指示灯与一键切换（协议 v21），按设备记忆画质/帧率/编码/显示与全屏状态
- **[v2.2.0](docs/releases/v2.2.0.md)** / **[v2.2.1](docs/releases/v2.2.1.md)** — Parallels 风格控制中心、macOS 原生顶部菜单栏、独立多窗口与任务栏同组、被控栏非激活防护
- **[v2.1.0](docs/releases/v2.1.0.md) – [v2.1.3](docs/releases/v2.1.3.md)** — 有线链路优先、1 ms 平滑发包与低延迟码控、MacBook 合盖自动镜像虚拟屏、16:10 虚拟屏预设
- **[v2.0.0](docs/releases/v2.0.0.md)** — Apple Silicon macOS 与 Windows x64 按需虚拟显示器（`CGVirtualDisplay` / IddCx 驱动）
- **[v1.7.0](docs/releases/v1.7.0.md)** — H.265 / HEVC 4:4:4 硬件编解码、大文件断点续传与底层安全加固

---

## Code signing policy

Free code signing provided by [SignPath.io](https://about.signpath.io/), certificate by [SignPath Foundation](https://signpath.org/).

- **Team roles**: Committers, reviewers, and approvers are maintained by the repository owner [@eggleader-zhang](https://github.com/eggleader-zhang) (Bill Zhang). All release artifacts are built automatically from source via [GitHub Actions](https://github.com/eggleader-zhang/wwmm-remote/actions/workflows/release.yml) and require manual approval before signing.
- **Privacy**: This program will not transfer any information to other networked systems unless specifically requested by the user or the person installing or operating it.
- **License**: Released under the [MIT License](LICENSE).
