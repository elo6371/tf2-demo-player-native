#pragma once
// Modularized from main.cpp: Win32 windowProc, menu/hotkey handlers, and CLI shot/seq parsers.
namespace {


// Whether a text field owns the keyboard right now. The focus rule is a property
// of the UI, and the table asks it rather than guessing: a HUD hotkey that fired
// while the user was typing a bookmark name would be worse than one that did not
// fire at all.
bool isTextFieldFocused() {
  const HWND focused = GetFocus();
  if (!focused) return false;
  wchar_t className[64]{};
  if (GetClassNameW(focused, className, static_cast<int>(std::size(className))) == 0) return false;
  return _wcsicmp(className, L"EDIT") == 0 || _wcsicmp(className, L"RichEdit20W") == 0
    || _wcsicmp(className, L"RichEdit50W") == 0;
}

// S2: one dispatcher for both the Win32 menu bar and TOOLBARWINDOW32 buttons,
// forwarding to existing UiCommand / PlaybackRequest / camera / HUD paths so
// the shell adds zero parallel state machines.
bool dispatchUiShellCommand(HWND window, int id) {
  if (!tf2::native::main_internal::uiShellActive() || !g_nativeUi) return false;
  auto syncTransportFromUi = [&]() {
    const auto state = g_nativeUi->snapshot();
    if (g_playback.enabled) {
      if (state.tick != g_playback.tick) {
        tf2::native::PlaybackRequest req;
        req.kind = tf2::native::PlaybackRequestKind::Scrub;
        req.tick = state.tick;
        req.source = "ui-shell";
        applyPlaybackRequest(req);
      }
      if ((!state.playing) != g_playback.paused) {
        tf2::native::PlaybackRequest req;
        req.kind = tf2::native::PlaybackRequestKind::SetPaused;
        req.paused = !state.playing;
        req.source = "ui-shell";
        applyPlaybackRequest(req);
      }
      if (state.reverse != g_playback.reverse) {
        tf2::native::PlaybackRequest req;
        req.kind = tf2::native::PlaybackRequestKind::SetReverse;
        req.reverse = state.reverse;
        req.source = "ui-shell";
        applyPlaybackRequest(req);
      }
    } else {
      g_playback.tick = state.tick;
      g_playback.paused = !state.playing;
      g_playback.reverse = state.reverse;
    }
  };
  bool handled = true;
  switch (id) {
  case tf2::native::kMenuFileOpen: {
    std::filesystem::path path;
    if (chooseDemoFile(window, path)) g_nativeUi->openDemo(path);
    applyUiLayout(window);
    break;
  }
  case tf2::native::kMenuFileConfirm:
    SendMessageW(window, WM_COMMAND, MAKEWPARAM(kUiConfirm, BN_CLICKED), 0);
    return true;
  case tf2::native::kMenuFileExit:
    PostMessageW(window, WM_CLOSE, 0, 0);
    return true;
  case tf2::native::kMenuPlayPause:
    g_nativeUi->command(tf2::native::UiCommand::PlayPause);
    syncTransportFromUi();
    break;
  case tf2::native::kMenuPlayStop:
    g_nativeUi->command(tf2::native::UiCommand::Stop);
    syncTransportFromUi();
    break;
  case tf2::native::kMenuPlayStepBack:
    g_nativeUi->command(tf2::native::UiCommand::StepBackward);
    syncTransportFromUi();
    break;
  case tf2::native::kMenuPlayStepForward:
    g_nativeUi->command(tf2::native::UiCommand::StepForward);
    syncTransportFromUi();
    break;
  case tf2::native::kMenuPlaySecBack:
    if (g_playback.enabled) {
      tf2::native::PlaybackRequest req;
      req.kind = tf2::native::PlaybackRequestKind::JumpSeconds;
      req.seconds = -1.0;
      req.source = "ui-shell";
      applyPlaybackRequest(req);
    }
    break;
  case tf2::native::kMenuPlaySecForward:
    if (g_playback.enabled) {
      tf2::native::PlaybackRequest req;
      req.kind = tf2::native::PlaybackRequestKind::JumpSeconds;
      req.seconds = 1.0;
      req.source = "ui-shell";
      applyPlaybackRequest(req);
    }
    break;
  case tf2::native::kMenuPlayJumpStart:
    if (g_playback.enabled) {
      tf2::native::PlaybackRequest req;
      req.kind = tf2::native::PlaybackRequestKind::JumpTicks;
      req.tick = 0;
      req.source = "ui-shell";
      applyPlaybackRequest(req);
    }
    break;
  case tf2::native::kMenuPlayJumpEnd:
    if (g_playback.enabled) {
      tf2::native::PlaybackRequest req;
      req.kind = tf2::native::PlaybackRequestKind::JumpTicks;
      req.tick = g_playback.endTick;
      req.source = "ui-shell";
      applyPlaybackRequest(req);
    }
    break;
  case tf2::native::kMenuPlayReverse:
    g_nativeUi->command(tf2::native::UiCommand::Reverse);
    syncTransportFromUi();
    break;
  case tf2::native::kMenuPlaySlower:
    if (g_playback.enabled) {
      tf2::native::PlaybackRequest req;
      req.kind = tf2::native::PlaybackRequestKind::SetSpeed;
      req.speed = (std::max)(0.125, g_playback.speed * 0.5);
      req.source = "ui-shell";
      applyPlaybackRequest(req);
    }
    break;
  case tf2::native::kMenuPlayFaster:
    if (g_playback.enabled) {
      tf2::native::PlaybackRequest req;
      req.kind = tf2::native::PlaybackRequestKind::SetSpeed;
      req.speed = (std::min)(8.0, g_playback.speed * 2.0);
      req.source = "ui-shell";
      applyPlaybackRequest(req);
    }
    break;
  case tf2::native::kMenuPlayVolumeDown:
  case tf2::native::kMenuPlayVolUp: {
    if (g_nativeUi->muted()) g_nativeUi->toggleMute();
    int percent = static_cast<int>(g_nativeUi->volume() * 100.0f + 0.5f)
      + (id == tf2::native::kMenuPlayVolUp ? 10 : -10);
    percent = (std::clamp)(percent, 0, 100);
    g_nativeUi->setVolume(static_cast<float>(percent) / 100.0f);
    g_nativeUi->saveSettings();
    break;
  }
  case tf2::native::kMenuPlayMute:
    g_nativeUi->toggleMute();
    g_nativeUi->saveSettings();
    break;
  case tf2::native::kMenuViewFullscreen:
    tf2::native::main_internal::toggleProductFullscreen("menu");
    break;
  case tf2::native::kMenuViewHudToggle:
    g_hud.setEnabled(!g_hud.settings().enabled);
    if (tf2::native::main_internal::uiShellFullscreenActive()) {
      tf2::native::main_internal::toggleUiShellOverlayVisible();
    }
    hudApplyRects(window);
    hudUpdateStatus(window);
    hudPublishTrace(window);
    break;
  case tf2::native::kMenuViewHudPreview:
    g_hud.setPreview(!g_hud.settings().preview);
    g_hud.setEnabled(g_hud.settings().preview);
    hudApplyRects(window);
    hudUpdateStatus(window);
    hudPublishTrace(window);
    break;
  case tf2::native::kMenuViewHudReset:
    hudResetToDefault(window);
    break;
  case tf2::native::kMenuViewMinimap:
    tf2::native::mapOverviewToggle();
    traceFmt("overview: toggle open=%d source=menu",
      tf2::native::mapOverviewOpen() ? 1 : 0);
    break;
  case tf2::native::kMenuViewOutline:
    g_overlayToggle.toggle(tf2::native::OverlaySlotOwner::Outline);
    traceFmt("overlay: outline toggle source=menu enabled=%d presses=%u",
      g_overlayToggle.enabled() ? 1 : 0, static_cast<unsigned>(g_overlayToggle.presses()));
    break;
  case tf2::native::kMenuViewPaneSplit:
    g_paneSplit = !g_paneSplit;
    break;
  case tf2::native::kMenuViewPlayerPanel:
    tf2::native::main_internal::toggleUiShellPlayerPanel(window, "menu");
    break;
  case tf2::native::kMenuCamModeCycle:
    cycleActivePaneCameraMode(static_cast<std::uint32_t>(GetTickCount64()));
    break;
  case tf2::native::kMenuCamFreeFly: {
    std::string reason;
    handleCameraAction(tf2::native::camera_actions::kFreeFly, reason);
    break;
  }
  case tf2::native::kMenuCamResetToPlayer: {
    std::string reason;
    handleCameraAction(tf2::native::camera_actions::kResetToPlayer, reason);
    break;
  }
  case tf2::native::kMenuCamResetView: {
    std::string reason;
    handleCameraAction(tf2::native::camera_actions::kResetView, reason);
    break;
  }
  case tf2::native::kMenuCamBookmarkSave:
    SendMessageW(window, WM_COMMAND, MAKEWPARAM(kUiBookmarkSave, BN_CLICKED), 0);
    return true;
  case tf2::native::kMenuCamBookmarkDelete:
    SendMessageW(window, WM_COMMAND, MAKEWPARAM(kUiBookmarkDelete, BN_CLICKED), 0);
    return true;
  case tf2::native::kMenuFxGameplay:
    tf2::native::main_internal::g_cliGameplayFx = !tf2::native::main_internal::g_cliGameplayFx;
    break;
  case tf2::native::kMenuFxProjectile:
    if (g_renderer) {
      auto s = g_renderer->settings();
      s.projectileTrajectory = !s.projectileTrajectory;
      g_renderer->setSettings(s);
    }
    break;
  case tf2::native::kMenuFxBulletTracer:
    tf2::native::main_internal::g_cliBulletTracer =
      !tf2::native::main_internal::g_cliBulletTracer;
    if (auto* ctx = tf2::native::boundSettingsPanelContext(); ctx && ctx->persistent) {
      ctx->persistent->render.bulletTracer = tf2::native::main_internal::g_cliBulletTracer;
    }
    break;
  case tf2::native::kMenuFxCosmetics:
    tf2::native::main_internal::g_cliCosmetics = !tf2::native::main_internal::g_cliCosmetics;
    if (auto* ctx = tf2::native::boundSettingsPanelContext(); ctx && ctx->persistent) {
      ctx->persistent->render.cosmetics = tf2::native::main_internal::g_cliCosmetics;
    }
    break;
  case tf2::native::kMenuToolsSettings:
    tf2::native::main_internal::openSettingsPanel(window, GetModuleHandleW(nullptr));
    break;
  case tf2::native::kMenuToolsHudImport:
    hudImportInteractive(window);
    return true;
  case tf2::native::kMenuToolsHudReset:
    hudResetToDefault(window);
    break;
  case tf2::native::kMenuToolsKeybindReset:
    g_keyBinds.resetAll();
    g_keybinds.resetAll();
    g_keyBinds.saveToSettings(tf2::native::settingsPath());
    g_keybinds.saveToSettings(tf2::native::settingsPath());
    break;
  case tf2::native::kMenuHelpShortcuts:
    MessageBoxW(window, tf2::native::uiText(tf2::native::UiTextId::HelpShortcutsBody),
      tf2::native::uiText(tf2::native::UiTextId::MenuHelpShortcuts),
      MB_OK | MB_ICONINFORMATION);
    break;
  default:
    handled = false;
    break;
  }
  if (!handled) return false;
  const bool projectileOn = g_renderer ? g_renderer->settings().projectileTrajectory : false;
  tf2::native::main_internal::refreshUiShellRuntimeUi(window, g_playback.enabled,
    tf2::native::mapOverviewOpen(), g_overlayToggle.enabled(), g_paneSplit,
    tf2::native::main_internal::g_cliGameplayFx, projectileOn,
    tf2::native::main_internal::g_cliBulletTracer, tf2::native::main_internal::g_cliCosmetics);
  updateNativeUiControls(window);
  return true;
}

// T76 (2026-10-29): hudActionForKey, chooseHudFolder, discoverHudLayout,
// hudPublishTrace, uiSettingsFilePath and the hud* window/renderer helpers
// moved to src/main_hud.cpp.

// I1 (2026-11-23): click detection for the two mouse buttons. A click is a press
// and a release no more than kMouseClickSlopPixels apart (either axis) and no more
// than kMouseClickMaxMs apart; anything else is a drag (the right button orbits).
constexpr int kMouseClickSlopPixels = 4;
constexpr std::uint64_t kMouseClickMaxMs = 400;
struct MouseClickState { bool down = false; int x = 0; int y = 0; std::uint64_t ms = 0; };
MouseClickState g_mouseClick[2];
bool g_shellBarClickConsumed = false;

void mouseClickBegin(int button, LPARAM lParam) {
  MouseClickState& state = g_mouseClick[button];
  state.down = true;
  state.x = static_cast<int>(static_cast<short>(LOWORD(lParam)));
  state.y = static_cast<int>(static_cast<short>(HIWORD(lParam)));
  state.ms = GetTickCount64();
}

bool mouseClickEnd(int button, LPARAM lParam) {
  MouseClickState& state = g_mouseClick[button];
  if (!state.down) return false;
  state.down = false;
  const int x = static_cast<int>(static_cast<short>(LOWORD(lParam)));
  const int y = static_cast<int>(static_cast<short>(HIWORD(lParam)));
  const int dx = x > state.x ? x - state.x : state.x - x;
  const int dy = y > state.y ? y - state.y : state.y - y;
  return dx <= kMouseClickSlopPixels && dy <= kMouseClickSlopPixels
    && GetTickCount64() - state.ms <= kMouseClickMaxMs;
}

void updatePopoutWindowTopmost() {
  tf2::native::popout::updateTopmost(g_popout);
}

void updatePopoutWindowTitle() {
  if (!g_popout.window || !IsWindow(g_popout.window)) return;
  const auto mode = g_pane1CameraMode.mode();
  std::string playerName;
  if (mode != tf2::native::CameraMode::FreeLook) {
    const std::int32_t target = g_pane1Director.targetIndex();
    for (const auto& row : g_workspacePlayerRows) {
      if (row.entity == target && !row.name.empty()) {
        playerName = row.name;
        break;
      }
    }
  }
  tf2::native::popout::updateTitle(g_popout, tf2::native::uiEnglish(), mode, playerName);
}

void closePopoutWindow(bool keepSplitState) {
  tf2::native::popout::closeWindow(
    g_popout, g_freeCamLock,
    []() { if (g_renderer) g_renderer->detachPopoutWindow(); },
    &releaseFreeCamMouseLock,
    g_paneSplit, g_activePane, keepSplitState);
}

LRESULT CALLBACK popoutWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
  static const tf2::native::PopoutMessageCallbacks kCallbacks{
    [](float dx, float dy) {
      g_rawFreeLookActive = true;
      g_freeCameraDampedLook.addDelta(dx, dy);
    },
    [](unsigned w, unsigned h) {
      if (g_renderer) g_renderer->resizePopoutWindow(w, h);
    },
    []() {
      closePopoutWindow(false);
      if (g_productWindow && IsWindow(g_productWindow)) InvalidateRect(g_productWindow, nullptr, FALSE);
    },
    [](HWND wnd) {
      if (g_pane1CameraMode.spacePress(static_cast<std::uint32_t>(GetTickCount()))) {
        const auto nextMode = g_pane1CameraMode.mode();
        if (nextMode != tf2::native::CameraMode::FirstPerson && g_renderer) {
          g_renderer->clearPaneCameraDemoView(1u);
          g_pane1ModeApplied = nextMode;
        }
        if (nextMode != tf2::native::CameraMode::FreeLook && g_freeCamLock.isLockedOn(wnd)) {
          releaseFreeCamMouseLock(wnd);
        }
        if (nextMode == tf2::native::CameraMode::FreeLook && !g_pane1FreeCamera.valid && g_renderer) {
          g_pane1FreeCamera.valid = g_renderer->cameraPoseMapWorld(
            g_pane1FreeCamera.eye, g_pane1FreeCamera.pitch, g_pane1FreeCamera.yaw);
        }
        updatePopoutWindowTitle();
      }
    },
    []() {
      const bool nextPaused = !g_playback.paused;
      tf2::native::PlaybackRequest request;
      request.kind = tf2::native::PlaybackRequestKind::SetPaused;
      request.paused = nextPaused;
      request.source = "popout-key";
      applyPlaybackRequest(request);
      g_pauseKey.paused = nextPaused;
      g_cameraDirector.setPaused(nextPaused);
    },
    [](WPARAM key) -> bool {
      if (!g_keybindsLoaded || !g_playback.enabled) return false;
      const auto action = hudActionForKey(key);
      const bool inFreeLook = g_pane1CameraMode.mode() == tf2::native::CameraMode::FreeLook;
      const bool isWasd = key == 'W' || key == 'A' || key == 'S' || key == 'D';
      if (action.rfind("playback.", 0) != 0 || (inFreeLook && isWasd)) return false;
      constexpr double speeds[] = {0.25, 0.5, 1.0, 2.0, 4.0};
      double speed = 1.0;
      if (action == "playback.slower") {
        const auto lower = std::lower_bound(std::begin(speeds), std::end(speeds), g_playback.speed);
        speed = lower == std::begin(speeds) ? speeds[4] : *std::prev(lower);
      } else if (action == "playback.faster") {
        const auto upper = std::upper_bound(std::begin(speeds), std::end(speeds), g_playback.speed);
        speed = upper == std::end(speeds) ? speeds[0] : *upper;
      }
      tf2::native::PlaybackRequest request;
      request.kind = tf2::native::PlaybackRequestKind::SetSpeed;
      request.speed = speed;
      request.source = "popout-shortcut";
      applyPlaybackRequest(request);
      return true;
    },
    []() { return g_pane1CameraMode.mode(); },
    []() { return g_playback.enabled; },
    []() { return g_rawFreeLookActive; },
    []() { return g_workspaceFreeDrag; },
    &releaseFreeCamMouseLock,
    &suspendFreeCamMouseLockForAlt,
    &resumeFreeCamMouseLockAfterAlt,
    [](HWND wnd) {
      if (!g_pane1FreeCamera.valid && g_renderer) {
        g_pane1FreeCamera.valid = g_renderer->cameraPoseMapWorld(
          g_pane1FreeCamera.eye, g_pane1FreeCamera.pitch, g_pane1FreeCamera.yaw);
      }
      engageFreeCamMouseLock(wnd, 1u);
    },
    [](float dx, float dy) {
      tf2::native::applyFreeCameraDrag(g_pane1FreeCamera.pitch, g_pane1FreeCamera.yaw, dx, dy);
    },
    [](float dx, float dy) {
      if (g_renderer) g_renderer->orbitPaneCamera(1u, dx, dy);
    },
    [](int button, LPARAM lp) { mouseClickBegin(button, lp); },
    [](int button, LPARAM lp) { return mouseClickEnd(button, lp); },
    [](int delta) {
      followQueuePush(delta > 0 ? tf2::native::FollowAction::Next : tf2::native::FollowAction::Prev, -1, 1);
    },
  };
  return tf2::native::popout::handleWindowMessage(g_popout, g_freeCamLock, hwnd, message, wParam, lParam, kCallbacks);
}

