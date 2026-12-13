#include "demo_match_timeline.h"
#include "entity_snapshot_replay.h"

#include <algorithm>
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
    if (event.name != "player_death" || isFeignDeath(event)) continue;
    MatchTimelineKill kill;
    kill.serverTick = event.tick;
    kill.playbackTick = event.tick - report.serverToEntryOffset;
    kill.victimUserid = eventFieldInt(event, "userid");
    kill.victimEntity = eventFieldInt(event, "victim_entindex");
    kill.attackerUserid = eventFieldInt(event, "attacker");
    kill.attackerKnown = !userIdMissing(kill.attackerUserid);
    kill.weapon = eventFieldText(event, "weapon_logclassname");
    if (kill.weapon.empty()) kill.weapon = eventFieldText(event, "weapon");
    const auto victimName = nameByUserid.find(kill.victimUserid);
    if (victimName != nameByUserid.end()) kill.victimName = victimName->second;
    const auto attackerName = nameByUserid.find(kill.attackerUserid);
    if (attackerName != nameByUserid.end()) kill.attackerName = attackerName->second;
    const std::size_t owner = roundIndexForTick(report.rounds, event.tick);
    if (owner < report.rounds.size()) {
      kill.roundIndex = report.rounds[owner].index;
      ++report.rounds[owner].kills;
    } else {
      ++report.killsOutsideRounds;
    }
    ++report.killCount;
    report.kills.push_back(std::move(kill));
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
  for (MatchTimelineKill& kill : report.kills) {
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
        if (kill.attackerTeam > 0) ++report.killsWithTeam;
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
                                std::int32_t& playerClass) {
      const auto slot = entityByUserid.find(userId);
      if (slot == entityByUserid.end() || slot->second < 0
          || static_cast<std::size_t>(slot->second) >= teamStates.size()) return;
      const auto& state = teamStates[slot->second];
      std::int32_t value = -1;
      if (readEntityInt(state, "m_iTeamNum", value) && value > 0) team = value;
      if (readEntityInt(state, "m_iClass", value) && value >= 1 && value <= 9) playerClass = value;
    };
    if (kill.attackerKnown) {
      readPlayer(kill.attackerUserid, kill.attackerTeam, kill.attackerClass);
      if (kill.attackerTeam > 0) ++report.killsWithTeam;
    }
    readPlayer(kill.victimUserid, kill.victimTeam, kill.victimClass);
  }
  if (motion != nullptr) {
    report.anomalyCount = motion->anomalies.size();
    report.hintCount = motion->hints.size();
    for (const MotionAnomaly& anomaly : motion->anomalies) {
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
                               std::uint64_t kills, std::uint64_t damage) {
    auto name = eventFieldText(event, "weapon_logclassname");
    if (name.empty()) name = eventFieldText(event, "weapon");
    const auto weaponId = eventFieldInt(event, "weaponid");
    if (name.empty() && weaponId <= 0) return;
    auto weapon = std::find_if(row.weapons.begin(), row.weapons.end(),
      [&](const DemoMatchWeaponStats& value) {
        return weaponId > 0 ? value.weaponId == weaponId
          : value.weaponId <= 0 && value.name == name;
      });
    if (weapon == row.weapons.end()) {
      row.weapons.push_back({std::move(name), weaponId, kills, damage});
    } else {
      if (weapon->name.empty()) weapon->name = std::move(name);
      weapon->kills += kills;
      weapon->damage += damage;
    }
  };
  std::map<std::uint32_t, std::uint32_t> userBySlot;
  auto userSample = summary.userInfoSamples.begin();
  constexpr int kHeadshot = 1;
  constexpr int kHeadshotDecapitation = 51;
  for (const auto& event : summary.gameEvents) {
    auto serverTick = event.tick;
    if (event.tick >= 0 && static_cast<std::size_t>(event.tick) < summary.packetServerTicks.size()
        && static_cast<std::size_t>(event.tick) < summary.packetServerTickKnown.size()
        && summary.packetServerTickKnown[event.tick]) {
      serverTick = summary.packetServerTicks[event.tick];
    }
    while (userSample != summary.userInfoSamples.end() && userSample->tick <= serverTick) {
      userBySlot[userSample->entryIndex + 1] = userSample->userId;
      ++userSample;
    }
    if (event.name == "item_pickup") {
      const auto item = eventFieldText(event, "item");
      result.pickupsRecorded |= !item.empty();
      if (item.rfind("medkit_", 0) == 0 || item == "tf_health_pack") {
        if (auto* row = player(eventFieldInt(event, "userid"))) ++row->healthPacks;
      }
    } else if (event.name == "teamplay_point_captured") {
      const auto cappers = eventFieldText(event, "cappers");
      bool resolved = !cappers.empty();
      for (const unsigned char slot : cappers) {
        const auto user = userBySlot.find(slot);
        auto* row = user == userBySlot.end() ? nullptr : player(static_cast<std::int32_t>(user->second));
        if (row) ++row->captures;
        else resolved = false;
      }
      result.capturesRecorded |= resolved;
    } else if (event.name == "player_team") {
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
      }
    } else if (event.name == "player_death") {
      if (isFeignDeath(event)) continue;
      const auto customKill = eventFieldInt(event, "customkill");
      result.customKillsRecorded |= customKill >= 0;
      auto* victim = player(eventFieldInt(event, "userid"));
      if (!victim) continue;
      ++victim->deaths;
      if (auto* stats = classStats(*victim)) ++stats->deaths;
      auto* attacker = player(eventFieldInt(event, "attacker"));
      if (attacker && attacker != victim) {
        ++attacker->kills;
        if (customKill == kHeadshot || customKill == kHeadshotDecapitation) ++attacker->headshots;
        ++result.kills;
        if (auto* stats = classStats(*attacker)) {
          ++stats->kills;
          creditWeapon(*stats, event, 1, 0);
        }
        auto* assister = player(eventFieldInt(event, "assister"));
        if (assister && assister != attacker && assister != victim) {
          ++assister->assists;
          if (auto* stats = classStats(*assister)) ++stats->assists;
        }
      }
    } else if (event.name == "player_hurt") {
      const auto amount = eventFieldInt(event, "damageamount");
      if (amount <= 0) continue;
      auto* victim = player(eventFieldInt(event, "userid"));
      if (!victim) continue;
      result.damageRecorded = true;
      victim->damageTaken += amount;
      auto* attacker = player(eventFieldInt(event, "attacker"));
      if (attacker && attacker != victim) {
        attacker->damage += amount;
        if (auto* stats = classStats(*attacker)) {
          stats->damage += amount;
          creditWeapon(*stats, event, 0, amount);
        }
      }
    } else if (event.name == "player_healed") {
      const auto amount = eventFieldInt(event, "amount");
      if (amount <= 0) continue;
      auto* healer = player(eventFieldInt(event, "healer"));
      if (healer && healer->userId != eventFieldInt(event, "patient")) {
        healer->healing += amount;
        result.healingRecorded = true;
      }
    } else if (event.name == "teamplay_round_start") {
      roundStart = event.tick;
      if (firstRoundStart < 0) firstRoundStart = roundStart;
    } else if (event.name == "teamplay_round_win") {
      auto team = eventFieldInt(event, "team");
      if (team != 2 && team != 3) team = eventFieldInt(event, "winteam");
      if (team == 2) ++result.redWins;
      else if (team == 3) ++result.bluWins;
      if (team == 2 || team == 3) {
        lastRoundWin = event.tick;
        result.rounds.push_back({roundStart >= 0 && event.tick >= roundStart
          ? event.tick - roundStart : -1, team, result.bluWins, result.redWins});
        roundStart = -1;
      }
    }
  }
  while (!classIntervals.empty()) {
    finishClassInterval(classIntervals.begin()->first,
      summary.lastDataEntryTick >= 0 ? summary.lastDataEntryTick : summary.lastNetworkTick);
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
    for (auto& cls : row.classes) {
      std::stable_sort(cls.weapons.begin(), cls.weapons.end(), [](const auto& a, const auto& b) {
        return a.damage != b.damage ? a.damage > b.damage : a.kills > b.kills;
      });
    }
    result.players.push_back(std::move(row));
  }
  std::sort(result.players.begin(), result.players.end(), [](const auto& a, const auto& b) {
    if (a.team != b.team) return a.team > b.team;
    if (a.damage != b.damage) return a.damage > b.damage;
    if (a.kills != b.kills) return a.kills > b.kills;
    return a.userId < b.userId;
  });
  result.durationTicks = firstRoundStart >= 0 && lastRoundWin > firstRoundStart
    ? lastRoundWin - firstRoundStart : (std::max)(0, summary.lastDataEntryTick);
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
