#include "viewmodel_bob.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <limits>

namespace {

int g_checks = 0;
int g_failures = 0;

void checkTrue(bool cond, const char* name) {
  ++g_checks;
  if (!cond) {
    ++g_failures;
    std::printf("FAIL %s\n", name);
  }
}

void checkNear(float actual, float expected, float tol, const char* name) {
  ++g_checks;
  if (!std::isfinite(actual) || std::fabs(actual - expected) > tol) {
    ++g_failures;
    std::printf("FAIL %s actual=%.6f expected=%.6f tol=%.6f\n", name, actual, expected, tol);
  }
}

// NOTE ON THE 41.8281217 PIN BELOW -- read before trusting it.
// This number is SELF-DERIVED: it is the output of the very closed form the
// implementation runs (2*atan(tan(54deg*pi/360)*0.75)*180/pi). A tightened
// tolerance on a self-derived pin can therefore only catch CONSTANT drift; it
// can never catch a wrong FORMULA. If the whole expression were written
// incorrectly, the pin would normally be re-derived from it and stay green --
// green by construction.
// What carries the formula is [S], cited in viewmodel_bob.h:22-30:
//   [S] game/client/view.cpp:1127  aspectRatio = GetScreenAspectRatio() * 0.75f; // / (4/3)
//   [S] game/client/view.cpp:1136  viewEye.fovViewmodel = ScaleFOVByWidthRatio( viewEye.fovViewmodel, aspectRatio );
// What the pin actually guards is drift, demonstrated by v3-mutation.sh:
//   M16 restores the old wrong pin 41.8165f   -> must go red at tol 1e-3
//   M17 drifts the 4:3 factor 0.75f->0.74992f -> must go red at tol 1e-3 (green at old 0.02)
// Do NOT cite this pin as independent evidence that the conversion is right.
void testCa04FovConversion() {
  float v = 0.0f;
  checkTrue(tf2::native::resolveViewModelVerticalFov(54.0f, v), "ca04_54_valid");
  checkNear(v, 41.8281217f, 1e-3f, "ca04_54_to_vertical_41_82");

  checkTrue(tf2::native::resolveViewModelVerticalFov(90.0f, v), "ca04_90_valid");
  checkNear(v, 73.7398f, 0.01f, "ca04_90_to_vertical_73_74");

  checkTrue(!tf2::native::resolveViewModelVerticalFov(0.0f, v), "ca04_zero_invalid");
  checkNear(v, 41.8281217f, 1e-3f, "ca04_zero_fallback_54");

  checkTrue(!tf2::native::resolveViewModelVerticalFov(
    std::numeric_limits<float>::quiet_NaN(), v), "ca04_nan_invalid");
  checkNear(v, 41.8281217f, 1e-3f, "ca04_nan_fallback_54");

  checkTrue(tf2::native::migrateViewModelFovToDemoDefault(80) == 54, "ca04_migrate_80");
  checkTrue(tf2::native::migrateViewModelFovToDemoDefault(90) == 54, "ca04_migrate_90");
  checkTrue(tf2::native::migrateViewModelFovToDemoDefault(70) == 70, "ca04_preserve_70");
}

void testAngleVectors() {
  std::array<float, 3> fwd{}, right{}, up{};
  tf2::native::viewModelAngleVectors({0.0f, 0.0f, 0.0f}, &fwd, &right, &up);
  checkNear(fwd[0], 1.0f, 1e-5f, "av_zero_fwd_x");
  checkNear(right[1], -1.0f, 1e-5f, "av_zero_right_y");
  checkNear(up[2], 1.0f, 1e-5f, "av_zero_up_z");

  tf2::native::viewModelAngleVectors({0.0f, 90.0f, 0.0f}, &fwd, &right, &up);
  checkNear(fwd[1], 1.0f, 1e-5f, "av_yaw90_fwd_y");
  checkNear(right[0], 1.0f, 1e-5f, "av_yaw90_right_x");
}

void testStationaryAndMovingBob() {
  tf2::native::ViewModelBobState st;
  const float dt = 0.015f;
  for (int t = 0; t < 20; ++t) {
    tf2::native::updateViewModelBob(st, 0.0f, t * dt, dt);
  }
  checkNear(st.verticalBob, 0.0f, 1e-6f, "bob_stationary_vertical_zero");
  checkNear(st.lateralBob, 0.0f, 1e-6f, "bob_stationary_lateral_zero");

  tf2::native::ViewModelBobState moving;
  float minV = 1e9f, maxV = -1e9f, minL = 1e9f, maxL = -1e9f;
  // 200 steps, not 120. The speed clamp at [S] :4306 opens by dt*320 per step, so
  // reaching the 320 cap alone takes 67 steps of dt=0.015, and the lateral wave
  // runs at bobCycle*2 -- twice the vertical period. At 120 steps the lateral
  // excursion is still 1.5038 wide (measured), so the [-0.64, 1.6] band pinned
  // below is not yet reachable; 200 steps (3.0 s) lets both waves complete a
  // full excursion. The window is a test artifact -- the reference reads no
  // clock -- so widening it does not weaken the assertion.
  for (int t = 0; t < 200; ++t) {
    tf2::native::updateViewModelBob(moving, 320.0f, t * dt, dt);
    minV = moving.verticalBob < minV ? moving.verticalBob : minV;
    maxV = moving.verticalBob > maxV ? moving.verticalBob : maxV;
    minL = moving.lateralBob < minL ? moving.lateralBob : minL;
    maxL = moving.lateralBob > maxL ? moving.lateralBob : maxL;
  }
  // At the default bobScale the wave is 0.3*s + 0.7*s*sin with s = speed*bobScale
  // = 1.6 once the speed cap is reached, so the reachable band is exactly
  // [-0.64, 1.6]. Pinning both ends is what makes this a wave test: the clamps
  // at [S] tf_weaponbase.cpp:4338/:4355 cannot bind at this scale (that is
  // testBobClampBindsAtHighScale's job) and a monotone implementation cannot
  // reach the lower end at all.
  checkNear(minV, -0.64f, 0.01f, "bob_moving_vertical_min");
  checkNear(maxV, 1.6f, 0.01f, "bob_moving_vertical_max");
  checkNear(minL, -0.64f, 0.01f, "bob_moving_lateral_min");
  checkNear(maxL, 1.6f, 0.01f, "bob_moving_lateral_max");
}

void testBobTickDeterminismAndSeek() {
  const float dt = 1.0f / 66.6666667f;
  auto speedFn = [](std::int32_t tick) -> float {
    return (tick >= 10 && tick <= 50) ? 280.0f : 120.0f;
  };

  tf2::native::ViewModelBobState continuous;
  for (std::int32_t t = 0; t <= 100; ++t) {
    tf2::native::updateViewModelBob(continuous, speedFn(t), t * dt, dt);
  }

  tf2::native::ViewModelBobState seeked;
  tf2::native::advanceViewModelBobTicks(seeked, 0, 100, dt, speedFn);

  checkNear(seeked.lastSpeed, continuous.lastSpeed, 0.0f, "seek_exact_lastSpeed");
  checkNear(seeked.bobTime, continuous.bobTime, 0.0f, "seek_exact_bobTime");
  checkNear(seeked.verticalBob, continuous.verticalBob, 0.0f, "seek_exact_verticalBob");
  checkNear(seeked.lateralBob, continuous.lateralBob, 0.0f, "seek_exact_lateralBob");
}

void testLagDefaultOffAndActive() {
  tf2::native::ViewModelLagState lag;
  std::array<float, 3> origin{1.0f, 2.0f, 3.0f};
  tf2::native::applyViewModelLag(origin, {10.0f, 45.0f, 0.0f}, lag, 1.0f);
  checkNear(origin[0], 1.0f, 0.0f, "lag_default_off_x");
  checkNear(origin[1], 2.0f, 0.0f, "lag_default_off_y");
  checkNear(origin[2], 3.0f, 0.0f, "lag_default_off_z");
  checkTrue(!lag.hasLaggedAngles, "lag_default_off_no_state");

  tf2::native::ViewModelLagConfig activeCfg;
  activeCfg.swayInterp = 0.1f;
  activeCfg.swayScale = 5.0f;
  tf2::native::applyViewModelLag(origin, {0.0f, 0.0f, 0.0f}, lag, 0.0f, activeCfg);
  tf2::native::applyViewModelLag(origin, {0.0f, 30.0f, 0.0f}, lag, 0.1f, activeCfg);
  checkTrue(lag.hasLaggedAngles, "lag_active_records_state");
  checkNear(lag.laggedAngles[1], 0.0f, 1e-4f, "lag_active_interp_100ms");
  // Pinned offsets for the 0.1 s / 30 degree yaw step above (swayScale 5). The
  // lagged angles are the t=0 sample, so the lagged forward is
  // AngleVectors(-(0,30,0)) = (0.8660254f, 0.5f, 0.0f); (1,0,0) minus that,
  // scaled by 5, gives dx = 0.669873f, dy = -2.5f, dz = 0, and the origin then
  // moves along the CURRENT forward/right ([S] tf_viewmodel.cpp:117).
  checkNear(origin[0], 2.8301270f, 1e-4f, "lag_active_origin_x");
  checkNear(origin[1], 0.1698730f, 1e-4f, "lag_active_origin_y");
  checkNear(origin[2], 3.0f, 1e-6f, "lag_active_origin_z");
}

// ---- pinned-value tests added after the C1 review (all numbers hand-derived
// from [S] tf_weaponbase.cpp:4268-4385 and tf_viewmodel.cpp:85-119).

// [S] :4306 flmaxSpeedDelta = dt * 320 caps how far the speed may move in one
// step, so a standstill player accelerates 4.8 units/s per 1/66.6667 s tick and
// only reaches the 320 cap after 67 ticks. Dropping the dt factor makes the
// first tick jump straight to the cap.
void testBobSpeedRampPinned() {
  const float dt = 1.0f / 66.6666667f;
  tf2::native::ViewModelBobState st;
  tf2::native::updateViewModelBob(st, 320.0f, dt, dt);
  checkNear(st.lastSpeed, 4.8f, 1e-3f, "bob_speed_ramp_tick1_4_8");
  for (int t = 2; t <= 67; ++t) {
    tf2::native::updateViewModelBob(st, 320.0f, static_cast<float>(t) * dt, dt);
  }
  checkNear(st.lastSpeed, 320.0f, 0.0f, "bob_speed_ramp_tick67_cap_320");
}

// [S] :4317-4319 advances bobTime by dt * RemapVal(speed, 0, 320, 0, 1), so a
// player at speed 0 freezes the cycle instead of letting it drift.
//
// Note the two phases: the velocity is itself rate limited (:4306,:4309), so
// releasing the input does NOT zero the speed in one tick -- it decays by
// dt*320 per tick and bobTime keeps advancing until the decay finishes. The
// freeze can only be asserted once lastSpeed has actually reached 0.
void testBobTimeFrozenWhenStationary() {
  const float dt = 0.015f;
  tf2::native::ViewModelBobState st;
  int t = 0;
  for (; t < 80; ++t) {  // ramp to the 320 cap (4.8 per tick)
    tf2::native::updateViewModelBob(st, 320.0f, static_cast<float>(t) * dt, dt);
  }
  checkNear(st.lastSpeed, 320.0f, 0.0f, "bob_freeze_phase_speed_at_cap");
  const float movingBobTime = st.bobTime;
  checkTrue(movingBobTime > 0.0f, "bob_time_advanced_while_moving");
  for (; t < 160; ++t) {  // decay to 0 (4.8 per tick), bobTime still advances
    tf2::native::updateViewModelBob(st, 0.0f, static_cast<float>(t) * dt, dt);
  }
  checkNear(st.lastSpeed, 0.0f, 0.0f, "bob_freeze_phase_speed_decayed_to_zero");
  checkTrue(st.bobTime > movingBobTime, "bob_time_advanced_during_decay");
  const float frozen = st.bobTime;
  for (; t < 180; ++t) {  // now truly stationary
    tf2::native::updateViewModelBob(st, 0.0f, static_cast<float>(t) * dt, dt);
  }
  checkNear(st.bobTime, frozen, 0.0f, "bob_time_frozen_at_zero_speed");
  checkNear(st.verticalBob, 0.0f, 1e-6f, "bob_vertical_zero_at_zero_speed");
  checkNear(st.lateralBob, 0.0f, 1e-6f, "bob_lateral_zero_at_zero_speed");
}

// bobScale 100 with the 320 cap makes the raw wave 32000 * (0.3 +/- 0.7), far
// outside the [S] :4338/:4355 [-7, 4] clamps, so both bounds are hit exactly.
void testBobClampBindsAtHighScale() {
  const float dt = 0.015f;
  tf2::native::ViewModelBobConfig config;
  config.bobScale = 100.0f;
  tf2::native::ViewModelBobState st;
  float minV = 1e9f, maxV = -1e9f, minL = 1e9f, maxL = -1e9f;
  for (int t = 0; t < 200; ++t) {
    tf2::native::updateViewModelBob(st, 320.0f, static_cast<float>(t) * dt, dt, config);
    if (st.verticalBob < minV) minV = st.verticalBob;
    if (st.verticalBob > maxV) maxV = st.verticalBob;
    if (st.lateralBob < minL) minL = st.lateralBob;
    if (st.lateralBob > maxL) maxL = st.lateralBob;
  }
  checkNear(minV, -7.0f, 0.0f, "bob_clamp_vertical_min_exact");
  checkNear(maxV, 4.0f, 0.0f, "bob_clamp_vertical_max_exact");
  checkNear(minL, -7.0f, 0.0f, "bob_clamp_lateral_min_exact");
  checkNear(maxL, 4.0f, 0.0f, "bob_clamp_lateral_max_exact");
}

// Every coefficient of [S] AddViewModelBobHelper :4371-4384 pinned in one call:
// forward from the UNMODIFIED angles (:4371 runs before the angle writes),
// forward*vertical*0.4 (:4374), origin[2] += vertical*0.1 (:4377),
// ROLL += vertical*0.5 / PITCH -= vertical*0.4 / YAW -= lateral*0.3
// (:4380-4382), right*lateral*0.2 (:4384).
void testApplyBobPinnedOffsets() {
  tf2::native::ViewModelBobState st;
  st.verticalBob = 1.0f;
  st.lateralBob = 1.0f;
  std::array<float, 3> origin{10.0f, 20.0f, 30.0f};
  std::array<float, 3> angles{0.0f, 90.0f, 0.0f};
  tf2::native::applyViewModelBob(origin, angles, st);
  // yaw 90: forward = (0, 1, 0), right = (1, 0, 0), up = (0, 0, 1).
  checkNear(origin[0], 10.2f, 1e-4f, "apply_origin_x_right_0_2");
  checkNear(origin[1], 20.4f, 1e-4f, "apply_origin_y_forward_0_4");
  checkNear(origin[2], 30.1f, 1e-4f, "apply_origin_z_0_1");
  checkNear(angles[0], -0.4f, 1e-4f, "apply_pitch_minus_0_4");
  checkNear(angles[1], 89.7f, 1e-4f, "apply_yaw_minus_0_3");
  checkNear(angles[2], 0.5f, 1e-4f, "apply_roll_plus_0_5");
}

// KNOWN DEVIATION, pinned on purpose. With bobCycle 1, bobUp 0.25 and
// bobTime 1.25 the lateral wave sees cycle = 1.25 / 2.0 = 0.625, which maps to
// pi + pi*(0.625-0.25)/0.5 = 1.5*pi, sin = -1 -> 1.6*0.3 - 1.6*0.7 = -0.64.
// [S] :4341 subtracts (int)(bobTime/flBobCycle*2) DOUBLE periods, i.e.
// 1.25 - (int)(2.5)*2 = -2.75, while this helper subtracts (int)(bobTime/period)
// single periods with period = 2*bobCycle, i.e. 1.25 - 1*2 = -0.75. The phases
// therefore diverge at any bobUp other than the default 0.5 (the C1 review's
// derivation puts the [S] value at about +0.64 here; this test pins the helper,
// it does not claim the [S] number was re-derived independently). The two agree
// at the default cl_bobup 0.5 -- second half of this test:
// bobUp 0.5 -> 1.25*pi -> sin = -0.70710678 -> 0.48 - 0.791959 = -0.311959.
void testLateralWrapAtNonDefaultBobUp() {
  float dt = 0.015f;
  tf2::native::ViewModelBobConfig config;
  config.bobCycle = 1.0f;
  config.bobUp = 0.25f;
  tf2::native::ViewModelBobState st;
  st.lastSpeed = 320.0f;
  st.bobTime = 1.235f;
  tf2::native::updateViewModelBob(st, 320.0f, dt, dt, config);
  checkNear(st.bobTime, 1.25f, 1e-5f, "lateral_wrap_bobtime_1_25");
  checkNear(st.lateralBob, -0.640f, 1e-4f, "lateral_wrap_module_minus_0_64");

  tf2::native::ViewModelBobConfig defaultUp = config;
  defaultUp.bobUp = 0.5f;
  tf2::native::ViewModelBobState st2;
  st2.lastSpeed = 320.0f;
  st2.bobTime = 1.235f;
  tf2::native::updateViewModelBob(st2, 320.0f, dt, dt, defaultUp);
  checkNear(st2.lateralBob, -0.311959f, 1e-4f, "lateral_wrap_default_bobup_matches_source");
}

// bobUp >= 1.0 is clamped to 0.99 so the [S] :4330-4333 else branch stays
// reachable; bobUp = 1.0 would make it dead code. Pinned so the clamp cannot be
// dropped silently: with cycle = 0.995 the clamped form takes the else branch
// (1.5*pi, sin = -1, vertical = -0.64) while bobUp = 1.0 would stay on the first
// branch (3.1259 rad, sin = +0.0126, vertical = +0.494).
void testBobUpClampToOneIsPinned() {
  const float dt = 0.015f;
  tf2::native::ViewModelBobConfig config;
  config.bobUp = 1.0f;
  tf2::native::ViewModelBobState st;
  st.lastSpeed = 320.0f;
  st.bobTime = 0.781f;
  tf2::native::updateViewModelBob(st, 320.0f, dt, dt, config);
  checkNear(st.verticalBob, -0.640f, 1e-3f, "bob_bobup_one_clamped_to_0_99");
}

// A real seek: capture the state at tick 40 and fast-forward to 100, instead of
// replaying 0..100 through the helper. Both must be bit-identical, and the
// helper's range must be inclusive at both ends ([startTick .. targetTick]).
void testSeekFromMidTick() {
  const float dt = 1.0f / 66.6666667f;
  auto speedFn = [](std::int32_t tick) -> float {
    return (tick >= 60 && tick <= 90) ? 300.0f : 60.0f;
  };

  tf2::native::ViewModelBobState continuous;
  for (std::int32_t t = 0; t <= 100; ++t) {
    tf2::native::updateViewModelBob(continuous, speedFn(t), static_cast<float>(t) * dt, dt);
    if (t == 40) break;
  }
  tf2::native::ViewModelBobState resumed = continuous;
  tf2::native::advanceViewModelBobTicks(resumed, 41, 100, dt, speedFn);
  for (std::int32_t t = 41; t <= 100; ++t) {
    tf2::native::updateViewModelBob(continuous, speedFn(t), static_cast<float>(t) * dt, dt);
  }
  checkNear(resumed.lastSpeed, continuous.lastSpeed, 0.0f, "seek_mid_exact_lastSpeed");
  checkNear(resumed.bobTime, continuous.bobTime, 0.0f, "seek_mid_exact_bobTime");
  checkNear(resumed.verticalBob, continuous.verticalBob, 0.0f, "seek_mid_exact_verticalBob");
  checkNear(resumed.lateralBob, continuous.lateralBob, 0.0f, "seek_mid_exact_lateralBob");

  tf2::native::ViewModelBobState single;
  tf2::native::advanceViewModelBobTicks(single, 100, 100, dt, speedFn);
  checkNear(single.lastBobTime, 100.0f * dt, 0.0f, "seek_single_tick_inclusive_range");
}

// The yaw interpolation must take the short arc: 170 -> -170 is +20 degrees, not
// -340. A missing +/-180 fold puts the lagged yaw at 0 instead of 180.
void testLagShortArcWrap() {
  tf2::native::ViewModelLagConfig config;
  config.swayInterp = 0.1f;
  config.swayScale = 5.0f;
  tf2::native::ViewModelLagState lag;
  std::array<float, 3> origin{0.0f, 0.0f, 0.0f};
  tf2::native::applyViewModelLag(origin, {0.0f, 170.0f, 0.0f}, lag, 0.0f, config);
  tf2::native::applyViewModelLag(origin, {0.0f, -170.0f, 0.0f}, lag, 0.1f, config);
  tf2::native::applyViewModelLag(origin, {0.0f, -170.0f, 0.0f}, lag, 0.15f, config);
  checkTrue(lag.hasLaggedAngles, "lag_short_arc_records_state");
  checkNear(lag.laggedAngles[1], 180.0f, 1e-4f, "lag_short_arc_yaw_plus_20");
}

// The mirror of the case above: -170 -> 170 is -20 degrees, not +340. It exits
// through the `diff > 180` fold (:24), while 170 -> -170 exits through the
// `diff < -180` fold (:25); deleting only one of the two leaves the other test
// green, so both directions are pinned separately.
void testLagShortArcWrapMirror() {
  tf2::native::ViewModelLagConfig config;
  config.swayInterp = 0.1f;
  config.swayScale = 5.0f;
  tf2::native::ViewModelLagState lag;
  std::array<float, 3> origin{0.0f, 0.0f, 0.0f};
  tf2::native::applyViewModelLag(origin, {0.0f, -170.0f, 0.0f}, lag, 0.0f, config);
  tf2::native::applyViewModelLag(origin, {0.0f, 170.0f, 0.0f}, lag, 0.1f, config);
  tf2::native::applyViewModelLag(origin, {0.0f, 170.0f, 0.0f}, lag, 0.15f, config);
  checkTrue(lag.hasLaggedAngles, "lag_short_arc_mirror_records_state");
  checkNear(lag.laggedAngles[1], -180.0f, 1e-4f, "lag_short_arc_yaw_minus_20");
}

// [S] tf_viewmodel.cpp:93-96 returns for swayInterp <= 0, so both 0 and a
// negative value are a true off switch: no history, no state, no origin change.
void testLagSwayInterpNonPositiveIsOff() {
  const float values[2] = {0.0f, -1.0f};
  for (const float swayInterp : values) {
    tf2::native::ViewModelLagConfig config;
    config.swayInterp = swayInterp;
    tf2::native::ViewModelLagState lag;
    std::array<float, 3> origin{1.0f, 2.0f, 3.0f};
    tf2::native::applyViewModelLag(origin, {10.0f, 45.0f, 0.0f}, lag, 1.0f, config);
    checkNear(origin[0], 1.0f, 0.0f, "lag_nonpositive_off_x");
    checkNear(origin[1], 2.0f, 0.0f, "lag_nonpositive_off_y");
    checkNear(origin[2], 3.0f, 0.0f, "lag_nonpositive_off_z");
    checkTrue(!lag.hasLaggedAngles, "lag_nonpositive_off_no_state");
    checkTrue(lag.history.empty(), "lag_nonpositive_off_no_history");
  }
}

// [S] BobState_t is zero-initialised (tf_weaponbase.h:66-82) and nothing seeds
// m_flLastBobTime, so the first step's dt is curtime itself: 5.0 s here, which
// makes bobTime advance by 5 * RemapVal(100,0,320,0,1) = 5 * 0.3125 = 1.5625.
// Seeding lastBobTime to curTime - frameTime would give 0.0046875 instead.
void testFirstFrameUsesSourceZeroInit() {
  const float dt = 0.015f;
  tf2::native::ViewModelBobState st;
  tf2::native::updateViewModelBob(st, 100.0f, 5.0f, dt);
  checkNear(st.lastBobTime, 5.0f, 0.0f, "first_frame_lastBobTime_is_curtime");
  checkNear(st.bobTime, 1.5625f, 1e-5f, "first_frame_bobTime_uses_curtime_dt");
}

} // namespace

int main() {
  testCa04FovConversion();
  testAngleVectors();
  testStationaryAndMovingBob();
  testBobTickDeterminismAndSeek();
  testLagDefaultOffAndActive();
  testBobSpeedRampPinned();
  testBobTimeFrozenWhenStationary();
  testBobClampBindsAtHighScale();
  testApplyBobPinnedOffsets();
  testLateralWrapAtNonDefaultBobUp();
  testBobUpClampToOneIsPinned();
  testSeekFromMidTick();
  testLagShortArcWrap();
  testLagShortArcWrapMirror();
  testLagSwayInterpNonPositiveIsOff();
  testFirstFrameUsesSourceZeroInit();
  std::printf("SELFTEST=%s %d/%d passed\n",
    g_failures == 0 ? "PASS" : "FAIL", g_checks - g_failures, g_checks);
  return g_failures == 0 ? 0 : 1;
}
