#pragma once
// Modularized from main.cpp: D2D launcher & workspace UI callbacks, attach & perf structs.
// --window-size pins the OUTER window rect for the whole run. The flag is
// pre-scanned in wWinMain before the window exists, so the DPI handler below can
// refuse the system-suggested rect instead of resizing a frame a gate hashes.
// W1: TF2_NATIVE_WINDOW_SIZE pins it the same way when the flag is absent.
// I2 (2026-11-23): it moved to file scope so toggleProductFullscreen() below --
// which needs it to report the same refusal setWindowFullscreen() applies -- can
// read it. A static inside the anonymous namespace that follows would also be
// visible from global scope, but not from a definition that sits ABOVE it.
#include "demo_batch_scan.h"
static bool g_windowSizePinned = false;
static tf2::native::DemoLibrary g_demoLibrary;
static bool g_demoLibraryLoaded = false;
static std::filesystem::path demoLibraryIndexPath() {
  wchar_t exeBuf[MAX_PATH]{};
  const DWORD len = GetModuleFileNameW(nullptr, exeBuf, MAX_PATH);
  if (len > 0 && len < MAX_PATH) {
    const std::filesystem::path exeDir = std::filesystem::path(exeBuf).parent_path();
    if (!exeDir.empty()) return exeDir / L"demo_library_index.tsv";
  }
  const auto ini = tf2::native::uiSettingsPath();
  return ini.empty() ? std::filesystem::path{} : (ini.parent_path() / L"demo_library_index.tsv");
}
static tf2::native::DemoLibrary* d2dDemoLibraryCallback(void*) {
  if (!g_demoLibraryLoaded) {
    g_demoLibraryLoaded = true;
    g_demoLibrary.loadIndex(demoLibraryIndexPath());
  }
  return &g_demoLibrary;
}

// I2 (2026-11-23): F11 toggles borderless fullscreen, and the camera script's
// 'fullscreen' step drives the SAME function so a gate can prove what the key
// does without synthesising input. windowFullscreen()/setWindowFullscreen()
// (src/main_ui.cpp) stay the one implementation, so the refusal cases -- a pinned
// --window-size, no monitor, no placement -- are reported exactly once, from there.
// This has to be a plain file-scope block and NOT a nested definition inside the
// anonymous namespace below: writing 'namespace tf2::native::main_internal {'
// inside an anonymous namespace declares a NEW inner tf2::native, and every
// unqualified name in the rest of that block then resolves against the empty inner
// one (C2039 on logsPanelLayout, paneForClientX, UiCommand, ...).
static HWND g_productWindow = nullptr;

// D2D step 2 (owner 2026-12-03): the startup window is 940x640 logical DIPs,
// scaled to the monitor DPI and centred, unless --window-size / the environment
// pinned the rect. The client size is what the design specifies; the outer rect
// is derived with the window's own style so the client matches at every DPI.
static void applyD2dStartupWindowSize(HWND window) {
  if (!window || g_windowSizePinned) return;
  UINT dpi = GetDpiForWindow(window);
  if (dpi < 48u || dpi > 768u) dpi = 96u;
  RECT rect{};
  rect.right = MulDiv(940, static_cast<int>(dpi), 96);
  rect.bottom = MulDiv(640, static_cast<int>(dpi), 96);
  if (!AdjustWindowRectExForDpi(&rect, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi)) return;
  const int width = rect.right - rect.left;
  const int height = rect.bottom - rect.top;
  MONITORINFO info{};
  info.cbSize = sizeof(info);
  const HMONITOR monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
  int x = CW_USEDEFAULT;
  int y = CW_USEDEFAULT;
  if (monitor && GetMonitorInfoW(monitor, &info)) {
    const int workWidth = info.rcWork.right - info.rcWork.left;
    const int workHeight = info.rcWork.bottom - info.rcWork.top;
    x = info.rcWork.left + (workWidth - width) / 2;
    y = info.rcWork.top + (workHeight - height) / 2;
  }
  SetWindowPos(window, nullptr, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
}

struct RecentDemoMetaCacheEntry {
  bool exists = false;
  bool analyzed = false;
  std::string mapName;
};

static std::unordered_map<std::wstring, RecentDemoMetaCacheEntry> g_recentDemoMetaCache;
static bool g_demoCacheStatsValid = false;
static std::uint64_t g_demoCacheBytes = 0;
static std::size_t g_demoCacheFiles = 0;

static void refreshDemoCacheStats(bool force = false) {
  if (g_demoCacheStatsValid && !force) return;
  g_demoCacheBytes = 0;
  g_demoCacheFiles = 0;
  std::error_code ec;
  const auto dir = tf2::native::demoCacheDirectory();
  if (!dir.empty() && std::filesystem::is_directory(dir, ec) && !ec) {
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
      if (ec) break;
      std::error_code fe;
      if (!entry.is_regular_file(fe) || fe) continue;
      const auto ext = entry.path().extension().wstring();
      if (ext == L".analysis" || ext == L".playback") {
        const auto sz = entry.file_size(fe);
        if (!fe) { g_demoCacheBytes += static_cast<std::uint64_t>(sz); ++g_demoCacheFiles; }
      }
    }
  }
  g_demoCacheStatsValid = true;
}

void d2dClearDemoCacheCallback(void*) {
  if (g_launcherImport.load == LauncherLoad::Analyzing
      || g_launcherImport.load == LauncherLoad::Preparing) return;
  refreshDemoCacheStats(true);
  if (g_demoCacheFiles == 0) {
    MessageBoxW(g_productWindow,
      tf2::native::uiPick(L"当前没有可清理的 Demo 缓存文件。", L"Demo cache is already empty.", L"정리할 데모 캐시 파일이 없습니다."),
      tf2::native::uiPick(L"Demo 缓存", L"Demo Cache", L"데모 캐시"),
      MB_OK | MB_ICONINFORMATION);
    return;
  }
  const double mb = static_cast<double>(g_demoCacheBytes) / (1024.0 * 1024.0);
  wchar_t msg[320]{};
  if (tf2::native::uiKorean()) {
    _snwprintf_s(msg, _TRUNCATE,
      L"캐시된 분석/재생 파일 %zu개(약 %.1f MB)를 정리할까요?\n원본 .dem 파일과 북마크는 삭제되지 않습니다.",
      g_demoCacheFiles, mb);
  } else if (tf2::native::uiEnglish()) {
    _snwprintf_s(msg, _TRUNCATE,
      L"Clear %zu cached analysis/playback file(s) (%.1f MB)?\nOriginal .dem files and bookmarks will NOT be deleted.",
      g_demoCacheFiles, mb);
  } else {
    _snwprintf_s(msg, _TRUNCATE,
      L"确定清理 %zu 个分析与回放缓存文件（约 %.1f MB）吗？\n不会删除任何 .dem 原文件或书签。",
      g_demoCacheFiles, mb);
  }
  const int choice = MessageBoxW(g_productWindow, msg,
    tf2::native::uiPick(L"清理 Demo 缓存", L"Clear Demo Cache", L"데모 캐시 정리"),
    MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION);
  if (choice != IDYES) return;
  std::error_code ec;
  const auto dir = tf2::native::demoCacheDirectory();
  if (!dir.empty() && std::filesystem::is_directory(dir, ec) && !ec) {
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
      if (ec) break;
      std::error_code fe;
      if (!entry.is_regular_file(fe) || fe) continue;
      const auto ext = entry.path().extension().wstring();
      if (ext == L".analysis" || ext == L".playback") {
        std::filesystem::remove(entry.path(), fe);
      }
    }
  }
  g_recentDemoMetaCache.clear();
  refreshDemoCacheStats(true);
  if (g_productWindow) InvalidateRect(g_productWindow, nullptr, FALSE);
}

