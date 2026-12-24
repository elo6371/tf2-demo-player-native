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
  if (lowerLabel.rfind("offhand_", 0) == 0) {
    return false;
  }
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

bool hasKnownWeaponPrefix(const std::string& lowerLabel);

bool matchesWeaponPrefix(const std::string& lowerLabel, const std::string& lowerHint, bool drawOnly = false) {
  if (lowerHint.empty()) return false;
  auto has = [&](const char* needle) { return lowerHint.find(needle) != std::string::npos; };
  auto starts = [&](const char* prefix) { return lowerLabel.rfind(prefix, 0) == 0; };
  auto unprefixed = [&]() { return drawOnly ? (lowerLabel == "draw") : !hasKnownWeaponPrefix(lowerLabel); };
  // All-class melee reskins (pan, ham, objector, necro smasher, crossing guard, prinny)
  if (has("frying_pan") || has("ham_shank") || has("conscientious") || has("necro_smasher")
      || has("crossing_guard") || has("saxxy") || has("freedom_staff") || has("bat_outta_hell")
      || has("memory_maker") || has("prinny")) {
    return starts("melee_allclass_");
  }
  // All-class melee weapons (Pan, Ham, Sign, Crossing Guard, Prinny, Necro Smasher, Saxxy, etc.)
  if (has("frying_pan") || has("c_ham") || has("c_sign") || has("crossing_guard")
      || has("prinny") || has("necro_smasher") || has("skullbat") || has("saxxy")
      || has("freedom_staff") || has("memory_maker") || has("c_eagle")) {
    return starts("melee_allclass_") || starts("b_") || starts("s_")
      || starts("fa_") || starts("m_") || starts("bs_");
  }
  // Scout: sg_draw, db_draw, ss_draw, p_draw, ed_draw, bm_draw, b_draw, wb_draw
  if (has("shortstop")) return starts("ss_");
  if (has("double_barrel") || has("soda_popper") || has("force_a_nature")) return starts("db_");
  if (has("scattergun") || has("pep_scattergun") || has("babyface") || has("brawler") || has("back_scatter")) return starts("sg_");
  if (has("energy_drink") || has("bonk") || has("crit_a_cola")) return starts("ed_");
  if (has("mad_milk") || has("mutated_milk") || has("breadmonster_milk") || has("cleaver") || has("guillotine")) return starts("bm_") || starts("throw_");
  if (has("wrap_assassin") || has("xms_giftwrap") || has("giftwrap") || has("bauble")
      || has("festive_ornament") || has("ornament")) return starts("wb_");
  if (has("bat") || has("sandman") || has("fish") || has("mackerel") || has("atomizer")
      || has("boston_basher") || has("candy_cane") || has("sun_on_a_stick") || has("rift_fire_mace")
      || has("fan_o_war") || has("warfan") || has("three_rune") || has("witcher") || has("scout_sword")
      || has("batsaber") || has("unarmed_combat")) {
    return starts("b_") || starts("bat_");
  }
  // Soldier: bet_draw (Original), dh_draw (RL/Direct Hit), mangler_, draw (shotgun), bb_draw, wh_draw (Concheror), bison_draw, s_draw
  if (has("bet_rocketlauncher") || has("quake_rl") || has("original")) return starts("bet_");
  if (has("cow_mangler") || has("drg_cowmangler") || has("cowmangler")) return starts("mangler_") || starts("dh_");
  if (has("rocket") || has("directhit") || has("direct_hit") || has("blackbox") || has("liberty_launcher")
      || has("bazooka") || has("beggar") || has("dumpster") || has("airstrike") || has("rocketjumper")) {
    return starts("dh_");
  }
  if (has("conch") || has("warhorn") || has("shogun_warhorn")) {
    return starts("wh_") || starts("bb_");
  }
  if (has("buff_banner") || has("bugle") || has("battalion") || has("banner") || has("horn")) {
    return starts("bb_");
  }
  if (has("righteous_bison") || has("bison")) return starts("bison_");
  if (has("shovel") || has("pickaxe") || has("equalizer") || has("escape_plan")
      || has("market_gardener") || has("entrenching") || has("disciplinary") || has("whip") || has("riding_crop")) {
    return starts("s_") || starts("melee_allclass_");
  }
  // Pyro: ft_draw, fg_draw, mm_draw, fa_draw, draw (shotgun)
  if (has("flamethrower") || has("flame_thrower") || has("backburner") || has("degreaser")
      || has("phlogistinator") || has("rainblower") || has("dragons_fury") || has("dragon_fury")) {
    return starts("ft_");
  }
  if (has("manmelter")) return starts("mm_") || starts("fg_");
  if (has("flaregun") || has("flare_gun") || has("detonator") || has("scorch_shot")) {
    return starts("fg_");
  }
  if (has("fireaxe") || has("fire_axe") || has("axtinguisher") || has("sledgehammer")
      || has("homewrecker") || has("powerjack") || has("back_scratcher") || has("raker")
      || has("third_degree") || has("thirddegree") || has("neon_annihilator") || has("neonsign")
      || has("maul") || has("mailbox") || has("volcano") || has("lollichop") || has("slap")) {
    return starts("fa_");
  }
  // Demoman: g_draw, loch_, sb_draw, cm_draw, b_draw
  if (has("loch_n_load") || has("lochnload")) return starts("loch_") || starts("g_");
  if (has("grenade") || has("loose_cannon") || has("demo_cannon") || has("iron_bomber")
      || has("quadball") || has("c_demo_grenade")) {
    return starts("g_");
  }
  if (has("sticky") || has("stickybomb") || has("scottish_resistance")
      || has("quickiebomb") || has("kingmaker_sticky")) {
    return starts("sb_");
  }
  if (has("claymore") || has("eyelander") || has("katana") || has("zatoichi") || has("persian")
      || has("scimitar") || has("claidheamohmor") || has("battleaxe") || has("skullcutter")
      || has("golfclub") || has("headtaker") || has("sword")) {
    return starts("cm_");
  }
  if (has("bottle") || has("scotland_shard") || has("caber") || has("pain_train") || has("handshake")) {
    return starts("b_");
  }
  // Heavy: m_draw, sw_draw, f_draw, bg_draw, breadglove_draw_A, draw (shotgun)
  if (has("minigun") || has("tomislav") || has("natascha") || has("brass_beast")
      || has("gatling_gun") || has("huo") || has("canton") || has("iron_curtain")) {
    return starts("m_");
  }
  if (has("sandwich") || has("sandvich") || has("chocolate") || has("dalokohs")
      || has("steak") || has("banana") || has("fishcake")) {
    return starts("sw_");
  }
  if (has("breadglove") || has("breadmonster_gloves") || has("bread_bite")) return starts("breadglove_");
  if (has("boxing") || has("kgb") || has("gru") || has("gloves_running")
      || has("eviction") || has("fists_of_steel")) {
    return starts("bg_") || starts("f_");
  }
  if (has("fists") || has("fist") || has("warrior") || has("bear_claw")
      || has("holiday_punch") || has("xms_gloves") || has("xms_glove") || has("apoco") || has("sr3_punch")) {
    return starts("f_") || starts("bg_");
  }
  // Engineer: fj_draw, pomson_draw, pstl_draw, wgl_draw, spk_draw, gun_draw, pda_draw, pdq_draw, box_draw
  if (has("pomson")) return starts("pomson_");
  if (has("short_circuit") || has("mechanical_arm") || has("dex_arm")) return starts("spk_");
  if (has("wrangler") || has("giger")) return starts("wgl_");
  if (has("gunslinger") || has("robot_arm")) return starts("gun_");
  if (has("wrench") || has("jag") || has("southern_hospitality") || has("spikewrench")
      || has("eureka") || has("wrenchmotron") || has("golden_wrench")) {
    return starts("spk_") || starts("pdq_") || starts("wrench_");
  }
  if (has("toolbox")) return starts("box_");
  if (has("pda") || has("builder")) return starts("pda_") || starts("pdq_") || starts("bld_");
  // Medic: sg_draw (syringe/crossbow), draw (medigun), bs_draw (bonesaw)
  if (has("syringegun") || has("syringe") || has("blutsauger") || has("leechgun")
      || has("overdose") || has("crossbow") || has("crusader")) {
    return starts("sg_");
  }
  if (has("medigun") || has("kritzkrieg") || has("quickfix") || has("vaccinator")) {
    return unprefixed();
  }
  if (has("bonesaw") || has("ubersaw") || has("vitasaw") || has("uberneedle")
      || has("amputator") || has("solemn_vow") || has("hippocrates")) {
    return starts("bs_");
  }
  // Sniper: draw (sniper rifle), bw_draw (bow), smg_draw, pj_draw (jarate), m_draw (kukri)
  if (has("bow") || has("huntsman") || has("compound")) return starts("bw_");
  if (has("smg") || has("carbine") || has("pro_smg")) return starts("smg_");
  if (has("jarate") || has("urine") || has("breadjar")) return starts("pj_") || starts("bm_");
  if (has("sniperrifle") || has("sniper_rifle") || has("bazaar") || has("machina")
      || has("sleeper") || has("dartgun") || has("hitman") || has("pro_rifle") || has("dex_sniperrifle")
      || has("shooting_star") || has("classic") || has("awp")) {
    return unprefixed();
  }
  if (has("machete") || has("kukri") || has("shiv") || has("bushwacka")
      || has("croc_knife") || has("shahanshah")) {
    return starts("m_");
  }
  // Spy: draw (revolver), knife_draw, eternal_draw, acr_draw (Sharp Dresser), c_sapper_draw, c_breadmonster_sapper_draw
  if (has("eternal_reward") || has("wanga_prick") || has("voodoo_pin")) return starts("eternal_");
  if (has("sharp_dresser") || has("ava_roseknife")) return starts("acr_");
  if (has("knife") || has("kunai") || has("big_earner") || has("switchblade")
      || has("spycicle") || has("icicle") || has("xms_cold_shoulder")) {
    return starts("knife_");
  }
  if (has("breadmonster_sapper") || has("snack_attack")) return starts("c_breadmonster_sapper_");
  if (has("sapper") || has("sd_sapper") || has("red_tape")) return starts("c_sapper_");
  if (has("revolver") || has("ambassador") || has("letranger") || has("enforcer")
      || has("snub_nose") || has("diamondback") || has("dex_revolver") || has("ttg_sam_gun")) {
    return unprefixed();
  }
  if (has("cigarette") || has("disguise")) return starts("pda_") || starts("offhand_");
  // Shared Pistol (Scout p_draw / Engineer pstl_draw) & Shotgun (Engineer fj_draw / Soldier-Pyro-Heavy draw)
  if (has("pistol") || has("pep_pistol") || has("lugermorph") || has("ttg_max_gun")
      || has("winger") || has("pocket_pistol") || has("capper")) {
    return starts("pstl_") || starts("p_");
  }
  if (has("shotgun") || has("dex_shotgun") || has("tele_shotgun") || has("frontier_justice")
      || has("widowmaker") || has("rescue_ranger") || has("reserve_shooter")
      || has("panic_attack") || has("family_business") || has("russian_riot")) {
    return starts("fj_") || unprefixed();
  }
  return false;
}

