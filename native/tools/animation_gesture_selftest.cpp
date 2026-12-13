// A12 self-test: the TE-event driven gesture layer, exercised without a
// device, a demo or a model.
//
// The expectations are derived from [S] multiplayer_animstate.cpp and
// tf_playeranimstate.cpp (cited in animation_gesture.h), not from this
// implementation's constants:
//   * the event -> route/slot/activity table, including the six FLINCH_*
//     region values;
//   * a gesture with no clip (SelectWeightedSequence <= 0) is DROPPED;
//   * a same-activity event restarts the cycle, a different activity replaces;
//   * an autokill one-shot finishes after its duration, a non-autokill one
//     (STUN_BEGIN) does not;
//   * a flinch is dropped while the flinch slot is active, and a missing
//     region clip falls back to chest;
//   * SPAWN clears every slot;
//   * the highest-order active slot is the one exposed as `top`;
//   * a crouched body picks the crouch attack/reload clip and never a swim one,
//     while the six-argument call still picks exactly what it picked before;
//   * the windup needle is the model's "spoolup" token and not a spooldown one.
// Any mutation of those rules must make at least one of these lines FAIL.

#include "animation_gesture.h"
// T119: the action-clip picker and the windup needle table live here; the
// gesture layer is what calls them in the product.
#include "animation_sequence_match.h"

#include <cstdio>
#include <string>
#include <vector>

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

using namespace tf2::native;

GestureClipInfo clip(std::int32_t sequence, std::int32_t duration) {
  GestureClipInfo info;
  info.sequence = sequence;
  info.durationTicks = duration;
  return info;
}

void eventTable() {
  GestureContext ctx;
  check(gestureIntentForEvent(kAnimEventAttackPrimary, ctx).slot
      == GestureSlot::AttackAndReload, "event 0 attack -> attack-reload slot");
  check(gestureIntentForEvent(kAnimEventAttackPrimary, ctx).activity
      == GestureActivity::AttackPrimary, "event 0 activity attack-primary");
  check(gestureIntentForEvent(kAnimEventAttackSecondary, ctx).activity
      == GestureActivity::AttackSecondary, "event 1 activity attack-secondary");
  check(gestureIntentForEvent(kAnimEventAttackGrenade, ctx).slot
      == GestureSlot::Grenade, "event 2 grenade slot");
  check(gestureIntentForEvent(kAnimEventReload, ctx).activity
      == GestureActivity::Reload, "event 3 activity reload");
  check(gestureIntentForEvent(kAnimEventReloadLoop, ctx).activity
      == GestureActivity::ReloadLoop, "event 4 activity reload-loop");
  check(gestureIntentForEvent(kAnimEventReloadEnd, ctx).activity
      == GestureActivity::ReloadEnd, "event 5 activity reload-end");
  check(gestureIntentForEvent(kAnimEventJump, ctx).route
      == GestureRoute::MainSequence, "event 6 jump is main-sequence");
  check(gestureIntentForEvent(kAnimEventSwim, ctx).route
      == GestureRoute::NoOp, "event 7 swim is a no-op");
  check(gestureIntentForEvent(kAnimEventDie, ctx).route
      == GestureRoute::MainSequence, "event 8 die is main-sequence");
  check(gestureIntentForEvent(kAnimEventSpawn, ctx).route
      == GestureRoute::ClearAll, "event 17 spawn clears slots");
  check(gestureIntentForEvent(kAnimEventCustomGesture, ctx).slot
      == GestureSlot::Custom, "event 20 custom-gesture -> custom slot");
  check(gestureIntentForEvent(kAnimEventCustom, ctx).route
      == GestureRoute::MainSequence, "event 19 custom is main-sequence");
  check(gestureIntentForEvent(kAnimEventAttackPre, ctx).activity
      == GestureActivity::AttackPre, "event 23 attack-pre");
  check(gestureIntentForEvent(kAnimEventAttackPost, ctx).activity
      == GestureActivity::AttackPost, "event 24 attack-post");
  check(gestureIntentForEvent(kAnimEventDoubleJump, ctx).slot
      == GestureSlot::Jump, "event 15 doublejump -> jump slot");
  check(gestureIntentForEvent(kAnimEventDoubleJumpCrouch, ctx).route
      == GestureRoute::NoOp, "event 30 doublejump-crouch is a no-op");
  check(gestureIntentForEvent(kAnimEventCustomGestureSequence, ctx).route
      == GestureRoute::NoOp, "event 22 custom-gesture-sequence is a no-op");
  check(gestureIntentForEvent(kAnimEventStunBegin, ctx).slot
      == GestureSlot::Custom, "event 31 stun-begin -> custom slot");
  check(!gestureIntentForEvent(kAnimEventStunBegin, ctx).autoKill,
      "event 31 stun-begin is not autokill");
  check(gestureIntentForEvent(kAnimEventStunEnd, ctx).autoKill,
      "event 33 stun-end is autokill");
  check(gestureIntentForEvent(kAnimEventPasstimeThrowBegin, ctx).slot
      == GestureSlot::Custom, "event 34 passtime-begin -> custom slot");
  check(gestureIntentForEvent(kAnimEventAttackPrimarySuper, ctx).slot
      == GestureSlot::AttackAndReload, "event 38 attack-super -> attack slot");
  check(gestureIntentForEvent(kAnimEventCount, ctx).route
      == GestureRoute::Unknown, "event 39 count is unknown");
  check(gestureIntentForEvent(9999, ctx).route == GestureRoute::Unknown,
      "event out-of-range is unknown");
}

