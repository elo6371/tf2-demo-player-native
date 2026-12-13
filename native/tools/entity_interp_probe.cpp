// CA-02c single-point interpolation core probe (self-test; no D3D, no capture).
// Built as the entity_interp_probe target by native/cmake/tf2-probes-protocol.cmake.
//
// WHY A SELF-TEST. The core is six floats and one blend, but three of its
// properties are load-bearing for gates that do not exist yet:
//   * OFF-INERT: with the switch off (or the pair marked teleported) the answer
//     must be bit-for-bit `curr`. The default-off byte gate compares frames, and
//     any representation drift here moves a pixel with the feature off.
//   * ONE ARITHMETIC: the core must answer with the SAME quaternion slerp as the
//     already-merged CA-02b view. The old per-axis Euler shortest-arc formula is
//     gone. The equivalence suite below feeds the identical bracket through
//     interpolatedTransform() and evaluateSinglePointInterp() and asserts they
//     agree; the multi-axis case makes the two historical answers disagree by far
//     more than the tolerance, so a regression to Euler turns red.
//   * SHORTEST PATH: a yaw crossing 0 must take the 20 degree path, not the 340
//     degree one. A midpoint of 350 -> 10 is 0 (canonical atan2 range).
// The assertions write down the expected answer before the code runs, so a
// mistake is a red assertion instead of a player sliding through a wall later.
//
// Usage: entity_interp_probe [--self-test] [--self-test-verbose]
// Exit: 0 = every assertion held; 1 = one did not.

#include "demo_header.h"
#include "entity_interp.h"
#include "entity_interp_view.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;
bool g_verboseChecks = false;

// --self-test-verbose turns every assertion into one machine-readable line,
// "CHECK[<ordinal>] <label> = ok|fail", so a mutation runner can match the list
// one by one and cannot be satisfied by a suite that silently ran a shorter one.
void check(bool condition, const char* what) {
  ++g_checks;
  if (g_verboseChecks) {
    std::printf("CHECK[%d] %s = %s\n", g_checks, what, condition ? "ok" : "fail");
  }
  if (condition) return;
  ++g_failures;
  std::printf("SELF-TEST FAILED: %s\n", what);
}

bool sameBits(const float* left, const float* right, int count) {
  return std::memcmp(left, right, sizeof(float) * static_cast<std::size_t>(count)) == 0;
}

bool samePoseBits(const tf2::native::InterpPose& left,
                  const tf2::native::InterpPose& right) {
  return sameBits(left.origin, right.origin, 3) && sameBits(left.angles, right.angles, 3);
}

float shortestDeltaDeg(float fromDeg, float toDeg) {
  return tf2::native::normalizeAngleDeg(toDeg - fromDeg);
}

bool angleNear(float actualDeg, float expectedDeg, float epsDeg) {
  return std::fabs(shortestDeltaDeg(actualDeg, expectedDeg)) <= epsDeg;
}

bool near(float actual, float expected, float eps) {
  return std::fabs(actual - expected) <= eps;
}

bool finitePose(const tf2::native::InterpPose& pose) {
  for (int axis = 0; axis < 3; ++axis) {
    if (!std::isfinite(pose.origin[axis]) || !std::isfinite(pose.angles[axis])) return false;
  }
  return true;
}

bool anglesNear(const float actual[3], const float expected[3], float epsDeg) {
  for (int axis = 0; axis < 3; ++axis) {
    if (!angleNear(actual[axis], expected[axis], epsDeg)) return false;
  }
  return true;
}

bool originsNear(const float actual[3], const float expected[3], float eps) {
  for (int axis = 0; axis < 3; ++axis) {
    if (!near(actual[axis], expected[axis], eps)) return false;
  }
  return true;
}

tf2::native::InterpPose samePose() {
  tf2::native::InterpPose pose;
  pose.origin[0] = -1.25f; pose.origin[1] = 2.5f;  pose.origin[2] = 1000.0f;
  pose.angles[0] = -89.0f; pose.angles[1] = 179.5f; pose.angles[2] = 0.0f;
  return pose;
}