bool hasKnownWeaponPrefix(const std::string& lowerLabel) {
  static constexpr const char* kPrefixes[] = {
    "melee_allclass_", "melee_", "sg_", "db_", "ss_", "ed_", "bm_", "wb_",
    "b_", "bat_", "p_", "pstl_", "dh_", "rj_", "ft_", "fg_", "gl_", "sb_",
    "mg_", "sw_", "pdq_", "spk_", "gun_", "wgl_", "pomson_", "bld_", "box_",
    "fj_", "sniper_", "smg_", "knife_", "sapper_", "c_sapper_", "c_breadmonster_sapper_",
    "bet_", "mangler_", "mm_", "loch_", "bb_", "bison_", "wh_", "fa_", "cm_", "bg_",
    "breadglove_", "bs_", "bw_", "pj_", "eternal_", "acr_", "rifolver_", "c_dart_gun_",
    "revolver_", "bow_", "fists_", "minigun_", "sandvich_", "syringegun_",
    "medigun_", "bonesaw_", "wrench_", "pda_", "toolbox_", "flamethrower_",
    "fireaxe_", "flaregun_", "bottle_", "sword_", "grenadelauncher_",
    "stickybomb_", "rocketlauncher_", "shovel_", "pickaxe_", "shotgun_",
    "s_", "m_", "g_", "f_"
  };
  for (const char* pfx : kPrefixes) {
    if (lowerLabel.rfind(pfx, 0) == 0) return true;
  }
  return false;
}

