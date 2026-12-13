#pragma once

// ============================================================================
// D-26 / R5 -- PHASE IS A FUNCTION OF THE TICK, FOR EVERY SKINNED ENTITY
//
// WHY THIS FILE EXISTS
//   The product's animation cursor used to be integrated: every draw folded
//   rate * dt into a mutable cycle (native/src/animation_clock.cpp:90-149,
//   the same shape as [S] base_playeranimstate.cpp:706-707 where a layer does
//   `m_flCycle += GetSequenceCycleRate(...) * frametime` and fmods it). A
//   cycle integrated over the draws that HAPPENED therefore depends on how
//   the playhead reached a tick: forward playback, a seek straight to T, and
//   reverse playback down to T all arrived with different history and drew
//   different poses at the same tick (T85 measured XOR=1,952,690).
//
//   D-26 replaces that with one pure computation. phaseForTick() reads only
//   its argument; the answer for tick T is bit-identical no matter which path
//   arrived there. The rule is the [DA] rule already used by
//   animation_phase_tick_pure.h:1808-1827:
//     Run        travelled / run_speed(class)
//     CrouchWalk travelled / (run_speed/3)
//     Swim       travelled / (run_speed*0.8)
//     Stand / Crouch / Air   (tick - first_tick) / tickRate
//     Jump       air_seconds
//     + slot * 0.37 for every stance except jump.
//
//   SCOPE. The owner ruling of 2026-12-02 11:44 widened D-26 from players to
//   ALL skinned entities. SkinnedEntityKind is therefore part of the input: a
//   player takes its run speed from the class table, while a dynamic prop or
//   a vehicle supplies the ground speed of the clip it is playing. The phase
//   arithmetic is the same function; only the speed source differs.
//
// PURITY CONTRACT
//   phaseForTick() has no static state and no wall clock. PhaseTickTrack is a
//   precomputed, read-only function travelled(tick): it is built once from
//   tick-indexed origin samples and never changes when a query is answered.
//   A seek therefore cannot invalidate it, and a reverse query reads the same
//   row a forward query would have read.
// ============================================================================

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "animation_phase_tick_pure.h"

namespace tf2::native {

// Player: the class table (tickPhaseRunSpeedForClass) is the speed source.
// Prop / Vehicle / Other: the caller supplies the clip's own ground speed;
// a non-positive value falls back to 300 u/s, the same default the table uses
// for an unknown class.
enum class SkinnedEntityKind : std::uint8_t {
  Player = 0,
  Prop = 1,
  Vehicle = 2,
  Other = 3,
};

const char* skinnedEntityKindName(SkinnedEntityKind kind);

// Classify a server class name for D-26. THE TEST IS THE NAME, NEVER THE ID:
// class ids belong to one recording (CTFViewModel measures 320 on one demo and
// 18 on another), so a pinned id would silently stop matching. Player is the
// CTFPlayer* family; Vehicle wins over Prop because CPropVehicleDriveable
// contains both markers; the Prop family is the animating model classes the
// travelled sink and the probes retain (dynamic/physics/breakable props, prop
// doors, ragdolls, taunt props, sentries/dispensers/teleporters, pickups).
// Other means "not a D-26 skinned entity" -- do not invent a phase for it.
SkinnedEntityKind skinnedEntityKindForClass(const std::string& className);

// True for Player/Prop/Vehicle. One predicate shared by the retention mask,
// the probe and the product wiring so the three cannot disagree about scope.
bool isSkinnedEntityClass(const std::string& className);

struct PhaseTickInput {
  SkinnedEntityKind kind = SkinnedEntityKind::Player;
  std::int32_t tick = 0;
  // The recording's global first tick. secondsSinceFirst is DERIVED here:
  // (tick - firstTick) / tickRate, so a caller cannot hand in a history-shaped
  // time base by accident ([DA] recording.rs:486-488 seconds_between).
  std::int32_t firstTick = 0;
  float tickRate = 0.0f;
  TickPhaseStance stance = TickPhaseStance::Stand;
  // Cumulative travel at this tick. PhaseTickTrack accumulates the same 3D
  // step the D84 travelled sink uses (travelled_track.cpp:166-181).
  double travelled = 0.0;
  double airSeconds = 0.0;      // since the jump started
  float clipLengthSeconds = 0.0f;
  float runSpeed = 0.0f;        // Player: class table. Prop: clip ground speed.
  int slot = 0;
  bool looping = true;
};

// Bit-identical for the same input, independent of call order. Delegates the
// time base to tickPhaseAt() so the product and the probe share one set of
// float operations (build with /fp:precise).
TickPhaseResult phaseForTick(const PhaseTickInput& input);

// The [DA] stance decision, kept here rather than in each caller so a player
// and a prop with the same signals are classified by the same rule.
TickPhaseStance phaseStanceForDrive(SkinnedEntityKind kind, bool moving,
                                    bool ducked, bool swimming,
                                    bool airborne, bool jumping);

// One row of a tick-indexed travel track. Rows must have strictly increasing
// ticks; a repeated tick is answered by the row already stored (idempotent).
struct PhaseTrackRow {
  std::int32_t tick = 0;
  float travelled = 0.0f;
};

// A per-entity travelled(tick) table. Build once (appendOrigin in tick order),
// then answer any number of queries; queries never mutate it.
class PhaseTickTrack {
 public:
  // firstTick: the time-base origin. Pass the recording's global first tick
  // when it is known; a probe may pass the first retained sample tick, which
  // is still a fixed tick and keeps the reading pure.
  // tickRate: the recording's tick rate. maxStrideUnits: a single-sample jump
  // longer than this is a respawn/teleport, not travel ([DA] MAX_STRIDE=300).
  void configure(std::int32_t firstTick, float tickRate,
                 SkinnedEntityKind kind, int slot,
                 float maxStrideUnits = 300.0f);

