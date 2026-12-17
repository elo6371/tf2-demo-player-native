#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdint>

namespace tf2::native {

// Encapsulates the FreeLook mouse-lock state machine (cursor clipping, hiding,
// Raw Input / drag ownership, fullscreen capture, and hold-Alt temporary cursor
// release) shared by the main viewport and the pop-out dual-pane window.
struct FreeCamMouseLockState {
  bool locked = false;
  HWND lockWindow = nullptr;
  bool altSuspended = false;
  bool cursorHidden = false;
  bool cursorClipped = false;
  bool fullscreenCapture = false;
  std::uint32_t dragPane = 0;

  bool isActive() const noexcept {
    return locked && !altSuspended;
  }

  bool isLockedOn(HWND window) const noexcept {
    return locked && lockWindow == window;
  }

  bool isActiveOn(HWND window) const noexcept {
    return locked && !altSuspended && lockWindow == window;
  }

  bool hasAnyCaptureState() const noexcept {
    return fullscreenCapture || locked || cursorHidden || cursorClipped;
  }

  template <typename ComputeRectFn>
  void applyCursorClipAndHide(HWND window, bool lock, ComputeRectFn&& computeViewportScreenRect) {
    if (lock) {
      RECT clipRect{};
      if (computeViewportScreenRect(window, clipRect)) {
        ClipCursor(&clipRect);
        cursorClipped = true;
      }
      if (!cursorHidden) {
        ShowCursor(FALSE);
        cursorHidden = true;
      }
    } else {
      if (cursorClipped) {
        ClipCursor(nullptr);
        cursorClipped = false;
      }
      if (cursorHidden) {
        ShowCursor(TRUE);
        cursorHidden = false;
      }
    }
  }

  template <typename ComputeRectFn, typename OnResetLookFn>
  bool engage(HWND window, std::uint32_t pane, bool textFieldFocused, bool isFullscreen,
              ComputeRectFn&& computeViewportScreenRect, OnResetLookFn&& onResetLook) {
    if (!window || !IsWindow(window) || textFieldFocused) return false;
    if (GetForegroundWindow() != window) return false;
    if ((GetKeyState(VK_MENU) & 0x8000) != 0) return false;
    locked = true;
    lockWindow = window;
    altSuspended = false;
    dragPane = pane;
    if (isFullscreen) fullscreenCapture = true;
    onResetLook(true);
    SetCapture(window);
    applyCursorClipAndHide(window, true, computeViewportScreenRect);
    return true;
  }

  template <typename OnResetLookFn>
  void release(HWND window, OnResetLookFn&& onResetLook) {
    HWND target = window ? window : lockWindow;
    locked = false;
    lockWindow = nullptr;
    altSuspended = false;
    fullscreenCapture = false;
    onResetLook(false);
    applyCursorClipAndHide(target, false, [](HWND, RECT&) { return false; });
    if (target && GetCapture() == target) ReleaseCapture();
  }

  template <typename OnResetLookFn>
  void suspendForAlt(HWND window, OnResetLookFn&& onResetLook) {
    if (!locked || altSuspended) return;
    altSuspended = true;
    onResetLook(true);
    applyCursorClipAndHide(window, false, [](HWND, RECT&) { return false; });
    if (window && GetCapture() == window) ReleaseCapture();
  }

  template <typename IsFreeLookFn, typename ComputeRectFn, typename OnResetLookFn>
  void resumeAfterAlt(HWND window, bool splitDrag, bool textFieldFocused,
                      IsFreeLookFn&& isFreeLook,
                      ComputeRectFn&& computeViewportScreenRect,
                      OnResetLookFn&& onResetLook) {
    if (!locked || !altSuspended) return;
    altSuspended = false;
    if (!window || !IsWindow(window) || GetForegroundWindow() != window
        || splitDrag || textFieldFocused || !isFreeLook(dragPane)) {
      release(window, onResetLook);
      return;
    }
    POINT pt{};
    RECT screenViewport{};
    if (GetCursorPos(&pt) && computeViewportScreenRect(window, screenViewport)
        && PtInRect(&screenViewport, pt) && (GetKeyState(VK_LBUTTON) & 0x8000) == 0) {
      onResetLook(true);
      SetCapture(window);
      applyCursorClipAndHide(window, true, computeViewportScreenRect);
    } else {
      release(window, onResetLook);
    }
  }

  template <typename IsFreeLookFn, typename ComputeRectFn, typename OnResetLookFn>
  void syncFrameState(HWND fallbackWindow, bool playbackEnabled, bool splitDrag,
                      bool textFieldFocused, IsFreeLookFn&& isFreeLook,
                      ComputeRectFn&& computeViewportScreenRect,
                      OnResetLookFn&& onResetLook) {
    if (!locked) return;
    HWND lockWnd = (lockWindow && IsWindow(lockWindow)) ? lockWindow : fallbackWindow;
    if (!isFreeLook(dragPane) || !playbackEnabled) {
      release(lockWnd, onResetLook);
      return;
    }
    const bool altHeld = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
    if (altHeld && !altSuspended) {
      suspendForAlt(lockWnd, onResetLook);
    } else if (!altHeld && altSuspended) {
      resumeAfterAlt(lockWnd, splitDrag, textFieldFocused, isFreeLook,
        computeViewportScreenRect, onResetLook);
    }
  }
};

}  // namespace tf2::native
