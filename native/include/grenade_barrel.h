#pragma once

#include "wearable_pose.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace tf2::native {

// ===========================================================================
// P0 (2026-12-05): THE GRENADE LAUNCHER'S ROTATING DRUM
//
// WHAT THIS IS. The grenade launcher's drum has six tubes. TF2 does not
// animate that drum with a sequence; it ROTATES THE procedural_chamber BONE
// procedurally, from two networked integers the demo already carries:
// DT_WeaponGrenadeLauncher.m_iCurrentTube and .m_iGoalTube. Source's rule is
// game/shared/tf/tf_weapon_grenadelauncher.cpp:
//
//   :635-677 UpdateBarrelMovement(): while goal != current,
//       tVal = (curtime - m_flBarrelRotateBeginTime) / 0.2666
//       tVal < 1 -> flPartialRotationDeg = Hermite_Spline over the table below
//       tVal >= 1 -> m_iCurrentTube = m_iGoalTube (the blend is over)
//       m_flBarrelAngle = DEG2RAD(60 * m_iCurrentTube + flPartialRotationDeg)
//   :679-698 ViewModelAttachmentBlending(): the barrel bone's ANGLE IS
//       REPLACED -- X and Y of the bone's Euler angles are kept, Z becomes
//       m_flBarrelAngle. First person therefore spins the drum about its own
//       local Z and leaves its aim untouched.
//   :622-630 OnDataChanged(): m_flBarrelRotateBeginTime is stamped on the tick
//       the pair TURNS unequal, which is the tick m_iGoalTube is written.
//
// WHAT THE DEMO ACTUALLY CARRIES. `demo_open_probe --tube-census` on
// E:/demo测试/koth_bagel_rc11/POV/testdemo111.dem, entity 289
// (CTFGrenadeLauncher): the pair is written in consecutive pairs, the GOAL
// first and the CURRENT 18 ticks later --
//   12106 (0,1) -> 12124 (1,1) -> 12146 (1,2) -> 12164 (2,2) -> 12187 (2,3)
//   -> 12205 (3,3) -> 12227 (3,4) -> 12245 (4,4)
// Eighteen ticks at 66.6667 tps is 0.2700 s, which is one 0.2666 s blend to
// within half a tick. That pair spacing is the positive control this feature is
// measured against: the pair is UNEQUAL at the goal write and EQUAL again 18
// ticks later, which is exactly what the curve below must reproduce.
//
// WHAT THIS MODULE DOES NOT DO. It does not decide WHICH entity is the weapon,
// it does not read the demo, and it does not touch a bone without being handed
// the bone table. The curve and the matrix insertion are the whole of it, so a
// gate can assert both without a device and without a recording.

// The authored table, copied verbatim from
// tf_weapon_grenadelauncher.cpp:35-44. X is the fraction of the blend, Y is the
// extra rotation in DEGREES on top of the tube base, Z is the tangent, and BOTH
// TANGENTS ARE ZERO -- so the spline is the standard cubic with zero end
// slopes, which is what `grenadeBarrelPartialDegrees` evaluates.
struct GrenadeBarrelCurve {
  // cProceduralBarrelRotationTime, tf_weapon_grenadelauncher.cpp:43.
  static constexpr float kRotationTimeSeconds = 0.2666f;
  // TF_TUBE_COUNT, tf_weapon_grenadelauncher.cpp:35.
  static constexpr std::int32_t kTubeCount = 6;
  // flBaseDeg = 60.0f * m_iCurrentTube, tf_weapon_grenadelauncher.cpp:670.
  static constexpr float kDegreesPerTube = 60.0f;
  // cProceduralBarrelRotationAnimationPoints[], tf_weapon_grenadelauncher.cpp:35-40.
  static constexpr std::array<std::array<float, 3>, 3> kPoints = {{
    {{0.0f, 0.0f, 0.0f}},
    {{0.7519f, 63.546f, 0.0f}},
    {{1.0f, 60.0f, 0.0f}},
  }};
};

// The engine's Hermite_Spline in its two-tangent form
// (public/mathlib/mathlib.h:1602-1607). With the table's zero tangents this is
// the plain cubic; the tangent terms are kept so the function is the operator
// it names rather than a special case of it.
float grenadeBarrelHermiteSpline(float p1, float p2, float d1, float d2, float t);

