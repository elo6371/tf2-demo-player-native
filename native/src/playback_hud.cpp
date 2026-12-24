#include "playback_hud.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>

namespace tf2::native {
namespace {

const EntityPropertyValue* findNamed(const EntityState& state, const char* key) {
  const std::string token = key;
  const EntityPropertyValue* best = nullptr;
  bool bestIsExact = false;
  for (const auto& entry : state.properties) {
    const bool isExact = (entry.first == token);
    const bool isDotted = !isExact && entry.first.size() > token.size()
      && entry.first[entry.first.size() - token.size() - 1] == '.'
      && entry.first.compare(entry.first.size() - token.size(), token.size(), token) == 0;
    if (!isExact && !isDotted) continue;
    if (!best
        || entry.second.lastWriteTick > best->lastWriteTick
        || (entry.second.lastWriteTick == best->lastWriteTick && isExact && !bestIsExact)) {
      best = &entry.second;
      bestIsExact = isExact;
    }
  }
  return best;
}

bool readIntProperty(const EntityState& state, const char* key, std::int32_t& out) {
  const EntityPropertyValue* value = findNamed(state, key);
  if (!value || value->type != SendPropType::Int) return false;
  if (value->intValue < static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::min())
      || value->intValue > static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::max())) return false;
  out = static_cast<std::int32_t>(value->intValue);
  return true;
}

} // namespace

std::unordered_map<std::int32_t, MedigunUberEntry> buildMedigunUberMap(
    const std::vector<EntityState>& states,
    const std::vector<std::uint8_t>* medigunClassMask) {
  std::unordered_map<std::int32_t, MedigunUberEntry> out;
  constexpr std::uint32_t kEntityHandleIndexMask = 0x7ffu;
  for (std::size_t idx = 1; idx < states.size(); ++idx) {
    const auto& ent = states[idx];
    if (ent.classId < 0) continue;
    if (medigunClassMask && !medigunClassMask->empty()) {
      const auto cid = static_cast<std::size_t>(ent.classId);
      if (cid >= medigunClassMask->size() || (*medigunClassMask)[cid] == 0u) continue;
    }
    const EntityPropertyValue* charge = findNamed(ent, "m_flChargeLevel");
    if (!charge || charge->type != SendPropType::Float || !std::isfinite(charge->x)) continue;
    std::int32_t ownerHandle = -1;
    std::int32_t ownerEnt = -1;
    if (readIntProperty(ent, "m_hOwnerEntity", ownerHandle) && ownerHandle >= 0) {
      ownerEnt = static_cast<std::int32_t>(static_cast<std::uint32_t>(ownerHandle) & kEntityHandleIndexMask);
    } else if (readIntProperty(ent, "m_hOwner", ownerHandle) && ownerHandle >= 0) {
      ownerEnt = static_cast<std::int32_t>(static_cast<std::uint32_t>(ownerHandle) & kEntityHandleIndexMask);
    }
    if (ownerEnt <= 0) continue;
    MedigunUberEntry entry;
    entry.charge = charge->x;
    std::int32_t rel = 0;
    if (readIntProperty(ent, "m_bChargeRelease", rel)) entry.active = rel != 0;
    std::int32_t defIdx = -1;
    if (readIntProperty(ent, "m_iItemDefinitionIndex", defIdx)) {
      if (defIdx == 35) entry.medigunKind = 1;       // Kritzkrieg
      else if (defIdx == 411) entry.medigunKind = 2; // Quick-Fix
      else if (defIdx == 998) entry.medigunKind = 3; // Vaccinator
    }
    out[ownerEnt] = entry;
  }
  return out;
}