void flinchMapping() {
  struct Row {
    std::int32_t event;
    GestureActivity activity;
    const char* name;
  };
  const Row rows[] = {
    {kAnimEventFlinchChest, GestureActivity::FlinchChest, "FLINCH_CHEST"},
    {kAnimEventFlinchHead, GestureActivity::FlinchHead, "FLINCH_HEAD"},
    {kAnimEventFlinchLeftArm, GestureActivity::FlinchLeftArm, "FLINCH_LEFTARM"},
    {kAnimEventFlinchRightArm, GestureActivity::FlinchRightArm, "FLINCH_RIGHTARM"},
    {kAnimEventFlinchLeftLeg, GestureActivity::FlinchLeftLeg, "FLINCH_LEFTLEG"},
    {kAnimEventFlinchRightLeg, GestureActivity::FlinchRightLeg, "FLINCH_RIGHTLEG"},
  };
  GestureContext ctx;
  for (const Row& row : rows) {
    const GestureIntent intent = gestureIntentForEvent(row.event, ctx);
    const bool ok = intent.slot == GestureSlot::Flinch
      && intent.activity == row.activity
      && gestureEventIsFlinch(row.event)
      && std::string(gestureEventName(row.event)) == row.name;
    check(ok, "flinch mapping", std::string(row.name) + "->"
      + gestureActivityName(intent.activity));
  }
}

void stanceSelection() {
  GestureContext stand;
  GestureContext crouch;
  crouch.ducked = true;
  GestureContext swim;
  swim.swimming = true;

  check(gestureIntentForEvent(kAnimEventReload, stand).stance == GestureStance::Stand,
    "reload stance stand");
  check(gestureIntentForEvent(kAnimEventReload, crouch).stance == GestureStance::Crouch,
    "reload stance crouch");
  check(gestureIntentForEvent(kAnimEventReload, swim).stance == GestureStance::Swim,
    "reload stance swim");
  check(gestureIntentForEvent(kAnimEventAttackPrimary, crouch).stance
      == GestureStance::Crouch, "attack stance crouch");
  GestureContext sniper = stand;
  sniper.sniperRifle = true;
  sniper.zoomed = true;
  check(std::string(gestureIntentForEvent(kAnimEventAttackPrimary, sniper).rule)
      == "tf-primary-sniper-deployed", "zoomed sniper primary is the deployed rule");
}

// T119 (A): the stance term on the action pick. Every label below is spelled the
// way the class tables spell it (citations in animation_sequence_match.h); the
// fake part is the pool, because a self-test has no model to build one from.
struct FakeActionClip {
  std::string label;
  std::int32_t frames;
  bool usable;
};

std::int32_t pickActionClip(const std::vector<FakeActionClip>& table, PlayerActionKind kind,
    bool crouched, std::string* selectedLabel) {
  const auto labelAt = [&table](std::size_t index) -> const std::string& {
    return table[index].label;
  };
  const auto frameCountAt = [&table](std::size_t index) { return table[index].frames; };
  const auto usableAt = [&table](std::size_t index) { return table[index].usable; };
  return choosePlayerActionSequence(table.size(), labelAt, frameCountAt, kind, usableAt,
    selectedLabel, crouched);
}

// §19.2: the aimed ("deployed") call -- crouched false, deployed true, exactly
// the argument pair the product's own pick passes
// (native/src/main.cpp, choice.attackPrimaryDeployed).
std::int32_t pickActionClipDeployed(const std::vector<FakeActionClip>& table,
    PlayerActionKind kind, bool crouched, std::string* selectedLabel) {
  const auto labelAt = [&table](std::size_t index) -> const std::string& {
    return table[index].label;
  };
  const auto frameCountAt = [&table](std::size_t index) { return table[index].frames; };
  const auto usableAt = [&table](std::size_t index) { return table[index].usable; };
  return choosePlayerActionSequence(table.size(), labelAt, frameCountAt, kind, usableAt,
    selectedLabel, crouched, true);
}

// The pre-T119 call: six arguments, so the defaulted parameter is what runs.
std::int32_t pickActionClipLegacy(const std::vector<FakeActionClip>& table,
    PlayerActionKind kind, std::string* selectedLabel) {
  const auto labelAt = [&table](std::size_t index) -> const std::string& {
    return table[index].label;
  };
  const auto frameCountAt = [&table](std::size_t index) { return table[index].frames; };
  const auto usableAt = [&table](std::size_t index) { return table[index].usable; };
  return choosePlayerActionSequence(table.size(), labelAt, frameCountAt, kind, usableAt,
    selectedLabel);
}

