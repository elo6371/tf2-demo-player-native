// CA-02b interpolation-view probe (self-test + one red control; no D3D, no capture).
// Built as the entity_interp_view_probe target by native/cmake/tf2-probes-protocol.cmake.
//
// WHY A SELF-TEST. The view is a set of hold rules and one blend; each rule is a
// claim about what a consumer must read at a render time that is not a packet
// tick. Every claim below is decided on synthetic rows whose answer is written
// down before the code runs, so a mistake shows up as a red assertion rather
// than as a player sliding through a wall later. The acceptance items named in
// CA-02-INTERP-PLAN section 3 are asserted literally: frac=0 is byte-identical to
// the retained row; frac=0.5 is the midpoint; teleport, cross-lifetime, dormant
// and parent changes all hold; the trace line has the specified shape.
//
// Usage: entity_interp_view_probe --self-test
// Exit: 0 = every assertion held; 1 = one did not; 2 = could not run.

#include "demo_header.h"
#include "entity_interp_view.h"
#include "entity_model.h"
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

// --self-test-verbose turns every assertion into one machine-readable line,
// "CHECK[<ordinal>] <label> = ok|fail". The mutation runner counts those lines and
// matches them one by one, so "the suite ran and 69 assertions passed" cannot be
// faked by a suite that silently ran a shorter list (group-c N4, lead m01360).
bool g_verboseChecks = false;

void check(bool condition, const char* what) {
  ++g_checks;
  if (g_verboseChecks) {
    std::printf("CHECK[%d] %s = %s\n", g_checks, what, condition ? "ok" : "fail");
  }
  if (condition) return;
  ++g_failures;
  std::printf("SELF-TEST FAILED: %s\n", what);
}

void checkText(const std::string& actual, const char* expected, const char* what) {
  ++g_checks;
  const bool ok = actual == expected;
  if (g_verboseChecks) {
    std::printf("CHECK[%d] %s = %s\n", g_checks, what, ok ? "ok" : "fail");
  }
  if (ok) return;
  ++g_failures;
  std::printf("SELF-TEST FAILED: %s\n  expected: %s\n  actual:   %s\n", what,
              expected, actual.c_str());
}

constexpr std::uint16_t kOrigin = static_cast<std::uint16_t>(tf2::native::kEntityTransformHasOrigin);
constexpr std::uint16_t kAngles = static_cast<std::uint16_t>(tf2::native::kEntityTransformHasAngles);
constexpr std::uint16_t kDormant = static_cast<std::uint16_t>(tf2::native::kEntityTransformDormant);
constexpr std::uint16_t kBothChannels = static_cast<std::uint16_t>(kOrigin | kAngles);
constexpr std::uint16_t kPlayer = static_cast<std::uint16_t>(tf2::native::kEntityTransformPlayerClass);

tf2::native::EntityTransformSample makeRow(std::int32_t tick, std::uint16_t entity,
                                           std::uint32_t generation, std::uint16_t flags,
                                           float x, float y, float z) {
  tf2::native::EntityTransformSample row{};
  row.tick = tick;
  row.entityIndex = entity;
  row.generation = generation;
  row.classId = 240;
  row.flags = flags;
  row.origin[0] = x;
  row.origin[1] = y;
  row.origin[2] = z;
  return row;
}

void setAngles(tf2::native::EntityTransformSample& row, float pitch, float yaw, float roll) {
  row.angles[0] = pitch;
  row.angles[1] = yaw;
  row.angles[2] = roll;
}

void setParent(tf2::native::EntityTransformSample& row, std::int32_t parent,
               std::int32_t attachment) {
  row.moveParent = parent;
  row.parentAttachment = attachment;
}

tf2::native::EntityInterpLimits libraryLimits() {
  tf2::native::EntityInterpLimits limits;
  limits.enabled = true;  // the library default is OFF (fail-closed); opt in here.
  return limits;
}

tf2::native::EntityInterpolatedTransform query(
    const std::vector<tf2::native::EntityTransformSample>& rows,
    const tf2::native::EntityInterpIndex& index, std::uint16_t entity, std::uint32_t generation,
    double sceneTick) {
  return tf2::native::interpolatedTransform(rows, index, entity, generation, sceneTick,
                                            libraryLimits());
}

bool sameBits(const float left[3], const float right[3]) {
  return std::memcmp(left, right, sizeof(float) * 3u) == 0;
}

float angleDelta(float left, float right) {
  float delta = left - right;
  while (delta > 180.0f) delta -= 360.0f;
  while (delta < -180.0f) delta += 360.0f;
  return delta;
}

// Two rows one lifetime, ten ticks apart, both channels present.
std::vector<tf2::native::EntityTransformSample> twoRowSeries(std::uint16_t entity,
                                                              std::uint16_t extraFlags) {
  std::vector<tf2::native::EntityTransformSample> rows;
  tf2::native::EntityTransformSample a = makeRow(100, entity, 1u,
                                                 static_cast<std::uint16_t>(kOrigin | kAngles | extraFlags),
                                                 1.0f, 2.0f, 3.0f);
  setAngles(a, 10.0f, 20.0f, 30.0f);
  tf2::native::EntityTransformSample b = makeRow(110, entity, 1u,
                                                 static_cast<std::uint16_t>(kOrigin | kAngles | extraFlags),
                                                 11.0f, 22.0f, 33.0f);
  setAngles(b, 10.0f, 20.0f, 30.0f);
  rows.push_back(a);
  rows.push_back(b);
  return rows;
}

// frac=0 is a hold copied from the retained row: the acceptance is byte equality,
// not near equality.
void testExactTickIsByteIdentical() {
  const std::vector<tf2::native::EntityTransformSample> rows = twoRowSeries(12u, 0u);
  const tf2::native::EntityInterpIndex index = tf2::native::buildEntityInterpIndex(rows);
  const tf2::native::EntityInterpolatedTransform out = query(rows, index, 12u, 1u, 100.0);
  check(out.valid, "exact tick answers");
  check(std::strcmp(out.source, "hold") == 0, "exact tick is a hold");
  check(std::strcmp(out.reason, "ok") == 0, "exact tick reason ok");
  check(out.tickA == 100 && out.tickB == 100, "exact tick has no bracket");
  check(out.frac == 0.0, "exact tick reports frac 0");
  check(sameBits(out.origin, rows[0].origin), "frac=0 origin is byte-identical");
  check(sameBits(out.angles, rows[0].angles), "frac=0 angles are byte-identical");
}

void testMidpoint() {
  const std::vector<tf2::native::EntityTransformSample> rows = twoRowSeries(12u, 0u);
  const tf2::native::EntityInterpIndex index = tf2::native::buildEntityInterpIndex(rows);
  const tf2::native::EntityInterpolatedTransform out = query(rows, index, 12u, 1u, 105.0);
  check(out.valid, "midpoint answers");
  check(std::strcmp(out.source, "lerp") == 0, "midpoint blends");
  check(out.tickA == 100 && out.tickB == 110, "midpoint keeps the bracket");
  check(std::fabs(out.frac - 0.5) < 1e-12, "midpoint frac is 0.5");
  check(sameBits(out.origin, rows[0].origin) == false, "midpoint moved the position");
  // The midpoint of exact binary values is exact (0 + 0.5 * 12 == 6), so this is
  // an equality, not a tolerance: a tolerance here would also pass a wrong frac.
  check(out.origin[0] == 6.0f && out.origin[1] == 12.0f && out.origin[2] == 18.0f,
        "midpoint is the exact linear midpoint");
  check(sameBits(out.angles, rows[0].angles),
        "equal angles keep their exact bits instead of a quaternion round trip");
}

