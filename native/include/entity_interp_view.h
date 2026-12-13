#pragma once

// ============================================================================
// CA-02b: THE INTERPOLATED TRANSFORM VIEW
//
// WHY THIS EXISTS. A packet is a snapshot at a tick; a frame can be drawn
// between two ticks once the frame clock is finer than the packet rate. Source
// bridges that gap with cl_interp (0.1 s) plus one tick (game/client/c_baseentity.cpp:5911-5918,
// cdll_bounded_cvars.cpp:101-104) because a live client cannot see the future.
// We hold the whole recording, so this layer does what the DA reference does
// (src/player/view.rs:1614-1640): bracket the render time with the two packets
// around it and blend between them. No artificial delay -- CA-02-INTERP-PLAN
// section 2.1 records that the picture therefore lands about 0.115 s earlier
// than Source's, which is the alignment animation, audio and the HUD already
// use. Recorded in decisions.md on landing.
//
// RULES (CA-02-INTERP-PLAN section 2.2-2.3). Position is linear; QAngle goes
// through a quaternion slerp (game/client/interpolatedvar.h:1328 specialises
// QAngle to a quaternion) so a 350 -> 10 degree yaw turn takes the 20 degree
// path and not the 340 degree one. Everything else holds at the earlier
// endpoint and never extrapolates:
//
// There is no reason=generation branch: both brackets of a pair are read from
// ONE series, and a series is keyed by generation, so the two ends of a bracket
// can never belong to different lifetimes. An unreachable branch cannot be
// mutated red (rule 3), so it is deliberately absent instead of shipped.
//
//   reason=dormant     either bracket was recorded while dormant (CA-01: the
//                      last known value stays frozen, the animation clock stops)
//   reason=parent      move parent or parent attachment changed between brackets
//   reason=speed       travel between brackets exceeds the limit: 1250 units/s
//                      for players, 4000 for anything else
//                      (game/client/c_baseentity.cpp:2931-2932)
//   reason=gap         the brackets are more than maxGapTicks apart
//   reason=dead        the entity was not alive at either bracket (needs an
//                      alive source; see the death-query note below)
//   reason=span        defensive: the two brackets share a tick
// Holds copy the earlier row's floats bit for bit; that is what makes frac=0
// byte-identical to the retained data, an acceptance item.
//
// CHANNELS. origin and angles interpolate independently: a row without
// kEntityTransformHasOrigin contributes no position, and the view says
// hasOrigin=false rather than inventing one (never the world origin).
//
// ONE VIEW, ONE PLACE. interpolatedTransform() answers for one entity; callers
// that need a whole frame go through the index and never blend on their own.
// CA-02c owns the wiring: body, wearables, weapon attachment points, overlay,
// broadcast relay and DB-2 all read the same numbers, so two consumers can
// never disagree about where a player is.
//
// THE FRACTIONAL CLOCK. sceneTick is a tick plus a fraction from
// g_playbackControl (CA-02c). Pausing freezes the fraction; a seek lands on
// frac=0. At an exact row tick the answer is a hold copied bit for bit.
// frac in the result is the blend fraction actually used; a hold at an
// endpoint reports 0.0.
//
// SWITCH. --entity-interp on|off, default off. Off means the mainline never
// builds an index and never calls this module; the default-off byte gate is
// CA-02c's (64161 and 26866 frames unchanged, switch matrix only
// (on, track on) and (off, track off)).
//
// DEATH IS A HOOK, NOT A GUESS. CA-02a rows carry origin/angles/flags, not
// health, and TF2 does not hand this layer a life state. The rule is therefore
// EntityInterpDeathQuery, called only when the caller supplies one; passing
// nullptr skips reason=dead, and CA-02d records that fact rather than pretending
// the rule ran. Once CA-01's history carries the alive signal, CA-02c supplies
// the query.
//
// SIZING. One series per (entity, generation): a few thousand bytes of
// descriptors plus one std::uint32_t per row for the grouped row order
// (4.8 MB at CA-02a's 1.2 M row ceiling), built once per recording. The rows
// themselves are not copied.
//
// STATUS (group-b, 2026-11-29). Reviewed line by line against [S] and delivered
// as a patch on task/merge-all 4b6832b7; main.cpp is untouched. C reviews the
// patch, F is the only landing hand. Default off -- see EntityInterpLimits.
//
// TRACE. Per MASTER-TASKLIST section 2.7 the interp: line is formatted in
// src/anim_trace.cpp (the G-8 destination translation unit); this header only
// declares it and the probe asserts the text verbatim.
// ============================================================================