bool viewModelSequenceMatchesWeapon(
    const std::string& sequenceLabel,
    const std::string& weaponModelHint) {
  if (sequenceLabel.empty() || weaponModelHint.empty()) return true;
  const std::string lowerLabel = toLowerAscii(sequenceLabel);
  if (lowerLabel == "idle" || lowerLabel == "ref") return true;
  const std::string lowerHint = toLowerAscii(weaponModelHint);
  if (matchesWeaponPrefix(lowerLabel, lowerHint)) return true;
  if (hasKnownWeaponPrefix(lowerLabel)) return false;
  return true;
}

std::int32_t findViewModelIdleSequence(
    const AnimationBinding* binding,
    const std::string& weaponModelHint) {
  if (binding == nullptr || binding->anims.sequences.empty()) return -1;
  const std::string lowerHint = toLowerAscii(weaponModelHint);
  std::int32_t unprefixedIdle = -1;
  std::int32_t fallbackIdle = -1;
  for (std::size_t i = 0; i < binding->anims.sequences.size(); ++i) {
    const auto& seq = binding->anims.sequences[i];
    if (seq.animDesc < 0 || static_cast<std::size_t>(seq.animDesc) >= binding->anims.animations.size()) continue;
    const std::string lo = toLowerAscii(seq.label);
    if (lo.find("idle") == std::string::npos) continue;
    if (!lowerHint.empty() && matchesWeaponPrefix(lo, lowerHint)) {
      return static_cast<std::int32_t>(i);
    }
    if (unprefixedIdle < 0 && !hasKnownWeaponPrefix(lo)) {
      unprefixedIdle = static_cast<std::int32_t>(i);
    }
    if (fallbackIdle < 0) fallbackIdle = static_cast<std::int32_t>(i);
  }
  return unprefixedIdle >= 0 ? unprefixedIdle : fallbackIdle;
}