void testAngleBlend() {
  std::vector<tf2::native::EntityTransformSample> rows;
  tf2::native::EntityTransformSample a = makeRow(100, 13u, 1u, kBothChannels, 0.0f, 0.0f, 0.0f);
  tf2::native::EntityTransformSample b = makeRow(110, 13u, 1u, kBothChannels, 0.0f, 0.0f, 0.0f);
  setAngles(a, 0.0f, 0.0f, 0.0f);
  setAngles(b, 0.0f, 90.0f, 0.0f);
  rows.push_back(a);
  rows.push_back(b);
  const tf2::native::EntityInterpIndex index = tf2::native::buildEntityInterpIndex(rows);
  const tf2::native::EntityInterpolatedTransform out = query(rows, index, 13u, 1u, 105.0);
  check(out.hasAngles, "angles blended");
  // 1e-5f is above the 1e-6..1e-5 quaternion round-trip noise and far below anything
  // a wrong slerp produces (a wrong sign or a 340 degree path is off by 90). An
  // earlier 1e-2f was three orders of magnitude wider than the noise.
  check(std::fabs(angleDelta(out.angles[1], 45.0f)) < 1e-5f, "yaw midpoint is 45 degrees");
  check(std::fabs(angleDelta(out.angles[0], 0.0f)) < 1e-5f, "pitch unchanged");
}

// The shortest-path item: 350 -> 10 must pass through 0, not through 180.
void testAngleShortestPath() {
  std::vector<tf2::native::EntityTransformSample> rows;
  tf2::native::EntityTransformSample a = makeRow(100, 14u, 1u, kBothChannels, 0.0f, 0.0f, 0.0f);
  tf2::native::EntityTransformSample b = makeRow(110, 14u, 1u, kBothChannels, 0.0f, 0.0f, 0.0f);
  setAngles(a, 0.0f, 350.0f, 0.0f);
  setAngles(b, 0.0f, 10.0f, 0.0f);
  rows.push_back(a);
  rows.push_back(b);
  const tf2::native::EntityInterpIndex index = tf2::native::buildEntityInterpIndex(rows);
  const tf2::native::EntityInterpolatedTransform out = query(rows, index, 14u, 1u, 105.0);
  check(std::fabs(angleDelta(out.angles[1], 0.0f)) < 1e-5f,
        "350 -> 10 blends through 0 (20 degree path, not 340)");
}

// The teleport rule: travel faster than the class limit is a hold.
void testSpeedHold() {
  std::vector<tf2::native::EntityTransformSample> rows;
  rows.push_back(makeRow(100, 20u, 1u, kOrigin, 0.0f, 0.0f, 0.0f));
  rows.push_back(makeRow(110, 20u, 1u, kOrigin, 1000.0f, 0.0f, 0.0f));
  const tf2::native::EntityInterpIndex index = tf2::native::buildEntityInterpIndex(rows);
  const tf2::native::EntityInterpolatedTransform out = query(rows, index, 20u, 1u, 105.0);
  check(std::strcmp(out.source, "hold") == 0, "teleport holds");
  check(std::strcmp(out.reason, "speed") == 0, "teleport reason speed");
  check(sameBits(out.origin, rows[0].origin), "teleport holds the earlier position");
}

// The limits differ by class: 300 units over 10 ticks is 1980 units/s, over the
// player limit and under the other limit.
void testPlayerSpeedLimitIsTighter() {
  std::vector<tf2::native::EntityTransformSample> props;
  props.push_back(makeRow(100, 21u, 1u, kOrigin, 0.0f, 0.0f, 0.0f));
  props.push_back(makeRow(110, 21u, 1u, kOrigin, 300.0f, 0.0f, 0.0f));
  const tf2::native::EntityInterpIndex propIndex = tf2::native::buildEntityInterpIndex(props);
  const tf2::native::EntityInterpolatedTransform propOut = query(props, propIndex, 21u, 1u, 105.0);
  check(std::strcmp(propOut.source, "lerp") == 0, "a prop below 4000 units/s blends");

  std::vector<tf2::native::EntityTransformSample> players;
  players.push_back(makeRow(100, 22u, 1u, static_cast<std::uint16_t>(kOrigin | kPlayer), 0.0f, 0.0f, 0.0f));
  players.push_back(makeRow(110, 22u, 1u, static_cast<std::uint16_t>(kOrigin | kPlayer), 300.0f, 0.0f, 0.0f));
  const tf2::native::EntityInterpIndex playerIndex = tf2::native::buildEntityInterpIndex(players);
  const tf2::native::EntityInterpolatedTransform playerOut = query(players, playerIndex, 22u, 1u, 105.0);
  check(std::strcmp(playerOut.reason, "speed") == 0, "a player above 1250 units/s holds");
}

void testGapHold() {
  std::vector<tf2::native::EntityTransformSample> rows;
  rows.push_back(makeRow(100, 23u, 1u, kOrigin, 5.0f, 0.0f, 0.0f));
  rows.push_back(makeRow(130, 23u, 1u, kOrigin, 5.0f, 0.0f, 0.0f));
  const tf2::native::EntityInterpIndex index = tf2::native::buildEntityInterpIndex(rows);
  const tf2::native::EntityInterpolatedTransform out = query(rows, index, 23u, 1u, 115.0);
  // The reason alone is satisfied by any hold; the bracket says the gap rule was
  // the one that fired for the 100..130 pair rather than an edge or a span rule.
  check(std::strcmp(out.reason, "gap") == 0, "a 30 tick gap holds");
  check(out.tickA == 100 && out.tickB == 130, "the gap hold reports the 100..130 bracket");
  check(sameBits(out.origin, rows[0].origin), "gap hold keeps the earlier position");
}

void testDormantHold() {
  std::vector<tf2::native::EntityTransformSample> rows;
  rows.push_back(makeRow(100, 24u, 1u, static_cast<std::uint16_t>(kOrigin | kDormant),
                         7.0f, 8.0f, 9.0f));
  rows.push_back(makeRow(110, 24u, 1u, kOrigin, 30.0f, 0.0f, 0.0f));
  const tf2::native::EntityInterpIndex index = tf2::native::buildEntityInterpIndex(rows);
  const tf2::native::EntityInterpolatedTransform out = query(rows, index, 24u, 1u, 105.0);
  check(std::strcmp(out.reason, "dormant") == 0, "a dormant bracket holds");
  check(sameBits(out.origin, rows[0].origin), "dormant hold is the last known position");

  // The dormant row at the tail of a recording is the placement the draw gate
  // freezes on; the view must answer with it, not with the origin.
  std::vector<tf2::native::EntityTransformSample> tail;
  tail.push_back(makeRow(200, 25u, 1u, static_cast<std::uint16_t>(kOrigin | kDormant),
                         4.0f, 5.0f, 6.0f));
  const tf2::native::EntityInterpIndex tailIndex = tf2::native::buildEntityInterpIndex(tail);
  const tf2::native::EntityInterpolatedTransform tailOut = query(tail, tailIndex, 25u, 1u, 260.0);
  check(std::strcmp(tailOut.reason, "edge") == 0, "past the last row holds at the edge");
  check(sameBits(tailOut.origin, tail[0].origin), "edge hold is the last retained position");
}

