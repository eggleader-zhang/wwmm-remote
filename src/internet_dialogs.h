#pragma once
#include <QString>

class QWidget;
namespace wwmm {
class InternetAccess;
class DesktopSession;
enum class NetworkTone { Online, Route, Pending, Failed };
QString networkBadgeStyle(bool dark, NetworkTone tone, bool button = false);
void openInternetSettings(QWidget *owner, InternetAccess &access);
void openInternetPairing(QWidget *owner, InternetAccess &access);
void showInternetWaiting(QWidget *owner, DesktopSession &session);
} // namespace wwmm
