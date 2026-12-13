#include "grenade_barrel.h"

#include "animation_binding.h"

#include <cmath>
#include <cstdio>

namespace tf2::native {
namespace {

constexpr std::array<float, 12> kIdentity3x4 = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};

bool finiteTransform(const std::array<float, 12>& m) {
  for (const float value : m) {
    if (!std::isfinite(value)) return false;
  }
  return true;
}

// Column-major 4x4 (the renderer's bone layout) -> row-major 3x4 (v' = M*v).
// The pairing is the inverse of the one native/src/wearable_pose.cpp:139-144
// writes, so a matrix that round-trips through here is the same matrix.
std::array<float, 12> toAffine(const std::array<float, 16>& m) {
  return {m[0], m[4], m[8], m[12],
          m[1], m[5], m[9], m[13],
          m[2], m[6], m[10], m[14]};
}

std::array<float, 16> toColumnMajor(const std::array<float, 12>& r) {
  return {r[0], r[4], r[8], 0.0f,
          r[1], r[5], r[9], 0.0f,
          r[2], r[6], r[10], 0.0f,
          r[3], r[7], r[11], 1.0f};
}

// The inverse of an affine 3x4: R^-1 and -R^-1 t. Returns false rather than
// producing a matrix when the linear part is singular or not finite -- an
// inverse bind that cannot be inverted is a broken asset, and the caller must
// then NOT rotate that bone (a guessed inverse throws geometry across the map,
// the same failure the wearable merge documents at
// native/src/wearable_pose.cpp:34-52).
bool invertAffine(const std::array<float, 12>& m, std::array<float, 12>& out) {
  if (!finiteTransform(m)) return false;
  const float a = m[0], b = m[1], c = m[2];
  const float d = m[4], e = m[5], f = m[6];
  const float g = m[8], h = m[9], i = m[10];
  const float det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
  if (!std::isfinite(det) || std::fabs(det) < 1e-9f) return false;
  const float inv = 1.0f / det;
  out[0] = (e * i - f * h) * inv;
  out[1] = (c * h - b * i) * inv;
  out[2] = (b * f - c * e) * inv;
  out[4] = (f * g - d * i) * inv;
  out[5] = (a * i - c * g) * inv;
  out[6] = (c * d - a * f) * inv;
  out[8] = (d * h - e * g) * inv;
  out[9] = (b * g - a * h) * inv;
  out[10] = (a * e - b * d) * inv;
  out[3] = -(out[0] * m[3] + out[1] * m[7] + out[2] * m[11]);
  out[7] = -(out[4] * m[3] + out[5] * m[7] + out[6] * m[11]);
  out[11] = -(out[8] * m[3] + out[9] * m[7] + out[10] * m[11]);
  return finiteTransform(out);
}

std::array<float, 12> rotationZ(float radians) {
  const float c = std::cos(radians);
  const float s = std::sin(radians);
  return {c, -s, 0.0f, 0.0f,
          s, c, 0.0f, 0.0f,
          0.0f, 0.0f, 1.0f, 0.0f};
}

// The barrel's own frame in model space. The merge stores skin = frame *
// poseToBone (native/include/wearable_pose.h:31), so the frame is the stored
// skin with the inverse bind removed -- which is why the caller passes the same
// bone table the merge was built from.
bool barrelFrameInModel(const std::array<float, 16>& skin,
                        const std::array<float, 12>& poseToBone,
                        std::array<float, 12>& frame) {
  std::array<float, 12> inverseBind;
  if (!invertAffine(poseToBone, inverseBind)) return false;
  frame = multiplyTransforms(toAffine(skin), inverseBind);
  return finiteTransform(frame);
}

// True when the bone at `index` sits below a bone already marked attached. The
// bones arrive in the model's own order and a parent always precedes its
// children, so one forward pass settles every bone; a cycle simply never
// satisfies the rule and the bogus bone is not rotated.
bool attachedThroughParent(const std::vector<WearableBoneBinding>& bones, std::size_t index,
                           const std::vector<std::uint8_t>& attached) {
  const auto parent = bones[index].parent;
  if (parent < 0) return false;
  const auto parentIndex = static_cast<std::size_t>(parent);
  if (parentIndex >= bones.size() || parentIndex == index) return false;
  return attached[parentIndex] != 0;
}

}  // namespace

