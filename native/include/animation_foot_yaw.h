#pragma once

// ============================================================================
// A11: THE FOOT-ORIENTATION STATE MACHINE, and the aim yaw it produces.
//
// WHY THIS IS A SEPARATE PURE HEADER
//   The product (native/src/main.cpp), the probe (native/tools/model_pose_probe.cpp)
//   and the gate have to read the SAME feet yaw. A state machine written inside
//   the draw loop cannot be asserted; this one takes numbers and returns numbers,
//   so one demo window can be replayed identically by every caller.
//
// [S] SOURCE SEMANTICS (D:/TF2_Native_Worktrees/_refs/TeamFortress2/tf2_src)
//   CMultiPlayerAnimState::ComputePoseParam_AimYaw
//     game/shared/Multiplayer/multiplayer_animstate.cpp:1662-1665
//       bMoving = velocity.Length() > 1.0f.
//     :1666-1670  moving (or forced) => goal feet yaw = eye yaw.
//     :1675-1679  first standing observation => goal = current = eye yaw.
//     :1681-1692  standing and the goal is more than 45 deg from the eye =>
//                 move the goal 45 deg toward the eye (flSide -1 when goal is
//                 ahead, +1 when behind). 45 is m_AnimConfig.m_flMaxBodyYawDegrees;
//                 the code uses the literal because TF's config is not exposed.
//     :1695-1710  goal normalised; if goal != current, force snaps, otherwise
//                 ConvergeYawAngles(goal, 720 deg/s, frametime, current).
//     :1715       m_angRender[YAW] = m_flCurrentFeetYaw  (the mesh's yaw).
//     :1718-1722  flAimYaw = AngleNormalize(eye - currentFeetYaw); the pose
//                 parameter is written as -flAimYaw (positive pose value = the
//                 torso turns right of the feet).
//   CMultiPlayerAnimState::ConvergeYawAngles
//     :1743-1769  scale = |delta| / 60 clamped to [0.01, 1]; step = rate*dt*scale;
//                 snap when |delta| < step; else move by step toward the goal.
//   CTFPlayerAnimState creation
//     game/shared/tf/tf_playeranimstate.cpp:47  m_flBodyYawRate = 720.0f.
//   CMultiPlayerAnimState::ComputePoseParam_AimPitch
//     multiplayer_animstate.cpp:1640-1646  pose body_pitch = -eye pitch.
//
//   TF-specific overrides (tf_playeranimstate.cpp:659-705) only replace this
//   with item-test / taunt / kart behaviour; the normal path calls the base
//   function (:705), which is what this header models.
//
// TIME BASE
//   Source integrates one frame (gpGlobals->frametime). The product's pose is
//   decided once per demo tick, and the scene update runs several frames per
//   tick; a second call for the same tick is therefore a repeat reading and must
//   return the cached result, not integrate again. Tick deltas larger than one
//   (an entity-history checkpoint gap) use their real elapsed time.
// ============================================================================

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace tf2::native {

inline constexpr float kFootYawMaxBodyDegrees = 45.0f;   // [S] :1687
inline constexpr float kFootYawRateDegPerSecond = 720.0f; // [S] :1709 / tf:47
inline constexpr float kFootYawFadeTurnDegrees = 60.0f;   // [S] :1745

// AngleNormalize, the shape Source uses: wrap into [-180, 180]. Non-finite is
// not a heading; returning zero keeps the caller on the bind direction instead
// of propagating a NaN into the pose.
inline float footYawNormalizeDegrees(float degrees) {
  if (!std::isfinite(degrees)) return 0.0f;
  double value = std::fmod(static_cast<double>(degrees), 360.0);
  // [S] mathlib_base.cpp:3508-3519 keeps +180 as +180 and -180 as -180;
  // only the strict comparisons move a value.
  if (value > 180.0) value -= 360.0;
  if (value < -180.0) value += 360.0;
  return static_cast<float>(value);
}

// ConvergeYawAngles, [S] multiplayer_animstate.cpp:1743-1769.
inline float footYawConverge(float goal, float rateDegPerSecond, float deltaTime,
    float current) {
  const float deltaAbs = std::fabs(goal - current);
  if (!(deltaAbs > 0.0f)) return footYawNormalizeDegrees(goal);
  const float normalized = footYawNormalizeDegrees(goal - current);
  float scale = deltaAbs / kFootYawFadeTurnDegrees;
  scale = (std::max)(0.01f, (std::min)(scale, 1.0f));
  const float step = rateDegPerSecond * deltaTime * scale;
  if (deltaAbs < step) return footYawNormalizeDegrees(goal);
  const float side = normalized < 0.0f ? -1.0f : 1.0f;
  return footYawNormalizeDegrees(current + step * side);
}

enum class FootYawPhase {
  Uninitialized,
  Initialized,   // first observation: feet = eye
  Moving,        // moving: feet track the eye
  StandingHold,  // standing, goal was already within 45 deg
  StandingClamp, // standing, goal was pulled 45 deg toward the eye
  Rewound,       // tick went backwards; state restarted
};

inline const char* footYawPhaseName(FootYawPhase phase) {
  switch (phase) {
  case FootYawPhase::Uninitialized: return "uninitialized";
  case FootYawPhase::Initialized: return "initialized";
  case FootYawPhase::Moving: return "feet-match-eye";
  case FootYawPhase::StandingHold: return "standing-hold";
  case FootYawPhase::StandingClamp: return "standing-clamp";
  case FootYawPhase::Rewound: return "rewound";
  }
  return "uninitialized";
}

struct FootYawState {
  bool initialized = false;
  float currentFeetYaw = 0.0f;
  float goalFeetYaw = 0.0f;
  std::int32_t lastTick = 0;
  bool hasLastResult = false;
};

struct FootYawResult {
  FootYawPhase phase = FootYawPhase::Uninitialized;
  bool updated = false;          // false when this tick was already integrated
  float currentFeetYaw = 0.0f;   // mesh yaw, [S] :1715
  float goalFeetYaw = 0.0f;
  float aimYaw = 0.0f;           // eye - feet, [S] :1718
  float poseAimYaw = 0.0f;       // -aimYaw, the body_yaw parameter, [S] :1722
  float poseAimPitch = 0.0f;     // -eyePitch, the body_pitch parameter, [S] :1645
  bool clamped = false;          // the 45 deg standing rule fired
};

// One per player entity. `moving` is the Source velocity test (length > 1 u/s);
// `forceAimYaw` is m_bForceAimYaw (taunt / kart / summary), which snaps instead
// of converging.
inline FootYawResult advanceFootYaw(FootYawState& state, std::int32_t tick,
    float tickRate, float eyeYaw, float eyePitch, bool moving, bool forceAimYaw,
    FootYawResult* cached = nullptr) {
  FootYawResult result;
  if (!std::isfinite(eyeYaw)) eyeYaw = state.initialized ? state.currentFeetYaw : 0.0f;
  if (!std::isfinite(tickRate) || tickRate <= 0.0f) tickRate = 66.6667f;
  eyeYaw = footYawNormalizeDegrees(eyeYaw);

  // Repeated scene update for the same demo tick: return the reading that tick
  // already produced. Integrating twice would make the pose depend on how many
  // frames the scene update ran, which is not a demo fact.
  if (state.initialized && tick == state.lastTick && state.hasLastResult) {
    if (cached != nullptr) {
      result = *cached;
    } else {
      result.phase = FootYawPhase::StandingHold;
      result.currentFeetYaw = state.currentFeetYaw;
      result.goalFeetYaw = state.goalFeetYaw;
      result.aimYaw = footYawNormalizeDegrees(eyeYaw - state.currentFeetYaw);
      result.poseAimYaw = -result.aimYaw;
      result.poseAimPitch = -eyePitch;
    }
    result.updated = false;
    return result;
  }

  if (state.initialized && tick < state.lastTick) {
    // A rewound recording is a different run; the feet cannot converge across
    // the seek.
    state.initialized = false;
    state.hasLastResult = false;
    result.phase = FootYawPhase::Rewound;
  }

  if (!state.initialized) {
    // [S] :1675-1679: first observation (and any standing body whose clock has
    // never run) starts with the feet exactly under the eyes.
    state.initialized = true;
    state.goalFeetYaw = eyeYaw;
    state.currentFeetYaw = eyeYaw;
    state.lastTick = tick;
    if (result.phase != FootYawPhase::Rewound) result.phase = FootYawPhase::Initialized;
    result.updated = true;
  } else {
    const std::int32_t elapsedTicks = tick - state.lastTick;
    const float deltaTime = static_cast<float>(elapsedTicks) / tickRate;
    if (moving || forceAimYaw) {
      // [S] :1666-1670
      state.goalFeetYaw = eyeYaw;
      result.phase = FootYawPhase::Moving;
    } else {
      // [S] :1681-1692
      const float goalDelta = footYawNormalizeDegrees(state.goalFeetYaw - eyeYaw);
      result.phase = FootYawPhase::StandingHold;
      if (std::fabs(goalDelta) > kFootYawMaxBodyDegrees) {
        const float side = goalDelta > 0.0f ? -1.0f : 1.0f;
        state.goalFeetYaw += kFootYawMaxBodyDegrees * side;
        result.clamped = true;
        result.phase = FootYawPhase::StandingClamp;
      }
    }
    state.goalFeetYaw = footYawNormalizeDegrees(state.goalFeetYaw);
    if (state.goalFeetYaw != state.currentFeetYaw) {
      // [S] :1703-1710
      if (forceAimYaw) {
        state.currentFeetYaw = state.goalFeetYaw;
      } else {
        state.currentFeetYaw = footYawConverge(state.goalFeetYaw,
          kFootYawRateDegPerSecond, deltaTime, state.currentFeetYaw);
      }
    }
    state.lastTick = tick;
    result.updated = true;
  }

  result.currentFeetYaw = state.currentFeetYaw;
  result.goalFeetYaw = state.goalFeetYaw;
  // [S] :1718-1722
  result.aimYaw = footYawNormalizeDegrees(eyeYaw - state.currentFeetYaw);
  result.poseAimYaw = -result.aimYaw;
  result.poseAimPitch = -eyePitch;
  state.hasLastResult = true;
  if (cached != nullptr) *cached = result;
  return result;
}

} // namespace tf2::native
