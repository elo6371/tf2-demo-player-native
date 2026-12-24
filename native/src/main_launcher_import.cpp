#include "main_launcher_import.h"

#include <algorithm>
#include <cstdlib>
#include <timeapi.h>

#include "launcher_surface.h"
#include "main_internal.h"
#include "native_ui.h"

namespace tf2::native::main_internal {

bool runLauncherImport(HWND window, LauncherSurface& surface, D2dShellRuntime& runtime,
    LauncherImportState& state, std::filesystem::path& commandDemo, DemoSession& session,
    DemoSessionRequest& request) {
  struct LauncherTimerPeriodGuard {
    bool active = false;
    LauncherTimerPeriodGuard() { active = (timeBeginPeriod(1u) == TIMERR_NOERROR); }
    ~LauncherTimerPeriodGuard() { if (active) timeEndPeriod(1u); }
  } timerPeriodGuard;
  LARGE_INTEGER qpcFreq{};
  QueryPerformanceFrequency(&qpcFreq);
  const double qpcMsScale = qpcFreq.QuadPart > 0 ? 1000.0 / static_cast<double>(qpcFreq.QuadPart) : 0.0;
  auto nowHighResMs = [&]() -> double {
    if (qpcMsScale <= 0.0) return static_cast<double>(GetTickCount64());
    LARGE_INTEGER t{};
    QueryPerformanceCounter(&t);
    return static_cast<double>(t.QuadPart) * qpcMsScale;
  };
  double lastAnalysisFrameMs = 0.0;
  constexpr double kProgressFrameIntervalMs = 4.5;  // ~200 FPS cap during active progress bar
  double resultsReadyMs = -1.0;
  while (surface.pump(window, runtime)) {
    if (state.load == LauncherLoad::Analyzing) {
      commandDemo = state.demo;
      request.analysisScanEnabled = !state.skipAnalysis;
      request.analysisOnly = !state.skipAnalysis;
      request.importProgress = [&](unsigned percent) {
        const unsigned clamped = (std::min)(percent, 100u);
        state.progress = clamped;
        traceFmt("analysis: launcher progress=%u", clamped);
        const double nowMs = nowHighResMs();
        if (clamped != 1 && clamped != 100 && lastAnalysisFrameMs > 0.0
            && (nowMs - lastAnalysisFrameMs) < kProgressFrameIntervalMs) {
          return IsWindow(window) != FALSE;
        }
        lastAnalysisFrameMs = nowMs;
        return surface.pump(window, runtime, true);
      };
      request.finishMotionAnalysis = [&state] { return !state.skipAnalysis; };
      traceFmt("analysis: launcher scan start motion=%d", request.analysisScanEnabled ? 1 : 0);
      const double analysisStartMs = traceNowMs();
      DemoSessionStatus status = DemoSessionStatus::DemoOpenFailed;
      std::string exceptionError;
      try {
        status = openDemoSession(session, request);
      } catch (const std::exception& ex) {
        exceptionError = ex.what();
        traceFmt("analysis: launcher scan exception=%s", exceptionError.c_str());
      } catch (...) {
        exceptionError = "Unexpected error while scanning demo";
        traceFmt("analysis: launcher scan unknown exception");
      }
      const double sessionMs = traceNowMs() - analysisStartMs;
      request.importProgress = {};
      request.finishMotionAnalysis = {};
      if (status == DemoSessionStatus::Ok) {
        const double statsStartMs = traceNowMs();
        state.progress = 100;
        state.load = LauncherLoad::Results;
        if (!state.skipAnalysis) state.selection = -2;
        try {
          if (state.skipAnalysis) {
            state.playbackKills = buildMatchTimeline(session.networkSummary, nullptr).kills;
          } else if (state.analyzeMatch) {
            state.matchStats = session.cachedMatchStats.valid
              ? session.cachedMatchStats
              : buildDemoMatchStats(session.networkSummary);
          }
        } catch (const std::exception& ex) {
          traceFmt("analysis: launcher stats exception=%s", ex.what());
          state.matchStats = {};
          state.playbackKills.clear();
        } catch (...) {
          traceFmt("analysis: launcher stats unknown exception");
          state.matchStats = {};
          state.playbackKills.clear();
        }
        const double statsMs = traceNowMs() - statsStartMs;
        resultsReadyMs = traceNowMs();
        traceFmt("analysis: launcher progress=100");
        traceFmt("analysis: launcher results ready rows=%zu paused=1 matchPlayers=%zu skipped=%d",
          g_analysisResultRows.size(), state.matchStats.players.size(), state.skipAnalysis ? 1 : 0);
        traceFmt("perf: launcherAnalysis sessionMs=%.1f statsMs=%.1f totalMs=%.1f skipped=%d",
          sessionMs, statsMs, sessionMs + statsMs, state.skipAnalysis ? 1 : 0);
        if (std::getenv("TF2_D2D_AUTO_ROW") && !g_analysisResultRows.empty()) state.selection = 0;
      } else {
        if (!IsWindow(window)) return false;
        state.error = !exceptionError.empty() ? exceptionError : request.nativeUi.snapshot().error;
        if (state.error.empty()) state.error = "Unable to read demo packets";
        state.load = LauncherLoad::ChooseDemo;
      }
      if (!surface.pump(window, runtime, true)) return false;
    } else if (state.load == LauncherLoad::Results && state.selection >= -1) {
      state.load = LauncherLoad::Preparing;
      state.progress = 0;
      const double userWaitMs = resultsReadyMs >= 0.0 ? (traceNowMs() - resultsReadyMs) : 0.0;
      traceFmt("analysis: launcher selection row=%d", state.selection);
      traceFmt("perf: launcherSelection row=%d userWaitMs=%.1f", state.selection, userWaitMs);
      if (!surface.pump(window, runtime, true) || !IsWindow(window)) return false;
      if (!session.playbackReady) {
        request.analysisOnly = false;
        request.importProgress = [&](unsigned percent) {
          const unsigned clamped = (std::min)(percent, 100u);
          state.progress = clamped;
          const double nowMs = nowHighResMs();
          if (clamped != 1 && clamped != 100 && lastAnalysisFrameMs > 0.0
              && (nowMs - lastAnalysisFrameMs) < kProgressFrameIntervalMs) {
            return IsWindow(window) != FALSE;
          }
          lastAnalysisFrameMs = nowMs;
          return surface.pump(window, runtime, true);
        };
        DemoSessionStatus upgStatus = DemoSessionStatus::DemoOpenFailed;
        try {
          upgStatus = upgradeDemoSessionForPlayback(session, request);
        } catch (const std::exception& ex) {
          traceFmt("analysis: launcher upgrade exception=%s", ex.what());
          state.error = ex.what();
        } catch (...) {
          traceFmt("analysis: launcher upgrade unknown exception");
          state.error = "Unexpected error while preparing playback";
        }
        request.importProgress = {};
        if (upgStatus != DemoSessionStatus::Ok) {
          if (!IsWindow(window)) return false;
          state.selection = -2;
          state.load = LauncherLoad::ChooseDemo;
          continue;
        }
        state.progress = 100;
      }
      return surface.pump(window, runtime, true) && IsWindow(window) != FALSE;
    }
    const DWORD waitMs = 4u;
    MsgWaitForMultipleObjects(0, nullptr, FALSE, waitMs, QS_ALLINPUT);
  }
  return false;
}

}  // namespace tf2::native::main_internal