void actionStanceSelection() {
  // Standing first, so an equal score keeps the standing clip: only the stance
  // term can move the pick.
  const std::vector<FakeActionClip> attack = {
    {"AttackStand_PRIMARY", 21, true},            // scout seq 9
    {"AttackCrouch_PRIMARY", 21, true},           // scout seq 10
    {"AttackSwim_PRIMARY", 21, true},             // scout seq 11
    {"run_PRIMARY", 21, true},                    // no attack token: filtered
    {"AttackStand_PRIMARY_aimmatrix", 21, true},  // pre-filtered, as before
    {"AttackCrouch_PRIMARY_posed", 0, true},      // no descriptor: skipped
    {"AttackCrouch_PRIMARY_dead", 21, false},     // unusable: skipped
  };
  std::string label;
  check(pickActionClip(attack, PlayerActionKind::AttackPrimary, false, &label) == 0,
    "attack pick without a stance is the standing clip", label);
  check(pickActionClip(attack, PlayerActionKind::AttackPrimary, true, &label) == 1,
    "crouched attack pick is the crouch clip", label);

  // A pool that only has the swim family must yield nothing when crouched: the
  // swim clip is the third stance, not a fallback.
  const std::vector<FakeActionClip> swimOnly = {{"AttackSwim_PRIMARY", 21, true}};
  check(pickActionClip(swimOnly, PlayerActionKind::AttackPrimary, false, &label) == 0,
    "attack pick without a stance may still be the swim clip", label);
  check(pickActionClip(swimOnly, PlayerActionKind::AttackPrimary, true, &label) == -1,
    "crouched attack rejects every swim candidate", label);

  // Reload family, body clips only. The arms layers are a separate finding (they
  // outrank both stances and are reported, not silently re-ranked here).
  const std::vector<FakeActionClip> reload = {
    {"PRIMARY_reload_start", 21, true},         // scout seq 15
    {"PRIMARY_reload_loop", 21, true},          // seq 16
    {"PRIMARY_reload_end", 21, true},           // seq 17
    {"PRIMARY_crouch_reload_start", 21, true},  // seq 18
    {"PRIMARY_crouch_reload_loop", 21, true},   // seq 19
    {"PRIMARY_crouch_reload_end", 21, true},    // seq 20
    {"PRIMARY_swim_reload_start", 21, true},    // seq 21
  };
  struct StageRow {
    PlayerActionKind kind;
    std::int32_t standIndex;
    std::int32_t crouchIndex;
    const char* name;
  };
  const StageRow stages[] = {
    {PlayerActionKind::ReloadStart, 0, 3, "reload start"},
    {PlayerActionKind::ReloadLoop, 1, 4, "reload loop"},
    {PlayerActionKind::ReloadEnd, 2, 5, "reload end"},
  };
  for (const StageRow& row : stages) {
    const std::string base(row.name);
    check(pickActionClip(reload, row.kind, false, &label) == row.standIndex,
      (base + " without a stance is the standing clip").c_str(), label);
    check(pickActionClip(reload, row.kind, true, &label) == row.crouchIndex,
      (base + " crouched is the crouch clip").c_str(), label);
  }

  // Regression: the defaulted parameter must reproduce the old call exactly. For
  // every kind above, the six-argument form picks and labels what crouched=false
  // picks.
  for (const PlayerActionKind kind : {PlayerActionKind::AttackPrimary,
      PlayerActionKind::ReloadStart, PlayerActionKind::ReloadLoop,
      PlayerActionKind::ReloadEnd}) {
    const std::vector<FakeActionClip>& table =
      kind == PlayerActionKind::AttackPrimary ? attack : reload;
    std::string legacyLabel;
    std::string explicitLabel;
    const std::int32_t legacy = pickActionClipLegacy(table, kind, &legacyLabel);
    const std::int32_t explicitFalse = pickActionClip(table, kind, false, &explicitLabel);
    check(legacy == explicitFalse && legacyLabel == explicitLabel,
      "old six-argument call is unchanged by the stance parameter",
      legacyLabel + "=" + std::to_string(legacy));
  }
}