// Degrees of EXTRA rotation at `phase` in [0,1] of the blend, i.e. the
// value UpdateBarrelMovement calls flPartialRotationDeg. Clamped outside
// [0,1]: the caller only reaches it while tVal < 1.
float grenadeBarrelPartialDegrees(float phase);

// Everything the angle depends on, as the demo and the node provide it.
// `blendBeginTick` is the tick the pair turned unequal (the m_iGoalTube write
// tick, EntityPropertyValue::lastWriteTick); `tick` is the tick being drawn.
struct GrenadeBarrelInput {
  bool haveCurrent = false;
  bool haveGoal = false;
  std::int32_t current = 0;
  std::int32_t goal = 0;
  std::int32_t blendBeginTick = 0;
  float tickRate = 0.0f;   // the demo's own rate, not a constant
  std::int32_t tick = 0;   // server tick being drawn
};

// What UpdateBarrelMovement + ViewModelAttachmentBlending would have left in
// m_flBarrelAngle at that tick. `valid == false` means there is nothing to
// apply and `reason` says why -- never a zero-angle guess, because a missing
// property and a genuine 0 degrees look identical in the picture.
struct GrenadeBarrelAngle {
  bool valid = false;
  const char* reason = "barrel-props-missing";
  std::int32_t tube = 0;          // the tube the base degree comes from
  float phase = 0.0f;             // tVal, clamped to [0,1]
  float partialDegrees = 0.0f;    // the Hermite term
  float baseDegrees = 0.0f;       // 60 * tube
  float angleDegrees = 0.0f;      // m_flBarrelAngle *before* DEG2RAD
  float angleRadians = 0.0f;      // m_flBarrelAngle as the bone uses it
  bool settled = false;           // tVal >= 1: current has advanced to goal
  float elapsedSeconds = 0.0f;    // (tick - blendBeginTick) / tickRate
};

GrenadeBarrelAngle evaluateGrenadeBarrelAngle(const GrenadeBarrelInput& input);

// What one application changed, so a reading can count bones rather than trust
// the caller to know how deep the skeleton goes.
struct GrenadeBarrelApplyReport {
  bool applied = false;
  const char* reason = "not-applied";
  std::size_t barrelBone = 0;      // index in the weapon's bone order
  std::size_t rotatedBones = 0;    // the barrel plus every descendant of it
  std::size_t descendants = 0;     // rotatedBones - 1
};

// Inserts the barrel rotation into an ALREADY-MERGED weapon pose.
//
// `skinMatrices` is the merge's output for the weapon body: one column-major
// 4x4 per weapon render bone, each of the form frame * poseToBone (see
// native/include/wearable_pose.h:31). `bones` is the same weapon bone table, in
// the same index order, which is what supplies the inverse bind this function
// needs to place the rotation in the right space:
//
//   skin'[i] = skin[i] * inverse(poseToBone[i]) * RotZ(radians) * poseToBone[i]
//
// Rotating between the bone's frame and its inverse bind is the same rotation
// Source gets by replacing the bone's LOCAL quaternion -- the bone turns about
// its own Z while everything the inverse bind maps keeps its authored shape.
// Every bone whose parent chain reaches `barrelBone` is rotated with it, since
// in a skeleton a child's frame inherits its parent's orientation.
//
// The whole update is all-or-nothing: if any resulting matrix has a non-finite
// element the function restores nothing and returns false, because one
// non-finite bone rejects the renderer's entire bone upload
// (Renderer::uploadBoneMatrices, native/src/native_renderer_entity.cpp:78-86)
// and would take every skinned body in the frame with it.
bool applyGrenadeBarrelRotation(
  std::vector<std::array<float, 16>>& skinMatrices,
  const std::vector<WearableBoneBinding>& bones,
  std::size_t barrelBone,
  float radians,
  GrenadeBarrelApplyReport& report);

// --------------------------------------------------------------- self-test
// One line per check; returns the number of failures. Run by
// `demo_open_probe --grenade-barrel-selftest`.
std::size_t runGrenadeBarrelSelftest(std::vector<std::string>& report);

} // namespace tf2::native
