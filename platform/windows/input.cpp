#include "native_input.h"
#include "console_session.h"
#include <QAbstractNativeEventFilter>
#include <QBuffer>
#include <QCoreApplication>
#include <QHashFunctions>
#include <QImage>
#include <QPoint>
#include <QScopeGuard>
#include <windows.h>
#include <shellscalingapi.h>
#include <uiautomationclient.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace wwmm {
namespace {
constexpr int maxNativeCursorDimension = 1024;

QImage readCursorBitmap(HDC dc, HBITMAP bitmap, int width, int height)
{
    QImage image(width, height, QImage::Format_ARGB32_Premultiplied);
    if (image.isNull())
        return {};
    BITMAPV5HEADER info{};
    info.bV5Size = DWORD(sizeof(info));
    info.bV5Width = width;
    info.bV5Height = -height;
    info.bV5Planes = 1;
    info.bV5BitCount = 32;
    info.bV5Compression = BI_RGB;
    info.bV5AlphaMask = 0xff000000u;
    info.bV5CSType = LCS_sRGB;
    if (GetDIBits(dc, bitmap, 0, UINT(height), image.bits(), reinterpret_cast<BITMAPINFO *>(&info),
                  DIB_RGB_COLORS) != height)
        return {};
    return image;
}

void applyCursorMask(QImage &image, const QImage &mask, bool monochrome)
{
    constexpr auto dark = qRgb(32, 32, 32), light = qRgb(245, 245, 245);
    const int inset = monochrome ? 1 : 0;
    const int width = mask.width(), height = monochrome ? mask.height() / 2 : mask.height();
    for (int y = 0; y < height; ++y) {
        auto *row = reinterpret_cast<QRgb *>(image.scanLine(y + inset)) + inset;
        const auto *andRow = reinterpret_cast<const QRgb *>(mask.constScanLine(y));
        const auto *xorRow = monochrome ? reinterpret_cast<const QRgb *>(mask.constScanLine(y + height)) : nullptr;
        for (int x = 0; x < width; ++x) {
            const bool andBit = qRed(andRow[x]) != 0;
            if (!monochrome)
                row[x] = andBit ? 0 : row[x] | 0xff000000u;
            else if (qRed(xorRow[x]))
                row[x] = andBit ? dark : qRgb(255, 255, 255);
            else
                row[x] = andBit ? 0 : qRgb(0, 0, 0);
        }
    }
    if (!monochrome)
        return;

    // 原生位图光标无法反色，给 AND/XOR 反色像素加一像素浅色描边。
    for (int y = 1; y <= height; ++y) {
        const auto *row = reinterpret_cast<const QRgb *>(image.constScanLine(y));
        for (int x = 1; x <= width; ++x) {
            if (row[x] != dark)
                continue;
            for (int dy = y - 1; dy <= y + 1; ++dy) {
                auto *neighbor = reinterpret_cast<QRgb *>(image.scanLine(dy));
                for (int dx = x - 1; dx <= x + 1; ++dx)
                    if (neighbor[dx] == 0)
                        neighbor[dx] = light;
            }
        }
    }
}

QImage cursorBitmap(HDC dc, const ICONINFO &icon, QPoint &hotSpot)
{
    BITMAP mask{};
    if (GetObjectW(icon.hbmMask, int(sizeof(mask)), &mask) != int(sizeof(mask)) ||
        mask.bmWidth <= 0 || mask.bmWidth > maxNativeCursorDimension || mask.bmHeight <= 0)
        return {};
    const bool monochrome = !icon.hbmColor;
    if (monochrome && mask.bmHeight % 2 != 0)
        return {};
    const int width = int(mask.bmWidth), height = int(monochrome ? mask.bmHeight / 2 : mask.bmHeight);
    if (height > maxNativeCursorDimension)
        return {};
    const int inset = monochrome ? 1 : 0;
    hotSpot = QPoint(int(qMin(icon.xHotspot, DWORD(width - 1))) + inset,
                     int(qMin(icon.yHotspot, DWORD(height - 1))) + inset);
    QImage image;
    if (!monochrome) {
        BITMAP color{};
        if (GetObjectW(icon.hbmColor, int(sizeof(color)), &color) != int(sizeof(color)) ||
            color.bmWidth != width || color.bmHeight != height)
            return {};
        image = readCursorBitmap(dc, icon.hbmColor, width, height);
        if (image.isNull())
            return {};
        if (color.bmBitsPixel == 32) {
            bool hasAlpha = false, straightAlpha = false;
            for (int y = 0; y < height; ++y) {
                const auto *row = reinterpret_cast<const QRgb *>(image.constScanLine(y));
                for (int x = 0; x < width; ++x) {
                    const auto pixel = row[x];
                    const int alpha = qAlpha(pixel);
                    if (alpha != 0) {
                        hasAlpha = true;
                        straightAlpha |= qRed(pixel) > alpha || qGreen(pixel) > alpha || qBlue(pixel) > alpha;
                    }
                }
            }
            if (hasAlpha) {
                if (straightAlpha)
                    image.reinterpretAsFormat(QImage::Format_ARGB32);
                return image;
            }
        }
    } else {
        image = QImage(width + 2 * inset, height + 2 * inset, QImage::Format_ARGB32_Premultiplied);
        if (image.isNull())
            return {};
        image.fill(Qt::transparent);
    }
    const auto maskImage = readCursorBitmap(dc, icon.hbmMask, width, int(mask.bmHeight));
    if (maskImage.isNull())
        return {};
    applyCursorMask(image, maskImage, monochrome);
    return image;
}

INPUT keyInput(WORD scan, DWORD flags)
{
    INPUT i{};
    i.type = INPUT_KEYBOARD;
    i.ki.wScan = scan;
    i.ki.dwFlags = flags;
    return i;
}

INPUT mouseInput(DWORD flags, DWORD data = 0)
{
    INPUT i{};
    i.type = INPUT_MOUSE;
    i.mi.dwFlags = flags;
    i.mi.mouseData = data;
    return i;
}

INPUT moveTo(ScreenPoint p, const RECT &rect)
{
    auto i = mouseInput(MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK);
    auto axis = [](quint16 u, int start, int length, int origin, int span) {
        const qint64 px = start + std::llround(u * (length - 1) / 65535.) - origin;
        return LONG(std::clamp<qint64>((px * 65536 + 32768) / qMax(1, span), 0, 65535));
    };
    i.mi.dx = axis(p.x, rect.left, rect.right - rect.left, GetSystemMetrics(SM_XVIRTUALSCREEN),
                   GetSystemMetrics(SM_CXVIRTUALSCREEN));
    i.mi.dy = axis(p.y, rect.top, rect.bottom - rect.top, GetSystemMetrics(SM_YVIRTUALSCREEN),
                   GetSystemMetrics(SM_CYVIRTUALSCREEN));
    return i;
}

class WinInput final : public InputSink {
    HMONITOR monitor_;
    std::function<bool()> active_;
    DWORD *lastError_;

