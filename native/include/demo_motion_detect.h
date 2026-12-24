// A2 (2026-11-23, docs/UI-SHELL-DESIGN-2026-11-22.md section 9.4): anomaly detection
// and T9.1-T9.3 competitive anti-cheat detection matrix.
#ifndef TF2_NATIVE_DEMO_MOTION_DETECT_H
#define TF2_NATIVE_DEMO_MOTION_DETECT_H

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "demo_tick_audit.h"

namespace tf2::native {

struct CollisionWorld;

struct MotionDetectThresholds {
  std::int32_t stallGapTicks = 3;
  std::int32_t stallMinTicks = 16;
  double teleportUnitsPerTick = 120.0;
  double teleportMinSumUnits = 240.0;
  std::size_t teleportSceneResetEntities = 2;
  std::size_t teleportMaxReported = 8;
  std::int32_t respawnWindowTicks = 1200;
  // T9.1: AuditContextGuard window (+/-6 ticks) and unforced single-tick jump floor.
  std::int32_t contextGuardWindowTicks = 10;
  double teleporterExitRadius = 64.0;
  double unforcedSingleTickJumpUnits = 256.0;
  std::int32_t maxContinuousDtTicks = 4;
  // DET-1: sharp turns >= 180 deg/tick (alive, in-PVS, non-bot), drawn on the
  // turn-rate hint curve rather than promoted into red player anomalies.
  double sharpTurnDegPerTick = 180.0;
  // DET-1: RapidFire (doubletap) is opt-in and off by default.
  bool rapidFireEnabled = false;
  // DET-1: global sliding-window player qualification (ticks, min hits).
  // OutOfBoundsPitch is exempt and qualifies on any single sample.
  std::int32_t qualificationWindowTicks = 20000;
  std::size_t qualificationMinHits = 2;
  // TL-2 / T9.3: merge adjacent anomalies of the same qualified player into moments.
  std::int32_t momentMergeGapTicks = 132;
  std::int32_t slidingWindowTicks = 165;  // 2.5s at 66.67 Hz
  // T9.2 competitive anti-cheat thresholds:
  double silentAimMinSnapDeg = 15.0;
  double silentAimMaxResidualDeg = 3.0;
  double aimLockMaxErrorDeg = 1.0;
  std::int32_t aimLockMinTicks = 12;
  double aimLockMinCorrelation = 0.96;
  double oobPitchLimitDeg = 90.5;
  double oobRollLimitDeg = 1.0;
  std::int32_t triggerbotMaxDelayTicks = 2;
  std::size_t triggerbotMinInstances = 4;
  std::size_t bhopMinConsecutive = 6;
  std::int32_t wallPreAimMinTicks = 100;       // ~1.5s at 66.67 Hz
  std::int32_t wallPreAimPeekHitMaxTicks = 7;  // ~100ms
};

enum class MotionAnomalyKind {
  Stall = 0,
  Teleport = 1,
  SharpTurn = 2,
  RapidFire = 3,
  OutOfBoundsPitch = 4,
  SilentAim = 5,
  AimLock = 6,
  Triggerbot = 7,
  BhopWarp = 8,
  WallPreAim = 9,
  CritHack = 10,
  FakeLag = 11,
  AntiBackstab = 12,
  Spinbot = 13,
  // Highlight jump nodes (displayed alongside anomalies with distinct colours)
  MultiKill = 14,
  AirshotHit = 15,
  AirshotKill = 16,
  AirshotFallKill = 17,
  AirshotAssistKill = 18,
  UberDrop = 19,
  AirHeadshot = 20
};

inline bool isHighlightAnomalyKind(MotionAnomalyKind kind) {
  const int v = static_cast<int>(kind);
  return v >= static_cast<int>(MotionAnomalyKind::MultiKill)
      && v <= static_cast<int>(MotionAnomalyKind::AirHeadshot);
}

enum class AnomalySeverity {
  Low = 0,     // < 45 (Yellow / hint)
  Medium = 1,  // 45-74 (Orange / suspicious)
  High = 2     // >= 75 (Red / high risk)
};

inline AnomalySeverity severityForConfidence(int confidence) {
  if (confidence >= 75) return AnomalySeverity::High;
  if (confidence >= 45) return AnomalySeverity::Medium;
  return AnomalySeverity::Low;
}

const char* anomalySeverityName(AnomalySeverity severity);

// T9.1: Whitelist gate filtering legitimate TF2 state transitions (+/-6 ticks)
// and normalizing yaw deltas with remainderf(yaw1 - yaw0, 360.0f).
enum class AuditWhitelistReason {
  None = 0,
  Respawn = 1,
  RoundSwitch = 2,
  Teleporter = 3,
  ClassOrLoadout = 4,
  NetworkGapOrPvs = 5,
  BlastJump = 6,
  SpectatorOrDeathCam = 7
};

class AuditContextGuard {
 public:
  explicit AuditContextGuard(const MotionDetectThresholds& thresholds = {});

  void build(const DemoMotionCensus& census, const DemoNetworkSummary* summary);

  static float normalizeYawDelta(float yaw0, float yaw1) {
    return std::remainderf(yaw1 - yaw0, 360.0f);
  }

  AuditWhitelistReason checkMoveWhitelist(std::int32_t entity, std::int32_t tick,
      std::int32_t dtTicks, double posX, double posY, double posZ,
      double jumpUnits, double prevVx, double prevVy, double prevVz,
      double curVx, double curVy, double curVz, std::int32_t team,
      std::uint32_t cond, std::uint32_t condEx2) const;