void testParentHold() {
  std::vector<tf2::native::EntityTransformSample> parentChange;
  tf2::native::EntityTransformSample a = makeRow(100, 26u, 1u, kOrigin, 0.0f, 0.0f, 0.0f);
  tf2::native::EntityTransformSample b = makeRow(110, 26u, 1u, kOrigin, 10.0f, 0.0f, 0.0f);
  setParent(a, 5, 0);
  setParent(b, 7, 0);
  parentChange.push_back(a);
  parentChange.push_back(b);
  const tf2::native::EntityInterpIndex parentIndex =
      tf2::native::buildEntityInterpIndex(parentChange);
  check(std::strcmp(query(parentChange, parentIndex, 26u, 1u, 105.0).reason, "parent") == 0,
        "a move-parent change holds");

  std::vector<tf2::native::EntityTransformSample> attachmentChange;
  tf2::native::EntityTransformSample c = makeRow(100, 27u, 1u, kOrigin, 0.0f, 0.0f, 0.0f);
  tf2::native::EntityTransformSample d = makeRow(110, 27u, 1u, kOrigin, 10.0f, 0.0f, 0.0f);
  setParent(c, 5, 0);
  setParent(d, 5, 1);
  attachmentChange.push_back(c);
  attachmentChange.push_back(d);
  const tf2::native::EntityInterpIndex attachmentIndex =
      tf2::native::buildEntityInterpIndex(attachmentChange);
  check(std::strcmp(query(attachmentChange, attachmentIndex, 27u, 1u, 105.0).reason, "parent") == 0,
        "a parent-attachment change holds");

  // CA-02b PREP: valid parent held constant across bracket (including
  // m_iParentAttachment == -1) skips normal interpolation, while an invalid
  // parent handle normalized to no parent (-1, flag clear) still interpolates.
  constexpr std::uint16_t kHasMoveParent =
      static_cast<std::uint16_t>(tf2::native::kEntityTransformHasMoveParent);
  constexpr std::uint16_t kHasParentAtt =
      static_cast<std::uint16_t>(tf2::native::kEntityTransformHasParentAttachment);
  std::vector<tf2::native::EntityTransformSample> validConstantParent;
  tf2::native::EntityTransformSample vpA = makeRow(100, 28u, 1u,
      static_cast<std::uint16_t>(kOrigin | kHasMoveParent), 0.0f, 0.0f, 0.0f);
  tf2::native::EntityTransformSample vpB = makeRow(110, 28u, 1u,
      static_cast<std::uint16_t>(kOrigin | kHasMoveParent), 10.0f, 0.0f, 0.0f);
  setParent(vpA, 5, -1);
  setParent(vpB, 5, -1);
  validConstantParent.push_back(vpA);
  validConstantParent.push_back(vpB);
  const tf2::native::EntityInterpIndex vpIndex =
      tf2::native::buildEntityInterpIndex(validConstantParent);
  const tf2::native::EntityInterpolatedTransform vpOut = query(validConstantParent, vpIndex, 28u, 1u, 105.0);
  check((vpA.flags & kHasParentAtt) == 0 && std::strcmp(vpOut.source, "hold") == 0
            && std::strcmp(vpOut.reason, "parent") == 0,
        "valid parent with m_iParentAttachment == -1 skips normal interpolation");

  std::vector<tf2::native::EntityTransformSample> invalidParentNormalized;
  tf2::native::EntityTransformSample invA = makeRow(100, 29u, 1u, kOrigin, 0.0f, 0.0f, 0.0f);
  tf2::native::EntityTransformSample invB = makeRow(110, 29u, 1u, kOrigin, 10.0f, 0.0f, 0.0f);
  setParent(invA, -1, 0);
  setParent(invB, -1, 0);
  invalidParentNormalized.push_back(invA);
  invalidParentNormalized.push_back(invB);
  const tf2::native::EntityInterpIndex invIndex =
      tf2::native::buildEntityInterpIndex(invalidParentNormalized);
  const tf2::native::EntityInterpolatedTransform invOut =
      query(invalidParentNormalized, invIndex, 29u, 1u, 105.0);
  check(invOut.valid && std::strcmp(invOut.source, "lerp") == 0
            && std::strcmp(invOut.reason, "ok") == 0
            && invOut.origin[0] == 5.0f
            && invOut.tickA == 100 && invOut.tickB == 110,
        "normalized invalid parent (0xffffffff -> -1) still interpolates");
}

// Two lifetimes of one slot: the old rows must not be reachable from the new
// lifetime, and the old lifetime's tail still holds its own last value.
void testLifetimeIsolation() {
  std::vector<tf2::native::EntityTransformSample> rows;
  rows.push_back(makeRow(100, 30u, 1u, kOrigin, 1.0f, 0.0f, 0.0f));
  rows.push_back(makeRow(120, 30u, 1u, kOrigin, 3.0f, 0.0f, 0.0f));
  rows.push_back(makeRow(200, 30u, 2u, kOrigin, 9.0f, 0.0f, 0.0f));
  const tf2::native::EntityInterpIndex index = tf2::native::buildEntityInterpIndex(rows);
  check(index.series.size() == 2u, "two lifetimes get two series");
  const tf2::native::EntityInterpolatedTransform beforeEnter = query(rows, index, 30u, 2u, 105.0);
  check(!beforeEnter.valid, "a new lifetime does not answer before its first row");
  check(std::strcmp(beforeEnter.reason, "before-first") == 0, "reason before-first");
  const tf2::native::EntityInterpolatedTransform oldTail = query(rows, index, 30u, 1u, 250.0);
  check(oldTail.valid && std::strcmp(oldTail.reason, "edge") == 0,
        "the old lifetime still holds its own tail");
  check(oldTail.origin[0] == 3.0f, "the old lifetime's tail is its own last row");
  const tf2::native::EntityInterpolatedTransform oldMid = query(rows, index, 30u, 1u, 110.0);
  check(oldMid.valid && std::strcmp(oldMid.source, "lerp") == 0,
        "the old lifetime has no row from the new one mixed in");
  // source==lerp alone is satisfied by a blend of the wrong pair; 2.0 is the exact
  // midpoint of this lifetime's own 1.0 -> 3.0, while mixing in the new lifetime's
  // 9.0 cannot produce 2.0.
  check(oldMid.origin[0] == 2.0f, "the old lifetime blends its own 1.0 -> 3.0 rows");
  check(!query(rows, index, 30u, 3u, 110.0).valid, "an unknown generation has no series");
}