    bool monitorInfo(MONITORINFO &info)
    {
        if (GetMonitorInfoW(monitor_, &info)) return true;
        if (!active_) return false;
        monitor_ = MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
        SetLastError(ERROR_SUCCESS);
        if (GetMonitorInfoW(monitor_, &info)) return true;
        if (lastError_) *lastError_ = GetLastError();
        return false;
    }

    bool send(UINT n, INPUT *events) const
    {
        if (active_ && !active_()) return false;
        SetLastError(ERROR_SUCCESS);
        const UINT sent = SendInput(n, events, sizeof(INPUT));
        if (sent == n) return true;
        DWORD error = GetLastError();
        if (active_ && attachWinlogonDesktop() && active_()) {
            // 已送达的按键或文本不能重复注入。
            SetLastError(ERROR_SUCCESS);
            if (SendInput(n - sent, events + sent, sizeof(INPUT)) == n - sent) return true;
            error = GetLastError();
        }
        if (lastError_) *lastError_ = error;
        return false;
    }

  public:
    explicit WinInput(quint64 display, std::function<bool()> active = {}, DWORD *lastError = nullptr)
        : monitor_(display ? reinterpret_cast<HMONITOR>(quintptr(display))
                           : MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY)),
          active_(std::move(active)), lastError_(lastError)
    {
    }
    bool key(quint8 usage, bool down, bool) override
    {
        const int code = nativeKeyCode(DesktopOS::windows, usage);
        if (code < 0)
            return true;
        INPUT i =
            keyInput(WORD(code & 255), KEYEVENTF_SCANCODE | ((code & 0x100) ? KEYEVENTF_EXTENDEDKEY : 0) |
                                           (down ? 0 : KEYEVENTF_KEYUP));
        if (usage == 72) {
            i.ki.wVk = VK_PAUSE;
            i.ki.wScan = 0;
            i.ki.dwFlags = down ? 0 : KEYEVENTF_KEYUP;
        }
        return send(1, &i);
    }

