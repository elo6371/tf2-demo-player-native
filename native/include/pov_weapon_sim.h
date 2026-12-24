#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "viewmodel_switch.h"

namespace tf2::native {

struct PovWeaponProfile {
  int maxClip = 0;
  bool shellReload = true;
  std::int32_t fireIntervalTicks = 42;   // ~0.625s at 66.67Hz
  std::int32_t reloadFirstTicks = 53;    // first shell / full mag reload ticks
  std::int32_t reloadConsecTicks = 40;   // subsequent shell reload ticks
};

struct PovClipSimEvent {
  std::int32_t tick = 0;
  std::uint8_t kind = 0; // 1=fire(anim), 2=reloadLoop, 3=reloadStart, 4=reloadEnd, 5=fireBullets/projSpawn
};

struct PovWeaponSimResult {
  int estClip = 0;
  bool hasFallbackAction = false;
  ViewModelActionKind fallbackAction = ViewModelActionKind::ReloadStart;
  float fallbackCycle = 0.0f;
  std::int32_t fallbackActionStartTick = -1;
};

inline PovWeaponProfile resolvePovWeaponProfile(
    std::int32_t itemDefIdx,
    const std::string& worldModelPath,
    const std::string& weaponClassName) {
  auto toLo = [](std::string s) {
    for (char& c : s) {
      if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
  };
  const std::string wm = toLo(worldModelPath);
  const std::string wc = toLo(weaponClassName);
  auto hasW = [&](const char* k) { return wm.find(k) != std::string::npos; };
  auto hasC = [&](const char* k) { return wc.find(k) != std::string::npos; };

  PovWeaponProfile p{};
  const bool noClipWeapon = hasC("sniperrifle") || hasC("flamethrower") || hasC("minigun")
    || hasC("medigun") || hasC("compoundbow") || hasC("knife") || hasC("wrench")
    || hasC("bat") || hasC("shovel") || hasC("fireaxe") || hasC("bottle") || hasC("sword")
    || hasC("fists") || hasC("bonesaw") || hasC("club") || hasC("pda") || hasC("builder")
    || hasC("sapper") || hasC("lunchbox") || hasC("jar") || hasC("buffitem");
  if (noClipWeapon) return p;

  // Exact item-def overrides for reskins & unlockables (TF2 66.67Hz timings)
  if (itemDefIdx == 228 || itemDefIdx == 1085) { p = {3, true, 53, 61, 53}; } // Black Box
  else if (itemDefIdx == 414) { p = {5, true, 53, 61, 53}; } // Liberty Launcher
  else if (itemDefIdx == 730) { p = {3, true, 16, 80, 62}; } // Beggar's Bazooka
  else if (itemDefIdx == 45 || itemDefIdx == 1078 || itemDefIdx == 448) { p = {2, false, 21, 95, 0}; } // FaN / Soda Popper
  else if (itemDefIdx == 220) { p = {4, false, 24, 100, 0}; } // Shortstop
  else if (itemDefIdx == 772) { p = {4, true, 42, 47, 33}; } // Baby Face's Blaster
  else if (itemDefIdx == 1103) { p = {4, true, 42, 47, 33}; } // Back Scatter
  else if (itemDefIdx == 449) { p = {5, false, 10, 69, 0}; } // Winger
  else if (itemDefIdx == 773) { p = {9, false, 9, 69, 0}; } // Pretty Boy's Pocket Pistol
  else if (itemDefIdx == 160 || itemDefIdx == 294 || itemDefIdx == 30666) { p = {12, false, 10, 69, 0}; } // Lugermorph / C.A.P.P.E.R
  else if (itemDefIdx == 308) { p = {3, true, 40, 83, 40}; } // Loch-n-Load
  else if (itemDefIdx == 1150) { p = {4, true, 40, 73, 45}; } // Quickiebomb Launcher
  else if (itemDefIdx == 425) { p = {8, true, 35, 67, 33}; } // Family Business
  else if (itemDefIdx == 141 || itemDefIdx == 1004) { p = {3, true, 42, 67, 33}; } // Frontier Justice
  else if (itemDefIdx == 415 || itemDefIdx == 997) { p = {4, true, 42, 67, 33}; } // Reserve Shooter / Rescue Ranger
  else if (itemDefIdx == 305 || itemDefIdx == 1079) { p = {1, false, 16, 100, 0}; } // Crusader's Crossbow
  else if (itemDefIdx == 751) { p = {20, false, 9, 73, 0}; } // Cleaner's Carbine
  else if (hasW("blackbox")) { p = {3, true, 53, 61, 53}; }
  else if (hasW("rocket") || hasW("directhit") || hasW("direct_hit") || hasW("original")
      || hasW("airstrike") || hasW("cow_mangler") || hasW("cowmangler") || hasC("rocketlauncher")) { p = {4, true, 53, 61, 53}; }
  else if (hasW("liberty_launcher")) { p = {5, true, 53, 61, 53}; }
  else if (hasW("bazooka") || hasW("beggar") || hasW("dumpster")) { p = {3, true, 16, 80, 62}; }
  else if (hasW("force_a_nature") || hasW("soda_popper") || hasW("double_barrel") || hasC("sodapopper")) { p = {2, false, 21, 95, 0}; }
  else if (hasW("shortstop") || hasC("pep_brawler")) { p = {4, false, 24, 100, 0}; }
  else if (hasW("scattergun") || hasW("babyface") || hasW("back_scatter") || hasC("scattergun")) { p = {6, true, 42, 47, 33}; }
  else if (hasW("family_business")) { p = {8, true, 35, 67, 33}; }
  else if (hasW("frontier_justice")) { p = {3, true, 42, 67, 33}; }
  else if (hasW("reserve_shooter") || hasW("rescue_ranger")) { p = {4, true, 42, 67, 33}; }
  else if (hasW("shotgun") || hasW("panic_attack") || hasC("shotgun")) { p = {6, true, 42, 67, 33}; }
  else if (hasW("winger")) { p = {5, false, 10, 69, 0}; }
  else if (hasW("pocket_pistol")) { p = {9, false, 9, 69, 0}; }
  else if (hasW("pistol") || hasW("lugermorph") || hasW("ttg_max_gun") || hasW("capper") || hasC("pistol")) { p = {12, false, 10, 69, 0}; }
  else if (hasW("loch_n_load") || hasW("lochnload")) { p = {3, true, 40, 83, 40}; }
  else if (hasW("grenade") || hasW("iron_bomber") || hasW("loose_cannon") || hasW("demo_cannon") || hasC("grenadelauncher")) { p = {4, true, 40, 83, 40}; }
  else if (hasW("quickiebomb")) { p = {4, true, 40, 73, 45}; }
  else if (hasW("sticky") || hasW("stickybomb") || hasC("pipebomblauncher")) { p = {8, true, 40, 73, 45}; }
  else if (hasW("syringegun") || hasW("syringe") || hasW("blutsauger") || hasW("overdose") || hasC("syringegun")) { p = {40, false, 7, 87, 0}; }
  else if (hasW("crossbow") || hasW("crusader") || hasW("flare") || hasW("detonator") || hasW("scorch_shot") || hasC("crossbow") || hasC("flaregun")) { p = {1, false, 16, 100, 0}; }
  else if (hasW("smg") || hasW("carbine") || hasC("smg")) { p = {25, false, 7, 73, 0}; }
  else if (hasW("revolver") || hasW("ambassador") || hasW("letranger") || hasW("enforcer") || hasW("diamondback") || hasW("ttg_sam_gun") || hasC("revolver")) { p = {6, false, 33, 75, 0}; }
  else if (hasW("bison") || hasW("pomson") || hasC("raygun")) { p = {4, true, 53, 61, 53}; }
  return p;
}

// POV-only fallback weapon clip & auto-reload state machine.
// Uses real CTEPlayerAnimEvent + CTEFireBullets + projectileSpawn events whenever
// present, and smoothly falls back to TF2 cl_autoreload timing when unreliable
// reload temp-entities are dropped in POV demos for non-recorder players.
inline PovWeaponSimResult simulatePovWeaponFallback(
    const PovWeaponProfile& profile,
    const std::vector<PovClipSimEvent>& simEvents,
    std::int32_t evalTick,
    double subAlpha) {
  PovWeaponSimResult out{};
  if (profile.maxClip <= 0) return out;

  int clip = profile.maxClip;
  bool reloading = false;
  bool firstShellPending = true;
  std::int32_t reloadStartTick = -1;
  std::int32_t nextShellTick = -1;
  std::int32_t lastFireTick = -100000;
  std::int32_t lastRealReloadEvTick = -100000;
  std::int32_t reloadEndStartTick = -1;
  constexpr std::int32_t kReloadEndTicks = 18;

  const std::int32_t autoStartDelay = profile.shellReload
    ? profile.fireIntervalTicks
    : (profile.fireIntervalTicks + 16);

  auto advanceUntil = [&](std::int32_t targetTick) {
    if (clip >= profile.maxClip) {
      reloading = false;
      return;
    }
    if (!reloading && lastFireTick > -10000) {
      const std::int32_t triggerTick = lastFireTick + autoStartDelay;
      if (targetTick >= triggerTick) {
        reloading = true;
        firstShellPending = true;
        reloadStartTick = triggerTick;
        nextShellTick = triggerTick + profile.reloadFirstTicks;
        reloadEndStartTick = -1;
      }
    }
    if (!reloading) return;
    if (profile.shellReload) {
      while (reloading && clip < profile.maxClip && targetTick >= nextShellTick) {
        ++clip;
        firstShellPending = false;
        reloadStartTick = nextShellTick;
        if (clip >= profile.maxClip) {
          reloading = false;
          reloadEndStartTick = nextShellTick;
        } else {
          nextShellTick += (std::max<std::int32_t>)(12, profile.reloadConsecTicks);
        }
      }
    } else {
      if (targetTick >= nextShellTick) {
        clip = profile.maxClip;
        reloading = false;
        reloadEndStartTick = -1;
      }
    }
  };

  for (const auto& se : simEvents) {
    if (se.tick > evalTick) break;
    advanceUntil(se.tick);
    if (se.kind == 1 || se.kind == 5) {
      reloading = false;
      reloadEndStartTick = -1;
      lastFireTick = se.tick;
      if (clip > 0) --clip;
    } else if (se.kind == 3) {
      lastRealReloadEvTick = se.tick;
      if (clip < profile.maxClip && !reloading) {
        reloading = true;
        firstShellPending = true;
        reloadStartTick = se.tick;
        nextShellTick = se.tick + profile.reloadFirstTicks;
        reloadEndStartTick = -1;
      }
    } else if (se.kind == 2) {
      if (profile.shellReload) {
        if (se.tick - lastRealReloadEvTick > 4 && clip < profile.maxClip) {
          if (!reloading || (se.tick - reloadStartTick) >= 12) {
            ++clip;
          }
        }
        lastRealReloadEvTick = se.tick;
        if (clip < profile.maxClip) {
          reloading = true;
          firstShellPending = false;
          reloadStartTick = se.tick;
          nextShellTick = se.tick + (std::max<std::int32_t>)(12, profile.reloadConsecTicks);
          reloadEndStartTick = -1;
        } else {
          reloading = false;
          reloadEndStartTick = se.tick;
        }
      }
    } else if (se.kind == 4) {
      lastRealReloadEvTick = se.tick;
      if (!profile.shellReload && reloading) {
        clip = profile.maxClip;
      }
      reloading = false;
      reloadEndStartTick = se.tick;
    }
  }

  advanceUntil(evalTick);
  out.estClip = (std::clamp)(clip, 0, profile.maxClip);

  const double nowTick = static_cast<double>(evalTick) + std::clamp(subAlpha, 0.0, 1.0);
  if (reloading && reloadStartTick >= 0 && nextShellTick > reloadStartTick) {
    const double span = static_cast<double>(nextShellTick - reloadStartTick);
    const double elapsed = (std::max)(0.0, nowTick - static_cast<double>(reloadStartTick));
    out.hasFallbackAction = true;
    out.fallbackAction = (!profile.shellReload || firstShellPending)
      ? ViewModelActionKind::ReloadStart
      : ViewModelActionKind::ReloadLoop;
    out.fallbackCycle = static_cast<float>(std::clamp(elapsed / span, 0.0, 1.0));
    out.fallbackActionStartTick = reloadStartTick;
  } else if (profile.shellReload && reloadEndStartTick >= 0
      && nowTick >= static_cast<double>(reloadEndStartTick)
      && nowTick < static_cast<double>(reloadEndStartTick + kReloadEndTicks)) {
    const double elapsed = nowTick - static_cast<double>(reloadEndStartTick);
    out.hasFallbackAction = true;
    out.fallbackAction = ViewModelActionKind::ReloadEnd;
    out.fallbackCycle = static_cast<float>(std::clamp(elapsed / static_cast<double>(kReloadEndTicks), 0.0, 1.0));
    out.fallbackActionStartTick = reloadEndStartTick;
  }
  return out;
}

} // namespace tf2::native
