#include "demo_match_timeline.h"
#include "entity_snapshot_replay.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <limits>
#include <map>
#include <sstream>
#include <utility>

namespace tf2::native {
namespace {

// Same cap and the same reason as the A2 detector: a long recording must not turn
// a reading into megabytes of trace. The header reports how many were left out.
constexpr std::size_t kMaxKillLines = 512;

std::string eventFieldText(const DemoGameEvent& event, const char* name) {
  for (const auto& field : event.fields) if (field.first == name) return field.second;
  return std::string();
}

// Returns -1 for a missing or non-numeric field. The unsigned 32-bit spelling of
// Source's sentinels (4294967295) exceeds the int range and therefore also lands
// on -1, which is the value the caller already treats as "unknown".
std::int32_t eventFieldInt(const DemoGameEvent& event, const char* name) {
  const std::string text = eventFieldText(event, name);
  if (text.empty()) return -1;
  char* end = nullptr;
  const long long value = std::strtoll(text.c_str(), &end, 10);
  if (end == text.c_str() || end == nullptr || *end != '\0' || value < 0 || value > 0x7FFFFFFF) return -1;
  return static_cast<std::int32_t>(value);
}

bool isFeignDeath(const DemoGameEvent& event) {
  constexpr std::int32_t kFeignDeath = 0x20;  // TF_DEATH_FEIGN_DEATH, tf_shareddefs.h
  const auto flags = eventFieldInt(event, "death_flags");
  return flags >= 0 && (flags & kFeignDeath) != 0;
}

// 65535 is Source's "no client": the attacker of a world kill arrives with it.
bool userIdMissing(std::int32_t userId) { return userId < 0 || userId == 65535; }

// The workspace file encodes names the same way (workspace_types.h); a trace line
// has to stay one record even when a player name contains a space or a semicolon.
std::string traceToken(const std::string& text) {
  static const char* hex = "0123456789ABCDEF";
  std::string out;
  out.reserve(text.size());
  for (const char raw : text) {
    const unsigned char byte = static_cast<unsigned char>(raw);
    const bool plain = (byte >= 'A' && byte <= 'Z') || (byte >= 'a' && byte <= 'z')
        || (byte >= '0' && byte <= '9') || byte == '.' || byte == '_' || byte == '~' || byte == '-';
    if (plain) {
      out.push_back(static_cast<char>(byte));
    } else {
      out.push_back('%');
      out.push_back(hex[(byte >> 4) & 0x0F]);
      out.push_back(hex[byte & 0x0F]);
    }
  }
  return out;
}

// Reads one int property by its exact or dotted name, the same rule entity_model.cpp
// and map_overview.cpp use for m_iTeamNum.
bool readEntityInt(const EntityState& state, const char* key, std::int32_t& out) {
  const std::string token = key;
  const EntityPropertyValue* exact = nullptr;
  const EntityPropertyValue* dotted = nullptr;
  for (const auto& entry : state.properties) {
    if (entry.first == token) {
      exact = &entry.second;
    } else if (entry.first.size() > token.size()
        && entry.first[entry.first.size() - token.size() - 1] == '.'
        && entry.first.compare(entry.first.size() - token.size(), token.size(), token) == 0) {
      dotted = &entry.second;
    }
  }
  const EntityPropertyValue* value = exact ? exact : dotted;
  if (!value || value->type != SendPropType::Int) return false;
  if (value->intValue < std::numeric_limits<std::int32_t>::min()
      || value->intValue > std::numeric_limits<std::int32_t>::max()) {
    return false;
  }
  out = static_cast<std::int32_t>(value->intValue);
  return true;
}

// The OWNING round is the last one that started at or before the tick. A tick
// before the first start has no round (the recording joined a match already in
// progress), and that is reported as "outside" rather than folded into round 0.
std::size_t roundIndexForTick(const std::vector<MatchTimelineRound>& rounds, std::int32_t tick) {
  std::size_t found = rounds.size();
  for (std::size_t index = 0; index < rounds.size(); ++index) {
    if (rounds[index].startServerTick > tick) break;
    found = index;
  }
  return found;
}

} // namespace

MatchTimelineReport buildMatchTimeline(const DemoNetworkSummary& summary,
                                       const MotionDetectReport* motion) {
  MatchTimelineReport report;
  if (summary.gameEvents.empty()) return report;
  report.valid = true;
  // Game events carry demo entry ticks. Playback starts at the first data entry.
  report.serverToEntryOffset = (std::max)(0, summary.firstDataEntryTick);
  // userid -> name. The server re-sends a userinfo entry when a player renames, so
  // the last entry for a userid wins: that is the name the scoreboard shows.
  std::map<std::int32_t, std::string> nameByUserid;
  // userid -> entity slot, for the team lookup below. player_death names the attacker
  // by userid only, and the entity table is indexed by slot, so the userinfo table is
  // the bridge (its entityIndex is the slot userinfo was decoded for).
  std::map<std::int32_t, std::int32_t> entityByUserid;
  for (const DemoUserInfoEntry& info : summary.userInfos) {
    const std::int32_t userId = static_cast<std::int32_t>(info.userId);
    entityByUserid[userId] = static_cast<std::int32_t>(info.entityIndex);
    if (info.name.empty()) continue;
    nameByUserid[userId] = info.name;
  }
  for (const DemoUserInfoSample& info : summary.userInfoSamples) {
    const std::int32_t userId = static_cast<std::int32_t>(info.userId);
    if (entityByUserid.find(userId) == entityByUserid.end()) {
      entityByUserid[userId] = static_cast<std::int32_t>(info.entryIndex + 1u);
    }
    if (!info.name.empty() && nameByUserid.find(userId) == nameByUserid.end()) {
      nameByUserid[userId] = info.name;
    }
  }
  for (const DemoGameEvent& ev : summary.gameEvents) {
    if (ev.name == "player_connect" || ev.name == "player_connect_client"
        || ev.name == "player_info" || ev.name == "player_changename") {
      const std::int32_t uid = eventFieldInt(ev, "userid");
      if (uid > 0) {
        const std::string pname = ev.name == "player_changename"
          ? eventFieldText(ev, "newname") : eventFieldText(ev, "name");
        if (!pname.empty()) {
          nameByUserid[uid] = pname;
        }
      }
    }
  }
  report.firstServerTick = summary.gameEvents.front().tick;
  report.lastServerTick = summary.gameEvents.front().tick;
  for (const DemoGameEvent& event : summary.gameEvents) {
    report.firstServerTick = std::min(report.firstServerTick, event.tick);
    report.lastServerTick = std::max(report.lastServerTick, event.tick);
  }
  for (const DemoGameEvent& event : summary.gameEvents) {
    if (event.name == "teamplay_round_start") {
      MatchTimelineRound round;
      round.index = static_cast<std::int32_t>(report.rounds.size());
      round.startServerTick = event.tick;
      report.rounds.push_back(round);
      ++report.roundStarts;

      if (!report.roundSegments.empty() && !report.roundSegments.back().hasWin) {
        report.roundSegments.back().endTick = event.tick;
        report.roundSegments.back().hasWin = true;
      }
      RoundSegment seg;
      seg.startTick = event.tick;
      seg.endTick = event.tick;
      report.roundSegments.push_back(seg);
    } else if (event.name == "teamplay_round_active") {
      if (report.roundSegments.empty() || report.roundSegments.back().hasWin) {
        RoundSegment seg;
        seg.startTick = event.tick;
        seg.endTick = event.tick;
        report.roundSegments.push_back(seg);
      }
    } else if (event.name == "teamplay_round_win") {
      ++report.roundWins;
      std::int32_t team = eventFieldInt(event, "team");
      if (team != 2 && team != 3) team = eventFieldInt(event, "winteam");
      const std::size_t owner = roundIndexForTick(report.rounds, event.tick);
      // The first win of a round wins: a demo can replay the panel event.
      if (owner < report.rounds.size() && report.rounds[owner].winServerTick == 0) {
        report.rounds[owner].winServerTick = event.tick;
        // The winner's team, straight off the event. "team" is what teamplay_round_win
        // carries; the fallback name is only a guard against a decoder that spells it
        // differently, and an unreadable team leaves the stripe grey (never a side).
        if (team == 2 || team == 3) {
          report.rounds[owner].winTeam = team;
          ++report.roundsWithWinTeam;
        }
      }
      if (!report.roundSegments.empty() && !report.roundSegments.back().hasWin) {
        auto& seg = report.roundSegments.back();
        seg.endTick = (std::max)(seg.startTick, event.tick);
        seg.winnerTeam = (team == 2 || team == 3) ? team : 0;
        seg.hasWin = true;
      }
    } else if (event.name == "teamplay_stalemate") {
      const std::size_t owner = roundIndexForTick(report.rounds, event.tick);
      if (owner < report.rounds.size() && report.rounds[owner].winServerTick == 0) {
        report.rounds[owner].winServerTick = event.tick;
        report.rounds[owner].winTeam = 0;
      }
      if (!report.roundSegments.empty() && !report.roundSegments.back().hasWin) {
        auto& seg = report.roundSegments.back();
        seg.endTick = (std::max)(seg.startTick, event.tick);
        seg.winnerTeam = 0;
        seg.hasWin = true;
      }
    } else if (event.name == "teamplay_restart_round") {
      if (!report.roundSegments.empty() && !report.roundSegments.back().hasWin) {
        report.roundSegments.pop_back();
      }
    }
  }
  if (!report.roundSegments.empty() && !report.roundSegments.back().hasWin) {
    auto& seg = report.roundSegments.back();
    seg.endTick = (std::max)(seg.startTick, report.lastServerTick);
    seg.winnerTeam = 0;
  }
  for (std::size_t index = 0; index < report.rounds.size(); ++index) {
    const bool following = index + 1 < report.rounds.size();
    report.rounds[index].endServerTick =
        following ? report.rounds[index + 1].startServerTick : report.lastServerTick;
    report.rounds[index].closed = following;
  }
  report.kills.reserve(summary.gameEvents.size() / 16u + 1u);
  for (const DemoGameEvent& event : summary.gameEvents) {
    if (event.name == "player_death") {
      if (isFeignDeath(event)) continue;
      MatchTimelineKill kill;
      kill.serverTick = event.tick;
      kill.playbackTick = event.tick - report.serverToEntryOffset;
      kill.victimUserid = eventFieldInt(event, "userid");
      kill.victimEntity = eventFieldInt(event, "victim_entindex");
      kill.attackerUserid = eventFieldInt(event, "attacker");
      kill.attackerKnown = !userIdMissing(kill.attackerUserid);
      const auto attackerSlot = entityByUserid.find(kill.attackerUserid);
      if (attackerSlot != entityByUserid.end()) kill.attackerEntity = attackerSlot->second;
      kill.assisterUserid = eventFieldInt(event, "assister");
      kill.assisterKnown = !userIdMissing(kill.assisterUserid);
      kill.weaponRaw = eventFieldText(event, "weapon");
      kill.weapon = eventFieldText(event, "weapon_logclassname");
      if (kill.weapon.empty()) kill.weapon = kill.weaponRaw;
      kill.weaponId = eventFieldInt(event, "weaponid");
      const std::int32_t ck = eventFieldInt(event, "customkill");
      kill.customKill = ck >= 0 ? ck : 0;
      const std::int32_t db = eventFieldInt(event, "damagebits");
      kill.damageBits = db >= 0 ? db : 0;
      const std::int32_t df = eventFieldInt(event, "death_flags");
      kill.deathFlags = df >= 0 ? df : 0;
      kill.silentKill = eventFieldInt(event, "silent_kill") > 0;
      constexpr std::int32_t kDmgCritical = 0x00100000;
      kill.crit = (kill.damageBits & kDmgCritical) != 0
          || kill.customKill == 1 || kill.customKill == 2 || kill.customKill == 51;
      const auto victimName = nameByUserid.find(kill.victimUserid);
      if (victimName != nameByUserid.end()) kill.victimName = victimName->second;
      const auto attackerName = nameByUserid.find(kill.attackerUserid);
      if (attackerName != nameByUserid.end()) kill.attackerName = attackerName->second;
      if (kill.assisterKnown) {
        const auto assisterName = nameByUserid.find(kill.assisterUserid);
        if (assisterName != nameByUserid.end()) kill.assisterName = assisterName->second;
      }
      const std::size_t owner = roundIndexForTick(report.rounds, event.tick);
      if (owner < report.rounds.size()) {
        kill.roundIndex = report.rounds[owner].index;
        ++report.rounds[owner].kills;
      } else {
        ++report.killsOutsideRounds;
      }
      ++report.killCount;
      report.kills.push_back(std::move(kill));
    } else if (event.name == "object_destroyed") {
      MatchTimelineKill obj;
      obj.isObject = true;
      obj.serverTick = event.tick;
      obj.playbackTick = event.tick - report.serverToEntryOffset;
      obj.victimUserid = eventFieldInt(event, "userid");
      const auto ownerSlot = entityByUserid.find(obj.victimUserid);
      if (ownerSlot != entityByUserid.end()) obj.victimEntity = ownerSlot->second;
      obj.attackerUserid = eventFieldInt(event, "attacker");
      obj.attackerKnown = !userIdMissing(obj.attackerUserid);
      const auto attackerSlot = entityByUserid.find(obj.attackerUserid);
      if (attackerSlot != entityByUserid.end()) obj.attackerEntity = attackerSlot->second;
      obj.assisterUserid = eventFieldInt(event, "assister");
      obj.assisterKnown = !userIdMissing(obj.assisterUserid);
      obj.weaponRaw = eventFieldText(event, "weapon");
      obj.weapon = eventFieldText(event, "weapon_logclassname");
      if (obj.weapon.empty()) obj.weapon = obj.weaponRaw;
      obj.objectType = eventFieldInt(event, "objecttype");
      obj.wasBuilding = eventFieldInt(event, "was_building") > 0;
      const char* objLabel = "Building";
      if (obj.objectType == 0) objLabel = "Dispenser";
      else if (obj.objectType == 1) objLabel = "Teleporter";
      else if (obj.objectType == 2) objLabel = "Sentry";
      else if (obj.objectType == 3) objLabel = "Sapper";
      const auto ownerName = nameByUserid.find(obj.victimUserid);
      obj.victimName = (ownerName != nameByUserid.end() && !ownerName->second.empty())
          ? (std::string(objLabel) + " (" + ownerName->second + ")")
          : std::string(objLabel);
      const auto attackerName = nameByUserid.find(obj.attackerUserid);
      if (attackerName != nameByUserid.end()) obj.attackerName = attackerName->second;
      if (obj.assisterKnown) {
        const auto assisterName = nameByUserid.find(obj.assisterUserid);
        if (assisterName != nameByUserid.end()) obj.assisterName = assisterName->second;
      }
      const std::size_t owner = roundIndexForTick(report.rounds, event.tick);
      if (owner < report.rounds.size()) obj.roundIndex = report.rounds[owner].index;
      ++report.objectKillCount;
      report.objectKills.push_back(std::move(obj));
    }
  }
  // Team colouring: the timeline draws RED kills above the midline and BLU below, and
  // player_death carries no team, so it is read from the demo's own entity table at the
  // kill's server tick. The query is per distinct tick (a kill wave lands on one tick)
  // and at-or-before, so a stale checkpoint still answers the team: a player does not
  // change team between two kills 100 ticks apart. A recording that does not carry the
  // killer's entity leaves attackerTeam at -1 rather than guessing a side.
  constexpr std::size_t kMaxTeamQueries = 2048;
  EntitySnapshotReplay teamSnapshot;
  std::int32_t teamQueryTick = std::numeric_limits<std::int32_t>::min();
  bool teamStatesValid = false;
  const bool useRecordedTeamHistory = !summary.playerTeamClassHistory.empty();
  const auto readRecordedPlayer = [&](std::int32_t userId, std::int32_t snapshotTick,
      std::int32_t& team, std::int32_t& playerClass) {
    const auto slot = entityByUserid.find(userId);
    if (slot == entityByUserid.end() || slot->second < 0) return;
    const auto hist = summary.playerTeamClassHistory.find(static_cast<std::uint16_t>(slot->second));
    if (hist == summary.playerTeamClassHistory.end() || hist->second.empty()) return;
    const auto& rows = hist->second;
    const auto after = std::upper_bound(rows.begin(), rows.end(), snapshotTick,
        [](std::int32_t target, const DemoNetworkSummary::PlayerTeamClassSample& row) {
          return target < row.tick;
        });
    if (after == rows.begin()) return;
    const auto& row = *std::prev(after);
    if (row.team > 0) team = row.team;
    if (row.playerClass >= 1 && row.playerClass <= 9) playerClass = row.playerClass;
  };
  const auto resolveKillList = [&](std::vector<MatchTimelineKill>& list, bool countKillsWithTeam) {
    for (MatchTimelineKill& kill : list) {
      std::int32_t snapshotTick = kill.serverTick;
      if (!summary.packetServerTicks.empty()) {
        const auto playbackTick = kill.playbackTick;
        if (playbackTick < 0 || static_cast<std::size_t>(playbackTick) >= summary.packetServerTicks.size()
            || static_cast<std::size_t>(playbackTick) >= summary.packetServerTickKnown.size()
            || !summary.packetServerTickKnown[playbackTick]) continue;
        snapshotTick = summary.packetServerTicks[playbackTick];
      }
      if (useRecordedTeamHistory) {
        if (teamQueryTick != snapshotTick) {
          teamQueryTick = snapshotTick;
          ++report.teamResolveQueries;
        }
        if (kill.attackerKnown) {
          readRecordedPlayer(kill.attackerUserid, snapshotTick, kill.attackerTeam, kill.attackerClass);
          if (countKillsWithTeam && kill.attackerTeam > 0) ++report.killsWithTeam;
        }
        if (kill.assisterKnown) {
          std::int32_t dummyClass = -1;
          readRecordedPlayer(kill.assisterUserid, snapshotTick, kill.assisterTeam, dummyClass);
        }
        readRecordedPlayer(kill.victimUserid, snapshotTick, kill.victimTeam, kill.victimClass);
        continue;
      }
      if (teamQueryTick != snapshotTick) {
        teamQueryTick = snapshotTick;
        teamStatesValid = false;
        if (report.teamResolveQueries >= kMaxTeamQueries) continue;
        const EntitySnapshotQueryStatus status =
            teamSnapshot.read(summary, snapshotTick);
        ++report.teamResolveQueries;
        teamStatesValid = status == EntitySnapshotQueryStatus::Available
            || status == EntitySnapshotQueryStatus::Checkpoint;
        if (!teamStatesValid) teamSnapshot.clear();
      }
      if (!teamStatesValid) continue;
      const auto& teamStates = teamSnapshot.states();
      const auto readPlayer = [&](std::int32_t userId, std::int32_t& team,
                                  std::int32_t& playerClass, std::int32_t& condOut) {
        const auto slot = entityByUserid.find(userId);
        if (slot == entityByUserid.end() || slot->second < 0
            || static_cast<std::size_t>(slot->second) >= teamStates.size()) return;
        const auto& state = teamStates[slot->second];
        std::int32_t value = -1;
        if (readEntityInt(state, "m_iTeamNum", value) && value > 0) team = value;
        if (readEntityInt(state, "m_iClass", value) && value >= 1 && value <= 9) playerClass = value;
        if (readEntityInt(state, "m_nPlayerCond", value) && value >= 0) condOut = value;
      };
      std::int32_t attackerCond = 0;
      std::int32_t victimCond = 0;
      std::int32_t assisterCond = 0;
      if (kill.attackerKnown) {
        readPlayer(kill.attackerUserid, kill.attackerTeam, kill.attackerClass, attackerCond);
        if (countKillsWithTeam && kill.attackerTeam > 0) ++report.killsWithTeam;
      }
      if (kill.assisterKnown) {
        std::int32_t dummyClass = -1;
        readPlayer(kill.assisterUserid, kill.assisterTeam, dummyClass, assisterCond);
      }
      readPlayer(kill.victimUserid, kill.victimTeam, kill.victimClass, victimCond);
      constexpr std::int32_t kCondOffenseBuff = 1 << 16;
      constexpr std::int32_t kCondUrine = 1 << 24;
      constexpr std::int32_t kCondMarkedForDeath = 1 << 30;
      if (!kill.crit && ((attackerCond & kCondOffenseBuff) != 0 ||
          (victimCond & (kCondUrine | kCondMarkedForDeath)) != 0)) {
        kill.miniCrit = true;
      }
    }
  };
  resolveKillList(report.kills, true);
  resolveKillList(report.objectKills, false);
  if (motion != nullptr) {
    std::size_t nonHighlightCount = 0;
    for (const MotionAnomaly& anomaly : motion->anomalies) {
      if (!isHighlightAnomalyKind(anomaly.kind)) ++nonHighlightCount;
    }
    report.anomalyCount = nonHighlightCount;
    report.hintCount = motion->hints.size();
    for (const MotionAnomaly& anomaly : motion->anomalies) {
      if (isHighlightAnomalyKind(anomaly.kind)) continue;
      const std::size_t owner = roundIndexForTick(report.rounds, anomaly.startTick);
      if (owner >= report.rounds.size()) {
        ++report.anomaliesOutsideRounds;
      } else if (anomaly.kind == MotionAnomalyKind::Stall) {
        ++report.rounds[owner].stalls;
      } else if (anomaly.kind == MotionAnomalyKind::Teleport) {
        ++report.rounds[owner].teleports;
      }
    }
    // A sharp turn is a HINT (A2 shipped it as one) and each hint carries its own
    // tick, which the aggregate sharpTurns counter does not.
    for (const MotionAnomaly& hint : motion->hints) {
      const std::size_t owner = roundIndexForTick(report.rounds, hint.startTick);
      if (owner >= report.rounds.size()) {
        ++report.hintsOutsideRounds;
      } else {
        ++report.rounds[owner].sharpTurns;
      }
    }
  }
  return report;
}

namespace {

std::string toLowerAscii(std::string text) {
  for (char& ch : text) {
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }
  return text;
}

bool containsAscii(const std::string& hay, const char* needle) {
  return hay.find(needle) != std::string::npos;
}

// [S] game/shared/tf/tf_shareddefs.cpp:599-708 (g_aWeaponNames / TF_WEAPON_*).
DemoWeaponAimRule makeRule(bool tracked, DemoWeaponAimKind kind, bool hs, bool heals,
                           const std::string& key, const std::string& display) {
  return {tracked, kind, hs, heals, key, display};
}

} // namespace

DemoWeaponAimRule classifyWeaponAim(const std::string& weaponName,
                                    std::int32_t weaponId,
                                    std::int32_t itemDefIndex) {
  const std::string low = toLowerAscii(weaponName);
  // Item definition overrides for shared server weapon classes
  if (itemDefIndex == 997 || low == "rescue_ranger" || low == "tf_projectile_building_repair_bolt"
      || low == "ctfshotgun_buildingrescue" || weaponId == 89) {
    return makeRule(true, DemoWeaponAimKind::Projectile, false, false, "rescue_ranger", "Rescue Ranger");
  }
  if (itemDefIndex == 127 || low == "rocketlauncher_directhit" || low == "ctfrocketlauncher_directhit"
      || weaponId == 65) {
    return makeRule(true, DemoWeaponAimKind::Projectile, false, false, "rocketlauncher", "Rocket Launcher");
  }
  if (itemDefIndex == 45 || itemDefIndex == 1078 || low == "force_a_nature" || low == "ctfforceanature") {
    return makeRule(true, DemoWeaponAimKind::Hitscan, false, false, "scattergun", "Force-A-Nature");
  }
  if (itemDefIndex == 220 || low == "shortstop" || low == "ctfshortstop" || weaponId == 71) {
    return makeRule(true, DemoWeaponAimKind::Hitscan, false, false, "scattergun", "Shortstop");
  }
  if (itemDefIndex == 448 || low == "soda_popper" || low == "ctfsodapopper" || weaponId == 76) {
    return makeRule(true, DemoWeaponAimKind::Hitscan, false, false, "scattergun", "Soda Popper");
  }
  if (itemDefIndex == 772 || low == "pep_brawlerblaster" || low == "ctfpbrawlerblaster"
      || low == "ctfpepbrawlerblaster" || weaponId == 85) {
    return makeRule(true, DemoWeaponAimKind::Hitscan, false, false, "scattergun", "Baby Face's Blaster");
  }

  // Explicit non-aim / excluded weapons (T10.1)
  if (containsAscii(low, "flamethrower") || containsAscii(low, "degreaser")
      || containsAscii(low, "medigun") || containsAscii(low, "minigun")
      || containsAscii(low, "sentry") || containsAscii(low, "dispenser")
      || containsAscii(low, "teleporter") || containsAscii(low, "sapper")
      || containsAscii(low, "builder") || containsAscii(low, "jar")
      || containsAscii(low, "milk") || containsAscii(low, "buff")
      || containsAscii(low, "lunchbox") || containsAscii(low, "sandvich")
      || containsAscii(low, "bat") || containsAscii(low, "shovel")
      || containsAscii(low, "fireaxe") || containsAscii(low, "bottle")
      || containsAscii(low, "fists") || containsAscii(low, "wrench")
      || containsAscii(low, "bonesaw") || containsAscii(low, "kukri")
      || containsAscii(low, "club") || containsAscii(low, "knife")
      || containsAscii(low, "sword") || containsAscii(low, "ubersaw")
      || containsAscii(low, "market_gardener") || containsAscii(low, "eyelander")
      || containsAscii(low, "powerjack") || containsAscii(low, "escape_plan")
      || containsAscii(low, "stickbomb") || containsAscii(low, "syringegun")
      || low == "world" || low == "player") {
    return makeRule(false, DemoWeaponAimKind::Excluded, false, false, low, weaponName);
  }
  if (weaponId == 1 || weaponId == 2 || weaponId == 3 || weaponId == 4 || weaponId == 5
      || weaponId == 6 || weaponId == 7 || weaponId == 8 || weaponId == 9 || weaponId == 10
      || weaponId == 11 || weaponId == 18 || weaponId == 20 || weaponId == 25
      || weaponId == 45 || weaponId == 49 || weaponId == 50 || weaponId == 51 || weaponId == 52
      || weaponId == 53 || weaponId == 54 || weaponId == 55 || weaponId == 56 || weaponId == 59
      || weaponId == 60 || weaponId == 62 || weaponId == 64 || weaponId == 70 || weaponId == 72
      || weaponId == 74 || weaponId == 82) {
    return makeRule(false, DemoWeaponAimKind::Excluded, false, false, low, weaponName);
  }

  // Hitscan whitelist
  if (low == "ctfscattergun" || low == "scattergun" || low == "back_scatter" || weaponId == 16) {
    return makeRule(true, DemoWeaponAimKind::Hitscan, false, false, "scattergun", "Scattergun");
  }
  if (low == "ctfpistol" || low == "ctfpistol_scout" || low == "ctfpistol_scoutprimary"
      || low == "ctfwinger" || low == "pistol" || low == "pistol_scout" || low == "winger"
      || low == "pep_pistol" || weaponId == 41 || weaponId == 42 || weaponId == 75) {
    return makeRule(true, DemoWeaponAimKind::Hitscan, false, false, "pistol", "Pistol");
  }
  if (low == "ctfshotgun" || low == "ctfshotgun_soldier" || low == "ctfshotgun_pyro"
      || low == "ctfshotgun_hwg" || low == "ctfshotgun_revenge" || low == "shotgun_primary"
      || low == "shotgun_soldier" || low == "shotgun_hwg" || low == "shotgun_pyro"
      || low == "panic_attack" || low == "frontier_justice" || low == "widowmaker"
      || low == "reserve_shooter" || low == "family_business"
      || weaponId == 12 || weaponId == 13 || weaponId == 14 || weaponId == 15 || weaponId == 69) {
    return makeRule(true, DemoWeaponAimKind::Hitscan, false, false, "shotgun", "Shotgun");
  }
  if (low == "ctfsniperrifle" || low == "ctfsniperrifledecap" || low == "ctfsniperrifleclassic"
      || low == "sniperrifle" || low == "bazaar_bargain" || low == "machina"
      || low == "the_classic" || low == "sydney_sleeper" || low == "pro_rifle"
      || low == "awper_hand" || weaponId == 17 || weaponId == 77 || weaponId == 99) {
    return makeRule(true, DemoWeaponAimKind::Hitscan, true, false, "sniperrifle", "Sniper Rifle");
  }
  if (low == "ctfsmg" || low == "ctfchargedsmg" || low == "smg" || low == "charged_smg"
      || weaponId == 19 || weaponId == 102 || weaponId == 103) {
    return makeRule(true, DemoWeaponAimKind::Hitscan, false, false, "smg", "SMG");
  }
  if (low == "ctfrevolver" || low == "revolver" || low == "ambassador"
      || low == "diamondback" || low == "letranger" || low == "enforcer" || weaponId == 43) {
    return makeRule(true, DemoWeaponAimKind::Hitscan, false, false, "revolver", "Revolver");
  }

  // Direct-hit projectile whitelist
  if (low == "ctfrocketlauncher" || low == "ctfrocketlauncher_airstrike"
      || low == "ctfprojectile_rocket" || low == "tf_projectile_rocket"
      || low == "rocketlauncher" || low == "blackbox" || low == "quake_rl"
      || low == "liberty_launcher" || low == "air_strike" || low == "beggars_bazooka"
      || low == "dumpster_device" || low == "cow_mangler" || low == "particle_cannon"
      || low == "ctfparticlecannon" || weaponId == 22) {
    return makeRule(true, DemoWeaponAimKind::Projectile, false, false, "rocketlauncher", "Rocket Launcher");
  }
  if (low == "ctfgrenadelauncher" || low == "ctfcannon" || low == "ctfprojectile_pipe"
      || low == "tf_projectile_pipe" || low == "grenadelauncher" || low == "iron_bomber"
      || low == "loch_n_load" || low == "loose_cannon" || weaponId == 23 || weaponId == 90) {
    return makeRule(true, DemoWeaponAimKind::Projectile, false, false, "grenadelauncher", "Grenade Launcher");
  }
  if (low == "ctfpipebomblauncher" || low == "ctfprojectile_pipebomb"
      || low == "tf_projectile_pipe_remote" || low == "pipebomblauncher"
      || low == "scottish_resistance" || low == "quickiebomb_launcher"
      || low == "sticky_resistance" || weaponId == 24) {
    return makeRule(true, DemoWeaponAimKind::Projectile, false, false, "stickybomblauncher", "Stickybomb Launcher");
  }
  if (low == "ctfflaregun" || low == "ctfflaregun_revenge" || low == "ctfprojectile_flare"
      || low == "tf_projectile_flare" || low == "flaregun" || low == "detonator"
      || low == "scorch_shot" || low == "manmelter" || weaponId == 58 || weaponId == 84) {
    return makeRule(true, DemoWeaponAimKind::Projectile, false, false, "flaregun", "Flare Gun");
  }
  if (low == "ctfcrossbow" || low == "ctfprojectile_healingbolt"
      || low == "tf_projectile_healing_bolt" || low == "crusaders_crossbow" || weaponId == 73) {
    return makeRule(true, DemoWeaponAimKind::Projectile, false, true, "crossbow", "Crusader's Crossbow");
  }
  if (low == "ctfcompoundbow" || low == "ctfprojectile_arrow" || low == "tf_projectile_arrow"
      || low == "huntsman" || low == "compound_bow" || weaponId == 61) {
    return makeRule(true, DemoWeaponAimKind::Projectile, false, false, "huntsman", "Huntsman");
  }

  return makeRule(false, DemoWeaponAimKind::Excluded, false, false, low, weaponName);
}

DemoMatchStats buildDemoMatchStats(const DemoNetworkSummary& summary) {
  DemoMatchStats result;
  std::map<std::int32_t, DemoMatchPlayerStats> players;
  const auto player = [&](std::int32_t id) -> DemoMatchPlayerStats* {
    if (id <= 0 || id >= 65535) return nullptr;
    auto& row = players[id];
    row.userId = id;
    return &row;
  };
  std::map<std::int32_t, std::int32_t> teams;
  std::int32_t roundStart = -1;
  std::int32_t firstRoundStart = -1;
  std::int32_t lastRoundWin = -1;
  struct ClassInterval {
    std::int32_t playerClass = 0;
    std::int32_t start = 0;
  };
  std::map<std::int32_t, ClassInterval> classIntervals;
  const auto classStats = [&](DemoMatchPlayerStats& row) -> DemoMatchClassStats* {
    const auto found = classIntervals.find(row.userId);
    return found == classIntervals.end() ? nullptr : &row.classes[found->second.playerClass];
  };
  const auto finishClassInterval = [&](std::int32_t id, std::int32_t tick) {
    const auto found = classIntervals.find(id);
    if (found == classIntervals.end()) return;
    const auto& interval = found->second;
    if (tick > interval.start) {
      players.at(id).classes[interval.playerClass].playedTicks += tick - interval.start;
    }
    classIntervals.erase(found);
  };
  const auto creditWeapon = [](DemoMatchClassStats& row, const DemoGameEvent& event,
                               std::uint64_t kills, std::uint64_t damage, std::uint64_t headshots) {
    auto name = eventFieldText(event, "weapon_logclassname");
    if (name.empty()) name = eventFieldText(event, "weapon");
    const auto weaponId = eventFieldInt(event, "weaponid");
    if (name.empty() && weaponId <= 0) return;
    const DemoWeaponAimRule rule = classifyWeaponAim(name, weaponId, -1);
    std::string display = !rule.displayName.empty() ? rule.displayName : std::move(name);
    auto weapon = std::find_if(row.weapons.begin(), row.weapons.end(),
      [&](const DemoMatchWeaponStats& value) {
        if (rule.aimTracked && value.aimTracked) {
          return classifyWeaponAim(value.name, value.weaponId, -1).canonicalKey == rule.canonicalKey;
        }
        return weaponId > 0 ? value.weaponId == weaponId
          : value.weaponId <= 0 && value.name == display;
      });
    if (weapon == row.weapons.end()) {
      DemoMatchWeaponStats item;
      item.name = std::move(display);
      item.weaponId = weaponId;
      item.kills = kills;
      item.damage = damage;
      item.headshots = rule.tracksHeadshots ? headshots : 0;
      item.aimTracked = rule.aimTracked;
      item.aimKind = rule.kind;
      row.weapons.push_back(std::move(item));
    } else {
      if (weapon->name.empty()) weapon->name = std::move(display);
      weapon->kills += kills;
      weapon->damage += damage;
      if (rule.tracksHeadshots) weapon->headshots += headshots;
      if (rule.aimTracked) {
        weapon->aimTracked = true;
        weapon->aimKind = rule.kind;
      }
    }
  };
  std::map<std::uint32_t, std::uint32_t> userBySlot;
  struct ActiveInterval {
    std::int32_t startTick = 0;
    std::int32_t endTick = 0;
  };
  std::vector<ActiveInterval> activeIntervals;
  const auto eventFieldBool = [](const DemoGameEvent& event, const char* name) -> bool {
    const std::string val = eventFieldText(event, name);
    if (val == "true" || val == "TRUE" || val == "True") return true;
    return eventFieldInt(event, name) > 0;
  };
  bool hasRoundEvents = false;
  bool hasRoundStartOrActive = false;
  bool hasRoundActiveEvents = false;
  for (const auto& ev : summary.gameEvents) {
    if (ev.name == "teamplay_round_start") {
      hasRoundEvents = true;
      hasRoundStartOrActive = true;
    } else if (ev.name == "teamplay_round_active") {
      hasRoundEvents = true;
      hasRoundStartOrActive = true;
      hasRoundActiveEvents = true;
    } else if (ev.name == "teamplay_round_win"
        || ev.name == "teamplay_stalemate" || ev.name == "teamplay_restart_round") {
      hasRoundEvents = true;
    }
  }
  bool roundActive = !hasRoundStartOrActive;
  std::int32_t activeStart = 0;
  std::int32_t totalActiveDurationTicks = 0;
  std::uint64_t curBluKills = 0, curRedKills = 0;
  std::uint64_t curBluUbers = 0, curRedUbers = 0;
  std::uint64_t curBluDamage = 0, curRedDamage = 0;
  std::int32_t curMidfightWinner = 0;
  std::map<std::int32_t, std::map<std::int32_t, std::uint64_t>> healTargetsByMedic;
  std::map<std::int32_t, std::uint64_t> medicLifeHealed;
  std::map<std::int32_t, std::int32_t> medicBuildStartTick;
  std::map<std::int32_t, std::int32_t> medicLastChargeTick;
  std::map<std::int32_t, double> medicBuildSumSec;
  std::map<std::int32_t, std::uint64_t> medicBuildCount;
  const double tickRateEst = 66.6667;
  struct ClassSpawnSample {
    std::int32_t tick = 0;
    std::int32_t playerClass = 0;
  };
  std::map<std::int32_t, std::vector<ClassSpawnSample>> classTimeline;
  auto userSample = summary.userInfoSamples.begin();
  constexpr int kHeadshot = 1;
  constexpr int kHeadshotDecapitation = 51;
  const auto eventServerTick = [&](std::int32_t tick) -> std::int32_t {
    if (tick >= 0 && static_cast<std::size_t>(tick) < summary.packetServerTicks.size()
        && static_cast<std::size_t>(tick) < summary.packetServerTickKnown.size()
        && summary.packetServerTickKnown[tick]) {
      return summary.packetServerTicks[tick];
    }
    return tick;
  };
  for (const auto& event : summary.gameEvents) {
    const std::int32_t serverTick = eventServerTick(event.tick);
    if (event.name == "teamplay_round_start") {
      if (roundActive) {
        activeIntervals.push_back({activeStart, serverTick});
        roundActive = false;
      }
      roundStart = serverTick;
      if (firstRoundStart < 0) firstRoundStart = serverTick;
      curBluKills = curRedKills = curBluUbers = curRedUbers = curBluDamage = curRedDamage = 0;
      curMidfightWinner = 0;
      if (!hasRoundActiveEvents) {
        activeStart = serverTick;
        roundActive = true;
      }
    } else if (event.name == "teamplay_round_active") {
      activeStart = serverTick;
      roundStart = serverTick;
      if (firstRoundStart < 0) firstRoundStart = serverTick;
      roundActive = true;
    } else if (event.name == "teamplay_round_win" || event.name == "teamplay_stalemate"
        || event.name == "teamplay_restart_round") {
      if (roundActive) {
        activeIntervals.push_back({activeStart, serverTick});
        roundActive = false;
      } else if (activeIntervals.empty()) {
        activeIntervals.push_back({0, serverTick});
      }
    }
    while (userSample != summary.userInfoSamples.end() && userSample->tick <= serverTick) {
      userBySlot[userSample->entryIndex + 1] = userSample->userId;
      ++userSample;
    }
    const bool inActiveRound = !hasRoundEvents || roundActive;
    if (event.name == "player_team") {
      const auto id = eventFieldInt(event, "userid");
      const auto team = eventFieldInt(event, "team");
      if (team == 2 || team == 3) teams[id] = team;
      else finishClassInterval(id, event.tick);
    } else if (event.name == "player_disconnect") {
      finishClassInterval(eventFieldInt(event, "userid"), event.tick);
    } else if (event.name == "player_spawn") {
      const auto id = eventFieldInt(event, "userid");
      const auto cls = eventFieldInt(event, "class");
      const auto team = eventFieldInt(event, "team");
      if (team == 2 || team == 3) teams[id] = team;
      if (cls > 0 && cls <= 9 && player(id)) {
        finishClassInterval(id, event.tick);
        classIntervals[id] = {cls, event.tick};
        classTimeline[id].push_back({serverTick, cls});
        if (cls == 5) {
          medicLifeHealed[id] = 0;
          medicBuildStartTick[id] = serverTick;
        }
      }
    } else if (event.name == "teamplay_round_win") {
      auto team = eventFieldInt(event, "team");
      if (team != 2 && team != 3) team = eventFieldInt(event, "winteam");
      if (team == 2) ++result.redWins;
      else if (team == 3) ++result.bluWins;
      if (team == 2 || team == 3) {
        lastRoundWin = serverTick;
        const std::int32_t rdDur = roundStart >= 0 && serverTick >= roundStart
          ? serverTick - roundStart : -1;
        if (rdDur > 0) totalActiveDurationTicks += rdDur;
        if (curMidfightWinner == 2) ++result.redMidfights;
        else if (curMidfightWinner == 3) ++result.bluMidfights;
        DemoMatchRoundStats rd{};
        rd.startTick = roundStart >= 0 ? roundStart : serverTick;
        rd.durationTicks = rdDur;
        rd.winner = team;
        rd.bluWins = result.bluWins;
        rd.redWins = result.redWins;
        rd.bluKills = curBluKills;
        rd.redKills = curRedKills;
        rd.bluUbers = curBluUbers;
        rd.redUbers = curRedUbers;
        rd.bluDamage = curBluDamage;
        rd.redDamage = curRedDamage;
        rd.midfightWinner = curMidfightWinner;
        result.rounds.push_back(rd);
        roundStart = -1;
        curBluKills = curRedKills = curBluUbers = curRedUbers = curBluDamage = curRedDamage = 0;
        curMidfightWinner = 0;
      }
    } else if (!inActiveRound) {
      // Exclude pre-game warmup and post-round humiliation from match stats (logs.tf rules).
      continue;
    } else if (event.name == "item_pickup") {
      const auto item = eventFieldText(event, "item");
      result.pickupsRecorded |= !item.empty();
      if (item.rfind("medkit_", 0) == 0 || item == "tf_health_pack") {
        if (auto* row = player(eventFieldInt(event, "userid"))) ++row->healthPacks;
      }
    } else if (event.name == "teamplay_point_captured") {
      const auto capTeam = eventFieldInt(event, "team");
      if (capTeam == 2) ++result.redCaps;
      else if (capTeam == 3) ++result.bluCaps;
      if (curMidfightWinner == 0 && (capTeam == 2 || capTeam == 3)) {
        curMidfightWinner = capTeam;
      }
      const auto cappers = eventFieldText(event, "cappers");
      bool resolved = !cappers.empty();
      for (const unsigned char slot : cappers) {
        const auto user = userBySlot.find(slot);
        auto* row = user == userBySlot.end() ? nullptr : player(static_cast<std::int32_t>(user->second));
        if (row) ++row->captures;
        else resolved = false;
      }
      result.capturesRecorded |= resolved;
    } else if (event.name == "player_death") {
      if (isFeignDeath(event)) continue;
      const auto customKill = eventFieldInt(event, "customkill");
      result.customKillsRecorded |= customKill >= 0;
      auto* victim = player(eventFieldInt(event, "userid"));
      if (!victim) continue;
      ++victim->deaths;
      const auto vClsIt = classIntervals.find(victim->userId);
      const std::int32_t vCls = vClsIt != classIntervals.end() ? vClsIt->second.playerClass : 0;
      if (auto* stats = classStats(*victim)) ++stats->deaths;
      const auto lastChargeIt = medicLastChargeTick.find(victim->userId);
      if (lastChargeIt != medicLastChargeTick.end() && serverTick > lastChargeIt->second
          && serverTick - lastChargeIt->second <= static_cast<std::int32_t>(15.0 * tickRateEst)) {
        ++victim->deathsAfterCharge;
        medicLastChargeTick.erase(lastChargeIt);
      }
      auto* attacker = player(eventFieldInt(event, "attacker"));
      if (attacker && attacker != victim) {
        ++attacker->kills;
        const auto aTeamIt = teams.find(attacker->userId);
        if (aTeamIt != teams.end()) {
          if (aTeamIt->second == 2) ++curRedKills;
          else if (aTeamIt->second == 3) ++curBluKills;
        }
        const auto aClsIt = classIntervals.find(attacker->userId);
        const std::int32_t aCls = aClsIt != classIntervals.end() ? aClsIt->second.playerClass : 0;
        if (vCls >= 1 && vCls <= 9) ++attacker->killsByClass[static_cast<std::size_t>(vCls)];
        if (aCls >= 1 && aCls <= 9) ++victim->deathsByClass[static_cast<std::size_t>(aCls)];
        const bool hs = customKill == kHeadshot || customKill == kHeadshotDecapitation;
        if (hs) ++attacker->headshots;
        if (customKill == 2) ++attacker->backstabs;
        ++result.kills;
        if (auto* stats = classStats(*attacker)) {
          ++stats->kills;
          creditWeapon(*stats, event, 1, 0, hs ? 1 : 0);
        }
        auto* assister = player(eventFieldInt(event, "assister"));
        if (assister && assister != attacker && assister != victim) {
          ++assister->assists;
          if (vCls >= 1 && vCls <= 9) ++assister->assistsByClass[static_cast<std::size_t>(vCls)];
          if (auto* stats = classStats(*assister)) ++stats->assists;
        }
      }
    } else if (event.name == "player_hurt") {
      const auto amount = eventFieldInt(event, "damageamount");
      if (amount <= 0) continue;
      auto* victim = player(eventFieldInt(event, "userid"));
      if (!victim) continue;
      result.damageRecorded = true;
      auto* attacker = player(eventFieldInt(event, "attacker"));
      if (attacker && attacker != victim) {
        victim->damageTaken += amount;
        attacker->damage += amount;
        const auto aTeamIt = teams.find(attacker->userId);
        if (aTeamIt != teams.end()) {
          if (aTeamIt->second == 2) curRedDamage += amount;
          else if (aTeamIt->second == 3) curBluDamage += amount;
        }
        if (auto* stats = classStats(*attacker)) {
          stats->damage += amount;
          creditWeapon(*stats, event, 0, amount, 0);
        }
      }
    } else if (event.name == "player_healed") {
      const auto amount = eventFieldInt(event, "amount");
      if (amount <= 0) continue;
      auto* healer = player(eventFieldInt(event, "healer"));
      const auto patientId = eventFieldInt(event, "patient");
      if (healer && healer->userId != patientId) {
        healer->healing += amount;
        medicLifeHealed[healer->userId] += amount;
        healTargetsByMedic[healer->userId][patientId] += amount;
        if (auto* patient = player(patientId)) patient->healingReceived += amount;
        result.healingRecorded = true;
      }
    } else if (event.name == "player_chargedeployed") {
      if (auto* medic = player(eventFieldInt(event, "userid"))) {
        ++medic->ubers;
        result.ubersRecorded = true;
        const auto mTeamIt = teams.find(medic->userId);
        const std::int32_t mTeam = mTeamIt != teams.end() ? mTeamIt->second : 0;
        if (mTeam == 2) ++curRedUbers;
        else if (mTeam == 3) ++curBluUbers;
        result.uberEvents.push_back({serverTick, mTeam, medic->userId, false});
        const auto bsIt = medicBuildStartTick.find(medic->userId);
        if (bsIt != medicBuildStartTick.end() && serverTick > bsIt->second) {
          const double buildSec = static_cast<double>(serverTick - bsIt->second) / tickRateEst;
          if (buildSec >= 25.0 && buildSec <= 180.0) {
            medicBuildSumSec[medic->userId] += buildSec;
            ++medicBuildCount[medic->userId];
          }
        }
        medicBuildStartTick[medic->userId] = serverTick + static_cast<std::int32_t>(8.0 * tickRateEst);
        medicLastChargeTick[medic->userId] = serverTick;
      }
    } else if (event.name == "medic_death") {
      if (auto* medic = player(eventFieldInt(event, "userid"))) {
        if (eventFieldBool(event, "ubercharge")) {
          ++medic->drops;
          result.ubersRecorded = true;
          const auto mTeamIt = teams.find(medic->userId);
          result.uberEvents.push_back({serverTick, mTeamIt != teams.end() ? mTeamIt->second : 0, medic->userId, true});
        }
        const auto lifeHealTotal = eventFieldInt(event, "healing");
        if (lifeHealTotal > 0) {
          const std::uint64_t recorded = medicLifeHealed[medic->userId];
          if (static_cast<std::uint64_t>(lifeHealTotal) > recorded) {
            medic->healing += static_cast<std::uint64_t>(lifeHealTotal) - recorded;
            result.healingRecorded = true;
          }
        }
        medicLifeHealed[medic->userId] = 0;
      }
    }
  }
  if (roundActive) {
    activeIntervals.push_back({activeStart, (std::numeric_limits<std::int32_t>::max)()});
  }
  const auto isRoundActiveTick = [&](std::int32_t tick) -> bool {
    if (!hasRoundEvents) return true;
    for (const auto& seg : activeIntervals) {
      if (tick >= seg.startTick && tick <= seg.endTick) return true;
    }
    return false;
  };
  result.isStvDemo = summary.serverInfoHltv;
  std::map<std::uint16_t, std::int32_t> userByEntity;
  std::map<std::int32_t, std::uint16_t> entityByUser;
  for (const auto& info : summary.userInfos) {
    if (info.isHltv) result.isStvDemo = true;
    if (info.entityIndex > 0 && info.userId > 0) {
      userByEntity[static_cast<std::uint16_t>(info.entityIndex)] = static_cast<std::int32_t>(info.userId);
      entityByUser[static_cast<std::int32_t>(info.userId)] = static_cast<std::uint16_t>(info.entityIndex);
    }
  }
  // Entity-snapshot fallback for SourceTV demos lacking player_hurt / player_healed / player_chargedeployed.
  if (!result.damageRecorded || !result.healingRecorded || !result.ubersRecorded) {
    auto readIntProp = [](const EntityPropertyValue& v, std::int32_t& out) -> bool {
      if (v.type == SendPropType::Int) { out = static_cast<std::int32_t>(v.intValue); return true; }
      if (v.type == SendPropType::Float) { out = static_cast<std::int32_t>(v.x); return true; }
      return false;
    };
    auto readFloatProp = [](const EntityPropertyValue& v, float& out) -> bool {
      if (v.type == SendPropType::Float) { out = v.x; return true; }
      if (v.type == SendPropType::Int) { out = static_cast<float>(v.intValue); return true; }
      return false;
    };
    std::int32_t prClassId = -1;
    std::int32_t playerClassId = -1;
    std::int32_t medigunClassId = -1;
    for (const auto& schema : summary.serverClassSchemas) {
      if (schema.name == "CTFPlayerResource") prClassId = static_cast<std::int32_t>(schema.id);
      else if (schema.name == "CTFPlayer") playerClassId = static_cast<std::int32_t>(schema.id);
      else if (schema.name == "CWeaponMedigun") medigunClassId = static_cast<std::int32_t>(schema.id);
    }
    if (prClassId < 0 || playerClassId < 0 || medigunClassId < 0) {
      for (std::size_t cid = 0; cid < summary.serverClassNames.size(); ++cid) {
        const auto& cn = summary.serverClassNames[cid];
        if (prClassId < 0 && cn == "CTFPlayerResource") prClassId = static_cast<std::int32_t>(cid);
        else if (playerClassId < 0 && cn == "CTFPlayer") playerClassId = static_cast<std::int32_t>(cid);
        else if (medigunClassId < 0 && cn == "CWeaponMedigun") medigunClassId = static_cast<std::int32_t>(cid);
      }
    }
    const bool needDamage = !result.damageRecorded;
    const bool needHealing = !result.healingRecorded;
    const bool needUbers = !result.ubersRecorded;
    auto harvestPlayerResource = [&](const EntityState& st) {
      if (st.classId != prClassId || prClassId < 0) return;
      auto readSlotArray = [&](const char* baseName, std::uint16_t slot, std::int32_t& out) -> bool {
        auto itArr = st.properties.find(baseName);
        if (itArr != st.properties.end() && itArr->second.type == SendPropType::Array
            && itArr->second.overflow && slot < itArr->second.overflow->arrayElements.size()) {
          return readIntProp(itArr->second.overflow->arrayElements[slot], out);
        }
        char key[64];
        std::snprintf(key, sizeof(key), "%s.%03u", baseName, static_cast<unsigned>(slot));
        auto itKey = st.properties.find(key);
        if (itKey != st.properties.end()) return readIntProp(itKey->second, out);
        return false;
      };
      for (std::uint16_t slot = 1; slot <= 33; ++slot) {
        auto uIt = userByEntity.find(slot);
        if (uIt == userByEntity.end()) continue;
        auto* p = player(uIt->second);
        if (!p) continue;
        std::int32_t val = 0;
        if (needDamage && readSlotArray("m_iDamage", slot, val) && val > 0
            && static_cast<std::uint64_t>(val) > p->damage) {
          p->damage = static_cast<std::uint64_t>(val);
          result.damageRecorded = true;
        }
        if (needHealing && readSlotArray("m_iHealing", slot, val) && val > 0
            && static_cast<std::uint64_t>(val) > p->healing) {
          p->healing = static_cast<std::uint64_t>(val);
          result.healingRecorded = true;
        }
      }
    };
    if (prClassId >= 0) {
      for (const auto& st : summary.entityStates) harvestPlayerResource(st);
      for (const auto& cp : summary.entityHistoryCheckpoints) {
        for (const auto& st : cp.states) harvestPlayerResource(st);
        for (const auto& sp : cp.sharedStates) { if (sp) harvestPlayerResource(*sp); }
      }
    }
    auto findPropIdx = [&](std::int32_t classId, const char* propName) -> std::int32_t {
      if (classId < 0 || static_cast<std::size_t>(classId) >= summary.sendTableIndexByClass.size()) return -1;
      const std::size_t stIdx = summary.sendTableIndexByClass[static_cast<std::size_t>(classId)];
      if (stIdx >= summary.sendTableSchemas.size()) return -1;
      const auto& fp = summary.sendTableSchemas[stIdx].flattenedProps;
      for (std::size_t pi = 0; pi < fp.size(); ++pi) {
        if (fp[pi].name == propName) return static_cast<std::int32_t>(pi);
      }
      return -1;
    };
    const std::int32_t hpPropIdx = findPropIdx(playerClassId, "m_iHealth");
    const std::int32_t lsPropIdx = findPropIdx(playerClassId, "m_lifeState");
    const std::int32_t mgOwnerEntIdx = findPropIdx(medigunClassId, "m_hOwnerEntity");
    const std::int32_t mgOwnerIdx = findPropIdx(medigunClassId, "m_hOwner");
    const std::int32_t mgChargeIdx = findPropIdx(medigunClassId, "m_flChargeLevel");
    const std::int32_t mgRelIdx = findPropIdx(medigunClassId, "m_bChargeRelease");
    const std::int32_t mgTargetIdx = findPropIdx(medigunClassId, "m_hHealingTarget");
    if (!summary.entityHistoryEvents.empty() && (playerClassId >= 0 || medigunClassId >= 0)) {
      struct PlSnap { std::int32_t hp = -1; std::int32_t ls = 2; std::int32_t tick = -1; };
      struct MgSnap { std::uint16_t owner = 0; float charge = 0.0f; bool releasing = false; std::uint16_t target = 0; };
      std::array<PlSnap, 35> plSnaps{};
      std::unordered_map<std::uint16_t, MgSnap> mgSnaps;
      for (const auto& ev : summary.entityHistoryEvents) {
        if (ev.removed) {
          if (ev.entityIndex < plSnaps.size()) plSnaps[ev.entityIndex] = {};
          mgSnaps.erase(ev.entityIndex);
          continue;
        }
        if (ev.classId == medigunClassId && medigunClassId >= 0) {
          auto& mg = mgSnaps[ev.entityIndex];
          const float prevCharge = mg.charge;
          const bool prevRel = mg.releasing;
          auto applyProp = [&](const std::string& name, const EntityPropertyValue& val) {
            std::int32_t iv = 0; float fv = 0.0f;
            if ((name == "m_hOwnerEntity" || name == "m_hOwner") && readIntProp(val, iv)) {
              const std::uint16_t idx = static_cast<std::uint16_t>(static_cast<std::uint32_t>(iv) & 0x7FFu);
              if (idx > 0 && idx < 35) mg.owner = idx;
            } else if (name == "m_flChargeLevel" && readFloatProp(val, fv)) {
              mg.charge = fv;
            } else if (name == "m_bChargeRelease" && readIntProp(val, iv)) {
              mg.releasing = (iv != 0);
            } else if (name == "m_hHealingTarget" && readIntProp(val, iv)) {
              const std::uint16_t idx = static_cast<std::uint16_t>(static_cast<std::uint32_t>(iv) & 0x7FFu);
              mg.target = (idx > 0 && idx < 35) ? idx : 0;
            }
          };
          if (ev.fullState) {
            if (const EntityState* st = ev.resolvedState()) {
              for (const auto& [k, v] : st->properties) applyProp(k, v);
            }
          } else {
            for (const auto& ch : ev.changes) {
              const std::int32_t pidx = static_cast<std::int32_t>(ch.propIndex);
              std::int32_t iv = 0; float fv = 0.0f;
              if ((pidx == mgOwnerEntIdx || pidx == mgOwnerIdx) && readIntProp(ch.value, iv)) {
                const std::uint16_t idx = static_cast<std::uint16_t>(static_cast<std::uint32_t>(iv) & 0x7FFu);
                if (idx > 0 && idx < 35) mg.owner = idx;
              } else if (pidx == mgChargeIdx && readFloatProp(ch.value, fv)) {
                mg.charge = fv;
              } else if (pidx == mgRelIdx && readIntProp(ch.value, iv)) {
                mg.releasing = (iv != 0);
              } else if (pidx == mgTargetIdx && readIntProp(ch.value, iv)) {
                const std::uint16_t idx = static_cast<std::uint16_t>(static_cast<std::uint32_t>(iv) & 0x7FFu);
                mg.target = (idx > 0 && idx < 35) ? idx : 0;
              }
            }
          }
          if (needUbers && !prevRel && mg.releasing && (prevCharge >= 0.85f || mg.charge >= 0.85f)
              && mg.owner > 0 && isRoundActiveTick(ev.tick)) {
            auto uIt = userByEntity.find(mg.owner);
            if (uIt != userByEntity.end()) {
              if (auto* med = player(uIt->second)) {
                ++med->ubers;
                result.ubersRecorded = true;
                const auto mTeamIt = teams.find(med->userId);
                const std::int32_t mTeam = mTeamIt != teams.end() ? mTeamIt->second : 0;
                result.uberEvents.push_back({ev.tick, mTeam, med->userId, false});
              }
            }
          }
        } else if (ev.classId == playerClassId && playerClassId >= 0 && ev.entityIndex > 0 && ev.entityIndex < plSnaps.size()) {
          std::int32_t hp = 0; bool hasHp = false;
          std::int32_t ls = 0; bool hasLs = false;
          if (ev.fullState) {
            if (const EntityState* st = ev.resolvedState()) {
              const auto& props = st->properties;
              auto itHp = props.find("m_iHealth"); if (itHp != props.end()) hasHp = readIntProp(itHp->second, hp);
              auto itLs = props.find("m_lifeState"); if (itLs != props.end()) hasLs = readIntProp(itLs->second, ls);
            }
          } else {
            for (const auto& ch : ev.changes) {
              const std::int32_t pidx = static_cast<std::int32_t>(ch.propIndex);
              if (hpPropIdx >= 0 && pidx == hpPropIdx) hasHp = readIntProp(ch.value, hp);
              else if (lsPropIdx >= 0 && pidx == lsPropIdx) hasLs = readIntProp(ch.value, ls);
            }
          }
          if (!hasHp && !hasLs) continue;
          auto& tr = plSnaps[ev.entityIndex];
          const std::int32_t prevHp = tr.hp;
          const std::int32_t prevLs = tr.ls;
          const std::int32_t prevTick = tr.tick;
          const std::int32_t curLs = hasLs ? ls : prevLs;
          if (hasLs) tr.ls = ls;
          if (hasHp) tr.hp = hp;
          tr.tick = ev.tick;
          const bool activeTick = isRoundActiveTick(ev.tick);
          if (needUbers && activeTick && prevLs == 0 && hasLs && ls != 0) {
            for (const auto& [mgEnt, mg] : mgSnaps) {
              (void)mgEnt;
              if (mg.owner == ev.entityIndex && mg.charge >= 0.99f && !mg.releasing) {
                auto uIt = userByEntity.find(ev.entityIndex);
                if (uIt != userByEntity.end()) {
                  if (auto* med = player(uIt->second)) {
                    ++med->drops;
                    result.ubersRecorded = true;
                    const auto mTeamIt = teams.find(med->userId);
                    const std::int32_t mTeam = mTeamIt != teams.end() ? mTeamIt->second : 0;
                    result.uberEvents.push_back({ev.tick, mTeam, med->userId, true});
                  }
                }
                break;
              }
            }
          }
          if (!activeTick || !hasHp || prevHp <= 0 || prevLs != 0) continue;
          if (prevTick >= 0 && ev.tick - prevTick > 150) continue;
          const std::int32_t clampedNew = hp < 0 ? 0 : hp;
          const std::int32_t delta = clampedNew - prevHp;
          auto uIt = userByEntity.find(ev.entityIndex);
          if (uIt == userByEntity.end()) continue;
          auto* p = player(uIt->second);
          if (!p) continue;
          if (delta < 0 && needDamage) {
            const std::int32_t drop = -delta;
            if (drop <= 450 && !(drop <= 2 && curLs == 0 && clampedNew > 0)) {
              p->damageTaken += static_cast<std::uint64_t>(drop);
              result.damageRecorded = true;
            }
          } else if (delta > 0 && delta <= 250 && curLs == 0 && needHealing) {
            p->healingReceived += static_cast<std::uint64_t>(delta);
            result.healingRecorded = true;
            for (const auto& [mgEnt, mg] : mgSnaps) {
              (void)mgEnt;
              if (mg.target == ev.entityIndex && mg.owner > 0 && mg.owner != ev.entityIndex) {
                auto mIt = userByEntity.find(mg.owner);
                if (mIt != userByEntity.end()) {
                  if (auto* med = player(mIt->second)) {
                    med->healing += static_cast<std::uint64_t>(delta);
                    healTargetsByMedic[med->userId][p->userId] += static_cast<std::uint64_t>(delta);
                  }
                }
                break;
              }
            }
          }
        }
      }
    }
  }
  const std::uint16_t povEntity = !result.isStvDemo
    ? static_cast<std::uint16_t>(summary.lastViewEntity) : 0u;
  const auto classAtTick = [&](std::int32_t id, std::int32_t tick) -> std::int32_t {
    const auto it = classTimeline.find(id);
    if (it == classTimeline.end() || it->second.empty()) return 0;
    std::int32_t cls = it->second.front().playerClass;
    for (const auto& sample : it->second) {
      if (sample.tick > tick) break;
      cls = sample.playerClass;
    }
    return cls;
  };
  struct FireCandidate {
    std::int32_t userId = 0;
    std::int32_t playerClass = 0;
    std::int32_t tick = 0;
    std::int32_t endTick = 0;
    DemoWeaponAimRule rule;
    std::int32_t weaponId = -1;
    bool hit = false;
  };
  std::vector<FireCandidate> candidates;
  candidates.reserve(summary.weaponFireEvents.size());
  for (const auto& ev : summary.weaponFireEvents) {
    if (!isRoundActiveTick(ev.tick)) continue;
    const auto uIt = userByEntity.find(ev.playerEntity);
    if (uIt == userByEntity.end()) continue;
    const std::int32_t uid = uIt->second;
    if (uid <= 0 || uid >= 65535) continue;
    const DemoWeaponAimRule rule = classifyWeaponAim(ev.weaponClass, ev.weaponId, ev.itemDefIndex);
    if (!rule.aimTracked) continue;
    candidates.push_back({uid, classAtTick(uid, ev.tick), ev.tick, ev.endTick, rule, ev.weaponId, false});
  }
  std::sort(candidates.begin(), candidates.end(), [](const FireCandidate& a, const FireCandidate& b) {
    if (a.userId != b.userId) return a.userId < b.userId;
    if (a.rule.canonicalKey != b.rule.canonicalKey) return a.rule.canonicalKey < b.rule.canonicalKey;
    return a.tick < b.tick;
  });
  std::vector<FireCandidate> shots;
  shots.reserve(candidates.size());
  for (const auto& c : candidates) {
    if (!shots.empty()) {
      auto& prev = shots.back();
      if (prev.userId == c.userId && prev.rule.canonicalKey == c.rule.canonicalKey
          && c.tick - prev.tick <= 2) {
        if (c.endTick > prev.endTick) prev.endTick = c.endTick;
        if (prev.weaponId <= 0 && c.weaponId > 0) prev.weaponId = c.weaponId;
        continue;
      }
    }
    shots.push_back(c);
  }
  for (const auto& event : summary.gameEvents) {
    const std::int32_t serverTick = eventServerTick(event.tick);
    if (!isRoundActiveTick(serverTick)) continue;
    if (event.name == "player_hurt") {
      const auto amount = eventFieldInt(event, "damageamount");
      const auto victimId = eventFieldInt(event, "userid");
      const auto attackerId = eventFieldInt(event, "attacker");
      if (amount <= 0 || attackerId <= 0 || attackerId >= 65535 || attackerId == victimId) continue;
      auto name = eventFieldText(event, "weapon_logclassname");
      if (name.empty()) name = eventFieldText(event, "weapon");
      const auto weaponId = eventFieldInt(event, "weaponid");
      const DemoWeaponAimRule rule = classifyWeaponAim(name, weaponId, -1);
      if (!rule.aimTracked) continue;
      FireCandidate* best = nullptr;
      std::int32_t bestDist = (std::numeric_limits<std::int32_t>::max)();
      for (auto& shot : shots) {
        if (shot.hit || shot.userId != attackerId || shot.rule.canonicalKey != rule.canonicalKey) continue;
        std::int32_t lo = shot.tick - 2;
        std::int32_t hi = shot.tick + 2;
        std::int32_t ref = shot.tick;
        if (shot.rule.kind == DemoWeaponAimKind::Projectile) {
          if (shot.endTick > shot.tick) {
            lo = (std::max)(shot.tick, shot.endTick - 4);
            hi = shot.endTick + 4;
            ref = shot.endTick;
          } else {
            hi = shot.tick + (shot.rule.canonicalKey == "stickybomblauncher" ? 600 : 200);
          }
        }
        if (serverTick >= lo && serverTick <= hi) {
          const std::int32_t dist = std::abs(serverTick - ref);
          if (dist < bestDist) {
            bestDist = dist;
            best = &shot;
          }
        }
      }
      if (best) best->hit = true;
    } else if (event.name == "player_healed") {
      const auto amount = eventFieldInt(event, "amount");
      const auto healerId = eventFieldInt(event, "healer");
      const auto patientId = eventFieldInt(event, "patient");
      if (amount <= 0 || healerId <= 0 || healerId >= 65535 || healerId == patientId) continue;
      FireCandidate* best = nullptr;
      std::int32_t bestDist = (std::numeric_limits<std::int32_t>::max)();
      for (auto& shot : shots) {
        if (shot.hit || shot.userId != healerId || !shot.rule.countsAllyHeals) continue;
        const std::int32_t lo = shot.endTick > shot.tick ? (std::max)(shot.tick, shot.endTick - 2) : shot.tick - 2;
        const std::int32_t hi = shot.endTick > shot.tick ? shot.endTick + 2 : shot.tick + 132;
        const std::int32_t ref = shot.endTick > shot.tick ? shot.endTick : shot.tick;
        if (serverTick >= lo && serverTick <= hi) {
          const std::int32_t dist = std::abs(serverTick - ref);
          if (dist < bestDist) {
            bestDist = dist;
            best = &shot;
          }
        }
      }
      if (best) best->hit = true;
    }
  }
  for (const auto& shot : shots) {
    auto* row = player(shot.userId);
    if (!row) continue;
    ++row->shots;
    if (shot.hit) ++row->hits;
    result.accuracyRecorded = true;
    const std::int32_t clsIdx = (shot.playerClass >= 1 && shot.playerClass <= 9) ? shot.playerClass : 0;
    auto& cls = row->classes[static_cast<std::size_t>(clsIdx)];
    ++cls.shots;
    if (shot.hit) ++cls.hits;
    auto weapon = std::find_if(cls.weapons.begin(), cls.weapons.end(),
      [&](const DemoMatchWeaponStats& value) {
        return value.aimTracked
          && (value.name == shot.rule.displayName
              || classifyWeaponAim(value.name, value.weaponId, -1).canonicalKey == shot.rule.canonicalKey);
      });
    if (weapon == cls.weapons.end()) {
      DemoMatchWeaponStats item;
      item.name = shot.rule.displayName;
      item.weaponId = shot.weaponId;
      item.shots = 1;
      item.hits = shot.hit ? 1 : 0;
      item.aimTracked = true;
      item.aimKind = shot.rule.kind;
      cls.weapons.push_back(std::move(item));
    } else {
      ++weapon->shots;
      if (shot.hit) ++weapon->hits;
    }
  }
  while (!classIntervals.empty()) {
    finishClassInterval(classIntervals.begin()->first,
      summary.lastDataEntryTick >= 0 ? summary.lastDataEntryTick : summary.lastNetworkTick);
  }
  for (const auto& ev : summary.gameEvents) {
    if (ev.name == "player_connect" || ev.name == "player_connect_client"
        || ev.name == "player_info" || ev.name == "player_changename") {
      const std::int32_t uid = eventFieldInt(ev, "userid");
      if (uid > 0) {
        const std::string pname = ev.name == "player_changename"
          ? eventFieldText(ev, "newname") : eventFieldText(ev, "name");
        if (!pname.empty()) {
          const auto row = players.find(uid);
          if (row != players.end()) row->second.name = pname;
        }
      }
    }
  }
  for (const auto& entry : summary.userInfoSamples) {
    const auto row = players.find(static_cast<std::int32_t>(entry.userId));
    if (row != players.end() && !entry.name.empty()) row->second.name = entry.name;
  }
  for (const auto& entry : summary.userInfos) {
    const auto row = players.find(static_cast<std::int32_t>(entry.userId));
    if (row == players.end()) continue;
    if (!entry.name.empty()) row->second.name = entry.name;
    if (entry.entityIndex < summary.entityStates.size()) {
      int team = 0;
      if (readEntityInt(summary.entityStates[entry.entityIndex], "m_iTeamNum", team)
          && (team == 2 || team == 3)) teams[row->first] = team;
    }
  }
  for (auto& entry : players) {
    auto& row = entry.second;
    const auto team = teams.find(entry.first);
    if (team != teams.end()) row.team = team->second;
    if (row.name.empty()) row.name = "#" + std::to_string(row.userId);
    if (!result.isStvDemo) {
      const auto entIt = entityByUser.find(row.userId);
      if (entIt == entityByUser.end() || entIt->second != povEntity) {
        row.povInViewOnly = true;
      }
    }
    for (auto& cls : row.classes) {
      for (auto& weapon : cls.weapons) {
        if (weapon.aimTracked && weapon.shots > 0) {
          const double acc = 100.0 * static_cast<double>(weapon.hits) / static_cast<double>(weapon.shots);
          const DemoWeaponAimRule rule = classifyWeaponAim(weapon.name, weapon.weaponId, -1);
          if ((rule.tracksHeadshots && weapon.shots >= 15 && acc >= 70.0)
              || (!rule.tracksHeadshots && weapon.shots >= 30 && acc >= 85.0)) {
            weapon.highAccuracyAnomaly = true;
            row.hasHighAccuracyAnomaly = true;
          }
        }
      }
      std::stable_sort(cls.weapons.begin(), cls.weapons.end(), [](const auto& a, const auto& b) {
        return a.damage != b.damage ? a.damage > b.damage : (a.shots != b.shots ? a.shots > b.shots : a.kills > b.kills);
      });
    }
    const auto bcIt = medicBuildCount.find(row.userId);
    if (bcIt != medicBuildCount.end() && bcIt->second > 0) {
      row.avgUberBuildSec = medicBuildSumSec[row.userId] / static_cast<double>(bcIt->second);
    }
    const auto htIt = healTargetsByMedic.find(row.userId);
    if (htIt != healTargetsByMedic.end()) {
      std::uint64_t targetSum = 0;
      for (const auto& kv : htIt->second) targetSum += kv.second;
      const double scaleHeal = (targetSum > 0 && row.healing > targetSum)
        ? static_cast<double>(row.healing) / static_cast<double>(targetSum) : 1.0;
      for (const auto& kv : htIt->second) {
        if (kv.second == 0) continue;
        DemoMatchHealTarget ht;
        ht.targetUserId = kv.first;
        ht.healing = static_cast<std::uint64_t>(std::llround(static_cast<double>(kv.second) * scaleHeal));
        const auto pIt = players.find(kv.first);
        if (pIt != players.end()) {
          ht.targetName = pIt->second.name.empty() ? ("#" + std::to_string(kv.first)) : pIt->second.name;
          std::uint64_t bestTicks = 0;
          std::int32_t bestCls = 0;
          for (std::size_t ci = 1; ci < pIt->second.classes.size(); ++ci) {
            if (pIt->second.classes[ci].playedTicks > bestTicks) {
              bestTicks = pIt->second.classes[ci].playedTicks;
              bestCls = static_cast<std::int32_t>(ci);
            }
          }
          ht.targetClass = bestCls;
        } else {
          ht.targetName = "#" + std::to_string(kv.first);
        }
        row.healTargets.push_back(std::move(ht));
      }
      std::sort(row.healTargets.begin(), row.healTargets.end(),
        [](const DemoMatchHealTarget& a, const DemoMatchHealTarget& b) {
          return a.healing != b.healing ? a.healing > b.healing : a.targetUserId < b.targetUserId;
        });
    }
    const bool hasActivity = row.kills > 0 || row.assists > 0 || row.deaths > 0
      || row.damage > 0 || row.damageTaken > 0 || row.healing > 0
      || row.ubers > 0 || row.drops > 0 || row.captures > 0 || row.healthPacks > 0;
    if (hasActivity || players.size() <= 2u) {
      result.players.push_back(std::move(row));
    }
  }
  std::sort(result.players.begin(), result.players.end(), [](const auto& a, const auto& b) {
    if (a.team != b.team) return a.team > b.team;
    if (a.damage != b.damage) return a.damage > b.damage;
    if (a.kills != b.kills) return a.kills > b.kills;
    return a.userId < b.userId;
  });
  result.durationTicks = totalActiveDurationTicks > 0
    ? totalActiveDurationTicks
    : (firstRoundStart >= 0 && lastRoundWin > firstRoundStart
        ? lastRoundWin - firstRoundStart : (std::max)(0, summary.lastDataEntryTick));
  result.valid = !result.players.empty() || result.redWins > 0 || result.bluWins > 0;
  return result;
}

std::vector<std::string> formatMatchTimelineLines(const MatchTimelineReport& report,
                                                  bool includeKills) {
  std::vector<std::string> lines;
  if (!report.valid) {
    lines.push_back("match-timeline valid=0 reason=no-game-events");
    return lines;
  }
  const std::size_t printed = includeKills ? std::min(report.kills.size(), kMaxKillLines) : 0u;
  {
    std::ostringstream out;
    out << "match-timeline valid=1 offset=" << report.serverToEntryOffset
        << " first=" << report.firstServerTick << " last=" << report.lastServerTick
        << " rounds=" << report.rounds.size() << " starts=" << report.roundStarts
        << " wins=" << report.roundWins << " winsWithTeam=" << report.roundsWithWinTeam
        << " kills=" << report.killCount
        << " outsideKills=" << report.killsOutsideRounds
        << " anomalies=" << report.anomalyCount
        << " outsideAnomalies=" << report.anomaliesOutsideRounds
        << " hints=" << report.hintCount
        << " outsideHints=" << report.hintsOutsideRounds
        << " killLines=" << printed
        << " killLinesOmitted=" << (report.kills.size() - printed)
        << " killsWithTeam=" << report.killsWithTeam
        << " teamQueries=" << report.teamResolveQueries;
    lines.push_back(out.str());
  }
  for (const MatchTimelineRound& round : report.rounds) {
    std::ostringstream out;
    out << "match-round index=" << round.index << " start=" << round.startServerTick
        << " win=" << round.winServerTick << " end=" << round.endServerTick
        << " winTeam=" << round.winTeam << " closed=" << (round.closed ? 1 : 0)
        << " kills=" << round.kills
        << " stalls=" << round.stalls << " teleports=" << round.teleports
        << " sharpTurns=" << round.sharpTurns;
    lines.push_back(out.str());
  }
  for (std::size_t index = 0; index < printed; ++index) {
    const MatchTimelineKill& kill = report.kills[index];
    std::ostringstream out;
    out << "match-kill tick=" << kill.serverTick << " playback=" << kill.playbackTick
        << " round=" << kill.roundIndex << " victim=" << kill.victimEntity
        << " victimUserid=" << kill.victimUserid
        << " victimName=" << traceToken(kill.victimName)
        << " attacker=" << (kill.attackerKnown ? kill.attackerUserid : -1)
        << " attackerTeam=" << kill.attackerTeam
        << " attackerName=" << traceToken(kill.attackerName)
        << " weapon=" << traceToken(kill.weapon)
        << " attackerClass=" << kill.attackerClass << " victimClass=" << kill.victimClass;
    lines.push_back(out.str());
  }
  return lines;
}

} // namespace tf2::native