// §19.2: the DEPLOYED family. The pool below is the sniper's own table, spelled
// the way the model spells it (evidence/t62-matrix/pose-families/
// sniper-sequences.txt:14, :22-23), so these ids are real rows: a zoomed sniper
// must be handed the standing deployed row and never the crouch or swim one.
//
// The stance half is the defect this pins. AttackCrouch_PRIMARY_DEPLOYED leads
// with "attack" and carries "primary", so a score-only deployed term would give
// it 40 + 20 + 80 = 140 and a STANDING zoomed body would play a crouch clip --
// the T119 shape with a new label on it. The family is filtered by stance before
// it is scored, which is why the standing assertion below does not just check
// "some deployed row" but this exact row's index.
void deployedFamilySelection() {
  const std::vector<FakeActionClip> sniper = {
    {"AttackStand_PRIMARY", 61, true},              // seq 11, the plain pick
    {"AttackCrouch_PRIMARY", 61, true},             // seq 12
    {"AttackCrouch_PRIMARY_DEPLOYED", 61, true},    // seq 14
    {"AttackSwim_PRIMARY_DEPLOYED", 61, true},      // seq 15
    {"attackstand_Primary_deployed_fire", 61, true},  // seq 22
  };
  std::string label;
  check(pickActionClipDeployed(sniper, PlayerActionKind::AttackPrimary, false, &label) == 4,
    "standing deployed pick is the standing deployed row", label);
  check(pickActionClipDeployed(sniper, PlayerActionKind::AttackPrimary, true, &label) == 2,
    "crouched deployed pick is the crouch deployed row", label);

  // deployed == false must see exactly what it saw before: the plain standing
  // clip, with the four deployed rows scoring nothing and admitting nothing new.
  check(pickActionClip(sniper, PlayerActionKind::AttackPrimary, false, &label) == 0,
    "without the deployed flag the plain standing clip is still the pick", label);
  check(pickActionClip(sniper, PlayerActionKind::AttackPrimary, true, &label) == 1,
    "without the deployed flag the plain crouch clip is still the pick", label);

  // A model with no deployed row keeps its plain pick instead of losing its
  // attack animation: the additive contract the product documents.
  const std::vector<FakeActionClip> scout = {
    {"AttackStand_PRIMARY", 21, true},
    {"AttackCrouch_PRIMARY", 21, true},
  };
  check(pickActionClipDeployed(scout, PlayerActionKind::AttackPrimary, false, &label) == 0,
    "a model with no deployed clip keeps its standing pick", label);
  check(pickActionClipDeployed(scout, PlayerActionKind::AttackPrimary, true, &label) == 1,
    "a model with no deployed clip keeps its crouch pick", label);
}

// T119 (A) follow-up: the stance family is a candidate filter when crouched, not
// just a -20 term. Real pool: scout seq 12 (layer_reload_standing_arms_primary_
// start) scores 40 layer + 20 arms + 10 standing + 20 primary + 80 start = 170 and
// the old -20 left it at 150, ahead of PRIMARY_crouch_reload_start at 120, so a
// ducked scout was handed standing arms. [S] multiplayer_animstate.cpp:179 commits
// ACT_MP_RELOAD_CROUCH on FL_DUCKING before it looks at any label.
void crouchStanceFilter() {
  const std::vector<FakeActionClip> mixed = {
    {"layer_reload_standing_arms_primary_start", 21, true},  // scout seq 12
    {"PRIMARY_crouch_reload_start", 21, true},               // scout seq 18
  };
  std::string label;
  check(pickActionClip(mixed, PlayerActionKind::ReloadStart, false, &label) == 0,
    "standing reload still prefers the arms layer without a stance", label);
  check(pickActionClip(mixed, PlayerActionKind::ReloadStart, true, &label) == 1,
    "crouched reload filters the standing arms layer and takes the crouch body", label);

  // Same two labels the other way round: table order must not decide the pick.
  const std::vector<FakeActionClip> reordered = {
    {"PRIMARY_crouch_reload_start", 21, true},
    {"layer_reload_standing_arms_primary_start", 21, true},
  };
  check(pickActionClip(reordered, PlayerActionKind::ReloadStart, true, &label) == 0,
    "crouched reload keeps the crouch body whatever the table order", label);
  check(pickActionClip(reordered, PlayerActionKind::ReloadStart, false, &label) == 1,
    "standing reload keeps the arms layer whatever the table order", label);

  // The filter is a family test, not a label whitelist: a standing-only attack
  // pool has no crouched candidate at all, so the caller falls back to its own
  // standing pick instead of being handed the wrong stance.
  const std::vector<FakeActionClip> standingOnly = {
    {"AttackStand_PRIMARY", 21, true},                // scout seq 9
    {"layer_attackStand_PRIMARY_spoolup", 16, true},  // heavy seq 144
  };
  check(pickActionClip(standingOnly, PlayerActionKind::AttackPrimary, false, &label) == 0,
    "standing-only attack pool is unchanged without a stance", label);
  check(pickActionClip(standingOnly, PlayerActionKind::AttackPrimary, true, &label) == -1,
    "crouched attack filters every standing-family candidate", label);

  // The attack arm with both families still ranks by stance exactly as before.
  const std::vector<FakeActionClip> attackBoth = {
    {"AttackStand_PRIMARY", 21, true},
    {"AttackCrouch_PRIMARY", 21, true},
  };
  check(pickActionClip(attackBoth, PlayerActionKind::AttackPrimary, false, &label) == 0,
    "attack without a stance still picks AttackStand_PRIMARY", label);
  check(pickActionClip(attackBoth, PlayerActionKind::AttackPrimary, true, &label) == 1,
    "crouched attack still picks AttackCrouch_PRIMARY", label);

  // crouched == false must score exactly as before the filter existed.
  const std::vector<FakeActionClip> armsOnly = {
    {"PRIMARY_reload_start", 21, true},
    {"layer_reload_standing_arms_primary_start", 21, true},
  };
  std::string legacyLabel;
  std::string explicitLabel;
  const std::int32_t legacy = pickActionClipLegacy(armsOnly, PlayerActionKind::ReloadStart, &legacyLabel);
  const std::int32_t explicitFalse =
    pickActionClip(armsOnly, PlayerActionKind::ReloadStart, false, &explicitLabel);
  check(legacy == explicitFalse && legacyLabel == explicitLabel,
    "crouch filter leaves the six-argument reload call byte-identical",
    legacyLabel + "=" + std::to_string(legacy));
}

