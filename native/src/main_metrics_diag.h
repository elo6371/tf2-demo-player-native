// Modularized from main.cpp: World trace helpers, viewmodel readings, metrics writer & scratch buffers
  const auto applyWorldVisClip = [&]() {
    applyDiagnosticView(renderer);
    const bool worldVisEnabled = (!worldVisClipGiven || worldVisClipRequested)
      && g_recordingClassification.kind != tf2::native::DemoRecordingKind::Pov;
    updateWorldVisibility(renderer, displayMap,
      worldVisEnabled, g_paneSplit, worldVisCameraEye,
      worldVisAppliedClusters, worldVisKeptIndices);
  };
  // Both of the readings below are taken from flags the draw calls set inside
  // themselves, so the only honest moment to read them is after a frame has
  // actually been drawn. Emitted once: the first frame is the one the passes
  // were configured for, and a per-frame line would bury it.
  const auto traceWorldDraw = [&]() {
    tf2::native::frame_trace::WorldDrawTraceContext ctx{
      worldDrawTraceEmitted, renderer, displayMap, worldSkyReason, worldFetchedMaterials,
      mapBumpMapDeclared, mapBumpMapPath, mapBumpTextureForced, mapMaterialName,
      worldBump2Diagnostic, worldBump2TextureOverride, mapPakfileBytes, mapPakfileIndex,
      worldVisKeptIndices, worldVisCameraEye, textureBudgetMibGiven,
      g_worldAtlasFellBack, g_worldAtlasFallbackReason, &tf2::native::main_internal::traceFmt
    };
    tf2::native::frame_trace::traceWorldDraw(ctx, persistent, lookupCached);
  };
  // T52: the overlay's account of the frame it just drew. `enabled` and
  // `drew` are the pass's own reading, so "the toggle is off" and "the overlay
  // is on and has nothing to draw" are two different lines instead of the
  // absence of one. `orderOk` is the ordinal-6 assertion evaluated on the
  // renderer's own numbers: the gate reads it, the mutation that moves the pass
  // after the ViewModel makes it 0, and both symptoms (this line, and the
  // weapon wearing a silhouette) come from one defect.
  const auto traceOutlineDraw = [&]() {
    tf2::native::frame_trace::traceOutlineDraw(
      renderer, g_renderer != nullptr, outlineStats, g_overlaySampledTicks,
      g_overlayToggle, &tf2::native::main_internal::traceFmt);
  };


  const auto makeWorldTraceContext = [&]() -> tf2::native::world_trace::WorldTraceContext {
    return tf2::native::world_trace::WorldTraceContext{
      renderer, displayMap, worldTextures, worldVisKeptIndices, worldFaceTracePoints, worldHoleTracePoints,
      worldFaceTraceRequested, worldClipCaptureRequested, &tf2::native::main_internal::traceFmt
    };
  };
  const auto traceWorldFaces = [&]() {
    tf2::native::world_trace::traceWorldFaces(makeWorldTraceContext(), worldMaterialChain);
  };
  const auto traceWorldClipCapture = [&](std::uint64_t frameNumber) {
    tf2::native::world_trace::traceWorldClipCapture(makeWorldTraceContext(), frameNumber);
  };
  const auto traceWorldHoles = [&]() {
    tf2::native::world_trace::traceWorldHoles(makeWorldTraceContext());
  };
  // The paint ledger: one row per prepared model, written after the GPU upload
  // so `uploaded` reflects what the renderer actually accepted. This is the
  // per-model account behind the two window-title counters, and it is the only
  // place the *names* of the models without paint are visible.
  if (!dumpEntityMaterialsPath.empty()) {
    std::ofstream materialDump(dumpEntityMaterialsPath, std::ios::out | std::ios::trunc);
    if (!materialDump) {
      OutputDebugStringW(L"TF2 Demo Player: cannot open --dump-entity-materials.\n");
    } else {
      // T60: the per-slot account. One row per model, then one row per painted
      // (material slot, skin family) so "which slots got paint" is a reading and
      // not an inference from a count.
      materialDump << "path\tcacheKey\tslots\tnamesRead\truns\tpaintedSlots\tresolved\tuploaded\n";
      for (std::size_t index = 0; index < preparedEntityMeshes.size(); ++index) {
        const auto& prepared = preparedEntityMeshes[index];
        const bool uploaded = index < entityMaterialUploadFlags.size() && entityMaterialUploadFlags[index] != 0;
        materialDump << prepared.path << '\t' << prepared.cacheKey << '\t' << prepared.textureSlots << '\t'
          << prepared.textureNamesRead << '\t' << prepared.runs.size() << '\t' << prepared.paintedSlots.size()
          << '\t' << (prepared.paintedSlots.empty() ? 0 : 1) << '\t' << (uploaded ? 1 : 0) << '\n';
        for (const auto& painted : prepared.paintedSlots) {
          materialDump << "# slot model=" << prepared.path << " materialSlot=" << painted.materialSlot
            << " skinFamily=" << painted.skinFamily << " vmt=" << painted.vmtPath
            << " vtf=" << painted.vtfPath << '\n';
        }
      }
      materialDump << "# summary models=" << preparedEntityMeshes.size()
        << " resolved=" << entityMaterialResolvedModels
        << " uploaded=" << entityMaterialUploadedModels
        << " paintedSlots=" << entityPaintedSlotCount << '\n';
    }
  }
  if (reviewLauncherImport) {
    g_launcherImport.load = LauncherLoad::Inactive;
    const bool entered = g_launcherImport.selection < 0 ? d2dPlayDemoCallback(nullptr)
      : d2dActivateRowCallback(nullptr, static_cast<std::size_t>(g_launcherImport.selection));
    traceFmt("analysis: launcher playback ready accepted=%d tick=%d paused=%d",
      entered ? 1 : 0, static_cast<int>(g_playback.tick), g_playback.paused ? 1 : 0);
  }
  if (hiddenWindow) {
    // --hidden-window: the window must exist -- D3D11 needs the HWND, the swap
    // chain binds to it, and close messages still dispatch -- but it is never
    // shown and UpdateWindow is never called. The class was registered without
    // WS_VISIBLE and CreateWindowExW does not show a window, so it is already
    // hidden here; the SW_HIDE makes that an explicit act of this branch.
    ShowWindow(window, SW_HIDE);
  } else {
    ShowWindow(window, showCommand);
    UpdateWindow(window);
  }
  // The window half of the quiet-capture contract, read back through the API
  // rather than restated from the flag. Emitted in both modes, so the normal
  // run is the control for the quiet one.
  traceFmt("mode: window_created=%d window_visible=%d hidden=%d audio_mode=%s",
    window ? 1 : 0, IsWindowVisible(window) ? 1 : 0, hiddenWindow ? 1 : 0,
    audioDisabled ? "disabled" : "device");
  // S1: --fullscreen-selftest N runs first, so a following --fullscreen on starts
  // from a window the self-test has already put back; both run after the window
  // has its final visibility and before the first frame. Neither runs by default.
  if (tf2::native::main_internal::g_cliFullscreenSelfTest > 0) {
    runFullscreenSelfTest(window, tf2::native::main_internal::g_cliFullscreenSelfTest, g_windowSizePinned);
  }
  if (tf2::native::main_internal::g_cliFullscreen) {
    setWindowFullscreen(window, true, g_windowSizePinned, "cli");
  }
  if (tf2::native::main_internal::g_cliUiShell && !g_d2dShellMode) {
    tf2::native::main_internal::initializeUiShell(window, processInstance, &g_keyBinds);
    tf2::native::main_internal::uiShellRefreshTimelineBookmarks(&g_cameraBookmarks);
    tf2::native::main_internal::refreshUiShellRuntimeUi(window, g_playback.enabled,
      tf2::native::mapOverviewOpen(), g_overlayToggle.enabled(), g_paneSplit,
      tf2::native::main_internal::g_cliGameplayFx,
      persistent.render.projectileTrajectory,
      tf2::native::main_internal::g_cliBulletTracer,
      tf2::native::main_internal::g_cliCosmetics);
  }
  // F0: the font card owns the HUD from here on (hudApplyRects re-applies it on
  // resize and before a capture, like the T67 card).
  if (tf2::native::main_internal::g_cliHudFontTest) {
    g_hudFontTest = true;
    hudApplyRects(window);
  }

  LARGE_INTEGER frequency{};
  LARGE_INTEGER lastFrame{};
  if (!QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0
      || !QueryPerformanceCounter(&lastFrame)) {
    renderer.shutdown();
    g_renderer = nullptr;
    return 13;
  }
  std::ofstream metricsFile;
  if (!metricsPath.empty()) {
    metricsFile.open(metricsPath, std::ios::out | std::ios::trunc);
    if (!metricsFile) {
      OutputDebugStringW(L"TF2 Demo Player: cannot open --metrics-file.\n");
      renderer.shutdown();
      g_renderer = nullptr;
      return 15;
    }
    metricsFile << "elapsed_seconds,rendered_frames,fps,tick,working_set_bytes,private_bytes"
      << ",main_loop_iterations,ui_update_calls,title_update_calls,metrics_write_calls"
      << ",wait_calls,wait_ms_total\n";
    metricsFile.flush();
  }
  std::uint64_t renderedFrames = 0;
  std::uint64_t metricsFrames = 0;
  // Idle-spin counters. The loop used to wait at most 1 ms even when the next
  // frame was 15 ms away, so an idle window ran the body ~1000 times a second
  // and called the UI/title/metrics updaters just as often. These five numbers
  // are how a gate can tell "the loop stopped spinning" from "the loop looks
  // the same but the counters went up" -- rendered_frames is the denominator,
  // so every other counter reads as work-per-frame rather than as a raw rate.
  std::uint64_t mainLoopIterations = 0;
  std::uint64_t uiUpdateCalls = 0;
  std::uint64_t titleUpdateCalls = 0;
  std::uint64_t metricsWriteCalls = 0;
  // The two readings that say whether the wait branch was reached at all. The
  // frame loop only waits when a frame is not yet due; when the render itself
  // takes longer than kTargetFrameSeconds (120 Hz target, ~8.3 ms), `elapsed`
  // already exceeds it on the next pass and the loop renders back to back
  // without ever waiting. In that regime min(remainingMs,1.0) and
  // clamp(...,1,16) are the same code path, so a comparison between them is
  // vacuous -- these counters are how a gate can tell "the fix holds" from "the
  // fix was never exercised", which a bare loop-per-frame ratio cannot.
  std::uint64_t waitCalls = 0;
  std::uint64_t waitMsTotal = 0;
  const LARGE_INTEGER metricsStart = lastFrame;
  LARGE_INTEGER metricsLast = lastFrame;
  // The runtime readings the plan asks for, assembled once here so the periodic
  // trace and the window title cannot disagree about what they mean. Each field
  // is a reading, not a claim: `drawn` is the pass's own draw counter, and
  // `reason` is the string the pass recorded when it did not draw.
  const auto writeViewModelReading = [&]() {
    tf2::native::frame_trace::ViewModelTraceConfig cfg{
      viewModelRequested, viewModelRequest, commandWeaponModel, viewModelLeftHand,
      viewModelSequenceOverride, viewModelWeaponFlatColor, viewModelWeaponMaterialSlotOverride,
      viewModelPhongGiven, viewModelPhongRequested, viewModelBumpGiven, viewModelBumpRequested,
      viewModelSelfillumGiven, viewModelSelfillumRequested, viewModelSelfillumForce,
      g_cliModelLightwarpGiven, g_cliModelLightwarpRequested, viewModelEffectsSlot,
      viewModelEffectsMaterialParsed, viewModelLightwarpVmtValue, viewModelLightwarpVtfPath,
      viewModelLightwarpState, &tf2::native::main_internal::traceFmt
    };
    tf2::native::frame_trace::writeViewModelReading(
      renderer, cfg, viewModelAnimationStats, viewModelWeaponStats, viewModelMaterialReadings);
  };
  const auto writeMetrics = [&](LARGE_INTEGER sample, bool force) {
    if (!metricsFile) return;
    const double interval = static_cast<double>(sample.QuadPart - metricsLast.QuadPart)
      / static_cast<double>(frequency.QuadPart);
    if (!force && interval < 1.0) return;
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    if (!GetProcessMemoryInfo(GetCurrentProcess(),
        reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters))) {
      counters.WorkingSetSize = 0;
      counters.PrivateUsage = 0;
    }
    const double elapsedSeconds = static_cast<double>(sample.QuadPart - metricsStart.QuadPart)
      / static_cast<double>(frequency.QuadPart);
    const double fps = interval > 0.0
      ? static_cast<double>(renderedFrames - metricsFrames) / interval : 0.0;
    metricsFile << elapsedSeconds << ',' << renderedFrames << ',' << fps << ','
      << g_playback.tick << ',' << counters.WorkingSetSize << ','
      << counters.PrivateUsage << ','
      << mainLoopIterations << ',' << uiUpdateCalls << ','
      << titleUpdateCalls << ',' << metricsWriteCalls << ','
      << waitCalls << ',' << waitMsTotal << '\n';
    metricsFile.flush();
    traceFmt("metrics t=%.2f tick=%d iter=%llu", elapsedSeconds, static_cast<int>(g_playback.tick),
      static_cast<unsigned long long>(mainLoopIterations));
    writeViewModelReading();
    ++metricsWriteCalls;
    metricsLast = sample;
    metricsFrames = renderedFrames;
  };
  unsigned deviceRecoveryAttempts = 0;
  MSG message{};
  bool running = true;
  double tickAccumulator = 0.0;
  std::int32_t lastAudioTick = -1;
  std::uint64_t lastAudioSeeks = 0;
  std::int32_t lastSceneTick = -1;
  std::vector<AttachCandidateRequest> pendingSceneAttach;
  std::vector<AttachCandidateRequest> dedupedAttachQueue;
  std::int32_t lastSceneDirectorTarget = -1;
  int lastStaticPropEyeCluster = -9999;
  bool lastSceneFollowOverride = false;
  std::int32_t previousWorkspaceTick = -1;
  std::int32_t previousWorkspaceTarget = -1;
  std::uint32_t reportedWorkspaceLeftWidth = 0;
  std::uint32_t reportedWorkspaceRightWidth = 0;
  std::int32_t lastWorkspaceChaseTick = -1;
  std::int32_t lastWorkspaceChaseTarget = -1;
  float workspaceChaseYaw = 0.0f;
  bool workspaceChaseYawValid = false;
  bool lastReverse = false;
  bool lastPaused = false;
  tf2::native::EntitySnapshotReplay sceneSnapshot;
  const auto& currentEntityStates = sceneSnapshot.states();
  // A7: ONE packed field pass per resolved scene tick (entity_model.h). Declared
  // here so the scene-tick consumers below -- buildInstances, the spectate
  // relay and the animation drive/playback readers -- share the same winners.
  tf2::native::EntityFieldCache entityFieldCache;
  std::int32_t packedRequestedTick = -1;
  std::int32_t packedResolvedTick = -1;
  std::vector<std::uint8_t> packedInterpolatedSlots;
  // T66: the relay's INPUT is refreshed only when a new demo tick arrives (the
  // snapshot is what changes), but its CLOCK is the wall clock, so the decision
  // itself runs on every frame. It used to live inside the tick-changed branch,
  // which froze a handover the moment the demo was paused -- the one case the
  // requirement names explicitly, and the case no tick-keyed reading could see.
  std::vector<tf2::native::SpectateSlot> spectateSlots;
  std::int64_t spectateDirectorHandle = 0;
  std::int32_t spectateSceneTick = -1;
  bool spectateSnapshotDrawable = false;
  // T6.17: the POV hold branch below (the spectate relay's culling check) reads
  // the per-tick dormant/pvs mask produced by the scene snapshot read. It used to
  // be a local inside the scene-tick block, so the relay could not see it; hoist
  // it here, next to the other state the relay shares across the scene tick and
  // the wall clock. The snapshot read rewrites it on every branch that resolves
  // a snapshot (and clears it on Gap), matching currentEntityStates' lifetime.
  std::vector<std::uint8_t> sceneDormantByIndex;
  soundScheduler.reset(0);
  soundScheduler.setEntityOriginResolver([&currentEntityStates](std::int32_t entityIndex, float outOrigin[3]) {
    if (entityIndex <= 0 || static_cast<std::size_t>(entityIndex) >= currentEntityStates.size()) return false;
    const auto slot = static_cast<std::size_t>(entityIndex);
    if (currentEntityStates[slot].classId < 0) return false;
    std::array<float, 12> world{};
    static thread_local std::string reason;
    reason.clear();
    if (!tf2::native::resolveEntityWorldMatrix(currentEntityStates, slot, world, reason)) return false;
    outOrigin[0] = world[3];
    outOrigin[1] = world[7];
    outOrigin[2] = world[11];
    return true;
  });
  std::unordered_map<std::int32_t, tf2::native::BuildingTransitionState> buildingTransitions;
  // `--capture-frame` is a one-shot diagnostic: arm it, wait until playback has
  // reached the requested tick, write one frame, then leave through the exit
  // code. A gate therefore never has to guess when to kill the process.
  //
  // N27 (2026-11-23): the sequence is the same mechanism repeated. It starts at
  // <startTick>, and every capture re-arms the next tick once the frame it wrote
  // has landed (see the re-arm block in the draw loop). The directory is created
  // here so a typo is a refusal (exit 13) rather than a run that reads as a
  // missing capture later.
  bool captureSequenceFailed = false;
  if (!captureSequenceDir.empty()) {
    std::error_code sequenceDirError;
    std::filesystem::create_directories(captureSequenceDir, sequenceDirError);
    if (sequenceDirError) {
      // Named sequenceMessage, not message: wWinMain already has a local named message
      // and /W4 + /WX makes a shadowed declaration a build failure (C4456).
      std::wstring sequenceMessage = L"TF2 Demo Player: cannot create the --capture-sequence directory: ";
      sequenceMessage += captureSequenceDir.wstring();
      sequenceMessage += L"\n";
      OutputDebugStringW(sequenceMessage.c_str());
      return 13;
    }
    captureTick = captureSequenceStartTick;
    captureFramePath = captureSequenceDir / L"frame_000000.bmp";
    // The path itself is not traced: std::filesystem::path::string() is
    // locale-dependent and a trace line must not be able to throw on a non-ASCII
    // directory name. The per-frame lines carry the tick, which is what a reader
    // needs to line the frames up with the demo.
    traceFmt("capture: sequence start start=%lld count=%lld",
      static_cast<long long>(captureSequenceStartTick),
      static_cast<long long>(captureSequenceCount));
  }
  bool captureArmed = !captureFramePath.empty();
  const bool cameraInterp = captureFramePath.empty() && captureSequenceDir.empty()
    && captureTick < 0 && cameraInterpOverride.value_or(interactivePlayback);
  std::uint64_t lastCameraSeeks = g_playbackControl.readings().seeks;
  std::map<std::string, std::uint64_t> cameraInterpHolds;
  bool captureRequested = false;
  // D84-4: number of drawn frames where advance() asked to step past the
  // explicit --capture-tick pin and the step was clamped to the exact
  // remaining span. Accumulating that overshoot over drawn ticks is the D-84
  // nondeterminism; the counter is diagnostic only and defaults to 0.
  std::uint64_t captureOvershootClamped = 0;
  // D-95 (S): while a capture is armed at an explicit tick the playback advances a
  // fixed number of ticks per drawn frame instead of whatever the wall clock sliced,
  // so "how many frames it took to reach the pin" stops depending on machine load
  // (D95-P1-FINDINGS section 2). 128 ticks is ~1.92 s of demo time at 66.67 tick/s:
  // at the capture speeds the gates use (8x and 32x) it keeps the frame count to a
  // 64161-tick pin to a few hundred frames, the same order as the wall clock it
  // replaces, so gate wall time does not grow. Ticks, not seconds: a seconds
  // constant would re-introduce the coupling this removes.
  constexpr std::int32_t kCaptureStepTicks = 128;
  // The director's clock while a capture is armed: advanced by exactly the ticks the
  // run advanced, never by the wall clock. update() takes an absolute clock and
  // differences it, so this accumulates; it starts at 0 for the same reason.
  double captureDirectorSeconds = 0.0;
  // T61.1 review 2, P1: set when the id view could not give every drawn body its
  // own colour. The capture still happens (the frame on disk is real), but the
  // run refuses to report success, because a merged colour decodes as one body.
  bool entityIdOverflow = false;
  // T50: load the acceptance script before the loop and say so in the trace.
  // A path that does not load is a hard refusal, not an empty script: a gate
  // whose steps silently vanished would read as "everything passed".
  if (!cameraScriptPath.empty()) {
    if (!loadCameraScript(cameraScriptPath)) {
      traceFmt("camera: accept result=fail detail=script-unreadable path=%s",
        cameraScriptPath.u8string().c_str());
      renderer.shutdown();
      g_renderer = nullptr;
      return 15;
    }
    g_cameraScriptMode = true;
    traceFmt("camera: accept result=loaded steps=%zu", g_cameraScript.size());
  }
  // F0-c: a refused create or map is a per-frame event, and the renderer has no
  // trace channel of its own -- the trace helpers belong to this file. Emitting
  // the totals here, only when they move, puts the refusal beside the frame it
  // damaged without printing a line per frame on a healthy run.
  std::size_t tracedResourceRefusals = 0;
  std::size_t tracedResourceMapRefusals = 0;
  // E9 follow-up (2026-11-14): the minimap keeps the last pose it was handed for
  // the map the demo names. A paused demo does not recompute a camera, so the
  // frame drawn after the pause has no pose of its own; the panel then refused to
  // draw and the map vanished the moment the clock stopped. Measured on
  // cp_process_f12 and cp_gullywash_f9 with --start-paused: loop n=1 published
  // state=ready shapes=14, loop n=2 published reason=no-camera-pose shapes=0, and
  // the captured frame was byte-identical to the no-flag control. The pose is
  // reused only for the same map name, so a demo change cannot put one map's
  // viewer dot on another map's floor plan.
  bool minimapPoseValid = false;
  std::string minimapPoseMap;
  float minimapPoseEyeX = 0.0f;
  float minimapPoseEyeY = 0.0f;
  float minimapPoseYaw = 0.0f;
  CaptureReadings captureReadings{writeViewModelReading, traceWorldFaces,
    traceWorldClipCapture, traceWorldHoles};
  CapturePlan capturePlan{renderer, window, captureArmed, captureRequested,
    captureSequenceFailed, captureFramePath, captureDepthPath, capturePassDepthPrefix,
    captureRangeDepthPrefix, captureRangeWindow, captureRangeSkip, captureSequenceDir,
    captureSequenceStartTick, captureSequenceCount, captureSequenceIndex, captureTick,
    entityIdOverflow, renderedFrames, entityTintWhiteInstances, entityTintFallbackInstances,
    entityTintDeferredInstances, entityTintMutation, entityBindPoseMutation,
    entityBindPoseMutationInstances, entityBodyMutationInstances, entityTintFallbackKeyCounts,
    captureReadings};
  g_perfMilestones.prepDoneMs = tf2::native::main_internal::traceNowMs();
  traceFmt("perf: prepStages entityMs=%.1f bspVpkMs=%.1f audioUiMs=%.1f gpuReloadMs=%.1f totalPrepMs=%.1f",
    stage2EntityMs, stage2BspVpkMs, stage2AudioUiMs, stage2GpuReloadMs,
    g_perfMilestones.prepDoneMs - stage2StartMs);
  struct AsyncAttachCoordinator {
    std::future<PreparedAttachPayload> worker;
    std::vector<PreparedAttachPayload> readyPayloads;
    std::string inFlightNormalized;
    bool inFlightIsCosmetic = false;
    std::string lastQueueTraceSignature;
  };
  std::vector<std::uint8_t> scratchInterpolatedPoseSlots;
  std::vector<tf2::native::EntityModelDrawInstance> scratchEntityDraws;
  std::vector<tf2::native::EntityMarker> scratchFallbackMarkers;
  std::vector<std::array<float, 16>> scratchEntityBoneMatrices;
  std::unordered_map<std::int32_t, std::pair<int, float>> scratchAttachOwnerVisibility;
  struct RankedHolder {
    std::size_t candidateIdx = 0;
    int tier = 2;
    float distSq = 0.0f;
    std::size_t entityIdx = 0;
  };
  std::vector<RankedHolder> scratchRankedHolders;
  std::unordered_set<std::string> scratchAttachSignatures;
  struct CosmeticDraw {
    std::int32_t ownerEntityIndex = -1;
    std::int32_t wearableEntityIndex = -1;
    std::string cacheKey;
    std::string modelPath;
    std::uint32_t skinFamily = 0;
    std::uint32_t familyCount = 0;
    std::uint32_t body = 0;
    std::int32_t skin = -1;
  };
  std::unordered_map<std::int32_t, std::vector<CosmeticDraw>> scratchCosmeticsByOwner;
  std::unordered_map<int, std::vector<int>> scratchCosmeticItemsByOwner;
  std::unordered_set<std::int32_t> scratchCosmeticOwnedEntities;
  std::unordered_set<std::string> scratchCosmeticSignatures;
  std::unordered_set<std::int32_t> scratchDrawnBodyEntities;
  struct RankedCosmetic {
    std::size_t rowIdx = 0;
    int tier = 2;
    float distSq = 0.0f;
    std::int32_t ownerIndex = -1;
  };
  std::vector<RankedCosmetic> scratchRankedCosmetics;
  scratchEntityDraws.reserve(96);
  scratchFallbackMarkers.reserve(32);
  scratchEntityBoneMatrices.reserve(1024);
