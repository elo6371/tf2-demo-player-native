// collision_world_probe.cpp -- Self-test and BSP ray-sweep parity probe for
// tf2::native::CollisionWorld (R1-a + R1-b upgraded into product code).
//
// Modes:
//   collision_world_probe [--self-test]
//   collision_world_probe <map.bsp> --rays <rays.txt> [--half-extent 6]
//                         [--mask 0x0200400B] [--limit N] [--ignore-bevels]
//
// ASCII only (MSVC /FC with non-ASCII comments under CP936 swallows next line).
#include "collision_world.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace tf2::native;

int g_failures = 0;
int g_checks = 0;

#define CHECK_TRUE(cond)                                                        \
  do {                                                                          \
    ++g_checks;                                                                 \
    if (!(cond)) {                                                              \
      ++g_failures;                                                             \
      std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);              \
    }                                                                           \
  } while (0)

#define CHECK_NEAR(actual, expected, tol)                                       \
  do {                                                                          \
    ++g_checks;                                                                 \
    const double a_ = static_cast<double>(actual);                              \
    const double e_ = static_cast<double>(expected);                            \
    if (!(std::fabs(a_ - e_) <= static_cast<double>(tol))) {                    \
      ++g_failures;                                                             \
      std::printf("FAIL %s:%d  %s = %.9f, expected %.9f (tol %.9f)\n",         \
          __FILE__, __LINE__, #actual, a_, e_, static_cast<double>(tol));       \
    }                                                                           \
  } while (0)

template <typename T>
void appendPod(std::vector<std::uint8_t>& bytes, T value) {
  const auto* raw = reinterpret_cast<const std::uint8_t*>(&value);
  bytes.insert(bytes.end(), raw, raw + sizeof(T));
}

void writeU32At(std::vector<std::uint8_t>& bytes, std::size_t at, std::uint32_t value) {
  std::memcpy(bytes.data() + at, &value, sizeof(value));
}

struct SideSpec {
  std::uint16_t planenum;
  std::int16_t texinfo;
  std::int16_t dispinfo;
  std::int16_t bevel;
};

std::vector<std::uint8_t> makePlanesLump(const std::vector<CollisionPlane>& planes) {
  std::vector<std::uint8_t> out;
  for (const CollisionPlane& p : planes) {
    appendPod(out, p.normal[0]);
    appendPod(out, p.normal[1]);
    appendPod(out, p.normal[2]);
    appendPod(out, p.dist);
    appendPod(out, std::int32_t{0});
  }
  return out;
}

std::vector<std::uint8_t> makeNodesLump(const std::vector<CollisionNode>& nodes) {
  std::vector<std::uint8_t> out;
  for (const CollisionNode& n : nodes) {
    const std::size_t start = out.size();
    appendPod(out, n.planeIndex);
    appendPod(out, n.children[0]);
    appendPod(out, n.children[1]);
    out.resize(start + 32, 0);
  }
  return out;
}

std::vector<std::uint8_t> makeLeafsLump(const std::vector<CollisionLeaf>& leafs) {
  std::vector<std::uint8_t> out;
  for (const CollisionLeaf& leaf : leafs) {
    const std::size_t start = out.size();
    out.resize(start + 32, 0);
    std::memcpy(out.data() + start + 0, &leaf.contents, 4);
    std::memcpy(out.data() + start + 24, &leaf.firstLeafBrush, 2);
    std::memcpy(out.data() + start + 26, &leaf.numLeafBrushes, 2);
  }
  return out;
}

std::vector<std::uint8_t> makeLeafBrushesLump(const std::vector<std::uint16_t>& values) {
  std::vector<std::uint8_t> out;
  for (std::uint16_t v : values) appendPod(out, v);
  return out;
}

std::vector<std::uint8_t> makeBrushesLump(
    const std::vector<std::array<std::int32_t, 3>>& brushes) {
  std::vector<std::uint8_t> out;
  for (const auto& b : brushes) {
    appendPod(out, b[0]);
    appendPod(out, b[1]);
    appendPod(out, b[2]);
  }
  return out;
}

std::vector<std::uint8_t> makeSidesLump(const std::vector<SideSpec>& specs) {
  std::vector<std::uint8_t> out;
  for (const SideSpec& s : specs) {
    appendPod(out, s.planenum);
    appendPod(out, s.texinfo);
    appendPod(out, s.dispinfo);
    appendPod(out, s.bevel);
  }
  return out;
}

std::vector<CollisionPlane> cubePlanes(float half = 16.0f) {
  std::vector<CollisionPlane> planes(6);
  planes[0].normal[0] = 1.0f;  planes[0].dist = half;
  planes[1].normal[0] = -1.0f; planes[1].dist = half;
  planes[2].normal[1] = 1.0f;  planes[2].dist = half;
  planes[3].normal[1] = -1.0f; planes[3].dist = half;
  planes[4].normal[2] = 1.0f;  planes[4].dist = half;
  planes[5].normal[2] = -1.0f; planes[5].dist = half;
  return planes;
}

std::vector<SideSpec> cubeSides() {
  std::vector<SideSpec> sides;
  for (std::uint16_t i = 0; i < 6; ++i) sides.push_back({i, 3, 0, 0});
  return sides;
}

std::vector<std::uint8_t> buildSyntheticVbsp(
    std::int32_t version,
    const std::vector<std::pair<int, std::vector<std::uint8_t>>>& lumps) {
  std::vector<std::uint8_t> bsp(1036, 0);
  bsp[0] = 'V';
  bsp[1] = 'B';
  bsp[2] = 'S';
  bsp[3] = 'P';
  writeU32At(bsp, 4, static_cast<std::uint32_t>(version));
  for (const auto& entry : lumps) {
    const int lumpIndex = entry.first;
    const auto& data = entry.second;
    if (lumpIndex < 0 || lumpIndex >= 64 || data.empty()) continue;
    while (bsp.size() % 4 != 0) bsp.push_back(0);
    const std::uint32_t offset = static_cast<std::uint32_t>(bsp.size());
    const std::uint32_t length = static_cast<std::uint32_t>(data.size());
    bsp.insert(bsp.end(), data.begin(), data.end());
    const std::size_t dirAt = 8 + static_cast<std::size_t>(lumpIndex) * 16;
    writeU32At(bsp, dirAt + 0, offset);
    writeU32At(bsp, dirAt + 4, length);
  }
  return bsp;
}

void makeFlatWorld(CollisionWorld& world) {
  world = CollisionWorld{};
  CollisionNode root;
  root.planeIndex = 0;
  root.children[0] = -1;
  root.children[1] = -1;
  world.nodes.push_back(root);
  CollisionPlane farPlane;
  farPlane.normal[2] = 1.0f;
  farPlane.dist = 1000.0f;
  world.planes.push_back(farPlane);
  CollisionLeaf leaf;
  leaf.contents = 0;
  leaf.firstLeafBrush = 0;
  leaf.numLeafBrushes = 0;
  world.leafs.push_back(leaf);
}

void makeSplitWorld(CollisionWorld& world) {
  world = CollisionWorld{};
  CollisionNode root;
  root.planeIndex = 0;
  root.children[0] = -2;
  root.children[1] = -1;
  world.nodes.push_back(root);
  CollisionPlane split;
  split.normal[0] = 1.0f;
  split.dist = 0.0f;
  world.planes.push_back(split);
  for (int i = 0; i < 2; ++i) {
    world.leafs.push_back(CollisionLeaf{});
  }
}

int addBoxBrush(CollisionWorld& world, const float mins[3], const float maxs[3],
    std::int32_t contents, bool listInLeaf = true) {
  CollisionBoxBrush box;
  for (int i = 0; i < 3; ++i) {
    box.mins[i] = mins[i];
    box.maxs[i] = maxs[i];
  }
  box.contents = contents;
  world.boxes.push_back(box);
  CollisionBrush brush;
  brush.boxIndex = static_cast<std::int32_t>(world.boxes.size()) - 1;
  brush.contents = contents;
  world.brushes.push_back(brush);
  const int index = static_cast<int>(world.brushes.size()) - 1;
  if (listInLeaf) {
    world.leafs[0].numLeafBrushes =
        static_cast<std::uint16_t>(world.leafs[0].numLeafBrushes + 1);
    world.leafBrushes.push_back(static_cast<std::uint16_t>(index));
  }
  return index;
}

int addGeneralBoxBrush(CollisionWorld& world, const float mins[3], const float maxs[3],
    std::int32_t contents) {
  const int firstPlane = static_cast<int>(world.planes.size());
  for (int axis = 0; axis < 3; ++axis) {
    CollisionPlane plus;
    plus.normal[axis] = 1.0f;
    plus.dist = maxs[axis];
    world.planes.push_back(plus);
    CollisionPlane minus;
    minus.normal[axis] = -1.0f;
    minus.dist = -mins[axis];
    world.planes.push_back(minus);
  }
  const int firstSide = static_cast<int>(world.sides.size());
  for (int i = 0; i < 6; ++i) {
    CollisionBrushSide side;
    side.planeIndex = static_cast<std::uint16_t>(firstPlane + i);
    side.bevel = 0;
    world.sides.push_back(side);
  }
  CollisionBrush brush;
  brush.firstSide = firstSide;
  brush.numSides = 6;
  brush.contents = contents;
  brush.boxIndex = -1;
  world.brushes.push_back(brush);
  const int index = static_cast<int>(world.brushes.size()) - 1;
  world.leafs[0].numLeafBrushes =
      static_cast<std::uint16_t>(world.leafs[0].numLeafBrushes + 1);
  world.leafBrushes.push_back(static_cast<std::uint16_t>(index));
  return index;
}

int addGeneralPlaneBrush(CollisionWorld& world, const float normal[3], float dist,
    std::int16_t bevel, std::int32_t contents) {
  CollisionPlane plane;
  plane.normal[0] = normal[0];
  plane.normal[1] = normal[1];
  plane.normal[2] = normal[2];
  plane.dist = dist;
  world.planes.push_back(plane);
  const int planeIndex = static_cast<int>(world.planes.size()) - 1;
  CollisionBrushSide side;
  side.planeIndex = static_cast<std::uint16_t>(planeIndex);
  side.bevel = bevel;
  world.sides.push_back(side);
  const int sideIndex = static_cast<int>(world.sides.size()) - 1;
  CollisionBrush brush;
  brush.firstSide = sideIndex;
  brush.numSides = 1;
  brush.contents = contents;
  brush.boxIndex = -1;
  world.brushes.push_back(brush);
  const int index = static_cast<int>(world.brushes.size()) - 1;
  world.leafs[0].numLeafBrushes =
      static_cast<std::uint16_t>(world.leafs[0].numLeafBrushes + 1);
  world.leafBrushes.push_back(static_cast<std::uint16_t>(index));
  return index;
}

void addBrushRefToLeaf(CollisionWorld& world, int leafIndex, int brushIndex) {
  CollisionLeaf& leaf = world.leafs[static_cast<std::size_t>(leafIndex)];
  if (leaf.numLeafBrushes == 0) {
    leaf.firstLeafBrush = static_cast<std::uint16_t>(world.leafBrushes.size());
  }
  world.leafBrushes.push_back(static_cast<std::uint16_t>(brushIndex));
  leaf.numLeafBrushes = static_cast<std::uint16_t>(leaf.numLeafBrushes + 1);
}

CollisionRay makeRay(float sx, float sy, float sz, float ex, float ey, float ez,
    float halfExtent = 0.0f) {
  CollisionRay ray;
  ray.start = CollisionVec3{sx, sy, sz};
  ray.end = CollisionVec3{ex, ey, ez};
  ray.mins = CollisionVec3{-halfExtent, -halfExtent, -halfExtent};
  ray.maxs = CollisionVec3{halfExtent, halfExtent, halfExtent};
  ray.mask = kMaskSolidCamera;
  return ray;
}

bool buildFromVectors(
    const std::vector<std::uint8_t>& planes,
    const std::vector<std::uint8_t>& nodes,
    const std::vector<std::uint8_t>& leafs,
    const std::vector<std::uint8_t>& leafBrushes,
    const std::vector<std::uint8_t>& brushes,
    const std::vector<std::uint8_t>& sides,
    CollisionWorld& out, std::string& reason) {
  return buildCollisionWorldFromLumps(
      planes.data(), planes.size(),
      nodes.data(), nodes.size(),
      leafs.data(), leafs.size(),
      leafBrushes.data(), leafBrushes.size(),
      brushes.data(), brushes.size(),
      sides.data(), sides.size(),
      out, reason);
}

void testLumpParsingAndValidation() {
  CollisionWorld world;
  std::string reason;
  CHECK_TRUE(buildFromVectors({}, {}, {}, {}, {}, {}, world, reason));
  CHECK_TRUE(reason.empty());
  CHECK_TRUE(world.empty());

  const std::vector<std::uint8_t> planes = makePlanesLump(cubePlanes(16.0f));
  const std::vector<std::uint8_t> nodes = makeNodesLump({{0, {-1, -1}}});
  const std::vector<std::uint8_t> leafs = makeLeafsLump({{0, 0, 1}});
  const std::vector<std::uint8_t> leafBrushes = makeLeafBrushesLump({0});
  const std::vector<std::uint8_t> brushes = makeBrushesLump({{0, 6, kContentsSolid}});
  const std::vector<std::uint8_t> sides = makeSidesLump(cubeSides());

  CHECK_TRUE(buildFromVectors(planes, nodes, leafs, leafBrushes, brushes, sides, world, reason));
  CHECK_TRUE(reason.empty());
  CHECK_TRUE(world.brushes.size() == 1);
  CHECK_TRUE(world.sides.size() == 6);
  CHECK_TRUE(world.boxes.size() == 1);
  CHECK_TRUE(world.brushes[0].boxIndex == 0);
  CHECK_TRUE(world.blockingBrushes == 1);

  // 8-byte brushside stride check ([S] bspfile.h:877-884): planenum is u16 @0.
  CHECK_TRUE(world.sides[1].planeIndex == 1);
  CHECK_TRUE(world.sides[5].planeIndex == 5);

  // Direct planenum with bit 0x8000 set when plane list has >32768 planes
  // ([S] engine/cmodel_bsp.cpp:806): must NOT fail or flip.
  {
    std::vector<CollisionPlane> manyPlanes(32770);
    manyPlanes[32769].normal[2] = 1.0f;
    manyPlanes[32769].dist = 10.0f;
    std::vector<SideSpec> highSide = {{32769, 0, 0, 0}};
    CollisionWorld highWorld;
    CHECK_TRUE(buildFromVectors(
        makePlanesLump(manyPlanes), nodes, leafs, leafBrushes,
        makeBrushesLump({{0, 1, kContentsSolid}}), makeSidesLump(highSide),
        highWorld, reason));
    CHECK_TRUE(highWorld.sides[0].planeIndex == 32769);
  }

  // Mask membership ([S] bspflags.h:106).
  const std::pair<std::int32_t, std::uint32_t> maskCases[] = {
      {kContentsGrate, 1u},
      {kContentsWindow, 1u},
      {kContentsMonster, 1u},
      {kContentsPlayerClip, 0u},
      {kContentsAux, 0u},
  };
  for (const auto& mc : maskCases) {
    CollisionWorld mw;
    CHECK_TRUE(buildFromVectors(
        planes, nodes, leafs, leafBrushes,
        makeBrushesLump({{0, 6, mc.first}}), sides, mw, reason));
    CHECK_TRUE(mw.blockingBrushes == mc.second);
  }

  // Failure cases clear output and return coded reason.
  std::vector<std::uint8_t> bad7(7, 0);
  CHECK_TRUE(!buildFromVectors(planes, nodes, leafs, leafBrushes, brushes, bad7, world, reason));
  CHECK_TRUE(reason.rfind("LAYOUT: ", 0) == 0);
  CHECK_TRUE(world.brushes.empty() && world.nodes.empty());

  std::vector<std::uint8_t> bad31(31, 0);
  CHECK_TRUE(!buildFromVectors(planes, bad31, leafs, leafBrushes, brushes, sides, world, reason));
  CHECK_TRUE(reason.rfind("NODE_LAYOUT: ", 0) == 0);

  CHECK_TRUE(!buildFromVectors(planes, nodes, bad31, leafBrushes, brushes, sides, world, reason));
  CHECK_TRUE(reason.rfind("LEAF_LAYOUT: ", 0) == 0);

  CHECK_TRUE(!buildFromVectors(
      planes, nodes, leafs, leafBrushes,
      makeBrushesLump({{4, 6, kContentsSolid}}), sides, world, reason));
  CHECK_TRUE(reason.rfind("BRUSH: ", 0) == 0);

  std::vector<SideSpec> badPlaneSide = cubeSides();
  badPlaneSide[2].planenum = 6;
  CHECK_TRUE(!buildFromVectors(
      planes, nodes, leafs, leafBrushes, brushes, makeSidesLump(badPlaneSide), world, reason));
  CHECK_TRUE(reason.rfind("SIDE_PLANE: ", 0) == 0);

  CHECK_TRUE(!buildFromVectors(
      planes, nodes, makeLeafsLump({{0, 0, 2}}), leafBrushes, brushes, sides, world, reason));
  CHECK_TRUE(reason.rfind("LEAF_RANGE: ", 0) == 0);

  CHECK_TRUE(!buildFromVectors(
      planes, nodes, leafs, makeLeafBrushesLump({9}), brushes, sides, world, reason));
  CHECK_TRUE(reason.rfind("LEAF_BRUSH: ", 0) == 0);

  CHECK_TRUE(!buildFromVectors(
      planes, makeNodesLump({{99, {-1, -1}}}), leafs, leafBrushes, brushes, sides, world, reason));
  CHECK_TRUE(reason.rfind("NODE_INDEX: ", 0) == 0);

  CHECK_TRUE(!buildFromVectors(
      planes, makeNodesLump({{0, {-9, -1}}}), leafs, leafBrushes, brushes, sides, world, reason));
  CHECK_TRUE(reason.rfind("NODE_CHILD: ", 0) == 0);
}

void testHullTraceCore() {
  // T1: point trace into box brush.
  {
    CollisionWorld world;
    makeFlatWorld(world);
    const float mins[3] = {-16.0f, -16.0f, -16.0f};
    const float maxs[3] = {16.0f, 16.0f, 16.0f};
    addBoxBrush(world, mins, maxs, kContentsSolid);
    const CollisionTraceResult hit = traceCollisionHull(world, makeRay(0, 0, 100, 0, 0, 0));
    CHECK_NEAR(hit.fraction, 0.8396875, 1e-5);
    CHECK_TRUE(!hit.startSolid && !hit.allSolid);
    CHECK_NEAR(hit.plane.normal[2], 1.0, 1e-6);
    CHECK_NEAR(hit.plane.dist, 16.0, 1e-6);
    CHECK_NEAR(hit.endPosition.z, 16.03125, 1e-4);
    CHECK_TRUE(hit.contents == kContentsSolid);
  }

  // T2: +/-6 box trace into box brush.
  {
    CollisionWorld world;
    makeFlatWorld(world);
    const float mins[3] = {-16.0f, -16.0f, -16.0f};
    const float maxs[3] = {16.0f, 16.0f, 16.0f};
    addBoxBrush(world, mins, maxs, kContentsSolid);
    const CollisionTraceResult hit = traceCollisionHull(world, makeRay(0, 0, 100, 0, 0, 0, 6.0f));
    CHECK_NEAR(hit.fraction, 0.7796875, 1e-5);
    CHECK_NEAR(hit.plane.normal[2], 1.0, 1e-6);
    CHECK_NEAR(hit.endPosition.z, 22.03125, 1e-4);
  }

  // T3: start inside, exits solid.
  {
    CollisionWorld world;
    makeFlatWorld(world);
    const float mins[3] = {-16.0f, -16.0f, -16.0f};
    const float maxs[3] = {16.0f, 16.0f, 16.0f};
    addBoxBrush(world, mins, maxs, kContentsSolid);
    const CollisionTraceResult hit = traceCollisionHull(world, makeRay(0, 0, 0, 0, 0, 50));
    CHECK_TRUE(hit.startSolid && !hit.allSolid);
    CHECK_NEAR(hit.fraction, 1.0, 1e-6);
    CHECK_NEAR(hit.fractionLeftSolid, 0.320625, 1e-5);
    CHECK_NEAR(hit.endPosition.z, 50.0, 1e-6);
  }

  // T4 + T4d: allSolid on box and general brush.
  {
    CollisionWorld boxW;
    makeFlatWorld(boxW);
    const float mins[3] = {-16.0f, -16.0f, -16.0f};
    const float maxs[3] = {16.0f, 16.0f, 16.0f};
    addBoxBrush(boxW, mins, maxs, kContentsSolid);
    const CollisionTraceResult boxHit = traceCollisionHull(boxW, makeRay(0, 0, 0, 0, 0, 1));
    CHECK_TRUE(boxHit.startSolid && boxHit.allSolid);
    CHECK_NEAR(boxHit.fraction, 0.0, 1e-6);
    CHECK_NEAR(boxHit.endPosition.z, 0.0, 1e-6);

    CollisionWorld genW;
    makeFlatWorld(genW);
    addGeneralBoxBrush(genW, mins, maxs, kContentsSolid);
    const CollisionTraceResult genHit = traceCollisionHull(genW, makeRay(0, 0, 0, 0, 0, 1));
    CHECK_TRUE(genHit.startSolid && genHit.allSolid);
    CHECK_NEAR(genHit.fraction, 0.0, 1e-6);
    CHECK_NEAR(genHit.fractionLeftSolid, 1.0, 1e-6);
  }

  // T4b + T4c: start-inside still clips later brush in same leaf and other leaves.
  {
    CollisionWorld world;
    makeFlatWorld(world);
    const float insideMins[3] = {-16.0f, -16.0f, -16.0f};
    const float insideMaxs[3] = {16.0f, 16.0f, 16.0f};
    addBoxBrush(world, insideMins, insideMaxs, kContentsSolid);
    const float wallMins[3] = {-16.0f, -16.0f, 30.0f};
    const float wallMaxs[3] = {16.0f, 16.0f, 31.0f};
    addBoxBrush(world, wallMins, wallMaxs, kContentsSolid);
    const CollisionTraceResult hit = traceCollisionHull(world, makeRay(0, 0, 0, 0, 0, 50));
    CHECK_TRUE(hit.startSolid && !hit.allSolid);
    CHECK_NEAR(hit.fraction, 0.599375, 1e-6);
    CHECK_NEAR(hit.plane.normal[2], -1.0, 1e-6);
  }
  {
    CollisionWorld world;
    makeSplitWorld(world);
    const float insideMins[3] = {-16.0f, -16.0f, -16.0f};
    const float insideMaxs[3] = {-2.0f, 16.0f, 16.0f};
    const int inside = addBoxBrush(world, insideMins, insideMaxs, kContentsSolid, false);
    addBrushRefToLeaf(world, 0, inside);
    const float wallMins[3] = {10.0f, -16.0f, -16.0f};
    const float wallMaxs[3] = {12.0f, 16.0f, 16.0f};
    const int wall = addBoxBrush(world, wallMins, wallMaxs, kContentsSolid, false);
    addBrushRefToLeaf(world, 1, wall);
    const CollisionTraceResult hit = traceCollisionHull(world, makeRay(-4, 0, 0, 20, 0, 0));
    CHECK_TRUE(hit.startSolid && !hit.allSolid);
    CHECK_NEAR(hit.fraction, 0.58203125, 1e-6);
    CHECK_NEAR(hit.plane.normal[0], -1.0, 1e-6);
  }

  // T6: 45-degree slope.
  {
    CollisionWorld world;
    makeFlatWorld(world);
    const float normal[3] = {0.70710678f, 0.0f, 0.70710678f};
    addGeneralPlaneBrush(world, normal, 0.0f, 0, kContentsSolid);
    const CollisionTraceResult hit = traceCollisionHull(world, makeRay(10, 0, 10, -10, 0, -10));
    CHECK_NEAR(hit.fraction, 0.498899, 1e-5);
    CHECK_NEAR(hit.plane.normal[0], 0.70710678, 1e-6);
    CHECK_NEAR(hit.plane.normal[2], 0.70710678, 1e-6);
  }

  // T7 + R-3 bevel mutation check: point trace skips bevel; box trace honours
  // bevel ([S] cmodel.cpp:1247-1262); mutating ignoreBevelPlanes=true breaks box trace.
  {
    CollisionWorld world;
    makeFlatWorld(world);
    const float bevelNormal[3] = {0.0f, 0.0f, 1.0f};
    addGeneralPlaneBrush(world, bevelNormal, 5.0f, 1, kContentsSolid);
    const CollisionTraceResult pointHit = traceCollisionHull(world, makeRay(0, 0, 10, 0, 0, -10));
    CHECK_NEAR(pointHit.fraction, 0.0, 1e-6);
    CHECK_TRUE(pointHit.allSolid);

    const CollisionRay boxRay = makeRay(0, 0, 10, 0, 0, -10, 1.0f);
    const CollisionTraceResult boxHit = traceCollisionHull(world, boxRay);
    CHECK_NEAR(boxHit.fraction, 0.1984375, 1e-5);
    CHECK_TRUE(!boxHit.startSolid);
    CHECK_NEAR(boxHit.plane.dist, 5.0, 1e-6);

    // Bevel mutation must go red (changes box hit into allSolid=1, fraction=0).
    CollisionRay mutatedRay = boxRay;
    mutatedRay.ignoreBevelPlanes = true;
    const CollisionTraceResult mutatedHit = traceCollisionHull(world, mutatedRay);
    CHECK_TRUE(mutatedHit.allSolid && mutatedHit.fraction == 0.0f);
    CHECK_TRUE(std::fabs(mutatedHit.fraction - boxHit.fraction) > 0.1f);
  }

  // T8b: two-leaf brush deduplication.
  {
    CollisionWorld world;
    CollisionPlane split;
    split.normal[2] = 1.0f;
    split.dist = 0.0f;
    world.planes.push_back(split);
    CollisionNode root;
    root.planeIndex = 0;
    root.children[0] = -1;
    root.children[1] = -2;
    world.nodes.push_back(root);
    for (int i = 0; i < 2; ++i) {
      CollisionLeaf leaf;
      leaf.firstLeafBrush = static_cast<std::uint16_t>(i);
      leaf.numLeafBrushes = 1;
      world.leafs.push_back(leaf);
    }
    CollisionBoxBrush box;
    for (int i = 0; i < 3; ++i) {
      box.mins[i] = -16.0f;
      box.maxs[i] = 16.0f;
    }
    box.contents = kContentsSolid;
    world.boxes.push_back(box);
    CollisionBrush brush;
    brush.boxIndex = 0;
    brush.contents = kContentsSolid;
    world.brushes.push_back(brush);
    world.leafBrushes.push_back(0);
    world.leafBrushes.push_back(0);
    const CollisionTraceResult hit = traceCollisionHull(world, makeRay(0, 0, 100, 0, 0, -100));
    CHECK_NEAR(hit.fraction, 0.41984375, 1e-5);
    CHECK_TRUE(hit.brushTests == 1);
    CHECK_TRUE(hit.clipCalls == 1);
    CHECK_NEAR(hit.plane.dist, 16.0, 1e-6);
  }

  // T10: box fast path matches general 6-side brush + unswept test + camera helper.
  {
    const float mins[3] = {-16.0f, -16.0f, -16.0f};
    const float maxs[3] = {16.0f, 16.0f, 16.0f};
    CollisionWorld boxWorld;
    makeFlatWorld(boxWorld);
    addBoxBrush(boxWorld, mins, maxs, kContentsSolid);
    CollisionWorld genWorld;
    makeFlatWorld(genWorld);
    addGeneralBoxBrush(genWorld, mins, maxs, kContentsSolid);

    const CollisionTraceResult boxSwept = traceCollisionHull(boxWorld, makeRay(0, 0, 100, 0, 0, 0, 6.0f));
    const CollisionTraceResult genSwept = traceCollisionHull(genWorld, makeRay(0, 0, 100, 0, 0, 0, 6.0f));
    CHECK_NEAR(boxSwept.fraction, genSwept.fraction, 1e-4);
    CHECK_NEAR(genSwept.fraction, 0.7796875, 1e-4);

    // Unswept inside vs outside.
    const CollisionTraceResult unsweptIn = traceCollisionHull(boxWorld, makeRay(0, 0, 0, 0, 0, 0, 6.0f));
    CHECK_TRUE(unsweptIn.startSolid && unsweptIn.allSolid && unsweptIn.fraction == 0.0f);
    const CollisionTraceResult unsweptOut = traceCollisionHull(boxWorld, makeRay(0, 0, 100, 0, 0, 100, 6.0f));
    CHECK_TRUE(!unsweptOut.startSolid && unsweptOut.fraction == 1.0f);

    // Camera wrapper & direct single-brush clip test.
    const float origin[3] = {0.0f, 0.0f, 100.0f};
    const float end[3] = {0.0f, 0.0f, 0.0f};
    CollisionTraceResult camHit;
    CHECK_TRUE(traceCollisionWorldHull(boxWorld, origin, end, 6.0f, kMaskSolidCamera, camHit));
    CHECK_NEAR(camHit.fraction, 0.7796875, 1e-5);

    CollisionTraceResult directHit;
    clipCollisionBrushForTest(boxWorld, makeRay(0, 0, 100, 0, 0, 0, 6.0f),
        boxWorld.brushes[0], false, directHit);
    CHECK_NEAR(directHit.fraction, 0.7796875, 1e-5);
    CHECK_NEAR(directHit.endPosition.z, 22.03125, 1e-4);
  }
}

void testBspBytesAndLzmaDecode() {
  const std::vector<std::uint8_t> planes = makePlanesLump(cubePlanes(16.0f));
  const std::vector<std::uint8_t> nodes = makeNodesLump({{0, {-1, -1}}});
  const std::vector<std::uint8_t> leafs = makeLeafsLump({{0, 0, 1}});
  const std::vector<std::uint8_t> leafBrushes = makeLeafBrushesLump({0});
  const std::vector<std::uint8_t> brushes = makeBrushesLump({{0, 6, kContentsSolid}});
  const std::vector<std::uint8_t> sides = makeSidesLump(cubeSides());

  // 1. Uncompressed synthetic VBSP v20.
  {
    const std::vector<std::uint8_t> bsp = buildSyntheticVbsp(20, {
        {kCollisionLumpPlanes, planes},
        {kCollisionLumpNodes, nodes},
        {kCollisionLumpLeafs, leafs},
        {kCollisionLumpLeafBrushes, leafBrushes},
        {kCollisionLumpBrushes, brushes},
        {kCollisionLumpBrushSides, sides},
    });
    CollisionWorld world;
    std::string reason;
    CHECK_TRUE(loadCollisionWorldFromBspBytes(bsp, world, reason));
    CHECK_TRUE(reason.empty());
    const CollisionTraceResult hit = traceCollisionHull(world, makeRay(0, 0, 100, 0, 0, 0, 6.0f));
    CHECK_NEAR(hit.fraction, 0.7796875, 1e-5);
  }

  // 2. LZMA-compressed LUMP_BRUSHES (dbrush_t {firstSide=0, numSides=6, contents=1}):
  // exercises BspParser::decodeLumpBytes -> LzmaDecode end-to-end.
  {
    const std::vector<std::uint8_t> lzmaBrushLump = {
        0x4C, 0x5A, 0x4D, 0x41, 0x0C, 0x00, 0x00, 0x00, 0x11, 0x00, 0x00, 0x00,
        0x5D, 0x00, 0x00, 0x80, 0x00, 0x00, 0x00, 0x68, 0x7F, 0xFF, 0x05, 0x80,
        0x33, 0x7E, 0xEC, 0xCF, 0xFF, 0xFF, 0x57, 0x80, 0x00, 0x00
    };
    const std::vector<std::uint8_t> bsp = buildSyntheticVbsp(20, {
        {kCollisionLumpPlanes, planes},
        {kCollisionLumpNodes, nodes},
        {kCollisionLumpLeafs, leafs},
        {kCollisionLumpLeafBrushes, leafBrushes},
        {kCollisionLumpBrushes, lzmaBrushLump},
        {kCollisionLumpBrushSides, sides},
    });
    CollisionWorld world;
    std::string reason;
    CHECK_TRUE(loadCollisionWorldFromBspBytes(bsp, world, reason));
    CHECK_TRUE(reason.empty());
    const CollisionTraceResult hit = traceCollisionHull(world, makeRay(0, 0, 100, 0, 0, 0, 6.0f));
    CHECK_NEAR(hit.fraction, 0.7796875, 1e-5);
  }

  // 3. Fail-closed errors on malformed VBSP inputs.
  {
    CollisionWorld world;
    std::string reason;
    std::vector<std::uint8_t> badHeader(1036, 0);
    CHECK_TRUE(!loadCollisionWorldFromBspBytes(badHeader, world, reason));
    CHECK_TRUE(reason.rfind("BSP_HEADER: ", 0) == 0);

    const std::vector<std::uint8_t> badVer = buildSyntheticVbsp(18, {
        {kCollisionLumpPlanes, planes},
        {kCollisionLumpNodes, nodes},
        {kCollisionLumpLeafs, leafs},
    });
    CHECK_TRUE(!loadCollisionWorldFromBspBytes(badVer, world, reason));
    CHECK_TRUE(reason.rfind("BSP_VERSION: ", 0) == 0);

    const std::vector<std::uint8_t> badLzma = buildSyntheticVbsp(20, {
        {kCollisionLumpPlanes, planes},
        {kCollisionLumpNodes, nodes},
        {kCollisionLumpLeafs, leafs},
        {kCollisionLumpBrushes, {'L', 'Z', 'M', 'A', 1, 0, 0, 0, 0, 0, 0, 0}},
    });
    CHECK_TRUE(!loadCollisionWorldFromBspBytes(badLzma, world, reason));
    CHECK_TRUE(reason.rfind("LZMA: ", 0) == 0);

    const std::vector<std::uint8_t> emptyBsp = buildSyntheticVbsp(20, {});
    CHECK_TRUE(!loadCollisionWorldFromBspBytes(emptyBsp, world, reason));
    CHECK_TRUE(reason.rfind("EMPTY_BSP: ", 0) == 0);
  }
}

bool readFileBytes(const std::string& path, std::vector<std::uint8_t>& bytes) {
  std::ifstream file(path, std::ios::binary);
  if (!file) return false;
  file.seekg(0, std::ios::end);
  const std::streamoff size = file.tellg();
  if (size < 0) return false;
  file.seekg(0, std::ios::beg);
  bytes.resize(static_cast<std::size_t>(size));
  if (size > 0) file.read(reinterpret_cast<char*>(bytes.data()), size);
  return static_cast<bool>(file) || size == 0;
}

bool readRays(const std::string& path, std::vector<std::array<float, 6>>& rays) {
  std::ifstream file(path);
  if (!file) return false;
  std::string line;
  while (std::getline(file, line)) {
    const std::size_t hash = line.find('#');
    if (hash != std::string::npos) line.resize(hash);
    float v[6];
    const int n = std::sscanf(line.c_str(), "%f %f %f %f %f %f",
        &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]);
    if (n == 6) rays.push_back({v[0], v[1], v[2], v[3], v[4], v[5]});
  }
  return true;
}

