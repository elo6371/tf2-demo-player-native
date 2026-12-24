#include "demo_header.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "animation_phase_for_tick.h"
#include "demo_header_internal.h"

namespace tf2::native {

namespace {

// One slot per entity index, the same 2048 the entity table and the two existing
// retention tracks use. A local constant rather than a shared one: entity_transform_track.cpp
// owns its own copy of the same number for the same reason -- a header-level constant
// would be one more thing three translation units could disagree about.
constexpr std::size_t kTravelledSlots = 2048u;

// The growth step of a series' row vector. maxSamples bounds the total rows and a
// geometric vector can hold up to twice the rows it reports, so growing in fixed steps
// keeps capacity within one step (65536 rows * 8 B = 512 KiB) of size.
constexpr std::size_t kTravelledReserveStep = 65536u;

// Dotted-suffix matcher, identical to transformSuffixMatch in entity_transform_track.cpp.
// A copy for the same reason that file gives: the helper is private to its translation unit.
// The two implement one written rule (Source property names are qualified), and a divergence
// is a defect in whichever one changed without the other.
bool travelledSuffixMatch(const std::string& name, const char* suffix) {
  const std::size_t length = std::strlen(suffix);
  if (name.size() < length) return false;
  if (name.compare(name.size() - length, length, suffix) != 0) return false;
  return name.size() == length || name[name.size() - length - 1] == '.';
}

// The origin reader: match names ending in m_vecOrigin, freshest lastWriteTick wins, and a
// VectorXY slot contributes z = 0. The same rule as readTransformOrigin in
// entity_transform_track.cpp and readTrackOrigin in demo_header_track.cpp.
bool readTravelledOrigin(const EntityState& state, float out[3]) {
  const EntityPropertyValue* best = nullptr;
  for (const auto& entry : state.properties) {
    if (!travelledSuffixMatch(entry.first, "m_vecOrigin")) continue;
    const EntityPropertyValue& value = entry.second;
    if (value.type != SendPropType::Vector && value.type != SendPropType::VectorXY) continue;
    if (best == nullptr || value.lastWriteTick > best->lastWriteTick) best = &value;
  }
  if (best == nullptr) return false;
  out[0] = best->x;
  out[1] = best->y;
  out[2] = best->type == SendPropType::Vector ? best->z : 0.0f;
  for (int axis = 0; axis < 3; ++axis) {
    if (!std::isfinite(out[axis])) return false;
  }
  return true;
}

// THE ALIVE RULE, copied from the product rule at main.cpp:15998-15999
// ("bool alive = true; if (signals.hasLifeState) alive = signals.lifeState == 0;") with the
// reading from main.cpp:15995-15997: absence of m_lifeState means this entity did not send it,
// not that this body is a corpse. A demo that never sends the property would otherwise retain
// nothing at all, which reads exactly like a sink that does not work.
struct TravelledTableBindings {
  const SendTableSchema* table = nullptr;
  const SendPropSchema* propsData = nullptr;
  std::size_t propsSize = 0;
  std::vector<std::uint16_t> originIndices;
  std::int16_t lifeStateIdx = -1;
  bool lifeStateSingle = false;
};

const TravelledTableBindings& getTravelledBindings(const SendTableSchema* table) {
  thread_local std::vector<TravelledTableBindings> cache;
  for (const auto& entry : cache) {
    if (entry.table == table && entry.propsData == table->flattenedProps.data()
        && entry.propsSize == table->flattenedProps.size()) {
      return entry;
    }
  }
  if (cache.size() >= 512u) cache.clear();
  TravelledTableBindings b{};
  b.table = table;
  b.propsData = table->flattenedProps.data();
  b.propsSize = table->flattenedProps.size();
  int lsCount = 0;
  for (std::size_t i = 0; i < table->flattenedProps.size(); ++i) {
    const auto& prop = table->flattenedProps[i];
    const std::string& key = prop.fullName.empty() ? prop.name : prop.fullName;
    if (travelledSuffixMatch(key, "m_vecOrigin")) {
      b.originIndices.push_back(static_cast<std::uint16_t>(i));
    } else if (travelledSuffixMatch(key, "m_lifeState")) {
      ++lsCount;
      if (b.lifeStateIdx < 0) b.lifeStateIdx = static_cast<std::int16_t>(i);
    }
  }
  b.lifeStateSingle = (lsCount <= 1);
  cache.push_back(std::move(b));
  return cache.back();
}

bool readTravelledAlive(const EntityState& state) {
  const EntityPropertyValue* life = findPropertySuffix(state.properties, "m_lifeState");
  if (life == nullptr) return true;
  if (life->type != SendPropType::Int) return true;
  return life->intValue == 0;
}

// The class mask: one byte per class id, built once from the recording's own server class
// table. THE TEST IS THE NAME, NEVER THE ID -- class ids belong to one recording (CTFViewModel
// measures 320 on one demo and 18 on another), so a pinned id is a rule that quietly stops
// matching.
//
// D-26 (2026-12-02 owner ruling: all skinned entities, not players only): the mask now
// covers every class the shared skinned-entity classifier names -- players, dynamic/physics
// props, vehicles, buildables and ragdolls. Retaining a class costs nothing until a body of
// that class MOVES: rows are change-only (see the step <= 0 rule below), so a static prop
// keeps its single baseline row. The classifier lives in animation_phase_for_tick.h and is
// also what the probe and the product wiring call, so retention cannot silently cover a
// different set than the phase consumer reads.
void ensureTravelledClassMask(DemoNetworkSummary& summary) {
  if (!summary.travelledClassMask.empty()) return;
  summary.travelledClassMask.assign(65536u, 0u);
  for (std::size_t classId = 0; classId < summary.serverClassSchemas.size(); ++classId) {
    const std::string& name = summary.serverClassSchemas[classId].name;
    if (isSkinnedEntityClass(name)) summary.travelledClassMask[classId] = 1u;
  }
}

void pushTravelledRow(TravelledSeries& series, std::int32_t tick, float travelled) {
  if (series.rows.capacity() < series.rows.size() + 1) {
    // Fixed step, not a doubling: maxSamples bounds the total rows and a geometric vector
    // can hold up to twice the rows it reports, so a fixed 65536-row step keeps capacity
    // within one step (512 KiB) of size -- which is what makes the byte budget a property
    // of the design rather than of an allocator.
    series.rows.reserve(series.rows.size() + kTravelledReserveStep);
  }
  TravelledSample sample{};
  sample.tick = tick;
  sample.travelled = travelled;
  series.rows.push_back(sample);
}

}  // namespace

void appendTravelledSamples(DemoNetworkSummary& summary, std::int32_t tick) {
  // OPT-IN, DEFAULT OFF: the product reads no row yet, so a product scan must not pay for
  // them. Same contract as the three retention tracks above (ProjectileTrackLimits,
  // CameraTrackLimits, EntityTransformLimits).
  if (!summary.travelledTrackLimits.enabled) return;
  const TravelledTrackLimits& limits = summary.travelledTrackLimits;
  if (summary.travelledSeries.size() < kTravelledSlots) summary.travelledSeries.resize(kTravelledSlots);
  ensureTravelledClassMask(summary);
  ++summary.travelledTrackPacketsScanned;
  if (summary.travelledTrackCaptureStopped) return;
  const float maxStride = limits.maxStrideUnits > 0.0f ? limits.maxStrideUnits : 300.0f;
  const std::size_t maxSamples = limits.maxSamples;
  const std::size_t walk = std::min(kTravelledSlots, summary.entityStates.size());
  std::size_t slotsWalked = 0;
  const bool useActive = !summary.activeSkinnedPresent.empty();
  const std::size_t count = useActive ? summary.activeSkinnedSlots.size() : walk;
  for (std::size_t idx = 0; idx < count; ++idx) {
    const std::size_t slot = useActive ? summary.activeSkinnedSlots[idx] : idx;
    if (slot >= walk) continue;
    ++slotsWalked;
    const EntityState& state = summary.entityStates[slot];
    if (state.classId < 0) continue;
    if (static_cast<std::size_t>(state.classId) >= summary.travelledClassMask.size()) continue;
    if (summary.travelledClassMask[static_cast<std::size_t>(state.classId)] == 0u) {
      ++summary.travelledTrackSlotsSkipped;
      continue;
    }
    // Identity is (slot, generation), exactly like entity_transform_track.h:44-65: a recycled
    // slot starts a NEW series, so the previous owner's distance is not a head start.
    std::uint32_t generation = 0;
    if (slot < summary.projectileTrackSlotGeneration.size()) {
      generation = summary.projectileTrackSlotGeneration[slot];
    }
    TravelledSeries& series = summary.travelledSeries[slot];
    if (series.generation != generation) {
      series.rows.clear();
      series.hasPrevOrigin = false;
      series.lastTravelled = 0.0f;
      series.prevOrigin[0] = 0.0f;
      series.prevOrigin[1] = 0.0f;
      series.prevOrigin[2] = 0.0f;
      series.prevTick = -1;
      series.generation = generation;
      series.slot = static_cast<std::uint16_t>(slot);
      ++summary.travelledTrackResets;
    }
    const SendTableSchema* tvTable = tableForClass(summary, static_cast<std::uint32_t>(state.classId));
    const DemoNetworkSummary::EntitySlotPropCache* tvSc = (tvTable && slot < summary.entitySlotPropCaches.size())
        ? &summary.entitySlotPropCaches[slot] : nullptr;
    const bool tvFast = tvSc && tvSc->table == tvTable
        && tvSc->expectedSize == state.properties.size()
        && tvSc->props.size() == tvTable->flattenedProps.size();
    const TravelledTableBindings* tvBind = tvFast ? &getTravelledBindings(tvTable) : nullptr;
    bool alive = true;
    if (tvBind && tvBind->lifeStateSingle) {
      if (tvBind->lifeStateIdx >= 0) {
        const auto* life = tvSc->props[static_cast<std::size_t>(tvBind->lifeStateIdx)];
        if (life != nullptr && life->type == SendPropType::Int) alive = (life->intValue == 0);
      }
    } else {
      alive = readTravelledAlive(state);
    }
    if (!alive) {
      // A dead player keeps no origin continuity: the respawn places it somewhere else.
      series.hasPrevOrigin = false;
      continue;
    }
    float origin[3] = {0.0f, 0.0f, 0.0f};
    bool hasOrigin = false;
    if (tvBind) {
      const EntityPropertyValue* best = nullptr;
      for (const std::uint16_t oi : tvBind->originIndices) {
        const auto* val = tvSc->props[oi];
        if (!val) continue;
        if (val->type != SendPropType::Vector && val->type != SendPropType::VectorXY) continue;
        if (best == nullptr || val->lastWriteTick > best->lastWriteTick) best = val;
      }
      if (best != nullptr) {
        origin[0] = best->x;
        origin[1] = best->y;
        origin[2] = best->type == SendPropType::Vector ? best->z : 0.0f;
        hasOrigin = std::isfinite(origin[0]) && std::isfinite(origin[1]) && std::isfinite(origin[2]);
      }
    } else {
      hasOrigin = readTravelledOrigin(state, origin);
    }
    if (!hasOrigin) continue;
    if (!series.hasPrevOrigin) {
      series.prevOrigin[0] = origin[0];
      series.prevOrigin[1] = origin[1];
      series.prevOrigin[2] = origin[2];
      series.prevTick = tick;
      series.hasPrevOrigin = true;
      if (summary.travelledTrackRows >= maxSamples) {
        summary.travelledTrackCaptureStopped = true;
        ++summary.travelledRowsDropped;
        summary.travelledTrackRejectReason = "travelled-sink-overflow";
        break;
      }
      if (series.rows.empty() || series.rows.back().tick < tick) {
        pushTravelledRow(series, tick, 0.0f);
        ++summary.travelledTrackRows;
        series.lastTravelled = 0.0f;
        if (summary.travelledTrackFirstTick < 0) summary.travelledTrackFirstTick = tick;
        summary.travelledTrackLastTick = tick;
      }
      continue;
    }
    const double dx = static_cast<double>(origin[0]) - static_cast<double>(series.prevOrigin[0]);
    const double dy = static_cast<double>(origin[1]) - static_cast<double>(series.prevOrigin[1]);
    const double dz = static_cast<double>(origin[2]) - static_cast<double>(series.prevOrigin[2]);
    const double step = std::sqrt(dx * dx + dy * dy + dz * dz);
    series.prevOrigin[0] = origin[0];
    series.prevOrigin[1] = origin[1];
    series.prevOrigin[2] = origin[2];
    series.prevTick = tick;
    if (!std::isfinite(step)) continue;
    float next = series.lastTravelled;
    if (static_cast<float>(step) > maxStride) {
      // [DA] recording.rs:1585-1600 MAX_STRIDE: a jump this long is a respawn or a teleport,
      // not travel. The distance restarts; the row still exists so the series stays
      // tick-indexed across the discontinuity.
      next = 0.0f;
      ++summary.travelledTrackResets;
    } else {
      next = static_cast<float>(static_cast<double>(next) + step);
    }
    // CHANGE-ONLY, like the transform track (:267-290): a stationary body costs one row, not
    // one row per tick. The query interpolates the ticks in between, and for a stationary body
    // that interpolation is exact because both ends carry the same distance.
    if (step <= 0.0) continue;
    if (summary.travelledTrackRows >= maxSamples) {
      summary.travelledTrackCaptureStopped = true;
      ++summary.travelledRowsDropped;
      summary.travelledTrackRejectReason = "travelled-sink-overflow";
      break;
    }
    if (!series.rows.empty() && series.rows.back().tick >= tick) continue;
    pushTravelledRow(series, tick, next);
    ++summary.travelledTrackRows;
    series.lastTravelled = next;
    if (summary.travelledTrackFirstTick < 0) summary.travelledTrackFirstTick = tick;
    summary.travelledTrackLastTick = tick;
  }
  summary.travelledTrackSlotsWalked += slotsWalked;
}

bool queryTravelledAt(const DemoNetworkSummary& summary, std::uint16_t slot,
                      std::uint32_t generation, std::int32_t tick, float* travelled) {
  if (slot >= summary.travelledSeries.size()) return false;
  const TravelledSeries& series = summary.travelledSeries[slot];
  // A generation mismatch means the caller is holding a stale identity: the slot has been
  // re-used, and borrowing the new owner's distance would be a wrong reading, not a stale one.
  if (series.generation != generation) return false;
  if (series.rows.empty()) return false;
  // D84-3/B4: a tick this series cannot answer must SAY so. Two shapes used to be
  // answered with a value that reads like a measurement:
  //   - a tick before the first retained row: there is no row for it, and the old
  //     0.0f+true is indistinguishable from "this body has not moved". The caller
  //     cannot tell a measured zero from an absent one, which is the silent-stale
  //     failure the review rejected. false lets main.cpp fall back to legacy.
  //   - a tick past the last retained row while the capture is STOPPED: the table is
  //     truncated (travelledTrackRejectReason = "travelled-sink-overflow"), so the last
  //     row is where the truth ends. Resuming from it would return the tail value as if
  //     the body had been frozen from that tick onward -- also a fabricated reading.
  // A tick that IS a retained row is exact in both cases and is still answered. When
  // the capture is NOT stopped, a tick after the last row is a legitimate plateau (rows
  // are written on change only) and keeps its reading.
  if (tick < series.rows.front().tick) return false;
  if (tick == series.rows.front().tick) {
    if (travelled != nullptr) *travelled = series.rows.front().travelled;
    return true;
  }
  if (summary.travelledTrackCaptureStopped && tick > series.rows.back().tick) return false;
  std::size_t low = 0;
  std::size_t high = series.rows.size() - 1;
  while (low < high) {
    const std::size_t mid = low + (high - low + 1) / 2;
    if (series.rows[mid].tick <= tick) low = mid; else high = mid - 1;
  }
  const TravelledSample& before = series.rows[low];
  float value = before.travelled;
  if (low + 1 < series.rows.size()) {
    const TravelledSample& after = series.rows[low + 1];
    const std::int32_t span = after.tick - before.tick;
    if (span > 0 && tick > before.tick) {
      const double fraction = static_cast<double>(tick - before.tick) / static_cast<double>(span);
      const double blended = static_cast<double>(before.travelled)
          + (static_cast<double>(after.travelled) - static_cast<double>(before.travelled)) * fraction;
      value = static_cast<float>(blended);
    }
  }
  if (travelled != nullptr) *travelled = value;
  return true;
}

std::size_t travelledTrackRetainedBytes(const DemoNetworkSummary& summary) {
  std::size_t bytes = 0;
  for (const TravelledSeries& series : summary.travelledSeries) {
    bytes += series.rows.capacity() * sizeof(TravelledSample);
  }
  return bytes;
}

}  // namespace tf2::native