tf2::native::InterpPose axisPose(int axis, float angleDeg) {
  tf2::native::InterpPose pose;
  pose.angles[axis] = angleDeg;
  return pose;
}

// TEST-ONLY reference: the removed per-axis Euler shortest-arc arithmetic. It is
// kept here solely to prove the multi-axis case DISCRIMINATES between Euler and
// slerp; no product code calls it.
float eulerShortestArcDeg(float fromDeg, float toDeg, float frac) {
  if (frac == 0.0f) return fromDeg;
  return fromDeg + tf2::native::normalizeAngleDeg(toDeg - fromDeg) * frac;
}

void testNormalize() {
  using tf2::native::normalizeAngleDeg;
  check(normalizeAngleDeg(0.0f) == 0.0f, "normalize_zero");
  check(normalizeAngleDeg(370.0f) == 10.0f, "normalize_over_turn");
  check(normalizeAngleDeg(-370.0f) == -10.0f, "normalize_under_turn");
  check(normalizeAngleDeg(7203.5f) == 3.5f, "normalize_large");
  check(normalizeAngleDeg(359.5f) == -0.5f, "normalize_just_below_turn");
  check(normalizeAngleDeg(180.0f) == -180.0f, "normalize_half_turn_boundary");
  check(normalizeAngleDeg(-180.0f) == -180.0f, "normalize_negative_half_turn");
  check(std::isnan(normalizeAngleDeg(std::nanf(""))), "normalize_nan_propagates");
}

// The angle blend is one quaternion slerp of (pitch, yaw, roll). Pure single-axis
// pairs keep the angle-midpoint answer a reader expects, but in canonical form:
// 350 -> 10 now reports 0, not the angle-equivalent 360 the Euler path returned.
void testSlerpAngles() {
  using tf2::native::InterpPose;
  using tf2::native::evaluateSinglePointInterp;

  // Yaw across the seam: 350 -> 10 is +20, so the midpoint is 0. Measured it is
  // the canonical atan2 result -0.0 (the assertion compares by angle difference,
  // so the bit-level sign is not pinned here).
  const InterpPose upMid =
      evaluateSinglePointInterp(axisPose(1, 350.0f), axisPose(1, 10.0f), 0.5f, true, false);
  check(angleNear(upMid.angles[1], 0.0f, 1e-5f), "slerp_yaw_seam_up_mid_is_zero");
  // Measured at 0.25 the canonical value is -5 (the angle-equivalent 355), and
  // at 0.75 it is +5.
  check(angleNear(evaluateSinglePointInterp(axisPose(1, 350.0f), axisPose(1, 10.0f), 0.25f,
                                            true, false).angles[1],
                  355.0f, 1e-5f), "slerp_yaw_seam_up_quarter");
  check(angleNear(evaluateSinglePointInterp(axisPose(1, 350.0f), axisPose(1, 10.0f), 0.75f,
                                            true, false).angles[1],
                  5.0f, 1e-5f), "slerp_yaw_seam_up_three_quarter");

  // The same seam walked the other way.
  check(angleNear(evaluateSinglePointInterp(axisPose(1, 10.0f), axisPose(1, 350.0f), 0.5f,
                                            true, false).angles[1],
                  0.0f, 1e-5f), "slerp_yaw_seam_down_mid_is_zero");

  // 179 -> -179 is the shortest path through 180, not back through 0. Measured
  // the midpoint is +180 (atan2's positive half turn; normalizeAngleDeg would
  // name the same direction -180, which is why the check compares by difference).
  check(angleNear(evaluateSinglePointInterp(axisPose(1, 179.0f), axisPose(1, -179.0f), 0.5f,
                                            true, false).angles[1],
                  180.0f, 1e-5f), "slerp_yaw_seam_180_mid");

  // Pitch and roll are not special-cased; they go through the same slerp.
  // Measured roll 0 -> 90 at 0.5 is 44.999996, within the 1e-5 tolerance of the
  // expected 45 (the shortfall is float round-trip noise, not a convention).
  check(angleNear(evaluateSinglePointInterp(axisPose(0, -80.0f), axisPose(0, 80.0f), 0.5f,
                                            true, false).angles[0],
                  0.0f, 1e-5f), "slerp_pitch_mid");
  check(angleNear(evaluateSinglePointInterp(axisPose(2, 0.0f), axisPose(2, 90.0f), 0.5f,
                                            true, false).angles[2],
                  45.0f, 1e-5f), "slerp_roll_mid");

  // frac = 1 is angle-equivalent to `to` (the canonical value may be -10 for 350).
  check(angleNear(evaluateSinglePointInterp(axisPose(1, 10.0f), axisPose(1, 350.0f), 1.0f,
                                            true, false).angles[1],
                  350.0f, 1e-5f), "slerp_frac_one_equivalent");

  // frac = 0 is a bit copy of `prev`, including the sign of -0.0 in origin,
  // angles and deltas; a quaternion round trip would not preserve those bits.
  InterpPose prev;
  prev.origin[0] = -0.0f; prev.origin[1] = 12345.25f; prev.origin[2] = -3.5f;
  prev.angles[0] = 350.25f; prev.angles[1] = -0.0f; prev.angles[2] = -1.0f;
  InterpPose curr = prev;
  curr.origin[0] = 4.0f;
  curr.angles[1] = 10.0f;
  const InterpPose atZero = evaluateSinglePointInterp(prev, curr, 0.0f, true, false);
  check(samePoseBits(atZero, prev), "slerp_frac_zero_returns_prev_bits");
  check(sameBits(&atZero.angles[1], &prev.angles[1], 1),
        "slerp_frac_zero_preserves_negative_zero_angle");
  check(sameBits(&atZero.origin[0], &prev.origin[0], 1),
        "slerp_frac_zero_preserves_negative_zero_origin");
}

