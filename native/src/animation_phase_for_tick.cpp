#include "animation_phase_for_tick.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace tf2::native {

namespace {

constexpr float kDefaultRunSpeed = 300.0f;  // [DA] view.rs:4943-4952 default

TickPhaseInput toTickPhaseInput(const PhaseTickInput& input) {
  TickPhaseInput out;
  out.tick = input.tick;
  out.firstTick = input.firstTick;
  out.stance = input.stance;
  out.travelled = input.travelled;
  out.secondsSinceFirst = (input.tickRate > 0.0f)
    ? (static_cast<double>(input.tick) - static_cast<double>(input.firstTick))
        / static_cast<double>(input.tickRate)
    : 0.0;
  out.airSeconds = input.airSeconds;
  out.clipLengthSeconds = input.clipLengthSeconds;
  out.runSpeed = input.runSpeed;
  out.slot = input.slot;
  out.looping = input.looping;
  return out;
}

} // namespace

const char* skinnedEntityKindName(SkinnedEntityKind kind) {
  switch (kind) {
    case SkinnedEntityKind::Player: return "player";
    case SkinnedEntityKind::Prop: return "prop";
    case SkinnedEntityKind::Vehicle: return "vehicle";
    case SkinnedEntityKind::Other: return "other";
  }
  return "unknown";
}

SkinnedEntityKind skinnedEntityKindForClass(const std::string& className) {
  // Prefix, not exact match: the existing player mask has always covered the
  // CTFPlayer family this way, and changing it here would move a registered
  // pin for a reason D-26 does not own. A CTFPlayerResource has no origin and
  // therefore never reaches a track.
  if (className.rfind("CTFPlayer", 0) == 0) return SkinnedEntityKind::Player;
  // A vehicle is checked first: CPropVehicleDriveable matches a prop needle
  // too, but its phase speed comes from the driveable clip, not a prop clip.
  if (className.find("Vehicle") != std::string::npos) return SkinnedEntityKind::Vehicle;
  // The animating model families measured in this corpus' server class table
  // (evidence/animation-availability/oracle-all-classes.txt). Substring rules
  // are documented rather than inferred: "Anim" covers CBaseAnimating*,
  // "Dynamic" CDynamicProp*, "Physics" CPhysicsProp*, "Prop" the breakable /
  // door / ragdoll / taunt families, "Object" CBaseObject* and CObject*,
  // "Sentry"/"Dispenser" the buildables, "Item" the pickup/taunt props.
  static const char* const kSkinnedNeedles[] = {
    "Anim", "Dynamic", "Physics", "Prop", "Ragdoll", "Taunt",
    "Object", "Sentry", "Dispenser", "Item",
  };
  for (const char* needle : kSkinnedNeedles) {
    if (className.find(needle) != std::string::npos) return SkinnedEntityKind::Prop;
  }
  return SkinnedEntityKind::Other;
}

bool isSkinnedEntityClass(const std::string& className) {
  return skinnedEntityKindForClass(className) != SkinnedEntityKind::Other;
}

TickPhaseStance phaseStanceForDrive(SkinnedEntityKind kind, bool moving,
                                    bool ducked, bool swimming,
                                    bool airborne, bool jumping) {
  (void)kind; // one rule for every skinned entity; the speed source differs.
  if (jumping) return TickPhaseStance::Jump;
  if (airborne) return TickPhaseStance::Air;
  if (swimming) return TickPhaseStance::Swim;
  if (moving) return ducked ? TickPhaseStance::CrouchWalk : TickPhaseStance::Run;
  return ducked ? TickPhaseStance::Crouch : TickPhaseStance::Stand;
}

TickPhaseResult phaseForTick(const PhaseTickInput& input) {
  // The time base needs a tick rate for EVERY stance, because a track whose
  // rate is unknown cannot prove its seconds are tick-derived. Refuse the
  // whole reading instead of silently using a made-up rate.
  if (!std::isfinite(input.tickRate) || input.tickRate <= 0.0f) {
    return TickPhaseResult{};
  }
  PhaseTickInput resolved = input;
  if (resolved.kind != SkinnedEntityKind::Player
      && (!std::isfinite(resolved.runSpeed) || resolved.runSpeed <= 0.0f)) {
    // A prop/vehicle clip that did not report a ground speed still has a
    // time base; 300 is the class table's own unknown-class answer.
    resolved.runSpeed = kDefaultRunSpeed;
  }
  return tickPhaseAt(toTickPhaseInput(resolved));
}

void PhaseTickTrack::configure(std::int32_t firstTick, float tickRate,
                               SkinnedEntityKind kind, int slot,
                               float maxStrideUnits) {
  firstTick_ = firstTick;
  tickRate_ = tickRate;
  kind_ = kind;
  slot_ = slot;
  maxStrideUnits_ = (std::isfinite(maxStrideUnits) && maxStrideUnits > 0.0f)
    ? maxStrideUnits : 300.0f;
  valid_ = std::isfinite(tickRate) && tickRate > 0.0f;
  hasPrev_ = false;
  prevTick_ = -1;
  prevOrigin_[0] = prevOrigin_[1] = prevOrigin_[2] = 0.0f;
  lastTravelled_ = 0.0f;
  teleports_ = 0;
  rows_.clear();
}