    quint8 letterKey(quint8 letter) override
    {
        auto layout = GetKeyboardLayout(GetWindowThreadProcessId(GetForegroundWindow(), nullptr));
        auto scan = MapVirtualKeyExW(letter, MAPVK_VK_TO_VSC_EX, layout);
        return hidKey(DesktopOS::windows, int(scan & 255) | ((scan & 0xff00) == 0xe000 ? 0x100 : 0));
    }

    bool text(const QString &s) override
    {
        QList<INPUT> batch;
        batch.reserve(s.size() * 2);
        for (QChar c : s) {
            batch.append(keyInput(c.unicode(), KEYEVENTF_UNICODE));
            batch.append(keyInput(c.unicode(), KEYEVENTF_UNICODE | KEYEVENTF_KEYUP));
        }
        const UINT n = UINT(batch.size());
        return !n || send(n, batch.data());
    }

    bool pointer(ScreenPoint p, MouseButton b, InputKind kind) override
    {
        MONITORINFO info{sizeof(MONITORINFO)};
        const bool positioned = monitorInfo(info);
        if (!positioned && kind != InputKind::ButtonUp)
            return false;
        INPUT events[2] = {moveTo(p, info.rcMonitor), {}};
        if (kind == InputKind::Move)
            return send(1, events);
        const int index = int(b) - 1;
        if (index < 0 || index >= 5)
            return false;
        constexpr DWORD down[] = {MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_MIDDLEDOWN,
                                  MOUSEEVENTF_XDOWN, MOUSEEVENTF_XDOWN};
        constexpr DWORD up[] = {MOUSEEVENTF_LEFTUP, MOUSEEVENTF_RIGHTUP, MOUSEEVENTF_MIDDLEUP,
                                MOUSEEVENTF_XUP, MOUSEEVENTF_XUP};
        events[1] =
            mouseInput(kind == InputKind::ButtonDown ? down[index] : up[index], index == 3   ? XBUTTON1
                                                                                : index == 4 ? XBUTTON2
                                                                                             : 0);
        const UINT count = positioned ? 2 : 1;
        return send(count, positioned ? events : events + 1);
    }

    bool wheel(ScreenPoint p, qint16 x, qint16 y, bool pixels) override
    {
        MONITORINFO info{sizeof(MONITORINFO)};
        if (!monitorInfo(info))
            return false;
        INPUT events[3] = {moveTo(p, info.rcMonitor), {}, {}};
        UINT n = 1;
        const int factor = pixels ? 3 : 1;
        if (y)
            events[n++] = mouseInput(MOUSEEVENTF_WHEEL, DWORD(y * factor));
        // Qt horizontal deltas are positive to the left; Windows wheel messages are positive to the right.
        if (x)
            events[n++] = mouseInput(MOUSEEVENTF_HWHEEL, DWORD(-x * factor));
        return send(n, events);
    }
};

struct Automation {
    HRESULT apartment = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    Microsoft::WRL::ComPtr<IUIAutomation> ui;

    Automation()
    {
        if (SUCCEEDED(apartment))
            CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&ui));
    }

    ~Automation()
    {
        ui.Reset();
        if (SUCCEEDED(apartment))
            CoUninitialize();
    }
};

