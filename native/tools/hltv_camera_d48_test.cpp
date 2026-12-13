// hltv_camera_d48_test.cpp -- R1-c supplementary tests for the D-48 HLTV contract.
// Adds only the checks missing from hltv_camera_test.cpp; it does not edit the
// R1-b implementation or its 1065-check test. ASCII only; /W4 /WX clean.

#include "hltv_camera.h"

#include <cmath>
#include <cstdio>
#include <string>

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
  float fraction = 1.0f;
  int calls = 0;
  float lastOrigin[3] = {0.0f, 0.0f, 0.0f};
  float lastEnd[3] = {0.0f, 0.0f, 0.0f};
};

bool mockHullTrace(const float origin[3], const float end[3],
    float hullHalf, float sweepStep, void* user, HltvHullTraceResult& out) {
  (void)hullHalf;
  (void)sweepStep;
  MockTrace* mock = static_cast<MockTrace*>(user);
  if (mock == nullptr || !mock->available) return false;
  ++mock->calls;
  for (int axis = 0; axis < 3; ++axis) {
    mock->lastOrigin[axis] = origin[axis];
    mock->lastEnd[axis] = end[axis];
  }
  out = HltvHullTraceResult{};
  out.fraction = mock->fraction;
  for (int axis = 0; axis < 3; ++axis) {
    out.endPosition[axis] = origin[axis] + (end[axis] - origin[axis]) * mock->fraction;
  }
  return true;
}

