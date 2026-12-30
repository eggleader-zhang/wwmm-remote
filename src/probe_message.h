#pragma once

#include <QByteArray>
#include <QString>
#include <optional>

namespace wwmm {

// 平台号与网络协议、账号设备目录保持一致：1=macOS、2=Windows、3=Android、4=iOS。
enum class DesktopOS : quint8 { macOS = 1, windows = 2, android = 3, ios = 4 };
// 仅作为主控端的移动设备系统集合，不参与被控端列表展示与访问密码模式配置。
inline constexpr bool isMobileControllerOS(DesktopOS os)
{
    return os == DesktopOS::android || os == DesktopOS::ios;
}
inline constexpr int probeNonceSize = 16;
inline constexpr int probeMessageSize = 8 + probeNonceSize;

DesktopOS localOS();
QString osName(DesktopOS os);
QByteArray probeRequest(const QByteArray &nonce);
QByteArray probeReply(const QByteArray &request, DesktopOS os);
std::optional<DesktopOS> readProbeReply(const QByteArray &reply, const QByteArray &nonce);

} // namespace wwmm
