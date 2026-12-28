# 配置平台发布签名

WWMM Remote 的托盘更新会离线验证 GitHub Actions 为本仓库 main 分支发布工作流签发的 Sigstore 证明。首次双击安装包时，系统另外检查平台发布者身份。每次发布的说明都列出该版本的实际签名状态。

## macOS

1. 加入 Apple Developer Program，在 Apple Developer 账户「Certificates, Identifiers & Profiles」为发布团队申请 **Developer ID Application** 证书。在拥有对应私钥的 Mac 上，从「钥匙串访问」导出带密码的 P12。
2. 在 App Store Connect「用户和访问 → 集成」建立用于公证的团队 API 密钥，记录 Key ID、Issuer ID 并安全保存下载的 P8。
3. 在仓库 **Settings → Secrets and variables → Actions → New repository secret** 配置下表。P12 和 P8 的值取原文件的 Base64 编码。macOS 可用 `base64 -i 文件 | pbcopy` 直接复制到剪贴板后粘贴到 GitHub 的密钥输入框。密钥只保存在发布者控制的密钥库和 GitHub Secrets 中。

| Secret | 内容 |
| --- | --- |
| `MACOS_CERTIFICATE_P12` | Base64 编码的证书和私钥 |
| `MACOS_CERTIFICATE_PASSWORD` | 导出 P12 时使用的密码 |
| `APPLE_NOTARY_KEY_P8` | Base64 编码的 P8 原文件 |
| `APPLE_NOTARY_KEY_ID` | Key ID |
| `APPLE_NOTARY_ISSUER_ID` | 团队 Issuer ID |

下一次发布时，CI 对嵌套二进制、通用应用和 DMG 签名，提交公证并装订票据。可以使用 `xcrun stapler validate WWMM-Remote.dmg` 核对下载包。[Apple Developer ID](https://developer.apple.com/developer-id/) · [Apple 公证流程](https://developer.apple.com/documentation/security/notarizing-macos-software-before-distribution)

## Windows

1. 向受信任的代码签名提供商申请 Authenticode 发布身份。先确认提供商的密钥交付方式。许多公开受信任的证书要求硬件或云端保管私钥。
2. 对于提供商允许用于 CI 的可导出证书，添加 `WINDOWS_CERTIFICATE_PFX`（包含私钥的 PFX 的 Base64 编码）和 `WINDOWS_CERTIFICATE_PASSWORD`。流水线会签署 x64 应用、辅助进程、内部安装器、安装版和便携版 EXE，并添加可信时间戳。
3. 如果选择 Microsoft Artifact Signing 或硬件托管的证书，私钥留在该服务中。需要把仓库的 Windows 签名步骤接到提供商的官方签名工具。Microsoft 云签名通常通过 Entra 工作负载身份联合授权给特定仓库工作流，再配置签名账户、证书配置文件和服务地址。

正式签名后可用 PowerShell 的 `Get-AuthenticodeSignature .\WWMM-Remote-Setup.exe` 核对发布者和 Valid 状态。SmartScreen 会单独评估新发布者与文件的信誉。[Microsoft 代码签名](https://learn.microsoft.com/windows/apps/package-and-deploy/code-signing-options) · [SmartScreen 信誉](https://learn.microsoft.com/windows/apps/package-and-deploy/smartscreen-reputation)

### Windows 便携版

Windows x64 的同一次构建同时提供安装版和便携版。组装便携版需要 Go 1.27、Windows SDK 的 `rc.exe` 和 LLVM 的 `llvm-cvtres.exe`。构建脚本将客户端、网络和更新组件、Qt 插件、运行库与许可文件封装为一个 EXE，排除安装标识、服务与驱动。完成可选的 Authenticode 签名后，脚本在不依赖开发环境 PATH 的情况下运行 `--installation-info`，校对架构、版本和便携版标志。

同一份 `release.json` 以 `SHA256` 绑定内部安装程序，以 `PortableSHA256` 绑定完整便携 EXE。GitHub Actions 为清单生成一份 Sigstore 证明。安装版继续在 EXE 中包含清单和证明，便携版将两者的原始字节以 Base64 保存到 `WWMM-Remote-Portable.update.json`，以免写入证明改变 EXE 摘要。发布前使用更新器离线验证实际便携包与证明，两者都列入 `SHA256SUMS.txt`。

用户只需下载 `WWMM-Remote-Portable.exe`。应用内更新会自动下载配套证明，核对签发工作流、平台、构建号及完整 EXE 摘要。更新器等待启动器退出，验证原文件未被换掉后，在同一目录备份并替换该文件。启动检查或重启失败时回滚，保留原文件名和旁边的其他文件。

## Android

从 v3.3.0 重新发布的 APK 开始，`com.wwmm.remote` 使用固定发布证书。公开证书的 SHA-256 指纹保存在 [android/release-cert.sha256](../android/release-cert.sha256)。CI 会检查 APK 的实际签名人、应用 ID、版本和架构，缺少签名参数或指纹不匹配时停止发布。

早期测试签名与固定证书不同。已安装测试签名包的用户需要先妥善保存重要数据，再卸载旧包并安装固定签名包。卸载会清除本地身份、配对和偏好。同版本替换不会触发旧客户端的更新提示。

### 备份与恢复

将原始加密密钥库和口令分开备份。不要把私钥、口令或密钥库的 Base64 文本提交到仓库。迁移 CI 时请恢复同一把密钥，保持公开指纹不变。

| GitHub Actions 仓库 Secret | 内容 |
| --- | --- |
| `ANDROID_KEYSTORE_B64` | 加密 PKCS12 密钥库的单行 Base64 |
| `ANDROID_KEYSTORE_PASSWORD` | 密钥库口令 |
| `ANDROID_KEY_ALIAS` | 密钥别名 |
| `ANDROID_KEY_PASSWORD` | 私钥口令 |

本地发布构建可以用 `ANDROID_KEYSTORE_FILE` 指向密钥库，替代 `ANDROID_KEYSTORE_B64`，其他三个变量不变。Debug 与普通单测无需密钥。构建后可在仓库根目录运行以下命令独立验证签名。

```sh
python3 scripts/verify_android_release.py android/app/build/outputs/apk/release/app-release.apk "$ANDROID_HOME/build-tools/35.0.0"
```

### 后续发布

保持应用 ID 和签名身份不变，递增根目录 CMake 版本号并确认 Android 的 `versionCode` 随之增加。将版本号和发布说明一起推送到 `main`，触发一次三端发布。开发分支和 PR 在本地运行 `python3 scripts/test_local.py`。

GitHub Actions 只响应 `main` 上与发布相关的推送。发布流程会校验 APK 的签名、版本和架构，再与桌面安装包一起上传并核对 `SHA256SUMS.txt`。

[Android 应用更新规则](https://developer.android.com/google/play/app-updates) · [验证 APK 签名](https://developer.android.com/tools/apksigner)