PlaybackHudState readPlaybackHud(const std::vector<EntityState>& states, std::int32_t viewEntity) {
  PlaybackHudState hud;
  if (viewEntity < 0 || static_cast<std::size_t>(viewEntity) >= states.size()) return hud;
  const EntityState& state = states[static_cast<std::size_t>(viewEntity)];
  hud.healthKnown = readIntProperty(state, "m_iHealth", hud.health);
  hud.teamKnown = readIntProperty(state, "m_iTeamNum", hud.team);
  hud.classKnown = readIntProperty(state, "m_iClass", hud.playerClass);
  std::int32_t activeWeapon = -1;
  if (readIntProperty(state, "m_hActiveWeapon", activeWeapon)) {
    constexpr std::uint32_t kEntityHandleIndexMask = 0x7ffu;
    const auto weaponIndex = static_cast<std::uint32_t>(activeWeapon) & kEntityHandleIndexMask;
    if (activeWeapon >= 0 && weaponIndex > 0u && weaponIndex < kEntityHandleIndexMask
        && weaponIndex < states.size() && states[weaponIndex].classId >= 0) {
      const auto& weapon = states[weaponIndex];
      hud.clipKnown = readIntProperty(weapon, "m_iClip1", hud.clip) && hud.clip >= 0 && hud.clip < 255;
      std::int32_t ammoType = -1;
      if (readIntProperty(weapon, "m_iPrimaryAmmoType", ammoType) && ammoType > 0 && ammoType < 32) {
        const auto* ammo = findNamed(state, "m_iAmmo");
        const std::string digits = std::to_string(ammoType);
        const std::string element = "m_iAmmo." + std::string(3u - digits.size(), '0') + digits;
        const auto* dottedAmmo = findNamed(state, element.c_str());
        bool useArray = false;
        std::int32_t arrayVal = 0;
        std::int32_t arrayTick = -1;
        if (ammo && static_cast<std::size_t>(ammoType) < ammo->arrayElements().size()) {
          const auto& count = ammo->arrayElements()[static_cast<std::size_t>(ammoType)];
          if (count.type == SendPropType::Int && count.intValue >= 0 && count.intValue <= INT32_MAX) {
            useArray = true;
            arrayVal = static_cast<std::int32_t>(count.intValue);
            arrayTick = std::max(ammo->lastWriteTick, count.lastWriteTick);
          }
        }
        const bool dottedValid = dottedAmmo && dottedAmmo->type == SendPropType::Int
          && dottedAmmo->intValue >= 0 && dottedAmmo->intValue <= INT32_MAX;
        // Prefer whichever representation received the newer delta write so a stale baseline
        // m_iAmmo array cannot mask newer flat m_iAmmo.00X updates (or vice versa).
        if (dottedValid && (!useArray || dottedAmmo->lastWriteTick > arrayTick)) {
          hud.reserveAmmoKnown = true;
          hud.reserveAmmo = static_cast<std::int32_t>(dottedAmmo->intValue);
        } else if (useArray) {
          hud.reserveAmmoKnown = true;
          hud.reserveAmmo = arrayVal;
        }
      }
    }
  } else {
    hud.clipKnown = readIntProperty(state, "m_iClip1", hud.clip) && hud.clip >= 0 && hud.clip < 255;
  }
  // Engineer (TF_CLASS_ENGINEER = 9) holding Wrench / PDA / Toolbox has no weapon clip or primary ammo type:
  // surface Metal (TF_AMMO_METAL = index 3) as reserve ammo so HUD shows live metal count.
  if (hud.classKnown && hud.playerClass == 9 && !hud.clipKnown && !hud.reserveAmmoKnown) {
    constexpr std::size_t kEngineerMetalAmmoIndex = 3u;
    const auto* ammo = findNamed(state, "m_iAmmo");
    const auto* dottedMetal = findNamed(state, "m_iAmmo.003");
    bool useArray = false;
    std::int32_t arrayVal = 0;
    std::int32_t arrayTick = -1;
    if (ammo && kEngineerMetalAmmoIndex < ammo->arrayElements().size()) {
      const auto& count = ammo->arrayElements()[kEngineerMetalAmmoIndex];
      if (count.type == SendPropType::Int && count.intValue >= 0 && count.intValue <= INT32_MAX) {
        useArray = true;
        arrayVal = static_cast<std::int32_t>(count.intValue);
        arrayTick = std::max(ammo->lastWriteTick, count.lastWriteTick);
      }
    }
    const bool dottedValid = dottedMetal && dottedMetal->type == SendPropType::Int
      && dottedMetal->intValue >= 0 && dottedMetal->intValue <= INT32_MAX;
    if (dottedValid && (!useArray || dottedMetal->lastWriteTick > arrayTick)) {
      hud.reserveAmmoKnown = true;
      hud.reserveAmmo = static_cast<std::int32_t>(dottedMetal->intValue);
    } else if (useArray) {
      hud.reserveAmmoKnown = true;
      hud.reserveAmmo = arrayVal;
    }
  }
  if (const EntityPropertyValue* charge = findNamed(state, "m_flChargeLevel")) {
    if (charge->type == SendPropType::Float && std::isfinite(charge->x)) {
      hud.uberKnown = true;
      hud.uberCharge = charge->x;
      std::int32_t rel = 0;
      if (readIntProperty(state, "m_bChargeRelease", rel)) hud.uberActive = rel != 0;
    }
  }
  if (!hud.uberKnown) {
    constexpr std::uint32_t kEntityHandleIndexMask = 0x7ffu;
    const auto ownerTarget = static_cast<std::uint32_t>(viewEntity);
    for (std::size_t idx = 1; idx < states.size(); ++idx) {
      const auto& ent = states[idx];
      if (ent.classId < 0) continue;
      const EntityPropertyValue* charge = findNamed(ent, "m_flChargeLevel");
      if (!charge || charge->type != SendPropType::Float || !std::isfinite(charge->x)) continue;
      std::int32_t ownerHandle = -1;
      bool owned = false;
      if (readIntProperty(ent, "m_hOwnerEntity", ownerHandle) && ownerHandle >= 0
          && (static_cast<std::uint32_t>(ownerHandle) & kEntityHandleIndexMask) == ownerTarget) {
        owned = true;
      } else if (readIntProperty(ent, "m_hOwner", ownerHandle) && ownerHandle >= 0
          && (static_cast<std::uint32_t>(ownerHandle) & kEntityHandleIndexMask) == ownerTarget) {
        owned = true;
      }
      if (!owned) continue;
      hud.uberKnown = true;
      hud.uberCharge = charge->x;
      std::int32_t rel = 0;
      if (readIntProperty(ent, "m_bChargeRelease", rel)) hud.uberActive = rel != 0;
      break;
    }
  }
  return hud;
}

