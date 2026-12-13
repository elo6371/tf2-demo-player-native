#include "entity_interp_view.h"

#include "entity_interp_quat.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <utility>

namespace tf2::native {

namespace {

// A hold is a copy of the earlier row, floats included, so a hold at an exact
// tick is byte-identical to the retained data.
//
// tickA/tickB record the bracket the caller resolved, not the row that was
// copied: a hold rule that fires inside an existing bracket must leave that
// bracket alone (the reason field names the rule, the bracket names the pair).
// Only the paths that hold without ever resolving a pair -- an exact tick hit or
// an edge -- arrive here with the bracket unset, and those fill it from the row.
void fillHold(EntityInterpolatedTransform& out, const EntityTransformSample& row) {
  out.valid = true;
  out.source = "hold";
  if (out.tickA < 0) out.tickA = row.tick;
  if (out.tickB < 0) out.tickB = row.tick;
  out.frac = 0.0;
  out.hasOrigin = (row.flags & kEntityTransformHasOrigin) != 0;
  out.hasAngles = (row.flags & kEntityTransformHasAngles) != 0;
  if (out.hasOrigin) std::memcpy(out.origin, row.origin, sizeof(out.origin));
  if (out.hasAngles) std::memcpy(out.angles, row.angles, sizeof(out.angles));
}

// Global position (into index.order) of the newest row at or before sceneTick.
// The caller guarantees sceneTick >= firstTick, so a series in tick order always
// answers with at least its first row.
std::size_t lastPositionAtOrBefore(const std::vector<EntityTransformSample>& rows,
                                   const EntityInterpIndex& index,
                                   const EntityInterpSeries& series,
                                   double sceneTick) {
  const std::size_t first = series.firstRow;
  const std::size_t count = series.rowCount;
  if (series.timeOrderBroken) {
    std::size_t best = first;
    for (std::size_t offset = 0; offset < count; ++offset) {
      const std::size_t position = first + offset;
      if (static_cast<double>(rows[index.order[position]].tick) <= sceneTick) best = position;
    }
    return best;
  }
  std::size_t low = 0u;
  std::size_t high = count;
  while (low < high) {
    const std::size_t middle = low + (high - low) / 2u;
    if (static_cast<double>(rows[index.order[first + middle]].tick) <= sceneTick) {
      low = middle + 1u;
    } else {
      high = middle;
    }
  }
  if (low == 0u) return first;
  return first + (low - 1u);
}

// S18.1: the slot question has no generation, but it does have a clock.
//
// A lifetime is the span from its first to its last RETAINED row, and two
// lifetimes of one slot cannot be alive at the same tick -- Source only hands a
// slot to a new entity after the old one is gone. So a scene tick inside exactly
// one span names that lifetime with no guessing, which is what makes the
// product's slot-indexed question answerable at all: the caller
// (main_entity_snapshot.cpp) has a slot and a fractional scene tick and no
// generation.
//
// Inclusive at both ends on purpose: a hold AT lastTick is a legal answer, and
// excluding it would turn the last frame of every lifetime into a refusal.
//
// Zero spans: the tick predates every retained row of every lifetime (the first
// packet entity update starts the track), so there is nothing to hold and the
// caller must keep its integer snapshot. Two or more: the spans genuinely
// overlap, no tick can separate them, and a guess is still a guess -- that case
// keeps refusing.
const EntityInterpSeries* lifetimeAtTick(const EntityInterpIndex& index,
                                         const std::vector<std::uint32_t>& seriesIds,
                                         double sceneTick,
                                         std::size_t* candidateCount) {
  const EntityInterpSeries* chosen = nullptr;
  std::size_t candidates = 0u;
  for (const std::uint32_t seriesId : seriesIds) {
    if (seriesId >= index.series.size()) continue;
    const EntityInterpSeries& series = index.series[seriesId];
    if (series.rowCount == 0u) continue;
    if (sceneTick < static_cast<double>(series.firstTick)) continue;
    if (sceneTick > static_cast<double>(series.lastTick)) continue;
    ++candidates;
    if (chosen == nullptr) chosen = &series;
  }
  if (candidateCount != nullptr) *candidateCount = candidates;
  if (candidates != 1u) return nullptr;
  return chosen;
}

// CA-02c plan section 3: the bracket decision itself, shared by
// interpolatedTransform (which then blends) and entityInterpBracketAt (which
// hands the pair to a consumer). Every branch below is the pre-CA-02c body of
// interpolatedTransform moved verbatim, so the view's answer cannot change; the
// only new thing is that the decision is now returned instead of blended.
//
// `blend` is true only for a pair that passed every hold rule. For a hold,
// `earlier` is the row to hold and `later` is the resolved pair's second row
// when one exists (tickB names it), which is what the trace has always reported
// for a dormancy/gap hold.
struct BracketResolution {
  bool valid = false;
  const char* source = "hold";
  const char* reason = "no-series";
  const EntityTransformSample* earlier = nullptr;
  const EntityTransformSample* later = nullptr;
  std::int32_t tickA = -1;
  std::int32_t tickB = -1;
  double frac = 0.0;
  bool blend = false;
};

BracketResolution resolveBracket(const std::vector<EntityTransformSample>& rows,
                                 const EntityInterpIndex& index,
                                 const EntityInterpSeries& series,
                                 double sceneTick,
                                 const EntityInterpLimits& limits,
                                 const EntityInterpDeathQuery* death) {
  BracketResolution out;
  if (sceneTick < static_cast<double>(series.firstTick)) {
    out.reason = "before-first";
    return out;
  }
  if (sceneTick >= static_cast<double>(series.lastTick)) {
    const std::size_t lastPosition = series.firstRow + series.rowCount - 1u;
    const EntityTransformSample& last = rows[index.order[lastPosition]];
    out.valid = true;
    out.source = "hold";
    out.reason = "edge";
    out.earlier = &last;
    out.later = &last;
    out.tickA = last.tick;
    out.tickB = last.tick;
    return out;
  }
  const std::size_t position = lastPositionAtOrBefore(rows, index, series, sceneTick);
  const EntityTransformSample& earlier = rows[index.order[position]];
  if (static_cast<double>(earlier.tick) == sceneTick) {
    out.valid = true;
    out.source = "hold";
    out.reason = "ok";
    out.earlier = &earlier;
    out.later = &earlier;
    out.tickA = earlier.tick;
    out.tickB = earlier.tick;
    return out;
  }
  const std::size_t nextPosition = position + 1u;
  const std::size_t seriesEnd = static_cast<std::size_t>(series.firstRow) + series.rowCount;
  if (nextPosition >= seriesEnd) {
    out.valid = true;
    out.source = "hold";
    out.reason = "edge";
    out.earlier = &earlier;
    out.later = &earlier;
    out.tickA = earlier.tick;
    out.tickB = earlier.tick;
    return out;
  }
  const EntityTransformSample& later = rows[index.order[nextPosition]];
  const std::int32_t span = later.tick - earlier.tick;
  if (span <= 0) {
    out.valid = true;
    out.source = "hold";
    out.reason = "span";
    out.earlier = &earlier;
    out.later = &earlier;
    out.tickA = earlier.tick;
    out.tickB = earlier.tick;
    return out;
  }
  out.valid = true;
  out.tickA = earlier.tick;
  out.tickB = later.tick;
  out.frac = (sceneTick - static_cast<double>(earlier.tick)) / static_cast<double>(span);
  if (out.frac < 0.0) out.frac = 0.0;
  if (out.frac > 1.0) out.frac = 1.0;
  out.earlier = &earlier;
  out.later = &later;

  // Hold rules, in the order CA-02-INTERP-PLAN section 2.3 lists them. A hold
  // copies the earlier row; the reason names the first rule that fired. There is
  // no generation rule here: both ends come from one series, and a series is
  // keyed by (generation, entity), so the pair can never straddle a lifetime.
  if ((earlier.flags & kEntityTransformDormant) != 0
      || (later.flags & kEntityTransformDormant) != 0) {
    out.reason = "dormant";
    return out;
  }
  const bool earlierHasValidParent =
      (earlier.flags & kEntityTransformHasMoveParent) != 0 || earlier.moveParent >= 0;
  const bool laterHasValidParent =
      (later.flags & kEntityTransformHasMoveParent) != 0 || later.moveParent >= 0;
  if (earlierHasValidParent || laterHasValidParent
      || earlier.moveParent != later.moveParent
      || earlier.parentAttachment != later.parentAttachment) {
    out.reason = "parent";
    return out;
  }
  const bool earlierHasOrigin = (earlier.flags & kEntityTransformHasOrigin) != 0;
  const bool laterHasOrigin = (later.flags & kEntityTransformHasOrigin) != 0;
  if (earlierHasOrigin && laterHasOrigin && limits.tickIntervalSeconds > 0.0) {
    const double dx = static_cast<double>(later.origin[0]) - earlier.origin[0];
    const double dy = static_cast<double>(later.origin[1]) - earlier.origin[1];
    const double dz = static_cast<double>(later.origin[2]) - earlier.origin[2];
    const double distance = std::sqrt(dx * dx + dy * dy + dz * dz);
    const double seconds = static_cast<double>(span) * limits.tickIntervalSeconds;
    if (seconds > 0.0) {
      const double speed = distance / seconds;
      const double limit = series.playerClass ? limits.playerSpeedLimit : limits.otherSpeedLimit;
      if (speed > limit) {
        out.reason = "speed";
        return out;
      }
    }
  }
  if (static_cast<std::uint32_t>(span) > limits.maxGapTicks) {
    out.reason = "gap";
    return out;
  }
  if (death != nullptr
      && (!death->alive(series.entityIndex, series.generation, earlier.tick)
          || !death->alive(series.entityIndex, series.generation, later.tick))) {
    out.reason = "dead";
    return out;
  }
  out.blend = true;
  out.source = "lerp";
  out.reason = "ok";
  return out;
}

}  // namespace

EntityInterpIndex buildEntityInterpIndex(const std::vector<EntityTransformSample>& rows) {
  EntityInterpIndex index;
  if (rows.empty()) return index;

  // Pass 1: assign every lifetime a series id and count its rows.
  std::unordered_map<std::uint64_t, std::uint32_t> ids;
  ids.reserve(rows.size() < 4096u ? rows.size() : 4096u);
  std::vector<std::uint32_t> counts;
  for (std::size_t rowIndex = 0; rowIndex < rows.size(); ++rowIndex) {
    const EntityTransformSample& row = rows[rowIndex];
    const std::uint64_t key = (static_cast<std::uint64_t>(row.generation) << 16)
                            | static_cast<std::uint64_t>(row.entityIndex);
    const auto inserted = ids.try_emplace(key, static_cast<std::uint32_t>(index.series.size()));
    if (inserted.second) {
      EntityInterpSeries series;
      series.entityIndex = row.entityIndex;
      series.generation = row.generation;
      index.series.push_back(series);
      counts.push_back(0u);
      // CA-02c bracket API: entity -> every lifetime that ever owned the slot.
      index.byEntity[row.entityIndex].push_back(inserted.first->second);
    }
    ++counts[inserted.first->second];
  }

  std::uint64_t total = 0u;
  for (std::size_t seriesIndex = 0; seriesIndex < index.series.size(); ++seriesIndex) {
    index.series[seriesIndex].firstRow = static_cast<std::uint32_t>(total);
    index.series[seriesIndex].rowCount = counts[seriesIndex];
    total += counts[seriesIndex];
  }
  index.order.assign(static_cast<std::size_t>(total), 0u);

  // Pass 2: fill each series' contiguous slice of the grouped order.
  std::vector<std::uint32_t> cursor(index.series.size());
  for (std::size_t seriesIndex = 0; seriesIndex < index.series.size(); ++seriesIndex) {
    cursor[seriesIndex] = index.series[seriesIndex].firstRow;
  }
  for (std::size_t rowIndex = 0; rowIndex < rows.size(); ++rowIndex) {
    const EntityTransformSample& row = rows[rowIndex];
    const std::uint64_t key = (static_cast<std::uint64_t>(row.generation) << 16)
                            | static_cast<std::uint64_t>(row.entityIndex);
    const std::uint32_t seriesId = ids.find(key)->second;
    index.order[cursor[seriesId]] = static_cast<std::uint32_t>(rowIndex);
    ++cursor[seriesId];
  }

  // Per-series facts: tick bounds, player flag, and the defensive ordering check.
  for (EntityInterpSeries& series : index.series) {
    const std::uint32_t first = series.firstRow;
    const std::uint32_t count = series.rowCount;
    std::int32_t previousTick = rows[index.order[first]].tick;
    series.firstTick = previousTick;
    series.lastTick = rows[index.order[first + count - 1u]].tick;
    if ((rows[index.order[first]].flags & kEntityTransformPlayerClass) != 0) {
      series.playerClass = true;
    }
    for (std::uint32_t offset = 1u; offset < count; ++offset) {
      const EntityTransformSample& row = rows[index.order[first + offset]];
      if (row.tick < previousTick) series.timeOrderBroken = true;
      previousTick = row.tick;
      if ((row.flags & kEntityTransformPlayerClass) != 0) series.playerClass = true;
    }
  }

  // A16: dense copy of byEntity for the per-tick walk. Source's entity index is
  // 11 bits (basehandle.h NUM_ENT_ENTRY_BITS), so a 2048-entry table covers
  // every slot the wire can name; entries the recording never carried stay
  // empty. The lists are copied, not aliased, because `ids` is moved below and
  // the unordered_map nodes are not a stable address to hold.
  constexpr std::size_t kEntitySlots = 1u << 11;
  index.slotSeries.resize(kEntitySlots);
  for (const auto& entry : index.byEntity) {
    if (entry.first < index.slotSeries.size()) {
      index.slotSeries[entry.first] = entry.second;
    }
  }
  index.lookup = std::move(ids);
  return index;
}

const EntityInterpSeries* findEntityInterpSeries(const EntityInterpIndex& index,
                                                 std::uint16_t entityIndex,
                                                 std::uint32_t generation) {
  const std::uint64_t key = (static_cast<std::uint64_t>(generation) << 16)
                          | static_cast<std::uint64_t>(entityIndex);
  const auto found = index.lookup.find(key);
  if (found == index.lookup.end()) return nullptr;
  return &index.series[found->second];
}

EntityInterpolatedTransform interpolatedTransform(
    const std::vector<EntityTransformSample>& rows,
    const EntityInterpIndex& index,
    std::uint16_t entityIndex,
    std::uint32_t generation,
    double sceneTick,
    const EntityInterpLimits& limits,
    const EntityInterpDeathQuery* death) {
  EntityInterpolatedTransform out;
  out.entityIndex = entityIndex;
  out.generation = generation;
  if (!limits.enabled) {
    out.reason = "disabled";
    return out;
  }
  const EntityInterpSeries* series = findEntityInterpSeries(index, entityIndex, generation);
  if (series == nullptr || series->rowCount == 0u) {
    out.reason = "no-series";
    return out;
  }
  // CA-02c: the decision is resolveBracket's, shared with entityInterpBracketAt.
  // Everything below it is the CA-02b blend, unchanged.
  const BracketResolution resolved =
      resolveBracket(rows, index, *series, sceneTick, limits, death);
  if (!resolved.valid) {
    out.reason = resolved.reason;
    return out;
  }
  out.valid = true;
  out.source = resolved.source;
  out.reason = resolved.reason;
  out.tickA = resolved.tickA;
  out.tickB = resolved.tickB;
  out.frac = resolved.frac;
  if (!resolved.blend) {
    fillHold(out, *resolved.earlier);
    return out;
  }
  const EntityTransformSample& earlier = *resolved.earlier;
  const EntityTransformSample& later = *resolved.later;
  const bool earlierHasOrigin = (earlier.flags & kEntityTransformHasOrigin) != 0;
  const bool laterHasOrigin = (later.flags & kEntityTransformHasOrigin) != 0;

  // The blend itself: linear position, quaternion angles, channels independent.
  if (earlierHasOrigin && laterHasOrigin) {
    out.hasOrigin = true;
    const float t = static_cast<float>(out.frac);
    for (std::size_t channel = 0; channel < 3u; ++channel) {
      out.origin[channel] = earlier.origin[channel]
                          + (later.origin[channel] - earlier.origin[channel]) * t;
    }
  }
  const bool earlierHasAngles = (earlier.flags & kEntityTransformHasAngles) != 0;
  const bool laterHasAngles = (later.flags & kEntityTransformHasAngles) != 0;
  if (earlierHasAngles && laterHasAngles) {
    out.hasAngles = true;
    // One shared arithmetic (native/include/entity_interp_quat.h): the bit-equal
    // shortcut and the quaternion slerp live there, so entity_interp.h's
    // single-point core and this view cannot round the same pair differently.
    interp_quat::slerpAnglesDeg(earlier.angles, later.angles, out.frac, out.angles);
  }
  if (!out.hasOrigin && !out.hasAngles) {
    out.source = "hold";
    out.reason = "no-channels";
  }
  return out;
}

EntityInterpBracket entityInterpBracketAt(
    const std::vector<EntityTransformSample>& rows,
    const EntityInterpIndex& index,
    std::uint16_t entityIndex,
    double sceneTick,
    const EntityInterpLimits& limits,
    const EntityInterpDeathQuery* death) {
  EntityInterpBracket bracket;
  bracket.entityIndex = entityIndex;
  if (!limits.enabled) {
    bracket.reason = "disabled";
    return bracket;
  }
  const auto found = index.byEntity.find(entityIndex);
  if (found == index.byEntity.end() || found->second.empty()) {
    bracket.reason = "no-series";
    return bracket;
  }
  return entityInterpBracketAtSeries(rows, index, entityIndex, found->second,
                                     sceneTick, limits, death);
}

EntityInterpBracket entityInterpBracketAtSeries(
    const std::vector<EntityTransformSample>& rows,
    const EntityInterpIndex& index,
    std::uint16_t entityIndex,
    const std::vector<std::uint32_t>& seriesIds,
    double sceneTick,
    const EntityInterpLimits& limits,
    const EntityInterpDeathQuery* death) {
  EntityInterpBracket bracket;
  bracket.entityIndex = entityIndex;
  if (!limits.enabled) {
    bracket.reason = "disabled";
    return bracket;
  }
  if (seriesIds.empty()) {
    bracket.reason = "no-series";
    return bracket;
  }
  // A recycled slot carries more than one lifetime, so the list alone cannot
  // name one -- but the list is not all the caller brings. It brings a scene
  // tick, and lifetimes are disjoint in tick (lifetimeAtTick). Resolve by that
  // clock: exactly one span containing sceneTick wins, zero spans means the tick
  // predates every retained row and nothing may move, and only a genuine overlap
  // between two spans stays a refusal. Picking the newest would still be a guess
  // that a stale scene tick can expose; picking by the tick is not a guess.
  const EntityInterpSeries* selected = nullptr;
  if (seriesIds.front() < index.series.size()) {
    selected = &index.series[seriesIds.front()];
  }
  if (seriesIds.size() != 1u) {
    std::size_t candidates = 0u;
    selected = lifetimeAtTick(index, seriesIds, sceneTick, &candidates);
    if (selected == nullptr) {
      bracket.reason = candidates == 0u ? "no-lifetime" : "ambiguous";
      return bracket;
    }
  }
  if (selected == nullptr) {
    bracket.reason = "no-series";
    return bracket;
  }
  const EntityInterpSeries& series = *selected;
  if (series.rowCount == 0u) {
    bracket.reason = "no-series";
    return bracket;
  }
  const BracketResolution resolved =
      resolveBracket(rows, index, series, sceneTick, limits, death);
  if (!resolved.valid) {
    bracket.reason = resolved.reason;
    return bracket;
  }
  bracket.valid = true;
  bracket.reason = resolved.reason;
  bracket.source = resolved.source;
  bracket.tickA = resolved.tickA;
  bracket.tickB = resolved.tickB;
  const EntityTransformSample& earlier = *resolved.earlier;
  const EntityTransformSample& later = *resolved.later;
  // A hold's pose is the earlier row copied into BOTH endpoints (prev == curr),
  // even when a pair was resolved to explain the hold; tickA/tickB still carry
  // the resolved pair for the trace.
  const EntityTransformSample& currSample = resolved.blend ? later : earlier;
  if (resolved.blend) {
    bracket.frac = resolved.frac;
    bracket.hasOrigin = (earlier.flags & kEntityTransformHasOrigin) != 0
                     && (later.flags & kEntityTransformHasOrigin) != 0;
    bracket.hasAngles = (earlier.flags & kEntityTransformHasAngles) != 0
                     && (later.flags & kEntityTransformHasAngles) != 0;
  } else {
    bracket.frac = 0.0;
    bracket.hasOrigin = (earlier.flags & kEntityTransformHasOrigin) != 0;
    bracket.hasAngles = (earlier.flags & kEntityTransformHasAngles) != 0;
  }
  if (bracket.hasOrigin) {
    std::memcpy(bracket.prev.origin, earlier.origin, sizeof(bracket.prev.origin));
    std::memcpy(bracket.curr.origin, currSample.origin, sizeof(bracket.curr.origin));
  }
  if (bracket.hasAngles) {
    std::memcpy(bracket.prev.angles, earlier.angles, sizeof(bracket.prev.angles));
    std::memcpy(bracket.curr.angles, currSample.angles, sizeof(bracket.curr.angles));
  }
  return bracket;
}

std::string formatEntityInterpBracketTrace(const EntityInterpBracket& bracket) {
  char line[320];
  const int written = std::snprintf(
      line, sizeof(line),
      "interp-bracket: ent=%u src=%s reason=%s tickA=%d tickB=%d frac=%.3f "
      "origin=%d angles=%d prev=(%.2f,%.2f,%.2f) curr=(%.2f,%.2f,%.2f)",
      static_cast<unsigned>(bracket.entityIndex), bracket.source, bracket.reason,
      static_cast<int>(bracket.tickA), static_cast<int>(bracket.tickB), bracket.frac,
      bracket.hasOrigin ? 1 : 0, bracket.hasAngles ? 1 : 0,
      static_cast<double>(bracket.prev.origin[0]), static_cast<double>(bracket.prev.origin[1]),
      static_cast<double>(bracket.prev.origin[2]),
      static_cast<double>(bracket.curr.origin[0]), static_cast<double>(bracket.curr.origin[1]),
      static_cast<double>(bracket.curr.origin[2]));
  if (written < 0) return std::string();
  return std::string(line);
}

// formatEntityInterpTrace lives in src/anim_trace.cpp (G-8 trace destination).

}  // namespace tf2::native
