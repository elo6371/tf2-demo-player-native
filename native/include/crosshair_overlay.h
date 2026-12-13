#pragma once

// A17 (2026-12-02): first-person seekerOL crosshair overlay.
//
// Pure vector geometry built from Renderer::HudPrimitive filled rects (no Valve
// texture or source copied). Scale follows TF2's 32px-at-480p rule from [DA]
// src/player/view.rs:73-74,4572 (CROSSHAIR_SCALE = 32.0 / 480.0, min 16px).

#include <vector>

#include "native_renderer.h"

namespace tf2::native {

// [DA] src/player/view.rs:73-74: TF2's crosshair is 32 pixels on a 480-pixel tall screen.
inline constexpr float kCrosshairScale = 24.0f / 480.0f;
// [DA] src/player/view.rs:4572: floor at 16px so small windows keep a legible mark.
inline constexpr float kCrosshairMinSizePx = 16.0f;
// Circular parenthesis-arc parameters inside the sizePx x sizePx box.
inline constexpr float kCrosshairArcRadiusRatio = 0.34f;
inline constexpr float kCrosshairArcHalfAngleDeg = 55.0f;
inline constexpr int kCrosshairArcSegments = 15;

struct CrosshairMetrics {
  int sizePx = 0;
  int centerX = 0;
  int centerY = 0;
  int boxX = 0;
  int boxY = 0;
  int boxW = 0;
  int boxH = 0;
};

CrosshairMetrics computeCrosshairMetrics(int viewportWidth, int viewportHeight);
std::vector<Renderer::HudPrimitive> buildCrosshairPrimitives(int viewportWidth, int viewportHeight);

}  // namespace tf2::native

namespace tf2::native::main_internal {

// Pushes whether the first-person crosshair is active for the current frame.
// Callers must guard with:
//   g_cliFirstPerson && !g_debugCamera && !chaseCameraActive()
//   && g_cameraMode.mode() == CameraMode::FirstPerson && !hudOff
// Implemented in main_hud.cpp so setHudPrimitives() integrates cleanly with
// imported HUD panels and the live readout without clobbering either.
void hudSetCrosshairActive(bool active, HWND window);

}  // namespace tf2::native::main_internal