#include "demo_header.h"
// CA-02c: EntityInterpBracket carries InterpPose, the same pose type the
// single-point core consumes, so a bracket can be evaluated without a second
// struct and without this header inventing its own float layout.
#include "entity_interp.h"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace tf2::native {

struct EntityInterpLimits {
  // Default OFF is the product default: CA-02c's --entity-interp turns this on,
  // and until then no index is built and no output line changes. Fail-closed, so
  // a caller that forgets the switch cannot move a pixel.
  bool enabled = false;
  bool trace = false;    // emit one interp: line per queried transform
  // Tick length from the demo header (interval per tick). The speed rule is in
  // units per second, so it needs this to compare against a per-tick distance.
  double tickIntervalSeconds = 1.0 / 66.0;
  // maxGapTicks 20 is a PRODUCT rule (task-8 wording: crossing a gap wider than 20
  // ticks holds), not a [S] constant: no Source file fixes this number, and
  // CA-02-INTERP-PLAN is not in this repo.
  std::uint32_t maxGapTicks = 20;
  double playerSpeedLimit = 1250.0;   // units per second, c_baseentity.cpp:2931
  double otherSpeedLimit = 4000.0;    // units per second
};

struct EntityInterpSeries {
  std::uint16_t entityIndex = 0;
  std::uint32_t generation = 0;
  std::uint32_t firstRow = 0;   // offset into EntityInterpIndex::order
  std::uint32_t rowCount = 0;
  std::int32_t firstTick = 0;
  std::int32_t lastTick = 0;
  bool playerClass = false;     // any row carried kEntityTransformPlayerClass
  bool timeOrderBroken = false; // defensive: rows not in non-decreasing tick order
};

struct EntityInterpIndex {
  std::vector<EntityInterpSeries> series;
  // Grouped row order: every series owns a contiguous range of this vector,
  // each entry indexing into the caller's EntityTransformSample vector. This is
  // the only per-row cost of the index.
  std::vector<std::uint32_t> order;
  std::unordered_map<std::uint64_t, std::uint32_t> lookup;  // generation<<16 | entity
  // CA-02c: entity index -> the series ids that carry it. A slot is recycled, so
  // the list can name several lifetimes; entityInterpBracketAt resolves that list
  // with the scene tick it was asked about (S18.1) instead of guessing a
  // generation, and only a genuine tick overlap between two lifetimes is still
  // refused as ambiguous.
  std::unordered_map<std::uint16_t, std::vector<std::uint32_t>> byEntity;
  // A16 (task/perf-pose): the same relation as byEntity, but dense and indexed
  // by entity slot. The per-tick bracket walk is slot-ordered (that is the trace
  // order), and a dense read answers "which lifetimes own this slot" in O(1)
  // with no hash lookup; an empty entry is the byEntity miss that used to be a
  // `find` per slot. Filled once by buildEntityInterpIndex; most entries empty.
  std::vector<std::vector<std::uint32_t>> slotSeries;
};

// Builds the grouping once per recording. Rows are appended by CA-02a in packet
// order, which is non-decreasing in tick; a series that violates that is flagged
// timeOrderBroken and searched linearly instead of by binary search.
EntityInterpIndex buildEntityInterpIndex(const std::vector<EntityTransformSample>& rows);

const EntityInterpSeries* findEntityInterpSeries(const EntityInterpIndex& index,
                                                 std::uint16_t entityIndex,
                                                 std::uint32_t generation);

// The alive source the death rule needs. Optional: a null query means the rule
// is skipped (see the header note), not that everything is alive.
class EntityInterpDeathQuery {
 public:
  virtual ~EntityInterpDeathQuery() = default;
  virtual bool alive(std::uint16_t entityIndex, std::uint32_t generation,
                     std::int32_t tick) const = 0;
};

struct EntityInterpolatedTransform {
  bool valid = false;        // false: no answer (no series / before the first row)
  const char* source = "hold";
  const char* reason = "no-series";
  std::uint16_t entityIndex = 0;
  std::uint32_t generation = 0;
  std::int32_t tickA = -1;
  std::int32_t tickB = -1;
  double frac = 0.0;
  bool hasOrigin = false;
  bool hasAngles = false;
  float origin[3] = {0.0f, 0.0f, 0.0f};
  float angles[3] = {0.0f, 0.0f, 0.0f};
};

