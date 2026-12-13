// A11 self-test: the foot-orientation state machine and the crouch/flinch
// pose-family precedence, exercised without a device, a demo or a model.
//
// The expectations below are derived from [S] multiplayer_animstate.cpp
// (cited in animation_foot_yaw.h), not from this implementation's constants:
//   * moving feet track the eye (aim 0);
//   * a standing turn leaves the feet behind and clamps at 45 degrees;
//   * ConvergeYawAngles moves at 720 deg/s with the 60-degree fade scale and
//     snaps when the remaining delta is smaller than one step;
//   * aim yaw is eye - feet and the body_yaw parameter is its negation;
//   * a repeated demo tick returns the same reading.
// Any mutation of those rules must make at least one of these lines FAIL.

#include "animation_foot_yaw.h"
#include "animation_pose_family.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace {

int failures = 0;

void check(bool condition, const char* name, const std::string& detail = {}) {
  if (condition) {
    std::printf("PASS %s%s%s\n", name, detail.empty() ? "" : " ", detail.c_str());
  } else {
    std::printf("FAIL %s%s%s\n", name, detail.empty() ? "" : " ", detail.c_str());
    ++failures;
  }
}

bool near(float a, float b, float epsilon = 1.0e-4f) {
  return std::fabs(a - b) <= epsilon;
}

void footStateMachine() {
  using namespace tf2::native;
  FootYawState state;
  FootYawResult cached;

  // First observation: feet are initialised under the eyes [S] :1675-1679.
  FootYawResult first = advanceFootYaw(state, 100, 66.6667f, 40.0f, 10.0f, false, false, &cached);
  check(first.phase == FootYawPhase::Initialized, "foot first-observation-initializes");
  check(near(first.currentFeetYaw, 40.0f), "foot first-feet-equal-eye",
    "feet=" + std::to_string(first.currentFeetYaw));
  check(near(first.aimYaw, 0.0f), "foot first-aim-zero",
    "aim=" + std::to_string(first.aimYaw));
  check(near(first.poseAimYaw, 0.0f), "foot first-body-yaw-zero");
  check(near(first.poseAimPitch, -10.0f), "foot first-body-pitch-negated",
    "pitch=" + std::to_string(first.poseAimPitch));

  // Moving: goal = eye [S] :1666-1670. With one tick of elapsed time the 60-degree
  // fade scale and 720 deg/s rate cover 12 degrees, so a 20-degree eye change is
  // not yet complete; the goal must nevertheless equal the eye.
  FootYawResult moving = advanceFootYaw(state, 101, 66.6667f, 60.0f, 0.0f, true, false, &cached);
  check(moving.phase == FootYawPhase::Moving, "foot moving-phase");
  check(near(moving.goalFeetYaw, 60.0f), "foot moving-goal-is-eye",
    "goal=" + std::to_string(moving.goalFeetYaw));
  // One tick at 66.67 Hz: 720 * (1/66.67) = 10.8 deg; the 20-degree delta gives
  // scale 20/60, so the step is 3.6 deg and the reading is 43.6 feet / 16.4 aim.
  check(near(moving.currentFeetYaw, 43.6f, 1.0e-3f), "foot moving-converges-at-720",
    "feet=" + std::to_string(moving.currentFeetYaw));
  check(near(moving.aimYaw, 16.4f, 1.0e-3f), "foot moving-aim-is-eye-minus-feet",
    "aim=" + std::to_string(moving.aimYaw));

  // Standing after moving: feet track eyes and end aligned.
  FootYawState alignState = state;
  FootYawResult aligned = moving;
  FootYawResult alignCached = moving;
  for (std::int32_t tick = 102; tick <= 170; ++tick) {
    aligned = advanceFootYaw(alignState, tick, 66.6667f, 60.0f, 0.0f, true, false, &alignCached);
  }
  check(near(aligned.currentFeetYaw, 60.0f, 1.0e-3f), "foot moving-feet-align",
    "feet=" + std::to_string(aligned.currentFeetYaw));
  check(near(aligned.aimYaw, 0.0f, 1.0e-3f), "foot moving-aim-zero-when-aligned");

  // Standing still and the eye turns 90 degrees left. The goal is pulled 45 deg
  // toward the eye (:1687-1691) and the feet converge; the aim never exceeds 90.
  FootYawResult clamped = advanceFootYaw(state, 102, 66.6667f, 150.0f, 0.0f, false, false, &cached);
  check(clamped.phase == FootYawPhase::StandingClamp, "foot standing-clamps-at-45");
  check(near(clamped.goalFeetYaw, 105.0f), "foot standing-goal-pulled-45",
    "goal=" + std::to_string(clamped.goalFeetYaw));
  check(std::fabs((clamped.goalFeetYaw - 150.0f)) <= 45.0f + 1.0e-3f,
    "foot standing-goal-within-45",
    "goal-eye=" + std::to_string(clamped.goalFeetYaw - 150.0f));
  check(near(clamped.poseAimYaw, -clamped.aimYaw), "foot body-yaw-negates-aim");

  // Once |goal - eye| <= 45 the goal holds while the feet finish the turn.
  FootYawResult hold = advanceFootYaw(state, 103, 66.6667f, 150.0f, 0.0f, false, false, &cached);
  check(hold.phase == FootYawPhase::StandingHold || hold.phase == FootYawPhase::StandingClamp,
    "foot standing-hold-phase");
  check(std::fabs(hold.aimYaw) < std::fabs(clamped.aimYaw), "foot standing-aim-converges",
    "aim=" + std::to_string(hold.aimYaw));

  // The same tick twice is one reading, not two integrations.
  FootYawResult repeat = advanceFootYaw(state, 103, 66.6667f, 150.0f, 0.0f, false, false, &cached);
  check(!repeat.updated, "foot repeated-tick-not-integrated");
  check(near(repeat.currentFeetYaw, hold.currentFeetYaw), "foot repeated-tick-cached");
  check(near(repeat.aimYaw, hold.aimYaw), "foot repeated-tick-cached-aim");

  // Forced yaw snaps the feet to the goal (:1703-1707).
  FootYawResult forced = advanceFootYaw(state, 104, 66.6667f, -120.0f, 0.0f, false, true, &cached);
  check(near(forced.currentFeetYaw, -120.0f), "foot forced-yaw-snaps",
    "feet=" + std::to_string(forced.currentFeetYaw));
  check(near(forced.aimYaw, 0.0f), "foot forced-yaw-aim-zero");

  // Across the +-180 seam the REPORTED aim stays normalised even though the
  // standing goal test (:1684) uses the raw goal-eye difference, as Source does.
  FootYawState wrapped;
  FootYawResult wrappedResult;
  advanceFootYaw(wrapped, 0, 66.6667f, 179.0f, 0.0f, false, false, &wrappedResult);
  wrappedResult = advanceFootYaw(wrapped, 1, 66.6667f, -179.0f, 0.0f, false, false, &wrappedResult);
  check(std::fabs(wrappedResult.aimYaw) <= 2.0f + 1.0e-3f, "foot seam-aim-normalised",
    "aim=" + std::to_string(wrappedResult.aimYaw));

  // A rewind restarts rather than converging across the seek.
  FootYawResult rewound = advanceFootYaw(state, 50, 66.6667f, 10.0f, 0.0f, false, false, &cached);
  check(rewound.phase == FootYawPhase::Rewound, "foot rewind-restarts");

  // Constants printed so a sed mutation is visible in the log, not only in a
  // red assertion.
  std::printf("FOOT-CONSTANTS clamp=%.3f rate=%.3f fade=%.3f\n",
    static_cast<double>(kFootYawMaxBodyDegrees),
    static_cast<double>(kFootYawRateDegPerSecond),
    static_cast<double>(kFootYawFadeTurnDegrees));
}