  // Appends one tick-indexed origin (world units). Returns false when the row
  // was not stored: a non-increasing tick, a non-finite origin, or a slot with
  // no prior origin (the first sample only establishes the baseline).
  bool appendOrigin(std::int32_t tick, float x, float y, float z);

  // Appends one row directly from a CUMULATIVE travelled reading, for a caller
  // that already has a change-only distance sink (travelled_track.cpp rows)
  // instead of origins. Same validity rules as appendOrigin -- non-increasing
  // ticks, non-finite distances and ticks before firstTick are refused -- and
  // no arithmetic is done here: the caller's sink owns the accumulation, so the
  // product and the probe replay the same stored numbers. Do not mix this with
  // appendOrigin on one track: the origin accumulator would not know about the
  // seeded rows.
  bool appendTravelled(std::int32_t tick, float travelled);

  bool valid() const { return valid_; }
  std::size_t sampleCount() const { return rows_.size(); }
  std::size_t teleportsFiltered() const { return teleports_; }
  std::int32_t firstTick() const { return firstTick_; }
  std::int32_t firstSampleTick() const { return rows_.empty() ? firstTick_ : rows_.front().tick; }
  std::int32_t lastSampleTick() const { return rows_.empty() ? firstTick_ : rows_.back().tick; }
  float tickRate() const { return tickRate_; }
  SkinnedEntityKind kind() const { return kind_; }
  int slot() const { return slot_; }

  // Interpolated cumulative travel at tick. Ticks before the first row answer
  // 0 (the body had not moved yet); ticks after the last row answer the last
  // reading (a change-only track's legitimate plateau).
  float travelledAt(std::int32_t tick) const;

  // Pure phase at tick for this track's travel and the supplied clip/stance.
  TickPhaseResult phaseAt(std::int32_t tick, TickPhaseStance stance,
                          float clipLengthSeconds, float runSpeed,
                          double airSeconds = 0.0, bool looping = true) const;

  // The input phaseForTick() would receive. Exposed so a trace can record the
  // exact travelled/clip/runSpeed a reading came from.
  PhaseTickInput inputAt(std::int32_t tick, TickPhaseStance stance,
                         float clipLengthSeconds, float runSpeed,
                         double airSeconds = 0.0, bool looping = true) const;

 private:
  std::int32_t firstTick_ = 0;
  float tickRate_ = 0.0f;
  SkinnedEntityKind kind_ = SkinnedEntityKind::Player;
  int slot_ = 0;
  float maxStrideUnits_ = 300.0f;
  bool valid_ = false;
  bool hasPrev_ = false;
  std::int32_t prevTick_ = -1;
  float prevOrigin_[3] = {0.0f, 0.0f, 0.0f};
  float lastTravelled_ = 0.0f;
  std::size_t teleports_ = 0;
  std::vector<PhaseTrackRow> rows_;
};

} // namespace tf2::native
