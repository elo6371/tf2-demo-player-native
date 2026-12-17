#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "bsp_map.h"
#include "dynamic_brush_pose.h"
#include "entity_model.h"
#include "gameplay_effects.h"
#include "native_renderer.h"

namespace tf2::native::camera_eye {

constexpr float kSpectatorEyeHeight = 68.0f;
constexpr float kSpectatorBackUnits = 0.0f;

struct EyeOffsetReading {
  bool hasValue = false;
  float z = 0.0f;
  std::int32_t lastWriteTick = -1;
  const char* reason = "view-offset-missing";
};

inline EyeOffsetReading readEyeOffsetZ(const tf2::native::EntityState& state) {
  EyeOffsetReading reading;
  const std::vector<tf2::native::PropertyCandidate> ranked =
    tf2::native::rankPropertyCandidates(state, "m_vecViewOffset[2]");
  if (ranked.empty()) return reading;
  reading.lastWriteTick = ranked.front().lastWriteTick;
  const auto found = state.properties.find(ranked.front().name);
  if (found == state.properties.end()) return reading;
  const tf2::native::EntityPropertyValue& value = found->second;
  const float z = value.type == tf2::native::SendPropType::Int
    ? static_cast<float>(value.intValue) : value.x;
  if (!std::isfinite(z)) {
    reading.reason = "view-offset-non-finite";
    return reading;
  }
  // A view offset is a body height in map units. Outside (0, 300] it is not
  // one -- 0 is exactly what a whole-vector read produces, and the tallest TF2
  // eye is 75 -- and adding it would put the camera where no player can stand.
  if (!(z > 0.0f) || z > 300.0f) {
    reading.reason = "view-offset-out-of-range";
    return reading;
  }
  reading.hasValue = true;
  reading.z = z;
  reading.reason = "";
  return reading;
}

// N12-C step 2: how far the camera row track is allowed to backfill one tick.
//
// A scene tick can only be missing a row when that packet produced none (no view
// target, no final tick, or a packet that did not decode end to end), and the
// track holds one row per packet, so the nearest older row is normally one packet
// away -- one tick, occasionally a few when several packets share a server tick.
// Two ticks is about 30 ms at the demo's 66 Hz, which is under one interpolation
// step (cl_interp ~0.031 s): a backfilled eye is still the pose of this frame and
// not a camera from the past. Anything older is the snapshot's job. The next
// NEWER row is never used -- an eye from the future would be a guess wearing a
// number, and it is the one mistake this limit cannot make.
constexpr std::int32_t kCameraEyeBackfillMaxTicks = 2;

// What the eye resolution did, per consumer (POV and relay each own a set).
//
// The eye is three floats; these are the reasons it is those three floats, and
// they are the only place the difference between "read at exactly this tick" and
// "the old snapshot derivation answered" is visible. Printed once at exit.

// One decision about which row describes a tick, shared by both eyes so the POV
// and the relay cannot disagree about what "the row for tick N" means.
struct CameraEyeRow {
  const tf2::native::CameraTickSample* sample = nullptr;
  std::int32_t requestedTick = -1;  // the scene tick that was asked for
  std::int32_t rowTick = -1;       // the row's own tick (equals the request on an exact hit)
  std::int32_t previousTick = -1;  // nearest older row tick, as the query reported it
  std::int32_t nextTick = -1;      // nearest newer row tick: reported, never taken
  std::size_t rowsAtTick = 0;      // rows sharing rowTick; the query answers with the last
  bool backfilled = false;
  const char* miss = "";           // "no-sample" | "distance-exceeded" | "tick-unresolved"
};

template <typename CameraEyeStatsT>
inline CameraEyeRow lookupCameraEyeRow(const tf2::native::DemoNetworkSummary& summary,
                                       std::int32_t requestedTick, CameraEyeStatsT& stats) {
  CameraEyeRow out;
  out.requestedTick = requestedTick;
  // Q5's lesson, applied BEFORE the track instead of after the snapshot: an
  // unresolved scene tick is -1, and -1 is not a tick. Asking the track for it
  // would answer "no sample" for a tick that was never known, which reads like a
  // measured miss and hides the real reason.
  if (requestedTick < 0) {
    out.miss = "tick-unresolved";
    ++stats.fallbackTickUnresolved;
    return out;
  }
  ++stats.queries;
  const tf2::native::CameraTickQueryResult exact =
      tf2::native::queryCameraTickSample(summary, requestedTick);
  out.previousTick = exact.previousTick;
  out.nextTick = exact.nextTick;
  if (exact.hit) {
    out.sample = exact.sample;
    out.rowTick = requestedTick;
    out.rowsAtTick = exact.rowsAtTick;
    ++stats.exact;
    return out;
  }
  if (exact.previousTick >= 0
      && requestedTick - exact.previousTick <= kCameraEyeBackfillMaxTicks) {
    const tf2::native::CameraTickQueryResult previous =
        tf2::native::queryCameraTickSample(summary, exact.previousTick);
    if (previous.hit) {
      out.sample = previous.sample;
      out.rowTick = exact.previousTick;
      out.rowsAtTick = previous.rowsAtTick;
      out.backfilled = true;
      const std::int32_t distance = requestedTick - exact.previousTick;
      if (distance > stats.backfillMaxTicks) stats.backfillMaxTicks = distance;
      ++stats.backfill;
      return out;
    }
  }
  if (exact.previousTick >= 0) {
    out.miss = "distance-exceeded";
    ++stats.fallbackDistance;
  } else {
    out.miss = "no-sample";
    ++stats.fallbackNoSample;
  }
  return out;
}

// The POV eye this scene tick is drawn with, plus the reasons it may be the
// bare origin.
//
// A camera that is not standing inside a living, self-controlled player must
// not be lifted. Two recorded cases: the player is dead and the demo is showing
// a death camera, and the recording is a spectator whose own entity never moves
// (SourceTV: one signon svc_SetView(index=1) onto entity 1, which is frozen at
// OBS_MODE 7). POV-upward tick 20000 is the first case -- its view_origin is a
// static map entity's origin and its viewOffset is a 253-tick-old zero -- and
// lifting that one by 68 units would put the camera above a corpse.
struct PovEye {
  bool hasOrigin = false;
  float eye[3] = {0.0f, 0.0f, 0.0f};
  bool offsetApplied = false;
  float offsetZ = 0.0f;
  std::int32_t offsetTick = -1;
  std::int32_t entityIndex = -1;
  std::int32_t lifeState = -1;
  std::int32_t observerMode = -1;
  const char* reason = "no-demo-view";
  // N12-C step 2 provenance. None of it is printed on the frozen "scene: eye"
  // line: source names which derivation produced the eye, origin is the vector it
  // was built from, originTick is that source's own tick, and ageTick is the tick
  // offsetAge is measured against. They exist so the reader can tell an eye read
  // at exactly the scene tick from one derived out of a checkpoint.
  const char* source = "none";  // "camera" | "camera-backfill" | "snapshot" | "none"
  float origin[3] = {0.0f, 0.0f, 0.0f};
  std::int32_t originTick = -1;
  std::int32_t ageTick = -1;
  std::int32_t rowTick = -1;      // camera row tick used (== request unless backfilled)
  std::int32_t requestedTick = -1;
  std::uint32_t flags = 0;        // the row's kCameraHas* mask, 0 when no row was used
  bool backfilled = false;
  // What the row itself carried, as sampled and unmodified -- a rejected row still
  // reports it, which is the point: it lets a reader compare the row the product
  // found against the row the probe dumps for the same tick. Read them together
  // with flags: a field is only meaningful when its kCameraHas bit is set, and a
  // zero offset here means "the slot could not be read", not "the eye is on the
  // floor". The origin the eye was actually built from is origin above (printed as
  // srcOrigin); these two are never substituted into it.
  float rowOrigin[3] = {0.0f, 0.0f, 0.0f};
  float rowOffsetZ = 0.0f;
  const char* rowMiss = "";       // why no row answered: query miss, or why a row was rejected
};

using tf2::native::readIntSlot;
using tf2::native::readMapIntFast;
using tf2::native::readClrRenderRgba;
using tf2::native::readDynamicBrushAngles;
using tf2::native::readDynamicBrushModelIndex;
using tf2::native::parseDynamicBrushModelToken;
using tf2::native::serverClassMatchesDynamicBrush;
using tf2::native::dynamicBrushRotationRows;
using tf2::native::composeDynamicBrushPose;

// N12-C step 2: ask the per-tick camera row track for this scene tick's eye.
//
// The track holds one row per data packet, stamped with the packet's final server
// tick -- the same tick the playback clock publishes in "scene: clock". Asking it
// at EXACTLY that tick therefore returns the eye as the recording wrote it, where
// the snapshot derivation below answers with a checkpoint that can be thousands
// of ticks old (measured: 2372 ticks at POV tick 20000, whose offset was 343
// ticks older than even that checkpoint).
//
// Returns true when this tick's eye is decided: either the row produced it, or the
// row is an authoritative "do not lift this eye" (dead / observing). Returns false
// when the caller must fall back to the snapshot path -- no row, a row for another
// entity, a row that could not read the slots, or an implausible offset.
template <typename CameraEyeStatsT>
inline bool applyCameraPovEye(const tf2::native::DemoNetworkSummary& summary,
                              std::int32_t sceneServerTick, std::uint32_t viewEntity,
                              PovEye& out, CameraEyeStatsT& stats) {
  const CameraEyeRow row = lookupCameraEyeRow(summary, sceneServerTick, stats);
  out.requestedTick = sceneServerTick;
  out.rowMiss = row.miss;
  if (row.sample == nullptr) return false;
  const tf2::native::CameraTickSample& sample = *row.sample;
  out.rowTick = row.rowTick;
  out.backfilled = row.backfilled;
  out.flags = sample.flags;
  // Publish what the row held before any gate below can reject it, so the trace
  // can be diffed against the probe's dump of the same tick. Unreadable fields are
  // copied as-is; flags says which ones mean anything.
  out.rowOrigin[0] = sample.origin[0];
  out.rowOrigin[1] = sample.origin[1];
  out.rowOrigin[2] = sample.origin[2];
  out.rowOffsetZ = sample.viewOffsetZ;
  // The row describes the view target that was current when it was captured. A
  // SetView inside the same packet can move the target after the entity table was
  // read, and which order the wire uses is UNMEASURED (step 1: 0 packets carried
  // both). So a mismatch is never guessed past -- it is counted, and the snapshot
  // (keyed by the same lastViewEntity) answers instead. Using the row anyway would
  // place the camera at another player's eye and print it as this player's.
  if (static_cast<std::uint32_t>(sample.entityIndex) != viewEntity) {
    ++stats.identityMismatch;
    out.rowMiss = "identity-mismatch";
    return false;
  }
  if ((sample.flags & tf2::native::kCameraHasOrigin) == 0) {
    ++stats.rowMissingOrigin;
    out.rowMiss = "origin-missing";
    return false;
  }
  if ((sample.flags & tf2::native::kCameraHasViewOffset) == 0) {
    ++stats.rowMissingOffset;
    out.rowMiss = "offset-missing";
    return false;
  }
  // The same (0, 300] policy readEyeOffsetZ applies to the snapshot value: a view
  // offset is a body height, 0 is exactly what a whole-vector read produces, and
  // the tallest TF2 eye is 75.
  const float offsetZ = sample.viewOffsetZ;
  if (!std::isfinite(offsetZ) || !(offsetZ > 0.0f) || offsetZ > 300.0f) {
    ++stats.rowOffsetOutOfRange;
    out.rowMiss = "offset-out-of-range";
    return false;
  }
  // kCameraHas* unset means the row could not READ the slot: unknown, never 0.
  // Writing 0 here would claim "alive" and "not observing" for a tick that never
  // said either, so the field stays -1 and the gate below does not fire.
  const bool hasLifeState = (sample.flags & tf2::native::kCameraHasLifeState) != 0;
  const bool hasObserverMode = (sample.flags & tf2::native::kCameraHasObserverMode) != 0;
  out.lifeState = hasLifeState ? sample.lifeState : -1;
  out.observerMode = hasObserverMode ? sample.observerMode : -1;
  out.source = row.backfilled ? "camera-backfill" : "camera";
  out.ageTick = sceneServerTick;
  if (hasLifeState && sample.lifeState != 0) {
    // A death camera is not lifted, and that verdict is this tick's, not the
    // checkpoint's: the eye keeps the demo view sample's origin exactly as the
    // snapshot path leaves it.
    ++stats.rowDead;
    out.reason = "dead-no-eye-offset";
    return true;
  }
  if (hasObserverMode && sample.observerMode != 0) {
    ++stats.rowObserving;
    out.reason = "observing-no-eye-offset";
    return true;
  }
  out.origin[0] = sample.origin[0];
  out.origin[1] = sample.origin[1];
  out.origin[2] = sample.origin[2];
  out.eye[0] = sample.origin[0];
  out.eye[1] = sample.origin[1];
  out.eye[2] = sample.origin[2] + offsetZ;
  out.originTick = sample.tick;
  out.offsetApplied = true;
  out.offsetZ = offsetZ;
  // The eye height and the tick it came from are the same row, so the age printed
  // for it is the row's distance from the requested tick: 0 on an exact hit.
  out.offsetTick = sample.tick;
  out.reason = "applied";
  ++stats.applied;
  return true;
}

// The eye: the per-tick camera row when the track has one for this tick (N12-C
// step 2), otherwise the pre-existing derivation -- origin from the demo view
// sample (entry-tick space, the sample the camera decision consumes) and the
// offset from the snapshot resolved at the SERVER tick. On the snapshot path the
// two tick spaces are deliberately kept apart (main.cpp:9890-9902) and the offset
// is allowed to be older than the origin, which is why its own stamp is carried
// out and printed.
template <typename CameraEyeStatsT>
inline PovEye resolvePovEye(const std::vector<tf2::native::EntityState>& states,
                     std::uint32_t viewEntity, bool viewEntityKnown,
                     const tf2::native::DemoViewSample& view,
                     const tf2::native::DemoNetworkSummary& summary,
                     std::int32_t sceneServerTick,
                            CameraEyeStatsT& povStats) {
  PovEye out;
  if (!view.hasOrigin) return out;
  out.hasOrigin = true;
  out.origin[0] = view.origin[0];
  out.origin[1] = view.origin[1];
  out.origin[2] = view.origin[2];
  out.eye[0] = view.origin[0];
  out.eye[1] = view.origin[1];
  out.eye[2] = view.origin[2];
  out.originTick = view.tick;
  // summary.lastViewEntity defaults to 0, so "no svc_SetView was ever read"
  // must be tested before the index is trusted: otherwise entity 0 is the
  // camera on every recording that never names one.
  if (!viewEntityKnown) {
    out.reason = "set-view-missing";
    return out;
  }
  if (static_cast<std::size_t>(viewEntity) >= states.size()) {
    out.reason = "view-entity-out-of-range";
    return out;
  }
  out.entityIndex = static_cast<std::int32_t>(viewEntity);
  // N12-C step 2: the track first, in the tick space of the packet being drawn.
  if (applyCameraPovEye(summary, sceneServerTick, viewEntity, out, povStats)) return out;
  ++povStats.snapshotFallbacks;
  // From here on this is the derivation that shipped before step 2, unchanged.
  out.source = "snapshot";
  const tf2::native::EntityState& row = states[static_cast<std::size_t>(viewEntity)];
  std::int32_t lifeState = 0;
  const bool hasLifeState = readIntSlot(row, "m_lifeState", lifeState);
  if (hasLifeState) out.lifeState = lifeState;
  std::int32_t observerMode = 0;
  const bool hasObserverMode = readIntSlot(row, "m_iObserverMode", observerMode);
  if (hasObserverMode) out.observerMode = observerMode;
  if (hasLifeState && lifeState != 0) {
    out.reason = "dead-no-eye-offset";
    return out;
  }
  if (hasObserverMode && observerMode != 0) {
    out.reason = "observing-no-eye-offset";
    return out;
  }
  const EyeOffsetReading offset = readEyeOffsetZ(row);
  if (!offset.hasValue) {
    out.reason = offset.reason;
    return out;
  }
  out.offsetApplied = true;
  out.offsetZ = offset.z;
  out.offsetTick = offset.lastWriteTick;
  out.eye[2] = view.origin[2] + offset.z;
  out.reason = "applied";
  return out;
}

inline void filterGameplayFxOutOfPvs(tf2::native::GameplayFxReading& reading,
    const tf2::native::DemoRecordingClassification& recording,
    const tf2::native::DemoNetworkSummary& summary,
    std::int32_t sceneTick,
    const std::vector<std::uint8_t>& dormantByIndex,
    const std::vector<tf2::native::EntityState>& states) {
  auto& fxPlayers = reading.players;
  fxPlayers.erase(std::remove_if(fxPlayers.begin(), fxPlayers.end(), [&](const auto& p) {
    return p.entity >= 0 && tf2::native::isEntityCulledOutOfPvs(
      recording, summary, static_cast<std::size_t>(p.entity),
      sceneTick, &dormantByIndex, &states);
  }), fxPlayers.end());
  auto& fxGuns = reading.mediguns;
  fxGuns.erase(std::remove_if(fxGuns.begin(), fxGuns.end(), [&](auto& g) {
    if (g.owner > 0 && tf2::native::isEntityCulledOutOfPvs(
          recording, summary, static_cast<std::size_t>(g.owner),
          sceneTick, &dormantByIndex, &states)) {
      return true;
    }
    if (g.target > 0 && tf2::native::isEntityCulledOutOfPvs(
          recording, summary, static_cast<std::size_t>(g.target),
          sceneTick, &dormantByIndex, &states)) {
      g.healing = false;
      g.target = -1;
    }
    return false;
  }), fxGuns.end());
  auto& fxFlames = reading.flamethrowers;
  fxFlames.erase(std::remove_if(fxFlames.begin(), fxFlames.end(), [&](const auto& f) {
    return f.owner > 0 && tf2::native::isEntityCulledOutOfPvs(
      recording, summary, static_cast<std::size_t>(f.owner),
      sceneTick, &dormantByIndex, &states);
  }), fxFlames.end());
}

// The eye the current scene tick resolved, published for the trace line printed
// after the camera decision. A struct rather than floats because the reasons
// are the diagnosis: "the camera is at the feet" and "the camera is at the feet
// because this player is dead" are the same three numbers and different bugs.
// N12-B: the server tick the current scene snapshot resolved to, published so
// the relay can state offsetAge in the same tick space as the POV line. -1 when
// the scene had no server tick and no snapshot was queried. Declared next to
// g_scenePovEye because both are "what the last scene tick resolved".

inline EyeOffsetReading readFollowEyeOffset(const tf2::native::EntityState& state,
    const tf2::native::DemoNetworkSummary& summary, std::uint16_t entity,
    std::int32_t sceneResolvedServerTick, std::int32_t sceneRequestedServerTick) {
  const auto* sample = tf2::native::queryPlayerStance(
    summary, entity, sceneResolvedServerTick, sceneRequestedServerTick);
  if (sample && sample->eyeOffsetTick > sceneResolvedServerTick && sample->eyeOffsetZ > 0.0f) {
    EyeOffsetReading out;
    out.hasValue = true;
    out.z = sample->eyeOffsetZ;
    out.lastWriteTick = sample->eyeOffsetTick;
    out.reason = "recorded-stance";
    return out;
  }
  return readEyeOffsetZ(state);
}

// N12-B: the eye height the relay lifts a followed player by, and where that
// number came from.
//
// The relay used to add the framing constant kSpectatorEyeHeight (68) to every
// followed player. 68 is the STANDING height of Soldier/Demoman/Pyro/Engineer
// and 23 units too high for a crouched player: m_vecViewOffset[2] reads
// 45.000043 crouched, 68.000065 standing, 75.000072 for Sniper/Medic/Heavy/Spy
// and 65.000060 for Scout, all out of the demo's own property stream. A
// crouched target therefore got a camera floating 23 u above its own eye for
// as long as it stayed crouched -- measured as +23.0059 u on stv-t40000.
//
// The reading comes from the SAME EntityState row the origin came from
// (placeSpectatorView's `row`), so origin and offset cannot come from two
// different ticks. The origin was correct all along; only the height added to
// it was a constant.
//
// offsetSrc is the distinction this trace exists for:
//   netprop  -- m_vecViewOffset[2] was read; offsetZ is that value.
//   fallback -- nothing readable; offsetZ is kSpectatorEyeHeight and reason
//               names which of the failed reads produced it.
//   none     -- the row is dead or observing; NO height is added, because
//               lifting the camera 68 u over a corpse is the defect that
//               branch exists to avoid (the same rule as resolvePovEye).
struct RelayEye {
  float offsetZ = kSpectatorEyeHeight;
  const char* source = "fallback";
  std::int32_t offsetTick = -1;
  std::int32_t lifeState = -1;
  std::int32_t observerMode = -1;
  const char* reason = "view-offset-missing";
  // N12-C step 2 provenance, deliberately kept OFF the frozen relay line: the
  // gate parses target= from it and the B-series acceptance reads offsetSrc /
  // offsetTick / offsetAge there. rowSource says which tick the height came from.
  const char* rowSource = "snapshot";  // "camera" | "camera-backfill" | "snapshot"
  std::int32_t requestedTick = -1;
  std::int32_t rowTick = -1;
  std::uint32_t flags = 0;
  bool backfilled = false;
  const char* rowReject = "";  // why a camera row that existed was not used
};

// The relay's eye height for one frame.
//
// When the caller accepted a camera row for THIS target, the height comes from
// that row -- the same tick the eye is placed at, so origin and offset cannot be
// stitched across two moments. kCameraHas* unset means the slot was unreadable:
// it stays -1 and the gate below does not fire, rather than becoming a 0 that
// would claim "alive" and "not observing".
template <typename CameraEyeStatsT>
inline RelayEye resolveRelayEye(const tf2::native::EntityState& row,
                                const tf2::native::CameraTickSample* cameraRow,
                                const CameraEyeRow& lookup,
                                const char* rowReject,
                                const EyeOffsetReading& snapshotOffset,
                                std::int32_t sceneResolvedServerTick,
                                CameraEyeStatsT& relayEyeStats) {
  RelayEye out;
  out.requestedTick = lookup.requestedTick;
  out.rowReject = rowReject;
  if (cameraRow != nullptr) {
    out.rowSource = lookup.backfilled ? "camera-backfill" : "camera";
    out.rowTick = lookup.rowTick;
    out.flags = cameraRow->flags;
    out.backfilled = lookup.backfilled;
    const bool hasLifeState = (cameraRow->flags & tf2::native::kCameraHasLifeState) != 0;
    const bool hasObserverMode = (cameraRow->flags & tf2::native::kCameraHasObserverMode) != 0;
    out.lifeState = hasLifeState ? cameraRow->lifeState : -1;
    out.observerMode = hasObserverMode ? cameraRow->observerMode : -1;
    if (hasLifeState && cameraRow->lifeState != 0) {
      out.offsetZ = 0.0f;
      out.source = "none";
      out.reason = "dead-no-eye-offset";
      ++relayEyeStats.rowDead;
      return out;
    }
    if (hasObserverMode && cameraRow->observerMode != 0) {
      out.offsetZ = 0.0f;
      out.source = "none";
      out.reason = "observing-no-eye-offset";
      ++relayEyeStats.rowObserving;
      return out;
    }
    out.offsetZ = cameraRow->viewOffsetZ;
    out.offsetTick = cameraRow->tick;
    out.source = "netprop";
    out.reason = "applied";
    ++relayEyeStats.applied;
    return out;
  }
  ++relayEyeStats.snapshotFallbacks;
  std::int32_t lifeState = 0;
  if (readIntSlot(row, "m_lifeState", lifeState)) {
    out.lifeState = lifeState;
    if (lifeState != 0) {
      out.offsetZ = 0.0f;
      out.source = "none";
      out.reason = "dead-no-eye-offset";
      return out;
    }
  }
  std::int32_t observerMode = 0;
  if (readIntSlot(row, "m_iObserverMode", observerMode)) {
    out.observerMode = observerMode;
    if (observerMode != 0) {
      out.offsetZ = 0.0f;
      out.source = "none";
      out.reason = "observing-no-eye-offset";
      return out;
    }
  }
  const auto& offset = snapshotOffset;
  out.offsetTick = offset.lastWriteTick;
  if (!offset.hasValue) {
    out.reason = offset.reason;
    return out;
  }
  out.offsetZ = offset.z;
  out.source = offset.lastWriteTick > sceneResolvedServerTick ? "recorded-stance" : "netprop";
  out.reason = "applied";
  return out;
}

// The reading the relay used on the frame that just ran, published for the
// scene-tick trace line below. A struct for the same reason g_scenePovEye is
// one: "45 because this player is crouched" and "45 because the read failed
// and 45 is the fallback" are the same number and different facts.

// Place the camera behind the relayed player, looking where that player looks.
//
// The relay resolves WHICH player to watch; this turns that into a camera when
// the demo has no eye of its own (every SourceTV recording). Walking the
// snapshot for the target's row is O(rows) -- 468 rows on the sample recording,
// once per frame -- and is done here rather than in the relay because the relay
// is deliberately kept to the fields it can state as numbers, while the eye
// angles live in the entity property map.
//
// Returns false when the row, the origin or the facing cannot be read: the
// caller then falls back to the orbit rather than guessing a direction.
// N18-B step 3 (task-30): the relay stands behind the player it follows, and
// placeSpectatorView() hides that body -- but the relay runs AFTER the candidate
// list has been filtered, so its hide can only reach the NEXT scene tick, and a
// paused demo never has one. The pre-filter block has to ask the relay own
// question without side effects: would it find a pose for this target on this
// tick? Identity mismatch, missing flags and an out-of-range offset are all
// fallbacks to the snapshot, not failures; only a snapshot without origin/angles
// makes the relay give up (the return false below), and hiding a body under an
// orbit camera would be a body-sized hole in the picture.
inline bool relayTargetHasPose(const std::vector<tf2::native::EntityState>& states,
                        std::int32_t targetIndex,
                        const tf2::native::DemoNetworkSummary& summary,
                        std::int32_t sceneServerTick) {
  if (targetIndex < 0 || static_cast<std::size_t>(targetIndex) >= states.size()) return false;
  const tf2::native::EntityState& row = states[static_cast<std::size_t>(targetIndex)];
  struct ScratchEyeStats {
    std::uint64_t queries = 0;
    std::uint64_t exact = 0;
    std::uint64_t backfill = 0;
    std::int32_t backfillMaxTicks = 0;
    std::uint64_t fallbackDistance = 0;
    std::uint64_t fallbackNoSample = 0;
    std::uint64_t fallbackTickUnresolved = 0;
  } scratch;  // the counting belongs to the real call
  const CameraEyeRow lookup = lookupCameraEyeRow(summary, sceneServerTick, scratch);
  if (lookup.sample != nullptr) {
    const tf2::native::CameraTickSample& candidate = *lookup.sample;
    const bool usable =
      static_cast<std::uint32_t>(candidate.entityIndex) == static_cast<std::uint32_t>(targetIndex)
      && (candidate.flags & tf2::native::kCameraHasOrigin) != 0
      && (candidate.flags & tf2::native::kCameraHasAngles) != 0
      && (candidate.flags & tf2::native::kCameraHasViewOffset) != 0
      && std::isfinite(candidate.viewOffsetZ) && candidate.viewOffsetZ > 0.0f
      && candidate.viewOffsetZ <= 300.0f;  // the same bound placeSpectatorView() applies
    if (usable) return true;
  }
  const tf2::native::ModelInstanceTransform transform =
    tf2::native::EntityModelResolver::extractTransform(row);
  return transform.hasOrigin && transform.hasAngles;
}
template <typename CameraEyeStatsT>
struct SpectatorViewContext {
  CameraEyeStatsT& relayEyeStats;
  RelayEye& sceneRelayEye;
  std::int32_t sceneResolvedServerTick = -1;
  std::int32_t sceneRequestedServerTick = -1;
  bool worldShowOwnBody = false;
  std::int32_t& hiddenEntity;
  bool& eyePrinted;
  float (&lastEye)[3];
  void (*traceFmt)(const char*, ...) = nullptr;
};

template <typename CameraEyeStatsT>
inline bool placeSpectatorView(tf2::native::Renderer& renderer,
                               const std::vector<tf2::native::EntityState>& states,
                               std::int32_t targetIndex,
                               const float focus[3],
                               float outEye[3],
                               float outAngles[2],
                               const tf2::native::DemoNetworkSummary& summary,
                               std::int32_t sceneServerTick,
                               SpectatorViewContext<CameraEyeStatsT>& ctx) {
  // The snapshot is a dense vector: the entity index IS the slot. That is the
  // same rule the spectate slot builder above uses, so the two cannot disagree
  // about which row belongs to the player the relay picked.
  if (targetIndex < 0 || static_cast<std::size_t>(targetIndex) >= states.size()) return false;
  const tf2::native::EntityState& row = states[static_cast<std::size_t>(targetIndex)];
  const tf2::native::ModelInstanceTransform transform =
    tf2::native::EntityModelResolver::extractTransform(row);
  // N12-C step 2: a per-tick camera row that describes THIS target places the
  // relay from the row itself -- origin, facing and eye height all from one tick,
  // instead of from a checkpoint whose properties may be thousands of ticks old.
  //
  // A row describing another entity is rejected, never used: the relay follows a
  // player the recording names (svc_SetView), so a row for someone else would
  // stand the camera inside a stranger's head -- a mistake that looks exactly like
  // a working camera. Which packets can even produce that (SetView after
  // PacketEntities) is unmeasured, so it is counted, not reasoned about.
  const CameraEyeRow cameraLookup =
      lookupCameraEyeRow(summary, sceneServerTick, ctx.relayEyeStats);
  const tf2::native::CameraTickSample* cameraRow = nullptr;
  const char* cameraReject = "";
  if (cameraLookup.sample != nullptr) {
    const tf2::native::CameraTickSample& candidate = *cameraLookup.sample;
    if (static_cast<std::uint32_t>(candidate.entityIndex) != static_cast<std::uint32_t>(targetIndex)) {
      ++ctx.relayEyeStats.identityMismatch;
      cameraReject = "identity-mismatch";
    } else if ((candidate.flags & tf2::native::kCameraHasOrigin) == 0) {
      ++ctx.relayEyeStats.rowMissingOrigin;
      cameraReject = "origin-missing";
    } else if ((candidate.flags & tf2::native::kCameraHasAngles) == 0) {
      ++ctx.relayEyeStats.rowIncomplete;
      cameraReject = "angles-missing";
    } else if ((candidate.flags & tf2::native::kCameraHasViewOffset) == 0) {
      ++ctx.relayEyeStats.rowMissingOffset;
      cameraReject = "offset-missing";
    } else if (!std::isfinite(candidate.viewOffsetZ) || !(candidate.viewOffsetZ > 0.0f)
               || candidate.viewOffsetZ > 300.0f) {
      ++ctx.relayEyeStats.rowOffsetOutOfRange;
      cameraReject = "offset-out-of-range";
    } else {
      cameraRow = &candidate;
    }
  }
  // Origin and facing are taken from the SAME source: a row's origin under a
  // snapshot's angles would put the camera at one tick's position looking along
  // another tick's facing.
  float origin[3] = {0.0f, 0.0f, 0.0f};
  float angles[2] = {0.0f, 0.0f};
  if (cameraRow != nullptr) {
    origin[0] = cameraRow->origin[0];
    origin[1] = cameraRow->origin[1];
    origin[2] = cameraRow->origin[2];
    angles[0] = cameraRow->angles[0];
    angles[1] = cameraRow->angles[1];
  } else {
    // N12-B: no camera row, so the snapshot answers -- its origin, its facing and
    // its own m_vecViewOffset[2] (see resolveRelayEye), one row throughout.
    if (!transform.hasOrigin || !transform.hasAngles) return false;
    origin[0] = transform.origin[0];
    origin[1] = transform.origin[1];
    origin[2] = transform.origin[2];
    angles[0] = transform.angles[0];
    angles[1] = transform.angles[1];
  }
  const RelayEye relayEye = resolveRelayEye(row, cameraRow, cameraLookup, cameraReject,
    cameraRow ? EyeOffsetReading{} : readFollowEyeOffset(row, summary, static_cast<std::uint16_t>(targetIndex),
      ctx.sceneResolvedServerTick, ctx.sceneRequestedServerTick),
    ctx.sceneResolvedServerTick, ctx.relayEyeStats);
  ctx.sceneRelayEye = relayEye;
  float forward[3] = {0.0f, 0.0f, 0.0f};
  tf2::native::demoViewForward(angles[0], angles[1], forward);
  const float eye[3] = {
    origin[0] - forward[0] * kSpectatorBackUnits,
    origin[1] - forward[1] * kSpectatorBackUnits,
    origin[2] + relayEye.offsetZ - forward[2] * kSpectatorBackUnits
  };
  for (const float value : eye) {
    if (!std::isfinite(value)) return false;
  }
  renderer.setObserverDemoViewWorld(eye[0], eye[1], eye[2], angles[0], angles[1]);
  // T79: hand the pose back so the frame's trace line can name the lens the
  // frame is actually drawn with. Callers that only want the side effects pass
  // nullptr.
  if (outEye != nullptr) {
    outEye[0] = eye[0];
    outEye[1] = eye[1];
    outEye[2] = eye[2];
  }
  if (outAngles != nullptr) {
    outAngles[0] = angles[0];
    outAngles[1] = angles[1];
  }
  // The camera is inside this player's head, so their body must not be submitted.
  // The pre-filter block already decided the same thing for this frame; this keeps
  // the member truthful for later draws, and the diagnostic arm has to win here too
  // or --world-show-own-body would hide the body one frame later.
  ctx.hiddenEntity = ctx.worldShowOwnBody ? -1 : targetIndex;
  const float dx = eye[0] - ctx.lastEye[0];
  const float dy = eye[1] - ctx.lastEye[1];
  const float dz = eye[2] - ctx.lastEye[2];
  if (!ctx.eyePrinted || dx * dx + dy * dy + dz * dz > 1024.0f) {
    ctx.lastEye[0] = eye[0];
    ctx.lastEye[1] = eye[1];
    ctx.lastEye[2] = eye[2];
    ctx.eyePrinted = true;
    // N12-B appends the height provenance to the SAME line rather than starting a
    // second one: "the camera is at 585.7" and "585.7 is origin+45.0000 read from
    // this player's own m_vecViewOffset[2]" have to be readable as one fact, and
    // the fields the gates parse (target=) stay in the same place.
    //
    // offsetAge is measured in the SERVER tick space: ctx.sceneResolvedServerTick
    // is the tick queryEntitySnapshotAtOrBeforeTick resolved to, and offsetTick
    // is the server tick that property was last written on the wire. Their
    // difference is "how old was the height I just used", which is exactly the
    // question a crouch-stand flick raises and the oracle's prop_tick column
    // cannot answer on its own (different tick space).
    const std::int32_t offsetBaseTick = ctx.sceneRelayEye.offsetTick > ctx.sceneResolvedServerTick
      ? ctx.sceneRequestedServerTick : ctx.sceneResolvedServerTick;
    const std::int32_t offsetAge =
      (offsetBaseTick >= 0 && ctx.sceneRelayEye.offsetTick >= 0)
        ? offsetBaseTick - ctx.sceneRelayEye.offsetTick
        : -1;
    ctx.traceFmt("spectate: camera relay target=%d eye=%.1f,%.1f,%.1f pitch=%.2f yaw=%.2f behind=%.0f offsetZ=%.4f offsetSrc=%s offsetTick=%d offsetAge=%d life=%d obs=%d reason=%s",
      static_cast<int>(targetIndex), eye[0], eye[1], eye[2], angles[0],
      angles[1], kSpectatorBackUnits, ctx.sceneRelayEye.offsetZ,
      ctx.sceneRelayEye.source, static_cast<int>(ctx.sceneRelayEye.offsetTick),
      static_cast<int>(offsetAge), static_cast<int>(ctx.sceneRelayEye.lifeState),
      static_cast<int>(ctx.sceneRelayEye.observerMode), ctx.sceneRelayEye.reason);
    // N12-C step 2: the line above keeps its exact shape (the gate parses
    // target= and the B-series acceptance reads its offset fields), so which tick
    // the eye really came from is published on this new one, printed on the same
    // throttled cadence: "src=camera rowTick=REQ" is the claim that the eye is the
    // recording's own eye at exactly this scene tick.
    //
    // Every row field here describes the row the LOOKUP found, never the accepted
    // one: when a row exists but is rejected (the STV case -- the row names the
    // recording's own observer while the relay follows a player), the fact worth
    // recording is "a row was there at this tick, and here is whose it was".
    // Printing the accepted row's values instead renders that case as
    // rowTick=-1 camEntity=-1 -- indistinguishable from "no row at all", which is
    // the opposite of what happened.
    const tf2::native::CameraTickSample* const cameraCandidate = cameraLookup.sample;
    const std::int32_t rowAge =
      (cameraLookup.requestedTick >= 0 && cameraLookup.rowTick >= 0)
        ? cameraLookup.requestedTick - cameraLookup.rowTick : -1;
    ctx.traceFmt("spectate: camera row src=%s reqTick=%d rowTick=%d rowAge=%d backfill=%d flags=%u camEntity=%d target=%d used=%d miss=%s reject=%s",
      ctx.sceneRelayEye.rowSource, static_cast<int>(cameraLookup.requestedTick),
      static_cast<int>(cameraLookup.rowTick), static_cast<int>(rowAge),
      cameraLookup.backfilled ? 1 : 0,
      static_cast<unsigned>(cameraCandidate != nullptr ? cameraCandidate->flags : 0u),
      static_cast<int>(cameraCandidate != nullptr ? cameraCandidate->entityIndex : -1),
      static_cast<int>(targetIndex), cameraRow != nullptr ? 1 : 0, cameraLookup.miss,
      ctx.sceneRelayEye.rowReject);
  }
  (void)focus;  // kept for the caller's symmetry; the eye is derived from the row
  return true;
}

// T66: one director for the whole run, so the handover clock and the hidden-body
// list survive across frames. g_spectateManualTarget is the --spectate-target
// value waiting to be applied; the frame that applies it clears it, because a
// pick that re-applied every frame could never be told apart from a director pick.

}  // namespace tf2::native::camera_eye
