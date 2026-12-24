// Modularized from main.cpp: Per-frame playback tick advance, audio, dynamic brushes, chase camera & interp
    ++mainLoopIterations;
    if (demoSession.progressiveLoader
        && demoSession.progressiveLoader->pollReady(demoNetworkSummary, g_entityInterpIndex)) {
      g_entityHistoryGapCount = demoNetworkSummary.entityHistoryGapEvents
        + (demoNetworkSummary.entityHistoryHasGap && demoNetworkSummary.entityHistoryGapEvents == 0 ? 1u : 0u);
      damageEvents = hudCollectDamageEvents(demoNetworkSummary);
      cachedSceneTextValid = false;
      effectTimeline.clear();
      for (const auto& source : demoNetworkSummary.tempEntityEvents) {
        tf2::native::addFireBulletsEvent(source, effectTimeline);
        tf2::native::addExplosionEvent(source, effectTimeline);
        tf2::native::addParticleEvent(source, effectTimeline);
      }
      effectTimeline.sortByTick();
      traceFmt("perf: progressivePhase2Ready packets=%zu phase2Ms=%.1f",
        demoNetworkSummary.packetsScanned, demoSession.progressiveLoader->phase2ElapsedMs);
      demoSession.progressiveLoader.reset();
    }
    traceFmt("loop n=%llu tick=%d", static_cast<unsigned long long>(mainLoopIterations),
      static_cast<int>(g_playback.tick));
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
      if (message.message == WM_QUIT) { running = false; break; }
      TranslateMessage(&message);
      DispatchMessageW(&message);
    }
    if (!running) break;
    if (interactivePacing && !g_timelineReview.active() && window && IsIconic(window)) {
      if (!minimizedAudioStopped && !g_playback.paused) {
        tf2::native::AudioPlayer::stopAllRealTimeVoices();
        soundScheduler.stop();
        minimizedAudioStopped = true;
      }
      QueryPerformanceCounter(&lastLoopSample);
      lastFrame = lastLoopSample;
      MsgWaitForMultipleObjects(0, nullptr, FALSE, 50, QS_ALLINPUT);
      continue;
    }
    if (minimizedAudioStopped) {
      minimizedAudioStopped = false;
      if (!g_playback.paused) soundScheduler.reset(g_playback.tick);
    }

    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    const double rawLoopSeconds = static_cast<double>(now.QuadPart - lastLoopSample.QuadPart)
      / static_cast<double>(frequency.QuadPart);
    // Review and scripted paths retain their per-loop wall clock.
    const double loopSeconds = std::clamp(rawLoopSeconds, 0.0, 0.25);
    lastLoopSample = now;
    auto pacingNowMs = [&]() -> double {
      if (!framePacingMonitor.enabled()) return 0.0;
      LARGE_INTEGER t{};
      QueryPerformanceCounter(&t);
      return static_cast<double>(t.QuadPart) * 1000.0 / static_cast<double>(frequency.QuadPart);
    };
    const double sm5LoopStartMs = pacingNowMs();
    double sm5PreSceneMs = 0.0, sm5SnapInterpMs = 0.0, sm5BuildInstMs = 0.0, sm5AttachMs = 0.0;
      double sm5DynBrushMs = 0.0, sm5PlayerAnimMs = 0.0, sm5StaticPropMs = 0.0;
    double sm5AnimDrawsMs = 0.0, sm5UploadVmFxMs = 0.0, sm5PostSceneMs = 0.0;
    const double measuredElapsed = static_cast<double>(now.QuadPart - lastFrame.QuadPart)
      / static_cast<double>(frequency.QuadPart);
    // T66: a monotonic WALL clock for the relay handover. Deliberately not derived
    // from the demo tick and not frozen with the playback: the task requires the
    // 0.3 s handover to keep running while the demo is paused, and passing this
    // number is what makes that assertable without a human watching the title.
    const double wallSeconds = static_cast<double>(now.QuadPart) / static_cast<double>(frequency.QuadPart);
    // Do not fast-forward a long interval after a debugger break, resize, or
    // temporary OS stall. The next frame resumes at the current playback rate.
    const double elapsed = std::clamp(measuredElapsed, 0.0, 0.25);
    const bool precisePlaybackPacing = interactivePacing && g_playback.enabled && !g_playback.paused;
    const bool lowMemoryPacing = renderer.settings().preset == tf2::native::QualityPreset::LowMemory;
    if (precisePlaybackPacing && !lowMemoryPacing && wallSeconds >= displayCheckAt) {
      const double hz = renderer.displayRefreshHz();
      const double frameSeconds = hz > 0.0 ? 1.0 / hz : kTargetFrameSeconds;
      if (displayCheckAt == 0.0 || frameSeconds != displayFrameSeconds) {
        traceFmt("perf: framePacing displayHz=%.3f targetMs=%.3f vsync=%d", hz,
          frameSeconds * 1000.0, renderer.settings().vsync ? 1 : 0);
      }
      displayFrameSeconds = frameSeconds;
      displayCheckAt = wallSeconds + 1.0;
    }
    const double targetFrameSeconds = lowMemoryPacing
      ? (interactivePlayback ? 1.0 / 60.0 : 1.0 / 30.0)
      : (precisePlaybackPacing ? displayFrameSeconds : kTargetFrameSeconds);
    if (measuredElapsed > 0.25) tickAccumulator = 0.0;
    // A5 (section 9.2, 逐条复查): the review runs on wall time and the tick the ledger
    // reports -- NOT inside the "playing" branch below, because half of the review's phases
    // are parked (the countdown and the one-second hold). Its commands go through
    // applyPlaybackRequest like any key press, so the ledger never sees a cursor move it did
    // not order.
    if (g_timelineReview.active()) {
      g_timelineReview.update(loopSeconds, g_playback.tick + g_timelineReviewOffset);
    }
    for (const tf2::native::TimelineReviewCommand& reviewCommand : g_timelineReview.takeCommands()) {
      tf2::native::PlaybackRequest reviewRequest;
      reviewRequest.source = "review";
      reviewRequest.fromKeyboard = false;
      reviewRequest.textFieldFocused = g_textFieldFocused;
      switch (reviewCommand.kind) {
        case tf2::native::TimelineReviewCommand::Kind::Seek:
          reviewRequest.kind = tf2::native::PlaybackRequestKind::Scrub;
          reviewRequest.tick = reviewCommand.tick - g_timelineReviewOffset;
          break;
        case tf2::native::TimelineReviewCommand::Kind::Speed:
          reviewRequest.kind = tf2::native::PlaybackRequestKind::SetSpeed;
          reviewRequest.speed = reviewCommand.speed;
          break;
        case tf2::native::TimelineReviewCommand::Kind::Pause:
        default:
          reviewRequest.kind = tf2::native::PlaybackRequestKind::SetPaused;
          reviewRequest.paused = reviewCommand.paused;
          break;
      }
      applyPlaybackRequest(reviewRequest);
    }
    tf2::native::main_internal::hudSetTimelineReviewView(g_timelineReview.view());
    // AUD-03: the scheduler's master gain follows the settings once per frame,
    // paused or not -- a run that pauses, mutes and resumes must land on the new
    // value instead of the one it started with. Printed only when it moves, so a
    // steady-state run does not pay one trace line per frame.
    if (g_nativeUi) {
      constexpr float kPlaybackGainMinus20Db = 0.1f;
      const float masterVolume = g_nativeUi->muted() ? 0.0f
        : g_nativeUi->volume() * kPlaybackGainMinus20Db;
      if (masterVolume != soundScheduler.masterVolume()) {
        soundScheduler.setMasterVolume(masterVolume);
        traceFmt("audio: master applied volume=%.2f muted=%d",
            static_cast<double>(masterVolume), g_nativeUi->muted() ? 1 : 0);
      }
    }
    const bool pauseChanged = g_playback.paused != lastPaused;
    if (pauseChanged) {
      if (g_playback.paused) {
        tf2::native::AudioPlayer::stopAllRealTimeVoices();
        soundScheduler.stop();
        for (auto& player : hitFeedbackPlayers) player.stop();
      }
      else soundScheduler.reset(g_playback.tick);
      lastPaused = g_playback.paused;
    }
    // D-95 (S): the ticks this drawn frame actually moved the cursor by (0 when it
    // moved none). The frame-layer director reads this instead of the wall clock
    // while a capture is armed; every other path keeps reading wallSeconds.
    std::int32_t playbackAdvancedTicks = 0;
    if (g_playback.enabled && !g_playback.paused) {
      const bool directionChanged = g_playback.reverse != lastReverse;
      if (directionChanged) {
        tickAccumulator = 0.0;
        lastReverse = g_playback.reverse;
        soundScheduler.reset(g_playback.tick);
      }
      // T70: the ledger owns the accumulator and the per-tick loop; the loop
      // only supplies elapsed wall time. Adopt any transport fields a path
      // outside request() changed (defensive), then let advance() move the
      // cursor. The --capture-tick pin is a product constraint the ledger does
      // not know about, so it is applied here and reported back.
      g_playbackControl.noteExternalCursor(g_playback.tick);
      g_playbackControl.syncTransport(g_playback.paused, g_playback.reverse, g_playback.speed);
      tf2::native::AudioPlayer::setRealTimePlaybackSpeed(g_playback.speed);
      // D-95 (S): armed at an explicit tick, advance exactly the ticks this frame is
      // allowed to take and derive the elapsed time from them, so the same argv
      // reaches the pin after the same number of frames on any machine. The value is
      // a duration computed from the tick quantum: step / (tickRate * speed).
      double advanceElapsed = loopSeconds;
      const bool smoothInteractivePlayback = interactivePacing && !captureArmed;
      const bool frameDue = elapsed >= targetFrameSeconds;
      const bool seekPending = smoothInteractivePlayback && g_playbackControl.needsSceneResolve();
      const bool tracePacing = smoothInteractivePlayback && frameDue && !seekPending
        && tf2::native::main_internal::traceActive();
      const double tickBeforeAdvance = tracePacing ? g_playbackControl.fractionalTick() : 0.0;
      if (smoothInteractivePlayback) {
        const bool transportChanged = pauseChanged || directionChanged || seekPending
          || g_playback.speed != lastPlaybackClockSpeed;
        if (transportChanged) playbackFrameClock.reset();
        lastPlaybackClockSpeed = g_playback.speed;
        advanceElapsed = playbackFrameClock.advance(transportChanged ? 0.0 : rawLoopSeconds, frameDue);
      }
      if (captureArmed && captureTick >= 0) {
        const std::int32_t remainingTicks =
          static_cast<std::int32_t>(captureTick) - g_playback.tick;
        const std::int32_t captureStep = remainingTicks > 0
          ? std::min<std::int32_t>(remainingTicks, kCaptureStepTicks) : 0;
        const double captureTickRate = g_playbackControl.view().tickRate;
        advanceElapsed = (captureStep > 0 && captureTickRate > 0.0 && g_playback.speed > 0.0)
          ? static_cast<double>(captureStep) / (captureTickRate * g_playback.speed) : 0.0;
      }
      const std::int32_t advanced = g_playbackControl.advance(advanceElapsed);
      if (tracePacing) {
        traceFmt("perf: playbackPacing frameMs=%.4f advanceMs=%.4f tickDelta=%.6f speed=%.3f",
          measuredElapsed * 1000.0, advanceElapsed * 1000.0,
          g_playbackControl.fractionalTick() - tickBeforeAdvance, g_playback.speed);
      }
      if (advanced != 0) {
        std::int32_t step = advanced;
        // D84-4: while a capture is armed at an explicit tick, cap a single
        // advance() to the ticks that actually remain before the pin. advance()
        // is driven by wall-clock elapsed time (demo tick cadence ~66.7 Hz vs
        // the drawn-frame cadence), so one busy frame can request more ticks
        // than remain; carrying that overshoot forward across drawn frames is
        // the D-84 nondeterminism. Clamp here so the capture frame lands on
        // captureTick by construction, and note the clamped cursor back to the
        // ledger so its internal tick does not stay ahead of g_playback.tick.
        if (captureArmed && captureTick >= 0 && step > 0) {
          const std::int32_t remaining = static_cast<std::int32_t>(captureTick) - g_playback.tick;
          if (remaining >= 0 && step > remaining) {
            step = remaining;
            ++captureOvershootClamped;
          }
        }
        // D-95 (S): the ticks this frame moved, and the director clock that follows
        // them instead of the wall clock.
        playbackAdvancedTicks = step;
        if (captureArmed && captureTick >= 0) {
          captureDirectorSeconds += static_cast<double>(playbackAdvancedTicks)
            / tf2::native::SpectateDirector::kTickRate;
        }
        g_playback.tick += step;
        if (step != advanced) {
          g_playbackControl.noteExternalCursor(g_playback.tick);
          g_playbackControl.resetAccumulator();
        }
        tickAccumulator = 0.0;
        // T27: `--capture-tick N` means "the frame drawn AT tick N", not "the
        // first frame drawn at or after N". Those differ whenever a drawn
        // frame spans more than one tick: the draw cadence is wall clock
        // (~8.3 ms target) while the tick cadence is the demo's `tickRate`
        // (~66.7 Hz), and both read the same `elapsed`, so a loaded machine
        // draws every tenth tick and a capture armed at N lands at N+10.
        // Holding the cursor at N until that draw happens makes the captured
        // tick exact by construction rather than by retrying, which is what
        // a pinned pixel diff needs. The hold lasts one frame: the draw that
        // satisfies it disarms the capture and the next iteration resumes.
        if (captureArmed && captureTick >= 0 && g_playback.tick > captureTick) {
          g_playback.tick = static_cast<std::int32_t>(captureTick);
          g_playbackControl.noteExternalCursor(g_playback.tick);
          g_playbackControl.resetAccumulator();
        }
        if (g_playback.abLoopEnabled && !g_playback.reverse
            && g_playback.abLoopStartTick >= 0
            && g_playback.abLoopEndTick > g_playback.abLoopStartTick
            && g_playback.tick >= g_playback.abLoopEndTick) {
          g_playback.tick = g_playback.abLoopStartTick;
          g_playbackControl.noteExternalCursor(g_playback.tick);
          g_playbackControl.resetAccumulator();
          tf2::native::AudioPlayer::stopAllRealTimeVoices();
          soundScheduler.reset(g_playback.tick);
        }
      }
      if (!g_playback.reverse) {
        // T93-C (T85 defect C): a seek is a discontinuity in EITHER direction.
        // The backward half already reset (below); the forward half did not, so a
        // jump from t1 to t2 > t1 handed forEachRange(t1+1, t2) to ONE advance()
        // call and every event of the skipped span resolved and "played" in a
        // single frame -- measured at 0.24-0.53 events per skipped tick dumped at
        // once, i.e. 702 and 2290 events on two real runs, against ~2 events per
        // drawn frame on the normal path. reset() lands the seek where the
        // backward path already lands: at the target tick, with the range it
        // already consumed unreplayable. The ledger's seek counter is the
        // trigger, so a fast playback advance is not mistaken for a seek.
        const std::uint64_t seekRequests = g_playbackControl.readings().seeks;
        const bool sought = seekRequests != lastAudioSeeks;
        if (sought) {
          lastAudioSeeks = seekRequests;
          for (auto& player : hitFeedbackPlayers) player.stop();
          if (g_playback.tick != soundScheduler.lastTick()) {
            traceFmt("audio: seek reset from=%d to=%d",
              static_cast<int>(soundScheduler.lastTick()),
              static_cast<int>(g_playback.tick));
            soundScheduler.reset(g_playback.tick);
          }
        } else if (g_playback.tick < lastAudioTick) {
          soundScheduler.reset(g_playback.tick);
        }
        // T73: the scheduler mixes in map units, but observerFocusWorld returns
        // the normalized focus-box point (native_renderer_camera.cpp: world->box
        // in setObserverFocusWorld, the raw box triple here). Feeding it to
        // setListenerPosition put the ear at box coordinates: the N21(a) audit
        // measured a constant (-0.6,-0.3,0.4) listener while the camera eye moved
        // through the map, and 260/500 events were culled as inaudible, 51 of
        // them within 500 u.
        //
        // The map point also has to be the eye the frame RENDERS from, and that
        // is g_scenePovEye.eye -- the value the "scene: camera" line prints at
        // 12662. The renderer's focus is merely an input to the camera decision
        // made later in this iteration (12632), so reading it here measured one
        // frame behind in the best case and a frozen point for 600+ ticks in the
        // capture the N21(a2) run took. Prefer the resolved POV eye, fall back to
        // the renderer's map-space camera eye (orbit or debug camera), and when
        // neither exists tell the scheduler (non-finite listener = no
        // attenuation) instead of swallowing events against a stale point.
        float listenerX = 0.0f, listenerY = 0.0f, listenerZ = 0.25f;
        float listenerYaw = std::numeric_limits<float>::quiet_NaN();
        const char* listenerSource = "none";
        bool listenerValid = false;
        if (g_cameraDemoViewUsable && !g_debugCamera && !chaseCameraActive()
            && g_cameraMode.mode() == tf2::native::CameraMode::FirstPerson
            && g_scenePovEye.hasOrigin && std::isfinite(g_scenePovEye.eye[0])
            && std::isfinite(g_scenePovEye.eye[1]) && std::isfinite(g_scenePovEye.eye[2])) {
          listenerX = g_scenePovEye.eye[0];
          listenerY = g_scenePovEye.eye[1];
          listenerZ = g_scenePovEye.eye[2];
          listenerYaw = g_workspaceDemoAngles[1];
          listenerSource = "pov";
          listenerValid = true;
        } else {
          float eye[3]{};
          float pitch = 0.0f;
          if (renderer.cameraPoseMapWorld(eye, pitch, listenerYaw)) {
            listenerX = eye[0];
            listenerY = eye[1];
            listenerZ = eye[2];
            listenerSource = "camera";
            listenerValid = true;
          }
        }
        if (listenerValid) {
          soundScheduler.setListenerPose(listenerX, listenerY, listenerZ, listenerYaw);
        } else {
          const float noListener = std::numeric_limits<float>::quiet_NaN();
          soundScheduler.setListenerPosition(noListener, noListener, noListener);
        }
        if (g_playback.tick % 64 == 0) {
          traceFmt("audio: listener tick=%d valid=%d src=%s model=%s pos=(%.2f,%.2f,%.2f)",
            static_cast<int>(g_playback.tick), listenerValid ? 1 : 0, listenerSource,
            audioSpatialReference ? "reference" : "linear",
            listenerX, listenerY, listenerZ);
        }
        soundScheduler.advance(soundTimeline, g_playback.tick);
        const bool pane1 = g_paneSplit && g_activePane == 1u;
        const auto mode = pane1 ? g_pane1CameraMode.mode() : g_cameraMode.mode();
        if (sought) tf2::native::AudioPlayer::stopAllRealTimeVoices();
        if (!sought && !g_playback.paused && lastAudioTick >= 0 && g_playback.tick > lastAudioTick
            && (mode == tf2::native::CameraMode::FirstPerson || mode == tf2::native::CameraMode::ThirdPerson)
            && !povFeedbackEvents.empty()
            && firstPacketTick >= 0 && soundScheduler.masterVolume() > 0.0f) {
          const auto target = pane1 ? g_pane1Director.targetIndex()
            : g_cameraDemoViewUsable && g_scenePovEye.offsetApplied
              ? static_cast<std::int32_t>(g_scenePovEye.entityIndex) : g_spectateDirector.targetIndex();
          const auto observer = std::find_if(g_workspacePlayerRows.begin(), g_workspacePlayerRows.end(),
            [target](const auto& row) { return row.entity == target && row.userId > 0; });
          if (observer != g_workspacePlayerRows.end()
              && (observer->team == 2 || observer->team == 3)) {
            const auto begin = std::upper_bound(povFeedbackEvents.begin(), povFeedbackEvents.end(),
              firstPacketTick + lastAudioTick, [](int tick, const auto& event) { return tick < event.tick; });
            std::unordered_map<std::int32_t, int> teamByUid;
            teamByUid.reserve(g_workspacePlayerRows.size());
            for (const auto& row : g_workspacePlayerRows) {
              if (row.userId > 0) teamByUid[row.userId] = row.team;
            }
            bool cues[2]{};
            int maxHitDamage = 0;
            bool anyCritHit = false;
            for (auto it = begin; it != povFeedbackEvents.end() && it->tick <= firstPacketTick + g_playback.tick; ++it) {
              if (it->attacker != observer->userId) continue;
              const auto vIt = teamByUid.find(it->victim);
              if (vIt == teamByUid.end() || vIt->second + observer->team != 5
                  || vIt->second == observer->team) continue;
              cues[it->kill ? 1 : 0] = true;
              if (!it->kill) {
                if (it->damage > maxHitDamage) maxHitDamage = it->damage;
                if (it->crit) anyCritHit = true;
              }
            }
            const float baseVolume = soundScheduler.masterVolume() * tf2::native::hitFeedbackVolume() / 100.0f;
            for (int cue = 0; cue < 2; ++cue) {
              if (!cues[cue] || baseVolume <= 0.0f || !hitFeedbackSounds[cue].valid) continue;
              float cueScale = 1.0f;
              if (cue == 0) {
                const float dmgNorm = std::clamp(static_cast<float>(maxHitDamage) / 120.0f, 0.0f, 1.0f);
                cueScale = (0.82f + 0.25f * dmgNorm) * (anyCritHit ? 1.12f : 1.0f);
              }
              const float volume = std::clamp(baseVolume * cueScale, 0.0f, 1.0f);
              const bool played = hitFeedbackPlayers[cue].play(hitFeedbackSounds[cue], volume);
              traceFmt("audio: pov-feedback tick=%d target=%d cue=%s played=%d",
                g_playback.tick, target, cue == 1 ? "kill" : "hit", played ? 1 : 0);
            }
          }
        }
        // One line per tick the playback cursor actually moves. This is the
        // reading that separates "the scheduler advanced and found nothing" from
        // "the scheduler never advanced": the summary counters alone cannot tell
        // them apart, because both end with a small eventsSeen.
        if (g_playback.tick != lastAudioTick) {
          const auto& advanceStats = soundScheduler.stats();
          traceFmt("audio: advance tick=%d cursor=%d seen=%zu played=%zu skippedVoice=%zu"
            " missing=%zu dup=%zu inaudible=%zu skippedDisabled=%zu",
            static_cast<int>(g_playback.tick), static_cast<int>(soundScheduler.lastTick()),
            advanceStats.eventsSeen, advanceStats.eventsPlayed, advanceStats.eventsSkippedVoice,
            advanceStats.eventsMissingResource, advanceStats.duplicateTicks,
            advanceStats.eventsInaudible, advanceStats.eventsSkippedDisabled);
        }
        hudAudioPlayed = soundScheduler.stats().eventsPlayed;
        hudAudioMissing = soundScheduler.stats().eventsMissingResource;
        lastAudioTick = g_playback.tick;
      }
    } else if (pauseChanged) {
      playbackFrameClock.reset();
    }
    // T50: the demo clock, read every iteration. This is the single place the
    // loop tells the director what it did; noteDemoTick counts a paused frame
    // whose tick moved as a violation, which is what makes "pause freezes the
    // tick" a reading rather than a claim about the code above. It runs whether
    // or not the tick moved, because "frozen" is only meaningful per frame.
    g_cameraDirector.setPaused(g_playback.paused);
    g_cameraDirector.noteDemoTick(g_playback.paused, g_playback.tick);
    // T70: the request this frame's scene resolve belongs to, captured before
    // the block so a landing cannot be attributed to a later request.
    const std::int32_t sceneRequestId = g_playbackControl.pendingRequestId();
    // T79: the camera pose this frame is drawn with is published AFTER the relay
    // has had its say, not at the decision site. On a SourceTV recording the
    // decision site has no demo eye to follow, so it printed src=held eye=0,0,0
    // while the relay below stood the camera in the followed player's eye and the
    // frame was drawn from there: the trace named a lens the capture was not
    // taken with, which is the defect T84 fixed for --debug-camera and this block
    // extends to the relay. These locals carry the pose from whichever site last
    // applied it; nothing after the print moves the camera.
    bool cameraTraceReady = false;
    const char* cameraTraceMode = tf2::native::cameraModeName(g_cameraMode.mode());
    bool cameraTraceHasTarget = false;
    bool cameraTraceDeferred = false;
    float cameraTraceEye[3] = {0.0f, 0.0f, 0.0f};
    float cameraTracePitch = 0.0f;
    float cameraTraceYaw = 0.0f;
    const char* cameraTraceSource = "held";
    // T93-B (T85 defect B): a camera MODE is a frame-level fact, not a tick-level
    // one. The scene block below is gated on the demo clock, so `freefly on` while
    // paused set the mode variable and drew nothing: the step reported
    // result=ok detail=on, every drawn frame stayed first-person and
    // freeFlySteps never left 0 -- a green reading on a no-op. Applying a pending
    // mode change HERE, every frame and outside the tick guard, is what makes the
    // mode reach the renderer on the frame it is requested; the line is the
    // reading that says so. Guarded on a real change, so a steady mode costs
    // nothing and a normal run never prints it (modeApplies=0 in the summary).
    if (g_renderer) {
      // GATE-T62-2 R1: chase is a FreeLook-class lens (the camera is no longer
      // in the eye), so the mode the renderer is told about is free-look; the
      // pose itself is applied like --debug-camera's, at the write sites.
      const tf2::native::CameraMode pendingCameraMode =
        (g_debugCamera || chaseCameraActive())
        ? tf2::native::CameraMode::FreeLook : g_cameraMode.mode();
      if (pendingCameraMode != g_frameAppliedCameraMode) {
        if (g_workspaceCameraEnabled && pendingCameraMode == tf2::native::CameraMode::FreeLook) {
          g_workspaceFreeCamera.valid = renderer.cameraPoseMapWorld(g_workspaceFreeCamera.eye,
            g_workspaceFreeCamera.pitch, g_workspaceFreeCamera.yaw);
        }
        if (g_workspaceCameraEnabled) {
          lastSceneTick = -1;
          g_chaseCameraState = {};
          g_chaseCameraHasPose = false;
          lastWorkspaceChaseTick = -1;
          lastWorkspaceChaseTarget = -1;
          workspaceChaseYawValid = false;
          g_workspaceChaseYawOffset = 0.0f;
          g_workspaceChasePitch = 0.0f;
          if (g_workspaceFreeDrag && g_freeCamLock.dragPane == 0u) {
            g_workspaceFreeDrag = false;
            if (GetCapture() == window) ReleaseCapture();
          }
        }
        // Same transition rule as the tick-side block: entering any mode other
        // than first-person drops the demo view, which is the only thing that
        // makes the orbit pose the drawn lens.
        if (pendingCameraMode != tf2::native::CameraMode::FirstPerson
            && !g_debugCamera && !chaseCameraActive()) {
          // Chase owns the demo view while it is on; clearing it here would
          // drop one frame back to the orbit camera between two chase poses.
          g_renderer->clearObserverDemoView();
        }
        g_frameAppliedCameraMode = pendingCameraMode;
        ++g_cameraModeApplies;
        traceFmt("camera: mode applied=%s tick=%d paused=%d",
          tf2::native::cameraModeName(pendingCameraMode),
          static_cast<int>(g_playback.tick), g_playback.paused ? 1 : 0);
      }
    }
    if (g_renderer && g_freeCamPath.playing() && g_cameraMode.mode() == tf2::native::CameraMode::FreeLook) {
      float cpEye[3]{}, cpPitch = 0.0f, cpYaw = 0.0f;
      if (g_freeCamPath.evaluate(g_playbackControl.fractionalTick(), cpEye, cpPitch, cpYaw)) {
        g_workspaceFreeCamera.eye[0] = cpEye[0];
        g_workspaceFreeCamera.eye[1] = cpEye[1];
        g_workspaceFreeCamera.eye[2] = cpEye[2];
        g_workspaceFreeCamera.pitch = cpPitch;
        g_workspaceFreeCamera.yaw = cpYaw;
        g_workspaceFreeCamera.valid = true;
        g_renderer->setObserverDemoViewWorld(cpEye[0], cpEye[1], cpEye[2], cpPitch, cpYaw);
      }
    }
    // U4 step 3: pane 1's mode latch, applied on the frame the mode is requested
    // for the same reason as pane 0's above -- a mode set while paused must still
    // reach the renderer. Leaving first person releases the pane's demo eye here
    // too, so the orbit never fights a stale eye for a frame.
    if (g_paneSplit && g_renderer) {
      const tf2::native::CameraMode pendingPane1Mode = g_pane1CameraMode.mode();
      if (pendingPane1Mode != g_pane1ModeApplied) {
        if (pendingPane1Mode != tf2::native::CameraMode::FreeLook) {
          // §17.4: pane 1's free camera belongs to free-look. Leaving the mode
          // drops the pose (and any drag it was in), so the next entry starts
          // from the workspace view again instead of resurrecting a stale eye.
          if (g_workspaceFreeDrag && g_freeCamLock.dragPane == 1u) {
            g_workspaceFreeDrag = false;
            if (GetCapture() == window) ReleaseCapture();
          }
          g_pane1FreeCamera = WorkspaceCameraPose{};
        }
        if (pendingPane1Mode != tf2::native::CameraMode::FirstPerson) {
          g_renderer->clearPaneCameraDemoView(1u);
        }
        g_pane1ModeApplied = pendingPane1Mode;
        ++g_pane1ModeApplies;
        traceFmt("camera: mode applied=%s pane=1 tick=%d paused=%d",
          tf2::native::cameraModeName(pendingPane1Mode),
          static_cast<int>(g_playback.tick), g_playback.paused ? 1 : 0);
      }
    }
    if (!g_renderer && g_playbackControl.needsSceneResolve()) {
      // No renderer means no scene query will ever run; the landing must say so
      // instead of leaving the pending request to block advance() forever.
      g_playbackControl.noteSceneUnavailable(sceneRequestId,
        tf2::native::FrameStatus::NoRenderer);
    }
    // The low-memory workspace can advance transport while waiting to draw.
    // Resolve and skin only the tick that can actually be presented.
    const bool deferWorkspaceScene = interactivePlayback && elapsed < targetFrameSeconds;
    bool attachLoadReady = false;
    if (!deferWorkspaceScene && asyncAttach.worker.valid()
        && asyncAttach.worker.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
      try {
        asyncAttach.readyPayloads.push_back(asyncAttach.worker.get());
      } catch (const std::exception& attachError) {
        PreparedAttachPayload failedPayload;
        failedPayload.modelPath = asyncAttach.inFlightNormalized;
        failedPayload.normalizedPath = asyncAttach.inFlightNormalized;
        failedPayload.isCosmetic = asyncAttach.inFlightIsCosmetic;
        failedPayload.stage = asyncAttach.inFlightIsCosmetic ? "cosmetic" : "attach";
        failedPayload.failStage = "async";
        failedPayload.failReason = attachError.what();
        asyncAttach.readyPayloads.push_back(std::move(failedPayload));
      }
      asyncAttach.inFlightNormalized.clear();
      attachLoadReady = true;
    }
    const bool viewModelLoadReady = !deferWorkspaceScene && viewModelRequestCache.collectReady()
      && (viewModelCompanion.loading || viewModelWeaponBody.loading);
    const bool outlineChanged = g_overlayToggle.enabled() != lastSceneOutline;
    const bool damageModeChanged = g_stackDamageNumbers != lastSceneDamageMode
      || lastSceneDamageNumbers != persistent.render.showDamageNumbers;
    const bool trajectoryChanged = lastSceneProjectileTrajectory != persistent.render.projectileTrajectory
      || lastSceneBulletTracer != persistent.render.bulletTracer;
    const bool observerChanged = g_workspaceCameraEnabled
      && (g_spectateDirector.targetIndex() != lastSceneDirectorTarget
        || lastSceneFollowOverride != g_workspaceFollowOverride);
    const bool interpolatePlaybackFrame = !g_playback.paused
      && ((cameraInterp && g_cameraDemoViewUsable && g_scenePovEye.offsetApplied)
          || (interactivePlayback && g_entityInterpLimits.enabled));
    const bool pendingTexWork = !deferWorkspaceScene && !pendingAttachTextures.empty();
    const bool freeCamPropClusterChanged = g_playback.enabled && displayMap.staticPropsAvailable
      && (g_cameraMode.mode() == tf2::native::CameraMode::FreeLook
          || (g_paneSplit && g_pane1CameraMode.mode() == tf2::native::CameraMode::FreeLook))
      && g_workspaceFreeCamera.valid
      && tf2::native::BspParser::clusterAt(displayMap,
           g_workspaceFreeCamera.eye[0], g_workspaceFreeCamera.eye[1],
           g_workspaceFreeCamera.eye[2]) != lastStaticPropEyeCluster;
    if (g_renderer && g_playback.enabled
        && (interpolatePlaybackFrame || g_playback.tick != lastSceneTick
          || outlineChanged || damageModeChanged
          || trajectoryChanged || observerChanged || viewModelLoadReady || attachLoadReady
          || pendingTexWork || freeCamPropClusterChanged)
        && !deferWorkspaceScene) {
      const double sm5T0 = pacingNowMs();
      sm5PreSceneMs = sm5T0 - sm5LoopStartMs;
      g_perfScene.active = tf2::native::main_internal::traceActive() || framePacingMonitor.enabled();
      g_perfScene.reset();
      renderer.resetFrameUploadTiming();
      pendingSceneAttach.clear();
      WorkspaceCameraPose previousWorkspacePose;
      if (g_workspaceCameraEnabled && lastSceneTick >= 0 && g_playback.tick != lastSceneTick) {
        previousWorkspacePose.valid = renderer.cameraPoseMapWorld(previousWorkspacePose.eye,
          previousWorkspacePose.pitch, previousWorkspacePose.yaw);
      }
      lastSceneDirectorTarget = g_spectateDirector.targetIndex();
      lastSceneFollowOverride = g_workspaceFollowOverride;
      lastSceneOutline = g_overlayToggle.enabled();
      lastSceneDamageMode = g_stackDamageNumbers;
      lastSceneDamageNumbers = persistent.render.showDamageNumbers;
      lastSceneProjectileTrajectory = persistent.render.projectileTrajectory;
      lastSceneBulletTracer = persistent.render.bulletTracer;
      // T63-F1: the entry-tick space and the server-tick space are separate.
      // View samples are entry ticks; entity history, effects and projectiles
      // are server ticks. `sceneTick` stays the SERVER tick because the existing
      // gates read it from "scene: begin" with a greedy sed; the entry tick is
      // published on its own "scene: clock" line.
      const std::int32_t sceneEntryTick = firstPacketTick >= 0
        ? firstPacketTick + g_playback.tick : -1;
      // The table is indexed by PLAYBACK tick, not by entry tick: row r holds
      // the packet whose entry tick is (firstDataEntryTick + r). Indexing it
      // with sceneEntryTick read one row late (snakewater printed 10321 where
      // the table's row 0 is 10320), and on a recording whose first data entry
      // is 0 it reads one row early.
      const std::int32_t sceneRow = firstPacketTick >= 0 ? g_playback.tick : -1;
      std::int32_t sceneTick = -1;
      bool sceneTickKnown = false;
      const char* sceneClockReason = "";
      if (sceneEntryTick < 0) {
        sceneClockReason = "no-data-packets";
      } else if (static_cast<std::size_t>(sceneRow)
                 >= demoNetworkSummary.packetServerTicks.size()) {
        sceneClockReason = "entry-tick-out-of-range";
      } else if (demoNetworkSummary.packetServerTickKnown[sceneRow] == 0) {
        sceneClockReason = "server-tick-unknown";
      } else {
        sceneTick = demoNetworkSummary.packetServerTicks[sceneRow];
        sceneTickKnown = true;
      }
      // "scene: begin" keeps its numeric shape for the gates that read it with
      // a greedy sed; sceneTick is -1 only when the tick is unknown and no gate
      // treats that -1 as a tick (outline-check.sh:878-879 prints it in a
      // failure message only). "scene: clock" carries the reason by name.
      traceFmt("scene: begin tick=%d sceneTick=%d", static_cast<int>(g_playback.tick),
        static_cast<int>(sceneTick));
      if (sceneTickKnown) {
        traceFmt("scene: clock tick=%d entryTick=%d serverTick=%d serverTickKnown=1",
          static_cast<int>(g_playback.tick), static_cast<int>(sceneEntryTick),
          static_cast<int>(sceneTick));
      } else {
        traceFmt("scene: clock tick=%d entryTick=%d serverTick=-1 serverTickKnown=0 reason=%s",
          static_cast<int>(g_playback.tick), static_cast<int>(sceneEntryTick), sceneClockReason);
      }
      // N12-C / Q5: the query below writes a tick only on the two branches that
      // actually resolve a snapshot (Available, Checkpoint); Gap, NoHistory and
      // TickBeforeHistory leave the out-parameter untouched. Seeding it with
      // sceneTick therefore made "no snapshot" indistinguishable from "the
      // snapshot is exactly this tick": stale read 0, and the publish below
      // claimed a resolved tick for a snapshot that was never resolved. Start
      // unknown and let the status decide.
      std::int32_t resolvedSceneTick = -1;
      tf2::native::EntityReplayChanges replayChanges;
      replayChanges.prefetchedFields = &entityFieldCache;
      if (sceneTickKnown) {
        const double snapStartMs = g_perfScene.active ? tf2::native::main_internal::traceNowMs() : 0.0;
        entitySnapshotStatus = sceneSnapshot.read(demoNetworkSummary, sceneTick, &resolvedSceneTick,
          &sceneDormantByIndex, interactivePacing ? &replayChanges : nullptr);
        if (g_perfScene.active) {
          g_perfScene.snapshotMs += tf2::native::main_internal::traceNowMs() - snapStartMs;
          if (sceneSnapshot.usedPrefetchedArchive()) {
            traceFmt("perf: snapshot-prefetch-hit tick=%d ms=%.3f", sceneTick, g_perfScene.snapshotMs);
          }
        }
        if (interactivePacing && renderer.settings().preset != tf2::native::QualityPreset::LowMemory
            && !g_playback.paused && !g_playback.reverse && sceneRequestId == 0
            && sceneSnapshot.prefetchNextArchive(demoNetworkSummary, sceneTick)
            && g_perfScene.active) {
          traceFmt("perf: snapshot-prefetch-queued tick=%d", sceneTick);
        }
        // Staleness is defined only when a tick was resolved. With the -1 seed,
        // the old expression would read sceneTick + 1 here -- a value that looks
        // like a measurement and is an artifact of the sentinel.
        entitySnapshotStaleness = resolvedSceneTick >= 0 ? sceneTick - resolvedSceneTick : -1;
      } else {
        // A packet before the first svc_NetTick has no server tick. Querying it
        // would quietly use an entry tick as a server tick, which is the defect;
        // report the unknown instead of guessing one.
        sceneSnapshot.clear();
        entitySnapshotStatus = tf2::native::EntitySnapshotQueryStatus::NoHistory;
        entitySnapshotStaleness = -1;
        traceFmt("scene: snapshot skipped reason=server-tick-unknown");
      }
      traceFmt("scene: snapshot status=%d stale=%d states=%zu",
        static_cast<int>(entitySnapshotStatus), static_cast<int>(entitySnapshotStaleness),
        currentEntityStates.size());
      // N12-B: the relay reads its offset out of exactly this snapshot, so the
      // age it prints must be measured against exactly this tick, not against
      // whatever the playback clock says by the time the relay runs.
      //
      // N12-C / Q5: publish only a tick a query actually produced. After Gap /
      // NoHistory / TickBeforeHistory the states in hand are the previous query's
      // survivors and no tick describes them, so publishing sceneTick made the
      // relay's age arithmetic look current on a snapshot that was stale or
      // absent. -1 is the value every reader already treats as unknown: the relay
      // gate at :779 requires >= 0 and the POV eye gate at :10273 does too, and
      // snapshotDrawable (:10390) already reads the status rather than this tick.
      const bool sceneTickResolved =
          entitySnapshotStatus == tf2::native::EntitySnapshotQueryStatus::Available
          || entitySnapshotStatus == tf2::native::EntitySnapshotQueryStatus::Checkpoint;
      g_sceneResolvedServerTick = sceneTickResolved ? resolvedSceneTick : -1;
      g_sceneRequestedServerTick = sceneTickKnown ? sceneTick : -1;
      const auto playerVisibilityAtTick = [&](std::uint16_t entity) {
        const auto limit = demoNetworkSummary.playerVisibilityLimitTick;
        if (!sceneTickKnown || (limit >= 0 && sceneTick >= limit)) {
          return tf2::native::PlayerVisibility::Unknown;
        }
        const auto found = demoNetworkSummary.playerVisibility.find(entity);
        if (found == demoNetworkSummary.playerVisibility.end()) {
          return tf2::native::PlayerVisibility::Unknown;
        }
        const auto& rows = found->second;
        const auto next = std::upper_bound(rows.begin(), rows.end(), sceneTick,
          [](std::int32_t tick, const tf2::native::PlayerVisibilitySample& row) {
            return tick < row.tick;
          });
        return next == rows.begin() ? tf2::native::PlayerVisibility::Unknown : std::prev(next)->visibility;
      };
      // CA-02c: ONE interpolated pose per entity, written back into the same
      // slots extractTransform reads, before any consumer. The bracket comes
      // from the CA-02a rows; a fractional scene tick between two rows yields
      // frac in (0,1), while a hold/ambiguous/absent bracket leaves the integer
      // snapshot untouched. OFF is structural: g_entityInterpLimits.enabled is
      // false and this block does no reads or writes.
      const bool useFractionalAnimationTick = interactivePacing && !captureArmed
        && !g_playback.paused && !g_playback.reverse && !tickPhasePure;
      const bool useSequenceTransitions = interactivePacing && !captureArmed
        && !g_playback.reverse && !tickPhasePure && g_playback.tickRate > 0.0;
      const double sequenceTransitionSeconds = useSequenceTransitions
        ? g_playbackControl.fractionalTick() / g_playback.tickRate : 0.0;
      const auto animationClockSample = useFractionalAnimationTick
        ? tf2::native::mapPlaybackTickToServerTick(
            demoNetworkSummary.packetServerTicks, demoNetworkSummary.packetServerTickKnown,
            g_playbackControl.fractionalTick())
        : tf2::native::ServerTickSample{};
      const bool smoothStvAnimation = animationClockSample.known;
      auto& interpolatedPoseSlots = scratchInterpolatedPoseSlots;
      interpolatedPoseSlots.clear();
      if (g_entityInterpLimits.enabled && sceneTickResolved && sceneTickKnown) {
        const double interpStartMs = g_perfScene.active ? tf2::native::main_internal::traceNowMs() : 0.0;
        interpolatedPoseSlots = interpolateSceneEntities(sceneSnapshot, demoNetworkSummary,
            g_entityInterpIndex, g_entityInterpLimits, g_playbackControl.fractionalTick(), sceneTick);
        if (g_perfScene.active) {
          g_perfScene.interpMs += tf2::native::main_internal::traceNowMs() - interpStartMs;
        }
      }
      // A7: pack this tick's entity fields once, AFTER CA-02c has written the
      // interpolated pose back into the snapshot (so the cache sees exactly
      // what every consumer below will read).
      if (sceneTickResolved) {
        if (interactivePlayback && !entityFieldCache.empty()
            && (replayChanges.incremental
                || (packedRequestedTick == sceneTick && packedResolvedTick == resolvedSceneTick))) {
          entityFieldCache.refreshInterpolated(currentEntityStates, packedInterpolatedSlots,
            interpolatedPoseSlots, replayChanges.incremental ? &replayChanges.slots : nullptr);
        } else {
          entityFieldCache.build(currentEntityStates);
        }
        packedRequestedTick = sceneTick;
        packedResolvedTick = resolvedSceneTick;
      } else {
        entityFieldCache.clear();
      }
      // DB-4a (2026-12-02): one pose row per dynamic brush model per NEW scene
      // tick, emitted after CA-02c's write-back so it reports the values every
      // consumer sees. Guarded by the switch, a known scene tick and a resolved
      // snapshot; a paused demo never enters this block, so the pose freezes.
      // A row here is a reading, not a draw: pvs/frustum stay 1 until DB-4b.
      //
      // BINDING (DB-2 4.4): the wire identity of a brush model is
      // m_nModelIndex -> modelprecache -> "*N", where N is the dmodel index the
      // parse recorded. The BSP lump index is only a hint: on pl_upward the two
      // orders diverge (BSP entity 742 is a func_door while edict 742 is a
      // different class), so the join is by token and the row reports the
      // ACTUAL snapshot index it bound to. An entity whose m_nModelIndex is
      // absent falls back to the parse-time hint -- absent is not a mismatch.
      if (worldDynamicBrushRequested && sceneTickKnown && sceneTickResolved) {
        const double sm5DynBrushStart = pacingNowMs();
        static std::unordered_map<std::uint16_t, std::int32_t> s_brushTokenByModelIdx;
        static std::uint64_t s_brushTokenGen = 0;
        static std::size_t s_brushTokenPrecacheSize = static_cast<std::size_t>(-1);
        if (s_brushTokenGen != g_demoSessionGeneration
            || s_brushTokenPrecacheSize != demoNetworkSummary.modelPrecache.size()) {
          s_brushTokenGen = g_demoSessionGeneration;
          s_brushTokenPrecacheSize = demoNetworkSummary.modelPrecache.size();
          s_brushTokenByModelIdx.clear();
          for (const auto& [mid, mpath] : demoNetworkSummary.modelPrecache) {
            std::int32_t tok = -1;
            if (!mpath.empty() && parseDynamicBrushModelToken(mpath, tok)) {
              s_brushTokenByModelIdx.emplace(mid, tok);
            }
          }
        }
        static std::uint64_t s_lastDynBrushUploadGen = 0;
        static std::int32_t s_lastDynBrushUploadTick = -2;
        static std::size_t s_lastDynBrushUploadCount = 0;
        static bool s_lastDynBrushUploadValid = false;
        static std::uint64_t s_brushScanGen = 0;
        const bool needFullBrushScan = s_brushScanGen != g_demoSessionGeneration
          || cachedBrushEntityTick < 0
          || cachedBrushEntityStatesSize != currentEntityStates.size()
          || !replayChanges.incremental;
        const bool needBrushEntityScan = needFullBrushScan || cachedBrushEntityTick != resolvedSceneTick;
        if (needBrushEntityScan) {
          if (needFullBrushScan) {
            cachedBrushEntityByModel.clear();
            cachedBrushEntityByModel.reserve(displayMap.dynamicBrushModels.size() * 2u + 1u);
            s_brushScanGen = g_demoSessionGeneration;
          }
          if (!s_brushTokenByModelIdx.empty()) {
            const std::size_t maxSlot = currentEntityStates.size();
            for (std::size_t slot = 0; slot < maxSlot; ++slot) {
              if (!needFullBrushScan && (slot >= replayChanges.slots.size() || replayChanges.slots[slot] == 0u)) continue;
              const auto& slotState = currentEntityStates[slot];
              if (slotState.classId < 0) continue;
              std::int32_t modelIndex = 0;
              const tf2::native::RenderTrackSample* rt = (interactivePacing && resolvedSceneTick == sceneTick
                  && entitySnapshotStatus == tf2::native::EntitySnapshotQueryStatus::Available && slot < 2048)
                ? tf2::native::queryRenderTrack(demoNetworkSummary, static_cast<std::uint16_t>(slot), sceneTick, slotState.classId)
                : nullptr;
              if (rt && rt->modelIndex >= 0) {
                modelIndex = static_cast<std::int32_t>(rt->modelIndex);
              } else if (!readDynamicBrushModelIndex(slotState, modelIndex)) continue;
              if (modelIndex < 1 || modelIndex > 0xffff) continue;
              const auto tokIt = s_brushTokenByModelIdx.find(static_cast<std::uint16_t>(modelIndex));
              if (tokIt == s_brushTokenByModelIdx.end()) continue;
              if (cachedBrushEntityByModel.find(tokIt->second) == cachedBrushEntityByModel.end()) {
                cachedBrushEntityByModel.emplace(tokIt->second, static_cast<std::int32_t>(slot));
              }
            }
          }
          cachedBrushEntityTick = resolvedSceneTick;
          cachedBrushEntityStatesSize = currentEntityStates.size();
        }
        bool dynBrushInterpTouched = false;
        if (!needBrushEntityScan && s_lastDynBrushUploadValid
            && s_lastDynBrushUploadGen == g_demoSessionGeneration
            && s_lastDynBrushUploadTick == resolvedSceneTick
            && s_lastDynBrushUploadCount == displayMap.dynamicBrushModels.size()) {
          for (const auto& kv : cachedBrushEntityByModel) {
            if (kv.second < 0) continue;
            const auto bSlot = static_cast<std::size_t>(kv.second);
            if ((bSlot < interpolatedPoseSlots.size() && interpolatedPoseSlots[bSlot] != 0u)
                || (bSlot < packedInterpolatedSlots.size() && packedInterpolatedSlots[bSlot] != 0u)) {
              dynBrushInterpTouched = true;
              break;
            }
          }
        } else {
          dynBrushInterpTouched = true;
        }
        const bool reuseDynBrushUpload = !needBrushEntityScan && !dynBrushInterpTouched
          && s_lastDynBrushUploadValid
          && s_lastDynBrushUploadGen == g_demoSessionGeneration
          && s_lastDynBrushUploadTick == resolvedSceneTick
          && s_lastDynBrushUploadCount == displayMap.dynamicBrushModels.size();
        if (!reuseDynBrushUpload) {
        const auto& brushEntityByModel = cachedBrushEntityByModel;
        static thread_local std::vector<tf2::native::DynamicBrushDraw> dynamicBrushDraws;
        dynamicBrushDraws.clear();
        if (dynamicBrushDraws.capacity() < displayMap.dynamicBrushModels.size()) {
          dynamicBrushDraws.reserve(displayMap.dynamicBrushModels.size());
        }
        for (const auto& dynamic : displayMap.dynamicBrushModels) {
          const char* refused = nullptr;
          std::string poseRefusal;
          float rows[12] = {1.0f, 0.0f, 0.0f, 0.0f,
                            0.0f, 1.0f, 0.0f, 0.0f,
                            0.0f, 0.0f, 1.0f, 0.0f};
          float angleValues[3] = {0.0f, 0.0f, 0.0f};
          std::int32_t effects = 0;
          bool effectsPresent = false;
          std::int32_t reportEntity = dynamic.entityIndex;
          std::size_t entityIndex = 0u;
          bool haveEntity = false;
          const auto binding = brushEntityByModel.find(dynamic.modelIndex);
          std::int32_t renderMode = 0;
          std::uint8_t clrAlpha = 255u;
          bool hasClrRender = false;
          if (binding != brushEntityByModel.end()) {
            entityIndex = static_cast<std::size_t>(binding->second);
            reportEntity = binding->second;
            haveEntity = true;
          }
          const std::string* serverName = nullptr;
          if (!haveEntity) {
            if (dynamic.className == "func_brush" && !dynamic.startDisabled) {
              const bool hasDmodelOrig = std::fabs(dynamic.dmodelOrigin[0]) > 1e-4f
                || std::fabs(dynamic.dmodelOrigin[1]) > 1e-4f
                || std::fabs(dynamic.dmodelOrigin[2]) > 1e-4f;
              if (dynamic.hasEntityOrigin || hasDmodelOrig) {
                const float* orig = dynamic.hasEntityOrigin ? dynamic.entityOrigin : dynamic.dmodelOrigin;
                if (dynamic.hasEntityAngles) {
                  dynamicBrushRotationRows(dynamic.entityAngles, rows);
                }
                rows[3] = orig[0];
                rows[7] = orig[1];
                rows[11] = orig[2];
              }
            } else {
              refused = "no-model-binding";
            }
          } else if (g_recordingClassification.kind != tf2::native::DemoRecordingKind::Pov
                     && !tf2::native::entityDormantShouldDraw(sceneDormantByIndex, entityIndex)) {
            refused = "dormant";
          } else {
            const auto& state = currentEntityStates[entityIndex];
            if (state.classId >= 0) {
              for (const auto& schema : demoNetworkSummary.serverClassSchemas) {
                if (schema.id == static_cast<std::uint32_t>(state.classId)) {
                  serverName = &schema.name;
                  break;
                }
              }
            }
            if (state.classId < 0 || serverName == nullptr || serverName->empty()) {
              refused = "no-class";
            } else if (!serverClassMatchesDynamicBrush(dynamic.className, *serverName)) {
              refused = "class-mismatch";
            } else if (!composeDynamicBrushPose(currentEntityStates, entityIndex, rows, poseRefusal)) {
              bool bspFallbackUsed = false;
              if (poseRefusal == "no-origin") {
                std::int32_t parent = 0;
                bool hasParent = readIntSlot(state, "moveparent", parent);
                if (!hasParent) hasParent = readIntSlot(state, "m_hMoveParent", parent);
                const std::uint32_t parentBits = static_cast<std::uint32_t>(parent);
                const bool noParent = !hasParent || parentBits == 0x1fffffu || parentBits == 0xffffffffu;
                const bool hasDmodelOrig = std::fabs(dynamic.dmodelOrigin[0]) > 1e-4f
                  || std::fabs(dynamic.dmodelOrigin[1]) > 1e-4f
                  || std::fabs(dynamic.dmodelOrigin[2]) > 1e-4f;
                if (noParent && (dynamic.hasEntityOrigin || hasDmodelOrig)) {
                  const float* orig = dynamic.hasEntityOrigin ? dynamic.entityOrigin : dynamic.dmodelOrigin;
                  if (dynamic.hasEntityAngles) {
                    dynamicBrushRotationRows(dynamic.entityAngles, rows);
                    angleValues[0] = dynamic.entityAngles[0];
                    angleValues[1] = dynamic.entityAngles[1];
                    angleValues[2] = dynamic.entityAngles[2];
                  }
                  rows[3] = orig[0];
                  rows[7] = orig[1];
                  rows[11] = orig[2];
                  bspFallbackUsed = true;
                }
              }
              if (!bspFallbackUsed) {
                refused = poseRefusal.c_str();
              }
            } else {
              (void)readDynamicBrushAngles(state, angleValues);
              effectsPresent = readIntSlot(state, "m_fEffects", effects);
              renderMode = static_cast<std::int32_t>(readMapIntFast(state, "m_nRenderMode", 0));
              float clrRgba[4]{1.0f, 1.0f, 1.0f, 1.0f};
              hasClrRender = readClrRenderRgba(state, clrRgba, clrAlpha);
            }
          }
          if (refused != nullptr) {
            traceFmt("brush: dyn bind-refused model=*%d ent=%d class=%s server=%s reason=%s",
              dynamic.modelIndex, reportEntity,
              dynamic.className.empty() ? "(none)" : dynamic.className.c_str(),
              serverName ? serverName->c_str() : "(none)", refused);
            continue;
          }
          const bool hidden = (effectsPresent && (effects & 0x20) != 0)
            || renderMode == 10
            || (renderMode != 0 && hasClrRender && clrAlpha == 0);
          {
            tf2::native::DynamicBrushDraw drawPose;
            drawPose.modelRow = static_cast<std::size_t>(
                &dynamic - displayMap.dynamicBrushModels.data());
            for (int poseRow = 0; poseRow < 12; ++poseRow) drawPose.rows[poseRow] = rows[poseRow];
            drawPose.visible = !hidden;
            dynamicBrushDraws.push_back(drawPose);
          }
          traceFmt("brush: dyn model=*%d ent=%d class=%s origin=%.4f,%.4f,%.4f"
                   " angles=%.4f,%.4f,%.4f effects=0x%x hidden=%d draw=%d"
                   " pvs=1 frustum=1 faces=%d tris=%zu",
            dynamic.modelIndex, reportEntity,
            dynamic.className.empty() ? "(none)" : dynamic.className.c_str(),
            static_cast<double>(rows[3]), static_cast<double>(rows[7]),
            static_cast<double>(rows[11]),
            static_cast<double>(angleValues[0]), static_cast<double>(angleValues[1]),
            static_cast<double>(angleValues[2]),
            static_cast<unsigned int>(effects), hidden ? 1 : 0, hidden ? 0 : 1,
            dynamic.faceCount, dynamic.triangleCount);
        }
        const bool dynamicUploaded = renderer.setWorldDynamicBrushes(
            displayMap.dynamicBrushTriangles, displayMap.dynamicBrushModels, dynamicBrushDraws);
        s_lastDynBrushUploadGen = g_demoSessionGeneration;
        s_lastDynBrushUploadTick = resolvedSceneTick;
        s_lastDynBrushUploadCount = displayMap.dynamicBrushModels.size();
        s_lastDynBrushUploadValid = dynamicUploaded;
        }
        sm5DynBrushMs = pacingNowMs() - sm5DynBrushStart;
        if (!reuseDynBrushUpload && tf2::native::main_internal::traceActive()) {
          const float* dynSample = renderer.worldDynamicBrushSampleVertex();
          traceFmt("gpu: world brush dynamic draw upload=%d poses=%zu vertices=%u draws=%u"
                   " sample=(%.3f,%.3f,%.3f)",
            s_lastDynBrushUploadValid ? 1 : 0, displayMap.dynamicBrushModels.size(),
            renderer.worldDynamicBrushVertexCount(), renderer.worldDynamicBrushDrawCalls(),
            dynSample ? dynSample[0] : 0.0f, dynSample ? dynSample[1] : 0.0f,
            dynSample ? dynSample[2] : 0.0f);
        }
      }
      // ---- P4: the gameplay-effects reading for this scene tick ---------------
      // Read once, from the snapshot just resolved; the tint below, the draw list
      // at the end of the scene block and the per-frame first-person glow all use
      // this one answer. A tick with no resolved snapshot clears it rather than
      // keeping the previous tick's beams on screen.
      // H1b (2026-11-23): the broadcast overlay's medic cell is drawn from
      // this same reading, so a run that asked for the overlay gets it even
      // without --gameplay-fx. The drawing paths that consume it stay behind
      // their own switch, so a plain broadcast run changes no pixels but the
      // overlay's own.
      // §19.3: the gesture layer needs this reading too, for the minigun
      // spin-up state. The reading only inspects entities, and every draw path
      // below stays behind its own switch, so a plain gesture-on run changes no
      // pixels.
      const bool gestureNeedsFxReading = tf2::native::main_internal::g_cliGestureLayer;
      if (tf2::native::main_internal::g_cliGameplayFx
          || tf2::native::main_internal::hudBroadcastEnabled()
          || gestureNeedsFxReading) {
        if (sceneTickResolved) {
          g_gameplayFxReading = tf2::native::readGameplayFx(currentEntityStates, demoNetworkSummary, sceneTick,
            static_cast<tf2::native::FxUberSource>(tf2::native::main_internal::g_cliGameplayFxUberSource));
          filterGameplayFxOutOfPvs(g_gameplayFxReading, g_recordingClassification,
            demoNetworkSummary, sceneTick, sceneDormantByIndex, currentEntityStates);
          g_gameplayFxReadingValid = true;
        } else {
          g_gameplayFxReading = tf2::native::GameplayFxReading{};
          g_gameplayFxReadingValid = false;
        }
        if (tf2::native::main_internal::g_cliGameplayFx
            || tf2::native::main_internal::hudBroadcastEnabled()) {
          gameplayFxTraceReading();
        }
      }
      tf2::native::DemoViewSample observerView;
      // T34: the eye this scene tick resolved, in map units, read from the
      // same observer view the camera decision below consumes. Defaults keep
      // the line readable on a scene tick with no observe target.
      float cameraEyeX = 0.0f, cameraEyeY = 0.0f, cameraEyeZ = 0.0f;
      // T80: a sample that resolves to the world origin is not a camera. The
      // gate that used to be here asked only whether a sample EXISTED, and a
      // SourceTV recording answers that with eye=0,0,0 on every tick -- so the
      // "no target, hold the camera" rule in the spectate relay was satisfied
      // while the first-person path rendered the whole match from the map's
      // inside. Plausibility is now part of "have a view", and the relay's
      // focus is what the camera falls back to.
      const bool haveObserverView =
        tf2::native::findObserverViewAtOrBeforeTick(demoNetworkSummary, sceneEntryTick, observerView)
        && observerView.hasOrigin && observerView.hasAngles
        && tf2::native::observerEyeUsable(observerView.origin[0], observerView.origin[1],
                                          observerView.origin[2]);
      g_povDemoHasRecorderView = haveObserverView;
      g_cameraDemoViewUsable = haveObserverView && !g_workspaceFollowOverride;
      // T70: report the landing for the pending seek/step, mapping the entity
      // query status onto the frame status the ledger publishes. This is the
      // only place a request becomes "landed" in the product.
      if (sceneRequestId != 0) {
        tf2::native::SceneQueryStatus queryStatus = tf2::native::SceneQueryStatus::NoHistory;
        if (sceneTickKnown) {
          switch (entitySnapshotStatus) {
            case tf2::native::EntitySnapshotQueryStatus::Available:
              queryStatus = tf2::native::SceneQueryStatus::Available; break;
            case tf2::native::EntitySnapshotQueryStatus::Checkpoint:
              queryStatus = tf2::native::SceneQueryStatus::Checkpoint; break;
            case tf2::native::EntitySnapshotQueryStatus::TickBeforeHistory:
              queryStatus = tf2::native::SceneQueryStatus::TickBeforeHistory; break;
            case tf2::native::EntitySnapshotQueryStatus::Gap:
              queryStatus = tf2::native::SceneQueryStatus::Gap; break;
            case tf2::native::EntitySnapshotQueryStatus::NoHistory:
              queryStatus = tf2::native::SceneQueryStatus::NoHistory; break;
            case tf2::native::EntitySnapshotQueryStatus::DeltaBaseMissing:
              queryStatus = tf2::native::SceneQueryStatus::DeltaBaseMissing; break;
          }
        }
        g_playbackControl.noteSceneResolved(sceneRequestId, queryStatus, sceneTick,
          resolvedSceneTick, haveObserverView ? observerView.tick : -1, haveObserverView);
      }
      // N12-A: the demo view sample is a FOOT origin, so the eye is that origin
      // plus the player's own m_vecViewOffset[2]. The offset is read from the
      // snapshot resolved at the SERVER tick while the origin comes from the
      // entry-tick view sample: the offset may be older than the origin, which
      // is why its own stamp is printed.
      // N12-C step 2: the eye is read from the per-tick camera row track when it
      // has a row for exactly this scene tick, and only falls back to the
      // snapshot derivation below when it does not (see applyCameraPovEye).
      const std::uint32_t povResolveEntity = demoNetworkSummary.setViewCount > 0
        ? demoNetworkSummary.lastViewEntity
        : (g_recordingClassification.kind == tf2::native::DemoRecordingKind::Pov
           && g_recordingClassification.recorderEntityIndex > 0
             ? static_cast<std::uint32_t>(g_recordingClassification.recorderEntityIndex)
             : demoNetworkSummary.lastViewEntity);
      const bool povResolveEntityKnown = demoNetworkSummary.setViewCount > 0
        || (g_recordingClassification.kind == tf2::native::DemoRecordingKind::Pov
            && g_recordingClassification.recorderEntityIndex > 0);
      g_scenePovEye = resolvePovEye(currentEntityStates, povResolveEntity,
        povResolveEntityKnown, observerView, demoNetworkSummary,
        sceneTickKnown ? sceneTick : -1);
      // The snapshot path's offset age is measured against the snapshot's tick,
      // which is what the line below has always printed; the camera path already
      // named its own base tick (the scene tick it read).
      if (g_scenePovEye.ageTick < 0) g_scenePovEye.ageTick = resolvedSceneTick;
      if (cameraInterp && !g_playback.paused) {
        using namespace tf2::native;
        const auto seeks = g_playbackControl.readings().seeks;
        const double playbackTick = g_playbackControl.fractionalTick();
        const auto clock = mapPlaybackTickToServerTick(demoNetworkSummary.packetServerTicks,
          demoNetworkSummary.packetServerTickKnown, playbackTick);
        DemoCameraInterpolation sample;
        if (sceneRequestId != 0 || seeks != lastCameraSeeks) {
          sample.held = "seek";
        } else if (clock.known && g_cameraDemoViewUsable && g_scenePovEye.offsetApplied
                   && firstPacketTick >= 0
                   && (std::strcmp(g_scenePovEye.source, "camera") == 0
                     || std::strcmp(g_scenePovEye.source, "camera-backfill") == 0)) {
          sample = interpolateDemoCamera(demoNetworkSummary, clock.tick,
            firstPacketTick + playbackTick, g_playback.tickRate, g_scenePovEye.rowTick,
            interactivePacing && !captureArmed && g_cameraSplineSmoothEnabled);
          if (!sample.held) {
            std::copy_n(sample.eye, 3, g_scenePovEye.eye);
            g_scenePovEye.offsetZ = sample.offsetZ;
            std::copy_n(sample.eye, 3, g_scenePovEye.origin);
            g_scenePovEye.origin[2] -= sample.offsetZ;
            std::copy_n(sample.angles, 3, observerView.angles);
          }
        }
        lastCameraSeeks = seeks;
        if (tf2::native::main_internal::traceActive()) {
          const auto held = sample.held ? ++cameraInterpHolds[sample.held] : 0;
          traceFmt("camera: interp T=%.6f prev=%d next=%d frac=%.6f held=%s count=%llu eye=(%.6f,%.6f,%.6f)",
            clock.tick, sample.previousTick, sample.nextTick, sample.fraction,
            sample.held ? sample.held : "none", static_cast<unsigned long long>(held),
            g_scenePovEye.eye[0], g_scenePovEye.eye[1], g_scenePovEye.eye[2]);
        }
      }
      if (haveObserverView) {
        cameraEyeX = g_scenePovEye.eye[0];
        cameraEyeY = g_scenePovEye.eye[1];
        cameraEyeZ = g_scenePovEye.eye[2];
        g_workspaceDemoAngles[0] = observerView.angles[0];
        g_workspaceDemoAngles[1] = observerView.angles[1];
      }
      // N18-B step 2: deciding this where the CAMERA is decided (the relay block
      // near the end of the frame) put the hide after the draw list had already
      // been filtered, so it could only reach the NEXT scene tick -- and a paused
      // demo never has one, which is exactly how the first patch produced two
      // frames byte-identical to the unfixed build. The eye exists here, in the
      // same block the candidate filter runs under, so the hide is decided here:
      // a first-person demo eye (reason=applied above) stands in the player whose
      // origin it starts from, and that player's own body cannot be drawn from the
      // inside. The relay's spectate camera has always done the same
      // (placeSpectatorView). Not in third person and not under --debug-camera:
      // those lenses are outside the player and a diagnostic frame must not lose
      // a body.
      // task-30 step 2: the frame ACTUAL eye decides whose body can be drawn. The
      // eye resolves to a player in two ways -- the demo eye (reason=applied above),
      // or the relay standing behind the director target. The second one is why a
      // relay frame drew the watched body: the relay sets the same member, but it
      // runs after the candidate filter. Ask both here, before the filter, and only
      // when the lens is really inside that player: third person, free look and
      // --debug-camera keep the body, and an unresolved target clears the member
      // instead of leaving yesterday hide in place.
      // --world-show-own-body is the diagnostic arm: same camera matrix, only the
      // submission of that body changes. Default off = byte-identical frame.
      std::int32_t observedPlayer = -1;
      if (!g_debugCamera && !chaseCameraActive() && !g_workspaceDeathCamera.valid
          && g_cameraMode.mode() == tf2::native::CameraMode::FirstPerson) {
        if (g_cameraDemoViewUsable && g_scenePovEye.entityIndex >= 0 && g_scenePovEye.offsetApplied) {
          observedPlayer = static_cast<std::int32_t>(g_scenePovEye.entityIndex);
        } else if (!g_cameraDemoViewUsable && g_spectateDirector.targetIndex() >= 0
                   && relayTargetHasPose(currentEntityStates, g_spectateDirector.targetIndex(),
                                         demoNetworkSummary, g_sceneResolvedServerTick)) {
          observedPlayer = static_cast<std::int32_t>(g_spectateDirector.targetIndex());
        }
      }
      g_spectateCameraHiddenEntity = g_worldShowOwnBody ? -1 : observedPlayer;
      g_workspaceViewModelOwner = observedPlayer;
      // §17.3b: when this arm placed the camera inside a player, that player is the
      // entity the frame's pose came from -- published for the readout, which used to
      // answer this question separately and could answer it differently.
      if (observedPlayer >= 0) g_hudPoseEntity = observedPlayer;
      // Printed on every resolved scene tick, beside the eye it explains: the
      // origin, the offset, the final eye, and each source's tick. The negative
      // controls read this line -- offsetZ=0 on a living player means the
      // offset was read as a whole vector (z lands in the scalar sibling), and
      // reason=dead-no-eye-offset means a death camera was lifted.
      if (haveObserverView) {
        traceFmt("scene: eye origin=%.1f,%.1f,%.1f offsetZ=%.4f eye=%.1f,%.1f,%.1f"
                 " viewEntity=%d originTick=%d offsetTick=%d offsetAge=%d"
                 " life=%d obs=%d reason=%s",
          g_scenePovEye.origin[0], g_scenePovEye.origin[1], g_scenePovEye.origin[2],
          g_scenePovEye.offsetApplied ? g_scenePovEye.offsetZ : 0.0f,
          g_scenePovEye.eye[0], g_scenePovEye.eye[1], g_scenePovEye.eye[2],
          static_cast<int>(g_scenePovEye.entityIndex), static_cast<int>(g_scenePovEye.originTick),
          static_cast<int>(g_scenePovEye.offsetTick),
          // offsetAge is measured in the SERVER tick space, not the entry tick
          // space: ageTick - offsetTick, both stamps coming from the entity
          // history (lastWriteTick is a packet server tick). It is the quantity a
          // reader compares against the oracle's prop_tick column. ageTick is the
          // snapshot's resolved tick on the snapshot path and the requested scene
          // tick on the camera-row path, so the number keeps its meaning.
          g_scenePovEye.offsetTick >= 0 && g_scenePovEye.ageTick >= 0
            ? static_cast<int>(g_scenePovEye.ageTick - g_scenePovEye.offsetTick) : -1,
          static_cast<int>(g_scenePovEye.lifeState), static_cast<int>(g_scenePovEye.observerMode),
          g_scenePovEye.reason);
        // N12-C step 2: which tick the eye above was really read at. The line
        // above keeps its exact shape -- its origin/originTick fields now describe
        // whichever source produced the eye (the camera row's own tick in SERVER
        // space, or the demo view sample's tick in entry space) -- so the
        // provenance that a reader needs to tell the two apart is published here.
        // rowOrigin/rowOffsetZ are the ROW's own fields at four decimals, i.e. the
        // values the probe's --camera-row prints for the same tick, so a reader can
        // confirm the product found the row the probe read instead of trusting the
        // 0.1 u print quantum of the frozen line. They are reported even when the
        // row was rejected -- flags says whether either can be used. srcOrigin is
        // the vector the eye was actually built from, which equals rowOrigin only
        // when the camera path applied.
        traceFmt("scene: eye row src=%s reqTick=%d rowTick=%d backfill=%d flags=%u"
                 " rowOrigin=%.4f,%.4f,%.4f rowOffsetZ=%.4f"
                 " srcOrigin=%.4f,%.4f,%.4f offsetAge=%d miss=%s",
          g_scenePovEye.source, static_cast<int>(g_scenePovEye.requestedTick),
          static_cast<int>(g_scenePovEye.rowTick), g_scenePovEye.backfilled ? 1 : 0,
          g_scenePovEye.flags, g_scenePovEye.rowOrigin[0], g_scenePovEye.rowOrigin[1],
          g_scenePovEye.rowOrigin[2], g_scenePovEye.rowOffsetZ,
          g_scenePovEye.origin[0], g_scenePovEye.origin[1], g_scenePovEye.origin[2],
          g_scenePovEye.offsetTick >= 0 && g_scenePovEye.ageTick >= 0
            ? static_cast<int>(g_scenePovEye.ageTick - g_scenePovEye.offsetTick) : -1,
          g_scenePovEye.rowMiss);
      }
      // T84: the debug camera below REPLACES whatever this tick resolved, and it
      // is re-stated immediately before the draw, so these are the numbers that
      // reach the renderer. The trace printed the demo eye here (all zeroes on a
      // recording with no observer sample) next to src=debug, which is how a
      // capture could be attributed to a camera it was never drawn with. The eye
      // printed is now the one the frame is drawn with.
      if (g_debugCamera) {
        cameraEyeX = g_debugCameraEye[0];
        cameraEyeY = g_debugCameraEye[1];
        cameraEyeZ = g_debugCameraEye[2];
      }
      // T4 camera modes. The mode machine and the no-target rule live in
      // native_ui (decideCameraSceneAction, probe-checked over the whole
      // matrix); this block only executes the decision. The historical
      // behaviour -- clearing the demo view whenever a tick had no observe
      // target -- is exactly the "moved the camera without a target" defect
      // the task names, and HoldCurrent is what replaces it.
      // GATE-T62-2 R1: same rule as the frame-level block above -- chase is a
      // free-look-class lens, so decideCameraSceneAction never feeds it a demo
      // eye; the chase pose is applied right after the decision switch.
      const tf2::native::CameraMode cameraMode =
        (g_debugCamera || chaseCameraActive())
        ? tf2::native::CameraMode::FreeLook : g_cameraMode.mode();
      if (cameraMode != g_lastAppliedCameraMode) {
        // T10 fix: the diagnostic debug camera IS a demo view -- it is set once
        // after the world upload and must survive this transition, or the first
        // frame clears it and the capture silently falls back to the orbit
        // camera (which is how two different --debug-camera positions produced
        // pixel-identical frames).
        if (cameraMode != tf2::native::CameraMode::FirstPerson
            && !g_debugCamera && !chaseCameraActive()) {
          renderer.clearObserverDemoView();
        }
        g_lastAppliedCameraMode = cameraMode;
      }
      // T79: with no demo eye the relay places the camera itself (T80/T81) and
      // that placement runs later in this iteration, after the relay's update.
      // Whether it will succeed is knowable here from the relay's last resolved
      // focus, and it decides whether this scene tick is a follow or a hold. The
      // counters said "held" for every one of these frames while the relay was
      // moving the camera -- the reading camera-ui-check.sh caught as follows=0
      // on a run that visibly follows.
      const bool relayWillPlace = !haveObserverView
        && cameraMode == tf2::native::CameraMode::FirstPerson
        && g_spectateDirector.focusValid()
        && g_spectateDirector.targetIndex() >= 0;
      switch (tf2::native::decideCameraSceneAction(cameraMode, haveObserverView)) {
        case tf2::native::CameraSceneAction::SetDemoView:
          // The eye the trace above explains, not the raw foot origin: the
          // rendered camera and the printed camera must be the same camera.
          renderer.setObserverDemoViewWorld(g_scenePovEye.eye[0], g_scenePovEye.eye[1],
            g_scenePovEye.eye[2], observerView.angles[0], observerView.angles[1]);
          ++g_cameraFollows;
          break;
        case tf2::native::CameraSceneAction::SetOrbitFocus:
          renderer.setObserverFocusWorld(observerView.origin[0], observerView.origin[1],
            observerView.origin[2]);
          ++g_cameraFollows;
          break;
        case tf2::native::CameraSceneAction::HoldCurrent:
          // No observe target at this tick: keep the current camera. No
          // clear, no focus update, no teleport to the orbit default. When the
          // relay is about to place the camera from its own target this is not a
          // hold, so the count is deferred to the line printed below, where it is
          // known whether the placement actually happened.
          if (relayWillPlace) cameraTraceDeferred = true;
          else ++g_cameraHoldsNoTarget;
          break;
        case tf2::native::CameraSceneAction::FreezeCurrent:
          // Free-look: neither eye nor focus is fed from the demo, so the
          // camera stays exactly where the user's orbit left it.
          ++g_cameraFreezeFrames;
          break;
      }
      // GATE-T62-2 R1-v2 (2026-11-30): the chase pose is applied AFTER the
      // decision switch (a chase frame is FreeLook there / FreezeCurrent) and
      // BEFORE the trace baseline, so the printed eye is this tick's pose.
      // R1 had one provenance arm (POV only); a SourceTV recording names no
      // local player, so every chase line refused=no-target. v2 keeps that
      // arm for POV scenes and adds a director/relay arm for STV scenes. Both
      // feed the same applyChaseCamera; the chase arithmetic is untouched.
      if (chaseCameraActive()) {
        const float* chaseTargetEye = nullptr;
        float chasePitch = 0.0f;
        float chaseYaw = 0.0f;
        float stvChaseEye[3] = {0.0f, 0.0f, 0.0f};
        bool chaseTargetResolved = false;
        // L14 needs the identity of the entity the pose came from, not just
        // its eye: without it the runner cannot tell "chase on a real player"
        // from "chase on nothing", and frames_ok stays 0 (2026-11-30).
        std::int32_t chaseViewEntity = -1;
        if (haveObserverView && g_scenePovEye.hasOrigin
            && g_scenePovEye.entityIndex >= 0) {
          // [S] main.cpp:14789-14791 (resolvePovEye) / :1151-1155:
          // out.eye[2] = view.origin[2] + offset.z (m_vecViewOffset[2]).
          // POV scenes keep R1's eye and R1's demo angles verbatim.
          chaseTargetEye = g_scenePovEye.eye;
          chasePitch = observerView.angles[0];
          chaseYaw = observerView.angles[1];
          chaseTargetResolved = true;
          chaseViewEntity = g_scenePovEye.entityIndex;
        } else if (g_spectateDirector.targetIndex() >= 0
                   && relayTargetHasPose(currentEntityStates,
                        g_spectateDirector.targetIndex(), demoNetworkSummary,
                        g_sceneResolvedServerTick)) {
          // [S] main.cpp:14825-14830 / :14919-14922: at this same scope the
          // product already tests the STV target as director.targetIndex()
          // guarded by relayTargetHasPose(...). This is the D-46/D-48 koujing
          // (owner ruling); the ruling document itself is UNSOURCED.
          const std::int32_t stvTarget = g_spectateDirector.targetIndex();
          const tf2::native::EntityState& stvRow =
            currentEntityStates[static_cast<std::size_t>(stvTarget)];
          const CameraEyeRow stvLookup = lookupCameraEyeRow(
            demoNetworkSummary, g_sceneResolvedServerTick, g_cameraRelayEyeStats);
          const tf2::native::CameraTickSample* stvCameraRow = nullptr;
          const char* stvReject = "";
          if (stvLookup.sample != nullptr) {
            const tf2::native::CameraTickSample& candidate = *stvLookup.sample;
            if (static_cast<std::uint32_t>(candidate.entityIndex)
                  != static_cast<std::uint32_t>(stvTarget)) {
              stvReject = "identity-mismatch";
            } else if ((candidate.flags & tf2::native::kCameraHasOrigin) == 0) {
              stvReject = "origin-missing";
            } else if ((candidate.flags & tf2::native::kCameraHasAngles) == 0) {
              stvReject = "angles-missing";
            } else if ((candidate.flags & tf2::native::kCameraHasViewOffset) == 0) {
              stvReject = "offset-missing";
            } else if (!std::isfinite(candidate.viewOffsetZ)
                       || !(candidate.viewOffsetZ > 0.0f)
                       || candidate.viewOffsetZ > 300.0f) {
              stvReject = "offset-out-of-range";
            } else {
              stvCameraRow = &candidate;
            }
          }
          // [S] main.cpp:1390-1407: origin and facing must come from the
          // SAME source -- a camera row for this target, else the snapshot
          // transform of that same row.
          float stvOrigin[3] = {0.0f, 0.0f, 0.0f};
          float stvAngles[2] = {0.0f, 0.0f};
          bool stvPoseOk = false;
          if (stvCameraRow != nullptr) {
            for (int axis = 0; axis < 3; ++axis) {
              stvOrigin[axis] = stvCameraRow->origin[axis];
            }
            stvAngles[0] = stvCameraRow->angles[0];
            stvAngles[1] = stvCameraRow->angles[1];
            stvPoseOk = true;
          } else {
            const tf2::native::ModelInstanceTransform transform =
              tf2::native::EntityModelResolver::extractTransform(stvRow);
            if (transform.hasOrigin && transform.hasAngles) {
              for (int axis = 0; axis < 3; ++axis) {
                stvOrigin[axis] = transform.origin[axis];
              }
              stvAngles[0] = transform.angles[0];
              stvAngles[1] = transform.angles[1];
              stvPoseOk = true;
            }
          }
          if (stvPoseOk) {
            // [S] main.cpp:1408-1416: resolveRelayEye supplies the followed
            // player's m_vecViewOffset[2]; kSpectatorBackUnits == 0 (:752),
            // so that eye is origin + offsetZ with no horizontal back-off.
            // No renderer call and no global camera write: this differs from
            // placeSpectatorView() only by its side effects.
            const RelayEye stvRelayEye = resolveRelayEye(
              stvRow, stvCameraRow, stvLookup, stvReject,
              stvCameraRow ? EyeOffsetReading{} : readFollowEyeOffset(
                stvRow, demoNetworkSummary, static_cast<std::uint16_t>(stvTarget)));
            stvChaseEye[0] = stvOrigin[0];
            stvChaseEye[1] = stvOrigin[1];
            stvChaseEye[2] = stvOrigin[2] + stvRelayEye.offsetZ;
            chaseTargetEye = stvChaseEye;
            chasePitch = stvAngles[0];
            chaseYaw = stvAngles[1];
            chaseTargetResolved = true;
            chaseViewEntity = stvTarget;
          }
        }
        // F1: m_iClass is read from the same snapshot the pose came from; the
        // trace names whether the read succeeded, so class=-1 is never read as
        // "class 0" (unknown vs Scout).
        std::int32_t chaseViewClass = -1;
        const char* chaseViewClassSrc = "unresolved";
        if (chaseViewEntity >= 0
            && static_cast<std::size_t>(chaseViewEntity) < currentEntityStates.size()) {
          if (readIntSlot(currentEntityStates[static_cast<std::size_t>(chaseViewEntity)],
                "m_iClass", chaseViewClass)) {
            chaseViewClassSrc = "m_iClass";
          } else {
            chaseViewClassSrc = "no-prop";
          }
        }
        applyChaseCamera(renderer, chaseTargetEye, chaseTargetResolved,
          chasePitch, chaseYaw,
          static_cast<std::int32_t>(g_playback.tick), chaseViewEntity,
          chaseViewClass, chaseViewClassSrc);
        // Identity of the pose actually applied, not of the pose requested: a refused
        // chase leaves the member unresolved instead of naming yesterday's target.
        g_hudPoseEntity = g_chaseCameraHasPose ? chaseViewEntity : -1;
        if (g_chaseCameraHasPose) {
          cameraEyeX = g_chaseCameraEye[0];
          cameraEyeY = g_chaseCameraEye[1];
          cameraEyeZ = g_chaseCameraEye[2];
        }
      }
      // T79: the baseline the print below starts from. The eye is whatever the
      // decision site applied (debug camera, demo view, or nothing); the relay
      // overwrites it with src=follow when it places the camera.
      cameraTraceReady = true;
      cameraTraceMode = tf2::native::cameraModeName(cameraMode);
      cameraTraceHasTarget = haveObserverView;
      cameraTraceEye[0] = cameraEyeX;
      cameraTraceEye[1] = cameraEyeY;
      cameraTraceEye[2] = cameraEyeZ;
      cameraTracePitch = g_debugCamera ? g_debugCameraPitch
        : (chaseCameraActive() && g_chaseCameraHasPose ? g_chaseCameraPitch
        : (haveObserverView ? observerView.angles[0] : 0.0f));
      cameraTraceYaw = g_debugCamera ? g_debugCameraYaw
        : (chaseCameraActive() && g_chaseCameraHasPose ? g_chaseCameraYaw
        : (haveObserverView ? observerView.angles[1] : 0.0f));
      cameraTraceSource = g_debugCamera ? "debug"
        : (chaseCameraActive() && g_chaseCameraHasPose ? "chase"
        : (haveObserverView ? "demo" : "held"));
      // T50 "back to the player": the request is a LATCH the scene tick
      // consumes, and only on a tick that actually has an observe target --
      // that is the whole reason it is latched rather than applied in the key
      // handler. Consuming it on a tick with no target would spend the request
      // and leave the camera where it was, which the user reads as "the key did
      // nothing" and the trace would report as applied.
      if (haveObserverView && g_cameraDirector.takeResetToPlayer()) {
        // In first-person the switch above already adopted the demo eye; this
        // makes the adoption explicit for the record and re-asserts it, so the
        // command has the same effect whether the mode was already first-person
        // or the handler had just set it.
        if (chaseCameraActive()) {
          // "Back to the player" in chase mode means the distance state it
          // grows from, not the first-person eye: the chase pose is re-applied
          // on the next scene tick, so re-entering the eye here would flash the
          // first-person view for one frame.
          g_chaseCameraState = tf2::native::ChaseCameraState{};
        } else {
          renderer.setObserverDemoViewWorld(g_scenePovEye.eye[0], g_scenePovEye.eye[1],
            g_scenePovEye.eye[2], observerView.angles[0], observerView.angles[1]);
        }
        traceFmt("camera: reset-to-player applied=1 tick=%d eye=%.1f,%.1f,%.1f",
          static_cast<int>(g_playback.tick), g_scenePovEye.eye[0],
          g_scenePovEye.eye[1], g_scenePovEye.eye[2]);
      }
      // T10 diagnostic camera, applied EVERY frame rather than once: the
      // one-shot apply after the world upload lost to an ordering this file
      // could not see -- three different --debug-camera positions captured
      // byte-identical default-orbit frames. Idempotent per frame, like the
      // vis clip above: the same numbers every frame cannot drift, and a
      // capture at tick 2000 is thousands of frames past the upload that
      // validates the conversion constants.
      // T84: one predicate, one write site -- a frame is drawn with the
      // diagnostic pose even if an ordering between the scene tick and this
      // line cleared the demo view.
      applyDiagnosticView(renderer);
      traceCheckpoint("scene: observer done");
      const bool snapshotDrawable = entitySnapshotStatus == tf2::native::EntitySnapshotQueryStatus::Available
          || entitySnapshotStatus == tf2::native::EntitySnapshotQueryStatus::Checkpoint;
      g_perfMilestones.lastSnapshotDrawable = snapshotDrawable;
      // §17.3: the reading belongs to the entity the CAMERA is looking through, not
      // to the demo's last view entity. On a demo recorded from a spectator that
      // view entity is the spectator itself and never moves -- over an 18000-tick
      // capture the trace said viewEntity=1 on every frame -- so the readout kept
      // saying "HP 1  AMMO ? / ?" while the name beside it followed the spectate
      // target and changed with every handover. observedPlayer is the same
      // camera-entity answer the first-person paths already use (POV eye when the
      // lens is inside a player, otherwise the relay's director target), so the
      // readout and the view cannot disagree. With no camera entity resolved the
      // workspace keeps its old order, and playback falls back to the name line's
      // own source (director target when focused, else the last view entity).
      // §17.3b: the arms that place the camera (first person, --chase-camera, the
      // workspace chase) now publish the entity they placed it behind. While one of
      // those contexts is active the readout takes that answer, because it is the
      // camera the frame is drawn with; in every other context the member is stale
      // and the old order below still decides.
      const bool workspaceChaseMode = primaryPaneChaseEnabled
        && g_cameraMode.mode() == tf2::native::CameraMode::ThirdPerson;
      const bool poseNamedEntity = chaseCameraActive() || workspaceChaseMode;
      // The workspace chase publishes from the DRAW site (:23569), which runs after
      // this scene-tick join, so on the first frame of the mode the member below is
      // still the previous answer. Read the pose source here instead, with the same
      // two arms the draw site uses, so the two cannot disagree even on that frame.
      const std::int32_t hudPoseEntity = workspaceChaseMode
        ? (g_cameraDemoViewUsable && g_scenePovEye.hasOrigin
            ? static_cast<std::int32_t>(g_scenePovEye.entityIndex)
            : g_spectateDirector.targetIndex())
        : (poseNamedEntity ? g_hudPoseEntity : -1);
      const std::int32_t hudTargetEntity = hudPoseEntity >= 0
        ? hudPoseEntity
        : (observedPlayer >= 0
        ? observedPlayer
        : (g_workspaceCameraEnabled
            ? g_spectateDirector.targetIndex()
            : (g_spectateDirector.focusValid() && g_spectateDirector.targetIndex() >= 1
                ? g_spectateDirector.targetIndex()
                : demoNetworkSummary.lastViewEntity)));
      workspaceHudEntity = snapshotDrawable ? hudTargetEntity : -1;
      {
        static std::uint64_t s_hudCacheGen = 0;
        static std::int32_t s_hudCacheSceneTick = -2;
        static std::int32_t s_hudCacheResolvedTick = -2;
        static std::int32_t s_hudCacheTarget = -2;
        static bool s_hudCacheDrawable = false;
        static bool s_hudCacheValid = false;
        static tf2::native::PlaybackHudState s_hudCacheState{};
        const bool hudCacheHit = s_hudCacheValid && sceneTickKnown
          && s_hudCacheGen == g_demoSessionGeneration
          && s_hudCacheSceneTick == sceneTick
          && s_hudCacheResolvedTick == resolvedSceneTick
          && s_hudCacheTarget == hudTargetEntity
          && s_hudCacheDrawable == snapshotDrawable;
        if (hudCacheHit) {
          hudState = s_hudCacheState;
        } else {
          hudState = snapshotDrawable
            ? tf2::native::readPlaybackHud(currentEntityStates, hudTargetEntity)
            : tf2::native::PlaybackHudState{};
          s_hudCacheGen = g_demoSessionGeneration;
          s_hudCacheSceneTick = sceneTickKnown ? sceneTick : -2;
          s_hudCacheResolvedTick = resolvedSceneTick;
          s_hudCacheTarget = hudTargetEntity;
          s_hudCacheDrawable = snapshotDrawable;
          s_hudCacheState = hudState;
          s_hudCacheValid = sceneTickKnown;
        }
      }
      // In POV demos, DT_LocalWeaponData (m_iClip1) and DT_LocalPlayerExclusive
      // (m_iAmmo) are only networked for the recorder, never for other players.
      // Hide clip & reserve ammo numbers for all non-recorder POV players.
      const bool povNonRecorderTarget =
        g_recordingClassification.kind == tf2::native::DemoRecordingKind::Pov
        && hudTargetEntity > 0
        && (g_recordingClassification.recorderEntityIndex > 0
            ? (hudTargetEntity != g_recordingClassification.recorderEntityIndex)
            : !hudState.clipKnown);
      if (povNonRecorderTarget) {
        hudState.clipKnown = false;
        hudState.reserveAmmoKnown = false;
        hudState.clip = -1;
        hudState.reserveAmmo = -1;
      }
      // Evidence for the gate: names the entity the reading came from and what was
      // read from it, so "the readout follows the name line" is assertable from a trace.
      traceFmt("hud: target entity=%d spectateTarget=%d focusValid=%d health=%d healthKnown=%d clip=%d clipKnown=%d reserve=%d reserveKnown=%d",
        static_cast<int>(hudTargetEntity), static_cast<int>(g_spectateDirector.targetIndex()),
        g_spectateDirector.focusValid() ? 1 : 0,
        static_cast<int>(hudState.health), hudState.healthKnown ? 1 : 0,
        static_cast<int>(hudState.clip), hudState.clipKnown ? 1 : 0,
        static_cast<int>(hudState.reserveAmmo), hudState.reserveAmmoKnown ? 1 : 0);
      hudEffectsDue = sceneTickKnown ? effectTimeline.countThrough(sceneTick) : 0;
      static thread_local std::vector<tf2::native::FxRibbon> sentryLasers;
      sentryLasers.clear();
      if (sceneTickResolved) {
        const bool ovOn = g_overlayToggle.enabled();
        const bool dmgOn = renderer.settings().showDamageNumbers;
        static double s_cachedSceneTextEntryTick = -1.0;
        const bool subTickChanged = std::abs(sceneEntryTick - s_cachedSceneTextEntryTick) >= 0.25;
        if (!cachedSceneTextValid || cachedSceneTextTick != sceneTick || subTickChanged
            || cachedSceneTextOverlay != ovOn
            || cachedSceneTextStack != g_stackDamageNumbers || cachedSceneTextDamage != dmgOn) {
          hudUpdateSceneText(renderer, demoNetworkSummary, currentEntityStates, damageEvents,
            sceneTick, sceneEntryTick, firstPacketTick, g_playback.tickRate,
            ovOn, g_stackDamageNumbers, readIntSlot, playerVisibilityAtTick,
            &g_recordingClassification);
          cachedSceneTextValid = true;
          cachedSceneTextTick = sceneTick;
          s_cachedSceneTextEntryTick = sceneEntryTick;
          cachedSceneTextOverlay = ovOn;
          cachedSceneTextStack = g_stackDamageNumbers;
          cachedSceneTextDamage = dmgOn;
        }
      } else {
        cachedSceneTextValid = false;
        renderer.setSceneText({});
      }
      traceFmt("scene: hud fxDue=%d drawable=%d", static_cast<int>(hudEffectsDue),
        snapshotDrawable ? 1 : 0);
      const double sm5T1 = pacingNowMs();
      sm5SnapInterpMs = sm5T1 - sm5T0;
      double sm5T4 = sm5T1;
