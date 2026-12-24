#pragma once

#include <d3d11.h>
#include <wrl/client.h>

namespace tf2::native {
class D2dShellRuntime;
}

namespace tf2::native::main_internal {

class LauncherSurface {
public:
  bool open(HWND window);
  bool pump(HWND window, D2dShellRuntime& shell, bool repaint = false);

private:
  Microsoft::WRL::ComPtr<ID3D11Device> device_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
  Microsoft::WRL::ComPtr<IDXGISwapChain> swapChain_;
  unsigned width_ = 0;
  unsigned height_ = 0;
  bool tearingSupported_ = false;
};

}  // namespace tf2::native::main_internal