static std::wstring normalizeRecentPathKey(const std::filesystem::path& path) {
  std::wstring key = path.lexically_normal().wstring();
  for (wchar_t& ch : key) {
    if (ch >= L'A' && ch <= L'Z') ch = static_cast<wchar_t>(ch - L'A' + L'a');
    if (ch == L'/') ch = L'\\';
  }
  return key;
}

static std::string readDemoHeaderMapNameFast(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in.is_open()) return {};
  char header[1072]{};
  in.read(header, sizeof(header));
  if (in.gcount() < 800) return {};
  if (std::memcmp(header, "HL2DEMO", 7) != 0) return {};
  constexpr std::size_t kMapOffset = 536;
  constexpr std::size_t kMapLen = 260;
  std::string map;
  map.reserve(64);
  for (std::size_t i = 0; i < kMapLen; ++i) {
    const char c = header[kMapOffset + i];
    if (c == '\0') break;
    if (static_cast<unsigned char>(c) >= 0x20u && static_cast<unsigned char>(c) < 0x7Fu) {
      map.push_back(c);
    }
  }
  while (!map.empty() && map.back() == ' ') map.pop_back();
  return map;
}

static const RecentDemoMetaCacheEntry& queryRecentDemoMeta(const std::filesystem::path& path) {
  static const RecentDemoMetaCacheEntry kEmpty{};
  if (path.empty()) return kEmpty;
  const std::wstring key = normalizeRecentPathKey(path);
  auto it = g_recentDemoMetaCache.find(key);
  if (it != g_recentDemoMetaCache.end()) return it->second;
  RecentDemoMetaCacheEntry entry{};
  std::error_code ec;
  entry.exists = std::filesystem::is_regular_file(path, ec) && !ec;
  if (entry.exists) {
    entry.mapName = readDemoHeaderMapNameFast(path);
    entry.analyzed = tf2::native::main_internal::hasDemoAnalysisCache(path);
  }
  if (g_recentDemoMetaCache.size() >= 128u) {
    g_recentDemoMetaCache.clear();
  }
  auto [inserted, _] = g_recentDemoMetaCache.emplace(key, std::move(entry));
  return inserted->second;
}

static void markRecentDemoMetaAnalyzed(const std::filesystem::path& path, const std::string& mapName) {
  if (path.empty()) return;
  const std::wstring key = normalizeRecentPathKey(path);
  auto& entry = g_recentDemoMetaCache[key];
  entry.exists = true;
  entry.analyzed = true;
  if (!mapName.empty()) entry.mapName = mapName;
  else if (entry.mapName.empty()) entry.mapName = readDemoHeaderMapNameFast(path);
}

// D2D step 2: the runtime owns drawing and startup input only; every action it
// performs goes through an existing product path (chooseDemoFile/openDemo,
// openRecentDemo, cancelImport, WM_CLOSE).
tf2::native::UiSnapshot d2dSnapshotCallback(void*) {
  const bool launcherVisible = g_d2dRuntime.stage() == tf2::native::ShellStage::Startup;
  tf2::native::UiSnapshot snapshot = g_nativeUi
    ? g_nativeUi->snapshot(launcherVisible) : tf2::native::UiSnapshot{};
  snapshot.analyzeMatch = g_launcherImport.analyzeMatch;
  snapshot.skipMotionAnalysis = g_launcherImport.skipAnalysis;
  if (g_launcherImport.load == LauncherLoad::Results
      && !g_launcherImport.demo.empty() && snapshot.motionAnalysis.valid) {
    const auto& prev = queryRecentDemoMeta(g_launcherImport.demo);
    const bool newlyAnalyzed = !prev.analyzed;
    markRecentDemoMetaAnalyzed(g_launcherImport.demo, snapshot.mapName);
    if (newlyAnalyzed) g_demoCacheStatsValid = false;
  }
  if (launcherVisible) {
    refreshDemoCacheStats(false);
    snapshot.demoCacheBytes = g_demoCacheBytes;
    snapshot.demoCacheFiles = g_demoCacheFiles;
  }
  if (launcherVisible && !snapshot.recentDemos.empty()) {
    snapshot.recentDemoAnalyzed.resize(snapshot.recentDemos.size(), false);
    snapshot.recentDemoMaps.resize(snapshot.recentDemos.size());
    for (std::size_t i = 0; i < snapshot.recentDemos.size(); ++i) {
      const auto& meta = queryRecentDemoMeta(snapshot.recentDemos[i]);
      snapshot.recentDemoAnalyzed[i] = meta.exists && meta.analyzed;
      snapshot.recentDemoMaps[i] = meta.mapName;
    }
  }
  if (g_launcherImport.load == LauncherLoad::Selected) {
    snapshot.demoPath = g_launcherImport.demo;
    snapshot.motionAnalysis = {};
    snapshot.mapName = queryRecentDemoMeta(g_launcherImport.demo).mapName;
    snapshot.recordingType.clear();
    snapshot.ticks = 0;
    static std::filesystem::path s_lastSelectedPath;
    static tf2::native::ScannedDemoEntry s_lastSelectedEntry;
    if (s_lastSelectedPath != g_launcherImport.demo) {
      s_lastSelectedPath = g_launcherImport.demo;
      s_lastSelectedEntry = {};
      (void)tf2::native::readDemoHeaderFast(g_launcherImport.demo, s_lastSelectedEntry);
    }
    if (s_lastSelectedEntry.valid) {
      if (snapshot.mapName.empty()) snapshot.mapName = s_lastSelectedEntry.mapName;
      if (s_lastSelectedEntry.recordingType == tf2::native::ScannedRecordingType::SourceTv) {
        snapshot.recordingType = "SourceTV";
      } else if (s_lastSelectedEntry.recordingType == tf2::native::ScannedRecordingType::Pov) {
        snapshot.recordingType = "POV";
      }
      snapshot.ticks = s_lastSelectedEntry.ticks;
    }
    snapshot.screen = tf2::native::UiScreen::Opening;
    snapshot.importStatus = tf2::native::ImportStatus::Idle;
  }
  if (g_launcherImport.load == LauncherLoad::Analyzing || g_launcherImport.load == LauncherLoad::Preparing) {
    snapshot.screen = tf2::native::UiScreen::Opening;
    snapshot.demoPath = g_launcherImport.demo;
    if (snapshot.mapName.empty()) {
      snapshot.mapName = queryRecentDemoMeta(g_launcherImport.demo).mapName;
    }
    const bool cachedReady = g_launcherImport.load == LauncherLoad::Analyzing
      && !g_launcherImport.skipAnalysis
      && queryRecentDemoMeta(g_launcherImport.demo).analyzed;
    snapshot.importStatus = cachedReady
      ? tf2::native::ImportStatus::Complete
      : tf2::native::ImportStatus::Indexing;
    snapshot.importProgress = cachedReady ? 100u : g_launcherImport.progress;
    snapshot.motionAnalysis = {};
    snapshot.integrity = {};
    snapshot.preparingPlayback = g_launcherImport.load == LauncherLoad::Preparing || g_launcherImport.skipAnalysis;
  }
  if (g_launcherImport.load == LauncherLoad::Results
      && snapshot.screen == tf2::native::UiScreen::Player) {
    snapshot.screen = tf2::native::UiScreen::ImportReview;
  }
  if (!g_launcherImport.error.empty() && g_launcherImport.load == LauncherLoad::ChooseDemo) {
    snapshot.screen = tf2::native::UiScreen::Error;
    snapshot.error = g_launcherImport.error;
  }
  // The workspace bar reports the transport the frame loop actually moves. The
  // controller's own tick only follows the HUD shell, which D2D does not run.
  if (g_playback.enabled) {
    snapshot.tick = g_playback.tick;
    snapshot.ticks = g_playback.endTick;
    snapshot.playing = !g_playback.paused;
    snapshot.reverse = g_playback.reverse;
  }
  if (!g_resolvedMapName.empty()) {
    snapshot.resolvedMapName = g_resolvedMapName;
    snapshot.mapUsedFallbackVersion = g_mapUsedFallbackVersion;
  }
  return snapshot;
}

