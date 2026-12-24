#include "bullet_tracer.h"
#include "bsp_map.h"
#include "entity_model.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

namespace tf2::native {
namespace {

// [DA] src/player/view.rs:80,82 (TRACE_SECONDS = 0.6, BULLET_RANGE = 8192.0).
constexpr double kLingerSeconds = 0.6;
constexpr double kDefaultTickRate = 66.66;
constexpr float kMaxRange = 8192.0f;
// [DA] src/player/view.rs:2529 (endpoint alpha [0.9 * fade, 0.3 * fade]).
constexpr float kAlphaStart = 0.9f;
constexpr float kAlphaEnd = 0.3f;
// §17.5: world-space half width of a tracer ribbon, in map units.
//
// UNVERIFIED -- there is no [S] source for the on-screen width of a TF2 tracer.
// The engine draws tracers as a viewmodel/particle effect whose width is a
// material/pixel quantity, and source-sdk-2013 only exposes it through
// client-side renderables we do not emulate; _refs/TeamFortress2/tf2_src has no
// player-visible tracer width constant either. The value below is therefore a
// choice, not a lookup: it is a world-space half width rather than a screen-pixel
// thickness so the strip thins with distance the way a real world-space ribbon
// does (a constant pixel width would look equally fat at 20 and 2000 units), and
// it is sized to read clearly at the gate camera (~20 units off the line, where
// it covers several pixels) while collapsing to sub-pixel at long range. The
// evidence gap is a measured comparison against retail TF2 tracer footage, which
// is not available offline in this repo; the value is only pinned by the
// bullet-tracer gate's width assertion and its zero-width red control.
// Calibrated world-space half width (0.5 units base; crit 2.4x, mini-crit 1.6x).
constexpr float kTracerHalfWidth = 1.1f;
constexpr float kPi = 3.14159265358979323846f;

// [S] game/shared/shareddefs.h:247 + game/shared/tf/tf_shareddefs.h:33-34
// (TF_TEAM_RED = 2, TF_TEAM_BLUE = 3).
constexpr std::int64_t kTeamRed = 2;
constexpr std::int64_t kTeamBlue = 3;

// [DA] src/player/view.rs:2525-2527.
constexpr float kColorRed[3] = {1.0f, 0.16f, 0.12f};
constexpr float kColorBlue[3] = {0.12f, 0.55f, 1.0f};
constexpr float kColorFallback[3] = {1.0f, 1.0f, 0.85f};
constexpr float kColorCritRed[3] = {1.0f, 0.149f, 0.149f};
constexpr float kColorCritBlue[3] = {0.149f, 0.533f, 1.0f};
constexpr float kColorMiniCritGold[3] = {1.0f, 0.816f, 0.220f};

bool nameMatches(const std::string& name, const char* suffix) {
  const std::size_t length = std::strlen(suffix);
  if (name.size() == length) return name == suffix;
  if (name.size() > length && name.compare(name.size() - length, length, suffix) == 0) {
    return name[name.size() - length - 1] == '.';
  }
  return false;
}

bool readShooterTeam(const std::vector<EntityState>& statesByIndex,
                     std::int32_t entityIndex,
                     std::int64_t& teamOut) {
  if (entityIndex < 0) return false;
  const std::size_t index = static_cast<std::size_t>(entityIndex);
  if (index >= statesByIndex.size()) return false;
  const EntityState& state = statesByIndex[index];
  const EntityPropertyValue* best = nullptr;
  std::string bestName;
  for (const auto& [name, value] : state.properties) {
    if (!nameMatches(name, "m_iTeamNum")) continue;
    if (!best || value.lastWriteTick > best->lastWriteTick
        || (value.lastWriteTick == best->lastWriteTick && name < bestName)) {
      best = &value;
      bestName = name;
    }
  }
  if (!best) return false;
  if (best->type == SendPropType::Float) {
    if (!std::isfinite(best->x)) return false;
    teamOut = static_cast<std::int64_t>(best->x);
    return true;
  }
  if (best->type != SendPropType::Int) return false;
  teamOut = best->intValue;
  return true;
}

// T8.3: returns 0 = none, 1 = full crit, 2 = mini-crit from shooter condition words.
int readShooterCritState(const std::vector<EntityState>& statesByIndex, std::int32_t entityIndex) {
  if (entityIndex < 0) return 0;
  const std::size_t index = static_cast<std::size_t>(entityIndex);
  if (index >= statesByIndex.size()) return 0;
  const EntityState& state = statesByIndex[index];
  std::uint32_t cond[4] = {0u, 0u, 0u, 0u};
  for (const auto& [name, value] : state.properties) {
    if (value.type != SendPropType::Int) continue;
    const std::uint32_t bits = static_cast<std::uint32_t>(value.intValue & 0xFFFFFFFFll);
    if (nameMatches(name, "m_nPlayerCond") || nameMatches(name, "_condition_bits")) cond[0] |= bits;
    else if (nameMatches(name, "m_nPlayerCondEx")) cond[1] |= bits;
    else if (nameMatches(name, "m_nPlayerCondEx2")) cond[2] |= bits;
    else if (nameMatches(name, "m_nPlayerCondEx3")) cond[3] |= bits;
  }
  auto hasBit = [&](std::uint32_t b) { return b < 128u && ((cond[b / 32u] >> (b % 32u)) & 1u) != 0u; };
  if (hasBit(11) || hasBit(33) || hasBit(34) || hasBit(35) || hasBit(37)
      || hasBit(38) || hasBit(39) || hasBit(40) || hasBit(44) || hasBit(56) || hasBit(105)) {
    return 1;
  }
  if (hasBit(16) || hasBit(19) || hasBit(78)) return 2;
  return 0;
}

// bspPointIsSolid moved to bsp_map.h

float clipTracerRangeToBsp(const BspMap* map,
                           float ox, float oy, float oz,
                           float dx, float dy, float dz,
                           float maxRange) {
  if (!map || !map->valid || map->nodes.empty() || map->leaves.empty()) return maxRange;
  constexpr float kStep = 6.0f;
  float prevDist = 0.0f;
  for (float dist = 6.0f; dist <= maxRange; dist += kStep) {
    if (bspPointIsSolid(*map, ox + dx * dist, oy + dy * dist, oz + dz * dist)) {
      float lo = prevDist;
      float hi = dist;
      for (int it = 0; it < 6; ++it) {
        const float mid = 0.5f * (lo + hi);
        if (bspPointIsSolid(*map, ox + dx * mid, oy + dy * mid, oz + dz * mid)) hi = mid;
        else lo = mid;
      }
      return hi;
    }
    prevDist = dist;
  }
  return maxRange;
}

bool rayHitsWorldAabb(float ox, float oy, float oz,
                      float dx, float dy, float dz,
                      const float bMin[3], const float bMax[3],
                      float maxDist) {
  float tMin = 0.0f;
  float tMax = maxDist;
  const float orig[3] = {ox, oy, oz};
  const float dir[3] = {dx, dy, dz};
  for (int axis = 0; axis < 3; ++axis) {
    if (std::abs(dir[axis]) < 1.0e-6f) {
      if (orig[axis] < bMin[axis] || orig[axis] > bMax[axis]) return false;
      continue;
    }
    const float invD = 1.0f / dir[axis];
    float t0 = (bMin[axis] - orig[axis]) * invD;
    float t1 = (bMax[axis] - orig[axis]) * invD;
    if (t0 > t1) std::swap(t0, t1);
    tMin = (std::max)(tMin, t0);
    tMax = (std::min)(tMax, t1);
    if (tMin > tMax) return false;
  }
  return true;
}

float rayIntersectObb(float ox, float oy, float oz,
                      float dx, float dy, float dz,
                      const TracerStaticPropObb& obb,
                      float maxDist) {
  const float rx = ox - obb.origin[0];
  const float ry = oy - obb.origin[1];
  const float rz = oz - obb.origin[2];
  // Inverse orthonormal rotation = transpose of column-major AngleMatrix axes.
  const float lo[3] = {
    obb.axes[0] * rx + obb.axes[3] * ry + obb.axes[6] * rz,
    obb.axes[1] * rx + obb.axes[4] * ry + obb.axes[7] * rz,
    obb.axes[2] * rx + obb.axes[5] * ry + obb.axes[8] * rz,
  };
  const float ld[3] = {
    obb.axes[0] * dx + obb.axes[3] * dy + obb.axes[6] * dz,
    obb.axes[1] * dx + obb.axes[4] * dy + obb.axes[7] * dz,
    obb.axes[2] * dx + obb.axes[5] * dy + obb.axes[8] * dz,
  };
  float tMin = 0.0f;
  float tMax = maxDist;
  for (int axis = 0; axis < 3; ++axis) {
    if (std::abs(ld[axis]) < 1.0e-6f) {
      if (lo[axis] < obb.localMin[axis] || lo[axis] > obb.localMax[axis]) return maxDist;
      continue;
    }
    const float invD = 1.0f / ld[axis];
    float t0 = (obb.localMin[axis] - lo[axis]) * invD;
    float t1 = (obb.localMax[axis] - lo[axis]) * invD;
    if (t0 > t1) std::swap(t0, t1);
    tMin = (std::max)(tMin, t0);
    tMax = (std::min)(tMax, t1);
    if (tMin > tMax) return maxDist;
  }
  return tMin > 1.0e-3f ? tMin : maxDist;
}

struct DispTriCollider {
  float ax = 0.0f, ay = 0.0f, az = 0.0f;
  float bx = 0.0f, by = 0.0f, bz = 0.0f;
  float cx = 0.0f, cy = 0.0f, cz = 0.0f;
  float worldMin[3] = {};
  float worldMax[3] = {};
};

float rayIntersectTriangle(float ox, float oy, float oz,
                           float dx, float dy, float dz,
                           const DispTriCollider& tri,
                           float maxDist) {
  const float e1x = tri.bx - tri.ax, e1y = tri.by - tri.ay, e1z = tri.bz - tri.az;
  const float e2x = tri.cx - tri.ax, e2y = tri.cy - tri.ay, e2z = tri.cz - tri.az;
  const float hx = dy * e2z - dz * e2y;
  const float hy = dz * e2x - dx * e2z;
  const float hz = dx * e2y - dy * e2x;
  const float det = e1x * hx + e1y * hy + e1z * hz;
  if (std::abs(det) < 1.0e-7f) return maxDist;
  const float invDet = 1.0f / det;
  const float sx = ox - tri.ax, sy = oy - tri.ay, sz = oz - tri.az;
  const float u = invDet * (sx * hx + sy * hy + sz * hz);
  if (u < 0.0f || u > 1.0f) return maxDist;
  const float qx = sy * e1z - sz * e1y;
  const float qy = sz * e1x - sx * e1z;
  const float qz = sx * e1y - sy * e1x;
  const float v = invDet * (dx * qx + dy * qy + dz * qz);
  if (v < 0.0f || u + v > 1.0f) return maxDist;
  const float t = invDet * (e2x * qx + e2y * qy + e2z * qz);
  return (t > 1.0e-3f && t < maxDist) ? t : maxDist;
}

struct TracerBvhNode {
  float bMin[3] = {};
  float bMax[3] = {};
  std::uint32_t left = 0u;   // internal: left child index; leaf: first primitive index
  std::uint32_t right = 0u;  // internal: right child index; leaf: 0
  std::uint32_t count = 0u;  // 0 = internal node, >0 = leaf primitive count
};

template<class Prim>
void buildTracerBvhRecursive(std::vector<TracerBvhNode>& nodes,
                             std::vector<Prim>& prims,
                             std::uint32_t first,
                             std::uint32_t count,
                             std::uint32_t nodeIdx,
                             int depth) {
  float bMin[3] = {prims[first].worldMin[0], prims[first].worldMin[1], prims[first].worldMin[2]};
  float bMax[3] = {prims[first].worldMax[0], prims[first].worldMax[1], prims[first].worldMax[2]};
  for (std::uint32_t i = 1u; i < count; ++i) {
    const Prim& p = prims[first + i];
    for (int a = 0; a < 3; ++a) {
      bMin[a] = (std::min)(bMin[a], p.worldMin[a]);
      bMax[a] = (std::max)(bMax[a], p.worldMax[a]);
    }
  }
  for (int a = 0; a < 3; ++a) {
    nodes[nodeIdx].bMin[a] = bMin[a];
    nodes[nodeIdx].bMax[a] = bMax[a];
  }
  if (count <= 8u || depth >= 24) {
    nodes[nodeIdx].left = first;
    nodes[nodeIdx].right = 0u;
    nodes[nodeIdx].count = count;
    return;
  }
  int axis = 0;
  float bestSpan = bMax[0] - bMin[0];
  for (int a = 1; a < 3; ++a) {
    const float span = bMax[a] - bMin[a];
    if (span > bestSpan) { bestSpan = span; axis = a; }
  }
  const float mid = 0.5f * (bMin[axis] + bMax[axis]);
  auto midIt = std::partition(
      prims.begin() + static_cast<std::ptrdiff_t>(first),
      prims.begin() + static_cast<std::ptrdiff_t>(first + count),
      [axis, mid](const Prim& p) { return 0.5f * (p.worldMin[axis] + p.worldMax[axis]) < mid; });
  std::uint32_t leftCount = static_cast<std::uint32_t>(
      midIt - (prims.begin() + static_cast<std::ptrdiff_t>(first)));
  if (leftCount == 0u || leftCount == count) {
    leftCount = count / 2u;
    std::nth_element(
        prims.begin() + static_cast<std::ptrdiff_t>(first),
        prims.begin() + static_cast<std::ptrdiff_t>(first + leftCount),
        prims.begin() + static_cast<std::ptrdiff_t>(first + count),
        [axis](const Prim& a, const Prim& b) {
          return (a.worldMin[axis] + a.worldMax[axis]) < (b.worldMin[axis] + b.worldMax[axis]);
        });
  }
  const std::uint32_t leftIdx = static_cast<std::uint32_t>(nodes.size());
  nodes.emplace_back();
  const std::uint32_t rightIdx = static_cast<std::uint32_t>(nodes.size());
  nodes.emplace_back();
  nodes[nodeIdx].left = leftIdx;
  nodes[nodeIdx].right = rightIdx;
  nodes[nodeIdx].count = 0u;
  buildTracerBvhRecursive(nodes, prims, first, leftCount, leftIdx, depth + 1);
  buildTracerBvhRecursive(nodes, prims, first + leftCount, count - leftCount, rightIdx, depth + 1);
}

template<class Prim, class HitFn>
float queryTracerBvh(const std::vector<TracerBvhNode>& nodes,
                     const std::vector<Prim>& prims,
                     float ox, float oy, float oz,
                     float dx, float dy, float dz,
                     float maxDist,
                     HitFn&& hitFn) {
  if (nodes.empty()) return maxDist;
  float best = maxDist;
  std::uint32_t stack[64]{};
  int sp = 0;
  stack[sp++] = 0u;
  while (sp > 0) {
    const TracerBvhNode& node = nodes[stack[--sp]];
    if (!rayHitsWorldAabb(ox, oy, oz, dx, dy, dz, node.bMin, node.bMax, best)) continue;
    if (node.count > 0u) {
      for (std::uint32_t i = 0u; i < node.count; ++i) {
        best = hitFn(ox, oy, oz, dx, dy, dz, prims[node.left + i], best);
      }
    } else if (sp + 2 <= 64) {
      stack[sp++] = node.left;
      stack[sp++] = node.right;
    }
  }
  return best;
}

struct CachedDispBvh {
  const BspMap* mapPtr = nullptr;
  const BspTriangle* triData = nullptr;
  std::size_t triCount = 0u;
  std::vector<DispTriCollider> prims;
  std::vector<TracerBvhNode> nodes;