void testUnknownEntityAndEdges() {
  const std::vector<tf2::native::EntityTransformSample> rows = twoRowSeries(31u, 0u);
  const tf2::native::EntityInterpIndex index = tf2::native::buildEntityInterpIndex(rows);
  const tf2::native::EntityInterpolatedTransform unknown = query(rows, index, 99u, 1u, 105.0);
  check(!unknown.valid && std::strcmp(unknown.reason, "no-series") == 0,
        "an untracked entity has no series");
  const tf2::native::EntityInterpolatedTransform before = query(rows, index, 31u, 1u, 90.0);
  check(!before.valid && std::strcmp(before.reason, "before-first") == 0,
        "before the first row is not a hold");
  const tf2::native::EntityInterpolatedTransform tail = query(rows, index, 31u, 1u, 500.0);
  check(tail.valid && sameBits(tail.origin, rows[1].origin),
        "past the last row holds the last retained value");
}

void testMiddleRowExact() {
  std::vector<tf2::native::EntityTransformSample> rows;
  rows.push_back(makeRow(100, 32u, 1u, kOrigin, 0.0f, 0.0f, 0.0f));
  rows.push_back(makeRow(110, 32u, 1u, kOrigin, 5.0f, 0.0f, 0.0f));
  rows.push_back(makeRow(120, 32u, 1u, kOrigin, 10.0f, 0.0f, 0.0f));
  const tf2::native::EntityInterpIndex index = tf2::native::buildEntityInterpIndex(rows);
  const tf2::native::EntityInterpolatedTransform out = query(rows, index, 32u, 1u, 110.0);
  check(out.valid && std::strcmp(out.source, "hold") == 0, "an interior row tick is a hold");
  check(sameBits(out.origin, rows[1].origin), "interior exact tick is byte-identical");
}

void testChannels() {
  std::vector<tf2::native::EntityTransformSample> originOnly;
  originOnly.push_back(makeRow(100, 33u, 1u, kOrigin, 0.0f, 0.0f, 0.0f));
  originOnly.push_back(makeRow(110, 33u, 1u, kOrigin, 10.0f, 0.0f, 0.0f));
  const tf2::native::EntityInterpIndex originIndex = tf2::native::buildEntityInterpIndex(originOnly);
  const tf2::native::EntityInterpolatedTransform originOut =
      query(originOnly, originIndex, 33u, 1u, 105.0);
  check(originOut.valid && originOut.hasOrigin && !originOut.hasAngles,
        "origin without angles blends the channel it has");
  check(originOut.origin[0] == 5.0f, "origin-only midpoint is the exact 0.0 -> 10.0 midpoint");

  std::vector<tf2::native::EntityTransformSample> bare;
  bare.push_back(makeRow(100, 34u, 1u, 0u, 0.0f, 0.0f, 0.0f));
  bare.push_back(makeRow(110, 34u, 1u, 0u, 0.0f, 0.0f, 0.0f));
  const tf2::native::EntityInterpIndex bareIndex = tf2::native::buildEntityInterpIndex(bare);
  const tf2::native::EntityInterpolatedTransform bareOut = query(bare, bareIndex, 34u, 1u, 105.0);
  check(bareOut.valid && !bareOut.hasOrigin && !bareOut.hasAngles,
        "no channels is reported, not invented");
  check(std::strcmp(bareOut.reason, "no-channels") == 0, "reason no-channels");

  // Angles without origin: the angle channel must blend while the position channel
  // stays absent. Asserting only hasOrigin/hasAngles would pass a view that invented
  // the world origin, so the blended angle value is asserted as well.
  std::vector<tf2::native::EntityTransformSample> anglesOnly;
  tf2::native::EntityTransformSample aoA = makeRow(100, 37u, 1u, kAngles, 0.0f, 0.0f, 0.0f);
  tf2::native::EntityTransformSample aoB = makeRow(110, 37u, 1u, kAngles, 0.0f, 0.0f, 0.0f);
  setAngles(aoA, 0.0f, 0.0f, 0.0f);
  setAngles(aoB, 0.0f, 90.0f, 0.0f);
  anglesOnly.push_back(aoA);
  anglesOnly.push_back(aoB);
  const tf2::native::EntityInterpIndex anglesIndex =
      tf2::native::buildEntityInterpIndex(anglesOnly);
  const tf2::native::EntityInterpolatedTransform anglesOut =
      query(anglesOnly, anglesIndex, 37u, 1u, 105.0);
  check(anglesOut.valid && anglesOut.hasAngles && !anglesOut.hasOrigin,
        "angles without origin blends the angle channel only");
  check(std::fabs(angleDelta(anglesOut.angles[1], 45.0f)) < 1e-5f,
        "angles-only midpoint is 45 degrees");
}

class AliveAtFirstRowOnly : public tf2::native::EntityInterpDeathQuery {
 public:
  bool alive(std::uint16_t, std::uint32_t, std::int32_t tick) const override {
    return tick <= 100;
  }
};

void testDeathHook() {
  const std::vector<tf2::native::EntityTransformSample> rows = twoRowSeries(35u, 0u);
  const tf2::native::EntityInterpIndex index = tf2::native::buildEntityInterpIndex(rows);
  tf2::native::EntityInterpLimits limits;
  limits.enabled = true;  // the library default is OFF (fail-closed); opt in here.
  tf2::native::EntityInterpolatedTransform without =
      tf2::native::interpolatedTransform(rows, index, 35u, 1u, 105.0, limits, nullptr);
  check(std::strcmp(without.source, "lerp") == 0, "no death query means the rule is skipped");
  const AliveAtFirstRowOnly queryAlive;
  const tf2::native::EntityInterpolatedTransform with =
      tf2::native::interpolatedTransform(rows, index, 35u, 1u, 105.0, limits, &queryAlive);
  check(std::strcmp(with.source, "hold") == 0 && std::strcmp(with.reason, "dead") == 0,
        "a supplied death query that says not alive holds");
}

void testDefaultIsOff() {
  // The library default must be OFF: CA-02c is the only caller that turns the
  // view on, and until it does no index is built. This assertion is mutated by
  // flipping the default back to true, which is a one-line, exact red.
  const tf2::native::EntityInterpLimits defaults;
  check(!defaults.enabled, "the view defaults to off (fail-closed)");
  check(defaults.maxGapTicks == 20u, "the gap limit is 20 ticks");
  check(defaults.tickIntervalSeconds == 1.0 / 66.0, "one row per 66 Hz tick");
}

void testDisabled() {
  const std::vector<tf2::native::EntityTransformSample> rows = twoRowSeries(36u, 0u);
  const tf2::native::EntityInterpIndex index = tf2::native::buildEntityInterpIndex(rows);
  tf2::native::EntityInterpLimits limits;
  limits.enabled = false;
  const tf2::native::EntityInterpolatedTransform out =
      tf2::native::interpolatedTransform(rows, index, 36u, 1u, 105.0, limits, nullptr);
  check(!out.valid && std::strcmp(out.reason, "disabled") == 0, "disabled view answers nothing");
}