QString windowClass(HWND hwnd)
{
    wchar_t name[256]{};
    return QString::fromWCharArray(name, GetClassNameW(hwnd, name, 256)).toLower();
}
} // namespace

bool systemCapsLockOn()
{
    return (GetKeyState(VK_CAPITAL) & 0x0001) != 0;
}

quint64 clipboardRevision()
{
    return GetClipboardSequenceNumber();
}

void watchDesktopPower(QObject *context, std::function<void(bool)> callback)
{
    class PowerFilter final : public QObject, public QAbstractNativeEventFilter {
        std::function<void(bool)> callback_;

      public:
        PowerFilter(QObject *context, std::function<void(bool)> fn)
            : QObject(context), callback_(std::move(fn))
        {
            QCoreApplication::instance()->installNativeEventFilter(this);
        }

        bool nativeEventFilter(const QByteArray &, void *message, qintptr *) override
        {
            const auto *msg = static_cast<MSG *>(message);
            if (msg->message == WM_POWERBROADCAST) {
                if (msg->wParam == PBT_APMSUSPEND)
                    callback_(false);
                else if (msg->wParam == PBT_APMRESUMEAUTOMATIC)
                    callback_(true);
            }
            return false;
        }
    };

    new PowerFilter(context, std::move(callback));
}

DesktopPermissions checkDesktopPermissions()
{
    return {true, true};
}

bool openSystemPermissionSettings(PermissionKind)
{
    return false;
}

bool allowRemoteInput(QString &)
{
    return true;
}

std::unique_ptr<InputSink> createInputSink(quint64 display)
{
    return std::make_unique<WinInput>(display);
}

std::unique_ptr<InputSink> createConsoleLockInput(quint64 display, std::function<bool()> active, DWORD *lastError)
{
    return std::make_unique<WinInput>(display, std::move(active), lastError);
}

std::optional<CursorShape> captureSystemCursor(quint64 &lastToken)
{
    CURSORINFO info{};
    info.cbSize = DWORD(sizeof(info));
    if (!GetCursorInfo(&info))
        return std::nullopt;
    if (!(info.flags & CURSOR_SHOWING)) {
        if (lastToken == 1)
            return std::nullopt;
        lastToken = 1;
        CursorShape hidden;
        hidden.visible = false;
        return hidden;
    }
    if (!info.hCursor)
        return std::nullopt;
    // 光标句柄不变但移到另一块屏幕时，也要重新读取其缩放比例。
    const auto monitor = MonitorFromPoint(info.ptScreenPos, MONITOR_DEFAULTTOPRIMARY);
    const auto identity = qHashMulti(size_t(0), reinterpret_cast<quintptr>(info.hCursor),
                                    reinterpret_cast<quintptr>(monitor));
    const auto token = (quint64(1) << 63) | quint64(identity);
    if (lastToken == token)
        return std::nullopt;

    ICONINFO icon{};
    const bool iconRead = GetIconInfo(info.hCursor, &icon) != FALSE;
    const auto releaseBitmaps = qScopeGuard([&] {
        if (icon.hbmMask)
            DeleteObject(icon.hbmMask);
        if (icon.hbmColor)
            DeleteObject(icon.hbmColor);
    });
    if (!iconRead)
        return std::nullopt;
    const auto dc = GetDC(nullptr);
    if (!dc)
        return std::nullopt;
    const auto releaseDc = qScopeGuard([dc] { ReleaseDC(nullptr, dc); });
    QPoint hotSpot;
    const auto image = cursorBitmap(dc, icon, hotSpot);
    if (image.isNull())
        return std::nullopt;

    UINT dpiX = 0, dpiY = 0;
    if (!monitor || FAILED(GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &dpiX, &dpiY)) || !dpiX) {
        const int dpi = GetDeviceCaps(dc, LOGPIXELSX);
        dpiX = dpi > 0 ? UINT(dpi) : 96u;
    }
    const double scaleMilli = qBound(double(cursorShapeMinScale), dpiX * (1000.0 / 96.0), double(cursorShapeMaxScale));
    const int longest = qMax(image.width(), image.height());
    double ratio = qMin(1.0, double(cursorShapeMaxDimension) / longest);
    auto pixels = [&] {
        return QSize(qMax(1, qRound(image.width() * ratio)), qMax(1, qRound(image.height() * ratio)));
    };
    CursorShape shape;
    auto encode = [&] {
        shape.png.clear();
        const auto bitmap = ratio < 1.0 ? image.scaled(pixels(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation) : image;
        QBuffer buffer(&shape.png);
        return buffer.open(QIODevice::WriteOnly) && bitmap.save(&buffer, "PNG");
    };
    if (!encode())
        return std::nullopt;
    if (shape.png.size() > cursorShapeMaxPngBytes) {
        // 给高细节的位图留出空间，同时按比例保留逻辑大小和热点。
        ratio = qMin(ratio, 88.0 / longest);
        if (!encode())
            return std::nullopt;
    }
    const auto bitmapSize = pixels();
    shape.width = quint16(bitmapSize.width());
    shape.height = quint16(bitmapSize.height());
    shape.hotX = quint16(qBound(0, qRound(hotSpot.x() * ratio), shape.width - 1));
    shape.hotY = quint16(qBound(0, qRound(hotSpot.y() * ratio), shape.height - 1));
    shape.scaleMilli = quint16(qBound(int(cursorShapeMinScale), qRound(scaleMilli * ratio), int(cursorShapeMaxScale)));
    if (!shape.isValid())
        return std::nullopt;
    shape.hash = computeCursorShapeHash(shape);
    lastToken = token;
    return shape;
}