void testEvaluate() {
  using tf2::native::InterpPose;
  using tf2::native::evaluateSinglePointInterp;

  InterpPose prev;
  prev.origin[0] = 2.0f;  prev.origin[1] = 4.0f;  prev.origin[2] = 6.0f;
  prev.angles[0] = 10.0f; prev.angles[1] = 350.0f; prev.angles[2] = -170.0f;

  InterpPose curr;
  curr.origin[0] = 4.0f;  curr.origin[1] = 8.0f;  curr.origin[2] = 10.0f;
  curr.angles[0] = 30.0f; curr.angles[1] = 10.0f;  curr.angles[2] = 170.0f;

  // OFF: `curr` unchanged, bit for bit, whatever the pair looks like.
  const InterpPose off = evaluateSinglePointInterp(prev, curr, 0.5f, false, false);
  check(samePoseBits(off, curr), "off_returns_curr_bits");
  check(off.origin[0] == 4.0f && off.angles[1] == 10.0f, "off_returns_curr_values");

  // OFF wins even with a fraction that would otherwise move every field.
  const InterpPose offQuarter = evaluateSinglePointInterp(prev, curr, 0.25f, false, true);
  check(samePoseBits(offQuarter, curr), "off_and_teleported_returns_curr_bits");

  // ON + teleported: the caller's hold verdict wins over the blend.
  const InterpPose teleport = evaluateSinglePointInterp(prev, curr, 0.5f, true, true);
  check(samePoseBits(teleport, curr), "teleported_returns_curr_bits");

  // ON + frac = 0: the previous pose, bit for bit, both channels.
  const InterpPose zero = evaluateSinglePointInterp(prev, curr, 0.0f, true, false);
  check(samePoseBits(zero, prev), "on_frac_zero_returns_prev_bits");

  // ON + frac = 0.5: position midpoint (unchanged arithmetic). The angle answer
  // for this multi-axis pair is the slerp midpoint, asserted against the view in
  // testSlerpAgreesWithView; here we only pin origin and finiteness.
  const InterpPose mid = evaluateSinglePointInterp(prev, curr, 0.5f, true, false);
  check(near(mid.origin[0], 3.0f, 1e-6f) && near(mid.origin[1], 6.0f, 1e-6f)
        && near(mid.origin[2], 8.0f, 1e-6f), "on_mid_origin");
  check(finitePose(mid), "on_finite_stays_finite");

  // A pair that already agrees must stay put (adding a zero delta). The shared
  // blend copies bit-equal endpoints instead of round-tripping them.
  const InterpPose still = samePose();
  const InterpPose stillMid = evaluateSinglePointInterp(still, still, 0.5f, true, false);
  check(samePoseBits(stillMid, still), "on_mid_identical_poses_stay_bits");

  // Purity: the same arguments produce the same bits on every call.
  const InterpPose again = evaluateSinglePointInterp(prev, curr, 0.5f, true, false);
  check(samePoseBits(again, mid), "deterministic_same_args");

  // Non-canonical endpoints survive OFF bit for bit (NaN payload not required
  // to survive arithmetic; it is not arithmetic here).
  InterpPose wildPrev;
  wildPrev.origin[0] = -0.0f; wildPrev.origin[1] = 12345.25f; wildPrev.origin[2] = -3.5f;
  wildPrev.angles[0] = 7203.5f; wildPrev.angles[1] = -7203.5f; wildPrev.angles[2] = 181.0f;
  InterpPose wildCurr = wildPrev;
  wildCurr.angles[0] = 3.5f; wildCurr.angles[1] = -3.5f; wildCurr.angles[2] = -179.0f;
  const InterpPose wildOff = evaluateSinglePointInterp(wildPrev, wildCurr, 0.37f, false, false);
  check(samePoseBits(wildOff, wildCurr), "off_noncanonical_returns_curr_bits");
  const InterpPose wildTeleport = evaluateSinglePointInterp(wildPrev, wildCurr, 0.37f, true, true);
  check(samePoseBits(wildTeleport, wildCurr), "teleported_noncanonical_returns_curr_bits");

  // OFF must also be bit-identical with a NaN endpoint in `curr`: the early
  // return copies `curr`, so no arithmetic ever touches the NaN payload.
  InterpPose nanCurr = curr;
  nanCurr.origin[1] = std::nanf("");
  nanCurr.angles[2] = std::nanf("");
  const InterpPose nanOff = evaluateSinglePointInterp(prev, nanCurr, 0.5f, false, false);
  check(samePoseBits(nanOff, nanCurr), "off_nan_endpoint_returns_curr_bits");
}