float grenadeBarrelHermiteSpline(float p1, float p2, float d1, float d2, float t) {
  const float tt = t * t;
  const float ttt = tt * t;
  const float h00 = 2.0f * ttt - 3.0f * tt + 1.0f;
  const float h10 = ttt - 2.0f * tt + t;
  const float h01 = -2.0f * ttt + 3.0f * tt;
  const float h11 = ttt - tt;
  return h00 * p1 + h10 * d1 + h01 * p2 + h11 * d2;
}

float grenadeBarrelPartialDegrees(float phase) {
  if (!std::isfinite(phase) || phase <= 0.0f) return 0.0f;
  const auto& points = GrenadeBarrelCurve::kPoints;
  if (phase >= points.back()[0]) return points.back()[1];
  for (std::size_t segment = 0; segment + 1 < points.size(); ++segment) {
    const auto& first = points[segment];
    const auto& second = points[segment + 1];
    if (phase < first[0] || phase > second[0]) continue;
    const float span = second[0] - first[0];
    if (!(span > 0.0f)) return second[1];
    // UpdateBarrelMovement's own interpolation step,
    // tf_weapon_grenadelauncher.cpp:645-655: the segment-local fraction, then the
    // Hermite between the two control values with their authored tangents.
    const float partial = (phase - first[0]) / span;
    return grenadeBarrelHermiteSpline(first[1], second[1], first[2], second[2], partial);
  }
  return points.back()[1];
}

GrenadeBarrelAngle evaluateGrenadeBarrelAngle(const GrenadeBarrelInput& input) {
  GrenadeBarrelAngle out;
  if (!input.haveCurrent || !input.haveGoal) {
    out.reason = "barrel-props-missing";
    return out;
  }
  if (!(input.tickRate > 0.0f) || !std::isfinite(input.tickRate)) {
    out.reason = "tick-rate-invalid";
    return out;
  }
  if (input.current < 0 || input.goal < 0
      || input.current >= GrenadeBarrelCurve::kTubeCount
      || input.goal >= GrenadeBarrelCurve::kTubeCount) {
    // TF_TUBE_COUNT is six. A property outside it is a decode fault, not a
    // sixth-and-a-half tube, and inventing an angle for it would hide the fault.
    out.reason = "tube-out-of-range";
    return out;
  }
  constexpr float kDegreesToRadians = 3.14159265358979323846f / 180.0f;
  out.valid = true;
  out.tube = input.current;
  if (input.current == input.goal) {
    // UpdateBarrelMovement returns before touching the partial term: the drum is
    // settled on this tube.
    out.settled = true;
    out.phase = 1.0f;
    out.baseDegrees = GrenadeBarrelCurve::kDegreesPerTube * static_cast<float>(input.current);
    out.angleDegrees = out.baseDegrees;
    out.angleRadians = out.angleDegrees * kDegreesToRadians;
    out.reason = "settled";
    return out;
  }
  // A negative elapsed time means the begin tick is ahead of the drawn tick -- a
  // seek backwards past the goal write. UpdateBarrelMovement would read a
  // negative tVal and index the table before its first point, so the fraction is
  // clamped: the drum sits at the base angle until the blend truly starts.
  const float elapsed = static_cast<float>(input.tick - input.blendBeginTick) / input.tickRate;
  out.elapsedSeconds = elapsed;
  const float phase = elapsed / GrenadeBarrelCurve::kRotationTimeSeconds;
  if (phase >= 1.0f) {
    // tf_weapon_grenadelauncher.cpp:657-661 and the server's copy at :706-709 --
    // once the window closes, current has advanced to goal and the extra
    // rotation is gone, so the drum snaps onto the new tube's base angle.
    out.settled = true;
    out.phase = 1.0f;
    out.tube = input.goal;
    out.baseDegrees = GrenadeBarrelCurve::kDegreesPerTube * static_cast<float>(input.goal);
    out.angleDegrees = out.baseDegrees;
    out.angleRadians = out.angleDegrees * kDegreesToRadians;
    out.reason = "advanced";
    return out;
  }
  out.phase = phase < 0.0f ? 0.0f : phase;
  out.partialDegrees = grenadeBarrelPartialDegrees(out.phase);
  out.baseDegrees = GrenadeBarrelCurve::kDegreesPerTube * static_cast<float>(input.current);
  out.angleDegrees = out.baseDegrees + out.partialDegrees;
  out.angleRadians = out.angleDegrees * kDegreesToRadians;
  out.reason = "blending";
  return out;
}

