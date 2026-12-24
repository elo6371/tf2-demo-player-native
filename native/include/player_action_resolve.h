#pragma once

// ============================================================================
// Pure 3P weapon pose-family & action/reload sequence resolver.
// Extracted from main.cpp (architecture modularization) so all 9 classes'
// weapon-to-pose-family mappings, melee predicates, and MDL action/reload
// sequence tables live in one self-contained, testable header.
// ============================================================================

#include "animation_sequence_match.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include "animation_binding.h"
#include "animation_gesture.h"
#include <string_view>

namespace tf2::native {

inline bool isMeleeWeaponClassName(std::string_view wc) {
  static constexpr std::string_view kMeleeClasses[] = {
    "CTFBat", "CTFBat_Fish", "CTFBat_Giftwrap", "CTFBat_Wood", "CTFBonesaw",
    "CTFBottle", "CTFBreakableMelee", "CTFBreakableSign", "CTFClub",
    "CTFFireAxe", "CTFFists", "CTFKatana", "CTFKnife",
    "CTFRobotArm", "CTFShovel", "CTFSlap", "CTFStickBomb", "CTFSword",
    "CTFWeaponBaseMelee", "CTFWrench"
  };
  return std::find(std::begin(kMeleeClasses), std::end(kMeleeClasses), wc)
      != std::end(kMeleeClasses);
}

inline std::string resolveWeaponPoseFamily(std::string_view modelPath,
                                           std::string_view weaponClassName,
                                           std::string_view schemaAnimationSlot) {
  std::string family(schemaAnimationSlot);
  if (weaponClassName == "CWeaponMedigun") return "secondary";
  if (weaponClassName == "CTFBat" || weaponClassName == "CTFBat_Giftwrap"
      || weaponClassName == "CTFBat_Wood" || weaponClassName == "CTFBat_Fish") {
    return "melee";
  }
  if (modelPath == "models/player/demo.mdl") {
    if (weaponClassName == "CTFGrenadeLauncher" || weaponClassName == "CTFCannon") {
      return "secondary";
    }
    if (weaponClassName == "CTFPipebombLauncher") {
      return "primary";
    }
  }
  if (modelPath == "models/player/sniper.mdl") {
    if (weaponClassName == "CTFCompoundBow") return "item2";
    if (weaponClassName == "CTFJar") return "item1";
  }
  if (modelPath == "models/player/spy.mdl" && weaponClassName == "CTFWeaponSapper") {
    return "sapper";
  }
  if (modelPath == "models/player/engineer.mdl") {
    // Override schema slots that route toolbox/Short Circuit/Gunslinger onto PDA or MELEE.
    if (weaponClassName == "CTFWeaponBuilder") return "building";
    if (weaponClassName == "CTFMechanicalArm") return "item1";
    if (weaponClassName == "CTFRobotArm") return "item2";
  }
  if (!family.empty() || weaponClassName.empty()) return family;

  const auto startsWith = [](std::string_view s, std::string_view prefix) {
    return s.size() >= prefix.size() && s.substr(0, prefix.size()) == prefix;
  };
  if (startsWith(weaponClassName, "CTFRocketLauncher") || weaponClassName == "CTFParticleCannon"
      || weaponClassName == "CTFScatterGun" || weaponClassName == "CTFSodaPopper"
      || weaponClassName == "CTFPEPBrawlerBlaster"
      || startsWith(weaponClassName, "CTFSniperRifle") || weaponClassName == "CTFMinigun"
      || weaponClassName == "CTFFlameThrower" || weaponClassName == "CTFSyringeGun"
      || weaponClassName == "CTFCrossbow" || weaponClassName == "CTFShotgun_Primary"
      || weaponClassName == "CTFShotgunBuildingRescue" || weaponClassName == "CTFDRGPomson"
      || weaponClassName == "CTFSentryRevenge") {
    return "primary";
  }
  if (startsWith(weaponClassName, "CTFShotgun") || startsWith(weaponClassName, "CTFPistol")
      || weaponClassName == "CTFSMG" || weaponClassName == "CTFChargedSMG"
      || weaponClassName == "CTFRevolver" || weaponClassName == "CTFRaygun"
      || weaponClassName == "CTFLaserPointer") {
    return (modelPath == "models/player/engineer.mdl"
        && startsWith(weaponClassName, "CTFShotgun")) ? "primary" : "secondary";
  }
  if (startsWith(weaponClassName, "CTFFlareGun") || weaponClassName == "CTFSword"
      || weaponClassName == "CTFKatana" || weaponClassName == "CTFJarMilk"
      || weaponClassName == "CTFLunchBox_Drink" || weaponClassName == "CTFBuffItem"
      || weaponClassName == "CTFJar" || weaponClassName == "CTFMechanicalArm") {
    return "item1";
  }
  if (weaponClassName == "CTFCompoundBow" || weaponClassName == "CTFCleaver"
      || weaponClassName == "CTFRobotArm") {
    return "item2";
  }
  if (weaponClassName == "CTFWeaponBuilder") {
    return modelPath == "models/player/engineer.mdl" ? "building" : "pda";
  }
  if (startsWith(weaponClassName, "CTFWeaponPDA") || weaponClassName == "CTFWeaponSapper") {
    return "pda";
  }
  if (isMeleeWeaponClassName(weaponClassName)) {
    return "melee";
  }
  return family;
}

template <typename LabelAt, typename FrameCountAt, typename UsableAt>
inline std::int32_t pickFamilyAttackSequence(std::size_t sequenceCount,
                                             const LabelAt& labelAt,
                                             const FrameCountAt& frameCountAt,
                                             const UsableAt& usableActionAt,
                                             std::string_view weaponPoseFamily,
                                             bool crouched,
                                             std::string& selectedLabel) {
  if (weaponPoseFamily.empty()) return -1;
  const auto tryName = [&](const std::string& wanted) -> std::int32_t {
    const auto seq = chooseExactPlayerSequence(sequenceCount, labelAt, frameCountAt, wanted, nullptr);
    if (seq >= 0 && usableActionAt(static_cast<std::size_t>(seq))) {
      selectedLabel = labelAt(static_cast<std::size_t>(seq));
      return seq;
    }
    return -1;
  };
  const std::string f(weaponPoseFamily);
  if (f == "sapper") {
    for (const std::string& n : {std::string("SAPPER_placeSapper"), std::string("SECONDARY_placeSapper"),
                                 std::string("PRIMARY_placeSapper")}) {
      const auto s = tryName(n);
      if (s >= 0) return s;
    }
  }
  const std::initializer_list<std::string> standCandidates = {
    "AttackStand_" + f, "Attack_Stand_" + f, f + "_fire", f + "_swing",
    "attackStand_" + f + "_L", "AttackStand_" + f + "_R",
    "armslayer_" + f + "_swing", "armslayer_" + f + "_fire",
    "layer_" + f + "_swing", "layer_AttackStand" + f + "_arms"
  };
  const std::initializer_list<std::string> crouchCandidates = {
    "AttackCrouch_" + f, "Attack_Crouch_" + f, f + "_crouch_fire", f + "_crouch_swing",
    "attackCrouch_" + f + "_L", "AttackCrouch_" + f + "_R",
    "armslayer_" + f + "_crouch_swing", "armslayer_" + f + "_crouch_fire",
    "layer_AttackCrouch" + f + "_arms"
  };
  if (crouched) {
    for (const auto& name : crouchCandidates) {
      const auto seq = tryName(name);
      if (seq >= 0) return seq;
    }
  }
  for (const auto& name : standCandidates) {
    const auto seq = tryName(name);
    if (seq >= 0) return seq;
  }
  return -1;
}

struct FamilyReloadPick {
  std::int32_t standStart = -1;
  std::int32_t standLoop = -1;
  std::int32_t standEnd = -1;
  std::string standStartLabel;
  std::string standLoopLabel;
  std::string standEndLabel;
  std::int32_t crouchStart = -1;
  std::int32_t crouchLoop = -1;
  std::int32_t crouchEnd = -1;
  std::string crouchStartLabel;
  std::string crouchLoopLabel;
  std::string crouchEndLabel;
  std::int32_t airStart = -1;
  std::int32_t airLoop = -1;
  std::int32_t airEnd = -1;
  std::string airStartLabel;
  std::string airLoopLabel;
  std::string airEndLabel;
  std::int32_t swimStart = -1;
  std::int32_t swimLoop = -1;
  std::int32_t swimEnd = -1;
};

template <typename LabelAt, typename FrameCountAt, typename UsableAt>
inline FamilyReloadPick pickFamilyReloadSequences(std::size_t sequenceCount,
                                                  const LabelAt& labelAt,
                                                  const FrameCountAt& frameCountAt,
                                                  const UsableAt& usableActionAt,
                                                  std::string_view weaponPoseFamily) {
  FamilyReloadPick out;
  if (weaponPoseFamily.empty()) return out;
  const auto pickOne = [&](const std::string& wanted, std::string* labelOut) -> std::int32_t {
    const auto seq = chooseExactPlayerSequence(sequenceCount, labelAt, frameCountAt, wanted, nullptr);
    if (seq >= 0 && usableActionAt(static_cast<std::size_t>(seq))) {
      if (labelOut) *labelOut = labelAt(static_cast<std::size_t>(seq));
      return seq;
    }
    return -1;
  };
  const auto firstOf = [&](std::initializer_list<std::string> names, std::string* labelOut) -> std::int32_t {
    for (const auto& name : names) {
      const auto seq = pickOne(name, labelOut);
      if (seq >= 0) return seq;
    }
    return -1;
  };
  const std::string f(weaponPoseFamily);
  out.standStart = firstOf({
    "ReloadStand_" + f,
    "layer_reload_standing_" + f + "_arms",
    "layer_reload_standing_arms_" + f,
    f + "_reload_start",
    f + "_reload",
    "a_" + f + "_reload",
    "layer_reload_flaregun_arms_" + f
  }, &out.standStartLabel);
  out.standLoop = firstOf({
    "ReloadStand_" + f + "_loop",
    "layer_reload_standing_" + f + "_arms_loop",
    "layer_reload_standing_arms_" + f + "_loop",
    "layer_reload_arms_" + f + "_loop",
    f + "_reload_loop",
    "a_" + f + "_reload_loop",
    "b_" + f + "_reload_loop"
  }, &out.standLoopLabel);
  out.standEnd = firstOf({
    "ReloadStand_" + f + "_end",
    "layer_reload_standing_" + f + "_arms_end",
    "layer_reload_standing_arms_" + f + "_end",
    "layer_reload_arms_" + f + "_end",
    f + "_reload_end",
    "a_" + f + "_reload_end"
  }, &out.standEndLabel);

  out.crouchStart = firstOf({
    "ReloadCrouch_" + f,
    "layer_reload_crouching_arms_" + f,
    "layer_reload_crouch_arms_" + f,
    f + "_crouch_reload_start",
    f + "_crouch_reload",
    "a_" + f + "crouch_reload",
    f + "_reloadcrouch",
    "layer_reload_crouching_" + f,
    f + "_reload"
  }, &out.crouchStartLabel);
  out.crouchLoop = firstOf({
    "ReloadCrouch_" + f + "_loop",
    f + "_crouch_reload_loop",
    "a_" + f + "_crouch_reload_loop",
    "a_" + f + "_reloadcrouch_loop",
    "b_" + f + "_reloadcrouch_loop"
  }, &out.crouchLoopLabel);
  out.crouchEnd = firstOf({
    "ReloadCrouch_" + f + "_end",
    f + "_crouch_reload_end",
    "a_" + f + "_crouch_reload_end",
    "reloadcrouch_" + f + "_end"
  }, &out.crouchEndLabel);

  out.airStart = firstOf({
    "ReloadAirwalk_" + f,
    "layer_reload_airwalk_arms_" + f,
    "layer_reload_flaregun_airwalk_" + f,
    f + "_airwalk_reload_start",
    f + "_reload_airwalk",
    "a_" + f + "_reload_airwalk"
  }, &out.airStartLabel);
  out.airLoop = firstOf({
    "ReloadAirwalk_" + f + "_loop",
    f + "_airwalk_reload_loop",
    "a_" + f + "_reload_airwalk_loop",
    f + "_reload_airwalk_loop"
  }, &out.airLoopLabel);
  out.airEnd = firstOf({
    "ReloadAirwalk_" + f + "_end",
    f + "_airwalk_reload_end",
    "a_" + f + "_reload_airwalk_end",
    f + "_reload_airwalk_end"
  }, &out.airEndLabel);

  out.swimStart = firstOf({
    "ReloadSwim_" + f,
    "layer_reload_swimming_arms_" + f,
    "layer_reload_arms_" + f + "_swim",
    f + "_reload_swim",
    "a_" + f + "_reload_swim"
  }, nullptr);
  out.swimLoop = firstOf({
    "ReloadSwim_" + f + "_loop",
    "layer_reload_arms_" + f + "_loop_swim",
    "a_" + f + "_swim_reload_loop"
  }, nullptr);
  out.swimEnd = firstOf({
    "ReloadSwim_" + f + "_end",
    "layer_reload_arms_" + f + "_end_swim",
    "a_" + f + "_swim_reload_end"
  }, nullptr);
  return out;
}


template <typename ChoiceT>
inline GestureClipInfo resolvePlayerGestureClip(
    const ChoiceT& choice,
    const AnimationBinding& binding,
    GestureActivity activity,
    GestureStance stance,
    std::int32_t eventData,
    bool gestureMeleeWeapon,
    bool gestureDeployed,
    const std::string& gestureWeaponClass,
    const std::string& poseWeaponClassName,
    const std::string& modelPath,
    const std::string& weaponPoseFamily,
    double tickRate,
    bool stanceAirborne = false) {
  GestureClipInfo info;
  const bool stanceCrouched = stance == GestureStance::Crouch;
  std::int32_t sequence = -1;
  if (activity == GestureActivity::AttackPrimary) {
    const bool specializedMeleeFamily = (weaponPoseFamily == "melee_allclass"
      || weaponPoseFamily == "item1" || weaponPoseFamily == "item2");
    if (gestureMeleeWeapon && !specializedMeleeFamily) {
      sequence = stanceCrouched && choice.attackMeleeCrouched >= 0
        ? choice.attackMeleeCrouched : choice.attackMelee;
    }
    if (sequence < 0) {
      sequence = gestureDeployed && choice.attackPrimaryDeployed >= 0
        ? choice.attackPrimaryDeployed
        : (stanceCrouched && choice.attackPrimaryCrouched >= 0
            ? choice.attackPrimaryCrouched : choice.attackPrimary);
    }
    if (sequence < 0 && gestureMeleeWeapon) {
      sequence = stanceCrouched && choice.attackMeleeCrouched >= 0
        ? choice.attackMeleeCrouched : choice.attackMelee;
    }
  } else if (activity == GestureActivity::AttackSecondary
      && (gestureWeaponClass == "CTFBat_Giftwrap" || gestureWeaponClass == "CTFBat_Wood")) {
    sequence = stanceCrouched && choice.scoutBallThrowCrouched >= 0
      ? choice.scoutBallThrowCrouched : choice.scoutBallThrow;
  } else if (activity == GestureActivity::AttackSecondary
      && gestureWeaponClass == "CTFFlameThrower"
      && modelPath == "models/player/pyro.mdl") {
    const char* abLabel = stance == GestureStance::Swim
      ? "SECONDARYAttackSwim_PRIMARY"
      : stanceCrouched ? "SECONDARYAttackCrouch_PRIMARY" : "SECONDARYAttackStand_PRIMARY";
    const auto& sequences = binding.anims.sequences;
    sequence = chooseExactPlayerSequence(sequences.size(),
      [&](std::size_t i) -> const std::string& { return sequences[i].label; },
      [&](std::size_t i) { return sequences[i].animDesc >= 0 ? 1 : 0; },
      abLabel, nullptr);
  } else if (activity == GestureActivity::Reload) {
    sequence = stanceAirborne && choice.reloadStartAirborne >= 0
      ? choice.reloadStartAirborne
      : (stanceCrouched && choice.reloadStartCrouched >= 0
          ? choice.reloadStartCrouched : choice.reloadStart);
  } else if (activity == GestureActivity::ReloadLoop) {
    sequence = stanceAirborne && choice.reloadLoopAirborne >= 0
      ? choice.reloadLoopAirborne
      : (stanceCrouched && choice.reloadLoopCrouched >= 0
          ? choice.reloadLoopCrouched : choice.reloadLoop);
  } else if (activity == GestureActivity::ReloadEnd) {
    sequence = stanceAirborne && choice.reloadEndAirborne >= 0
      ? choice.reloadEndAirborne
      : (stanceCrouched && choice.reloadEndCrouched >= 0
          ? choice.reloadEndCrouched : choice.reloadEnd);
  } else if (activity == GestureActivity::DoubleJump) {
    sequence = choice.doubleJump;
  } else if (activity == GestureActivity::AttackPost
      && gestureWeaponClass == "CTFCrossbow"
      && modelPath == "models/player/medic.mdl") {
    const char* label = stance == GestureStance::Swim ? "ReloadSwim_PRIMARY"
      : stanceCrouched ? "ReloadCrouch_PRIMARY" : "layer_reload_standing_arms_primary";
    const auto& sequences = binding.anims.sequences;
    sequence = chooseExactPlayerSequence(sequences.size(),
      [&](std::size_t i) -> const std::string& { return sequences[i].label; },
      [&](std::size_t i) { return sequences[i].animDesc >= 0 ? 1 : 0; },
      label, nullptr);
  } else if (activity == GestureActivity::VoiceCommand) {
    const char* gesture = nullptr;
    switch (eventData) {
      case 1502: gesture = "help"; break;
      case 1503: gesture = "go"; break;
      case 1504: gesture = "cheer"; break;
      case 1505: gesture = "positive"; break;
    }
    if (gesture) {
      const auto& sequences = binding.anims.sequences;
      const auto family = weaponPoseFamily.empty() ? "primary" : weaponPoseFamily;
      const auto tryVoice = [&](const std::string& fam) {
        return chooseExactPlayerSequence(sequences.size(),
          [&](std::size_t i) -> const std::string& { return sequences[i].label; },
          [&](std::size_t i) { return sequences[i].animDesc >= 0 ? 1 : 0; },
          "gesture_" + fam + "_" + gesture, nullptr);
      };
      sequence = tryVoice(family);
      if (sequence < 0 && (family == "building" || family == "building_deployed")) {
        sequence = tryVoice("pda");
      } else if (sequence < 0 && (family == "item1" || family == "item2" || family == "melee_allclass")) {
        sequence = tryVoice("melee");
      }
      if (sequence < 0 && family != "primary") {
        sequence = tryVoice("primary");
      }
    }
  } else if (poseWeaponClassName == "CWeaponMedigun"
      && (activity == GestureActivity::AttackPre
        || activity == GestureActivity::AttackPost)) {
    if (stance != GestureStance::Swim) {
      sequence = choice.medigunGestures[stanceCrouched ? 1 : 0]
        [activity == GestureActivity::AttackPost ? 1 : 0];
    }
  } else if (activity == GestureActivity::AttackPre) {
    if (gestureWeaponClass == "CTFMinigun"
        && modelPath == "models/player/heavy.mdl") {
      const char* label = stance == GestureStance::Swim
        ? "attackSwim_PRIMARY_spoolup"
        : stanceCrouched
          ? "layer_attackCrouch_PRIMARY_spoolup"
          : "layer_attackStand_PRIMARY_spoolup";
      const auto& sequences = binding.anims.sequences;
      sequence = chooseExactPlayerSequence(sequences.size(),
        [&](std::size_t i) -> const std::string& { return sequences[i].label; },
        [&](std::size_t i) { return sequences[i].animDesc >= 0 ? 1 : 0; },
        label, nullptr);
    } else {
      sequence = choice.attackPre;
      if (sequence >= 0
          && static_cast<std::size_t>(sequence) < binding.anims.sequences.size()
          && !sequenceLabelStanceMatches(
            binding.anims.sequences[static_cast<std::size_t>(sequence)].label,
            stanceCrouched)) {
        sequence = stanceCrouched && choice.attackPrimaryCrouched >= 0
          ? choice.attackPrimaryCrouched : choice.attackPrimary;
      }
    }
  } else if (activity == GestureActivity::AttackPost
      && gestureWeaponClass == "CTFMinigun"
      && modelPath == "models/player/heavy.mdl") {
    const char* label = stance == GestureStance::Swim
      ? "attackSwim_PRIMARY_spooldown"
      : stanceCrouched
        ? "layer_attackCrouch_PRIMARY_spooldown"
        : "layer_attackStand_PRIMARY_spooldown";
    const auto& sequences = binding.anims.sequences;
    sequence = chooseExactPlayerSequence(sequences.size(),
      [&](std::size_t i) -> const std::string& { return sequences[i].label; },
      [&](std::size_t i) { return sequences[i].animDesc >= 0 ? 1 : 0; },
      label, nullptr);
  } else if (activity >= GestureActivity::FlinchChest
      && activity <= GestureActivity::FlinchRightLeg) {
    sequence = choice.flinch;
  }
  if (stance == GestureStance::Swim) {
    if (activity == GestureActivity::AttackPrimary) {
      const auto swimAttack = gestureMeleeWeapon ? choice.swimMelee
        : gestureDeployed ? choice.swimAttackDeployed : choice.swimAttack;
      if (swimAttack >= 0) sequence = swimAttack;
    } else if (activity == GestureActivity::Reload && choice.swimReloadStart >= 0) {
      sequence = choice.swimReloadStart;
    } else if (activity == GestureActivity::ReloadLoop && choice.swimReloadLoop >= 0) {
      sequence = choice.swimReloadLoop;
    } else if (activity == GestureActivity::ReloadEnd && choice.swimReloadEnd >= 0) {
      sequence = choice.swimReloadEnd;
    }
  }
  if (sequence >= 0 && static_cast<std::size_t>(sequence) < binding.anims.sequences.size()) {
    const auto& gestureDesc = binding.anims.sequences[static_cast<std::size_t>(sequence)];
    if (gestureDesc.animDesc >= 0
        && static_cast<std::size_t>(gestureDesc.animDesc) < binding.anims.animations.size()) {
      const auto& gestureAnim = binding.anims.animations[static_cast<std::size_t>(gestureDesc.animDesc)];
      if (gestureAnim.fps > 0.0f && gestureAnim.frameCount > 0) {
        const double ticks = static_cast<double>(gestureAnim.frameCount) / gestureAnim.fps * tickRate;
        if (ticks > 0.0 && std::isfinite(ticks)) {
          info.sequence = sequence;
          info.durationTicks = static_cast<std::int32_t>(std::max(1.0, std::ceil(ticks)));
        }
      }
    }
  }
  info.flinchRegionAvailable = choice.flinch >= 0;
  info.flinchChestSequence = choice.flinch;
  if (choice.flinch >= 0 && static_cast<std::size_t>(choice.flinch) < binding.anims.sequences.size()) {
    const auto& chestDesc = binding.anims.sequences[static_cast<std::size_t>(choice.flinch)];
    if (chestDesc.animDesc >= 0
        && static_cast<std::size_t>(chestDesc.animDesc) < binding.anims.animations.size()) {
      const auto& chestAnim = binding.anims.animations[static_cast<std::size_t>(chestDesc.animDesc)];
      if (chestAnim.fps > 0.0f && chestAnim.frameCount > 0) {
        const double ticks = static_cast<double>(chestAnim.frameCount) / chestAnim.fps * tickRate;
        if (ticks > 0.0 && std::isfinite(ticks)) {
          info.flinchChestDurationTicks = static_cast<std::int32_t>(std::max(1.0, std::ceil(ticks)));
        }
      }
    }
  }
  return info;
}

}  // namespace tf2::native
