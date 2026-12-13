#pragma once

// ============================================================================
// CA-02c -- THE SINGLE-POINT INTERPOLATION CORE
//
// WHY THIS FILE EXISTS. CA-02a retains an entity's placement per packet and
// CA-02b answers "what pose does entity E have at scene time T". CA-02c is the
// one arithmetic step every consumer shares: given the two bracketing poses and
// the fraction between them, produce the ONE pose the body, its cosmetics, its
// weapon attachment, the overlay, the spectate relay and the dynamic brush
// consumers all read. Two consumers must never blend the same pair on their own,
// because a second lerp is free to round differently and put a hat 0.1 units off
// the head it belongs to.
//
// This header is deliberately arithmetic only: no rows, no index, no switch
// state, no clock. The CA-02b view decides WHICH two poses bracket the frame,
// and its hold rules decide whether a blend is allowed at all; this core only
// evaluates the blend the caller already decided to take. Keeping it a pure
// function of its arguments means a probe can pin it without a demo, and the
// product cannot grow a second, subtly different interpolation beside it.
//
// RESOLVED (owner ruling 2026-12-01 15:19): ONE ARITHMETIC, SHARED WITH CA-02b.
// Angles are blended as ONE rotation. The (pitch, yaw, roll) triple is converted
// to a quaternion, slerped along the shortest path, and converted back by the
// same inline helpers the already-merged CA-02b view uses
// (native/include/entity_interp_quat.h; Source AngleQuaternion / QuaternionSlerp
// / QuaternionMatrix + MatrixAngles). The old per-axis Euler shortest-arc formula
// is gone: it agreed with a joint slerp only in direction and could differ by a
// half turn, so it was a second answer for the same bracket. Every consumer --
// body, cosmetics, weapon attachment, overlay, spectate relay, dynamic brush --
// reads this one answer, and CA-02b's interpolatedTransform() calls the very same
// slerpAnglesDeg().
//
// CONTRACT
//   * InterpPose carries origin in map units and angles in DEGREES. Pitch, yaw
//     and roll are blended TOGETHER by slerpAnglesDeg(); there is no per-axis
//     angle path left (independent per-axis blends do not commute).
//   * slerpAnglesDeg() takes the SHORTEST path (the quaternion dot-sign flip), so
//     350 -> 10 at 0.5 passes through 0, not through 180. Its result is always in
//     the canonical atan2 range, so the midpoint reads 0 where the removed Euler
//     formula returned the angle-equivalent 360; consumers compare angles by
//     difference, never by numeric equality (-180 and 180 name one direction).
//   * frac is the caller's blend position, normally in [0, 1]. The core does not
//     clamp or extrapolate: CA-02b already decides that a blend is legal and a
//     no-blend answer is a hold, and inventing a second clamp here would let the
//     two layers disagree. frac = 0 reproduces the previous pose bit for bit
//     (angles and origin, -0.0 included), which is the "at an exact row tick"
//     answer and matches CA-02b's hold there.
//   * OFF-INERT. `!interpEnabled || teleported` returns `curr` unchanged, so a
//     disabled switch, or a pair the caller marked as a teleport, is bit-for-bit
//     the pose the caller already had. This is the default-off byte gate's
//     requirement: no consumer may see a moved value while the switch is off.
//
// normalizeAngleDeg() maps an angle in degrees into [-180, 180); the Source
// AngleNormalize convention. The 180 boundary maps to -180, and a full turn is
// removed, so 370 -> 10 and 7203.5 -> 3.5. Non-finite input propagates through
// normalizeAngleDeg() and through the blend arithmetic when frac != 0 (the
// caller reads live floats and reports them rather than inventing a fallback).
// The early-exit paths never reach that arithmetic: frac = 0 copies `prev` and
// the off/teleport cases copy `curr`, so a non-finite value in the pose that is
// NOT the copied one does not appear in the output.
//
// This core's own arithmetic uses no constant beyond a full turn and its half;
// every other number is an argument. The shared slerp's pi and near-identity
// cutoff live in native/include/entity_interp_quat.h, moved there unchanged.
// ============================================================================

#include "entity_interp_quat.h"

#include <cmath>

namespace tf2::native {

// One pose in the shape every consumer already has: m_vecOrigin, and angles in
// degrees from m_angEyeAngles / m_angRotation.
struct InterpPose {
  float origin[3] = {0.0f, 0.0f, 0.0f};
  float angles[3] = {0.0f, 0.0f, 0.0f};
};

// Wrap an angle in degrees into [-180, 180). 360 is a full turn; 180 and -180
// are the same direction, and the canonical representative is -180.
inline float normalizeAngleDeg(float angleDeg) {
  float wrapped = std::fmod(angleDeg, 360.0f);
  if (wrapped >= 180.0f) wrapped -= 360.0f;
  if (wrapped < -180.0f) wrapped += 360.0f;
  return wrapped;
}

// Blend a (pitch, yaw, roll) triple in degrees with the ONE arithmetic CA-02b
// uses. Angles are degrees at this boundary and quaternions only inside the
// shared header, so a consumer can never smuggle in an Euler convention. frac = 0
// copies `fromDeg` bit for bit (the -0.0f sign included), and bit-equal endpoints
// are copied rather than round-tripped.
inline void slerpAnglesDeg(const float fromDeg[3], const float toDeg[3],
                           float frac, float outDeg[3]) {
  interp_quat::slerpAnglesDeg(fromDeg, toDeg, static_cast<double>(frac), outDeg);
}

// The single evaluation point. Returns `curr` unchanged when interpolation is
// off or the caller has marked the pair as a teleport (CA-02b's hold verdict);
// otherwise blends position linearly and the angle triple by one quaternion
// slerp. frac = 0 is an exact copy of `prev`: CA-02b holds there, so no
// arithmetic (not even a quaternion round trip or a signed zero) may perturb it.
inline InterpPose evaluateSinglePointInterp(const InterpPose& prev,
                                            const InterpPose& curr,
                                            float frac,
                                            bool interpEnabled,
                                            bool teleported) {
  if (!interpEnabled || teleported) return curr;
  if (frac == 0.0f) return prev;

  InterpPose blended;
  for (int axis = 0; axis < 3; ++axis) {
    blended.origin[axis] =
        prev.origin[axis] + (curr.origin[axis] - prev.origin[axis]) * frac;
  }
  slerpAnglesDeg(prev.angles, curr.angles, frac, blended.angles);
  return blended;
}

}  // namespace tf2::native