static bool g_choosingDemoFile = false;

// Relaunch through the normal map and model loader, with an analysis review
// before the workspace is opened.
bool d2dOpenDemoPath(std::filesystem::path path) {
  if (path.empty() || g_choosingDemoFile) return false;
  if (g_launcherImport.load == LauncherLoad::Analyzing || g_launcherImport.load == LauncherLoad::Preparing) return false;
  if (g_launcherImport.load == LauncherLoad::ChooseDemo || g_launcherImport.load == LauncherLoad::Selected
      || g_launcherImport.load == LauncherLoad::Results) {
    if (g_launcherImport.load == LauncherLoad::Results && path == g_launcherImport.demo) return true;
    g_launcherImport.demo = std::move(path);
    g_launcherImport.error.clear();
    g_launcherImport.matchStats = {};
    g_launcherImport.playbackKills.clear();
    g_playback.abLoopEnabled = false;
    g_playback.abLoopStartTick = -1;
    g_playback.abLoopEndTick = -1;
    g_activeDemoFilePath = g_launcherImport.demo;
    g_freeCamPath.clear();
    tf2::native::main_internal::loadTickBookmarksSidecar(g_activeDemoFilePath, g_playback.tickBookmarks);
    g_launcherImport.progress = 0;
    g_launcherImport.skipAnalysis = false;
    g_launcherImport.selection = -2;
    SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
    g_launcherImport.load = LauncherLoad::Analyzing;
    return true;
  }
  // Owner 2026-12-03: opening a recording from the launcher must show the same
  // picture as `--demo`, because that is the only path that loads the map, the
  // entity models and the weapon. Opening the session in place bound the
  // transport but left the launch world behind, so the tick advanced while the
  // scene (and the viewmodel) did not change. Relaunching into the verified
  // --demo path is the smallest correct step until an in-place map swap exists.
  wchar_t modulePath[MAX_PATH]{};
  const DWORD moduleLength = GetModuleFileNameW(nullptr, modulePath, MAX_PATH);
  if (moduleLength == 0 || moduleLength >= MAX_PATH) {
    traceFmt("analysis: d2d open relaunch failed reason=exe-path");
    return false;
  }
  std::wstring commandLine;
  commandLine.reserve(MAX_PATH + path.wstring().size() + 32);
  commandLine += L'"';
  commandLine += modulePath;
  commandLine += L"\" --launcher-import --demo \"";
  commandLine += path.wstring();
  // No --ui-shell-d2d here: D2D is the default since 2026-12-04, so a relaunch
  // that re-stated it would keep the launcher coupled to a switch the product no
  // longer needs -- and would break the moment the default is renamed.
  commandLine += L"\"";
  if (!g_d2dRequestedTfRoot.empty()) {
    commandLine += L" --tf-root \"";
    commandLine += g_d2dRequestedTfRoot.wstring();
    commandLine += L"\"";
  }
  if (g_d2dRelaunchAudioDisabled) commandLine += L" --audio-disabled";
  if (g_d2dRelaunchLowMemory) commandLine += L" --quality low-memory";
  if (g_d2dBroadcastEnabled) commandLine += L" --hud-broadcast";
  if (tf2::native::main_internal::g_cliProjectileModels) commandLine += L" --projectile-models on";
  if (tf2::native::main_internal::g_cliDeathVisibility) commandLine += L" --death-visibility on";
  if (tf2::native::main_internal::g_cliHideRagdolls) commandLine += L" --hide-ragdolls on";
  if (tf2::native::main_internal::g_cliMoveBlendSource) commandLine += L" --move-blend source";
  STARTUPINFOW startupInfo{};
  startupInfo.cb = sizeof(startupInfo);
  PROCESS_INFORMATION processInfo{};
  const BOOL created = CreateProcessW(nullptr, commandLine.data(), nullptr, nullptr,
    FALSE, 0, nullptr, nullptr, &startupInfo, &processInfo);
  if (!created) {
    traceFmt("analysis: d2d open relaunch failed reason=create-process error=%lu",
      static_cast<unsigned long>(GetLastError()));
    return false;
  }
  CloseHandle(processInfo.hThread);
  CloseHandle(processInfo.hProcess);
  traceFmt("analysis: d2d open relaunch path=%s", path.u8string().c_str());
  if (g_productWindow) {
    PostMessageW(g_productWindow, WM_CLOSE, 0, 0);
  }
  return true;
}

void d2dOpenFileCallback(void*) {
  if (!g_nativeUi || !g_productWindow || g_choosingDemoFile) return;
  if (g_launcherImport.load == LauncherLoad::Analyzing || g_launcherImport.load == LauncherLoad::Preparing) return;
  std::filesystem::path path;
  bool picked = false;
  {
    g_choosingDemoFile = true;
    struct ResetGuard { ~ResetGuard() { g_choosingDemoFile = false; } } guard;
    picked = chooseDemoFile(g_productWindow, path);
  }
  if (picked && IsWindow(g_productWindow)) (void)d2dOpenDemoPath(std::move(path));
}

void d2dOpenDemoPathCallback(void*, const std::filesystem::path& path) {
  if (!g_nativeUi || g_choosingDemoFile || path.empty()) return;
  (void)d2dOpenDemoPath(path);
}

void d2dSelectDemoPathCallback(void*, const std::filesystem::path& path) {
  if (!g_nativeUi || g_choosingDemoFile || path.empty()
      || g_launcherImport.load == LauncherLoad::Inactive
      || g_launcherImport.load == LauncherLoad::Analyzing
      || g_launcherImport.load == LauncherLoad::Preparing) return;
  if (path == g_launcherImport.demo && g_launcherImport.load != LauncherLoad::ChooseDemo) return;
  g_launcherImport.demo = path;
  g_launcherImport.matchStats = {};
  g_launcherImport.progress = 0;
  g_launcherImport.skipAnalysis = false;
  g_launcherImport.selection = -2;
  g_launcherImport.load = queryRecentDemoMeta(g_launcherImport.demo).analyzed
    ? LauncherLoad::Analyzing
    : LauncherLoad::Selected;
}

