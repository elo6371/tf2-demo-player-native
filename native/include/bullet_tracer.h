#pragma once

// A15: hitscan bullet tracer builder from CTEFireBullets temp-effect events.
// Constants and fade/range semantics align with [DA] player/view.rs:80,82,
// 2488-2530 and [S] game/shared/tf/tf_fx_shared.cpp:129-214 /
// mathlib/mathlib_base.cpp:901-914.

#include "demo_header.h"
#include "effects_timeline.h"
#include "native_renderer.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace tf2::native {
struct BspMap;

struct BulletTracerBuildRequest {
  // -1 = all players; >= 0 keeps only events whose entityIndex matches.
  std::int32_t selectedPlayerEntity = -1;
};

struct BulletTracerBuildStats {
  std::size_t eventsInWindow = 0;
  std::size_t skippedFilter = 0;
  std::size_t skippedMissingFields = 0;
  std::size_t skippedExpired = 0;
  std::size_t segmentsEmitted = 0;
  std::int32_t windowTicks = 0;
};

struct TracerStaticPropObb {
  float origin[3] = {};
  // Column-major Source AngleMatrix (columns = local X, Y, Z axes in world space).
  float axes[9] = {1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f};
  float localMin[3] = {};
  float localMax[3] = {};
  float worldMin[3] = {};
  float worldMax[3] = {};
};

TracerStaticPropObb buildTracerStaticPropObb(
  const float origin[3],
  const float angles[3],
  const float localMin[3],
  const float localMax[3]);

float clipTracerRayToWorld(
  const BspMap* map,
  const std::vector<TracerStaticPropObb>* staticPropObbs,
  float ox, float oy, float oz,
  float dx, float dy, float dz,
  float maxRange);

std::vector<BulletTracerSegment> buildBulletTracerSegments(
  const TempEffectTimeline& effects,
  const std::vector<EntityState>& statesByIndex,
  std::int32_t sceneTick,
  double tickRate,
  const BulletTracerBuildRequest& request = {},
  BulletTracerBuildStats* stats = nullptr,
  const BspMap* bspMap = nullptr,
  const std::vector<TracerStaticPropObb>* staticPropObbs = nullptr);

} // namespace tf2::native