void poseFamilySelection() {
  using namespace tf2::native;
  PoseFamilyInput input;
  input.crouched = true;
  input.alive = true;
  input.moving = false;
  input.crouchIdle = 10;
  input.crouchMoving = 11;
  input.flinch = 12;
  PoseFamilySelection pick = selectPoseFamily(input);
  check(pick.family == PoseFamily::Crouch && pick.sequence == 10, "family crouch-idle");
  check(std::string(pick.state) == "crouch", "family crouch-state-name");

  input.moving = true;
  pick = selectPoseFamily(input);
  check(pick.family == PoseFamily::CrouchWalk && pick.sequence == 11, "family crouch-walk");
  check(std::string(pick.state) == "crouchwalk", "family crouchwalk-state-name");

  input.crouchMoving = -1;
  pick = selectPoseFamily(input);
  check(pick.family == PoseFamily::CrouchWalk && pick.sequence == 10, "family crouch-move-fallback");
  check(std::string(pick.reason) == "no-crouch-locomotion", "family fallback-reason");

  input.flinchActive = true;
  pick = selectPoseFamily(input);
  check(pick.family == PoseFamily::Flinch && pick.sequence == 12, "family flinch-precedence");
  check(std::string(pick.state) == "flinch", "family flinch-state-name");

  input.flinchActive = false;
  input.alive = false;
  pick = selectPoseFamily(input);
  check(pick.family == PoseFamily::Locomotion, "family dead-body-no-crouch");

  input.crouched = false;
  input.alive = true;
  input.moving = true;
  pick = selectPoseFamily(input);
  check(pick.family == PoseFamily::Locomotion && !pick.layered, "family locomotion");

  input.crouched = true;
  input.moving = false;
  input.crouchIdle = -1;
  input.crouchMoving = -1;
  pick = selectPoseFamily(input);
  check(pick.family == PoseFamily::Crouch && !pick.layered, "family crouch-without-clip-not-layered");
  check(std::string(pick.reason) == "no-crouch-clip", "family no-crouch-clip-reason");
}

} // namespace

int main() {
  footStateMachine();
  poseFamilySelection();
  if (failures == 0) {
    std::printf("A11-FOOT-SELFTEST=PASS\n");
    return 0;
  }
  std::printf("A11-FOOT-SELFTEST=FAIL failures=%d\n", failures);
  return 1;
}
