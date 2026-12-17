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

std::vector<BulletTracerSegment> buildBulletTracerSegments(
  const TempEffectTimeline& effects,
  const std::vector<EntityState>& statesByIndex,
  std::int32_t sceneTick,
  double tickRate,
  const BulletTracerBuildRequest& request = {},
  BulletTracerBuildStats* stats = nullptr,
  const BspMap* bspMap = nullptr);

} // namespace tf2::native