InputFocus focusedInputKind()
{
    HWND front = GetForegroundWindow();
    if (!front)
        return InputFocus::Raw;
    DWORD pid = 0;
    const auto thread = GetWindowThreadProcessId(front, &pid);
    const auto top = windowClass(front);
    GUITHREADINFO info{};
    info.cbSize = sizeof(info);
    const auto focus = GetGUIThreadInfo(thread, &info) && info.hwndFocus ? windowClass(info.hwndFocus) : top;
    if (info.hwndFocus && (focus == "edit" || focus.startsWith("richedit")) &&
        (GetWindowLongPtrW(info.hwndFocus, GWL_STYLE) & ES_PASSWORD))
        return InputFocus::Raw;
    QString exe;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (process) {
        wchar_t path[1024];
        DWORD n = 1024;
        if (QueryFullProcessImageNameW(process, 0, path, &n))
            exe = QString::fromWCharArray(path, int(n)).section(u'\\', -1).toLower();
        CloseHandle(process);
    }
    if (top == "cascadia_hosting_window_class" || top == "consolewindowclass" ||
        top == "virtualconsoleclass" || exe == "windowsterminal.exe" || exe == "wezterm-gui.exe" ||
        exe == "alacritty.exe")
        return InputFocus::Terminal;
    thread_local Automation a;
    Microsoft::WRL::ComPtr<IUIAutomationElement> el;
    if (a.ui && SUCCEEDED(a.ui->GetFocusedElement(&el)) && el) {
        BOOL password = FALSE;
        if (SUCCEEDED(el->get_CurrentIsPassword(&password)) && password)
            return InputFocus::Raw;
        CONTROLTYPEID type = 0;
        if (SUCCEEDED(el->get_CurrentControlType(&type)) &&
            (type == UIA_EditControlTypeId || type == UIA_DocumentControlTypeId))
            return InputFocus::Text;
    }
    if (focus == "edit" || focus.startsWith("richedit") || focus.startsWith("scintilla") || focus == "_wwg" ||
        exe == "winword.exe" || exe == "excel.exe" || exe == "notepad.exe" || exe == "notepad++.exe")
        return InputFocus::Text;
    if (exe == "explorer.exe" || exe == "msedge.exe" || exe == "chrome.exe" || exe == "firefox.exe" ||
        exe == "powerpnt.exe" || exe == "outlook.exe" || exe == "code.exe")
        return InputFocus::Office;
    return InputFocus::Raw;
}
} // namespace wwmm
