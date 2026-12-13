#include "viewmodel_bob.h"
#include "world_fov.h"

#include <algorithm>
#include <cmath>

namespace tf2::native {

namespace {

constexpr float kPi = 3.14159265358979323846f;

float degToRad(float deg) {
  return deg * (kPi / 180.0f);
}

float remapVal(float val, float a, float b, float c, float d) {
  if (a == b) return val >= b ? d : c;
  return c + (d - c) * (val - a) / (b - a);
}

float wrapAngleDelta(float a, float b) {
  float diff = std::fmod(b - a, 360.0f);
  if (diff > 180.0f) diff -= 360.0f;
  if (diff < -180.0f) diff += 360.0f;
  return diff;
}

float computeBobWave(float bobTime, float period, float bobUp, float speed, float bobScale) {
  // Mirrors [S] tf_weaponbase.cpp:4323-4338 (vertical) and :4341-4355
  // (lateral). Same cycle split at bobUp (:4326-4333, :4344-4351), same
  // speed*0.005f then *0.3 + *0.7*sin (:4335-4336, :4353-4354), same
  // clamp to [-7, 4] (:4338, :4355). Only the period differs per caller:
  // flBobCycle for the vertical wave, flBobCycle*2 for the lateral one.
  //
  // KNOWN DEVIATION, lateral wrap only. [S] :4341 wraps as
  //   bobTime - (int)(bobTime/flBobCycle*2)*flBobCycle*2
  // i.e. it subtracts (int)(2*bobTime/bobCycle) periods, each flBobCycle*2 long.
  // This helper subtracts (int)(bobTime/period) periods with period = 2*bobCycle,
  // so its count is a quarter of [S]'s for the same bobTime (the helper counts in
  // units of 2*bobCycle, [S] counts in units of bobCycle) -- a different count and
  // a different multiplier, not just a different multiplier. The two agree in
  // phase only at the default cl_bobup = 0.5 (:4271), where the two wrap results
  // are congruent modulo 2*pi and land on equal sines; at any other bobUp they
  // map to different sines (see testLateralWrapAtNonDefaultBobUp, which pins
  // both). cl_bobup is FCVAR_CHEAT and 0.5 for every demo, so playback is
  // unaffected; the wrap was left alone rather than re-derived because a
  // rewrite here would be untested against the demos in this lock window and
  // the difference is unreachable in production settings.
  const int wholePeriods = static_cast<int>(bobTime / period);
  float cycle = bobTime - static_cast<float>(wholePeriods) * period;
  cycle /= period;
  if (cycle < bobUp) {
    cycle = kPi * cycle / bobUp;
  } else {
    cycle = kPi + kPi * (cycle - bobUp) / (1.0f - bobUp);
  }
  float value = speed * bobScale;
  value = value * 0.3f + value * 0.7f * std::sin(cycle);
  return std::clamp(value, -7.0f, 4.0f);
}

} // namespace

// [S] game/client/tf/clientmode_tf.cpp:622 -- the archived demo default is 54.
// [S] game/client/view.cpp:1127,1136 and :1000-1007 -- the ViewModel FOV is
// scaled by tan(fov/2) * (screenAspect * 0.75), which leaves the vertical
// angle at its 4:3 value, so one conversion here is the projection angle at
// every aspect ratio. See the header comment for the full derivation.
bool resolveViewModelVerticalFov(float fov43Degrees, float& outVerticalDegrees) {
  const float vertical = sourceHorizontalFovToVertical(fov43Degrees);
  if (vertical > 0.0f && std::isfinite(vertical)) {
    outVerticalDegrees = vertical;
    return true;
  }
  outVerticalDegrees = sourceHorizontalFovToVertical(kDemoViewModelFov43);
  return false;
}

void viewModelAngleVectors(const std::array<float, 3>& angles,
  std::array<float, 3>* forward,
  std::array<float, 3>* right,
  std::array<float, 3>* up) {
  // [S] mathlib/mathlib_base.cpp:934-958
  const float yawRad = degToRad(angles[1]);
  const float pitchRad = degToRad(angles[0]);
  const float rollRad = degToRad(angles[2]);

  const float sy = std::sin(yawRad);
  const float cy = std::cos(yawRad);
  const float sp = std::sin(pitchRad);
  const float cp = std::cos(pitchRad);
  const float sr = std::sin(rollRad);
  const float cr = std::cos(rollRad);

  if (forward != nullptr) {
    (*forward)[0] = cp * cy;
    (*forward)[1] = cp * sy;
    (*forward)[2] = -sp;
  }
  if (right != nullptr) {
    (*right)[0] = -sr * sp * cy - cr * -sy;
    (*right)[1] = -sr * sp * sy - cr * cy;
    (*right)[2] = -sr * cp;
  }
  if (up != nullptr) {
    (*up)[0] = cr * sp * cy + -sr * -sy;
    (*up)[1] = cr * sp * sy + -sr * cy;
    (*up)[2] = cr * cp;
  }
}

void updateViewModelBob(ViewModelBobState& state, float speed2d,
  float curTime, float frameTime, const ViewModelBobConfig& config) {
  if (!std::isfinite(speed2d) || !std::isfinite(curTime) || !std::isfinite(frameTime)) {
    return;
  }
  if (frameTime <= 0.0f) return;

  // [S] tf_weaponbase.cpp:4285-4294: clamp bobUp and bobCycle away from zero.
  // [S] tf_weaponbase.cpp:4298,4305-4319: bail out when frametime is 0, take
  // Length2D of the local velocity, cap the per-step change with
  // dt * 320.0f before the -320..320 clamp, then advance bobTime by
  // dt * RemapVal(speed, 0, 320, 0, 1) -- standing still therefore freezes
  // the cycle instead of letting it drift.
  float bobUp = config.bobUp > 0.0f ? config.bobUp : 0.01f;
  if (bobUp >= 1.0f) bobUp = 0.99f;
  const float bobCycle = config.bobCycle > 0.0f ? config.bobCycle : 0.01f;
  const float maxSpeed = config.maxSpeed > 0.0f ? config.maxSpeed : 320.0f;

  // No first-frame seeding: [S] leaves m_flLastBobTime zero-initialised
  // (BobState_t, tf_weaponbase.h:66-82), so the first dt is curtime itself and
  // the speed clamp at :4306 opens all the way at once. frameTime is still used
  // for the [S] :4298 frametime==0 bail-out above and for the isfinite() test.
  const float dt = std::max(0.0f, curTime - state.lastBobTime);
  const float maxSpeedDelta = dt * maxSpeed;

  float speed = std::clamp(speed2d,
    state.lastSpeed - maxSpeedDelta, state.lastSpeed + maxSpeedDelta);
  speed = std::clamp(speed, -maxSpeed, maxSpeed);
  state.lastSpeed = speed;

  const float bobOffset = remapVal(speed, 0.0f, maxSpeed, 0.0f, 1.0f);
  state.bobTime += dt * bobOffset;
  state.lastBobTime = curTime;

  state.verticalBob = computeBobWave(state.bobTime, bobCycle, bobUp, speed, config.bobScale);
  state.lateralBob = computeBobWave(state.bobTime, bobCycle * 2.0f, bobUp, speed, config.bobScale);
}

void applyViewModelBob(std::array<float, 3>& origin, std::array<float, 3>& angles,
  const ViewModelBobState& state) {
  if (!std::isfinite(state.verticalBob) || !std::isfinite(state.lateralBob)) return;

  std::array<float, 3> forward{};
  std::array<float, 3> right{};
  viewModelAngleVectors(angles, &forward, &right, nullptr);

  // [S] tf_weaponbase.cpp:4374-4384 -- forward VectorMA at :4374, origin[2]
  // at :4377, ROLL/PITCH/YAW at :4380-4382, right VectorMA at :4384. Applied
  // at [S] game/shared/baseviewmodel_shared.cpp:402 (the weapon's own bob)
  // and :409 (off-hand models), both before the lag at :413.
  for (int i = 0; i < 3; ++i) {
    origin[i] += forward[i] * (state.verticalBob * 0.4f);
  }
  origin[2] += state.verticalBob * 0.1f;

  angles[2] += state.verticalBob * 0.5f;  // ROLL
  angles[0] -= state.verticalBob * 0.4f;  // PITCH
  angles[1] -= state.lateralBob * 0.3f;   // YAW

  for (int i = 0; i < 3; ++i) {
    origin[i] += right[i] * (state.lateralBob * 0.2f);
  }
}

void applyViewModelLag(std::array<float, 3>& origin,
  const std::array<float, 3>& angles,
  ViewModelLagState& state,
  float curTime,
  const ViewModelLagConfig& config) {
  // [S] tf_viewmodel.cpp:93-96: disabled when cl_wpn_sway_interp <= 0. (The
  // source also returns inside prediction at :88-91; this module has no
  // prediction pass, so the caller owns that decision.)
  if (!std::isfinite(config.swayInterp) || config.swayInterp <= 0.0f
      || !std::isfinite(curTime) || !std::isfinite(config.swayScale)) {
    return;
  }
  for (float v : angles) {
    if (!std::isfinite(v)) return;
  }

  // [S] tf_viewmodel.cpp:103-107: remember the current angles, note them in a
  // history keyed on curtime, then interpolate back swayInterp seconds. The
  // source hides that history in CLagAnglesHistory; the samples kept here
  // are what the interpolation needs, so a seek can rebuild them from ticks.
  if (!state.history.empty() && curTime < state.history.back().time) {
    state.history.clear();
  }
  if (state.history.empty() || curTime > state.history.back().time) {
    state.history.push_back(ViewModelAngleSample{curTime, angles});
  } else {
    state.history.back().angles = angles;
  }

  // Prune samples older than 2 * swayInterp while keeping at least one bracketing sample.
  const float keepCutoff = curTime - config.swayInterp * 2.0f;
  while (state.history.size() > 2 && state.history[1].time <= keepCutoff) {
    state.history.pop_front();
  }

  const float targetTime = curTime - config.swayInterp;
  std::array<float, 3> lagged = state.history.front().angles;
  if (targetTime >= state.history.back().time) {
    lagged = state.history.back().angles;
  } else if (targetTime > state.history.front().time) {
    for (std::size_t i = 1; i < state.history.size(); ++i) {
      const auto& prev = state.history[i - 1];
      const auto& next = state.history[i];
      if (targetTime <= next.time) {
        const float span = next.time - prev.time;
        const float t = span > 0.0f ? std::clamp((targetTime - prev.time) / span, 0.0f, 1.0f) : 0.0f;
        for (int c = 0; c < 3; ++c) {
          lagged[c] = prev.angles[c] + wrapAngleDelta(prev.angles[c], next.angles[c]) * t;
        }
        break;
      }
    }
  }
  state.laggedAngles = lagged;
  state.hasLaggedAngles = true;

  std::array<float, 3> forward{};
  std::array<float, 3> right{};
  std::array<float, 3> up{};
  viewModelAngleVectors(angles, &forward, &right, &up);

  // [S] tf_viewmodel.cpp:110-117: lagged minus current angle, its forward
  // vector, (1,0,0) - that forward scaled by cl_wpn_sway_scale (:116), then
  // origin += forward*x + right*-y + up*z (:117).
  const std::array<float, 3> negAngleDiff{
    -(lagged[0] - angles[0]),
    -(lagged[1] - angles[1]),
    -(lagged[2] - angles[2])
  };
  std::array<float, 3> laggedForward{};
  viewModelAngleVectors(negAngleDiff, &laggedForward, nullptr, nullptr);

  const float dx = (1.0f - laggedForward[0]) * config.swayScale;
  const float dy = (0.0f - laggedForward[1]) * config.swayScale;
  const float dz = (0.0f - laggedForward[2]) * config.swayScale;

  for (int i = 0; i < 3; ++i) {
    origin[i] += forward[i] * dx + right[i] * (-dy) + up[i] * dz;
  }
}

} // namespace tf2::native
