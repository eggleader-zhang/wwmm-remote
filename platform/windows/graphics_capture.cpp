#include "graphics_capture.h"
#if __has_include(<winrt/Windows.Graphics.Capture.h>) && __has_include(<windows.graphics.capture.interop.h>) && \
    __has_include(<windows.graphics.directx.direct3d11.interop.h>)
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <QScopeGuard>
#include <atomic>
#include <optional>
#include <utility>

namespace wwmm {
namespace capture = winrt::Windows::Graphics::Capture;
namespace directx = winrt::Windows::Graphics::DirectX;

// Capture workers can tear down the last WinRT apartment between sessions.
// Acquire each factory for this session so a restart never reuses its old COM pointer.
template <typename Class, typename Interface> static auto captureFactory()
{
    winrt::hresult_error error;
    auto factory = winrt::try_get_activation_factory<Class, Interface>(error);
    if (!factory)
        throw error;
    return factory;
}

template <typename T> static void closeCaptureObject(const T &object) noexcept
{
    if (object) {
        try {
            object.Close();
        } catch (...) {
            // 显示器断开后，某个对象可能已关闭，仍需继续释放其余资源。
        }
    }
}

struct GraphicsCapture::State {
    struct Wake {
        winrt::handle ready;
        std::atomic_bool closed{false};
    };
    std::shared_ptr<Wake> wake = std::make_shared<Wake>();
    capture::GraphicsCaptureItem item{nullptr};
    capture::Direct3D11CaptureFramePool pool{nullptr};
    capture::GraphicsCaptureSession session{nullptr};
    winrt::Windows::Graphics::SizeInt32 dimensions{};
    std::optional<winrt::event_token> frameArrived, itemClosed;
    ~State()
    {
        if (itemClosed)
            item.Closed(*itemClosed);
        if (frameArrived)
            pool.FrameArrived(*frameArrived);
        closeCaptureObject(session);
        closeCaptureObject(pool);
    }
};

HRESULT GraphicsCapture::start(ID3D11Device *device, HMONITOR monitor, bool showCursor, SIZE &size)
{
    state_.reset();
    size = {};
    if (!device || !monitor)
        return E_INVALIDARG;
    try {
        auto pending = std::make_unique<State>();
        auto &s = *pending;
        s.wake->ready.attach(CreateEventW(nullptr, FALSE, FALSE, nullptr));
        if (!s.wake->ready)
            return HRESULT_FROM_WIN32(GetLastError());
        auto factory = captureFactory<capture::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
        winrt::check_hresult(factory->CreateForMonitor(monitor, winrt::guid_of<capture::GraphicsCaptureItem>(),
                                                       winrt::put_abi(s.item)));
        s.dimensions = s.item.Size();
        if (s.dimensions.Width <= 0 || s.dimensions.Height <= 0)
            return DXGI_ERROR_ACCESS_LOST;
        winrt::com_ptr<IDXGIDevice> dxgi;
        winrt::check_hresult(device->QueryInterface(IID_PPV_ARGS(dxgi.put())));
        winrt::com_ptr<IInspectable> wrapped;
        winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dxgi.get(), wrapped.put()));
        auto pools = captureFactory<capture::Direct3D11CaptureFramePool, capture::IDirect3D11CaptureFramePoolStatics2>();
        s.pool = pools.CreateFreeThreaded(
            wrapped.as<directx::Direct3D11::IDirect3DDevice>(), directx::DirectXPixelFormat::B8G8R8A8UIntNormalized,
            2, s.dimensions);
        s.session = s.pool.CreateCaptureSession(s.item);
        auto cursorSettings = s.session.try_as<capture::IGraphicsCaptureSession2>();
        if (cursorSettings)
            cursorSettings.IsCursorCaptureEnabled(showCursor);
        else if (!showCursor)
            return E_NOINTERFACE;
        s.frameArrived = s.pool.FrameArrived([wake = s.wake](auto const &, auto const &) {
            SetEvent(wake->ready.get());
        });
        s.itemClosed = s.item.Closed([wake = s.wake](auto const &, auto const &) {
            wake->closed = true;
            SetEvent(wake->ready.get());
        });
        s.session.StartCapture();
        size = {s.dimensions.Width, s.dimensions.Height};
        state_ = std::move(pending);
        return S_OK;
    } catch (...) {
        return winrt::to_hresult();
    }
}

HRESULT GraphicsCapture::copyNext(ID3D11DeviceContext *context, ID3D11Texture2D *target, DWORD timeout)
{
    if (!state_)
        return DXGI_ERROR_INVALID_CALL;
    if (!context || !target)
        return E_POINTER;
    try {
        auto &s = *state_;
        if (s.wake->closed)
            return DXGI_ERROR_ACCESS_LOST;
        auto frame = s.pool.TryGetNextFrame();
        if (!frame) {
            const auto wait = WaitForSingleObject(s.wake->ready.get(), timeout);
            if (wait == WAIT_FAILED)
                return HRESULT_FROM_WIN32(GetLastError());
            if (s.wake->closed)
                return DXGI_ERROR_ACCESS_LOST;
            if (wait == WAIT_TIMEOUT || !(frame = s.pool.TryGetNextFrame()))
                return DXGI_ERROR_WAIT_TIMEOUT;
        }
        auto closeFrame = qScopeGuard([&] { closeCaptureObject(frame); });
        if (auto latest = s.pool.TryGetNextFrame()) {
            std::swap(frame, latest);
            latest.Close();
        }
        const auto size = frame.ContentSize();
        if (size.Width != s.dimensions.Width || size.Height != s.dimensions.Height)
            return DXGI_ERROR_ACCESS_LOST;
        auto surface = frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
        winrt::com_ptr<ID3D11Texture2D> texture;
        winrt::check_hresult(surface->GetInterface(IID_PPV_ARGS(texture.put())));
        context->CopyResource(target, texture.get());
        closeFrame.dismiss();
        frame.Close();
        return S_OK;
    } catch (...) {
        return winrt::to_hresult();
    }
}
#else
namespace wwmm {
struct GraphicsCapture::State {};
HRESULT GraphicsCapture::start(ID3D11Device *, HMONITOR, bool, SIZE &size)
{
    size = {};
    return E_NOTIMPL;
}
HRESULT GraphicsCapture::copyNext(ID3D11DeviceContext *, ID3D11Texture2D *, DWORD)
{
    return E_NOTIMPL;
}
#endif

GraphicsCapture::GraphicsCapture() = default;
GraphicsCapture::~GraphicsCapture() = default;
void GraphicsCapture::stop() { state_.reset(); }
} // namespace wwmm
