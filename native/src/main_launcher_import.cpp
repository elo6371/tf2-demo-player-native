#include "main_launcher_import.h"

#include <cstdlib>

#include "launcher_surface.h"
#include "main_internal.h"
#include "native_ui.h"

namespace tf2::native::main_internal {

bool runLauncherImport(HWND window, LauncherSurface& surface, D2dShellRuntime& runtime,
    LauncherImportState& state, std::filesystem::path& commandDemo, DemoSession& session,
    DemoSessionRequest& request) {
  ULONGLONG lastAnalysisFrame = 0;
  double resultsReadyMs = -1.0;
  while (surface.pump(window, runtime)) {
    if (state.load == LauncherLoad::Analyzing) {
      commandDemo = state.demo;
      request.analysisScanEnabled = !state.skipAnalysis;
      request.analysisOnly = !state.skipAnalysis;
      request.importProgress = [&](unsigned percent) {
        state.progress = percent;
        traceFmt("analysis: launcher progress=%u", percent);
        const auto now = GetTickCount64();
        if (percent != 1 && now - lastAnalysisFrame < 32) return IsWindow(window) != FALSE;
        lastAnalysisFrame = now;
        return surface.pump(window, runtime, true);
      };
      request.finishMotionAnalysis = [&state] { return !state.skipAnalysis; };
      traceFmt("analysis: launcher scan start motion=%d", request.analysisScanEnabled ? 1 : 0);
      const double analysisStartMs = traceNowMs();
      const auto status = openDemoSession(session, request);
      const double sessionMs = traceNowMs() - analysisStartMs;
      request.importProgress = {};
      request.finishMotionAnalysis = {};
      if (status == DemoSessionStatus::Ok) {
        const double statsStartMs = traceNowMs();
        state.progress = 100;
        state.load = LauncherLoad::Results;
        if (!state.skipAnalysis) state.selection = -2;
        if (state.skipAnalysis) {
          state.playbackKills = buildMatchTimeline(session.networkSummary, nullptr).kills;
        } else if (state.analyzeMatch) {
          state.matchStats = session.cachedMatchStats.valid
            ? session.cachedMatchStats
            : buildDemoMatchStats(session.networkSummary);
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
        state.error = request.nativeUi.snapshot().error;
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
          state.progress = percent;
          const auto now = GetTickCount64();
          if (percent != 1 && now - lastAnalysisFrame < 32) return IsWindow(window) != FALSE;
          lastAnalysisFrame = now;
          return surface.pump(window, runtime, true);
        };
        const auto upgStatus = upgradeDemoSessionForPlayback(session, request);
        request.importProgress = {};
        if (upgStatus != DemoSessionStatus::Ok) return false;
        state.progress = 100;
      }
      return surface.pump(window, runtime, true) && IsWindow(window) != FALSE;
    }
    MsgWaitForMultipleObjects(0, nullptr, FALSE, 32, QS_ALLINPUT);
  }
  return false;
}

}  // namespace tf2::native::main_internal
