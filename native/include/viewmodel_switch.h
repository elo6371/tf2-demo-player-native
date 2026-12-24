#pragma once

// ============================================================================
// A13: FIRST-PERSON VIEWMODEL WEAPON SWITCH (HOLSTER / DEPLOY) STATE MACHINE
//
// WHY THIS IS A SEPARATE PURE MODULE
//   Both the product (native/src/main.cpp) and the gate self-test must drive
//   the exact same sequence lookup, duration arithmetic, and phase progression.
//   Keeping the state machine pure over AnimationBinding::anims + demo ticks
//   allows deterministic unit and mutation testing without a window or D3D.
//
// [S] SOURCE SEMANTICS (D:/TF2_Native_Worktrees/_refs/TeamFortress2/tf2_src)
//   Holster:
//     game/shared/tf/tf_weaponbase.cpp:998-1021
//     game/shared/basecombatweapon_shared.cpp:1472-1508
//       SendWeaponAnim( ACT_VM_HOLSTER ) plays at default playbackRate = 1.0f;
//       weapons without a holster sequence skip directly to deploy.
//   Deploy:
//     game/shared/tf/tf_weaponbase.cpp:1026-1130
//     :1052  flWeaponSwitchTime = 0.5f
//     :1102  flPlaybackRate = Clamp( (1.f / flDeployTimeMultiplier)
//                              * (0.67f / flWeaponSwitchTime), -4.f, 12.f )
//            With default multiplier 1.0f: 0.67f / 0.5f = 1.34f.
//
// SEQUENCE METADATA SOURCE
//   ModelMetadata::sequences leaves frameCount unset (model_loader.cpp:668-693),
//   so sequence frame counts and fps are read from AnimationBinding::anims
//   (animation_decoder.h:33-42,115-143) via anims.sequences and
//   anims.animations[seq.animDesc]. Missing sequence or missing frameCount/fps
//   returns false rather than inventing a fallback duration.
// ============================================================================

#include <cstdint>
#include <string>

#include "animation_binding.h"

namespace tf2::native {

// [S] tf_weaponbase.cpp:1052,1102
inline constexpr float kDefaultDeploySwitchTimeSeconds = 0.5f;
inline constexpr float kDefaultDeployReferenceSeconds = 0.67f;
inline constexpr float kDefaultDeployPlaybackRate =
  kDefaultDeployReferenceSeconds / kDefaultDeploySwitchTimeSeconds; // 1.34f
// [S] tf_weaponbase.cpp:998-1021, basecombatweapon_shared.cpp:1484-1491
inline constexpr float kDefaultHolsterPlaybackRate = 1.0f;

enum class WeaponSwitchKind : std::uint8_t {
  Holster = 0,
  Deploy,
};

enum class WeaponSwitchPhase : std::uint8_t {
  None = 0,
  Holstering,
  Deploying,
};

const char* weaponSwitchPhaseName(WeaponSwitchPhase phase);

struct ViewModelSwitchSequenceInfo {
  std::int32_t sequence = -1;
  std::string label;
  std::int32_t frameCount = 0;
  float fps = 0.0f;
  float playbackRate = 1.0f;
  std::int32_t durationTicks = 0;
};

// Finds a holster or deploy sequence in binding->anims.sequences and computes
// durationTicks = (frameCount / fps) * tickRate / playbackRate.
// Pass playbackRate == 0.0f to use the Source default for `kind`
// (1.0f for Holster, 1.34f for Deploy). Returns false if no matching sequence
// exists or if animDesc / frameCount / fps / tickRate / playbackRate is invalid.
bool findViewModelSwitchSequence(
  const AnimationBinding* binding,
  WeaponSwitchKind kind,
  float tickRate,
  ViewModelSwitchSequenceInfo& out,
  float playbackRate = 0.0f,
  const std::string& weaponModelHint = std::string());

bool viewModelSequenceMatchesWeapon(
  const std::string& sequenceLabel,
  const std::string& weaponModelHint);

std::int32_t findViewModelIdleSequence(
  const AnimationBinding* binding,
  const std::string& weaponModelHint);

enum class ViewModelActionKind : std::uint8_t {
  AttackPrimary = 0,
  AttackSecondary,
  ReloadStart,
  ReloadLoop,
  ReloadEnd,
};

bool findViewModelActionSequence(
  const AnimationBinding* binding,
  const std::string& weaponModelHint,
  ViewModelActionKind kind,
  std::int32_t variantSeed,
  float tickRate,
  ViewModelSwitchSequenceInfo& out);

struct WeaponSwitchState {
  std::int32_t lastWeaponEntityIndex = -1;
  std::string lastArmsModelPath;
  std::int32_t lastTick = -1;

  std::int32_t switchStartTick = -1;
  WeaponSwitchPhase phase = WeaponSwitchPhase::None;

  std::int32_t prevWeaponEntityIndex = -1;
  std::string prevArmsModelPath;

  std::int32_t holsterSequence = -1;
  std::int32_t holsterDurationTicks = 0;
  std::int32_t deploySequence = -1;
  std::int32_t deployDurationTicks = 0;

  std::string activeModelPath;
  std::int32_t activeSequence = -1;
  float activeCycle = 0.0f;
};

struct WeaponSwitchOutcome {
  bool overrideActive = false;
  bool triggered = false;
  WeaponSwitchPhase phase = WeaponSwitchPhase::None;
  std::string activeModelPath;
  std::int32_t activeSequence = -1;
  float activeCycle = 0.0f;
};

void resetWeaponSwitchState(WeaponSwitchState& state);

// Advances the weapon-switch state machine for playback `tick`. A delayed
// entity snapshot can supply the tick when the new weapon was observed.
// When lastWeaponEntityIndex >= 0 && currentWeaponEntityIndex >= 0 &&
// currentWeaponEntityIndex != lastWeaponEntityIndex, triggers Holstering (if
// holsterDurationTicks > 0), else Deploying (if deployDurationTicks > 0), else
// None. During None, returns overrideActive = false so findViewModelAnimationInput
// owns the viewmodel.
WeaponSwitchOutcome advanceWeaponSwitch(
  WeaponSwitchState& state,
  std::int32_t tick,
  float tickRate,
  std::int32_t currentWeaponEntityIndex,
  const std::string& currentArmsModelPath,
  const AnimationBinding* prevBinding,
  const AnimationBinding* currentBinding,
  float holsterPlaybackRate = 0.0f,
  float deployPlaybackRate = 0.0f,
  std::int32_t switchObservedTick = -1,
  float subTickAlpha = 0.0f,
  const std::string& weaponModelHint = std::string());

// Pure self-test for sequence lookup, duration math, and state transitions.
bool runViewModelSwitchSelftest(std::string* report = nullptr);

} // namespace tf2::native
