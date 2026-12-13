#pragma once

// ============================================================================
// CA-02c: THE shared QAngle quaternion arithmetic, one copy for every consumer.
//
// WHY THIS FILE EXISTS. CA-02b's interpolatedTransform() blends entity angles by
// converting (pitch, yaw, roll) to a quaternion, slerping, and converting back
// (native/src/entity_interp_view.cpp before this move). The CA-02c single-point
// core must answer with the SAME arithmetic, not a second shortest-arc Euler
// formula that only agrees in direction and can differ by a half turn. The four
// helpers therefore live here, inline, and BOTH entity_interp_view.cpp and
// entity_interp.h include this file instead of each carrying a copy. There is
// exactly one arithmetic for the same pair of angles in the product.
//
// [S] Source semantics reproduced here:
//   game/client/interpolatedvar.h:1328  QAngle uses quaternion interpolation
//   mathlib/mathlib_base.cpp:2063       AngleQuaternion(const QAngle&, ...)
//   mathlib/mathlib_base.cpp:1605       QuaternionSlerp (align + slerp)
//   mathlib/mathlib_base.cpp:1509       QuaternionAlign (dot-sign flip)
//   mathlib/mathlib_base.cpp:1875       QuaternionMatrix
//   mathlib/mathlib_base.cpp:208        MatrixAngles(const matrix3x4_t&, float*)
//
// CONVENTIONS. angles[] is (pitch, yaw, roll) in DEGREES, the layout of
// m_angEyeAngles / m_angRotation and EntityTransformSample::angles. Quaternion is
// (x, y, z, w), the mathlib layout. Blending takes the SHORTEST path via the
// dot-sign flip, so 350 -> 10 yaw travels 20 degrees, not 340.
//
// The near-identity cutoff (dot > 0.9995) is the pre-existing CA-02b choice,
// moved here verbatim; CA-02c does not change the constant. Its relation to
// Source's threshold is the opposite of "just inside": dot > 0.9995 means
// (1 - cosom) < 5e-4, which is 500x LOOSER than Source's 1e-6 test
// (mathlib/mathlib_base.cpp:1628). The cutoff exists to avoid a sin(0) division;
// the wider near-identity region it accepts is the pre-existing behavior and is
// deliberately not tightened by this move.
// ============================================================================

#include <cmath>
#include <cstddef>
#include <cstring>