void testIndexShape() {
  std::vector<tf2::native::EntityTransformSample> rows;
  rows.push_back(makeRow(100, 40u, 1u, kOrigin, 0.0f, 0.0f, 0.0f));
  rows.push_back(makeRow(100, 41u, 1u, static_cast<std::uint16_t>(kOrigin | kPlayer), 0.0f, 0.0f, 0.0f));
  rows.push_back(makeRow(110, 40u, 1u, kOrigin, 0.0f, 0.0f, 0.0f));
  rows.push_back(makeRow(110, 41u, 1u, static_cast<std::uint16_t>(kOrigin | kPlayer), 0.0f, 0.0f, 0.0f));
  const tf2::native::EntityInterpIndex index = tf2::native::buildEntityInterpIndex(rows);
  check(index.series.size() == 2u, "index has one series per lifetime");
  check(index.order.size() == rows.size(), "index order covers every row once");
  // The order is two contiguous per-series slices, each a permutation of its own
  // rows: entity 40 owns rows 0 and 2, entity 41 owns rows 1 and 3. Asserting the
  // content (not just the size) is what makes a broken order cursor go red here.
  const std::uint32_t expectedOrder[4] = {0u, 2u, 1u, 3u};
  bool orderMatches = index.order.size() == 4u;
  for (std::size_t i = 0u; orderMatches && i < index.order.size(); ++i) {
    orderMatches = index.order[i] == expectedOrder[i];
  }
  check(orderMatches, "index order is {0,2,1,3}: per-series slices, not interleaved");
  const tf2::native::EntityInterpSeries* player =
      tf2::native::findEntityInterpSeries(index, 41u, 1u);
  check(player != nullptr && player->playerClass, "the player flag is carried on the series");
  check(tf2::native::findEntityInterpSeries(index, 41u, 9u) == nullptr,
        "a generation that never existed has no series");
  check(tf2::native::buildEntityInterpIndex({}).series.empty(), "an empty recording has no series");
}

// Defensive: out-of-order rows are flagged, and a query still answers instead of
// reading outside the series.
void testOutOfOrderIsFlagged() {
  std::vector<tf2::native::EntityTransformSample> rows;
  rows.push_back(makeRow(100, 42u, 1u, kOrigin, 0.0f, 0.0f, 0.0f));
  rows.push_back(makeRow(130, 42u, 1u, kOrigin, 30.0f, 0.0f, 0.0f));
  rows.push_back(makeRow(110, 42u, 1u, kOrigin, 10.0f, 0.0f, 0.0f));
  const tf2::native::EntityInterpIndex index = tf2::native::buildEntityInterpIndex(rows);
  const tf2::native::EntityInterpSeries* series = tf2::native::findEntityInterpSeries(index, 42u, 1u);
  check(series != nullptr && series->timeOrderBroken, "descending ticks are flagged");
  // 105 is bracketed by the first two rows in vector order, so the linear scan
  // finds them even though the series is not sorted. This assertion is only a crash
  // guard: it says the flagged path answers instead of reading outside the series.
  // The value assertions for a bracketed read live in testGapHold.
  check(query(rows, index, 42u, 1u, 105.0).valid, "a flagged series still answers safely");
}

void testTraceShape() {
  const std::vector<tf2::native::EntityTransformSample> rows = twoRowSeries(12u, 0u);
  const tf2::native::EntityInterpIndex index = tf2::native::buildEntityInterpIndex(rows);
  const tf2::native::EntityInterpolatedTransform out = query(rows, index, 12u, 1u, 105.0);
  checkText(tf2::native::formatEntityInterpTrace(out),
            "interp: ent=12 frac=0.500 src=lerp reason=ok",
            "the interp trace shape is exactly as specified");
  const tf2::native::EntityInterpolatedTransform held = query(rows, index, 12u, 1u, 100.0);
  checkText(tf2::native::formatEntityInterpTrace(held),
            "interp: ent=12 frac=0.000 src=hold reason=ok",
            "the hold trace shape is exactly as specified");
}

// ---- CA-02c: the bracket must answer exactly what interpolatedTransform does --
// The bracket is the same decision handed to a consumer instead of blended. If
// the two disagree about validity, reason, ticks, channels or the held row, then
// "one evaluation per entity" has quietly become two answers. The scene ticks
// below are pinned to scenarios whose interpolatedTransform output the tests
// above already fix, so a drift in either side is red.
void checkBracketMatchesView(
    const std::vector<tf2::native::EntityTransformSample>& rows,
    const tf2::native::EntityInterpIndex& index, std::uint16_t entity,
    std::uint32_t generation, double sceneTick, const char* label) {
  const tf2::native::EntityInterpolatedTransform view =
      query(rows, index, entity, generation, sceneTick);
  const tf2::native::EntityInterpBracket bracket = tf2::native::entityInterpBracketAt(
      rows, index, entity, sceneTick, libraryLimits());
  std::string where = std::string(label) + " bracket/view valid";
  check(view.valid == bracket.valid, where.c_str());
  if (!view.valid || !bracket.valid) {
    where = std::string(label) + " bracket/view invalid reason";
    check(std::strcmp(view.reason, bracket.reason) == 0, where.c_str());
    return;
  }
  where = std::string(label) + " bracket/view source";
  check(std::strcmp(view.source, bracket.source) == 0, where.c_str());
  where = std::string(label) + " bracket/view reason";
  check(std::strcmp(view.reason, bracket.reason) == 0, where.c_str());
  where = std::string(label) + " bracket/view ticks";
  check(view.tickA == bracket.tickA && view.tickB == bracket.tickB, where.c_str());
  where = std::string(label) + " bracket/view channels";
  check(view.hasOrigin == bracket.hasOrigin && view.hasAngles == bracket.hasAngles,
        where.c_str());
  where = std::string(label) + " bracket/view frac";
  check(std::fabs(view.frac - bracket.frac) < 1e-12, where.c_str());
  if (std::strcmp(bracket.source, "lerp") == 0) {
    // The consumer's arithmetic: the shared single-point core over the bracket's
    // own pair. View and core take the same double frac (the core narrows it),
    // so the midpoint scenarios below are exact and this tolerance is only for
    // the quaternion round trip.
    const tf2::native::InterpPose blended = tf2::native::evaluateSinglePointInterp(
        bracket.prev, bracket.curr, static_cast<float>(bracket.frac), true, false);
    where = std::string(label) + " bracket lerp origin";
    check(std::fabs(view.origin[0] - blended.origin[0]) < 1e-6f
              && std::fabs(view.origin[1] - blended.origin[1]) < 1e-6f
              && std::fabs(view.origin[2] - blended.origin[2]) < 1e-6f,
          where.c_str());
    where = std::string(label) + " bracket lerp angles";
    check(std::fabs(angleDelta(view.angles[0], blended.angles[0])) < 1e-4f
              && std::fabs(angleDelta(view.angles[1], blended.angles[1])) < 1e-4f
              && std::fabs(angleDelta(view.angles[2], blended.angles[2])) < 1e-4f,
          where.c_str());
  } else {
    // A hold is a copy of one row: prev == curr and both are the view's pose.
    where = std::string(label) + " hold prev == curr";
    check(sameBits(bracket.prev.origin, bracket.curr.origin)
              && sameBits(bracket.prev.angles, bracket.curr.angles),
          where.c_str());
    where = std::string(label) + " hold matches view";
    check((!view.hasOrigin || sameBits(view.origin, bracket.prev.origin))
              && (!view.hasAngles || sameBits(view.angles, bracket.prev.angles)),
          where.c_str());
  }
}

