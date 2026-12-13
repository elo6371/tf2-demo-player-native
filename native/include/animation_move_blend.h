#pragma once

// ============================================================================
// A8: SOURCE'S MOVEMENT BLEND -- move_x/move_y (9-way), the 8-way leg type,
// and the 3-way triangle blend used to pick cells inside a 2x2 grid.
//
// WHY THIS IS A PURE HEADER
//   The product draw loop, the probe and the gate must read the SAME movement
//   parameters and the SAME triangle weights. Keeping them as numbers-in /
//   numbers-out lets the gate replay all eight directions without a device, a
//   demo or a model, and lets a mutation of one rule go red in the probe.
//
// [S] SOURCE SEMANTICS (D:/TF2_Native_Worktrees/_refs/TeamFortress2/tf2_src)
//   CMultiPlayerAnimState::ComputePoseParam_MoveYaw
//     game/shared/Multiplayer/multiplayer_animstate.cpp:1516-1599
//       :1525-1526  flYaw = AngleNormalize(-(eyeYaw - estimateYaw)), where
//                   estimateYaw is the movement (gait) yaw from EstimateYaw.
//       :1543-1554  9-way: x = cos(flYaw), y = -sin(flYaw); then divide both
//                   by max(|x|,|y|) -- "push edges out to -1 to 1 box". This is
//                   the rule that maps an analog heading onto the 3x3 grid
//                   boundary instead of the inscribed circle; it is what makes
//                   the eight directions land on cell centres.
//       :1559-1570  speed scaling: when GetSequenceGroundSpeed(current) is
//                   greater than the live speed, both components are multiplied
//                   by speed/maxSpeed. Slow movement samples the centre of the
//                   grid, fast movement the edge.
//       :1586-1591  not moving => both parameters are zero.
//     base_playeranimstate.cpp:511 / multiplayer_animstate.cpp:1016-1031
//       bIsMoving = velocity.Length2D() > MOVING_MINIMUM_SPEED (0.5).
//
//   CMultiPlayerAnimState::ComputePoseParam_MoveYaw, LEGANIM_8WAY branch
//     multiplayer_animstate.cpp:1572-1584
//       the grid is replaced by move_yaw = flYaw and move_scale = speed/maxSpeed
//       (base_playeranimstate.cpp:678-690 blends the idle overlay on top).
//     multiplayer_animstate.cpp:1477-1503 GetMovementFlags selects the leg type
//       from the movement sequence's keyvalue: "movement" == "robot2" is
//       LEGANIM_8WAY, everything else is LEGANIM_9WAY (:1497). The estimate
//       itself is game/shared/base_playeranimstate.cpp:572-584 EstimateYaw.
//
//   CMultiPlayerAnimState::HandleMoving / CTFPlayerAnimState::HandleMoving
//     multiplayer_animstate.cpp:900-911 and tf_playeranimstate.cpp:1198-1233
//       TF always assumes a run when the speed is above MOVING_MINIMUM_SPEED;
//       the TF override only adds the deployed/minigun hold and otherwise falls
//       through to the base run path (:1198-1233, base call at :1231). There is
//       no separate walk activity on this path; walk exists only as an authored
//       clip family. CreateTFPlayerAnimState sets m_flRunSpeed/m_flWalkSpeed
//       from TF_RUN_SPEED/TF_WALK_SPEED (game/shared/tf/tf_playeranimstate.cpp
//       :32-33 defines, :48-49 assignments; the body-yaw rate on :47 is the A11
//       input, not a locomotion selector).
//
//   Studio_LocalPoseParameter / Calc3WayBlendIndices
//     public/bone_setup.cpp:1691-1772 (index/fraction within a group axis)
//       groupsize > 2: index = int(setting*(n-1)); the last index folds back to
//       n-2 and the fraction is the remainder (:1734-1740). That is the same
//       decomposition the native grid already uses.
//     public/bone_setup.cpp:1847-1922 (anim_3wayblend, default on)
//       an interior 2x2 blend is split into two triangles by a diagonal chosen
//       from the parity of (i0+i1); the returned weights are barycentric and
//       sum to one. pWeight[1] below 0.001 is clamped to zero (on-diagonal).
//     public/bone_setup.cpp:2073-2118 CalcPoseSingle applies the triangle: the
//       diagonal case blends elements 0 and 2, otherwise it blends 0 with 1 and
//       then the result with 2.
//
// The native runtime historically blended all four corners bilinearly. These
// helpers implement the Source triangle rule; they are selected by an explicit
// default-off flag so every existing pin stays byte-identical.
// ============================================================================

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace tf2::native {

// MOVING_MINIMUM_SPEED, [S] base_playeranimstate.h:28 /
// multiplayer_animstate.cpp:33.
inline constexpr float kSourceMovingMinimumSpeed = 0.5f;
// Barycentric diagonal clamp, [S] bone_setup.cpp:1915-1917.
inline constexpr float kSourceThreeWayDiagonalEpsilon = 0.001f;

// AngleNormalize, the shape Source uses: wrap into [-180, 180]. Non-finite is
// not a heading; returning zero keeps the caller on the bind direction instead
// of propagating a NaN into the pose.
inline float sourceMoveAngleNormalize(float degrees) {
  if (!std::isfinite(degrees)) return 0.0f;
  double value = std::fmod(static_cast<double>(degrees), 360.0);
  if (value > 180.0) value -= 360.0;
  if (value < -180.0) value += 360.0;
  return static_cast<float>(value);
}

// ---------------------------------------------------------------------------
// 9-way pose parameters, [S] multiplayer_animstate.cpp:1516-1599.
// ---------------------------------------------------------------------------
struct SourceMoveBlendInput {
  float eyeYaw = 0.0f;          // m_flEyeYaw
  float gaitYaw = 0.0f;         // EstimateYaw: atan2(velocity) in degrees
  float speed = 0.0f;           // CalcMovementSpeed (zero when not moving)
  float maxGroundSpeed = 0.0f;  // GetSequenceGroundSpeed(current sequence)
  bool moving = false;          // speed > MOVING_MINIMUM_SPEED
};

struct SourceMoveBlend {
  bool moving = false;
  float moveX = 0.0f;      // pose move_x, [-1, 1], forward positive
  float moveY = 0.0f;      // pose move_y, [-1, 1], right positive
  float blendYaw = 0.0f;   // flYaw fed to cos/sin, [S] :1524
  float speedScale = 1.0f; // [S] :1564-1570
};

inline SourceMoveBlend computeSourceMoveBlend(const SourceMoveBlendInput& in) {
  SourceMoveBlend out;
  // :1523-1524
  out.blendYaw = sourceMoveAngleNormalize(-(in.eyeYaw - in.gaitYaw));
  if (!in.moving) {
    // :1585-1590
    return out;
  }
  out.moving = true;
  const float radians = out.blendYaw * (3.14159265358979323846f / 180.0f);
  // :1546-1547. Source's y axis is the negation because its yaw is left-positive.
  float x = std::cos(radians);
  float y = -std::sin(radians);
  // :1548-1554 "push edges out to -1 to 1 box".
  const float invScale = (std::max)(std::fabs(x), std::fabs(y));
  if (invScale != 0.0f) {
    x /= invScale;
    y /= invScale;
  }
  // :1562-1566. The reference tree only scales down, never up.
  if (in.maxGroundSpeed > 0.0f && in.maxGroundSpeed > in.speed) {
    out.speedScale = in.speed / in.maxGroundSpeed;
  }
  out.moveX = x * out.speedScale;
  out.moveY = y * out.speedScale;
  return out;
}

// ---------------------------------------------------------------------------
// 8-way pose parameters, [S] multiplayer_animstate.cpp:1572-1584.
// ---------------------------------------------------------------------------
struct SourceEightWayBlend {
  bool moving = false;
  float moveYaw = 0.0f;   // pose move_yaw = flYaw
  float moveScale = 1.0f; // pose move_scale = speed/maxSpeed
  float blendYaw = 0.0f;  // same flYaw as the 9-way path
};

inline SourceEightWayBlend computeSourceEightWayBlend(const SourceMoveBlendInput& in) {
  SourceEightWayBlend out;
  out.blendYaw = sourceMoveAngleNormalize(-(in.eyeYaw - in.gaitYaw));
  if (!in.moving) return out;
  out.moving = true;
  out.moveYaw = out.blendYaw;
  if (in.maxGroundSpeed > 0.0f && in.maxGroundSpeed > in.speed) {
    out.moveScale = in.speed / in.maxGroundSpeed;
  }
  return out;
}

enum class SourceLegAnimType { NineWay, EightWay };

// V_stricmp, the comparison Source uses for the keyvalue. ASCII case folding is
// enough for an asset-authored token and keeps this header free of locale and
// Windows headers.
inline bool sourceTokenEqualsIgnoreCase(const char* left, const char* right) {
  if (left == nullptr || right == nullptr) return false;
  while (*left != '\0' && *right != '\0') {
    unsigned char a = static_cast<unsigned char>(*left);
    unsigned char b = static_cast<unsigned char>(*right);
    if (a >= 'A' && a <= 'Z') a = static_cast<unsigned char>(a - 'A' + 'a');
    if (b >= 'A' && b <= 'Z') b = static_cast<unsigned char>(b - 'A' + 'a');
    if (a != b) return false;
    ++left;
    ++right;
  }
  return *left == '\0' && *right == '\0';
}

// [S] multiplayer_animstate.cpp:1477-1503: the movement sequence keyvalue
// "movement" == "robot2" selects LEGANIM_8WAY; every other / absent value is
// LEGANIM_9WAY (the constructor default, :104). Source compares with V_stricmp
// (:1495), so the token match is case-insensitive.
inline SourceLegAnimType sourceLegAnimTypeFromMovementStyle(const char* movementStyle) {
  if (sourceTokenEqualsIgnoreCase(movementStyle, "robot2")) {
    return SourceLegAnimType::EightWay;
  }
  return SourceLegAnimType::NineWay;
}

// ---------------------------------------------------------------------------
// Walk/run activity mapping, [S] multiplayer_animstate.cpp:900-911.
// TF's locomotion path always plays the run clip above the movement threshold;
// the walk family is an authored asset, not a state this path selects.
// ---------------------------------------------------------------------------
enum class SourceLocomotionActivity { StandIdle, Run };

inline SourceLocomotionActivity sourceLocomotionActivity(float speed) {
  return speed > kSourceMovingMinimumSpeed ? SourceLocomotionActivity::Run
                                           : SourceLocomotionActivity::StandIdle;
}

// ---------------------------------------------------------------------------
// 3-way triangle blend, [S] bone_setup.cpp:1847-1922.
//
// Caller contracts: i0/i1 are the lower cell indices and s0/s1 the fractions
// within that cell, exactly as Studio_LocalPoseParameter returns them. The
// offsets are relative to (i0, i1): cell (i0 + off.x, i1 + off.y).
// ---------------------------------------------------------------------------
struct SourceThreeWayBlend {
  std::array<std::array<std::int32_t, 2>, 3> offset{{
    {{0, 0}}, {{0, 0}}, {{0, 0}}}};
  std::array<float, 3> weight{{0.0f, 0.0f, 0.0f}};
  bool diagonal = false;  // weight[1] was clamped to zero ([S] :1915-1917)
};

inline SourceThreeWayBlend computeSourceThreeWayBlend(
    std::int32_t i0, std::int32_t i1, float s0, float s1) {
  SourceThreeWayBlend out;
  // [S] :1849: which diagonal splits the cell.
  const bool even = (((i0 + i1) & 0x1) == 0);
  std::int32_t x1 = 0, y1 = 0, x2 = 0, y2 = 0, x3 = 0, y3 = 0;
  if (even) {
    // TL to BR diagonal.
    if (s0 > s1) {
      // [S] :1859-1864 (B)
      x1 = 0; y1 = 0;
      x2 = 1; y2 = 0;
      x3 = 1; y3 = 1;
      out.weight[0] = 1.0f - s0;
      out.weight[1] = s0 - s1;
    } else {
      // [S] :1866-1873 (C)
      x1 = 1; y1 = 1;
      x2 = 0; y2 = 1;
      x3 = 0; y3 = 0;
      out.weight[0] = s0;
      out.weight[1] = s1 - s0;
    }
  } else {
    // BL to TR diagonal.
    const float total = s0 + s1;
    if (total > 1.0f) {
      // [S] :1882-1889 (D)
      x1 = 1; y1 = 0;
      x2 = 1; y2 = 1;
      x3 = 0; y3 = 1;
      out.weight[0] = 1.0f - s1;
      out.weight[1] = s0 - 1.0f + s1;
    } else {
      // [S] :1891-1898 (A)
      x1 = 0; y1 = 1;
      x2 = 0; y2 = 0;
      x3 = 1; y3 = 0;
      out.weight[0] = s1;
      out.weight[1] = 1.0f - s0 - s1;
    }
  }
  // [S] :1915-1917
  if (out.weight[1] < kSourceThreeWayDiagonalEpsilon) {
    out.weight[1] = 0.0f;
    out.diagonal = true;
  }
  out.weight[2] = 1.0f - out.weight[0] - out.weight[1];
  out.offset[0] = {{x1, y1}};
  out.offset[1] = {{x2, y2}};
  out.offset[2] = {{x3, y3}};
  return out;
}

} // namespace tf2::native