// T119 (B): the windup needle is the model family's token, not Source's activity
// name, and it must not match the spool DOWN clip.
void prefireLabelTable() {
  const std::string needle = gesturePrefireLabelTokens();
  check(needle == "spoolup", "prefire needle is the model family's token", needle);
  check(kPrefireNeedleCount == 1 && std::string(kPrefireNeedles[0]) == needle,
    "prefire needle table and its accessor agree");
  check(sequenceLabelHasToken("attackStand_PRIMARY_spoolup", needle),
    "heavy windup clip carries the needle", "attackStand_PRIMARY_spoolup");
  check(sequenceLabelHasToken("attackCrouch_PRIMARY_spoolup", needle),
    "heavy crouch windup clip carries the needle", "attackCrouch_PRIMARY_spoolup");
  check(!sequenceLabelHasToken("attackStand_PRIMARY", needle),
    "the plain primary attack clip is not a windup");
  check(!sequenceLabelHasToken("attackStand_PRIMARY_spooldown", needle),
    "the spool-down clip is not a windup", "attackStand_PRIMARY_spooldown");
}

// T122 (B): the windup table is stance-blind, so the product's pre-fire arm has
// to refuse a clip from the other stance and fall back to the stance's own attack
// arm. These assertions pin both halves: the needle really does pick the crouch
// layer on the real heavy slice, and the predicate is what makes that pick legal
// for a ducked body only.
void attackPreStance() {
  const char* const crouchSpoolup = "layer_attackCrouch_PRIMARY_spoolup";  // heavy 139
  const char* const standSpoolup = "layer_attackStand_PRIMARY_spoolup";    // heavy 144
  check(!sequenceLabelStanceMatches(crouchSpoolup, false),
    "a standing body refuses a crouch spoolup clip", crouchSpoolup);
  check(sequenceLabelStanceMatches(crouchSpoolup, true),
    "a ducked body keeps a crouch spoolup clip", crouchSpoolup);
  check(!sequenceLabelStanceMatches(standSpoolup, true),
    "a ducked body refuses a standing spoolup clip", standSpoolup);
  check(sequenceLabelStanceMatches(standSpoolup, false),
    "a standing body keeps a standing spoolup clip", standSpoolup);
  const char* const swimSpoolup = "attackSwim_PRIMARY_spoolup";            // heavy 149
  check(!sequenceLabelStanceMatches(swimSpoolup, false)
      && !sequenceLabelStanceMatches(swimSpoolup, true),
    "a swim spoolup clip fits neither stance", swimSpoolup);
  check(sequenceLabelStanceMatches("PRIMARY_spoolup", false)
      && sequenceLabelStanceMatches("PRIMARY_spoolup", true),
    "a stance-neutral spoolup label fits both stances", "PRIMARY_spoolup");

  // heavy-sequences.txt:138-149, kept in table order after dropping the two
  // spooldown rows (the needle rejects them anyway).
  const std::vector<FakeActionClip> heavy = {
    {"attackCrouch_PRIMARY", 16},                // 138
    {"layer_attackCrouch_PRIMARY_spoolup", 16},  // 139
    {"attackCrouch_PRIMARY_spoolup", 16},        // 140
    {"attackStand_PRIMARY", 21},                 // 143
    {"layer_attackStand_PRIMARY_spoolup", 16},   // 144
    {"attackStand_PRIMARY_spoolup", 16},         // 145
  };
  const char* const needles[] = {gesturePrefireLabelTokens()};
  std::string pickedLabel;
  const std::int32_t picked = chooseSequenceByNeedles(heavy.size(),
    [&heavy](std::size_t index) -> const std::string& { return heavy[index].label; },
    [&heavy](std::size_t index) { return heavy[index].frames; },
    needles, 1, SequenceMatchMode::WholeToken, &pickedLabel);
  check(picked == 1 && pickedLabel == "layer_attackCrouch_PRIMARY_spoolup",
    "the spoolup needle alone picks the crouch layer", pickedLabel);
  check(!sequenceLabelStanceMatches(pickedLabel, false),
    "so the standing pre-fire arm falls back to its own attack clip", pickedLabel);
}