bool findViewModelActionSequence(
    const AnimationBinding* binding,
    const std::string& weaponModelHint,
    ViewModelActionKind kind,
    std::int32_t variantSeed,
    float tickRate,
    ViewModelSwitchSequenceInfo& out) {
  out = ViewModelSwitchSequenceInfo{};
  if (binding == nullptr || binding->anims.sequences.empty()
      || !(tickRate > 0.0f) || !std::isfinite(tickRate)) {
    return false;
  }
  const std::string lowerHint = toLowerAscii(weaponModelHint);
  auto matchesKind = [&](const std::string& lo) -> bool {
    if (lo.rfind("offhand_", 0) == 0 || lo.find("inspect") != std::string::npos
        || lo.find("taunt") != std::string::npos || lo.find("stun") != std::string::npos) {
      return false;
    }
    switch (kind) {
      case ViewModelActionKind::AttackPrimary: {
        if (lo.find("reload") != std::string::npos || lo.find("draw") != std::string::npos
            || lo.find("deploy") != std::string::npos || lo.find("holster") != std::string::npos
            || lo.find("idle") != std::string::npos || lo.find("alt") != std::string::npos
            || lo.find("secondary") != std::string::npos || lo.find("spool") != std::string::npos
            || lo.find("fire_end") != std::string::npos || lo.find("fire_start") != std::string::npos) {
          return false;
        }
        // Scout Wrap Assassin / Sandman: wb_fire / b_fire are alt-fire ball/ornament launch
        // animations; primary melee swings use wb_swing_* / b_swing_*.
        if (lo == "wb_fire" || lo == "b_fire") return false;
        return lo.find("fire") != std::string::npos
            || lo.find("swing") != std::string::npos
            || lo.find("stab") != std::string::npos
            || lo.find("attack") != std::string::npos
            || lo.find("shoot") != std::string::npos
            || lo.find("throw") != std::string::npos
            || lo.find("punch") != std::string::npos;
      }
      case ViewModelActionKind::AttackSecondary: {
        if (lo.find("reload") != std::string::npos || lo.find("draw") != std::string::npos
            || lo.find("deploy") != std::string::npos || lo.find("holster") != std::string::npos
            || lo.find("idle") != std::string::npos || lo.find("grab") != std::string::npos) {
          return false;
        }
        return lo == "wb_fire" || lo == "b_fire"
            || lo.find("alt") != std::string::npos
            || lo.find("secondary") != std::string::npos
            || lo.find("throw") != std::string::npos;
      }
      case ViewModelActionKind::ReloadStart:
        return lo.find("reload_start") != std::string::npos
            || (lo.find("reload") != std::string::npos
                && lo.find("loop") == std::string::npos
                && lo.find("end") == std::string::npos
                && lo.find("finish") == std::string::npos);
      case ViewModelActionKind::ReloadLoop:
        return lo.find("reload_loop") != std::string::npos;
      case ViewModelActionKind::ReloadEnd:
        return lo.find("reload_finish") != std::string::npos
            || lo.find("reload_end") != std::string::npos;
    }
    return false;
  };

  std::vector<std::size_t> prefixedMatches;
  std::vector<std::size_t> unprefixedMatches;
  std::vector<std::size_t> anyMatches;
  for (std::size_t i = 0; i < binding->anims.sequences.size(); ++i) {
    const auto& seq = binding->anims.sequences[i];
    if (seq.animDesc < 0
        || static_cast<std::size_t>(seq.animDesc) >= binding->anims.animations.size()) {
      continue;
    }
    const std::string lo = toLowerAscii(seq.label);
    if (!matchesKind(lo)) continue;
    if (!lowerHint.empty() && matchesWeaponPrefix(lo, lowerHint)) {
      prefixedMatches.push_back(i);
    } else if (!hasKnownWeaponPrefix(lo)) {
      unprefixedMatches.push_back(i);
    } else {
      anyMatches.push_back(i);
    }
  }
  const std::vector<std::size_t>* pool = nullptr;
  if (!prefixedMatches.empty()) {
    pool = &prefixedMatches;
  } else if (!unprefixedMatches.empty()) {
    pool = &unprefixedMatches;
  } else if (lowerHint.empty() && !anyMatches.empty()) {
    pool = &anyMatches;
  }
  if (pool == nullptr) return false;
  const std::size_t pickIdx = (*pool)[
    static_cast<std::size_t>(variantSeed < 0 ? -variantSeed : variantSeed) % pool->size()];
  return tryBuildSequenceInfo(binding->anims, pickIdx, tickRate, 1.0f, out);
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
        ? (matchesSubstringKind(lower, kind) && matchesWeaponPrefix(lower, lowerHint, true))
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

    // Match live TF2 weapon-switch feel: immediately terminate the previous
    // weapon's unfinished action and swap straight into the new weapon's deploy
    // sequence from cycle = 0 (skipping synthetic holster delay).
    (void)prevBinding;
    (void)holsterPlaybackRate;
    state.holsterSequence = -1;
    state.holsterDurationTicks = 0;

    ViewModelSwitchSequenceInfo deployInfo;
    if (findViewModelSwitchSequence(currentBinding, WeaponSwitchKind::Deploy,
          tickRate, deployInfo, deployPlaybackRate, weaponModelHint)) {
      state.deploySequence = deployInfo.sequence;
      state.deployDurationTicks = deployInfo.durationTicks;
    }

    if (state.deployDurationTicks > 0 && state.deploySequence >= 0) {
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
