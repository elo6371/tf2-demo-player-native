#include "launcher_surface.h"

#include "ui_d2d.h"

#include <dxgi1_5.h>
#include <initializer_list>

namespace tf2::native::main_internal {

bool LauncherSurface::open(HWND window) {
  tearingSupported_ = false;
  {
    Microsoft::WRL::ComPtr<IDXGIFactory5> factory5;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory5)))) {
      BOOL allowTearing = FALSE;
      if (SUCCEEDED(factory5->CheckFeatureSupport(
            DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allowTearing, sizeof(allowTearing)))
          && allowTearing == TRUE) {
        tearingSupported_ = true;
      }
    }
  }
  DXGI_SWAP_CHAIN_DESC desc{};
  desc.BufferCount = 3;
  desc.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  desc.OutputWindow = window;
  desc.SampleDesc.Count = 1;
  desc.Windowed = TRUE;
  desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
  desc.Flags = tearingSupported_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0u;
  for (const auto driver : {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP}) {
    if (SUCCEEDED(D3D11CreateDeviceAndSwapChain(nullptr, driver, nullptr,
          D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &desc,
          swapChain_.ReleaseAndGetAddressOf(), device_.ReleaseAndGetAddressOf(), nullptr,
          context_.ReleaseAndGetAddressOf()))) return true;
  }
  if (tearingSupported_) {
    tearingSupported_ = false;
    desc.Flags = 0u;
    for (const auto driver : {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP}) {
      if (SUCCEEDED(D3D11CreateDeviceAndSwapChain(nullptr, driver, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &desc,
            swapChain_.ReleaseAndGetAddressOf(), device_.ReleaseAndGetAddressOf(), nullptr,
            context_.ReleaseAndGetAddressOf()))) return true;
    }
  }
  return false;
}

bool LauncherSurface::pump(HWND window, D2dShellRuntime& shell, bool repaint) {
  MSG message{};
  while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
    if (message.message == WM_QUIT) return false;
    TranslateMessage(&message);
    DispatchMessageW(&message);
    switch (message.message) {
      case WM_PAINT:
      case WM_SIZE:
      case WM_DPICHANGED:
      case WM_ACTIVATE:
      case WM_LBUTTONDOWN:
      case WM_LBUTTONUP:
      case WM_LBUTTONDBLCLK:
      case WM_RBUTTONDOWN:
      case WM_RBUTTONUP:
      case WM_MOUSEWHEEL:
      case WM_MOUSELEAVE:
      case WM_KEYDOWN:
      case WM_KEYUP:
      case WM_SYSKEYDOWN:
      case WM_CHAR:
      case WM_DROPFILES:
        repaint = true;
        break;
      default:
        break;
    }
  }
  if (!IsWindow(window)) return false;
  if (!swapChain_ || !device_ || !context_) return true;
  RECT rect{};
  if (!GetClientRect(window, &rect) || rect.right <= 0 || rect.bottom <= 0) return true;
  const auto width = static_cast<unsigned>(rect.right);
  const auto height = static_cast<unsigned>(rect.bottom);
  if (width != width_ || height != height_) {
    const UINT resizeFlags = tearingSupported_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0u;
    const HRESULT resizeHr = swapChain_->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, resizeFlags);
    if (FAILED(resizeHr)) return true;
    width_ = width;
    height_ = height;
    repaint = true;
  }
  if (repaint) {
    shell.render(device_.Get(), context_.Get(), swapChain_.Get(), width_, height_);
    const UINT presentFlags = tearingSupported_ ? DXGI_PRESENT_ALLOW_TEARING : 0u;
    const HRESULT presentHr = swapChain_->Present(0, presentFlags);
    if (presentHr == DXGI_ERROR_DEVICE_REMOVED || presentHr == DXGI_ERROR_DEVICE_RESET) {
      return false;
    }
  }
  return true;
}

}  // namespace tf2::native::main_internal