static bool timerFlag(const EntityState& state, const char* name) {
  std::int32_t value = 0;
  return readIntProperty(state, name, value) && value != 0;
}

static PlaybackRoundClock readRoundTimerEntity(const EntityState& timer,
    std::int32_t serverTick, double tickRate) {
  if (timerFlag(timer, "m_bIsDisabled")) return {};
  const bool paused = timerFlag(timer, "m_bTimerPaused");
  const bool captureWatch = timerFlag(timer, "m_bStopWatchTimer")
    && timerFlag(timer, "m_bInCaptureWatchState");
  const auto* value = findNamed(timer, captureWatch ? "m_flTotalTime"
    : paused ? "m_flTimeRemaining" : "m_flTimerEndTime");
  if (!value || value->type != SendPropType::Float || !std::isfinite(value->x)) return {};
  double seconds = value->x;
  if (!paused && !captureWatch) {
    if (serverTick < 0 || !(tickRate > 0.0) || !std::isfinite(tickRate)) return {};
    seconds -= static_cast<double>(serverTick) / tickRate;
  }
  return {true, paused, (std::max)(0.0, seconds)};
}

PlaybackRoundClock readPlaybackRoundClock(const std::vector<EntityState>& states,
    const DemoNetworkSummary& summary, std::int32_t serverTick, double tickRate) {
  std::int32_t timerClass = -1;
  std::int32_t objectiveClass = -1;
  for (const auto& schema : summary.serverClassSchemas) {
    if (schema.name == "CTeamRoundTimer") timerClass = schema.id;
    if (schema.name == "CTFObjectiveResource" || schema.name == "CTeamObjectiveResource") {
      objectiveClass = schema.id;
    }
  }
  if (timerClass < 0) return {};
  const EntityState* selected = nullptr;
  if (objectiveClass >= 0) {
    for (const auto& state : states) {
      if (state.classId != objectiveClass) continue;
      std::int32_t index = 0;
      if (!readIntProperty(state, "m_iTimerToShowInHUD", index)) continue;
      if (index <= 0 || static_cast<std::size_t>(index) >= states.size()
          || states[index].classId != timerClass) return {};
      selected = &states[index];
      break;
    }
  }
  if (!selected) {
    for (const auto& state : states) {
      if (state.classId != timerClass || timerFlag(state, "m_bIsDisabled")
          || !timerFlag(state, "m_bShowInHUD")) continue;
      if (selected) return {};
      selected = &state;
    }
  }
  if (!selected) return {};
  return readRoundTimerEntity(*selected, serverTick, tickRate);
}

