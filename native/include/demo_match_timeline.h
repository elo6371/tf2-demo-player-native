#pragma once

// I6 (2026-11-23, docs/UI-SHELL-DESIGN-2026-11-22.md section 9): the per-round
// timeline the review workspace draws.
//
// Section 9 asks for two readings on one axis: a per-round timeline whose tick
// marks are that round's kills, and a red track of the three anomaly classes the
// A2 detector finds. All three inputs already exist, but they are stamped in
// different units:
//   * game events (player_death, teamplay_round_start/win) carry the server tick
//     of the packet that delivered them;
//   * the A2 anomalies come from the entity stream and are also on the server
//     tick (DemoTickAuditCapture::observeMotionProperty takes serverTick);
//   * the player seeks by PLAYBACK tick, a different counter:
//     server = playback + (firstDataNetTick - firstDataEntryTick).
// This model puts the three on the server-tick axis and publishes that offset so
// a caller can jump to a mark without re-deriving the arithmetic. It decides
// nothing about layout or colour: drawing is the shell's job.

#include "demo_header.h"
#include "demo_motion_detect.h"

#include <cstddef>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace tf2::native {

// One kill. weapon is the death event's weapon_logclassname, which is the name
// the game itself logs (a rocket reads "tf_projectile_rocket", a world kill reads
// "world"), never an inference from the damage bits.
struct MatchTimelineKill {
  std::int32_t serverTick = 0;
  std::int32_t playbackTick = 0;  // serverTick - serverToEntryOffset (may be negative)
  std::int32_t roundIndex = -1;   // -1 = the kill happened outside any round
  std::int32_t victimEntity = -1;
  std::int32_t victimUserid = -1;
  std::int32_t attackerUserid = -1;
  bool attackerKnown = false;     // false for a world/self kill
  // The killer's team as the demo's own m_iTeamNum read it at the kill tick: 2 = RED,
  // 3 = BLU, -1 = not resolved (the recording does not carry that player's entity, or
  // the retention answered with no snapshot). The timeline draws RED kills above the
  // midline and BLU kills below, so an unknown team must stay visibly unknown rather
  // than defaulting to one side.
  std::int32_t attackerTeam = -1;
  std::int32_t victimTeam = -1;
  std::string victimName;
  std::string attackerName;
  std::string weapon;
  std::int32_t attackerClass = -1;
  std::int32_t victimClass = -1;
  // T7.2: full player_death + object_destroyed fields.
  std::int32_t attackerEntity = -1;
  std::int32_t assisterUserid = -1;
  bool assisterKnown = false;
  std::int32_t assisterTeam = -1;
  std::string assisterName;
  std::string weaponRaw;
  std::int32_t weaponId = -1;
  std::int32_t customKill = 0;
  std::int32_t damageBits = 0;
  std::int32_t deathFlags = 0;
  bool silentKill = false;
  bool crit = false;
  bool miniCrit = false;
  bool isObject = false;
  std::int32_t objectType = -1;
  bool wasBuilding = false;
};

// One round. A round's drawn segment runs from its start to the NEXT round's
// start (endServerTick), not to the win panel tick: kills keep happening while
// the panel is up and they belong to the round that just ended. winServerTick is
// kept beside it (0 = the round never reported a win) so the screen can mark both.
struct MatchTimelineRound {
  std::int32_t index = 0;
  std::int32_t startServerTick = 0;
  std::int32_t winServerTick = 0;
  // The winner as teamplay_round_win reported it: 2 = RED, 3 = BLU, -1 = the round
  // reported no win (still being played, or the recording ended inside it). Section 9
  // draws the band's top edge in the winner's colour, so this is a read of the event
  // the server sent, never an inference from who was left alive.
  std::int32_t winTeam = -1;
  std::int32_t endServerTick = 0;
  bool closed = false;            // a following round started
  std::size_t kills = 0;
  std::size_t stalls = 0;
  std::size_t teleports = 0;
  std::size_t sharpTurns = 0;
};

