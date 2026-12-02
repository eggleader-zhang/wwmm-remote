#pragma once
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <utility>

namespace wwmm {
struct D3DVideoDevice {
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    Microsoft::WRL::ComPtr<ID3D11VideoDevice> video;
    Microsoft::WRL::ComPtr<ID3D11VideoContext> vctx;

    HRESULT openOn(IDXGIAdapter *adapter)
    {
        D3DVideoDevice next;
        constexpr UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
        auto hr = D3D11CreateDevice(adapter, adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE,
                                    nullptr, flags, nullptr, 0, D3D11_SDK_VERSION, &next.device, nullptr, &next.context);
        if (SUCCEEDED(hr))
            hr = next.device.As(&next.video);
        if (SUCCEEDED(hr))
            hr = next.context.As(&next.vctx);
        if (SUCCEEDED(hr))
            *this = std::move(next);
        return hr;
    }

    HRESULT openHardware(IDXGIFactory1 *factory, Microsoft::WRL::ComPtr<IDXGIAdapter> &selected)
    {
        for (UINT i = 0;; ++i) {
            Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
            if (FAILED(factory->EnumAdapters1(i, &adapter)))
                break;
            DXGI_ADAPTER_DESC1 desc{};
            if (SUCCEEDED(adapter->GetDesc1(&desc)) && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) &&
                SUCCEEDED(openOn(adapter.Get()))) {
                selected = adapter;
                return S_OK;
            }
        }
        selected.Reset();
        auto hr = openOn(nullptr);
        if (SUCCEEDED(hr)) {
            Microsoft::WRL::ComPtr<IDXGIDevice> dxgi;
            if (SUCCEEDED(device.As(&dxgi)))
                dxgi->GetAdapter(&selected);
        }
        return hr;
    }
};
} // namespace wwmm
