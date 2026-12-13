#pragma once

// §17.4: the workspace free-look camera's step arithmetic, kept out of
// native/src/main.cpp so a probe can assert it without a window and so both
// panes step through one copy of the code.
//
// THE NUMBERS BELOW WERE MOVED, NOT RE-DERIVED. At 05baae50 they were literals
// inside main.cpp; this header is their only definition now:
//   * radiansPerDegree, the (shift ? 1050 : 320) speed pair and the 0.70710678
//     diagonal factor come from the free-camera block, main.cpp:23311-23318.
//   * the 0.18 degrees-per-pixel drag sensitivity, the +-89 degree pitch clamp
//     and the 360 degree yaw wrap come from the WM_MOUSEMOVE free-drag handler,
//     main.cpp:4261-4264.
// The expression order is the product's, term for term: computeFreeCameraStep()
// performs the same float operations in the same sequence as the block it
// replaces, which is what keeps the single-pane path byte-identical.
//
// No state lives here: the caller owns eye/pitch/yaw (main.cpp's
// WorkspaceCameraPose), so pane 0 and pane 1 cannot share an accumulator by
// construction -- a probe can pin that too.

#include <algorithm>
#include <cmath>

namespace tf2::native {

// Degrees -> radians, the factor the free-camera block used.
inline constexpr float kFreeCameraRadiansPerDegree = 3.14159265358979323846f / 180.0f;
// Walk and run speed in map units per second.
inline constexpr float kFreeCameraWalkSpeed = 320.0f;
inline constexpr float kFreeCameraRunSpeed = 1050.0f;
// Moving on both axes at once is scaled by 1/sqrt(2) so diagonal travel is not
// faster than axial travel.
inline constexpr float kFreeCameraDiagonalScale = 0.70710678f;
// Mouse-drag sensitivity, pitch clamp and yaw wrap.
inline constexpr float kFreeCameraDragDegreesPerPixel = 0.18f;
inline constexpr float kFreeCameraPitchLimitDegrees = 89.0f;
inline constexpr float kFreeCameraYawWrapDegrees = 360.0f;

// One frame of WASD travel, before the direction vector: the divisor the two
// panes used to compute inline.
inline float freeCameraStepDistance(bool run, bool diagonal, float elapsedSeconds) {
  return (run ? kFreeCameraRunSpeed : kFreeCameraWalkSpeed)
    * elapsedSeconds * (diagonal ? kFreeCameraDiagonalScale : 1.0f);
}

// Advance eye by one frame of free-camera travel. pitchDegrees/yawDegrees are
// the camera's stored angles; forward/right are the W/S and D/A edges (-1, 0 or
// 1). A forward edge moves eye along (cos(pitch)cos(yaw), cos(pitch)sin(yaw),
// -sin(pitch)); a right edge moves along (sin(yaw), -cos(yaw), 0) -- the
// product's convention, preserved here.
inline void computeFreeCameraStep(float (&eye)[3], float pitchDegrees, float yawDegrees,
    int forward, int right, float distance) {
  const float pitch = pitchDegrees * kFreeCameraRadiansPerDegree;
  const float yaw = yawDegrees * kFreeCameraRadiansPerDegree;
  eye[0] += distance * (forward * std::cos(pitch) * std::cos(yaw) + right * std::sin(yaw));
  eye[1] += distance * (forward * std::cos(pitch) * std::sin(yaw) - right * std::cos(yaw));
  eye[2] -= distance * forward * std::sin(pitch);
}

// The mouse-drag half of the same camera: dragging left/right turns yaw and
// wraps it at 360 degrees, dragging up/down changes pitch and clamps it to
// +-89 so the camera never flips over the pole.
inline void applyFreeCameraDrag(float& pitchDegrees, float& yawDegrees,
    float deltaX, float deltaY) {
  yawDegrees = std::remainder(yawDegrees - deltaX * kFreeCameraDragDegreesPerPixel,
    kFreeCameraYawWrapDegrees);
  pitchDegrees = std::clamp(pitchDegrees + deltaY * kFreeCameraDragDegreesPerPixel,
    -kFreeCameraPitchLimitDegrees, kFreeCameraPitchLimitDegrees);
}

// Frame-rate independent exponential mouse look smoother for interactive
// Raw Input (WM_INPUT) free-camera turns: accumulates raw counts without losing
// precision when the OS cursor hits a monitor edge, and converges smoothly with
// factor `1 - exp(-stiffness * dt)`.
struct FreeCameraDampedLook {
  float pendingDx = 0.0f;
  float pendingDy = 0.0f;
  static constexpr float kStiffnessPerSecond = 28.0f;

  void addDelta(float dx, float dy) {
    pendingDx += dx;
    pendingDy += dy;
  }

  void reset() {
    pendingDx = 0.0f;
    pendingDy = 0.0f;
  }

  void step(float& pitchDegrees, float& yawDegrees, float dtSeconds, bool damped) {
    if (pendingDx == 0.0f && pendingDy == 0.0f) return;
    float alpha = 1.0f;
    if (damped && dtSeconds > 0.0f) {
      alpha = 1.0f - std::exp(-kStiffnessPerSecond * std::min(dtSeconds, 0.25f));
      if (alpha > 0.999f || (std::abs(pendingDx) < 0.02f && std::abs(pendingDy) < 0.02f)) {
        alpha = 1.0f;
      }
    }
    const float applyX = pendingDx * alpha;
    const float applyY = pendingDy * alpha;
    pendingDx -= applyX;
    pendingDy -= applyY;
    applyFreeCameraDrag(pitchDegrees, yawDegrees, applyX, applyY);
  }
};

} // namespace tf2::native
