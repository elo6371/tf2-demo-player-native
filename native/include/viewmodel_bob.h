#pragma once

#include <array>
#include <cstdint>
#include <deque>

namespace tf2::native {

// CA-04: Demo playback default ViewModel horizontal FOV (4:3 reference).
// [S] game/client/tf/clientmode_tf.cpp:622,626-627 -- the demo branch returns
// the archived "viewmodel_fov_demo" ConVar, whose default is 54, and the
// non-demo branch (:629) returns the player's own viewmodel_fov.
inline constexpr float kDemoViewModelFov43 = 54.0f;
inline constexpr int kDemoViewModelFov43Int = 54;
inline constexpr int kLegacyViewModelFov90Int = 90;

// CA-04: Convert 4:3 horizontal ViewModel FOV to vertical FOV using the
// single shared conversion in world_fov.h. Returns true when fov43Degrees was
// valid; otherwise falls back to the vertical equivalent of 54 degrees and
// sets outVerticalDegrees to that fallback.
//
// Why one conversion is enough, and why it is not multiplied by the aspect
// ratio: [S] game/client/view.cpp:1127 builds aspectRatio as
// GetScreenAspectRatio() * 0.75f (i.e. relative to the 4:3 reference) and
// :1136 feeds the ViewModel FOV through ScaleFOVByWidthRatio, which
// [S] view.cpp:1000-1007 implements as tan(fov/2) * ratio -- that widens the
// HORIZONTAL angle and leaves the VERTICAL one at the 4:3 value. So 54 always
// lands on 41.82812169855287 vertical (float32: 41.828117), the number
// XMMatrixPerspectiveFovLH wants; the
// aspect only decides how many degrees of horizontal field that vertical buys.
bool resolveViewModelVerticalFov(float fov43Degrees, float& outVerticalDegrees);

// CA-04 migration: both legacy 80 and old-default 90 stored settings map to 54
// while explicit user values in [40, 120] round-trip.
inline constexpr int migrateViewModelFovToDemoDefault(int stored) {
  return (stored == 80 || stored == kLegacyViewModelFov90Int)
    ? kDemoViewModelFov43Int : stored;
}

// FP-6 Bob parameters and state ([S] game/shared/tf/tf_weaponbase.cpp:4270-4385).
// The cl_bobcycle / cl_bobup defaults are :4270-4271; the clamp away from zero
// is :4285-4294. The two callers are [S] game/shared/baseviewmodel_shared.cpp:402
// (the weapon's own AddViewmodelBob) and :409 (AddViewModelBob, off-hand models
// only -- see [S] game/shared/tf/tf_viewmodel.cpp:72-83, which gates on
// ViewModelIndex() == 1), both before the lag at :413.
struct ViewModelBobConfig {
  float bobCycle = 0.8f;    // cl_bobcycle
  float bobUp = 0.5f;       // cl_bobup
  float maxSpeed = 320.0f;
  float bobScale = 0.005f;
};

struct ViewModelBobState {
  float lastSpeed = 0.0f;
  // Zero-initialised on purpose: [S] BobState_t holds plain floats
  // (game/shared/tf/tf_weaponbase.h:66-82) and nothing seeds m_flLastBobTime
  // before the first CalcViewModelBobHelper call, so the first step's dt is
  // (curtime - 0) -- the whole time since level load, not one frame.
  // Deliberately NOT seeded to curTime - frameTime: that is a shape the source
  // never has, and it makes the first frame ramp up at 320 units/s^2 from a
  // standstill instead of snapping the speed clamp open (tf_weaponbase.cpp:4306).
  float lastBobTime = 0.0f;
  float bobTime = 0.0f;
  float verticalBob = 0.0f;
  float lateralBob = 0.0f;
};

// Advance ViewModel bob state deterministically for one simulation step.
// Uses demo playback time (curTime = tick * tickInterval) rather than wall clock.
// Mirrors [S] CalcViewModelBobHelper (tf_weaponbase.cpp:4276-4359).
void updateViewModelBob(ViewModelBobState& state, float speed2d,
  float curTime, float frameTime, const ViewModelBobConfig& config = {});

// Apply computed vertical/lateral bob offsets to ViewModel origin & angles.
// Mirrors [S] AddViewModelBobHelper (tf_weaponbase.cpp:4364-4385): forward
// VectorMA by vertical*0.4 and right VectorMA by lateral*0.2, origin[2] by
// vertical*0.1, ROLL += vertical*0.5, PITCH -= vertical*0.4, YAW -=
// lateral*0.3. Call sites as in ViewModelBobConfig above.
void applyViewModelBob(std::array<float, 3>& origin, std::array<float, 3>& angles,
  const ViewModelBobState& state);

// Determinism helper for --capture-tick / seek: fast-forwards bob state across
// skipped demo ticks [startTick .. targetTick] -- BOTH ends inclusive, so
// advance(st, 0, 100) performs 101 updates and matches a loop that calls
// updateViewModelBob for t = 0..100, and advance(st, 100, 100) performs the
// single t=100 update that a continuous run would do. A constant/zero-input
// speed fallback or a per-tick velocity callback keeps the frame state at
// targetTick matching continuous playback.
template <typename SpeedAtTickFn>
void advanceViewModelBobTicks(ViewModelBobState& state, std::int32_t startTick,
  std::int32_t targetTick, float tickInterval, SpeedAtTickFn&& speedAtTick,
  const ViewModelBobConfig& config = {}) {
  if (tickInterval <= 0.0f || targetTick < startTick) return;
  for (std::int32_t tick = startTick; tick <= targetTick; ++tick) {
    const float curTime = static_cast<float>(tick) * tickInterval;
    updateViewModelBob(state, speedAtTick(tick), curTime, tickInterval, config);
  }
}

// Source AngleVectors wrapper ([S] mathlib/mathlib_base.cpp:919-959).
// angles = {pitch, yaw, roll} in degrees.
void viewModelAngleVectors(const std::array<float, 3>& angles,
  std::array<float, 3>* forward,
  std::array<float, 3>* right,
  std::array<float, 3>* up);

// FP-6 Lag parameters and state ([S] game/shared/tf/tf_viewmodel.cpp:65-119).
// Constants are :65-66. The handoff cites the placement span as
// tf_viewmodel.cpp:72-116; read against the tree that span holds two different
// functions -- :72-83 CTFViewModel::AddViewModelBob (off-hand head bob) and
// :85-119 CTFViewModel::CalcViewModelLag (the sway this module implements), so
// both are cited rather than one range. baseviewmodel_shared.cpp:413 is where
// the lag is applied; :467 is the CBaseViewModel virtual it overrides.
struct ViewModelLagConfig {
  // Default 0.0f (disabled) per [S] tf_viewmodel.cpp:65.
  float swayInterp = 0.0f;
  float swayScale = 5.0f;
};

struct ViewModelAngleSample {
  float time = 0.0f;
  std::array<float, 3> angles{};
};

struct ViewModelLagState {
  std::deque<ViewModelAngleSample> history;
  std::array<float, 3> laggedAngles{};
  bool hasLaggedAngles = false;
};

// Apply ViewModel sway lag offset to origin. No-op when swayInterp <= 0.0f
// ([S] tf_viewmodel.cpp:93-96 returns before touching the origin, which is why
// the default of 0.0f is a true off switch, not a zero-amplitude lag).
// Mirrors [S] CTFViewModel::CalcViewModelLag (tf_viewmodel.cpp:85-119): history
// at :103-107, -angleDiff forward at :111-113, scale at :116, origin update at
// :117.
void applyViewModelLag(std::array<float, 3>& origin,
  const std::array<float, 3>& angles,
  ViewModelLagState& state,
  float curTime,
  const ViewModelLagConfig& config = {});

} // namespace tf2::native
