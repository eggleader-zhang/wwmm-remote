#include "rdp_sign_in.h"
#include <windows.h>
#include <oleauto.h>
#include <wrl/client.h>
#include <QAxObject>
#include <QAxWidget>
#include <QLabel>
#include <QPushButton>
#include <QScreen>
#include <QUuid>
#include <QVBoxLayout>
#include <memory>

namespace wwmm {
namespace {
// These properties belong to IUnknown interfaces. Use Microsoft's installed
// type library for the vtable layout, including when building with MinGW.
bool enableCredentialPrompt(QAxWidget &control, ITypeLib *library, const GUID &iid, wchar_t *property)
{
    Microsoft::WRL::ComPtr<IUnknown> settings;
    Microsoft::WRL::ComPtr<ITypeInfo> type;
    MEMBERID member;
    if (FAILED(control.queryInterface(iid, reinterpret_cast<void **>(settings.GetAddressOf()))) ||
        FAILED(library->GetTypeInfoOfGuid(iid, &type)) || FAILED(type->GetIDsOfNames(&property, 1, &member)))
        return false;
    VARIANT value{};
    value.vt = VT_BOOL;
    value.boolVal = VARIANT_TRUE;
    DISPID named = DISPID_PROPERTYPUT;
    DISPPARAMS args{&value, &named, 1, 1};
    return SUCCEEDED(type->Invoke(settings.Get(), member, DISPATCH_PROPERTYPUT, &args, nullptr, nullptr, nullptr));
}

HRESULT connectRemoteDesktop(QAxWidget &control)
{
    Microsoft::WRL::ComPtr<IDispatch> dispatch;
    HRESULT result = control.queryInterface(IID_IDispatch, reinterpret_cast<void **>(dispatch.GetAddressOf()));
    if (FAILED(result))
        return result;
    wchar_t name[] = L"Connect";
    LPOLESTR method = name;
    DISPID id;
    result = dispatch->GetIDsOfNames(IID_NULL, &method, 1, LOCALE_USER_DEFAULT, &id);
    if (FAILED(result))
        return result;
    DISPPARAMS args{};
    return dispatch->Invoke(id, IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_METHOD, &args, nullptr, nullptr, nullptr);
}
}

bool configureWindowsSignIn(QAxWidget &control, const QHostAddress &peer, quint16 port)
{
    if (peer.isNull() || !port || !control.setControl(QStringLiteral("{A0C63C30-F08D-4AB4-907C-34905D770C7D}")))
        return false;
    Microsoft::WRL::ComPtr<IDispatch> rdp;
    Microsoft::WRL::ComPtr<ITypeInfo> type;
    Microsoft::WRL::ComPtr<ITypeLib> library;
    UINT index = 0;
    if (FAILED(control.queryInterface(IID_IDispatch, reinterpret_cast<void **>(rdp.GetAddressOf()))) ||
        FAILED(rdp->GetTypeInfo(0, LOCALE_USER_DEFAULT, &type)) || FAILED(type->GetContainingTypeLib(&library, &index)))
        return false;
    constexpr GUID nonScriptable3{0xb3378d90, 0x0728, 0x45c7, {0x8e,0xd7,0xb6,0x15,0x9f,0xb9,0x22,0x19}};
    constexpr GUID nonScriptable5{0x4f6996d5, 0xd7b1, 0x412c, {0xb0,0xff,0x06,0x37,0x18,0x56,0x69,0x07}};
    wchar_t prompt[] = L"PromptForCredentials", allow[] = L"AllowPromptingForCredentials";
    if (!enableCredentialPrompt(control, library.Get(), nonScriptable5, allow) ||
        !enableCredentialPrompt(control, library.Get(), nonScriptable3, prompt))
        return false;

    bool ipv4 = false;
    const auto address = peer.toIPv4Address(&ipv4);
    auto advanced = std::unique_ptr<QAxObject>(control.querySubObject("AdvancedSettings9"));
    if (!advanced || !control.setProperty("Server", ipv4 ? QHostAddress(address).toString() : peer.toString()) ||
        !advanced->setProperty("RDPPort", int(port)) || !advanced->setProperty("EnableCredSspSupport", true) ||
        !advanced->setProperty("AuthenticationLevel", 2) || !advanced->setProperty("AudioRedirectionMode", 1))
        return false;
    // The Windows client handles certificate warnings and credentials. Keep
    // resource sharing under WWMM's own controls.
    for (const char *redirect : {"RedirectDrives", "RedirectPrinters", "RedirectPorts", "RedirectClipboard",
                                 "RedirectDevices", "AudioCaptureRedirectionMode"})
        if (!advanced->setProperty(redirect, false))
            return false;
    advanced->setProperty("SmartSizing", true);
    advanced->setProperty("EnableAutoReconnect", false);
    if (auto *screen = control.screen()) {
        auto size = screen->size() * screen->devicePixelRatio();
        if (size.width() > 4096 || size.height() > 4096)
            size.scale(4096, 4096, Qt::KeepAspectRatio);
        control.setProperty("DesktopWidth", size.width());
        control.setProperty("DesktopHeight", size.height());
    }
    control.setProperty("ColorDepth", 32);
    return true;
}

WindowsSignInDialog::WindowsSignInDialog(const QString &name, const QHostAddress &peer, quint16 port, QWidget *parent)
    : QDialog(parent, Qt::Window), peer_(peer), port_(port)
{
    setWindowTitle(tr("%1 · Windows 登录").arg(name));
    auto *layout = new QVBoxLayout(this);
    message_ = new QLabel(tr("使用在 %1 上运行 WWMM 的 Windows 账户登录。连接地址为 %2，端口 %3。")
                          .arg(name, peer.toString()).arg(port), this);
    message_->setTextFormat(Qt::PlainText);
    message_->setWordWrap(true);
    layout->addWidget(message_);
    start_ = new QPushButton(tr("使用 Windows 登录"), this);
    layout->addWidget(start_);
    connect(start_, &QPushButton::clicked, this, &WindowsSignInDialog::begin);
    resize(520, 140);
}

void WindowsSignInDialog::begin()
{
    if (control_)
        return;
    start_->hide();
    auto *rdp = new QAxWidget(this);
    control_ = rdp;
    if (!configureWindowsSignIn(*rdp, peer_, port_)) {
        control_ = nullptr;
        rdp->deleteLater();
        message_->setText(tr("无法初始化 Windows 远程桌面登录组件。请确认本机已安装微软远程桌面客户端。"));
        start_->show();
        return;
    }
    connect(rdp, SIGNAL(OnLoginComplete()), this, SLOT(loggedIn()));
    connect(rdp, SIGNAL(OnDisconnected(int)), this, SLOT(disconnected(int)));
    static_cast<QVBoxLayout *>(layout())->addWidget(rdp, 1);
    resize(980, 640);
    rdp->show();
    message_->setText(tr("请在 Windows 提示中确认主机身份并登录。"));
    const auto result = connectRemoteDesktop(*rdp);
    if (FAILED(result) && control_ == rdp) {
        rdp->hide();
        rdp->deleteLater();
        control_ = nullptr;
        message_->setText(tr("Windows 未能启动远程桌面连接（0x%1）。请确认被控端已启用远程桌面。")
                          .arg(quint32(result), 8, 16, QLatin1Char('0')));
        start_->show();
    }
}

void WindowsSignInDialog::loggedIn()
{
    loggedIn_ = true;
    message_->setText(tr("Windows 已登录。若被控端要求确认，请在下方桌面允许本次 WWMM 控制。"));
    showDesktopIfReady();
}

void WindowsSignInDialog::desktopPresented()
{
    if (presented_)
        return;
    presented_ = true;
    showDesktopIfReady();
}

void WindowsSignInDialog::showDesktopIfReady()
{
    // The host can also be unlocked locally while a Windows credential prompt is open.
    if (presented_ && isVisible() && (loggedIn_ || !control_)) {
        hide(); // Keep our authenticated RDP transport alive until the WWMM session ends.
        emit desktopReady();
    }
}

void WindowsSignInDialog::disconnected(int reason)
{
    if (!control_ || sender() != control_)
        return;
    const auto detail = control_->dynamicCall("GetErrorDescription(uint,uint)", uint(reason),
                                              control_->property("ExtendedDisconnectReason").toUInt()).toString();
    const auto text = tr("Windows 登录连接已断开（%1）。%2").arg(reason).arg(detail);
    control_->hide();
    control_->deleteLater();
    control_ = nullptr;
    if (presented_ && loggedIn_) {
        emit signInConnectionLost(text);
        return;
    }
    loggedIn_ = false;
    if (presented_) {
        showDesktopIfReady();
        return;
    }
    message_->setText(text);
    start_->show();
}

WindowsSignInDialog::~WindowsSignInDialog()
{
    if (control_) {
        control_->disconnect(this);
        if (control_->property("Connected").toInt())
            control_->dynamicCall("Disconnect()");
    }
}
}
