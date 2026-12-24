#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "bsp_map.h"
#include "entity_model.h"

namespace tf2::native {

// Same rank-then-deref shape as readMapInt below (main.cpp:10139-10146): the
// selection rule is asked which slot wins, so this reader cannot drift from the
// model resolver's idea of which duplicate is freshest.
inline bool readIntSlot(const tf2::native::EntityState& state, const char* suffix, std::int32_t& out) {
  const auto* value = tf2::native::findPropertyCandidate(state, suffix);
  if (value == nullptr) return false;
  out = value->type == tf2::native::SendPropType::Int
    ? static_cast<std::int32_t>(value->intValue) : static_cast<std::int32_t>(value->x);
  return true;
}

inline std::int64_t readMapIntFast(const tf2::native::EntityState& state, const char* suffix, std::int64_t fallback) {
  const auto* value = tf2::native::findPropertyCandidate(state, suffix);
  if (value == nullptr) return fallback;
  if (value->type == tf2::native::SendPropType::Int) return value->intValue;
  if (value->type == tf2::native::SendPropType::Float && std::isfinite(value->x)) {
    return static_cast<std::int64_t>(value->x);
  }
  return fallback;
}

inline bool readClrRenderRgba(const tf2::native::EntityState& state, float outRgba[4], std::uint8_t& outAlpha) {
  const auto* value = tf2::native::findPropertyCandidate(state, "m_clrRender");
  if (value == nullptr) return false;
  if (value->type == tf2::native::SendPropType::Int) {
    const auto packed = static_cast<std::uint32_t>(value->intValue);
    const std::uint8_t r = static_cast<std::uint8_t>(packed & 0xffu);
    const std::uint8_t g = static_cast<std::uint8_t>((packed >> 8u) & 0xffu);
    const std::uint8_t b = static_cast<std::uint8_t>((packed >> 16u) & 0xffu);
    const std::uint8_t a = static_cast<std::uint8_t>((packed >> 24u) & 0xffu);
    outAlpha = a;
    outRgba[0] = static_cast<float>(r) / 255.0f;
    outRgba[1] = static_cast<float>(g) / 255.0f;
    outRgba[2] = static_cast<float>(b) / 255.0f;
    outRgba[3] = static_cast<float>(a) / 255.0f;
    return true;
  }
  if ((value->type == tf2::native::SendPropType::Vector
      || value->type == tf2::native::SendPropType::VectorXY)
      && std::isfinite(value->x) && std::isfinite(value->y) && std::isfinite(value->z)) {
    outRgba[0] = std::clamp(value->x / 255.0f, 0.0f, 1.0f);
    outRgba[1] = std::clamp(value->y / 255.0f, 0.0f, 1.0f);
    outRgba[2] = std::clamp(value->z / 255.0f, 0.0f, 1.0f);
    outRgba[3] = 1.0f;
    outAlpha = 255u;
    return true;
  }
  return false;
}

// DB-4a (2026-12-02): the per-tick dynamic-brush pose. Brush vertices are
// Source model space, so the entity pose is the plain m_vecOrigin/m_angRotation
// transform composed up the moveparent chain -- NOT
// EntityModelResolver::extractTransform and NOT the entity-model path's
// -0.1/centre normalisation (DB-2 sections 2.2 and 4.5). m_angEyeAngles is
// deliberately never read: it belongs to players, not brushes.
inline bool readDynamicBrushAngles(const tf2::native::EntityState& state, float out[3]) {
  const auto* value = tf2::native::findPropertyCandidate(state, "m_angRotation");
  if (value != nullptr) {
    if (value->type == tf2::native::SendPropType::Vector
        && std::isfinite(value->x) && std::isfinite(value->y) && std::isfinite(value->z)) {
      out[0] = value->x; out[1] = value->y; out[2] = value->z;
      return true;
    }
    if (value->type == tf2::native::SendPropType::VectorXY
        && std::isfinite(value->x) && std::isfinite(value->y)) {
      out[0] = value->x; out[1] = value->y; out[2] = 0.0f;
      return true;
    }
  }
  const auto* r0 = tf2::native::findPropertyCandidate(state, "m_angRotation[0]");
  const auto* r1 = tf2::native::findPropertyCandidate(state, "m_angRotation[1]");
  const auto* r2 = tf2::native::findPropertyCandidate(state, "m_angRotation[2]");
  if (r0 != nullptr || r1 != nullptr || r2 != nullptr) {
    const auto scalar = [](const tf2::native::EntityPropertyValue* prop, float& dest) {
      if (!prop) { dest = 0.0f; return true; }
      const float v = prop->type == tf2::native::SendPropType::Int
        ? static_cast<float>(prop->intValue) : prop->x;
      if (!std::isfinite(v)) return false;
      dest = v;
      return true;
    };
    float rx = 0.0f, ry = 0.0f, rz = 0.0f;
    if (scalar(r0, rx) && scalar(r1, ry) && scalar(r2, rz)) {
      out[0] = rx; out[1] = ry; out[2] = rz;
      return true;
    }
  }
  return false;
}

// A missing m_nModelIndex is not a mismatch (DB-2 section 4.4/risk 6): the
// class name already bound the entity, so absence is reported as "no token".
inline bool readDynamicBrushModelIndex(const tf2::native::EntityState& state, std::int32_t& out) {
  const auto* candidate = tf2::native::findPropertyCandidate(state, "m_nModelIndex");
  if (!candidate) return false;
  const auto& value = *candidate;
  if (value.type == tf2::native::SendPropType::Int) {
    out = static_cast<std::int32_t>(value.intValue);
    return true;
  }
  if (value.type == tf2::native::SendPropType::Float) {
    out = static_cast<std::int32_t>(value.x);
    return true;
  }
  return false;
}

// DB-2 section 4.4: m_nModelIndex indexes the demo's modelprecache, and a
// brush model's precache string is "*N" where N is the dmodel index the parse
// recorded. Parsing the token is the binding test; the precache INDEX is not N.
inline bool parseDynamicBrushModelToken(const std::string& path, std::int32_t& out) {
  if (path.size() < 2 || path[0] != '*') return false;
  std::int64_t value = 0;
  for (std::size_t i = 1; i < path.size(); ++i) {
    if (path[i] < '0' || path[i] > '9') return false;
    value = value * 10 + static_cast<int>(path[i] - '0');
    if (value > 0x7fffffff) return false;
  }
  out = static_cast<std::int32_t>(value);
  return true;
}

// The BSP key is the LINK_ENTITY_TO_CLASS name; the demo's server class table
// carries the C++ class instead. This table is the Source mapping read from
// tf2_src on 2026-12-02 (bmodels.cpp:115/460, doors.cpp:95/100/1342,
// func_break.cpp:136, func_movelinear.cpp:24/25/30, physobj.cpp:370,
// props.cpp:5504, tf/func_respawnroom.cpp:372, trains.cpp:1233). Only classes
// in bspBrushDynamicClassNames() have a row here.
inline bool serverClassMatchesDynamicBrush(const std::string& bspClass, const std::string& serverClass) {
  struct Pair { const char* bsp; const char* server; };
  static const Pair kPairs[] = {
    {"func_brush", "CFuncBrush"},
    {"func_wall_toggle", "CFuncWallToggle"},
    {"func_door", "CBaseDoor"},
    {"func_door_rotating", "CRotDoor"},
    {"func_movelinear", "CFuncMoveLinear"},
    {"func_water", "CBaseDoor"},
    {"func_water_analog", "CFuncMoveLinear"},
    {"momentary_door", "CFuncMoveLinear"},
    {"func_rotating", "CFuncRotating"},
    {"func_tracktrain", "CFuncTrackTrain"},
    {"func_breakable", "CBreakable"},
    {"func_physbox", "CPhysBox"},
    {"func_physbox_multiplayer", "CPhysBoxMultiplayer"},
    {"func_respawnroomvisualizer", "CFuncRespawnRoomVisualizer"},
  };
  for (const Pair& pair : kPairs) {
    if (bspClass == pair.bsp) return serverClass == pair.server;
  }
  return false;
}

// Euler degrees to the plain row-major 3x4 the world pass applies as out = M*v
// to raw Z-up map-space vertices, with no translation (the caller writes it).
//
// The nine terms m00..m22 ARE Source AngleMatrix -- QAngle order (pitch, yaw,
// roll), (YAW * PITCH) * ROLL -- and they are written out in the order they are
// named. There is deliberately NO column permutation here: BSP brush vertices
// are already the map's Z-up frame (bsp_map.cpp stores them as it reads them),
// so no later stage undoes a Y-up conversion. This used to say it emitted "the
// same rotation rows buildEntityModelInstanceRows produces for source model
// space" and write rows[1] = m02, rows[2] = m01 (same swap on rows 4-6 and
// 8-10). That permutation is only the MIDDLE state of that builder: it applies
// the inverse (x,y,z) -> (z,x,y) as well when sourceModelSpace is set, and the
// two cancel. With no inverse the middle state shipped, which exchanged model
// Y and Z for every brush carrying m_angRotation -- a 128-unit-tall door came
// out 12 units tall -- and had determinant -1 on every angle, so triangle
// winding was mirrored too. dynamic-brush-check.sh could not catch it: that
// gate compares rows[3]/[7]/[11] (translation) only.
inline void dynamicBrushRotationRows(const float angles[3], float rows[12]) {
  constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
  const float sp = std::sin(angles[0] * kDegToRad), cp = std::cos(angles[0] * kDegToRad);
  const float sy = std::sin(angles[1] * kDegToRad), cy = std::cos(angles[1] * kDegToRad);
  const float sr = std::sin(angles[2] * kDegToRad), cr = std::cos(angles[2] * kDegToRad);
  const float m00 = cp * cy, m01 = sr * sp * cy + cr * -sy, m02 = cr * sp * cy + sr * sy;
  const float m10 = cp * sy, m11 = sr * sp * sy + cr * cy, m12 = cr * sp * sy + -sr * cy;
  const float m20 = -sp, m21 = sr * cp, m22 = cr * cp;
  rows[0] = m00; rows[1] = m01; rows[2] = m02;
  rows[4] = m10; rows[5] = m11; rows[6] = m12;
  rows[8] = m20; rows[9] = m21; rows[10] = m22;
}

// DB-4a: composed absolute pose of one dynamic brush model -- the translation
// the gate compares against demo_open_probe --parent-rows. Refusals are named
// so a bind-refused row says which rule rejected it.
inline bool composeDynamicBrushPose(const std::vector<tf2::native::EntityState>& states,
    std::size_t entityIndex, float rows[12], std::string& refusal) {
  rows[0] = 1.0f; rows[1] = 0.0f; rows[2] = 0.0f; rows[3] = 0.0f;
  rows[4] = 0.0f; rows[5] = 1.0f; rows[6] = 0.0f; rows[7] = 0.0f;
  rows[8] = 0.0f; rows[9] = 0.0f; rows[10] = 1.0f; rows[11] = 0.0f;
  std::size_t chain[32]{};
  std::size_t chainLen = 0;
  std::size_t current = entityIndex;
  for (std::size_t depth = 0; ; ++depth) {
    if (current >= states.size() || states[current].classId < 0) {
      refusal = "no-entity"; return false;
    }
    if (depth >= 32) {
      refusal = "parent-cycle"; return false;
    }
    for (std::size_t c = 0; c < chainLen; ++c) {
      if (chain[c] == current) {
        refusal = "parent-cycle"; return false;
      }
    }
    chain[chainLen++] = current;
    std::int32_t parent = 0;
    bool hasParent = readIntSlot(states[current], "moveparent", parent);
    if (!hasParent) hasParent = readIntSlot(states[current], "m_hMoveParent", parent);
    const std::uint32_t parentBits = static_cast<std::uint32_t>(parent);
    if (!hasParent || parentBits == 0x1fffffu || parentBits == 0xffffffffu) break;
    std::int32_t attachment = 0;
    const bool hasAttachment = readIntSlot(states[current], "m_iParentAttachment", attachment);
    if (hasAttachment && attachment > 0) { refusal = "parent-attachment"; return false; }
    current = static_cast<std::size_t>(parentBits & 0x7ffu);
  }
  bool anyOrigin = false;
  for (std::size_t rev = chainLen; rev > 0; --rev) {
    const std::size_t idx = chain[rev - 1];
    float origin[3] = {0.0f, 0.0f, 0.0f};
    const bool hasOrigin = tf2::native::readEntityTransformOrigin(states[idx], origin);
    float angles[3] = {0.0f, 0.0f, 0.0f};
    const bool hasAngles = readDynamicBrushAngles(states[idx], angles);
    if (hasOrigin) {
      anyOrigin = true;
    } else if (idx == entityIndex && !anyOrigin) {
      refusal = "no-origin"; return false;
    } else if (idx != entityIndex && !hasAngles) {
      refusal = "parent-no-transform"; return false;
    }
    if (!hasOrigin && !hasAngles) continue;
    float local[12] = {1.0f, 0.0f, 0.0f, 0.0f,
                       0.0f, 1.0f, 0.0f, 0.0f,
                       0.0f, 0.0f, 1.0f, 0.0f};
    if (hasAngles) dynamicBrushRotationRows(angles, local);
    local[3] = origin[0]; local[7] = origin[1]; local[11] = origin[2];
    float composed[12] = {0.0f, 0.0f, 0.0f, 0.0f,
                          0.0f, 0.0f, 0.0f, 0.0f,
                          0.0f, 0.0f, 0.0f, 0.0f};
    for (int row = 0; row < 3; ++row) {
      for (int column = 0; column < 3; ++column) {
        for (int k = 0; k < 3; ++k) {
          composed[row * 4 + column] += rows[row * 4 + k] * local[k * 4 + column];
        }
      }
      composed[row * 4 + 3] = rows[row * 4 + 3];
      for (int k = 0; k < 3; ++k) {
        composed[row * 4 + 3] += rows[row * 4 + k] * local[k * 4 + 3];
      }
    }
    for (int k = 0; k < 12; ++k) rows[k] = composed[k];
  }
  for (int k = 0; k < 12; ++k) {
    if (!std::isfinite(rows[k])) { refusal = "pose-not-finite"; return false; }
  }
  // DB-4a mutation anchor (plan section 3.3): zeroing this translation makes
  // the dynamic-brush transform identity in translation.
  float origin[3] = {rows[3], rows[7], rows[11]};
  rows[3] = origin[0]; rows[7] = origin[1]; rows[11] = origin[2];
  refusal.clear();
  return true;
}

}  // namespace tf2::native
