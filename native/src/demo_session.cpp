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

constexpr std::uint32_t kAnalysisCacheVersion = 0x33414d44; // DMA3 (DET-1/TL-2)

bool readAnalysisCache(const std::filesystem::path& path, CachedAnalysis& cache) {
  std::error_code error;
  if (std::filesystem::file_size(path, error) > 128u * 1024u * 1024u || error) return false;
  std::ifstream input(path, std::ios::binary);
  std::uint32_t version = 0, players = 0;
  std::array<std::uint64_t, 8> counters{};
  if (!readCacheValue(input, version) || version != kAnalysisCacheVersion
      || !readCacheValue(input, counters)
      || !readCacheRows(input, cache.report.anomalies)
      || !readCacheRows(input, cache.report.hints)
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
    return row.kind >= MotionAnomalyKind::Stall && row.kind <= MotionAnomalyKind::OutOfBoundsPitch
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

bool writeAnalysisCache(const std::filesystem::path& path, const MotionDetectReport& report,
    const DemoMotionCensus& census, const std::vector<DemoFxChargeEdge>& charges,
    const DemoTickAuditReport& audit) {
  std::error_code error;
  std::filesystem::create_directories(path.parent_path(), error);
  if (error) return false;
  wchar_t temporary[MAX_PATH]{};
  if (!GetTempFileNameW(path.parent_path().c_str(), L"tfa", 0, temporary)) return false;
  std::ofstream output(std::filesystem::path(temporary), std::ios::binary | std::ios::trunc);
  writeCacheValue(output, kAnalysisCacheVersion);
  writeCacheValue(output, std::array<std::uint64_t, 8>{report.stalls, report.teleports,
    report.sharpTurns, report.sceneResets, report.teleportsOmitted,
    audit.tickBackwards, audit.clockJumps, audit.clockSamples});
  writeCacheRows(output, report.anomalies);
  writeCacheRows(output, report.hints);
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
  output.close();
  if (output && MoveFileExW(temporary, path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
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
    commandTfRoot.empty() ? "-" : commandTfRoot.string().c_str(),
    assets.tfDirectory.empty() ? "-" : assets.tfDirectory.string().c_str(),
    assets.valid() ? 1 : 0);
  nativeUi.setTfRoot(assets.valid() ? assets.tfDirectory : fallbackTfRoot);
  // E11: the class-icon chain reads materials out of this same install.
  tf2::native::mapOverviewSetTfRoot(assets.valid() ? assets.tfDirectory.string()
    : fallbackTfRoot.string());
  cacheDirectory = localCacheDirectory(cacheStatus);
  struct ImportInputs {
    std::string hashStatus;
    std::string sha256;
    std::unique_ptr<tf2::native::ItemSchema> schema;
  };
  const auto loadInputs = [demo = commandDemo, tfRoot = assets.tfDirectory,
                           hasAssets = assets.valid()] {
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
  if (wearableCaptureEnabled) demoNetworkSummary.wearableSlotCapture = &wearableSlotCapture;
  demoNetworkSummary.cameraTrackLimits.enabled = true;
  if (tickPhasePure) demoNetworkSummary.travelledTrackLimits.enabled = true;
  g_resultsSelectPending = resultsSelectCli;
  if (!commandDemo.empty()) {
    {
      demoHeader = nativeUi.demoHeader();
      demoIndex = nativeUi.takeDemoIndex();
      if (request.prepareMap && demoHeader.valid && assets.valid()) {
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
      if (!cacheDirectoryForDemo.empty() && std::filesystem::is_directory(cacheDirectoryForDemo, cacheError)) {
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
      tf2::native::setEntityDormantEnabled(demoNetworkSummary, true);
      if (entityInterp) {
        demoNetworkSummary.entityTransformLimits.enabled = true;
        auto& transformLimits = demoNetworkSummary.entityTransformLimits;
        transformLimits.interactiveClasses = request.entityInterpInteractive;
        // Four ticks cover roughly 60 ms at TF2's normal tick rate.
        if (transformLimits.interactiveClasses) transformLimits.minTickStride = 4;
      }
      demoNetworkSummary.entityHistoryLimits.archiveOnDisk = request.archiveEntityStatesOnDisk;
      demoNetworkSummary.entityHistoryLimits.retainArchivedDeltas = request.retainArchivedEntityDeltas;
      demoNetworkSummary.entityHistoryLimits.maxEvents =
        demoIndex.packetCount >= 35000u ? 98304u : 49152u;
      if (demoIndex.packetCount >= 35000u) {
        demoNetworkSummary.entityHistoryLimits.checkpointStride = 512u;
      }
      demoNetworkSummary.captureProjectileModels = request.captureProjectileModels;
      demoNetworkSummary.projectileTrackLimits.enabled = request.captureProjectileModels;
      if (request.captureProjectileModels) {
        demoNetworkSummary.projectileTrackLimits.maxSamples = 2000000u;
      }
      demoNetworkSummary.capturePlayerVisibility = request.capturePlayerVisibility;
      demoNetworkSummary.captureRenderTrack = request.retainArchivedEntityDeltas;
      demoNetworkSummary.capturePlayerStance = true;
      demoNetworkSummary.captureViewModelSequences = request.captureViewModelSequences;
      const double scanStartMs = traceNowMs();
      std::function<bool(unsigned)> scanProgress;
      if (request.importProgress) {
        if (!request.importProgress(5)) return DemoSessionStatus::DemoOpenFailed;
        scanProgress = [&request](unsigned percent) {
          return request.importProgress(5 + percent * 90 / 100);
        };
      }
      const bool scanned = playbackCacheHit || tf2::native::scanKnownDemoMessages(commandDemo,
        demoIndex, demoNetworkSummary, scanProgress);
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
      if (request.archiveEntityStatesOnDisk && !playbackCacheHit) {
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
            const auto path = cachePath();
            if (scanned && !path.empty()) {
              traceFmt("analysis: cache saved=%d",
                writeAnalysisCache(path, motionReport, networkMotion, chargeEdges,
                  demoTickAuditReport) ? 1 : 0);
              const double start = traceNowMs();
              const bool saved = saveDemoPlaybackCache(playbackCachePath(), playbackProfile,
                demoNetworkSummary, wearableSlotCapture);
              traceFmt("playback-cache: saved=%d writeMs=%.1f", saved ? 1 : 0,
                traceNowMs() - start);
            }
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
          integrity.anomalyCount = motionReport.anomalies.size();
          integrity.hintCount = motionReport.hints.size();
          integrity.killCount = matchTimeline.killCount;
          integrity.roundCount = matchTimeline.rounds.size();
          nativeUi.setIntegritySummary(integrity);
          const tf2::native::OverviewInput overview =
              tf2::native::mapOverviewBuildInput(demoNetworkSummary.entityStates,
                  demoNetworkSummary, demoHeader.mapName, 0, 0, 0, 66.6666667);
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
        }
      }
      if (!tf2::native::main_internal::uiShellMatchTimeline().valid && !demoNetworkSummary.gameEvents.empty()) {
        const auto timeline = tf2::native::buildMatchTimeline(demoNetworkSummary, nullptr);
        tf2::native::main_internal::uiShellSetScanTimelineData({}, timeline, demoHeader.ticks);
        traceFmt("ui: fullscreen event timeline kills=%zu first=%d", timeline.killCount, timeline.kills.empty() ? -1 : timeline.kills.front().playbackTick);
      }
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
      postScanMs = traceNowMs() - postScanStartMs;
      traceFmt("perf: demoStage1 openDemoMs=%.1f scanMs=%.1f postScanMs=%.1f totalMs=%.1f packets=%zu malformed=%zu",
        openDemoMs, scanMs, postScanMs, traceNowMs() - sessionStartMs,
        demoNetworkSummary.packetsScanned, demoNetworkSummary.malformedPackets);
    }
  }
  if (importInputs.valid()) publishInputs();
  return DemoSessionStatus::Ok;
}

}  // namespace tf2::native::main_internal
