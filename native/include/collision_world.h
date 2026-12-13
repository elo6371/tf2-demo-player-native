#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace tf2::native {

// Contents and surface masks for world-brush hull sweeps.
// [S] public/bspflags.h:26,27,28,29,53,58,71,106,108.
inline constexpr std::int32_t kContentsSolid = 0x1;
inline constexpr std::int32_t kContentsWindow = 0x2;
inline constexpr std::int32_t kContentsAux = 0x4;
inline constexpr std::int32_t kContentsGrate = 0x8;
inline constexpr std::int32_t kContentsMoveable = 0x4000;
inline constexpr std::int32_t kContentsPlayerClip = 0x10000;
inline constexpr std::int32_t kContentsMonster = 0x2000000;

// [S] public/bspflags.h:106 MASK_SOLID = SOLID|MOVEABLE|WINDOW|MONSTER|GRATE.
// PLAYERCLIP (0x10000) and AUX (0x4) are deliberately excluded.
inline constexpr std::int32_t kMaskSolidCamera =
    kContentsSolid | kContentsWindow | kContentsGrate | kContentsMoveable | kContentsMonster;

// [S] public/coordsize.h:35 (DIST_EPSILON = 0.03125 = 1/32 HU), used in
// [S] engine/cmodel.cpp:1293,1305; [DA] util/bsp/trace.rs:354.
inline constexpr float kCollisionDistEpsilon = 0.03125f;

// VBSP lump indices read by the collision world builder.
inline constexpr int kCollisionLumpPlanes = 1;
inline constexpr int kCollisionLumpNodes = 5;
inline constexpr int kCollisionLumpLeafs = 10;
inline constexpr int kCollisionLumpLeafBrushes = 17;
inline constexpr int kCollisionLumpBrushes = 18;
inline constexpr int kCollisionLumpBrushSides = 19;

struct CollisionVec3 {
  float x = 0.0f;
  float y = 0.0f;
  float z = 0.0f;
};

struct CollisionPlane {
  float normal[3] = {0.0f, 0.0f, 0.0f};
  float dist = 0.0f;
};

// On-disk dnode_t (32 bytes, [S] public/bspfile.h:486-497).
// Negative child indices encode -(leafIndex + 1).
struct CollisionNode {
  std::int32_t planeIndex = 0;
  std::int32_t children[2] = {0, 0};
};

// On-disk dleaf_t version 1 (32 bytes, [S] public/bspfile.h:825-850):
// contents @0, firstleafbrush @24 (u16), numleafbrushes @26 (u16).
struct CollisionLeaf {
  std::int32_t contents = 0;
  std::uint16_t firstLeafBrush = 0;
  std::uint16_t numLeafBrushes = 0;
};

// Extracted axial AABB brush ([S] engine/cmodel_bsp.cpp:678-723).
struct CollisionBoxBrush {
  float mins[3] = {0.0f, 0.0f, 0.0f};
  float maxs[3] = {0.0f, 0.0f, 0.0f};
  std::int32_t contents = 0;
};

// On-disk dbrush_t (12 bytes, [S] public/bspfile.h:886-892), plus boxIndex >= 0
// when all six sides are axial and extracted into CollisionWorld::boxes.
struct CollisionBrush {
  std::int32_t firstSide = 0;
  std::int32_t numSides = 0;
  std::int32_t contents = 0;
  std::int32_t boxIndex = -1;
};

// On-disk dbrushside_t (8 bytes, [S] public/bspfile.h:877-884):
// planenum u16 @0 (direct index into plane lump, [S] engine/cmodel_bsp.cpp:806),
// texinfo i16 @2, dispinfo i16 @4, bevel i16 @6.
struct CollisionBrushSide {
  std::uint16_t planeIndex = 0;
  std::int16_t texinfo = -1;
  std::int16_t dispinfo = -1;
  std::int16_t bevel = 0;
};