void d2dStartBatchScanCallback(void*) {
  if (!g_productWindow || g_choosingDemoFile) return;
  if (g_demoLibrary.isScanning()) {
    g_demoLibrary.cancelScan();
    return;
  }
  std::filesystem::path folder;
  bool picked = false;
  {
    g_choosingDemoFile = true;
    struct ResetGuard { ~ResetGuard() { g_choosingDemoFile = false; } } guard;
    std::filesystem::path defaultDir;
    auto tryRoot = [&](const std::filesystem::path& root) {
      if (!defaultDir.empty() || root.empty()) return;
      std::error_code ec;
      if (std::filesystem::is_directory(root / L"demos", ec) && !ec) {
        defaultDir = root / L"demos";
      } else if (std::filesystem::is_directory(root / L"tf" / L"demos", ec) && !ec) {
        defaultDir = root / L"tf" / L"demos";
      } else if (std::filesystem::is_directory(root, ec) && !ec) {
        defaultDir = root;
      }
    };
    if (g_nativeUi) tryRoot(g_nativeUi->settings().tfRoot);
    if (defaultDir.empty()) {
      tryRoot(std::filesystem::path(L"D:\\SteamLibrary\\steamapps\\common\\Team Fortress 2\\tf"));
      tryRoot(std::filesystem::path(L"C:\\Program Files (x86)\\Steam\\steamapps\\common\\Team Fortress 2\\tf"));
    }
    if (!defaultDir.empty()) {
      std::error_code ec;
      const auto canon = std::filesystem::weakly_canonical(defaultDir, ec);
      if (!ec && !canon.empty()) defaultDir = canon;
      defaultDir.make_preferred();
    }

    const HRESULT coHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const bool coOwned = SUCCEEDED(coHr);
    IFileOpenDialog* dialog = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))) && dialog) {
      DWORD options = 0;
      if (SUCCEEDED(dialog->GetOptions(&options))) {
        dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
      }
      dialog->SetTitle(L"选择要批量扫描的 Demo 文件夹 / Select demo folder");
      if (!defaultDir.empty()) {
        IShellItem* initialFolder = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(defaultDir.c_str(), nullptr, IID_PPV_ARGS(&initialFolder))) && initialFolder) {
          dialog->SetFolder(initialFolder);
          dialog->SetDefaultFolder(initialFolder);
          initialFolder->Release();
        }
      }
      if (SUCCEEDED(dialog->Show(g_productWindow))) {
        IShellItem* resultItem = nullptr;
        if (SUCCEEDED(dialog->GetResult(&resultItem)) && resultItem) {
          PWSTR pathStr = nullptr;
          if (SUCCEEDED(resultItem->GetDisplayName(SIGDN_FILESYSPATH, &pathStr)) && pathStr) {
            folder = std::filesystem::path(pathStr);
            picked = true;
            CoTaskMemFree(pathStr);
          }
          resultItem->Release();
        }
      }
      dialog->Release();
    }
    if (coOwned) CoUninitialize();
  }
  if (picked && !folder.empty()) {
    g_demoLibraryLoaded = true;
    g_demoLibrary.startScan(folder, demoLibraryIndexPath());
  }
}

void d2dCancelBatchScanCallback(void*) {
  g_demoLibrary.cancelScan();
}

void d2dOpenRecentCallback(void*, std::size_t index) {
  if (!g_nativeUi || g_choosingDemoFile) return;
  const auto& recent = g_nativeUi->settings().recentDemos;
  if (index < recent.size()) (void)d2dOpenDemoPath(recent[index]);
}

void d2dSelectRecentCallback(void*, std::size_t index) {
  if (!g_nativeUi || g_choosingDemoFile || g_launcherImport.load == LauncherLoad::Inactive
      || g_launcherImport.load == LauncherLoad::Analyzing || g_launcherImport.load == LauncherLoad::Preparing) return;
  const auto& recent = g_nativeUi->settings().recentDemos;
  if (index >= recent.size() || (recent[index] == g_launcherImport.demo
      && g_launcherImport.load != LauncherLoad::ChooseDemo)) return;
  g_launcherImport.demo = recent[index];
  g_launcherImport.matchStats = {};
  g_launcherImport.progress = 0;
  g_launcherImport.skipAnalysis = false;
  g_launcherImport.selection = -2;
  g_launcherImport.load = queryRecentDemoMeta(g_launcherImport.demo).analyzed
    ? LauncherLoad::Analyzing
    : LauncherLoad::Selected;
}

void d2dAnalyzeDemoCallback(void*, int selectedRecent) {
  if (!g_nativeUi || g_choosingDemoFile || g_launcherImport.load == LauncherLoad::Analyzing
      || g_launcherImport.load == LauncherLoad::Preparing) {
    return;
  }
  std::filesystem::path target;
  if (g_launcherImport.load == LauncherLoad::Selected || g_launcherImport.load == LauncherLoad::Results) {
    target = g_launcherImport.demo;
  } else if (selectedRecent >= 0) {
    const auto& recent = g_nativeUi->settings().recentDemos;
    if (static_cast<std::size_t>(selectedRecent) < recent.size()) {
      target = recent[static_cast<std::size_t>(selectedRecent)];
    }
  }
  if (target.empty()) {
    d2dOpenFileCallback(nullptr);
    return;
  }
  if (g_launcherImport.load == LauncherLoad::Results && target == g_launcherImport.demo) {
    g_launcherImport.load = LauncherLoad::Selected;
  }
  (void)d2dOpenDemoPath(target);
}

bool d2dPlayDemoCallback(void*) {
  if (g_launcherImport.load == LauncherLoad::Selected || g_launcherImport.load == LauncherLoad::Analyzing) {
    if (g_launcherImport.skipAnalysis) return false;
    const int choice = MessageBoxW(g_productWindow,
      tf2::native::uiText(tf2::native::UiTextId::SkipAnalysisPrompt), tf2::native::uiText(tf2::native::UiTextId::PlayDemoDirect),
      MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION);
    traceFmt("analysis: launcher skip confirmed=%d", choice == IDYES ? 1 : 0);
    if (choice == IDYES) {
      g_launcherImport.skipAnalysis = true;
      g_launcherImport.selection = -1;
      g_launcherImport.load = LauncherLoad::Analyzing;
    }
    return false;
  }
  if (g_launcherImport.load == LauncherLoad::Results) {
    g_launcherImport.selection = -1;
    return false;  // The renderer opens the workspace once the map is ready.
  }
  if (!g_nativeUi || !g_playback.enabled) return false;
  const auto snapshot = g_nativeUi->snapshot();
  if (snapshot.screen == tf2::native::UiScreen::ImportReview
      && !g_nativeUi->confirmImport()) return false;
  traceFmt("analysis: launcher play requested tick=%d paused=%d",
    static_cast<int>(g_playback.tick), g_playback.paused ? 1 : 0);
  return snapshot.screen == tf2::native::UiScreen::ImportReview
    || snapshot.screen == tf2::native::UiScreen::Player;
}