void testBracketEquivalence() {
  // P0 z-sibling at the view level: the rows carry the z the fixed row reader
  // takes from m_vecOrigin[2]; the bracket and the blend must keep it.
  std::vector<tf2::native::EntityTransformSample> zRows;
  zRows.push_back(makeRow(100, 70u, 1u, kBothChannels, 1.0f, 2.0f, 64.0f));
  zRows.push_back(makeRow(110, 70u, 1u, kBothChannels, 11.0f, 22.0f, 128.0f));
  setAngles(zRows[0], 10.0f, 20.0f, 30.0f);
  setAngles(zRows[1], 10.0f, 20.0f, 30.0f);
  const tf2::native::EntityInterpIndex zIndex = tf2::native::buildEntityInterpIndex(zRows);
  const tf2::native::EntityInterpBracket zBracket = tf2::native::entityInterpBracketAt(
      zRows, zIndex, 70u, 105.0, libraryLimits());
  check(zBracket.valid && std::strcmp(zBracket.source, "lerp") == 0,
        "P0 z-sibling bracket is a legal blend");
  check(zBracket.prev.origin[2] == 64.0f && zBracket.curr.origin[2] == 128.0f,
        "P0 z-sibling survives into prev/curr (not a zeroed z)");
  check(tf2::native::evaluateSinglePointInterp(zBracket.prev, zBracket.curr, 0.5f,
                                               true, false).origin[2] == 96.0f,
        "P0 z-sibling midpoint is 96, not 0");
  checkBracketMatchesView(zRows, zIndex, 70u, 1u, 105.0, "P0 z-sibling lerp");
  checkBracketMatchesView(zRows, zIndex, 70u, 1u, 100.0, "P0 z-sibling exact tick");
  checkBracketMatchesView(zRows, zIndex, 70u, 1u, 500.0, "P0 z-sibling edge");

  const std::vector<tf2::native::EntityTransformSample> plain = twoRowSeries(71u, 0u);
  const tf2::native::EntityInterpIndex plainIndex = tf2::native::buildEntityInterpIndex(plain);
  checkBracketMatchesView(plain, plainIndex, 71u, 1u, 105.0, "midpoint brackets the pair");

  std::vector<tf2::native::EntityTransformSample> dormant;
  dormant.push_back(makeRow(100, 72u, 1u, static_cast<std::uint16_t>(kOrigin | kDormant),
                            7.0f, 8.0f, 9.0f));
  dormant.push_back(makeRow(110, 72u, 1u, kOrigin, 30.0f, 0.0f, 0.0f));
  const tf2::native::EntityInterpIndex dormantIndex =
      tf2::native::buildEntityInterpIndex(dormant);
  checkBracketMatchesView(dormant, dormantIndex, 72u, 1u, 105.0, "dormant hold");

  std::vector<tf2::native::EntityTransformSample> gap;
  gap.push_back(makeRow(100, 73u, 1u, kOrigin, 5.0f, 0.0f, 0.0f));
  gap.push_back(makeRow(130, 73u, 1u, kOrigin, 5.0f, 0.0f, 0.0f));
  const tf2::native::EntityInterpIndex gapIndex = tf2::native::buildEntityInterpIndex(gap);
  checkBracketMatchesView(gap, gapIndex, 73u, 1u, 115.0, "gap hold");

  std::vector<tf2::native::EntityTransformSample> parent;
  tf2::native::EntityTransformSample pa = makeRow(100, 74u, 1u, kOrigin, 0.0f, 0.0f, 0.0f);
  tf2::native::EntityTransformSample pb = makeRow(110, 74u, 1u, kOrigin, 10.0f, 0.0f, 0.0f);
  setParent(pa, 5, 0);
  setParent(pb, 7, 0);
  parent.push_back(pa);
  parent.push_back(pb);
  const tf2::native::EntityInterpIndex parentIndex = tf2::native::buildEntityInterpIndex(parent);
  checkBracketMatchesView(parent, parentIndex, 74u, 1u, 105.0, "parent hold");

  std::vector<tf2::native::EntityTransformSample> teleport;
  teleport.push_back(makeRow(100, 75u, 1u, kOrigin, 0.0f, 0.0f, 0.0f));
  teleport.push_back(makeRow(110, 75u, 1u, kOrigin, 1000.0f, 0.0f, 0.0f));
  const tf2::native::EntityInterpIndex teleportIndex =
      tf2::native::buildEntityInterpIndex(teleport);
  checkBracketMatchesView(teleport, teleportIndex, 75u, 1u, 105.0, "speed hold");

  checkBracketMatchesView(plain, plainIndex, 71u, 1u, 90.0, "before-first is invalid");
  checkBracketMatchesView(plain, plainIndex, 99u, 1u, 105.0, "no-series is invalid");

  // Two lifetimes in one slot (S18.1). An index-only question used to be refused
  // outright; it now resolves by the scene tick, because the lifetimes of one
  // slot are disjoint in tick and the product's caller has a tick but no
  // generation. The generation-bearing view answers the same pair, and a genuine
  // tick overlap still refuses.
  std::vector<tf2::native::EntityTransformSample> recycled;
  recycled.push_back(makeRow(100, 76u, 1u, kOrigin, 1.0f, 0.0f, 0.0f));
  recycled.push_back(makeRow(110, 76u, 1u, kOrigin, 3.0f, 0.0f, 0.0f));
  recycled.push_back(makeRow(200, 76u, 2u, kOrigin, 9.0f, 0.0f, 0.0f));
  const tf2::native::EntityInterpIndex recycledIndex =
      tf2::native::buildEntityInterpIndex(recycled);
  check(recycledIndex.byEntity.size() == 1u
            && recycledIndex.byEntity.at(76u).size() == 2u,
        "index byEntity names both lifetimes of a recycled slot");
  const tf2::native::EntityInterpBracket byTick = tf2::native::entityInterpBracketAt(
      recycled, recycledIndex, 76u, 105.0, libraryLimits());
  check(byTick.valid && std::strcmp(byTick.reason, "ok") == 0
            && std::strcmp(byTick.source, "lerp") == 0
            && byTick.tickA == 100 && byTick.tickB == 110,
        "a recycled slot resolves to the lifetime its scene tick falls inside");
  const tf2::native::EntityInterpBracket noLifetime = tf2::native::entityInterpBracketAt(
      recycled, recycledIndex, 76u, 300.0, libraryLimits());
  check(!noLifetime.valid && std::strcmp(noLifetime.reason, "no-lifetime") == 0,
        "a tick outside every lifetime of the slot is no-lifetime, not a guess");
  // Overlapping lifetimes: the tick cannot separate them, so the refusal stands.
  std::vector<tf2::native::EntityTransformSample> overlap;
  overlap.push_back(makeRow(100, 77u, 1u, kOrigin, 1.0f, 0.0f, 0.0f));
  overlap.push_back(makeRow(200, 77u, 1u, kOrigin, 3.0f, 0.0f, 0.0f));
  overlap.push_back(makeRow(150, 77u, 2u, kOrigin, 5.0f, 0.0f, 0.0f));
  overlap.push_back(makeRow(250, 77u, 2u, kOrigin, 7.0f, 0.0f, 0.0f));
  const tf2::native::EntityInterpIndex overlapIndex =
      tf2::native::buildEntityInterpIndex(overlap);
  const tf2::native::EntityInterpBracket ambiguous = tf2::native::entityInterpBracketAt(
      overlap, overlapIndex, 77u, 175.0, libraryLimits());
  check(!ambiguous.valid && std::strcmp(ambiguous.reason, "ambiguous") == 0,
        "two lifetimes that both contain the scene tick are ambiguous, not a guess");
  check(query(recycled, recycledIndex, 76u, 1u, 105.0).valid,
        "the generation-bearing view still answers a recycled slot");
}