void lifecycle() {
  GestureLayerState state;
  GestureContext ctx;
  const GestureClipInfo info = clip(5, 10);

  GestureEventOutcome started = applyGestureEvent(state, 100, kAnimEventAttackPrimary, ctx, info);
  check(started.accepted && started.started, "lifecycle start accepted",
    std::string("reason=") + started.reason);
  check(gestureSlotActive(state, GestureSlot::AttackAndReload, 100),
    "lifecycle slot active after start");
  GestureFrame frame = advanceGestureLayer(state, 105);
  check(frame.slots[0].active && frame.slots[0].cycle > 0.49f && frame.slots[0].cycle < 0.51f,
    "lifecycle cycle half way", "cycle=" + std::to_string(frame.slots[0].cycle));
  check(frame.top == GestureSlot::AttackAndReload, "lifecycle top is attack slot");
  frame = advanceGestureLayer(state, 105, 0.5f);
  check(frame.slots[0].active && frame.slots[0].cycle > 0.549f && frame.slots[0].cycle < 0.551f,
    "lifecycle advances within the same demo tick");
  frame = advanceGestureLayer(state, 110);
  check(!frame.slots[0].active && !frame.slots[0].finished,
    "lifecycle autokill retires at duration");
  check(frame.top == GestureSlot::Count, "lifecycle no top after retire");

  // Same activity while active -> restart the cycle [S] :557-579.
  state = {};
  applyGestureEvent(state, 200, kAnimEventReload, ctx, info);
  const GestureEventOutcome restarted = applyGestureEvent(state, 203, kAnimEventReload, ctx, info);
  check(restarted.accepted && restarted.restarted && !restarted.replaced,
    "lifecycle same activity restarts", std::string("reason=") + restarted.reason);
  frame = advanceGestureLayer(state, 204);
  check(frame.slots[0].startTick == 203 && frame.slots[0].cycle > 0.09f
      && frame.slots[0].cycle < 0.11f, "lifecycle restart resets the cycle",
    "start=" + std::to_string(frame.slots[0].startTick));
  check(state.slots[0].starts == 2 && state.slots[0].restarts == 1,
    "lifecycle start counters");

  // A different activity replaces the slot.
  state = {};
  applyGestureEvent(state, 300, kAnimEventReload, ctx, info);
  const GestureEventOutcome replaced = applyGestureEvent(state, 302,
    kAnimEventAttackPrimary, ctx, info);
  check(replaced.accepted && replaced.replaced && !replaced.started,
    "lifecycle different activity replaces", std::string("reason=") + replaced.reason);
  frame = advanceGestureLayer(state, 302);
  check(frame.slots[0].activity == GestureActivity::AttackPrimary,
    "lifecycle replacement occupies the slot");
}

void noClipDrops() {
  GestureLayerState state;
  GestureContext ctx;
  GestureEventOutcome outcome = applyGestureEvent(state, 10, kAnimEventAttackPrimary,
    ctx, clip(-1, 10));
  check(!outcome.accepted && std::string(outcome.reason) == "no-clip",
    "no-clip drops gesture", std::string("reason=") + outcome.reason);
  outcome = applyGestureEvent(state, 11, kAnimEventReload, ctx, clip(4, 0));
  check(!outcome.accepted && std::string(outcome.reason) == "no-clip",
    "zero duration drops gesture");
  check(state.noClip == 2 && state.eventsIgnored == 2, "no-clip counters");
}

void flinchRules() {
  GestureLayerState state;
  GestureContext ctx;
  const GestureClipInfo info = clip(9, 12);

  const GestureEventOutcome head = applyGestureEvent(state, 50,
    kAnimEventFlinchHead, ctx, info);
  check(head.accepted && head.activity == GestureActivity::FlinchHead,
    "flinch head starts in the flinch slot");

  const GestureEventOutcome blocked = applyGestureEvent(state, 51,
    kAnimEventFlinchRightArm, ctx, info);
  check(!blocked.accepted && blocked.flinchBlocked
      && std::string(blocked.reason) == "flinch-slot-active",
    "flinch dropped while slot active", std::string("reason=") + blocked.reason);
  GestureFrame frame = advanceGestureLayer(state, 51);
  check(frame.slots[static_cast<std::size_t>(GestureSlot::Flinch)].activity
      == GestureActivity::FlinchHead, "blocked flinch did not change the slot");

  // The active one-shot finishes, then the next flinch is accepted.
  advanceGestureLayer(state, 62);
  const GestureEventOutcome after = applyGestureEvent(state, 63,
    kAnimEventFlinchLeftLeg, ctx, info);
  check(after.accepted && after.activity == GestureActivity::FlinchLeftLeg,
    "flinch accepted after the previous one finished");

  // Missing region clip falls back to chest [S] :344-347.
  GestureLayerState fallback;
  GestureClipInfo regionless = clip(9, 12);
  regionless.flinchRegionAvailable = false;
  regionless.flinchChestSequence = 7;
  regionless.flinchChestDurationTicks = 15;
  const GestureEventOutcome chest = applyGestureEvent(fallback, 70,
    kAnimEventFlinchLeftArm, ctx, regionless);
  check(chest.accepted && chest.activity == GestureActivity::FlinchChest
      && std::string(chest.reason) == "flinch-fallback-chest",
    "flinch missing region falls back to chest", std::string("reason=") + chest.reason);
  frame = advanceGestureLayer(fallback, 70);
  check(frame.slots[static_cast<std::size_t>(GestureSlot::Flinch)].sequence == 7,
    "flinch fallback plays the chest clip");

  // No chest clip either -> dropped.
  GestureLayerState chestless;
  GestureClipInfo none = regionless;
  none.flinchChestSequence = -1;
  const GestureEventOutcome dropped = applyGestureEvent(chestless, 80,
    kAnimEventFlinchLeftArm, ctx, none);
  check(!dropped.accepted && std::string(dropped.reason) == "no-clip",
    "flinch with no chest clip is dropped");
}

