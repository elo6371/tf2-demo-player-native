// demo_session.cpp -- G0-4 (2026-12-02): code motion only.
//
// Demo open, asset root, cache/hash, item schema, header/index/scan, the CA-02c
// interp index, the analysis pass and the asset-reference loop are copied here
// verbatim and in their original order. Arm-before-scan is preserved. The four
// outputs whose initializers moved (assets/cacheDirectory/hashStatus/demoSha256)
// are assigned, everything else already lives in main and travels by reference.
#include "main_internal.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <compressapi.h>
#include <future>
#include <string>
#include <vector>

#include "asset_root.h"
#include "demo_header.h"
#include "demo_playback_cache.h"
#include "entity_snapshot_replay.h"
#include "item_schema.h"
#include "main_hud.h"
#include "map_overview.h"
#include "native_ui.h"
#include "settings_store.h"
#include "timeline_hud.h"
#include "wearable_instance.h"

namespace tf2::native::main_internal {
namespace {

struct CachedAnalysis {
  MotionDetectReport report;
  DemoMotionCensus census;
  std::size_t tickBackwards = 0;
  std::size_t clockJumps = 0;
  std::size_t clockSamples = 0;
  // Store the charge flag as an integer so corrupt files cannot create an invalid bool.
  std::vector<std::array<std::int64_t, 7>> charges;
};

template<class T>
bool readCacheValue(std::istream& input, T& value) {
  return static_cast<bool>(input.read(reinterpret_cast<char*>(&value), sizeof(value)));
}

template<class T>
void writeCacheValue(std::ostream& output, const T& value) {
  output.write(reinterpret_cast<const char*>(&value), sizeof(value));
}

template<class T>
bool readCacheRows(std::istream& input, std::vector<T>& rows) {
  std::uint32_t count = 0;
  if (!readCacheValue(input, count) || count > 64u * 1024u * 1024u / sizeof(T)) return false;
  rows.resize(count);
  return count == 0 || static_cast<bool>(input.read(reinterpret_cast<char*>(rows.data()),
    static_cast<std::streamsize>(rows.size() * sizeof(T))));
}

template<class T>
void writeCacheRows(std::ostream& output, const std::vector<T>& rows) {
  if (rows.size() > 64u * 1024u * 1024u / sizeof(T)) {
    output.setstate(std::ios::failbit);
    return;
  }
  writeCacheValue(output, static_cast<std::uint32_t>(rows.size()));
  if (!rows.empty()) output.write(reinterpret_cast<const char*>(rows.data()),
    static_cast<std::streamsize>(rows.size() * sizeof(T)));
}

std::uint32_t computeCacheCrc32(const void* data, std::size_t size) {
  const auto* bytes = static_cast<const std::uint8_t*>(data);
  std::uint32_t crc = 0xFFFFFFFFu;
  for (std::size_t i = 0; i < size; ++i) {
    crc ^= bytes[i];
    for (int bit = 0; bit < 8; ++bit) {
      crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
  }
  return ~crc;
}

constexpr std::uint32_t kAnalysisCacheVersion = 0x3d414d44; // DMAD (direct-hit airshot + 15s multikill + uber drop + air headshot)
constexpr std::uint32_t kQuickAnalysisCacheVersion = 0x48414d47; // DMAI (direct-hit airshot + 15s multikill + uber drop + air headshot)

struct QuickAnalysisCache {
  tf2::native::UiMotionAnalysis motionAnalysis;
  tf2::native::UiIntegritySummary integrity;
  std::vector<tf2::native::UiPlayerName> playerNames;
  tf2::native::DemoMatchStats matchStats;
  std::int32_t firstDataEntryTick = 0;
};

bool readCacheString(std::istream& input, std::string& out, std::uint32_t maxLen = 1024u) {
  std::uint32_t len = 0;
  if (!readCacheValue(input, len) || len > maxLen) return false;
  out.resize(len);
  return len == 0 || static_cast<bool>(input.read(&out[0], static_cast<std::streamsize>(len)));
}

void writeCacheString(std::ostream& output, const std::string& s, std::uint32_t maxLen = 1024u) {
  const std::uint32_t len = static_cast<std::uint32_t>((std::min<std::size_t>)(s.size(), maxLen));
  writeCacheValue(output, len);
  if (len > 0) output.write(s.data(), static_cast<std::streamsize>(len));
}

bool readUiAnomalies(std::istream& input, std::vector<tf2::native::UiMotionAnomaly>& rows) {
  std::uint32_t count = 0;
  if (!readCacheValue(input, count) || count > 65536u) return false;
  rows.resize(count);
  for (auto& r : rows) {
    if (!readCacheValue(input, r.kind) || !readCacheValue(input, r.startTick)
        || !readCacheValue(input, r.endTick) || !readCacheValue(input, r.durationTicks)
        || !readCacheValue(input, r.entity) || !readCacheValue(input, r.metric)
        || !readCacheValue(input, r.severity) || !readCacheValue(input, r.confidence)
        || !readCacheValue(input, r.userId) || !readCacheValue(input, r.associatedKills)
        || !readCacheValue(input, r.peakAngularVel) || !readCacheValue(input, r.minAngularError)
        || !readCacheValue(input, r.snapBackResidual)
        || !readCacheString(input, r.contextTag)) return false;
  }
  return true;
}

void writeUiAnomalies(std::ostream& output, const std::vector<tf2::native::UiMotionAnomaly>& rows) {
  const std::uint32_t count = static_cast<std::uint32_t>((std::min<std::size_t>)(rows.size(), 65536u));
  writeCacheValue(output, count);
  for (std::uint32_t i = 0; i < count; ++i) {
    const auto& r = rows[i];
    writeCacheValue(output, r.kind);
    writeCacheValue(output, r.startTick);
    writeCacheValue(output, r.endTick);
    writeCacheValue(output, r.durationTicks);
    writeCacheValue(output, r.entity);
    writeCacheValue(output, r.metric);
    writeCacheValue(output, r.severity);
    writeCacheValue(output, r.confidence);
    writeCacheValue(output, r.userId);
    writeCacheValue(output, r.associatedKills);
    writeCacheValue(output, r.peakAngularVel);
    writeCacheValue(output, r.minAngularError);
    writeCacheValue(output, r.snapBackResidual);
    writeCacheString(output, r.contextTag);
  }
}

bool readQuickAnalysisCache(const std::filesystem::path& path, QuickAnalysisCache& cache) {
  std::error_code error;
  const auto fsize = std::filesystem::file_size(path, error);
  if (fsize < 16u || fsize > 32u * 1024u * 1024u || error) return false;
  std::ifstream fileIn(path, std::ios::binary);
  std::uint32_t version = 0, rawSize = 0, compSize = 0, storedCrc = 0;
  if (!readCacheValue(fileIn, version) || version != kQuickAnalysisCacheVersion
      || !readCacheValue(fileIn, rawSize) || !readCacheValue(fileIn, compSize)
      || !readCacheValue(fileIn, storedCrc)
      || rawSize == 0u || rawSize > 32u * 1024u * 1024u) return false;
  std::string rawBuf(rawSize, static_cast<char>(0));
  if (compSize == 0u) {
    if (!fileIn.read(rawBuf.data(), static_cast<std::streamsize>(rawSize))) return false;
  } else {
    if (compSize > 32u * 1024u * 1024u) return false;
    std::vector<std::uint8_t> compBuf(compSize);
    if (!fileIn.read(reinterpret_cast<char*>(compBuf.data()), static_cast<std::streamsize>(compSize))) return false;
    DECOMPRESSOR_HANDLE dh = nullptr;
    if (!CreateDecompressor(COMPRESS_ALGORITHM_MSZIP, nullptr, &dh) || !dh) return false;
    SIZE_T written = 0;
    const bool ok = Decompress(dh, compBuf.data(), compBuf.size(), rawBuf.data(), rawBuf.size(), &written) && written == rawSize;
    CloseDecompressor(dh);
    if (!ok) return false;
  }
  if (computeCacheCrc32(rawBuf.data(), rawBuf.size()) != storedCrc) return false;
  std::istringstream input(rawBuf, std::ios::binary);
  std::uint32_t innerVer = 0;
  if (!readCacheValue(input, innerVer) || innerVer != kQuickAnalysisCacheVersion) return false;
  if (!readCacheValue(input, cache.firstDataEntryTick)) return false;
  std::array<std::uint64_t, 5> mCounts{};
  if (!readCacheValue(input, mCounts)
      || !readUiAnomalies(input, cache.motionAnalysis.anomalies)
      || !readUiAnomalies(input, cache.motionAnalysis.hints)) return false;
  cache.motionAnalysis.valid = true;
  cache.motionAnalysis.stalls = static_cast<std::size_t>(mCounts[0]);
  cache.motionAnalysis.teleports = static_cast<std::size_t>(mCounts[1]);
  cache.motionAnalysis.sharpTurns = static_cast<std::size_t>(mCounts[2]);
  cache.motionAnalysis.sceneResets = static_cast<std::size_t>(mCounts[3]);
  cache.motionAnalysis.teleportsOmitted = static_cast<std::size_t>(mCounts[4]);
  std::uint8_t integValid = 0;
  std::array<std::uint64_t, 8> iCounts{};
  if (!readCacheValue(input, integValid) || !readCacheValue(input, cache.integrity.ticks)
      || !readCacheValue(input, iCounts)) return false;
  cache.integrity.valid = integValid != 0;
  cache.integrity.tickBackwards = static_cast<std::size_t>(iCounts[0]);
  cache.integrity.clockJumps = static_cast<std::size_t>(iCounts[1]);
  cache.integrity.clockSamples = static_cast<std::size_t>(iCounts[2]);
  cache.integrity.stalls = static_cast<std::size_t>(iCounts[3]);
  cache.integrity.anomalyCount = static_cast<std::size_t>(iCounts[4]);
  cache.integrity.hintCount = static_cast<std::size_t>(iCounts[5]);
  cache.integrity.killCount = static_cast<std::size_t>(iCounts[6]);
  cache.integrity.roundCount = static_cast<std::size_t>(iCounts[7]);
  std::uint32_t nameCount = 0;
  if (!readCacheValue(input, nameCount) || nameCount > 2048u) return false;
  cache.playerNames.resize(nameCount);
  for (auto& pn : cache.playerNames) {
    std::uint8_t alive = 0;
    if (!readCacheValue(input, pn.entity) || !readCacheString(input, pn.name)
        || !readCacheValue(input, pn.team) || !readCacheValue(input, pn.cls)
        || !readCacheValue(input, pn.health) || !readCacheValue(input, pn.maxHealth)
        || !readCacheValue(input, alive)) return false;
    pn.alive = alive != 0;
  }
  std::uint32_t msFlags = 0;
  auto& ms = cache.matchStats;
  if (!readCacheValue(input, msFlags) || !readCacheValue(input, ms.durationTicks)
      || !readCacheValue(input, ms.kills) || !readCacheValue(input, ms.redWins)
      || !readCacheValue(input, ms.bluWins) || !readCacheValue(input, ms.redCaps)
      || !readCacheValue(input, ms.bluCaps) || !readCacheValue(input, ms.redMidfights)
      || !readCacheValue(input, ms.bluMidfights)) return false;
  ms.valid = (msFlags & 1u) != 0;
  ms.damageRecorded = (msFlags & 2u) != 0;
  ms.healingRecorded = (msFlags & 4u) != 0;
  ms.pickupsRecorded = (msFlags & 8u) != 0;
  ms.customKillsRecorded = (msFlags & 16u) != 0;
  ms.capturesRecorded = (msFlags & 32u) != 0;
  ms.ubersRecorded = (msFlags & 64u) != 0;
  ms.isStvDemo = (msFlags & 128u) != 0;
  ms.accuracyRecorded = (msFlags & 256u) != 0;
  std::uint32_t pCount = 0;
  if (!readCacheValue(input, pCount) || pCount > 512u) return false;
  ms.players.resize(pCount);
  for (auto& p : ms.players) {
    std::uint8_t pFlags = 0;
    if (!readCacheValue(input, p.userId) || !readCacheValue(input, p.team)
        || !readCacheString(input, p.name)
        || !readCacheValue(input, p.kills) || !readCacheValue(input, p.assists)
        || !readCacheValue(input, p.deaths) || !readCacheValue(input, p.damage)
        || !readCacheValue(input, p.damageTaken) || !readCacheValue(input, p.healing)
        || !readCacheValue(input, p.healthPacks) || !readCacheValue(input, p.headshots)
        || !readCacheValue(input, p.backstabs) || !readCacheValue(input, p.airshots)
        || !readCacheValue(input, p.healingReceived)
        || !readCacheValue(input, p.ubers) || !readCacheValue(input, p.drops)
        || !readCacheValue(input, p.captures) || !readCacheValue(input, p.shots)
        || !readCacheValue(input, p.hits) || !readCacheValue(input, p.avgUberBuildSec)
        || !readCacheValue(input, p.deathsAfterCharge)
        || !readCacheValue(input, p.killsByClass) || !readCacheValue(input, p.assistsByClass)
        || !readCacheValue(input, p.deathsByClass) || !readCacheValue(input, pFlags)) return false;
    p.povInViewOnly = (pFlags & 1u) != 0;
    p.hasHighAccuracyAnomaly = (pFlags & 2u) != 0;
    std::uint32_t htCount = 0;
    if (!readCacheValue(input, htCount) || htCount > 128u) return false;
    p.healTargets.resize(htCount);
    for (auto& ht : p.healTargets) {
      if (!readCacheValue(input, ht.targetUserId) || !readCacheValue(input, ht.targetClass)
          || !readCacheString(input, ht.targetName) || !readCacheValue(input, ht.healing)) return false;
    }
    for (auto& c : p.classes) {
      std::uint32_t wCount = 0;
      if (!readCacheValue(input, c.playedTicks) || !readCacheValue(input, c.kills)
          || !readCacheValue(input, c.assists) || !readCacheValue(input, c.deaths)
          || !readCacheValue(input, c.damage) || !readCacheValue(input, c.shots)
          || !readCacheValue(input, c.hits) || !readCacheValue(input, wCount) || wCount > 128u) return false;
      c.weapons.resize(wCount);
      for (auto& w : c.weapons) {
        std::uint8_t wFlags = 0;
        std::int32_t aimKind = 0;
        if (!readCacheString(input, w.name) || !readCacheValue(input, w.weaponId)
            || !readCacheValue(input, w.kills) || !readCacheValue(input, w.damage)
            || !readCacheValue(input, w.shots) || !readCacheValue(input, w.hits)
            || !readCacheValue(input, w.headshots) || !readCacheValue(input, wFlags)
            || !readCacheValue(input, aimKind)) return false;
        w.aimTracked = (wFlags & 1u) != 0;
        w.highAccuracyAnomaly = (wFlags & 2u) != 0;
        w.aimKind = static_cast<tf2::native::DemoWeaponAimKind>(aimKind);
      }
    }
  }
  std::uint32_t rCount = 0;
  if (!readCacheValue(input, rCount) || rCount > 512u) return false;
  ms.rounds.resize(rCount);
  for (auto& rd : ms.rounds) {
    if (!readCacheValue(input, rd.startTick) || !readCacheValue(input, rd.durationTicks) || !readCacheValue(input, rd.winner)
        || !readCacheValue(input, rd.bluWins) || !readCacheValue(input, rd.redWins)
        || !readCacheValue(input, rd.bluKills) || !readCacheValue(input, rd.redKills)
        || !readCacheValue(input, rd.bluUbers) || !readCacheValue(input, rd.redUbers)
        || !readCacheValue(input, rd.bluDamage) || !readCacheValue(input, rd.redDamage)
        || !readCacheValue(input, rd.midfightWinner)) return false;
  }
  std::uint32_t ueCount = 0;
  if (!readCacheValue(input, ueCount) || ueCount > 1024u) return false;
  ms.uberEvents.resize(ueCount);
  for (auto& ue : ms.uberEvents) {
    std::uint8_t dr = 0;
    if (!readCacheValue(input, ue.tick) || !readCacheValue(input, ue.team)
        || !readCacheValue(input, ue.medicUserId) || !readCacheValue(input, dr)) return false;
    ue.dropped = dr != 0;
  }
  return input.peek() == std::char_traits<char>::eof();
}

bool writeQuickAnalysisCache(const std::filesystem::path& path, const QuickAnalysisCache& cache) {
  std::error_code error;
  std::filesystem::create_directories(path.parent_path(), error);
  if (error) return false;
  wchar_t temporary[MAX_PATH]{};
  if (!GetTempFileNameW(path.parent_path().c_str(), L"tfq", 0, temporary)) return false;
  std::ostringstream output(std::ios::binary);
  writeCacheValue(output, kQuickAnalysisCacheVersion);
  writeCacheValue(output, cache.firstDataEntryTick);
  writeCacheValue(output, std::array<std::uint64_t, 5>{
    cache.motionAnalysis.stalls, cache.motionAnalysis.teleports,
    cache.motionAnalysis.sharpTurns, cache.motionAnalysis.sceneResets,
    cache.motionAnalysis.teleportsOmitted});
  writeUiAnomalies(output, cache.motionAnalysis.anomalies);
  writeUiAnomalies(output, cache.motionAnalysis.hints);
  writeCacheValue(output, static_cast<std::uint8_t>(cache.integrity.valid ? 1u : 0u));
  writeCacheValue(output, cache.integrity.ticks);
  writeCacheValue(output, std::array<std::uint64_t, 8>{
    cache.integrity.tickBackwards, cache.integrity.clockJumps,
    cache.integrity.clockSamples, cache.integrity.stalls,
    cache.integrity.anomalyCount, cache.integrity.hintCount,
    cache.integrity.killCount, cache.integrity.roundCount});
  const std::uint32_t nameCount = static_cast<std::uint32_t>((std::min<std::size_t>)(cache.playerNames.size(), 2048u));
  writeCacheValue(output, nameCount);
  for (std::uint32_t i = 0; i < nameCount; ++i) {
    const auto& pn = cache.playerNames[i];
    writeCacheValue(output, pn.entity);
    writeCacheString(output, pn.name);
    writeCacheValue(output, pn.team);
    writeCacheValue(output, pn.cls);
    writeCacheValue(output, pn.health);
    writeCacheValue(output, pn.maxHealth);
    writeCacheValue(output, static_cast<std::uint8_t>(pn.alive ? 1u : 0u));
  }
  const auto& ms = cache.matchStats;
  const std::uint32_t msFlags = (ms.valid ? 1u : 0u) | (ms.damageRecorded ? 2u : 0u)
    | (ms.healingRecorded ? 4u : 0u) | (ms.pickupsRecorded ? 8u : 0u)
    | (ms.customKillsRecorded ? 16u : 0u) | (ms.capturesRecorded ? 32u : 0u)
    | (ms.ubersRecorded ? 64u : 0u) | (ms.isStvDemo ? 128u : 0u)
    | (ms.accuracyRecorded ? 256u : 0u);
  writeCacheValue(output, msFlags);
  writeCacheValue(output, ms.durationTicks);
  writeCacheValue(output, ms.kills);
  writeCacheValue(output, ms.redWins);
  writeCacheValue(output, ms.bluWins);
  writeCacheValue(output, ms.redCaps);
  writeCacheValue(output, ms.bluCaps);
  writeCacheValue(output, ms.redMidfights);
  writeCacheValue(output, ms.bluMidfights);
  const std::uint32_t pCount = static_cast<std::uint32_t>((std::min<std::size_t>)(ms.players.size(), 512u));
  writeCacheValue(output, pCount);
  for (std::uint32_t i = 0; i < pCount; ++i) {
    const auto& p = ms.players[i];
    writeCacheValue(output, p.userId);
    writeCacheValue(output, p.team);
    writeCacheString(output, p.name);
    writeCacheValue(output, p.kills);
    writeCacheValue(output, p.assists);
    writeCacheValue(output, p.deaths);
    writeCacheValue(output, p.damage);
    writeCacheValue(output, p.damageTaken);
    writeCacheValue(output, p.healing);
    writeCacheValue(output, p.healthPacks);
    writeCacheValue(output, p.headshots);
    writeCacheValue(output, p.backstabs);
    writeCacheValue(output, p.airshots);
    writeCacheValue(output, p.healingReceived);
    writeCacheValue(output, p.ubers);
    writeCacheValue(output, p.drops);
    writeCacheValue(output, p.captures);
    writeCacheValue(output, p.shots);
    writeCacheValue(output, p.hits);
    writeCacheValue(output, p.avgUberBuildSec);
    writeCacheValue(output, p.deathsAfterCharge);
    writeCacheValue(output, p.killsByClass);
    writeCacheValue(output, p.assistsByClass);
    writeCacheValue(output, p.deathsByClass);
    const std::uint8_t pFlags = static_cast<std::uint8_t>(
      (p.povInViewOnly ? 1u : 0u) | (p.hasHighAccuracyAnomaly ? 2u : 0u));
    writeCacheValue(output, pFlags);
    const std::uint32_t htCount = static_cast<std::uint32_t>((std::min<std::size_t>)(p.healTargets.size(), 128u));
    writeCacheValue(output, htCount);
    for (std::uint32_t hi = 0; hi < htCount; ++hi) {
      writeCacheValue(output, p.healTargets[hi].targetUserId);
      writeCacheValue(output, p.healTargets[hi].targetClass);
      writeCacheString(output, p.healTargets[hi].targetName);
      writeCacheValue(output, p.healTargets[hi].healing);
    }
    for (const auto& c : p.classes) {
      writeCacheValue(output, c.playedTicks);
      writeCacheValue(output, c.kills);
      writeCacheValue(output, c.assists);
      writeCacheValue(output, c.deaths);
      writeCacheValue(output, c.damage);
      writeCacheValue(output, c.shots);
      writeCacheValue(output, c.hits);
      const std::uint32_t wCount = static_cast<std::uint32_t>((std::min<std::size_t>)(c.weapons.size(), 128u));
      writeCacheValue(output, wCount);
      for (std::uint32_t wi = 0; wi < wCount; ++wi) {
        const auto& w = c.weapons[wi];
        writeCacheString(output, w.name);
        writeCacheValue(output, w.weaponId);
        writeCacheValue(output, w.kills);
        writeCacheValue(output, w.damage);
        writeCacheValue(output, w.shots);
        writeCacheValue(output, w.hits);
        writeCacheValue(output, w.headshots);
        const std::uint8_t wFlags = static_cast<std::uint8_t>(
          (w.aimTracked ? 1u : 0u) | (w.highAccuracyAnomaly ? 2u : 0u));
        writeCacheValue(output, wFlags);
        writeCacheValue(output, static_cast<std::int32_t>(w.aimKind));
      }
    }
  }
  const std::uint32_t rCount = static_cast<std::uint32_t>((std::min<std::size_t>)(ms.rounds.size(), 512u));
  writeCacheValue(output, rCount);
  for (std::uint32_t i = 0; i < rCount; ++i) {
    const auto& rd = ms.rounds[i];
    writeCacheValue(output, rd.startTick);
    writeCacheValue(output, rd.durationTicks);
    writeCacheValue(output, rd.winner);
    writeCacheValue(output, rd.bluWins);
    writeCacheValue(output, rd.redWins);
    writeCacheValue(output, rd.bluKills);
    writeCacheValue(output, rd.redKills);
    writeCacheValue(output, rd.bluUbers);
    writeCacheValue(output, rd.redUbers);
    writeCacheValue(output, rd.bluDamage);
    writeCacheValue(output, rd.redDamage);
    writeCacheValue(output, rd.midfightWinner);
  }
  const std::uint32_t ueCount = static_cast<std::uint32_t>((std::min<std::size_t>)(ms.uberEvents.size(), 1024u));
  writeCacheValue(output, ueCount);
  for (std::uint32_t ui = 0; ui < ueCount; ++ui) {
    writeCacheValue(output, ms.uberEvents[ui].tick);
    writeCacheValue(output, ms.uberEvents[ui].team);
    writeCacheValue(output, ms.uberEvents[ui].medicUserId);
    writeCacheValue(output, static_cast<std::uint8_t>(ms.uberEvents[ui].dropped ? 1u : 0u));
  }
  const std::string raw = output.str();
  std::vector<std::uint8_t> compBuf;
  std::uint32_t compSize = 0u;
  COMPRESSOR_HANDLE ch = nullptr;
  if (CreateCompressor(COMPRESS_ALGORITHM_MSZIP, nullptr, &ch) && ch) {
    SIZE_T needed = 0;
    Compress(ch, raw.data(), raw.size(), nullptr, 0, &needed);
    if (needed > 0 && needed < raw.size()) {
      compBuf.resize(needed);
      SIZE_T outSz = 0;
      if (Compress(ch, raw.data(), raw.size(), compBuf.data(), compBuf.size(), &outSz) && outSz < raw.size()) {
        compBuf.resize(outSz);
        compSize = static_cast<std::uint32_t>(outSz);
      }
    }
    CloseCompressor(ch);
  }
  std::ofstream fileOut(temporary, std::ios::binary | std::ios::trunc);
  const std::uint32_t rawSize = static_cast<std::uint32_t>(raw.size());
  const std::uint32_t rawCrc = computeCacheCrc32(raw.data(), raw.size());
  writeCacheValue(fileOut, kQuickAnalysisCacheVersion);
  writeCacheValue(fileOut, rawSize);
  writeCacheValue(fileOut, compSize);
  writeCacheValue(fileOut, rawCrc);
  if (compSize > 0u) {
    fileOut.write(reinterpret_cast<const char*>(compBuf.data()), static_cast<std::streamsize>(compSize));
  } else {
    fileOut.write(raw.data(), static_cast<std::streamsize>(raw.size()));
  }
  fileOut.close();
  if (fileOut && MoveFileExW(temporary, path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    return true;
  }
  DeleteFileW(temporary);
  return false;
}

bool readAnomalyRows(std::istream& input, std::vector<MotionAnomaly>& rows) {
  std::uint32_t count = 0;
  if (!readCacheValue(input, count) || count > 65536u) return false;
  rows.resize(count);
  for (auto& row : rows) {
    std::int32_t kind = 0;
    std::int32_t sev = 0;
    std::int32_t conf = 0;
    std::uint32_t tagLen = 0;
    if (!readCacheValue(input, kind)
        || !readCacheValue(input, row.startTick)
        || !readCacheValue(input, row.endTick)
        || !readCacheValue(input, row.durationTicks)
        || !readCacheValue(input, row.entity)
        || !readCacheValue(input, row.metric)
        || !readCacheValue(input, row.userId)
        || !readCacheValue(input, sev)
        || !readCacheValue(input, conf)
        || !readCacheValue(input, row.associatedKills)
        || !readCacheValue(input, row.peakAngularVel)
        || !readCacheValue(input, row.minAngularError)
        || !readCacheValue(input, row.snapBackResidual)
        || !readCacheValue(input, tagLen) || tagLen > 1024u) return false;
    row.kind = static_cast<MotionAnomalyKind>(kind);
    row.severity = static_cast<AnomalySeverity>(sev);
    row.confidence = conf;
    row.contextTag.resize(tagLen);
    if (tagLen > 0 && !input.read(&row.contextTag[0], static_cast<std::streamsize>(tagLen))) {
      return false;
    }
  }
  return true;
}

void writeAnomalyRows(std::ostream& output, const std::vector<MotionAnomaly>& rows) {
  if (rows.size() > 65536u) {
    output.setstate(std::ios::failbit);
    return;
  }
  writeCacheValue(output, static_cast<std::uint32_t>(rows.size()));
  for (const auto& row : rows) {
    writeCacheValue(output, static_cast<std::int32_t>(row.kind));
    writeCacheValue(output, row.startTick);
    writeCacheValue(output, row.endTick);
    writeCacheValue(output, row.durationTicks);
    writeCacheValue(output, row.entity);
    writeCacheValue(output, row.metric);
    writeCacheValue(output, row.userId);
    writeCacheValue(output, static_cast<std::int32_t>(row.severity));
    writeCacheValue(output, static_cast<std::int32_t>(row.confidence));
    writeCacheValue(output, row.associatedKills);
    writeCacheValue(output, row.peakAngularVel);
    writeCacheValue(output, row.minAngularError);
    writeCacheValue(output, row.snapBackResidual);
    const std::uint32_t tagLen = static_cast<std::uint32_t>((std::min<std::size_t>)(row.contextTag.size(), 1024u));
    writeCacheValue(output, tagLen);
    if (tagLen > 0) output.write(row.contextTag.data(), static_cast<std::streamsize>(tagLen));
  }
}

bool readAnalysisCache(const std::filesystem::path& path, CachedAnalysis& cache) {
  std::error_code error;
  const auto fsize = std::filesystem::file_size(path, error);
  if (fsize < 16u || fsize > 128u * 1024u * 1024u || error) return false;
  std::ifstream fileIn(path, std::ios::binary);
  std::uint32_t version = 0, rawSize = 0, compSize = 0, storedCrc = 0;
  if (!readCacheValue(fileIn, version) || version != kAnalysisCacheVersion
      || !readCacheValue(fileIn, rawSize) || !readCacheValue(fileIn, compSize)
      || !readCacheValue(fileIn, storedCrc)
      || rawSize == 0u || rawSize > 128u * 1024u * 1024u) return false;
  std::string rawBuf(rawSize, static_cast<char>(0));
  if (compSize == 0u) {
    if (!fileIn.read(rawBuf.data(), static_cast<std::streamsize>(rawSize))) return false;
  } else {
    if (compSize > 128u * 1024u * 1024u) return false;
    std::vector<std::uint8_t> compBuf(compSize);
    if (!fileIn.read(reinterpret_cast<char*>(compBuf.data()), static_cast<std::streamsize>(compSize))) return false;
    DECOMPRESSOR_HANDLE dh = nullptr;
    if (!CreateDecompressor(COMPRESS_ALGORITHM_MSZIP, nullptr, &dh) || !dh) return false;
    SIZE_T written = 0;
    const bool ok = Decompress(dh, compBuf.data(), compBuf.size(), rawBuf.data(), rawBuf.size(), &written) && written == rawSize;
    CloseDecompressor(dh);
    if (!ok) return false;
  }
  if (computeCacheCrc32(rawBuf.data(), rawBuf.size()) != storedCrc) return false;
  std::istringstream input(rawBuf, std::ios::binary);
  std::uint32_t players = 0;
  std::array<std::uint64_t, 8> counters{};
  if (!readCacheValue(input, version) || version != kAnalysisCacheVersion
      || !readCacheValue(input, counters)
      || !readAnomalyRows(input, cache.report.anomalies)
      || !readAnomalyRows(input, cache.report.hints)
      || !readCacheRows(input, cache.census.lifeEdges)
      || !readCacheRows(input, cache.census.turnRates)
      || !readCacheRows(input, cache.charges)
      || !readCacheValue(input, players) || players > 2048) return false;
  for (std::uint32_t i = 0; i < players; ++i) {
    std::int32_t slot = -1;
    if (!readCacheValue(input, slot) || slot < 0 || slot >= 2048
        || cache.census.playerSpans.count(slot)
        || !readCacheRows(input, cache.census.playerSpans[slot])) return false;
  }
  const auto validRow = [](const MotionAnomaly& row) {
    return row.kind >= MotionAnomalyKind::Stall && row.kind <= MotionAnomalyKind::AirHeadshot
      && row.startTick >= 0 && row.endTick >= row.startTick && std::isfinite(row.metric);
  };
  if (input.peek() != std::char_traits<char>::eof()
      || !std::all_of(cache.report.anomalies.begin(), cache.report.anomalies.end(), validRow)
      || !std::all_of(cache.report.hints.begin(), cache.report.hints.end(), validRow)) return false;
  cache.report.stalls = static_cast<std::size_t>(counters[0]);
  cache.report.teleports = static_cast<std::size_t>(counters[1]);
  cache.report.sharpTurns = static_cast<std::size_t>(counters[2]);
  cache.report.sceneResets = static_cast<std::size_t>(counters[3]);
  cache.report.teleportsOmitted = static_cast<std::size_t>(counters[4]);
  cache.tickBackwards = static_cast<std::size_t>(counters[5]);
  cache.clockJumps = static_cast<std::size_t>(counters[6]);
  cache.clockSamples = static_cast<std::size_t>(counters[7]);
  return true;
}

[[maybe_unused]] bool writeAnalysisCache(const std::filesystem::path& path, const MotionDetectReport& report,
    const DemoMotionCensus& census, const std::vector<DemoFxChargeEdge>& charges,
    const DemoTickAuditReport& audit) {
  std::error_code error;
  std::filesystem::create_directories(path.parent_path(), error);
  if (error) return false;
  wchar_t temporary[MAX_PATH]{};
  if (!GetTempFileNameW(path.parent_path().c_str(), L"tfa", 0, temporary)) return false;
  std::ostringstream output(std::ios::binary);
  writeCacheValue(output, kAnalysisCacheVersion);
  writeCacheValue(output, std::array<std::uint64_t, 8>{report.stalls, report.teleports,
    report.sharpTurns, report.sceneResets, report.teleportsOmitted,
    audit.tickBackwards, audit.clockJumps, audit.clockSamples});
  writeAnomalyRows(output, report.anomalies);
  writeAnomalyRows(output, report.hints);
  writeCacheRows(output, census.lifeEdges);
  writeCacheRows(output, census.turnRates);
  std::vector<std::array<std::int64_t, 7>> cachedCharges;
  cachedCharges.reserve(charges.size());
  for (const auto& edge : charges) {
    cachedCharges.push_back({edge.tick, edge.medigun, edge.owner, edge.target,
      edge.item, edge.ownerTeam, edge.on ? 1 : 0});
  }
  writeCacheRows(output, cachedCharges);
  writeCacheValue(output, static_cast<std::uint32_t>(census.playerSpans.size()));
  for (const auto& [slot, spans] : census.playerSpans) {
    writeCacheValue(output, slot);
    writeCacheRows(output, spans);
  }
  const std::string rawStr = output.str();
  std::vector<std::uint8_t> compBuf;
  std::uint32_t compSize = 0u;
  if (!rawStr.empty() && rawStr.size() <= 128u * 1024u * 1024u) {
    COMPRESSOR_HANDLE ch = nullptr;
    if (CreateCompressor(COMPRESS_ALGORITHM_MSZIP, nullptr, &ch) && ch) {
      SIZE_T needed = 0;
      if (!Compress(ch, rawStr.data(), rawStr.size(), nullptr, 0, &needed)
          && GetLastError() == ERROR_INSUFFICIENT_BUFFER && needed > 0) {
        compBuf.resize(needed);
        SIZE_T written = 0;
        if (Compress(ch, rawStr.data(), rawStr.size(), compBuf.data(), compBuf.size(), &written)
            && written > 0 && written < rawStr.size()) {
          compSize = static_cast<std::uint32_t>(written);
        }
      }
      CloseCompressor(ch);
    }
  }
  std::ofstream fileOut(std::filesystem::path(temporary), std::ios::binary | std::ios::trunc);
  if (!fileOut) {
    DeleteFileW(temporary);
    return false;
  }
  const auto rawSize = static_cast<std::uint32_t>(rawStr.size());
  const std::uint32_t rawCrc = computeCacheCrc32(rawStr.data(), rawStr.size());
  writeCacheValue(fileOut, kAnalysisCacheVersion);
  writeCacheValue(fileOut, rawSize);
  writeCacheValue(fileOut, compSize);
  writeCacheValue(fileOut, rawCrc);
  if (compSize > 0u) {
    fileOut.write(reinterpret_cast<const char*>(compBuf.data()), static_cast<std::streamsize>(compSize));
  } else {
    fileOut.write(rawStr.data(), static_cast<std::streamsize>(rawStr.size()));
  }
  fileOut.flush();
  const bool writeOk = static_cast<bool>(fileOut);
  fileOut.close();
  if (writeOk && MoveFileExW(temporary, path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
  DeleteFileW(temporary);
  return false;
}

}  // namespace

DemoSessionStatus openDemoSession(DemoSession& session, const DemoSessionRequest& request) {
  const auto& commandDemo = request.demoPath;
  const auto& candidates = request.candidates;
  const auto& commandTfRoot = request.requestedTfRoot;
  const auto& fallbackTfRoot = request.fallbackTfRoot;
  auto& nativeUi = request.nativeUi;
  auto& g_timelineReview = request.timelineReview;
  auto& g_timelineReviewOffset = request.timelineReviewOffset;
  auto& g_timelineReviewOpenedByArgument = request.timelineReviewOpenedByArgument;
  const bool demoTickAuditRequested = request.demoTickAuditRequested;
  const bool analysisScanEnabled = request.analysisScanEnabled;
  const bool wearableCaptureEnabled = request.wearableCaptureEnabled;
  const bool tickPhasePure = request.tickPhasePure;
  const bool entityInterp = request.entityInterp;
  const bool entityInterpTrace = request.entityInterpTrace;
  const int resultsSelectCli = request.resultsSelectCli;
  const int hudReview = request.hudReview;
  const int hudTimelineFocus = request.hudTimelineFocus;
  auto& assets = session.assets;
  auto& cacheStatus = session.cacheStatus;
  auto& cacheDirectory = session.cacheDirectory;
  auto& hashStatus = session.hashStatus;
  auto& demoSha256 = session.demoSha256;
  auto& itemSchemaStatus = session.itemSchemaStatus;
  auto& itemSchema = session.itemSchema;
  auto& demoHeader = session.header;
  auto& demoIndex = session.index;
  auto& demoNetworkSummary = session.networkSummary;
  auto& g_entityInterpIndex = session.interpIndex;
  auto& g_entityInterpLimits = session.interpLimits;
  tf2::native::DemoTickAuditCapture demoTickAuditCapture;
  auto& wearableSlotCapture = session.wearableSlotCapture;
  auto& modelLooseHits = session.modelLooseHits;
  auto& modelVpkHits = session.modelVpkHits;
  auto& modelUnknownPaths = session.modelUnknownPaths;
  auto& itemSchemaHits = session.itemSchemaHits;
  auto& itemSchemaMisses = session.itemSchemaMisses;
  if (session.progressiveLoader) {
    session.progressiveLoader->cancel();
    session.progressiveLoader.reset();
  }
  g_analysisResultRows.clear();
  demoNetworkSummary = {};
  demoIndex = {};
  g_entityInterpIndex = {};
  session.cachedMatchStats = {};
  const double sessionStartMs = traceNowMs();
  double openDemoMs = 0.0;
  double scanMs = 0.0;
  double postScanMs = 0.0;
  if (!commandDemo.empty()) {
    if (request.importProgress && !request.importProgress(1)) return DemoSessionStatus::DemoOpenFailed;
    // T93-A (T85 defect A): this call's result used to be discarded. A --demo
    // that could not be opened then produced a normal-looking run -- the default
    // map loaded, the window opened, no error was printed, exit 0 (measured on
    // `no-such.dem`, whose name never even appeared in the trace). A named demo
    // that cannot be opened is a hard refusal, decided HERE: before the window,
    // before the VPK pass, before the 17-20 s of resource startup the T85 audit
    // timed. Reported twice, because two callers need different things -- stderr
    // for a script that only reads exit status and stderr, the trace for the gate.
    const double openDemoStartMs = traceNowMs();
    const bool demoOpened = nativeUi.openDemo(commandDemo);
    openDemoMs = traceNowMs() - openDemoStartMs;
    // D2D step 3: the startup window keeps the ImportReview state until a row
    // click, so it asks for the scan without confirming the import. The legacy
    // startup path keeps confirming, unchanged.
    if (request.confirmAfterOpen && demoOpened
        && nativeUi.snapshot().screen == tf2::native::UiScreen::ImportReview) {
      nativeUi.confirmImport();
    }
    if (!demoOpened) {
      const std::string demoError = nativeUi.snapshot().error;
      traceFmt("demo: open failed path=%s reason=%s",
        commandDemo.u8string().c_str(), demoError.c_str());
      std::fprintf(stderr, "demo open failed: %s: %s\n",
        commandDemo.u8string().c_str(), demoError.c_str());
      std::fflush(stderr);
      return DemoSessionStatus::DemoOpenFailed;
    }
  }
  assets = tf2::native::AssetRoot::findInstalled(candidates);
  traceFmt("resources: requested=%s tf_root=%s valid=%d",
    commandTfRoot.empty() ? "-" : commandTfRoot.u8string().c_str(),
    assets.tfDirectory.empty() ? "-" : assets.tfDirectory.u8string().c_str(),
    assets.valid() ? 1 : 0);
  nativeUi.setTfRoot(assets.valid() ? assets.tfDirectory : fallbackTfRoot);
  // E11: the class-icon chain reads materials out of this same install.
  tf2::native::mapOverviewSetTfRoot(assets.valid() ? assets.tfDirectory.u8string()
    : fallbackTfRoot.u8string());
  cacheDirectory = localCacheDirectory(cacheStatus);
  struct ImportInputs {
    std::string hashStatus;
    std::string sha256;
    std::unique_ptr<tf2::native::ItemSchema> schema;
  };
  const bool fastAnalysisOnly = request.analysisOnly && analysisScanEnabled && !demoTickAuditRequested;
  session.playbackReady = !fastAnalysisOnly;
  session.cachedMatchStats = {};
  const auto loadInputs = [demo = commandDemo, tfRoot = assets.tfDirectory,
                           hasAssets = assets.valid() && !fastAnalysisOnly] {
    ImportInputs result;
    result.hashStatus = demo.empty() ? "missing" : "failed";
    if (!demo.empty()) result.sha256 = sha256File(demo, result.hashStatus);
    if (hasAssets) {
      std::string itemSchemaError;
      result.schema = tf2::native::ItemSchema::load(
        tfRoot / L"scripts/items/items_game.txt", itemSchemaError);
    }
    return result;
  };
  auto importInputs = std::async(commandDemo.empty() ? std::launch::deferred
    : std::launch::async | std::launch::deferred, loadInputs);
  const auto publishInputs = [&] {
    auto result = importInputs.get();
    hashStatus = std::move(result.hashStatus);
    demoSha256 = std::move(result.sha256);
    if (assets.valid()) {
      itemSchema = std::move(result.schema);
      if (itemSchema) itemSchemaStatus = "ready";
    }
  };
  g_analysisResultRows.clear();
  demoNetworkSummary = {};
  // Capture pointers below borrow storage only until this synchronous scan returns.
  if (demoTickAuditRequested || analysisScanEnabled) demoNetworkSummary.tickAuditCapture = &demoTickAuditCapture;
  struct TickAuditCaptureGuard {
    tf2::native::DemoNetworkSummary& summary;
    ~TickAuditCaptureGuard() { summary.tickAuditCapture = nullptr; }
  } tickAuditCaptureGuard{demoNetworkSummary};
  if (wearableCaptureEnabled && !fastAnalysisOnly) demoNetworkSummary.wearableSlotCapture = &wearableSlotCapture;
  if (!fastAnalysisOnly) {
    demoNetworkSummary.cameraTrackLimits.enabled = true;
    if (tickPhasePure) demoNetworkSummary.travelledTrackLimits.enabled = true;
  }
  g_resultsSelectPending = resultsSelectCli;
  if (!commandDemo.empty()) {
    {
      demoHeader = nativeUi.demoHeader();
      demoIndex = nativeUi.takeDemoIndex();
      if (!fastAnalysisOnly && request.prepareMap && demoHeader.valid && assets.valid()) {
        request.prepareMap(assets, demoHeader.mapName);
      }
      const auto cacheDirectoryForDemo = kDemoDiskCacheEnabled && analysisScanEnabled && !demoTickAuditRequested
        ? demoCacheDirectory() : std::filesystem::path{};
      std::error_code cacheError;
      CachedAnalysis cachedAnalysis;
      const auto cachePath = [&] {
        return demoSha256.empty() || cacheDirectoryForDemo.empty() ? std::filesystem::path{}
          : cacheDirectoryForDemo / (demoSha256 + ".analysis");
      };
      const std::uint32_t playbackProfile = (request.archiveEntityStatesOnDisk ? 1u : 0u)
        | (request.retainArchivedEntityDeltas ? 2u : 0u) | (request.captureProjectileModels ? 4u : 0u)
        | (request.capturePlayerVisibility ? 8u : 0u) | (request.captureViewModelSequences ? 16u : 0u)
        | (request.entityInterp ? 32u : 0u) | (request.entityInterpInteractive ? 64u : 0u)
        | (request.wearableCaptureEnabled ? 128u : 0u) | (request.tickPhasePure ? 256u : 0u);
      const auto playbackCachePath = [&] {
        const auto path = cachePath();
        return path.empty() ? path : path.parent_path()
          / (demoSha256 + "." + std::to_string(playbackProfile) + ".playback");
      };
      bool cacheHit = false;
      bool playbackCacheHit = false;
      if (fastAnalysisOnly && !cacheDirectoryForDemo.empty() && std::filesystem::is_directory(cacheDirectoryForDemo, cacheError)) {
        publishInputs();
        const auto path = cachePath();
        QuickAnalysisCache quickCache;
        if (!path.empty() && readQuickAnalysisCache(path, quickCache)) {
          nativeUi.setMotionAnalysis(quickCache.motionAnalysis);
          g_analysisResultRows = tf2::native::buildResultRows(quickCache.motionAnalysis);
          nativeUi.setIntegritySummary(quickCache.integrity);
          nativeUi.setPlayerNames(quickCache.playerNames);
          session.cachedMatchStats = quickCache.matchStats;
          session.playbackReady = false;
          const int entryOrigin = (std::max)(0, quickCache.firstDataEntryTick);
          std::vector<tf2::native::TimelineHudAnomaly> timelineAnomalies;
          timelineAnomalies.reserve(quickCache.motionAnalysis.anomalies.size() + quickCache.motionAnalysis.hints.size());
          for (const auto& a : quickCache.motionAnalysis.anomalies) {
            tf2::native::TimelineHudAnomaly mark;
            mark.kind = a.kind;
            mark.startTick = a.startTick + entryOrigin;
            mark.endTick = a.endTick + entryOrigin;
            mark.entity = a.entity;
            mark.metric = a.metric;
            mark.severity = a.severity;
            mark.associatedKills = static_cast<int>(a.associatedKills);
            timelineAnomalies.push_back(mark);
          }
          for (const auto& h : quickCache.motionAnalysis.hints) {
            tf2::native::TimelineHudAnomaly mark;
            mark.kind = h.kind;
            mark.startTick = h.startTick + entryOrigin;
            mark.endTick = h.endTick + entryOrigin;
            mark.entity = h.entity;
            mark.metric = h.metric;
            timelineAnomalies.push_back(mark);
          }
          tf2::native::main_internal::hudSetTimelineAnomalies(timelineAnomalies);
          pruneDemoCacheDirectory(cacheDirectoryForDemo, path);
          traceFmt("analysis: quick-cache hit anomalies=%zu matchPlayers=%zu totalMs=%.1f",
            quickCache.motionAnalysis.anomalies.size(), quickCache.matchStats.players.size(),
            traceNowMs() - sessionStartMs);
          return DemoSessionStatus::Ok;
        }
      }
      if (!fastAnalysisOnly && !cacheDirectoryForDemo.empty() && std::filesystem::is_directory(cacheDirectoryForDemo, cacheError)) {
        publishInputs();
        const auto path = cachePath();
        if (!path.empty()) cacheHit = readAnalysisCache(path, cachedAnalysis);
        if (cacheHit) {
          const double start = traceNowMs();
          try {
            playbackCacheHit = loadDemoPlaybackCache(playbackCachePath(), playbackProfile,
              demoNetworkSummary, wearableSlotCapture);
          } catch (const std::bad_alloc&) {
            playbackCacheHit = false;
          }
          traceFmt("playback-cache: %s loadMs=%.1f", playbackCacheHit ? "hit" : "miss",
            traceNowMs() - start);
          cacheHit = playbackCacheHit;
        }
      }
      if (analysisScanEnabled && !cacheHit) {
        demoTickAuditCapture.enableMotionCensus(true);
        demoTickAuditCapture.enableFxCensus(true);
      }
      if (!cacheDirectoryForDemo.empty()) traceFmt("analysis: cache %s", cacheHit ? "hit" : "miss");
      demoNetworkSummary.networkProtocol = demoHeader.networkProtocol;
      // CA-02c & PVS: retention and dormancy must be armed BEFORE the scan,
      // because the row bits are written as the packets are read.
      if (fastAnalysisOnly) {
        demoNetworkSummary.analysisOnlyMode = true;
      } else {
      tf2::native::setEntityDormantEnabled(demoNetworkSummary, true);
      if (!fastAnalysisOnly && entityInterp) {
        demoNetworkSummary.entityTransformLimits.enabled = true;
        auto& transformLimits = demoNetworkSummary.entityTransformLimits;
        transformLimits.interactiveClasses = request.entityInterpInteractive;
        // Capture full tick-rate transforms (stride=1) so 66Hz POV demos interpolate smoothly without 16.5Hz stutter.
        if (transformLimits.interactiveClasses) {
          transformLimits.minTickStride = 1;
          transformLimits.maxSamples = 4000000u;
        }
      }
      demoNetworkSummary.entityHistoryLimits.archiveOnDisk = request.archiveEntityStatesOnDisk;
      demoNetworkSummary.entityHistoryLimits.retainArchivedDeltas = request.retainArchivedEntityDeltas;
      demoNetworkSummary.entityHistoryLimits.maxEvents =
        demoIndex.packetCount >= 35000u ? 262144u : 131072u;
      demoNetworkSummary.entityHistoryLimits.maxCheckpoints = 64u;
      demoNetworkSummary.entityHistoryLimits.checkpointStride = demoIndex.packetCount >= 60000u ? 512u : 256u;
      demoNetworkSummary.captureProjectileModels = request.captureProjectileModels;
      demoNetworkSummary.projectileTrackLimits.enabled = request.captureProjectileModels;
      if (request.captureProjectileModels) {
        demoNetworkSummary.projectileTrackLimits.maxSamples = 2000000u;
      }
      demoNetworkSummary.capturePlayerVisibility = request.capturePlayerVisibility;
      demoNetworkSummary.captureRenderTrack = request.retainArchivedEntityDeltas;
      demoNetworkSummary.capturePlayerStance = true;
      demoNetworkSummary.captureViewModelSequences = request.captureViewModelSequences;
      }
      const double scanStartMs = traceNowMs();
      std::function<bool(unsigned)> scanProgress;
      if (request.importProgress) {
        if (!request.importProgress(5)) return DemoSessionStatus::DemoOpenFailed;
        scanProgress = [&request](unsigned percent) {
          return request.importProgress(5 + percent * 90 / 100);
        };
      }
      bool scanned = false;
      if (playbackCacheHit) {
        scanned = true;
      } else if (request.progressiveLoad && !demoTickAuditRequested && !analysisScanEnabled) {
        tf2::native::ProgressiveScanCursor cursor;
        tf2::native::DemoNetworkSummary bgSummary = demoNetworkSummary;
        scanned = tf2::native::scanKnownDemoMessagesPhase1(
          commandDemo, demoIndex, bgSummary, cursor, 32u, scanProgress);
        if (scanned) {
          demoNetworkSummary = bgSummary;
          tf2::native::finalizeDemoNetworkSummary(demoNetworkSummary);
          traceFmt("perf: progressivePhase1 entry=%zu/%zu packets=%zu sinceLaunchMs=%.1f",
            cursor.phase1EndEntryIndex, demoIndex.entries.size(),
            demoNetworkSummary.packetsScanned, traceNowMs() - sessionStartMs);
          if (!cursor.fullComplete) {
            auto loader = std::make_shared<ProgressiveDemoLoader>();
            loader->fullSummary = std::move(bgSummary);
            loader->hasInterpIndex = entityInterp;
            loader->worker = std::thread([loader, commandDemo, demoIndex, cursor,
                archiveOnDisk = request.archiveEntityStatesOnDisk, entityInterp]() mutable {
              const double t0 = traceNowMs();
              const bool ok = tf2::native::scanKnownDemoMessagesPhase2(
                commandDemo, demoIndex, loader->fullSummary, cursor,
                [&loader](unsigned) {
                  return !loader->cancelRequested.load(std::memory_order_acquire);
                });
              if (!ok || loader->cancelRequested.load(std::memory_order_acquire)) {
                loader->failed.store(true, std::memory_order_release);
                loader->ready.store(true, std::memory_order_release);
                return;
              }
              if (archiveOnDisk) {
                (void)tf2::native::spillLiveEntityCheckpoints(loader->fullSummary);
              }
              if (entityInterp) {
                loader->fullInterpIndex =
                  tf2::native::buildEntityInterpIndex(loader->fullSummary.entityTransformSamples);
              }
              loader->phase2ElapsedMs = traceNowMs() - t0;
              loader->ready.store(true, std::memory_order_release);
            });
            session.progressiveLoader = std::move(loader);
          }
        }
      } else {
        scanned = tf2::native::scanKnownDemoMessages(commandDemo,
          demoIndex, demoNetworkSummary, scanProgress);
      }
      scanMs = playbackCacheHit ? 0.0 : traceNowMs() - scanStartMs;
      if (!scanned && request.importProgress) {
        traceFmt("demo: launcher analysis failed reason=no-readable-packets");
        return DemoSessionStatus::DemoOpenFailed;
      }
      if (request.importProgress && !request.importProgress(96)) return DemoSessionStatus::DemoOpenFailed;
      demoNetworkSummary.tickAuditCapture = nullptr;
      if (request.captureProjectileModels) {
        traceFmt("history: projectile tracks=%zu dropped=%zu",
          demoNetworkSummary.projectileTrackSamples.size(),
          demoNetworkSummary.projectileTrackSamplesDropped);
      }
      if (!fastAnalysisOnly && request.archiveEntityStatesOnDisk && !playbackCacheHit) {
        const std::size_t liveSpilled = tf2::native::spillLiveEntityCheckpoints(demoNetworkSummary);
        traceFmt("history: archive diskWrites=%zu writeFallbacks=%zu retained=%zu exactWindows=%zu",
          demoNetworkSummary.entityArchiveDiskWrites, demoNetworkSummary.entityArchiveDiskFallbacks,
          demoNetworkSummary.entityHistoryArchive.size(), demoNetworkSummary.archivedEntityHistory.size());
        traceFmt("history: live diskWrites=%zu retained=%zu", liveSpilled,
          demoNetworkSummary.entityHistoryCheckpoints.size());
        traceFmt("demo: scan elapsedMs=%.1f packets=%zu malformed=%zu",
          scanMs, demoNetworkSummary.packetsScanned,
          demoNetworkSummary.malformedPackets);
      }
      traceFmt("history: render track rows=%zu slots=%zu last=%d limit=%d ordered=%d",
        demoNetworkSummary.renderTrackRows, demoNetworkSummary.renderTrack.size(),
        demoNetworkSummary.renderTrackLastTick, demoNetworkSummary.renderTrackLimitTick,
        demoNetworkSummary.renderTrackOrdered ? 1 : 0);
      const double postScanStartMs = traceNowMs();
      if (importInputs.valid()) publishInputs();
      if (entityInterp) {
        g_entityInterpIndex =
            tf2::native::buildEntityInterpIndex(demoNetworkSummary.entityTransformSamples);
        g_entityInterpLimits.enabled = true;
        g_entityInterpLimits.trace = entityInterpTrace;
        g_entityInterpLimits.playerSpeedLimit = 3600.0;
        traceFmt("interp: index rows=%zu series=%zu interactiveClasses=%d stopped=%d stride=%d lastTick=%d",
                 demoNetworkSummary.entityTransformSamples.size(), g_entityInterpIndex.series.size(),
                 request.entityInterpInteractive ? 1 : 0,
                 demoNetworkSummary.entityTransformCaptureStopped ? 1 : 0,
                 demoNetworkSummary.entityTransformLimits.minTickStride,
                 demoNetworkSummary.entityTransformLastTick);
      }
      if (demoTickAuditRequested || analysisScanEnabled) {
        const tf2::native::DemoTickAuditReport demoTickAuditReport =
            tf2::native::auditDemoTicks(demoHeader, demoIndex, &demoTickAuditCapture);
        if (demoTickAuditRequested) {
          for (const std::string& line : tf2::native::formatDemoTickAuditLines(demoTickAuditReport)) {
            traceFmt("%s", line.c_str());
          }
        }
        if (analysisScanEnabled && (!request.finishMotionAnalysis || request.finishMotionAnalysis())) {
          auto motionReport = std::move(cachedAnalysis.report);
          const auto& networkMotion = cacheHit ? cachedAnalysis.census : demoTickAuditCapture.motionCensus();
          std::vector<DemoFxChargeEdge> restoredCharges;
          if (cacheHit) {
            restoredCharges.reserve(cachedAnalysis.charges.size());
            for (const auto& edge : cachedAnalysis.charges) {
              restoredCharges.push_back({static_cast<std::int32_t>(edge[0]), static_cast<std::int32_t>(edge[1]),
                static_cast<std::int32_t>(edge[2]), static_cast<std::int32_t>(edge[3]), edge[4],
                static_cast<std::int32_t>(edge[5]), edge[6] != 0});
            }
          }
          const auto& chargeEdges = cacheHit ? restoredCharges : demoTickAuditCapture.fxCensus().chargeEdges;
          if (!cacheHit) {
            const auto detSettings = tf2::native::loadSettings().detection;
            tf2::native::MotionDetectThresholds thresholds;
            thresholds.rapidFireEnabled = detSettings.rapidFireEnabled;
            thresholds.sharpTurnDegPerTick = detSettings.sharpTurnDegPerTick;
            thresholds.qualificationWindowTicks = detSettings.qualificationWindowTicks;
            thresholds.qualificationMinHits =
              static_cast<std::size_t>((std::max)(1, detSettings.qualificationMinHits));
            motionReport = tf2::native::detectMotionAnomalies(
              demoTickAuditCapture.packetRows(), networkMotion, thresholds, &demoNetworkSummary);
            tf2::native::addPlayerAuditFindings(motionReport, demoTickAuditReport, networkMotion,
              demoNetworkSummary, thresholds);
            for (const std::string& line : tf2::native::formatMotionDetectLines(motionReport)) {
              traceFmt("%s", line.c_str());
            }
            tf2::native::filterMotionReview(motionReport);
          }
          // The shell renders what the product measured: converted once here so the UI
          // library keeps no dependency on the audit internals.
          tf2::native::UiMotionAnalysis motionAnalysis;
          motionAnalysis.valid = true;
          motionAnalysis.stalls = motionReport.stalls;
          motionAnalysis.teleports = motionReport.teleports;
          motionAnalysis.sharpTurns = motionReport.sharpTurns;
          motionAnalysis.sceneResets = motionReport.sceneResets;
          motionAnalysis.teleportsOmitted = motionReport.teleportsOmitted;
          // Index the same packet clock that playback uses. The relative entry
          // tick depends on the recording, including gaps and nonzero origins.
          std::vector<std::pair<std::int32_t, std::int32_t>> playbackByServerTick;
          const auto& ticks = demoNetworkSummary.packetServerTicks;
          playbackByServerTick.reserve(ticks.size());
          for (std::size_t playback = 0; playback < ticks.size(); ++playback) {
            if (demoNetworkSummary.packetServerTickKnown[playback]) {
              playbackByServerTick.emplace_back(ticks[playback], static_cast<std::int32_t>(playback));
            }
          }
          if (!std::is_sorted(playbackByServerTick.begin(), playbackByServerTick.end())) {
            std::sort(playbackByServerTick.begin(), playbackByServerTick.end());
          }
          const auto playbackTick = [&](std::int32_t serverTick) {
            const auto found = std::lower_bound(playbackByServerTick.begin(), playbackByServerTick.end(),
              serverTick, [](const auto& row, std::int32_t tick) { return row.first < tick; });
            return found != playbackByServerTick.end() && found->first == serverTick ? found->second : -1;
          };
          const auto convert = [&](const tf2::native::MotionAnomaly& anomaly) {
            tf2::native::UiMotionAnomaly out;
            out.kind = static_cast<int>(anomaly.kind);
            out.startTick = playbackTick(anomaly.startTick);
            out.endTick = playbackTick(anomaly.endTick);
            out.durationTicks = (std::max)(0, out.endTick - out.startTick);
            out.entity = anomaly.entity;
            out.metric = anomaly.metric;
            out.severity = static_cast<int>(anomaly.severity);
            out.confidence = anomaly.confidence;
            out.userId = anomaly.userId;
            out.associatedKills = anomaly.associatedKills;
            out.peakAngularVel = anomaly.peakAngularVel;
            out.minAngularError = anomaly.minAngularError;
            out.snapBackResidual = anomaly.snapBackResidual;
            out.contextTag = anomaly.contextTag;
            return out;
          };
          for (const tf2::native::MotionAnomaly& anomaly : motionReport.anomalies) {
            const auto row = convert(anomaly);
            if (row.startTick >= 0 && row.endTick >= row.startTick) motionAnalysis.anomalies.push_back(row);
          }
          for (const tf2::native::MotionAnomaly& hint : motionReport.hints) {
            const auto row = convert(hint);
            if (row.startTick >= 0) motionAnalysis.hints.push_back(row);
          }
          nativeUi.setMotionAnalysis(motionAnalysis);
          traceFmt("analysis: motion anomalies=%zu hints=%zu sceneResets=%zu omitted=%zu",
              motionAnalysis.anomalies.size(), motionAnalysis.hints.size(),
              motionAnalysis.sceneResets, motionAnalysis.teleportsOmitted);
          // I3b (design section 9.1): the result list, built once from the report the
          // lines above were printed from. Printed here because a scripted run cannot
          // click a list: --results-select addresses these same rows, and the trace is
          // the only place the rows can be read back.
          g_analysisResultRows = tf2::native::buildResultRows(motionAnalysis);
          constexpr std::size_t kResultRowsPrinted = 24;
          for (std::size_t row = 0;
               row < g_analysisResultRows.size() && row < kResultRowsPrinted; ++row) {
            traceFmt("%s", tf2::native::formatResultRowLine(g_analysisResultRows[row], 66).c_str());
          }
          traceFmt("analysis: results rows=%zu printed=%zu", g_analysisResultRows.size(),
              (std::min)(g_analysisResultRows.size(), kResultRowsPrinted));
          // I6 (section 9.2): the per-round timeline the workspace draws. Built from the
          // same pass as above and printed WITHOUT the kill rows: a long recording has
          // hundreds of kills, and the round rows already carry their counts. The offset
          // is what a caller needs to turn a server-tick mark into a playback position.
          const int entryOrigin = (std::max)(0, demoNetworkSummary.firstDataEntryTick);
          auto entryMotion = motionReport;
          const auto project = [&](std::vector<tf2::native::MotionAnomaly>& rows) {
            rows.erase(std::remove_if(rows.begin(), rows.end(), [&](auto& row) {
              const auto converted = convert(row);
              if (converted.startTick < 0 || converted.endTick < converted.startTick) return true;
              row.startTick = converted.startTick + entryOrigin;
              row.endTick = converted.endTick + entryOrigin;
              return false;
            }), rows.end());
          };
          project(entryMotion.anomalies);
          project(entryMotion.hints);
          const auto matchTimeline = tf2::native::buildMatchTimeline(demoNetworkSummary, &entryMotion);
          for (const std::string& line : tf2::native::formatMatchTimelineLines(matchTimeline, false)) {
            traceFmt("%s", line.c_str());
          }
          for (const tf2::native::MatchTimelineRound& round : matchTimeline.rounds) {
            traceFmt("analysis: round index=%d kills=%zu anomalies=%zu window=%d..%d", round.index,
                round.kills, round.stalls + round.teleports + round.sharpTurns,
                round.startServerTick, round.endServerTick);
          }
          // I6 step 2: hand the same report to the HUD so the strip is drawn from the
          // measurement this block just printed, never from a second pass.
          tf2::native::main_internal::hudSetMatchTimeline(matchTimeline);
          std::vector<tf2::native::DemoFxChargeEdge> entryCharges;
          for (auto edge : chargeEdges) {
            const auto tick = playbackTick(edge.tick);
            if (tick < 0) continue;
            edge.tick = tick + entryOrigin;
            entryCharges.push_back(edge);
          }
          tf2::native::main_internal::uiShellSetScanTimelineData(entryCharges, matchTimeline, demoHeader.ticks);
          traceFmt("ui: shell timeline-markers uber=%zu kills=%zu bookmarks=%zu censusUber=%zu timelineKills=%zu",
            tf2::native::main_internal::uiShellTimelineUberCount(),
            tf2::native::main_internal::uiShellTimelineKillCount(),
            tf2::native::main_internal::uiShellTimelineBookmarkCount(),
            chargeEdges.size(),
            matchTimeline.killCount);
          // A3 (section 9.2, the exception track): the same anomalies the shell above was
          // given, in the strip's own type. One scan, three products -- the shell's list,
          // the round counts, and the blocks under the track -- so a reader can never see a
          // red block that the count line does not account for. Empty when nothing was
          // detected: the lane still draws its base rect, which is the honest reading of
          // "scanned, found none".
          std::vector<tf2::native::TimelineHudAnomaly> timelineAnomalies;
          timelineAnomalies.reserve(motionAnalysis.anomalies.size() + motionAnalysis.hints.size());
          for (const tf2::native::UiMotionAnomaly& anomaly : motionAnalysis.anomalies) {
            tf2::native::TimelineHudAnomaly mark;
            mark.kind = anomaly.kind;
            mark.startTick = anomaly.startTick + entryOrigin;
            mark.endTick = anomaly.endTick + entryOrigin;
            // A5: the banner names the player and the measured value, so the review list has
            // to carry them -- the same two numbers the shell's list shows.
            mark.entity = anomaly.entity;
            mark.metric = anomaly.metric;
            mark.severity = anomaly.severity;
            mark.associatedKills = static_cast<int>(anomaly.associatedKills);
            timelineAnomalies.push_back(mark);
          }
          for (const tf2::native::UiMotionAnomaly& hint : motionAnalysis.hints) {
            tf2::native::TimelineHudAnomaly mark;
            mark.kind = hint.kind;
            mark.startTick = hint.startTick + entryOrigin;
            mark.endTick = hint.endTick + entryOrigin;
            mark.entity = hint.entity;
            mark.metric = hint.metric;
            timelineAnomalies.push_back(mark);
          }
          tf2::native::main_internal::hudSetTimelineAnomalies(timelineAnomalies);
          // A5 (section 9.2, 逐条复查): the review walks the SAME list the lane drew, on the
          // same axis, so "item 3" means one thing in the banner and in the blocks. Bounds
          // are the report's, so the machine drops what the axis cannot show: on snakewater
          // that is the 19 marks the lane clips into its after= column, which is why the
          // banner counts 119 while the lane drew 138. Seeks stay inside the axis.
          g_timelineReviewOffset = matchTimeline.serverToEntryOffset;
          g_timelineReview.setAnomalies(timelineAnomalies, matchTimeline.firstServerTick,
                                        matchTimeline.lastServerTick);
          // A5: --hud-review parks the banner on one item for a capture. Taken here, once,
          // because this is the one place that knows both the anomaly list and the offset
          // that turns a server tick into a playback tick.
          if (hudReview >= 0 && !g_timelineReviewOpenedByArgument) {
            g_timelineReviewOpenedByArgument = true;
            g_timelineReview.openAt(hudReview, g_playback.tick + g_timelineReviewOffset);
            traceFmt("review: active=%d reason=argument index=%d items=%zu savedPlaybackTick=%d",
                     g_timelineReview.active() ? 1 : 0, g_timelineReview.view().index,
                     g_timelineReview.itemCount(), static_cast<int>(g_playback.tick));
          }
          // A3b: --hud-timeline-focus opens the per-tick row on one exception. Read after
          // the list is set, because the flag's index means a position in THAT list.
          if (hudTimelineFocus >= 0) {
            tf2::native::main_internal::hudSetTimelineFocusIndex(
                hudTimelineFocus);
          }
          // A4 (section 9.2 items 1 and 3): the follow-only layers read the census this
          // pass just filled, not a second scan. Copied as a value so the strip keeps
          // describing this demo after the capture is gone, and so a spectator switching
          // player re-derives instead of rescanning.
          tf2::native::DemoMotionCensus entryCensus;
          for (const auto& [player, spans] : networkMotion.playerSpans) {
            for (const auto& span : spans) {
              const auto first = playbackTick(span.first);
              const auto last = playbackTick(span.last);
              if (first >= 0 && last >= first) {
                entryCensus.playerSpans[player].push_back({first + entryOrigin, last + entryOrigin});
              }
            }
          }
          for (auto edge : networkMotion.lifeEdges) {
            const auto tick = playbackTick(edge.tick);
            if (tick < 0) continue;
            edge.tick = tick + entryOrigin;
            entryCensus.lifeEdges.push_back(edge);
          }
          for (auto turn : networkMotion.turnRates) {
            const auto tick = playbackTick(turn.tick);
            if (tick < 0) continue;
            turn.tick = tick + entryOrigin;
            entryCensus.turnRates.push_back(turn);
          }
          tf2::native::main_internal::hudSetTimelineMotionCensus(entryCensus);
          // D2D step 3 (owner 2026-12-03): the startup window's integrity line
          // and the anomaly rows' name join. Read-only projections of the two
          // reports this block already built -- the audit's packet/clock
          // readings and the match timeline's kill/round counts -- so the shell
          // can never show a number this run did not measure. The name table is
          // mapOverviewBuildInput's player reading (the same reader the minimap
          // uses), keyed by entity index, which is what a MotionAnomaly carries.
          tf2::native::UiIntegritySummary integrity;
          integrity.valid = demoTickAuditReport.valid;
          integrity.ticks = demoHeader.ticks;
          integrity.tickBackwards = cacheHit ? cachedAnalysis.tickBackwards : demoTickAuditReport.tickBackwards;
          integrity.clockJumps = cacheHit ? cachedAnalysis.clockJumps : demoTickAuditReport.clockJumps;
          integrity.clockSamples = cacheHit ? cachedAnalysis.clockSamples : demoTickAuditReport.clockSamples;
          integrity.stalls = motionReport.stalls;
          std::size_t nonHighlightAnomalies = 0;
          for (const auto& a : motionReport.anomalies) {
            if (!tf2::native::isHighlightAnomalyKind(a.kind)) ++nonHighlightAnomalies;
          }
          integrity.anomalyCount = nonHighlightAnomalies;
          integrity.hintCount = motionReport.hints.size();
          integrity.killCount = matchTimeline.killCount;
          integrity.roundCount = matchTimeline.rounds.size();
          nativeUi.setIntegritySummary(integrity);
          const tf2::native::DemoRecordingClassification sessionRecording =
              tf2::native::classifyDemoRecording(demoHeader, demoNetworkSummary);
          const tf2::native::OverviewInput overview =
              tf2::native::mapOverviewBuildInput(demoNetworkSummary.entityStates,
                  demoNetworkSummary, demoHeader.mapName, 0, 0, 0, 66.6666667,
                  &sessionRecording);
          std::vector<tf2::native::UiPlayerName> playerNames;
          playerNames.reserve(overview.players.size());
          for (const tf2::native::OverviewPlayer& player : overview.players) {
            if (player.name.empty()) continue;  // a row without a name stays nameless
            tf2::native::UiPlayerName row;
            row.entity = player.entity;
            row.name = player.name;
            row.team = player.team;
            row.cls = player.cls;
            row.health = player.health;
            row.maxHealth = player.maxHealth;
            row.alive = player.alive;
            playerNames.push_back(row);
          }
          nativeUi.setPlayerNames(playerNames);
          traceFmt("analysis: projection integrity=%d backwards=%zu clockJumps=%zu anomalies=%zu kills=%zu rounds=%zu names=%zu",
              integrity.valid ? 1 : 0, integrity.tickBackwards, integrity.clockJumps,
              integrity.anomalyCount, integrity.killCount, integrity.roundCount,
              playerNames.size());
          if (!cacheHit && scanned) {
            session.cachedMatchStats = tf2::native::buildDemoMatchStats(demoNetworkSummary);
            if (importInputs.valid()) publishInputs();
            const auto path = cachePath();
            if (!path.empty()) {
              QuickAnalysisCache quickCache;
              quickCache.motionAnalysis = motionAnalysis;
              quickCache.integrity = integrity;
              quickCache.playerNames = playerNames;
              quickCache.matchStats = session.cachedMatchStats;
              quickCache.firstDataEntryTick = demoNetworkSummary.firstDataEntryTick;
              const bool saved = writeQuickAnalysisCache(path, quickCache);
              traceFmt("analysis: quick-cache saved=%d", saved ? 1 : 0);
              pruneDemoCacheDirectory(path.parent_path(), path);
            }
          }
        }
      }
      if (!tf2::native::main_internal::uiShellMatchTimeline().valid && !demoNetworkSummary.gameEvents.empty()) {
        const auto timeline = tf2::native::buildMatchTimeline(demoNetworkSummary, nullptr);
        tf2::native::main_internal::uiShellSetScanTimelineData({}, timeline, demoHeader.ticks);
        traceFmt("ui: fullscreen event timeline kills=%zu first=%d", timeline.killCount, timeline.kills.empty() ? -1 : timeline.kills.front().playbackTick);
      }
      if (!fastAnalysisOnly) {
      tf2::native::buildAssetReferenceList(demoNetworkSummary, demoNetworkSummary.assetReferences);
      for (const auto& reference : demoNetworkSummary.assetReferences) {
        const auto candidate = tf2::native::ModelLoader::resolveAssetReference(assets, reference, itemSchema.get());
        if (candidate.resolution == tf2::native::ModelAssetResolution::FoundLoose) ++modelLooseHits;
        else if (candidate.resolution == tf2::native::ModelAssetResolution::FoundVpk) ++modelVpkHits;
        else if (candidate.resolution == tf2::native::ModelAssetResolution::Unknown) ++modelUnknownPaths;
        if (reference.hasItemDefIndex) {
          if (itemSchema && itemSchema->find(static_cast<int>(reference.itemDefIndex))) ++itemSchemaHits;
          else ++itemSchemaMisses;
        }
      }
      }
      if (fastAnalysisOnly) {
        demoNetworkSummary = {};
      }
      postScanMs = traceNowMs() - postScanStartMs;
      SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
      traceFmt("perf: demoStage1 openDemoMs=%.1f scanMs=%.1f postScanMs=%.1f totalMs=%.1f packets=%zu malformed=%zu",
        openDemoMs, scanMs, postScanMs, traceNowMs() - sessionStartMs,
        demoNetworkSummary.packetsScanned, demoNetworkSummary.malformedPackets);
    }
  }
  if (importInputs.valid()) publishInputs();
  return DemoSessionStatus::Ok;
}


DemoSessionStatus upgradeDemoSessionForPlayback(DemoSession& session, const DemoSessionRequest& request) {
  if (session.playbackReady) return DemoSessionStatus::Ok;
  const double upgradeStartMs = traceNowMs();
  auto& assets = session.assets;
  auto& demoHeader = session.header;
  auto& demoIndex = session.index;
  auto& demoNetworkSummary = session.networkSummary;
  auto& wearableSlotCapture = session.wearableSlotCapture;
  auto& itemSchema = session.itemSchema;
  auto& itemSchemaStatus = session.itemSchemaStatus;
  if (request.prepareMap && demoHeader.valid && assets.valid()) {
    request.prepareMap(assets, demoHeader.mapName);
  }
  auto schemaFuture = std::async(assets.valid() && !itemSchema
    ? (std::launch::async | std::launch::deferred) : std::launch::deferred,
    [tfRoot = assets.tfDirectory, need = assets.valid() && !itemSchema]() {
      std::unique_ptr<tf2::native::ItemSchema> out;
      if (need) {
        std::string err;
        out = tf2::native::ItemSchema::load(tfRoot / L"scripts/items/items_game.txt", err);
      }
      return out;
    });
  demoNetworkSummary = {};
  demoNetworkSummary.analysisOnlyMode = false;
  demoNetworkSummary.networkProtocol = demoHeader.networkProtocol;
  if (request.wearableCaptureEnabled) demoNetworkSummary.wearableSlotCapture = &wearableSlotCapture;
  demoNetworkSummary.cameraTrackLimits.enabled = true;
  if (request.tickPhasePure) demoNetworkSummary.travelledTrackLimits.enabled = true;
  tf2::native::setEntityDormantEnabled(demoNetworkSummary, true);
  if (request.entityInterp) {
    demoNetworkSummary.entityTransformLimits.enabled = true;
    demoNetworkSummary.entityTransformLimits.interactiveClasses = request.entityInterpInteractive;
    if (request.entityInterpInteractive) {
      demoNetworkSummary.entityTransformLimits.minTickStride = 1;
      demoNetworkSummary.entityTransformLimits.maxSamples = 4000000u;
    }
  }
  demoNetworkSummary.entityHistoryLimits.archiveOnDisk = request.archiveEntityStatesOnDisk;
  demoNetworkSummary.entityHistoryLimits.retainArchivedDeltas = request.retainArchivedEntityDeltas;
  demoNetworkSummary.entityHistoryLimits.maxEvents = demoIndex.packetCount >= 35000u ? 262144u : 131072u;
  demoNetworkSummary.entityHistoryLimits.checkpointStride = demoIndex.packetCount >= 60000u ? 512u : 256u;
  demoNetworkSummary.captureProjectileModels = request.captureProjectileModels;
  demoNetworkSummary.projectileTrackLimits.enabled = request.captureProjectileModels;
  if (request.captureProjectileModels) demoNetworkSummary.projectileTrackLimits.maxSamples = 2000000u;
  demoNetworkSummary.capturePlayerVisibility = request.capturePlayerVisibility;
  demoNetworkSummary.captureRenderTrack = request.retainArchivedEntityDeltas;
  demoNetworkSummary.capturePlayerStance = true;
  demoNetworkSummary.captureViewModelSequences = request.captureViewModelSequences;
  const std::uint32_t playbackProfile = (request.archiveEntityStatesOnDisk ? 1u : 0u)
    | (request.retainArchivedEntityDeltas ? 2u : 0u) | (request.captureProjectileModels ? 4u : 0u)
    | (request.capturePlayerVisibility ? 8u : 0u) | (request.captureViewModelSequences ? 16u : 0u)
    | (request.entityInterp ? 32u : 0u) | (request.entityInterpInteractive ? 64u : 0u)
    | (request.wearableCaptureEnabled ? 128u : 0u) | (request.tickPhasePure ? 256u : 0u);
  const auto cacheDir = kDemoDiskCacheEnabled ? demoCacheDirectory() : std::filesystem::path{};
  const auto pbPath = (!cacheDir.empty() && !session.demoSha256.empty())
    ? (cacheDir / (session.demoSha256 + "." + std::to_string(playbackProfile) + ".playback"))
    : std::filesystem::path{};
  bool playbackCacheHit = false;
  if (!pbPath.empty()) {
    const double t0 = traceNowMs();
    try { playbackCacheHit = loadDemoPlaybackCache(pbPath, playbackProfile, demoNetworkSummary, wearableSlotCapture); }
    catch (const std::bad_alloc&) { playbackCacheHit = false; }
    traceFmt("playback-cache: upgrade %s loadMs=%.1f", playbackCacheHit ? "hit" : "miss", traceNowMs() - t0);
  }
  if (!playbackCacheHit) {
    std::function<bool(unsigned)> scanProgress;
    if (request.importProgress) {
      if (!request.importProgress(5)) return DemoSessionStatus::DemoOpenFailed;
      scanProgress = [&request](unsigned p) { return request.importProgress(5 + p * 85 / 100); };
    }
    const bool ok = tf2::native::scanKnownDemoMessages(request.demoPath, demoIndex, demoNetworkSummary, scanProgress);
    if (!ok) return DemoSessionStatus::DemoOpenFailed;
    if (request.archiveEntityStatesOnDisk) (void)tf2::native::spillLiveEntityCheckpoints(demoNetworkSummary);
    // Disk cache policy: keep .analysis only; full playback state is rebuilt on demand.
    if (!cacheDir.empty()) {
      pruneDemoCacheDirectory(cacheDir, std::filesystem::path{});
    }
  }
  if (request.importProgress) (void)request.importProgress(95);
  if (!tf2::native::main_internal::uiShellMatchTimeline().valid && !demoNetworkSummary.gameEvents.empty()) {
    const auto timeline = tf2::native::buildMatchTimeline(demoNetworkSummary, nullptr);
    tf2::native::main_internal::hudSetMatchTimeline(timeline);
    tf2::native::main_internal::uiShellSetScanTimelineData({}, timeline, demoHeader.ticks);
    request.timelineReviewOffset = timeline.serverToEntryOffset;
  }
  if (request.entityInterp) {
    session.interpIndex = tf2::native::buildEntityInterpIndex(demoNetworkSummary.entityTransformSamples);
    session.interpLimits.enabled = true;
    session.interpLimits.trace = request.entityInterpTrace;
    session.interpLimits.playerSpeedLimit = 3600.0;
  }
  if (auto loadedSchema = schemaFuture.get()) {
    itemSchema = std::move(loadedSchema);
    itemSchemaStatus = "ready";
  }
  tf2::native::buildAssetReferenceList(demoNetworkSummary, demoNetworkSummary.assetReferences);
  for (const auto& reference : demoNetworkSummary.assetReferences) {
    const auto candidate = tf2::native::ModelLoader::resolveAssetReference(assets, reference, itemSchema.get());
    if (candidate.resolution == tf2::native::ModelAssetResolution::FoundLoose) ++session.modelLooseHits;
    else if (candidate.resolution == tf2::native::ModelAssetResolution::FoundVpk) ++session.modelVpkHits;
    else if (candidate.resolution == tf2::native::ModelAssetResolution::Unknown) ++session.modelUnknownPaths;
    if (reference.hasItemDefIndex) {
      if (itemSchema && itemSchema->find(static_cast<int>(reference.itemDefIndex))) ++session.itemSchemaHits;
      else ++session.itemSchemaMisses;
    }
  }
  SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
  session.playbackReady = true;
  traceFmt("perf: playbackUpgrade totalMs=%.1f cacheHit=%d", traceNowMs() - upgradeStartMs, playbackCacheHit ? 1 : 0);
  return DemoSessionStatus::Ok;
}

bool hasDemoAnalysisCache(const std::filesystem::path& demoPath) {
  try {
    if (!kDemoDiskCacheEnabled || demoPath.empty()) return false;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(demoPath, ec) || ec) return false;
    const auto cacheDir = demoCacheDirectory();
    if (cacheDir.empty() || !std::filesystem::is_directory(cacheDir, ec) || ec) return false;
    std::string status = "failed";
    const std::string sha = sha256File(demoPath, status);
    if (sha.empty()) return false;
    const auto path = cacheDir / (sha + ".analysis");
    if (!std::filesystem::is_regular_file(path, ec) || ec) return false;
    std::ifstream in(path, std::ios::binary);
    std::uint32_t ver = 0;
    return readCacheValue(in, ver) && ver == kQuickAnalysisCacheVersion;
  } catch (...) {
    return false;
  }
}

}  // namespace tf2::native::main_internal