void testBracketTraceShape() {
  const std::vector<tf2::native::EntityTransformSample> rows = twoRowSeries(12u, 0u);
  const tf2::native::EntityInterpIndex index = tf2::native::buildEntityInterpIndex(rows);
  const tf2::native::EntityInterpBracket blended = tf2::native::entityInterpBracketAt(
      rows, index, 12u, 105.0, libraryLimits());
  checkText(tf2::native::formatEntityInterpBracketTrace(blended),
            "interp-bracket: ent=12 src=lerp reason=ok tickA=100 tickB=110 frac=0.500 "
            "origin=1 angles=1 prev=(1.00,2.00,3.00) curr=(11.00,22.00,33.00)",
            "the bracket trace shape is exactly as specified");
  const tf2::native::EntityInterpBracket held = tf2::native::entityInterpBracketAt(
      rows, index, 12u, 100.0, libraryLimits());
  checkText(tf2::native::formatEntityInterpBracketTrace(held),
            "interp-bracket: ent=12 src=hold reason=ok tickA=100 tickB=100 frac=0.000 "
            "origin=1 angles=1 prev=(1.00,2.00,3.00) curr=(1.00,2.00,3.00)",
            "the held bracket trace shape is exactly as specified");
  const tf2::native::EntityInterpBracket missing = tf2::native::entityInterpBracketAt(
      rows, index, 99u, 105.0, libraryLimits());
  checkText(tf2::native::formatEntityInterpBracketTrace(missing),
            "interp-bracket: ent=99 src=hold reason=no-series tickA=-1 tickB=-1 frac=0.000 "
            "origin=0 angles=0 prev=(0.00,0.00,0.00) curr=(0.00,0.00,0.00)",
            "the invalid bracket trace shape is exactly as specified");
}

void testMoveParentWorldMatrix() {
  std::vector<tf2::native::EntityState> states(4);
  states[1].classId = 10;  // parent func_door
  {
    auto& orig = states[1].properties["m_vecOrigin"];
    orig.type = tf2::native::SendPropType::Vector;
    orig.x = 1000.0f;
    orig.y = 2000.0f;
    orig.z = 300.0f;
    auto& rot = states[1].properties["m_angRotation"];
    rot.type = tf2::native::SendPropType::Vector;
    rot.x = 0.0f;
    rot.y = 90.0f;
    rot.z = 0.0f;
  }
  states[2].classId = 20;  // child prop_dynamic shutter
  {
    auto& orig = states[2].properties["m_vecOrigin"];
    orig.type = tf2::native::SendPropType::Vector;
    orig.x = 12.0f;
    orig.y = 0.0f;
    orig.z = 48.0f;
    auto& parent = states[2].properties["m_hMoveParent"];
    parent.type = tf2::native::SendPropType::Int;
    parent.intValue = 1;
  }
  std::array<float, 12> matrix{};
  std::string err;
  const bool ok = tf2::native::resolveEntityWorldMatrix(states, 2u, matrix, err);
  check(ok && err.empty(), "T6.4: child prop_dynamic resolves parented world matrix");
  // Parent yaw=90 deg maps child local (+12, 0, +48) -> world (1000 + 0, 2000 + 12, 300 + 48 - 0.1)
  check(std::fabs(matrix[3] - 1000.0f) < 0.05f
            && std::fabs(matrix[7] - 2012.0f) < 0.05f
            && std::fabs(matrix[11] - 348.0f) < 0.05f,
        "T6.4: parented child composes parent origin+yaw with single -0.1 Z bias");

  // A parent hidden by EF_NODRAW must fail closed: the child of a nodraw
  // parent is hidden with it (T6.4 dynamic-brush / model rule).
  {
    auto& effects = states[1].properties["m_fEffects"];
    effects.type = tf2::native::SendPropType::Int;
    effects.intValue = 0x20;  // EF_NODRAW (const.h) -- [S]
  }
  const bool hiddenOk = tf2::native::resolveEntityWorldMatrix(states, 2u, matrix, err, true);
  check(!hiddenOk && err == "map model parent is hidden by EF_NODRAW",
        "T6.4: parent with EF_NODRAW fails closed");
  states[1].properties.erase("m_fEffects");

  // Parent without live origin is a pure rotation/identity ancestor (DB-1
  // Class A) and resolves at the child's own local origin.
  states[1].properties.erase("m_vecOrigin");
  const bool noOriginOk = tf2::native::resolveEntityWorldMatrix(states, 2u, matrix, err);
  check(noOriginOk && std::fabs(matrix[11] - 48.0f) < 0.05f,
        "T6.4: parent missing live origin keeps DB-1 Class A unit-transform semantics");

  // T6.7: parent with neither origin nor angles must fail closed so child props do not pile up at (0,0,0).
  states[1].properties.erase("m_angRotation");
  const bool uninitParentOk = tf2::native::resolveEntityWorldMatrix(states, 2u, matrix, err, true);
  check(!uninitParentOk && err == "map model parent has no finite live transform",
        "T6.7: parent with neither origin nor angles fails closed");
}

void testT67BuildInstancesGuards() {
  std::vector<tf2::native::ServerClassSchema> schemas = {
    {0, "CTFAmmoPack", {}},
    {1, "CDynamicProp", {}},
    {2, "CBaseDoor", {}}
  };
  std::vector<tf2::native::EntityState> states(4);
  // Entity 1: EF_NODRAW ammo pack
  states[1].classId = 0;
  {
    auto& orig = states[1].properties["m_vecOrigin"];
    orig.type = tf2::native::SendPropType::Vector;
    orig.x = 120.0f; orig.y = 240.0f; orig.z = 64.0f;
    auto& eff = states[1].properties["m_fEffects"];
    eff.type = tf2::native::SendPropType::Int;
    eff.intValue = 0x20;
  }
  // Entity 2: parent CBaseDoor at (500, -300, 100), yaw 90
  states[2].classId = 2;
  {
    auto& orig = states[2].properties["m_vecOrigin"];
    orig.type = tf2::native::SendPropType::Vector;
    orig.x = 500.0f; orig.y = -300.0f; orig.z = 100.0f;
    auto& rot = states[2].properties["m_angRotation"];
    rot.type = tf2::native::SendPropType::Vector;
    rot.x = 0.0f; rot.y = 90.0f; rot.z = 0.0f;
  }
  // Entity 3: child CDynamicProp at local (10, 0, 20) parented to Entity 2
  states[3].classId = 1;
  {
    auto& orig = states[3].properties["m_vecOrigin"];
    orig.type = tf2::native::SendPropType::Vector;
    orig.x = 10.0f; orig.y = 0.0f; orig.z = 20.0f;
    auto& parent = states[3].properties["m_hMoveParent"];
    parent.type = tf2::native::SendPropType::Int;
    parent.intValue = 2;
  }

  tf2::native::ModelRenderRequest reqAmmo{};
  reqAmmo.entityIndex = 1u;
  reqAmmo.classId = 0;
  reqAmmo.className = "CTFAmmoPack";
  reqAmmo.modelPath = "models/items/ammopack_medium.mdl";
  reqAmmo.renderable = true;

  tf2::native::ModelRenderRequest reqProp{};
  reqProp.entityIndex = 3u;
  reqProp.classId = 1;
  reqProp.className = "CDynamicProp";
  reqProp.modelPath = "models/props_forest/sawblade_large.mdl";
  reqProp.renderable = true;

  const auto instances = tf2::native::EntityModelResolver::buildInstances(
    {reqAmmo, reqProp}, states, schemas);
  check(instances.size() == 2u, "T6.7: buildInstances returns entries for requests");
  check(!instances[0].renderable && !instances[0].transform.hasOrigin,
        "T6.7: EF_NODRAW CTFAmmoPack is culled in buildInstances");
  check(instances[1].renderable && instances[1].transform.hasOrigin
            && std::fabs(instances[1].transform.origin[0] - 500.0f) < 0.05f
            && std::fabs(instances[1].transform.origin[1] - (-290.0f)) < 0.05f
            && std::fabs(instances[1].transform.origin[2] - 120.0f) < 0.05f,
        "T6.7: buildInstances resolves parented CDynamicProp world position");

  // Uninitialized parent -> child fails closed
  states[2].properties.clear();
  const auto blocked = tf2::native::EntityModelResolver::buildInstances(
    {reqProp}, states, schemas);
  check(blocked.size() == 1u && !blocked[0].renderable && !blocked[0].transform.hasOrigin,
        "T6.7: buildInstances fails closed when parent has no live transform");
}