// ---------------------------------------------------------------------------
// Core-vs-view equivalence. The same bracket goes through CA-02b's
// interpolatedTransform() and CA-02c's evaluateSinglePointInterp(); the answers
// must agree. Tolerance: 1e-5 degrees for angles, 1e-6 units for origin.
//
// Justification. The view probe already uses 1e-5f for this exact quaternion
// round trip: it is above the 1e-6..1e-5 float/double round-trip noise and far
// below the ~90 degree error a wrong dot sign or a 340 degree path produces. Both
// sides here call the SAME inline helper (native/include/entity_interp_quat.h),
// so the tolerance only has to absorb the float->double widening of frac, and
// the fractions used (0.25, 0.5, 0.75) widen exactly. Origin is the unchanged
// linear formula on identical inputs, hence 1e-6.
// ---------------------------------------------------------------------------

struct AnglePair {
  const char* name;
  float from[3];
  float to[3];
};

constexpr std::uint16_t kOrigin =
    static_cast<std::uint16_t>(tf2::native::kEntityTransformHasOrigin);
constexpr std::uint16_t kAngles =
    static_cast<std::uint16_t>(tf2::native::kEntityTransformHasAngles);

std::vector<tf2::native::EntityTransformSample> twoRowSeriesFor(
    const AnglePair& pair, std::uint16_t entity,
    const float fromOrigin[3], const float toOrigin[3]) {
  using tf2::native::EntityTransformSample;
  std::vector<EntityTransformSample> rows;
  EntityTransformSample a{};
  a.tick = 100;
  a.entityIndex = entity;
  a.generation = 1u;
  a.flags = static_cast<std::uint16_t>(kOrigin | kAngles);
  for (int axis = 0; axis < 3; ++axis) {
    a.origin[axis] = fromOrigin[axis];
    a.angles[axis] = pair.from[axis];
  }
  EntityTransformSample b = a;
  b.tick = 110;
  for (int axis = 0; axis < 3; ++axis) {
    b.origin[axis] = toOrigin[axis];
    b.angles[axis] = pair.to[axis];
  }
  rows.push_back(a);
  rows.push_back(b);
  return rows;
}