// The results page enters the workspace at the anomaly's first playback tick.
bool d2dActivateRowCallback(void*, std::size_t index) {
  if (!g_nativeUi) return false;
  const tf2::native::UiResultActivation activation =
    tf2::native::activateResultRow(g_analysisResultRows, index);
  if (!activation.valid) {
    traceFmt("analysis: d2d results click index=%zu refused rows=%zu", index,
      g_analysisResultRows.size());
    return false;
  }
  if (g_launcherImport.load == LauncherLoad::Results) {
    g_launcherImport.selection = static_cast<int>(index);
    return false;
  }
  // The analysis projection already converted the detector's SERVER ticks to
  // playback ticks (firstDataNetTick - firstDataEntryTick), so the row arithmetic
  // is in the transport's range. Subtracting an offset again would double-convert
  // and clamp every click to endTick.
  const std::int32_t lastTick = (std::max)(std::int32_t(0), g_playback.endTick);
  const auto seekTick = static_cast<std::int32_t>(std::clamp<std::int64_t>(
    static_cast<std::int64_t>(activation.row.startTick) - std::llround(2.0 * g_playback.tickRate),
    0, lastTick));
  tf2::native::PlaybackRequest seek;
  seek.kind = tf2::native::PlaybackRequestKind::JumpTicks;
  seek.tick = seekTick;
  seek.source = "d2d-results";
  const tf2::native::PlaybackResult seekResult = applyPlaybackRequest(seek);
  const bool seekAccepted =
    seekResult.status == tf2::native::PlaybackRequestStatus::Applied
    || seekResult.status == tf2::native::PlaybackRequestStatus::SameTick;
  if (!seekAccepted) return false;
  tf2::native::PlaybackRequest pause;
  pause.kind = tf2::native::PlaybackRequestKind::SetPaused;
  pause.paused = true;
  pause.source = "d2d-results";
  applyPlaybackRequest(pause);
  if (activation.row.switchesPlayer && activation.row.entity >= 0) {
    if (g_recordingClassification.kind == tf2::native::DemoRecordingKind::Pov
        && g_recordingClassification.recorderEntityIndex > 0
        && activation.row.entity == g_recordingClassification.recorderEntityIndex) {
      followQueuePush(tf2::native::FollowAction::BackToPov, -1, 0);
    } else {
      g_spectateManualTarget = activation.row.entity;
    }
  }
  if (g_nativeUi->snapshot().screen == tf2::native::UiScreen::ImportReview) {
    (void)g_nativeUi->confirmImport();
  }
  traceFmt("analysis: d2d results click index=%d start=%d seek=%d kind=%s entity=%d switch=%d seeked=%d playing=%d tick=%d",
    activation.row.index, static_cast<int>(activation.row.startTick),
    static_cast<int>(seekTick),
    tf2::native::uiMotionAnomalyKindName(activation.row.kind),
    static_cast<int>(activation.row.entity), activation.row.switchesPlayer ? 1 : 0,
    seekAccepted ? 1 : 0,
    g_playback.paused ? 0 : 1,
    static_cast<int>(g_playback.tick));
  return seekAccepted;
}

// Step 4: the workspace's own inputs. The five tracks, the review banner and the
// player column are composed by the pure timeline composers in the shell; this is
// where the product hands over what they need, from the same state the HUD uses.
void d2dWorkspaceDataCallback(void*, tf2::native::D2dWorkspaceInput& input) {
  input.broadcaster = g_demoBroadcaster;
  input.broadcastEnabled = g_d2dBroadcastEnabled;
  input.mapOpen = tf2::native::mapOverviewOpen();
  input.splitEnabled = g_paneSplit && !g_popout.active && g_renderer
    && g_renderer->paneLayout() == tf2::native::PaneLayout::Split;
  input.splitPopout = g_paneSplit && g_popout.active;
  input.splitFraction = g_workspaceSplitFraction;
  input.cameraMode = g_paneSplit && !g_popout.active && g_activePane == 1u
    ? g_pane1CameraMode.mode() : g_cameraMode.mode();
  input.outlineEnabled = g_overlayToggle.enabled();
  input.stackDamageNumbers = g_stackDamageNumbers;
  if (g_nativeUi) {
    input.volumePercent = static_cast<int>(g_nativeUi->volume() * 100.0f + 0.5f);
    input.muted = g_nativeUi->muted();
  }
  if (!g_launcherImport.skipAnalysis) {
    input.timeline = &tf2::native::main_internal::uiShellMatchTimeline();
    input.anomaliesPtr = &tf2::native::main_internal::hudTimelineAnomalies();
    input.focus = tf2::native::main_internal::hudTimelineFocus();
    input.focusedAnomalyIndex = tf2::native::main_internal::hudTimelineFocusIndex();
    input.viewPtr = &tf2::native::main_internal::hudTimelineViewRef();
    input.viewSeq = tf2::native::main_internal::hudTimelineViewSeq();
    input.review = g_timelineReview.view();
  }
  // Task 7: the speed row shows the transport's own value; the shell never keeps
  // a speed of its own, so the readout cannot disagree with the clock.
  input.playbackSpeed = g_playback.speed;
  // The strip and the review both count server ticks; playback runs on entry ticks.
  // The composer is handed the playback tick and adds this back, exactly as
  // hudTimelineHitTest() does for the HUD's own clicks.
  input.playheadPlaybackTick = g_playback.tick;
  input.playbackEndTick = g_playback.endTick;
  input.tickRate = g_playback.tickRate;
  input.playing = g_playback.enabled && !g_playback.paused;
  input.tick = g_playback.tick;
  input.followedEntity = g_paneSplit && !g_popout.active && g_activePane == 1u ? g_pane1Director.targetIndex()
    : (g_povTargetLeftPvs && g_povDesiredTargetEntity > 0
      ? g_povDesiredTargetEntity
      : (g_cameraDemoViewUsable && g_scenePovEye.offsetApplied
        ? static_cast<std::int32_t>(g_scenePovEye.entityIndex) : g_spectateDirector.targetIndex()));
  if (input.cameraMode == tf2::native::CameraMode::FreeLook) input.followedEntity = -1;
  input.followOnlyKills = g_renderer && g_renderer->settings().workspaceFollowOnlyKills;
  input.players = g_workspacePlayerRows;
  input.isPovDemo = g_recordingClassification.kind == tf2::native::DemoRecordingKind::Pov;
  input.povRecorderEntity = g_recordingClassification.recorderEntityIndex;
  input.povRecorderName = g_recordingClassification.recorderName;
  input.entityHistoryGapCount = g_entityHistoryGapCount;
  input.entityArchiveWriteFailed = tf2::native::entityHistoryArchiveWriteFailed();
  input.povTargetLeftPvs = g_povTargetLeftPvs;
  input.povHeldTargetDead = g_povHeldTargetDead;
  input.povHeldTargetName = g_povHeldTargetName;
  input.abLoopEnabled = g_playback.abLoopEnabled;
  input.abLoopStartTick = g_playback.abLoopStartTick;
  input.abLoopEndTick = g_playback.abLoopEndTick;
  input.tickBookmarks = g_playback.tickBookmarks;
  if (input.isPovDemo) {
    if (!g_povWorkspaceTimerStarted) {
      g_povWorkspaceOpenedAt = std::chrono::steady_clock::now();
      g_povWorkspaceTimerStarted = true;
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now() - g_povWorkspaceOpenedAt).count();
    input.povBannerElapsedMs = elapsed > 0x7fffffff ? 0x7fffffff : static_cast<std::int32_t>(elapsed);
  }
}

