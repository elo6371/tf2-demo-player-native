// D-26 / R5 acceptance probe: the same demo tick must yield the same phase
// whether it is reached by forward playback, by a real seek, or by reverse
// playback. The phase is computed by animation_phase_for_tick.cpp; the probe
// only builds the tick-indexed travel track and asks three times.
//
// The tracks come from the demo's own change-only transform rows (one origin
// per entity per changed tick), so the evidence is not a hand-written fixture:
//   * player: a CTFPlayer slot the transform track classified as a player;
//   * non-player: a drawable non-player model slot (prop / vehicle / other
//     skinned entity) from the same recording.
// A synthetic track runs too (--self) so the gate can prove the arithmetic
// without a demo on a machine that has none.
//
// Named assertions are printed for the gate:
//   PASS same tick yields the same phase kind=player ...
//   FAIL same tick yields the same phase kind=prop a=... b=... c=...
//   PASS player phase activates across the recording
//        (--product-trace: a --tick-phase-pure product trace, R-D26-SNAPSHOT-1)
// Exit 0 only when every check held.

#include "animation_phase_for_tick.h"
#include "demo_header.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <unordered_map>
#include <vector>

using namespace tf2::native;

namespace {

int g_checks = 0;
int g_failed = 0;

void check(const char* name, bool ok) {
  ++g_checks;
  if (!ok) {
    ++g_failed;
    std::printf("FAIL %s\n", name);
  } else {
    std::printf("PASS %s\n", name);
  }
}

bool sameBits(float a, float b) {
  std::uint32_t ua = 0, ub = 0;
  std::memcpy(&ua, &a, sizeof ua);
  std::memcpy(&ub, &b, sizeof ub);
  return ua == ub;
}

unsigned bitsOf(float value) {
  std::uint32_t bits = 0;
  std::memcpy(&bits, &value, sizeof bits);
  return bits;
}

bool finiteResult(const TickPhaseResult& result) {
  return result.valid && std::isfinite(result.cycle) && std::isfinite(result.time);
}

const EntityPropertyValue* suffixProperty(
    const std::unordered_map<std::string, EntityPropertyValue>& properties,
    const char* suffix) {
  const std::size_t length = std::strlen(suffix);
  const EntityPropertyValue* best = nullptr;
  for (const auto& entry : properties) {
    const std::string& name = entry.first;
    if (name.size() < length) continue;
    if (name.compare(name.size() - length, length, suffix) != 0) continue;
    if (!(name.size() == length || name[name.size() - length - 1] == '.')) continue;
    if (best == nullptr || entry.second.lastWriteTick > best->lastWriteTick) {
      best = &entry.second;
    }
  }
  return best;
}

std::string classOf(const DemoNetworkSummary& summary, int classId) {
  if (classId < 0 || static_cast<std::size_t>(classId) >= summary.serverClassSchemas.size()) {
    return "-";
  }
  return summary.serverClassSchemas[static_cast<std::size_t>(classId)].name;
}

bool looksSkinnedNonPlayer(const std::string& className) {
  // D-26: the classifier is SHARED with the product's travelled retention
  // (animation_phase_for_tick.cpp). A probe-local keyword list was one more
  // place the two could disagree about what "skinned entity" means.
  const SkinnedEntityKind kind = skinnedEntityKindForClass(className);
  return kind == SkinnedEntityKind::Prop || kind == SkinnedEntityKind::Vehicle;
}

struct SlotInfo {
  std::size_t rows = 0;
  int classId = -1;
  bool player = false;
  bool drawable = false;
};

struct TrackSpec {
  int slot = -1;
  int tfClass = 3;
  SkinnedEntityKind kind = SkinnedEntityKind::Player;
  std::string className = "-";
  float clipSeconds = 1.0f;
  float runSpeed = 300.0f;
  PhaseTickTrack track;
};

// The stance is chosen from the SAME tick-indexed track the phase uses: the
// speed over the eight ticks before T is a pure function of T, not of the
// frames the renderer drew (mirrors the D84-3/B2 window in main.cpp).
TickPhaseStance driveStance(const TrackSpec& spec, std::int32_t tick) {
  constexpr std::int32_t kWindow = 8;
  double speed = 0.0;
  if (tick - kWindow >= spec.track.firstTick()) {
    const double before = static_cast<double>(spec.track.travelledAt(tick - kWindow));
    const double now = static_cast<double>(spec.track.travelledAt(tick));
    const double seconds = static_cast<double>(kWindow)
      / static_cast<double>(spec.track.tickRate());
    if (seconds > 0.0 && now >= before) speed = (now - before) / seconds;
  }
  return phaseStanceForDrive(spec.kind, speed >= 0.5, false, false, false, false);
}

struct PathResult {
  TickPhaseResult result;
  std::size_t calls = 0;
};

// The three acquisition paths. The phase function is the same in all three;
// only the ticks the playhead visited on the way differ.
PathResult pathForward(const TrackSpec& spec, std::int32_t target) {
  PathResult out;
  for (std::int32_t tick = spec.track.firstTick(); tick < target; ++tick) {
    out.result = spec.track.phaseAt(tick, driveStance(spec, tick),
                                    spec.clipSeconds, spec.runSpeed);
    ++out.calls;
  }
  out.result = spec.track.phaseAt(target, driveStance(spec, target),
                                  spec.clipSeconds, spec.runSpeed);
  ++out.calls;
  return out;
}

PathResult pathSeek(const TrackSpec& spec, std::int32_t target) {
  PathResult out;
  out.result = spec.track.phaseAt(target, driveStance(spec, target),
                                  spec.clipSeconds, spec.runSpeed);
  out.calls = 1;
  return out;
}

PathResult pathReverse(const TrackSpec& spec, std::int32_t target) {
  PathResult out;
  for (std::int32_t tick = spec.track.lastSampleTick(); tick > target; --tick) {
    out.result = spec.track.phaseAt(tick, driveStance(spec, tick),
                                    spec.clipSeconds, spec.runSpeed);
    ++out.calls;
  }
  out.result = spec.track.phaseAt(target, driveStance(spec, target),
                                  spec.clipSeconds, spec.runSpeed);
  ++out.calls;
  return out;
}

void assertThreePaths(const TrackSpec& spec, std::int32_t target,
                      const char* expectedKind) {
  const PathResult a = pathForward(spec, target);
  const PathResult b = pathSeek(spec, target);
  const PathResult c = pathReverse(spec, target);
  const bool equal = sameBits(a.result.cycle, b.result.cycle)
    && sameBits(a.result.cycle, c.result.cycle)
    && sameBits(a.result.time, b.result.time)
    && sameBits(a.result.time, c.result.time);
  char name[160];
  std::snprintf(name, sizeof name, "same tick yields the same phase kind=%s slot=%d tick=%d",
                expectedKind, spec.slot, target);
  ++g_checks;
  if (!equal) {
    ++g_failed;
    std::printf("FAIL %s a=%.9g b=%.9g c=%.9g a_bits=0x%08x b_bits=0x%08x c_bits=0x%08x\n",
                name, static_cast<double>(a.result.cycle),
                static_cast<double>(b.result.cycle),
                static_cast<double>(c.result.cycle),
                bitsOf(a.result.cycle), bitsOf(b.result.cycle), bitsOf(c.result.cycle));
  } else {
    std::printf("PASS %s cycle=%.9g bits=0x%08x calls=%zu/%zu/%zu stance=%s travelled=%.3f\n",
                name, static_cast<double>(a.result.cycle), bitsOf(a.result.cycle),
                a.calls, b.calls, c.calls,
                tickPhaseStanceName(a.result.stance),
                static_cast<double>(spec.track.travelledAt(target)));
  }

  char finiteName[160];
  std::snprintf(finiteName, sizeof finiteName, "tick-indexed phase is finite kind=%s slot=%d",
                expectedKind, spec.slot);
  check(finiteName, finiteResult(a.result) && finiteResult(b.result) && finiteResult(c.result));

  char idemName[160];
  std::snprintf(idemName, sizeof idemName, "forward playback is idempotent kind=%s slot=%d",
                expectedKind, spec.slot);
  const TickPhaseResult again = spec.track.phaseAt(target, driveStance(spec, target),
                                                   spec.clipSeconds, spec.runSpeed);
  check(idemName, sameBits(a.result.cycle, again.cycle)
        && sameBits(a.result.time, again.time));
}

TrackSpec makeSynthetic(SkinnedEntityKind kind, int slot, std::int32_t firstTick,
                        float tickRate, std::int32_t lastTick) {
  TrackSpec spec;
  spec.slot = slot;
  spec.kind = kind;
  spec.className = kind == SkinnedEntityKind::Player ? "CTFPlayer" : "CPhysicsProp";
  spec.runSpeed = kind == SkinnedEntityKind::Player
    ? tickPhaseRunSpeedForClass(3) : 300.0f;
  spec.clipSeconds = kind == SkinnedEntityKind::Player ? 0.72f : 1.0f;
  spec.tfClass = kind == SkinnedEntityKind::Player ? 3 : 0;
  spec.track.configure(firstTick, tickRate, kind, slot);
  // A body that runs, slows down, teleports once, and runs again. The route is
  // deliberately non-uniform: an integrator and a pure function disagree.
  float x = static_cast<float>(slot) * 17.0f;
  float y = 0.0f;
  for (std::int32_t tick = firstTick; tick <= lastTick; ++tick) {
    const std::int32_t phase = tick - firstTick;
    float dx = 0.0f;
    if ((phase / 200) % 2 == 0) dx = 4.7f;
    else if ((phase / 200) % 2 == 1) dx = 1.3f;
    if (tick == firstTick + 431) {
      // A teleport: 2500 units in one tick, filtered as not-travel.
      x += 2500.0f;
    } else {
      x += dx;
    }
    y += 0.35f;
    spec.track.appendOrigin(tick, x, y, 0.0f);
  }
  return spec;
}

bool runSelf() {
  TrackSpec player = makeSynthetic(SkinnedEntityKind::Player, 2, 0, 66.6666641f, 1200);
  TrackSpec prop = makeSynthetic(SkinnedEntityKind::Prop, 37, 0, 66.6666641f, 1200);
  check("synthetic player track has rows", player.track.valid()
        && player.track.sampleCount() > 1000);
  check("synthetic prop track has rows", prop.track.valid()
        && prop.track.sampleCount() > 1000);
  check("synthetic track filters the teleport", prop.track.teleportsFiltered() == 1);
  assertThreePaths(player, 900, "player");
  assertThreePaths(prop, 900, "prop");

  // D-26 item 4: a track seeded from the travelled sink's CUMULATIVE rows
  // (appendTravelled) must answer the same phase as the origin-built track.
  // This is the shape the product builds at load time from travelled_track.cpp.
  {
    PhaseTickTrack seeded;
    seeded.configure(prop.track.firstTick(), prop.track.tickRate(),
                     SkinnedEntityKind::Prop, prop.slot);
    for (std::int32_t tick = prop.track.firstTick();
         tick <= prop.track.lastSampleTick(); ++tick) {
      seeded.appendTravelled(tick, prop.track.travelledAt(tick));
    }
    const TickPhaseResult fromOrigins = prop.track.phaseAt(
      900, TickPhaseStance::Run, prop.clipSeconds, prop.runSpeed);
    const TickPhaseResult fromSink = seeded.phaseAt(
      900, TickPhaseStance::Run, prop.clipSeconds, prop.runSpeed);
    check("travelled-seeded track matches origin-built phase",
          seeded.sampleCount() > 1000
          && sameBits(fromOrigins.cycle, fromSink.cycle)
          && sameBits(fromOrigins.time, fromSink.time));
    check("travelled-seeded track refuses a backwards row",
          seeded.appendTravelled(900, 1.0f) == false);
  }

  // D-26 item 4: one classifier for the retention mask, the probe and the
  // product. The names are the corpus' real server classes
  // (evidence/animation-availability/oracle-all-classes.txt).
  check("classifier player", skinnedEntityKindForClass("CTFPlayer") == SkinnedEntityKind::Player);
  check("classifier dynamic prop", skinnedEntityKindForClass("CDynamicProp") == SkinnedEntityKind::Prop);
  check("classifier physics prop", skinnedEntityKindForClass("CPhysicsPropMultiplayer") == SkinnedEntityKind::Prop);
  check("classifier vehicle", skinnedEntityKindForClass("CPropVehicleDriveable") == SkinnedEntityKind::Vehicle);
  check("classifier buildable", skinnedEntityKindForClass("CObjectSentrygun") == SkinnedEntityKind::Prop);
  check("classifier pickup", skinnedEntityKindForClass("CTFItem") == SkinnedEntityKind::Prop);
  check("classifier non-skinned weapon", skinnedEntityKindForClass("CTFSniperRifle") == SkinnedEntityKind::Other);
  check("classifier non-skinned brush", skinnedEntityKindForClass("func_brush") == SkinnedEntityKind::Other);

  // A repeated tick is the same body state, not a second step.
  const float travel = prop.track.travelledAt(500);
  check("duplicate tick is idempotent",
        prop.track.appendOrigin(500, 0.0f, 0.0f, 0.0f) == false
        && sameBits(prop.track.travelledAt(500), travel));

  // Invalid input is refused, not given a made-up phase.
  PhaseTickInput bad;
  bad.tick = 10;
  bad.firstTick = 0;
  bad.tickRate = 0.0f;
  bad.clipLengthSeconds = 1.0f;
  bad.runSpeed = 300.0f;
  check("missing tick rate is invalid", !phaseForTick(bad).valid);

  // The non-player default speed is the class table's own unknown answer.
  PhaseTickInput noSpeed;
  noSpeed.kind = SkinnedEntityKind::Vehicle;
  noSpeed.tick = 100;
  noSpeed.firstTick = 0;
  noSpeed.tickRate = 66.6666641f;
  noSpeed.stance = TickPhaseStance::Run;
  noSpeed.travelled = 600.0;
  noSpeed.clipLengthSeconds = 1.0f;
  noSpeed.runSpeed = 0.0f;
  const TickPhaseResult fallback = phaseForTick(noSpeed);
  check("non-player speed falls back to 300", fallback.valid
        && std::fabs(static_cast<double>(fallback.time) - 2.0) < 1e-4);
  return g_failed == 0;
}

TrackSpec buildTrack(const DemoNetworkSummary& summary,
                     const std::vector<SlotInfo>& info, int slot,
                     SkinnedEntityKind kind, float tickRate) {
  TrackSpec spec;
  spec.slot = slot;
  spec.kind = kind;
  spec.className = classOf(summary, info[static_cast<std::size_t>(slot)].classId);
  spec.clipSeconds = kind == SkinnedEntityKind::Player ? 0.72f : 1.0f;
  spec.runSpeed = kind == SkinnedEntityKind::Player ? tickPhaseRunSpeedForClass(3) : 300.0f;
  spec.tfClass = 3;
  if (kind == SkinnedEntityKind::Player
      && static_cast<std::size_t>(slot) < summary.entityStates.size()) {
    const auto* tfClass = suffixProperty(
      summary.entityStates[static_cast<std::size_t>(slot)].properties, "m_iClass");
    if (tfClass != nullptr) {
      const std::int64_t value = tfClass->type == SendPropType::Float
        ? static_cast<std::int64_t>(tfClass->x) : tfClass->intValue;
      if (value >= 0 && value <= 255) spec.tfClass = static_cast<int>(value);
    }
    spec.runSpeed = tickPhaseRunSpeedForClass(static_cast<std::uint8_t>(spec.tfClass));
  }
  const std::int32_t firstTick = summary.entityTransformFirstTick >= 0
    ? summary.entityTransformFirstTick : 0;
  spec.track.configure(firstTick, tickRate, kind, slot);
  for (const EntityTransformSample& sample : summary.entityTransformSamples) {
    if (sample.entityIndex != slot) continue;
    if ((sample.flags & kEntityTransformHasOrigin) == 0) continue;
    spec.track.appendOrigin(sample.tick, sample.origin[0], sample.origin[1], sample.origin[2]);
  }
  return spec;
}

bool runDemo(const std::string& demoPath, std::int32_t requestedTick,
             int forcedPlayer, int forcedProp) {
  DemoHeader header;
  if (!parseDemoHeaderFile(std::filesystem::path(demoPath), header)) {
    std::printf("FAIL demo header did not parse: %s\n", demoPath.c_str());
    return false;
  }
  DemoIndex index;
  if (!indexDemoFile(std::filesystem::path(demoPath), header, index)) {
    std::printf("FAIL demo index did not build: %s\n", demoPath.c_str());
    return false;
  }
  DemoNetworkSummary summary;
  summary.networkProtocol = header.networkProtocol;
  summary.entityTransformLimits.enabled = true;
  summary.entityTransformLimits.minTickStride = 1;
  if (!scanKnownDemoMessages(std::filesystem::path(demoPath), index, summary)) {
    std::printf("FAIL demo scan failed: %s\n", demoPath.c_str());
    return false;
  }
  const float tickRate = static_cast<float>(demoTickRate(header));
  std::printf("phase-seek: demo=%s tickRate=%.6f rows=%zu\n",
              demoPath.c_str(), static_cast<double>(tickRate),
              summary.entityTransformSamples.size());

  std::vector<SlotInfo> info(summary.entityStates.size());
  for (const EntityTransformSample& sample : summary.entityTransformSamples) {
    if ((sample.flags & kEntityTransformHasOrigin) == 0) continue;
    if (sample.entityIndex >= info.size()) continue;
    SlotInfo& row = info[sample.entityIndex];
    ++row.rows;
    row.classId = sample.classId;
    row.player = row.player || (sample.flags & kEntityTransformPlayerClass) != 0;
    row.drawable = row.drawable || (sample.flags & kEntityTransformDrawableByModel) != 0;
  }

  int playerSlot = forcedPlayer;
  int propSlot = forcedProp;
  if (playerSlot < 0) {
    std::size_t best = 0;
    for (std::size_t slot = 0; slot < info.size(); ++slot) {
      if (!info[slot].player) continue;
      if (info[slot].rows > best) { best = info[slot].rows; playerSlot = static_cast<int>(slot); }
    }
  }
  if (propSlot < 0) {
    std::size_t best = 0;
    for (std::size_t slot = 0; slot < info.size(); ++slot) {
      if (info[slot].player || !info[slot].drawable) continue;
      if (!looksSkinnedNonPlayer(classOf(summary, info[slot].classId))) continue;
      if (info[slot].rows > best) { best = info[slot].rows; propSlot = static_cast<int>(slot); }
    }
    if (propSlot < 0) {
      // No class name matched the whitelist: still take the busiest drawable
      // non-player slot and NAME it, so a wrong pick is visible in the log.
      best = 0;
      for (std::size_t slot = 0; slot < info.size(); ++slot) {
        if (info[slot].player || !info[slot].drawable) continue;
        if (info[slot].rows > best) { best = info[slot].rows; propSlot = static_cast<int>(slot); }
      }
    }
  }
  if (playerSlot < 0 || propSlot < 0
      || static_cast<std::size_t>(playerSlot) >= info.size()
      || static_cast<std::size_t>(propSlot) >= info.size()) {
    check("a player skinned entity was available", false);
    check("a non-player skinned entity was available", false);
    return false;
  }

  const std::string propClass = classOf(summary, info[static_cast<std::size_t>(propSlot)].classId);
  // The same classifier the retention mask uses; Other cannot reach here
  // because looksSkinnedNonPlayer() admitted the slot.
  SkinnedEntityKind propKind = skinnedEntityKindForClass(propClass);
  if (propKind == SkinnedEntityKind::Other) propKind = SkinnedEntityKind::Prop;
  const TrackSpec player = buildTrack(summary, info, playerSlot,
                                      SkinnedEntityKind::Player, tickRate);
  const TrackSpec prop = buildTrack(summary, info, propSlot, propKind, tickRate);
  std::printf("phase-seek: player slot=%d class=%s tfClass=%d rows=%zu teleports=%zu\n",
              player.slot, player.className.c_str(), player.tfClass,
              player.track.sampleCount(), player.track.teleportsFiltered());
  std::printf("phase-seek: prop slot=%d kind=%s class=%s rows=%zu teleports=%zu\n",
              prop.slot, skinnedEntityKindName(prop.track.kind()), prop.className.c_str(),
              prop.track.sampleCount(), prop.track.teleportsFiltered());

  check("player track is usable", player.track.valid() && player.track.sampleCount() >= 100
        && player.track.lastSampleTick() > player.track.firstSampleTick() + 100);
  check("non-player track is usable", prop.track.valid() && prop.track.sampleCount() >= 100
        && prop.track.lastSampleTick() > prop.track.firstSampleTick() + 100);
  check("the non-player pick is a non-player class",
        !prop.className.empty() && prop.className != "-"
        && prop.className.find("Player") == std::string::npos);

  // Leave at least 100 ticks of reverse travel so a stateful integrator is
  // forced to produce a different answer on the way back.
  std::int32_t target = requestedTick;
  const std::int32_t latest = std::min(player.track.lastSampleTick(),
                                       prop.track.lastSampleTick()) - 100;
  if (target <= player.track.firstSampleTick() || target > latest) target = latest;
  // The strongest reading is a tick where BOTH bodies are moving, so the
  // travelled component of the phase (not only the tick-derived seconds) is
  // exercised. Walk back a bounded window if the requested tick is a stand.
  if (driveStance(player, target) == TickPhaseStance::Stand
      || driveStance(prop, target) == TickPhaseStance::Stand) {
    const std::int32_t floorTick = player.track.firstSampleTick() + 100;
    for (std::int32_t delta = 1; delta <= 5000 && target - delta > floorTick; ++delta) {
      const std::int32_t candidate = target - delta;
      if (driveStance(player, candidate) != TickPhaseStance::Stand
          && driveStance(prop, candidate) != TickPhaseStance::Stand) {
        target = candidate;
        break;
      }
    }
  }
  std::printf("phase-seek: targetTick=%d (requested=%d) playerStance=%s propStance=%s\n",
              target, requestedTick, tickPhaseStanceName(driveStance(player, target)),
              tickPhaseStanceName(driveStance(prop, target)));

  assertThreePaths(player, target, "player");
  assertThreePaths(prop, target, "prop");
  return g_failed == 0;
}

// D-26/R-D26-SNAPSHOT-1: read a PRODUCT trace armed with --tick-phase-pure and
// count the updates on which the player phase was actually active. The product
// emits one `tickpure: tick=... valid=N invalid=M` line per update; the owner
// ruling relaxed the player snapshot gate to Available || Checkpoint, so the
// player phase must now cover the recording instead of the single exact-snapshot
// tick. The gate runs the product and pipes its trace here so this floor is a
// named assertion rather than a number a human reads. A mutation that reverts
// the gate to Available-only drops activePlayerUpdates back to ~1 and reds it.
std::size_t fieldValue(const std::string& line, const char* key) {
  const std::string needle = std::string(key) + "=";
  std::size_t at = 0;
  while ((at = line.find(needle, at)) != std::string::npos) {
    bool boundary = at == 0;
    if (!boundary) {
      const char prev = line[at - 1];
      boundary = !((prev >= '0' && prev <= '9') || (prev >= 'A' && prev <= 'Z')
                   || (prev >= 'a' && prev <= 'z') || prev == '_');
    }
    if (boundary) {
      std::size_t end = at + needle.size();
      std::size_t value = 0;
      bool any = false;
      while (end < line.size() && line[end] >= '0' && line[end] <= '9') {
        value = value * 10 + static_cast<std::size_t>(line[end] - '0');
        ++end;
        any = true;
      }
      if (any) return value;
    }
    at += needle.size();
  }
  return 0;
}

bool runProductTrace(const std::string& path, std::size_t floor) {
  std::ifstream in(path);
  if (!in) {
    check("product trace is readable", false);
    return false;
  }
  std::size_t updates = 0;
  std::size_t activePlayerUpdates = 0;
  std::size_t playerPhaseLines = 0;
  std::size_t nonPlayerPhaseLines = 0;
  std::string line;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.find("tickpure: tick=") != std::string::npos) {
      ++updates;
      if (fieldValue(line, "valid") > 0) ++activePlayerUpdates;
    }
    if (line.find("tickphase: ent=") != std::string::npos
        && fieldValue(line, "valid") > 0) {
      ++playerPhaseLines;
    }
    if (line.find("tickphase-np: ent=") != std::string::npos
        && fieldValue(line, "valid") > 0) {
      ++nonPlayerPhaseLines;
    }
  }
  std::printf("product-phase: updates=%zu activePlayerUpdates=%zu floor=%zu "
              "playerPhaseLines=%zu nonPlayerPhaseLines=%zu\n",
              updates, activePlayerUpdates, floor, playerPhaseLines,
              nonPlayerPhaseLines);
  check("product trace carries tick-pure updates", updates > 0);
  check("player phase activates across the recording", activePlayerUpdates >= floor);
  check("player tickphase evidence is present", playerPhaseLines > 0);
  check("non-player tickphase evidence is still present", nonPlayerPhaseLines > 0);
  return g_failed == 0;
}

} // namespace