// Active round interval from round start/active to round_win/stalemate (leaving
// inter-round post-win/setup intervals outside segments so the timeline can show gaps).
struct RoundSegment {
  std::int32_t startTick = 0;
  std::int32_t endTick = 0;
  std::int32_t winnerTeam = 0;    // 2 = RED, 3 = BLU, 0 = draw/undecided
  bool hasWin = false;
};

struct MatchTimelineReport {
  bool valid = false;             // false: the demo carried no game events at all
  std::int32_t serverToEntryOffset = 0;
  std::int32_t firstServerTick = 0;
  std::int32_t lastServerTick = 0;
  std::size_t roundStarts = 0;
  std::size_t roundWins = 0;
  // How many rounds ended with a known winner. roundWins counts the EVENTS (a demo can
  // replay the panel), so it can exceed the number of rounds; this counts the rounds
  // whose top stripe can actually be coloured.
  std::size_t roundsWithWinTeam = 0;
  std::size_t killCount = 0;
  std::size_t killsOutsideRounds = 0;
  // anomalies are the detector's real findings (stalls + teleports, already capped by
  // A2's teleportMaxReported); hints are sharp turns, which A2 deliberately reports as
  // hints rather than anomalies. They are counted apart so the two numbers always match
  // their own trace lines instead of silently summing into one ambiguous total.
  std::size_t anomalyCount = 0;
  std::size_t anomaliesOutsideRounds = 0;
  std::size_t hintCount = 0;
  std::size_t hintsOutsideRounds = 0;
  // Team resolution is a per-kill entity snapshot query, which is not free on a long
  // recording; these two record how much of the list is actually coloured.
  std::size_t killsWithTeam = 0;
  std::size_t teamResolveQueries = 0;
  std::vector<MatchTimelineRound> rounds;
  std::vector<RoundSegment> roundSegments;
  std::vector<MatchTimelineKill> kills;
  std::size_t objectKillCount = 0;
  std::vector<MatchTimelineKill> objectKills;
};

// motion may be null: the timeline is still valid, it simply carries no anomaly
// counts, which is what a run without the census produces.
MatchTimelineReport buildMatchTimeline(const DemoNetworkSummary& summary,
                                       const MotionDetectReport* motion);

enum class DemoWeaponAimKind {
  Excluded = 0,
  Hitscan = 1,
  Projectile = 2,
};

struct DemoWeaponAimRule {
  bool aimTracked = false;
  DemoWeaponAimKind kind = DemoWeaponAimKind::Excluded;
  bool tracksHeadshots = false;
  bool countsAllyHeals = false;
  std::string canonicalKey;
  std::string displayName;
};

DemoWeaponAimRule classifyWeaponAim(const std::string& weaponName,
                                    std::int32_t weaponId = -1,
                                    std::int32_t itemDefIndex = -1);

struct DemoMatchWeaponStats {
  std::string name;
  std::int32_t weaponId = -1;
  std::uint64_t kills = 0;
  std::uint64_t damage = 0;
  std::uint64_t shots = 0;
  std::uint64_t hits = 0;
  std::uint64_t headshots = 0;
  bool aimTracked = false;
  bool highAccuracyAnomaly = false;
  DemoWeaponAimKind aimKind = DemoWeaponAimKind::Excluded;
};

struct DemoMatchClassStats {
  std::uint64_t playedTicks = 0;
  std::uint64_t kills = 0;
  std::uint64_t assists = 0;
  std::uint64_t deaths = 0;
  std::uint64_t damage = 0;
  std::uint64_t shots = 0;
  std::uint64_t hits = 0;
  std::vector<DemoMatchWeaponStats> weapons;
};

struct DemoMatchHealTarget {
  std::int32_t targetUserId = 0;
  std::int32_t targetClass = 0;
  std::string targetName;
  std::uint64_t healing = 0;
};

