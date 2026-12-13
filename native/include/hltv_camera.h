#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace tf2::native {

// Pure standalone HLTV chase camera math extracted from [S] game/client/hltvcamera.cpp
// and TF2 view vectors [S] game/shared/shareddefs.h + game/shared/tf/tf_gamerules.cpp.
// Zero renderer / main.cpp / collision_world dependency; the hull sweep is injected
// via HltvHullTraceFn.

// [S] game/client/hltvcamera.cpp:30,93 (CHASE_CAM_DISTANCE / Reset m_flDistance).
inline constexpr float kHltvChaseDistance = 96.0f;
// [S] game/client/hltvcamera.cpp:227 (m_flLastDistance += gpGlobals->frametime * 32.0f).
inline constexpr float kHltvChaseGrowRate = 32.0f;
// [S] game/client/hltvcamera.cpp:31,33-34 (WALL_OFFSET = 6.0f, WALL_MIN/MAX = +/-6).
inline constexpr float kHltvHullHalfExtent = 6.0f;
inline constexpr float kHltvSweepStep = 1.0f;

// TF2 g_TFViewVectors constants: [S] game/shared/shareddefs.h:74,80,85 and
// [S] game/shared/tf/tf_gamerules.cpp:1068-1082. Class-independent constants;
// target m_vecViewOffset[2] is explicitly forbidden on the HLTV path (R-1 #2).
inline constexpr float kHltvViewHeightStand = 72.0f;
inline constexpr float kHltvViewHeightDuck = 45.0f;
inline constexpr float kHltvViewHeightDead = 14.0f;

// [S] game/client/hltvcamera.cpp:201-204 (dead target adds +15 deg pitch).
inline constexpr float kHltvDeadPitchDegrees = 15.0f;

// Maximum tick jump treated as continuous playback before issuing a seek reset.
inline constexpr std::int32_t kHltvMaxContinuousTickDelta = 240;

struct HltvHullTraceResult {
  float fraction = 1.0f;
  float endPosition[3] = {0.0f, 0.0f, 0.0f};
  float normal[3] = {0.0f, 0.0f, 0.0f};
  bool startSolid = false;
};

// Injected +/- hullHalf sweep callback (world-brush scope for v0.1, D-50).
// Returning false signals "no collision world / trace unavailable" (fail-closed).
using HltvHullTraceFn = bool (*)(const float origin[3], const float end[3],
    float hullHalf, float sweepStep, void* user, HltvHullTraceResult& out);

enum class HltvTargetStatus {
  Ok,
  SkipNoTarget,  // target index <= 0 ([S] hltvcamera.cpp:113)
  Hold,          // dormant-proxy / missing pose ([S] hltvcamera.cpp:122)
  Refused        // hard refusal (not-player, no-life-state, observer-unknown, observing)
};

enum class HltvYawSource {
  Eye,
  Body
};

struct HltvTargetInput {
  HltvTargetStatus status = HltvTargetStatus::SkipNoTarget;
  const char* reason = "no-target-selected";
  std::int32_t index = -1;
  // Target render origin ([S] hltvcamera.cpp:125 GetRenderOrigin).
  // Must NOT pre-add m_vecViewOffset[2]; hltvViewHeight() adds 72/45/14.
  float origin[3] = {0.0f, 0.0f, 0.0f};
  float yaw = 0.0f;
  HltvYawSource yawSource = HltvYawSource::Eye;
  bool alive = false;
  bool dead = false;
  bool flagsKnown = false;
  bool ducking = false;
};

// Persistent distance & pose state across frames ([S] hltvcamera.cpp:87-105).
struct HltvCameraState {
  float lastDistance = kHltvChaseDistance;
  std::int32_t lastTick = -1;
  std::int32_t targetIndex = -1;
  std::uint64_t frames = 0;
  bool hasPose = false;
  bool hullAnnounced = false;
  float eye[3] = {0.0f, 0.0f, 0.0f};
  float pitch = 0.0f;
  float yaw = 0.0f;
};

enum class HltvStepAction {
  Applied,
  Hold,
  Skip,
  Refused
};

struct HltvStepOutput {
  HltvStepAction action = HltvStepAction::Refused;
  bool poseUpdated = false;
  bool hasPose = false;
  float eye[3] = {0.0f, 0.0f, 0.0f};
  float pitch = 0.0f;
  float yaw = 0.0f;
  float targetEye[3] = {0.0f, 0.0f, 0.0f};
  float viewHeight = kHltvViewHeightStand;  // emitted as the named vh= field at the end of the chase line
  float distWanted = kHltvChaseDistance;
  float distTrace = 0.0f;
  float distApplied = 0.0f;
  float lastBefore = kHltvChaseDistance;
  float lastAfter = kHltvChaseDistance;
  float grow = 0.0f;
  float dt = 0.0f;
  float traceFraction = 1.0f;
  bool hit = false;
  bool startSolid = false;
  std::int32_t tick = 0;
  std::int32_t anchorTick = 0;
  std::int32_t dtTicks = 0;
  double tickRate = 0.0;
  std::uint64_t frames = 0;
  std::vector<std::string> traceLines;
};

// TF2 view height from g_TFViewVectors ([S] shareddefs.h:74,80,85;
// tf_gamerules.cpp:1069,1076,1081). Dead height (14) wins over ducking (45).
float hltvViewHeight(bool dead, bool ducking);

// HLTV chase pitch in auto-director single-target mode ([S] hltvcamera.cpp:190,201-204):
// 0.0 deg when alive, 15.0 deg when dead. Roll is always 0.0 deg.
float hltvChasePitch(bool dead);

// Source AngleVectors forward unit vector for pitch/yaw with zero roll.
bool hltvCameraForward(float pitchDegrees, float yawDegrees, float outForward[3]);

// Resets HLTV camera state to [S] hltvcamera.cpp:87-105 initial values.
void hltvResetState(HltvCameraState& state);

// Advances the HLTV chase state machine by one frame using tick-driven demo
// time (D-49: dt = dtTicks / tickRate) and an injected world-brush hull trace
// (D-50: hullScope=world).
HltvStepOutput stepHltvChaseCamera(HltvCameraState& state,
    const HltvTargetInput& target, std::int32_t tick, double tickRate,
    HltvHullTraceFn trace, void* traceUser);

// Trace formatting helpers matching the L14 R1-c / R1-e contract.
std::string formatHltvHullAnnounce(bool available);
std::string formatHltvResetLine(std::int32_t tick, const char* reason);
std::string formatHltvChaseSuccessLine(const HltvTargetInput& target,
    const HltvStepOutput& step);
std::string formatHltvChaseRefusedLine(std::int32_t tick, const char* reason,
    bool hullAvailable, bool startSolid = false);
std::string formatHltvChaseHoldLine(std::int32_t tick, std::int32_t targetIndex,
    const char* reason, bool hullAvailable);
std::string formatHltvChaseSkipLine(std::int32_t tick, const char* reason);

}  // namespace tf2::native