// The one interpolation point (CA-02-INTERP-PLAN section 2.4). entityIndex and
// generation identify the lifetime the caller is asking about -- CA-02c passes
// the live generation from the entity table, so a query never reaches back into
// a previous lifetime.
EntityInterpolatedTransform interpolatedTransform(
    const std::vector<EntityTransformSample>& rows,
    const EntityInterpIndex& index,
    std::uint16_t entityIndex,
    std::uint32_t generation,
    double sceneTick,
    const EntityInterpLimits& limits,
    const EntityInterpDeathQuery* death = nullptr);

// "interp: ent=%u frac=%.3f src=lerp|hold reason=..." -- the shape CA-02b's
// acceptance and CA-02d's gate grep for.
std::string formatEntityInterpTrace(const EntityInterpolatedTransform& blended);

// ---- CA-02c: the bracket, asked once and shared ------------------------------
// interpolatedTransform answers "what pose", which cannot be handed to a second
// consumer without blending twice. EntityInterpBracket answers "which two rows
// and what fraction" in the shape evaluateSinglePointInterp consumes, so the
// body, overlay, spectate relay and dynamic-brush consumers evaluate the ONE
// same pair. A hold reports prev == curr (and frac 0), naming the rule in
// `reason`; a legal pair reports two distinct poses and frac in (0, 1).
struct EntityInterpBracket {
  bool valid = false;        // false: no answer, keep the snapshot (no series /
                             // before the first row / no lifetime at this tick /
                             // two lifetimes overlapping at this tick)
  const char* reason = "no-series";
  std::int32_t tickA = -1;
  std::int32_t tickB = -1;
  double frac = 0.0;
  bool hasOrigin = false;
  bool hasAngles = false;
  InterpPose prev;
  InterpPose curr;           // hold: curr == prev
  // Trace identity/verdict (the plan's struct fields above are unchanged; these
  // two exist so the trace line names the entity and says how to read prev/curr).
  std::uint16_t entityIndex = 0;
  const char* source = "hold";
};

// Entity-indexed bracket question (CA-02c plan section 3). It resolves through
// EntityInterpIndex::byEntity. A slot that carries more than one lifetime is
// resolved BY THE SCENE TICK (S18.1): the lifetimes of one slot are disjoint in
// tick, so exactly one of them contains sceneTick and that one answers. A tick
// that predates every lifetime is `valid=false reason=no-lifetime` (nothing to
// hold, the caller keeps its integer snapshot) and only a genuine overlap of two
// lifetimes is `valid=false reason=ambiguous`. Use interpolatedTransform when
// the generation is known and you would rather not depend on the clock.
EntityInterpBracket entityInterpBracketAt(
    const std::vector<EntityTransformSample>& rows,
    const EntityInterpIndex& index,
    std::uint16_t entityIndex,
    double sceneTick,
    const EntityInterpLimits& limits,
    const EntityInterpDeathQuery* death = nullptr);

// A16 (task/perf-pose): the same bracket question when the caller already has
// the entity's series list -- the dense EntityInterpIndex::slotSeries entry for
// the slot, or byEntity's list. It saves the per-slot hash lookup. The list rule
// (empty -> no-series, several lifetimes -> resolve by sceneTick, none containing
// it -> no-lifetime, more than one containing it -> ambiguous) is the same one
// entityInterpBracketAt applies after its lookup, and entityInterpBracketAt
// delegates here, so the two cannot drift.
EntityInterpBracket entityInterpBracketAtSeries(
    const std::vector<EntityTransformSample>& rows,
    const EntityInterpIndex& index,
    std::uint16_t entityIndex,
    const std::vector<std::uint32_t>& seriesIds,
    double sceneTick,
    const EntityInterpLimits& limits,
    const EntityInterpDeathQuery* death = nullptr);

// "interp-bracket: ent=%u src=lerp|hold reason=... tickA=... tickB=... frac=...
//  origin=<0|1> angles=<0|1> prev=(x,y,z) curr=(x,y,z)".
std::string formatEntityInterpBracketTrace(const EntityInterpBracket& bracket);

}  // namespace tf2::native