struct AttachDecodedTexture {
  std::uint32_t materialSlot = 0;
  std::uint32_t skinFamily = 0;
  std::string vtfPath;
  UINT width = 0;
  UINT height = 0;
  std::vector<std::uint8_t> rgba;
  bool decoded = false;
};

struct AttachPaintedSlot {
  std::uint32_t materialSlot = 0;
  std::uint32_t skinFamily = 0;
  std::string vmtPath;
  std::string vtfPath;
};

// Pure CPU output of P0-2 attach model preparation; contains zero GPU objects
// and zero references to main-thread tables, so it can be produced off-thread.
struct PreparedAttachPayload {
  std::string modelPath;
  std::string normalizedPath;
  std::string cacheKey;
  tf2::native::EntityMeshPriority priority = tf2::native::EntityMeshPriority::WorldProp;
  const char* stage = "attach";
  bool isCosmetic = false;
  std::vector<tf2::native::ModelDrawVertex> vertices;
  std::vector<tf2::native::ModelMeshMaterialRun> runs;
  tf2::native::ModelMetadata::SkinFamilyTable skinFamilies;
  std::vector<std::vector<std::string>> textureCandidates;
  std::vector<std::string> materialCandidates;
  std::string materialName;
  std::size_t textureSlots = 0;
  std::size_t textureNamesRead = 0;
  std::vector<AttachPaintedSlot> paintedSlots;
  std::vector<AttachDecodedTexture> decodedTextures;
  std::vector<std::string> boneNames;
  std::vector<tf2::native::ModelAttachment> attachments;
  std::vector<tf2::native::WearableBoneBinding> wearableBindings;
  std::vector<std::string> unresolvedPaintTraces;
  bool ok = false;
  std::string failStage;
  std::string failReason;
};

struct AttachCandidateRequest {
  std::string modelPath;
  std::string normalizedPath;
  tf2::native::EntityMeshPriority priority = tf2::native::EntityMeshPriority::WorldProp;
  const char* stage = "attach";
  bool isCosmetic = false;
  std::int32_t ownerEntity = -1;
  int visibilityTier = 2;
  float distSq = 0.0f;
};

PreparedAttachPayload prepareAttachMeshPayload(
    const tf2::native::AssetRoot& srcAssets,
    tf2::native::AssetStoreChain srcChain,
    const tf2::native::ItemSchema* srcSchema,
    std::string modelPath,
    std::string normalizedPath,
    tf2::native::EntityMeshPriority priority,
    bool lowMemoryTextureCap,
    bool collectWearableBindings,
    bool isCosmetic,
    const char* stage) {
  PreparedAttachPayload payload;
  payload.modelPath = std::move(modelPath);
  payload.normalizedPath = std::move(normalizedPath);
  payload.priority = priority;
  payload.isCosmetic = isCosmetic;
  payload.stage = stage ? stage : "attach";

  tf2::native::AssetReference reference;
  reference.hasModelPath = true;
  reference.modelPath = payload.modelPath;
  std::vector<tf2::native::AssetReference> references{std::move(reference)};
  auto requests = tf2::native::ModelLoader::buildRenderRequests(
    srcAssets, references, srcSchema, nullptr);
  if (requests.empty() || !requests.front().renderable) {
    payload.failStage = "resolve";
    payload.failReason = requests.empty() ? "no request" : requests.front().diagnostic;
    return payload;
  }
  tf2::native::ModelRenderRequest& request = requests.front();
  std::string meshError;
  if (!tf2::native::ModelLoader::buildBindPoseMeshLod0(request.inspection.metadata, meshError)
      || request.inspection.metadata.bindPoseVertices.size() < 3) {
    payload.failStage = "bind-pose";
    payload.failReason = meshError.empty() ? "fewer than three bind-pose vertices" : meshError;
    return payload;
  }
  std::string runsError;
  if (!tf2::native::ModelLoader::buildMaterialRuns(request.inspection.metadata, payload.runs, runsError)) {
    payload.failStage = "runs";
    payload.failReason = runsError;
    return payload;
  }
  payload.cacheKey = request.cacheKey;
  payload.vertices = std::move(request.inspection.metadata.bindPoseVertices);
  payload.textureSlots = request.inspection.metadata.textureCount;
  payload.textureNamesRead = request.inspection.metadata.textureNames.size();
  payload.skinFamilies = request.inspection.metadata.skinFamilies;
  payload.textureCandidates = request.inspection.metadata.textureCandidates;
  if (!request.inspection.metadata.textureCandidates.empty()) {
    payload.materialCandidates = request.inspection.metadata.textureCandidates.front();
  }
  if (!payload.materialCandidates.empty()) {
    payload.materialName = payload.materialCandidates.front();
  }

  payload.boneNames.reserve(request.inspection.metadata.bones.size());
  for (const auto& bone : request.inspection.metadata.bones) {
    payload.boneNames.push_back(bone.name);
  }
  payload.attachments = request.inspection.metadata.attachments;
  const bool bonemergedWeaponBones = std::any_of(
    request.inspection.metadata.bones.begin(), request.inspection.metadata.bones.end(),
    [](const auto& b) {
      return b.name == "weapon_bone_L" || b.name == "bip_hand_L" || b.name == "bip_hand_R"
        || b.name == "bip_lowerArm_L" || b.name == "bip_lowerArm_R";
    });
  if (collectWearableBindings || bonemergedWeaponBones) {
    payload.wearableBindings = tf2::native::wearableBoneBindings(request.inspection.metadata.bones);
  }

  const auto paintRead = [&srcChain](const std::string& resource) {
    return srcChain.lookup(resource).bytes;
  };
  std::set<std::uint32_t> attachSlots;
  for (const auto& run : payload.runs) attachSlots.insert(run.materialSlot);
  const std::uint32_t attachFamilies =
    tf2::native::selectableWeaponSkinFamilyCount(payload.skinFamilies);
  std::unordered_map<std::uint32_t, std::string> baseVtfBySlot;
  for (std::uint32_t family = 0; family < attachFamilies; ++family) {
    for (const std::uint32_t matSlot : attachSlots) {
      tf2::native::MaterialSlotResolution resolution;
      if (!tf2::native::resolveMaterialSlot(payload.skinFamilies, payload.textureCandidates,
            family, static_cast<std::int32_t>(matSlot), paintRead, resolution)) {
        payload.unresolvedPaintTraces.push_back(
          std::string(payload.stage) + ": paint result=unresolved path=" + payload.modelPath
          + " family=" + std::to_string(family) + " slot=" + std::to_string(matSlot)
          + " reason=" + resolution.reason);
        continue;
      }
      if (family == 0u) {
        baseVtfBySlot[matSlot] = resolution.vtfPath;
      } else {
        const auto baseIt = baseVtfBySlot.find(matSlot);
        if (baseIt != baseVtfBySlot.end() && baseIt->second == resolution.vtfPath) {
          continue;
        }
      }
      AttachPaintedSlot paintedSlot;
      paintedSlot.materialSlot = matSlot;
      paintedSlot.skinFamily = family;
      paintedSlot.vmtPath = resolution.vmtPath;
      paintedSlot.vtfPath = resolution.vtfPath;
      payload.paintedSlots.push_back(paintedSlot);

      AttachDecodedTexture tex;
      tex.materialSlot = matSlot;
      tex.skinFamily = family;
      tex.vtfPath = resolution.vtfPath;
      const auto paintedVtf = srcChain.lookup(resolution.vtfPath).bytes;
      tf2::native::VtfTexture texture;
      if (!paintedVtf.empty() && texture.parse(paintedVtf)) {
        const auto& header = texture.header();
        tex.width = header.width;
        tex.height = header.height;
        tex.rgba = texture.decodeRgbaAtMost(paintedVtf,
          lowMemoryTextureCap ? 128u : 512u, tex.width, tex.height);
        tex.decoded = !tex.rgba.empty();
      }
      payload.decodedTextures.push_back(std::move(tex));
    }
  }
  payload.ok = true;
  return payload;
}