void autoKillFlags() {
  GestureLayerState state;
  GestureContext ctx;
  // STUN_BEGIN holds the custom slot; it must not expire on its own.
  const GestureEventOutcome stun = applyGestureEvent(state, 100,
    kAnimEventStunBegin, ctx, clip(20, 5));
  check(stun.accepted, "stun-begin accepted");
  GestureFrame frame = advanceGestureLayer(state, 200);
  check(frame.slots[static_cast<std::size_t>(GestureSlot::Custom)].active,
    "stun-begin does not autokill");
  // STUN_END autokills.
  applyGestureEvent(state, 200, kAnimEventStunEnd, ctx, clip(21, 5));
  frame = advanceGestureLayer(state, 206);
  check(!frame.slots[static_cast<std::size_t>(GestureSlot::Custom)].active,
    "stun-end autokills at duration");
}

void spawnClears() {
  GestureLayerState state;
  GestureContext ctx;
  applyGestureEvent(state, 10, kAnimEventAttackPrimary, ctx, clip(1, 20));
  applyGestureEvent(state, 10, kAnimEventFlinchChest, ctx, clip(2, 20));
  applyGestureEvent(state, 10, kAnimEventStunBegin, ctx, clip(3, 20));
  const GestureEventOutcome outcome = applyGestureEvent(state, 15,
    kAnimEventSpawn, ctx, clip(1, 20));
  check(outcome.accepted && outcome.route == GestureRoute::ClearAll,
    "spawn accepted as clear-all");
  const GestureFrame frame = advanceGestureLayer(state, 15);
  check(frame.activeSlots == 0 && frame.top == GestureSlot::Count,
    "spawn clears every slot");
}

void voiceCommandGuard() {
  GestureLayerState state;
  GestureContext ctx;
  applyGestureEvent(state, 10, kAnimEventAttackPrimary, ctx, clip(1, 20));
  const GestureEventOutcome blocked = applyGestureEvent(state, 11,
    kAnimEventVoiceCommandGesture, ctx, clip(2, 20));
  check(!blocked.accepted && std::string(blocked.reason) == "voice-command-slot-active",
    "voice command refused while attack slot active");
  state = {};
  const GestureEventOutcome accepted = applyGestureEvent(state, 12,
    kAnimEventVoiceCommandGesture, ctx, clip(2, 20));
  check(accepted.accepted, "voice command accepted while slot idle");
}

void windupFeed() {
  GestureContext idle;
  const GestureClipInfo spoolup = clip(7, 16);
  GestureLayerState state;
  const GestureWindupOutcome noWindup = applyGestureWindup(state, 100, idle, spoolup);
  check(!noWindup.applied && std::string(noWindup.reason) == "no-windup",
    "windup: a body that is not winding up is a no-op", noWindup.reason);
  check(state.eventsSeen == 0 && state.eventsAccepted == 0 && state.eventsIgnored == 0
      && state.flinchBlocked == 0 && state.noClip == 0,
    "windup: the no-windup path touches no event counter");
  check(!state.slots[static_cast<std::size_t>(GestureSlot::AttackAndReload)].active,
    "windup: the no-windup path starts no slot");

  GestureContext heavy;
  heavy.minigun = true;
  heavy.ducked = true;
  const GestureWindupOutcome start = applyGestureWindup(state, 100, heavy, spoolup);
  const GestureSlotState& slot = state.slots[static_cast<std::size_t>(GestureSlot::AttackAndReload)];
  check(start.applied && start.started, "windup: the minigun starts the attack-pre slot", start.reason);
  check(slot.active && slot.activity == GestureActivity::AttackPre && slot.sequence == 7
      && slot.durationTicks == 16, "windup: the slot holds the spoolup clip");
  check(slot.stance == GestureStance::Crouch && slot.autoKill,
    "windup: the slot takes the context stance and autokills");

  const GestureWindupOutcome hold = applyGestureWindup(state, 101, heavy, spoolup);
  check(!hold.started && hold.held && slot.starts == 1,
    "windup: a later tick inside the cycle only holds", hold.reason);

  const GestureWindupOutcome again = applyGestureWindup(state, 116, heavy, spoolup);
  check(again.restarted && slot.starts == 1 && slot.restarts == 1 && slot.startTick == 116,
    "windup: the clip restarts when its cycle ends", again.reason);
  check(advanceGestureLayer(state, 120).slots[static_cast<std::size_t>(GestureSlot::AttackAndReload)].active,
    "windup: the restarted clip is still on screen");

  GestureContext after;
  const GestureWindupOutcome stop = applyGestureWindup(state, 132, after, spoolup);
  check(!stop.applied && std::string(stop.reason) == "no-windup",
    "windup: the state going idle is again a no-op", stop.reason);
  check(!advanceGestureLayer(state, 133).slots[static_cast<std::size_t>(GestureSlot::AttackAndReload)].active,
    "windup: the held clip is retired by autokill after the windup ends");

  GestureContext swim;
  swim.minigun = true;
  swim.swimming = true;
  GestureLayerState swimState;
  applyGestureWindup(swimState, 10, swim, spoolup);
  check(swimState.slots[static_cast<std::size_t>(GestureSlot::AttackAndReload)].stance
      == GestureStance::Swim, "windup: the stance is the context's, swim over crouch");

  GestureContext minigunOnly;
  minigunOnly.minigun = true;
  GestureLayerState noClipState;
  const GestureWindupOutcome noClip = applyGestureWindup(noClipState, 10, minigunOnly, clip(-1, 16));
  check(!noClip.applied && std::string(noClip.reason) == "no-clip"
      && !noClipState.slots[static_cast<std::size_t>(GestureSlot::AttackAndReload)].active,
    "windup: a model without a spoolup clip starts nothing", noClip.reason);

  GestureLayerState swapState;
  applyGestureEvent(swapState, 10, kAnimEventAttackPrimary, minigunOnly, clip(3, 20));
  const GestureWindupOutcome swap = applyGestureWindup(swapState, 11, minigunOnly, spoolup);
  check(swap.replaced && swapState.slots[static_cast<std::size_t>(GestureSlot::AttackAndReload)].activity
      == GestureActivity::AttackPre, "windup: a live attack is replaced by the windup", swap.reason);
  check(swapState.eventsSeen == 1, "windup: the feed does not count as a TE event");
}

