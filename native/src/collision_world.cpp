#include "collision_world.h"

#include "bsp_map.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <utility>

namespace tf2::native {
namespace {

constexpr std::size_t kBspHeaderBytes = 8 + 64 * 16 + 4;
constexpr std::uint32_t kVbspMagic = 0x50534256u;
constexpr std::int32_t kMinBspVersion = 19;  // [S] public/bspfile.h:24
constexpr std::int32_t kMaxBspVersion = 21;  // v19..v21 Source BSP range
constexpr int kMaxTreeDepth = 2048;

inline float absFloat(float value) { return value < 0.0f ? -value : value; }

inline float clamp01(float value) {
  if (!(value > 0.0f)) return 0.0f;
  if (value >= 1.0f) return 1.0f;
  return value;
}

inline bool finiteVec3(const CollisionVec3& v) {
  return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

inline CollisionVec3 subVec3(const CollisionVec3& a, const CollisionVec3& b) {
  return CollisionVec3{a.x - b.x, a.y - b.y, a.z - b.z};
}

inline float dotNormal(const float n[3], const CollisionVec3& v) {
  return n[0] * v.x + n[1] * v.y + n[2] * v.z;
}

inline float extentAlongNormal(const float n[3], const CollisionVec3& extents) {
  return absFloat(n[0]) * extents.x + absFloat(n[1]) * extents.y
      + absFloat(n[2]) * extents.z;
}

template <typename T>
T readPod(const std::uint8_t* bytes, std::size_t size, std::size_t at) {
  T value{};
  if (bytes == nullptr || at > size || sizeof(T) > size - at) return value;
  std::memcpy(&value, bytes + at, sizeof(T));
  return value;
}

std::string detailReason(const char* code, const std::string& text) {
  return std::string(code) + ": " + text;
}

// Returns 0..2 for exact +/- axis normals (the invariant ExtractBoxBrush asserts
// at [S] engine/cmodel_bsp.cpp:705) or -1 for non-axial normals.
int axialAxis(const CollisionPlane& plane) {
  for (int axis = 0; axis < 3; ++axis) {
    const float value = plane.normal[axis];
    if (value != 1.0f && value != -1.0f) continue;
    bool othersZero = true;
    for (int other = 0; other < 3; ++other) {
      if (other != axis && plane.normal[other] != 0.0f) {
        othersZero = false;
        break;
      }
    }
    if (othersZero) return axis;
  }
  return -1;
}

// [S] engine/cmodel_bsp.cpp:678-723 IsBoxBrush + ExtractBoxBrush.
// A 6-sided brush whose planes are all axial (+/-X, +/-Y, +/-Z) becomes a
// 6-float AABB box brush for the slab fast path.
bool extractBoxBrush(const CollisionBrush& brush,
    const std::vector<CollisionBrushSide>& sides,
    const std::vector<CollisionPlane>& planes,
    CollisionBoxBrush& box, bool& anomaly) {
  anomaly = false;
  if (brush.numSides != 6) return false;
  int seen[3] = {0, 0, 0};
  float mins[3] = {0.0f, 0.0f, 0.0f};
  float maxs[3] = {0.0f, 0.0f, 0.0f};
  bool anyAxial = false;
  const std::size_t first = static_cast<std::size_t>(brush.firstSide);
  for (std::int32_t offset = 0; offset < 6; ++offset) {
    const CollisionBrushSide& side = sides[first + static_cast<std::size_t>(offset)];
    const CollisionPlane& plane = planes[side.planeIndex];
    const int axis = axialAxis(plane);
    if (axis < 0) return false;
    anyAxial = true;
    if (plane.normal[axis] == 1.0f) {
      maxs[axis] = plane.dist;
      seen[axis] += 1;
    } else {
      mins[axis] = -plane.dist;
      seen[axis] += 2;
    }
  }
  if (anyAxial && (seen[0] != 3 || seen[1] != 3 || seen[2] != 3)) {
    anomaly = true;
    return false;
  }
  for (int axis = 0; axis < 3; ++axis) {
    if (!(mins[axis] < maxs[axis])) {
      anomaly = true;
      return false;
    }
  }
  box.contents = brush.contents;
  for (int axis = 0; axis < 3; ++axis) {
    box.mins[axis] = mins[axis];
    box.maxs[axis] = maxs[axis];
  }
  return true;
}

struct TraceContext {
  const CollisionWorld& world;
  const CollisionRay& ray;
  CollisionVec3 start;
  CollisionVec3 end;
  CollisionVec3 delta;
  CollisionVec3 ext;
  bool isPoint = false;
  CollisionTraceResult& hit;
  std::uint32_t* stamps = nullptr;
  std::size_t stampCount = 0;
  std::uint32_t stamp = 0;
};

bool visitBrush(TraceContext& ctx, std::int32_t brushIndex) {
  if (brushIndex < 0) return false;
  const std::size_t idx = static_cast<std::size_t>(brushIndex);
  if (idx >= ctx.stampCount) return false;
  if (ctx.stamps[idx] == ctx.stamp) return false;
  ctx.stamps[idx] = ctx.stamp;
  ++ctx.hit.brushTests;
  return true;
}

// Scalar port of [S] engine/cmodel.cpp:872-1032 IntersectRayWithBoxBrush.
void clipBoxBrush(TraceContext& ctx, const CollisionBrush& brush) {
  const CollisionBoxBrush& box = ctx.world.boxes[static_cast<std::size_t>(brush.boxIndex)];
  const float start[3] = {ctx.start.x, ctx.start.y, ctx.start.z};
  const float delta[3] = {ctx.delta.x, ctx.delta.y, ctx.delta.z};
  const float ext[3] = {ctx.ext.x, ctx.ext.y, ctx.ext.z};

  float expMin[3];
  float expMax[3];
  bool startOutMin[3];
  bool endOutMin[3];
  bool startOutMax[3];
  bool endOutMax[3];
  for (int i = 0; i < 3; ++i) {
    expMin[i] = (box.mins[i] - start[i]) - ext[i];
    expMax[i] = (box.maxs[i] - start[i]) + ext[i];
    startOutMin[i] = 0.0f < expMin[i];
    endOutMin[i] = delta[i] < expMin[i];
    startOutMax[i] = 0.0f > expMax[i];
    endOutMax[i] = delta[i] > expMax[i];
    if ((startOutMin[i] && endOutMin[i]) || (startOutMax[i] && endOutMax[i])) {
      return;
    }
  }

  bool cross[3];
  float invDelta[3];
  float mint[3];
  float maxt[3];
  for (int i = 0; i < 3; ++i) {
    cross[i] = (startOutMin[i] != endOutMin[i]) || (startOutMax[i] != endOutMax[i]);
    invDelta[i] = delta[i] != 0.0f ? 1.0f / delta[i] : 0.0f;
    const float tmin = expMin[i] * invDelta[i];
    const float tmax = expMax[i] * invDelta[i];
    mint[i] = cross[i] ? (tmin < tmax ? tmin : tmax) : -FLT_MAX;
    maxt[i] = cross[i] ? (tmin < tmax ? tmax : tmin) : FLT_MAX;
  }

  float lastIn = mint[0] > mint[1] ? (mint[0] > mint[2] ? mint[0] : mint[2])
                                   : (mint[1] > mint[2] ? mint[1] : mint[2]);
  float firstOut = maxt[0] < maxt[1] ? (maxt[0] < maxt[2] ? maxt[0] : maxt[2])
                                     : (maxt[1] < maxt[2] ? maxt[1] : maxt[2]);
  if (firstOut > 1.0f) firstOut = 1.0f;
  if (lastIn < 0.0f) lastIn = 0.0f;
  if (lastIn > firstOut) return;

  // Second pass with kDistEpsilon expansion to determine hit fraction & face.
  float lastIn2 = -FLT_MAX;
  float firstOut2 = FLT_MAX;
  int faceIndex = 0;
  for (int i = 0; i < 3; ++i) {
    const float lo = expMin[i] - kCollisionDistEpsilon;
    const float hi = expMax[i] + kCollisionDistEpsilon;
    const float fTmin = lo * invDelta[i];
    const float fTmax = hi * invDelta[i];
    const float fMint = cross[i] ? (fTmin < fTmax ? fTmin : fTmax) : -FLT_MAX;
    const float fMaxt = cross[i] ? (fTmin < fTmax ? fTmax : fTmin) : FLT_MAX;
    if (fMint > lastIn2) {
      lastIn2 = fMint;
      faceIndex = fTmin <= fTmax ? i : i + 3;
    }
    if (fMaxt < firstOut2) firstOut2 = fMaxt;
  }
  if (lastIn2 < 0.0f) lastIn2 = 0.0f;
  if (firstOut2 > 1.0f) firstOut2 = 1.0f;
  if (lastIn2 > firstOut2) return;

  bool startOut = startOutMin[0] || startOutMax[0]
      || startOutMin[1] || startOutMax[1]
      || startOutMin[2] || startOutMax[2];
  const float t1 = lastIn2;
  const float t2 = firstOut2;
  // [S] engine/cmodel.cpp:977
  if (startOut && ctx.isPoint && ctx.hit.fractionLeftSolid > t1) {
    startOut = false;
  }

  if (!startOut) {
    ctx.hit.startSolid = true;
    ctx.hit.contents = brush.contents;
    if (t2 >= 1.0f) {
      ctx.hit.allSolid = true;
      ctx.hit.fraction = 0.0f;
    } else if (t2 > ctx.hit.fractionLeftSolid) {
      ctx.hit.fractionLeftSolid = t2;
      if (ctx.hit.fraction <= t2) {
        ctx.hit.fraction = 1.0f;
        ctx.hit.plane = CollisionPlane{};
      }
    }
    return;
  }

  if (t1 < ctx.hit.fraction) {
    ctx.hit.fraction = t1;
    ctx.hit.contents = brush.contents;
    ctx.hit.plane = CollisionPlane{};
    if (faceIndex >= 3) {
      const int axis = faceIndex - 3;
      ctx.hit.plane.dist = box.maxs[axis];
      ctx.hit.plane.normal[axis] = 1.0f;
    } else {
      ctx.hit.plane.dist = -box.mins[faceIndex];
      ctx.hit.plane.normal[faceIndex] = -1.0f;
    }
  }
}

// [S] engine/cmodel.cpp:1211-1375 CM_ClipBoxToBrush for general brushes.
void clipGeneralBrush(TraceContext& ctx, const CollisionBrush& brush) {
  if (brush.numSides <= 0 || brush.firstSide < 0) return;
  float enterFrac = -1.0f;  // NEVER_UPDATED
  float leaveFrac = 1.0f;
  bool getOut = false;
  bool startOut = false;
  const CollisionBrushSide* leadSide = nullptr;

  const std::size_t firstSide = static_cast<std::size_t>(brush.firstSide);
  const std::size_t numSides = static_cast<std::size_t>(brush.numSides);
  if (firstSide > ctx.world.sides.size() || numSides > ctx.world.sides.size() - firstSide) {
    return;
  }

  for (std::size_t i = 0; i < numSides; ++i) {
    const CollisionBrushSide& side = ctx.world.sides[firstSide + i];
    if (side.planeIndex >= ctx.world.planes.size()) return;
    const CollisionPlane& plane = ctx.world.planes[side.planeIndex];

    float dist = plane.dist;
    if (!ctx.isPoint) {
      // [S] engine/cmodel.cpp:1247-1254: non-point box sweeps include bevel planes
      // and expand plane distance symmetrically by |normal| . extents.
      if (ctx.ray.ignoreBevelPlanes && side.bevel != 0) continue;
      dist += extentAlongNormal(plane.normal, ctx.ext);
    } else {
      // [S] engine/cmodel.cpp:1259-1261: point traces skip bevel planes.
      if (side.bevel != 0) continue;
    }

    const float d1 = dotNormal(plane.normal, ctx.start) - dist;
    const float d2 = dotNormal(plane.normal, ctx.end) - dist;

    if (d1 > 0.0f) {
      startOut = true;
      if (d2 > 0.0f) return;
    } else {
      if (d2 <= 0.0f) continue;
      getOut = true;
    }

    if (d1 > d2) {
      float f = d1 - kCollisionDistEpsilon;
      if (f < 0.0f) f = 0.0f;
      f /= (d1 - d2);
      if (f > enterFrac) {
        enterFrac = f;
        leadSide = &side;
      }
    } else {
      const float f = (d1 + kCollisionDistEpsilon) / (d1 - d2);
      if (f < leaveFrac) leaveFrac = f;
    }
  }

  // [S] engine/cmodel.cpp:1317-1327: point-only fractionLeftSolid update.
  if (ctx.isPoint && startOut) {
    if ((ctx.hit.fractionLeftSolid - enterFrac) > 0.0f) startOut = false;
  }

  if (!startOut) {
    ctx.hit.startSolid = true;
    ctx.hit.contents = brush.contents;
    if (!getOut) {
      ctx.hit.allSolid = true;
      ctx.hit.fraction = 0.0f;
      ctx.hit.fractionLeftSolid = 1.0f;
    } else if (leaveFrac != 1.0f && leaveFrac > ctx.hit.fractionLeftSolid) {
      ctx.hit.fractionLeftSolid = leaveFrac;
      if (ctx.hit.fraction <= leaveFrac) {
        ctx.hit.fraction = 1.0f;
        ctx.hit.plane = CollisionPlane{};
      }
    }
    return;
  }

  // [S] engine/cmodel.cpp:1361-1374: require enterFrac > NEVER_UPDATED (-1.0f).
  if (enterFrac > -1.0f && enterFrac < leaveFrac && enterFrac < ctx.hit.fraction && leadSide != nullptr) {
    if (enterFrac < 0.0f) enterFrac = 0.0f;
    ctx.hit.fraction = enterFrac;
    ctx.hit.contents = brush.contents;
    ctx.hit.plane = ctx.world.planes[leadSide->planeIndex];
  }
}

void clipBrush(TraceContext& ctx, const CollisionBrush& brush) {
  ++ctx.hit.clipCalls;
  if (brush.boxIndex >= 0 && static_cast<std::size_t>(brush.boxIndex) < ctx.world.boxes.size()) {
    clipBoxBrush(ctx, brush);
    return;
  }
  clipGeneralBrush(ctx, brush);
}

// [S] engine/cmodel.cpp:1471-1562 CM_TraceToLeaf (world brush loop).
bool visitLeaf(TraceContext& ctx, std::int32_t leafIndex) {
  if (leafIndex < 0 || static_cast<std::size_t>(leafIndex) >= ctx.world.leafs.size()) {
    return false;
  }
  const CollisionLeaf& leaf = ctx.world.leafs[static_cast<std::size_t>(leafIndex)];
  ++ctx.hit.leafVisits;
  const std::size_t first = leaf.firstLeafBrush;
  const std::size_t count = leaf.numLeafBrushes;
  for (std::size_t i = 0; i < count; ++i) {
    const std::size_t entry = first + i;
    if (entry >= ctx.world.leafBrushes.size()) return false;
    const std::int32_t brushIndex = static_cast<std::int32_t>(ctx.world.leafBrushes[entry]);
    if (static_cast<std::size_t>(brushIndex) >= ctx.world.brushes.size()) continue;
    const CollisionBrush& brush = ctx.world.brushes[static_cast<std::size_t>(brushIndex)];
    if (!visitBrush(ctx, brushIndex)) continue;
    if ((brush.contents & ctx.ray.mask) == 0) continue;
    clipBrush(ctx, brush);
    if (ctx.hit.fraction == 0.0f) return false;
  }
  if (ctx.hit.startSolid) return false;
  return true;
}

// [S] engine/cmodel.cpp:1925-2029 CM_RecursiveHullCheckImpl.
void recursiveHullCheck(TraceContext& ctx, std::int32_t nodeIndex,
    float p1f, float p2f, const CollisionVec3& p1, const CollisionVec3& p2, int depth) {
  if (ctx.hit.fraction <= p1f) return;
  if (nodeIndex < 0) {
    visitLeaf(ctx, -1 - nodeIndex);
    return;
  }
  if (depth >= kMaxTreeDepth) return;
  if (static_cast<std::size_t>(nodeIndex) >= ctx.world.nodes.size()) return;
  const CollisionNode& node = ctx.world.nodes[static_cast<std::size_t>(nodeIndex)];
  if (node.planeIndex < 0 || static_cast<std::size_t>(node.planeIndex) >= ctx.world.planes.size()) {
    return;
  }
  const CollisionPlane& plane = ctx.world.planes[static_cast<std::size_t>(node.planeIndex)];
  const int type = axialAxis(plane);

  float t1 = 0.0f;
  float t2 = 0.0f;
  float offset = 0.0f;
  if (type >= 0 && type < 3) {
    t1 = (type == 0 ? p1.x : (type == 1 ? p1.y : p1.z)) - plane.dist;
    t2 = (type == 0 ? p2.x : (type == 1 ? p2.y : p2.z)) - plane.dist;
    offset = type == 0 ? ctx.ext.x : (type == 1 ? ctx.ext.y : ctx.ext.z);
  } else {
    t1 = dotNormal(plane.normal, p1) - plane.dist;
    t2 = dotNormal(plane.normal, p2) - plane.dist;
    offset = ctx.isPoint ? 0.0f : extentAlongNormal(plane.normal, ctx.ext);
  }

  if (t1 > offset && t2 > offset) {
    recursiveHullCheck(ctx, node.children[0], p1f, p2f, p1, p2, depth + 1);
    return;
  }
  if (t1 < -offset && t2 < -offset) {
    recursiveHullCheck(ctx, node.children[1], p1f, p2f, p1, p2, depth + 1);
    return;
  }

  float frac = 1.0f;
  float frac2 = 0.0f;
  int side = 0;
  if (t1 < t2) {
    const float invDist = 1.0f / (t1 - t2);
    side = 1;
    frac2 = (t1 + offset + kCollisionDistEpsilon) * invDist;
    frac = (t1 - offset - kCollisionDistEpsilon) * invDist;
  } else if (t1 > t2) {
    const float invDist = 1.0f / (t1 - t2);
    side = 0;
    frac2 = (t1 - offset - kCollisionDistEpsilon) * invDist;
    frac = (t1 + offset + kCollisionDistEpsilon) * invDist;
  }

  frac = clamp01(frac);
  const float midf = p1f + (p2f - p1f) * frac;
  const CollisionVec3 mid{
      p1.x + (p2.x - p1.x) * frac,
      p1.y + (p2.y - p1.y) * frac,
      p1.z + (p2.z - p1.z) * frac};
  recursiveHullCheck(ctx, node.children[side], p1f, midf, p1, mid, depth + 1);

  frac2 = clamp01(frac2);
  const float midf2 = p1f + (p2f - p1f) * frac2;
  const CollisionVec3 mid2{
      p1.x + (p2.x - p1.x) * frac2,
      p1.y + (p2.y - p1.y) * frac2,
      p1.z + (p2.z - p1.z) * frac2};
  recursiveHullCheck(ctx, node.children[side ^ 1], midf2, p2f, mid2, p2, depth + 1);
}

// [S] engine/cmodel.cpp:1377-1392 IsTraceBoxIntersectingBoxBrush.
bool boxOverlapsBoxBrush(const CollisionRay& ray, const CollisionBoxBrush& box) {
  const float mins[3] = {ray.mins.x, ray.mins.y, ray.mins.z};
  const float maxs[3] = {ray.maxs.x, ray.maxs.y, ray.maxs.z};
  const float start[3] = {ray.start.x, ray.start.y, ray.start.z};
  for (int i = 0; i < 3; ++i) {
    const float lo = start[i] + mins[i];
    const float hi = start[i] + maxs[i];
    if (lo > box.maxs[i] || hi < box.mins[i]) return false;
  }
  return true;
}

// [S] engine/cmodel.cpp:2066-2097 leaf collection for unswept box tests.
void collectUnsweptLeafs(const CollisionWorld& world, std::int32_t nodeIndex,
    const CollisionVec3& boxMins, const CollisionVec3& boxMaxs,
    std::vector<std::int32_t>& leafs, int depth) {
  if (nodeIndex < 0) {
    leafs.push_back(-1 - nodeIndex);
    return;
  }
  if (depth >= kMaxTreeDepth) return;
  if (static_cast<std::size_t>(nodeIndex) >= world.nodes.size()) return;
  const CollisionNode& node = world.nodes[static_cast<std::size_t>(nodeIndex)];
  if (node.planeIndex < 0 || static_cast<std::size_t>(node.planeIndex) >= world.planes.size()) {
    return;
  }
  const CollisionPlane& plane = world.planes[static_cast<std::size_t>(node.planeIndex)];
  const int type = axialAxis(plane);

  float lo = 0.0f;
  float hi = 0.0f;
  if (type >= 0 && type < 3) {
    lo = (type == 0 ? boxMins.x : (type == 1 ? boxMins.y : boxMins.z)) - plane.dist;
    hi = (type == 0 ? boxMaxs.x : (type == 1 ? boxMaxs.y : boxMaxs.z)) - plane.dist;
  } else {
    lo = dotNormal(plane.normal, boxMins) - plane.dist;
    hi = dotNormal(plane.normal, boxMaxs) - plane.dist;
  }
  if (lo >= 0.0f) {
    collectUnsweptLeafs(world, node.children[0], boxMins, boxMaxs, leafs, depth + 1);
  } else if (hi < 0.0f) {
    collectUnsweptLeafs(world, node.children[1], boxMins, boxMaxs, leafs, depth + 1);
  } else {
    collectUnsweptLeafs(world, node.children[0], boxMins, boxMaxs, leafs, depth + 1);
    collectUnsweptLeafs(world, node.children[1], boxMins, boxMaxs, leafs, depth + 1);
  }
}

CollisionVec3 symmetricExtents(const CollisionRay& ray) {
  const float ax0 = absFloat(ray.mins.x);
  const float ax1 = absFloat(ray.maxs.x);
  const float ay0 = absFloat(ray.mins.y);
  const float ay1 = absFloat(ray.maxs.y);
  const float az0 = absFloat(ray.mins.z);
  const float az1 = absFloat(ray.maxs.z);
  return CollisionVec3{
      ax0 > ax1 ? ax0 : ax1,
      ay0 > ay1 ? ay0 : ay1,
      az0 > az1 ? az0 : az1};
}

// [S] engine/cmodel.cpp:1724-1750 CM_ComputeTraceEndpoints.
void computeTraceEndpoints(const CollisionRay& ray, const CollisionVec3& delta,
    CollisionTraceResult& hit) {
  if (hit.fractionLeftSolid == 1.0f) {
    hit.startSolid = true;
    hit.allSolid = true;
    hit.fraction = 0.0f;
    hit.endPosition = ray.start;
    return;
  }
  if (hit.fraction == 1.0f) {
    hit.endPosition = ray.end;
  } else if (hit.fraction == 0.0f) {
    hit.endPosition = ray.start;
  } else {
    hit.endPosition = CollisionVec3{
        ray.start.x + delta.x * hit.fraction,
        ray.start.y + delta.y * hit.fraction,
        ray.start.z + delta.z * hit.fraction};
  }
}

}  // namespace

bool buildCollisionWorldFromLumps(
    const std::uint8_t* planeLump, std::size_t planeBytes,
    const std::uint8_t* nodeLump, std::size_t nodeBytes,
    const std::uint8_t* leafLump, std::size_t leafBytes,
    const std::uint8_t* leafBrushLump, std::size_t leafBrushBytes,
    const std::uint8_t* brushLump, std::size_t brushBytes,
    const std::uint8_t* sideLump, std::size_t sideBytes,
    CollisionWorld& out, std::string& reason) {
  out = CollisionWorld{};
  reason.clear();

  if ((planeBytes > 0 && planeLump == nullptr)
      || (nodeBytes > 0 && nodeLump == nullptr)
      || (leafBytes > 0 && leafLump == nullptr)
      || (leafBrushBytes > 0 && leafBrushLump == nullptr)
      || (brushBytes > 0 && brushLump == nullptr)
      || (sideBytes > 0 && sideLump == nullptr)) {
    reason = detailReason("LAYOUT", "null lump pointer with non-zero byte length");
    return false;
  }
  if (planeBytes % 20 != 0) {
    reason = detailReason("LAYOUT", "plane lump " + std::to_string(planeBytes)
        + " bytes is not a multiple of 20");
    return false;
  }
  if (brushBytes % 12 != 0) {
    reason = detailReason("LAYOUT", "brush lump " + std::to_string(brushBytes)
        + " bytes is not a multiple of 12");
    return false;
  }
  if (sideBytes % 8 != 0) {
    reason = detailReason("LAYOUT", "brushside lump " + std::to_string(sideBytes)
        + " bytes is not a multiple of 8");
    return false;
  }
  if (leafBrushBytes % 2 != 0) {
    reason = detailReason("LAYOUT", "leafbrush lump " + std::to_string(leafBrushBytes)
        + " bytes is not a multiple of 2");
    return false;
  }
  if (nodeBytes % 32 != 0) {
    reason = detailReason("NODE_LAYOUT", "nodes lump " + std::to_string(nodeBytes)
        + " bytes is not a multiple of 32");
    return false;
  }
  if (leafBytes % 32 != 0) {
    reason = detailReason("LEAF_LAYOUT", "leafs lump " + std::to_string(leafBytes)
        + " bytes is not a multiple of 32");
    return false;
  }

  CollisionWorld world;

  const std::size_t planeCount = planeBytes / 20;
  world.planes.resize(planeCount);
  for (std::size_t i = 0; i < planeCount; ++i) {
    const std::size_t at = i * 20;
    world.planes[i].normal[0] = readPod<float>(planeLump, planeBytes, at + 0);
    world.planes[i].normal[1] = readPod<float>(planeLump, planeBytes, at + 4);
    world.planes[i].normal[2] = readPod<float>(planeLump, planeBytes, at + 8);
    world.planes[i].dist = readPod<float>(planeLump, planeBytes, at + 12);
  }

  const std::size_t brushCount = brushBytes / 12;
  world.brushes.resize(brushCount);
  for (std::size_t i = 0; i < brushCount; ++i) {
    const std::size_t at = i * 12;
    world.brushes[i].firstSide = readPod<std::int32_t>(brushLump, brushBytes, at + 0);
    world.brushes[i].numSides = readPod<std::int32_t>(brushLump, brushBytes, at + 4);
    world.brushes[i].contents = readPod<std::int32_t>(brushLump, brushBytes, at + 8);
    world.brushes[i].boxIndex = -1;
  }

  const std::size_t sideCount = sideBytes / 8;
  world.sides.resize(sideCount);
  for (std::size_t i = 0; i < sideCount; ++i) {
    const std::size_t at = i * 8;
    // [S] public/bspfile.h:877-884 (8-byte dbrushside_t) and
    // [S] engine/cmodel_bsp.cpp:806 (direct planenum index, no flip bit).
    world.sides[i].planeIndex = readPod<std::uint16_t>(sideLump, sideBytes, at + 0);
    world.sides[i].texinfo = readPod<std::int16_t>(sideLump, sideBytes, at + 2);
    world.sides[i].dispinfo = readPod<std::int16_t>(sideLump, sideBytes, at + 4);
    world.sides[i].bevel = readPod<std::int16_t>(sideLump, sideBytes, at + 6);
  }

  const std::size_t leafBrushCount = leafBrushBytes / 2;
  world.leafBrushes.resize(leafBrushCount);
  for (std::size_t i = 0; i < leafBrushCount; ++i) {
    world.leafBrushes[i] = readPod<std::uint16_t>(leafBrushLump, leafBrushBytes, i * 2);
  }

  const std::size_t leafCount = leafBytes / 32;
  world.leafs.resize(leafCount);
  for (std::size_t leaf = 0; leaf < leafCount; ++leaf) {
    const std::size_t at = leaf * 32;
    world.leafs[leaf].contents = readPod<std::int32_t>(leafLump, leafBytes, at + 0);
    world.leafs[leaf].firstLeafBrush = readPod<std::uint16_t>(leafLump, leafBytes, at + 24);
    world.leafs[leaf].numLeafBrushes = readPod<std::uint16_t>(leafLump, leafBytes, at + 26);

    const std::uint64_t end = static_cast<std::uint64_t>(world.leafs[leaf].firstLeafBrush)
        + static_cast<std::uint64_t>(world.leafs[leaf].numLeafBrushes);
    if (end > static_cast<std::uint64_t>(world.leafBrushes.size())) {
      reason = detailReason("LEAF_RANGE", "leaf " + std::to_string(leaf) + " brush range "
          + std::to_string(world.leafs[leaf].firstLeafBrush) + "+"
          + std::to_string(world.leafs[leaf].numLeafBrushes) + " exceeds "
          + std::to_string(world.leafBrushes.size()) + " leafbrush entries");
      return false;
    }
  }

  for (std::size_t i = 0; i < world.brushes.size(); ++i) {
    const CollisionBrush& brush = world.brushes[i];
    if (brush.firstSide < 0 || brush.numSides <= 0
        || static_cast<std::uint64_t>(static_cast<std::uint32_t>(brush.firstSide))
               + static_cast<std::uint64_t>(static_cast<std::uint32_t>(brush.numSides))
            > static_cast<std::uint64_t>(world.sides.size())) {
      reason = detailReason("BRUSH", "brush " + std::to_string(i) + " side range "
          + std::to_string(brush.firstSide) + "+" + std::to_string(brush.numSides)
          + " is outside " + std::to_string(world.sides.size()) + " sides");
      return false;
    }
  }

  for (std::size_t brushIndex = 0; brushIndex < world.brushes.size(); ++brushIndex) {
    const CollisionBrush& brush = world.brushes[brushIndex];
    const std::size_t first = static_cast<std::size_t>(brush.firstSide);
    for (std::int32_t offset = 0; offset < brush.numSides; ++offset) {
      const CollisionBrushSide& side = world.sides[first + static_cast<std::size_t>(offset)];
      if (static_cast<std::size_t>(side.planeIndex) >= world.planes.size()) {
        reason = detailReason("SIDE_PLANE", "brush " + std::to_string(brushIndex) + " side "
            + std::to_string(offset) + " planenum " + std::to_string(side.planeIndex)
            + " is outside " + std::to_string(world.planes.size()) + " planes");
        return false;
      }
    }
  }

  for (std::size_t i = 0; i < world.leafBrushes.size(); ++i) {
    if (static_cast<std::size_t>(world.leafBrushes[i]) >= world.brushes.size()) {
      reason = detailReason("LEAF_BRUSH", "leafbrush entry " + std::to_string(i)
          + " brush index " + std::to_string(world.leafBrushes[i])
          + " is outside " + std::to_string(world.brushes.size()) + " brushes");
      return false;
    }
  }

  const std::size_t nodeCount = nodeBytes / 32;
  world.nodes.resize(nodeCount);
  for (std::size_t i = 0; i < nodeCount; ++i) {
    const std::size_t at = i * 32;
    const std::int32_t planeIndex = readPod<std::int32_t>(nodeLump, nodeBytes, at + 0);
    const std::int32_t child0 = readPod<std::int32_t>(nodeLump, nodeBytes, at + 4);
    const std::int32_t child1 = readPod<std::int32_t>(nodeLump, nodeBytes, at + 8);
    if (planeIndex < 0 || static_cast<std::size_t>(planeIndex) >= world.planes.size()) {
      reason = detailReason("NODE_INDEX", "node " + std::to_string(i) + " plane index "
          + std::to_string(planeIndex) + " is outside "
          + std::to_string(world.planes.size()) + " planes");
      return false;
    }
    world.nodes[i].planeIndex = planeIndex;
    world.nodes[i].children[0] = child0;
    world.nodes[i].children[1] = child1;
  }

  for (std::size_t i = 0; i < nodeCount; ++i) {
    for (int child = 0; child < 2; ++child) {
      const std::int32_t value = world.nodes[i].children[child];
      if (value >= 0) {
        if (static_cast<std::size_t>(value) >= nodeCount) {
          reason = detailReason("NODE_CHILD", "node child points past the node list");
          return false;
        }
      } else {
        const std::int32_t leafIndex = -1 - value;
        if (leafIndex < 0 || static_cast<std::size_t>(leafIndex) >= leafCount) {
          reason = detailReason("NODE_CHILD", "node child points past the leaf list");
          return false;
        }
      }
    }
  }

  for (const CollisionBrush& brush : world.brushes) {
    if ((brush.contents & kMaskSolidCamera) != 0) ++world.blockingBrushes;
  }
  for (const CollisionBrushSide& side : world.sides) {
    if (side.bevel != 0) ++world.bevelSides;
    if (side.dispinfo > 0) ++world.dispinfoSides;
  }

  for (std::size_t i = 0; i < world.brushes.size(); ++i) {
    CollisionBoxBrush box;
    bool anomaly = false;
    if (extractBoxBrush(world.brushes[i], world.sides, world.planes, box, anomaly)) {
      world.brushes[i].boxIndex = static_cast<std::int32_t>(world.boxes.size());
      world.boxes.push_back(box);
    } else if (anomaly) {
      ++world.boxAnomalies;
    }
  }

  out = std::move(world);
  return true;
}

bool loadCollisionWorldFromBspBytes(
    const std::vector<std::uint8_t>& bspBytes,
    CollisionWorld& out, std::string& reason) {
  out = CollisionWorld{};
  reason.clear();

  if (bspBytes.size() < kBspHeaderBytes) {
    reason = detailReason("BSP_HEADER", "file is smaller than VBSP header");
    return false;
  }
  const std::uint32_t magic = readPod<std::uint32_t>(bspBytes.data(), bspBytes.size(), 0);
  if (magic != kVbspMagic) {
    reason = detailReason("BSP_HEADER", "not a VBSP file");
    return false;
  }
  const std::int32_t version = readPod<std::int32_t>(bspBytes.data(), bspBytes.size(), 4);
  if (version < kMinBspVersion || version > kMaxBspVersion) {
    reason = detailReason("BSP_VERSION", "unsupported BSP version " + std::to_string(version));
    return false;
  }

  std::vector<std::uint8_t> planes;
  std::vector<std::uint8_t> nodes;
  std::vector<std::uint8_t> leafs;
  std::vector<std::uint8_t> leafBrushes;
  std::vector<std::uint8_t> brushes;
  std::vector<std::uint8_t> sides;

  std::string decodeError;
  if (!BspParser::decodeLumpBytes(bspBytes, kCollisionLumpPlanes, planes, &decodeError)) {
    reason = detailReason("LZMA", "lump 1 (planes): " + decodeError);
    return false;
  }
  if (!BspParser::decodeLumpBytes(bspBytes, kCollisionLumpNodes, nodes, &decodeError)) {
    reason = detailReason("LZMA", "lump 5 (nodes): " + decodeError);
    return false;
  }
  if (!BspParser::decodeLumpBytes(bspBytes, kCollisionLumpLeafs, leafs, &decodeError)) {
    reason = detailReason("LZMA", "lump 10 (leafs): " + decodeError);
    return false;
  }
  if (!BspParser::decodeLumpBytes(bspBytes, kCollisionLumpLeafBrushes, leafBrushes, &decodeError)) {
    reason = detailReason("LZMA", "lump 17 (leafbrushes): " + decodeError);
    return false;
  }
  if (!BspParser::decodeLumpBytes(bspBytes, kCollisionLumpBrushes, brushes, &decodeError)) {
    reason = detailReason("LZMA", "lump 18 (brushes): " + decodeError);
    return false;
  }
  if (!BspParser::decodeLumpBytes(bspBytes, kCollisionLumpBrushSides, sides, &decodeError)) {
    reason = detailReason("LZMA", "lump 19 (brushsides): " + decodeError);
    return false;
  }

  if (planes.empty() || nodes.empty() || leafs.empty()) {
    reason = detailReason("EMPTY_BSP", "missing required collision lumps (planes/nodes/leafs)");
    return false;
  }

  return buildCollisionWorldFromLumps(
      planes.data(), planes.size(),
      nodes.data(), nodes.size(),
      leafs.data(), leafs.size(),
      leafBrushes.data(), leafBrushes.size(),
      brushes.data(), brushes.size(),
      sides.data(), sides.size(),
      out, reason);
}

void clipCollisionBrushForTest(const CollisionWorld& world, const CollisionRay& ray,
    const CollisionBrush& brush, bool isPoint, CollisionTraceResult& hit) {
  const CollisionVec3 ext = symmetricExtents(ray);
  const CollisionVec3 delta = subVec3(ray.end, ray.start);
  std::vector<std::uint32_t> localStamps(world.brushes.size(), 0);
  TraceContext ctx{
      world, ray, ray.start, ray.end, delta, ext, isPoint, hit,
      localStamps.data(), localStamps.size(), 1};
  clipBrush(ctx, brush);
  computeTraceEndpoints(ray, delta, hit);
}

bool testBoxInCollisionBrushForTest(const CollisionWorld& world, const CollisionRay& ray,
    const CollisionBrush& brush) {
  if (brush.boxIndex >= 0 && static_cast<std::size_t>(brush.boxIndex) < world.boxes.size()) {
    return boxOverlapsBoxBrush(ray, world.boxes[static_cast<std::size_t>(brush.boxIndex)]);
  }
  if (brush.numSides <= 0 || brush.firstSide < 0) return false;
  const std::size_t firstSide = static_cast<std::size_t>(brush.firstSide);
  const std::size_t numSides = static_cast<std::size_t>(brush.numSides);
  if (firstSide > world.sides.size() || numSides > world.sides.size() - firstSide) {
    return false;
  }
  const float mins[3] = {ray.mins.x, ray.mins.y, ray.mins.z};
  const float maxs[3] = {ray.maxs.x, ray.maxs.y, ray.maxs.z};
  for (std::size_t i = 0; i < numSides; ++i) {
    const CollisionBrushSide& side = world.sides[firstSide + i];
    if (side.planeIndex >= world.planes.size()) return false;
    const CollisionPlane& plane = world.planes[side.planeIndex];
    float ofs[3];
    for (int j = 0; j < 3; ++j) {
      ofs[j] = plane.normal[j] < 0.0f ? maxs[j] : mins[j];
    }
    const float ofsDot = ofs[0] * plane.normal[0] + ofs[1] * plane.normal[1]
        + ofs[2] * plane.normal[2];
    const float dist = plane.dist - ofsDot;
    const float d1 = dotNormal(plane.normal, ray.start) - dist;
    if (d1 > 0.0f) return false;
  }
  return true;
}

CollisionTraceResult traceCollisionHull(const CollisionWorld& world, const CollisionRay& ray) {
  CollisionTraceResult hit;
  hit.endPosition = ray.end;
  if (world.nodes.empty()
      || !finiteVec3(ray.start) || !finiteVec3(ray.end)
      || !finiteVec3(ray.mins) || !finiteVec3(ray.maxs)) {
    return hit;
  }

  const CollisionVec3 ext = symmetricExtents(ray);
  const bool isPoint = ext.x == 0.0f && ext.y == 0.0f && ext.z == 0.0f;
  const CollisionVec3 delta = subVec3(ray.end, ray.start);
  const bool swept = delta.x != 0.0f || delta.y != 0.0f || delta.z != 0.0f;

  // Per-thread stamp table avoids per-trace heap allocation ([S] cmodel_private.h:78-82).
  thread_local std::vector<std::uint32_t> tlsStamps;
  thread_local std::uint32_t tlsStamp = 0;
  if (tlsStamps.size() < world.brushes.size()) {
    tlsStamps.assign(world.brushes.size(), 0);
  }
  if (++tlsStamp == 0) {
    std::fill(tlsStamps.begin(), tlsStamps.end(), 0);
    tlsStamp = 1;
  }

  TraceContext ctx{
      world, ray, ray.start, ray.end, delta, ext, isPoint, hit,
      tlsStamps.data(), world.brushes.size(), tlsStamp};

  if (!swept) {
    // [S] engine/cmodel.cpp:2078-2096 CM_UnsweptBoxTrace.
    const CollisionVec3 boxMins{
        ray.start.x - ext.x - 1.0f, ray.start.y - ext.y - 1.0f, ray.start.z - ext.z - 1.0f};
    const CollisionVec3 boxMaxs{
        ray.start.x + ext.x + 1.0f, ray.start.y + ext.y + 1.0f, ray.start.z + ext.z + 1.0f};
    std::vector<std::int32_t> leafs;
    collectUnsweptLeafs(world, 0, boxMins, boxMaxs, leafs, 0);
    bool foundNonSolid = false;
    std::vector<std::uint8_t> leafStamps(world.leafs.size(), 0);
    for (std::int32_t leafIndex : leafs) {
      if (leafIndex < 0 || static_cast<std::size_t>(leafIndex) >= world.leafs.size()) continue;
      const std::size_t li = static_cast<std::size_t>(leafIndex);
      if (leafStamps[li] != 0) continue;
      leafStamps[li] = 1;
      const CollisionLeaf& leaf = world.leafs[li];
      if ((leaf.contents & kContentsSolid) == 0) foundNonSolid = true;
      ++ctx.hit.leafVisits;
      for (std::size_t i = 0; i < leaf.numLeafBrushes; ++i) {
        const std::size_t entry = static_cast<std::size_t>(leaf.firstLeafBrush) + i;
        if (entry >= world.leafBrushes.size()) break;
        const std::int32_t brushIndex = static_cast<std::int32_t>(world.leafBrushes[entry]);
        if (static_cast<std::size_t>(brushIndex) >= world.brushes.size()) continue;
        const CollisionBrush& brush = world.brushes[static_cast<std::size_t>(brushIndex)];
        if (!visitBrush(ctx, brushIndex)) continue;
        if ((brush.contents & ray.mask) == 0) continue;
        if (testBoxInCollisionBrushForTest(world, ray, brush)) {
          ctx.hit.startSolid = true;
          ctx.hit.allSolid = true;
          ctx.hit.fraction = 0.0f;
          ctx.hit.fractionLeftSolid = 1.0f;
          ctx.hit.contents = brush.contents;
          break;
        }
      }
      if (ctx.hit.allSolid) break;
    }
    if (!foundNonSolid && !ctx.hit.allSolid) {
      ctx.hit.startSolid = true;
      ctx.hit.allSolid = true;
      ctx.hit.fraction = 0.0f;
      ctx.hit.fractionLeftSolid = 1.0f;
    }
    computeTraceEndpoints(ray, delta, ctx.hit);
    return ctx.hit;
  }

  recursiveHullCheck(ctx, 0, 0.0f, 1.0f, ctx.start, ctx.end, 0);
  computeTraceEndpoints(ray, delta, ctx.hit);
  return ctx.hit;
}

bool traceCollisionWorldHull(const CollisionWorld& world,
    const float origin[3], const float end[3], float hullHalf,
    std::int32_t mask, CollisionTraceResult& out) {
  out = CollisionTraceResult{};
  if (world.empty() || origin == nullptr || end == nullptr
      || !std::isfinite(hullHalf) || hullHalf < 0.0f) {
    return false;
  }
  for (int axis = 0; axis < 3; ++axis) {
    if (!std::isfinite(origin[axis]) || !std::isfinite(end[axis])) return false;
  }
  CollisionRay ray;
  ray.start = CollisionVec3{origin[0], origin[1], origin[2]};
  ray.end = CollisionVec3{end[0], end[1], end[2]};
  ray.mins = CollisionVec3{-hullHalf, -hullHalf, -hullHalf};
  ray.maxs = CollisionVec3{hullHalf, hullHalf, hullHalf};
  ray.mask = mask;
  out = traceCollisionHull(world, ray);
  return true;
}

}  // namespace tf2::native