namespace tf2::native {
namespace interp_quat {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDegreesToRadians = kPi / 180.0;
constexpr double kRadiansToDegrees = 180.0 / kPi;

struct Quaternion {
  float x = 0.0f;
  float y = 0.0f;
  float z = 0.0f;
  float w = 1.0f;
};

inline Quaternion normalizeQuaternion(const Quaternion& q) {
  const double length = std::sqrt(static_cast<double>(q.x) * q.x
                                  + static_cast<double>(q.y) * q.y
                                  + static_cast<double>(q.z) * q.z
                                  + static_cast<double>(q.w) * q.w);
  if (!(length > 0.0)) return Quaternion{};
  const double inverse = 1.0 / length;
  Quaternion normalized;
  normalized.x = static_cast<float>(q.x * inverse);
  normalized.y = static_cast<float>(q.y * inverse);
  normalized.z = static_cast<float>(q.z * inverse);
  normalized.w = static_cast<float>(q.w * inverse);
  return normalized;
}

// Source's AngleQuaternion (mathlib), with QAngle laid out as (pitch, yaw, roll):
// the same order the transform rows store. Angles go through this function and
// back through quaternionAngles, so a blend never introduces a convention of its
// own.
inline Quaternion angleQuaternion(const float angles[3]) {
  const double halfYaw = static_cast<double>(angles[1]) * kDegreesToRadians * 0.5;
  const double halfPitch = static_cast<double>(angles[0]) * kDegreesToRadians * 0.5;
  const double halfRoll = static_cast<double>(angles[2]) * kDegreesToRadians * 0.5;
  const double sy = std::sin(halfYaw);
  const double cy = std::cos(halfYaw);
  const double sp = std::sin(halfPitch);
  const double cp = std::cos(halfPitch);
  const double sr = std::sin(halfRoll);
  const double cr = std::cos(halfRoll);
  Quaternion q;
  q.x = static_cast<float>(sr * cp * cy - cr * sp * sy);
  q.y = static_cast<float>(cr * sp * cy + sr * cp * sy);
  q.z = static_cast<float>(cr * cp * sy - sr * sp * cy);
  q.w = static_cast<float>(cr * cp * cy + sr * sp * sy);
  return q;
}

// Shortest-path spherical blend. The dot-sign flip is what makes a 350 -> 10
// degree yaw turn travel 20 degrees instead of 340.
inline Quaternion quaternionSlerp(const Quaternion& a, const Quaternion& b, double t) {
  double bx = b.x;
  double by = b.y;
  double bz = b.z;
  double bw = b.w;
  double dot = static_cast<double>(a.x) * bx + static_cast<double>(a.y) * by
             + static_cast<double>(a.z) * bz + static_cast<double>(a.w) * bw;
  if (dot < 0.0) {
    dot = -dot;
    bx = -bx;
    by = -by;
    bz = -bz;
    bw = -bw;
  }
  if (dot > 1.0) dot = 1.0;
  Quaternion blended;
  if (dot > 0.9995) {
    blended.x = static_cast<float>(a.x + (bx - a.x) * t);
    blended.y = static_cast<float>(a.y + (by - a.y) * t);
    blended.z = static_cast<float>(a.z + (bz - a.z) * t);
    blended.w = static_cast<float>(a.w + (bw - a.w) * t);
    return normalizeQuaternion(blended);
  }
  const double theta = std::acos(dot);
  const double sinTheta = std::sin(theta);
  const double weightA = std::sin((1.0 - t) * theta) / sinTheta;
  const double weightB = std::sin(t * theta) / sinTheta;
  blended.x = static_cast<float>(weightA * a.x + weightB * bx);
  blended.y = static_cast<float>(weightA * a.y + weightB * by);
  blended.z = static_cast<float>(weightA * a.z + weightB * bz);
  blended.w = static_cast<float>(weightA * a.w + weightB * bw);
  return normalizeQuaternion(blended);
}

// Shared MatrixAngles decomposition matching Source's mathlib layout: forward
// column is (m00, m01, m02) = (R[0][0], R[1][0], R[2][0]).
inline void matrixAngles(float m00, float m01, float m02,
                         float m10, float m11, float m12, float m22,
                         float angles[3]) {
  const float xyDistance = std::sqrt(m00 * m00 + m01 * m01);
  if (xyDistance > 0.001f) {
    angles[1] = static_cast<float>(std::atan2(static_cast<double>(m01),
                                              static_cast<double>(m00)) * kRadiansToDegrees);
    angles[0] = static_cast<float>(std::atan2(-static_cast<double>(m02),
                                              static_cast<double>(xyDistance)) * kRadiansToDegrees);
    angles[2] = static_cast<float>(std::atan2(static_cast<double>(m12),
                                              static_cast<double>(m22)) * kRadiansToDegrees);
    return;
  }
  angles[1] = static_cast<float>(std::atan2(-static_cast<double>(m10),
                                            static_cast<double>(m11)) * kRadiansToDegrees);
  angles[0] = static_cast<float>(std::atan2(-static_cast<double>(m02),
                                            static_cast<double>(xyDistance)) * kRadiansToDegrees);
  angles[2] = 0.0f;
}

// Source's QuaternionMatrix + MatrixAngles, so the blend comes back out in the
// same QAngle convention the rows went in with.
inline void quaternionAngles(const Quaternion& q, float angles[3]) {
  const float xx = q.x * q.x;
  const float yy = q.y * q.y;
  const float zz = q.z * q.z;
  const float m00 = 1.0f - 2.0f * yy - 2.0f * zz;
  const float m01 = 2.0f * q.x * q.y + 2.0f * q.w * q.z;
  const float m02 = 2.0f * q.x * q.z - 2.0f * q.w * q.y;
  const float m10 = 2.0f * q.x * q.y - 2.0f * q.w * q.z;
  const float m11 = 1.0f - 2.0f * xx - 2.0f * zz;
  // m20 and m21 are omitted under /W4 /WX (not read by the Euler extraction
  // below; they match Source's QuaternionMatrix layout).
  const float m12 = 2.0f * q.y * q.z + 2.0f * q.w * q.x;
  const float m22 = 1.0f - 2.0f * xx - 2.0f * yy;
  matrixAngles(m00, m01, m02, m10, m11, m12, m22, angles);
}

// THE single angle blend. One quaternion slerp of the whole (pitch, yaw, roll)
// triple -- never three independent per-axis blends, because rotations do not
// commute. This is the exact function interpolatedTransform() calls, so the core
// and the view cannot round a bracket differently.
//
// t == 0 copies `from` bit for bit (the "exact row tick" contract; a quaternion
// round trip is not bit-identical), and bit-equal endpoints are copied too rather
// than pushed through a round trip that could perturb their low bits.
inline void slerpAnglesDeg(const float from[3], const float to[3], double t,
                           float out[3]) {
  if (t == 0.0 || std::memcmp(from, to, sizeof(float) * 3u) == 0) {
    std::memcpy(out, from, sizeof(float) * 3u);
    return;
  }
  quaternionAngles(quaternionSlerp(angleQuaternion(from), angleQuaternion(to), t), out);
}

// Interpolates two row-major 3x4 entity world matrices via linear translation
// blend and shared quaternion slerp over the rotation block.
inline void slerpTransformRows(const float from[12], const float to[12], double t,
                               float out[12]) {
  if (t <= 0.0 || std::memcmp(from, to, sizeof(float) * 12u) == 0) {
    std::memcpy(out, from, sizeof(float) * 12u);
    return;
  }
  if (t >= 1.0) {
    std::memcpy(out, to, sizeof(float) * 12u);
    return;
  }
  float fromAngles[3]{};
  float toAngles[3]{};
  float blendedAngles[3]{};
  matrixAngles(from[0], from[4], from[8], from[1], from[5], from[9], from[10], fromAngles);
  matrixAngles(to[0], to[4], to[8], to[1], to[5], to[9], to[10], toAngles);
  slerpAnglesDeg(fromAngles, toAngles, t, blendedAngles);
  const Quaternion q = angleQuaternion(blendedAngles);
  const float xx = q.x * q.x;
  const float yy = q.y * q.y;
  const float zz = q.z * q.z;
  out[0] = 1.0f - 2.0f * yy - 2.0f * zz;
  out[1] = 2.0f * q.x * q.y - 2.0f * q.w * q.z;
  out[2] = 2.0f * q.x * q.z + 2.0f * q.w * q.y;
  out[4] = 2.0f * q.x * q.y + 2.0f * q.w * q.z;
  out[5] = 1.0f - 2.0f * xx - 2.0f * zz;
  out[6] = 2.0f * q.y * q.z - 2.0f * q.w * q.x;
  out[8] = 2.0f * q.x * q.z - 2.0f * q.w * q.y;
  out[9] = 2.0f * q.y * q.z + 2.0f * q.w * q.x;
  out[10] = 1.0f - 2.0f * xx - 2.0f * yy;
  const float f = static_cast<float>(t);
  out[3] = from[3] + (to[3] - from[3]) * f;
  out[7] = from[7] + (to[7] - from[7]) * f;
  out[11] = from[11] + (to[11] - from[11]) * f;
}

}  // namespace interp_quat
}  // namespace tf2::native
