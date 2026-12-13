#pragma once

#include <windows.h>
#include <filesystem>
#include <string>
#include <vector>

#include "demo_match_timeline.h"

namespace tf2::native {
class D2dShellRuntime;
}

namespace tf2::native::main_internal {

class LauncherSurface;
struct DemoSession;
struct DemoSessionRequest;

enum class LauncherLoad { Inactive, ChooseDemo, Selected, Analyzing, Results, Preparing };

struct LauncherImportState {
  LauncherLoad load = LauncherLoad::Inactive;
  std::filesystem::path demo;
  unsigned progress = 0;
  std::string error;
  bool skipAnalysis = false;
  bool analyzeMatch = true;
  DemoMatchStats matchStats;
  std::vector<MatchTimelineKill> playbackKills;
  int selection = -2;  // -2 waits, -1 plays from the beginning.
};

bool runLauncherImport(HWND window, LauncherSurface& surface, D2dShellRuntime& runtime,
    LauncherImportState& state, std::filesystem::path& commandDemo, DemoSession& session,
    DemoSessionRequest& request);

}  // namespace tf2::native::main_internal