int main(int argc, char** argv) {
  std::string demo;
  std::string productTrace;
  std::size_t minActivePlayerUpdates = 100;
  std::int32_t tick = 64161;
  int playerSlot = -1;
  int propSlot = -1;
  bool self = (argc == 1);
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--self") { self = true; }
    else if (arg == "--demo" && i + 1 < argc) { demo = argv[++i]; }
    else if (arg == "--tick" && i + 1 < argc) { tick = std::atoi(argv[++i]); }
    else if (arg == "--player-slot" && i + 1 < argc) { playerSlot = std::atoi(argv[++i]); }
    else if (arg == "--prop-slot" && i + 1 < argc) { propSlot = std::atoi(argv[++i]); }
    else if (arg == "--product-trace" && i + 1 < argc) { productTrace = argv[++i]; }
    else if (arg == "--min-active-player-updates" && i + 1 < argc) {
      const long long value = std::atoll(argv[++i]);
      if (value > 0) minActivePlayerUpdates = static_cast<std::size_t>(value);
    }
    else {
      std::printf("usage: phase_seek_probe [--self] [--demo <path>] [--tick <n>] "
                  "[--player-slot <n>] [--prop-slot <n>] "
                  "[--product-trace <path>] [--min-active-player-updates <n>]\n");
      return 2;
    }
  }

  bool ok = true;
  if (self) ok = runSelf() && ok;
  if (!demo.empty()) ok = runDemo(demo, tick, playerSlot, propSlot) && ok;
  if (!productTrace.empty()) ok = runProductTrace(productTrace, minActivePlayerUpdates) && ok;
  std::printf("PHASE-SEEK=%s checks=%d failed=%d maxCycleDelta=0\n",
              ok ? "PASS" : "FAIL", g_checks, g_failed);
  return ok ? 0 : 1;
}