  void ensureBuilt(const BspMap* map) {
    const BspTriangle* curData = (map && !map->triangles.empty()) ? map->triangles.data() : nullptr;
    const std::size_t curCount = map ? map->triangles.size() : 0u;
    if (mapPtr == map && triData == curData && triCount == curCount) return;
    mapPtr = map;
    triData = curData;
    triCount = curCount;
    prims.clear();
    nodes.clear();
    if (!map || !map->valid) return;
    for (const BspTriangle& tri : map->triangles) {
      if (!tri.displacement) continue;
      DispTriCollider c;
      c.ax = tri.a.x; c.ay = tri.a.y; c.az = tri.a.z;
      c.bx = tri.b.x; c.by = tri.b.y; c.bz = tri.b.z;
      c.cx = tri.c.x; c.cy = tri.c.y; c.cz = tri.c.z;
      c.worldMin[0] = (std::min)({c.ax, c.bx, c.cx});
      c.worldMin[1] = (std::min)({c.ay, c.by, c.cy});
      c.worldMin[2] = (std::min)({c.az, c.bz, c.cz});
      c.worldMax[0] = (std::max)({c.ax, c.bx, c.cx});
      c.worldMax[1] = (std::max)({c.ay, c.by, c.cy});
      c.worldMax[2] = (std::max)({c.az, c.bz, c.cz});
      prims.push_back(c);
    }
    if (!prims.empty()) {
      nodes.reserve(prims.size() * 2u / 4u + 2u);
      nodes.emplace_back();
      buildTracerBvhRecursive(nodes, prims, 0u, static_cast<std::uint32_t>(prims.size()), 0u, 0);
    }
  }
};

struct CachedPropBvh {
  const TracerStaticPropObb* srcData = nullptr;
  std::size_t srcCount = 0u;
  float firstOriginX = 0.0f;
  float lastOriginX = 0.0f;
  std::vector<TracerStaticPropObb> prims;
  std::vector<TracerBvhNode> nodes;