tf2::native::InterpPose poseFor(const AnglePair& pair, bool from) {
  tf2::native::InterpPose pose;
  for (int axis = 0; axis < 3; ++axis) {
    pose.angles[axis] = from ? pair.from[axis] : pair.to[axis];
  }
  return pose;
}

void testSlerpAgreesWithView() {
  using tf2::native::EntityInterpIndex;
  using tf2::native::EntityInterpolatedTransform;
  using tf2::native::EntityInterpLimits;
  using tf2::native::InterpPose;
  using tf2::native::buildEntityInterpIndex;
  using tf2::native::evaluateSinglePointInterp;
  using tf2::native::interpolatedTransform;

  // Pair 0 is the historical core fixture. Pair 1 is the DISCRIMINATOR: at
  // frac 0.5 the old per-axis Euler formula gives (30, -90, 40), while the joint
  // slerp is measured at (42.51, 70.51, 12.36) -- every axis differs, yaw by
  // ~161 degrees, so an Euler regression cannot pass the equivalence assertion.
  const AnglePair pairs[] = {
      {"euler_history", {10.0f, 350.0f, -170.0f}, {30.0f, 10.0f, 170.0f}},
      {"multi_axis", {10.0f, 0.0f, 20.0f}, {50.0f, 180.0f, 60.0f}},
  };
  const float fromOrigin[3] = {0.0f, 0.0f, 0.0f};
  const float toOrigin[3] = {12.0f, 24.0f, 36.0f};
  const double sceneTicks[3] = {102.5, 105.0, 107.5};  // exactly 0.25, 0.5, 0.75
  const float fracs[3] = {0.25f, 0.5f, 0.75f};
  const int kFractions = 3;

  for (int pairIndex = 0; pairIndex < 2; ++pairIndex) {
    const AnglePair& pair = pairs[pairIndex];
    const std::uint16_t entity = static_cast<std::uint16_t>(40u + pairIndex);
    for (int fractionIndex = 0; fractionIndex < kFractions; ++fractionIndex) {
      const std::vector<tf2::native::EntityTransformSample> rows =
          twoRowSeriesFor(pair, entity, fromOrigin, toOrigin);
      const EntityInterpIndex index = buildEntityInterpIndex(rows);
      EntityInterpLimits limits;
      limits.enabled = true;
      const EntityInterpolatedTransform view =
          interpolatedTransform(rows, index, entity, 1u, sceneTicks[fractionIndex], limits);
      // The view blends origins from fromOrigin to toOrigin, so the core's
      // inputs must carry those same origins; poseFor() alone leaves both at
      // (0,0,0) and the origin comparison would be a tautology that never
      // exercises the lerp (it failed for exactly that reason on 2026-12-01).
      InterpPose prevPose = poseFor(pair, true);
      InterpPose currPose = poseFor(pair, false);
      for (int axis = 0; axis < 3; ++axis) {
        prevPose.origin[axis] = fromOrigin[axis];
        currPose.origin[axis] = toOrigin[axis];
      }
      const InterpPose core = evaluateSinglePointInterp(
          prevPose, currPose, fracs[fractionIndex], true, false);

      char label[128];
      std::snprintf(label, sizeof(label), "view_%s_frac_%d_blends", pair.name, fractionIndex);
      check(view.valid && std::strcmp(view.source, "lerp") == 0
                && std::strcmp(view.reason, "ok") == 0,
            label);

      std::snprintf(label, sizeof(label), "core_matches_view_%s_frac_%d_angles",
                    pair.name, fractionIndex);
      check(anglesNear(core.angles, view.angles, 1e-5f), label);

      std::snprintf(label, sizeof(label), "core_matches_view_%s_frac_%d_origin",
                    pair.name, fractionIndex);
      check(originsNear(core.origin, view.origin, 1e-6f), label);
    }
  }

  // The discriminator, stated explicitly: the core's 0.5 answer for the
  // multi-axis pair must be far from the removed Euler formula's answer.
  const InterpPose core = evaluateSinglePointInterp(
      poseFor(pairs[1], true), poseFor(pairs[1], false), 0.5f, true, false);
  float euler[3];
  for (int axis = 0; axis < 3; ++axis) {
    euler[axis] = eulerShortestArcDeg(pairs[1].from[axis], pairs[1].to[axis], 0.5f);
  }
  float worstAngleDiffDeg = 0.0f;
  for (int axis = 0; axis < 3; ++axis) {
    const float diff = std::fabs(shortestDeltaDeg(core.angles[axis], euler[axis]));
    if (diff > worstAngleDiffDeg) worstAngleDiffDeg = diff;
  }
  check(worstAngleDiffDeg > 5.0f, "multi_axis_slerp_differs_from_euler");
  check(std::fabs(shortestDeltaDeg(core.angles[1], -90.0f)) > 45.0f,
        "multi_axis_yaw_is_not_the_euler_half_turn");

  // Absolute pin for the same midpoint, independent of the Euler and view checks
  // above: the measured canonical slerp is (42.51, 70.51, 12.36) degrees. A
  // tolerance of 0.05 deg covers the 2-decimal rounding of those expectations
  // (0.005 deg) plus the float/double round-trip noise (~1e-5) with >10x margin,
  // yet is four orders of magnitude below the ~161 deg yaw error any
  // self-consistent convention permutation (e.g. a swapped pitch/yaw/roll
  // extraction) produces, so such a permutation cannot satisfy this pin.
  const float multiAxisMid[3] = {42.51f, 70.51f, 12.36f};
  check(anglesNear(core.angles, multiAxisMid, 0.05f), "multi_axis_slerp_midpoint_absolute_pin");

  // And that same 0.5 answer is what the view produces.
  const std::uint16_t entity = static_cast<std::uint16_t>(41u);
  const std::vector<tf2::native::EntityTransformSample> rows =
      twoRowSeriesFor(pairs[1], entity, fromOrigin, toOrigin);
  const EntityInterpIndex index = buildEntityInterpIndex(rows);
  EntityInterpLimits limits;
  limits.enabled = true;
  const EntityInterpolatedTransform view =
      interpolatedTransform(rows, index, entity, 1u, 105.0, limits);
  check(view.valid && std::strcmp(view.source, "lerp") == 0, "multi_axis_view_blends");
  check(anglesNear(core.angles, view.angles, 1e-5f), "multi_axis_core_matches_view");
}

}  // namespace

int main(int argc, char** argv) {
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--self-test-verbose") == 0) {
      g_verboseChecks = true;
    } else if (std::strcmp(argv[i], "--self-test") == 0) {
      // The suite is the default; the flag exists so the gate's command shape
      // matches the other probes.
    }
  }
  testNormalize();
  testSlerpAngles();
  testEvaluate();
  testSlerpAgreesWithView();
  std::printf("SELFTEST=%s %d/%d passed\n",
              g_failures == 0 ? "PASS" : "FAIL", g_checks - g_failures, g_checks);
  return g_failures == 0 ? 0 : 1;
}