void topPriority() {
  GestureLayerState state;
  GestureContext ctx;
  applyGestureEvent(state, 10, kAnimEventAttackPrimary, ctx, clip(1, 100));
  applyGestureEvent(state, 10, kAnimEventFlinchChest, ctx, clip(2, 100));
  GestureFrame frame = advanceGestureLayer(state, 11);
  check(frame.top == GestureSlot::Flinch, "top: flinch over attack");
  applyGestureEvent(state, 11, kAnimEventStunBegin, ctx, clip(3, 100));
  frame = advanceGestureLayer(state, 12);
  check(frame.top == GestureSlot::Custom, "top: custom over flinch");
  check(frame.activeSlots == 3, "top: every active slot is reported");
}

void mainSequenceAndNoOp() {
  GestureLayerState state;
  GestureContext ctx;
  for (const std::int32_t event : {kAnimEventJump, kAnimEventDie,
      kAnimEventCustom, kAnimEventCustomSequence, kAnimEventSnapYaw}) {
    const GestureEventOutcome outcome = applyGestureEvent(state, 10, event, ctx, clip(1, 20));
    check(!outcome.accepted && outcome.route == GestureRoute::MainSequence,
      "main-sequence event does not fill a slot", gestureEventName(event));
  }
  for (const std::int32_t event : {kAnimEventCancel, kAnimEventGrenade1Draw,
      kAnimEventGrenade2Draw, kAnimEventGrenade1Throw, kAnimEventGrenade2Throw,
      kAnimEventDoubleJumpCrouch, kAnimEventCustomGestureSequence}) {
    const GestureEventOutcome outcome = applyGestureEvent(state, 10, event, ctx, clip(1, 20));
    check(!outcome.accepted && outcome.route == GestureRoute::NoOp,
      "no-op event does not fill a slot", gestureEventName(event));
  }
  check(advanceGestureLayer(state, 10).activeSlots == 0,
    "main-sequence and no-op events leave every slot empty");
}

}  // namespace

int main() {
  const std::vector<std::string> weaponPoseLabels{
    "stand_PRIMARY", "stand_MELEE_ALLCLASS", "stand_MELEE", "stand_SECONDARY",
    "PRIMARY_aimmatrix_crouch_idle", "crouch_MELEE", "crouch_SECONDARY",
    "run_PRIMARY", "run_SECONDARY"};
  const auto poseLabelAt = [&](std::size_t index) -> const std::string& {
    return weaponPoseLabels[index];
  };
  const auto poseFramesAt = [](std::size_t index) { return index == 8 ? 0 : 31; };
  const auto findPose = [&](const char* label) {
    return tf2::native::chooseExactPlayerSequence(
      weaponPoseLabels.size(), poseLabelAt, poseFramesAt, label, nullptr);
  };
  check(findPose("stand_secondary") == 3, "medigun-standing-pose");
  check(findPose("stand_melee") == 2, "scout-bat-standing-pose");
  check(findPose("crouch_melee") == 5, "scout-bat-crouch-body-pose");
  check(findPose("run_secondary") == -1, "weapon-pose-requires-usable-descriptor");
  eventTable();
  flinchMapping();
  stanceSelection();
  actionStanceSelection();
  deployedFamilySelection();
  crouchStanceFilter();
  prefireLabelTable();
  attackPreStance();
  lifecycle();
  noClipDrops();
  flinchRules();
  autoKillFlags();
  windupFeed();
  spawnClears();
  voiceCommandGuard();
  topPriority();
  mainSequenceAndNoOp();
  if (failures == 0) {
    std::printf("A12-GESTURE-SELFTEST=PASS\n");
    return 0;
  }
  std::printf("A12-GESTURE-SELFTEST=FAIL failures=%d\n", failures);
  return 1;
}