struct PerfSceneAccumulator {
  bool active = false;
  double snapshotMs = 0.0;
  double interpMs = 0.0;
  double attachLookupMs = 0.0;
  double attachBuildMs = 0.0;
  double attachTexDecodeMs = 0.0;
  double attachUploadMs = 0.0;
  std::size_t attachCalls = 0;
  std::size_t attachBuilt = 0;
  double vmBaseDecodeMs = 0.0;
  double vmBumpDecodeMs = 0.0;
  double vmTexUploadMs = 0.0;
  void reset() {
    snapshotMs = interpMs = attachLookupMs = attachBuildMs = attachTexDecodeMs = attachUploadMs = 0.0;
    attachCalls = attachBuilt = 0;
    vmBaseDecodeMs = vmBumpDecodeMs = vmTexUploadMs = 0.0;
  }
};

struct PerfMilestoneTracker {
  double prepStartMs = 0.0;
  double prepDoneMs = 0.0;
  bool firstFrameDone = false;
  bool firstValidWorldDone = false;
  bool firstArmedDone = false;
  bool lastSnapshotDrawable = false;
  std::int32_t lastObservedOwner = -1;
  bool lastVmAnimated = false;
  std::string lastArmsPath;
  std::string lastWeaponPath;
  bool armedWatchActive = false;
  double armedWatchStartMs = 0.0;
  std::int32_t armedWatchOwner = -1;
  std::string armedWatchSource;
  unsigned armedWatchFrames = 0;
  std::int32_t trackedObservedOwner = -1;
  std::string trackedWeaponPath;

  void armWatch(const char* source, std::int32_t targetOwner) {
    if (!tf2::native::main_internal::traceActive()) return;
    armedWatchActive = true;
    armedWatchStartMs = tf2::native::main_internal::traceNowMs();
    armedWatchOwner = targetOwner;
    armedWatchSource = source ? source : "-";
    armedWatchFrames = 0;
  }
};

PerfSceneAccumulator g_perfScene;
PerfMilestoneTracker g_perfMilestones;

bool d2dSeekTickCallback(void*, std::int32_t playbackTick) {
  if (!g_playback.enabled) return false;
  const std::int32_t previousTick = g_playback.tick;
  tf2::native::PlaybackRequest request;
  request.kind = tf2::native::PlaybackRequestKind::JumpTicks;
  request.tick = playbackTick;
  request.source = "d2d-timeline";
  request.textFieldFocused = g_textFieldFocused;
  const tf2::native::PlaybackResult result = applyPlaybackRequest(request);
  const bool accepted = result.status == tf2::native::PlaybackRequestStatus::Applied
    || result.status == tf2::native::PlaybackRequestStatus::SameTick
    || result.status == tf2::native::PlaybackRequestStatus::ClampedStart
    || result.status == tf2::native::PlaybackRequestStatus::ClampedEnd;
  if (accepted && g_playback.tick != previousTick) {
    g_perfMilestones.armWatch("d2d-seek", -1);
  }
  traceFmt("timeline: d2d click tick=%d accepted=%d playingTick=%d",
    static_cast<int>(playbackTick), accepted ? 1 : 0,
    static_cast<int>(g_playback.tick));
  return accepted;
}

void d2dSetCameraModeCallback(void*, tf2::native::CameraMode mode) {
  const std::uint32_t pane = (g_paneSplit && g_activePane == 1u) ? 1u : 0u;
  if (pane == 1u) g_pane1CameraMode.setMode(mode);
  else g_cameraMode.setMode(mode);
  if (mode == tf2::native::CameraMode::FreeLook) {
    if (g_productWindow && g_playback.enabled) {
      auto& pose = pane == 1u ? g_pane1FreeCamera : g_workspaceFreeCamera;
      if (!pose.valid && g_renderer) pose.valid = g_renderer->cameraPoseMapWorld(pose.eye, pose.pitch, pose.yaw);
      POINT pt{};
      RECT screenViewport{};
      if (GetCursorPos(&pt) && computeViewportScreenRect(g_productWindow, screenViewport)
          && PtInRect(&screenViewport, pt)) {
        engageFreeCamMouseLock(g_productWindow, pane);
      }
    }
  } else {
    releaseFreeCamMouseLock(g_productWindow);
  }
}

void d2dToggleOutlineCallback(void*) {
  g_overlayToggle.toggle(tf2::native::OverlaySlotOwner::Outline);
  traceFmt("overlay: outline toggle source=d2d enabled=%d presses=%u",
    g_overlayToggle.enabled() ? 1 : 0, static_cast<unsigned>(g_overlayToggle.presses()));
}

void d2dChangeVolumeCallback(void*, int deltaPercent) {
  if (!g_nativeUi) return;
  if (deltaPercent == 0) {
    g_nativeUi->toggleMute();
    g_nativeUi->saveSettings();
    return;
  }
  const int current = static_cast<int>(g_nativeUi->volume() * 100.0f + 0.5f);
  if (g_nativeUi->muted()) g_nativeUi->toggleMute();
  g_nativeUi->setVolume(static_cast<float>(std::clamp(current + deltaPercent, 0, 100)) / 100.0f);
  g_nativeUi->saveSettings();
}

void d2dTogglePlaybackCallback(void*) {
  if (!g_playback.enabled) return;
  tf2::native::PlaybackRequest request;
  request.kind = tf2::native::PlaybackRequestKind::SetPaused;
  request.paused = !g_playback.paused;
  request.source = "d2d-transport";
  applyPlaybackRequest(request);
}

// Task 7: the workspace's speed row. The shell sends the step (0.5 slower, 2.0
// faster); this multiplies the live speed, clamps it the way the +/- keys do, and
// goes through the one PlaybackRequest path -- the button is a second caller, not
// a second source of truth.
void d2dChangePlaybackSpeedCallback(void*, double factor) {
  if (!g_playback.enabled || !(factor > 0.0)) return;
  tf2::native::PlaybackRequest request;
  request.kind = tf2::native::PlaybackRequestKind::SetSpeed;
  request.speed = std::clamp(g_playback.speed * factor, 0.125, 8.0);
  request.source = "d2d-speed";
  applyPlaybackRequest(request);
}