bool PhaseTickTrack::appendOrigin(std::int32_t tick, float x, float y, float z) {
  if (!valid_) return false;
  if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return false;
  if (tick < firstTick_) return false;
  // Change-only rows: a repeated tick is the same body state and adds no
  // distance. Keeping the first row makes the query idempotent (R5 §5.5).
  if (!rows_.empty() && tick <= rows_.back().tick) return false;

  if (!hasPrev_) {
    prevOrigin_[0] = x;
    prevOrigin_[1] = y;
    prevOrigin_[2] = z;
    prevTick_ = tick;
    hasPrev_ = true;
    lastTravelled_ = 0.0f;
    rows_.push_back(PhaseTrackRow{tick, 0.0f});
    return true;
  }

  const double dx = static_cast<double>(x) - static_cast<double>(prevOrigin_[0]);
  const double dy = static_cast<double>(y) - static_cast<double>(prevOrigin_[1]);
  const double dz = static_cast<double>(z) - static_cast<double>(prevOrigin_[2]);
  const double step = std::sqrt(dx * dx + dy * dy + dz * dz);
  if (!std::isfinite(step)) return false;

  prevOrigin_[0] = x;
  prevOrigin_[1] = y;
  prevOrigin_[2] = z;
  prevTick_ = tick;

  if (step > static_cast<double>(maxStrideUnits_)) {
    // [DA] recording.rs:1585-1600 / R5 §5.5: a jump this long is a respawn
    // or a teleport, not travel. The row is still tick-indexed (a later query
    // needs to land on it) but the jump distance is NOT added.
    ++teleports_;
    rows_.push_back(PhaseTrackRow{tick, lastTravelled_});
    return true;
  }
  lastTravelled_ = static_cast<float>(
    static_cast<double>(lastTravelled_) + step);
  rows_.push_back(PhaseTrackRow{tick, lastTravelled_});
  return true;
}

bool PhaseTickTrack::appendTravelled(std::int32_t tick, float travelled) {
  if (!valid_) return false;
  if (!std::isfinite(travelled)) return false;
  if (tick < firstTick_) return false;
  if (!rows_.empty() && tick <= rows_.back().tick) return false;
  // The sink's first row is a measured zero (it establishes the body's
  // baseline), so a negative reading can only be a caller error. Refuse it
  // instead of letting a backwards phase enter the table.
  if (travelled < 0.0f) return false;
  lastTravelled_ = travelled;
  rows_.push_back(PhaseTrackRow{tick, travelled});
  return true;
}

float PhaseTickTrack::travelledAt(std::int32_t tick) const {
  if (rows_.empty()) return 0.0f;
  if (tick <= rows_.front().tick) return rows_.front().travelled;
  if (tick >= rows_.back().tick) return rows_.back().travelled;

  // First row with rows[i].tick >= tick; the row before it is the bracket's
  // left end. Rows are strictly increasing by construction.
  std::size_t low = 0;
  std::size_t high = rows_.size() - 1;
  while (low < high) {
    const std::size_t mid = low + (high - low) / 2;
    if (rows_[mid].tick < tick) low = mid + 1; else high = mid;
  }
  const PhaseTrackRow& after = rows_[low];
  if (after.tick == tick) return after.travelled;
  const PhaseTrackRow& before = rows_[low - 1];
  const std::int32_t span = after.tick - before.tick;
  if (span <= 0) return before.travelled;
  const double fraction = static_cast<double>(tick - before.tick)
    / static_cast<double>(span);
  const double blended = static_cast<double>(before.travelled)
    + (static_cast<double>(after.travelled)
       - static_cast<double>(before.travelled)) * fraction;
  if (!std::isfinite(blended)) return before.travelled;
  return static_cast<float>(blended);
}

PhaseTickInput PhaseTickTrack::inputAt(std::int32_t tick,
                                       TickPhaseStance stance,
                                       float clipLengthSeconds,
                                       float runSpeed,
                                       double airSeconds,
                                       bool looping) const {
  PhaseTickInput input;
  input.kind = kind_;
  input.tick = tick;
  input.firstTick = firstTick_;
  input.tickRate = tickRate_;
  input.stance = stance;
  input.travelled = static_cast<double>(travelledAt(tick));
  input.airSeconds = airSeconds;
  input.clipLengthSeconds = clipLengthSeconds;
  input.runSpeed = runSpeed;
  input.slot = slot_;
  input.looping = looping;
  return input;
}

TickPhaseResult PhaseTickTrack::phaseAt(std::int32_t tick,
                                        TickPhaseStance stance,
                                        float clipLengthSeconds,
                                        float runSpeed,
                                        double airSeconds,
                                        bool looping) const {
  return phaseForTick(inputAt(tick, stance, clipLengthSeconds, runSpeed,
                              airSeconds, looping));
}

} // namespace tf2::native