HltvTargetInput makeAliveTarget(std::int32_t index, float x, float y, float z,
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
  t.alive = true;
  t.dead = false;
  t.flagsKnown = true;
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

void testD48ScanLengthAndOffsetZero() {
  HltvCameraState state;
  MockTrace mock;
  mock.fraction = 1.0f;
  const HltvTargetInput target = makeAliveTarget(3, 10.0f, 20.0f, 30.0f, 37.0f);
  const HltvStepOutput step = stepHltvChaseCamera(
      state, target, 100, 66.0, mockHullTrace, &mock);

  float forward[3] = {0.0f, 0.0f, 0.0f};
  ASSERT_TRUE(hltvCameraForward(0.0f, 37.0f, forward));
  const float targetEye[3] = {10.0f, 20.0f, 30.0f + 72.0f};
  const float wanted[3] = {
      targetEye[0] - 96.0f * forward[0],
      targetEye[1] - 96.0f * forward[1],
      targetEye[2] - 96.0f * forward[2]};

  // The sweep itself is 96 units, not merely distTrace rounded to 96.
  const float sweepX = mock.lastEnd[0] - mock.lastOrigin[0];
  const float sweepY = mock.lastEnd[1] - mock.lastOrigin[1];
  const float sweepZ = mock.lastEnd[2] - mock.lastOrigin[2];
  ASSERT_NEAR(std::sqrt(sweepX * sweepX + sweepY * sweepY + sweepZ * sweepZ),
      96.0f, 1e-4);
  ASSERT_NEAR(mock.lastOrigin[0], targetEye[0], 1e-4);
  ASSERT_NEAR(mock.lastOrigin[1], targetEye[1], 1e-4);
  ASSERT_NEAR(mock.lastOrigin[2], targetEye[2], 1e-4);
  ASSERT_NEAR(mock.lastEnd[0], wanted[0], 1e-3);
  ASSERT_NEAR(mock.lastEnd[1], wanted[1], 1e-3);
  ASSERT_NEAR(mock.lastEnd[2], wanted[2], 1e-3);

  // m_flOffset = 0: the trace starts at targetEye, not targetEye + offset.
  ASSERT_NEAR(mock.lastOrigin[2] - step.targetEye[2], 0.0f, 1e-6);
  ASSERT_NEAR(step.distWanted, 96.0f, 1e-5);
  ASSERT_NEAR(step.distApplied, step.lastAfter, 1e-6);
  ASSERT_NEAR(step.distApplied, 96.0f, 1e-4);
  ASSERT_NEAR(step.distTrace, 96.0f, 1e-4);
  ASSERT_NEAR(step.eye[0], wanted[0], 1e-3);
  ASSERT_NEAR(step.eye[1], wanted[1], 1e-3);
  ASSERT_NEAR(step.eye[2], wanted[2], 1e-3);
}

void testD48AppliedDistanceAndRange() {
  HltvCameraState state;
  MockTrace mock;
  const double tickRate = 66.0;
  const HltvTargetInput target = makeAliveTarget(4, 50.0f, 60.0f, 0.0f, 0.0f);

  // Wall at 10.0 HU: below the player-path 16 floor, proving HLTV has no 16 floor.
  mock.fraction = 10.0f / 96.0f;
  const HltvStepOutput wall = stepHltvChaseCamera(
      state, target, 200, tickRate, mockHullTrace, &mock);
  ASSERT_NEAR(wall.distTrace, 10.0f, 1e-3);
  ASSERT_NEAR(wall.distApplied, 10.0f, 1e-3);
  ASSERT_NEAR(wall.distApplied, wall.lastAfter, 1e-6);
  ASSERT_TRUE(wall.distApplied < 16.0f);

  // Clear sky, 66 ticks later: 32 units/demo-second growth = 32.0.
  mock.fraction = 1.0f;
  const HltvStepOutput rec1 = stepHltvChaseCamera(
      state, target, 266, tickRate, mockHullTrace, &mock);
  ASSERT_TRUE(rec1.dtTicks == 66);
  ASSERT_NEAR(rec1.dt, 1.0f, 1e-6);
  ASSERT_NEAR(rec1.lastBefore, wall.lastAfter, 1e-6);
  ASSERT_NEAR(rec1.distApplied, 42.0f, 1e-4);
  ASSERT_NEAR(rec1.distApplied, rec1.lastAfter, 1e-6);
  ASSERT_NEAR(rec1.grow, 32.0f, 1e-4);

  // Two more seconds: 74.0 then 96.0 (cap).
  const HltvStepOutput rec2 = stepHltvChaseCamera(
      state, target, 332, tickRate, mockHullTrace, &mock);
  ASSERT_NEAR(rec2.lastBefore, rec1.lastAfter, 1e-6);
  ASSERT_NEAR(rec2.distApplied, 74.0f, 1e-4);
  ASSERT_NEAR(rec2.distApplied, rec2.lastAfter, 1e-6);

  const HltvStepOutput rec3 = stepHltvChaseCamera(
      state, target, 398, tickRate, mockHullTrace, &mock);
  ASSERT_NEAR(rec3.lastBefore, rec2.lastAfter, 1e-6);
  ASSERT_NEAR(rec3.distApplied, 96.0f, 1e-4);
  ASSERT_NEAR(rec3.distApplied, rec3.lastAfter, 1e-6);

  // Every applied frame satisfies 0 <= applied <= 96, and applied is m_flLastDistance.
  const HltvStepOutput frames[4] = {wall, rec1, rec2, rec3};
  for (int i = 0; i < 4; ++i) {
    ASSERT_TRUE(frames[i].distApplied >= 0.0f && frames[i].distApplied <= 96.0001f);
    ASSERT_NEAR(frames[i].distApplied, frames[i].lastAfter, 1e-6);
  }
}

void testD48AnglesAndHeights() {
  const double tickRate = 66.0;
  const std::int32_t tick = 500;

  // Alive standing: target EyeAngles yaw is used, pitch and roll are zero.
  {
    HltvCameraState state;
    MockTrace mock;
    mock.fraction = 1.0f;
    const HltvTargetInput target = makeAliveTarget(5, 0.0f, 0.0f, 0.0f, 123.0f);
    const HltvStepOutput step = stepHltvChaseCamera(
        state, target, tick, tickRate, mockHullTrace, &mock);
    ASSERT_NEAR(step.viewHeight, 72.0f, 1e-5);
    ASSERT_NEAR(step.targetEye[2], 72.0f, 1e-5);
    ASSERT_NEAR(step.pitch, 0.0f, 1e-5);
    ASSERT_NEAR(step.yaw, 123.0f, 1e-5);
    ASSERT_CONTAINS(step.traceLines.back(), "pitch=0.0000 yaw=123.0000");
    ASSERT_CONTAINS(step.traceLines.back(), "roll=0.000");
    ASSERT_CONTAINS(step.traceLines.back(), "alive=1 dead=0 duck=0 h=72.0");
  }

  // Alive ducking: 45.
  {
    HltvCameraState state;
    MockTrace mock;
    mock.fraction = 1.0f;
    const HltvTargetInput target = makeAliveTarget(6, 0.0f, 0.0f, 0.0f, 0.0f, true);
    const HltvStepOutput step = stepHltvChaseCamera(
        state, target, tick, tickRate, mockHullTrace, &mock);
    ASSERT_NEAR(step.viewHeight, 45.0f, 1e-5);
    ASSERT_NEAR(step.targetEye[2], 45.0f, 1e-5);
    ASSERT_CONTAINS(step.traceLines.back(), "duck=1 h=45.0");
  }

  // Dead: 14 and pitch +15, regardless of the duck flag.
  {
    HltvCameraState state;
    MockTrace mock;
    mock.fraction = 1.0f;
    const HltvTargetInput target = makeDeadTarget(7, 0.0f, 0.0f, 0.0f, 0.0f, true);
    const HltvStepOutput step = stepHltvChaseCamera(
        state, target, tick, tickRate, mockHullTrace, &mock);
    ASSERT_NEAR(step.viewHeight, 14.0f, 1e-5);
    ASSERT_NEAR(step.targetEye[2], 14.0f, 1e-5);
    ASSERT_NEAR(step.pitch, 15.0f, 1e-5);
    ASSERT_CONTAINS(step.traceLines.back(), "pitch=15.0000");
    ASSERT_CONTAINS(step.traceLines.back(), "alive=0 dead=1 duck=1 h=14.0");
  }
}

void testD48AliveDormantHold() {
  HltvCameraState state;
  MockTrace mock;
  const double tickRate = 66.0;
  const HltvTargetInput target = makeAliveTarget(8, 100.0f, 0.0f, 0.0f, 0.0f);

  // Start at 48 HU so a hold can be checked against a non-default distance.
  mock.fraction = 48.0f / 96.0f;
  const HltvStepOutput applied = stepHltvChaseCamera(
      state, target, 600, tickRate, mockHullTrace, &mock);
  ASSERT_TRUE(applied.action == HltvStepAction::Applied);
  ASSERT_NEAR(applied.distApplied, 48.0f, 1e-4);
  const int callsBeforeHold = mock.calls;
  const float eyeBefore[3] = {applied.eye[0], applied.eye[1], applied.eye[2]};

  // Target is alive and dormant: this frame must not update the camera.
  HltvTargetInput hold = target;
  hold.status = HltvTargetStatus::Hold;
  hold.reason = "dormant-proxy";
  const HltvStepOutput held = stepHltvChaseCamera(
      state, hold, 601, tickRate, mockHullTrace, &mock);
  ASSERT_TRUE(held.action == HltvStepAction::Hold);
  ASSERT_TRUE(!held.poseUpdated);
  ASSERT_TRUE(held.hasPose);
  ASSERT_NEAR(held.eye[0], eyeBefore[0], 0.0);
  ASSERT_NEAR(held.eye[1], eyeBefore[1], 0.0);
  ASSERT_NEAR(held.eye[2], eyeBefore[2], 0.0);
  ASSERT_NEAR(held.lastBefore, 48.0f, 1e-4);
  ASSERT_NEAR(held.lastAfter, 48.0f, 1e-4);
  ASSERT_TRUE(mock.calls == callsBeforeHold);  // no sweep on a hold frame
  ASSERT_CONTAINS(held.traceLines.back(), "chase-hold: tick=601 target=8");
  ASSERT_CONTAINS(held.traceLines.back(), "reason=dormant-proxy");

  // The held tick still advances the demo-time anchor: next applied frame dt=1 tick.
  mock.fraction = 1.0f;
  const HltvStepOutput afterHold = stepHltvChaseCamera(
      state, target, 602, tickRate, mockHullTrace, &mock);
  ASSERT_TRUE(afterHold.action == HltvStepAction::Applied);
  ASSERT_TRUE(afterHold.dtTicks == 1);
  ASSERT_TRUE(afterHold.anchorTick == 601);
  ASSERT_NEAR(afterHold.lastBefore, 48.0f, 1e-4);
  ASSERT_NEAR(afterHold.grow, 32.0f / 66.0f, 1e-5);
}

}  // namespace

int main() {
  testD48ScanLengthAndOffsetZero();
  testD48AppliedDistanceAndRange();
  testD48AnglesAndHeights();
  testD48AliveDormantHold();

  if (g_failures == 0) {
    std::printf("SELFTEST=PASS %d/%d passed\n", g_checks, g_checks);
    return 0;
  }
  std::printf("SELFTEST=FAIL %d failures of %d checks\n", g_failures, g_checks);
  return 1;
}
