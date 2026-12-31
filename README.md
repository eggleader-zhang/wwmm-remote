<div align="center">

<img src="platform/icons/wwmm.png" alt="WWMM Remote" width="88" />

# WWMM Remote

**从 Mac、Windows 或 Android 远程访问电脑。局域网内无需账号，跨网时可登录同一账号。**

[![Latest Release](https://img.shields.io/github/v/release/eggleader-zhang/wwmm-remote?style=flat-square&label=Release)](https://github.com/eggleader-zhang/wwmm-remote/releases/latest)
[![Platforms](https://img.shields.io/badge/Platform-macOS%20arm64%20%7C%20Windows%20x64%20%7C%20Android%20arm64-2f80ed?style=flat-square)](https://github.com/eggleader-zhang/wwmm-remote/releases/latest)
[![License: MITNC-1.0](https://img.shields.io/badge/License-MITNC--1.0-red?style=flat-square)](LICENSE)

[安装与升级](#安装与升级) · [快速上手](#快速上手) · [连接方式与排查](#连接方式与排查) · [远控操作](#远控操作) · [技术架构](#技术架构) · [从源码构建](#从源码构建) · [版本记录](#版本记录)

</div>

## 安装与升级

在 [GitHub Releases](https://github.com/eggleader-zhang/wwmm-remote/releases/latest) 下载对应平台的文件。被控电脑需要运行 WWMM Remote，手机只作为主控端。

| 平台 | 系统与架构 | 下载文件 | 可用角色 |
| --- | --- | --- | --- |
| macOS | 14.4 及以上，Apple Silicon | `WWMM-Remote.dmg`，拖入「应用程序」 | 主控、被控 |
| Windows 安装版 | Windows 10 / 11，x64 | `WWMM-Remote-Setup.exe`，可选装会话服务和虚拟显示驱动 | 主控、被控 |
| Windows 便携版 | Windows 10 / 11，x64 | `WWMM-Remote-Portable.exe`，双击直接运行 | 主控、被控 |
| Android | Android 8.0 及以上，arm64-v8a | `WWMM-Remote.apk`，按系统提示安装 | 仅主控，支持直板机和折叠屏 |

**Windows 便携版**只需下载一个 EXE。首次使用按系统提示允许网络访问，配对和授权方式与安装版相同。临时协助结束后，从托盘退出即可清理运行文件。要接回锁屏或已断开的 Windows 会话，或为无屏主机安装虚拟显示驱动，请使用安装版。

便携版在当前 Windows 用户下独立保存设备身份、登录、配对和偏好。删除 EXE 不会清除这些数据，复制 EXE 到其他电脑也不会带走凭据。在共用电脑上使用后，请先退出账号、移除配对，并按需关闭开机自动启动。

桌面端可在「设置 → 关于与更新」或托盘菜单中检查更新。便携版会自动获取更新证明，等远程会话结束后在原位置替换 EXE 并重启。请将文件放在可写目录中，无需手动下载 `.update.json`。Android 可在「账号与设置 → 关于与检查更新」下载并校验 APK，再由系统安装。使用早期 Android 测试签名包的用户，请先查看 [v3.3.0 升级提示](docs/releases/v3.3.0.md)。卸载 Android 应用会清除本地设备身份、登录状态、配对和设置。

## 快速上手

首次作为被控端使用时，先在电脑上打开「设置 → 权限与诊断」。macOS 需要屏幕录制权限才能共享画面，远程控制还需要辅助功能权限。按系统提示允许本地网络访问。Windows 请确认防火墙允许应用在所在网络通信。

### 同一局域网内配对

1. 在被控电脑上选择「+ 配对 → 生成本机配对码」。**8 位配对码**有效期为 120 秒，最多尝试 5 次。按需选择是否允许该设备今后直接查看和控制本机。
2. 在另一台电脑的设备卡片上点「配对」，或在 Android 的「可控设备」中点「输入 8 位配对码」。输入被控电脑显示的数字。
3. 配对成功后，桌面端可选「查看」或「控制」，Android 可选「仅查看」或「远程控制」。按被控端的授权设置完成连接。

如果两台电脑位于不同私有网段，或使用 EasyTier、Tailscale、WireGuard 等虚拟组网，请在两端的「设置 → 常规与网络」开启「允许跨网段和虚拟组网连接」。从被控端配对码卡片复制可达地址，主控端在「+ 配对 → 按地址配对」中输入地址和配对码。只填 IP 时默认使用端口 `52183`。Android 首页的「+ 配对」也支持按局域网地址配对。

### 使用同一账号跨网访问

1. 在被控电脑的「设置 → 账号与远程访问」中用邮箱注册或登录，确认已开启「允许同账号设备控制本机」。
2. 选择本机访问验证方式。**免密码直连**允许同账号设备直接访问。**固定安全密码**要求输入单独设置的访问密码。**一次性动态码**为 6 位数字，每 5 分钟或验证成功后刷新。
3. 在主控电脑或 Android 上登录同一账号，从设备列表选择目标电脑。已绑定的同账号设备无需再次输入局域网配对码。Android 可在「账号与设置 → 账号与远程设备」管理设备和互联网连接策略。

同一台电脑通过局域网和账号同时出现时，客户端按设备公钥合并为一条记录。手机会出现在账号设备管理中，不会出现在可控制的电脑列表中。

## 连接方式与排查

发起连接时优先尝试可用的局域网路径。若本地连接未能建立，且对方已通过账号在线并允许接收，则可转用互联网。**仅用加密中继**只影响互联网选路，仍会优先尝试可用的局域网连接。

| 连接路径 | 适用场景 |
| --- | --- |
| 局域网直连 | 同网段自动发现，或通过已保存的私有网络地址连接 |
| 互联网固定端口直连 | 在电脑上配置固定 UDP 端口和路由器端口转发，供对端尝试直连 |
| 互联网 P2P 直连 | 默认尝试自动协商直连，通常无需手动配置端口 |
| 加密中继 | 直连协商未成功时回退，或在互联网连接策略中指定 |

需要固定端口时，在桌面端「设置 → 账号与远程访问 → 本机固定公网直连端口」中检测本地 UDP 端口，按页面指引填写公网地址或 DDNS，并将路由器的公网 UDP 端口转发到本机对应端口。选择仅中继时不启用固定端口。实际路径可在桌面查看器或 Android 连接监控中查看。

### 常见问题

| 现象 | 建议操作 |
| --- | --- |
| 找不到电脑 | 检查被控端「常规与网络 → 允许局域网发现本机」。在「权限与诊断 → 局域网连接检测」输入对方地址，确认网络可达。Android 的发现开关位于「账号与设置 → 局域网与配对」。 |
| 账号设备无法连接 | 确认双方登录同一账号、被控端在线且允许接收。若直连反复失败，可临时改用仅中继，比较连接结果。 |
| 已连接但没有画面 | 检查被控端录屏权限和网络的 UDP 通信。弱网下可先选 720p、30 fps 和较低码率上限。Android 遇到解码兼容问题时可切换到 H.264。 |
| 会话途中断开 | 已建立的公网直连意外中断后，桌面端会等待信令和设备恢复在线，再尝试一次中继连接。Android 会重新检查设备地址与信任状态，最多自动重连 3 次，公网直连中断后优先改走中继。重连仍须通过访问验证，可随时取消。若未恢复，请在网络恢复后手动重试。 |

## 远控操作

### 画面、声音与输入

- 画质上限可选 720p、1080p、1440p、4K，帧率上限可选 30、60、120 fps。码率上限支持自动、4、8、15、30 Mbps。实际画质取决于双方硬件、编码能力和网络。
- 支持 H.264 和 H.265，兼容的桌面设备间还可用 H.265 4:4:4。桌面端按设备记忆画质、显示模式、窗口位置和显示器选择。查看器可显示延迟、抖动、丢包率与码率趋势。
- 可切换远端显示器、接收系统声音、同步文字剪贴板。电脑之间还可同步截图、拖放文件或文件夹、排队发送与断点续传。
- Android 的「账号与设置 → 远控默认偏好」可设置虚拟触控板或触屏直点、默认画质、帧率、编码、码率、声音和剪贴板。远控时可从悬浮工具栏打开虚拟鼠标、键盘、触控板或控制中心。折叠屏展开时使用双栏设置，半折悬停时可在下半屏操作触控板和键盘。
- 在同一设置页可分别调节触控板（默认 0.75×）和虚拟鼠标（默认 1.00×）的灵敏度。范围为 0.25× 至 1.50×，每档 0.05×，可单独恢复默认。全屏和底部触控板共用设置，仅影响移动与拖拽。
- 电脑支持光标分离时，Android 在本机绘制光标，随手势移动并同步电脑上的光标形状和显隐。只读会话、旧版电脑或形状同步失败时使用视频中的光标。

### 桌面控制中心

「设置」按常规与网络、账号与远程访问、显示与控制、权限与诊断、关于与更新分为五类。控制中心支持卡片和列表视图，可从系统托盘或 macOS 菜单栏重新打开。共享期间，被控端可从顶部隐私栏停止共享。

- 在「常规与网络」中配置开机启动、自动连接和剪贴板偏好。
- 在「显示与控制」中设置虚拟显示器。Apple Silicon Mac 支持合盖时使用虚拟屏。无显示器的 Windows 电脑需要先安装 WWMM Virtual Display 驱动。
- Windows 被控端安装并启用 WWMM Remote Host 服务后，可在具备相应授权时接回原用户的控制台会话。若电脑已锁定，仍需在 Windows 锁屏界面解锁。

### 桌面快捷键

| 操作 | 快捷键 |
| --- | --- |
| 打开设置 | macOS `⌘,` |
| 进入或退出全屏 | macOS `⌘⇧F`，Windows `Ctrl+Shift+F` |
| 切换远端显示器 | `Ctrl+PageUp` / `Ctrl+PageDown` |
| Windows 控制 Mac 时释放键盘接管 | `Ctrl+Alt+Shift+F12` |

Windows 控制 Mac 时默认将 `Alt` 映射为 `⌘`、`Win` 映射为 `⌥`。查看器顶栏的「大写」按钮可查看和切换远端 Caps Lock 状态。

## 技术架构

| 模块 | 实现 |
| --- | --- |
| 桌面应用 | C++20、Qt 6 Widgets，核心会话与界面位于 [src/](src/) |
| macOS | [ScreenCaptureKit、VideoToolbox、Metal、CGVirtualDisplay](platform/macos/) |
| Windows | [DXGI / Windows Graphics Capture、Media Foundation、D3D11、IddCx](platform/windows/) |
| Android | [Kotlin、Jetpack Compose、MediaCodec、NDK / JNI](android/app/src/main/) |
| 互联网连接 | [Go 客户端辅助进程与线协议](network/README.md)，负责信令、P2P 协商和中继转发 |

局域网发现使用 DNS-SD。首次配对使用 TLS 1.3 SPAKE2+ 和 Ed25519 设备身份。会话控制与数据通道使用 TLS 1.3，音视频使用 SRTP，声音使用 Opus。macOS 使用钥匙串，Windows 使用 DPAPI 保护本地设备凭据。

### 历史性能基线

以下数据来自 Apple M3 Pro 的局域网滚动文档测试，采用 1080p、60 fps、H.264 硬编硬解和 Metal 呈现，连续运行 10 分钟，共 36,000 帧。

| 指标 | 测试结果 |
| --- | --- |
| 端到端视频呈现延迟 | 中位数 23.16 ms，P95 为 40.30 ms，解码输出 P95 为 16.3–17.1 ms |
| 文字清晰度 | 亮度 PSNR 为 46.5–49.9 dB，高对比文字边缘 MAE 为 1.17–1.61 / 255 |
| 常驻物理内存 | 共享端约 41 MiB，查看端约 148 MiB |

更多设计细节与验收标准见 [技术选型与验收标准](docs/technical-selection.md) 及基准测试源码 [desktop-video-bench.mm](research/desktop-video-bench.mm)。

---

## 从源码构建

### 构建范围

本仓库包含三端客户端、网络辅助进程和更新器。账号与中继服务端已拆分至独立私有仓库。仅使用局域网时无需配置账号服务。构建需要账号功能的客户端时，通过 `WWMM_CLOUD_ENDPOINT` 指定服务端点。使用专用根证书时可设置 `WWMM_CLOUD_CA_FILE` 或 `WWMM_CLOUD_CA_B64`。桌面与 Android 共用这些构建选项，版本号统一读取根目录的 [CMakeLists.txt](CMakeLists.txt)。

### 桌面构建环境
- CMake ≥ 3.24、Ninja、C/C++20 工具链
- Go 1.27 或更高版本，用于构建随应用安装的公网辅助进程。离线构建前在 `network` 目录执行 `go mod download`。
- Qt ≥ 6.8 桌面 SDK，需包含 `Core`、`Gui`、`Widgets`、`Network`、`Concurrent`，测试还需要 `Test`。发布包使用 Qt 6.12.1。
- 首次配置通过 FetchContent 拉取并校验固定版本的 BoringSSL、WebRTC 传输子集、Abseil、libSRTP 和 Opus。离线构建可通过 `-DFETCHCONTENT_SOURCE_DIR_*` 指定本地源码目录并配合 `-DFETCHCONTENT_FULLY_DISCONNECTED=ON`。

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

### Android

准备 JDK 17 或 21、Go 1.27+、Android SDK Platform 35、Build Tools 35.0.0、NDK `27.3.13750724` 和 Android SDK 中的 CMake `3.31.6`。设置 `JAVA_HOME` 和 `ANDROID_HOME` 后，从仓库根目录执行以下命令。

```sh
cd android
sh gradlew :app:assembleDebug :app:testDebugUnitTest
```

Windows 使用 `gradlew.bat`。调试包输出到 `android/app/build/outputs/apk/debug/`。Gradle 会构建 Go 网络辅助进程和 JNI 原生模块。

### 本地测试与发布

开发分支和 PR 的测试在本地执行。按上面的平台步骤配置 CMake，并准备好支持 Go 竞态检测的 C 编译器、JDK 17 或更高版本和 Android SDK。在仓库根目录运行以下命令。

```sh
python3 scripts/test_local.py
```

脚本依次执行桌面构建与完整 CTest、Go 网络模块校验和竞态测试、更新器测试、Android Debug 构建与单元测试。Windows 可使用 `python scripts/test_local.py`。自定义构建目录可用 `--build-dir` 指定。

只有发布相关改动推送到 `main` 时才自动运行一次 `Release packages`。发版时一起提交 `CMakeLists.txt` 的版本号和对应的 `docs/releases/v版本号.md`。缺少发布说明或该版本已发布时会跳过打包。单独推送标签不会启动构建。签名与校验流程见[发布签名配置](docs/release-signing.md)。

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

- [v3.4.6](docs/releases/v3.4.6.md) 修复 Windows 控 Windows 解锁屏幕后的卡顿与会话服务身份校验断连问题，并同步合入 iOS 端三轮代码审查与后端协议对齐修复。
- [v3.4.5](docs/releases/v3.4.5.md) 虚拟显示器新增 16:9（3840×2160）与 16:10（3840×2400）4K 分辨率，放开 4K 16:10 原画串流与 macOS 1920×1200 HiDPI，并同步 iOS 设备标识与账号永久注销支持。
- [v3.4.4](docs/releases/v3.4.4.md) 修复 Windows 控制 macOS 时精密触摸板双指滚动方向反转的问题。
- [v3.4.3](docs/releases/v3.4.3.md) 新增桌面与 Android「按照自然滚动方向」开关，并支持在目标设备已被连接时提示确认强制接管。
- [v3.4.2](docs/releases/v3.4.2.md) 新增 Windows 单文件便携版，支持免安装运行、独立保存配对和原地更新。原安装版继续提供。
- [v3.4.1](docs/releases/v3.4.1.md) Android 支持本地绘制光标，触控板和虚拟鼠标可分别设置灵敏度，改进三端断线重连。
- [v3.4.0](docs/releases/v3.4.0.md) 统一三端常用操作，新增桌面设置中心和 Android 分组设置，支持折叠屏双栏布局。
- [v3.3.2](docs/releases/v3.3.2.md) 改善固定端口直连的视频分片重组、丢包补发和首帧恢复。
- [v3.3.1](docs/releases/v3.3.1.md) 修复 Android 直连协商、策略同步和桌面多网卡回包。
- [v3.3.0](docs/releases/v3.3.0.md) 加入固定公网 UDP 端口、码率上限和 Android H.265 解码。
- [v3.2.0](docs/releases/v3.2.0.md) 增加 Android 悬浮工具栏、模拟键鼠、多指触控板和在线更新。
- [v3.1.0](docs/releases/v3.1.0.md) 发布 Android 主控端。[v3.1.1](docs/releases/v3.1.1.md) 增加 720p 档位和仅主控设备标识。
- [v3.0.0](docs/releases/v3.0.0.md) 引入同账号跨网访问和局域网设备合并。

更多历史版本见[完整发布记录](docs/releases/)。

---

## 许可协议

本项目采用 [MIT + NO CLAUDE License (MITNC-1.0)](LICENSE)，SPDX 标识为 `LicenseRef-MITNC-1.0`。