bool openPopoutWindow(HWND owner) {
  if (!g_renderer) return false;
  if (!tf2::native::popout::openWindow(g_popout, owner, tf2::native::uiEnglish(), &popoutWindowProc,
        [](HWND wnd) { return g_renderer && g_renderer->attachPopoutWindow(wnd); })) {
    return false;
  }
  g_paneSplit = true;
  g_activePane = 0;
  if (g_pane1CameraMode.mode() == tf2::native::CameraMode::FreeLook && !g_pane1FreeCamera.valid) {
    g_pane1FreeCamera.valid = g_renderer->cameraPoseMapWorld(
      g_pane1FreeCamera.eye, g_pane1FreeCamera.pitch, g_pane1FreeCamera.yaw);
  }
  tf2::native::applyWindowThemeChrome(g_popout.window, tf2::native::uiTheme());
  updatePopoutWindowTitle();
  return true;
}

void openSplitModeMenu(HWND owner) {
  const auto cmd = tf2::native::popout::showSplitModeMenu(
    owner, tf2::native::uiEnglish(), g_paneSplit, g_popout.active, g_popout.topmost);
  if (cmd == tf2::native::SplitMenuCommand::Popout) {
    openPopoutWindow(owner);
  } else if (cmd == tf2::native::SplitMenuCommand::InlineSplit) {
    closePopoutWindow(true);
    g_paneSplit = true;
    g_popout.active = false;
    if (g_renderer) g_renderer->setPaneLayout(tf2::native::PaneLayout::Split);
  } else if (cmd == tf2::native::SplitMenuCommand::Close) {
    closePopoutWindow(false);
  } else if (cmd == tf2::native::SplitMenuCommand::ToggleTopmost) {
    g_popout.topmost = !g_popout.topmost;
    updatePopoutWindowTopmost();
  }
}

LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
  // §17.4: a left press starts the free camera drag for the pane it selected. In
  // a single-pane window that is pane 0 and the mode test is g_cameraMode's --
  // exactly the condition the WM_LBUTTONDOWN case used before the split
  // workspace existed. In a split window a free-look pane 0 can no longer
  // swallow a press meant for pane 1: the pane is a parameter, its pose is its
  // own, and its mode is g_pane1CameraMode's.
  auto beginFreeCameraDrag = [&](std::uint32_t pane) {
    const bool fullscreenFreeLook = windowFullscreen() && g_playback.enabled
      && pane == g_activePane && g_cameraMode.mode() == tf2::native::CameraMode::FreeLook;
    if (!g_workspaceCameraEnabled && !fullscreenFreeLook) return false;
    if (fullscreenFreeLook && !g_paneSplit) {
      if (!g_workspaceFreeCamera.valid) {
        g_workspaceFreeCamera.valid = g_renderer && g_renderer->cameraPoseMapWorld(
          g_workspaceFreeCamera.eye, g_workspaceFreeCamera.pitch, g_workspaceFreeCamera.yaw);
      }
      if (!g_workspaceFreeCamera.valid) return false;
      g_lastMouse = {static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
      if (GetForegroundWindow() == window) {
        engageFreeCamMouseLock(window, 0);
      } else {
        g_workspaceFreeDrag = true;
        g_freeCamLock.dragPane = 0;
        g_rawFreeLookActive = false;
        g_freeCameraDampedLook.reset();
        SetCapture(window);
      }
      return true;
    }
    if (!g_workspaceCameraEnabled) return false;
    if (pane == 1u) {
      if (!g_paneSplit || !g_renderer
          || g_pane1CameraMode.mode() != tf2::native::CameraMode::FreeLook) {
        return false;
      }
      if (!g_pane1FreeCamera.valid) {
        g_pane1FreeCamera.valid = g_renderer->cameraPoseMapWorld(
          g_pane1FreeCamera.eye, g_pane1FreeCamera.pitch, g_pane1FreeCamera.yaw);
      }
      if (!g_pane1FreeCamera.valid) return false;
    } else if (g_cameraMode.mode() != tf2::native::CameraMode::FreeLook) {
      return false;
    }
    g_lastMouse = {static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
    if (GetForegroundWindow() == window && !g_textFieldFocused) {
      engageFreeCamMouseLock(window, pane);
    } else {
      g_workspaceFreeDrag = true;
      g_freeCamLock.dragPane = pane;
      g_rawFreeLookActive = false;
      g_freeCameraDampedLook.reset();
      SetCapture(window);
    }
    return true;
  };
  // D2D step 2: the startup shell owns mouse/keyboard input only while the
  // controller is not in the player screen. In every other mode the runtime is
  // disabled and this returns false without touching the existing routing.
  if (message == WM_KILLFOCUS || (message == WM_ACTIVATEAPP && wParam == FALSE)) {
    releaseFreeCamMouseLock(window);
    g_orbiting = false;
    g_workspaceSplitDrag = false;
  }
  if (g_workspaceSplitDrag && message == WM_LBUTTONUP) {
    g_workspaceSplitDrag = false;
    if (GetCapture() == window) ReleaseCapture();
    return 0;
  }
  auto activateSplitPaneAtClientPoint = [&](int clientX, int clientY, const char* source) {
    if (!g_paneSplit || g_popout.active || !g_renderer || g_workspaceSplitDrag || g_workspaceFreeDrag
        || g_orbiting || g_freeCamLock.fullscreenCapture) {
      return;
    }
    int resolved = -1;
    if (!windowFullscreen() && g_d2dRuntime.stage() == tf2::native::ShellStage::Workspace) {
      RECT client{};
      if (!GetClientRect(window, &client) || client.right <= 0 || client.bottom <= 0) return;
      const auto layout = tf2::native::computeWorkspaceLayout(
        static_cast<unsigned>(client.right), static_cast<unsigned>(client.bottom),
        static_cast<float>(GetDpiForWindow(window)) / 96.0f, !g_launcherImport.skipAnalysis,
        g_d2dRuntime.workspacePlayerPanelWidth());
      const float fx = static_cast<float>(clientX);
      const float fy = static_cast<float>(clientY);
      if (!layout.viewport.contains(fx, fy)) return;
      if (g_renderer->paneLayout() == tf2::native::PaneLayout::Pip) {
        const auto& pip = g_renderer->paneBoundary().panes[1];
        const bool inPip = pip.width > 0 && pip.height > 0
          && clientX >= static_cast<int>(pip.x)
          && clientX < static_cast<int>(pip.x + pip.width)
          && clientY >= static_cast<int>(pip.y)
          && clientY < static_cast<int>(pip.y + pip.height);
        resolved = inPip ? 1 : 0;
      } else {
        resolved = tf2::native::splitPaneAtViewportX(
          fx, layout.viewport.x, layout.viewport.w, g_workspaceSplitFraction);
      }
    } else {
      RECT client{};
      if (!GetClientRect(window, &client) || client.right <= 0 || client.bottom <= 0) return;
      if (clientX < 0 || clientX >= client.right || clientY < 0 || clientY >= client.bottom) return;
      if (g_renderer->paneLayout() == tf2::native::PaneLayout::Pip) {
        const auto& pip = g_renderer->paneBoundary().panes[1];
        const bool inPip = pip.width > 0 && pip.height > 0
          && clientX >= static_cast<int>(pip.x)
          && clientX < static_cast<int>(pip.x + pip.width)
          && clientY >= static_cast<int>(pip.y)
          && clientY < static_cast<int>(pip.y + pip.height);
        resolved = inPip ? 1 : 0;
      } else {
        resolved = tf2::native::paneForClientX(
          clientX, static_cast<int>(client.right), tf2::native::kPaneMaxPanes);
      }
    }
    if (resolved >= 0 && g_activePane != static_cast<std::uint32_t>(resolved)) {
      g_activePane = static_cast<std::uint32_t>(resolved);
      traceFmt("paneActivate: pane=%d x=%d y=%d active=%u source=%s",
        resolved, clientX, clientY, g_activePane, source ? source : "-");
    }
  };
  if (!windowFullscreen() && g_paneSplit && !g_popout.active && g_renderer
      && g_renderer->paneLayout() == tf2::native::PaneLayout::Split
      && g_d2dRuntime.stage() == tf2::native::ShellStage::Workspace
      && !(g_freeCamLock.locked && !g_freeCamLock.altSuspended)
      && (message == WM_MOUSEMOVE || message == WM_LBUTTONDOWN)) {
    RECT client{};
    if (GetClientRect(window, &client)) {
      const auto layout = tf2::native::computeWorkspaceLayout(
        static_cast<unsigned>(client.right), static_cast<unsigned>(client.bottom),
        static_cast<float>(GetDpiForWindow(window)) / 96.0f, !g_launcherImport.skipAnalysis,
        g_d2dRuntime.workspacePlayerPanelWidth());
      const float x = static_cast<float>(static_cast<short>(LOWORD(lParam)));
      const float y = static_cast<float>(static_cast<short>(HIWORD(lParam)));
      if (layout.viewport.valid()) {
        if (g_workspaceSplitDrag) {
          g_workspaceSplitFraction = std::clamp(
            (x - layout.viewport.x) / layout.viewport.w, 0.2f, 0.8f);
          return 0;
        }
        const float divider = tf2::native::splitPaneDividerX(
          layout.viewport.x, layout.viewport.w, g_workspaceSplitFraction);
        if (layout.viewport.contains(x, y) && std::abs(x - divider) <= 6.0f * layout.scale) {
          SetCursor(LoadCursorW(nullptr, IDC_SIZEWE));
          if (message == WM_LBUTTONDOWN) {
            g_workspaceSplitDrag = true;
            SetCapture(window);
          }
          return 0;
        }
        if (layout.viewport.contains(x, y)) {
          // §17.4: hovering or clicking either pane selects it immediately so
          // wheel, orbit, WASD, and left/right click match pane 0 behaviour;
          // only consume WM_LBUTTONDOWN when free-camera drag actually starts.
          const int hitPane = tf2::native::splitPaneAtViewportX(
            x, layout.viewport.x, layout.viewport.w, g_workspaceSplitFraction);
          if (hitPane >= 0) g_activePane = static_cast<std::uint32_t>(hitPane);
          const bool altHeldNow = (GetKeyState(VK_MENU) & 0x8000) != 0;
          if (message == WM_LBUTTONDOWN && !altHeldNow && beginFreeCameraDrag(g_activePane)) {
            return 0;
          }
        }
      }
    }
  }
  if (g_d2dRuntime.enabled() && windowFullscreen()
      && (message == WM_KEYDOWN || message == WM_SYSKEYDOWN)
      && (lParam & (1u << 30)) == 0u && hudActionForKey(wParam) == "ui.matchStats") {
    if (g_d2dRuntime.toggleMatchStats(window)) return 0;
  }
  const auto activePaneCameraMode = [&]() {
    return (g_paneSplit && g_activePane == 1u) ? g_pane1CameraMode.mode() : g_cameraMode.mode();
  };
  if (windowFullscreen() && message == WM_LBUTTONDOWN && g_playback.enabled
      && activePaneCameraMode() == tf2::native::CameraMode::FreeLook
      && !(g_freeCamLock.locked && !g_freeCamLock.altSuspended)
      && beginFreeCameraDrag(g_paneSplit ? g_activePane : 0u)) return 0;
  const bool freeCamOwnsMouse = g_freeCamLock.locked && !g_freeCamLock.altSuspended;
  const bool releaseFreeDrag = g_workspaceFreeDrag && !g_freeCamLock.locked && message == WM_LBUTTONUP;
  const bool skipD2dForFreeLookMouse = freeCamOwnsMouse
    && (message == WM_MOUSEMOVE || message == WM_LBUTTONDOWN || message == WM_LBUTTONUP
        || message == WM_RBUTTONDOWN || message == WM_RBUTTONUP || message == WM_MOUSEWHEEL);
  if (!releaseFreeDrag && !skipD2dForFreeLookMouse && !windowFullscreen()
      && g_d2dRuntime.handleMessage(window, message, wParam, lParam)) return 0;
  if (!windowFullscreen() && g_d2dRuntime.enabled()
      && g_d2dRuntime.stage() == tf2::native::ShellStage::Workspace
      && (message == WM_LBUTTONDOWN || message == WM_LBUTTONUP
          || message == WM_LBUTTONDBLCLK || message == WM_RBUTTONDOWN
          || message == WM_RBUTTONUP || message == WM_RBUTTONDBLCLK
          || message == WM_MOUSEWHEEL)) {
    RECT client{};
    if (GetClientRect(window, &client) && client.right > 0 && client.bottom > 0) {
      const auto layout = tf2::native::computeWorkspaceLayout(
        static_cast<unsigned>(client.right), static_cast<unsigned>(client.bottom),
        static_cast<float>(GetDpiForWindow(window)) / 96.0f, !g_launcherImport.skipAnalysis,
        g_d2dRuntime.workspacePlayerPanelWidth());
      POINT point{static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
      if (message == WM_MOUSEWHEEL) ScreenToClient(window, &point);
      const bool capturedRelease = (message == WM_RBUTTONUP || message == WM_LBUTTONUP)
        && GetCapture() == window;
      if (layout.viewport.valid() && !capturedRelease
          && !layout.viewport.contains(static_cast<float>(point.x), static_cast<float>(point.y))) {
        return 0;
      }
    }
  }
  switch (message) {
  case WM_INPUT: {
    if ((!g_workspaceFreeDrag && !g_freeCamLock.fullscreenCapture && !g_freeCamLock.locked) || g_freeCamLock.altSuspended) {
      return DefWindowProcW(window, message, wParam, lParam);
    }
    UINT rawSize = 0;
    if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lParam), RID_INPUT, nullptr, &rawSize,
          sizeof(RAWINPUTHEADER)) != 0 || rawSize == 0 || rawSize > 256u) {
      return DefWindowProcW(window, message, wParam, lParam);
    }
    std::uint8_t rawBuf[256]{};
    if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lParam), RID_INPUT, rawBuf, &rawSize,
          sizeof(RAWINPUTHEADER)) == rawSize) {
      const auto* raw = reinterpret_cast<const RAWINPUT*>(rawBuf);
      if (raw->header.dwType == RIM_TYPEMOUSE
          && (raw->data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) == 0
          && (raw->data.mouse.lLastX != 0 || raw->data.mouse.lLastY != 0)) {
        g_rawFreeLookActive = true;
        g_freeCameraDampedLook.addDelta(static_cast<float>(raw->data.mouse.lLastX),
          static_cast<float>(raw->data.mouse.lLastY));
      }
    }
    return DefWindowProcW(window, message, wParam, lParam);
  }
  case WM_SIZE:
    if (g_renderer) g_renderer->resize(LOWORD(lParam), HIWORD(lParam));
    applyUiLayout(window);
    // T54: the logs panel is docked to the right edge and follows the same
    // client rect; it is laid out after the controls so the demo's minimum
    // width is what the planner measured, not what an earlier size allowed.
    tf2::native::logsPanelLayout(window);
    return 0;
  case WM_DPICHANGED: {
    // Per-monitor v2: the system suggests a new window rect scaled for the
    // new dpi; taking it and re-laying the controls keeps both the render
    // surface and the text rows proportional on a mixed-dpi desktop.
    // ...unless the size was pinned with --window-size: then the suggested rect is
    // exactly what has to be refused, because every frame a gate hashes was
    // promised at the pinned size. The reading below says which of the two
    // happened, so "the frame changed shape" is never a silent event.
    if (windowFullscreen()) {
      // S1: a fullscreen window keeps covering its monitor. The suggested rect
      // is a windowed rect for the new dpi and would shrink it back to a frame.
      fullscreenRefit(window, "dpi-changed");
    } else if (lParam && !g_windowSizePinned) {
      const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
      SetWindowPos(window, nullptr, suggested->left, suggested->top,
        suggested->right - suggested->left, suggested->bottom - suggested->top,
        SWP_NOZORDER | SWP_NOACTIVATE);
    }
    applyUiLayout(window);
    tf2::native::logsPanelLayout(window);
    {
      RECT dpiClient{};
      GetClientRect(window, &dpiClient);
      traceFmt("window: dpi-changed dpi=%u pinned=%d client=%ldx%ld",
        GetDpiForWindow(window), g_windowSizePinned ? 1 : 0,
        dpiClient.right, dpiClient.bottom);
    }
    return 0;
  }
  case WM_LBUTTONDOWN:
  case WM_LBUTTONUP:
    if (g_freeCamLock.locked && !g_freeCamLock.altSuspended) {
      return 0;
    }
    if (g_freeCamLock.fullscreenCapture) return 0;
    if (g_workspaceFreeDrag && message == WM_LBUTTONUP) {
      WorkspaceCameraPose& endCamera =
        (g_paneSplit && g_freeCamLock.dragPane == 1u) ? g_pane1FreeCamera : g_workspaceFreeCamera;
      g_freeCameraDampedLook.step(endCamera.pitch, endCamera.yaw, 1.0f, false);
      g_workspaceFreeDrag = false;
      g_rawFreeLookActive = false;
      if (GetCapture() == window) ReleaseCapture();
      return 0;
    }
    if (message == WM_LBUTTONDOWN && g_playback.enabled) {
      const int bhX = static_cast<int>(static_cast<short>(LOWORD(lParam)));
      const int bhY = static_cast<int>(static_cast<short>(HIWORD(lParam)));
      std::int32_t bhEntity =
        tf2::native::main_internal::hudBroadcastHitTestPlayer(bhX, bhY);
      if (bhEntity < 1) {
        bhEntity = tf2::native::main_internal::hudKillfeedHitTestPlayer(bhX, bhY, false);
      }
      if (bhEntity >= 1) {
        g_shellBarClickConsumed = true;
        if (g_paneSplit && g_activePane == 1u) {
          g_pane1PendingPick = bhEntity;
          if (g_pane1CameraMode.mode() == tf2::native::CameraMode::FreeLook) {
            g_pane1CameraMode.setMode(tf2::native::CameraMode::FirstPerson);
          }
        } else {
          if (g_recordingClassification.kind == tf2::native::DemoRecordingKind::Pov
              && g_recordingClassification.recorderEntityIndex > 0
              && bhEntity == g_recordingClassification.recorderEntityIndex) {
            followQueuePush(tf2::native::FollowAction::BackToPov, -1, 0);
          } else {
            g_followPendingEntity = bhEntity;
            g_spectateManualTarget = bhEntity;
            g_povDesiredTargetEntity = bhEntity;
            if (g_workspaceCameraEnabled) {
              g_workspaceFollowOverride = true;
              g_workspaceDeathCamera.valid = false;
              if (g_cameraMode.mode() == tf2::native::CameraMode::FreeLook) {
                g_cameraMode.setMode(tf2::native::CameraMode::FirstPerson);
              }
            }
          }
        }
        InvalidateRect(window, nullptr, FALSE);
        return 0;
      }
    }
    if (message == WM_LBUTTONDOWN
        && g_d2dRuntime.stage() == tf2::native::ShellStage::Workspace
        && beginFreeCameraDrag(g_paneSplit ? g_activePane : 0u)) {
      return 0;
    }
    // T54: the panel's splitter. Consumed only when the press landed on the
    // splitter, so ordinary left clicks still reach the default procedure.
    if (tf2::native::logsPanelMouse(window, message, wParam, lParam)) return 0;
    if (message == WM_LBUTTONUP && g_shellBarClickConsumed) {
      g_shellBarClickConsumed = false;
      return 0;
    }
    if (message == WM_LBUTTONDOWN) {
      const int fsClickX = static_cast<int>(static_cast<short>(LOWORD(lParam)));
      const int fsClickY = static_cast<int>(static_cast<short>(HIWORD(lParam)));
      const auto fsHit = tf2::native::main_internal::hitTestUiShellFullscreen(fsClickX, fsClickY, g_playback.endTick);
      if (fsHit.kind != tf2::native::UiShellFullscreenHitKind::None) {
        g_shellBarClickConsumed = true;
        tf2::native::main_internal::notifyUiShellFullscreenMouseMove(fsClickX, fsClickY);
        const char* kindName = "none";
        std::int32_t traceTick = g_playback.tick;
        switch (fsHit.kind) {
          case tf2::native::UiShellFullscreenHitKind::ExitFullscreen:
            kindName = "exit-fullscreen";
            tf2::native::main_internal::toggleProductFullscreen("overlay-button");
            break;
          case tf2::native::UiShellFullscreenHitKind::PlayPause:
            kindName = "play-pause";
            dispatchUiShellCommand(window, tf2::native::kMenuPlayPause);
            break;
          case tf2::native::UiShellFullscreenHitKind::StepBack:
            kindName = "step-back";
            dispatchUiShellCommand(window, tf2::native::kMenuPlayStepBack);
            break;
          case tf2::native::UiShellFullscreenHitKind::StepForward:
            kindName = "step-forward";
            dispatchUiShellCommand(window, tf2::native::kMenuPlayStepForward);
            break;
          case tf2::native::UiShellFullscreenHitKind::Slower:
            kindName = "slower";
            dispatchUiShellCommand(window, tf2::native::kMenuPlaySlower);
            break;
          case tf2::native::UiShellFullscreenHitKind::Faster:
            kindName = "faster";
            dispatchUiShellCommand(window, tf2::native::kMenuPlayFaster);
            break;
          default:
            break;
        }
        traceFmt("ui: shell fullscreen-bar click kind=%s x=%d y=%d tick=%d",
          kindName, fsClickX, fsClickY, static_cast<int>(traceTick));
        return 0;
      }
    }
    // A3b (section 9 line 238): a left press on the match timeline is a seek, and on the
    // per-tick row it is a seek to THAT tick. Checked before the pane and player-click
    // logic so a press on the strip scrubs instead of switching the watched player, and
    // only on the PRESS: the transport already pauses on a scrub, and acting on the
    // release as well would make one click two requests.
    if (message == WM_LBUTTONDOWN && g_playback.enabled) {
      const int clickX = static_cast<int>(static_cast<short>(LOWORD(lParam)));
      const int clickY = static_cast<int>(static_cast<short>(HIWORD(lParam)));
      // A5 (section 9.2, 逐条复查): the banner's five buttons are pressed before the strip
      // is asked, because they sit above it. A button is consumed here; the strip's own hit
      // test then never sees a press that belonged to the review.
      if (g_timelineReview.active()) {
        const int reviewButton = tf2::native::main_internal::hudTimelineReviewButtonAt(clickX,
            clickY);
        if (reviewButton >= 0 && reviewButton < tf2::native::kTimelineReviewButtonCount) {
          switch (reviewButton) {
            case 0:
              g_timelineReview.step(-1);
              break;
            case 1:
              g_timelineReview.replay();
              break;
            case 2:
              g_timelineReview.step(1);
              break;
            case 3:
              g_timelineReview.toggleAuto();
              break;
            case 4:
            default: {
              const std::int32_t restoreTick = g_timelineReview.restoreTick();
              g_timelineReview.stop();
              traceFmt("review: active=0 reason=button-exit restoreServerTick=%d items=%zu",
                       restoreTick, g_timelineReview.itemCount());
              break;
            }
          }
          traceFmt("review: button=%d x=%d y=%d index=%d phase=%s auto=%d", reviewButton, clickX,
                   clickY, g_timelineReview.view().index,
                   tf2::native::timelineReviewPhaseName(g_timelineReview.view().phase),
                   g_timelineReview.view().autoNext ? 1 : 0);
          return 0;
        }
      }
      std::int32_t scrubTick = -1;
      if (tf2::native::main_internal::hudTimelineHitTest(clickX, clickY, scrubTick)) {
        tf2::native::PlaybackRequest request;
        request.kind = tf2::native::PlaybackRequestKind::JumpTicks;
        request.tick = scrubTick;
        request.source = "hud-timeline";
        request.textFieldFocused = g_textFieldFocused;
        applyPlaybackRequest(request);
        traceFmt("timeline: click x=%d y=%d tick=%d source=hud-timeline", clickX, clickY,
                 scrubTick);
        return 0;
      }
    }
    // U4 step 3: select whichever pane the press landed in before handling
    // click-to-switch-player, without overwriting the workspace divider's
    // active-pane decision above or swallowing First/ThirdPerson clicks.
    if (message == WM_LBUTTONDOWN && g_paneSplit
        && (windowFullscreen() || g_d2dRuntime.stage() != tf2::native::ShellStage::Workspace)) {
      activateSplitPaneAtClientPoint(
        static_cast<int>(static_cast<short>(LOWORD(lParam))),
        static_cast<int>(static_cast<short>(HIWORD(lParam))), "mouse");
    }
    // I1: a left CLICK (press and release within kMouseClickSlopPixels and
    // kMouseClickMaxMs) watches the next player. Decided on the release, so a press
    // that turns into a drag -- or the map overview's future pen -- never switches.
    if (message == WM_LBUTTONDOWN) {
      mouseClickBegin(0, lParam);
    } else if (mouseClickEnd(0, lParam)) {
      requestPlayerSwitch(true, "mouse-left", nullptr);
    }
    return DefWindowProcW(window, message, wParam, lParam);
  case WM_CAPTURECHANGED:
    g_workspaceSplitDrag = false;
    g_orbiting = false;
    if (!g_freeCamLock.altSuspended && reinterpret_cast<HWND>(lParam) != window) {
      if (g_freeCamLock.locked || g_freeCamLock.fullscreenCapture) {
        releaseFreeCamMouseLock(window);
      } else {
        g_workspaceFreeDrag = false;
        g_freeCamLock.dragPane = 0;
        g_rawFreeLookActive = false;
        g_freeCameraDampedLook.reset();
      }
    }
    return 0;
  case WM_RBUTTONDOWN: {
    if (g_freeCamLock.locked && !g_freeCamLock.altSuspended) return 0;
    const int clickX = static_cast<int>(static_cast<short>(LOWORD(lParam)));
    const int clickY = static_cast<int>(static_cast<short>(HIWORD(lParam)));
    if (g_playback.enabled) {
      const std::int32_t kfVictim =
        tf2::native::main_internal::hudKillfeedHitTestPlayer(clickX, clickY, true);
      if (kfVictim >= 1) {
        if (g_paneSplit && g_activePane == 1u) {
          g_pane1PendingPick = kfVictim;
          if (g_pane1CameraMode.mode() == tf2::native::CameraMode::FreeLook) {
            g_pane1CameraMode.setMode(tf2::native::CameraMode::FirstPerson);
          }
        } else {
          if (g_recordingClassification.kind == tf2::native::DemoRecordingKind::Pov
              && g_recordingClassification.recorderEntityIndex > 0
              && kfVictim == g_recordingClassification.recorderEntityIndex) {
            followQueuePush(tf2::native::FollowAction::BackToPov, -1, 0);
          } else {
            g_followPendingEntity = kfVictim;
            g_spectateManualTarget = kfVictim;
            g_povDesiredTargetEntity = kfVictim;
            if (g_workspaceCameraEnabled) {
              g_workspaceFollowOverride = true;
              g_workspaceDeathCamera.valid = false;
              if (g_cameraMode.mode() == tf2::native::CameraMode::FreeLook) {
                g_cameraMode.setMode(tf2::native::CameraMode::FirstPerson);
              }
            }
          }
        }
        return 0;
      }
    }
    activateSplitPaneAtClientPoint(clickX, clickY, "mouse-right");
    g_orbiting = true;
    g_lastMouse = POINT{clickX, clickY};
    SetCapture(window);
    mouseClickBegin(1, lParam);
    return 0;
  }
  case WM_RBUTTONUP:
    if (g_freeCamLock.locked && !g_freeCamLock.altSuspended) return 0;
    g_orbiting = false;
    if (GetCapture() == window) ReleaseCapture();
    // I1: the right button still orbits when DRAGGED; a right CLICK watches the
    // previous player. In free-look the click is refused (requestPlayerSwitch), so
    // the free camera's orbit drag is unaffected there.
    if (mouseClickEnd(1, lParam)) requestPlayerSwitch(false, "mouse-right", nullptr);
    return 0;
  case WM_MOUSEMOVE:
    // UI shell: the player-column splitter drags with the mouse, and a drag only
    // owns the pointer if every move reaches it. The shell consumes its own
    // splitter drag and the resize cursor over the splitter; every other move
    // falls through to the camera code below.
    if (!skipD2dForFreeLookMouse && !windowFullscreen()
        && g_d2dRuntime.handleMessage(window, message, wParam, lParam)) return 0;
    activateSplitPaneAtClientPoint(
      static_cast<int>(static_cast<short>(LOWORD(lParam))),
      static_cast<int>(static_cast<short>(HIWORD(lParam))), "hover");
    if (g_workspaceFreeDrag && !g_freeCamLock.altSuspended) {
      const POINT current{static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
      // §17.4: when WM_INPUT delivers relative mouse motion, Raw Input owns the
      // free-look deltas (preventing screen-edge clamping & DPI drift); synthetic
      // probes that only post WM_MOUSEMOVE still fall through here cleanly.
      if (!g_rawFreeLookActive) {
        WorkspaceCameraPose& dragCamera =
          (g_paneSplit && g_freeCamLock.dragPane == 1u) ? g_pane1FreeCamera : g_workspaceFreeCamera;
        tf2::native::applyFreeCameraDrag(dragCamera.pitch, dragCamera.yaw,
          static_cast<float>(current.x - g_lastMouse.x),
          static_cast<float>(current.y - g_lastMouse.y));
      }
      g_lastMouse = current;
      return 0;
    }
    if (windowFullscreen() && g_playback.enabled
        && activePaneCameraMode() == tf2::native::CameraMode::FreeLook) {
      tf2::native::main_internal::notifyUiShellFullscreenMouseMove(
        static_cast<int>(static_cast<short>(LOWORD(lParam))),
        static_cast<int>(static_cast<short>(HIWORD(lParam))));
      return 0;
    }
    // T54: a splitter drag owns the mouse until the button comes up.
    if (tf2::native::logsPanelMouse(window, message, wParam, lParam)) return 0;
    tf2::native::main_internal::notifyUiShellFullscreenMouseMove(
      static_cast<int>(static_cast<short>(LOWORD(lParam))),
      static_cast<int>(static_cast<short>(HIWORD(lParam))));
    if (g_orbiting && g_renderer) {
      const POINT current{static_cast<int>(static_cast<short>(LOWORD(lParam))), static_cast<int>(static_cast<short>(HIWORD(lParam)))};
      const float deltaX = static_cast<float>(current.x - g_lastMouse.x);
      const float deltaY = static_cast<float>(current.y - g_lastMouse.y);
      // U4 step 3: the drag belongs to the pane the left press selected. A single
      // pane has exactly the old path, because g_paneSplit is false there.
      if (g_paneSplit && g_activePane == 1u) {
        g_renderer->orbitPaneCamera(1u, deltaX, deltaY);
      } else if (g_workspaceCameraEnabled
                 && g_cameraMode.mode() == tf2::native::CameraMode::ThirdPerson) {
        constexpr float degreesPerPixel = 0.45836624f;
        g_workspaceChaseYawOffset = std::remainder(
          g_workspaceChaseYawOffset - deltaX * degreesPerPixel, 360.0f);
        g_workspaceChasePitch = std::clamp(
          g_workspaceChasePitch + deltaY * degreesPerPixel, -75.0f, 75.0f);
      } else {
        g_renderer->orbitCamera(deltaX, deltaY);
      }
      g_lastMouse = current;
    }
    return 0;
  case WM_MOUSEWHEEL: {
    POINT wheelPoint{static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
    ScreenToClient(window, &wheelPoint);
    activateSplitPaneAtClientPoint(wheelPoint.x, wheelPoint.y, "wheel");
    if (g_renderer) {
      const float wheelSteps = static_cast<float>(GET_WHEEL_DELTA_WPARAM(wParam)) / static_cast<float>(WHEEL_DELTA);
      const bool activePaneFreeLook = (g_paneSplit && g_activePane == 1u)
        ? (g_pane1CameraMode.mode() == tf2::native::CameraMode::FreeLook)
        : (g_cameraMode.mode() == tf2::native::CameraMode::FreeLook);
      if (activePaneFreeLook) {
        const float factor = wheelSteps > 0.0f ? 1.15f : (1.0f / 1.15f);
        g_freeCameraSpeedScale = std::clamp(g_freeCameraSpeedScale * factor, 0.10f, 8.0f);
        return 0;
      }
      // U4 step 3: the wheel zooms the selected pane, like the drag orbits it.
      if (g_paneSplit && g_activePane == 1u) {
        g_renderer->zoomPaneCamera(1u, wheelSteps);
      } else {
        g_renderer->zoomCamera(wheelSteps);
      }
    }
    return 0;
  }
  case WM_DROPFILES: {
    const HDROP drop = reinterpret_cast<HDROP>(wParam);
    std::wstring droppedPath;
    if (g_nativeUi) {
      const UINT needed = DragQueryFileW(drop, 0, nullptr, 0);
      if (needed > 0 && needed < 32768u) {
        droppedPath.resize(static_cast<std::size_t>(needed) + 1u);
        const UINT copied = DragQueryFileW(drop, 0, droppedPath.data(), static_cast<UINT>(droppedPath.size()));
        if (copied > 0 && copied <= needed) {
          droppedPath.resize(copied);
        } else {
          droppedPath.clear();
        }
      }
    }
    DragFinish(drop);
    if (g_nativeUi && !droppedPath.empty()) {
      if (g_d2dShellMode) {
        (void)d2dOpenDemoPath(std::filesystem::path(std::move(droppedPath)));
        return 0;
      }
      const bool accepted = g_nativeUi->dropDemo(std::filesystem::path(std::move(droppedPath)));
      const auto state = g_nativeUi->snapshot();
      std::wstring title = L"TF2 Demo Player - ";
      title += std::wstring(state.error.begin(), state.error.end());
      if (accepted) title = L"TF2 Demo Player - import review: "
        + std::wstring(state.mapName.begin(), state.mapName.end());
      SetWindowTextW(window, title.c_str());
      updateNativeUiControls(window);
    }
    return 0;
  }
  case WM_NOTIFY: {
    if (lParam && tf2::native::main_internal::uiShellActive()) {
      const auto* hdr = reinterpret_cast<const NMHDR*>(lParam);
      if (hdr->idFrom == static_cast<UINT_PTR>(tf2::native::kUiShellPlayerPanel)
          && (hdr->code == NM_CLICK || hdr->code == NM_DBLCLK)) {
        const auto* act = reinterpret_cast<const NMITEMACTIVATE*>(lParam);
        const std::int32_t entity =
          tf2::native::main_internal::uiShellPlayerEntityAtRow(act->iItem);
        if (entity >= 0) {
          tf2::native::main_internal::requestFollowPlayerEntity(entity, "player-panel");
        }
        return 0;
      }
      if (hdr->idFrom == static_cast<UINT_PTR>(kUiTimeline)
          && hdr->code == NM_CUSTOMDRAW) {
        LRESULT customDrawResult = CDRF_DODEFAULT;
        if (tf2::native::main_internal::uiShellHandleTimelineCustomDraw(
              lParam, customDrawResult)) {
          return customDrawResult;
        }
      }
    }
    return DefWindowProcW(window, message, wParam, lParam);
  }
  case WM_COMMAND: {
    // SET-1 (wiring for F): the owned settings panel's one command entry point.
    if (tf2::native::main_internal::handleSettingsPanelCommand(window,
          GetModuleHandleW(nullptr), static_cast<int>(LOWORD(wParam)))) {
      return 0;
    }
    if (tf2::native::main_internal::uiShellActive()
        && dispatchUiShellCommand(window, static_cast<int>(LOWORD(wParam)))) {
      return 0;
    }
    // T50: a text field owns the keyboard while it has focus, and this is where
    // that state is decided. The edit control's own notifications are the
    // authority (no polling, no subclass): every key path in the window
    // procedure asks dispatchHotkey, which asks shouldDispatchHotkey.
    // I3c: the result list's one notification. Handled before the BN_CLICKED filter
    // below because a listbox never sends BN_CLICKED -- filtering first would route
    // every listbox click to DefWindowProc and the list would look inert.
    if (g_nativeUi && LOWORD(wParam) == kUiResultsList) {
      if (HIWORD(wParam) == LBN_DBLCLK && g_uiResultsList) {
        const int selected =
          static_cast<int>(SendMessageW(g_uiResultsList, LB_GETCURSEL, 0, 0));
        if (selected >= 0) {
          // Double-click means "open this one in the workspace": confirm the import if
          // the screen is still asking, then let the frame loop seek. The transport is
          // not touched here because a seek request outside the frame loop is refused
          // before the session is bound.
          if (g_nativeUi->snapshot().screen == tf2::native::UiScreen::ImportReview) {
            SendMessageW(window, WM_COMMAND, MAKEWPARAM(kUiConfirm, BN_CLICKED), 0);
          }
          g_resultsSelectPending = selected;
          traceFmt("analysis: results list click index=%d source=mouse", selected);
        }
      }
      return 0;
    }
    if (g_nativeUi && LOWORD(wParam) == kUiBookmarkName) {
      const int notification = HIWORD(wParam);
      if (notification == EN_SETFOCUS) { g_textFieldFocused = true; return 0; }
      if (notification == EN_KILLFOCUS) { g_textFieldFocused = false; return 0; }
    }
    if (!g_nativeUi || HIWORD(wParam) != BN_CLICKED) {
      return DefWindowProcW(window, message, wParam, lParam);
    }
    const auto id = LOWORD(wParam);
    if (id == kUiOpen) {
      std::filesystem::path path;
      if (chooseDemoFile(window, path)) g_nativeUi->openDemo(path);
    } else if (id == kUiCancel) {
      g_nativeUi->cancelImport();
    } else if (id == kUiConfirm) {
      const auto preview = g_nativeUi->snapshot(false);
      if (preview.screen == tf2::native::UiScreen::ImportReview && !preview.bspAvailable
          && tf2::native::mapNameIsUsable(preview.mapName, nullptr)) {
        std::wstring mapName;
        tf2::native::utf8ToWide(preview.mapName, mapName);
        const std::wstring mapError = tf2::native::uiText(tf2::native::UiTextId::MapUnavailable) + mapName;
        MessageBoxW(window, mapError.c_str(), tf2::native::uiText(tf2::native::UiTextId::CannotOpenDemo), MB_OK | MB_ICONERROR);
        return 0;
      }
      if (g_nativeUi->confirmImport()) {
        const auto state = g_nativeUi->snapshot();
        g_playback.enabled = true;
        g_playback.endTick = state.ticks;
        g_playback.tick = 0;
        g_playback.paused = true;
        g_playback.reverse = false;
        // T70: the imported demo's data-entry origin is not known on this path
        // (the header is read by the UI controller), so the ledger starts with
        // originKnown=false and every landing reports origin-unknown rather
        // than inventing an offset.
        g_playbackControl.setDemo(g_playback.endTick, g_playback.tickRate, -1, false, true);
      }
    } else if (id == kUiPlay) {
      g_nativeUi->command(tf2::native::UiCommand::PlayPause);
    } else if (id == kUiStop) {
      g_nativeUi->command(tf2::native::UiCommand::Stop);
    } else if (id == kUiBack) {
      g_nativeUi->command(tf2::native::UiCommand::StepBackward);
    } else if (id == kUiForward) {
      g_nativeUi->command(tf2::native::UiCommand::StepForward);
    } else if (id == kUiReverse) {
      g_nativeUi->command(tf2::native::UiCommand::Reverse);
    } else if (id == kUiFreeFly) {
      std::string reason;
      handleCameraAction(tf2::native::camera_actions::kFreeFly, reason);
    } else if (id == kUiResetToPlayer) {
      std::string reason;
      handleCameraAction(tf2::native::camera_actions::kResetToPlayer, reason);
    } else if (id == kUiResetView) {
      std::string reason;
      handleCameraAction(tf2::native::camera_actions::kResetView, reason);
    } else if (id == kUiBookmarkSave) {
      // The name comes from the text field, so a UI save and a hotkey save
      // differ only in whether a name was typed.
      std::wstring typed(256, L'\0');
      const int length = g_uiBookmarkName
        ? GetWindowTextW(g_uiBookmarkName, typed.data(), static_cast<int>(typed.size())) : 0;
      typed.resize(static_cast<std::size_t>((std::max)(0, length)));
      std::string name;
      tf2::native::wideToUtf8(typed, name);
      saveCameraBookmark(g_uiBookmarkSlot, name);
      tf2::native::main_internal::uiShellRefreshTimelineBookmarks(&g_cameraBookmarks);
    } else if (id == kUiBookmarkDelete) {
      if (g_cameraBookmarks.remove(g_uiBookmarkSlot) && g_renderer) {
        g_renderer->clearCameraPreset(g_uiBookmarkSlot - 1);
      }
      tf2::native::main_internal::uiShellRefreshTimelineBookmarks(&g_cameraBookmarks);
    } else if (id == kUiBookmarkList) {
      // Cycle 1..8. The next slot keeps the cycler one click away from every
      // bookmark, which is the whole point of having eight.
      g_uiBookmarkSlot = g_uiBookmarkSlot >= tf2::native::kCameraBookmarkSlots
        ? 1 : g_uiBookmarkSlot + 1;
      if (g_uiBookmarkName) {
        const auto& bookmark = g_cameraBookmarks.at(g_uiBookmarkSlot);
        const std::wstring label = bookmark.saved
          ? std::wstring(bookmark.name.begin(), bookmark.name.end()) : std::wstring();
        SetWindowTextW(g_uiBookmarkName, label.c_str());
      }
    } else if (id == kUiKeybindReset) {
      g_keyBinds.resetAll();
      g_keyBinds.saveToSettings(tf2::native::settingsPath());
    } else if (id == kUiHudImport) {
      hudImportInteractive(window);
      // A HUD command must not fall through to the playback sync below: that
      // block rewrites g_playback.tick from the demo controller, and "I changed
      // the HUD and the timeline jumped back" is a bug the user would blame on
      // the HUD.
      return 0;
    } else if (id == kUiHudPreview) {
      hudTogglePreview(window);
      return 0;
    } else if (id == kUiHudReset) {
      hudResetToDefault(window);
    } else if (tf2::native::logsPanelCommand(window, static_cast<int>(id))) {
      // T54: the logs panel's own controls. Handled before the default so an
      // id it owns can never fall through to DefWindowProc and be lost.
      return 0;
    } else {
      return DefWindowProcW(window, message, wParam, lParam);
    }
    // T70: translate the UI controller's resulting state into transport
    // requests instead of writing g_playback directly, so a UI click and a
    // keyboard edge produce the same request/landing ledger. The controller
    // keeps its own copy for drawing; this is the copy that moves playback.
    // Only the transport buttons change transport state. A camera or HUD
    // button leaves the controller's copy alone, and that copy can lag the
    // playing tick by one frame, so translating it would scrub playback
    // backwards on an unrelated click.
    const bool transportCommand = id == kUiPlay || id == kUiStop
      || id == kUiBack || id == kUiForward || id == kUiReverse;
    const auto state = g_nativeUi->snapshot();
    if (g_playback.enabled && transportCommand) {
      if (state.tick != g_playback.tick) {
        tf2::native::PlaybackRequest request;
        request.kind = tf2::native::PlaybackRequestKind::Scrub;
        request.tick = state.tick;
        request.source = "ui-timeline";
        applyPlaybackRequest(request);
      }
      if ((!state.playing) != g_playback.paused) {
        tf2::native::PlaybackRequest request;
        request.kind = tf2::native::PlaybackRequestKind::SetPaused;
        request.paused = !state.playing;
        request.source = "ui-play";
        applyPlaybackRequest(request);
      }
      if (state.reverse != g_playback.reverse) {
        tf2::native::PlaybackRequest request;
        request.kind = tf2::native::PlaybackRequestKind::SetReverse;
        request.reverse = state.reverse;
        request.source = "ui-reverse";
        applyPlaybackRequest(request);
      }
    } else {
      g_playback.tick = state.tick;
      g_playback.paused = !state.playing;
      g_playback.reverse = state.reverse;
    }
    updateNativeUiControls(window);
    return 0;
  }
  case WM_HSCROLL:
    if (reinterpret_cast<HWND>(lParam) == g_uiHudScale) {
      // The scale slider is a live preview: the rectangles are re-resolved and
      // pushed to the renderer on every position change, so a drag shows the HUD
      // growing rather than updating on release.
      const int position = static_cast<int>(SendMessageW(g_uiHudScale, TBM_GETPOS, 0, 0));
      g_hud.setScalePercent(position);
      hudApplyRects(window);
      hudUpdateStatus(window);
      return 0;
    }
    if (g_nativeUi && reinterpret_cast<HWND>(lParam) == g_uiTimeline) {
      const auto position = static_cast<std::int32_t>(SendMessageW(
        g_uiTimeline, TBM_GETPOS, 0, 0));
      g_nativeUi->command(tf2::native::UiCommand::Scrub, position);
      // T70: a timeline drag is a seek, not a direct cursor write: it lands
      // through the same pending-request path as a keyboard step, which is what
      // makes an interrupted drag show up in interruptedSeeks.
      tf2::native::PlaybackRequest request;
      request.kind = tf2::native::PlaybackRequestKind::Scrub;
      request.tick = position;
      request.source = "ui-slider";
      applyPlaybackRequest(request);
      updateNativeUiControls(window);
      return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
  case WM_PAINT:
    {
      PAINTSTRUCT paint{};
      BeginPaint(window, &paint);
      EndPaint(window, &paint);
    }
    return 0;
  case WM_ERASEBKGND:
    return 1;
  case WM_DISPLAYCHANGE:
    // S1: the monitor changed resolution under a fullscreen window.
    fullscreenRefit(window, "display-changed");
    return DefWindowProcW(window, message, wParam, lParam);
  case WM_SYSCOMMAND:
    // T6.16: Prevent bare Alt from entering Win32 window system menu loop and
    // stalling FreeCam / Workspace input.
    if ((wParam & 0xFFF0u) == SC_KEYMENU && !isTextFieldFocused()
        && (windowFullscreen() || g_d2dRuntime.stage() == tf2::native::ShellStage::Workspace)) {
      return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
  case WM_SYSKEYDOWN:
    if (wParam == VK_MENU) {
      if ((lParam & (1u << 30)) == 0u && g_freeCamLock.locked && !g_freeCamLock.altSuspended) {
        suspendFreeCamMouseLockForAlt(window);
      }
      if (windowFullscreen() || g_d2dRuntime.stage() == tf2::native::ShellStage::Workspace) {
        return 0;
      }
    }
    // S1 (2026-11-23): Alt+Enter toggles borderless fullscreen. Alt chords arrive
    // as WM_SYSKEYDOWN, never as WM_KEYDOWN; bit 29 is the Alt context, bit 30 the
    // repeat flag (a held Alt+Enter toggles once). F11 is not handled here: the
    // WM_KEYDOWN arm below gives it fullscreen (I2, 2026-11-23), which is what a
    // Windows user expects, and reset-view moved off F11 to Home with it
    // (keybinds.cpp:401). Alt+Enter stays as the alias.
    if (wParam == VK_RETURN && (lParam & (1u << 29)) != 0u) {
      if ((lParam & (1u << 30)) == 0u) {
        tf2::native::main_internal::toggleProductFullscreen("alt-enter");
      }
      return 0;
    }
    // F10 also arrives here, not as WM_KEYDOWN: Windows reserves it for the menu
    // bar. Under --ui-shell on (windowed), hand bare F10 to DefWindowProcW so the
    // real menu bar activates; under legacy mode (or fullscreen), preserve camera.resetToPlayer.
    if ((wParam == VK_F10 && (lParam & (1u << 29)) == 0u
          && (!tf2::native::main_internal::uiShellActive() || windowFullscreen()))
        || ((lParam & (1u << 29)) != 0u && !hudActionForKey(wParam).empty())) {
      return windowProc(window, WM_KEYDOWN, wParam, lParam);
    }
    return DefWindowProcW(window, message, wParam, lParam);
  case WM_SYSKEYUP:
    if (wParam == VK_MENU) {
      if (g_freeCamLock.locked && g_freeCamLock.altSuspended) {
        resumeFreeCamMouseLockAfterAlt(window);
      }
      if (windowFullscreen() || g_d2dRuntime.stage() == tf2::native::ShellStage::Workspace) {
        return 0;
      }
    }
    // The matching key-up: left to DefWindowProc, a bare F10 release enters menu
    // mode, and the next key press is eaten by a menu bar that does not exist.
    if (wParam == VK_F10 && (lParam & (1u << 29)) == 0u
        && (!tf2::native::main_internal::uiShellActive() || windowFullscreen())) {
      return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
  case WM_KEYUP:
    if (wParam == VK_MENU && g_freeCamLock.locked && g_freeCamLock.altSuspended) {
      resumeFreeCamMouseLockAfterAlt(window);
      return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
  case WM_SYSCHAR:
    // The character Alt+Enter produces. DefWindowProc answers it with a beep.
    if (wParam == VK_RETURN) return 0;
    return DefWindowProcW(window, message, wParam, lParam);
  case WM_KEYDOWN: {
    if (!windowFullscreen() && g_d2dRuntime.stage() == tf2::native::ShellStage::Workspace
        && g_playback.enabled && !isTextFieldFocused()
        && (wParam == VK_LEFT || wParam == VK_RIGHT)
        && (GetKeyState(VK_CONTROL) & 0x8000) == 0) {
      if ((lParam & (1u << 30)) == 0u) {
        tf2::native::PlaybackRequest request;
        request.kind = tf2::native::PlaybackRequestKind::JumpSeconds;
        request.seconds = wParam == VK_LEFT ? -5.0 : 5.0;
        request.fromKeyboard = true;
        request.source = "workspace-arrow";
        applyPlaybackRequest(request);
      }
      return 0;
    }
    if (wParam == 'B' && g_d2dShellMode
        && (GetKeyState(VK_CONTROL) & 0x8000) != 0
        && (GetKeyState(VK_SHIFT) & 0x8000) != 0
        && (windowFullscreen() || g_d2dRuntime.stage() == tf2::native::ShellStage::Workspace)) {
      if ((lParam & (1u << 30)) == 0u) g_d2dBroadcastEnabled = !g_d2dBroadcastEnabled;
      return 0;
    }
    // 6s / HL review hotkeys:
    //   1-9          : spectate RED player 1..9 (6s & HL; empty slots no-op)
    //   Shift+1-9    : spectate BLU player 1..9 (6s & HL; empty slots no-op)
    //   U / Shift+U  : jump to next / previous Uber deployment (2s run-up)
    if (g_playback.enabled && !isTextFieldFocused()
        && (lParam & (1u << 30)) == 0u
        && (GetKeyState(VK_CONTROL) & 0x8000) == 0
        && (GetKeyState(VK_MENU) & 0x8000) == 0
        && (windowFullscreen() || g_d2dRuntime.stage() == tf2::native::ShellStage::Workspace)) {
      const bool shiftHeld = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
      if (wParam >= '1' && wParam <= '9') {
        const int targetTeam = shiftHeld ? 3 : 2;
        const int slotIndex = static_cast<int>(wParam - '1');
        int seen = 0;
        for (const auto& row : g_workspacePlayerRows) {
          if (row.team != targetTeam || row.entity <= 0) continue;
          if (seen == slotIndex) {
            followQueuePush(tf2::native::FollowAction::Select, row.entity, g_activePane);
            return 0;
          }
          ++seen;
        }
        return 0;
      } else if (wParam == 'U' && g_launcherImport.matchStats.valid
          && !g_launcherImport.matchStats.uberEvents.empty()) {
        const auto& events = g_launcherImport.matchStats.uberEvents;
        const std::int32_t leadTicks = static_cast<std::int32_t>(std::lround(
          (g_playback.tickRate > 0.0 ? g_playback.tickRate : 66.66) * 2.0));
        std::int32_t targetTick = -1;
        if (!shiftHeld) {
          for (const auto& ue : events) {
            if (ue.tick > g_playback.tick + leadTicks + 16) {
              targetTick = (std::max)(0, ue.tick - leadTicks);
              break;
            }
          }
          if (targetTick < 0) targetTick = (std::max)(0, events.front().tick - leadTicks);
        } else {
          for (auto it = events.rbegin(); it != events.rend(); ++it) {
            if (it->tick < g_playback.tick - 33) {
              targetTick = (std::max)(0, it->tick - leadTicks);
              break;
            }
          }
          if (targetTick < 0) targetTick = (std::max)(0, events.back().tick - leadTicks);
        }
        if (targetTick >= 0) {
          tf2::native::PlaybackRequest request;
          request.kind = tf2::native::PlaybackRequestKind::Scrub;
          request.tick = targetTick;
          request.source = shiftHeld ? "key-shift-u-uber" : "key-u-uber";
          request.fromKeyboard = true;
          request.textFieldFocused = g_textFieldFocused;
          applyPlaybackRequest(request);
          return 0;
        }
      } else if (wParam == 'I') {
        g_playback.abLoopStartTick = g_playback.tick;
        if (g_playback.abLoopEndTick > g_playback.abLoopStartTick) {
          g_playback.abLoopEnabled = true;
        }
        InvalidateRect(window, nullptr, FALSE);
        return 0;
      } else if (wParam == 'O') {
        g_playback.abLoopEndTick = g_playback.tick;
        if (g_playback.abLoopStartTick >= 0 && g_playback.abLoopEndTick > g_playback.abLoopStartTick) {
          g_playback.abLoopEnabled = true;
        }
        InvalidateRect(window, nullptr, FALSE);
        return 0;
      } else if (wParam == 'L') {
        if (shiftHeld) {
          g_playback.abLoopEnabled = false;
          g_playback.abLoopStartTick = -1;
          g_playback.abLoopEndTick = -1;
        } else if (g_playback.abLoopStartTick >= 0
            && g_playback.abLoopEndTick > g_playback.abLoopStartTick) {
          g_playback.abLoopEnabled = !g_playback.abLoopEnabled;
        } else {
          const std::int32_t halfSpan = static_cast<std::int32_t>(std::lround(
            (g_playback.tickRate > 0.0 ? g_playback.tickRate : 66.66) * 5.0));
          g_playback.abLoopStartTick = (std::max)(0, g_playback.tick - halfSpan);
          g_playback.abLoopEndTick = (std::min)(
            (std::max)(g_playback.endTick, g_playback.tick + 1), g_playback.tick + halfSpan);
          g_playback.abLoopEnabled = g_playback.abLoopEndTick > g_playback.abLoopStartTick;
        }
        InvalidateRect(window, nullptr, FALSE);
        return 0;
      } else if (wParam == 'K') {
        if (!shiftHeld) {
          auto& bms = g_playback.tickBookmarks;
          auto it = std::find_if(bms.begin(), bms.end(), [](std::int32_t t) {
            return std::abs(t - g_playback.tick) <= 33;
          });
          if (it != bms.end()) {
            bms.erase(it);
          } else {
            bms.push_back(g_playback.tick);
            std::sort(bms.begin(), bms.end());
          }
          tf2::native::main_internal::saveTickBookmarksSidecar(g_activeDemoFilePath, bms);
          InvalidateRect(window, nullptr, FALSE);
          return 0;
        } else if (!g_playback.tickBookmarks.empty()) {
          std::int32_t nextBm = g_playback.tickBookmarks.front();
          for (const std::int32_t t : g_playback.tickBookmarks) {
            if (t > g_playback.tick + 16) {
              nextBm = t;
              break;
            }
          }
          tf2::native::PlaybackRequest request;
          request.kind = tf2::native::PlaybackRequestKind::Scrub;
          request.tick = nextBm;
          request.source = "key-shift-k-bookmark";
          request.fromKeyboard = true;
          request.textFieldFocused = g_textFieldFocused;
          applyPlaybackRequest(request);
          return 0;
        }
      }
    }
    // Item 10/11: FreeCam Campath (Ctrl+Alt+K/P/C), Clean Screenshot (F10), Clip Export (Ctrl+E).
    if ((lParam & (1u << 30)) == 0u && !g_textFieldFocused) {
      const bool ctrlDown = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
      const bool altDown = (GetKeyState(VK_MENU) & 0x8000) != 0;
      if (ctrlDown && altDown && wParam == 'K' && g_workspaceFreeCamera.valid) {
        g_freeCamPath.addKeyframe(static_cast<double>(g_playback.tick),
          g_workspaceFreeCamera.eye, g_workspaceFreeCamera.pitch, g_workspaceFreeCamera.yaw);
        traceFmt("campath: add-keyframe tick=%d count=%zu", g_playback.tick, g_freeCamPath.size());
        return 0;
      }
      if (ctrlDown && altDown && wParam == 'P') {
        const bool active = g_freeCamPath.togglePlaying();
        if (active && g_cameraMode.mode() != tf2::native::CameraMode::FreeLook) {
          g_cameraMode.setMode(tf2::native::CameraMode::FreeLook);
        }
        traceFmt("campath: playing=%d count=%zu", active ? 1 : 0, g_freeCamPath.size());
        return 0;
      }
      if (ctrlDown && altDown && wParam == 'C') {
        g_freeCamPath.clear();
        traceFmt("campath: cleared");
        return 0;
      }
      if (!ctrlDown && !altDown && wParam == VK_F10 && g_renderer) {
        const std::wstring outPng = tf2::native::main_internal::buildScreenshotOutputPath(
          g_activeMapName, g_playback.tick);
        g_renderer->requestFrameCapture(outPng);
        traceFmt("capture: f10-screenshot tick=%d", g_playback.tick);
        return 0;
      }
      if (ctrlDown && !altDown && wParam == 'E' && !g_activeDemoFilePath.empty()) {
        const auto bat = tf2::native::main_internal::writeClipExportBatch(
          g_activeDemoFilePath, g_activeMapName, g_playback.tick, g_playback.tickBookmarks);
        traceFmt("export: clip-batch=%s", bat.string().c_str());
        return 0;
      }
    }
    // SET-1 (wiring for F): Ctrl+, opens the owned settings panel. Checked before
    // the repeat filter because isSettingsPanelOpenHotkey rejects repeats itself.
    if (g_d2dRuntime.enabled() && (lParam & (1u << 30)) == 0u
        && wParam == VK_OEM_COMMA && (GetKeyState(VK_CONTROL) & 0x8000)
        && !(GetKeyState(VK_SHIFT) & 0x8000) && !(GetKeyState(VK_MENU) & 0x8000)) {
      releaseFreeCamMouseLock(window);
      tf2::native::openShortcutSettings(window, g_keybinds, g_keyBinds, g_renderer, g_nativeUi, &g_stackDamageNumbers);
      return 0;
    }
    if (tf2::native::main_internal::handleSettingsPanelKeyDown(window,
          GetModuleHandleW(nullptr), wParam, lParam)) {
      return 0;
    }
    if (tf2::native::main_internal::uiShellActive() && !isTextFieldFocused()) {
      const bool repeat = (lParam & (1u << 30)) != 0u;
      if (!repeat && wParam == 'O' && (GetKeyState(VK_CONTROL) & 0x8000) != 0) {
        dispatchUiShellCommand(window, tf2::native::kMenuFileOpen);
        return 0;
      }
      if (!repeat && wParam == VK_TAB) {
        tf2::native::main_internal::toggleUiShellPlayerPanel(window, "tab");
        return 0;
      }
    }
    // Toggle commands must be edge-triggered; Windows may repeat WM_KEYDOWN
    // while a key is held, which otherwise flips state several times. 'P' is
    // in this list for the same reason: a held P would flip pause every repeat,
    // and AUD-03 adds 'M' for the same reason: a held M would toggle mute on
    // every repeat instead of once per press. Since 2026-11-17 'M' covers both
    // halves of the split -- bare M is the map overview, Ctrl+M is the mute -- and
    // both are toggles, so one filter entry still covers them: the filter is
    // about repeats, not about which chord the key was part of.
    if ((lParam & (1u << 30)) != 0u
        && (wParam == VK_SPACE || wParam == 'R' || wParam == 'P' || wParam == 'M' || wParam == 'H'
            || wParam == VK_HOME || wParam == VK_END || wParam == VK_F11 || wParam == VK_F12
            || (wParam >= VK_F1 && wParam <= VK_F8))) return 0;
    // S1: Esc leaves fullscreen. Checked before the key table on purpose: while
    // fullscreen, Esc is the way out even if a user bound it to something else.
    // Windowed, Esc falls through unchanged (it has no default binding).
    if (wParam == VK_ESCAPE) {
      if (g_freeCamLock.locked) {
        releaseFreeCamMouseLock(window);
        return 0;
      }
      if (windowFullscreen()) {
        setWindowFullscreen(window, false, g_windowSizePinned, "escape");
        releaseFullscreenFreeCapture(window);
        return 0;
      }
    }
    // I2 (2026-11-23): F11 toggles borderless fullscreen. Deliberately before the
    // key table (like Esc): F11 used to be camera.resetView's shipped default, and a
    // settings.ini written by an older build still binds it there. If the table won
    // this key, that stale file would silently turn the fullscreen key into a camera
    // reset with no visible clue -- so the key wins and the table never sees it.
    if (wParam == VK_F11) {
      tf2::native::main_internal::toggleProductFullscreen("f11");
      return 0;
    }
    // T51: the shared hotkey table (contract 1.2) gets the first look.
    //
    // Two rules, both from that contract, and both are why this is not simply
    // "compare the key":
    //   * the focus rule: while a text field has focus, a plain character key is
    //     text, not a command. Ctrl/Alt chords still dispatch, because a text
    //     field does not consume them either. shouldDispatchHotkey() is the
    //     shared predicate -- the table does not decide it, the UI does.
    //   * only CHARACTER keys are withheld: an F-key or Home is a command even
    //     with a field focused, which is what makes the shortcut discoverable.
    // Anything the table does not claim falls through to the product's historical
    // key handling below, which is what keeps this from silently stealing SPACE,
    // P or F1..F8.
    if (g_keybindsLoaded && g_renderer) {
      if ((lParam & (1u << 30)) != 0u && !hudActionForKey(wParam).empty()) return 0;
      const bool textFieldFocused = isTextFieldFocused();
      const bool characterKey = (wParam >= 'A' && wParam <= 'Z') || (wParam >= '0' && wParam <= '9');
      if (!tf2::native::shouldDispatchHotkey(textFieldFocused, characterKey)) {
        g_keybinds.noteSuppressedByFocus();
        traceFmt("hud: keys suppressed focus=1 key=%u", static_cast<unsigned>(wParam));
      } else {
        const auto action = hudActionForKey(wParam);
        const bool anyFreeLook = g_cameraMode.mode() == tf2::native::CameraMode::FreeLook
          || (g_paneSplit && g_pane1CameraMode.mode() == tf2::native::CameraMode::FreeLook);
        const bool isWasdKey = wParam == 'W' || wParam == 'A' || wParam == 'S' || wParam == 'D';
        if (action.rfind("playback.", 0) == 0 && g_playback.enabled
            && !(anyFreeLook && isWasdKey)) {
          constexpr double speeds[] = {0.25, 0.5, 1.0, 2.0, 4.0};
          double speed = 1.0;
          if (action == "playback.slower") {
            const auto lower = std::lower_bound(std::begin(speeds), std::end(speeds), g_playback.speed);
            speed = lower == std::begin(speeds) ? speeds[4] : *std::prev(lower);
          } else if (action == "playback.faster") {
            const auto upper = std::upper_bound(std::begin(speeds), std::end(speeds), g_playback.speed);
            speed = upper == std::end(speeds) ? speeds[0] : *upper;
          }
          tf2::native::PlaybackRequest request;
          request.kind = tf2::native::PlaybackRequestKind::SetSpeed;
          request.speed = speed;
          request.source = "shortcut";
          applyPlaybackRequest(request);
          return 0;
        }
        if (action.rfind("hud.", 0) == 0) {
          traceFmt("hud: keys dispatch action=%s", action.c_str());
          if (action == "hud.toggle") {
            g_hud.setEnabled(!g_hud.settings().enabled);
            if (tf2::native::main_internal::uiShellFullscreenActive()) {
              tf2::native::main_internal::toggleUiShellOverlayVisible();
            }
          } else if (action == "hud.preview") {
            g_hud.setPreview(!g_hud.settings().preview);
            g_hud.setEnabled(g_hud.settings().preview);
          } else if (action == "hud.reset") {
            hudResetToDefault(window);
          } else if (action == "hud.broadcast") {
            g_d2dBroadcastEnabled = !g_d2dBroadcastEnabled;
          } else if (action == "hud.overview") {
            tf2::native::mapOverviewToggle();
            traceFmt("overview: toggle open=%d source=key",
              tf2::native::mapOverviewOpen() ? 1 : 0);
          } else if (action == "hud.outline") {
            g_overlayToggle.toggle(tf2::native::OverlaySlotOwner::Outline);
            traceFmt("overlay: outline toggle source=key-table enabled=%d presses=%u",
              g_overlayToggle.enabled() ? 1 : 0, static_cast<unsigned>(g_overlayToggle.presses()));
          }
          // One place applies the consequence, so four branches cannot each pick
          // a different subset of "redraw, update the status line, publish".
          hudApplyRects(window);
          hudUpdateStatus(window);
          hudPublishTrace(window);
          return 0;
        }
      }
    }
    // T52: F12 is the overlay's key. Not F9: T50's camera defaults already own
    // F9..F11 (free-fly, reset-to-player, reset-view), so an F9 toggle here would
    // shadow a binding that still looked bound -- the key would do the outline and
    // nothing else, and the user would have no way to tell why free-fly stopped.
    // The repeat bit is filtered above: a held key must toggle once, and the
    // toggle's own presses counter is what the trace reports, so "pressed and
    // ignored" and "never pressed" differ.
    if (wParam == VK_F12) {
      g_overlayToggle.toggle(tf2::native::OverlaySlotOwner::Outline);
      return 0;
    }
    // T50: the camera keys are bindings now, not if-arms. F1..F8 / Ctrl+F1..F8 /
    // Ctrl+Shift+F1..F8 keep their T4 meanings as the [keys] defaults, and the
    // table is what decides -- so a user rebind reaches the same actions and a
    // key with no binding does nothing (reported as unbound, with no fallback).
    // The old function-key arm fired even when the key was unbound, which is the
    // behaviour this replaces; it also meant F1..F8 was a key range nobody could
    // see or change.
    {
      const bool control = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
      const bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
      const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
      const unsigned vk = static_cast<unsigned>(wParam);
      // A character key is one that produces text. The focus rule suppresses
      // every bound action while a text field is focused; this flag is what
      // lets a caller tell the two kinds apart without a second policy.
      const bool character = (vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')
        || vk == VK_SPACE || vk == VK_OEM_PLUS || vk == VK_OEM_MINUS;
      std::string dispatchedAction;
      std::string dispatchResult;
      const bool handled = dispatchHotkey(vk, control, alt, shift, character,
        dispatchedAction, dispatchResult);
      if (handled || dispatchResult == "suppressed-by-focus") {
        updateNativeUiControls(window);
        return 0;
      }
      // Not a bound action: fall through to the playback keys below, which are
      // transport rather than feature bindings. Ctrl+M is the one chord that
      // must survive this: since 2026-11-17 the mute lives on Ctrl+M (bare M is
      // the map overview), and the mute arm is BELOW this block, so a blanket
      // control/alt return here would swallow the chord before it ever saw it.
      const bool muteChord = control && !alt && wParam == 'M';
      if ((control || alt) && !muteChord) return 0;
    }
    if (wParam == VK_HOME) {
      if (g_renderer) g_renderer->resetCamera();
      if (g_playback.enabled) {
        tf2::native::PlaybackRequest request;
        request.kind = tf2::native::PlaybackRequestKind::JumpTicks;
        request.tick = 0;
        request.source = "key-home";
        request.fromKeyboard = true;
        request.textFieldFocused = g_textFieldFocused;
        applyPlaybackRequest(request);
      }
    } else if (wParam == VK_END && g_playback.enabled) {
      tf2::native::PlaybackRequest request;
      request.kind = tf2::native::PlaybackRequestKind::JumpTicks;
      request.tick = g_playback.endTick;
      request.source = "key-end";
      request.fromKeyboard = true;
      request.textFieldFocused = g_textFieldFocused;
      applyPlaybackRequest(request);
    } else if (wParam == VK_SPACE && g_playback.enabled && windowFullscreen()) {
      const auto pane = g_paneSplit && g_activePane == 1u ? 1u : 0u;
      auto& mode = pane == 1u ? g_pane1CameraMode : g_cameraMode;
      auto& pose = pane == 1u ? g_pane1FreeCamera : g_workspaceFreeCamera;
      const auto before = mode.mode();
      if (before == tf2::native::CameraMode::FreeLook) {
        mode.setMode(tf2::native::CameraMode::FirstPerson);
        releaseFullscreenFreeCapture(window);
        pose.valid = false;
        if (pane == 1u) g_pane1PendingPick = g_fullscreenFreeTarget[1];
        else g_spectateManualTarget = g_fullscreenFreeTarget[0];
      } else if (cycleActivePaneCameraMode(static_cast<std::uint32_t>(GetTickCount64()))
          && mode.mode() == tf2::native::CameraMode::FreeLook && g_renderer) {
        g_fullscreenFreeTarget[pane] = pane == 1u ? g_pane1Director.targetIndex()
          : g_spectateDirector.targetIndex();
        pose.valid = g_renderer->cameraPoseMapWorld(pose.eye, pose.pitch, pose.yaw);
        if (pose.valid && GetCursorPos(&g_lastMouse) && ScreenToClient(window, &g_lastMouse)) {
          engageFreeCamMouseLock(window, pane);
        }
      }
      updateNativeUiControls(window);
    } else if (g_playback.enabled && (wParam == VK_SPACE || wParam == 'P')) {
      tf2::native::PlaybackRequest request;
      request.kind = tf2::native::PlaybackRequestKind::SetPaused;
      g_pauseKey.paused = g_playback.paused;
      request.paused = g_pauseKey.toggle();
      request.source = wParam == VK_SPACE ? "key-space" : "key-p";
      request.fromKeyboard = true;
      request.textFieldFocused = g_textFieldFocused;
      applyPlaybackRequest(request);
    } else if (wParam == VK_OEM_4 || wParam == VK_OEM_6
        || (wParam == 'M' && (GetKeyState(VK_CONTROL) & 0x8000) != 0)) {
      // AUD-03: the master volume and the mute toggle, on keys rather than on new
      // buttons -- planUiLayout's rectangles are pinned by camera-ui-check and by
      // the camera/UI contract, and the volume field already exists in ui.ini.
      // Mute is edge-triggered (the repeat filter above); the volume keys are
      // not, so holding one steps in 10-point increments.
      //
      // 2026-11-17 user decision: bare M is the map overview's toggle
      // (hud.overview, dispatched above), so the mute moved to Ctrl+M. The
      // modifier is read from GetKeyState because WM_KEYDOWN does not carry it --
      // the idiom hudActionForKey (main_hud.cpp:129-138) and the camera dispatch
      // (main.cpp:2549-2551) already use. Bare M cannot reach this arm: the hud
      // table claims it first and returns, so this guard is the second,
      // independent reason the two toggles can never fire together.
      const bool muteKey = wParam == 'M';
      if (g_nativeUi) {
        if (!muteKey && g_nativeUi->muted()) {
          // A volume key while muted would step a number nobody can hear. The key
          // means "I want to hear it", so it unmutes first and then steps.
          g_nativeUi->toggleMute();
        }
        if (muteKey) {
          g_nativeUi->toggleMute();
        } else {
          int percent = static_cast<int>(g_nativeUi->volume() * 100.0f + 0.5f)
              + (wParam == VK_OEM_6 ? 10 : -10);
          percent = percent < 0 ? 0 : (percent > 100 ? 100 : percent);
          g_nativeUi->setVolume(static_cast<float>(percent) / 100.0f);
        }
        // Persist immediately: --capture-frame and the failure exits leave before
        // the shutdown save, and a setting that only survives a clean exit is not
        // a setting.
        g_nativeUi->saveSettings();
        traceFmt("audio: master volume=%.2f muted=%d source=%s",
            static_cast<double>(g_nativeUi->volume()), g_nativeUi->muted() ? 1 : 0,
            muteKey ? "key-ctrl-m" : (wParam == VK_OEM_6 ? "key-volume-up" : "key-volume-down"));
      }
    } else if (wParam == 'R' && g_playback.enabled) {
      if (g_recordingClassification.kind == tf2::native::DemoRecordingKind::Pov
          && (g_workspaceFollowOverride || g_povTargetLeftPvs || g_workspaceDeathCamera.valid)) {
        followQueuePush(tf2::native::FollowAction::BackToPov, -1, g_activePane);
        traceFmt("camera: hotkey R -> BackToPov");
        return 0;
      }
      if (!g_playback.reverse && g_playback.tick == 0) {
        tf2::native::PlaybackRequest jump;
        jump.kind = tf2::native::PlaybackRequestKind::JumpTicks;
        jump.tick = g_playback.endTick;
        jump.source = "key-r";
        jump.fromKeyboard = true;
        jump.textFieldFocused = g_textFieldFocused;
        applyPlaybackRequest(jump);
      }
      tf2::native::PlaybackRequest request;
      request.kind = tf2::native::PlaybackRequestKind::SetReverse;
      request.reverse = !g_playback.reverse;
      request.source = "key-r";
      request.fromKeyboard = true;
      request.textFieldFocused = g_textFieldFocused;
      applyPlaybackRequest(request);
    } else if (wParam == VK_F12) {
      // A5 (section 9.2, 逐条复查): the design hangs this button above the shell's anomaly
      // list, and that list is not built yet (9.1's workspace shell is still unbuilt work),
      // so the review is opened from a key instead. F12 was free: F1-F9 are bookmarks, F9
      // free fly, F10 back to the player, F11 fullscreen.
      if (g_timelineReview.active()) {
        const std::int32_t restoreTick = g_timelineReview.restoreTick();
        g_timelineReview.stop();
        traceFmt("review: active=0 reason=key-f12 restoreServerTick=%d items=%zu",
                 restoreTick, g_timelineReview.itemCount());
      } else if (g_playback.enabled) {
        g_timelineReview.startPaused(g_playback.tick + g_timelineReviewOffset, g_playback.tickRate);
        traceFmt("review: active=%d reason=key-f12 index=%d items=%zu savedPlaybackTick=%d",
                 g_timelineReview.active() ? 1 : 0, 0, g_timelineReview.itemCount(),
                 static_cast<int>(g_playback.tick));
      }
    } else if (wParam == VK_ESCAPE && g_timelineReview.active()) {
      // A5: Escape leaves the review before it means anything else -- 9.2 says so in the
      // mouse paragraph ("复查模式下先按 Esc 退出复查"), and it is also what the banner's own
      // EXIT button does. Coming back means the tick the review started from.
      const std::int32_t restoreTick = g_timelineReview.restoreTick();
      g_timelineReview.stop();
      traceFmt("review: active=0 reason=escape restoreServerTick=%d items=%zu", restoreTick,
               g_timelineReview.itemCount());
    } else if ((wParam == VK_PRIOR || wParam == VK_NEXT || wParam == VK_OEM_4 || wParam == VK_OEM_6) && g_playback.enabled) {
      const int direction = (wParam == VK_NEXT || wParam == VK_OEM_6) ? 1 : -1;
      const bool shiftHeld = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
      const bool roundStepPreferred = (wParam == VK_OEM_4 || wParam == VK_OEM_6)
        && (shiftHeld || tf2::native::main_internal::hudTimelineAnomalyCount() == 0);
      if (roundStepPreferred && g_launcherImport.matchStats.valid
          && !g_launcherImport.matchStats.rounds.empty()) {
        const auto& rounds = g_launcherImport.matchStats.rounds;
        std::int32_t targetTick = -1;
        if (direction > 0) {
          for (const auto& rd : rounds) {
            if (rd.startTick >= 0 && rd.startTick > g_playback.tick + 33) {
              targetTick = rd.startTick;
              break;
            }
          }
        } else {
          for (auto it = rounds.rbegin(); it != rounds.rend(); ++it) {
            if (it->startTick >= 0 && it->startTick < g_playback.tick - 99) {
              targetTick = it->startTick;
              break;
            }
          }
        }
        if (targetTick >= 0) {
          tf2::native::PlaybackRequest request;
          request.kind = tf2::native::PlaybackRequestKind::Scrub;
          request.tick = targetTick;
          request.source = direction > 0 ? "key-next-round" : "key-prev-round";
          request.fromKeyboard = true;
          request.textFieldFocused = g_textFieldFocused;
          applyPlaybackRequest(request);
        }
        return 0;
      }
      // A3b (section 9 line 238): previous/next exception. PgUp/PgDn were name-table
      // only in keybinds.cpp and never bound, so this pair was free. Selecting one opens
      // the per-tick row around it and seeks to three seconds before it, so the run-up to
      // the exception is on screen when it happens.
      std::int32_t jumpTick = -1;
      const int selected = tf2::native::main_internal::hudTimelineStepFocus(direction,
          g_playback.tick, jumpTick);
      traceFmt("timeline: focus index=%d direction=%d jump=%d anomalies=%zu", selected,
          direction, jumpTick, tf2::native::main_internal::hudTimelineAnomalyCount());
      if (selected >= 0 && jumpTick >= 0) {
        tf2::native::PlaybackRequest request;
        request.kind = tf2::native::PlaybackRequestKind::Scrub;
        request.tick = jumpTick;
        request.source = direction > 0 ? "key-pagedown" : "key-pageup";
        request.fromKeyboard = true;
        request.textFieldFocused = g_textFieldFocused;
        applyPlaybackRequest(request);
      }
    } else if (wParam == VK_ESCAPE
               && tf2::native::main_internal::hudTimelineFocusIndex() >= 0) {
      // A3b: Escape puts the row away before it means anything else. Fullscreen's own
      // Escape is handled earlier, so this arm only ever sees a windowed press.
      tf2::native::main_internal::hudSetTimelineFocusIndex(-1);
      traceFmt("timeline: focus index=-1 reason=escape");
    } else if (wParam == VK_LEFT && g_playback.enabled) {
      // T70: SHIFT+LEFT is the one-second jump (67 ticks), not a 66-tick step.
      // The 5-second jump is reachable from the native UI and --camera-script;
      // CTRL+arrow stays swallowed by the camera key table above, so this arm
      // cannot see it.
      tf2::native::PlaybackRequest request;
      request.fromKeyboard = true;
      request.textFieldFocused = g_textFieldFocused;
      if (GetKeyState(VK_SHIFT) & 0x8000) {
        request.kind = tf2::native::PlaybackRequestKind::JumpSeconds;
        request.seconds = -1.0;
        request.source = "key-shift-left";
      } else {
        request.kind = tf2::native::PlaybackRequestKind::StepTicks;
        request.ticks = -1;
        request.source = "key-left";
      }
      applyPlaybackRequest(request);
    } else if (wParam == VK_RIGHT && g_playback.enabled) {
      tf2::native::PlaybackRequest request;
      request.fromKeyboard = true;
      request.textFieldFocused = g_textFieldFocused;
      if (GetKeyState(VK_SHIFT) & 0x8000) {
        request.kind = tf2::native::PlaybackRequestKind::JumpSeconds;
        request.seconds = 1.0;
        request.source = "key-shift-right";
      } else {
        request.kind = tf2::native::PlaybackRequestKind::StepTicks;
        request.ticks = 1;
        request.source = "key-right";
      }
      applyPlaybackRequest(request);
    } else if ((wParam == VK_OEM_PLUS || wParam == VK_ADD) && g_playback.enabled) {
      tf2::native::PlaybackRequest request;
      request.kind = tf2::native::PlaybackRequestKind::SetSpeed;
      request.speed = std::min(8.0, g_playback.speed * 2.0);
      request.source = "key-plus";
      request.fromKeyboard = true;
      request.textFieldFocused = g_textFieldFocused;
      applyPlaybackRequest(request);
    } else if ((wParam == VK_OEM_MINUS || wParam == VK_SUBTRACT) && g_playback.enabled) {
      tf2::native::PlaybackRequest request;
      request.kind = tf2::native::PlaybackRequestKind::SetSpeed;
      request.speed = std::max(0.125, g_playback.speed * 0.5);
      request.source = "key-minus";
      request.fromKeyboard = true;
      request.textFieldFocused = g_textFieldFocused;
      applyPlaybackRequest(request);
    }
    return 0;
  }
  case WM_DESTROY:
    PostQuitMessage(0);
    return 0;
  default:
    return DefWindowProcW(window, message, wParam, lParam);
  }
}




}


// R1b (2026-11-16): the --capture-range-{depth,window,skip} switches. Kept out of
// the argument chain in wWinMain because that chain is at the compiler's
// block-nesting limit (C1061, hit for real while adding this probe), and a switch
// body here costs no nesting there. Returns false on a malformed value.
static bool parseCaptureRangeDepthSwitch(const std::wstring& switchName,
    const std::wstring& value, std::filesystem::path* prefix, unsigned window[4],
    int* skip) {
  if (switchName == L"--capture-range-skip") {
    // A drawn-range ordinal, counted in the same order the entity draws run.
    wchar_t* end = nullptr;
    const long parsedSkip = std::wcstol(value.c_str(), &end, 10);
    if (!end || *end != L'\0' || parsedSkip < 0) return false;
    *skip = static_cast<int>(parsedSkip);
    return true;
  }
  if (switchName[16] == L'w') {
    // x,y,width,height in frame pixels; a zero extent would read back nothing.
    unsigned wx = 0;
    unsigned wy = 0;
    unsigned ww = 0;
    unsigned wh = 0;
    if (std::swscanf(value.c_str(), L"%u,%u,%u,%u", &wx, &wy, &ww, &wh) != 4
        || ww == 0 || wh == 0) {
      return false;
    }
    window[0] = wx;
    window[1] = wy;
    window[2] = ww;
    window[3] = wh;
    return true;
  }
  *prefix = value;
  return true;
}

// N27 (2026-11-23): "--capture-sequence <dir> <startTick> <count>". Same reason as
// the range family above for living out here: the argument chain in wWinMain is at
// the compiler's block-nesting limit (C1061 was hit again while adding this), and
// a switch parsed by a helper costs no nesting there. The numbers are parsed with
// the same strictness as --capture-tick: a malformed value returns false so the
// caller refuses (exit 13) instead of guessing a tick or a length.
static bool parseCaptureSequenceSwitch(wchar_t** arguments, int argumentCount, int* index,
    std::filesystem::path* dir, std::int64_t* startTick, std::int64_t* count) {
  if (*index + 3 >= argumentCount) return false;
  const std::wstring sequenceDir = arguments[*index + 1];
  if (sequenceDir.empty()) return false;
  wchar_t* tickEnd = nullptr;
  wchar_t* countEnd = nullptr;
  const long long sequenceStart = std::wcstoll(arguments[*index + 2], &tickEnd, 10);
  const long long sequenceCount = std::wcstoll(arguments[*index + 3], &countEnd, 10);
  if (!tickEnd || *tickEnd != L'\0' || sequenceStart < 0) return false;
  if (!countEnd || *countEnd != L'\0' || sequenceCount <= 0) return false;
  *index += 3;
  *dir = sequenceDir;
  *startTick = static_cast<std::int64_t>(sequenceStart);
  *count = static_cast<std::int64_t>(sequenceCount);
  return true;
}

// N27: one branch of the argument chain covers --capture-tick and
// --capture-sequence (see the call site), and both are parsed here. Returns false
// when the switch was malformed; the caller reads the rejection flags it was given.
static bool parseCaptureTickSwitch(const std::wstring& switchName, wchar_t** arguments,
    int argumentCount, int* index, std::int64_t* captureTick, bool* tickRejected,
    std::filesystem::path* sequenceDir, std::int64_t* sequenceStart,
    std::int64_t* sequenceCount, bool* sequenceRejected) {
  if (switchName == L"--capture-sequence") {
    if (!parseCaptureSequenceSwitch(arguments, argumentCount, index, sequenceDir,
          sequenceStart, sequenceCount)) {
      *sequenceRejected = true;
      return false;
    }
    return true;
  }
  if (*index + 1 >= argumentCount) {
    *tickRejected = true;
    return false;
  }
  wchar_t* end = nullptr;
  const long long parsed = std::wcstoll(arguments[*index + 1], &end, 10);
  if (!end || *end != L'\0' || parsed < 0) {
    *tickRejected = true;
    return false;
  }
  *captureTick = static_cast<std::int64_t>(parsed);
  ++*index;
  return true;
}