static_assert(sizeof(CollisionBrushSide) == 8, "dbrushside_t is 8 bytes on disk");

// World-brush-only BSP collision representation (D-50: entities, doors,
// displacements and static props are out of v0.1 hull scope).
struct CollisionWorld {
  std::vector<CollisionPlane> planes;
  std::vector<CollisionBrush> brushes;
  std::vector<CollisionBrushSide> sides;
  std::vector<std::uint16_t> leafBrushes;
  std::vector<CollisionBoxBrush> boxes;
  std::vector<CollisionNode> nodes;
  std::vector<CollisionLeaf> leafs;
  std::uint32_t blockingBrushes = 0;  // contents & kMaskSolidCamera
  std::uint32_t bevelSides = 0;       // bevel != 0
  std::uint32_t dispinfoSides = 0;    // dispinfo > 0
  std::uint32_t boxAnomalies = 0;     // 6 axial sides that did not form a valid box

  bool empty() const { return nodes.empty(); }
};

struct CollisionRay {
  CollisionVec3 start;
  CollisionVec3 end;
  CollisionVec3 mins;
  CollisionVec3 maxs;
  std::int32_t mask = kMaskSolidCamera;
  // Mutation-test control ONLY. Source skips bevel planes only for point traces
  // ([S] engine/cmodel.cpp:1247-1262); keeping this false matches Source.
  bool ignoreBevelPlanes = false;
};

struct CollisionTraceResult {
  float fraction = 1.0f;
  float fractionLeftSolid = 0.0f;
  CollisionVec3 endPosition;
  CollisionPlane plane;
  std::int32_t contents = 0;
  bool startSolid = false;
  bool allSolid = false;
  std::uint32_t brushTests = 0;
  std::uint32_t leafVisits = 0;
  std::uint32_t clipCalls = 0;
};

// Parses and validates raw decompressed collision lumps into |out|.
// On any inconsistency, clears |out|, writes a "CODE: detail" reason, and
// returns false (fail-closed; never exposes a half-parsed world).
bool buildCollisionWorldFromLumps(
    const std::uint8_t* planeLump, std::size_t planeBytes,
    const std::uint8_t* nodeLump, std::size_t nodeBytes,
    const std::uint8_t* leafLump, std::size_t leafBytes,
    const std::uint8_t* leafBrushLump, std::size_t leafBrushBytes,
    const std::uint8_t* brushLump, std::size_t brushBytes,
    const std::uint8_t* sideLump, std::size_t sideBytes,
    CollisionWorld& out, std::string& reason);

// Loads a CollisionWorld directly from VBSP file bytes, decoding any LZMA-packed
// collision lumps through BspParser::decodeLumpBytes.
bool loadCollisionWorldFromBspBytes(
    const std::vector<std::uint8_t>& bspBytes,
    CollisionWorld& out, std::string& reason);

// Sweeps |ray| through |world| ([S] engine/cmodel.cpp:2186-2243 CM_BoxTrace).
// Asymmetric mins/maxs fold to symmetric half-extents max(|mins|, |maxs|),
// matching Source's Ray_t initialization.
CollisionTraceResult traceCollisionHull(const CollisionWorld& world, const CollisionRay& ray);

// Convenience helper for symmetric +/-hullHalf camera sweeps against |world|.
// Returns false on invalid/non-finite inputs or an empty collision world.
bool traceCollisionWorldHull(const CollisionWorld& world,
    const float origin[3], const float end[3], float hullHalf,
    std::int32_t mask, CollisionTraceResult& out);

// Exposed for unit testing individual brush clip/unswept rules.
void clipCollisionBrushForTest(const CollisionWorld& world, const CollisionRay& ray,
    const CollisionBrush& brush, bool isPoint, CollisionTraceResult& hit);
bool testBoxInCollisionBrushForTest(const CollisionWorld& world, const CollisionRay& ray,
    const CollisionBrush& brush);

}  // namespace tf2::native
