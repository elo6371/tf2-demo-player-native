// hltv_camera_test.cpp -- Standalone unit tests for tf2::native HLTV chase camera (R-2).
// Pure C++17 with injected trace callback; zero main.cpp / Renderer / CollisionWorld deps.
// ASCII only (safe under MSVC /FC /utf-8 /W4 /WX).

#include "hltv_camera.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

namespace {

using namespace tf2::native;

int g_checks = 0;
int g_failures = 0;

void checkTrue(bool cond, const char* expr, int line) {
  ++g_checks;
  if (!cond) {
    ++g_failures;
    std::printf("FAIL %s:%d  %s\n", __FILE__, line, expr);
  }
}

void checkNear(double actual, double expected, double tol, const char* expr, int line) {
  ++g_checks;
  if (!std::isfinite(actual) || std::fabs(actual - expected) > tol) {
    ++g_failures;
    std::printf("FAIL %s:%d  %s = %.9f, expected %.9f (tol %.9f)\n",
        __FILE__, line, expr, actual, expected, tol);
  }
}

void checkContains(const std::string& haystack, const char* needle, int line) {
  ++g_checks;
  if (haystack.find(needle) == std::string::npos) {
    ++g_failures;
    std::printf("FAIL %s:%d  missing token '%s' in '%s'\n",
        __FILE__, line, needle, haystack.c_str());
  }
}

#define ASSERT_TRUE(cond) checkTrue((cond), #cond, __LINE__)
#define ASSERT_NEAR(actual, expected, tol) checkNear(static_cast<double>(actual), static_cast<double>(expected), static_cast<double>(tol), #actual, __LINE__)
#define ASSERT_CONTAINS(str, tok) checkContains((str), (tok), __LINE__)

struct MockTrace {
  bool available = true;
  bool startSolid = false;
  bool returnBadFraction = false;
  bool returnBadEndPos = false;
  float fraction = 1.0f;
  int calls = 0;
  float lastHullHalf = 0.0f;
  float lastSweepStep = 0.0f;
  float lastOrigin[3] = {0.0f, 0.0f, 0.0f};
  float lastEnd[3] = {0.0f, 0.0f, 0.0f};
};

bool mockHullTrace(const float origin[3], const float end[3],
    float hullHalf, float sweepStep, void* user, HltvHullTraceResult& out) {
  MockTrace* ctx = static_cast<MockTrace*>(user);
  if (ctx == nullptr || !ctx->available) return false;
  ++ctx->calls;
  ctx->lastHullHalf = hullHalf;
  ctx->lastSweepStep = sweepStep;
  for (int axis = 0; axis < 3; ++axis) {
    ctx->lastOrigin[axis] = origin[axis];
    ctx->lastEnd[axis] = end[axis];
  }
  out = HltvHullTraceResult{};
  if (ctx->returnBadFraction) {
    out.fraction = 1.5f;
    return true;
  }
  out.startSolid = ctx->startSolid;
  out.fraction = ctx->fraction;
  if (ctx->returnBadEndPos) {
    out.endPosition[0] = origin[0] + 500.0f;
    out.endPosition[1] = origin[1];
    out.endPosition[2] = origin[2];
    return true;
  }
  for (int axis = 0; axis < 3; ++axis) {
    out.endPosition[axis] = origin[axis] + (end[axis] - origin[axis]) * ctx->fraction;
  }
  out.normal[0] = 1.0f;
  return true;
}

HltvTargetInput makeAliveTarget(std::int32_t index, float x, float y, float z,
    float yaw, bool ducking = false, bool flagsKnown = true) {
  HltvTargetInput t;
  t.status = HltvTargetStatus::Ok;
  t.reason = "applied";
  t.index = index;
  t.origin[0] = x;
  t.origin[1] = y;
  t.origin[2] = z;
  t.yaw = yaw;
  t.yawSource = HltvYawSource::Eye;
  t.alive = true;
  t.dead = false;
  t.flagsKnown = flagsKnown;
  t.ducking = ducking;
  return t;
}

HltvTargetInput makeDeadTarget(std::int32_t index, float x, float y, float z,
    float yaw, bool ducking = false) {
  HltvTargetInput t;
  t.status = HltvTargetStatus::Ok;
  t.reason = "applied";
  t.index = index;
  t.origin[0] = x;
  t.origin[1] = y;
  t.origin[2] = z;
  t.yaw = yaw;
  t.yawSource = HltvYawSource::Eye;
  t.alive = false;
  t.dead = true;
  t.flagsKnown = true;
  t.ducking = ducking;
  return t;
}

void testConstantsAndMathHelpers() {
  // TF2 g_TFViewVectors class-independent constants (72 / 45 / 14).
  ASSERT_NEAR(hltvViewHeight(false, false), 72.0f, 1e-6);
  ASSERT_NEAR(hltvViewHeight(false, true), 45.0f, 1e-6);
  ASSERT_NEAR(hltvViewHeight(true, false), 14.0f, 1e-6);
  ASSERT_NEAR(hltvViewHeight(true, true), 14.0f, 1e-6);  // dead wins over ducking

  // Auto-director chase pitch: 0 alive, 15 dead.
  ASSERT_NEAR(hltvChasePitch(false), 0.0f, 1e-6);
  ASSERT_NEAR(hltvChasePitch(true), 15.0f, 1e-6);

  // AngleVectors forward vector.
  float fwd[3] = {0.0f, 0.0f, 0.0f};
  ASSERT_TRUE(hltvCameraForward(0.0f, 0.0f, fwd));
  ASSERT_NEAR(fwd[0], 1.0f, 1e-6);
  ASSERT_NEAR(fwd[1], 0.0f, 1e-6);
  ASSERT_NEAR(fwd[2], 0.0f, 1e-6);

  ASSERT_TRUE(hltvCameraForward(0.0f, 90.0f, fwd));
  ASSERT_NEAR(fwd[0], 0.0f, 1e-6);
  ASSERT_NEAR(fwd[1], 1.0f, 1e-6);
  ASSERT_NEAR(fwd[2], 0.0f, 1e-6);

  ASSERT_TRUE(hltvCameraForward(15.0f, 0.0f, fwd));
  const double deg = 3.14159265358979323846 / 180.0;
  ASSERT_NEAR(fwd[0], std::cos(15.0 * deg), 1e-6);
  ASSERT_NEAR(fwd[1], 0.0f, 1e-6);
  ASSERT_NEAR(fwd[2], -std::sin(15.0 * deg), 1e-6);

  ASSERT_TRUE(!hltvCameraForward(0.0f, 0.0f, nullptr));
  ASSERT_TRUE(!hltvCameraForward(std::numeric_limits<float>::quiet_NaN(), 0.0f, fwd));
  ASSERT_TRUE(!hltvCameraForward(0.0f, std::numeric_limits<float>::infinity(), fwd));

  // State reset matches [S] hltvcamera.cpp:87-105.
  HltvCameraState state;
  state.lastDistance = 24.0f;
  state.lastTick = 500;
  state.targetIndex = 3;
  state.frames = 12;
  state.hasPose = true;
  state.hullAnnounced = true;
  state.eye[0] = 10.0f;
  hltvResetState(state);
  ASSERT_NEAR(state.lastDistance, 96.0f, 1e-6);
  ASSERT_TRUE(state.lastTick == -1);
  ASSERT_TRUE(state.targetIndex == -1);
  ASSERT_TRUE(state.frames == 0);
  ASSERT_TRUE(!state.hasPose);
  ASSERT_TRUE(!state.hullAnnounced);
  ASSERT_NEAR(state.eye[0], 0.0f, 1e-6);
}

void testCleanSky() {
  HltvCameraState state;
  MockTrace mock;
  mock.fraction = 1.0f;
  const double tickRate = 66.0;

  for (int i = 0; i < 32; ++i) {
    const std::int32_t tick = 100 + i;
    const HltvTargetInput target = makeAliveTarget(2, 100.0f + static_cast<float>(i), 200.0f, 10.0f, 0.0f);
    const HltvStepOutput step = stepHltvChaseCamera(state, target, tick, tickRate, mockHullTrace, &mock);

    ASSERT_TRUE(step.action == HltvStepAction::Applied);
    ASSERT_TRUE(step.poseUpdated);
    ASSERT_TRUE(step.hasPose);
    ASSERT_NEAR(step.viewHeight, 72.0f, 1e-5);
    ASSERT_NEAR(step.pitch, 0.0f, 1e-5);
    ASSERT_NEAR(step.yaw, 0.0f, 1e-5);
    ASSERT_NEAR(step.distWanted, 96.0f, 1e-5);
    ASSERT_NEAR(step.distTrace, 96.0f, 1e-4);
    ASSERT_NEAR(step.distApplied, 96.0f, 1e-4);
    ASSERT_NEAR(step.lastBefore, 96.0f, 1e-4);
    ASSERT_NEAR(step.lastAfter, 96.0f, 1e-4);
    ASSERT_NEAR(step.grow, 0.0f, 1e-4);
    ASSERT_TRUE(!step.hit);
    ASSERT_NEAR(step.targetEye[0], 100.0f + static_cast<float>(i), 1e-4);
    ASSERT_NEAR(step.targetEye[1], 200.0f, 1e-4);
    ASSERT_NEAR(step.targetEye[2], 82.0f, 1e-4);
    ASSERT_NEAR(step.eye[0], (100.0f + static_cast<float>(i)) - 96.0f, 1e-4);
    ASSERT_NEAR(step.eye[1], 200.0f, 1e-4);
    ASSERT_NEAR(step.eye[2], 82.0f, 1e-4);
    ASSERT_TRUE(step.frames == static_cast<std::uint64_t>(i + 1));

    if (i == 0) {
      // Three lines on the first step: the one-shot hull announcement, the reset the
      // first selection emits on its own ([S] hltvcamera.cpp:593 does not condition the
      // reset on a previous target existing), then the chase line.
      ASSERT_TRUE(step.traceLines.size() == 3);
      ASSERT_TRUE(step.traceLines[0] == "hltv-hull: available=1 reason=ok");
      ASSERT_TRUE(step.traceLines[1] == "hltv-reset: tick=100 reason=target-change");
    } else {
      ASSERT_TRUE(step.traceLines.size() == 1);
    }
    const std::string& line = step.traceLines.back();
    ASSERT_CONTAINS(line, "mode=hltv");
    ASSERT_CONTAINS(line, "dist=96.000 distWanted=96.000 distApplied=96.000 distTrace=96.000");
    ASSERT_CONTAINS(line, "hit=0 frac=1.0000 traced=1 hull=6.0 mask=solid hullScope=world");
    ASSERT_CONTAINS(line, "distanceOverride=0.0 hullTrace=1 startSolid=0 pitch=0.0000");
    ASSERT_CONTAINS(line, "roll=0.000 yawSource=eye");
    ASSERT_CONTAINS(line, "alive=1 dead=0 duck=0 h=72.0 autoDirector=1 target2=none");
    // vh= is the named view-height field the L14 criteria parse; it is appended at the very
    // end so every existing substring assertion above keeps matching, and it repeats h= on
    // purpose (h= had no documented name for a parser to key on).
    ASSERT_CONTAINS(line, "target2=none vh=72.0");
  }

  ASSERT_NEAR(mock.lastHullHalf, 6.0f, 1e-6);
  ASSERT_NEAR(mock.lastSweepStep, 1.0f, 1e-6);

  // Ducking alive target uses 45.0f; unknown flags falls back to stand 72.0f with duck=unknown.
  const HltvTargetInput duckTarget = makeAliveTarget(2, 0.0f, 0.0f, 0.0f, 90.0f, true, true);
  const HltvStepOutput duckStep = stepHltvChaseCamera(state, duckTarget, 132, tickRate, mockHullTrace, &mock);
  ASSERT_TRUE(duckStep.action == HltvStepAction::Applied);
  ASSERT_NEAR(duckStep.viewHeight, 45.0f, 1e-5);
  ASSERT_NEAR(duckStep.targetEye[2], 45.0f, 1e-4);
  ASSERT_NEAR(duckStep.eye[0], 0.0f, 1e-4);
  ASSERT_NEAR(duckStep.eye[1], -96.0f, 1e-4);
  ASSERT_CONTAINS(duckStep.traceLines.back(), "duck=1 h=45.0");
  ASSERT_CONTAINS(duckStep.traceLines.back(), "vh=45.0");

  const HltvTargetInput unknownFlagsTarget = makeAliveTarget(2, 0.0f, 0.0f, 0.0f, 0.0f, true, false);
  const HltvStepOutput unkStep = stepHltvChaseCamera(state, unknownFlagsTarget, 133, tickRate, mockHullTrace, &mock);
  ASSERT_CONTAINS(unkStep.traceLines.back(), "duck=unknown");
}

void testWallAndRecovery() {
  HltvCameraState state;
  MockTrace mock;
  const double tickRate = 66.0;
  const HltvTargetInput target = makeAliveTarget(1, 50.0f, 60.0f, 0.0f, 0.0f);

  // Frame 0: open sky at 96.0.
  mock.fraction = 1.0f;
  const HltvStepOutput openStep = stepHltvChaseCamera(state, target, 200, tickRate, mockHullTrace, &mock);
  ASSERT_NEAR(openStep.distApplied, 96.0f, 1e-4);

  // Frame 1: close wall pulls camera to 10.0 HU (explicitly < 16 to prove no 16 floor).
  mock.fraction = 10.0f / 96.0f;
  const HltvStepOutput wallStep = stepHltvChaseCamera(state, target, 201, tickRate, mockHullTrace, &mock);
  ASSERT_TRUE(wallStep.action == HltvStepAction::Applied);
  ASSERT_TRUE(wallStep.hit);
  ASSERT_NEAR(wallStep.lastBefore, 96.0f, 1e-4);
  ASSERT_NEAR(wallStep.distTrace, 10.0f, 1e-3);
  ASSERT_NEAR(wallStep.distApplied, 10.0f, 1e-3);
  ASSERT_NEAR(wallStep.lastAfter, 10.0f, 1e-3);
  ASSERT_NEAR(wallStep.grow, -86.0f, 1e-2);
  ASSERT_NEAR(wallStep.eye[0], 50.0f - 10.0f, 1e-3);
  ASSERT_NEAR(state.lastDistance, 10.0f, 1e-3);

  // Frame 2: wall clears -> grows at 32 units/demo-second from 10.0 (not 16!).
  // 11 ticks at 66 Hz => dt = 1/6 s => growth = 32/6 = 5.333333 -> applied = 15.333333 (< 16).
  mock.fraction = 1.0f;
  const HltvStepOutput rec1 = stepHltvChaseCamera(state, target, 212, tickRate, mockHullTrace, &mock);
  ASSERT_TRUE(rec1.action == HltvStepAction::Applied);
  ASSERT_TRUE(!rec1.hit);
  ASSERT_TRUE(rec1.anchorTick == 201);
  ASSERT_TRUE(rec1.dtTicks == 11);
  ASSERT_NEAR(rec1.dt, 11.0 / 66.0, 1e-6);
  ASSERT_NEAR(rec1.lastBefore, 10.0f, 1e-3);
  ASSERT_NEAR(rec1.grow, 32.0f * (11.0f / 66.0f), 1e-3);
  ASSERT_NEAR(rec1.distApplied, 10.0f + 32.0f * (11.0f / 66.0f), 1e-3);
  ASSERT_TRUE(rec1.distApplied < 16.0f);
  ASSERT_NEAR(rec1.eye[0], 50.0f - rec1.distApplied, 1e-3);

  // Frame 3..N: continues growing at 32/s until capped at 96.0.
  std::int32_t tick = 212;
  HltvStepOutput latest = rec1;
  for (int stepIdx = 0; stepIdx < 30; ++stepIdx) {
    tick += 11;
    const float prevApplied = latest.distApplied;
    latest = stepHltvChaseCamera(state, target, tick, tickRate, mockHullTrace, &mock);
    ASSERT_TRUE(latest.distApplied >= prevApplied - 1e-5f);
    ASSERT_TRUE(latest.distApplied <= 96.0001f);
  }
  ASSERT_NEAR(latest.distApplied, 96.0f, 1e-4);
  ASSERT_NEAR(latest.lastAfter, 96.0f, 1e-4);
}

void testTargetSwitchReset() {
  HltvCameraState state;
  MockTrace mock;
  const double tickRate = 66.0;

  // Target 1 blocked by wall at 24 HU.
  mock.fraction = 24.0f / 96.0f;
  const HltvTargetInput t1 = makeAliveTarget(1, 0.0f, 0.0f, 0.0f, 0.0f);
  const HltvStepOutput s1 = stepHltvChaseCamera(state, t1, 300, tickRate, mockHullTrace, &mock);
  ASSERT_NEAR(s1.distApplied, 24.0f, 1e-3);

  // Switch to Target 2 on tick 301 with clean sky: [S] hltvcamera.cpp:593 resets
  // m_flLastDistance to 96.0f and emits hltv-reset: reason=target-change.
  mock.fraction = 1.0f;
  const HltvTargetInput t2 = makeAliveTarget(2, 500.0f, 0.0f, 0.0f, 0.0f);
  const HltvStepOutput s2 = stepHltvChaseCamera(state, t2, 301, tickRate, mockHullTrace, &mock);
  ASSERT_TRUE(s2.action == HltvStepAction::Applied);
  ASSERT_TRUE(s2.dtTicks == 0);
  ASSERT_TRUE(s2.anchorTick == 301);
  ASSERT_NEAR(s2.dt, 0.0f, 1e-6);
  ASSERT_NEAR(s2.lastBefore, 96.0f, 1e-4);
  ASSERT_NEAR(s2.distApplied, 96.0f, 1e-4);
  ASSERT_NEAR(s2.lastAfter, 96.0f, 1e-4);
  ASSERT_NEAR(s2.grow, 0.0f, 1e-4);
  ASSERT_TRUE(s2.traceLines.size() == 2);
  ASSERT_TRUE(s2.traceLines[0] == "hltv-reset: tick=301 reason=target-change");
  ASSERT_CONTAINS(s2.traceLines[1], "lastBefore=96.000");

  // Switch to Target 3 while wall is at 40 HU: lastBefore is still 96.0, pulls to 40.0.
  mock.fraction = 40.0f / 96.0f;
  const HltvTargetInput t3 = makeAliveTarget(3, 100.0f, 100.0f, 0.0f, 0.0f);
  const HltvStepOutput s3 = stepHltvChaseCamera(state, t3, 302, tickRate, mockHullTrace, &mock);
  ASSERT_NEAR(s3.lastBefore, 96.0f, 1e-4);
  ASSERT_NEAR(s3.distApplied, 40.0f, 1e-3);
  ASSERT_TRUE(s3.traceLines[0] == "hltv-reset: tick=302 reason=target-change");
}

void testDeadTargetPitch15AndHeight14() {
  HltvCameraState state;
  MockTrace mock;
  mock.fraction = 1.0f;
  const double tickRate = 66.0;

  // Dead target with ducking=true still uses VEC_DEAD_VIEWHEIGHT (14.0f) and pitch=15.
  const HltvTargetInput deadTarget = makeDeadTarget(4, 100.0f, 200.0f, 300.0f, 0.0f, true);
  const HltvStepOutput step = stepHltvChaseCamera(state, deadTarget, 400, tickRate, mockHullTrace, &mock);

  ASSERT_TRUE(step.action == HltvStepAction::Applied);
  ASSERT_NEAR(step.viewHeight, 14.0f, 1e-5);
  ASSERT_NEAR(step.pitch, 15.0f, 1e-5);
  ASSERT_NEAR(step.targetEye[0], 100.0f, 1e-4);
  ASSERT_NEAR(step.targetEye[1], 200.0f, 1e-4);
  ASSERT_NEAR(step.targetEye[2], 314.0f, 1e-4);

  const double deg = 3.14159265358979323846 / 180.0;
  const double fx = std::cos(15.0 * deg);
  const double fz = -std::sin(15.0 * deg);
  ASSERT_NEAR(step.eye[0], 100.0 - 96.0 * fx, 1e-3);
  ASSERT_NEAR(step.eye[1], 200.0, 1e-3);
  ASSERT_NEAR(step.eye[2], 314.0 - 96.0 * fz, 1e-3);

  const std::string& line = step.traceLines.back();
  ASSERT_CONTAINS(line, "pitch=15.0000");
  ASSERT_CONTAINS(line, "roll=0.000");
  ASSERT_CONTAINS(line, "alive=0 dead=1 duck=1 h=14.0");
  ASSERT_CONTAINS(line, "vh=14.0");
  ASSERT_CONTAINS(line, "hullScope=world");
}

void testZeroDtFreezeAndInvalidTickRate() {
  HltvCameraState state;
  MockTrace mock;
  const double tickRate = 66.0;
  const HltvTargetInput target = makeAliveTarget(5, 0.0f, 0.0f, 0.0f, 0.0f);

  // Pull back to 30.0 HU via wall.
  mock.fraction = 30.0f / 96.0f;
  const HltvStepOutput blocked = stepHltvChaseCamera(state, target, 500, tickRate, mockHullTrace, &mock);
  ASSERT_NEAR(blocked.distApplied, 30.0f, 1e-3);

  // Wall clears at the exact same tick (dt = 0): distance must NOT grow.
  mock.fraction = 1.0f;
  const HltvStepOutput sameTick = stepHltvChaseCamera(state, target, 500, tickRate, mockHullTrace, &mock);
  ASSERT_TRUE(sameTick.action == HltvStepAction::Applied);
  ASSERT_TRUE(sameTick.dtTicks == 0);
  ASSERT_TRUE(sameTick.anchorTick == 500);
  ASSERT_NEAR(sameTick.dt, 0.0f, 1e-6);
  ASSERT_NEAR(sameTick.lastBefore, 30.0f, 1e-3);
  ASSERT_NEAR(sameTick.distApplied, 30.0f, 1e-3);
  ASSERT_NEAR(sameTick.lastAfter, 30.0f, 1e-3);
  ASSERT_NEAR(sameTick.grow, 0.0f, 1e-4);

  // Shrinking at dt = 0 (wall gets closer at same tick) is allowed.
  mock.fraction = 18.0f / 96.0f;
  const HltvStepOutput shrinkSameTick = stepHltvChaseCamera(state, target, 500, tickRate, mockHullTrace, &mock);
  ASSERT_NEAR(shrinkSameTick.distApplied, 18.0f, 1e-3);
  ASSERT_NEAR(shrinkSameTick.grow, -12.0f, 1e-3);

  // Invalid tickRate (<= 0) yields dt = 0 and never produces NaN/growth.
  mock.fraction = 1.0f;
  const HltvStepOutput badRate = stepHltvChaseCamera(state, target, 501, 0.0, mockHullTrace, &mock);
  ASSERT_TRUE(badRate.action == HltvStepAction::Applied);
  ASSERT_NEAR(badRate.dt, 0.0f, 1e-6);
  ASSERT_NEAR(badRate.distApplied, 18.0f, 1e-3);
  ASSERT_NEAR(badRate.grow, 0.0f, 1e-4);
}

void testAuxAndFailClosedPaths() {
  // 1. Null trace or unavailable trace fails closed (never traced=0 success).
  {
    HltvCameraState state;
    const HltvTargetInput target = makeAliveTarget(1, 0.0f, 0.0f, 0.0f, 0.0f);
    const HltvStepOutput nullStep = stepHltvChaseCamera(state, target, 10, 66.0, nullptr, nullptr);
    ASSERT_TRUE(nullStep.action == HltvStepAction::Refused);
    ASSERT_TRUE(!nullStep.hasPose);
    // The first selection still announces its reset before the refusal: the destination
    // change is a fact about the target, the refusal is a fact about the world, and one
    // does not suppress the other.
    ASSERT_TRUE(nullStep.traceLines.size() == 3);
    ASSERT_TRUE(nullStep.traceLines[0] == "hltv-hull: available=0 reason=no-collision-world");
    ASSERT_TRUE(nullStep.traceLines[1] == "hltv-reset: tick=10 reason=target-change");
    ASSERT_TRUE(nullStep.traceLines[2] == "chase: tick=10 refused=no-collision-world hullTrace=0");

    MockTrace unavailable;
    unavailable.available = false;
    const HltvStepOutput unavailStep = stepHltvChaseCamera(state, target, 11, 66.0, mockHullTrace, &unavailable);
    ASSERT_TRUE(unavailStep.action == HltvStepAction::Refused);
    ASSERT_TRUE(unavailStep.traceLines.back() == "chase: tick=11 refused=no-collision-world hullTrace=1");
  }

  // 2. Skip, Hold, Seek, StartSolid, and invalid trace/input refusal.
  {
    HltvCameraState state;
    MockTrace mock;
    mock.fraction = 1.0f;
    const HltvTargetInput target = makeAliveTarget(2, 10.0f, 20.0f, 30.0f, 0.0f);

    // Startup SkipNoTarget.
    HltvTargetInput skipInput;
    skipInput.status = HltvTargetStatus::SkipNoTarget;
    skipInput.reason = "no-target-selected";
    const HltvStepOutput skip0 = stepHltvChaseCamera(state, skipInput, 50, 66.0, mockHullTrace, &mock);
    ASSERT_TRUE(skip0.action == HltvStepAction::Skip);
    ASSERT_TRUE(!skip0.hasPose);
    ASSERT_TRUE(skip0.traceLines.size() == 1);
    ASSERT_TRUE(skip0.traceLines[0] == "chase-skip: tick=50 reason=no-target-selected");

    // Apply valid frame with wall at 20 HU so lastDistance = 20.
    mock.fraction = 20.0f / 96.0f;
    const HltvStepOutput ok1 = stepHltvChaseCamera(state, target, 51, 66.0, mockHullTrace, &mock);
    ASSERT_TRUE(ok1.action == HltvStepAction::Applied);
    ASSERT_TRUE(ok1.hasPose);
    ASSERT_NEAR(ok1.distApplied, 20.0f, 1e-3);

    // Hold preserves pose and advances lastTick so next real frame grows by 1 tick only.
    HltvTargetInput holdInput;
    holdInput.status = HltvTargetStatus::Hold;
    holdInput.index = 2;
    holdInput.reason = "dormant-proxy";
    const HltvStepOutput hold1 = stepHltvChaseCamera(state, holdInput, 52, 66.0, mockHullTrace, &mock);
    ASSERT_TRUE(hold1.action == HltvStepAction::Hold);
    ASSERT_TRUE(!hold1.poseUpdated);
    ASSERT_TRUE(hold1.hasPose);
    ASSERT_NEAR(hold1.eye[0], ok1.eye[0], 1e-5);
    ASSERT_TRUE(hold1.traceLines.back() == "chase-hold: tick=52 target=2 reason=dormant-proxy hullTrace=1");

    mock.fraction = 1.0f;
    const HltvStepOutput afterHold = stepHltvChaseCamera(state, target, 53, 66.0, mockHullTrace, &mock);
    ASSERT_TRUE(afterHold.dtTicks == 1);
    ASSERT_TRUE(afterHold.anchorTick == 52);
    ASSERT_NEAR(afterHold.grow, 32.0f / 66.0f, 1e-3);

    // Seek reset (jump > 240 ticks and rewind < 0).
    const HltvStepOutput jumpAhead = stepHltvChaseCamera(state, target, 53 + 241, 66.0, mockHullTrace, &mock);
    ASSERT_TRUE(jumpAhead.traceLines[0] == "hltv-reset: tick=294 reason=seek");
    ASSERT_NEAR(jumpAhead.lastBefore, 96.0f, 1e-4);
    ASSERT_TRUE(jumpAhead.dtTicks == 0);

    mock.fraction = 25.0f / 96.0f;
    (void)stepHltvChaseCamera(state, target, 295, 66.0, mockHullTrace, &mock);
    mock.fraction = 1.0f;
    const HltvStepOutput rewind = stepHltvChaseCamera(state, target, 290, 66.0, mockHullTrace, &mock);
    ASSERT_TRUE(rewind.traceLines[0] == "hltv-reset: tick=290 reason=seek");
    ASSERT_NEAR(rewind.lastBefore, 96.0f, 1e-4);

    // startSolid refusal clears pose.
    mock.startSolid = true;
    const HltvStepOutput solidRefusal = stepHltvChaseCamera(state, target, 291, 66.0, mockHullTrace, &mock);
    ASSERT_TRUE(solidRefusal.action == HltvStepAction::Refused);
    ASSERT_TRUE(solidRefusal.startSolid);
    ASSERT_TRUE(!solidRefusal.hasPose);
    ASSERT_TRUE(!state.hasPose);
    ASSERT_TRUE(solidRefusal.traceLines.back() == "chase: tick=291 refused=start-solid startSolid=1 hullTrace=1");
    mock.startSolid = false;

    // Invalid trace fraction / endPosition fails closed.
    mock.returnBadFraction = true;
    const HltvStepOutput badFrac = stepHltvChaseCamera(state, target, 292, 66.0, mockHullTrace, &mock);
    ASSERT_TRUE(badFrac.action == HltvStepAction::Refused);
    ASSERT_TRUE(badFrac.traceLines.back() == "chase: tick=292 refused=invalid-trace hullTrace=1");
    mock.returnBadFraction = false;

    mock.returnBadEndPos = true;
    const HltvStepOutput badEnd = stepHltvChaseCamera(state, target, 293, 66.0, mockHullTrace, &mock);
    ASSERT_TRUE(badEnd.action == HltvStepAction::Refused);
    ASSERT_TRUE(badEnd.traceLines.back() == "chase: tick=293 refused=invalid-trace hullTrace=1");
    mock.returnBadEndPos = false;

    // Invalid alive/dead combination refuses.
    HltvTargetInput badLife = target;
    badLife.dead = true;  // alive && dead both true
    const HltvStepOutput badLifeOut = stepHltvChaseCamera(state, badLife, 294, 66.0, mockHullTrace, &mock);
    ASSERT_TRUE(badLifeOut.action == HltvStepAction::Refused);
    ASSERT_TRUE(badLifeOut.traceLines.back() == "chase: tick=294 refused=invalid-life-state hullTrace=1");
  }
}

}  // namespace

int main() {
  testConstantsAndMathHelpers();
  testCleanSky();
  testWallAndRecovery();
  testTargetSwitchReset();
  testDeadTargetPitch15AndHeight14();
  testZeroDtFreezeAndInvalidTickRate();
  testAuxAndFailClosedPaths();

  if (g_failures == 0) {
    std::printf("SELFTEST=PASS %d/%d passed\n", g_checks, g_checks);
    return 0;
  }
  std::printf("SELFTEST=FAIL %d failures of %d checks\n", g_failures, g_checks);
  return 1;
}
