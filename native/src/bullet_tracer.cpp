#include "bullet_tracer.h"
#include "bsp_map.h"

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
// TODO(§17.5-followup): re-measure against retail footage and refine.
constexpr float kTracerHalfWidth = 0.5f;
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

bool bspPointIsSolid(const BspMap& map, float x, float y, float z) {
  if (map.nodes.empty() || map.planes.empty() || map.leaves.empty()) return false;
  int nodeIdx = 0;
  for (int guard = 0; guard < 512 && nodeIdx >= 0; ++guard) {
    if (static_cast<std::size_t>(nodeIdx) >= map.nodes.size()) return false;
    const BspNode& node = map.nodes[static_cast<std::size_t>(nodeIdx)];
    if (node.plane < 0 || static_cast<std::size_t>(node.plane) >= map.planes.size()) return false;
    const BspPlane& pl = map.planes[static_cast<std::size_t>(node.plane)];
    const float d = x * pl.normal[0] + y * pl.normal[1] + z * pl.normal[2] - pl.dist;
    nodeIdx = node.child[d >= 0.0f ? 0 : 1];
  }
  if (nodeIdx >= 0) return false;
  const int leafIdx = -(nodeIdx + 1);
  if (leafIdx < 0 || static_cast<std::size_t>(leafIdx) >= map.leaves.size()) return false;
  return map.leaves[static_cast<std::size_t>(leafIdx)].solid;
}

float clipTracerRangeToBsp(const BspMap* map,
                           float ox, float oy, float oz,
                           float dx, float dy, float dz,
                           float maxRange) {
  if (!map || !map->valid || map->nodes.empty() || map->leaves.empty()) return maxRange;
  constexpr float kStep = 24.0f;
  float prevDist = 0.0f;
  for (float dist = 16.0f; dist <= maxRange; dist += kStep) {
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

} // namespace

std::vector<BulletTracerSegment> buildBulletTracerSegments(
    const TempEffectTimeline& effects,
    const std::vector<EntityState>& statesByIndex,
    std::int32_t sceneTick,
    double tickRate,
    const BulletTracerBuildRequest& request,
    BulletTracerBuildStats* stats,
    const BspMap* bspMap) {
  std::vector<BulletTracerSegment> segments;
  BulletTracerBuildStats localStats{};

  const double effectiveRate =
    (std::isfinite(tickRate) && tickRate > 0.0) ? tickRate : kDefaultTickRate;
  const std::int32_t windowTicks = std::max<std::int32_t>(
    1, static_cast<std::int32_t>(std::lround(kLingerSeconds * effectiveRate)));
  localStats.windowTicks = windowTicks;
  const float windowTicksF = static_cast<float>(windowTicks);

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
    const float fade = std::clamp(1.0f - elapsed / windowTicksF, 0.0f, 1.0f);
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

    // The event stores the one-based shooter entity index.
    const float* rgb = kColorFallback;
    std::int64_t team = 0;
    if (readShooterTeam(statesByIndex, event.entityIndex, team)) {
      if (team == kTeamRed) rgb = kColorRed;
      else if (team == kTeamBlue) rgb = kColorBlue;
    }
    const int critState = readShooterCritState(statesByIndex, event.entityIndex);
    float halfWidth = kTracerHalfWidth;
    if (critState == 1) {
      halfWidth = kTracerHalfWidth * 2.4f;
      if (team == kTeamRed) rgb = kColorCritRed;
      else if (team == kTeamBlue) rgb = kColorCritBlue;
    } else if (critState == 2) {
      halfWidth = kTracerHalfWidth * 1.6f;
      rgb = kColorMiniCritGold;
    }

    const float clippedRange = clipTracerRangeToBsp(
      bspMap, event.origin.x, event.origin.y, event.origin.z,
      forwardX, forwardY, forwardZ, kMaxRange);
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
