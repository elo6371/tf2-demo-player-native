// A8 self-test: Source's movement blend, exercised without a device, a demo or
// a model.
//
// The expectations are derived from the reference tree, not from this
// implementation's constants (citations in animation_move_blend.h):
//   * eight movement directions are pushed onto the boundary of the [-1,1] box
//     (ComputePoseParam_MoveYaw 9-way branch, multiplayer_animstate.cpp:1516-1599);
//   * a speed below the sequence's authored ground speed scales the result by
//     speed/maxSpeed;
//   * not moving writes (0,0);
//   * the 8-way leg type writes move_yaw/move_scale instead of move_x/move_y,
//     and is selected by the movement keyvalue "robot2";
//   * locomotion above MOVING_MINIMUM_SPEED always plays the run activity;
//   * an interior 2x2 lookup uses Calc3WayBlendIndices' barycentric triangle
//     (bone_setup.cpp:1847-1922), not four-corner bilinear.
// Any mutation of one of those rules must make at least one line FAIL.

#include "animation_binding.h"
#include "animation_move_blend.h"

#include <cmath>
#include <cstdio>
#include <cstdint>
#include <string>
#include <vector>

namespace {

using namespace tf2::native;

int failures = 0;

void check(bool condition, const char* name, const std::string& detail = {}) {
  if (condition) {
    std::printf("PASS %s%s%s\n", name, detail.empty() ? "" : " ", detail.c_str());
  } else {
    std::printf("FAIL %s%s%s\n", name, detail.empty() ? "" : " ", detail.c_str());
    ++failures;
  }
}

bool near(float a, float b, float epsilon = 1.0e-5f) {
  return std::fabs(a - b) <= epsilon;
}

std::string vectorText(const char* label, float x, float y) {
  char buffer[96];
  std::snprintf(buffer, sizeof(buffer), "%s=(%.4f,%.4f)", label,
    static_cast<double>(x), static_cast<double>(y));
  return std::string(buffer);
}

// The eight compass directions, relative = eyeYaw - gaitYaw. Positive move_x is
// forward and positive move_y is right ([S] multiplayer_animstate.cpp:1543-1554).
struct DirectionCase {
  const char* name;
  float relativeYaw;
  float expectedX;
  float expectedY;
};

const DirectionCase kDirections[8] = {
  {"forward",       0.0f,  1.0f,  0.0f},
  {"forward-right",  45.0f,  1.0f,  1.0f},
  {"right",         90.0f,  0.0f,  1.0f},
  {"back-right",   135.0f, -1.0f,  1.0f},
  {"back",         180.0f, -1.0f,  0.0f},
  {"back-left",    225.0f, -1.0f, -1.0f},
  {"left",         270.0f,  0.0f, -1.0f},
  {"forward-left", 315.0f,  1.0f, -1.0f},
};

void directionTable() {
  for (const DirectionCase& direction : kDirections) {
    SourceMoveBlendInput input;
    input.eyeYaw = 0.0f;
    // relative = eye - gait, so gait = eye - relative.
    input.gaitYaw = -direction.relativeYaw;
    input.speed = 300.0f;
    input.maxGroundSpeed = 300.0f;
    input.moving = true;
    const SourceMoveBlend blend = computeSourceMoveBlend(input);
    const bool ok = blend.moving
      && near(blend.moveX, direction.expectedX)
      && near(blend.moveY, direction.expectedY);
    const std::string detail = std::string("relative=")
      + std::to_string(static_cast<int>(direction.relativeYaw))
      + " " + vectorText("move", blend.moveX, blend.moveY);
    check(ok, (std::string("direction-") + direction.name).c_str(), detail);
  }
}

void speedAndIdle() {
  SourceMoveBlendInput input;
  input.eyeYaw = 0.0f;
  input.gaitYaw = -45.0f;
  input.speed = 150.0f;
  input.maxGroundSpeed = 300.0f;
  input.moving = true;
  const SourceMoveBlend half = computeSourceMoveBlend(input);
  // The box edge is (1,1); speed/maxSpeed = 0.5 scales it to (0.5,0.5).
  check(near(half.moveX, 0.5f) && near(half.moveY, 0.5f),
    "speed-scales-box-edge", vectorText("move", half.moveX, half.moveY));

  input.moving = false;
  input.speed = 0.0f;
  const SourceMoveBlend idle = computeSourceMoveBlend(input);
  check(near(idle.moveX, 0.0f) && near(idle.moveY, 0.0f) && !idle.moving,
    "not-moving-writes-zero", vectorText("move", idle.moveX, idle.moveY));

  // A sequence with no authored ground speed must not divide by zero and must
  // not scale (the reference tree only scales down).
  input.moving = true;
  input.speed = 300.0f;
  input.maxGroundSpeed = 0.0f;
  const SourceMoveBlend unscaled = computeSourceMoveBlend(input);
  check(near(unscaled.moveX, 1.0f) && near(unscaled.moveY, 1.0f),
    "zero-ground-speed-does-not-scale", vectorText("move", unscaled.moveX, unscaled.moveY));
}

void eightWayAndActivity() {
  SourceMoveBlendInput input;
  input.eyeYaw = 0.0f;
  input.gaitYaw = -45.0f;
  input.speed = 150.0f;
  input.maxGroundSpeed = 300.0f;
  input.moving = true;
  const SourceEightWayBlend eight = computeSourceEightWayBlend(input);
  check(eight.moving && near(eight.moveYaw, -45.0f) && near(eight.moveScale, 0.5f),
    "eight-way-writes-yaw-and-scale",
    "moveYaw=" + std::to_string(eight.moveYaw) + " moveScale=" + std::to_string(eight.moveScale));

  check(sourceLegAnimTypeFromMovementStyle("robot2") == SourceLegAnimType::EightWay
      && sourceLegAnimTypeFromMovementStyle("") == SourceLegAnimType::NineWay
      && sourceLegAnimTypeFromMovementStyle(nullptr) == SourceLegAnimType::NineWay,
    "leg-type-selects-on-movement-keyvalue");
  // [S] :1495 uses V_stricmp, so the asset token is not case-sensitive.
  check(sourceLegAnimTypeFromMovementStyle("Robot2") == SourceLegAnimType::EightWay
      && sourceLegAnimTypeFromMovementStyle("ROBOT2") == SourceLegAnimType::EightWay
      && sourceLegAnimTypeFromMovementStyle("robot") == SourceLegAnimType::NineWay,
    "leg-type-keyvalue-is-case-insensitive");

  // The switch is opt-in at the data level too: a default AnimationPoseInput
  // must not take the Source triangle branch, so a caller that never asks for
  // A8 keeps the historic bilinear reading.
  AnimationPoseInput defaults;
  check(!defaults.sourceThreeWay, "source-three-way-defaults-off");

  // [S] HandleMoving (:900-911): above the threshold the activity is RUN, at or
  // below it the main path leaves the standing idle in place.
  check(sourceLocomotionActivity(300.0f) == SourceLocomotionActivity::Run
      && sourceLocomotionActivity(0.5f) == SourceLocomotionActivity::StandIdle
      && sourceLocomotionActivity(0.0f) == SourceLocomotionActivity::StandIdle,
    "walk-run-mapping-runs-above-threshold");
}

using Offsets = std::array<std::array<std::int32_t, 2>, 3>;

bool offsetsEqual(const SourceThreeWayBlend& blend, const Offsets& offsets) {
  for (std::size_t i = 0; i < 3; ++i) {
    if (blend.offset[i][0] != offsets[i][0] || blend.offset[i][1] != offsets[i][1]) return false;
  }
  return true;
}

bool weightsEqual(const SourceThreeWayBlend& blend,
    float w0, float w1, float w2) {
  return near(blend.weight[0], w0) && near(blend.weight[1], w1) && near(blend.weight[2], w2);
}

void threeWayTable() {
  // [S] bone_setup.cpp:1859-1864 (B): even parity, s0 > s1.
  const SourceThreeWayBlend b = computeSourceThreeWayBlend(0, 0, 0.75f, 0.25f);
  check(!b.diagonal
      && offsetsEqual(b, Offsets{{{{0, 0}}, {{1, 0}}, {{1, 1}}}})
      && weightsEqual(b, 0.25f, 0.5f, 0.25f),
    "three-way-even-s0-gt-s1", "w=" + std::to_string(b.weight[0]) + ","
      + std::to_string(b.weight[1]) + "," + std::to_string(b.weight[2]));

  // [S] :1866-1873 (C): even parity, s0 <= s1.
  const SourceThreeWayBlend c = computeSourceThreeWayBlend(0, 0, 0.25f, 0.75f);
  check(!c.diagonal
      && offsetsEqual(c, Offsets{{{{1, 1}}, {{0, 1}}, {{0, 0}}}})
      && weightsEqual(c, 0.25f, 0.5f, 0.25f),
    "three-way-even-s0-le-s1");

  // [S] :1882-1889 (D): odd parity, s0+s1 > 1.
  const SourceThreeWayBlend d = computeSourceThreeWayBlend(1, 0, 0.75f, 0.5f);
  check(!d.diagonal
      && offsetsEqual(d, Offsets{{{{1, 0}}, {{1, 1}}, {{0, 1}}}})
      && weightsEqual(d, 0.5f, 0.25f, 0.25f),
    "three-way-odd-total-gt-one");

  // [S] :1891-1898 (A): odd parity, s0+s1 <= 1.
  const SourceThreeWayBlend a = computeSourceThreeWayBlend(1, 0, 0.25f, 0.5f);
  check(!a.diagonal
      && offsetsEqual(a, Offsets{{{{0, 1}}, {{0, 0}}, {{1, 0}}}})
      && weightsEqual(a, 0.5f, 0.25f, 0.25f),
    "three-way-odd-total-le-one");

  // [S] :1915-1917: a diagonal split clamps the middle weight to zero, leaving a
  // two-cell blend whose weights still sum to one.
  const SourceThreeWayBlend diagonal = computeSourceThreeWayBlend(0, 0, 0.5f, 0.5f);
  check(diagonal.diagonal && near(diagonal.weight[1], 0.0f)
      && near(diagonal.weight[0] + diagonal.weight[1] + diagonal.weight[2], 1.0f),
    "three-way-diagonal-clamps");
}

// A synthetic 3x3 movement grid: move_x is column, move_y is row, both in
// [-1,1]. The eight directions must select the eight boundary cells and the
// centre input the centre cell -- Source's 9-way layout.
struct GridFixture {
  AnimationModel model;
  AnimationSequence sequence;
};

GridFixture makeGrid(std::int32_t count) {
  GridFixture fixture;
  AnimationModel& model = fixture.model;
  model.loaded = true;
  model.bones.resize(2);
  model.bones[0].parent = -1;
  model.bones[1].parent = 0;
  model.animations.resize(static_cast<std::size_t>(count) * static_cast<std::size_t>(count));
  for (auto& anim : model.animations) {
    anim.fps = 30.0f;
    anim.frameCount = 2;
    anim.animIndex = 0;
  }
  AnimationPoseParam moveX;
  moveX.name = "move_x";
  moveX.start = -1.0f;
  moveX.end = 1.0f;
  AnimationPoseParam moveY;
  moveY.name = "move_y";
  moveY.start = -1.0f;
  moveY.end = 1.0f;
  model.poseParameters = {moveX, moveY};
  AnimationBlendGrid grid;
  grid.valid = true;
  grid.groupSize = {{count, count}};
  grid.paramIndex = {{0, 1}};
  grid.paramStart = {{-1.0f, -1.0f}};
  grid.paramEnd = {{1.0f, 1.0f}};
  grid.cells.resize(static_cast<std::size_t>(count) * static_cast<std::size_t>(count));
  for (std::size_t k = 0; k < grid.cells.size(); ++k) {
    grid.cells[k] = static_cast<std::int16_t>(k);
  }
  fixture.sequence.label = "synthetic_3x3_move";
  fixture.sequence.animDesc = 0;
  fixture.sequence.grid = grid;
  model.sequences = {fixture.sequence};
  return fixture;
}

// Returns the cell with unit weight, or -1 when the lookup is a real blend.
std::int32_t unitCell(const PoseGridCoordinate& coordinate) {
  for (std::size_t corner = 0; corner < 4; ++corner) {
    if (coordinate.weight[corner] > 0.999f && coordinate.cell[corner] >= 0) {
      return coordinate.cell[corner];
    }
  }
  return -1;
}

void movementTiming() {
  GridFixture fixture = makeGrid(3);
  auto& animations = fixture.model.animations;
  animations[4].frameCount = 31;
  animations[5].frameCount = 16;
  animations[5].cycleDisplacement = {120.0f, 0.0f};
  animations[8].frameCount = 21;
  animations[8].cycleDisplacement = {80.0f, 80.0f};
  AnimationPoseInput pose;
  pose.hasMove = true;
  pose.moveX = 1.0f;
  const auto forward = animationMovementTiming(fixture.model, 0, pose);
  check(near(forward.cycleRate, 2.0f) && near(forward.groundSpeed, 240.0f),
    "movement-timing-forward");
  pose.moveY = 0.5f;
  const auto diagonal = animationMovementTiming(fixture.model, 0, pose);
  check(near(diagonal.cycleRate, 1.75f)
      && near(diagonal.groundSpeed, std::hypot(100.0f, 40.0f) * 1.75f),
    "movement-timing-direction-blends-displacement");
  pose.moveX = 0.5f;
  pose.moveY = 0.0f;
  const auto half = animationMovementTiming(fixture.model, 0, pose);
  check(near(half.cycleRate, 1.5f) && near(half.groundSpeed, 90.0f),
    "movement-timing-interpolates-in-place-cell");
  check(animationMovementTiming(fixture.model, -1, pose).groundSpeed == 0.0f,
    "movement-timing-invalid-sequence");
}

void gridSelection() {
  GridFixture fixture = makeGrid(3);
  // Cell k = row * 3 + column. forward is (max move_x, centre move_y) = row 1,
  // column 2 = cell 5; the eight directions then walk clockwise.
  const std::int32_t expected[8] = {5, 8, 7, 6, 3, 0, 1, 2};
  for (std::size_t i = 0; i < 8; ++i) {
    SourceMoveBlendInput move;
    move.eyeYaw = 0.0f;
    move.gaitYaw = -kDirections[i].relativeYaw;
    move.speed = 300.0f;
    move.maxGroundSpeed = 300.0f;
    move.moving = true;
    const SourceMoveBlend blend = computeSourceMoveBlend(move);
    AnimationPoseInput input;
    input.hasMove = true;
    input.moveX = blend.moveX;
    input.moveY = blend.moveY;
    input.sourceThreeWay = true;
    PoseGridCoordinate coordinate;
    std::string reason;
    const bool ok = poseGridCoordinates(fixture.model, fixture.sequence, input, coordinate, reason)
      && unitCell(coordinate) == expected[i];
    char detail[160];
    std::snprintf(detail, sizeof(detail),
      "relative=%d moveX=%.4f moveY=%.4f cell=%d expected=%d",
      static_cast<int>(kDirections[i].relativeYaw),
      static_cast<double>(blend.moveX), static_cast<double>(blend.moveY),
      static_cast<int>(unitCell(coordinate)), static_cast<int>(expected[i]));
    check(ok, (std::string("grid-") + kDirections[i].name).c_str(), detail);
  }

  // Centre input: zero movement selects the middle cell (row 1, column 1 = 4).
  AnimationPoseInput centre;
  centre.hasMove = true;
  centre.moveX = 0.0f;
  centre.moveY = 0.0f;
  centre.sourceThreeWay = true;
  PoseGridCoordinate centreCoordinate;
  std::string reason;
  check(poseGridCoordinates(fixture.model, fixture.sequence, centre, centreCoordinate, reason)
      && unitCell(centreCoordinate) == 4,
    "grid-centre-selects-centre-cell");

  // Half speed on a 22.5-degree heading stays INSIDE the 3x3 cell: the speed
  // scale pulls the box edge in, so the lookup must use the 3-way triangle
  // (three cells, no fourth slot) and its weights must be the Source formula.
  SourceMoveBlendInput slow;
  slow.eyeYaw = 0.0f;
  slow.gaitYaw = -22.5f;
  slow.speed = 150.0f;
  slow.maxGroundSpeed = 300.0f;
  slow.moving = true;
  const SourceMoveBlend slowBlend = computeSourceMoveBlend(slow);
  AnimationPoseInput interior;
  interior.hasMove = true;
  interior.moveX = slowBlend.moveX;
  interior.moveY = slowBlend.moveY;
  interior.sourceThreeWay = true;
  PoseGridCoordinate interiorCoordinate;
  const bool interiorOk = poseGridCoordinates(fixture.model, fixture.sequence, interior,
      interiorCoordinate, reason);
  const SourceThreeWayBlend expectedBlend = computeSourceThreeWayBlend(
    interiorCoordinate.index[0], interiorCoordinate.index[1],
    interiorCoordinate.fraction[0], interiorCoordinate.fraction[1]);
  float sum = 0.0f;
  bool sameWeights = true;
  for (std::size_t k = 0; k < 3; ++k) {
    sum += interiorCoordinate.weight[k];
    if (!near(interiorCoordinate.weight[k], expectedBlend.weight[k])) sameWeights = false;
  }
  check(interiorOk && interiorCoordinate.cell[3] == -1
      && near(sum, 1.0f) && sameWeights,
    "grid-interior-uses-three-way-triangle",
    "move=" + vectorText("xy", slowBlend.moveX, slowBlend.moveY)
      + " index=" + std::to_string(interiorCoordinate.index[0]) + ","
      + std::to_string(interiorCoordinate.index[1])
      + " fraction=" + std::to_string(interiorCoordinate.fraction[0]) + ","
      + std::to_string(interiorCoordinate.fraction[1]));

  // With the flag off the same interior lookup must keep the four-corner
  // bilinear reading: all four cells present, the fourth slot non-negative.
  interior.sourceThreeWay = false;
  PoseGridCoordinate bilinearCoordinate;
  const bool bilinearOk = poseGridCoordinates(fixture.model, fixture.sequence, interior,
      bilinearCoordinate, reason);
  check(bilinearOk && bilinearCoordinate.cell[3] >= 0
      && bilinearCoordinate.weight[0] > 0.0f && bilinearCoordinate.weight[3] > 0.0f,
    "grid-flag-off-keeps-bilinear");
}

} // namespace

int main() {
  directionTable();
  speedAndIdle();
  eightWayAndActivity();
  threeWayTable();
  gridSelection();
  movementTiming();
  if (failures == 0) {
    std::printf("A8-MOVE-BLEND=PASS\n");
    return 0;
  }
  std::printf("A8-MOVE-BLEND=FAIL failures=%d\n", failures);
  return 1;
}