KothClocks readKothClocks(const std::vector<EntityState>& states,
    const DemoNetworkSummary& summary, std::int32_t serverTick, double tickRate) {
  KothClocks clocks;
  std::int32_t rulesClass = -1;
  std::int32_t timerClass = -1;
  for (const auto& schema : summary.serverClassSchemas) {
    if (schema.name == "CTFGameRulesProxy") rulesClass = schema.id;
    if (schema.name == "CTeamRoundTimer") timerClass = schema.id;
  }
  if (rulesClass < 0 || timerClass < 0) return clocks;
  const EntityState* rules = nullptr;
  for (const auto& state : states) {
    if (state.classId == rulesClass) {
      rules = &state;
      break;
    }
  }
  if (!rules) return clocks;
  const auto readHandleTimer = [&](const char* propName) -> PlaybackRoundClock {
    std::int32_t handle = 0;
    if (!readIntProperty(*rules, propName, handle)) return {};
    // Source EHandle stores the entity slot in the low 11 bits (2047 = null).
    const std::int32_t entIndex = handle & 2047;
    if (entIndex <= 0 || entIndex == 2047
        || static_cast<std::size_t>(entIndex) >= states.size()) {
      return {};
    }
    const auto& target = states[static_cast<std::size_t>(entIndex)];
    if (target.classId != timerClass) return {};
    return readRoundTimerEntity(target, serverTick, tickRate);
  };
  clocks.red = readHandleTimer("m_hRedKothTimer");
  clocks.blu = readHandleTimer("m_hBlueKothTimer");
  return clocks;
}

std::vector<PayloadWatcherState> readPayloadWatchers(const std::vector<EntityState>& states,
    const DemoNetworkSummary& summary, std::int32_t serverTick, double tickRate) {
  std::vector<PayloadWatcherState> watchers;
  std::int32_t watcherClass = -1;
  for (const auto& schema : summary.serverClassSchemas) {
    if (schema.name == "CTeamTrainWatcher") {
      watcherClass = schema.id;
      break;
    }
  }
  if (watcherClass < 0) return watchers;
  const bool validTime = serverTick >= 0 && tickRate > 0.0 && std::isfinite(tickRate);
  const double serverTime = validTime ? static_cast<double>(serverTick) / tickRate : 0.0;
  for (const auto& state : states) {
    if (state.classId != watcherClass) continue;
    if (timerFlag(state, "m_bDisabled")) continue;
    PayloadWatcherState watcher;
    watcher.valid = true;
    std::int32_t teamVal = 0;
    if (readIntProperty(state, "m_iTeamNum", teamVal) && (teamVal == 2 || teamVal == 3)) {
      watcher.team = static_cast<int>(teamVal);
    }
    if (const auto* prog = findNamed(state, "m_flTotalProgress");
        prog && prog->type == SendPropType::Float && std::isfinite(prog->x)) {
      watcher.progress = std::clamp(prog->x, 0.0f, 1.0f);
    }
    std::int32_t speedVal = 0;
    if (readIntProperty(state, "m_iTrainSpeedLevel", speedVal)) {
      watcher.speedLevel = static_cast<int>(speedVal);
    }
    std::int32_t capVal = 0;
    if (readIntProperty(state, "m_nNumCappers", capVal)) {
      watcher.numCappers = (std::max)(0, static_cast<int>(capVal));
    }
    if (const auto* recede = findNamed(state, "m_flRecedeTime");
        validTime && recede && recede->type == SendPropType::Float
        && std::isfinite(recede->x) && watcher.speedLevel == 0 && watcher.numCappers == 0) {
      const double remaining = static_cast<double>(recede->x) - serverTime;
      if (remaining > 0.0) watcher.recedeSeconds = remaining;
    }
    watchers.push_back(watcher);
  }
  return watchers;
}

} // namespace tf2::native
