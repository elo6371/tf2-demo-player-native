// A2 (2026-11-23) + T9.1-T9.3: AuditContextGuard, 6-category competitive
// anti-cheat matrix, 0-100 confidence scoring, and 2.5s sliding-window aggregation.
#include "demo_motion_detect.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <numeric>
#include <tuple>
#include <unordered_map>

#include "collision_world.h"
#include "entity_dormant.h"

namespace tf2::native {
namespace {

constexpr std::size_t kMaxHintsPerTick = 8;
constexpr double kPi = 3.14159265358979323846;
constexpr double kRadToDeg = 180.0 / kPi;
constexpr std::uint32_t kCondTeleported = 1u << 6;
constexpr std::uint32_t kCondTaunting = 1u << 7;
constexpr std::uint32_t kCondStunned = 1u << 15;
constexpr std::uint32_t kCondShieldCharge = 1u << 17;
constexpr std::uint32_t kCondBlastJumping = 1u << (81 - 64);  // condEx2 bit 17
constexpr std::uint32_t kFlOnGround = 1u << 0;
constexpr std::uint32_t kFlInWater = 1u << 9;

struct TeleportStep {
  std::int32_t tick = 0;
  double perTick = 0.0;
  double x = 0.0;
  double y = 0.0;
  double z = 0.0;
};

int parseEventInt(const DemoGameEvent& ev, const char* key, int fallback = -1) {
  for (const auto& kv : ev.fields) {
    if (kv.first == key) {
      char* end = nullptr;
      const long val = std::strtol(kv.second.c_str(), &end, 10);
      if (end != kv.second.c_str()) return static_cast<int>(val);
    }
  }
  return fallback;
}

std::string parseEventStr(const DemoGameEvent& ev, const char* key) {
  for (const auto& kv : ev.fields) {
    if (kv.first == key) return kv.second;
  }
  return {};
}

bool isBlastWeaponName(const std::string& weapon) {
  return weapon.find("rocket") != std::string::npos
      || weapon.find("pipe") != std::string::npos
      || weapon.find("sticky") != std::string::npos
      || weapon.find("grenade") != std::string::npos
      || weapon.find("detonator") != std::string::npos
      || weapon.find("scorch") != std::string::npos
      || weapon.find("loose_cannon") != std::string::npos
      || weapon.find("world") != std::string::npos;
}

struct HitOrKillEvent {
  std::int32_t tick = 0;
  std::int32_t attackerEntity = -1;
  std::int32_t victimEntity = -1;
  bool isKill = false;
  bool isHeadshot = false;
  int damage = 0;
};

void directionToAngles(double dx, double dy, double dz, double& pitchOut, double& yawOut) {
  const double horiz = std::sqrt(dx * dx + dy * dy);
  yawOut = std::atan2(dy, dx) * kRadToDeg;
  pitchOut = -std::atan2(dz, horiz) * kRadToDeg;
}

double angleBetweenViewAndTarget(double viewPitch, double viewYaw,
    double eyeX, double eyeY, double eyeZ,
    double tgtX, double tgtY, double tgtZ) {
  const double dx = tgtX - eyeX;
  const double dy = tgtY - eyeY;
  const double dz = tgtZ - eyeZ;
  const double distSq = dx * dx + dy * dy + dz * dz;
  if (distSq < 1e-3) return 180.0;
  double tgtPitch = 0.0;
  double tgtYaw = 0.0;
  directionToAngles(dx, dy, dz, tgtPitch, tgtYaw);
  const double dp = static_cast<double>(std::remainderf(
      static_cast<float>(tgtPitch - viewPitch), 360.0f));
  const double dyaw = static_cast<double>(std::remainderf(
      static_cast<float>(tgtYaw - viewYaw), 360.0f));
  return std::sqrt(dp * dp + dyaw * dyaw);
}

double pearsonCorrelation(const std::vector<double>& a, const std::vector<double>& b) {
  if (a.size() != b.size() || a.size() < 4) return 0.0;
  const double n = static_cast<double>(a.size());
  const double meanA = std::accumulate(a.begin(), a.end(), 0.0) / n;
  const double meanB = std::accumulate(b.begin(), b.end(), 0.0) / n;
  double num = 0.0;
  double denA = 0.0;
  double denB = 0.0;
  for (std::size_t i = 0; i < a.size(); ++i) {
    const double da = a[i] - meanA;
    const double db = b[i] - meanB;
    num += da * db;
    denA += da * da;
    denB += db * db;
  }
  const double den = std::sqrt(denA * denB);
  return den > 1e-9 ? num / den : 0.0;
}

std::string fmtTag(const char* fmt, ...) {
  char buf[128] = {};
  va_list args;
  va_start(args, fmt);
  std::vsnprintf(buf, sizeof(buf), fmt, args);
  va_end(args);
  return std::string(buf);
}

}  // namespace

const char* anomalySeverityName(AnomalySeverity severity) {
  switch (severity) {
    case AnomalySeverity::Low: return "low";
    case AnomalySeverity::Medium: return "medium";
    case AnomalySeverity::High: return "high";
  }
  return "low";
}

const char* motionAnomalyKindName(MotionAnomalyKind kind) {
  switch (kind) {
    case MotionAnomalyKind::Stall: return "stall";
    case MotionAnomalyKind::Teleport: return "teleport";
    case MotionAnomalyKind::SharpTurn: return "sharpTurn";
    case MotionAnomalyKind::RapidFire: return "rapidFire";
    case MotionAnomalyKind::OutOfBoundsPitch: return "outOfBoundsPitch";
    case MotionAnomalyKind::SilentAim: return "silentAim";
    case MotionAnomalyKind::AimLock: return "aimLock";
    case MotionAnomalyKind::Triggerbot: return "triggerbot";
    case MotionAnomalyKind::BhopWarp: return "bhopWarp";
    case MotionAnomalyKind::WallPreAim: return "wallPreAim";
    case MotionAnomalyKind::CritHack: return "critHack";
    case MotionAnomalyKind::FakeLag: return "fakeLag";
    case MotionAnomalyKind::AntiBackstab: return "antiBackstab";
    case MotionAnomalyKind::Spinbot: return "spinbot";
    case MotionAnomalyKind::MultiKill: return "multiKill";
    case MotionAnomalyKind::AirshotHit: return "airshotHit";
    case MotionAnomalyKind::AirshotKill: return "airshotKill";
    case MotionAnomalyKind::AirshotFallKill: return "airshotFallKill";
    case MotionAnomalyKind::AirshotAssistKill: return "airshotAssistKill";
    case MotionAnomalyKind::UberDrop: return "uberDrop";
    case MotionAnomalyKind::AirHeadshot: return "airHeadshot";
  }
  return "unknown";
}

// ---------------------------------------------------------------------------
// T9.1 AuditContextGuard
// ---------------------------------------------------------------------------
AuditContextGuard::AuditContextGuard(const MotionDetectThresholds& thresholds)
    : thresholds_(thresholds) {}

void AuditContextGuard::addRange(std::map<std::int32_t, std::vector<TickRange>>& target,
    std::int32_t entity, std::int32_t centerTick, AuditWhitelistReason reason) {
  const std::int32_t w = (std::max<std::int32_t>)(0, thresholds_.contextGuardWindowTicks);
  target[entity].push_back({centerTick - w, centerTick + w, reason});
}

bool AuditContextGuard::containsTick(const std::vector<TickRange>& ranges, std::int32_t tick,
    AuditWhitelistReason* reasonOut) {
  for (const auto& r : ranges) {
    if (tick >= r.first && tick <= r.last) {
      if (reasonOut != nullptr) *reasonOut = r.reason;
      return true;
    }
  }
  return false;
}

void AuditContextGuard::build(const DemoMotionCensus& census, const DemoNetworkSummary* summary) {
  globalRoundSwitches_.clear();
  moveRangesByEntity_.clear();
  viewRangesByEntity_.clear();
  blastHurtByEntity_.clear();
  teleporterExits_.clear();

  const std::int32_t w = (std::max<std::int32_t>)(0, thresholds_.contextGuardWindowTicks);

  for (const DemoMotionLifeEdge& edge : census.lifeEdges) {
    if (edge.life == 0) {
      addRange(moveRangesByEntity_, edge.entity, edge.tick, AuditWhitelistReason::Respawn);
      addRange(viewRangesByEntity_, edge.entity, edge.tick, AuditWhitelistReason::Respawn);
    } else {
      addRange(viewRangesByEntity_, edge.entity, edge.tick, AuditWhitelistReason::SpectatorOrDeathCam);
    }
  }

  for (const DemoPvsReentry& reentry : census.pvsReentries) {
    addRange(moveRangesByEntity_, reentry.entity, reentry.tick, AuditWhitelistReason::NetworkGapOrPvs);
    addRange(viewRangesByEntity_, reentry.entity, reentry.tick, AuditWhitelistReason::SpectatorOrDeathCam);
  }

  for (const DemoTeleporterExit& tp : census.teleporterExits) {
    teleporterExits_.push_back({tp.team, tp.firstTick - w, tp.lastTick + w, tp.x, tp.y, tp.z});
  }

  if (summary == nullptr) return;
  const auto eventTickToServerTick = [&](std::int32_t entryTick) -> std::int32_t {
    if (summary->firstDataEntryTick >= 0 && entryTick >= summary->firstDataEntryTick) {
      const std::size_t idx = static_cast<std::size_t>(entryTick - summary->firstDataEntryTick);
      if (idx < summary->packetServerTicks.size() && idx < summary->packetServerTickKnown.size()
          && summary->packetServerTickKnown[idx] != 0) {
        return summary->packetServerTicks[idx];
      }
    }
    if (summary->firstDataNetTick >= 0 && summary->firstDataEntryTick >= 0) {
      return entryTick + (summary->firstDataNetTick - summary->firstDataEntryTick);
    }
    return entryTick;
  };

  std::unordered_map<int, std::int32_t> userIdToEntity;
  for (const auto& ui : summary->userInfos) {
    if (ui.userId > 0 && ui.entityIndex > 0) {
      userIdToEntity[static_cast<int>(ui.userId)] = ui.entityIndex;
    }
  }
  const auto resolveEntity = [&](int userId, std::int32_t tick) -> std::int32_t {
    if (userId <= 0) return -1;
    for (const auto& sample : summary->userInfoSamples) {
      if (sample.userId == static_cast<std::uint32_t>(userId) && sample.tick <= tick) {
        return static_cast<std::int32_t>(sample.entryIndex) + 1;
      }
    }
    const auto it = userIdToEntity.find(userId);
    return it != userIdToEntity.end() ? it->second : -1;
  };

  for (const DemoGameEvent& ev : summary->gameEvents) {
    const std::int32_t evTick = eventTickToServerTick(ev.tick);
    if (ev.name == "teamplay_round_start" || ev.name == "teamplay_round_active"
        || ev.name == "teamplay_restart_round" || ev.name == "teamplay_round_win"
        || ev.name == "teamplay_round_stalemate" || ev.name == "teamplay_stalemate"
        || ev.name == "teamplay_point_captured") {
      const std::int32_t rw = (std::max<std::int32_t>)(w, 45);
      globalRoundSwitches_.push_back({evTick - rw, evTick + rw, AuditWhitelistReason::RoundSwitch});
    } else if (ev.name == "player_spawn" || ev.name == "player_team") {
      const std::int32_t ent = resolveEntity(parseEventInt(ev, "userid"), evTick);
      if (ent > 0) {
        addRange(moveRangesByEntity_, ent, evTick, AuditWhitelistReason::Respawn);
        addRange(viewRangesByEntity_, ent, evTick, AuditWhitelistReason::Respawn);
      }
    } else if (ev.name == "player_death") {
      const std::int32_t ent = resolveEntity(parseEventInt(ev, "userid"), evTick);
      if (ent > 0) {
        addRange(viewRangesByEntity_, ent, evTick, AuditWhitelistReason::SpectatorOrDeathCam);
      }
    } else if (ev.name == "player_teleported") {
      const std::int32_t ent = resolveEntity(parseEventInt(ev, "userid"), evTick);
      if (ent > 0) {
        addRange(moveRangesByEntity_, ent, evTick, AuditWhitelistReason::Teleporter);
        addRange(viewRangesByEntity_, ent, evTick, AuditWhitelistReason::Teleporter);
      }
    } else if (ev.name == "player_changeclass" || ev.name == "post_inventory_application") {
      const std::int32_t ent = resolveEntity(parseEventInt(ev, "userid"), evTick);
      if (ent > 0) {
        addRange(moveRangesByEntity_, ent, evTick, AuditWhitelistReason::ClassOrLoadout);
      }
    } else if (ev.name == "player_hurt") {
      const std::int32_t victim = resolveEntity(parseEventInt(ev, "userid"), evTick);
      const std::string weapon = parseEventStr(ev, "weapon");
      if (victim > 0 && isBlastWeaponName(weapon)) {
        addRange(blastHurtByEntity_, victim, evTick, AuditWhitelistReason::BlastJump);
      }
    }
  }
}

AuditWhitelistReason AuditContextGuard::checkMoveWhitelist(std::int32_t entity, std::int32_t tick,
    std::int32_t dtTicks, double posX, double posY, double posZ,
    double jumpUnits, double prevVx, double prevVy, double prevVz,
    double curVx, double curVy, double curVz, std::int32_t team,
    std::uint32_t cond, std::uint32_t condEx2) const {
  if (dtTicks > thresholds_.maxContinuousDtTicks) {
    return AuditWhitelistReason::NetworkGapOrPvs;
  }
  AuditWhitelistReason reason = AuditWhitelistReason::None;
  if (containsTick(globalRoundSwitches_, tick, &reason)) return reason;
  const auto it = moveRangesByEntity_.find(entity);
  if (it != moveRangesByEntity_.end() && containsTick(it->second, tick, &reason)) return reason;

  if ((cond & kCondTeleported) != 0) return AuditWhitelistReason::Teleporter;

  const double tpR2 = thresholds_.teleporterExitRadius * thresholds_.teleporterExitRadius;
  for (const auto& tp : teleporterExits_) {
    if (tick >= tp.firstTick && tick <= tp.lastTick && (team == 0 || tp.team == 0 || tp.team == team)) {
      const double dx = posX - tp.x;
      const double dy = posY - tp.y;
      const double dz = posZ - tp.z;
      if (dx * dx + dy * dy + dz * dz <= tpR2) return AuditWhitelistReason::Teleporter;
    }
  }

  const bool blastCond = (condEx2 & kCondBlastJumping) != 0 || (cond & kCondShieldCharge) != 0;
  const auto blastIt = blastHurtByEntity_.find(entity);
  const bool blastHurt = blastIt != blastHurtByEntity_.end() && containsTick(blastIt->second, tick);
  if (blastCond || blastHurt) {
    const double prevSpeed = std::sqrt(prevVx * prevVx + prevVy * prevVy + prevVz * prevVz);
    const double curSpeed = std::sqrt(curVx * curVx + curVy * curVy + curVz * curVz);
    // Blast-jump/knockback relaxes instantaneous speed ceiling unless unforced jump > 256u.
    if (jumpUnits <= thresholds_.unforcedSingleTickJumpUnits || prevSpeed > 150.0 || curSpeed > 250.0) {
      return AuditWhitelistReason::BlastJump;
    }
  }
  return AuditWhitelistReason::None;
}

AuditWhitelistReason AuditContextGuard::checkViewWhitelist(std::int32_t entity, std::int32_t tick,
    std::int32_t dtTicks, std::int32_t observerMode, std::uint32_t cond) const {
  if (dtTicks > thresholds_.maxContinuousDtTicks) return AuditWhitelistReason::NetworkGapOrPvs;
  if (observerMode != 0) return AuditWhitelistReason::SpectatorOrDeathCam;
  if ((cond & (kCondTaunting | kCondStunned | kCondTeleported)) != 0) {
    return AuditWhitelistReason::ClassOrLoadout;
  }
  AuditWhitelistReason reason = AuditWhitelistReason::None;
  if (containsTick(globalRoundSwitches_, tick, &reason)) return reason;
  const auto it = viewRangesByEntity_.find(entity);
  if (it != viewRangesByEntity_.end() && containsTick(it->second, tick, &reason)) return reason;
  return AuditWhitelistReason::None;
}

// ---------------------------------------------------------------------------
// Detection Engine (T9.1 - T9.3)
// ---------------------------------------------------------------------------
MotionDetectReport detectMotionAnomalies(const std::vector<DemoTickAuditPacketRow>& packets,
    const DemoMotionCensus& census, const MotionDetectThresholds& thresholds,
    const DemoNetworkSummary* summary, const CollisionWorld* collisionWorld) {
  MotionDetectReport report;
  report.thresholds = thresholds;

  AuditContextGuard guard(thresholds);
  guard.build(census, summary);

  const auto isHumanEntity = [&](std::int32_t entity, std::int32_t tick, std::uint32_t& userIdOut) {
    userIdOut = 0;
    if (entity <= 0) return false;
    if (summary == nullptr) return true;
    DemoUserInfoEntry identity;
    if (!findUserInfoAtTick(*summary, tick, static_cast<std::uint32_t>(entity - 1), identity)) {
      return false;
    }
    if (identity.userId == 0 || identity.fakePlayer || identity.isHltv || identity.isReplay) {
      return false;
    }
    userIdOut = identity.userId;
    return true;
  };

  // ---- stall: recording-level interruption tracked in integrity summary.
  std::int32_t prevTick = -1;
  bool open = false;
  std::int32_t openStart = 0;
  std::int32_t openEnd = 0;
  const auto closeStall = [&]() {
    if (!open) return;
    open = false;
    const std::int32_t duration = openEnd - openStart;
    if (duration < thresholds.stallMinTicks) return;
    ++report.stalls;
    if (duration > report.maxStallTicks) report.maxStallTicks = duration;
  };
  for (const DemoTickAuditPacketRow& row : packets) {
    if (row.command != 2) continue;
    ++report.dataPackets;
    if (prevTick >= 0) {
      const std::int32_t gap = row.serverTick - prevTick;
      if (gap > thresholds.stallGapTicks) {
        if (!open) {
          open = true;
          openStart = prevTick;
        }
        openEnd = row.serverTick;
      } else if (open) {
        closeStall();
      }
    }
    prevTick = row.serverTick;
  }
  closeStall();

  // ---- Index per-tick playerSamples by (entity, tick) for AuditContextGuard & detectors.
  std::map<std::int32_t, std::vector<const DemoMotionTickSample*>> samplesByEntity;
  std::vector<const DemoMotionTickSample*> flatByTick;
  flatByTick.reserve(census.playerSamples.size());
  for (const auto& s : census.playerSamples) {
    samplesByEntity[s.entity].push_back(&s);
    flatByTick.push_back(&s);
  }
  if (!std::is_sorted(flatByTick.begin(), flatByTick.end(),
      [](const DemoMotionTickSample* a, const DemoMotionTickSample* b) { return a->tick < b->tick; })) {
    std::stable_sort(flatByTick.begin(), flatByTick.end(),
        [](const DemoMotionTickSample* a, const DemoMotionTickSample* b) { return a->tick < b->tick; });
  }
  struct TickSlice { std::int32_t tick; std::uint32_t begin; std::uint32_t end; };
  std::vector<TickSlice> tickSlices;
  tickSlices.reserve(flatByTick.size() / 8u + 16u);
  for (std::uint32_t idx = 0; idx < static_cast<std::uint32_t>(flatByTick.size()); ) {
    const std::int32_t t = flatByTick[idx]->tick;
    std::uint32_t end = idx + 1u;
    while (end < static_cast<std::uint32_t>(flatByTick.size()) && flatByTick[end]->tick == t) ++end;
    tickSlices.push_back({t, idx, end});
    idx = end;
  }
  const auto findTickSlice = [&](std::int32_t tick) -> const TickSlice* {
    const auto it = std::lower_bound(tickSlices.begin(), tickSlices.end(), tick,
        [](const TickSlice& sl, std::int32_t t) { return sl.tick < t; });
    if (it == tickSlices.end() || it->tick != tick) return nullptr;
    return &(*it);
  };
  const auto findSampleAt = [&](std::int32_t entity, std::int32_t tick,
      const DemoMotionTickSample*& prevOut) -> const DemoMotionTickSample* {
    prevOut = nullptr;
    const auto it = samplesByEntity.find(entity);
    if (it == samplesByEntity.end()) return nullptr;
    const auto& vec = it->second;
    const auto found = std::lower_bound(vec.begin(), vec.end(), tick,
        [](const DemoMotionTickSample* s, std::int32_t t) { return s->tick < t; });
    if (found == vec.end() || (*found)->tick != tick) return nullptr;
    if (found != vec.begin()) prevOut = *(found - 1);
    return *found;
  };

  // ---- teleport: per-tick distance, gated by scene resets, respawns, and AuditContextGuard.
  std::map<std::int32_t, std::size_t> jumpersPerTick;
  for (const DemoMotionRate& rate : census.moveRates) {
    if (static_cast<double>(rate.perTick) <= thresholds.teleportUnitsPerTick) continue;
    ++jumpersPerTick[rate.tick];
  }
  for (const auto& entry : jumpersPerTick) {
    if (entry.second > thresholds.teleportSceneResetEntities) ++report.sceneResets;
  }

  std::map<std::int32_t, std::vector<const DemoMotionLifeEdge*>> lifeByEntity;
  for (const DemoMotionLifeEdge& edge : census.lifeEdges) {
    lifeByEntity[edge.entity].push_back(&edge);
  }
  const auto demoteRespawn = [&](std::int32_t entity, std::int32_t tick) {
    const auto found = lifeByEntity.find(entity);
    if (found == lifeByEntity.end()) return false;
    const auto& edges = found->second;
    const auto after = std::upper_bound(edges.begin(), edges.end(), tick,
        [](std::int32_t value, const DemoMotionLifeEdge* edge) { return value < edge->tick; });
    if (after == edges.begin()) return false;
    const DemoMotionLifeEdge* last = *(after - 1);
    if (last->life != 0) return true;
    if (after - 1 == edges.begin()) return false;
    const DemoMotionLifeEdge* previous = *(after - 2);
    return previous->life != 0 && tick - previous->tick <= thresholds.respawnWindowTicks;
  };

  const bool isPovDemo = summary != nullptr && !summary->sourceTv;
  const auto isPovPvsBoundaryOrAbsent = [&](std::int32_t entity, std::int32_t tick) -> bool {
    if (!isPovDemo || summary == nullptr || entity <= 0 || !summary->entityPvsSpansBuilt || tick < 0) return false;
    const auto idx = static_cast<std::size_t>(entity);
    if (idx >= summary->entityPvsSpans.size()) return false;
    const auto& spans = summary->entityPvsSpans[idx];
    if (spans.empty()) return false;
    std::size_t lo = 0;
    std::size_t hi = spans.size();
    while (lo < hi) {
      const std::size_t mid = lo + (hi - lo) / 2u;
      if (spans[mid].enterTick <= tick) lo = mid + 1u;
      else hi = mid;
    }
    if (lo == 0u) return true;
    const auto& span = spans[lo - 1u];
    if (tick < span.enterTick || tick >= span.leaveTick) return true;
    if (tick - span.enterTick <= 33) return true;
    if (span.leaveTick >= 0 && span.leaveTick - tick <= 33) return true;
    return false;
  };

  std::vector<MotionAnomaly> teleports;
  std::map<std::int32_t, std::vector<TeleportStep>> perEntity;
  for (const DemoMotionRate& rate : census.moveRates) {
    if (static_cast<double>(rate.perTick) <= thresholds.teleportUnitsPerTick) continue;
    ++report.teleportCandidates;
    const auto jumpers = jumpersPerTick.find(rate.tick);
    if (jumpers != jumpersPerTick.end() && jumpers->second > thresholds.teleportSceneResetEntities) {
      ++report.whitelistedRoundSwitches;
      continue;
    }
    if (demoteRespawn(rate.entity, rate.tick)) {
      ++report.respawnsDemoted;
      ++report.whitelistedRespawns;
      continue;
    }
    const DemoMotionTickSample* prevS = nullptr;
    const DemoMotionTickSample* curS = findSampleAt(rate.entity, rate.tick, prevS);
    if (curS == nullptr && summary != nullptr) {
      const AuditWhitelistReason wl = guard.checkMoveWhitelist(
          rate.entity, rate.tick, 1, 0.0, 0.0, 0.0, static_cast<double>(rate.perTick),
          0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0, 0u, 0u);
      if (wl != AuditWhitelistReason::None) {
        if (wl == AuditWhitelistReason::RoundSwitch) ++report.whitelistedRoundSwitches;
        else ++report.whitelistedRespawns;
        continue;
      }
      if (!census.playerSamples.empty()) {
        // Without a live player sample at this tick we cannot verify the entity was
        // an alive, non-spectating player; skip ungrounded jump candidates.
        ++report.whitelistedPvsOrGaps;
        continue;
      }
    }
    if (curS != nullptr && (curS->observerMode != 0 || curS->team == 1 || curS->life != 0
        || (prevS != nullptr && (prevS->observerMode != 0 || prevS->team == 1 || prevS->life != 0)))) {
      ++report.whitelistedRespawns;
      continue;
    }
    if (isPovPvsBoundaryOrAbsent(rate.entity, rate.tick)) {
      ++report.whitelistedPvsOrGaps;
      continue;
    }
    if (curS != nullptr) {
      const std::int32_t dt = prevS != nullptr ? (curS->tick - prevS->tick) : 1;
      if (isPovDemo && (dt > 1 || (prevS != nullptr && isPovPvsBoundaryOrAbsent(rate.entity, prevS->tick)))) {
        ++report.whitelistedPvsOrGaps;
        continue;
      }
      const double px = curS->x;
      const double py = curS->y;
      const double pz = curS->z;
      const AuditWhitelistReason wl = guard.checkMoveWhitelist(
          rate.entity, rate.tick, dt, px, py, pz, static_cast<double>(rate.perTick),
          prevS ? prevS->vx : 0.0, prevS ? prevS->vy : 0.0, prevS ? prevS->vz : 0.0,
          curS->vx, curS->vy, curS->vz, curS->team, curS->cond, curS->condEx2);
      if (wl != AuditWhitelistReason::None) {
        switch (wl) {
          case AuditWhitelistReason::Respawn:
          case AuditWhitelistReason::ClassOrLoadout:
            ++report.whitelistedRespawns;
            break;
          case AuditWhitelistReason::RoundSwitch:
            ++report.whitelistedRoundSwitches;
            break;
          case AuditWhitelistReason::Teleporter:
            ++report.whitelistedTeleports;
            break;
          case AuditWhitelistReason::NetworkGapOrPvs:
            ++report.whitelistedPvsOrGaps;
            break;
          case AuditWhitelistReason::BlastJump:
            ++report.whitelistedBlastJumps;
            break;
          default:
            break;
        }
        continue;
      }
      // Unforced single-tick jump <= 256u is not flagged as a teleport hint when
      // playerSamples provides exact velocity context.
      if (dt == 1 && static_cast<double>(rate.perTick) <= thresholds.unforcedSingleTickJumpUnits
          && (curS->condEx2 & kCondBlastJumping) != 0) {
        ++report.whitelistedBlastJumps;
        continue;
      }
    }
    TeleportStep step;
    step.tick = rate.tick;
    step.perTick = static_cast<double>(rate.perTick);
    perEntity[rate.entity].push_back(step);
  }

  const std::int32_t maxStepGap = (std::max<std::int32_t>)(1, census.rateMaxDt);
  for (auto& entitySteps : perEntity) {
    std::vector<TeleportStep>& steps = entitySteps.second;
    std::sort(steps.begin(), steps.end(), [](const TeleportStep& a, const TeleportStep& b) {
      return a.tick != b.tick ? a.tick < b.tick : a.perTick > b.perTick;
    });
    std::size_t at = 0;
    while (at < steps.size()) {
      const std::int32_t startTick = steps[at].tick;
      std::int32_t lastTick = steps[at].tick;
      double sum = steps[at].perTick;
      ++at;
      while (at < steps.size() && steps[at].tick - lastTick <= maxStepGap) {
        sum += steps[at].perTick;
        lastTick = steps[at].tick;
        ++at;
      }
      const double minTeleportSum = isPovDemo
          ? (std::max)(thresholds.teleportMinSumUnits, 512.0)
          : thresholds.teleportMinSumUnits;
      if (sum < minTeleportSum) continue;
      MotionAnomaly anomaly;
      anomaly.kind = MotionAnomalyKind::Teleport;
      anomaly.startTick = startTick;
      anomaly.endTick = lastTick;
      anomaly.durationTicks = lastTick - startTick;
      anomaly.entity = entitySteps.first;
      anomaly.metric = sum;
      anomaly.confidence = 25;
      anomaly.severity = AnomalySeverity::Low;
      anomaly.contextTag = fmtTag("[Teleport %.0fu]", sum);
      if (!isHumanEntity(anomaly.entity, anomaly.startTick, anomaly.userId)) continue;
      teleports.push_back(anomaly);
    }
  }

  report.teleports = teleports.size();
  if (teleports.size() > thresholds.teleportMaxReported) {
    std::sort(teleports.begin(), teleports.end(),
        [](const MotionAnomaly& a, const MotionAnomaly& b) { return a.metric > b.metric; });
    report.teleportsOmitted = teleports.size() - thresholds.teleportMaxReported;
    teleports.resize(thresholds.teleportMaxReported);
  }
  for (const MotionAnomaly& hint : teleports) report.hints.push_back(hint);

  // ---- sharp turn: >= 180 deg/tick on alive, in-PVS, non-bot humans, gated by AuditContextGuard.
  std::map<std::int32_t, std::size_t> hintsThisTick;
  for (const DemoMotionRate& rate : census.turnRates) {
    if (static_cast<double>(rate.perTick) < thresholds.sharpTurnDegPerTick) continue;
    if (isPovPvsBoundaryOrAbsent(rate.entity, rate.tick)) {
      ++report.whitelistedPvsOrGaps;
      continue;
    }
    const DemoMotionTickSample* prevS = nullptr;
    const DemoMotionTickSample* curS = findSampleAt(rate.entity, rate.tick, prevS);
    if (curS == nullptr && !census.playerSamples.empty()) {
      ++report.whitelistedViewSwitches;
      continue;
    }
    if (curS != nullptr) {
      if (curS->observerMode != 0 || curS->team == 1 || curS->life != 0
          || (prevS != nullptr && (prevS->observerMode != 0 || prevS->team == 1 || prevS->life != 0))) {
        ++report.whitelistedViewSwitches;
        continue;
      }
      const std::int32_t dt = prevS != nullptr ? (curS->tick - prevS->tick) : 1;
      if (isPovDemo && (dt > 1 || (prevS != nullptr && isPovPvsBoundaryOrAbsent(rate.entity, prevS->tick)))) {
        ++report.whitelistedPvsOrGaps;
        continue;
      }
      if (guard.checkViewWhitelist(rate.entity, rate.tick, dt, curS->observerMode, curS->cond)
          != AuditWhitelistReason::None) {
        ++report.whitelistedViewSwitches;
        continue;
      }
    }
    // In POV demos, non-recorder entities suffer quantized/delta eye-angle jumps on PVS updates;
    // suppress low-confidence single-tick SharpTurn hints for non-recorder players (high-confidence
    // SilentAim/AimLock/Spinbot detectors still evaluate all players).
    const std::int32_t povRecEnt = summary->serverInfoPlayerSlot >= 0
        ? summary->serverInfoPlayerSlot + 1
        : classifyDemoRecording({}, *summary).recorderEntityIndex;
    if (isPovDemo && povRecEnt > 0 && rate.entity != povRecEnt) {
      ++report.whitelistedPvsOrGaps;
      continue;
    }
    std::uint32_t userId = 0;
    if (!isHumanEntity(rate.entity, rate.tick, userId)) continue;
    std::size_t& used = hintsThisTick[rate.tick];
    if (used >= kMaxHintsPerTick) continue;
    ++used;
    MotionAnomaly hint;
    hint.kind = MotionAnomalyKind::SharpTurn;
    hint.startTick = rate.tick;
    hint.endTick = rate.tick;
    hint.durationTicks = 0;
    hint.entity = rate.entity;
    hint.metric = static_cast<double>(rate.perTick);
    hint.userId = userId;
    hint.confidence = 30;
    hint.severity = AnomalySeverity::Low;
    hint.peakAngularVel = hint.metric;
    hint.contextTag = fmtTag("[Turn %.0fdeg/t]", hint.metric);
    report.hints.push_back(hint);
    ++report.sharpTurns;
  }

  // ---- T9.2: 6-Category Competitive Anti-Cheat Matrix ----
  std::vector<HitOrKillEvent> hitKills;
  if (summary != nullptr) {
    std::unordered_map<int, std::int32_t> uidMap;
    for (const auto& ui : summary->userInfos) {
      if (ui.userId > 0 && ui.entityIndex > 0) uidMap[static_cast<int>(ui.userId)] = ui.entityIndex;
    }
    const auto resolveEnt = [&](int uid) -> std::int32_t {
      const auto it = uidMap.find(uid);
      return it != uidMap.end() ? it->second : -1;
    };
    for (const auto& ev : summary->gameEvents) {
      if (ev.name == "player_hurt" || ev.name == "player_death") {
        const std::int32_t attacker = resolveEnt(parseEventInt(ev, "attacker"));
        const std::int32_t victim = resolveEnt(parseEventInt(ev, "userid"));
        if (attacker > 0 && victim > 0 && attacker != victim) {
          HitOrKillEvent hk;
          std::int32_t evTick = ev.tick;
          if (summary->firstDataEntryTick >= 0 && ev.tick >= summary->firstDataEntryTick) {
            const std::size_t idx = static_cast<std::size_t>(ev.tick - summary->firstDataEntryTick);
            if (idx < summary->packetServerTicks.size() && idx < summary->packetServerTickKnown.size()
                && summary->packetServerTickKnown[idx] != 0) {
              evTick = summary->packetServerTicks[idx];
            } else if (summary->firstDataNetTick >= 0) {
              evTick = ev.tick + (summary->firstDataNetTick - summary->firstDataEntryTick);
            }
          } else if (summary->firstDataNetTick >= 0 && summary->firstDataEntryTick >= 0) {
            evTick = ev.tick + (summary->firstDataNetTick - summary->firstDataEntryTick);
          }
          hk.tick = evTick;
          hk.attackerEntity = attacker;
          hk.victimEntity = victim;
          hk.isKill = (ev.name == "player_death");
          const int customKill = parseEventInt(ev, "customkill", 0);
          hk.isHeadshot = (customKill == 1 || customKill == 51);
          hk.damage = parseEventInt(ev, "damageamount", 0);
          hitKills.push_back(hk);
        }
      }
    }
  }
  std::sort(hitKills.begin(), hitKills.end(), [](const HitOrKillEvent& a, const HitOrKillEvent& b) {
    if (a.attackerEntity != b.attackerEntity) return a.attackerEntity < b.attackerEntity;
    return a.tick < b.tick;
  });

  std::map<std::int32_t, std::vector<const DemoFireBulletSample*>> fireByPlayer;
  for (const auto& fb : census.fireBullets) {
    fireByPlayer[fb.playerEntity].push_back(&fb);
  }
  for (auto& kv : fireByPlayer) {
    std::sort(kv.second.begin(), kv.second.end(),
        [](const DemoFireBulletSample* a, const DemoFireBulletSample* b) { return a->tick < b->tick; });
  }

  const auto hasCorroboratingHitOrFire = [&](std::int32_t attacker, std::int32_t victim,
      std::int32_t t0, std::int32_t t1, bool& headshotOut, std::uint32_t& killsOut) -> bool {
    headshotOut = false;
    killsOut = 0;
    bool hit = false;
    const HitOrKillEvent key{t0 - 2, attacker, 0, false, false, 0};
    auto hitIt = std::lower_bound(hitKills.begin(), hitKills.end(), key,
        [](const HitOrKillEvent& a, const HitOrKillEvent& b) {
          if (a.attackerEntity != b.attackerEntity) return a.attackerEntity < b.attackerEntity;
          return a.tick < b.tick;
        });
    for (; hitIt != hitKills.end() && hitIt->attackerEntity == attacker && hitIt->tick <= t1 + 2; ++hitIt) {
      if (victim > 0 && hitIt->victimEntity != victim) continue;
      hit = true;
      if (hitIt->isHeadshot) headshotOut = true;
      if (hitIt->isKill) ++killsOut;
    }
    const auto fit = fireByPlayer.find(attacker);
    if (fit != fireByPlayer.end()) {
      const auto& fbVec = fit->second;
      auto fbIt = std::lower_bound(fbVec.begin(), fbVec.end(), t0 - 2,
          [](const DemoFireBulletSample* fb, std::int32_t t) { return fb->tick < t; });
      if (fbIt != fbVec.end() && (*fbIt)->tick <= t1 + 2) hit = true;
    }
    return hit;
  };

  for (const auto& [entity, samples] : samplesByEntity) {
    if (samples.size() < 4) continue;
    std::uint32_t userId = 0;
    if (!isHumanEntity(entity, samples.front()->tick, userId)) continue;

    // 1) Silent Aim / Snap-Back
    for (std::size_t i = 1; i + 2 < samples.size(); ++i) {
      const auto* s0 = samples[i - 1];
      const auto* s1 = samples[i];
      if (s1->life != 0 || s0->life != 0) continue;
      const std::int32_t dt = s1->tick - s0->tick;
      if (dt < 1 || dt > 3) continue;
      if (isPovPvsBoundaryOrAbsent(entity, s0->tick) || isPovPvsBoundaryOrAbsent(entity, s1->tick)) {
        continue;
      }
      if (guard.checkViewWhitelist(entity, s0->tick, 1, s0->observerMode, s0->cond) != AuditWhitelistReason::None
          || guard.checkViewWhitelist(entity, s1->tick, dt, s1->observerMode, s1->cond) != AuditWhitelistReason::None) {
        continue;
      }
      const double dp = static_cast<double>(std::remainderf(s1->pitch - s0->pitch, 360.0f));
      const double dy = static_cast<double>(AuditContextGuard::normalizeYawDelta(s0->yaw, s1->yaw));
      const double snapDeg = std::sqrt(dp * dp + dy * dy);
      if (snapDeg < thresholds.silentAimMinSnapDeg) continue;

      // Check snap-back within 1-2 ticks after s1
      bool snappedBack = false;
      double bestResidual = 999.0;
      std::int32_t endTick = s1->tick;
      for (std::size_t j = i + 1; j < samples.size() && j <= i + 2; ++j) {
        const auto* s2 = samples[j];
        if (s2->tick - s1->tick > 3) break;
        const double rdp = static_cast<double>(std::remainderf(s2->pitch - s0->pitch, 360.0f));
        const double rdy = static_cast<double>(AuditContextGuard::normalizeYawDelta(s0->yaw, s2->yaw));
        const double residual = std::sqrt(rdp * rdp + rdy * rdy);
        if (residual < bestResidual) {
          bestResidual = residual;
          endTick = s2->tick;
        }
        if (residual < thresholds.silentAimMaxResidualDeg) snappedBack = true;
      }
      if (!snappedBack) continue;

      // Check if s1 points near an alive enemy hitbox
      std::int32_t targetEnemy = -1;
      double bestErr = 999.0;
      if (const TickSlice* tickSl = findTickSlice(s1->tick)) {
        for (std::uint32_t si = tickSl->begin; si < tickSl->end; ++si) {
          const auto* other = flatByTick[si];
          if (other->entity == entity || other->life != 0) continue;
          if (s1->team != 0 && other->team == s1->team) continue;
          const double err = angleBetweenViewAndTarget(s1->pitch, s1->yaw,
              s1->x, s1->y, s1->z + 64.0, other->x, other->y, other->z + 56.0);
          if (err < bestErr) {
            bestErr = err;
            targetEnemy = other->entity;
          }
        }
      }
      if (targetEnemy < 0 || bestErr > 4.0) continue;

      bool hs = false;
      std::uint32_t kills = 0;
      const bool corroborated = hasCorroboratingHitOrFire(entity, targetEnemy, s1->tick, endTick, hs, kills);
      // Require actual fire or player_hurt corroboration to eliminate uncorroborated 1-tick flicks.
      if (!corroborated) continue;
      int conf = 80 + (hs ? 15 : 0) + (kills > 0 ? 5 : 0);
      conf = (std::max)(0, (std::min)(100, conf));

      MotionAnomaly anom;
      anom.kind = MotionAnomalyKind::SilentAim;
      anom.startTick = s1->tick;
      anom.endTick = endTick;
      anom.durationTicks = endTick - s1->tick;
      anom.entity = entity;
      anom.userId = userId;
      anom.metric = snapDeg;
      anom.peakAngularVel = snapDeg / static_cast<double>(dt);
      anom.minAngularError = bestErr;
      anom.snapBackResidual = bestResidual;
      anom.associatedKills = kills;
      anom.confidence = conf;
      anom.severity = severityForConfidence(conf);
      anom.contextTag = fmtTag("[pSilentéé»èªç | LMAOBOX/Amalgam | %dt d%.0fdeg%s]", dt, snapDeg, hs ? " | HS" : "");
      report.anomalies.push_back(std::move(anom));
      i += 2;
    }

    // 1b) Choked-packet pSilent (off-axis distant hitscan headshot while recorded eye ray stays >= 25deg off target)
    {
      const auto fit = fireByPlayer.find(entity);
      if (fit != fireByPlayer.end() && !fit->second.empty()) {
        const HitOrKillEvent key{std::numeric_limits<std::int32_t>::min(), entity, 0, false, false, 0};
        auto hkIt = std::lower_bound(hitKills.begin(), hitKills.end(), key,
            [](const HitOrKillEvent& a, const HitOrKillEvent& b) {
              if (a.attackerEntity != b.attackerEntity) return a.attackerEntity < b.attackerEntity;
              return a.tick < b.tick;
            });
        std::int32_t lastChokedTick = -1000;
        for (; hkIt != hitKills.end() && hkIt->attackerEntity == entity; ++hkIt) {
          if (!hkIt->isHeadshot || hkIt->tick - lastChokedTick < 33) continue;
          const auto& fbVec = fit->second;
          auto fbIt = std::lower_bound(fbVec.begin(), fbVec.end(), hkIt->tick - 1,
              [](const DemoFireBulletSample* fb, std::int32_t t) { return fb->tick < t; });
          if (fbIt == fbVec.end() || (*fbIt)->tick > hkIt->tick + 1) continue;
          if (isPovPvsBoundaryOrAbsent(entity, hkIt->tick)) continue;
          auto sIt = std::lower_bound(samples.begin(), samples.end(), hkIt->tick,
              [](const DemoMotionTickSample* s, std::int32_t t) { return s->tick < t; });
          if (sIt == samples.end() || sIt == samples.begin() || sIt + 1 == samples.end()) continue;
          const auto* sc = *sIt;
          const auto* sp = *(sIt - 1);
          const auto* sn = *(sIt + 1);
          if (std::abs(sc->tick - hkIt->tick) > 1 || sc->life != 0 || sp->life != 0 || sn->life != 0) continue;
          if (guard.checkViewWhitelist(entity, sc->tick, 1, sc->observerMode, sc->cond) != AuditWhitelistReason::None) continue;
          const double dp0 = static_cast<double>(std::remainderf(sc->pitch - sp->pitch, 360.0f));
          const double dy0 = static_cast<double>(AuditContextGuard::normalizeYawDelta(sp->yaw, sc->yaw));
          const double dp1 = static_cast<double>(std::remainderf(sn->pitch - sc->pitch, 360.0f));
          const double dy1 = static_cast<double>(AuditContextGuard::normalizeYawDelta(sc->yaw, sn->yaw));
          if (std::sqrt(dp0 * dp0 + dy0 * dy0) > 6.0 || std::sqrt(dp1 * dp1 + dy1 * dy1) > 6.0) continue;
          double minWindowErr = 999.0;
          bool foundVictim = false;
          for (std::int32_t dtOff = -2; dtOff <= 2; ++dtOff) {
            const std::int32_t tProbe = sc->tick + dtOff;
            if (const TickSlice* tSl = findTickSlice(tProbe)) {
              for (std::uint32_t si = tSl->begin; si < tSl->end; ++si) {
                const auto* other = flatByTick[si];
                if (other->entity != hkIt->victimEntity || other->life != 0) continue;
                const double dx = static_cast<double>(other->x - sc->x);
                const double dy = static_cast<double>(other->y - sc->y);
                const double dz = static_cast<double>(other->z - sc->z);
                if (dx * dx + dy * dy + dz * dz < 280.0 * 280.0) continue;
                const double err = angleBetweenViewAndTarget(sc->pitch, sc->yaw,
                    sc->x, sc->y, sc->z + 64.0, other->x, other->y, other->z + 62.0);
                foundVictim = true;
                if (err < minWindowErr) minWindowErr = err;
              }
            }
          }
          if (foundVictim && minWindowErr >= 25.0 && minWindowErr < 180.0) {
            MotionAnomaly anom;
            anom.kind = MotionAnomalyKind::SilentAim;
            anom.startTick = sc->tick;
            anom.endTick = sc->tick;
            anom.durationTicks = 0;
            anom.entity = entity;
            anom.userId = userId;
            anom.metric = minWindowErr;
            anom.minAngularError = minWindowErr;
            anom.associatedKills = hkIt->isKill ? 1u : 0u;
            anom.confidence = minWindowErr >= 40.0 ? 92 : 84;
            anom.severity = AnomalySeverity::High;
            anom.contextTag = fmtTag("[pSilentåè½´çå¤´ | StAC/Amalgam | off=%.0fdeg]", minWindowErr);
            report.anomalies.push_back(std::move(anom));
            lastChokedTick = hkIt->tick;
          }
        }
      }
    }

    // 2) Aim Lock (sustained sub-degree tracking on laterally moving enemy with r > 0.96)
    {
      std::int32_t lockTarget = -1;
      std::int32_t lockStart = 0;
      std::int32_t lockEnd = 0;
      double minErr = 999.0;
      std::vector<double> viewVel;
      std::vector<double> tgtVel;
      const auto flushAimLock = [&]() {
        const std::int32_t minTicks = samples.front()->playerClass == 2 ? 10 : thresholds.aimLockMinTicks;
        if (lockTarget >= 0 && static_cast<std::int32_t>(viewVel.size()) >= minTicks) {
          double totalTgtSweep = 0.0;
          for (double v : tgtVel) totalTgtSweep += std::fabs(v);
          const double r = pearsonCorrelation(viewVel, tgtVel);
          if (r > thresholds.aimLockMinCorrelation && totalTgtSweep >= 6.0) {
            bool hs = false;
            std::uint32_t kills = 0;
            const bool corr = hasCorroboratingHitOrFire(entity, lockTarget, lockStart, lockEnd, hs, kills);
            if (!corr && (r < 0.985 || static_cast<std::int32_t>(viewVel.size()) < 18)) {
              lockTarget = -1; viewVel.clear(); tgtVel.clear(); minErr = 999.0; return;
            }
            int conf = 65 + (r > 0.98 ? 15 : 5) + (corr ? 15 : -15) + (kills > 0 ? 5 : 0);
            conf = (std::max)(0, (std::min)(100, conf));
            MotionAnomaly anom;
            anom.kind = MotionAnomalyKind::AimLock;
            anom.startTick = lockStart;
            anom.endTick = lockEnd;
            anom.durationTicks = lockEnd - lockStart;
            anom.entity = entity;
            anom.userId = userId;
            anom.metric = minErr;
            anom.minAngularError = minErr;
            anom.peakAngularVel = r;
            anom.associatedKills = kills;
            anom.confidence = conf;
            anom.severity = severityForConfidence(conf);
            anom.contextTag = fmtTag("[Aimbotæ´åéå¤´ | Cathook/LMAOBOX | %dt err=%.2fdeg]",
                static_cast<int>(viewVel.size()), minErr);
            report.anomalies.push_back(std::move(anom));
          }
        }
        lockTarget = -1;
        viewVel.clear();
        tgtVel.clear();
        minErr = 999.0;
      };

      for (std::size_t i = 1; i < samples.size(); ++i) {
        const auto* prev = samples[i - 1];
        const auto* cur = samples[i];
        if (cur->life != 0 || cur->tick - prev->tick > 2
            || guard.checkViewWhitelist(entity, cur->tick, cur->tick - prev->tick, cur->observerMode, cur->cond) != AuditWhitelistReason::None) {
          flushAimLock();
          continue;
        }
        const TickSlice* tickSl = findTickSlice(cur->tick);
        const TickSlice* prevTickSl = findTickSlice(prev->tick);
        if (!tickSl || !prevTickSl) {
          flushAimLock();
          continue;
        }
        std::int32_t bestEnemy = -1;
        double bestErr = thresholds.aimLockMaxErrorDeg;
        double bestTgtAngVel = 0.0;
        const double kD2R = 3.14159265358979323846 / 180.0;
        const double pr = cur->pitch * kD2R;
        const double yr = cur->yaw * kD2R;
        const double cp = std::cos(pr);
        const double vx = cp * std::cos(yr);
        const double vy = cp * std::sin(yr);
        const double vz = -std::sin(pr);
        const double cosGate = std::cos((bestErr + 0.25) * kD2R);
        const double cosGateSq = cosGate * cosGate;
        const double eyeX = cur->x, eyeY = cur->y, eyeZ = cur->z + 64.0;
        for (std::uint32_t si = tickSl->begin; si < tickSl->end; ++si) {
          const auto* other = flatByTick[si];
          if (other->entity == entity || other->life != 0) continue;
          if (cur->team != 0 && other->team == cur->team) continue;
          const double dx = other->x - eyeX;
          const double dy = other->y - eyeY;
          const double dz = (other->z + 56.0) - eyeZ;
          const double dot = dx * vx + dy * vy + dz * vz;
          if (dot <= 0.0) continue;
          const double distSq = dx * dx + dy * dy + dz * dz;
          if (dot * dot < cosGateSq * distSq) continue;
          const double err = angleBetweenViewAndTarget(cur->pitch, cur->yaw,
              eyeX, eyeY, eyeZ, other->x, other->y, other->z + 56.0);
          if (err >= bestErr) continue;
          // Find enemy at prev tick to measure tangential angular velocity
          for (std::uint32_t pi = prevTickSl->begin; pi < prevTickSl->end; ++pi) {
            const auto* prevOther = flatByTick[pi];
            if (prevOther->entity != other->entity) continue;
            double p0 = 0.0, y0 = 0.0, p1 = 0.0, y1 = 0.0;
            directionToAngles(prevOther->x - prev->x, prevOther->y - prev->y,
                (prevOther->z + 56.0) - (prev->z + 64.0), p0, y0);
            directionToAngles(other->x - cur->x, other->y - cur->y,
                (other->z + 56.0) - (cur->z + 64.0), p1, y1);
            const double dt = static_cast<double>(cur->tick - prev->tick);
            const double dYawTgt = static_cast<double>(AuditContextGuard::normalizeYawDelta(
                static_cast<float>(y0), static_cast<float>(y1))) / dt;
            if (std::fabs(dYawTgt) >= 0.35) {
              bestErr = err;
              bestEnemy = other->entity;
              bestTgtAngVel = dYawTgt;
            }
            break;
          }
        }
        if (bestEnemy >= 0 && (lockTarget < 0 || lockTarget == bestEnemy)) {
          if (lockTarget < 0) lockStart = cur->tick;
          lockTarget = bestEnemy;
          lockEnd = cur->tick;
          if (bestErr < minErr) minErr = bestErr;
          const double dt = static_cast<double>(cur->tick - prev->tick);
          const double dYawView = static_cast<double>(AuditContextGuard::normalizeYawDelta(
              prev->yaw, cur->yaw)) / dt;
          viewVel.push_back(dYawView);
          tgtVel.push_back(bestTgtAngVel);
        } else {
          flushAimLock();
        }
      }
      flushAimLock();
    }

    // 3) OOB Pitch / Anti-Aim / Roll / Spinbot (DET-2: consecutive-only spin & roll guard)
    {
      std::size_t spinOscCount = 0;
      std::int32_t spinStart = 0;
      std::size_t rollConsec = 0;
      std::size_t pitchOobConsec = 0;
      for (std::size_t i = 1; i < samples.size(); ++i) {
        const auto* prev = samples[i - 1];
        const auto* cur = samples[i];
        if (cur->life != 0 || isPovPvsBoundaryOrAbsent(entity, cur->tick)) {
          spinOscCount = 0;
          rollConsec = 0;
          pitchOobConsec = 0;
          continue;
        }
        if (guard.checkViewWhitelist(entity, cur->tick, cur->tick - prev->tick, cur->observerMode, cur->cond)
            != AuditWhitelistReason::None) {
          spinOscCount = 0;
          rollConsec = 0;
          pitchOobConsec = 0;
          continue;
        }
        const double normPitch = static_cast<double>(std::remainderf(cur->pitch, 360.0f));
        const double absPitch = std::fabs(normPitch);
        if (absPitch > thresholds.oobPitchLimitDeg) {
          ++pitchOobConsec;
          if (absPitch > 92.0 || pitchOobConsec >= 2) {
            MotionAnomaly anom;
            anom.kind = MotionAnomalyKind::OutOfBoundsPitch;
            anom.startTick = cur->tick;
            anom.endTick = cur->tick;
            anom.entity = entity;
            anom.userId = userId;
            anom.metric = absPitch;
            anom.confidence = 92;
            anom.severity = AnomalySeverity::High;
            anom.contextTag = fmtTag("[Anti-Aiméæ³ä¿¯ä»° | StAC/LMAOBOX/Cathook | Pitch=%.1fdeg]", normPitch);
            report.anomalies.push_back(std::move(anom));
          }
        } else {
          pitchOobConsec = 0;
        }
        const double absRoll = std::fabs(cur->roll);
        if (absRoll > thresholds.oobRollLimitDeg) {
          ++rollConsec;
          if (absRoll > 5.0 || rollConsec >= 2) {
            MotionAnomaly anom;
            anom.kind = MotionAnomalyKind::OutOfBoundsPitch;
            anom.startTick = cur->tick;
            anom.endTick = cur->tick;
            anom.entity = entity;
            anom.userId = userId;
            anom.metric = absRoll;
            anom.confidence = 85;
            anom.severity = AnomalySeverity::High;
            anom.contextTag = fmtTag("[Anti-Aiméæ³ç¿»æ» | LMAOBOX/Cathook | Roll=%.1fdeg]", cur->roll);
            report.anomalies.push_back(std::move(anom));
          }
        } else {
          rollConsec = 0;
        }
        const double dy = std::fabs(static_cast<double>(
            AuditContextGuard::normalizeYawDelta(prev->yaw, cur->yaw)));
        if (cur->tick - prev->tick <= 2 && dy >= 120.0) {
          if (spinOscCount == 0) spinStart = cur->tick;
          ++spinOscCount;
          if (spinOscCount >= 6) {
            MotionAnomaly anom;
            anom.kind = MotionAnomalyKind::Spinbot;
            anom.startTick = spinStart;
            anom.endTick = cur->tick;
            anom.durationTicks = cur->tick - spinStart;
            anom.entity = entity;
            anom.userId = userId;
            anom.metric = dy;
            anom.peakAngularVel = dy;
            anom.confidence = 90;
            anom.severity = AnomalySeverity::High;
            anom.contextTag = fmtTag("[Spinbotéèºèªç | Cathook/LMAOBOX | %.0fdeg/t]", dy);
            report.anomalies.push_back(std::move(anom));
            spinOscCount = 0;
          }
        } else {
          spinOscCount = 0;
        }
      }
    }

    // 4) Triggerbot (hitscan fireBullets + player_hurt corroboration, steady crosshair, >=320 HU, 1.2deg cone)
    {
      const auto fit = fireByPlayer.find(entity);
      std::vector<std::int32_t> fireTicks;
      if (fit != fireByPlayer.end()) {
        for (const auto* fb : fit->second) fireTicks.push_back(fb->tick);
      }
      std::sort(fireTicks.begin(), fireTicks.end());
      fireTicks.erase(std::unique(fireTicks.begin(), fireTicks.end()), fireTicks.end());

      const auto hasConfirmedHitOn = [&](std::int32_t victim, std::int32_t ft) -> bool {
        const HitOrKillEvent key{ft, entity, 0, false, false, 0};
        auto hitIt = std::lower_bound(hitKills.begin(), hitKills.end(), key,
            [](const HitOrKillEvent& a, const HitOrKillEvent& b) {
              if (a.attackerEntity != b.attackerEntity) return a.attackerEntity < b.attackerEntity;
              return a.tick < b.tick;
            });
        for (; hitIt != hitKills.end() && hitIt->attackerEntity == entity && hitIt->tick <= ft + 2; ++hitIt) {
          if (hitIt->victimEntity == victim) return true;
        }
        return false;
      };

      std::vector<std::int32_t> trigTicks;
      std::int32_t prevFireTick = -1000;
      for (std::int32_t ft : fireTicks) {
        if (ft - prevFireTick <= 12) {
          prevFireTick = ft;
          continue;  // exclude continuous automatic fire
        }
        prevFireTick = ft;
        const auto sIt = std::lower_bound(samples.begin(), samples.end(), ft,
            [](const DemoMotionTickSample* s, std::int32_t t) { return s->tick < t; });
        if (sIt == samples.end() || (*sIt)->tick != ft) continue;
        const auto* sf = *sIt;
        if (sf->life != 0 || isPovPvsBoundaryOrAbsent(entity, ft)
            || guard.checkViewWhitelist(entity, ft, 1, sf->observerMode, sf->cond) != AuditWhitelistReason::None) {
          continue;
        }
        // Identify the enemy currently on crosshair at fire tick (require mid/long range >= 320 HU
        // and actual player_hurt corroboration to eliminate close-range Scout strafe-aiming and wall/miss hits).
        std::int32_t targetEnemy = -1;
        double bestFireErr = 1.21;
        if (const TickSlice* fSl = findTickSlice(ft)) {
          for (std::uint32_t si = fSl->begin; si < fSl->end; ++si) {
            const auto* other = flatByTick[si];
            if (other->entity == entity || other->life != 0) continue;
            if (sf->team != 0 && other->team == sf->team) continue;
            const double dx = static_cast<double>(other->x - sf->x);
            const double dy = static_cast<double>(other->y - sf->y);
            const double dz = static_cast<double>(other->z - sf->z);
            if (dx * dx + dy * dy + dz * dz < 320.0 * 320.0) continue;
            const double err = angleBetweenViewAndTarget(sf->pitch, sf->yaw,
                sf->x, sf->y, sf->z + 64.0, other->x, other->y, other->z + 56.0);
            if (err <= 1.2 && err < bestFireErr && hasConfirmedHitOn(other->entity, ft)) {
              bestFireErr = err;
              targetEnemy = other->entity;
            }
          }
        }
        if (targetEnemy < 0) continue;

        std::size_t idx = static_cast<std::size_t>(sIt - samples.begin());
        std::int32_t enterTick = ft;
        bool wasOutside = false;
        double playerViewSweep = 0.0;
        const DemoMotionTickSample* prevWalk = sf;
        for (std::size_t k = 1; k < 10 && idx >= k; ++k) {
          const auto* sk = samples[idx - k];
          if (ft - sk->tick > 10) break;
          const double dp = static_cast<double>(std::remainderf(prevWalk->pitch - sk->pitch, 360.0f));
          const double dy = static_cast<double>(AuditContextGuard::normalizeYawDelta(sk->yaw, prevWalk->yaw));
          playerViewSweep += std::sqrt(dp * dp + dy * dy);
          prevWalk = sk;
          const TickSlice* tSl = findTickSlice(sk->tick);
          if (!tSl) continue;
          bool inBox = false;
          for (std::uint32_t si = tSl->begin; si < tSl->end; ++si) {
            const auto* other = flatByTick[si];
            if (other->entity != targetEnemy || other->life != 0) continue;
            const double err = angleBetweenViewAndTarget(sk->pitch, sk->yaw,
                sk->x, sk->y, sk->z + 64.0, other->x, other->y, other->z + 56.0);
            if (err <= 1.2) {
              inBox = true;
              break;
            }
          }
          if (inBox) {
            enterTick = sk->tick;
          } else {
            wasOutside = true;
            break;
          }
        }
        // Passive triggerbot requires steady crosshair (<=1.2deg mouse sweep) and <=2 tick (~30ms) trigger delay.
        if (wasOutside && (ft - enterTick) <= thresholds.triggerbotMaxDelayTicks
            && playerViewSweep <= 1.2) {
          trigTicks.push_back(ft);
        }
      }
      // Require >= triggerbotMinInstances within a 2400-tick (~36s) rolling window.
      std::size_t bestCount = 0;
      std::size_t bestStart = 0;
      std::size_t bestEnd = 0;
      for (std::size_t l = 0, r = 0; r < trigTicks.size(); ++r) {
        while (trigTicks[r] - trigTicks[l] > 2400) ++l;
        const std::size_t cnt = r - l + 1;
        if (cnt > bestCount) {
          bestCount = cnt;
          bestStart = l;
          bestEnd = r;
        }
      }
      if (bestCount >= thresholds.triggerbotMinInstances) {
        int conf = 48 + static_cast<int>(bestCount - thresholds.triggerbotMinInstances) * 8;
        conf = (std::min)(74, conf);
        MotionAnomaly anom;
        anom.kind = MotionAnomalyKind::Triggerbot;
        anom.startTick = trigTicks[bestStart];
        anom.endTick = trigTicks[bestEnd];
        anom.durationTicks = trigTicks[bestEnd] - trigTicks[bestStart];
        anom.entity = entity;
        anom.userId = userId;
        anom.metric = static_cast<double>(bestCount);
        anom.confidence = conf;
        anom.severity = severityForConfidence(conf);
        anom.contextTag = fmtTag("[Triggerbotèªå¨æ³æº | %zux <=%dt]", bestCount,
            thresholds.triggerbotMaxDelayTicks);
        report.anomalies.push_back(std::move(anom));
      }
    }

    // 5) Bhop / Warp: >= 6 consecutive FL_ONGROUND 0->1->0 within <= 1 tick
    {
      std::size_t consecutiveBhop = 0;
      std::int32_t bhopStart = 0;
      std::int32_t lastLandTick = -1000;
      bool prevOnGround = (samples.front()->flags & kFlOnGround) != 0;
      for (std::size_t i = 1; i < samples.size(); ++i) {
        const auto* cur = samples[i];
        if (cur->life != 0 || (cur->condEx2 & kCondBlastJumping) != 0
            || (cur->cond & kCondTeleported) != 0 || isPovPvsBoundaryOrAbsent(entity, cur->tick)) {
          consecutiveBhop = 0;
          prevOnGround = false;
          continue;
        }
        const bool onGround = (cur->flags & kFlOnGround) != 0;
        if (!prevOnGround && onGround) {
          lastLandTick = cur->tick;
        } else if (prevOnGround && !onGround && lastLandTick >= 0) {
          const float horizSpd2 = cur->vx * cur->vx + cur->vy * cur->vy;
          if (cur->tick - lastLandTick <= 1 && cur->vz > 140.0f && horizSpd2 >= 180.0f * 180.0f) {
            if (consecutiveBhop == 0) bhopStart = lastLandTick;
            ++consecutiveBhop;
          } else {
            if (consecutiveBhop >= thresholds.bhopMinConsecutive) {
              const int conf = (std::min)(74, 50 + static_cast<int>(consecutiveBhop - thresholds.bhopMinConsecutive) * 5);
              MotionAnomaly anom;
              anom.kind = MotionAnomalyKind::BhopWarp;
              anom.startTick = bhopStart;
              anom.endTick = cur->tick;
              anom.durationTicks = cur->tick - bhopStart;
              anom.entity = entity;
              anom.userId = userId;
              anom.metric = static_cast<double>(consecutiveBhop);
              anom.confidence = conf;
              anom.severity = severityForConfidence(conf);
              anom.contextTag = fmtTag("[Bhopè¿è·³èæ¬ | %zux]", consecutiveBhop);
              report.anomalies.push_back(std::move(anom));
            }
            consecutiveBhop = 0;
          }
        }
        prevOnGround = onGround;
      }
      if (consecutiveBhop >= thresholds.bhopMinConsecutive) {
        const int conf = (std::min)(74, 50 + static_cast<int>(consecutiveBhop - thresholds.bhopMinConsecutive) * 5);
        MotionAnomaly anom;
        anom.kind = MotionAnomalyKind::BhopWarp;
        anom.startTick = bhopStart;
        anom.endTick = samples.back()->tick;
        anom.durationTicks = samples.back()->tick - bhopStart;
        anom.entity = entity;
        anom.userId = userId;
        anom.metric = static_cast<double>(consecutiveBhop);
        anom.confidence = conf;
        anom.severity = severityForConfidence(conf);
        anom.contextTag = fmtTag("[Bhopè¿è·³èæ¬ | %zux]", consecutiveBhop);
        report.anomalies.push_back(std::move(anom));
      }
    }

    // 6) Wall Pre-Aim (when BSP CollisionWorld is provided)
    if (collisionWorld != nullptr) {
      std::int32_t occStart = -1;
      std::int32_t occTicks = 0;
      std::int32_t occTarget = -1;
      for (std::size_t i = 0; i < samples.size(); ++i) {
        const auto* cur = samples[i];
        if (cur->life != 0) {
          occStart = -1;
          occTicks = 0;
          occTarget = -1;
          continue;
        }
        const TickSlice* tSl = findTickSlice(cur->tick);
        if (!tSl) continue;
        bool matchedOccluded = false;
        for (std::uint32_t si = tSl->begin; si < tSl->end; ++si) {
          const auto* other = flatByTick[si];
          if (other->entity == entity || other->life != 0) continue;
          if (cur->team != 0 && other->team == cur->team) continue;
          const double err = angleBetweenViewAndTarget(cur->pitch, cur->yaw,
              cur->x, cur->y, cur->z + 64.0, other->x, other->y, other->z + 56.0);
          if (err > 3.0) continue;
          const float org[3] = {cur->x, cur->y, cur->z + 64.0f};
          const float end[3] = {other->x, other->y, other->z + 56.0f};
          CollisionTraceResult tr;
          if (traceCollisionWorldHull(*collisionWorld, org, end, 0.0f, kMaskSolidCamera, tr)
              && (tr.fraction < 0.99f || tr.startSolid || tr.allSolid)) {
            matchedOccluded = true;
            if (occTarget != other->entity) {
              occTarget = other->entity;
              occStart = cur->tick;
              occTicks = 1;
            } else {
              ++occTicks;
            }
            break;
          } else if (occTarget == other->entity && occTicks >= thresholds.wallPreAimMinTicks) {
            // Enemy just peeked into view: check hit within <= 100ms (7 ticks)
            bool hs = false;
            std::uint32_t kills = 0;
            if (hasCorroboratingHitOrFire(entity, occTarget, cur->tick,
                    cur->tick + thresholds.wallPreAimPeekHitMaxTicks, hs, kills)) {
              MotionAnomaly anom;
              anom.kind = MotionAnomalyKind::WallPreAim;
              anom.startTick = occStart;
              anom.endTick = cur->tick;
              anom.durationTicks = cur->tick - occStart;
              anom.entity = entity;
              anom.userId = userId;
              anom.metric = static_cast<double>(occTicks) / 66.67;
              anom.associatedKills = kills;
              anom.confidence = hs ? 40 : 32;
              anom.severity = AnomalySeverity::Low;
              anom.contextTag = fmtTag("[Wallhackéè§é¢ç | %.1fs]", anom.metric);
              report.anomalies.push_back(std::move(anom));
            }
            occStart = -1;
            occTicks = 0;
            occTarget = -1;
          }
        }
        if (!matchedOccluded && occTicks > 0 && occTarget >= 0) {
          // Wait briefly in case enemy peeks
        }
      }
    }
  }

  // ---- v0.1.6 Crit-Hack Detector (Nocrex/demo-analysis & MegaAntiCheat crit-bucket model) ----
  if (summary != nullptr) {
    struct CritStats {
      std::uint32_t rangedKills = 0;
      std::uint32_t rangedCrits = 0;
      std::int32_t firstCritTick = -1;
      std::int32_t lastCritTick = -1;
      std::int32_t distinctWindows = 0;
      std::int32_t lastWindowTick = -100000;
    };
    std::unordered_map<std::int32_t, CritStats> critByAttackerUid;
    auto isExcludedCritWeapon = [](const std::string& w) {
      return w.find("sniperrifle") != std::string::npos
          || w.find("machina") != std::string::npos
          || w.find("bazaar") != std::string::npos
          || w.find("huntsman") != std::string::npos
          || w.find("compound_bow") != std::string::npos
          || w.find("classic") != std::string::npos
          || w.find("awper") != std::string::npos
          || w.find("ambassador") != std::string::npos
          || w.find("flaregun") != std::string::npos
          || w.find("axtinguisher") != std::string::npos
          || w.find("market_gardener") != std::string::npos
          || w.find("bushwacka") != std::string::npos
          || w.find("frontier_justice") != std::string::npos
          || w.find("diamondback") != std::string::npos
          || w.find("phlogistinator") != std::string::npos
          || w.find("knife") != std::string::npos
          || w.find("sword") != std::string::npos
          || w.find("eyelander") != std::string::npos
          || w.find("wrench") != std::string::npos
          || w.find("shovel") != std::string::npos
          || w.find("bat") != std::string::npos
          || w.find("bottle") != std::string::npos
          || w.find("fists") != std::string::npos
          || w.find("bonesaw") != std::string::npos
          || w.find("ubersaw") != std::string::npos
          || w.find("kukri") != std::string::npos
          || w.find("fireaxe") != std::string::npos
          || w.find("powerjack") != std::string::npos
          || w.find("obj_") != std::string::npos
          || w.find("sentry") != std::string::npos;
    };
    for (const auto& ev : summary->gameEvents) {
      if (ev.name != "player_death") continue;
      std::int32_t attackerUid = 0;
      std::int32_t victimUid = 0;
      std::int32_t customKill = 0;
      std::int32_t damageBits = 0;
      std::int32_t critType = 0;
      std::string weapon;
      for (const auto& f : ev.fields) {
        if (f.first == "attacker") attackerUid = std::atoi(f.second.c_str());
        else if (f.first == "userid") victimUid = std::atoi(f.second.c_str());
        else if (f.first == "customkill") customKill = std::atoi(f.second.c_str());
        else if (f.first == "damagebits") damageBits = std::atoi(f.second.c_str());
        else if (f.first == "crit_type") critType = std::atoi(f.second.c_str());
        else if (f.first == "weapon") weapon = f.second;
      }
      if (attackerUid <= 0 || attackerUid == victimUid) continue;
      if (customKill == 1 || customKill == 2) continue;
      if (isExcludedCritWeapon(weapon)) continue;
      auto& st = critByAttackerUid[attackerUid];
      ++st.rangedKills;
      const bool isFullCrit = (critType == 2) || ((damageBits & 0x00100000) != 0);
      if (isFullCrit) {
        ++st.rangedCrits;
        if (st.firstCritTick < 0) st.firstCritTick = ev.tick;
        st.lastCritTick = ev.tick;
        if (ev.tick - st.lastWindowTick >= 667) {
          ++st.distinctWindows;
          st.lastWindowTick = ev.tick;
        }
      }
    }
    for (const auto& [uid, st] : critByAttackerUid) {
      if (st.rangedKills >= 8 && st.rangedCrits >= 5 && st.distinctWindows >= 3) {
        const double rate = static_cast<double>(st.rangedCrits) / static_cast<double>(st.rangedKills);
        if (rate >= 0.55) {
          std::int32_t ent = -1;
          for (const auto& info : summary->userInfos) {
            if (static_cast<std::int32_t>(info.userId) == uid) {
              ent = static_cast<std::int32_t>(info.entityIndex);
              break;
            }
          }
          MotionAnomaly anom;
          anom.kind = MotionAnomalyKind::CritHack;
          anom.startTick = (std::max)(0, st.firstCritTick);
          anom.endTick = (std::max)(anom.startTick, st.lastCritTick);
          anom.durationTicks = anom.endTick - anom.startTick;
          anom.entity = ent;
          anom.userId = static_cast<std::uint32_t>(uid);
          anom.metric = rate * 100.0;
          anom.associatedKills = st.rangedCrits;
          anom.confidence = rate >= 0.75 ? 92 : 82;
          anom.severity = AnomalySeverity::High;
          anom.contextTag = fmtTag("[Crit-Hackæ´å»æçºµæ | LMAOBOX/Amalgam | %u/%u (%.0f%%)]",
              st.rangedCrits, st.rangedKills, rate * 100.0);
          report.anomalies.push_back(std::move(anom));
        }
      }
    }
  }

  // ---- v0.1.6 FakeLag / Backtrack Choke-Burst Detector (StAC-tf2 / Lilac model) ----
  for (const auto& [entity, samples] : samplesByEntity) {
    if (samples.size() < 40) continue;
    std::vector<std::int32_t> burstTicks;
    double maxBurstJump = 0.0;
    std::int32_t freezeTicks = 0;
    std::uint32_t uid = 0;
    for (std::size_t i = 1; i < samples.size(); ++i) {
      const auto* prev = samples[i - 1];
      const auto* cur = samples[i];
      if (cur->life != 0 || prev->life != 0 || isPovPvsBoundaryOrAbsent(entity, cur->tick)) { freezeTicks = 0; continue; }
      const std::int32_t dt = cur->tick - prev->tick;
      if (dt <= 0 || dt > 4) { freezeTicks = 0; continue; }
      const double dx = static_cast<double>(cur->x) - static_cast<double>(prev->x);
      const double dy = static_cast<double>(cur->y) - static_cast<double>(prev->y);
      const double dz = static_cast<double>(cur->z) - static_cast<double>(prev->z);
      const double dist = std::sqrt(dx * dx + dy * dy + dz * dz);
      if (dist < 0.25) {
        freezeTicks += dt;
      } else {
        if (freezeTicks >= 8 && freezeTicks <= 26 && dist >= 95.0 && dist <= 450.0) {
          const auto wl = guard.checkMoveWhitelist(entity, cur->tick, dt,
              cur->x, cur->y, cur->z, dist,
              prev->vx, prev->vy, prev->vz, cur->vx, cur->vy, cur->vz,
              cur->team, cur->cond, cur->condEx2);
          if (wl == AuditWhitelistReason::None) {
            bool hs = false;
            std::uint32_t kills = 0;
            if (hasCorroboratingHitOrFire(entity, -1, cur->tick - 20, cur->tick + 35, hs, kills) && kills > 0) {
              if (burstTicks.empty() || cur->tick - burstTicks.back() > 133) {
                burstTicks.push_back(cur->tick);
                if (dist > maxBurstJump) maxBurstJump = dist;
                if (uid == 0) isHumanEntity(entity, cur->tick, uid);
              }
            }
          }
        }
        freezeTicks = 0;
      }
    }
    if (burstTicks.size() >= 3) {
      MotionAnomaly anom;
      anom.kind = MotionAnomalyKind::FakeLag;
      anom.startTick = burstTicks.front();
      anom.endTick = burstTicks.back();
      anom.durationTicks = anom.endTick - anom.startTick;
      anom.entity = entity;
      anom.userId = uid;
      anom.metric = maxBurstJump;
      anom.associatedKills = static_cast<std::uint32_t>(burstTicks.size());
      anom.confidence = burstTicks.size() >= 5 ? 86 : 76;
      anom.severity = AnomalySeverity::High;
      anom.contextTag = fmtTag("[FakeLag/Backtrackåå¡åæº¯ | LMAOBOX/Cathook | %zux max=%.0fu]",
          burstTicks.size(), maxBurstJump);
      report.anomalies.push_back(std::move(anom));
    }
  }

  // ---- v0.1.7 Anti-Backstab (180deg instant yaw snap-and-return) & Spinbot/Anti-Aim ----
  for (const auto& [entity, samples] : samplesByEntity) {
    if (samples.size() < 16) continue;
    std::uint32_t uid = 0;
    std::vector<std::int32_t> backstabTicks;
    double maxBackstabSnap = 0.0;

    int spinRun = 0;
    std::int32_t spinStartTick = 0;
    double spinAccumDeg = 0.0;
    int spinMovingTicks = 0;
    std::int32_t lastSpinEmitTick = -10000;

    for (std::size_t i = 1; i < samples.size(); ++i) {
      const auto* prev = samples[i - 1];
      const auto* cur = samples[i];
      const std::int32_t dt = cur->tick - prev->tick;
      if (dt <= 0 || dt > 2 || cur->life != 0 || prev->life != 0
          || cur->observerMode != 0 || prev->observerMode != 0
          || isPovPvsBoundaryOrAbsent(entity, cur->tick)) {
        spinRun = 0;
        spinAccumDeg = 0.0;
        spinMovingTicks = 0;
        continue;
      }
      const auto wl = guard.checkViewWhitelist(entity, cur->tick, dt,
          cur->observerMode, cur->cond);
      if (wl != AuditWhitelistReason::None) {
        spinRun = 0;
        spinAccumDeg = 0.0;
        spinMovingTicks = 0;
        continue;
      }
      const double dyaw = std::fabs(static_cast<double>(AuditContextGuard::normalizeYawDelta(prev->yaw, cur->yaw)));
      const double dyawPerTick = dyaw / static_cast<double>(dt);

      if (dyaw >= 145.0 && cur->pitch < 45.0f && !(cur->condEx2 & kCondBlastJumping)
          && (backstabTicks.empty() || cur->tick - backstabTicks.back() > 66)) {
        // Real anti-backstab turns specifically toward an enemy within backstab proximity (<=180 HU)
        // who was behind the player before the snap, ruling out Soldier/Demo rocket-jump 180 flicks.
        bool enemyBehindSnappedTo = false;
        if (const TickSlice* tSl = findTickSlice(cur->tick)) {
          for (std::uint32_t si = tSl->begin; si < tSl->end; ++si) {
            const auto* other = flatByTick[si];
            if (other->entity == entity || other->life != 0) continue;
            if (cur->team != 0 && other->team == cur->team) continue;
            const double dx = static_cast<double>(other->x - cur->x);
            const double dy = static_cast<double>(other->y - cur->y);
            const double dz = static_cast<double>(other->z - cur->z);
            if (dx * dx + dy * dy + dz * dz > 180.0 * 180.0) continue;
            const double toEnemyYaw = std::atan2(dy, dx) * kRadToDeg;
            const double preDiff = std::fabs(static_cast<double>(
                AuditContextGuard::normalizeYawDelta(prev->yaw, static_cast<float>(toEnemyYaw))));
            const double curDiff = std::fabs(static_cast<double>(
                AuditContextGuard::normalizeYawDelta(cur->yaw, static_cast<float>(toEnemyYaw))));
            if (preDiff >= 105.0 && curDiff <= 35.0) {
              enemyBehindSnappedTo = true;
              break;
            }
          }
        }
        if (enemyBehindSnappedTo) {
          const float preYaw = prev->yaw;
          for (std::size_t j = i + 1; j < samples.size() && j <= i + 6; ++j) {
            const auto* post = samples[j];
            if (post->tick - cur->tick > 5) break;
            if (post->life != 0 || post->observerMode != 0) break;
            const double returnErr = std::fabs(static_cast<double>(AuditContextGuard::normalizeYawDelta(preYaw, post->yaw)));
            const double backJump = std::fabs(static_cast<double>(AuditContextGuard::normalizeYawDelta(cur->yaw, post->yaw)));
            if (returnErr <= 35.0 && backJump >= 120.0) {
              backstabTicks.push_back(cur->tick);
              if (dyaw > maxBackstabSnap) maxBackstabSnap = dyaw;
              if (uid == 0) isHumanEntity(entity, cur->tick, uid);
              break;
            }
          }
        }
      }

      if (dyawPerTick >= 45.0) {
        if (spinRun == 0) {
          spinStartTick = prev->tick;
          spinAccumDeg = 0.0;
          spinMovingTicks = 0;
        }
        spinRun += dt;
        spinAccumDeg += dyaw;
        const double spd2 = static_cast<double>(cur->vx) * cur->vx + static_cast<double>(cur->vy) * cur->vy;
        if (spd2 >= 1600.0) spinMovingTicks += dt;
        if (spinRun >= 12 && spinAccumDeg >= 720.0 && spinMovingTicks >= 6
            && cur->tick - lastSpinEmitTick > 200) {
          if (uid == 0) isHumanEntity(entity, cur->tick, uid);
          if (uid != 0) {
            MotionAnomaly anom;
            anom.kind = MotionAnomalyKind::Spinbot;
            anom.startTick = spinStartTick;
            anom.endTick = cur->tick;
            anom.durationTicks = cur->tick - spinStartTick;
            anom.entity = entity;
            anom.userId = uid;
            anom.metric = spinAccumDeg;
            anom.peakAngularVel = dyawPerTick;
            anom.confidence = spinAccumDeg >= 1080.0 ? 94 : 84;
            anom.severity = AnomalySeverity::High;
            anom.contextTag = fmtTag("[Spinbot/Anti-Aiméèº | Cathook/LMAOBOX/Amalgam | %dt %.0fdeg]",
                spinRun, spinAccumDeg);
            report.anomalies.push_back(std::move(anom));
            lastSpinEmitTick = cur->tick;
          }
          spinRun = 0;
          spinAccumDeg = 0.0;
          spinMovingTicks = 0;
        }
      } else {
        spinRun = 0;
        spinAccumDeg = 0.0;
        spinMovingTicks = 0;
      }
    }

    if (backstabTicks.size() >= 2 && uid != 0) {
      MotionAnomaly anom;
      anom.kind = MotionAnomalyKind::AntiBackstab;
      anom.startTick = backstabTicks.front();
      anom.endTick = backstabTicks.back();
      anom.durationTicks = anom.endTick - anom.startTick;
      anom.entity = entity;
      anom.userId = uid;
      anom.metric = maxBackstabSnap;
      anom.associatedKills = static_cast<std::uint32_t>(backstabTicks.size());
      anom.confidence = backstabTicks.size() >= 4 ? 90 : 78;
      anom.severity = AnomalySeverity::High;
      anom.contextTag = fmtTag("[Anti-Backstabåèåº | LMAOBOX/Amalgam/Rijin | %zux max=%.0fdeg]",
          backstabTicks.size(), maxBackstabSnap);
      report.anomalies.push_back(std::move(anom));
    }
  }

  std::sort(report.anomalies.begin(), report.anomalies.end(),
      [](const MotionAnomaly& a, const MotionAnomaly& b) {
        if (a.startTick != b.startTick) return a.startTick < b.startTick;
        return static_cast<int>(a.kind) < static_cast<int>(b.kind);
      });
  std::sort(report.hints.begin(), report.hints.end(),
      [](const MotionAnomaly& a, const MotionAnomaly& b) {
        if (a.startTick != b.startTick) return a.startTick < b.startTick;
        return a.entity < b.entity;
      });
  return report;
}

void filterMotionReview(MotionDetectReport& report) {
  const std::int32_t windowTicks = (std::max<std::int32_t>)(0, report.thresholds.qualificationWindowTicks);
  const std::size_t minHits = (std::max<std::size_t>)(1u, report.thresholds.qualificationMinHits);
  const std::int32_t mergeGap = (std::max<std::int32_t>)(0, report.thresholds.momentMergeGapTicks);
  const std::int32_t slideGap = (std::max<std::int32_t>)(mergeGap, report.thresholds.slidingWindowTicks);

  std::vector<MotionAnomaly> candidates;
  candidates.reserve(report.anomalies.size());
  for (const auto& row : report.anomalies) {
    if (row.kind == MotionAnomalyKind::Stall) continue;
    if (row.kind == MotionAnomalyKind::Teleport || row.kind == MotionAnomalyKind::SharpTurn) {
      report.hints.push_back(row);
      continue;
    }
    candidates.push_back(row);
  }
  report.anomalies.clear();

  const auto isSingleHitExempt = [](MotionAnomalyKind kind) {
    return kind == MotionAnomalyKind::OutOfBoundsPitch
        || kind == MotionAnomalyKind::SilentAim
        || kind == MotionAnomalyKind::AimLock
        || kind == MotionAnomalyKind::Triggerbot
        || kind == MotionAnomalyKind::BhopWarp
        || kind == MotionAnomalyKind::WallPreAim
        || kind == MotionAnomalyKind::CritHack
        || kind == MotionAnomalyKind::FakeLag
        || kind == MotionAnomalyKind::AntiBackstab
        || kind == MotionAnomalyKind::Spinbot
        || isHighlightAnomalyKind(kind);
  };

  auto playerKeyOf = [](const MotionAnomaly& row) -> std::pair<std::uint32_t, std::int32_t> {
    if (row.userId != 0) return {row.userId, 0};
    return {0u, row.entity};
  };
  std::map<std::pair<std::uint32_t, std::int32_t>, std::vector<MotionAnomaly>> byPlayer;
  for (const auto& row : candidates) {
    if (row.entity < 0 && row.userId == 0) continue;
    byPlayer[playerKeyOf(row)].push_back(row);
  }

  std::vector<MotionAnomaly> qualified;
  for (auto& [playerKey, rows] : byPlayer) {
    (void)playerKey;
    std::sort(rows.begin(), rows.end(), [](const MotionAnomaly& a, const MotionAnomaly& b) {
      if (a.startTick != b.startTick) return a.startTick < b.startTick;
      return static_cast<int>(a.kind) > static_cast<int>(b.kind);
    });
    std::vector<bool> keep(rows.size(), false);
    for (std::size_t i = 0; i < rows.size(); ++i) {
      if (isSingleHitExempt(rows[i].kind)) {
        keep[i] = true;
      }
    }
    std::size_t left = 0;
    for (std::size_t right = 0; right < rows.size(); ++right) {
      while (left < right
          && static_cast<std::int64_t>(rows[right].startTick) - rows[left].startTick > windowTicks) {
        ++left;
      }
      if (right - left + 1 >= minHits) {
        for (std::size_t k = left; k <= right; ++k) keep[k] = true;
      }
    }
    std::vector<MotionAnomaly> playerQualified;
    for (std::size_t i = 0; i < rows.size(); ++i) {
      if (keep[i]) {
        playerQualified.push_back(rows[i]);
      } else {
        ++report.playersFilteredOut;
      }
    }
    // T9.3: 2.5s (165 ticks) sliding-window aggregation for same-kind anomalies,
    // plus TL-2 132-tick moment fusion for adjacent player findings.
    for (const auto& item : playerQualified) {
      bool merged = false;
      // Never merge highlight jump nodes into anti-cheat anomalies or each other.
      if (!isHighlightAnomalyKind(item.kind)) {
      for (auto it = qualified.rbegin(); it != qualified.rend(); ++it) {
        if (playerKeyOf(*it) != playerKeyOf(item)) break;
        if (isHighlightAnomalyKind(it->kind)) continue;
        const std::int64_t gap = static_cast<std::int64_t>(item.startTick) - it->endTick;
        const bool sameKindSlide = (it->kind == item.kind) && gap <= slideGap;
        const bool legacyMoment = (it->kind == MotionAnomalyKind::OutOfBoundsPitch
            || item.kind == MotionAnomalyKind::OutOfBoundsPitch
            || it->kind == MotionAnomalyKind::RapidFire
            || item.kind == MotionAnomalyKind::RapidFire) && gap <= mergeGap;
        if (sameKindSlide || legacyMoment) {
          it->endTick = (std::max)(it->endTick, item.endTick);
          it->durationTicks = it->endTick - it->startTick;
          it->metric = (std::max)(it->metric, item.metric);
          it->peakAngularVel = (std::max)(it->peakAngularVel, item.peakAngularVel);
          if (item.minAngularError > 0.0 && (it->minAngularError <= 0.0 || item.minAngularError < it->minAngularError)) {
            it->minAngularError = item.minAngularError;
          }
          if (item.snapBackResidual > 0.0 && (it->snapBackResidual <= 0.0 || item.snapBackResidual < it->snapBackResidual)) {
            it->snapBackResidual = item.snapBackResidual;
          }
          it->associatedKills += item.associatedKills;
          it->confidence = (std::max)(it->confidence, item.confidence);
          it->severity = severityForConfidence(it->confidence);
          if (it->contextTag.empty() && !item.contextTag.empty()) it->contextTag = item.contextTag;
          if (item.kind == MotionAnomalyKind::OutOfBoundsPitch) {
            it->kind = MotionAnomalyKind::OutOfBoundsPitch;
          }
          ++report.momentsMerged;
          merged = true;
          break;
        }
      }
      }
      if (!merged) {
        qualified.push_back(item);
      }
    }
  }
  std::sort(qualified.begin(), qualified.end(), [](const MotionAnomaly& a, const MotionAnomaly& b) {
    if (a.startTick != b.startTick) return a.startTick < b.startTick;
    return static_cast<int>(a.kind) < static_cast<int>(b.kind);
  });
  report.anomalies = std::move(qualified);

  std::sort(report.hints.begin(), report.hints.end(), [](const MotionAnomaly& a, const MotionAnomaly& b) {
    if (a.startTick != b.startTick) return a.startTick < b.startTick;
    return static_cast<int>(a.kind) < static_cast<int>(b.kind);
  });
  std::map<std::tuple<std::int32_t, std::uint32_t, MotionAnomalyKind>, std::vector<std::size_t>> hintsByKey;
  for (std::size_t i = 0; i < report.hints.size(); ++i) {
    const auto& row = report.hints[i];
    if (row.kind != MotionAnomalyKind::Teleport && row.kind != MotionAnomalyKind::SharpTurn) continue;
    hintsByKey[{row.entity, row.userId, row.kind}].push_back(i);
  }
  std::vector<bool> keepHint(report.hints.size(), false);
  for (const auto& [key, indices] : hintsByKey) {
    (void)key;
    for (std::size_t first = 0; first < indices.size();) {
      const auto tick = report.hints[indices[first]].startTick;
      auto strongest = indices[first];
      std::size_t next = first + 1;
      while (next < indices.size()
          && static_cast<std::int64_t>(report.hints[indices[next]].startTick) - tick <= windowTicks) {
        if (report.hints[indices[next]].metric > report.hints[strongest].metric) {
          strongest = indices[next];
        }
        ++next;
      }
      if (indices[next - 1] > indices[first] && report.hints[indices[next - 1]].startTick > tick) {
        keepHint[strongest] = true;
      } else if (report.hints[strongest].kind == MotionAnomalyKind::Teleport) {
        keepHint[strongest] = true;
      }
      first = next;
    }
  }
  std::size_t hintOut = 0;
  for (std::size_t i = 0; i < report.hints.size(); ++i) {
    if (!keepHint[i]) continue;
    if (hintOut != i) report.hints[hintOut] = report.hints[i];
    ++hintOut;
  }
  report.hints.resize(hintOut);
  report.teleports = static_cast<std::size_t>(std::count_if(report.hints.begin(), report.hints.end(),
      [](const auto& row) { return row.kind == MotionAnomalyKind::Teleport; }));
  report.sharpTurns = static_cast<std::size_t>(std::count_if(report.hints.begin(), report.hints.end(),
      [](const auto& row) { return row.kind == MotionAnomalyKind::SharpTurn; }));
}

void addPlayerAuditFindings(MotionDetectReport& report, const DemoTickAuditReport& audit,
    const DemoMotionCensus& census, const DemoNetworkSummary& summary,
    const MotionDetectThresholds& thresholds) {
  const auto append = [&](MotionAnomalyKind kind, std::int32_t entity, std::int32_t tick,
      double metric, int confidence, std::string tag) {
    DemoUserInfoEntry identity;
    if (entity <= 0 || !findUserInfoAtTick(summary, tick, static_cast<std::uint32_t>(entity - 1), identity)
        || identity.userId == 0 || identity.fakePlayer || identity.isHltv || identity.isReplay) return;
    MotionAnomaly anomaly;
    anomaly.kind = kind;
    anomaly.startTick = tick;
    anomaly.endTick = tick;
    anomaly.entity = entity;
    anomaly.metric = metric;
    anomaly.userId = identity.userId;
    anomaly.confidence = confidence;
    anomaly.severity = severityForConfidence(confidence);
    anomaly.contextTag = std::move(tag);
    report.anomalies.push_back(std::move(anomaly));
  };
  if (thresholds.rapidFireEnabled && !audit.fuseTripped) {
    for (const DemoTickAuditHit& hit : audit.hits) {
      if ((hit.kind != "same-frame" && hit.kind != "short-interval")
          || hit.intervalTicks < 0 || hit.thresholdTicks <= hit.intervalTicks) continue;
      const double diff = static_cast<double>(hit.thresholdTicks - hit.intervalTicks);
      append(MotionAnomalyKind::RapidFire, hit.playerEntity, hit.serverTick,
          diff, 60, fmtTag("[RapidFire -%.0ft]", diff));
    }
  }
  for (const DemoMotionRate& sample : census.outOfBoundsPitch) {
    if (std::fabs(sample.perTick) <= thresholds.oobPitchLimitDeg) continue;
    append(MotionAnomalyKind::OutOfBoundsPitch, sample.entity, sample.tick, sample.perTick,
        92, fmtTag("[Pitch %.1fdeg OOB]", sample.perTick));
  }

  // ---- Highlight jump nodes: Multi-Kill 3+ & Airshots ----
  // [S] tf_shareddefs.h:405-505 (TF_WEAPON_*), :1806 (TF_DEATH_FEIGN_DEATH = 0x20)
  // [S] shareddefs.h:407 (DMG_FALL = 1 << 5)
  // [S] const.h:110 (FL_ONGROUND = 1 << 0)
  if (!summary.gameEvents.empty()) {
    constexpr std::int32_t kDmgFall = 1 << 5;
    constexpr std::int32_t kDeathFeign = 0x0020;
    constexpr std::int32_t kMultiKillGapTicks = 1000;  // ~15.0s at 66.67Hz between consecutive kills
    constexpr std::int32_t kAirFollowupTicks = 333;    // ~5.0s window for fall/assist kill after airshot
    constexpr std::int32_t kAirDedupTicks = 20;        // ~0.3s

    const auto eventToServerTick = [&](std::int32_t entryTick) -> std::int32_t {
      if (summary.firstDataEntryTick >= 0 && entryTick >= summary.firstDataEntryTick) {
        const std::size_t idx = static_cast<std::size_t>(entryTick - summary.firstDataEntryTick);
        if (idx < summary.packetServerTicks.size() && idx < summary.packetServerTickKnown.size()
            && summary.packetServerTickKnown[idx] != 0) {
          return summary.packetServerTicks[idx];
        }
      }
      if (summary.firstDataNetTick >= 0 && summary.firstDataEntryTick >= 0) {
        return entryTick + (summary.firstDataNetTick - summary.firstDataEntryTick);
      }
      return entryTick;
    };

    // logs.tf / SupStats2 v3.1.0 airshot standard:
    //   1) Eligible weapons: Soldier primary (Rocket Launchers), Demoman primary
    //      (Grenade Launchers / Loose Cannon), Medic primary (Crusader's Crossbow).
    //      Excludes stickybombs, flares, huntsman, rescue ranger, sentry rockets.
    //   2) Victim airborne & not in water: (flags & (FL_ONGROUND | FL_INWATER)) == 0.
    //   3) Minimum height above ground: >= 170.0 Hammer units.
    //   4) True direct hit: verified via CTETFExplosion/CTEExplosion impact geometry
    //      against victim AABB (<= 28 HU) + multi-victim splash rejection +
    //      distance-calibrated TF2 direct-hit damage floor when explosion TE is absent.
    constexpr float kLogsTfMinAirshotHeightHu = 170.0f;
    constexpr float kDirectHitBoxToleranceHu = 28.0f;
    constexpr float kSplashSearchRadiusHu = 200.0f;
    constexpr int kTfCustomHeadshot = 1;
    constexpr int kTfCustomHeadshotDecap = 51;
    const auto isLogsTfAirshotWeaponId = [](int wid) {
      switch (wid) {
        case 22:  // TF_WEAPON_ROCKETLAUNCHER
        case 55:  // TF_WEAPON_ROCKETLAUNCHER_DIRECTHIT
        case 61:  // TF_WEAPON_PARTICLE_CANNON (Cow Mangler 5000)
        case 90:  // TF_WEAPON_ROCKETLAUNCHER_AIRSTRIKE
        case 23:  // TF_WEAPON_GRENADELAUNCHER (Stock / Loch-n-Load / Iron Bomber)
        case 73:  // TF_WEAPON_CANNON (Loose Cannon)
        case 58:  // TF_WEAPON_CROSSBOW (Crusader's Crossbow)
          return true;
        default:
          return false;
      }
    };
    const auto isSniperHeadshotWeaponId = [](int wid) {
      switch (wid) {
        case 14:  // TF_WEAPON_SNIPERRIFLE (Stock / Bazaar / Machina / Hitman / AWPer / Shooting Star)
        case 56:  // TF_WEAPON_COMPOUND_BOW (Huntsman / Fortified Compound)
        case 75:  // TF_WEAPON_SNIPERRIFLE_DECAP / CLASSIC
        case 109: // TF_WEAPON_SNIPERRIFLE_CLASSIC
          return true;
        default:
          return false;
      }
    };
    const auto isSniperHeadshotWeaponName = [](const std::string& w) {
      if (w.empty()) return false;
      static constexpr const char* kSniperNeedles[] = {
        "sniperrifle", "bazaar_bargain", "machina", "pro_rifle",
        "shooting_star", "awper_hand", "classic", "huntsman",
        "tf_projectile_arrow", "compound_bow", "sniper"
      };
      for (const char* n : kSniperNeedles) {
        if (w.find(n) != std::string::npos) return true;
      }
      return false;
    };
    const auto minDirectAirshotDamage = [](int wid) -> int {
      switch (wid) {
        case 23: return 85;           // Direct grenade hit = 100 (filters roller splash)
        case 73: return 45;           // Loose Cannon direct impact (50-60)
        case 58: return 35;           // Crusader's Crossbow (38-75)
        case 55: return 55;           // Direct Hit (min ~57 at max falloff)
        default: return 46;           // Stock rocket direct hit min (~48 at max falloff)
      }
    };
    const auto isLogsTfAirshotWeaponName = [](const std::string& w) {
      if (w.empty()) return false;
      if (w.find("sentry") != std::string::npos || w.find("sticky") != std::string::npos
          || w.find("pipebomb") != std::string::npos || w.find("quickie") != std::string::npos
          || w.find("deflect") != std::string::npos) {
        return false;
      }
      static constexpr const char* kNeedles[] = {
        "tf_projectile_rocket", "rocketlauncher", "quake_rl", "directhit", "direct_hit",
        "blackbox", "airstrike", "air_strike", "liberty_launcher", "beggars",
        "cow_mangler", "dumpster_device",
        "tf_projectile_pipe", "grenade", "iron_bomber", "loch", "cannon",
        "crusaders_crossbow", "crossbow"
      };
      for (const char* n : kNeedles) {
        if (w.find(n) != std::string::npos) return true;
      }
      return false;
    };

    std::unordered_map<int, std::int32_t> userIdToSlot;
    for (const auto& ui : summary.userInfos) {
      if (ui.userId > 0 && ui.entityIndex > 0) userIdToSlot[static_cast<int>(ui.userId)] = ui.entityIndex;
    }
    const auto resolveSlot = [&](int uid, std::int32_t tick) -> std::int32_t {
      if (uid <= 0) return -1;
      for (const auto& s : summary.userInfoSamples) {
        if (s.userId == static_cast<std::uint32_t>(uid) && s.tick <= tick) {
          return static_cast<std::int32_t>(s.entryIndex) + 1;
        }
      }
      const auto it = userIdToSlot.find(uid);
      return it != userIdToSlot.end() ? it->second : -1;
    };

    std::unordered_map<std::int32_t, std::vector<const DemoMotionTickSample*>> samplesByEnt;
    for (const auto& s : census.playerSamples) {
      samplesByEnt[s.entity].push_back(&s);
    }
    const auto attackerClassAtTick = [&](std::int32_t attackerEnt, std::int32_t serverTick) -> int {
      const auto it = samplesByEnt.find(attackerEnt);
      if (it == samplesByEnt.end() || it->second.empty()) return 0;
      const auto& vec = it->second;
      auto ub = std::upper_bound(vec.begin(), vec.end(), serverTick + 2,
          [](std::int32_t t, const DemoMotionTickSample* s) { return t < s->tick; });
      if (ub == vec.begin()) return 0;
      const DemoMotionTickSample* s = *(ub - 1);
      return (serverTick - s->tick <= 132) ? s->playerClass : 0;
    };
    const auto isLogsTfAirshotClass = [&](std::int32_t attackerEnt, std::int32_t serverTick, int wid) -> bool {
      const int cls = attackerClassAtTick(attackerEnt, serverTick);
      if (cls <= 0) return true;  // Unknown class in sparse POV sample: allow weapon check
      if (wid == 58) return cls == 5;  // TFClass_Medic
      if (wid == 23 || wid == 73) return cls == 4;  // TFClass_DemoMan
      if (wid == 22 || wid == 55 || wid == 61 || wid == 90) return cls == 3;  // TFClass_Soldier
      return cls == 3 || cls == 4 || cls == 5;
    };
    // Estimate victim height above ground (HU) to match logs.tf / SupStats2 (>= 170 HU).
    const auto victimAirshotHeightHu = [&](std::int32_t victimEnt, std::int32_t serverTick) -> float {
      const auto it = samplesByEnt.find(victimEnt);
      if (it == samplesByEnt.end() || it->second.empty()) return -1.0f;
      const auto& vec = it->second;
      auto ub = std::upper_bound(vec.begin(), vec.end(), serverTick + 2,
          [](std::int32_t t, const DemoMotionTickSample* s) { return t < s->tick; });
      if (ub == vec.begin()) return -1.0f;
      auto curIt = vec.end();
      for (auto ri = std::make_reverse_iterator(ub); ri != vec.rend(); ++ri) {
        if ((*ri)->tick < serverTick - 6) break;
        if ((*ri)->life == 0) { curIt = ri.base() - 1; break; }
      }
      if (curIt == vec.end()) return -1.0f;
      const DemoMotionTickSample* cur = *curIt;
      if ((cur->flags & (kFlOnGround | kFlInWater)) != 0u) return -1.0f;

      const DemoMotionTickSample* prevG = nullptr;
      for (auto i = curIt; i != vec.begin(); ) {
        --i;
        if (cur->tick - (*i)->tick > 400) break;
        if ((*i)->life != 0) break;
        if (((*i)->flags & kFlOnGround) != 0u) { prevG = *i; break; }
      }
      const DemoMotionTickSample* nextG = nullptr;
      for (auto i = curIt + 1; i != vec.end(); ++i) {
        if ((*i)->tick - cur->tick > 400) break;
        if ((*i)->life != 0) break;
        if (((*i)->flags & kFlOnGround) != 0u) { nextG = *i; break; }
      }

      float groundZ = 0.0f;
      bool hasGround = false;
      if (prevG != nullptr && nextG != nullptr) {
        hasGround = true;
        if (std::fabs(prevG->z - nextG->z) <= 64.0f) {
          groundZ = (std::max)(prevG->z, nextG->z);
        } else if (nextG->z < prevG->z - 64.0f) {
          const float span = static_cast<float>((std::max)(1, nextG->tick - prevG->tick));
          const float t = static_cast<float>(cur->tick - prevG->tick) / span;
          const float dx = cur->x - prevG->x;
          const float dy = cur->y - prevG->y;
          const bool clearedLedge = (t >= 0.35f && (dx * dx + dy * dy) >= 96.0f * 96.0f);
          const bool launchedUp = (cur->z - prevG->z) >= 80.0f;
          groundZ = (clearedLedge || launchedUp) ? nextG->z : prevG->z;
        } else {
          const float dx = cur->x - nextG->x;
          const float dy = cur->y - nextG->y;
          groundZ = (cur->z >= nextG->z && (dx * dx + dy * dy) < 64.0f * 64.0f) ? nextG->z : prevG->z;
        }
      } else if (prevG != nullptr) {
        hasGround = true;
        groundZ = prevG->z;
        const float hdx = cur->x - prevG->x;
        const float hdy = cur->y - prevG->y;
        if (cur->z - groundZ < kLogsTfMinAirshotHeightHu
            && (hdx * hdx + hdy * hdy) >= 96.0f * 96.0f) {
          float bestFloor = -1e9f;
          const std::int32_t loTick = cur->tick - 660;
          const std::int32_t hiTick = cur->tick + 660;
          auto floorIt = std::lower_bound(census.playerSamples.begin(), census.playerSamples.end(), loTick,
              [](const DemoMotionTickSample& s, std::int32_t t) { return s.tick < t; });
          for (; floorIt != census.playerSamples.end() && floorIt->tick <= hiTick; ++floorIt) {
            const auto& s = *floorIt;
            if ((s.flags & kFlOnGround) == 0u || s.life != 0) continue;
            if (s.z > cur->z) continue;
            const float dx = s.x - cur->x;
            const float dy = s.y - cur->y;
            if (dx * dx + dy * dy <= 96.0f * 96.0f && s.z > bestFloor) {
              bestFloor = s.z;
            }
          }
          if (bestFloor > -1e8f && bestFloor < groundZ) groundZ = bestFloor;
        }
      } else if (nextG != nullptr) {
        hasGround = true;
        groundZ = nextG->z;
      }
      if (!hasGround) return -1.0f;
      const float height = cur->z - groundZ;
      return height >= kLogsTfMinAirshotHeightHu ? height : -1.0f;
    };

    // Helper: lookup player sample closest to serverTick (within [-6, +2]).
    const auto playerSampleAtTick = [&](std::int32_t ent, std::int32_t serverTick) -> const DemoMotionTickSample* {
      const auto it = samplesByEnt.find(ent);
      if (it == samplesByEnt.end() || it->second.empty()) return nullptr;
      const auto& vec = it->second;
      auto ub = std::upper_bound(vec.begin(), vec.end(), serverTick + 2,
          [](std::int32_t t, const DemoMotionTickSample* s) { return t < s->tick; });
      if (ub == vec.begin()) return nullptr;
      for (auto ri = std::make_reverse_iterator(ub); ri != vec.rend(); ++ri) {
        if ((*ri)->tick < serverTick - 6) break;
        if ((*ri)->life == 0) return *ri;
      }
      return *(ub - 1);
    };

    // Pre-index CTETFExplosion / CTEExplosion events for geometric direct-hit verification.
    struct ExplosionSpot {
      std::int32_t serverTick = 0;
      float x = 0.0f, y = 0.0f, z = 0.0f;
      std::int32_t entIndex = 0;
    };
    std::vector<ExplosionSpot> explosions;
    explosions.reserve(summary.tempEntityEvents.size() / 8u + 16u);
    for (const auto& te : summary.tempEntityEvents) {
      if ((te.className != "CTETFExplosion" && te.className != "CTEExplosion") || !te.hasOrigin) continue;
      ExplosionSpot ex;
      ex.serverTick = eventToServerTick(te.tick);
      ex.x = te.origin[0];
      ex.y = te.origin[1];
      ex.z = te.origin[2];
      for (const auto& [k, v] : te.properties) {
        if (v.type == SendPropType::Int
            && (k == "entindex" || k == "m_nEntIndex"
                || (k.size() >= 8u && k.compare(k.size() - 8u, 8u, "entindex") == 0)
                || (k.size() >= 11u && k.compare(k.size() - 11u, 11u, "m_nEntIndex") == 0))) {
          ex.entIndex = static_cast<std::int32_t>(v.intValue);
          break;
        }
      }
      explosions.push_back(ex);
    }
    std::sort(explosions.begin(), explosions.end(),
        [](const ExplosionSpot& a, const ExplosionSpot& b) { return a.serverTick < b.serverTick; });

    // Geometric explosion-to-victim AABB check:
    // Returns +1 = confirmed direct hit, -1 = confirmed splash (explosion missed AABB),
    // 0 = no explosion TE observed within splash range (fallback to damage/distance physics).
    const auto checkExplosionDirectHit = [&](std::int32_t victimEnt, std::int32_t serverTick,
        float& outBestDist) -> int {
      outBestDist = 1e9f;
      const DemoMotionTickSample* vs = playerSampleAtTick(victimEnt, serverTick);
      if (vs == nullptr || explosions.empty()) return 0;
      auto it = std::lower_bound(explosions.begin(), explosions.end(), serverTick - 2,
          [](const ExplosionSpot& e, std::int32_t t) { return e.serverTick < t; });
      bool sawNearbyExplosion = false;
      bool confirmedDirect = false;
      for (; it != explosions.end() && it->serverTick <= serverTick + 2; ++it) {
        // TF2 player hull AABB: x,y in [-24, +24], z in [0, +82]
        const float dx = (std::max)({0.0f, (vs->x - 24.0f) - it->x, it->x - (vs->x + 24.0f)});
        const float dy = (std::max)({0.0f, (vs->y - 24.0f) - it->y, it->y - (vs->y + 24.0f)});
        const float dz = (std::max)({0.0f, vs->z - it->z, it->z - (vs->z + 82.0f)});
        const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (dist <= kSplashSearchRadiusHu) {
          sawNearbyExplosion = true;
          if (dist < outBestDist) outBestDist = dist;
          if (dist <= kDirectHitBoxToleranceHu
              && (it->entIndex <= 0 || it->entIndex == victimEnt)) {
            confirmedDirect = true;
          }
        }
      }
      if (confirmedDirect) return 1;
      return sawNearbyExplosion ? -1 : 0;
    };

    // TF2 distance-calibrated direct-hit damage floor (fallback when explosion TE is absent).
    const auto expectedDirectMinDamage = [&](std::int32_t attackerEnt, std::int32_t victimEnt,
        std::int32_t serverTick, int wid, bool multiVictimSplash) -> int {
      if (wid == 58) return 35;
      if (wid == 23) return 85;
      if (wid == 73) return 45;
      const DemoMotionTickSample* as = playerSampleAtTick(attackerEnt, serverTick);
      const DemoMotionTickSample* vs = playerSampleAtTick(victimEnt, serverTick);
      float mult = 0.528f;
      if (as != nullptr && vs != nullptr) {
        const float dx = vs->x - as->x;
        const float dy = vs->y - as->y;
        const float dz = vs->z - as->z;
        const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (dist <= 512.0f) {
          mult = 1.0f + 0.25f * (1.0f - dist / 512.0f);
        } else if (dist <= 1024.0f) {
          mult = 1.0f - 0.472f * ((dist - 512.0f) / 512.0f);
        } else {
          mult = 0.528f;
        }
      }
      const float base = (wid == 55) ? 112.5f : 90.0f;
      const float ratio = (wid == 55) ? 0.80f : (multiVictimSplash ? 0.82f : 0.72f);
      const int floorDmg = (wid == 55) ? 55 : 46;
      return (std::max)(floorDmg, static_cast<int>(std::floor(base * mult * ratio)));
    };

    // Pre-scan CWeaponMedigun charge state in entityHistoryEvents for Uber Drop highlights.
    struct MedigunChargePoint {
      std::int32_t tick = 0;
      float charge = 0.0f;
      bool releasing = false;
    };
    std::unordered_map<std::int32_t, std::vector<MedigunChargePoint>> medigunTimelineByOwner;
    {
      std::int32_t medigunClassId = -1;
      for (const auto& schema : summary.serverClassSchemas) {
        if (schema.name == "CWeaponMedigun") { medigunClassId = static_cast<std::int32_t>(schema.id); break; }
      }
      if (medigunClassId < 0) {
        for (std::size_t cid = 0; cid < summary.serverClassNames.size(); ++cid) {
          if (summary.serverClassNames[cid] == "CWeaponMedigun") {
            medigunClassId = static_cast<std::int32_t>(cid);
            break;
          }
        }
      }
      if (medigunClassId >= 0 && !summary.entityHistoryEvents.empty()) {
        auto findPropIdx = [&](const char* propName) -> std::int32_t {
          if (medigunClassId < 0 || static_cast<std::size_t>(medigunClassId) >= summary.sendTableIndexByClass.size()) {
            return -1;
          }
          const std::size_t stIdx = summary.sendTableIndexByClass[static_cast<std::size_t>(medigunClassId)];
          if (stIdx >= summary.sendTableSchemas.size()) return -1;
          const auto& fp = summary.sendTableSchemas[stIdx].flattenedProps;
          for (std::size_t pi = 0; pi < fp.size(); ++pi) {
            if (fp[pi].name == propName) return static_cast<std::int32_t>(pi);
          }
          return -1;
        };
        const std::int32_t mgOwnerEntIdx = findPropIdx("m_hOwnerEntity");
        const std::int32_t mgOwnerIdx = findPropIdx("m_hOwner");
        const std::int32_t mgChargeIdx = findPropIdx("m_flChargeLevel");
        const std::int32_t mgRelIdx = findPropIdx("m_bChargeRelease");
        struct MgState { std::int32_t owner = 0; float charge = 0.0f; bool releasing = false; };
        std::unordered_map<std::uint16_t, MgState> mgStates;
        auto readInt = [](const EntityPropertyValue& v, std::int32_t& out) -> bool {
          if (v.type == SendPropType::Int) { out = static_cast<std::int32_t>(v.intValue); return true; }
          return false;
        };
        auto readFlt = [](const EntityPropertyValue& v, float& out) -> bool {
          if (v.type == SendPropType::Float && std::isfinite(v.x)) { out = v.x; return true; }
          return false;
        };
        for (const auto& ev : summary.entityHistoryEvents) {
          if (ev.removed) { mgStates.erase(ev.entityIndex); continue; }
          if (ev.classId != medigunClassId) continue;
          auto& mg = mgStates[ev.entityIndex];
          bool touched = false;
          auto applyProp = [&](const std::string& name, const EntityPropertyValue& val) {
            std::int32_t iv = 0; float fv = 0.0f;
            if ((name == "m_hOwnerEntity" || name == "m_hOwner") && readInt(val, iv)) {
              const std::int32_t idx = static_cast<std::int32_t>(static_cast<std::uint32_t>(iv) & 0x7FFu);
              if (idx > 0 && idx <= 64) { mg.owner = idx; touched = true; }
            } else if (name == "m_flChargeLevel" && readFlt(val, fv)) {
              mg.charge = fv; touched = true;
            } else if (name == "m_bChargeRelease" && readInt(val, iv)) {
              mg.releasing = (iv != 0); touched = true;
            }
          };
          if (ev.fullState) {
            if (const EntityState* st = ev.resolvedState()) {
              for (const auto& [k, v] : st->properties) applyProp(k, v);
            }
          } else {
            for (const auto& ch : ev.changes) {
              const std::int32_t pidx = static_cast<std::int32_t>(ch.propIndex);
              std::int32_t iv = 0; float fv = 0.0f;
              if ((pidx == mgOwnerEntIdx || pidx == mgOwnerIdx) && readInt(ch.value, iv)) {
                const std::int32_t idx = static_cast<std::int32_t>(static_cast<std::uint32_t>(iv) & 0x7FFu);
                if (idx > 0 && idx <= 64) { mg.owner = idx; touched = true; }
              } else if (pidx == mgChargeIdx && readFlt(ch.value, fv)) {
                mg.charge = fv; touched = true;
              } else if (pidx == mgRelIdx && readInt(ch.value, iv)) {
                mg.releasing = (iv != 0); touched = true;
              }
            }
          }
          if (touched && mg.owner > 0) {
            medigunTimelineByOwner[mg.owner].push_back({ev.tick, mg.charge, mg.releasing});
          }
        }
      }
    }
    std::unordered_map<std::int32_t, std::vector<std::int32_t>> chargeDeployedTicksByEnt;
    for (const DemoGameEvent& ev : summary.gameEvents) {
      if (ev.name == "player_chargedeployed") {
        const std::int32_t st = eventToServerTick(ev.tick);
        const int mUid = parseEventInt(ev, "userid", -1);
        const std::int32_t mEnt = resolveSlot(mUid, st);
        if (mEnt > 0) chargeDeployedTicksByEnt[mEnt].push_back(st);
      }
    }
    const auto hadFullUnreleasedUberAtDeath = [&](std::int32_t victimEnt,
        std::int32_t entryTick, std::int32_t serverTick) -> bool {
      const auto it = medigunTimelineByOwner.find(victimEnt);
      if (it == medigunTimelineByOwner.end() || it->second.empty()) return false;
      // Exclude if Medic actually deployed Uber right at death tick.
      const auto depIt = chargeDeployedTicksByEnt.find(victimEnt);
      if (depIt != chargeDeployedTicksByEnt.end()) {
        for (std::int32_t dt : depIt->second) {
          if (std::abs(dt - serverTick) <= 12) return false;
        }
      }
      const auto& vec = it->second;
      auto ub = std::upper_bound(vec.begin(), vec.end(), entryTick,
          [](std::int32_t t, const MedigunChargePoint& p) { return t < p.tick; });
      if (ub == vec.begin()) return false;
      const auto& latest = *(ub - 1);
      if (entryTick - latest.tick > 400) return false;
      return latest.charge >= 0.99f && !latest.releasing;
    };

    struct HlDeath {
      std::int32_t serverTick = 0;
      std::int32_t entryTick = 0;
      std::int32_t attackerEnt = -1;
      std::int32_t victimEnt = -1;
      std::int32_t weaponId = -1;
      std::int32_t damageBits = 0;
      int customKill = 0;
      std::string weapon;
      bool airshotKill = false;
      bool airHeadshotKill = false;
    };
    struct HlHurt {
      std::int32_t serverTick = 0;
      std::int32_t attackerEnt = -1;
      std::int32_t victimEnt = -1;
      std::int32_t weaponId = -1;
      std::int32_t damage = 0;
      int heightHu = 0;
      float explosionDistHu = 1e9f;
      int explosionVerdict = 0; // +1 direct, -1 splash, 0 no TE
    };
    struct HlAirHsHurt {
      std::int32_t serverTick = 0;
      std::int32_t attackerEnt = -1;
      std::int32_t victimEnt = -1;
      std::int32_t damage = 0;
      int heightHu = 0;
    };
    struct RawExplosiveHurt {
      std::int32_t serverTick = 0;
      std::int32_t attackerEnt = -1;
      std::int32_t victimEnt = -1;
      std::int32_t weaponId = -1;
      std::int32_t damage = 0;
    };

    std::vector<HlDeath> deaths;
    std::vector<RawExplosiveHurt> allExplosiveHurts;
    std::vector<HlHurt> airHurts;
    std::vector<HlAirHsHurt> airHeadshotHurts;
    for (const DemoGameEvent& ev : summary.gameEvents) {
      if (ev.name == "player_death") {
        const int df = parseEventInt(ev, "death_flags", 0);
        if ((df & kDeathFeign) != 0) continue;
        const std::int32_t st = eventToServerTick(ev.tick);
        const int vUid = parseEventInt(ev, "userid", -1);
        const int aUid = parseEventInt(ev, "attacker", -1);
        HlDeath d;
        d.serverTick = st;
        d.entryTick = ev.tick;
        d.victimEnt = resolveSlot(vUid, st);
        if (d.victimEnt <= 0) d.victimEnt = parseEventInt(ev, "victim_entindex", -1);
        d.attackerEnt = aUid > 0 ? resolveSlot(aUid, st) : -1;
        d.weaponId = parseEventInt(ev, "weaponid", -1);
        d.damageBits = parseEventInt(ev, "damagebits", 0);
        d.customKill = parseEventInt(ev, "customkill", 0);
        d.weapon = parseEventStr(ev, "weapon_logclassname");
        if (d.weapon.empty()) d.weapon = parseEventStr(ev, "weapon");
        deaths.push_back(std::move(d));
      } else if (ev.name == "player_hurt") {
        const int wid = parseEventInt(ev, "weaponid", -1);
        const int dmg = parseEventInt(ev, "damageamount", 0);
        const std::int32_t st = eventToServerTick(ev.tick);
        const int vUid = parseEventInt(ev, "userid", -1);
        const int aUid = parseEventInt(ev, "attacker", -1);
        const std::int32_t vEnt = resolveSlot(vUid, st);
        const std::int32_t aEnt = aUid > 0 ? resolveSlot(aUid, st) : -1;
        if (aEnt <= 0 || vEnt <= 0 || aEnt == vEnt) continue;
        if (isLogsTfAirshotWeaponId(wid)) {
          if (wid != 58) {
            allExplosiveHurts.push_back({st, aEnt, vEnt, wid, dmg});
          }
          if (dmg >= minDirectAirshotDamage(wid) && isLogsTfAirshotClass(aEnt, st, wid)) {
            const float heightHu = victimAirshotHeightHu(vEnt, st);
            if (heightHu >= kLogsTfMinAirshotHeightHu) {
              float exDist = 1e9f;
              const int exVerdict = (wid == 58) ? 1 : checkExplosionDirectHit(vEnt, st, exDist);
              airHurts.push_back({st, aEnt, vEnt, wid, dmg, static_cast<int>(std::floor(heightHu)),
                  exDist, exVerdict});
            }
          }
        } else if (isSniperHeadshotWeaponId(wid)) {
          const int isCrit = parseEventInt(ev, "crit", 0);
          const int aCls = attackerClassAtTick(aEnt, st);
          if (isCrit != 0 && dmg >= 150 && (aCls <= 0 || aCls == 2)) {
            const float heightHu = victimAirshotHeightHu(vEnt, st);
            if (heightHu >= kLogsTfMinAirshotHeightHu) {
              airHeadshotHurts.push_back({st, aEnt, vEnt, dmg, static_cast<int>(std::floor(heightHu))});
            }
          }
        }
      }
    }

    // Filter airHurts for true direct hits (reject splash & multi-victim splash bursts).
    std::vector<HlHurt> verifiedAirHurts;
    verifiedAirHurts.reserve(airHurts.size());
    for (const auto& h : airHurts) {
      if (h.weaponId == 58) {
        verifiedAirHurts.push_back(h);
        continue;
      }
      // 1) Explosion TE geometric ground truth: if an explosion within splash radius missed the victim's AABB, reject!
      if (h.explosionVerdict < 0) continue;
      // 2) Check same-tick (+/-1) multi-victim splash from the same attacker & weapon.
      int burstVictims = 0;
      int maxBurstDmg = h.damage;
      std::unordered_set<std::int32_t> seenBurstVictims;
      for (const auto& rh : allExplosiveHurts) {
        if (rh.attackerEnt == h.attackerEnt && rh.weaponId == h.weaponId
            && std::abs(rh.serverTick - h.serverTick) <= 1) {
          seenBurstVictims.insert(rh.victimEnt);
          if (rh.damage > maxBurstDmg) maxBurstDmg = rh.damage;
        }
      }
      burstVictims = static_cast<int>(seenBurstVictims.size());
      const bool multiVictim = burstVictims >= 2;
      if (h.explosionVerdict == 1) {
        // Confirmed by explosion-to-AABB geometry.
        verifiedAirHurts.push_back(h);
      } else {
        // No explosion TE recorded: apply strict distance-calibrated direct-hit damage floor.
        if (multiVictim && h.damage < maxBurstDmg) continue;
        const int reqDmg = expectedDirectMinDamage(
            h.attackerEnt, h.victimEnt, h.serverTick, h.weaponId, multiVictim);
        if (h.damage < reqDmg) continue;
        verifiedAirHurts.push_back(h);
      }
    }
    airHurts = std::move(verifiedAirHurts);

    std::sort(deaths.begin(), deaths.end(),
        [](const HlDeath& a, const HlDeath& b) { return a.serverTick < b.serverTick; });
    std::sort(airHurts.begin(), airHurts.end(),
        [](const HlHurt& a, const HlHurt& b) { return a.serverTick < b.serverTick; });
    std::sort(airHeadshotHurts.begin(), airHeadshotHurts.end(),
        [](const HlAirHsHurt& a, const HlAirHsHurt& b) { return a.serverTick < b.serverTick; });

    const auto appendHl = [&](MotionAnomalyKind kind, std::int32_t entity, std::int32_t startTick,
        std::int32_t endTick, double metric, std::uint32_t kills, int conf, std::string tag) {
      if (entity <= 0) return;
      DemoUserInfoEntry identity;
      if (!findUserInfoAtTick(summary, startTick, static_cast<std::uint32_t>(entity - 1), identity)
          || identity.userId == 0 || identity.fakePlayer || identity.isHltv || identity.isReplay) {
        return;
      }
      MotionAnomaly hl;
      hl.kind = kind;
      hl.startTick = startTick;
      hl.endTick = endTick >= startTick ? endTick : startTick;
      hl.durationTicks = hl.endTick - hl.startTick;
      hl.entity = entity;
      hl.userId = identity.userId;
      hl.metric = metric;
      hl.associatedKills = kills;
      hl.confidence = conf;
      hl.severity = severityForConfidence(conf);
      hl.contextTag = std::move(tag);
      report.anomalies.push_back(std::move(hl));
    };

    // Multi-Kill 3+ (per-attacker consecutive streak within kMultiKillGapTicks)
    std::map<std::int32_t, std::vector<std::int32_t>> killsByAttacker;
    for (auto& d : deaths) {
      if (d.attackerEnt > 0 && d.attackerEnt != d.victimEnt) {
        killsByAttacker[d.attackerEnt].push_back(d.serverTick);
      }
      // Uber Drop highlight (Medic killed at >= 99% charge without deploying Uber)
      if (d.victimEnt > 0 && hadFullUnreleasedUberAtDeath(d.victimEnt, d.entryTick, d.serverTick)) {
        const std::int32_t creditEnt = (d.attackerEnt > 0 && d.attackerEnt != d.victimEnt)
            ? d.attackerEnt : d.victimEnt;
        appendHl(MotionAnomalyKind::UberDrop, creditEnt, d.serverTick, d.serverTick,
            100.0, 1u, 95, "[Uber Drop 100%]");
      }
      // Sniper Air Headshot kill (headshot on airborne target >= 170 HU)
      if (d.attackerEnt > 0 && d.attackerEnt != d.victimEnt
          && (d.customKill == kTfCustomHeadshot || d.customKill == kTfCustomHeadshotDecap)
          && (isSniperHeadshotWeaponId(d.weaponId) || isSniperHeadshotWeaponName(d.weapon))) {
        const int aCls = attackerClassAtTick(d.attackerEnt, d.serverTick);
        if (aCls <= 0 || aCls == 2) {
          const float heightHu = victimAirshotHeightHu(d.victimEnt, d.serverTick);
          if (heightHu >= kLogsTfMinAirshotHeightHu) {
            d.airHeadshotKill = true;
            appendHl(MotionAnomalyKind::AirHeadshot, d.attackerEnt, d.serverTick, d.serverTick,
                static_cast<double>(std::floor(heightHu)), 1u, 92,
                fmtTag("[Air Headshot %s %du]", d.weapon.c_str(), static_cast<int>(std::floor(heightHu))));
          }
        }
      }
      // Airshot weapon kill (not fall damage, logs.tf >= 170 HU, eligible primary weapon, AND direct hit!)
      if (d.attackerEnt > 0 && d.attackerEnt != d.victimEnt
          && (d.damageBits & kDmgFall) == 0
          && (isLogsTfAirshotWeaponId(d.weaponId) || isLogsTfAirshotWeaponName(d.weapon))
          && isLogsTfAirshotClass(d.attackerEnt, d.serverTick, d.weaponId)) {
        const float heightHu = victimAirshotHeightHu(d.victimEnt, d.serverTick);
        if (heightHu >= kLogsTfMinAirshotHeightHu) {
          bool directConfirmed = (d.weaponId == 58 || d.weapon.find("crossbow") != std::string::npos);
          if (!directConfirmed) {
            float exDist = 1e9f;
            const int exVerdict = checkExplosionDirectHit(d.victimEnt, d.serverTick, exDist);
            if (exVerdict == 1) {
              directConfirmed = true;
            } else if (exVerdict == 0) {
              // No explosion TE: require a matching direct-hit verified player_hurt within +/-2 ticks.
              for (const auto& h : airHurts) {
                if (h.attackerEnt == d.attackerEnt && h.victimEnt == d.victimEnt
                    && std::abs(h.serverTick - d.serverTick) <= 2) {
                  directConfirmed = true;
                  break;
                }
              }
            }
          }
          if (directConfirmed) {
            d.airshotKill = true;
            appendHl(MotionAnomalyKind::AirshotKill, d.attackerEnt, d.serverTick, d.serverTick,
                static_cast<double>(std::floor(heightHu)), 1u, 90,
                fmtTag("[Airshot Kill %s %du]", d.weapon.c_str(), static_cast<int>(std::floor(heightHu))));
          }
        }
      }
    }
    // Sniper Air Headshot non-lethal hits (deduplicated against AirHeadshot kills within +/-6 ticks)
    std::map<std::pair<std::int32_t, std::int32_t>, std::int32_t> lastAirHsTick;
    for (const auto& h : airHeadshotHurts) {
      const auto pairKey = std::make_pair(h.attackerEnt, h.victimEnt);
      const auto prev = lastAirHsTick.find(pairKey);
      if (prev != lastAirHsTick.end() && h.serverTick - prev->second <= kAirDedupTicks) continue;
      lastAirHsTick[pairKey] = h.serverTick;
      bool coveredByHsKill = false;
      for (const auto& d : deaths) {
        if (d.serverTick < h.serverTick - 6) continue;
        if (d.serverTick > h.serverTick + 6) break;
        if (d.airHeadshotKill && d.attackerEnt == h.attackerEnt && d.victimEnt == h.victimEnt) {
          coveredByHsKill = true;
          break;
        }
      }
      if (!coveredByHsKill) {
        appendHl(MotionAnomalyKind::AirHeadshot, h.attackerEnt, h.serverTick, h.serverTick,
            static_cast<double>(h.heightHu), 0u, 88,
            fmtTag("[Air Headshot %d %du]", h.damage, h.heightHu));
      }
    }
    for (const auto& [attackerEnt, ticks] : killsByAttacker) {
      std::size_t runStart = 0;
      for (std::size_t i = 1; i <= ticks.size(); ++i) {
        const bool breaks = (i == ticks.size()) || (ticks[i] - ticks[i - 1] > kMultiKillGapTicks);
        if (!breaks) continue;
        const std::size_t count = i - runStart;
        if (count >= 3) {
          const int conf = static_cast<int>((std::min<std::size_t>)(99u, 70u + count * 6u));
          appendHl(MotionAnomalyKind::MultiKill, attackerEnt, ticks[runStart], ticks[i - 1],
              static_cast<double>(count), static_cast<std::uint32_t>(count), conf,
              fmtTag("[%zuK]", count));
        }
        runStart = i;
      }
    }

    // Airshot hits -> promote to FallKill / AssistKill or keep as AirshotHit (survived)
    std::map<std::pair<std::int32_t, std::int32_t>, std::int32_t> lastAirHurtTick;
    for (const auto& h : airHurts) {
      const auto pairKey = std::make_pair(h.attackerEnt, h.victimEnt);
      const auto prev = lastAirHurtTick.find(pairKey);
      if (prev != lastAirHurtTick.end() && h.serverTick - prev->second <= kAirDedupTicks) continue;
      lastAirHurtTick[pairKey] = h.serverTick;

      bool coveredByKill = false;
      bool hasFallKill = false;
      bool hasAssistKill = false;
      std::int32_t deathTick = h.serverTick;
      for (const auto& d : deaths) {
        if (d.serverTick < h.serverTick - 6) continue;
        if (d.serverTick > h.serverTick + kAirFollowupTicks) break;
        if (d.victimEnt != h.victimEnt) continue;
        if (d.attackerEnt == h.attackerEnt && d.serverTick <= h.serverTick + kAirDedupTicks) {
          coveredByKill = true;
          break;
        }
        const bool isFall = (d.damageBits & kDmgFall) != 0
            || d.weapon == "world" || d.weapon == "fall";
        if (isFall) {
          hasFallKill = true;
          deathTick = d.serverTick;
          break;
        }
        if (d.attackerEnt > 0 && d.attackerEnt != h.attackerEnt) {
          hasAssistKill = true;
          deathTick = d.serverTick;
          break;
        }
      }
      if (coveredByKill) continue;
      if (hasFallKill) {
        appendHl(MotionAnomalyKind::AirshotFallKill, h.attackerEnt, h.serverTick, deathTick,
            static_cast<double>(h.heightHu), 1u, 85,
            fmtTag("[Airshot Fall %d %du]", h.damage, h.heightHu));
      } else if (hasAssistKill) {
        appendHl(MotionAnomalyKind::AirshotAssistKill, h.attackerEnt, h.serverTick, deathTick,
            static_cast<double>(h.heightHu), 1u, 80,
            fmtTag("[Airshot Assist %d %du]", h.damage, h.heightHu));
      } else {
        appendHl(MotionAnomalyKind::AirshotHit, h.attackerEnt, h.serverTick, h.serverTick,
            static_cast<double>(h.heightHu), 0u, 70,
            fmtTag("[Airshot Hit %d %du]", h.damage, h.heightHu));
      }
    }
  }
  std::sort(report.anomalies.begin(), report.anomalies.end(),
      [](const auto& left, const auto& right) {
        return left.startTick != right.startTick
            ? left.startTick < right.startTick
            : static_cast<int>(left.kind) < static_cast<int>(right.kind);
      });
}

std::vector<std::string> formatMotionDetectLines(const MotionDetectReport& report) {
  std::vector<std::string> lines;
  char buffer[512];
  const auto num = [](double value) {
    char text[64];
    std::snprintf(text, sizeof(text), "%.2f", value);
    return std::string(text);
  };
  std::snprintf(buffer, sizeof(buffer),
      "motion-detect thresholds stallGap=%d stallMin=%d teleportPerTick=%s teleportSum=%s sceneReset=%zu sharpTurn=%s",
      report.thresholds.stallGapTicks, report.thresholds.stallMinTicks,
      num(report.thresholds.teleportUnitsPerTick).c_str(),
      num(report.thresholds.teleportMinSumUnits).c_str(),
      report.thresholds.teleportSceneResetEntities,
      num(report.thresholds.sharpTurnDegPerTick).c_str());
  lines.emplace_back(buffer);
  std::snprintf(buffer, sizeof(buffer),
      "motion-detect dataPackets=%zu stalls=%zu teleports=%zu sharpTurns=%zu sceneResets=%zu respawns=%zu candidates=%zu omitted=%zu wlRespawn=%zu wlTp=%zu wlRound=%zu wlPvs=%zu wlBlast=%zu wlView=%zu",
      report.dataPackets, report.stalls, report.teleports, report.sharpTurns,
      report.sceneResets, report.respawnsDemoted, report.teleportCandidates, report.teleportsOmitted,
      report.whitelistedRespawns, report.whitelistedTeleports, report.whitelistedRoundSwitches,
      report.whitelistedPvsOrGaps, report.whitelistedBlastJumps, report.whitelistedViewSwitches);
  lines.emplace_back(buffer);
  for (const MotionAnomaly& anomaly : report.anomalies) {
    std::snprintf(buffer, sizeof(buffer),
        "motion-anomaly class=%s severity=%s conf=%d start=%d end=%d duration=%d entity=%d metric=%s tag=%s",
        motionAnomalyKindName(anomaly.kind), anomalySeverityName(anomaly.severity),
        anomaly.confidence, anomaly.startTick, anomaly.endTick,
        anomaly.durationTicks, anomaly.entity, num(anomaly.metric).c_str(),
        anomaly.contextTag.c_str());
    lines.emplace_back(buffer);
  }
  for (const MotionAnomaly& hint : report.hints) {
    std::snprintf(buffer, sizeof(buffer),
        "motion-hint class=%s tick=%d entity=%d metric=%s",
        motionAnomalyKindName(hint.kind), hint.startTick, hint.entity, num(hint.metric).c_str());
    lines.emplace_back(buffer);
  }
  return lines;
}

MotionViewHistory buildMotionViewHistory(const DemoMotionCensus& census,
    std::int32_t entity, std::int32_t firstTick, std::int32_t lastTick,
    const MotionDetectThresholds& thresholds) {
  MotionViewHistory history;
  history.entity = entity;
  history.firstTick = firstTick;
  history.lastTick = lastTick;
  if (entity < 0 || lastTick < firstTick) return history;
  const std::int64_t span = static_cast<std::int64_t>(lastTick) - static_cast<std::int64_t>(firstTick);
  if (span > 8000000) return history;
  history.valid = true;

  const auto found = census.playerSpans.find(entity);
  const std::vector<DemoTickSpan> empty;
  const std::vector<DemoTickSpan>& spans = found == census.playerSpans.end() ? empty : found->second;
  history.writeSpans = spans.size();
  if (!spans.empty()) history.lastWriteTick = spans.back().last;
  constexpr std::int32_t kPresenceWindowGap = 66;
  std::vector<DemoTickSpan> windows;
  for (const DemoTickSpan& write : spans) {
    if (!windows.empty() && write.first - windows.back().last <= kPresenceWindowGap) {
      if (write.last > windows.back().last) windows.back().last = write.last;
      continue;
    }
    windows.push_back(write);
  }

  std::vector<const DemoMotionLifeEdge*> edges;
  for (const DemoMotionLifeEdge& edge : census.lifeEdges) {
    if (edge.entity == entity) edges.push_back(&edge);
  }

  std::size_t spanIndex = 0;
  std::size_t edgeIndex = 0;
  bool dead = false;
  std::size_t lastDataSpan = static_cast<std::size_t>(-1);
  MotionViewPresenceState state = MotionViewPresenceState::NoData;
  const auto push = [&history](MotionViewPresenceState runState, std::int32_t start,
                               std::int32_t end) {
    if (runState == MotionViewPresenceState::NoData) {
      history.noDataTicks += static_cast<std::size_t>(end - start + 1);
      return;
    }
    if (runState == MotionViewPresenceState::Alive) {
      history.aliveTicks += static_cast<std::size_t>(end - start + 1);
    } else {
      history.deadTicks += static_cast<std::size_t>(end - start + 1);
    }
    if (!history.presence.empty() && history.presence.back().state == runState
        && history.presence.back().endTick + 1 == start) {
      history.presence.back().endTick = end;
      return;
    }
    MotionViewPresence run;
    run.startTick = start;
    run.endTick = end;
    run.state = runState;
    history.presence.push_back(run);
  };

  std::int32_t runStart = firstTick;
  for (std::int32_t tick = firstTick; tick <= lastTick; ++tick) {
    while (spanIndex < windows.size() && windows[spanIndex].last < tick) ++spanIndex;
    const bool haveData = spanIndex < windows.size() && windows[spanIndex].first <= tick;
    if (haveData && spanIndex != lastDataSpan) {
      lastDataSpan = spanIndex;
      dead = false;
    }
    while (edgeIndex < edges.size() && edges[edgeIndex]->tick <= tick) {
      dead = edges[edgeIndex]->life != 0;
      ++edgeIndex;
    }
    MotionViewPresenceState next = MotionViewPresenceState::NoData;
    if (haveData) {
      next = dead ? MotionViewPresenceState::Dead : MotionViewPresenceState::Alive;
    } else if (dead) {
      next = MotionViewPresenceState::Dead;
    }
    if (next != state) {
      if (tick > runStart) push(state, runStart, tick - 1);
      state = next;
      runStart = tick;
    }
  }
  push(state, runStart, lastTick);

  history.turns.reserve(census.turnRates.size() / 8);
  for (const DemoMotionRate& rate : census.turnRates) {
    if (rate.entity != entity) continue;
    if (rate.tick < firstTick || rate.tick > lastTick) continue;
    MotionViewTurn turn;
    turn.tick = rate.tick;
    turn.degrees = static_cast<double>(rate.perTick);
    turn.overThreshold = turn.degrees > thresholds.sharpTurnDegPerTick;
    if (turn.overThreshold) ++history.turnsOverThreshold;
    if (turn.degrees > history.maxDegrees) history.maxDegrees = turn.degrees;
    history.turns.push_back(turn);
  }
  return history;
}

}  // namespace tf2::native