struct DemoMatchPlayerStats {
  std::int32_t userId = 0;
  std::int32_t team = 0;
  std::string name;
  std::uint64_t kills = 0;
  std::uint64_t assists = 0;
  std::uint64_t deaths = 0;
  std::uint64_t damage = 0;
  std::uint64_t damageTaken = 0;
  std::uint64_t healing = 0;
  std::uint64_t healthPacks = 0;
  std::uint64_t headshots = 0;
  std::uint64_t backstabs = 0;
  std::uint64_t airshots = 0;
  std::uint64_t healingReceived = 0;
  std::uint64_t ubers = 0;
  std::uint64_t drops = 0;
  std::uint64_t captures = 0;
  std::uint64_t shots = 0;
  std::uint64_t hits = 0;
  double avgUberBuildSec = 0.0;
  std::uint64_t deathsAfterCharge = 0;
  bool povInViewOnly = false;
  bool hasHighAccuracyAnomaly = false;
  std::array<std::uint64_t, 10> killsByClass{};
  std::array<std::uint64_t, 10> assistsByClass{};
  std::array<std::uint64_t, 10> deathsByClass{};
  std::vector<DemoMatchHealTarget> healTargets;
  std::array<DemoMatchClassStats, 10> classes;
};

struct DemoMatchUberEvent {
  std::int32_t tick = 0;
  std::int32_t team = 0;
  std::int32_t medicUserId = 0;
  bool dropped = false;
};

struct DemoMatchRoundStats {
  std::int32_t startTick = -1;
  std::int32_t durationTicks = -1;
  std::int32_t winner = -1;
  std::uint64_t bluWins = 0;
  std::uint64_t redWins = 0;
  std::uint64_t bluKills = 0;
  std::uint64_t redKills = 0;
  std::uint64_t bluUbers = 0;
  std::uint64_t redUbers = 0;
  std::uint64_t bluDamage = 0;
  std::uint64_t redDamage = 0;
  std::int32_t midfightWinner = 0;
};

struct DemoMatchStats {
  bool valid = false;
  std::int32_t durationTicks = 0;
  bool damageRecorded = false;
  bool healingRecorded = false;
  bool pickupsRecorded = false;
  bool customKillsRecorded = false;
  bool capturesRecorded = false;
  bool ubersRecorded = false;
  bool isStvDemo = false;
  bool accuracyRecorded = false;
  std::uint64_t kills = 0;
  std::uint64_t redWins = 0;
  std::uint64_t bluWins = 0;
  std::uint64_t redCaps = 0;
  std::uint64_t bluCaps = 0;
  std::uint64_t redMidfights = 0;
  std::uint64_t bluMidfights = 0;
  std::vector<DemoMatchPlayerStats> players;
  std::vector<DemoMatchRoundStats> rounds;
  std::vector<DemoMatchUberEvent> uberEvents;
};

DemoMatchStats buildDemoMatchStats(const DemoNetworkSummary& summary);

// Line formats (all fields space-separated, names percent-encoded so one line
// stays one record):
//   match-timeline valid=<0|1> offset=<n> first=<tick> last=<tick> rounds=<n>
//     starts=<n> wins=<n> kills=<n> outsideKills=<n> anomalies=<n>
//     outsideAnomalies=<n> killLines=<n> killLinesOmitted=<n>
//   match-round index=<n> start=<tick> win=<tick> end=<tick> closed=<0|1>
//     kills=<n> stalls=<n> teleports=<n> sharpTurns=<n>
//   match-kill tick=<serverTick> playback=<tick> round=<index| -1> victim=<entity>
//     victimUserid=<id> victimName=<token> attacker=<userid|-1>
//     attackerName=<token> weapon=<token> attackerClass=<id|-1> victimClass=<id|-1>
// includeKills=false prints only the header and the rounds; the product uses it
// so a demo with a thousand kills does not put a thousand lines in its trace.
std::vector<std::string> formatMatchTimelineLines(const MatchTimelineReport& report,
                                                  bool includeKills = true);

} // namespace tf2::native
