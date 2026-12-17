#pragma once

// ============================================================================
// A12: THE GESTURE LAYER -- TE-event driven gesture slots.
//
// WHY THIS IS A SEPARATE PURE HEADER
//   The product, the probe and the gate have to agree on exactly one state
//   machine. A gesture slot written inside the draw loop cannot be replayed
//   from a demo, so the arithmetic (which event starts which slot, when a
//   one-shot dies, what a second flinch does) lives here as functions over
//   numbers. The product then only supplies the two things that are data:
//   the event value off the wire and the clip duration from the model.
//
// [S] SOURCE SEMANTICS (D:/TF2_Native_Worktrees/_refs/TeamFortress2/tf2_src)
//   The event enum and the gesture slots
//     game/shared/Multiplayer/multiplayer_animstate.h:23-74
//       PLAYERANIMEVENT_* values 0..38, PLAYERANIMEVENT_COUNT = 39.
//     :76-90  GESTURE_SLOT_ATTACK_AND_RELOAD(0), GRENADE(1), JUMP(2),
//             SWIM(3), FLINCH(4), VCD(5), CUSTOM(6), GESTURE_SLOT_COUNT.
//   The event -> slot/activity switch
//     game/shared/Multiplayer/multiplayer_animstate.cpp:152-334
//       DoAnimationEvent: attack/secondary/grenade/reload/loop/end route to
//       their slots; JUMP/SWIM/DIE/CUSTOM/CUSTOM_SEQUENCE are MAIN-sequence
//       events and are NOT gestures; CUSTOM_GESTURE routes to the CUSTOM
//       slot; FLINCH_CHEST..RIGHTLEG call PlayFlinchGesture.
//     game/shared/tf/tf_playeranimstate.cpp:876-1147
//       TF overrides: attack picks a stance (swim > crouch > stand, :939-941,
//       :970-976, :1000-1011), reload stance selection is in the base switch
//       (:177-188), DOUBLEJUMP starts the JUMP slot (:1084-1111), VOICE
//       command is refused while the attack/reload slot is active
//       (:960-967), STUN/PASSTIME route to CUSTOM with bAutoKill false for
//       begin/middle and true for end (:1121-1141), ATTACK_PRIMARY_SUPER is
//       the attack slot (:948-955), DOUBLEJUMP_CROUCH is a no-op (:1113-1120).
//   The slot lifecycle
//     multiplayer_animstate.cpp:549-579  RestartGesture: same activity in the
//       slot resets the cycle to 0; a different activity replaces the slot
//       (the client first runs the old layer to the end, :559-568).
//     :584-655  AddToGestureSlot: a clip whose SelectWeightedSequence is <= 0
//       is DROPPED (:601-603); a started gesture is weight 1, cycle 0, order
//       = slot index, and the ANIM_LAYER_AUTOKILL flag is set from bAutoKill
//       (:607-653). That flag is what makes a one-shot stop playing when its
//       cycle finishes; here it is expressed as a duration in demo ticks.
//     :339-353  PlayFlinchGesture: if the FLINCH slot is already active the
//       new flinch is DROPPED (:341); a region clip the body does not have
//       falls back to FLINCH_CHEST (:344-347).
//   The wire path (why "TE driven")
//     game/server/tf/tf_player.cpp:385-401  TE_PlayerAnimEvent fills
//       m_iPlayerIndex/m_iEvent/m_nData and sends the temp entity.
//     :5696-5702  CTFPlayer::DoAnimationEvent runs the server anim state AND
//       sends the TE; game/client/tf/c_tf_player.cpp:562-594 receives it and
//       calls C_TFPlayer::DoAnimationEvent, which runs the client anim state
//       (:7134-7144).
//
// WHAT THIS FILE DOES NOT DECIDE
//   Clip selection (SelectWeightedSequence) is data. The caller resolves the
//   clip for the activity and passes its duration in ticks; <= 0 means the
//   body has no such clip and the gesture is dropped, exactly as :601-603.
//   FLINCH region fallback needs the same data, so the caller says whether
//   the region clip exists and supplies the chest clip.
//
// PRIORITY
//   Source keeps every slot as its own overlay layer. The product's action
//   layer can hold one, so the frame exposes `top`: the active slot with the
//   highest slot index (CUSTOM > VCD > FLINCH > SWIM > JUMP > GRENADE >
//   ATTACK_AND_RELOAD), which is also the m_nOrder Source assigns. Every
//   other active slot is still reported, not hidden.
// ============================================================================

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace tf2::native {

// [S] multiplayer_animstate.h:23-74. The values are the wire values.
enum PlayerAnimEventId : std::int32_t {
  kAnimEventAttackPrimary = 0,
  kAnimEventAttackSecondary = 1,
  kAnimEventAttackGrenade = 2,
  kAnimEventReload = 3,
  kAnimEventReloadLoop = 4,
  kAnimEventReloadEnd = 5,
  kAnimEventJump = 6,
  kAnimEventSwim = 7,
  kAnimEventDie = 8,
  kAnimEventFlinchChest = 9,
  kAnimEventFlinchHead = 10,
  kAnimEventFlinchLeftArm = 11,
  kAnimEventFlinchRightArm = 12,
  kAnimEventFlinchLeftLeg = 13,
  kAnimEventFlinchRightLeg = 14,
  kAnimEventDoubleJump = 15,
  kAnimEventCancel = 16,
  kAnimEventSpawn = 17,
  kAnimEventSnapYaw = 18,
  kAnimEventCustom = 19,
  kAnimEventCustomGesture = 20,
  kAnimEventCustomSequence = 21,
  kAnimEventCustomGestureSequence = 22,
  kAnimEventAttackPre = 23,
  kAnimEventAttackPost = 24,
  kAnimEventGrenade1Draw = 25,
  kAnimEventGrenade2Draw = 26,
  kAnimEventGrenade1Throw = 27,
  kAnimEventGrenade2Throw = 28,
  kAnimEventVoiceCommandGesture = 29,
  kAnimEventDoubleJumpCrouch = 30,
  kAnimEventStunBegin = 31,
  kAnimEventStunMiddle = 32,
  kAnimEventStunEnd = 33,
  kAnimEventPasstimeThrowBegin = 34,
  kAnimEventPasstimeThrowMiddle = 35,
  kAnimEventPasstimeThrowEnd = 36,
  kAnimEventPasstimeThrowCancel = 37,
  kAnimEventAttackPrimarySuper = 38,
  kAnimEventCount = 39,
};

// [S] multiplayer_animstate.h:76-88.
enum class GestureSlot : int {
  AttackAndReload = 0,
  Grenade = 1,
  Jump = 2,
  Swim = 3,
  Flinch = 4,
  Vcd = 5,
  Custom = 6,
  Count = 7,
};

inline constexpr std::size_t kGestureSlotCount = 7;

inline const char* gestureSlotName(GestureSlot slot) {
  switch (slot) {
  case GestureSlot::AttackAndReload: return "attack-reload";
  case GestureSlot::Grenade: return "grenade";
  case GestureSlot::Jump: return "jump";
  case GestureSlot::Swim: return "swim";
  case GestureSlot::Flinch: return "flinch";
  case GestureSlot::Vcd: return "vcd";
  case GestureSlot::Custom: return "custom";
  case GestureSlot::Count: return "none";
  }
  return "none";
}

// The activity the event asks for. This is the semantic half of
// SelectWeightedSequence; the caller maps it to a clip.
enum class GestureActivity : int {
  None = 0,
  AttackPrimary,
  AttackSecondary,
  AttackGrenade,
  Reload,
  ReloadLoop,
  ReloadEnd,
  AttackPre,
  AttackPost,
  Jump,
  Swim,
  Die,
  DoubleJump,
  FlinchChest,
  FlinchHead,
  FlinchLeftArm,
  FlinchRightArm,
  FlinchLeftLeg,
  FlinchRightLeg,
  VoiceCommand,
  Custom,
  StunBegin,
  StunMiddle,
  StunEnd,
  PasstimeThrowBegin,
  PasstimeThrowMiddle,
  PasstimeThrowEnd,
  PasstimeThrowCancel,
};

inline const char* gestureActivityName(GestureActivity activity) {
  switch (activity) {
  case GestureActivity::None: return "none";
  case GestureActivity::AttackPrimary: return "attack-primary";
  case GestureActivity::AttackSecondary: return "attack-secondary";
  case GestureActivity::AttackGrenade: return "attack-grenade";
  case GestureActivity::Reload: return "reload";
  case GestureActivity::ReloadLoop: return "reload-loop";
  case GestureActivity::ReloadEnd: return "reload-end";
  case GestureActivity::AttackPre: return "attack-pre";
  case GestureActivity::AttackPost: return "attack-post";
  case GestureActivity::Jump: return "jump";
  case GestureActivity::Swim: return "swim";
  case GestureActivity::Die: return "die";
  case GestureActivity::DoubleJump: return "doublejump";
  case GestureActivity::FlinchChest: return "flinch-chest";
  case GestureActivity::FlinchHead: return "flinch-head";
  case GestureActivity::FlinchLeftArm: return "flinch-leftarm";
  case GestureActivity::FlinchRightArm: return "flinch-rightarm";
  case GestureActivity::FlinchLeftLeg: return "flinch-leftleg";
  case GestureActivity::FlinchRightLeg: return "flinch-rightleg";
  case GestureActivity::VoiceCommand: return "voice-command";
  case GestureActivity::Custom: return "custom";
  case GestureActivity::StunBegin: return "stun-begin";
  case GestureActivity::StunMiddle: return "stun-middle";
  case GestureActivity::StunEnd: return "stun-end";
  case GestureActivity::PasstimeThrowBegin: return "passtime-begin";
  case GestureActivity::PasstimeThrowMiddle: return "passtime-middle";
  case GestureActivity::PasstimeThrowEnd: return "passtime-end";
  case GestureActivity::PasstimeThrowCancel: return "passtime-cancel";
  }
  return "none";
}

enum class GestureStance : int { Stand = 0, Crouch = 1, Swim = 2 };

inline const char* gestureStanceName(GestureStance stance) {
  switch (stance) {
  case GestureStance::Stand: return "stand";
  case GestureStance::Crouch: return "crouch";
  case GestureStance::Swim: return "swim";
  }
  return "stand";
}

// The player state the event switch reads. These are server flags/props, not
// pose parameters: FL_DUCKING, water level and weapon identity.
struct GestureContext {
  bool ducked = false;
  bool swimming = false;
  bool zoomed = false;
  bool minigun = false;
  bool sniperRifle = false;

  // [S] tf_playeranimstate.cpp:878-882 and :939-941 / :970-976: the stance the
  // attack and reload activities are chosen in. Swim wins over crouch.
  GestureStance stance() const {
    if (swimming) return GestureStance::Swim;
    if (ducked) return GestureStance::Crouch;
    return GestureStance::Stand;
  }

  // §19.2 (2026-12-08): the aimed ("deployed") clip family, and the ONLY
  // reason it exists. [S] tf_playeranimstate.cpp:920-935 -- while
  // TF_COND_ZOOMED is set a sniper rifle restarts the attack gesture with
  // ACT_MP_ATTACK_STAND_PRIMARYFIRE_DEPLOYED (or ..._CROUCH_... when ducked) and
  // holds the deployed pose for two seconds; the ideal-activity side
  // (:1213-1227) reads the same pair of states. Source spells the family as the
  // conjunction of two independent readings -- a sniper rifle AND the zoom bit
  // -- and so does this. Source's Idle-side reader is m_Shared.IsAiming() rather
  // than the condition bit (tf_player_shared.cpp:7705); this tree has no aiming
  // flag on the wire and the demos put the zoom state on TF_COND_ZOOMED instead
  // (native/src/demo_header_entity.cpp:739), so the condition bit is the
  // reading used here -- documented, not assumed identical to Source's flag.
  bool deployed() const { return (sniperRifle && zoomed) || minigun; }
};

enum class GestureRoute : int {
  Slot,          // starts/replaces a gesture slot
  MainSequence,  // a main-sequence event (jump/swim/die/custom/...); not a slot
  ClearAll,      // PLAYERANIMEVENT_SPAWN: ResetGestureSlots
  NoOp,          // accepted by the switch but deliberately does nothing
  Unknown,       // not a PlayerAnimEvent_t value
};

inline const char* gestureRouteName(GestureRoute route) {
  switch (route) {
  case GestureRoute::Slot: return "slot";
  case GestureRoute::MainSequence: return "main-sequence";
  case GestureRoute::ClearAll: return "clear-all";
  case GestureRoute::NoOp: return "no-op";
  case GestureRoute::Unknown: return "unknown";
  }
  return "unknown";
}

struct GestureIntent {
  GestureRoute route = GestureRoute::Unknown;
  GestureSlot slot = GestureSlot::Count;
  GestureActivity activity = GestureActivity::None;
  GestureStance stance = GestureStance::Stand;
  bool autoKill = true;
  // The rule that produced the route, so a trace can say WHY without the
  // reader having to re-derive the switch from the event number.
  const char* rule = "unknown-event";
};

inline const char* gestureEventName(std::int32_t event) {
  switch (event) {
  case kAnimEventAttackPrimary: return "ATTACK_PRIMARY";
  case kAnimEventAttackSecondary: return "ATTACK_SECONDARY";
  case kAnimEventAttackGrenade: return "ATTACK_GRENADE";
  case kAnimEventReload: return "RELOAD";
  case kAnimEventReloadLoop: return "RELOAD_LOOP";
  case kAnimEventReloadEnd: return "RELOAD_END";
  case kAnimEventJump: return "JUMP";
  case kAnimEventSwim: return "SWIM";
  case kAnimEventDie: return "DIE";
  case kAnimEventFlinchChest: return "FLINCH_CHEST";
  case kAnimEventFlinchHead: return "FLINCH_HEAD";
  case kAnimEventFlinchLeftArm: return "FLINCH_LEFTARM";
  case kAnimEventFlinchRightArm: return "FLINCH_RIGHTARM";
  case kAnimEventFlinchLeftLeg: return "FLINCH_LEFTLEG";
  case kAnimEventFlinchRightLeg: return "FLINCH_RIGHTLEG";
  case kAnimEventDoubleJump: return "DOUBLEJUMP";
  case kAnimEventCancel: return "CANCEL";
  case kAnimEventSpawn: return "SPAWN";
  case kAnimEventSnapYaw: return "SNAP_YAW";
  case kAnimEventCustom: return "CUSTOM";
  case kAnimEventCustomGesture: return "CUSTOM_GESTURE";
  case kAnimEventCustomSequence: return "CUSTOM_SEQUENCE";
  case kAnimEventCustomGestureSequence: return "CUSTOM_GESTURE_SEQUENCE";
  case kAnimEventAttackPre: return "ATTACK_PRE";
  case kAnimEventAttackPost: return "ATTACK_POST";
  case kAnimEventGrenade1Draw: return "GRENADE1_DRAW";
  case kAnimEventGrenade2Draw: return "GRENADE2_DRAW";
  case kAnimEventGrenade1Throw: return "GRENADE1_THROW";
  case kAnimEventGrenade2Throw: return "GRENADE2_THROW";
  case kAnimEventVoiceCommandGesture: return "VOICE_COMMAND_GESTURE";
  case kAnimEventDoubleJumpCrouch: return "DOUBLEJUMP_CROUCH";
  case kAnimEventStunBegin: return "STUN_BEGIN";
  case kAnimEventStunMiddle: return "STUN_MIDDLE";
  case kAnimEventStunEnd: return "STUN_END";
  case kAnimEventPasstimeThrowBegin: return "PASSTIME_THROW_BEGIN";
  case kAnimEventPasstimeThrowMiddle: return "PASSTIME_THROW_MIDDLE";
  case kAnimEventPasstimeThrowEnd: return "PASSTIME_THROW_END";
  case kAnimEventPasstimeThrowCancel: return "PASSTIME_THROW_CANCEL";
  case kAnimEventAttackPrimarySuper: return "ATTACK_PRIMARY_SUPER";
  case kAnimEventCount: return "COUNT";
  }
  return "UNKNOWN_EVENT";
}

// True for the six FLINCH_* values [S] :312-329.
inline bool gestureEventIsFlinch(std::int32_t event) {
  return event >= kAnimEventFlinchChest && event <= kAnimEventFlinchRightLeg;
}

// [S] :312-329: the exact region mapping.
inline GestureActivity flinchActivityForEvent(std::int32_t event) {
  switch (event) {
  case kAnimEventFlinchChest: return GestureActivity::FlinchChest;
  case kAnimEventFlinchHead: return GestureActivity::FlinchHead;
  case kAnimEventFlinchLeftArm: return GestureActivity::FlinchLeftArm;
  case kAnimEventFlinchRightArm: return GestureActivity::FlinchRightArm;
  case kAnimEventFlinchLeftLeg: return GestureActivity::FlinchLeftLeg;
  case kAnimEventFlinchRightLeg: return GestureActivity::FlinchRightLeg;
  default: return GestureActivity::None;
  }
}

// The event switch, [S] multiplayer_animstate.cpp:152-334 and
// tf_playeranimstate.cpp:876-1147. Pure: the same (event, context) always
// produces the same intent.
inline GestureIntent gestureIntentForEvent(std::int32_t event,
    const GestureContext& context) {
  GestureIntent intent;
  const GestureStance stance = context.stance();
  switch (event) {
  case kAnimEventAttackPrimary:
    // [S] tf_playeranimstate.cpp:888-946: the slot is always
    // ATTACK_AND_RELOAD; swim/crouch only change the activity's stance, and a
    // zoomed sniper picks the deployed variant. None of that changes the slot.
    intent.route = GestureRoute::Slot;
    intent.slot = GestureSlot::AttackAndReload;
    intent.activity = GestureActivity::AttackPrimary;
    intent.stance = stance;
    intent.rule = context.sniperRifle && context.zoomed
      ? "tf-primary-sniper-deployed"
      : (context.minigun ? "tf-primary-minigun-deployed" : "attack-primary");
    return intent;
  case kAnimEventAttackSecondary:
    intent.route = GestureRoute::Slot;
    intent.slot = GestureSlot::AttackAndReload;
    intent.activity = GestureActivity::AttackSecondary;
    intent.stance = stance;
    intent.rule = "attack-secondary";
    return intent;
  case kAnimEventAttackGrenade:
    intent.route = GestureRoute::Slot;
    intent.slot = GestureSlot::Grenade;
    intent.activity = GestureActivity::AttackGrenade;
    intent.rule = "attack-grenade";
    return intent;
  case kAnimEventReload:
  case kAnimEventReloadLoop:
  case kAnimEventReloadEnd:
    // [S] multiplayer_animstate.cpp:174-255: the stance selects the clip, the
    // slot and stage are the event's.
    intent.route = GestureRoute::Slot;
    intent.slot = GestureSlot::AttackAndReload;
    intent.activity = event == kAnimEventReload
      ? GestureActivity::Reload
      : (event == kAnimEventReloadLoop ? GestureActivity::ReloadLoop
                                       : GestureActivity::ReloadEnd);
    intent.stance = stance;
    intent.rule = stance == GestureStance::Crouch ? "reload-crouch"
      : (stance == GestureStance::Swim ? "reload-swim" : "reload-stand");
    return intent;
  case kAnimEventJump:
  case kAnimEventDie:
  case kAnimEventSnapYaw:
  case kAnimEventCustom:
  case kAnimEventCustomSequence:
    // [S] :256-310: these restart the MAIN sequence, they do not fill a slot.
    intent.route = GestureRoute::MainSequence;
    intent.activity = event == kAnimEventJump ? GestureActivity::Jump
      : event == kAnimEventDie ? GestureActivity::Die
      : GestureActivity::None;
    intent.rule = "main-sequence";
    return intent;
  case kAnimEventSwim:
    // No case in either switch: PLAYERANIMEVENT_SWIM reaches the default and
    // does nothing. Recorded as a no-op rather than a main-sequence restart.
    intent.route = GestureRoute::NoOp;
    intent.activity = GestureActivity::Swim;
    intent.rule = "swim-unhandled";
    return intent;
  case kAnimEventFlinchChest:
  case kAnimEventFlinchHead:
  case kAnimEventFlinchLeftArm:
  case kAnimEventFlinchRightArm:
  case kAnimEventFlinchLeftLeg:
  case kAnimEventFlinchRightLeg:
    // [S] :312-329 / :339-353.
    intent.route = GestureRoute::Slot;
    intent.slot = GestureSlot::Flinch;
    intent.activity = flinchActivityForEvent(event);
    intent.autoKill = true;
    intent.rule = "flinch-region";
    return intent;
  case kAnimEventDoubleJump:
    // [S] tf_playeranimstate.cpp:1084-1111.
    intent.route = GestureRoute::Slot;
    intent.slot = GestureSlot::Jump;
    intent.activity = GestureActivity::DoubleJump;
    intent.rule = "tf-doublejump";
    return intent;
  case kAnimEventCancel:
    intent.route = GestureRoute::NoOp;
    intent.rule = "cancel-no-op";
    return intent;
  case kAnimEventSpawn:
    // [S] :278-283: ClearAnimationState -> ResetGestureSlots.
    intent.route = GestureRoute::ClearAll;
    intent.rule = "spawn-clear";
    return intent;
  case kAnimEventCustomGesture:
    // [S] :297-300: RestartGesture(GESTURE_SLOT_CUSTOM, nData).
    intent.route = GestureRoute::Slot;
    intent.slot = GestureSlot::Custom;
    intent.activity = GestureActivity::Custom;
    intent.rule = "tf-custom-gesture";
    return intent;
  case kAnimEventCustomGestureSequence:
    // [S] :307-310: the body is commented out in Source -- a real no-op.
    intent.route = GestureRoute::NoOp;
    intent.rule = "custom-gesture-sequence-commented";
    return intent;
  case kAnimEventAttackPre:
  case kAnimEventAttackPost:
  case kAnimEventAttackPrimarySuper:
    // [S] tf_playeranimstate.cpp:980-1043, :948-955.
    intent.route = GestureRoute::Slot;
    intent.slot = GestureSlot::AttackAndReload;
    intent.activity = event == kAnimEventAttackPre ? GestureActivity::AttackPre
      : event == kAnimEventAttackPost ? GestureActivity::AttackPost
      : GestureActivity::AttackPrimary;
    intent.stance = stance;
    intent.rule = event == kAnimEventAttackPrimarySuper
      ? "tf-primary-super" : "tf-attack-prepost";
    return intent;
  case kAnimEventGrenade1Draw:
  case kAnimEventGrenade2Draw:
  case kAnimEventGrenade1Throw:
  case kAnimEventGrenade2Throw:
    // No case in either switch; the base default does nothing. A12 records
    // that rather than inventing a gesture.
    intent.route = GestureRoute::NoOp;
    intent.rule = "grenade-draw-throw-unhandled";
    return intent;
  case kAnimEventVoiceCommandGesture:
    // [S] tf_playeranimstate.cpp:960-967: only if the slot is not active.
    intent.route = GestureRoute::Slot;
    intent.slot = GestureSlot::AttackAndReload;
    intent.activity = GestureActivity::VoiceCommand;
    intent.rule = "tf-voice-command-if-idle";
    return intent;
  case kAnimEventDoubleJumpCrouch:
    // [S] tf_playeranimstate.cpp:1113-1120: commented out -> no-op.
    intent.route = GestureRoute::NoOp;
    intent.rule = "tf-doublejump-crouch-no-op";
    return intent;
  case kAnimEventStunBegin:
  case kAnimEventStunMiddle:
  case kAnimEventStunEnd:
    // [S] tf_playeranimstate.cpp:1121-1129: CUSTOM slot, autokill only on END.
    intent.route = GestureRoute::Slot;
    intent.slot = GestureSlot::Custom;
    intent.activity = event == kAnimEventStunBegin ? GestureActivity::StunBegin
      : event == kAnimEventStunMiddle ? GestureActivity::StunMiddle
      : GestureActivity::StunEnd;
    intent.autoKill = event == kAnimEventStunEnd;
    intent.rule = "tf-stun";
    return intent;
  case kAnimEventPasstimeThrowBegin:
  case kAnimEventPasstimeThrowMiddle:
  case kAnimEventPasstimeThrowEnd:
  case kAnimEventPasstimeThrowCancel:
    // [S] tf_playeranimstate.cpp:1130-1141.
    intent.route = GestureRoute::Slot;
    intent.slot = GestureSlot::Custom;
    intent.activity = event == kAnimEventPasstimeThrowBegin
      ? GestureActivity::PasstimeThrowBegin
      : event == kAnimEventPasstimeThrowMiddle
        ? GestureActivity::PasstimeThrowMiddle
        : event == kAnimEventPasstimeThrowEnd
          ? GestureActivity::PasstimeThrowEnd
          : GestureActivity::PasstimeThrowCancel;
    intent.autoKill = event == kAnimEventPasstimeThrowEnd
      || event == kAnimEventPasstimeThrowCancel;
    intent.rule = "tf-passtime";
    return intent;
  default:
    intent.route = GestureRoute::Unknown;
    intent.rule = "unknown-event";
    return intent;
  }
}

// What the caller resolved from the model for the intent's activity. A clip
// with sequence <= 0 is "this body has no such clip" and drops the gesture
// ([S] :601-603). durationTicks <= 0 is treated the same way: without a
// duration a one-shot cannot be retired and would never finish.
struct GestureClipInfo {
  std::int32_t sequence = -1;
  std::int32_t durationTicks = 0;
  // FLINCH region fallback ([S] :344-347): when the body has no clip for the
  // requested region, the chest clip is used; when that is missing too the
  // flinch is dropped.
  bool flinchRegionAvailable = true;
  std::int32_t flinchChestSequence = -1;
  std::int32_t flinchChestDurationTicks = 0;
};

struct GestureSlotState {
  bool active = false;
  GestureActivity activity = GestureActivity::None;
  GestureStance stance = GestureStance::Stand;
  std::int32_t sequence = -1;
  std::int32_t startTick = 0;
  std::int32_t durationTicks = 0;
  bool autoKill = true;
  std::uint64_t starts = 0;
  std::uint64_t restarts = 0;
};

struct GestureLayerState {
  std::array<GestureSlotState, kGestureSlotCount> slots{};
  std::uint64_t eventsSeen = 0;
  std::uint64_t eventsAccepted = 0;
  std::uint64_t eventsIgnored = 0;
  std::uint64_t flinchBlocked = 0;
  std::uint64_t noClip = 0;
};

struct GestureEventOutcome {
  bool accepted = false;
  bool started = false;    // slot was inactive and is now playing
  bool restarted = false;  // same activity was already in the slot
  bool replaced = false;   // a different activity was playing in the slot
  bool flinchBlocked = false;
  GestureRoute route = GestureRoute::Unknown;
  GestureSlot slot = GestureSlot::Count;
  GestureActivity activity = GestureActivity::None;
  const char* reason = "unknown-event";
};

inline void resetGestureLayer(GestureLayerState& state) {
  state.slots = {};
}

// [S] multiplayer_animstate.cpp:416 ResetGestureSlot: clear one slot (e.g. AttackAndReload on weapon switch).
inline void resetGestureSlot(GestureLayerState& state, GestureSlot slot) {
  const auto index = static_cast<std::size_t>(slot);
  if (index >= state.slots.size()) return;
  state.slots[index].active = false;
  state.slots[index].activity = GestureActivity::None;
  state.slots[index].sequence = -1;
  state.slots[index].durationTicks = 0;
}

// Retires every autokill slot whose duration has elapsed. Non-autokill slots
// (STUN_BEGIN/MIDDLE, PASSTIME begin/middle) stay until replaced or cleared,
// which is what ANIM_LAYER_AUTOKILL absent means in Source.
inline void retireGestureSlots(GestureLayerState& state, std::int32_t tick) {
  for (auto& slot : state.slots) {
    if (!slot.active || !slot.autoKill || slot.durationTicks <= 0) continue;
    if (tick - slot.startTick >= slot.durationTicks) {
      slot.active = false;
    }
  }
}

// Source's IsGestureSlotActive. An expired autokill slot counts as inactive
// even before retireGestureSlots is called, so an event applied at the exact
// end tick can restart the slot (the layer would have finished).
inline bool gestureSlotActive(const GestureLayerState& state, GestureSlot slot,
    std::int32_t tick) {
  const auto& entry = state.slots[static_cast<std::size_t>(slot)];
  if (!entry.active) return false;
  if (entry.autoKill && entry.durationTicks > 0
      && tick - entry.startTick >= entry.durationTicks) return false;
  return true;
}

// [S] :584-655. Returns what happened so a trace can distinguish a start from
// a restart from a drop.
inline GestureEventOutcome applyGestureEvent(GestureLayerState& state,
    std::int32_t tick, std::int32_t event, const GestureContext& context,
    const GestureClipInfo& clips) {
  GestureEventOutcome outcome;
  const GestureIntent intent = gestureIntentForEvent(event, context);
  outcome.route = intent.route;
  outcome.slot = intent.slot;
  outcome.activity = intent.activity;
  outcome.reason = intent.rule;
  ++state.eventsSeen;

  if (intent.route == GestureRoute::ClearAll) {
    resetGestureLayer(state);
    outcome.accepted = true;
    ++state.eventsAccepted;
    return outcome;
  }
  if (intent.route != GestureRoute::Slot) {
    ++state.eventsIgnored;
    return outcome;
  }

  retireGestureSlots(state, tick);

  // [S] :341: a flinch only starts when the flinch slot is not active.
  if (intent.slot == GestureSlot::Flinch
      && gestureSlotActive(state, GestureSlot::Flinch, tick)) {
    outcome.flinchBlocked = true;
    outcome.reason = "flinch-slot-active";
    ++state.flinchBlocked;
    ++state.eventsIgnored;
    return outcome;
  }

  // [S] tf_playeranimstate.cpp:962: voice command is refused while the
  // attack/reload slot is active.
  if (intent.activity == GestureActivity::VoiceCommand
      && gestureSlotActive(state, GestureSlot::AttackAndReload, tick)) {
    outcome.reason = "voice-command-slot-active";
    ++state.eventsIgnored;
    return outcome;
  }

  GestureActivity activity = intent.activity;
  std::int32_t sequence = clips.sequence;
  std::int32_t duration = clips.durationTicks;
  bool fellBackToChest = false;
  if (intent.slot == GestureSlot::Flinch
      && !clips.flinchRegionAvailable
      && activity != GestureActivity::FlinchChest) {
    // [S] :344-347.
    activity = GestureActivity::FlinchChest;
    sequence = clips.flinchChestSequence;
    duration = clips.flinchChestDurationTicks;
    fellBackToChest = true;
    outcome.reason = "flinch-fallback-chest";
  }
  outcome.activity = activity;

  // [S] :601-603: SelectWeightedSequence <= 0 drops the gesture. A zero
  // duration is the same drop for a one-shot that could never finish.
  if (sequence <= 0 || duration <= 0) {
    outcome.reason = "no-clip";
    ++state.noClip;
    ++state.eventsIgnored;
    return outcome;
  }

  GestureSlotState& entry = state.slots[static_cast<std::size_t>(intent.slot)];
  const bool wasActive = gestureSlotActive(state, intent.slot, tick);
  if (wasActive && entry.activity == activity) {
    // [S] :557-579: same activity -> reset the cycle, do not replace.
    entry.startTick = tick;
    entry.sequence = sequence;
    entry.durationTicks = duration;
    entry.autoKill = intent.autoKill;
    entry.stance = intent.stance;
    ++entry.starts;
    ++entry.restarts;
    outcome.accepted = true;
    outcome.restarted = true;
    if (!fellBackToChest) outcome.reason = "restart-same-activity";
    ++state.eventsAccepted;
    return outcome;
  }

  const bool replaced = wasActive;
  entry.active = true;
  entry.activity = activity;
  entry.stance = intent.stance;
  entry.sequence = sequence;
  entry.startTick = tick;
  entry.durationTicks = duration;
  entry.autoKill = intent.autoKill;
  ++entry.starts;
  outcome.accepted = true;
  outcome.started = !replaced;
  outcome.replaced = replaced;
  if (!fellBackToChest) {
    outcome.reason = replaced ? "replace-other-activity" : "start";
  }
  ++state.eventsAccepted;
  return outcome;
}

// ---- the windup feed -------------------------------------------------------
//
// The event table cannot see a minigun spin-up: the server dispatches
// ATTACK_PRE once from WindUp() ([S] tf_weapon_minigun.cpp:276) and then the
// only signal that the body is still spinning up is the networked state
// property m_iWeaponState == AC_STATE_STARTFIRING. This feed takes that boolean
// from the caller's GestureContext and nothing else.
//
// It only ever touches the attack/reload slot, and when the context is not
// winding up it is a no-op WITH a reason and without touching a counter or a
// slot. That is the default-behaviour guarantee: a demo with no CTFMinigun
// rows, or a body whose minigun is idle, produces exactly the layer state this
// function's absence produced.
//
// While the windup is still reported the attack-pre clip is held: when its
// cycle ends it restarts from the current tick, because one spoolup clip is
// 16 frames (heavy-sequences.txt:140,145,149) and the windup outlasts it.
struct GestureWindupOutcome {
  bool applied = false;    // the slot was written
  bool started = false;    // a new slot started
  bool restarted = false;  // the same clip restarted after its cycle ended
  bool replaced = false;   // a different activity was replaced
  bool held = false;       // the clip is still in its first cycle
  const char* reason = "no-windup";
};

inline GestureWindupOutcome applyGestureWindup(GestureLayerState& state,
    std::int32_t tick, const GestureContext& context, const GestureClipInfo& clip) {
  GestureWindupOutcome outcome;
  if (!context.minigun) return outcome;
  if (clip.sequence < 0) {
    outcome.reason = "no-clip";
    return outcome;
  }
  const std::size_t index = static_cast<std::size_t>(GestureSlot::AttackAndReload);
  GestureSlotState& slot = state.slots[index];
  const bool sameClip = slot.active && slot.activity == GestureActivity::AttackPre
    && slot.sequence == clip.sequence;
  if (sameClip) {
    if (clip.durationTicks > 0 && tick - slot.startTick >= clip.durationTicks) {
      slot.startTick = tick;
      slot.durationTicks = clip.durationTicks;
      slot.stance = context.stance();
      slot.autoKill = true;
      ++slot.restarts;
      outcome.applied = true;
      outcome.restarted = true;
      outcome.reason = "windup-restart";
      return outcome;
    }
    outcome.held = true;
    outcome.reason = "windup-hold";
    return outcome;
  }
  const bool replacing = slot.active;
  slot.active = true;
  slot.activity = GestureActivity::AttackPre;
  slot.stance = context.stance();
  slot.sequence = clip.sequence;
  slot.startTick = tick;
  slot.durationTicks = clip.durationTicks;
  slot.autoKill = true;
  ++slot.starts;
  outcome.applied = true;
  outcome.started = !replacing;
  outcome.replaced = replacing;
  outcome.reason = replacing ? "windup-replace" : "windup-start";
  return outcome;
}

struct GestureSlotReading {
  bool active = false;
  GestureActivity activity = GestureActivity::None;
  GestureStance stance = GestureStance::Stand;
  std::int32_t sequence = -1;
  std::int32_t startTick = 0;
  std::int32_t durationTicks = 0;
  bool autoKill = true;
  bool finished = false;   // autokill slot whose duration has elapsed
  float cycle = 0.0f;      // 0..1, elapsed/duration
};

struct GestureFrame {
  std::array<GestureSlotReading, kGestureSlotCount> slots{};
  GestureSlot top = GestureSlot::Count;  // highest-order active slot
  std::size_t activeSlots = 0;
};

// Advances the layer to `tick`, retiring finished one-shots, and reports the
// slot contents. This is the call the product makes once per scene tick.
inline GestureFrame advanceGestureLayer(GestureLayerState& state,
    std::int32_t tick, float tickFraction = 0.0f) {
  GestureFrame frame;
  retireGestureSlots(state, tick);
  for (std::size_t index = 0; index < kGestureSlotCount; ++index) {
    const GestureSlotState& entry = state.slots[index];
    GestureSlotReading& reading = frame.slots[index];
    reading.active = entry.active;
    reading.activity = entry.activity;
    reading.stance = entry.stance;
    reading.sequence = entry.sequence;
    reading.startTick = entry.startTick;
    reading.durationTicks = entry.durationTicks;
    reading.autoKill = entry.autoKill;
    if (!entry.active) continue;
    ++frame.activeSlots;
    if (entry.durationTicks > 0) {
      const float elapsed = static_cast<float>(tick - entry.startTick) + tickFraction;
      reading.cycle = std::fmod(elapsed / static_cast<float>(entry.durationTicks),
        1.0f);
      if (reading.cycle < 0.0f) reading.cycle = 0.0f;
      if (entry.autoKill && elapsed >= static_cast<float>(entry.durationTicks)) {
        reading.finished = true;
        reading.active = false;
        --frame.activeSlots;
      }
    }
    // The highest-order slot still active wins the single action lane.
    if (reading.active) frame.top = static_cast<GestureSlot>(index);
  }
  return frame;
}

}  // namespace tf2::native