  void ensureBuilt(const std::vector<TracerStaticPropObb>* obbs) {
    const TracerStaticPropObb* curData = (obbs && !obbs->empty()) ? obbs->data() : nullptr;
    const std::size_t curCount = obbs ? obbs->size() : 0u;
    const float curFirst = curCount > 0u ? (*obbs)[0].origin[0] : 0.0f;
    const float curLast = curCount > 0u ? (*obbs)[curCount - 1u].origin[0] : 0.0f;
    if (srcData == curData && srcCount == curCount
        && firstOriginX == curFirst && lastOriginX == curLast) {
      return;
    }
    srcData = curData;
    srcCount = curCount;
    firstOriginX = curFirst;
    lastOriginX = curLast;
    prims.clear();
    nodes.clear();
    if (!obbs || obbs->empty()) return;
    prims = *obbs;
    nodes.reserve(prims.size() * 2u / 4u + 2u);
    nodes.emplace_back();
    buildTracerBvhRecursive(nodes, prims, 0u, static_cast<std::uint32_t>(prims.size()), 0u, 0);
  }
};

struct PlayerTracerHull {
  std::int32_t entityIndex = -1;
  std::int64_t team = 0;
  float minX = 0.0f, minY = 0.0f, minZ = 0.0f;
  float maxX = 0.0f, maxY = 0.0f, maxZ = 0.0f;
};

// [S] game/shared/tf/tf_gamerules.cpp:1068-1075 (g_TFViewVectors standing/duck hull).
std::vector<PlayerTracerHull> buildPlayerTracerHulls(const std::vector<EntityState>& statesByIndex) {
  std::vector<PlayerTracerHull> hulls;
  hulls.reserve(32u);
  for (std::size_t idx = 1u; idx < statesByIndex.size(); ++idx) {
    const EntityState& state = statesByIndex[idx];
    if (state.classId < 0 || state.properties.empty()) continue;
    const ModelInstanceTransform xform = EntityModelResolver::extractTransform(state);
    if (!xform.hasOrigin || !xform.hasPlayerClass || !xform.hasTeam) continue;
    if (xform.playerClass < 1 || xform.playerClass > 9) continue;
    if (xform.team != kTeamRed && xform.team != kTeamBlue) continue;
    std::int64_t lifeState = 0;
    std::int64_t health = 1;
    std::int64_t ducked = 0;
    int lifeTick = -1, hpTick = -1, duckTick = -1;
    for (const auto& [name, value] : state.properties) {
      if (value.type != SendPropType::Int) continue;
      if (nameMatches(name, "m_lifeState") && value.lastWriteTick >= lifeTick) {
        lifeTick = value.lastWriteTick;
        lifeState = value.intValue;
      } else if (nameMatches(name, "m_iHealth") && value.lastWriteTick >= hpTick) {
        hpTick = value.lastWriteTick;
        health = value.intValue;
      } else if (nameMatches(name, "m_bDucked") && value.lastWriteTick >= duckTick) {
        duckTick = value.lastWriteTick;
        ducked = value.intValue;
      }
    }
    if (lifeState != 0 || health <= 0) continue;
    const float hullH = ducked != 0 ? 62.0f : 82.0f;
    hulls.push_back(PlayerTracerHull{
      static_cast<std::int32_t>(idx),
      xform.team,
      xform.origin[0] - 24.0f, xform.origin[1] - 24.0f, xform.origin[2],
      xform.origin[0] + 24.0f, xform.origin[1] + 24.0f, xform.origin[2] + hullH,
    });
  }
  return hulls;
}

float rayIntersectAabb(float ox, float oy, float oz,
                       float dx, float dy, float dz,
                       const PlayerTracerHull& h,
                       float maxDist) {
  float tMin = 0.0f;
  float tMax = maxDist;
  const float orig[3] = {ox, oy, oz};
  const float dir[3] = {dx, dy, dz};
  const float bMin[3] = {h.minX, h.minY, h.minZ};
  const float bMax[3] = {h.maxX, h.maxY, h.maxZ};
  for (int axis = 0; axis < 3; ++axis) {
    if (std::abs(dir[axis]) < 1.0e-6f) {
      if (orig[axis] < bMin[axis] || orig[axis] > bMax[axis]) return maxDist;
      continue;
    }
    const float invD = 1.0f / dir[axis];
    float t0 = (bMin[axis] - orig[axis]) * invD;
    float t1 = (bMax[axis] - orig[axis]) * invD;
    if (t0 > t1) std::swap(t0, t1);
    tMin = (std::max)(tMin, t0);
    tMax = (std::min)(tMax, t1);
    if (tMin > tMax) return maxDist;
  }
  return tMin > 0.0f ? tMin : maxDist;
}

} // namespace

TracerStaticPropObb buildTracerStaticPropObb(
    const float origin[3],
    const float angles[3],
    const float localMin[3],
    const float localMax[3]) {
  TracerStaticPropObb obb;
  for (int i = 0; i < 3; ++i) {
    obb.origin[i] = origin[i];
    obb.localMin[i] = localMin[i];
    obb.localMax[i] = localMax[i];
  }
  // Exact Source AngleMatrix matching entity_model.cpp:1895-1903.
  const float deg = 0.01745329252f;
  const float sp = std::sin(angles[0] * deg), cp = std::cos(angles[0] * deg);
  const float sy = std::sin(angles[1] * deg), cy = std::cos(angles[1] * deg);
  const float sr = std::sin(angles[2] * deg), cr = std::cos(angles[2] * deg);
  obb.axes[0] = cp * cy;
  obb.axes[3] = cp * sy;
  obb.axes[6] = -sp;
  obb.axes[1] = sr * sp * cy + cr * -sy;
  obb.axes[4] = sr * sp * sy + cr * cy;
  obb.axes[7] = sr * cp;
  obb.axes[2] = cr * sp * cy + sr * sy;
  obb.axes[5] = cr * sp * sy + -sr * cy;
  obb.axes[8] = cr * cp;

  const float lc[3] = {
    0.5f * (localMin[0] + localMax[0]),
    0.5f * (localMin[1] + localMax[1]),
    0.5f * (localMin[2] + localMax[2]),
  };
  const float lh[3] = {
    0.5f * (localMax[0] - localMin[0]),
    0.5f * (localMax[1] - localMin[1]),
    0.5f * (localMax[2] - localMin[2]),
  };
  for (int row = 0; row < 3; ++row) {
    const float r0 = obb.axes[row * 3 + 0];
    const float r1 = obb.axes[row * 3 + 1];
    const float r2 = obb.axes[row * 3 + 2];
    const float wc = obb.origin[row] + r0 * lc[0] + r1 * lc[1] + r2 * lc[2];
    const float wh = std::abs(r0) * lh[0] + std::abs(r1) * lh[1] + std::abs(r2) * lh[2];
    obb.worldMin[row] = wc - wh;
    obb.worldMax[row] = wc + wh;
  }
  return obb;
}

float clipTracerRayToWorld(
    const BspMap* map,
    const std::vector<TracerStaticPropObb>* staticPropObbs,
    float ox, float oy, float oz,
    float dx, float dy, float dz,
    float maxRange) {
  float best = clipTracerRangeToBsp(map, ox, oy, oz, dx, dy, dz, maxRange);
  thread_local CachedDispBvh s_dispBvh;
  s_dispBvh.ensureBuilt(map);
  if (!s_dispBvh.nodes.empty()) {
    best = queryTracerBvh(s_dispBvh.nodes, s_dispBvh.prims, ox, oy, oz, dx, dy, dz, best,
      rayIntersectTriangle);
  }
  thread_local CachedPropBvh s_propBvh;
  s_propBvh.ensureBuilt(staticPropObbs);
  if (!s_propBvh.nodes.empty()) {
    best = queryTracerBvh(s_propBvh.nodes, s_propBvh.prims, ox, oy, oz, dx, dy, dz, best,
      rayIntersectObb);
  }
  return best;
}

std::vector<BulletTracerSegment> buildBulletTracerSegments(
    const TempEffectTimeline& effects,
    const std::vector<EntityState>& statesByIndex,
    std::int32_t sceneTick,
    double tickRate,
    const BulletTracerBuildRequest& request,
    BulletTracerBuildStats* stats,
    const BspMap* bspMap,
    const std::vector<TracerStaticPropObb>* staticPropObbs) {
  std::vector<BulletTracerSegment> segments;
  BulletTracerBuildStats localStats{};

  const double effectiveRate =
    (std::isfinite(tickRate) && tickRate > 0.0) ? tickRate : kDefaultTickRate;
  const std::int32_t windowTicks = std::max<std::int32_t>(
    1, static_cast<std::int32_t>(std::lround(kLingerSeconds * effectiveRate)));
  localStats.windowTicks = windowTicks;
  const float windowTicksF = static_cast<float>(windowTicks);
  bool playerHullsBuilt = false;
  std::vector<PlayerTracerHull> playerHulls;

  for (const auto& event : effects.events()) {
    if (event.kind != TempEffectKind::FireBullets) continue;
    const std::int64_t tickDiff =
      static_cast<std::int64_t>(sceneTick) - static_cast<std::int64_t>(event.tick);
    if (tickDiff < 0 || tickDiff > static_cast<std::int64_t>(windowTicks)) continue;
    ++localStats.eventsInWindow;

    if (request.selectedPlayerEntity >= 0
        && event.entityIndex != request.selectedPlayerEntity) {
      ++localStats.skippedFilter;
      continue;
    }
    if (!event.hasPosition || !event.hasDirection) {
      ++localStats.skippedMissingFields;
      continue;
    }
    if (!std::isfinite(event.origin.x) || !std::isfinite(event.origin.y) || !std::isfinite(event.origin.z)
        || !std::isfinite(event.direction.x) || !std::isfinite(event.direction.y)) {
      ++localStats.skippedMissingFields;
      continue;
    }

    const float elapsed = static_cast<float>(tickDiff);
    const float linearFade = std::clamp(1.0f - elapsed / windowTicksF, 0.0f, 1.0f);
    const float fade = linearFade * std::sqrt(linearFade);
    if (!(fade > 0.0f)) {
      ++localStats.skippedExpired;
      continue;
    }

    // [S] game/shared/tf/tf_fx_shared.cpp:213 -> mathlib/mathlib_base.cpp:901-914:
    // AngleVectors(QAngle, &forward) converts pitch (x) and yaw (y) in degrees to
    // (cos(p)*cos(y), cos(p)*sin(y), -sin(p)).
    const float pitchRad = event.direction.x * (kPi / 180.0f);
    const float yawRad = event.direction.y * (kPi / 180.0f);
    const float cosPitch = std::cos(pitchRad);
    const float forwardX = cosPitch * std::cos(yawRad);
    const float forwardY = cosPitch * std::sin(yawRad);
    const float forwardZ = -std::sin(pitchRad);

    // Prefer team/crit state snapshotted at exact fire tick; fall back to current state.
    const float* rgb = kColorFallback;
    std::int64_t team = 0;
    if (event.shooterTeam == kTeamRed || event.shooterTeam == kTeamBlue) {
      team = event.shooterTeam;
      rgb = team == kTeamRed ? kColorRed : kColorBlue;
    } else if (readShooterTeam(statesByIndex, event.entityIndex, team)) {
      if (team == kTeamRed) rgb = kColorRed;
      else if (team == kTeamBlue) rgb = kColorBlue;
    }
    const int critState = event.shooterCritState >= 0
      ? static_cast<int>(event.shooterCritState)
      : readShooterCritState(statesByIndex, event.entityIndex);
    float halfWidth = kTracerHalfWidth;
    if (critState == 1) {
      halfWidth = kTracerHalfWidth * 2.4f;
      if (team == kTeamRed) rgb = kColorCritRed;
      else if (team == kTeamBlue) rgb = kColorCritBlue;
    } else if (critState == 2) {
      halfWidth = kTracerHalfWidth * 1.6f;
      rgb = kColorMiniCritGold;
    }

    float clippedRange = clipTracerRayToWorld(
      bspMap, staticPropObbs, event.origin.x, event.origin.y, event.origin.z,
      forwardX, forwardY, forwardZ, kMaxRange);
    if (team == kTeamRed || team == kTeamBlue) {
      if (!playerHullsBuilt) {
        playerHulls = buildPlayerTracerHulls(statesByIndex);
        playerHullsBuilt = true;
      }
      for (const auto& hull : playerHulls) {
        if (hull.entityIndex == event.entityIndex || hull.team == team) continue;
        clippedRange = rayIntersectAabb(
          event.origin.x, event.origin.y, event.origin.z,
          forwardX, forwardY, forwardZ, hull, clippedRange);
      }
    }
    BulletTracerSegment segment{};
    segment.start[0] = event.origin.x;
    segment.start[1] = event.origin.y;
    segment.start[2] = event.origin.z;
    segment.end[0] = event.origin.x + forwardX * clippedRange;
    segment.end[1] = event.origin.y + forwardY * clippedRange;
    segment.end[2] = event.origin.z + forwardZ * clippedRange;
    segment.color[0] = rgb[0];
    segment.color[1] = rgb[1];
    segment.color[2] = rgb[2];
    segment.color[3] = kAlphaStart * fade;
    segment.endAlpha = kAlphaEnd * fade;
    segment.halfWidth = halfWidth;
    segments.push_back(segment);
    ++localStats.segmentsEmitted;
  }

  if (stats) *stats = localStats;
  return segments;
}

} // namespace tf2::native
