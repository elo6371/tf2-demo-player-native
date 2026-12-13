#include "hltv_camera.h"

#include <cmath>
#include <cstdio>
#include <utility>

namespace tf2::native {
namespace {

constexpr float kDegToRad = 0.01745329251994329577f;

const char* nonEmptyOr(const char* text, const char* fallback) {
  return (text != nullptr && text[0] != '\0') ? text : fallback;
}

bool finiteVec3(const float v[3]) {
  return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

void copyHeldPose(const HltvCameraState& state, HltvStepOutput& out) {
  out.hasPose = state.hasPose;
  if (!state.hasPose) return;
  for (int axis = 0; axis < 3; ++axis) {
    out.eye[axis] = state.eye[axis];
  }
  out.pitch = state.pitch;
  out.yaw = state.yaw;
}

HltvStepOutput refuseStep(HltvCameraState& state, std::int32_t tick,
    double tickRate, const char* reason, bool hullAvailable, bool startSolid,
    std::vector<std::string>&& prefixLines) {
  state.hasPose = false;
  HltvStepOutput out;
  out.action = HltvStepAction::Refused;
  out.poseUpdated = false;
  out.hasPose = false;
  out.startSolid = startSolid;
  out.tick = tick;
  out.anchorTick = tick;
  out.dtTicks = 0;
  out.tickRate = tickRate;
  out.frames = state.frames;
  out.lastBefore = state.lastDistance;
  out.lastAfter = state.lastDistance;
  out.traceLines = std::move(prefixLines);
  out.traceLines.push_back(
      formatHltvChaseRefusedLine(tick, reason, hullAvailable, startSolid));
  return out;
}

}  // namespace

float hltvViewHeight(bool dead, bool ducking) {
  // [S] game/client/hltvcamera.cpp:127-138, [S] game/shared/shareddefs.h:74,80,85,
  // [S] game/shared/tf/tf_gamerules.cpp:1069,1076,1081 (dead 14 > duck 45 > stand 72).
  if (dead) return kHltvViewHeightDead;
  return ducking ? kHltvViewHeightDuck : kHltvViewHeightStand;
}

float hltvChasePitch(bool dead) {
  // [S] game/client/hltvcamera.cpp:190,201-204 (alive pitch 0, dead angleOffset.x = 15).
  return dead ? kHltvDeadPitchDegrees : 0.0f;
}

bool hltvCameraForward(float pitchDegrees, float yawDegrees, float outForward[3]) {
  // [S] mathlib/mathlib_base.cpp:919-944 AngleVectors (roll = 0).
  if (outForward == nullptr || !std::isfinite(pitchDegrees) || !std::isfinite(yawDegrees)) {
    return false;
  }
  const float sp = std::sin(pitchDegrees * kDegToRad);
  const float cp = std::cos(pitchDegrees * kDegToRad);
  const float sy = std::sin(yawDegrees * kDegToRad);
  const float cy = std::cos(yawDegrees * kDegToRad);
  const float x = cp * cy;
  const float y = cp * sy;
  const float z = -sp;
  const float length = std::sqrt(x * x + y * y + z * z);
  if (!(length > 1e-6f) || !std::isfinite(length)) return false;
  outForward[0] = x / length;
  outForward[1] = y / length;
  outForward[2] = z / length;
  return true;
}

void hltvResetState(HltvCameraState& state) {
  // [S] game/client/hltvcamera.cpp:87-105 C_HLTVCamera::Reset.
  state = HltvCameraState{};
}

HltvStepOutput stepHltvChaseCamera(HltvCameraState& state,
    const HltvTargetInput& target, std::int32_t tick, double tickRate,
    HltvHullTraceFn trace, void* traceUser) {
  const double safeTickRate = (std::isfinite(tickRate) && tickRate > 0.0) ? tickRate : 0.0;

  if (target.status == HltvTargetStatus::SkipNoTarget) {
    // [S] game/client/hltvcamera.cpp:113 (m_iTraget1 == 0 -> no target selected).
    // Preserves any prior held pose while resetting the target/distance anchor.
    state.lastTick = tick;
    state.targetIndex = -1;
    state.lastDistance = kHltvChaseDistance;
    HltvStepOutput out;
    out.action = HltvStepAction::Skip;
    out.poseUpdated = false;
    copyHeldPose(state, out);
    out.tick = tick;
    out.anchorTick = tick;
    out.dtTicks = 0;
    out.tickRate = safeTickRate;
    out.frames = state.frames;
    out.lastBefore = state.lastDistance;
    out.lastAfter = state.lastDistance;
    out.traceLines.push_back(
        formatHltvChaseSkipLine(tick, nonEmptyOr(target.reason, "no-target-selected")));
    return out;
  }

  const std::int32_t previousTick = state.lastTick;
  state.lastTick = tick;
  const bool hullAvailable = (trace != nullptr);
  std::vector<std::string> lines;
  if (!state.hullAnnounced) {
    state.hullAnnounced = true;
    lines.push_back(formatHltvHullAnnounce(hullAvailable));
  }

  // [S] game/client/hltvcamera.cpp:593 resets m_flLastDistance = m_flDistance whenever
  // SetPrimaryTarget is handed a different entity -- and it never asks whether a target
  // was held before, so the FIRST selection (state.targetIndex == -1 -> n) resets too.
  // A "was a target already held?" guard here would be a branch with no [S] counterpart, and
  // the trace line it suppresses is exactly the observable difference a parity run would
  // then have to explain away. The reset is also harmless on the first selection: the
  // value it writes is the same 96 the state was initialised with (hltvResetState).
  bool targetChanged = false;
  if (target.index >= 0 && target.index != state.targetIndex) {
    targetChanged = true;
    state.lastDistance = kHltvChaseDistance;
    lines.push_back(formatHltvResetLine(tick, "target-change"));
  }
  if (target.index >= 0) {
    state.targetIndex = target.index;
  }

  if (target.status == HltvTargetStatus::Hold) {
    // [S] game/client/hltvcamera.cpp:122-123 (keep previous pose on dormant/missing pose).
    HltvStepOutput out;
    out.action = HltvStepAction::Hold;
    out.poseUpdated = false;
    copyHeldPose(state, out);
    out.tick = tick;
    out.anchorTick = tick;
    out.dtTicks = 0;
    out.tickRate = safeTickRate;
    out.frames = state.frames;
    out.lastBefore = state.lastDistance;
    out.lastAfter = state.lastDistance;
    out.traceLines = std::move(lines);
    out.traceLines.push_back(formatHltvChaseHoldLine(
        tick, target.index, nonEmptyOr(target.reason, "dormant-proxy"), hullAvailable));
    return out;
  }

  if (target.status == HltvTargetStatus::Refused) {
    return refuseStep(state, tick, safeTickRate,
        nonEmptyOr(target.reason, "refused"), hullAvailable, false, std::move(lines));
  }

  if (target.alive == target.dead) {
    return refuseStep(state, tick, safeTickRate,
        "invalid-life-state", hullAvailable, false, std::move(lines));
  }
  if (!finiteVec3(target.origin) || !std::isfinite(target.yaw)) {
    return refuseStep(state, tick, safeTickRate,
        "invalid-view", hullAvailable, false, std::move(lines));
  }

  const float viewHeight = hltvViewHeight(target.dead, target.ducking);
  const float pitch = hltvChasePitch(target.dead);
  float forward[3] = {0.0f, 0.0f, -1.0f};
  if (!hltvCameraForward(pitch, target.yaw, forward)) {
    return refuseStep(state, tick, safeTickRate,
        "invalid-view", hullAvailable, false, std::move(lines));
  }

  // [S] game/client/hltvcamera.cpp:125-138,214 (targetOrigin + viewHeight, wanted = -96 * forward).
  const float targetEye[3] = {
      target.origin[0], target.origin[1], target.origin[2] + viewHeight};
  float wanted[3] = {0.0f, 0.0f, 0.0f};
  for (int axis = 0; axis < 3; ++axis) {
    wanted[axis] = targetEye[axis] - kHltvChaseDistance * forward[axis];
  }
  if (!finiteVec3(targetEye) || !finiteVec3(wanted)) {
    return refuseStep(state, tick, safeTickRate,
        "invalid-view", hullAvailable, false, std::move(lines));
  }

  if (trace == nullptr) {
    return refuseStep(state, tick, safeTickRate,
        "no-collision-world", false, false, std::move(lines));
  }

  // [S] game/client/hltvcamera.cpp:221 (UTIL_TraceHull with +/-6 box, world-brush scope D-50).
  HltvHullTraceResult sweep;
  if (!trace(targetEye, wanted, kHltvHullHalfExtent, kHltvSweepStep, traceUser, sweep)) {
    return refuseStep(state, tick, safeTickRate,
        "no-collision-world", true, false, std::move(lines));
  }
  if (!std::isfinite(sweep.fraction) || sweep.fraction < 0.0f || sweep.fraction > 1.0f) {
    return refuseStep(state, tick, safeTickRate,
        "invalid-trace", true, false, std::move(lines));
  }
  if (sweep.startSolid) {
    return refuseStep(state, tick, safeTickRate,
        "start-solid", true, true, std::move(lines));
  }
  if (!finiteVec3(sweep.endPosition)) {
    return refuseStep(state, tick, safeTickRate,
        "invalid-trace", true, false, std::move(lines));
  }

  // [S] game/client/hltvcamera.cpp:224 (dist = length(trace.endpos - targetOrigin1)).
  float distTraceSq = 0.0f;
  for (int axis = 0; axis < 3; ++axis) {
    const float delta = sweep.endPosition[axis] - targetEye[axis];
    distTraceSq += delta * delta;
  }
  const float distTrace = std::sqrt(distTraceSq);
  if (!std::isfinite(distTrace) || distTrace < 0.0f
      || distTrace > kHltvChaseDistance + 0.001f) {
    return refuseStep(state, tick, safeTickRate,
        "invalid-trace", true, false, std::move(lines));
  }

  // D-49: deterministic demo-time dt = dtTicks / tickRate instead of gpGlobals->frametime.
  std::int32_t anchorTick = tick;
  std::int32_t dtTicks = 0;
  bool seekReset = false;
  if (!targetChanged && previousTick >= 0) {
    const std::int32_t deltaTicks = tick - previousTick;
    if (deltaTicks > 0 && deltaTicks <= kHltvMaxContinuousTickDelta) {
      anchorTick = previousTick;
      dtTicks = deltaTicks;
    } else if (deltaTicks < 0 || deltaTicks > kHltvMaxContinuousTickDelta) {
      seekReset = true;
    }
  }
  if (seekReset) {
    state.lastDistance = kHltvChaseDistance;
    lines.push_back(formatHltvResetLine(tick, "seek"));
  }

  const float dt = (safeTickRate > 0.0 && dtTicks > 0)
      ? static_cast<float>(static_cast<double>(dtTicks) / safeTickRate)
      : 0.0f;

  // [S] game/client/hltvcamera.cpp:227-237 (32/s growth with no 16-unit floor;
  // clamped immediately to distTrace on hit).
  const float lastBefore = state.lastDistance;
  const float grown = lastBefore + kHltvChaseGrowRate * dt;
  const float applied = (distTrace > grown) ? grown : distTrace;
  if (!std::isfinite(applied) || applied < 0.0f
      || applied > kHltvChaseDistance + 0.001f) {
    return refuseStep(state, tick, safeTickRate,
        "invalid-distance", true, false, std::move(lines));
  }

  float eye[3] = {0.0f, 0.0f, 0.0f};
  for (int axis = 0; axis < 3; ++axis) {
    eye[axis] = targetEye[axis] - applied * forward[axis];
  }
  if (!finiteVec3(eye)) {
    return refuseStep(state, tick, safeTickRate,
        "non-finite eye", true, false, std::move(lines));
  }

  state.lastDistance = applied;
  for (int axis = 0; axis < 3; ++axis) {
    state.eye[axis] = eye[axis];
  }
  state.pitch = pitch;
  state.yaw = target.yaw;
  state.hasPose = true;
  ++state.frames;

  HltvStepOutput out;
  out.action = HltvStepAction::Applied;
  out.poseUpdated = true;
  out.hasPose = true;
  for (int axis = 0; axis < 3; ++axis) {
    out.eye[axis] = eye[axis];
    out.targetEye[axis] = targetEye[axis];
  }
  out.pitch = pitch;
  out.yaw = target.yaw;
  out.viewHeight = viewHeight;
  out.distWanted = kHltvChaseDistance;
  out.distTrace = distTrace;
  out.distApplied = applied;
  out.lastBefore = lastBefore;
  out.lastAfter = applied;
  out.grow = applied - lastBefore;
  out.dt = dt;
  out.traceFraction = sweep.fraction;
  out.hit = (sweep.fraction < 1.0f);
  out.startSolid = false;
  out.tick = tick;
  out.anchorTick = anchorTick;
  out.dtTicks = dtTicks;
  out.tickRate = safeTickRate;
  out.frames = state.frames;
  out.traceLines = std::move(lines);
  out.traceLines.push_back(formatHltvChaseSuccessLine(target, out));
  return out;
}

std::string formatHltvHullAnnounce(bool available) {
  char buf[128];
  const int n = std::snprintf(buf, sizeof(buf),
      "hltv-hull: available=%d reason=%s",
      available ? 1 : 0,
      available ? "ok" : "no-collision-world");
  if (n <= 0) return {};
  const std::size_t len = static_cast<std::size_t>(n);
  return std::string(buf, len < sizeof(buf) ? len : sizeof(buf) - 1);
}

std::string formatHltvResetLine(std::int32_t tick, const char* reason) {
  char buf[256];
  const int n = std::snprintf(buf, sizeof(buf),
      "hltv-reset: tick=%d reason=%s",
      static_cast<int>(tick),
      nonEmptyOr(reason, "unknown"));
  if (n <= 0) return {};
  const std::size_t len = static_cast<std::size_t>(n);
  return std::string(buf, len < sizeof(buf) ? len : sizeof(buf) - 1);
}

std::string formatHltvChaseSuccessLine(const HltvTargetInput& target,
    const HltvStepOutput& step) {
  char buf[2048];
  const char* yawSource = target.yawSource == HltvYawSource::Eye ? "eye" : "body";
  const char* duckText = target.flagsKnown ? (target.ducking ? "1" : "0") : "unknown";
  const int n = std::snprintf(buf, sizeof(buf),
      "chase: tick=%d mode=hltv dist=%.3f distWanted=%.3f distApplied=%.3f"
      " distTrace=%.3f hit=%d frac=%.4f traced=1 hull=%.1f mask=solid hullScope=world"
      " distanceOverride=0.0 hullTrace=1 startSolid=%d pitch=%.4f yaw=%.4f"
      " roll=0.000 yawSource=%s"
      " eye=%.3f,%.3f,%.3f target=%.3f,%.3f,%.3f frames=%llu"
      " lastBefore=%.3f lastAfter=%.3f grow=%.3f dt=%.6f"
      " anchorTick=%d tickRate=%.6f dtTicks=%d"
      " alive=%d dead=%d duck=%s h=%.1f autoDirector=1 target2=none"
      " vh=%.1f",
      static_cast<int>(step.tick),
      static_cast<double>(step.distApplied),
      static_cast<double>(step.distWanted),
      static_cast<double>(step.distApplied),
      static_cast<double>(step.distTrace),
      step.hit ? 1 : 0,
      static_cast<double>(step.traceFraction),
      static_cast<double>(kHltvHullHalfExtent),
      step.startSolid ? 1 : 0,
      static_cast<double>(step.pitch),
      static_cast<double>(step.yaw),
      yawSource,
      static_cast<double>(step.eye[0]),
      static_cast<double>(step.eye[1]),
      static_cast<double>(step.eye[2]),
      static_cast<double>(step.targetEye[0]),
      static_cast<double>(step.targetEye[1]),
      static_cast<double>(step.targetEye[2]),
      static_cast<unsigned long long>(step.frames),
      static_cast<double>(step.lastBefore),
      static_cast<double>(step.lastAfter),
      static_cast<double>(step.grow),
      static_cast<double>(step.dt),
      static_cast<int>(step.anchorTick),
      step.tickRate,
      static_cast<int>(step.dtTicks),
      target.alive ? 1 : 0,
      target.dead ? 1 : 0,
      duckText,
      static_cast<double>(step.viewHeight),
      static_cast<double>(step.viewHeight));
  if (n <= 0) return {};
  const std::size_t len = static_cast<std::size_t>(n);
  return std::string(buf, len < sizeof(buf) ? len : sizeof(buf) - 1);
}

std::string formatHltvChaseRefusedLine(std::int32_t tick, const char* reason,
    bool hullAvailable, bool startSolid) {
  char buf[256];
  const int n = startSolid
      ? std::snprintf(buf, sizeof(buf),
          "chase: tick=%d refused=%s startSolid=1 hullTrace=%d",
          static_cast<int>(tick),
          nonEmptyOr(reason, "unknown"),
          hullAvailable ? 1 : 0)
      : std::snprintf(buf, sizeof(buf),
          "chase: tick=%d refused=%s hullTrace=%d",
          static_cast<int>(tick),
          nonEmptyOr(reason, "unknown"),
          hullAvailable ? 1 : 0);
  if (n <= 0) return {};
  const std::size_t len = static_cast<std::size_t>(n);
  return std::string(buf, len < sizeof(buf) ? len : sizeof(buf) - 1);
}

std::string formatHltvChaseHoldLine(std::int32_t tick, std::int32_t targetIndex,
    const char* reason, bool hullAvailable) {
  char buf[256];
  const int n = std::snprintf(buf, sizeof(buf),
      "chase-hold: tick=%d target=%d reason=%s hullTrace=%d",
      static_cast<int>(tick),
      static_cast<int>(targetIndex),
      nonEmptyOr(reason, "unknown"),
      hullAvailable ? 1 : 0);
  if (n <= 0) return {};
  const std::size_t len = static_cast<std::size_t>(n);
  return std::string(buf, len < sizeof(buf) ? len : sizeof(buf) - 1);
}

std::string formatHltvChaseSkipLine(std::int32_t tick, const char* reason) {
  char buf[256];
  const int n = std::snprintf(buf, sizeof(buf),
      "chase-skip: tick=%d reason=%s",
      static_cast<int>(tick),
      nonEmptyOr(reason, "no-target-selected"));
  if (n <= 0) return {};
  const std::size_t len = static_cast<std::size_t>(n);
  return std::string(buf, len < sizeof(buf) ? len : sizeof(buf) - 1);
}

}  // namespace tf2::native
