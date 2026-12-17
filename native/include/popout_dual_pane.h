#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <string>

#include "native_ui.h"
#include "freecam_mouse_lock.h"

namespace tf2::native {

struct PopoutDualPaneState {
  bool active = false;
  bool topmost = true;
  HWND window = nullptr;
  bool classRegistered = false;
  std::wstring lastTitle;
  bool orbiting = false;
  POINT lastMouse{};
  static constexpr UINT kSysCmdTopmost = 0x1000u;

  bool isVisibleWindow() const noexcept {
    return window && IsWindow(window) && IsWindowVisible(window) && !IsIconic(window);
  }
};

enum class SplitMenuCommand {
  None,
  Popout,
  InlineSplit,
  Close,
  ToggleTopmost,
};

struct PopoutMessageCallbacks {
  void (*onRawMouseDelta)(float dx, float dy) = nullptr;
  void (*onResize)(unsigned width, unsigned height) = nullptr;
  void (*onCloseRequested)() = nullptr;
  void (*onSpacePressed)(HWND hwnd) = nullptr;
  void (*onTogglePause)() = nullptr;
  bool (*onPlaybackShortcutKey)(WPARAM key) = nullptr;
  CameraMode (*getPane1Mode)() = nullptr;
  bool (*isPlaybackEnabled)() = nullptr;
  bool (*isRawFreeLookActive)() = nullptr;
  bool (*isWorkspaceFreeDrag)() = nullptr;
  void (*onReleaseMouseLock)(HWND hwnd) = nullptr;
  void (*onSuspendMouseLockForAlt)(HWND hwnd) = nullptr;
  void (*onResumeMouseLockAfterAlt)(HWND hwnd) = nullptr;
  void (*onEngageFreeLook)(HWND hwnd) = nullptr;
  void (*onFreeLookDragDelta)(float dx, float dy) = nullptr;
  void (*onOrbitDelta)(float dx, float dy) = nullptr;
  void (*onClickBegin)(int button, LPARAM lParam) = nullptr;
  bool (*onClickEnd)(int button, LPARAM lParam) = nullptr;
  void (*onSpectateStep)(int delta) = nullptr;
};

namespace popout {

inline void updateTopmost(PopoutDualPaneState& state) {
  if (!state.window || !IsWindow(state.window)) return;
  SetWindowPos(state.window, state.topmost ? HWND_TOPMOST : HWND_NOTOPMOST,
    0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
  if (HMENU sysMenu = GetSystemMenu(state.window, FALSE)) {
    CheckMenuItem(sysMenu, PopoutDualPaneState::kSysCmdTopmost,
      MF_BYCOMMAND | (state.topmost ? MF_CHECKED : MF_UNCHECKED));
  }
}

inline std::wstring formatTitle(bool english, CameraMode mode, const std::string& playerName) {
  std::wstring title = english ? L"Dual-Pane \u00B7 " : L"\u53CC\u7A97\u683C \u00B7 ";
  if (mode == CameraMode::FirstPerson) {
    title += english ? L"1P" : L"\u7B2C\u4E00\u4EBA\u79F0";
  } else if (mode == CameraMode::ThirdPerson) {
    title += english ? L"3P" : L"\u7B2C\u4E09\u4EBA\u79F0";
  } else {
    title += english
      ? L"FreeLook (LMB Lock \u00B7 Hold Alt Cursor \u00B7 Space Mode)"
      : L"\u81EA\u7531\u89C6\u89D2\uFF08\u5DE6\u952E\u9501\u5B9A \u00B7 \u6309\u4F4FAlt\u5207\u51FA\u9F20\u6807 \u00B7 \u7A7A\u683C\u6362\u89C6\u89D2\uFF09";
  }
  if (mode != CameraMode::FreeLook) {
    if (!playerName.empty()) {
      const int wideLen = MultiByteToWideChar(CP_UTF8, 0, playerName.c_str(), -1, nullptr, 0);
      if (wideLen > 1) {
        std::wstring wideName(static_cast<std::size_t>(wideLen - 1), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, playerName.c_str(), -1, wideName.data(), wideLen - 1);
        title += L" \u00B7 " + wideName;
      }
    }
    title += english
      ? L" (LMB/RMB Switch \u00B7 Space Mode)"
      : L"\uFF08\u5DE6/\u53F3\u952E\u5207\u4EBA \u00B7 \u7A7A\u683C\u6362\u89C6\u89D2\uFF09";
  }
  return title;
}

inline void updateTitle(PopoutDualPaneState& state, bool english, CameraMode mode,
                        const std::string& playerName) {
  if (!state.window || !IsWindow(state.window)) return;
  std::wstring title = formatTitle(english, mode, playerName);
  if (title != state.lastTitle) {
    state.lastTitle = std::move(title);
    SetWindowTextW(state.window, state.lastTitle.c_str());
  }
}

inline bool openWindow(PopoutDualPaneState& state, HWND owner, bool english,
                       WNDPROC wndProc, bool (*attachFn)(HWND)) {
  if (!attachFn) return false;
  constexpr const wchar_t* kPopoutClass = L"TF2DemoPopoutWindowClass";
  if (!state.classRegistered) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = wndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(RGB(14, 18, 22));
    wc.lpszClassName = kPopoutClass;
    if (!RegisterClassExW(&wc)) return false;
    state.classRegistered = true;
  }
  if (!state.window || !IsWindow(state.window)) {
    const UINT dpi = (owner && IsWindow(owner)) ? GetDpiForWindow(owner) : 96u;
    const int popW = MulDiv(640, static_cast<int>(dpi), 96);
    const int popH = MulDiv(400, static_cast<int>(dpi), 96);
    int posX = CW_USEDEFAULT;
    int posY = CW_USEDEFAULT;
    RECT ownerRect{};
    if (owner && IsWindow(owner) && GetWindowRect(owner, &ownerRect)) {
      posX = ownerRect.right - popW - 24;
      posY = ownerRect.bottom - popH - 64;
      HMONITOR mon = MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST);
      MONITORINFO mi{};
      mi.cbSize = sizeof(mi);
      if (mon && GetMonitorInfoW(mon, &mi)) {
        posX = std::clamp(posX, static_cast<int>(mi.rcWork.left),
          (std::max)(static_cast<int>(mi.rcWork.left), static_cast<int>(mi.rcWork.right) - popW));
        posY = std::clamp(posY, static_cast<int>(mi.rcWork.top),
          (std::max)(static_cast<int>(mi.rcWork.top), static_cast<int>(mi.rcWork.bottom) - popH));
      }
    }
    const DWORD exStyle = state.topmost ? WS_EX_TOPMOST : 0u;
    state.window = CreateWindowExW(exStyle, kPopoutClass, L"\u53CC\u7A97\u683C",
      WS_OVERLAPPEDWINDOW, posX, posY, popW, popH,
      owner, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!state.window) return false;
    if (HMENU sysMenu = GetSystemMenu(state.window, FALSE)) {
      AppendMenuW(sysMenu, MF_SEPARATOR, 0, nullptr);
      AppendMenuW(sysMenu, MF_STRING | (state.topmost ? MF_CHECKED : MF_UNCHECKED),
        PopoutDualPaneState::kSysCmdTopmost,
        english ? L"Always on Top" : L"\u59CB\u7EC8\u7F6E\u9876");
    }
    state.lastTitle.clear();
  }
  updateTopmost(state);
  ShowWindow(state.window, SW_SHOW);
  if (!attachFn(state.window)) {
    ShowWindow(state.window, SW_HIDE);
    return false;
  }
  state.active = true;
  return true;
}

inline void closeWindow(PopoutDualPaneState& state, FreeCamMouseLockState& lockState,
                        void (*detachFn)(), void (*releaseLockFn)(HWND),
                        bool& paneSplit, std::uint32_t& activePane, bool keepSplitState) {
  if (lockState.isLockedOn(state.window) && releaseLockFn) {
    releaseLockFn(state.window);
  }
  state.orbiting = false;
  if (detachFn) detachFn();
  if (state.window && IsWindow(state.window)) {
    ShowWindow(state.window, SW_HIDE);
  }
  state.active = false;
  if (!keepSplitState) {
    paneSplit = false;
    activePane = 0;
  }
}

inline void destroyWindow(PopoutDualPaneState& state, FreeCamMouseLockState& lockState,
                          void (*detachFn)(), void (*releaseLockFn)(HWND),
                          bool& paneSplit, std::uint32_t& activePane) {
  if (!state.window || !IsWindow(state.window)) return;
  closeWindow(state, lockState, detachFn, releaseLockFn, paneSplit, activePane, false);
  DestroyWindow(state.window);
  state.window = nullptr;
}

inline SplitMenuCommand showSplitModeMenu(HWND owner, bool english, bool paneSplit,
                                          bool panePopout, bool popoutTopmost) {
  HMENU menu = CreatePopupMenu();
  if (!menu) return SplitMenuCommand::None;
  constexpr UINT kCmdPopout = 1u;
  constexpr UINT kCmdInline = 2u;
  constexpr UINT kCmdClose = 3u;
  constexpr UINT kCmdTopmost = 4u;
  AppendMenuW(menu, MF_STRING | ((paneSplit && panePopout) ? MF_CHECKED : MF_UNCHECKED),
    kCmdPopout, english ? L"Pop-out Window" : L"\u5F39\u51FA\u5C0F\u7A97");
  AppendMenuW(menu, MF_STRING | ((paneSplit && !panePopout) ? MF_CHECKED : MF_UNCHECKED),
    kCmdInline, english ? L"Inline Split" : L"\u5185\u7F6E\u5206\u5C4F");
  AppendMenuW(menu, MF_STRING | (!paneSplit ? MF_CHECKED : MF_UNCHECKED),
    kCmdClose, english ? L"Close Dual-Pane" : L"\u5173\u95ED\u53CC\u7A97\u683C");
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING | (popoutTopmost ? MF_CHECKED : MF_UNCHECKED),
    kCmdTopmost, english ? L"Pop-out Always on Top" : L"\u5C0F\u7A97\u59CB\u7EC8\u7F6E\u9876");
  POINT pt{};
  GetCursorPos(&pt);
  const UINT cmd = static_cast<UINT>(TrackPopupMenu(
    menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, owner, nullptr));
  DestroyMenu(menu);
  if (cmd == kCmdPopout) return SplitMenuCommand::Popout;
  if (cmd == kCmdInline) return SplitMenuCommand::InlineSplit;
  if (cmd == kCmdClose) return SplitMenuCommand::Close;
  if (cmd == kCmdTopmost) return SplitMenuCommand::ToggleTopmost;
  return SplitMenuCommand::None;
}

