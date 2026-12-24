// Extracted from main.cpp: wWinMain DPI/window registration, settings pre-scan, D3D/D2D init & diagnostic switches.
  openTrace();
  struct ComApartmentGuard {
    bool initialized = false;
    ComApartmentGuard() {
      const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
      initialized = SUCCEEDED(hr);
    }
    ~ComApartmentGuard() {
      if (initialized) CoUninitialize();
    }
  } comApartmentGuard;
  // Keep the render surface in physical pixels on mixed-DPI desktop setups.
  if (!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {
    SetProcessDPIAware();
  }
  const wchar_t* className = L"TF2DemoNativeRenderer";
  WNDCLASSW windowClass{};
  windowClass.style = CS_DBLCLKS;
  windowClass.hInstance = processInstance;
  windowClass.lpfnWndProc = windowProc;
  windowClass.lpszClassName = className;
  windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  windowClass.hIcon = LoadIconW(processInstance, MAKEINTRESOURCEW(IDI_TF2_DEMO_PLAYER));
  if (!RegisterClassW(&windowClass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return 10;

  // --window-size W x H pins the OUTER window rect -- what CreateWindowExW
  // receives, so the client rect and every captured pixel stay a constant of the
  // run. It has to be known before the window exists, so it is pre-scanned here,
  // the same reason --settings-file is pre-scanned just below: parsed later, it
  // would arrive after the thing it configures had already happened.
  //
  // W1 (2026-11-23): the default window is 1920x1080 (outer rect), centred on the
  // primary monitor's work area and shrunk to fit it when the work area is
  // smaller. A 1920x1080 frame does not fit a 1080p screen once the taskbar is
  // taken out, and a window the system has to squeeze or push off-screen is a
  // window whose size nobody chose. A size that is ASKED for is never clamped:
  // --window-size first, then the TF2_NATIVE_WINDOW_SIZE environment variable
  // (every gate exports 1280x720, the size its pixel pins were measured at, so
  // no launch line has to name it). Both pin the size for the run and both keep
  // CW_USEDEFAULT placement, so a pinned run creates exactly the window it
  // created before this change -- only the unpinned default moved.
  constexpr int kDefaultWindowWidth = 1920;
  constexpr int kDefaultWindowHeight = 1080;
  int windowWidth = kDefaultWindowWidth;
  int windowHeight = kDefaultWindowHeight;
  int windowX = CW_USEDEFAULT;
  int windowY = CW_USEDEFAULT;
  const char* windowSizeSource = "default";
  RECT windowWorkArea{};
  bool windowWorkAreaKnown = false;
  bool windowClamped = false;
  // One parser for both spellings, so the flag and the variable cannot disagree
  // on what a valid size is.
  auto parseWindowSize = [](const wchar_t* text, int& parsedWidth, int& parsedHeight) {
    unsigned widthValue = 0;
    unsigned heightValue = 0;
    if (!text || swscanf_s(text, L"%ux%u", &widthValue, &heightValue) != 2 ||
        widthValue < 320u || heightValue < 240u ||
        widthValue > 8192u || heightValue > 8192u) {
      return false;
    }
    parsedWidth = static_cast<int>(widthValue);
    parsedHeight = static_cast<int>(heightValue);
    return true;
  };
  {
    int preCount = 0;
    LPWSTR* preArguments = CommandLineToArgvW(GetCommandLineW(), &preCount);
    for (int i = 1; preArguments && i + 1 < preCount; ++i) {
      if (wcscmp(preArguments[i], L"--window-size") != 0) continue;
      if (!parseWindowSize(preArguments[i + 1], windowWidth, windowHeight)) {
        // Refuse, do not guess: a run that asked for a size and silently got
        // another one would make its captures incomparable without saying so.
        LocalFree(preArguments);
        OutputDebugStringW(L"TF2 Demo Player: --window-size wants WxH (e.g. 1280x720); refusing to guess.\n");
        return 13;
      }
      g_windowSizePinned = true;
      windowSizeSource = "arg";
    }
    if (preArguments) LocalFree(preArguments);
  }
  if (!g_windowSizePinned) {
    // An empty or unset variable is "not asked"; a set one that does not parse is
    // refused exactly like a bad --window-size (exit 13), for the same reason.
    wchar_t envValue[64]{};
    const DWORD envLength = GetEnvironmentVariableW(L"TF2_NATIVE_WINDOW_SIZE", envValue, 64);
    if (envLength > 0) {
      if (envLength >= 64 || !parseWindowSize(envValue, windowWidth, windowHeight)) {
        OutputDebugStringW(L"TF2 Demo Player: TF2_NATIVE_WINDOW_SIZE wants WxH (e.g. 1280x720); refusing to guess.\n");
        return 13;
      }
      g_windowSizePinned = true;
      windowSizeSource = "env";
    }
  }
  if (!g_windowSizePinned) {
    // The process is per-monitor-v2 aware (above), so rcWork is in the same
    // physical pixels CreateWindowExW takes. The primary monitor is where
    // CW_USEDEFAULT would have put the window too.
    MONITORINFO monitorInfo{};
    monitorInfo.cbSize = sizeof(monitorInfo);
    const POINT primaryOrigin{0, 0};
    HMONITOR primaryMonitor = MonitorFromPoint(primaryOrigin, MONITOR_DEFAULTTOPRIMARY);
    if (primaryMonitor && GetMonitorInfoW(primaryMonitor, &monitorInfo)) {
      windowWorkArea = monitorInfo.rcWork;
      const int workWidth = windowWorkArea.right - windowWorkArea.left;
      const int workHeight = windowWorkArea.bottom - windowWorkArea.top;
      // A work area below the --window-size floor is not believed; the window
      // then keeps 1920x1080 at CW_USEDEFAULT and the trace says why.
      if (workWidth >= 320 && workHeight >= 240) {
        windowWorkAreaKnown = true;
        if (windowWidth > workWidth) { windowWidth = workWidth; windowClamped = true; }
        if (windowHeight > workHeight) { windowHeight = workHeight; windowClamped = true; }
        windowX = windowWorkArea.left + (workWidth - windowWidth) / 2;
        windowY = windowWorkArea.top + (workHeight - windowHeight) / 2;
        if (windowClamped) windowSizeSource = "default-clamped";
      }
    }
  }
  // D2D step 2 (owner 2026-12-03): the shell mode and the startup size have to
  // be known before the window exists, exactly like --window-size above. This
  // pre-scan only answers "does this run ask for D2D" and "is it a scripted
  // capture"; the main argument loop parses the same switch again.
  tf2::native::ShellModeRequest::D2dAsk d2dAsk =
    tf2::native::ShellModeRequest::D2dAsk::Unstated;
  bool legacyRequested = false;
  bool scriptedWindow = false;
  bool scriptedCapture = false;
  {
    int preCount = 0;
    LPWSTR* preArguments = CommandLineToArgvW(GetCommandLineW(), &preCount);
    for (int i = 1; preArguments && i < preCount; ++i) {
      const std::wstring argument = preArguments[i];
      if (argument == L"--hidden-window") scriptedWindow = true;
      if (argument.rfind(L"--capture", 0) == 0) scriptedCapture = true;
      if (argument == L"--ui-shell-legacy") legacyRequested = true;
      if (argument != L"--ui-shell-d2d") continue;
      if (i + 1 >= preCount) {
        LocalFree(preArguments);
        OutputDebugStringW(L"TF2 Demo Player: --ui-shell-d2d needs on or off.\n");
        return 13;
      }
      const std::wstring value = preArguments[i + 1];
      if (value == L"on") {
        d2dAsk = tf2::native::ShellModeRequest::D2dAsk::On;
        ++i;
      } else if (value == L"off") {
        d2dAsk = tf2::native::ShellModeRequest::D2dAsk::Off;
        ++i;
      } else {
        LocalFree(preArguments);
        OutputDebugStringW(L"TF2 Demo Player: --ui-shell-d2d takes on or off and nothing else.\n");
        return 13;
      }
    }
    if (preArguments) LocalFree(preArguments);
  }
  const tf2::native::ShellModeDecision shellMode = tf2::native::resolveShellMode(
    tf2::native::ShellModeRequest{d2dAsk, legacyRequested,
      scriptedWindow, scriptedCapture});
  if (!shellMode.valid) {
    OutputDebugStringW(L"TF2 Demo Player: --ui-shell-d2d and --ui-shell-legacy cannot both be on.\n");
    return 13;
  }
  g_d2dShellMode = shellMode.mode == tf2::native::ShellMode::D2D;
  g_d2dShellModeReason = shellMode.reason;
  HWND window = CreateWindowExW(
    0, className, L"TF2 Demo Player - Native D3D11",
    WS_OVERLAPPEDWINDOW, windowX, windowY, windowWidth, windowHeight,
    nullptr, nullptr, processInstance, nullptr);
  if (!window) return 11;
  g_productWindow = window;
  {
    RAWINPUTDEVICE rawMouse{0x01u, 0x02u, 0u, nullptr};
    RegisterRawInputDevices(&rawMouse, 1u, sizeof(rawMouse));
  }
  if (g_d2dShellMode) applyD2dStartupWindowSize(window);
  {
    RECT createdClient{};
    GetClientRect(window, &createdClient);
    // This line is byte-for-byte what it was before W1; the size's provenance is
    // the separate line below, so no gate parsing "window: created" sees a change.
    traceFmt("window: created outer=%dx%d client=%ldx%ld dpi=%u pinned=%d",
      windowWidth, windowHeight, createdClient.right, createdClient.bottom,
      GetDpiForWindow(window), g_windowSizePinned ? 1 : 0);
    traceFmt("window: size src=%s default=%dx%d work=%ldx%ld clamped=%d placed=%s",
      windowSizeSource, kDefaultWindowWidth, kDefaultWindowHeight,
      windowWorkAreaKnown ? windowWorkArea.right - windowWorkArea.left : 0L,
      windowWorkAreaKnown ? windowWorkArea.bottom - windowWorkArea.top : 0L,
      windowClamped ? 1 : 0, windowX == CW_USEDEFAULT ? "system" : "centred");
  }

  tf2::native::Renderer renderer;
  g_renderer = &renderer;
  // Which settings file to read has to be known *before* it is read, and the main
  // argument loop below runs after that read. So `--settings-file` is taken from a
  // pre-scan here; parsed down there it would arrive after the file had been loaded
  // and would silently do nothing.
  int argumentCount = 0;
  LPWSTR* arguments = CommandLineToArgvW(GetCommandLineW(), &argumentCount);
  // T37: the installer lifecycle answers and exits before the settings file is
  // read, before the window exists and before any GPU state is created. An
  // uninstall must not depend on a working adapter, and --version must not
  // depend on a saved tf root.
  if (arguments) {
    LifecycleRequest lifecycle;
    if (parseLifecycleRequest(argumentCount, arguments, &lifecycle)) {
      LocalFree(arguments);
      return runLifecycle(lifecycle);
    }
  }
  if (arguments) {
    for (int i = 1; i < argumentCount; ++i) {
      if (wcscmp(arguments[i], L"--settings-file") == 0) {
        // A flag with no value is refused rather than ignored: falling back to the
        // user's real settings file would make a run that asked to be hermetic read
        // the machine, and nothing in the trace would say so.
        if (i + 1 >= argumentCount) {
          OutputDebugStringW(L"TF2 Demo Player: --settings-file needs a path; refusing to guess.\n");
          return 13;
        }
        tf2::native::setSettingsFileOverride(std::filesystem::path(arguments[++i]));
      } else if (wcscmp(arguments[i], L"--ui-settings-file") == 0) {
        // T51: the same hermeticity rule for ui.ini, which is where [hud] lives.
        // Taken in the same pre-scan and for the same reason: the controller
        // reads it during construction, which happens before the main loop parses
        // arguments.
        if (i + 1 >= argumentCount) {
          OutputDebugStringW(L"TF2 Demo Player: --ui-settings-file needs a path; refusing to guess.\n");
          return 13;
        }
        tf2::native::setUiSettingsFileOverride(std::filesystem::path(arguments[++i]));
      }
    }
  }
  // F0-c: --renderer-resize-selftest answers here, before the settings file is
  // read and before anything needs a tf root or a demo. It reuses the window and
  // the renderer this function already made, so it exercises the same surface a
  // product run does; it does not exercise the product's load path (see the note
  // on runRendererSelftest above).
  if (arguments) {
    bool resizeSelftest = false;
    std::string faultSpec;
    for (int i = 1; i < argumentCount; ++i) {
      if (wcscmp(arguments[i], L"--renderer-resize-selftest") == 0) {
        resizeSelftest = true;
      } else if (wcscmp(arguments[i], L"--renderer-fault") == 0 && i + 1 < argumentCount) {
        faultSpec = narrowAscii(arguments[++i]);
      }
    }
    if (resizeSelftest) {
      // The self-test arms its own surfaces; a fault spec handed to it would be
      // silently dropped, so it is reported as ignored instead.
      const int selftestResult = runRendererSelftest(renderer, window, !faultSpec.empty());
      LocalFree(arguments);
      DestroyWindow(window);
      return selftestResult;
    }
  }
  tf2::native::setUiLanguage(tf2::native::loadUiLanguage());
  tf2::native::setUiTheme(tf2::native::loadUiTheme());
  tf2::native::applyWindowThemeChrome(window, tf2::native::uiTheme());
  auto persistent = tf2::native::loadSettings();
  // AUTOCFG: settings.ini lives beside the executable when that directory is
  // writable, so a portable package keeps its configuration in the software
  // folder. The fallback to %LOCALAPPDATA% is recorded here (the trace is the
  // only place a double-click run can say it).
  traceFmt("settings: path=%s storage=%s",
    tf2::native::settingsPath().u8string().c_str(),
    tf2::native::settingsStorageName(tf2::native::settingsStorage()));
  // SET-1 (wiring for F): an ini that asked for the first-person bundle seeds
  // the runtime here, before the argument loop below -- a flag passed on the
  // command line therefore still wins over the stored value, and a legacy file
  // that never carried the key leaves the compiled default alone.
  {
    tf2::native::SettingsRuntimeBindings settingsStartup;
    settingsStartup.firstPerson = &tf2::native::main_internal::g_cliFirstPerson;
    settingsStartup.gestureLayer = &tf2::native::main_internal::g_cliGestureLayer;
    settingsStartup.footOrientation = &tf2::native::main_internal::g_cliFootOrientation;
    settingsStartup.switchAnimation = &tf2::native::main_internal::g_cliSwitchAnimation;
    settingsStartup.bulletTracer = &tf2::native::main_internal::g_cliBulletTracer;
    tf2::native::applyGivenFeatureSettingsToRuntime(persistent, settingsStartup);
  }
  // T50: the durable camera state, read from the same file. A settings file that
  // does not exist leaves both at their compiled defaults -- which is what makes
  // "--settings-file <new path>" a hermetic run with no bookmarks and the shipped
  // keys, rather than a run that inherits whatever the machine had.
  g_cameraBookmarks.loadFromSettings(tf2::native::settingsPath());
  g_keyBinds.loadFromSettings(tf2::native::settingsPath());
  registerKeybinds(tf2::native::settingsPath());
  tf2::native::NativeUiController nativeUi;
  nativeUi.setTfRoot(persistent.tfRoot);
  g_nativeUi = &nativeUi;
  DragAcceptFiles(window, TRUE);
  // D2D step 2: in D2D mode the legacy controls are not created at all, which is
  // the owner's "retire createNativeUiControls" decision. D2D has been the default
  // since the owner's 2026-12-04 request; --ui-shell-d2d off selects the legacy
  // shell, which still keeps every control it had.
  tf2::native::D2dRuntimeCallbacks d2dCallbacks;
  if (!g_d2dShellMode) {
    createNativeUiControls(window, processInstance);
  } else {
    auto& callbacks = d2dCallbacks;
    callbacks.user = nullptr;
    callbacks.snapshot = &d2dSnapshotCallback;
    callbacks.openFile = &d2dOpenFileCallback;
    callbacks.openRecent = &d2dOpenRecentCallback;
    callbacks.selectRecent = &d2dSelectRecentCallback;
    callbacks.openDemoPath = &d2dOpenDemoPathCallback;
    callbacks.selectDemoPath = &d2dSelectDemoPathCallback;
    callbacks.startBatchScan = &d2dStartBatchScanCallback;
    callbacks.cancelBatchScan = &d2dCancelBatchScanCallback;
    callbacks.demoLibrary = &d2dDemoLibraryCallback;
    callbacks.analyzeDemo = &d2dAnalyzeDemoCallback;
    callbacks.clearDemoCache = &d2dClearDemoCacheCallback;
    callbacks.toggleMatchAnalysis = [](void*) {
      if (g_launcherImport.load == LauncherLoad::Analyzing
          || g_launcherImport.load == LauncherLoad::Preparing) return;
      g_launcherImport.analyzeMatch = !g_launcherImport.analyzeMatch;
      if (g_launcherImport.load == LauncherLoad::Results) {
        g_launcherImport.matchStats = g_launcherImport.analyzeMatch && g_d2dDemoSession
          ? (g_d2dDemoSession->cachedMatchStats.valid
              ? g_d2dDemoSession->cachedMatchStats
              : tf2::native::buildDemoMatchStats(g_d2dDemoSession->networkSummary))
          : tf2::native::DemoMatchStats{};
      }
    };
    callbacks.matchStats = [](void*) -> const tf2::native::DemoMatchStats* {
      return g_launcherImport.matchStats.valid ? &g_launcherImport.matchStats : nullptr;
    };
    callbacks.matchClassIcon = &tf2::native::mapOverviewClassChip;
    callbacks.cancelImport = &d2dCancelImportCallback;
    callbacks.closeWindow = &d2dCloseWindowCallback;
    callbacks.activateRow = &d2dActivateRowCallback;
    callbacks.playDemo = &d2dPlayDemoCallback;
    // Step 4: the workspace's tracks, banner and player column read their data and
    // write their actions through these five; the shell owns no playback state.
    callbacks.workspaceData = &d2dWorkspaceDataCallback;
    callbacks.seekTick = &d2dSeekTickCallback;
    const auto timelineSettings = tf2::native::settingsPath();
    callbacks.timelineFollow = GetPrivateProfileIntW(L"timeline", L"follow", 1, timelineSettings.c_str()) != 0;
    callbacks.timelineWindowTicks = static_cast<std::int32_t>(
      GetPrivateProfileIntW(L"timeline", L"windowTicks", 0, timelineSettings.c_str()));
    callbacks.setTimelineState = [](void*, bool follow, std::int32_t ticks) {
      const auto file = tf2::native::settingsPath();
      if (file.empty()) return;
      std::error_code error;
      std::filesystem::create_directories(file.parent_path(), error);
      WritePrivateProfileStringW(L"timeline", L"follow", follow ? L"1" : L"0", file.c_str());
      WritePrivateProfileStringW(L"timeline", L"windowTicks", std::to_wstring(ticks).c_str(), file.c_str());
    };
    callbacks.followEntity = &d2dFollowEntityCallback;
    callbacks.reviewAction = &d2dReviewActionCallback;
    callbacks.toggleReview = &d2dToggleReviewCallback;
    callbacks.togglePlayback = &d2dTogglePlaybackCallback;
    callbacks.returnToPlayer = [](HWND playerWindow) {
      g_returnToLauncherRequested = true;
      if (g_windowSizePinned) return;
      if (IsZoomed(playerWindow)) ShowWindow(playerWindow, SW_RESTORE);
      applyD2dStartupWindowSize(playerWindow);
    };
    callbacks.changeVolume = &d2dChangeVolumeCallback;
    // Task 7: the workspace speed row (slower/faster) is a second caller of the
    // transport's SetSpeed path, not a second source of truth.
    callbacks.changePlaybackSpeed = &d2dChangePlaybackSpeedCallback;
    callbacks.setCameraMode = &d2dSetCameraModeCallback;
    callbacks.toggleOutline = &d2dToggleOutlineCallback;
    callbacks.toggleBroadcast = [](void*) { g_d2dBroadcastEnabled = !g_d2dBroadcastEnabled; };
    callbacks.toggleMap = [](void*) { tf2::native::mapOverviewToggle(); };
    callbacks.toggleSplit = [](void*) {
      if (g_paneSplit) {
        closePopoutWindow(false);
      } else {
        openPopoutWindow(g_productWindow);
      }
    };
    callbacks.openSplitMenu = [](void*, HWND owner) {
      openSplitModeMenu(owner);
    };
    callbacks.openWorkspaceDisplay = [](void*, HWND owner) {
      int deathMode = static_cast<int>(g_workspaceDeathView);
      tf2::native::openWorkspaceDisplayPanel(owner, g_renderer, deathMode, g_stackDamageNumbers);
      if (deathMode >= 1 && deathMode <= 3) {
        g_workspaceDeathView = static_cast<WorkspaceDeathView>(deathMode);
      }
    };
    callbacks.isMatchStatsKey = [](void*, WPARAM key) {
      return hudActionForKey(key) == "ui.matchStats";
    };
    callbacks.openWorkspaceSettings = [](void*, HWND owner) {
      tf2::native::openShortcutSettings(owner, g_keybinds, g_keyBinds, g_renderer, g_nativeUi, &g_stackDamageNumbers);
    };
    callbacks.activateAnomaly = &d2dActivateWorkspaceAnomaly;
    callbacks.getEnglish = [](void*) {
      return tf2::native::uiEnglish();
    };
    callbacks.getLanguage = [](void*) {
      return tf2::native::uiLanguage();
    };
    callbacks.backToPov = [](void*) {
      followQueuePush(tf2::native::FollowAction::BackToPov, -1, g_activePane);
    };
    callbacks.setEnglish = [](void*, bool english) {
      tf2::native::saveUiEnglish(english);
    };
    callbacks.setLanguage = [](void*, tf2::native::UiLanguage lang) {
      tf2::native::saveUiLanguage(lang);
    };
    callbacks.getTheme = [](void*) {
      return tf2::native::uiTheme();
    };
    callbacks.setTheme = [](void*, tf2::native::UiTheme theme) {
      tf2::native::setUiTheme(theme);
      tf2::native::saveUiTheme(theme);
      tf2::native::applyWindowThemeChrome(g_productWindow, theme);
      if (g_popout.window && IsWindow(g_popout.window)) {
        tf2::native::applyWindowThemeChrome(g_popout.window, theme);
      }
    };
    callbacks.openThemeMenu = [](void*, HWND owner) {
      HMENU menu = CreatePopupMenu();
      if (!menu) return;
      const auto current = tf2::native::uiTheme();
      const auto lang = tf2::native::uiLanguage();
      for (int i = 0; i < static_cast<int>(tf2::native::UiTheme::Count); ++i) {
        const auto t = static_cast<tf2::native::UiTheme>(i);
        UINT flags = MF_STRING | (t == current ? MF_CHECKED : 0u);
        AppendMenuW(menu, flags, static_cast<UINT_PTR>(100 + i), tf2::native::uiThemeName(t, lang));
      }
      POINT pt{};
      GetCursorPos(&pt);
      const UINT picked = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, owner, nullptr);
      DestroyMenu(menu);
      if (picked >= 100u && picked < 100u + static_cast<UINT>(tf2::native::UiTheme::Count)) {
        const auto next = static_cast<tf2::native::UiTheme>(picked - 100u);
        tf2::native::setUiTheme(next);
        tf2::native::saveUiTheme(next);
        tf2::native::applyWindowThemeChrome(g_productWindow, next);
        if (g_popout.window && IsWindow(g_popout.window)) {
          tf2::native::applyWindowThemeChrome(g_popout.window, next);
        }
      }
    };
    g_d2dRuntime.enable(callbacks, window);
  }
  // T54: the logs panel is attached AFTER the argument loop, not here. Attached
  // here it copied the options as they stood -- defaults -- because the loop that
  // fills g_logsPanelOptions runs four hundred lines below: every scripted run
  // reported state=closed script=- and never opened the panel. The first gate run
  // found it (2026-10-22), which is also the first time this tree met a compiler.
  std::filesystem::path commandTfRoot;
  std::filesystem::path commandDemo;
  std::filesystem::path commandModel;
  UINT audioDevice = WAVE_MAPPER;
  bool audioDeviceRejected = false;
  // N21(a2): the distance model the mixer applies. false keeps the shipped
  // (1 - d/2048) curve; true selects the reference 36 u inverse one. A local
  // flag, applied once after the scheduler exists, so the shipped path is a
  // boolean that stays false rather than a different code path.
  bool audioSpatialReference = false;
  bool audioSpatialRejected = false;
  // Test-only capture modes, off by default so the product path keeps the
  // window and the audio device exactly as before:
  //   --hidden-window   create the window and render normally, never show it
  //   --audio-disabled  never call waveOutOpen; events are counted and skipped
  bool hiddenWindow = false;
  bool captureWarp = false;
  bool audioDisabled = false;
  bool startPaused = false;
  bool launcherImport = false;
  bool primaryPaneThirdRequested = false;
  // A capture harness pays for every tick it has to play THROUGH to reach the one
  // it wants: this recording is about 64000 ticks at 66.7 ticks/second, so a
  // frame pinned near the end costs sixteen minutes of wall clock at 1x, and a
  // gate that takes ten of them never finishes. The multiplier changes only how
  // fast the cursor travels -- the captured frame is unchanged, because the
  // cursor is held AT the requested tick and the scene is resolved from the
  // recording rather than accumulated frame by frame.
  double playbackSpeed = 0.0;
  bool playbackSpeedRejected = false;
  std::filesystem::path metricsPath;
  std::filesystem::path captureFramePath;
  // Optional second artefact of the same capture: the frame's world depth as a
  // 16-bit PGM. Its own flag because the picture alone is what most callers
  // want, and a depth plane is two bytes a pixel of extra output.
  std::filesystem::path captureDepthPath;
  bool captureDepthRejected = false;
  // R1: per-pass depth readback. The prefix names the family of PGMs written for
  // ONE capture frame (\<prefix\>-\<index\>-\<pass\>.pgm); it needs --capture-frame
  // for the same reason --capture-depth does, and it never changes the picture.
  std::filesystem::path capturePassDepthPrefix;
  bool capturePassDepthRejected = false;
  // R1b (2026-11-16): the per-range depth probe. Same family shape as the pass
  // probe: a prefix that names the output, a window that keeps the readback small
  // enough to run per draw, and a skip index used only as a negative control.
  std::filesystem::path captureRangeDepthPrefix;
  bool captureRangeRejected = false;
  unsigned captureRangeWindow[4] = {0, 0, 0, 0};
  int captureRangeSkip = -1;
  // T51 acceptance surface. The HUD is a user feature with a picker, but a gate
  // cannot click one, so the same code path is reachable from the command line:
  //   --hud-root DIR          the folder the picker would have returned
  //   --hud-layout REL        the document inside it (discovered when omitted)
  //   --hud-scale N           the scale slider's value, 50..200
  //   --hud-on / --hud-off    the preview checkbox
  //   --hud-reset             the reset button, applied before the frame is drawn
  //   --hud-apply             import and enable, the shape a gate uses
  // A flag with no value is refused with exit 13 rather than defaulted, for the
  // reason the other flags are: a run that asked for one thing and measured
  // another is worse than a run that refused.
  std::filesystem::path hudRoot;
  std::string hudLayout;
  int hudScale = 100;
  bool hudScaleGiven = false;
  bool hudOnGiven = false, hudOn = false;
  bool hudResetRequested = false;
  bool hudApplyRequested = false;
  bool hudArgumentRejected = false;
  bool hudConfigRequested = false;
  // T97: the live readout's two switches, parsed like every other flag so that
  // --strict-args can reject a misspelling and D-23's unrecognized counter sees
  // them. --hud-off is ALSO handled above (it drives the preview checkbox); the
  // boolean here is the one the readout gates on, so "off" means off for both.
  bool hudOffCli = false;
  bool hudLiveCli = false;
  // E9: --hud-minimap. Off in every run that does not pass it, which is every run
  // the pixel gates make: the panel is a new thing to draw, so it must be asked for.
  bool hudMinimapCli = false;
  // H1 (2026-11-23, UI shell design section 7): --hud-broadcast. Same rule: the
  // overlay is new pixels, so a run asks for them or gets none.
  bool hudBroadcastCli = false;
  std::filesystem::path dumpEntityMaterialsPath;
  // D78: -1 is 'not requested'; 0 is the first tick and is a legal request.
  std::int64_t captureTick = -1;
  bool captureTickRejected = false;
  // N27 (2026-11-23): "--capture-sequence <dir> <startTick> <count>" writes one
  // BMP per CONSECUTIVE tick. It reuses the T27 tick hold below: after a frame is
  // requested the playback cursor is pinned to that tick, the capture lands on the
  // following frame, and only then is the next tick armed -- so the sequence is
  // exact ticks and does not depend on machine load. The output is what
  // mf_export_probe --encode-from-disk encodes.
  std::filesystem::path captureSequenceDir;
  std::int64_t captureSequenceStartTick = -1;
  std::int64_t captureSequenceCount = 0;
  std::int64_t captureSequenceIndex = 0;
  bool captureSequenceRejected = false;
  // T50 acceptance driver: a file of camera steps, executed in order. Empty in
  // every ordinary run, which is why the default product path never sees it.
  std::filesystem::path cameraScriptPath;
  bool cameraScriptRejected = false;
  std::optional<bool> cameraInterpOverride;
  bool cameraInterpRejected = false;
  // T71/T72: the review workspace file for this run. Empty in every ordinary
  // run, which is why the default product path never touches one.
  std::filesystem::path workspacePath;
  bool workspaceRejected = false;
  // T52: the outline overlay's command-line state. `--outline on|off` is the
  // toggle the one key press also drives; `--outline-depth xray|tested` is the
  // CONTROL the depth-awareness mutation needs, and it is a separate argument
  // because a run that asked for depth-tested and drew x-ray would otherwise
  // read as a pass.
  bool outlineRequested = false;
  bool outlineGiven = false;
  tf2::native::OverlayDepthMode outlineDepthMode = tf2::native::OverlayDepthMode::XRay;
  bool outlineArgumentRejected = false;
  bool outlineDepthGiven = false;
// T52 (2026-10-23): publish each silhouette's region from the vertices the draw
// consumes instead of from the entity AABB. Off by default: it transforms every
// vertex of every silhouette every frame, which no normal run needs. The gate turns
// it on for the runs whose regions it measures, and asserts extent=1 on the lines.
bool outlineVertexExtent = false;
  // Standalone `--model` skinning contract. The single-model path is a separate
  // contract from the entity-instance path: it uploads one skeleton to b1, so
  // it can and must enable the skinning branch explicitly. Three knobs:
  //   --model-sequence <n>  sample that sequence instead of the identity pose
  //   --model-tick <n>      the tick the standalone model samples at
  //   --model-skinning <0|1> 0 is the control: same matrices, branch disabled
  // The control exists so "bind pose does not deform" is a byte comparison
  // between two runs that differ only in the shader branch, not an assertion.
  std::int32_t modelSequence = -1;
  std::int64_t modelTick = 0;
  bool modelSkinningEnabled = true;
  bool modelArgumentRejected = false;
  // First-person ViewModel. The request is built once, at startup, and cached:
  // the plan forbids rescanning the VPK or re-parsing the MDL per frame.
  //   --viewmodel <path>        a `v_*.mdl`, loose or inside a VPK
  //   --viewmodel-hand <r|l>    which hand's attachment table to prefer
  //   --viewmodel-fov <n>       clamped to 40..120; omitted means the stored
  //                             setting, and the compiled default (90) when there
  //                             is no stored value. `--settings-file` (read by the
  //                             pre-scan near the top of wWinMain) is what makes
  //                             "no stored value" reachable from a gate.
  //   --viewmodel-identity-bones  a diagnostic, not a feature: upload one
  //                             identity matrix per bone so the pass takes its
  //                             skinning branch with a transform that must leave
  //                             the bind pose exactly where it was. Same shape as
  //                             T1's `--model-skinning` pair, and it is the only
  //                             way to show the ViewModel skinning branch runs
  //                             without deforming, since nothing else supplies a
  //                             bone table to this pass.
  //   --viewmodel-render <which> companion (the default) draws the model the
  //                             ViewModel entity's own m_nModelIndex names;
  //                             command draws exactly `--viewmodel` instead.
  //   --viewmodel-weapon-body <on|off>  the static weapon body, the second half
  //                             of the first-person composite: the model the
  //                             weapon entity's own m_iWorldModelIndex names,
  //                             drawn as its own draw request next to the arms.
  //                             `on` is the product default -- drawing it is
  //                             what this round adds; `off` renders the arms
  //                             alone and exists so the two frames can be
  //                             subtracted, which is what makes "the body
  //                             changed the picture" a measurement.
  //   --player-weapon-attach <on|off>  third-person weapon attach: draw each
  //                             player's own held weapon (m_hActiveWeapon ->
  //                             weapon entity -> m_iWorldModelIndex) on that
  //                             player model's weapon_bone attachment, using
  //                             the pose bone frames the animation pass already
  //                             produced. `off` is the product default and the
  //                             A/B baseline: the world pass keeps drawing each
  //                             weapon entity where the demo says it sits, which
  //                             is the frame every existing gate was captured on.
  //                             `on` replaces that standalone instance with the
  //                             held one -- never both, which is why the two
  //                             frames differ by a weapon that moved into a hand.
  //   --viewmodel-weapon-flat-color  draws the weapon body's ranges with no
  //                             texture. It is the body's own control, separate
  //                             from `--viewmodel-flat-color`: the material claim
  //                             is about the body's region, and a control that
  //                             also flattened the hands could not show that the
  //                             hands did not move. Same state as a range whose
  //                             slot failed to resolve, so a fallback and the
  //                             control produce the same picture on purpose.
  //   --viewmodel-weapon-model <path.mdl>  draw this model as the weapon body
  //                             instead of the one the weapon entity names. An
  //                             input override, reported as `override=` on the
  //                             body's material line: the recording's own body
  //                             has two slots on one atlas, so the per-range
  //                             binding claim needs a body whose slots differ.
  //   --viewmodel-weapon-material-slot <n>  bind slot n for EVERY body range,
  //                             mirroring `--viewmodel-material-slot` for the
  //                             arms. It is the body's own input override, and it
  //                             exists because the arms' claim ("each range is
  //                             painted by its own albedo") was only ever made
  //                             about the arms: the body's equivalent was a
  //                             count of the keys it *asked* for. Forcing slot 0
  //                             and slot 1 in turn partitions the body's pixels
  //                             into the ranges that natively use the other slot,
  //                             which is a picture claim instead of a request.
  //                             Reported as `slotOverride=` on the body's
  //                             material line, so an overridden run cannot be
  //                             read as a natural one, and it must move nothing
  //                             outside the body's own coverage.
  //   --viewmodel-weapon-attach <attachment|bone>  where the static weapon body
  //                             rides. `attachment` (the default, and therefore
  //                             the baseline every existing gate was captured on)
  //                             pins the body's own attachment anchor to the arms'
  //                             grip; `bone` ignores that anchor and places the
  //                             body on the arms' `weapon_bone` world frame -- the
  //                             same rigid transform the third-person attach path
  //                             uses. An A/B switch only: the two runs differ by
  //                             that transform and nothing else. The `=` spelling
  //                             is accepted too. A model with no such bone keeps
  //                             the attachment placement and says
  //                             `attachMode=bone-missing`, instead of quietly
  //                             drawing the body at the model origin.
  //   --viewmodel-sequence <n>  an input OVERRIDE, not a feature: use sequence n
  //                             in place of the entity's own m_nSequence. It
  //                             exists because on both pinned recordings the
  //                             ViewModel entity carries sequences 1, 29 and 30
  //                             while the model it names can pose sequence 0 and
  //                             nothing else, so the accepted-pose branch cannot
  //                             be reached by waiting for a tick. Every reading
  //                             line reports `sequenceOverride=`, so an
  //                             overridden run cannot be read as a natural one.
  std::filesystem::path commandViewModel;
  bool viewModelLeftHand = false;
  float viewModelFov = 0.0f;
  bool viewModelFovGiven = false;
  // C2 (2026-11-18): the world FOV used to be reachable only through
  // settings.ini's [renderer] worldFov. --world-fov is the explicit override.
  float worldFovCli = 0.0f;
  bool worldFovGiven = false;
  bool viewModelIdentityBones = false;
  // Off by default, and the default is the point. This flag exists so the
  // accepted-pose path is reachable end to end and a gate can prove it moves the
  // picture; a natural run applies nothing and only reports what it refused.
  //
  // On both pinned recordings, turning it on changes nothing measurable: the
  // entity's sequences (1, 29, 30) are all inside the entity's own model's table
  // but none of them reaches an animation descriptor, so every frame is still
  // refused as `missing` and the bind pose is what gets drawn. Reaching a pose at
  // all on this input needs `--viewmodel-sequence` above.
  bool viewModelApplyAnimation = false;
  // T61: third-person player animation. ON by default since 2026-11-18.
  //
  // The demos this product can play carry no per-player m_nSequence or m_flCycle
  // -- a CTFPlayer entity's animation properties are absent -- so a player body
  // can never pose from server data. What it does instead is pose from its own
  // origin speed through the animation clock, which is what makes a standing
  // Scout breathe and a running one run. The bind pose is not a neutral default:
  // it is a visibly broken body, and the same-tick comparison that decided this
  // (docs/N17-ANIMATION-DEFAULT-2026-11-18.md) shows every visible player in the
  // frame changing pose.
  //
  // `--player-animation off` keeps the old, undriven picture byte for byte, which
  // is what the pre-flip gate baselines and any A/B need. A bare
  // `--player-animation` still means on, because the gates that already spell it
  // that way pass it without a value, and a default change must not silently
  // rewrite what they measure.
  bool playerAnimationEnabled = true;
  // T84: the server-data-driven LAYER on top of T61's idle/moving drive.
  // legacy (the default) keeps the T61 pick and therefore the pre-T84 picture
  // byte for byte; states reads the player entity's own crouch and health
  // properties and layers crouch / crouch-walk / flinch over the movement pick.
  // Kept separate from playerAnimationEnabled so a legacy run can still be
  // traced, and so "the flag is absent" and "the flag says legacy" read the
  // same, which is what makes the byte-identical claim testable.
  bool animationDriveStates = false;
  bool captureAirAnimation = false;
  bool animationDriveArgumentRejected = false;
  // T105-n17 Step 2/3: which sampler the player body uses. Legacy keeps the
  // pre-grid sample, so the default run stays byte-identical; posegrid opts
  // into the bilinear grid sample and the per-bone weight_list gate. Refused
  // rather than defaulted on a typo, for the same reason as --animation-drive.
  tf2::native::AnimationBlendMode animationBlendMode = tf2::native::AnimationBlendMode::Legacy;
  bool animationBlendModeSpecified = false;
  bool animationBlendArgumentRejected = false;
  // T83: third-person weapon attach, OFF by default. Two reasons, and the
  // second decides it. (1) A held weapon REPLACES the standalone instance of the
  // same weapon entity, so switching this on changes the picture of every armed
  // player -- not something a default should do silently. (2) The flag is the
  // A/B control: `off` has to be the frame the existing gates were captured on,
  // or "the two frames differ" measures a default change instead of the attach.
  // Owner 2026-12-03: a third-person player carries a third-person weapon; the
  // attach path is the feature that puts it in the hand, so it is on by default.
  // --player-weapon-attach off stays the A/B baseline for the pixel gates.
  bool playerWeaponAttachEnabled = true;
  bool playerWeaponAttachArgumentRejected = false;
  // A16 (2026-12-02): player cosmetics, ON by default per the owner ruling.
  // The switch lives in main_cli.h as g_cliCosmetics so the draw site, this
  // parser and the startup settings read agree on one value. `--cosmetics on`
  // is an alias of the historical `basic`; `--cosmetics off` keeps the pre-A16
  // picture. `cosmeticsCliGiven` separates "the command line asked" from "the
  // settings file supplied the value" -- only the former makes the exit-save
  // write the key (settings_store.cpp's asked rule).
  // The OFF path enters no cosmetic pre-pass, prints no ledger line, allocates
  // no bone matrix and pushes no draw: the switch is tested at every entry.
  bool cosmeticsCliGiven = false;
  bool cosmeticsArgumentRejected = false;
  std::size_t viewModelBoneLimit = 0;   // 0 = upload the whole table
  // Which model the first-person pass draws.
  //
  // `companion` is the correct path this round exists to build: the model the
  // ViewModel entity's own `m_nModelIndex` names, which on every shipped
  // first-person composite is `models/weapons/c_models/c_<class>_arms.mdl`. That
  // model's own sequence table is what the entity's `m_nSequence` indexes, so
  // drawing it is what makes an accepted sequence a correct pose rather than a
  // coincidence (see viewmodel.h).
  //
  // `command` keeps T2's behaviour -- exactly the `--viewmodel` path -- and is
  // not a legacy switch. It is the product-side negative case: with it the pass
  // draws a model the entity did not name, and the contract must report
  // `modelMismatch` on every such frame. A run under `command` that reported
  // `ok` would mean the proof is not wired, which is a reading no fixture can
  // give because a fixture never reaches the draw path.
  bool viewModelRenderCompanion = true;
  // Negative = "use what the entity said", which is the only value a natural run
  // has. See the `--viewmodel-sequence` parse site for why the override exists.
  std::int32_t viewModelSequenceOverride = -1;
  // The static weapon body: the second half of the first-person composite, the
  // model the weapon entity's own `m_iWorldModelIndex` names. On by default,
  // because drawing it IS the product behaviour this round adds; `off` exists
  // as the A/B control that makes "the body changed the picture" a measured
  // statement instead of a claim. See the `--viewmodel-weapon-body` parse site.
  bool viewModelWeaponBodyEnabled = true;
  // P0 (2026-12-05): the grenade launcher's procedural drum.
  //
  // TF2's grenade launcher is not animated by its sequence: the drum's rotation
  // comes from the two networked tube counters, through the curve in
  // tf_weapon_grenadelauncher.cpp:635-677, and Source inserts it into the barrel
  // bone after the sequence pose is resolved (:679-698 first person, :606-617
  // third person). Nothing upstream of this file can produce it -- the v_ and w_
  // models do not even carry a `procedural_chamber` bone (measured with
  // model_pose_probe), only the c_ weapon body does -- so without this the reel
  // is a static drum for the whole demo.
  //
  // On by default, because it IS the observed behaviour; `off` exists as the
  // A/B control that makes "the drum turned" two bitmaps rather than a claim.
  bool viewModelBarrelEnabled = true;
  // The weapon body's own flat-colour control. Separate from
  // `--viewmodel-flat-color` on purpose: the T14 claim is "the material change is
  // limited to the weapon body", and a switch that also flattened the hands would
  // make the hands move and the claim untestable. Same state as a slot that
  // failed to resolve, so the control and the fallback cannot diverge.
  bool viewModelWeaponFlatColor = false;
  // N18 P2: where the static weapon body rides. `Attachment` is the shipped
  // chain -- the body's attachment anchor through the hand transform, then the
  // placement that pins that anchor to the arms' grip -- and it stays the default
  // so an unmodified run is exactly today's picture. `Bone` replaces it with the
  // arms' own `weapon_bone` world frame, the placement the P1 offline proof says
  // is exact for a rigid body. See the `--viewmodel-weapon-attach` parse site.
  enum class ViewModelWeaponAttachMode { Automatic, Attachment, Bone };
  ViewModelWeaponAttachMode viewModelWeaponAttachMode = ViewModelWeaponAttachMode::Automatic;
  // An INPUT OVERRIDE: draw this model as the body instead of the one the weapon
  // entity's own `m_iWorldModelIndex` names. It exists because the recording's
  // weapon (`c_pro_rifle.mdl`) names two material slots that resolve to the SAME
  // atlas, so "each range uses its own albedo" has no picture to show on it --
  // a gate could only assert a slot count. `c_tfc_sniperrifle.mdl` is a shipped
  // weapon body of the same class whose two slots resolve to two different
  // textures, which is what makes the wrong-slot and missing-texture mutations
  // move pixels rather than only counters. Reported on every material line as
  // `override=`, so an overridden run can never be read as a natural one.
  std::filesystem::path commandWeaponModel;

  // Which material slot the pass binds. Negative = "the slot the drawn mesh
  // names", which is the only value a natural run has.
  //
  // The override exists because the negative cases the task must prove are not
  // reachable on the shipped input: all 36 shipped ViewModels resolve every slot,
  // and the only two `$translucent` slots both sit on meshes the pass does not
  // draw. A run that could only ever exercise slot 0 could not tell "alpha works"
  // from "alpha is never reached", so the override makes the alpha branch
  // reachable -- and every reading line reports `slotOverride=`, so an overridden
  // run cannot be mistaken for a natural one.
  std::int32_t viewModelMaterialSlotOverride = -1;
  // The body's copy of the same override. Negative = each range binds the slot
  // its own descriptor names, which is the only value a natural run has. It is a
  // separate variable on purpose: the two draws share the texture cache but not
  // their material state, so a body-only override must be unable to repaint the
  // hands (T22 measures that with a containment test).
  std::int32_t viewModelWeaponMaterialSlotOverride = -1;
  // Forces one slot into the `MissingMaterial` state before the pass runs, so
  // the fallback branch is reachable. Negative = no injection. See the
  // `--viewmodel-material-missing-slot` parse site for why the input this
  // represents cannot be shipped as a fixture.
  std::int32_t viewModelMaterialMissingSlot = -1;
  // Forces the untinted path: every range is emitted with an empty key, so the
  // pass draws the flat colour and samples nothing.
  //
  // This is the control the pixel claim is measured against, and it is the same
  // state an unresolved slot reaches -- deliberately, because a control that took
  // a different route than the thing it controls would leave "the pixels changed"
  // and "the fallback is stable" as two separate claims about two separate code
  // paths. Here they are the same code path, measured twice.
  bool viewModelFlatColor = false;
  // ---- T2 (2026-10-14): the three advanced-material switches --------------
  // Each effect gets its own on|off pair, and the reason is the pixel claim: a
  // `phong-off` frame and a `phong-on` frame have to differ in exactly one
  // input, and a single combined switch could not tell which of the three moved
  // the picture. `given` is tracked separately from `requested` so an explicit
  // `on` is distinguishable from the material's own answer, exactly as the sky
  // and water switches do.
  bool viewModelPhongGiven = false;
  bool viewModelPhongRequested = true;
  bool viewModelBumpGiven = false;
  bool viewModelBumpRequested = true;
  bool viewModelSelfillumGiven = false;
  bool viewModelSelfillumRequested = true;
  // Diagnostic: treat the drawn ViewModel material as if it declared `$selfillum
  // 1` with a tint, so the selfillum branch is executable on content that does
  // not ask for it. The same shape and the same justification as
  // `--world-env-force`: no ViewModel material on this install was found to
  // declare `$selfillum`, so without this the branch would be compiled, wired,
  // counted and never run -- which is exactly the state the task's rule about
  // "declared is not applied" exists to make visible. Every reading line names
  // the force, so a forced run cannot be mistaken for a natural one.
  bool viewModelSelfillumForce = false;
  // Counted rather than defaulted: an unrecognised value must fail the run,
  // because a gate that asked for `phong off` and got `phong on` would compare
  // a frame with itself and report a difference of zero as a pass.
  int invalidViewModelEffectArgument = 0;
  bool viewModelArgumentRejected = false;
  // C2: --world-fov's own refusal counter; see the check next to the other
  // world-argument refusals.
  bool worldFovArgumentRejected = false;
  // N21: --world-lights on|off. Counted and refused like the FOV above: an A/B
  // whose "off" silently became "on" would compare two copies of one frame.
  bool worldLightsGiven = false;
  bool worldLightsRequested = false;
  bool worldLightsArgumentRejected = false;
  // T105: the 3D skybox switch. Same three-variable shape as the N21 lights
  // switches above: given records that the flag was on the command line,
  // requested is the value it carried, rejected means the value was not on|off
  // and the run must refuse rather than fall back to either side.
  bool worldSky3dGiven = false;
  bool worldSky3dRequested = false;
  bool worldSky3dArgumentRejected = false;
  // CA-04/N18 (task-25): the viewmodel FOV/projection switches. Same
  // three-variable shape as the T105 switches above: given records that the
  // flag was on the command line, requested is the value it carried, rejected
  // means the value was not on|off and the run must refuse rather than fall
  // back to either side. Off is the default AND the value every pinned capture
  // was taken with, so with both off the viewmodel path is branch for branch
  // the one those captures were taken with.
  bool viewModelSourceFovGiven = false;
  bool viewModelSourceFovRequested = false;
  bool viewModelSourceFovArgumentRejected = false;
  bool viewModelUnifiedProjectionGiven = false;
  bool viewModelUnifiedProjectionRequested = false;
  bool viewModelUnifiedProjectionArgumentRejected = false;
  // Moving brush models are extracted only when requested. Interactive playback
  // enables them by default after parsing the command line.
  bool worldDynamicBrushGiven = false;
  bool worldDynamicBrushRequested = false;
  bool worldDynamicBrushArgumentRejected = false;
  // I5 (2026-11-23): the 3D skybox's fog. A valueless switch, like --world-fog, and
  // meaningful only together with it: the sky copies the world's fog numbers rather
  // than carrying its own, because a map has one env_fog_controller and the sky is
  // the same atmosphere seen from a camera moved into a fake distance.
  bool worldSky3dFogGiven = false;
  // T105: --lighting off|basic, the model/prop lighting arm. Same three-variable
  // shape again, and here it matters more than for a world switch: "off" is the
  // arithmetic every pinned capture on this tree was taken with, so a run that
  // asked for off and got basic would silently move a baseline instead of
  // failing.
  bool modelLightingGiven = false;
  bool modelLightingRequested = false;
  // T105/task-37 Half B: the third value. It is a SEPARATE bool rather than a
  // third state of modelLightingRequested because the two are not alternatives:
  // leaf is a strict superset of basic (the global cube stays, the per-leaf
  // override is added on top), so "leaf asked for" has to be able to mean
  // "basic is still on" at the same time. Folding them into one enum here would
  // make the apply block below choose between basic and leaf, which is exactly
  // the mistake the brief rules out: basic has a committed pin and a committed
  // report, and altering what basic draws would make both of them false
  // statements about this tree.
  bool modelLightingLeafRequested = false;
  bool modelLightingArgumentRejected = false;
  // --lighting-trace: no value. It only means something with the arm on, which
  // the refusal below enforces -- a trace with the arm off would render the
  // ordinary frame and could be misread as "the normals are those of the
  // texture".
  bool modelLightingTrace = false;
  // D84-1: default-off capture-frame per-instance digest. Consumed before the
  // C1061-limited argument ladder (D-41), like the other value-less trace flags.
  bool traceInstanceDigest = false;
  // D84-3/X1: default-off tick-pure animation phase. Consumed before the C1061
  // ladder (D-41) like the other value-less flags. OFF: every cycle comes from
  // advanceAnimationClock exactly as before, so no pixel can move.
  bool tickPhasePure = false;
  // Diagnostic: treat the world material as if it declared an env map, so the
  // six-face sampling branch can be run on content that does not ask for it.
  // No installed map's first material declares $envmap -- measured across all
  // 68 maps in this install -- so without this the branch would never execute
  // and a wrong register or a dead sampler in it would go unnoticed. The
  // product's own choice stays material-driven; this only says "run it anyway
  // and print the mode", and the mode is reported either way.
  bool forceWorldEnv = false;
  // T1 (2026-10-13): the skybox and the pvs clip are on by default because both
  // are things the world pass should be doing, and both have an explicit off
  // switch because a gate has to be able to see the two states side by side --
  // "the clip is applied" is only a reading if "the clip is not applied" prints
  // something different.
  bool worldSkyRequested = true;
  bool worldSkyGiven = false;
  // T101: the environment fog is OFF by default -- it is a new pass feature, and
  // a default that changes pixels is a default that has to be argued for. The
  // numbers themselves come from the map's env_fog_controller (displayMap.fog);
  // --fog-start/--fog-end exist so a gate can pin values without editing the map.
  bool worldFogGiven = false;
  // I-23: the rescue batch is ON by default. The off switch exists so one frame
  // can show the refusal fallback and count it; a switch that could not produce
  // the old picture would make the new picture unfalsifiable.
  bool worldAtlasTranslucentRescue = true;
  bool worldFogStartGiven = false;
  bool worldFogEndGiven = false;
  float worldFogStartOverride = 0.0f;
  float worldFogEndOverride = 0.0f;
  // U4 step 2b: --pane-split composes two views of the same demo frame into one
  // window: left half pane 0 (the existing orbit/observer camera), right half
  // pane 1 (--pane1-orbit, or pane 0's camera when it was not given). The demo
  // clock stays shared by design -- this is a viewport/camera split, not a second
  // playback, and the audit table says so.
  // U4 step 3: the second pane opens in FreeLook, so a split without any pane
  // command draws exactly the picture step 2b did (pane 1's orbit pose, written
  // by --pane1-orbit). Selecting the pane and pressing SPACE is what starts
  // feeding it a camera. The latch starts equal so that this initial state is
  // not reported as a mode change on the first frame.
  g_pane1CameraMode.setMode(tf2::native::CameraMode::FreeLook);
  g_pane1ModeApplied = tf2::native::CameraMode::FreeLook;
  bool worldVisClipRequested = true;
  bool worldVisClipGiven = false;
  // T10 diagnostic: the world pass rasterises with back-face culling by
  // default; --no-world-cull turns it off for one capture so the same frame can
  // be drawn culled and unculled and the missing faces attributed to the
  // winding. Same given/requested shape as the sky and vis switches above.
  bool worldCullRequested = true;
  bool worldCullGiven = false;
  bool worldAlphaTestRequested = true;
  bool worldAlphaTestGiven = false;
  // --world-no-alpha-test is the alpha arm of the same attribution the cull flag
  // serves: a pixel the product frame lacks is either a texel the shader cut or a
  // triangle the pass never rasterised, and only a frame drawn with the cutout
  // disabled can say which. task-9 settled all 313 pr600 pixels as cutouts this
  // way. It is read in the cull branch below rather than in a link of its own --
  // this chain already sits at MSVC's block-nesting limit (C1061), and one more
  // link pushed a later diagnostic over it.
  // T11 diagnostic: --world-flat draws the world pass as one flat colour with
  // no texture/lightmap/bump/env sampling, --world-depth draws it as greyscale
  // depth. They separate "the triangle is not there" from "the triangle is
  // there but shaded wrong". Diagnostic only; the product's default is the
  // textured path, and giving both modes is refused rather than silently
  // resolved.
  int worldDebugView = 0;
  int worldDebugViewGiven = 0;
  // T105 negative control: --entity-tint-mutation puts the team tint back on a
  // painted entity mesh. It exists so the gate that guards the fix can be shown
  // going RED with the defect present rather than only green with it gone; the
  // product's default is the fixed path, and the trace prints mutation=1 so a
  // green run cannot be mistaken for a run where the control never fired.
  bool entityTintMutation = false;
  // T105 draw stage: --entity-bind-pose-mutation draws every player mesh with identity
  // bone matrices. The offline arithmetic says the scout's bind-pose soup holds no slab
  // (7814 triangles, longest edge 5.69 map units, every mesh bbox sane), so the wedge
  // over the chest is either geometry that range does not describe or motion that range
  // does not show. Withholding the matrices is the one experiment that tells them apart.
  bool entityBindPoseMutation = false;
  // T105 B: one line per fetched material with the VTF's format, dimensions,
  // chosen mip, the byte counts on both sides of the fill and a checksum of the
  // tile against a re-run of the same decode + downscale. Off by default because
  // it decodes each material's VTF a second time, which no normal capture needs.
  bool worldTileFillTrace = false;
  // T59 diagnostic: paint the untiled (flat-fallback) vertices magenta so the
  // refused set is countable in pixels. Separate from worldDebugView because it
  // moves the vertex colours, not the pixel shader.
  int worldRefusedMask = 0;
  int worldRefusedMaskGiven = 0;
  int invalidWorldDebugArgument = 0;
  // T21: emit one chain record per sampled screen point on the captured frame.
  // Off by default: a per-face trace is a diagnostic, and a normal run's trace
  // should not carry 24 lines nobody asked for.
  bool worldFaceTraceRequested = false;
  // task-35: opt-in anomaly tick audit. Diagnostic only -- it emits its own
  // 'tick-audit:' trace rows after the demo scan and touches no gate, no exit
  // code and no captured frame.
  bool demoTickAuditRequested = false;
  // I3 (2026-11-23): forces the analysis scan on a scripted run. An interactive run
  // scans by default (see analysisScanEnabled at the load site); scripted runs keep the
  // old cost unless they ask, because the gate demos are large and their runners assert
  // on how long a load takes.
  bool analysisScanRequested = false;
  // I3b (design section 9.1): a scripted click on the analysis screen's result list.
  // 0-based, matching UiResultRow::index; -1 means no click was asked for.
  int resultsSelectCli = -1;
  // N05 step 3: ask the renderer to take the clip-space position out of the
  // vertex stage of the isolated draw. Separate from the face trace because it
  // is a different instrument: the face trace predicts a screen point from the
  // same matrix on the CPU, and this reads what the GPU produced with that
  // matrix, so the two together can say whether they agree.
  bool worldClipCaptureRequested = false;
  // T26: the screen points the empty-pixel trace names, as "x,y;x,y;...". They
  // come from the accounting mask rather than from a fixed grid: the point of
  // the trace is to name the face under a pixel the frame does not fill.
  std::vector<std::pair<int, int>> worldHoleTracePoints;
  int invalidWorldHoleTraceArgument = 0;
  // E5/F1-5: the face trace's fixed 28 points are useful for the visual
  // baseline, but a black-pixel finding names six specific pixels. This
  // override lets a run ask for those pixels without removing the fixed set.
  std::vector<std::pair<int, int>> worldFaceTracePoints;
  int invalidWorldFaceTraceArgument = 0;
  // T2 (2026-10-14): the water surface follows the same shape as T1's two
  // switches -- on by default, with an explicit off switch -- for the same
  // reason: "the water is drawn" is only a reading if "the water is not drawn"
  // prints something different, and the pixel claim in
  // world-material-effects-check.sh compares those two frames.
  bool worldWaterRequested = true;
  bool worldWaterGiven = false;
  // Counted rather than guessed at: `--world-water` with no value or with an
  // unrecognised one must fail the run instead of falling back to the default,
  // because a gate that asks for water-off and gets water-on has compared the
  // same frame twice and called it a difference.
  int invalidWorldWaterArgument = 0;
  // ---- T12 (2026-10-18): the terrain blend's two diagnostic switches ------
  // The task asks for terrain on/off/repeat frames and for a proof that the
  // difference lands in the terrain region rather than only in the counters.
  // Neither half is measurable without a switch that turns the feature off and
  // a frame that contains the terrain and nothing else, so both are switches
  // here rather than edits to a temporary build.
  bool worldBlendRequested = true;
  bool worldBlendGiven = false;
  int invalidWorldBlendArgument = 0;
  // all | terrain | sky | none. `none` is not a convenience: it is how the gate
  // measures the background colour of its own camera instead of assuming one,
  // and the terrain mask is `terrain` minus `none` pixel by pixel. T26 adds
  // `sky`: the BSP's sky-brush polygons, through the same camera and transform,
  // which is what turns "this pixel is empty" into "this pixel is the map's
  // sky" without guessing from a colour.
  enum class WorldGeometryFilter { All, Terrain, Sky, Skipped, None };
  WorldGeometryFilter worldGeometry = WorldGeometryFilter::All;
  // Diagnostic (W-1 step 2): parse with the displacement reversal disabled.
  // Scanned before the argument chain so that chain's nesting depth is unchanged
  // (adding one more else-if there hits C1061 on this compiler).
  bool worldKeepMapWinding = false;
  // Task-9: the displacement reversal is off by default now -- the four-pose
  // measurement in bsp_map.cpp's verdict comment is why. This switch brings it
  // back for an A/B; same pre-scan as the flag above, same C1061 reason.
  bool worldFlipDispWinding = false;
  for (int keepWindingArg = 1; keepWindingArg < argumentCount; ++keepWindingArg) {
    if (wcscmp(arguments[keepWindingArg], L"--world-keep-map-winding") == 0) worldKeepMapWinding = true;
    if (wcscmp(arguments[keepWindingArg], L"--world-flip-disp-winding") == 0) worldFlipDispWinding = true;
  }
  // D-21 Step 28 (2026-12-01), owner ruling: read-only skipped-face diagnostic.
  // Both switches are pre-scanned for the same C1061 reason the two flags above
  // are. --world-hole-classify is the ONLY caller that passes
  // collectSkippedForAudit=true to BspParser::parse; every other run takes the
  // parse it took before the parameter existed. --world-prop-id selects the
  // renderer's prop-id view and its instance filter; it writes no product pixel
  // when absent.
  bool worldHoleClassifyRequested = false;
  for (int diagnosticArg = 1; diagnosticArg < argumentCount; ++diagnosticArg) {
    if (wcscmp(arguments[diagnosticArg], L"--world-hole-classify") == 0) {
      worldHoleClassifyRequested = true;
    }
    if (wcscmp(arguments[diagnosticArg], L"--world-prop-id") == 0) {
      ++worldDebugViewGiven;
      worldDebugView = tf2::native::kWorldDebugViewPropId;
    }
  }
  // M4 gate: brush-model classes to draw for one run, on top of the static whitelist.
  // Scanned before the argument chain for the same C1061 reason as the flag above.
  std::vector<std::string> worldExtraStaticClasses;
  for (int allowClassArg = 1; allowClassArg + 1 < argumentCount; ++allowClassArg) {
    if (wcscmp(arguments[allowClassArg], L"--world-allow-class") != 0) continue;
    std::string allowClass;
    for (const wchar_t* ch = arguments[allowClassArg + 1]; *ch != 0 && *ch < 128; ++ch)
      allowClass.push_back(static_cast<char>(*ch));
    if (!allowClass.empty()) worldExtraStaticClasses.push_back(allowClass);
  }
  bool worldIsolationRequested = false;
  long isolatedTriangle = -1;
  int invalidWorldGeometryArgument = 0;
  // T17: the lightmap A/B. The product had no way to draw the world with the
  // lightmap term removed, so "this surface is dark because its lightmap is
  // dark" was not a measurable statement. The switch changes one constant, not
  // the geometry or the materials.
  bool worldLightmapGiven = false;
  bool worldLightmapRequested = true;
  int invalidWorldLightmapArgument = 0;
  // ---- T24 (2026-10-19): one semantic at a time --------------------------
  // The three pass-level lighting controls used to be reachable only through
  // `--quality standard`, which flips eight fields at once (dynamic lighting,
  // shadows, bump, specular, water reflection, skybox, mip bias, anisotropy).
  // A capture from that switch cannot attribute a pixel to one semantic, so
  // each of the three gets its own on/off pair. They set exactly one field and
  // leave the preset label alone; the trace prints requested and effective
  // separately, so a switch that was asked for and did not reach the constant
  // buffer is a reading rather than a silent no-op.
  bool worldDynamicLightGiven = false;
  bool worldDynamicLightRequested = false;
  bool worldSpecularGiven = false;
  bool worldSpecularRequested = false;
  bool worldBumpGiven = false;
  bool worldBumpRequested = false;
  // The bump branch's diagnostic texture. Not an on/off pair: the reference
  // frame's slot owner declares no $bumpmap, so the only way to measure the
  // branch's pixels is to name one. Empty means "whatever the material says".
  std::wstring worldBumpTextureOverride;
  // T27: three switches, one per semantic, plus the detail branch's diagnostic
  // texture. `worldBump2Given` is only meaningful with `--world-material-bump
  // on` (layer 2's normal is blended into layer 1's, so there is nothing to
  // blend toward without it), and the trace prints both so a frame that asked
  // for bump2 alone is a reading rather than a silent no-op.
  bool worldMaterialBumpGiven = false;
  bool worldMaterialBumpRequested = false;
  bool worldBump2Given = false;
  bool worldBump2Requested = false;
  bool worldDetailGiven = false;
  bool worldDetailRequested = false;
  std::wstring worldDetailTextureOverride;
  // T27: `$bumpmap2`'s diagnostic texture. 4 of this map's 5 $bumpmap2
  // materials declare `$ssbump` (refused by name, and rightly) and the fifth is
  // under the map, so without an override the layer has no visible pixel and the
  // gate could only measure a counter. The override replaces the TEXELS; the
  // blend weight stays the material's own vertex alpha, which is the part of
  // this semantic the material owns.
  std::wstring worldBump2TextureOverride;
  int invalidWorldLightingArgument = 0;
  // The flags T50, T51, T52, T53 and T54 added. They are not in the chain
  // below for one measured reason: an else-if chain this long stops compiling
  // (MSVC C1061, hit the first time all five branches were merged -- 128 arms).
  // The chain is a pure dispatch over mutually exclusive flags, so moving a
  // group of arms into a function changes no behaviour: order never decided
  // anything, and "this argument was mine" is now the return value.
  tf2::native::main_internal::CliParseEnv cliEnv{
      persistent,
      g_logsPanelOptions.openAtStartup,
      g_logsPanelOptions.url,
      g_logsPanelOptions.url2,
      g_logsPanelOptions.width,
      g_logsPanelOptions.userData,
      g_logsPanelOptions.script,
      g_logsPanelOptions.pumpMilliseconds,
      g_logsPanelOptions.measureFrames,
      g_logsPanelArgumentRejected,
      playbackSpeed,
      playbackSpeedRejected,
      outlineRequested,
      outlineGiven,
      outlineDepthMode,
      outlineDepthGiven,
      outlineArgumentRejected,
      outlineVertexExtent,
      cameraScriptPath,
      cameraScriptRejected,
      hudRoot,
      hudLayout,
      hudScale,
      hudScaleGiven,
      hudConfigRequested,
      hudArgumentRejected,
      hudOnGiven,
      hudOn,
      hudOffCli,
      hudLiveCli,
      hudMinimapCli,
      hudBroadcastCli,
      hudResetRequested,
      hudApplyRequested,
      g_hudTextTest,
      entityTintMutation,
      worldTileFillTrace,
      entityBindPoseMutation,
      playerAnimationEnabled,
      animationBlendMode,
      animationBlendModeSpecified,
      animationBlendArgumentRejected,
      narrowAscii};
  const auto parseFeatureArgument = [&](int& i) -> bool {
    return tf2::native::main_internal::dispatchFeatureSwitch(cliEnv, arguments, argumentCount, i);
  };
  // D-23 (2026-11-07): the argument loop below drops a switch it does not know,
  // in silence, and the run continues with a configuration nobody asked for. Two
  // gates in this wave were written that way -- one asked for
  // `--no-player-animation`, which this product has never had, and one passed a
  // bare `--player-weapon-attach`, which the product refuses (main.cpp:2821-2825)
  // -- and both runs then measured something other than what their script said,
  // with nothing in the output to show it. The default stays "ignore and keep
  // going": verify-all.sh drives scripts that carry spellings this loop never
  // sees, and refusing them would break runs that are not about arguments. What
  // changes is that the count, the first name and the list are now in the trace,
  // and that --strict-args turns that same list into a refusal.
  //
  // The list is capped at 16 because a trace line is a reading, not a dump of
  // argv; the cap is written into the line as ",...+N more" rather than applied
  // in silence, for the same reason every other truncated reading in this file
  // says it was truncated.
  std::vector<std::wstring> unrecognizedArguments;
  bool strictArguments = false;
  // Owner 2026-11-26 19:45: the two texture knobs. Parsed where they appear and
  // applied after the loop: --quality assigns the whole RenderSettings from a
  // preset, so a switch that wrote its field inline would lose to a --quality that
  // came later on the same command line. The values are the defaults here and stay
  // that way unless the switch is given.
  bool textureMipBiasGiven = false;
  bool legacyQualityGiven = false;
  int textureMipBiasValue = 2;
  bool textureAtlasMaxGiven = false;
  int textureAtlasMaxValue = 512;
  // D-33b: the plan's byte budget, forced by --texture-budget-mib. 0 means
  // "derive it from the adapter" (Renderer::atlasBudgetBytes); it is a run-scope
  // number, not a saved settings key, because it prices this run's plan rather
  // than describing a picture somebody wants back.
  bool textureBudgetMibGiven = false;
  int textureBudgetMibValue = 0;