void d2dActivateWorkspaceAnomaly(void*, int index) {
  if (!g_playback.enabled || index < 0) return;
  const auto& anomalies = tf2::native::main_internal::hudTimelineAnomalies();
  if (static_cast<std::size_t>(index) >= anomalies.size()) return;
  const auto& anomaly = anomalies[static_cast<std::size_t>(index)];
  const auto leadTicks = std::llround(g_playback.tickRate * 2.0);
  const auto playbackTick = static_cast<std::int32_t>(std::clamp<std::int64_t>(
    static_cast<std::int64_t>(anomaly.startTick) - g_timelineReviewOffset - leadTicks,
    0, g_playback.endTick));
  if (!d2dSeekTickCallback(nullptr, playbackTick)) return;
  tf2::native::main_internal::hudSetTimelineFocusIndex(index);
  if (anomaly.entity >= 0) {
    if (g_recordingClassification.kind == tf2::native::DemoRecordingKind::Pov
        && g_recordingClassification.recorderEntityIndex > 0
        && anomaly.entity == g_recordingClassification.recorderEntityIndex) {
      followQueuePush(tf2::native::FollowAction::BackToPov, -1, 0);
    } else {
      g_spectateManualTarget = anomaly.entity;
      if (g_recordingClassification.kind == tf2::native::DemoRecordingKind::Pov
          && anomaly.entity != g_recordingClassification.recorderEntityIndex) {
        g_povDesiredTargetEntity = anomaly.entity;
        g_povHeldTargetDead = false;
      }
    }
  }
  tf2::native::PlaybackRequest pause;
  pause.kind = tf2::native::PlaybackRequestKind::SetPaused;
  pause.paused = true;
  pause.source = "d2d-workspace-anomaly";
  applyPlaybackRequest(pause);
}

void d2dFollowEntityCallback(void*, std::int32_t entity) {
  if (entity < 0) return;
  if (g_recordingClassification.kind == tf2::native::DemoRecordingKind::Pov
      && g_recordingClassification.recorderEntityIndex > 0
      && entity == g_recordingClassification.recorderEntityIndex
      && !(g_paneSplit && g_activePane == 1u)) {
    followQueuePush(tf2::native::FollowAction::BackToPov, -1, 0);
    traceFmt("workspace: d2d follow recorder -> BackToPov entity=%d", static_cast<int>(entity));
    return;
  }
  // The frame loop consumes this and calls pickManual() on the director, which is
  // the same path a result-row click takes.
  if (g_paneSplit && g_activePane == 1u) g_pane1PendingPick = entity;
  else {
    g_povDesiredTargetEntity = entity;
    g_povHeldTargetDead = false;
    g_povTargetLeftPvs = false;
    g_povHoldCamera.valid = false;
    g_spectateManualTarget = entity;
    g_perfMilestones.armWatch("d2d-follow", entity);
  }
  traceFmt("workspace: d2d follow entity=%d pane=%u", static_cast<int>(entity), g_activePane);
}

void d2dReviewActionCallback(void*, int button) {
  switch (button) {
    case 0: g_timelineReview.step(-1); break;
    case 1: g_timelineReview.replay(); break;
    case 2: g_timelineReview.step(1); break;
    case 3: g_timelineReview.toggleAuto(); break;
    case 4:
    default: {
      const std::int32_t restoreTick = g_timelineReview.restoreTick();
      g_timelineReview.stop();
      traceFmt("review: active=0 reason=d2d-button-exit restoreServerTick=%d items=%zu",
        restoreTick, g_timelineReview.itemCount());
      break;
    }
  }
  const tf2::native::TimelineReviewView view = g_timelineReview.view();
  traceFmt("review: d2d button=%d index=%d phase=%s auto=%d", button, view.index,
    tf2::native::timelineReviewPhaseName(view.phase), view.autoNext ? 1 : 0);
}

void d2dToggleReviewCallback(void*) {
  if (g_timelineReview.active()) {
    const std::int32_t restoreTick = g_timelineReview.restoreTick();
    g_timelineReview.stop();
    traceFmt("review: active=0 reason=d2d-key-f12 restoreServerTick=%d items=%zu",
      restoreTick, g_timelineReview.itemCount());
    return;
  }
  if (!g_playback.enabled) return;
  const auto& anomalies = tf2::native::main_internal::hudTimelineAnomalies();
  if (anomalies.empty()) return;
  std::vector<int> realIndices;
  realIndices.reserve(anomalies.size());
  for (std::size_t i = 0; i < anomalies.size(); ++i) {
    if (!tf2::native::isHighlightTimelineKind(anomalies[i].kind)) {
      realIndices.push_back(static_cast<int>(i));
    }
  }
  if (realIndices.empty()) return;
  const int cur = tf2::native::main_internal::hudTimelineFocusIndex();
  int next = realIndices.front();
  for (std::size_t i = 0; i < realIndices.size(); ++i) {
    if (realIndices[i] > cur) { next = realIndices[i]; break; }
  }
  d2dActivateWorkspaceAnomaly(nullptr, next);
  traceFmt("review: step-jump index=%d items=%zu playbackTick=%d",
    next, anomalies.size(), static_cast<int>(g_playback.tick));
}

void d2dCancelImportCallback(void*) {
  if (g_launcherImport.load == LauncherLoad::Analyzing || g_launcherImport.load == LauncherLoad::Preparing) return;
  if (g_nativeUi) g_nativeUi->cancelImport();
}

void d2dCloseWindowCallback(void*) {
  if (g_productWindow) PostMessageW(g_productWindow, WM_CLOSE, 0, 0);
}

void d2dPrePresentCallback(void*, ID3D11Device* device,
    ID3D11DeviceContext* context, IDXGISwapChain* swapChain,
    unsigned width, unsigned height) {
  if (windowFullscreen()) return;
  static tf2::native::ShellStage lastLoggedStage = tf2::native::ShellStage::Startup;
  static int d2dPrePresentCalls = 0;
  const tf2::native::ShellStage stage = g_d2dRuntime.stage();
  if (d2dPrePresentCalls < 3) {
    ++d2dPrePresentCalls;
    std::string error;
    const std::wstring wideError = g_d2dRuntime.lastError();
    for (const wchar_t ch : wideError) error.push_back(ch < 0x80 ? static_cast<char>(ch) : '?');
    traceFmt("d2d: prepresent call=%d stage=%s size=%ux%u errors=%u error=%s", d2dPrePresentCalls,
      stage == tf2::native::ShellStage::Workspace ? "workspace" : "startup",
      width, height, g_d2dRuntime.drawErrorCount(),
      error.empty() ? "-" : error.c_str());
  }
  if (stage != lastLoggedStage) {
    traceFmt("d2d: stage=%s",
      stage == tf2::native::ShellStage::Workspace ? "workspace" : "startup");
    lastLoggedStage = stage;
  }
  g_d2dRuntime.render(device, context, swapChain, width, height);
}