inline LRESULT handleWindowMessage(PopoutDualPaneState& state,
                                   FreeCamMouseLockState& lockState,
                                   HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam,
                                   const PopoutMessageCallbacks& cb) {
  switch (message) {
  case WM_INPUT: {
    if (!lockState.isActiveOn(hwnd) || lockState.dragPane != 1u) {
      return DefWindowProcW(hwnd, message, wParam, lParam);
    }
    UINT rawSize = 0;
    if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lParam), RID_INPUT, nullptr, &rawSize,
          sizeof(RAWINPUTHEADER)) != 0 || rawSize == 0 || rawSize > 256u) {
      return DefWindowProcW(hwnd, message, wParam, lParam);
    }
    std::uint8_t rawBuf[256]{};
    if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lParam), RID_INPUT, rawBuf, &rawSize,
          sizeof(RAWINPUTHEADER)) == rawSize) {
      const auto* raw = reinterpret_cast<const RAWINPUT*>(rawBuf);
      if (raw->header.dwType == RIM_TYPEMOUSE
          && (raw->data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) == 0
          && (raw->data.mouse.lLastX != 0 || raw->data.mouse.lLastY != 0)
          && cb.onRawMouseDelta) {
        cb.onRawMouseDelta(static_cast<float>(raw->data.mouse.lLastX),
          static_cast<float>(raw->data.mouse.lLastY));
      }
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
  }
  case WM_SIZE:
    if (wParam != SIZE_MINIMIZED && cb.onResize) {
      cb.onResize(LOWORD(lParam), HIWORD(lParam));
    }
    return 0;
  case WM_ERASEBKGND:
    return 1;
  case WM_PAINT:
    ValidateRect(hwnd, nullptr);
    return 0;
  case WM_SYSCOMMAND:
    if ((wParam & 0xFFF0u) == PopoutDualPaneState::kSysCmdTopmost) {
      state.topmost = !state.topmost;
      updateTopmost(state);
      return 0;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
  case WM_CLOSE:
    if (cb.onCloseRequested) cb.onCloseRequested();
    return 0;
  case WM_ACTIVATE:
    if (LOWORD(wParam) == WA_INACTIVE && lockState.isLockedOn(hwnd) && cb.onReleaseMouseLock) {
      cb.onReleaseMouseLock(hwnd);
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
  case WM_KILLFOCUS:
    if (lockState.isActiveOn(hwnd) && cb.onReleaseMouseLock) {
      cb.onReleaseMouseLock(hwnd);
    }
    return 0;
  case WM_CAPTURECHANGED:
    state.orbiting = false;
    if (!lockState.altSuspended && reinterpret_cast<HWND>(lParam) != hwnd
        && lockState.isLockedOn(hwnd) && cb.onReleaseMouseLock) {
      cb.onReleaseMouseLock(hwnd);
    }
    return 0;
  case WM_SYSKEYDOWN:
    if (wParam == VK_MENU) {
      if (lockState.isLockedOn(hwnd) && cb.onSuspendMouseLockForAlt) {
        cb.onSuspendMouseLockForAlt(hwnd);
        return 0;
      }
      if (cb.getPane1Mode && cb.getPane1Mode() == CameraMode::FreeLook) return 0;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
  case WM_SYSKEYUP:
    if (wParam == VK_MENU) {
      if (lockState.isLockedOn(hwnd) && lockState.altSuspended && cb.onResumeMouseLockAfterAlt) {
        cb.onResumeMouseLockAfterAlt(hwnd);
        return 0;
      }
      if (cb.getPane1Mode && cb.getPane1Mode() == CameraMode::FreeLook) return 0;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
  case WM_KEYDOWN: {
    const bool isRepeat = (lParam & (1u << 30)) != 0u;
    if (wParam == VK_ESCAPE) {
      if (lockState.isLockedOn(hwnd) && cb.onReleaseMouseLock) {
        cb.onReleaseMouseLock(hwnd);
      }
      return 0;
    }
    if (isRepeat) return 0;
    if (wParam == VK_SPACE) {
      if (cb.onSpacePressed) cb.onSpacePressed(hwnd);
      return 0;
    }
    if (wParam == 'P' && cb.isPlaybackEnabled && cb.isPlaybackEnabled()) {
      if (cb.onTogglePause) cb.onTogglePause();
      return 0;
    }
    if (cb.onPlaybackShortcutKey && cb.onPlaybackShortcutKey(wParam)) {
      return 0;
    }
    return 0;
  }
  case WM_LBUTTONDOWN:
    SetFocus(hwnd);
    if (cb.getPane1Mode && cb.getPane1Mode() == CameraMode::FreeLook) {
      if (cb.isPlaybackEnabled && cb.isPlaybackEnabled() && !lockState.isActive()
          && (GetKeyState(VK_MENU) & 0x8000) == 0) {
        state.lastMouse = POINT{static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
        if (cb.onEngageFreeLook) cb.onEngageFreeLook(hwnd);
      }
      return 0;
    }
    if (cb.onClickBegin) cb.onClickBegin(0, lParam);
    return 0;
  case WM_LBUTTONUP:
    if (cb.getPane1Mode && cb.getPane1Mode() == CameraMode::FreeLook) return 0;
    if (cb.onClickEnd && cb.onClickEnd(0, lParam) && cb.isPlaybackEnabled && cb.isPlaybackEnabled()) {
      if (cb.onSpectateStep) cb.onSpectateStep(1);
    }
    return 0;
  case WM_RBUTTONDOWN:
    SetFocus(hwnd);
    if (lockState.isActive()) return 0;
    state.orbiting = (cb.getPane1Mode && cb.getPane1Mode() == CameraMode::ThirdPerson);
    state.lastMouse = POINT{static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
    if (state.orbiting) SetCapture(hwnd);
    if (cb.onClickBegin) cb.onClickBegin(1, lParam);
    return 0;
  case WM_RBUTTONUP:
    if (lockState.isActive()) return 0;
    state.orbiting = false;
    if (GetCapture() == hwnd) ReleaseCapture();
    if (cb.onClickEnd && cb.onClickEnd(1, lParam) && cb.isPlaybackEnabled && cb.isPlaybackEnabled()
        && cb.getPane1Mode && cb.getPane1Mode() != CameraMode::FreeLook) {
      if (cb.onSpectateStep) cb.onSpectateStep(-1);
    }
    return 0;
  case WM_MOUSEMOVE: {
    const POINT current{static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
    if (cb.isWorkspaceFreeDrag && cb.isWorkspaceFreeDrag() && lockState.dragPane == 1u
        && !lockState.altSuspended && lockState.lockWindow == hwnd) {
      if ((!cb.isRawFreeLookActive || !cb.isRawFreeLookActive()) && cb.onFreeLookDragDelta) {
        cb.onFreeLookDragDelta(
          static_cast<float>(current.x - state.lastMouse.x),
          static_cast<float>(current.y - state.lastMouse.y));
      }
      state.lastMouse = current;
      return 0;
    }
    if (state.orbiting && cb.onOrbitDelta) {
      cb.onOrbitDelta(
        static_cast<float>(current.x - state.lastMouse.x),
        static_cast<float>(current.y - state.lastMouse.y));
      state.lastMouse = current;
      return 0;
    }
    return 0;
  }
  default:
    return DefWindowProcW(hwnd, message, wParam, lParam);
  }
}

}  // namespace popout
}  // namespace tf2::native