int runSelfTest() {
  testLumpParsingAndValidation();
  testHullTraceCore();
  testBspBytesAndLzmaDecode();
  if (g_failures == 0) {
    std::printf("SELFTEST=PASS %d/%d passed\n", g_checks, g_checks);
    return 0;
  }
  std::printf("SELFTEST=FAIL %d failures of %d checks\n", g_failures, g_checks);
  return 1;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc <= 1 || (argc == 2 && std::strcmp(argv[1], "--self-test") == 0)) {
    return runSelfTest();
  }
  const std::string mapPath = argv[1];
  std::string raysPath;
  float halfExtent = 6.0f;
  std::int32_t mask = kMaskSolidCamera;
  std::size_t limit = 0;
  bool ignoreBevels = false;
  for (int i = 2; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--rays" && i + 1 < argc) raysPath = argv[++i];
    else if (arg == "--half-extent" && i + 1 < argc) halfExtent = static_cast<float>(std::atof(argv[++i]));
    else if (arg == "--mask" && i + 1 < argc) mask = static_cast<std::int32_t>(std::strtoul(argv[++i], nullptr, 0));
    else if (arg == "--limit" && i + 1 < argc) limit = static_cast<std::size_t>(std::strtoul(argv[++i], nullptr, 10));
    else if (arg == "--ignore-bevels") ignoreBevels = true;
    else {
      std::printf("bad argument: %s\n", arg.c_str());
      return 5;
    }
  }
  if (raysPath.empty()) {
    std::printf("usage: collision_world_probe [--self-test] | <map.bsp> --rays <rays.txt>"
        " [--half-extent 6] [--mask 0x0200400B] [--limit N] [--ignore-bevels]\n");
    return 5;
  }

  std::vector<std::uint8_t> bspBytes;
  if (!readFileBytes(mapPath, bspBytes)) {
    std::printf("hull: map=%s reason=cannot read file\n", mapPath.c_str());
    return 4;
  }
  CollisionWorld world;
  std::string reason;
  if (!loadCollisionWorldFromBspBytes(bspBytes, world, reason)) {
    std::printf("hull: map=%s reason=%s\n", mapPath.c_str(), reason.c_str());
    return 2;
  }
  std::vector<std::array<float, 6>> rays;
  if (!readRays(raysPath, rays)) {
    std::printf("cannot read rays: %s\n", raysPath.c_str());
    return 4;
  }
  if (limit > 0 && rays.size() > limit) rays.resize(limit);

  const std::size_t total = rays.size();
  std::size_t hits = 0;
  std::size_t startSolid = 0;
  for (std::size_t i = 0; i < total; ++i) {
    CollisionRay ray;
    ray.start = CollisionVec3{rays[i][0], rays[i][1], rays[i][2]};
    ray.end = CollisionVec3{rays[i][3], rays[i][4], rays[i][5]};
    ray.mins = CollisionVec3{-halfExtent, -halfExtent, -halfExtent};
    ray.maxs = CollisionVec3{halfExtent, halfExtent, halfExtent};
    ray.mask = mask;
    ray.ignoreBevelPlanes = ignoreBevels;
    const CollisionTraceResult hit = traceCollisionHull(world, ray);
    if (hit.fraction < 1.0f) ++hits;
    if (hit.startSolid) ++startSolid;
    std::printf("ray=%zu fraction=%.9f normal=%.9f,%.9f,%.9f startsolid=%d allsolid=%d\n",
        i, static_cast<double>(hit.fraction),
        static_cast<double>(hit.plane.normal[0]),
        static_cast<double>(hit.plane.normal[1]),
        static_cast<double>(hit.plane.normal[2]),
        hit.startSolid ? 1 : 0, hit.allSolid ? 1 : 0);
  }
  std::printf("hull: map=%s rays=%zu hits=%zu misses=%zu startsolid=%zu"
      " halfextent=%.3f mask=0x%08X bevels=%s reason=none"
      " brushes=%zu boxes=%zu blockingBrushes=%u bevelSides=%u dispinfoSides=%u\n",
      mapPath.c_str(), total, hits, total - hits, startSolid,
      static_cast<double>(halfExtent), static_cast<unsigned>(mask),
      ignoreBevels ? "ignored" : "included",
      world.brushes.size(), world.boxes.size(), world.blockingBrushes,
      world.bevelSides, world.dispinfoSides);
  return 0;
}
