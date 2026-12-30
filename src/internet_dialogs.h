#pragma once
#include "desktop_controls.h"
#include <QByteArray>
#include <QString>
#include <optional>

class QWidget;
namespace wwmm {
class InternetAccess;
class DesktopSession;
enum class NetworkTone { Online, Route, Pending, Failed };
QString networkBadgeStyle(bool dark, NetworkTone tone, bool button = false);
// 旧入口保留轻量转发，Stage 3.3 期间避免旧引用编译中断。
void openInternetSettings(QWidget *owner, InternetAccess &access);
void openInternetPairing(QWidget *owner, InternetAccess &access);
void showInternetWaiting(QWidget *owner, DesktopSession &session);

// 新版账号体系弹窗与菜单入口，全程不展示服务器地址、IP 或服务器端口。
void openAccountAuthDialog(QWidget *parent, InternetAccess &access, int initialTab = 0);
void openAccountAccessModeDialog(QWidget *parent, InternetAccess &access);
void openAccountDirectPortDialog(QWidget *parent, InternetAccess &access);
std::optional<DesktopControls::AccessPasswordResult> promptAccountAccessPassword(
    const QByteArray &peerKey, const QString &peerName, const QString &mode,
    bool retryAfterError, QWidget *parent);
void openAccountDevicesDialog(QWidget *parent, InternetAccess &access);
void openAccountDeleteDialog(QWidget *parent, InternetAccess &access);
void openAccountMenu(QWidget *anchor, InternetAccess &access);
} // namespace wwmm
