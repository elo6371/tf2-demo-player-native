#include "launcher_surface.h"

#include "ui_d2d.h"

#include <initializer_list>

namespace tf2::native::main_internal {

bool LauncherSurface::open(HWND window) {
  DXGI_SWAP_CHAIN_DESC desc{};
  desc.BufferCount = 2;
  desc.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  desc.OutputWindow = window;
  desc.SampleDesc.Count = 1;
  desc.Windowed = TRUE;
  desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
  for (const auto driver : {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP}) {
    if (SUCCEEDED(D3D11CreateDeviceAndSwapChain(nullptr, driver, nullptr,
          D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &desc,
          swapChain_.ReleaseAndGetAddressOf(), device_.ReleaseAndGetAddressOf(), nullptr,
          context_.ReleaseAndGetAddressOf()))) return true;
  }
  return false;
}

bool LauncherSurface::pump(HWND window, D2dShellRuntime& shell, bool repaint) {
  MSG message{};
  while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
    if (message.message == WM_QUIT) return false;
    TranslateMessage(&message);
    DispatchMessageW(&message);
    repaint = true;
  }
  if (!IsWindow(window)) return false;
  RECT rect{};
  if (!GetClientRect(window, &rect) || rect.right <= 0 || rect.bottom <= 0) return true;
  const auto width = static_cast<unsigned>(rect.right);
  const auto height = static_cast<unsigned>(rect.bottom);
  if (width != width_ || height != height_) {
    if (FAILED(swapChain_->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0))) return true;
    width_ = width;
    height_ = height;
    repaint = true;
  }
  if (repaint) {
    shell.render(device_.Get(), context_.Get(), swapChain_.Get(), width_, height_);
    swapChain_->Present(0, 0);
  }
  return true;
}

}  // namespace tf2::native::main_internal
