#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <d3d11.h>
#include <memory>

namespace wwmm {
// Captures an HMONITOR into textures on the caller's rendering device.
class GraphicsCapture {
  public:
    GraphicsCapture();
    ~GraphicsCapture();
    HRESULT start(ID3D11Device *device, HMONITOR monitor, bool showCursor, SIZE &size);
    HRESULT copyNext(ID3D11DeviceContext *context, ID3D11Texture2D *target, DWORD timeout);
    void stop();

  private:
    struct State;
    std::unique_ptr<State> state_;
};
} // namespace wwmm