int runInteractivePropsTest() {
  using namespace tf2::native;
  DemoNetworkSummary summary;
  summary.entityTransformLimits.enabled = true;
  summary.entityTransformLimits.interactiveClasses = true;
  summary.serverClassSchemas = {{0, "CTFPlayer", {}}, {1, "CObjectSentrygun", {}},
    {2, "CFuncTrackTrain", {}}, {3, "CTFDroppedWeapon", {}}, {4, "CTFProjectile_Rocket", {}}};
  summary.entityStates.resize(5);
  std::vector<EntityHistoryEvent> events(5);
  for (std::uint16_t slot = 0; slot < events.size(); ++slot) {
    summary.entityClassByIndex.push_back(slot);
    summary.entityStates[slot].classId = slot;
    auto& origin = summary.entityStates[slot].properties["m_vecOrigin"];
    origin.type = SendPropType::Vector;
    events[slot].entityIndex = slot;
    events[slot].fullState = true;
  }
  appendEntityTransformSamples(summary, 10, &events);
  for (auto& state : summary.entityStates) state.properties["m_vecOrigin"].x = 3.0f;
  appendEntityTransformSamples(summary, 12, &events);
  const auto& rows = summary.entityTransformSamples;
  if (rows.size() != 8 || rows[1].entityIndex != 1 || rows[2].entityIndex != 2
      || rows[3].entityIndex != 3 || rows[7].origin[0] != 3.0f) {
    std::fprintf(stderr, "INTERACTIVE-PROPS=FAIL rows=%zu expected=8\n", rows.size());
    return 1;
  }
  summary.entityTransformLimits.maxSamples = 16;
  summary.entityTransformLimits.minTickStride = 4;
  for (int tick = 13; tick <= 23; ++tick) {
    auto& origin = summary.entityStates[2].properties["m_vecOrigin"];
    origin.x = static_cast<float>(tick);
    std::vector<EntityHistoryEvent> one{events[2]};
    appendEntityTransformSamples(summary, tick, &one);
  }
  if (summary.entityTransformCaptureStopped || rows.size() != 10
      || summary.entityTransformSlotsWalked != 19 || rows.back().tick != 20) {
    std::fprintf(stderr, "INTERACTIVE-PROPS=FAIL sparse rows=%zu walked=%zu last=%d\n",
        rows.size(), summary.entityTransformSlotsWalked, rows.back().tick);
    return 1;
  }
  std::printf("INTERACTIVE-PROPS=PASS rows=%zu\n", rows.size());
  return 0;
}

int runSelfTest() {
  testExactTickIsByteIdentical();
  testMidpoint();
  testAngleBlend();
  testAngleShortestPath();
  testSpeedHold();
  testPlayerSpeedLimitIsTighter();
  testGapHold();
  testDormantHold();
  testParentHold();
  testLifetimeIsolation();
  testUnknownEntityAndEdges();
  testMiddleRowExact();
  testChannels();
  testDeathHook();
  testDefaultIsOff();
  testDisabled();
  testIndexShape();
  testOutOfOrderIsFlagged();
  testTraceShape();
  testBracketEquivalence();
  testBracketTraceShape();
  testMoveParentWorldMatrix();
  testT67BuildInstancesGuards();
  if (g_failures != 0) {
    std::printf("SELF-TEST FAILED: %d of %d assertions\n", g_failures, g_checks);
    return 1;
  }
  std::printf("SELF-TEST OK: %d assertions\n", g_checks);
  return 0;
}

}  // namespace

int runRedInvalidParentControl() {
  constexpr std::uint16_t kHasMoveParent =
      static_cast<std::uint16_t>(tf2::native::kEntityTransformHasMoveParent);
  // CA-02b PREP red control 1: treat 0xffffffff invalid handle as a valid parent.
  std::vector<tf2::native::EntityTransformSample> rows;
  tf2::native::EntityTransformSample a = makeRow(100, 91u, 1u,
      static_cast<std::uint16_t>(kOrigin | kHasMoveParent), 0.0f, 0.0f, 0.0f);
  tf2::native::EntityTransformSample b = makeRow(110, 91u, 1u,
      static_cast<std::uint16_t>(kOrigin | kHasMoveParent), 10.0f, 0.0f, 0.0f);
  setParent(a, -1, 0);
  setParent(b, -1, 0);
  rows.push_back(a);
  rows.push_back(b);
  const tf2::native::EntityInterpIndex index = tf2::native::buildEntityInterpIndex(rows);
  const tf2::native::EntityInterpolatedTransform out = query(rows, index, 91u, 1u, 105.0);
  if (std::strcmp(out.source, "lerp") == 0 && std::strcmp(out.reason, "ok") == 0) {
    std::printf("RED-CONTROL-INVALID-PARENT UNEXPECTED PASS\n");
    return 0;
  }
  std::printf("RED-CONTROL-INVALID-PARENT CAUGHT: source=%s reason=%s\n", out.source, out.reason);
  return 1;
}

int main(int argc, char** argv) {
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--self-test") == 0) return runSelfTest();
    if (std::strcmp(argv[i], "--interactive-props-test") == 0) return runInteractivePropsTest();
    if (std::strcmp(argv[i], "--self-test-verbose") == 0) {
      g_verboseChecks = true;
      return runSelfTest();
    }
    if (std::strcmp(argv[i], "--red-invalid-parent") == 0) return runRedInvalidParentControl();
  }
  std::printf(
      "usage: entity_interp_view_probe [--self-test | --self-test-verbose | "
      "--red-invalid-parent]\n");
  return 2;
}