bool applyGrenadeBarrelRotation(std::vector<std::array<float, 16>>& skinMatrices,
                                const std::vector<WearableBoneBinding>& bones,
                                std::size_t barrelBone, float radians,
                                GrenadeBarrelApplyReport& report) {
  report = GrenadeBarrelApplyReport{};
  if (skinMatrices.size() != bones.size() || bones.empty()) {
    report.reason = "bone-table-mismatch";
    return false;
  }
  if (barrelBone >= bones.size()) {
    report.reason = "barrel-bone-out-of-range";
    return false;
  }
  if (!std::isfinite(radians)) {
    report.reason = "angle-not-finite";
    return false;
  }
  std::array<float, 12> frame;
  if (!barrelFrameInModel(skinMatrices[barrelBone], bones[barrelBone].poseToBone, frame)) {
    report.reason = "barrel-frame-unavailable";
    return false;
  }
  std::array<float, 12> inverseFrame;
  if (!invertAffine(frame, inverseFrame)) {
    report.reason = "barrel-frame-singular";
    return false;
  }
  // The delta is the rotation expressed in MODEL space: spin about the barrel's
  // own Z, about its own origin. One delta applied to the barrel and to every
  // piece rigidly attached to it keeps a child whose merged matrix is literally
  // its parent's matrix (native/src/wearable_pose.cpp:118-123) attached; a
  // per-bone recomposition from that shared matrix would slide it off.
  const std::array<float, 12> delta =
    multiplyTransforms(multiplyTransforms(frame, rotationZ(radians)), inverseFrame);

  std::vector<std::uint8_t> attached(bones.size(), 0);
  attached[barrelBone] = 1;
  for (std::size_t index = 0; index < bones.size(); ++index) {
    if (index == barrelBone) continue;
    if (attachedThroughParent(bones, index, attached)) attached[index] = 1;
  }

  std::vector<std::array<float, 16>> updated;
  updated.reserve(skinMatrices.size());
  for (std::size_t index = 0; index < skinMatrices.size(); ++index) {
    if (attached[index] == 0) {
      updated.push_back(skinMatrices[index]);
      continue;
    }
    const auto rotated = multiplyTransforms(delta, toAffine(skinMatrices[index]));
    if (!finiteTransform(rotated)) {
      // One non-finite element rejects the renderer's WHOLE bone upload
      // (Renderer::uploadBoneMatrices, native/src/native_renderer_entity.cpp:78-86),
      // which would take every skinned body in the frame with it. Refuse the whole
      // update instead.
      report.reason = "result-not-finite";
      return false;
    }
    updated.push_back(toColumnMajor(rotated));
  }
  skinMatrices = std::move(updated);
  report.applied = true;
  report.reason = "applied";
  report.barrelBone = barrelBone;
  std::size_t rotated = 0;
  for (const auto flag : attached) {
    if (flag != 0) ++rotated;
  }
  report.rotatedBones = rotated;
  report.descendants = rotated == 0 ? 0 : rotated - 1;
  return true;
}

// ------------------------------------------------------------------ self-test
namespace {

bool closeTo(float a, float b, float tolerance) {
  return std::fabs(a - b) <= tolerance;
}

}  // namespace

