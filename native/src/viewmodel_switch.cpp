#include "viewmodel_switch.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <limits>
#include <sstream>

namespace tf2::native {
namespace {

std::string toLowerAscii(const std::string& input) {
  std::string out;
  out.reserve(input.size());
  for (unsigned char ch : input) {
    out.push_back(static_cast<char>(std::tolower(ch)));
  }
  return out;
}

bool matchesExactKind(const std::string& lowerLabel, WeaponSwitchKind kind) {
  if (kind == WeaponSwitchKind::Holster) {
    return lowerLabel == "holster";
  }
  return lowerLabel == "draw" || lowerLabel == "deploy";
}

bool matchesSubstringKind(const std::string& lowerLabel, WeaponSwitchKind kind) {
  if (kind == WeaponSwitchKind::Holster) {
    return lowerLabel.find("holster") != std::string::npos;
  }
  return lowerLabel.find("draw") != std::string::npos
    || lowerLabel.find("deploy") != std::string::npos;
}

bool tryBuildSequenceInfo(
    const AnimationModel& anims,
    std::size_t index,
    float tickRate,
    float effectiveRate,
    ViewModelSwitchSequenceInfo& out) {
  const AnimationSequence& seq = anims.sequences[index];
  if (seq.animDesc < 0 || static_cast<std::size_t>(seq.animDesc) >= anims.animations.size()) {
    return false;
  }
  const AnimationDesc& anim = anims.animations[static_cast<std::size_t>(seq.animDesc)];
  if (anim.frameCount <= 0 || !(anim.fps > 0.0f) || !std::isfinite(anim.fps)) {
    return false;
  }
  const double durationSeconds = static_cast<double>(anim.frameCount) / static_cast<double>(anim.fps);
  const double rawTicks = durationSeconds * static_cast<double>(tickRate)
    / static_cast<double>(effectiveRate);
  if (!std::isfinite(rawTicks) || !(rawTicks > 0.0)) {
    return false;
  }
  const double maxTicks = static_cast<double>((std::numeric_limits<std::int32_t>::max)());
  const double clampedTicks = std::min(rawTicks, maxTicks);
  const std::int32_t ticks = std::max<std::int32_t>(1,
    static_cast<std::int32_t>(std::lround(clampedTicks)));

  out.sequence = static_cast<std::int32_t>(index);
  out.label = seq.label;
  out.frameCount = anim.frameCount;
  out.fps = anim.fps;
  out.playbackRate = effectiveRate;
  out.durationTicks = ticks;
  return true;
}

void clearActiveOutput(WeaponSwitchState& state) {
  state.phase = WeaponSwitchPhase::None;
  state.activeModelPath.clear();
  state.activeSequence = -1;
  state.activeCycle = 0.0f;
}

WeaponSwitchOutcome makeInactiveOutcome(WeaponSwitchState& state) {
  clearActiveOutput(state);
  return WeaponSwitchOutcome{};
}

} // namespace

const char* weaponSwitchPhaseName(WeaponSwitchPhase phase) {
  switch (phase) {
    case WeaponSwitchPhase::None: return "none";
    case WeaponSwitchPhase::Holstering: return "holstering";
    case WeaponSwitchPhase::Deploying: return "deploying";
  }
  return "none";
}

bool matchesWeaponPrefix(const std::string& lowerLabel, const std::string& lowerHint) {
  if (lowerHint.empty()) return false;
  auto has = [&](const char* needle) { return lowerHint.find(needle) != std::string::npos; };
  auto starts = [&](const char* prefix) { return lowerLabel.rfind(prefix, 0) == 0; };
  if (has("wrench") || has("jag") || has("southern_hospitality") || has("gunslinger")) {
    return starts("wgl_") || starts("wrench_") || starts("gun_") || starts("melee_");
  }
  if (has("pistol") || has("lugermorph") || has("winger") || has("pocket_pistol") || has("capper")) {
    return starts("pstl_") || starts("pistol_") || starts("p_");
  }
  if (has("pda") || has("toolbox") || has("builder")) {
    return starts("pda_") || starts("pdq_") || starts("build_") || starts("box_");
  }
  if (has("wrangler") || has("giger")) {
    return starts("wr_") || starts("wgl_");
  }
  if (has("shotgun") || has("frontier_justice") || has("widowmaker") || has("pomson") || has("rescue_ranger")) {
    return starts("fj_") || starts("sg_") || starts("shg_") || starts("shotgun_");
  }
  if (has("scattergun") || has("double_barrel") || has("soda_popper") || has("shortstop") || has("babyface")) {
    return starts("sg_") || starts("db_") || starts("scatter_");
  }
  if (has("bat") || has("sandman") || has("fish") || has("atomizer") || has("boston_basher") || has("wrap_assassin")) {
    return starts("b_") || starts("bat_") || starts("melee_");
  }
  if (has("minigun") || has("tomislav") || has("natascha") || has("brass_beast") || has("huo")) {
    return starts("m_") || starts("mini_");
  }
  if (has("sandwich") || has("sandvich") || has("chocolate") || has("steak") || has("banana")) {
    return starts("sw_") || starts("s_");
  }
  if (has("fists") || has("boxing") || has("gloves") || has("gru") || has("kgb")) {
    return starts("f_") || starts("kgb_") || starts("bg_");
  }
  if (has("sword") || has("claymore") || has("eyelander") || has("katana") || has("axe") || has("bottle")) {
    return starts("sw_") || starts("cm_") || starts("b_") || starts("melee_");
  }
  return false;
}

bool findViewModelSwitchSequence(
    const AnimationBinding* binding,
    WeaponSwitchKind kind,
    float tickRate,
    ViewModelSwitchSequenceInfo& out,
    float playbackRate,
    const std::string& weaponModelHint) {
  out = ViewModelSwitchSequenceInfo{};
  if (binding == nullptr) return false;
  if (!(tickRate > 0.0f) || !std::isfinite(tickRate)) return false;

  const float defaultRate = kind == WeaponSwitchKind::Deploy
    ? kDefaultDeployPlaybackRate
    : kDefaultHolsterPlaybackRate;
  const float effectiveRate = playbackRate == 0.0f ? defaultRate : playbackRate;
  if (!(effectiveRate > 0.0f) || !std::isfinite(effectiveRate)) return false;

  const AnimationModel& anims = binding->anims;
  if (anims.sequences.empty() || anims.animations.empty()) return false;

  const std::string lowerHint = toLowerAscii(weaponModelHint);
  // Three-pass match: (0) weapon-prefix + kind on shared c_*_arms tables,
  // (1) exact canonical label ("draw"/"deploy"/"holster"),
  // (2) any substring match ("*_draw"/"*_deploy"/"*_holster").
  for (int pass = (lowerHint.empty() ? 1 : 0); pass < 3; ++pass) {
    for (std::size_t i = 0; i < anims.sequences.size(); ++i) {
      const std::string& label = anims.sequences[i].label;
      if (label.empty()) continue;
      const std::string lower = toLowerAscii(label);
      const bool matched = pass == 0
        ? (matchesSubstringKind(lower, kind) && matchesWeaponPrefix(lower, lowerHint))
        : (pass == 1 ? matchesExactKind(lower, kind) : matchesSubstringKind(lower, kind));
      if (!matched) continue;
      if (tryBuildSequenceInfo(anims, i, tickRate, effectiveRate, out)) {
        return true;
      }
    }
  }
  return false;
}

void resetWeaponSwitchState(WeaponSwitchState& state) {
  state = WeaponSwitchState{};
}

WeaponSwitchOutcome advanceWeaponSwitch(
    WeaponSwitchState& state,
    std::int32_t tick,
    float tickRate,
    std::int32_t currentWeaponEntityIndex,
    const std::string& currentArmsModelPath,
    const AnimationBinding* prevBinding,
    const AnimationBinding* currentBinding,
    float holsterPlaybackRate,
    float deployPlaybackRate,
    std::int32_t switchObservedTick,
    float subTickAlpha,
    const std::string& weaponModelHint) {
  if (tick < 0 || !(tickRate > 0.0f) || !std::isfinite(tickRate)) {
    return makeInactiveOutcome(state);
  }

  if (currentWeaponEntityIndex < 0) {
    state.lastWeaponEntityIndex = -1;
    state.lastArmsModelPath.clear();
    state.lastTick = tick;
    state.switchStartTick = -1;
    state.prevWeaponEntityIndex = -1;
    state.prevArmsModelPath.clear();
    state.holsterSequence = -1;
    state.holsterDurationTicks = 0;
    state.deploySequence = -1;
    state.deployDurationTicks = 0;
    return makeInactiveOutcome(state);
  }

  // Backward seek / scrub: cancel any in-flight transition and resync to the
  // current weapon without inventing a reverse switch.
  if (state.lastTick >= 0 && tick < state.lastTick) {
    state.lastWeaponEntityIndex = currentWeaponEntityIndex;
    state.lastArmsModelPath = currentArmsModelPath;
    state.lastTick = tick;
    state.switchStartTick = -1;
    state.prevWeaponEntityIndex = -1;
    state.prevArmsModelPath.clear();
    state.holsterSequence = -1;
    state.holsterDurationTicks = 0;
    state.deploySequence = -1;
    state.deployDurationTicks = 0;
    return makeInactiveOutcome(state);
  }

  state.lastTick = tick;

  if (state.lastWeaponEntityIndex < 0) {
    // First observation establishes the baseline weapon without playing a switch.
    state.lastWeaponEntityIndex = currentWeaponEntityIndex;
    state.lastArmsModelPath = currentArmsModelPath;
    return makeInactiveOutcome(state);
  }

  WeaponSwitchOutcome outcome;
  if (currentWeaponEntityIndex != state.lastWeaponEntityIndex) {
    outcome.triggered = true;
    state.prevWeaponEntityIndex = state.lastWeaponEntityIndex;
    state.prevArmsModelPath = state.lastArmsModelPath;
    state.lastWeaponEntityIndex = currentWeaponEntityIndex;
    state.lastArmsModelPath = currentArmsModelPath;
    state.switchStartTick = switchObservedTick >= 0 && switchObservedTick <= tick
      ? switchObservedTick : tick;
    state.holsterSequence = -1;
    state.holsterDurationTicks = 0;
    state.deploySequence = -1;
    state.deployDurationTicks = 0;

    const AnimationBinding* effectivePrevBinding = prevBinding;
    if (effectivePrevBinding == nullptr && !state.prevArmsModelPath.empty()
        && state.prevArmsModelPath == currentArmsModelPath) {
      effectivePrevBinding = currentBinding;
    }

    ViewModelSwitchSequenceInfo holsterInfo;
    if (findViewModelSwitchSequence(effectivePrevBinding, WeaponSwitchKind::Holster,
          tickRate, holsterInfo, holsterPlaybackRate)) {
      state.holsterSequence = holsterInfo.sequence;
      state.holsterDurationTicks = holsterInfo.durationTicks;
    }

    ViewModelSwitchSequenceInfo deployInfo;
    if (findViewModelSwitchSequence(currentBinding, WeaponSwitchKind::Deploy,
          tickRate, deployInfo, deployPlaybackRate, weaponModelHint)) {
      state.deploySequence = deployInfo.sequence;
      state.deployDurationTicks = deployInfo.durationTicks;
    }

    if (state.holsterDurationTicks > 0 && state.holsterSequence >= 0) {
      state.phase = WeaponSwitchPhase::Holstering;
    } else if (state.deployDurationTicks > 0 && state.deploySequence >= 0) {
      state.phase = WeaponSwitchPhase::Deploying;
    } else {
      state.phase = WeaponSwitchPhase::None;
    }
  } else if (state.phase == WeaponSwitchPhase::None
             && state.lastArmsModelPath != currentArmsModelPath) {
    state.lastArmsModelPath = currentArmsModelPath;
  }

  if (state.phase == WeaponSwitchPhase::None || state.switchStartTick < 0
      || tick < state.switchStartTick) {
    clearActiveOutput(state);
    outcome.overrideActive = false;
    outcome.phase = WeaponSwitchPhase::None;
    return outcome;
  }

  const double clampedAlpha = std::isfinite(subTickAlpha)
    ? std::clamp(static_cast<double>(subTickAlpha), 0.0, 1.0) : 0.0;
  const double elapsed = static_cast<double>(static_cast<std::int64_t>(tick)
    - static_cast<std::int64_t>(state.switchStartTick)) + clampedAlpha;

  if (state.phase == WeaponSwitchPhase::Holstering) {
    if (state.holsterDurationTicks > 0 && state.holsterSequence >= 0
        && elapsed < static_cast<double>(state.holsterDurationTicks)) {
      const float cycle = std::clamp(
        static_cast<float>(elapsed / static_cast<double>(state.holsterDurationTicks)),
        0.0f, 1.0f);
      state.activeModelPath = !state.prevArmsModelPath.empty()
        ? state.prevArmsModelPath : state.lastArmsModelPath;
      state.activeSequence = state.holsterSequence;
      state.activeCycle = cycle;
      outcome.overrideActive = true;
      outcome.phase = WeaponSwitchPhase::Holstering;
      outcome.activeModelPath = state.activeModelPath;
      outcome.activeSequence = state.activeSequence;
      outcome.activeCycle = state.activeCycle;
      return outcome;
    }
    state.phase = (state.deployDurationTicks > 0 && state.deploySequence >= 0)
      ? WeaponSwitchPhase::Deploying
      : WeaponSwitchPhase::None;
  }

  if (state.phase == WeaponSwitchPhase::Deploying) {
    const double deployElapsed = elapsed - static_cast<double>(state.holsterDurationTicks);
    if (state.deployDurationTicks > 0 && state.deploySequence >= 0
        && deployElapsed >= 0.0
        && deployElapsed < static_cast<double>(state.deployDurationTicks)) {
      const float cycle = std::clamp(
        static_cast<float>(deployElapsed / static_cast<double>(state.deployDurationTicks)),
        0.0f, 1.0f);
      state.activeModelPath = state.lastArmsModelPath;
      state.activeSequence = state.deploySequence;
      state.activeCycle = cycle;
      outcome.overrideActive = true;
      outcome.phase = WeaponSwitchPhase::Deploying;
      outcome.activeModelPath = state.activeModelPath;
      outcome.activeSequence = state.activeSequence;
      outcome.activeCycle = state.activeCycle;
      return outcome;
    }
    state.phase = WeaponSwitchPhase::None;
  }

  clearActiveOutput(state);
  outcome.overrideActive = false;
  outcome.phase = WeaponSwitchPhase::None;
  return outcome;
}

namespace {

AnimationBinding makeSyntheticBinding(
    const std::string& path,
    const std::vector<std::pair<std::string, std::pair<std::int32_t, float>>>& clips) {
  AnimationBinding binding;
  binding.modelPath = path;
  binding.animPath = path;
  binding.anims.loaded = true;
  for (std::size_t i = 0; i < clips.size(); ++i) {
    AnimationDesc desc;
    desc.name = "@" + clips[i].first;
    desc.frameCount = clips[i].second.first;
    desc.fps = clips[i].second.second;
    binding.anims.animations.push_back(desc);

    AnimationSequence seq;
    seq.label = clips[i].first;
    seq.animDesc = static_cast<std::int32_t>(i);
    binding.anims.sequences.push_back(seq);
  }
  return binding;
}

} // namespace

bool runViewModelSwitchSelftest(std::string* report) {
  std::ostringstream log;
  bool ok = true;
  const auto check = [&](bool cond, const char* name) {
    log << (cond ? "PASS " : "FAIL ") << name << "\n";
    if (!cond) ok = false;
  };

  // 1. Null binding / missing clip metadata must return false (no fallback).
  {
    ViewModelSwitchSequenceInfo info;
    check(!findViewModelSwitchSequence(nullptr, WeaponSwitchKind::Deploy, 66.0f, info),
      "null-binding-returns-false");
    const auto zeroFrames = makeSyntheticBinding("zero.mdl", {{"draw", {0, 30.0f}}});
    check(!findViewModelSwitchSequence(&zeroFrames, WeaponSwitchKind::Deploy, 66.0f, info),
      "zero-frameCount-returns-false");
    const auto zeroFps = makeSyntheticBinding("nofps.mdl", {{"holster", {15, 0.0f}}});
    check(!findViewModelSwitchSequence(&zeroFps, WeaponSwitchKind::Holster, 66.0f, info),
      "zero-fps-returns-false");
    const auto noMatch = makeSyntheticBinding("idle.mdl", {{"idle", {30, 30.0f}}, {"fire", {10, 30.0f}}});
    check(!findViewModelSwitchSequence(&noMatch, WeaponSwitchKind::Deploy, 66.0f, info),
      "no-deploy-match-returns-false");
    check(!findViewModelSwitchSequence(&noMatch, WeaponSwitchKind::Holster, 66.0f, info),
      "no-holster-match-returns-false");
  }

  // 2. Exact match precedence and Source default playbackRate math.
  {
    const auto binding = makeSyntheticBinding("arms.mdl", {
      {"idle", {30, 30.0f}},
      {"smg_draw", {20, 30.0f}},
      {"DRAW", {30, 30.0f}},
      {"offhand_holster", {15, 30.0f}},
    });
    ViewModelSwitchSequenceInfo deployInfo;
    const bool gotDeploy = findViewModelSwitchSequence(
      &binding, WeaponSwitchKind::Deploy, 67.0f, deployInfo);
    check(gotDeploy && deployInfo.sequence == 2 && deployInfo.durationTicks == 50
      && std::fabs(deployInfo.playbackRate - kDefaultDeployPlaybackRate) < 1.0e-5f,
      "deploy-exact-match-and-1.34-rate");

    ViewModelSwitchSequenceInfo holsterInfo;
    const bool gotHolster = findViewModelSwitchSequence(
      &binding, WeaponSwitchKind::Holster, 60.0f, holsterInfo);
    check(gotHolster && holsterInfo.sequence == 3 && holsterInfo.durationTicks == 30
      && std::fabs(holsterInfo.playbackRate - kDefaultHolsterPlaybackRate) < 1.0e-5f,
      "holster-substring-match-and-1.0-rate");
  }

  // 3. Prefixed fallback when exact "draw" is absent (e.g. c_scout_arms).
  {
    const auto scoutBinding = makeSyntheticBinding("c_scout_arms.mdl", {
      {"ref", {1, 30.0f}},
      {"b_draw", {27, 30.0f}},
    });
    ViewModelSwitchSequenceInfo info;
    check(findViewModelSwitchSequence(&scoutBinding, WeaponSwitchKind::Deploy, 67.0f, info)
      && info.sequence == 1 && info.durationTicks == 45,
      "deploy-prefixed-fallback-scout");
  }

  // 4. Full state machine: baseline -> Holstering -> Deploying -> None.
  {
    const auto armsA = makeSyntheticBinding("arms_a.mdl", {
      {"idle", {30, 30.0f}},
      {"holster", {15, 30.0f}}, // 0.5s @ 60Hz @ rate 1.0 => 30 ticks
      {"draw", {30, 30.0f}},
    });
    const auto armsB = makeSyntheticBinding("arms_b.mdl", {
      {"idle", {30, 30.0f}},
      {"deploy", {30, 30.0f}}, // 1.0s @ 67Hz @ rate 1.34 => 50 ticks (or @67 => 50)
    });
    WeaponSwitchState state;
    const auto init = advanceWeaponSwitch(state, 90, 67.0f, 10, "arms_a.mdl", nullptr, &armsA);
    check(!init.overrideActive && !init.triggered && init.phase == WeaponSwitchPhase::None
      && state.lastWeaponEntityIndex == 10,
      "initial-weapon-does-not-trigger");

    // First at 60Hz for exact integer durations: holster=30 ticks, deploy with rate 1.0=60 or default 1.34:
    // Use 67Hz: holster (15/30)*67/1.0 = 33.5 -> 34; or use explicit playbackRates in state or 67Hz:
    // Let's use 67Hz and check exact computed durations from state.
    const auto trig = advanceWeaponSwitch(state, 100, 67.0f, 20, "arms_b.mdl", &armsA, &armsB);
    check(trig.triggered && trig.overrideActive && trig.phase == WeaponSwitchPhase::Holstering
      && state.prevWeaponEntityIndex == 10 && state.prevArmsModelPath == "arms_a.mdl"
      && state.lastWeaponEntityIndex == 20 && state.lastArmsModelPath == "arms_b.mdl"
      && state.holsterSequence == 1 && state.holsterDurationTicks == 34
      && state.deploySequence == 1 && state.deployDurationTicks == 50
      && trig.activeModelPath == "arms_a.mdl" && trig.activeSequence == 1
      && trig.activeCycle == 0.0f,
      "switch-triggers-holstering-on-prev-arms");

    const auto midHolster = advanceWeaponSwitch(state, 117, 67.0f, 20, "arms_b.mdl", &armsA, &armsB);
    check(!midHolster.triggered && midHolster.overrideActive
      && midHolster.phase == WeaponSwitchPhase::Holstering
      && midHolster.activeModelPath == "arms_a.mdl" && midHolster.activeSequence == 1
      && std::fabs(midHolster.activeCycle - 0.5f) < 1.0e-5f,
      "holstering-mid-cycle");

    const auto enterDeploy = advanceWeaponSwitch(state, 134, 67.0f, 20, "arms_b.mdl", &armsA, &armsB);
    check(enterDeploy.overrideActive && enterDeploy.phase == WeaponSwitchPhase::Deploying
      && enterDeploy.activeModelPath == "arms_b.mdl" && enterDeploy.activeSequence == 1
      && enterDeploy.activeCycle == 0.0f,
      "holster-complete-enters-deploying-on-new-arms");

    const auto midDeploy = advanceWeaponSwitch(state, 159, 67.0f, 20, "arms_b.mdl", &armsA, &armsB);
    check(midDeploy.overrideActive && midDeploy.phase == WeaponSwitchPhase::Deploying
      && midDeploy.activeModelPath == "arms_b.mdl" && midDeploy.activeSequence == 1
      && std::fabs(midDeploy.activeCycle - 0.5f) < 1.0e-5f,
      "deploying-mid-cycle");

    const auto done = advanceWeaponSwitch(state, 184, 67.0f, 20, "arms_b.mdl", &armsA, &armsB);
    check(!done.overrideActive && done.phase == WeaponSwitchPhase::None
      && done.activeSequence == -1,
      "deploy-complete-returns-none-and-releases-ownership");

    resetWeaponSwitchState(state);
    advanceWeaponSwitch(state, 90, 67.0f, 10, "arms_a.mdl", nullptr, &armsA);
    const auto delayed = advanceWeaponSwitch(
      state, 144, 67.0f, 20, "arms_b.mdl", &armsA, &armsB, 0.0f, 0.0f, 100);
    check(delayed.triggered && delayed.phase == WeaponSwitchPhase::Deploying
      && std::fabs(delayed.activeCycle - 0.2f) < 1.0e-5f,
      "delayed-snapshot-enters-deploy-at-playback-cycle");
    const auto completed = advanceWeaponSwitch(
      state, 184, 67.0f, 20, "arms_b.mdl", &armsA, &armsB, 0.0f, 0.0f, 100);
    check(!completed.overrideActive && completed.phase == WeaponSwitchPhase::None,
      "unchanged-snapshot-does-not-hold-the-transition");
  }

  // 5. Missing holster skips directly to Deploying; missing both degrades to None.
  {
    const auto noHolster = makeSyntheticBinding("c_sniper_arms.mdl", {
      {"idle", {30, 30.0f}},
      {"draw", {30, 30.0f}}, // @ 67Hz / 1.34 => 50 ticks
    });
    WeaponSwitchState state;
    advanceWeaponSwitch(state, 10, 67.0f, 100, "c_sniper_arms.mdl", &noHolster, &noHolster);
    const auto skipToDeploy = advanceWeaponSwitch(
      state, 20, 67.0f, 101, "c_sniper_arms.mdl", &noHolster, &noHolster);
    check(skipToDeploy.triggered && skipToDeploy.overrideActive
      && skipToDeploy.phase == WeaponSwitchPhase::Deploying
      && state.holsterDurationTicks == 0 && state.deployDurationTicks == 50
      && skipToDeploy.activeSequence == 1 && skipToDeploy.activeCycle == 0.0f,
      "no-holster-skips-to-deploying");

    // Rapid switch to weapon without deploy or holster -> degrades to None.
    const auto noClips = makeSyntheticBinding("bare.mdl", {{"idle", {30, 30.0f}}});
    const auto degrade = advanceWeaponSwitch(
      state, 30, 67.0f, 102, "bare.mdl", &noHolster, &noClips);
    check(degrade.triggered && !degrade.overrideActive
      && degrade.phase == WeaponSwitchPhase::None,
      "missing-sequences-degrades-to-none");
  }

  // 6. Backward seek cancels active transition without negative cycle.
  {
    const auto arms = makeSyntheticBinding("c_spy_arms.mdl", {
      {"draw", {30, 30.0f}},
      {"offhand_holster", {15, 30.0f}},
    });
    WeaponSwitchState state;
    advanceWeaponSwitch(state, 50, 67.0f, 1, "c_spy_arms.mdl", &arms, &arms);
    const auto trig = advanceWeaponSwitch(state, 60, 67.0f, 2, "c_spy_arms.mdl", &arms, &arms);
    check(trig.overrideActive && trig.phase == WeaponSwitchPhase::Holstering,
      "seek-setup-holstering");
    const auto rewound = advanceWeaponSwitch(state, 40, 67.0f, 1, "c_spy_arms.mdl", &arms, &arms);
    check(!rewound.overrideActive && rewound.phase == WeaponSwitchPhase::None
      && rewound.activeCycle == 0.0f,
      "backward-seek-clears-transition");
  }

  log << "A13-VIEWMODEL-SWITCH-SELFTEST=" << (ok ? "PASS" : "FAIL") << "\n";
  if (report != nullptr) *report = log.str();
  return ok;
}

} // namespace tf2::native