  AuditWhitelistReason checkViewWhitelist(std::int32_t entity, std::int32_t tick,
      std::int32_t dtTicks, std::int32_t observerMode, std::uint32_t cond = 0) const;

 private:
  struct TickRange {
    std::int32_t first = 0;
    std::int32_t last = 0;
    AuditWhitelistReason reason = AuditWhitelistReason::None;
  };
  struct TeleporterBox {
    std::int32_t team = 0;
    std::int32_t firstTick = 0;
    std::int32_t lastTick = 0;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
  };

  static bool containsTick(const std::vector<TickRange>& ranges, std::int32_t tick,
      AuditWhitelistReason* reasonOut = nullptr);
  void addRange(std::map<std::int32_t, std::vector<TickRange>>& target,
      std::int32_t entity, std::int32_t centerTick, AuditWhitelistReason reason);

  MotionDetectThresholds thresholds_;
  std::vector<TickRange> globalRoundSwitches_;
  std::map<std::int32_t, std::vector<TickRange>> moveRangesByEntity_;
  std::map<std::int32_t, std::vector<TickRange>> viewRangesByEntity_;
  std::map<std::int32_t, std::vector<TickRange>> blastHurtByEntity_;
  std::vector<TeleporterBox> teleporterExits_;
};

struct MotionAnomaly {
  MotionAnomalyKind kind = MotionAnomalyKind::Stall;
  std::int32_t startTick = 0;
  std::int32_t endTick = 0;
  std::int32_t durationTicks = 0;
  std::int32_t entity = -1;
  double metric = 0.0;
  std::uint32_t userId = 0;
  AnomalySeverity severity = AnomalySeverity::Low;
  int confidence = 0;
  std::uint32_t associatedKills = 0;
  double peakAngularVel = 0.0;
  double minAngularError = 0.0;
  double snapBackResidual = 0.0;
  std::string contextTag;
};

const char* motionAnomalyKindName(MotionAnomalyKind kind);

struct MotionDetectReport {
  MotionDetectThresholds thresholds;
  std::vector<MotionAnomaly> anomalies;  // qualified player anomalies, ordered by start tick
  std::vector<MotionAnomaly> hints;      // teleports & sharp turns, ordered by tick
  std::size_t dataPackets = 0;
  std::size_t stalls = 0;                // recording integrity: packet stall runs (not player anomalies)
  std::int32_t maxStallTicks = 0;
  std::size_t teleports = 0;
  std::size_t sharpTurns = 0;
  std::size_t sceneResets = 0;      // ticks demoted because too many entities jumped
  std::size_t respawnsDemoted = 0;  // steps demoted because the player was dead/respawning
  std::size_t teleportCandidates = 0;  // steps above the per-tick floor, before grouping
  std::size_t teleportsOmitted = 0;    // detected, not reported (see teleportMaxReported)
  std::size_t playersFilteredOut = 0;  // isolated hits dropped by sliding-window qualification
  std::size_t momentsMerged = 0;       // adjacent qualified player anomalies merged into moments
  // T9.1 whitelist audit counters:
  std::size_t whitelistedRespawns = 0;
  std::size_t whitelistedTeleports = 0;
  std::size_t whitelistedRoundSwitches = 0;
  std::size_t whitelistedPvsOrGaps = 0;
  std::size_t whitelistedBlastJumps = 0;
  std::size_t whitelistedViewSwitches = 0;
};

MotionDetectReport detectMotionAnomalies(const std::vector<DemoTickAuditPacketRow>& packets,
    const DemoMotionCensus& census, const MotionDetectThresholds& thresholds = {},
    const DemoNetworkSummary* summary = nullptr,
    const CollisionWorld* collisionWorld = nullptr);
void filterMotionReview(MotionDetectReport& report);
void addPlayerAuditFindings(MotionDetectReport& report, const DemoTickAuditReport& audit,
    const DemoMotionCensus& census, const DemoNetworkSummary& summary,
    const MotionDetectThresholds& thresholds = {});

enum class MotionViewPresenceState { NoData = 0, Alive = 1, Dead = 2 };

struct MotionViewPresence {
  std::int32_t startTick = 0;  // inclusive
  std::int32_t endTick = 0;    // inclusive
  MotionViewPresenceState state = MotionViewPresenceState::NoData;
};

struct MotionViewTurn {
  std::int32_t tick = 0;
  double degrees = 0.0;  // per server tick
  bool overThreshold = false;
};

struct MotionViewHistory {
  bool valid = false;
  std::int32_t entity = -1;
  std::int32_t firstTick = 0;
  std::int32_t lastTick = 0;
  std::int32_t lastWriteTick = -1;
  std::size_t writeSpans = 0;
  std::vector<MotionViewPresence> presence;  // merged runs, cover [firstTick, lastTick]
  std::vector<MotionViewTurn> turns;
  std::size_t aliveTicks = 0;
  std::size_t deadTicks = 0;
  std::size_t noDataTicks = 0;
  std::size_t turnsOverThreshold = 0;
  double maxDegrees = 0.0;
};

MotionViewHistory buildMotionViewHistory(const DemoMotionCensus& census,
    std::int32_t entity, std::int32_t firstTick, std::int32_t lastTick,
    const MotionDetectThresholds& thresholds = {});

std::vector<std::string> formatMotionDetectLines(const MotionDetectReport& report);

}  // namespace tf2::native

#endif  // TF2_NATIVE_DEMO_MOTION_DETECT_H