std::size_t runGrenadeBarrelSelftest(std::vector<std::string>& report) {
  std::size_t failures = 0;
  const auto check = [&](bool ok, const char* name) {
    if (!ok) ++failures;
    char line[192];
    std::snprintf(line, sizeof(line), "grenade_barrel_selftest %s %s", name, ok ? "PASS" : "FAIL");
    report.emplace_back(line);
  };

  // 1. The spline reproduces the authored control points, so the table read out
  //    of tf_weapon_grenadelauncher.cpp:35-40 is the table evaluated here.
  check(closeTo(grenadeBarrelPartialDegrees(0.0f), 0.0f, 1e-4f), "curve-start");
  check(closeTo(grenadeBarrelPartialDegrees(GrenadeBarrelCurve::kPoints[1][0]),
                GrenadeBarrelCurve::kPoints[1][1], 1e-3f), "curve-mid-point");
  check(closeTo(grenadeBarrelPartialDegrees(1.0f), 60.0f, 1e-4f), "curve-end");

  // 2. It OVERSHOOTS: 63.546 degrees at three quarters is the authored bump, and
  //    a straight line between 0 and 60 would have gone red here.
  check(closeTo(grenadeBarrelPartialDegrees(0.7519f), 63.546f, 1e-3f), "curve-overshoot");
  const float quarter = grenadeBarrelPartialDegrees(0.25f);
  const float halfway = grenadeBarrelPartialDegrees(0.5f);
  check(halfway > quarter, "curve-increasing");

  // 3. A settled pair: current == goal, no blend, the base angle alone.
  GrenadeBarrelInput settled;
  settled.haveCurrent = true;
  settled.haveGoal = true;
  settled.current = 3;
  settled.goal = 3;
  settled.tickRate = 66.6667f;
  settled.blendBeginTick = 100;
  settled.tick = 200;
  const auto settledAngle = evaluateGrenadeBarrelAngle(settled);
  check(settledAngle.valid && settledAngle.settled, "settled-valid");
  check(closeTo(settledAngle.angleDegrees, 180.0f, 1e-3f), "settled-base-180");
  check(closeTo(settledAngle.partialDegrees, 0.0f, 1e-6f), "settled-no-partial");

  // 4. The demo's own pair spacing: goal written at T, current 18 ticks later.
  //    Halfway through that window the angle sits between the two bases, and at
  //    T+18 it has advanced to the goal's base exactly. This is the positive
  //    control the tube census measured (entity 289: 12106 (0,1) -> 12124 (1,1)).
  GrenadeBarrelInput blending = settled;
  blending.current = 0;
  blending.goal = 1;
  blending.blendBeginTick = 12106;
  blending.tick = 12115;
  const auto midway = evaluateGrenadeBarrelAngle(blending);
  check(midway.valid && !midway.settled, "blend-open");
  check(midway.angleDegrees > 0.0f && midway.angleDegrees < 60.0f, "blend-between-bases");
  check(closeTo(midway.elapsedSeconds, 9.0f / 66.6667f, 1e-3f), "blend-elapsed");
  blending.tick = 12124;
  const auto closed = evaluateGrenadeBarrelAngle(blending);
  check(closed.settled && closeTo(closed.angleDegrees, 60.0f, 1e-3f), "blend-closes-on-goal");

  // 5. A seek backwards past the goal write keeps the base angle instead of
  //    indexing before the first control point.
  blending.tick = 12000;
  const auto rewound = evaluateGrenadeBarrelAngle(blending);
  check(rewound.valid && closeTo(rewound.partialDegrees, 0.0f, 1e-6f), "blend-rewound-clamped");

  // 6. Missing properties, an invalid rate and an out-of-range tube are all
  //    refusals -- never a zero-angle guess, which is indistinguishable in the
  //    picture from a correct settled drum at tube 0.
  GrenadeBarrelInput missing;
  check(!evaluateGrenadeBarrelAngle(missing).valid, "refuse-missing");
  GrenadeBarrelInput badRate = settled;
  badRate.tickRate = 0.0f;
  check(!evaluateGrenadeBarrelAngle(badRate).valid, "refuse-tick-rate");
  GrenadeBarrelInput badTube = settled;
  badTube.current = 6;
  check(!evaluateGrenadeBarrelAngle(badTube).valid, "refuse-tube-range");

  // 7. The rotation itself. Identity inverse binds, so the barrel's frame is the
  //    stored skin and a quarter turn about Z lands where the arithmetic says.
  std::vector<WearableBoneBinding> bones(2);
  bones[0].name = "weapon_bone";
  bones[0].parent = -1;
  bones[0].poseToBone = kIdentity3x4;
  bones[0].poseToBoneValid = true;
  bones[1].name = "procedural_chamber";
  bones[1].parent = 0;
  bones[1].poseToBone = kIdentity3x4;
  bones[1].poseToBoneValid = true;
  std::vector<std::array<float, 16>> skins = {
    {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1},
    {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1},
  };
  GrenadeBarrelApplyReport applied;
  const float halfPi = 3.14159265358979323846f * 0.5f;
  check(applyGrenadeBarrelRotation(skins, bones, 1, halfPi, applied), "rotate-applied");
  check(applied.rotatedBones == 1 && applied.descendants == 0, "rotate-only-barrel");
  // Column-major, so entry 0 is (0,0): cos(90)=0, entry 1 is row 1 column 0:
  // sin(90)=1, entry 4 is row 0 column 1: -sin(90)=-1.
  check(closeTo(skins[1][0], 0.0f, 1e-5f) && closeTo(skins[1][1], 1.0f, 1e-5f)
        && closeTo(skins[1][4], -1.0f, 1e-5f), "rotate-quarter-turn");
  check(closeTo(skins[0][0], 1.0f, 1e-6f) && closeTo(skins[0][1], 0.0f, 1e-6f), "rotate-leaves-root");

  // 8. A child of the barrel turns with it. Its stored matrix is the PARENT'S
  //    matrix -- the shape the merge produces when the child's name is not on the
  //    owner (native/src/wearable_pose.cpp:118-123) -- and it has to stay equal
  //    to the parent's after the rotation, not drift off it.
  bones.push_back({"weapon_bone_3", 1, kIdentity3x4, true});
  std::vector<std::array<float, 16>> withChild = {
    {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1},
    {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1},
    {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1},
  };
  GrenadeBarrelApplyReport childReport;
  check(applyGrenadeBarrelRotation(withChild, bones, 1, halfPi, childReport), "rotate-child-applied");
  check(childReport.rotatedBones == 2 && childReport.descendants == 1, "rotate-child-counted");
  bool same = true;
  for (std::size_t i = 0; i < 16; ++i) {
    if (!closeTo(withChild[1][i], withChild[2][i], 1e-5f)) same = false;
  }
  check(same, "rotate-child-follows");

  // 9. Refusals leave the matrices exactly as they were: a partially rotated
  //    drum is worse than an unrotated one, because nothing counts it.
  std::vector<std::array<float, 16>> untouched = skins;
  GrenadeBarrelApplyReport outOfRange;
  check(!applyGrenadeBarrelRotation(untouched, bones, 9, 1.0f, outOfRange), "refuse-bone-range");
  check(untouched == skins, "refuse-leaves-matrices");
  std::vector<std::array<float, 16>> mismatched = {skins[0]};
  GrenadeBarrelApplyReport mismatch;
  check(!applyGrenadeBarrelRotation(mismatched, bones, 1, 1.0f, mismatch), "refuse-table-size");
  std::vector<std::array<float, 16>> singular = skins;
  std::vector<WearableBoneBinding> broken = bones;
  broken[1].poseToBone = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
  GrenadeBarrelApplyReport singularReport;
  check(!applyGrenadeBarrelRotation(singular, broken, 1, 1.0f, singularReport), "refuse-singular-bind");

  return failures;
}

} // namespace tf2::native
