// Modularized from main.cpp: Per-frame HUD/minimap/split-pane/D2D workspace overlay & present pacing
    if (interactivePlayback && !deferWorkspaceScene && g_workspaceCameraEnabled
        && viewModelRenderCompanion && g_playback.paused && !g_timelineReview.active()
        && lastSceneTick >= 0 && g_d2dRuntime.stage() == tf2::native::ShellStage::Workspace) {
      viewModelRequestCache.prewarm(assets, demoNetworkSummary, currentEntityStates, lastSceneTick,
        observedViewModelHand, observedViewModelFov(), viewModelWeaponBodyEnabled && commandWeaponModel.empty());
    }
    // T66 clause 3: the relay runs once per FRAME with the WALL clock, using the
    // last snapshot decoded. While the demo is paused no new snapshot arrives, but
    // the 0.3 s handover keeps moving -- and the trace line keeps printing with
    // the SAME scene tick, which is the reading that proves the clock is not the
    // demo's. Gating this on the tick instead is exactly what a "pause freeze"
    // mutant does; the gate names it.
    if (g_spectatePauseAtTick >= 0 && g_playback.enabled) {
      if (!g_spectatePauseFired && g_playback.tick >= g_spectatePauseAtTick) {
        g_spectatePauseFired = true;
        g_spectatePauseStartedAt = wallSeconds;
        tf2::native::PlaybackRequest pauseRequest;
        pauseRequest.kind = tf2::native::PlaybackRequestKind::SetPaused;
        pauseRequest.paused = true;
        pauseRequest.source = "spectate-pause-at";
        applyPlaybackRequest(pauseRequest);
        traceFmt("spectate: pause-at tick=%d wall=%.6f seconds=%.3f",
          static_cast<int>(g_playback.tick), wallSeconds, g_spectatePauseSeconds);
      } else if (g_spectatePauseFired && wallSeconds - g_spectatePauseStartedAt >= g_spectatePauseSeconds) {
        g_spectatePauseFired = false;
        g_spectatePauseAtTick = -1;
        tf2::native::PlaybackRequest resumeRequest;
        resumeRequest.kind = tf2::native::PlaybackRequestKind::SetPaused;
        resumeRequest.paused = false;
        resumeRequest.source = "spectate-pause-at";
        applyPlaybackRequest(resumeRequest);
        traceFmt("spectate: resume-after tick=%d wall=%.6f", static_cast<int>(g_playback.tick), wallSeconds);
      }
    }
    // N13 step 1: a follow command is applied HERE, because this is the first place
    // in the frame where the slot table, the snapshot verdict and the demo network
    // summary are all in scope at once -- after the scene block built the slots and
    // before the director decides, which is the order design section 7 requires. The
    // queue is drained only when a snapshot exists: having none yet is not a refusal of
    // a command nobody could have applied.
    g_followSnapshotReady = spectateSnapshotDrawable && spectateSceneTick >= 0;
    followReconcile(spectateSlots, g_followSnapshotReady);
    // N13 step 1 revision 2: at most ONE queued command per frame, and only when a
    // snapshot exists -- commands are held, not refused, while there is none. One per
    // frame is what makes a sequence observable: select then next prints two follow:
    // lines on two frames, in argv order.
    if (g_followSnapshotReady) {
      tf2::native::FollowAction queuedAction = tf2::native::FollowAction::None;
      std::int32_t queuedEntity = -1;
      std::int32_t queuedPane = -1;
      if (followQueuePop(queuedAction, queuedEntity, queuedPane)) {
        std::string followReason;
        // U4 step 3: a queued follow command acts on the SELECTED pane. Pane 0
        // keeps the existing handler unchanged; pane 1 has its own director and
        // its own pinned target, so choosing to watch someone in the right pane
        // cannot move the left one.
        // §17.4: a command that names its pane (a click switch, the player-panel
        // select, --pane-follow) lands there; -1 means the command line did not
        // name one, and the pane selected at drain time decides exactly as it did
        // before this change.
        const std::uint32_t queuedTargetPane = queuedPane >= 0
          ? static_cast<std::uint32_t>(queuedPane)
          : (g_paneSplit && g_activePane == 1u ? 1u : 0u);
        if (g_paneSplit && queuedTargetPane == 1u) {
          handlePane1FollowAction(queuedAction, queuedEntity, spectateSlots, followReason);
        } else {
          handleFollowAction(queuedAction, queuedEntity, spectateSlots, followReason);
        }
      }
    }
    const auto isPovRecorderTarget = [&](std::int32_t entity) -> bool {
      return entity > 0
        && g_recordingClassification.kind == tf2::native::DemoRecordingKind::Pov
        && g_recordingClassification.recorderEntityIndex > 0
        && entity == g_recordingClassification.recorderEntityIndex
        && g_povDemoHasRecorderView;
    };
    const auto restorePovRecorderCamera = [&]() {
      g_workspaceFollowOverride = false;
      g_povTargetLeftPvs = false;
      g_povHeldTargetDead = false;
      g_povHoldCamera.valid = false;
      g_povDesiredTargetEntity = -1;
      g_povHeldTargetName.clear();
      g_workspaceDeathCamera.valid = false;
      g_workspaceDeathCamera.observedDead = false;
      g_cameraDemoViewUsable = true;
    };
    if (g_followPendingEntity >= 0) {
      if (isPovRecorderTarget(g_followPendingEntity)) {
        restorePovRecorderCamera();
      } else {
        if (g_workspaceCameraEnabled) {
          g_workspaceFollowOverride = true;
          g_workspaceDeathCamera.valid = false;
        }
        g_spectateDirector.pickManual(g_followPendingEntity);
      }
      g_followPendingEntity = -1;
    }
    // U4 step 3: pane 1's pick is adopted at the same point in the frame as pane
    // 0's, so a --pane-follow or a queued command lands on the same tick. It is
    // held until a snapshot exists, for the same reason the command queue is: the
    // director judges a pick against the slot table, so handing it a pick on a
    // frame that has no snapshot spends it on a rejection nobody asked for.
    if (g_paneSplit && g_pane1PendingPick >= 0 && g_followSnapshotReady) {
      g_pane1PickAwaiting = g_pane1PendingPick;
      g_pane1PickAcceptedBefore = g_pane1Director.manualPicks();
      g_pane1PickRejectedBefore = g_pane1Director.manualRejected();
      g_pane1Director.pickManual(g_pane1PendingPick);
      g_pane1PendingPick = -1;
    }
    const char* followEffect = followCameraEffectName(g_followSnapshotReady);
    const int followPinAccepted = (g_followTarget.entityIndex >= 0
        && g_spectateDirector.targetIndex() == g_followTarget.entityIndex) ? 1 : 0;
    followPublishTrace(demoNetworkSummary, g_sceneResolvedServerTick, false,
      tf2::native::FollowReason::None, followEffect, followPinAccepted);
    const bool tryWorkspacePick = g_workspaceCameraEnabled && g_followSnapshotReady
      && g_spectateManualTarget >= 0;
    const bool manualPickTargetsPovRecorder = tryWorkspacePick && isPovRecorderTarget(g_spectateManualTarget);
    const auto previousManualPicks = g_spectateDirector.manualPicks();
    if (g_spectateManualTarget >= 0 && (!g_workspaceCameraEnabled || g_followSnapshotReady)) {
      if (manualPickTargetsPovRecorder) {
        restorePovRecorderCamera();
      } else {
        g_spectateDirector.pickManual(g_spectateManualTarget);
      }
      g_spectateManualTarget = -1;
    }
    static std::int32_t s_lastPovHoldTarget = -1;
    static std::int32_t s_lastPovHoldTick = -1;
    if (g_recordingClassification.kind == tf2::native::DemoRecordingKind::Pov
        && g_workspaceFollowOverride && g_povDesiredTargetEntity > 0
        && g_povDesiredTargetEntity != g_recordingClassification.recorderEntityIndex
        && spectateSnapshotDrawable) {
      const bool seekJump = (s_lastPovHoldTick >= 0 && spectateSceneTick >= 0
          && (spectateSceneTick < s_lastPovHoldTick || spectateSceneTick - s_lastPovHoldTick > 16));
      if (s_lastPovHoldTarget != g_povDesiredTargetEntity || seekJump) {
        s_lastPovHoldTarget = g_povDesiredTargetEntity;
        g_povHoldCamera.valid = false;
        g_povTargetLeftPvs = false;
        g_povHeldTargetDead = false;
        g_povHeldTargetName.clear();
      }
      s_lastPovHoldTick = spectateSceneTick;
      std::string desiredName;
      for (const auto& row : g_workspacePlayerRows) {
        if (row.entity == g_povDesiredTargetEntity && !row.name.empty()) {
          desiredName = row.name;
          break;
        }
      }
      if (desiredName.empty()) {
        tf2::native::DemoUserInfoEntry identity;
        if (tf2::native::findUserInfoAtTick(demoNetworkSummary, spectateSceneTick,
            static_cast<std::uint32_t>(g_povDesiredTargetEntity - 1), identity)
            && !identity.name.empty()) {
          desiredName = identity.name;
        }
      }
      if (!desiredName.empty()) g_povHeldTargetName = desiredName;
      const bool desiredCulled = tf2::native::isEntityCulledOutOfPvs(
        g_recordingClassification, demoNetworkSummary,
        static_cast<std::size_t>(g_povDesiredTargetEntity), spectateSceneTick,
        &sceneDormantByIndex, &currentEntityStates);
      bool desiredAlive = false;
      if (static_cast<std::size_t>(g_povDesiredTargetEntity) < spectateSlots.size()) {
        const auto& targetSlot = spectateSlots[static_cast<std::size_t>(g_povDesiredTargetEntity)];
        desiredAlive = targetSlot.isPlayer
          && (!targetSlot.hasLifeState || targetSlot.lifeState == 0)
          && (!targetSlot.hasHealth || targetSlot.health > 0)
          && !g_spectateDirector.hidesModel(g_povDesiredTargetEntity);
        if (desiredAlive) g_povHeldTargetDead = false;
      }
      const auto captureTargetEntityPose = [&](WorkspaceCameraPose& outPose) -> bool {
        if (g_povDesiredTargetEntity <= 0
            || static_cast<std::size_t>(g_povDesiredTargetEntity) >= spectateSlots.size()) {
          return false;
        }
        const auto& slot = spectateSlots[static_cast<std::size_t>(g_povDesiredTargetEntity)];
        if (!slot.hasOrigin) return false;
        float viewOffsetZ = 68.0f;
        float pitch = 0.0f;
        float yaw = 0.0f;
        if (static_cast<std::size_t>(g_povDesiredTargetEntity) < currentEntityStates.size()) {
          const auto& st = currentEntityStates[static_cast<std::size_t>(g_povDesiredTargetEntity)];
          if (const auto* vo = tf2::native::findPropertyCandidate(st, "m_vecViewOffset[2]")) {
            const float z = vo->type == tf2::native::SendPropType::Int
              ? static_cast<float>(vo->intValue) : vo->x;
            if (std::isfinite(z) && z > 10.0f && z < 120.0f) viewOffsetZ = z;
          }
          if (const auto* ang = tf2::native::findPropertyCandidate(st, "m_angEyeAngles")) {
            if (std::isfinite(ang->x)) pitch = ang->x;
            if (std::isfinite(ang->y)) yaw = ang->y;
          } else {
            if (const auto* p0 = tf2::native::findPropertyCandidate(st, "m_angEyeAngles[0]")) {
              const float v = p0->type == tf2::native::SendPropType::Int
                ? static_cast<float>(p0->intValue) : p0->x;
              if (std::isfinite(v)) pitch = v;
            }
            if (const auto* p1 = tf2::native::findPropertyCandidate(st, "m_angEyeAngles[1]")) {
              const float v = p1->type == tf2::native::SendPropType::Int
                ? static_cast<float>(p1->intValue) : p1->x;
              if (std::isfinite(v)) yaw = v;
            }
          }
        }
        outPose.valid = true;
        outPose.eye[0] = slot.origin[0];
        outPose.eye[1] = slot.origin[1];
        outPose.eye[2] = slot.origin[2] + viewOffsetZ;
        outPose.pitch = pitch;
        outPose.yaw = yaw;
        return true;
      };
      if (desiredCulled || (g_povTargetLeftPvs && !desiredAlive)) {
        if (!g_povHoldCamera.valid) {
          if (!captureTargetEntityPose(g_povHoldCamera) && g_renderer
              && g_spectateDirector.targetIndex() == g_povDesiredTargetEntity) {
            g_povHoldCamera.valid = g_renderer->cameraPoseMapWorld(
              g_povHoldCamera.eye, g_povHoldCamera.pitch, g_povHoldCamera.yaw);
          }
        }
        g_povTargetLeftPvs = true;
      } else {
        // Keep last pre-cull pose fresh while target is inside PVS so sudden culling holds exact last frame.
        captureTargetEntityPose(g_povHoldCamera);
        if (g_povTargetLeftPvs) {
          g_povTargetLeftPvs = false;
          g_povHeldTargetDead = false;
          g_spectateDirector.pickManual(g_povDesiredTargetEntity);
        }
      }
    } else if (!g_workspaceFollowOverride) {
      s_lastPovHoldTarget = -1;
      s_lastPovHoldTick = -1;
      g_povTargetLeftPvs = false;
      g_povHeldTargetDead = false;
      g_povHoldCamera.valid = false;
      g_povHeldTargetName.clear();
    }
    // Only a resolved snapshot may move the camera: a missing or stale one is not
    // evidence that anybody died.
    if (spectateSnapshotDrawable && spectateSceneTick >= 0) {
      if (g_workspaceDeathCamera.valid && g_workspaceDeathCamera.entityIndex > 0
          && static_cast<std::size_t>(g_workspaceDeathCamera.entityIndex) < spectateSlots.size()) {
        const auto victimEnt = g_workspaceDeathCamera.entityIndex;
        const auto& victimSlot = spectateSlots[static_cast<std::size_t>(victimEnt)];
        const bool victimAlive = victimSlot.isPlayer
          && (!victimSlot.hasLifeState || victimSlot.lifeState == 0)
          && (!victimSlot.hasHealth || victimSlot.health > 0)
          && !g_spectateDirector.hidesModel(victimEnt);
        if (!victimAlive) {
          g_workspaceDeathCamera.observedDead = true;
        } else if (g_workspaceDeathCamera.observedDead
            || (g_workspaceDeathCamera.deathTick >= 0
                && (g_sceneResolvedServerTick < g_workspaceDeathCamera.deathTick
                    || g_sceneResolvedServerTick >= g_workspaceDeathCamera.deathTick + 33))) {
          g_workspaceDeathCamera.valid = false;
          g_workspaceDeathCamera.observedDead = false;
          if (g_recordingClassification.kind == tf2::native::DemoRecordingKind::Pov
              && victimEnt == g_recordingClassification.recorderEntityIndex) {
            g_workspaceFollowOverride = false;
          } else {
            g_spectateDirector.pickManual(victimEnt);
            if (g_recordingClassification.kind == tf2::native::DemoRecordingKind::Pov) {
              g_povDesiredTargetEntity = victimEnt;
              g_povHeldTargetDead = false;
            }
          }
          traceFmt("workspace: respawn-return entity=%d tick=%d", victimEnt, g_sceneResolvedServerTick);
        }
      }
      const double directorSeconds = (captureArmed && captureTick >= 0)
        ? captureDirectorSeconds : wallSeconds;
      g_spectateDirector.setHoldDeadTarget(g_workspaceCameraEnabled);
      if (!g_povTargetLeftPvs && !g_workspaceDeathCamera.valid) {
        g_spectateDirector.update(directorSeconds, spectateSlots,
          (g_workspaceFollowOverride || tryWorkspacePick) ? 0 : spectateDirectorHandle, spectateSceneTick,
          static_cast<double>(g_playback.speed), wallSeconds);
      }
      if (tryWorkspacePick && !manualPickTargetsPovRecorder
          && g_spectateDirector.manualPicks() != previousManualPicks) {
        g_workspaceFollowOverride = true;
        g_workspaceDeathCamera.valid = false;
      }
      // U4 step 3: pane 1's director runs on the SAME snapshot and the same scene
      // tick as pane 0's, which is what keeps the two panes seeking together. The
      // director handle 0 is deliberate: the recording names ONE observer target
      // and that one belongs to pane 0, so pane 1 starts from the stable order or
      // from its own pick and never from the recording's camera.
      if (g_paneSplit) {
        g_pane1Director.update(directorSeconds, spectateSlots, 0, spectateSceneTick,
                               static_cast<double>(g_playback.speed), wallSeconds);
        // The director's verdict on this frame's pick is only readable now.
        if (g_pane1PickAwaiting >= 0) {
          const bool accepted = g_pane1Director.manualPicks() != g_pane1PickAcceptedBefore;
          const bool rejected = !accepted
            && g_pane1Director.manualRejected() != g_pane1PickRejectedBefore;
          traceFmt("pane1Pick: entity=%d accepted=%d rejected=%d target1=%d source=cli",
            static_cast<int>(g_pane1PickAwaiting), accepted ? 1 : 0, rejected ? 1 : 0,
            static_cast<int>(g_pane1Director.targetIndex()));
          g_pane1PickAwaiting = -1;
        }
      }
      // N13 step 1 cannot make a pin outrank the relay's own decision -- that
      // precedence is step 2 -- so a pin the director declines is COUNTED, not
      // forced: followFallbacks is the number saying the pin is not being honoured,
      // and the line printed once per transition names the cause, so a run with
      // fallbacks>0 can never be read as "following works". Read after update()
      // above because the director's answer for this frame only exists once it has
      // decided.
      if (g_followTarget.pinned && g_followTarget.valid
          && g_followState == tf2::native::FollowState::Ok
          && g_spectateDirector.targetIndex() != g_followTarget.entityIndex) {
        ++g_followFallbacks;
        if (!g_followDirectorRefused) {
          g_followDirectorRefused = true;
          // pinAccepted is 0 by construction on THIS line: the branch condition above
          // is the director's target differing from the pin, i.e. the director saying
          // no. No comparison is repeated for a value the branch already decided.
          followPublishTrace(demoNetworkSummary, g_sceneResolvedServerTick, true,
            tf2::native::FollowReason::DirectorRefused,
            followCameraEffectName(g_followSnapshotReady), 0);
        }
      } else if (g_followDirectorRefused) {
        g_followDirectorRefused = false;
      }
    }
    if (g_spectateDirector.focusValid() && !g_povTargetLeftPvs) {
      float spectateFocus[3] = {0.0f, 0.0f, 0.0f};
      g_spectateDirector.focus(spectateFocus);
      if (std::isfinite(spectateFocus[0]) && std::isfinite(spectateFocus[1]) && std::isfinite(spectateFocus[2])) {
        if (g_cameraMode.mode() != tf2::native::CameraMode::FreeLook) {
          renderer.setObserverFocusWorld(spectateFocus[0], spectateFocus[1], spectateFocus[2]);
        }
        // T80/T81: with no usable demo eye, the relay has to place the camera
        // itself. A SourceTV recording names no eye at all, and the shipped
        // orbit is a fraction of the normalized map box -- on the KOTH sample it
        // left the camera at map scale and inside geometry for the whole run.
        // The relay knows which player is being watched and what that player is
        // looking at, so it stands behind them, at eye height, along their view.
        // T84's rule, applied to the relay: a --debug-camera frame is drawn with
        // the diagnostic eye, so a camera the relay writes here would only look
        // like it wins and then lose to the re-statement immediately before the
        // draw (main.cpp, the g_debugCamera block above renderer.draw()). Worse,
        // the failed branch would still hide the followed player, so a
        // diagnostic frame would silently be missing one body. Skip the relay
        // entirely when the diagnostic camera owns the frame.
        if (!g_debugCamera && !chaseCameraActive() && !g_cameraDemoViewUsable
            && g_cameraMode.mode() == tf2::native::CameraMode::FirstPerson) {
          float relayEye[3] = {0.0f, 0.0f, 0.0f};
          float relayAngles[2] = {0.0f, 0.0f};
          // N12-C step 2: the relay asks the camera row track at the tick its
          // snapshot resolved to -- the tick the bodies it draws belong to -- so a
          // row can only describe the player at the moment that player is drawn.
          if (!placeSpectatorView(renderer, currentEntityStates,
                                  g_spectateDirector.targetIndex(), spectateFocus,
                                  relayEye, relayAngles, demoNetworkSummary,
                                  g_sceneResolvedServerTick)) {
            // No readable facing for the target: fall back to the orbit, but at
            // a distance in map units rather than a fraction of the map.
            renderer.setObserverOrbitDistanceWorld(kSpectateOrbitWorldUnits);
            g_spectateCameraHiddenEntity = -1;
          } else if (cameraTraceReady) {
            // T79: this frame IS following the relay's target -- count it as a
            // follow (once per scene tick, the unit the counter is documented in)
            // and publish the pose the frame is drawn with. The decision site
            // above deferred the hold for exactly this case.
            ++g_cameraFollows;
            cameraTraceDeferred = false;
            cameraTraceHasTarget = true;
            cameraTraceEye[0] = relayEye[0];
            cameraTraceEye[1] = relayEye[1];
            cameraTraceEye[2] = relayEye[2];
            cameraTracePitch = relayAngles[0];
            cameraTraceYaw = relayAngles[1];
            cameraTraceSource = "follow";
          }
        } else {
          // A demo eye, or a mode that does not stand in the player. The body the
          // demo eye stands in was already hidden where that eye resolved (the
          // N18-B step 2 block: g_spectateCameraHiddenEntity), because by the time
          // this branch runs the frame's candidate list has long been filtered.
          // Nothing to decide here.
        }
      }
    }
    // U4 step 3: pane 1's camera, applied every frame from the same resolved
    // snapshot the relay above used, so a seek moves both panes on the same tick.
    // Nothing here writes a pane-0 member or counter: the panes share the surface
    // and the snapshot, not the camera. Pane 1 reads the snapshot's origin/facing
    // and its m_vecViewOffset[2] directly (the same fields N12-B reads); the
    // per-tick camera row stays pane 0's privilege because svc_SetView names one
    // observer.
    if (g_paneSplit) {
      const tf2::native::CameraMode pane1Mode = g_pane1CameraMode.mode();
      const std::int32_t pane1Target = g_pane1Director.targetIndex();
      const char* pane1Source = "held";
      int pane1SourceCode = 0;
      float pane1Eye[3] = {0.0f, 0.0f, 0.0f};
      bool pane1Placed = false;
      bool pane1HasFocus = false;
      if (pane1Mode == tf2::native::CameraMode::FirstPerson && !g_debugCamera
          && !chaseCameraActive() && pane1Target >= 0
          && static_cast<std::size_t>(pane1Target) < currentEntityStates.size()) {
        const tf2::native::EntityState& pane1Row =
          currentEntityStates[static_cast<std::size_t>(pane1Target)];
        const tf2::native::ModelInstanceTransform pane1Transform =
          tf2::native::EntityModelResolver::extractTransform(pane1Row);
        const EyeOffsetReading pane1Offset = readFollowEyeOffset(
          pane1Row, demoNetworkSummary, static_cast<std::uint16_t>(pane1Target));
        if (pane1Transform.hasOrigin && pane1Transform.hasAngles && pane1Offset.hasValue) {
          float pane1Forward[3] = {0.0f, 0.0f, 0.0f};
          tf2::native::demoViewForward(pane1Transform.angles[0], pane1Transform.angles[1],
            pane1Forward);
          pane1Eye[0] = pane1Transform.origin[0] - pane1Forward[0] * kSpectatorBackUnits;
          pane1Eye[1] = pane1Transform.origin[1] - pane1Forward[1] * kSpectatorBackUnits;
          pane1Eye[2] = pane1Transform.origin[2] + pane1Offset.z
            - pane1Forward[2] * kSpectatorBackUnits;
          if (std::isfinite(pane1Eye[0]) && std::isfinite(pane1Eye[1])
              && std::isfinite(pane1Eye[2])) {
            renderer.setPaneCameraDemoViewWorld(1u, pane1Eye[0], pane1Eye[1], pane1Eye[2],
              pane1Transform.angles[0], pane1Transform.angles[1]);
            pane1Source = "follow";
            if (pane1Offset.lastWriteTick > g_sceneResolvedServerTick) {
              traceFmt("pane1: recorded eye offset target=%d scene=%d snapshot=%d offsetZ=%.4f offsetTick=%d",
                pane1Target, g_sceneRequestedServerTick, g_sceneResolvedServerTick,
                pane1Offset.z, pane1Offset.lastWriteTick);
            }
            pane1SourceCode = 1;
            pane1Placed = true;
          }
        }
      }
      if (pane1Mode == tf2::native::CameraMode::FirstPerson && !pane1Placed
          && g_pane1Director.focusValid()) {
        // No readable eye for the pane's target: orbit its focus instead of
        // leaving the pane on the last eye it had. A stale first-person pose after
        // a death or a seek is the defect this branch exists to avoid.
        float pane1FocusFallback[3] = {0.0f, 0.0f, 0.0f};
        g_pane1Director.focus(pane1FocusFallback);
        renderer.setPaneCameraFocusWorld(1u, pane1FocusFallback[0], pane1FocusFallback[1],
          pane1FocusFallback[2]);
        pane1Source = "orbit-fallback";
        pane1SourceCode = 3;
        pane1HasFocus = true;
      }
      if (pane1Mode == tf2::native::CameraMode::ThirdPerson && g_pane1Director.focusValid()) {
        float pane1Focus[3] = {0.0f, 0.0f, 0.0f};
        g_pane1Director.focus(pane1Focus);
        if (std::isfinite(pane1Focus[0]) && std::isfinite(pane1Focus[1])
            && std::isfinite(pane1Focus[2])) {
          renderer.setPaneCameraFocusWorld(1u, pane1Focus[0], pane1Focus[1], pane1Focus[2]);
          pane1Eye[0] = pane1Focus[0];
          pane1Eye[1] = pane1Focus[1];
          pane1Eye[2] = pane1Focus[2];
          pane1Source = "focus";
          pane1SourceCode = 2;
          pane1HasFocus = true;
        }
      }
      // §17.4: free-look WASD reaches pane 1 through the same step helper pane 0
      // uses. The pose is pane 1's own (g_pane1FreeCamera): the panes share the
      // surface and the snapshot, never the camera. The pose is seeded from the
      // workspace's current view on the pane's first free-camera input, so
      // selecting the pane leaves its orbit view alone; keys and a left drag
      // engage the free camera, and leaving the mode releases it.
      const bool pane1Focused = g_popout.active
        ? (g_popout.window && GetForegroundWindow() == g_popout.window)
        : (GetForegroundWindow() == window && (g_activePane == 1u
            || g_cameraMode.mode() != tf2::native::CameraMode::FreeLook));
      if (pane1Mode == tf2::native::CameraMode::FreeLook && (g_workspaceCameraEnabled || windowFullscreen())
          && pane1Focused && !isTextFieldFocused()) {
        auto keyDown = [](int key) { return (GetAsyncKeyState(key) & 0x8000) ? 1 : 0; };
        const int forward = keyDown('W') - keyDown('S');
        const int right = keyDown('D') - keyDown('A');
        if (forward != 0 || right != 0) {
          if (!g_pane1FreeCamera.valid) {
            g_pane1FreeCamera.valid = renderer.cameraPoseMapWorld(g_pane1FreeCamera.eye,
              g_pane1FreeCamera.pitch, g_pane1FreeCamera.yaw);
          }
          if (g_pane1FreeCamera.valid) {
            tf2::native::computeFreeCameraStep(g_pane1FreeCamera.eye,
              g_pane1FreeCamera.pitch, g_pane1FreeCamera.yaw, forward, right,
              tf2::native::freeCameraStepDistance(keyDown(VK_SHIFT) != 0,
                forward != 0 && right != 0, static_cast<float>(elapsed)) * g_freeCameraSpeedScale);
          }
        }
      }
      if (pane1Mode == tf2::native::CameraMode::FreeLook && g_pane1FreeCamera.valid) {
        if (g_workspaceFreeDrag && g_freeCamLock.dragPane == 1u) {
          g_freeCameraDampedLook.step(g_pane1FreeCamera.pitch, g_pane1FreeCamera.yaw,
            static_cast<float>(elapsed), interactivePlayback && g_freeCameraSmoothEnabled);
        }
        renderer.setPaneCameraDemoViewWorld(1u, g_pane1FreeCamera.eye[0],
          g_pane1FreeCamera.eye[1], g_pane1FreeCamera.eye[2],
          g_pane1FreeCamera.pitch, g_pane1FreeCamera.yaw);
        pane1Eye[0] = g_pane1FreeCamera.eye[0];
        pane1Eye[1] = g_pane1FreeCamera.eye[1];
        pane1Eye[2] = g_pane1FreeCamera.eye[2];
        pane1Source = "free";
        pane1SourceCode = 4;
      }
      // U4 step 3: a first-person pane stands in its target's eye, so that body must
      // leave the frame's instance list for the same reason pane 0's does. FreeLook
      // and third-person panes watch from outside and hide nothing.
      g_pane1CameraHiddenEntity =
        (pane1Mode == tf2::native::CameraMode::FirstPerson && pane1Placed) ? pane1Target : -1;
      const int pane1ModeCode = static_cast<int>(pane1Mode);
      if (pane1ModeCode != g_pane1TraceMode || pane1Target != g_pane1TraceTarget
          || pane1SourceCode != g_pane1TraceSource
          || g_pane1CameraHiddenEntity != g_pane1TraceHidden) {
        g_pane1TraceMode = pane1ModeCode;
        g_pane1TraceTarget = pane1Target;
        g_pane1TraceSource = pane1SourceCode;
        g_pane1TraceHidden = g_pane1CameraHiddenEntity;
        traceFmt("pane1: mode=%s target=%d eye=%.1f,%.1f,%.1f focus=%d src=%s hidden=%d tick=%d active=%u",
          tf2::native::cameraModeName(pane1Mode), static_cast<int>(pane1Target),
          pane1Eye[0], pane1Eye[1], pane1Eye[2], pane1HasFocus ? 1 : 0, pane1Source,
          static_cast<int>(g_pane1CameraHiddenEntity),
          static_cast<int>(g_sceneResolvedServerTick), g_activePane);
      }
    }
    // A17 (2026-12-02): push this frame's first-person crosshair state before
    // the HUD block consumes it. --debug-camera and chase are FreeLook-class
    // lenses (chaseCameraActive is the same predicate the body-hiding rule
    // uses), so neither may draw the crosshair even when g_cameraMode still
    // reports FirstPerson. --first-person off and --hud-off suppress it.
    const bool shellFsHudHidden = tf2::native::main_internal::uiShellFullscreenActive()
      && !tf2::native::main_internal::uiShellFullscreenHudVisible();
    // §19.2: the reading itself lives in spectateZoomedBody() now -- one
    // definition, two consumers. This arm keeps the answers it has always had;
    // the gesture layer reads the same bit per body and does not come through
    // here (see the note beside the helper).
    std::int32_t sniperZoomedBody = -1;
    const bool sniperZoomed = spectateZoomedBody(sniperZoomedBody, demoNetworkSummary,
      spectateSceneTick);
    const bool overviewOpen = tf2::native::mapOverviewOpen();
    renderer.setSniperZoomed(sniperZoomed && !overviewOpen);
    RECT hudViewport{};
    if (g_d2dShellMode && !windowFullscreen()
        && g_d2dRuntime.stage() == tf2::native::ShellStage::Workspace) {
      RECT client{};
      if (GetClientRect(window, &client) && client.right > 0 && client.bottom > 0) {
        const auto layout = tf2::native::computeWorkspaceLayout(
          static_cast<unsigned>(client.right), static_cast<unsigned>(client.bottom),
          static_cast<float>(GetDpiForWindow(window)) / 96.0f, !g_launcherImport.skipAnalysis,
          g_d2dRuntime.workspacePlayerPanelWidth());
        hudViewport = {static_cast<LONG>(layout.viewport.x), static_cast<LONG>(layout.viewport.y),
          static_cast<LONG>(layout.viewport.right()), static_cast<LONG>(layout.viewport.bottom())};
      }
    }
    RECT crosshairViewport = hudViewport;
    if (interactivePlayback && g_d2dShellMode && g_paneSplit && !g_popout.active
        && renderer.paneLayout() == tf2::native::PaneLayout::Split
        && g_d2dRuntime.stage() == tf2::native::ShellStage::Workspace) {
      const LONG sceneWidth = hudViewport.right - hudViewport.left;
      if (sceneWidth >= 2) {
        // Match Renderer::drawSplit's divider and its full-client fallback.
        crosshairViewport.right = hudViewport.left
          + std::clamp(static_cast<LONG>(sceneWidth * g_workspaceSplitFraction), 1L, sceneWidth - 1L);
      } else {
        RECT client{};
        if (GetClientRect(window, &client) && client.right >= 2 && client.bottom > 0) {
          crosshairViewport = client;
          crosshairViewport.right /= 2;
        }
      }
    }
    hudSetCrosshairViewport(crosshairViewport);
    hudSetThirdPerson(g_cameraMode.mode() == tf2::native::CameraMode::ThirdPerson);
    hudSetCrosshairActive(!sniperZoomed && g_cliFirstPerson && !g_debugCamera && !chaseCameraActive()
      && g_cameraMode.mode() == tf2::native::CameraMode::FirstPerson && !hudOffCli
      && !shellFsHudHidden && !g_workspaceDeathCamera.valid && !overviewOpen,
      window);
    if (!interactivePlayback || elapsed >= targetFrameSeconds) {
      hudSetBroadcastViewport(hudViewport);
      FramePanels framePanels{window, nativeUi, hudState, currentEntityStates,
        demoNetworkSummary, demoHeader, g_spectateDirector,
        hudOffCli, hudLiveCli, captureFramePath, spectateSceneTick,
        cameraTraceReady, cameraTraceDeferred, cameraTraceMode, cameraTraceHasTarget,
        cameraTraceEye, cameraTracePitch, cameraTraceYaw, cameraTraceSource,
        uiUpdateCalls, g_cameraFollows, g_cameraHoldsNoTarget, g_cameraFreezeFrames,
        g_spectateLastTarget, g_spectateLastTransitioning, g_spectateLastProgress,
        g_spectateManualTarget, g_spectateShowCorpses,
        minimapPoseValid, minimapPoseMap, minimapPoseEyeX, minimapPoseEyeY,
        minimapPoseYaw, refreshWindowTitle, titleUpdateCalls, hudMinimapCli
          || (windowFullscreen() && tf2::native::fullscreenMinimapEnabled()),
        g_d2dShellMode ? g_d2dBroadcastEnabled : hudBroadcastCli,
        g_gameplayFxReading, g_gameplayFxReadingValid,
        g_cliHudTimelineEntity,
        workspaceHudEntity,
        workspaceHudEntity >= 1 && (g_spectateDirector.focusValid() || g_recordingClassification.kind == tf2::native::DemoRecordingKind::Pov)};
      pushFramePanels(framePanels);
    }
    writeMetrics(now, false);
    // T50: the acceptance script runs one step per drawn frame, AFTER the scene
    // and HUD updates for that frame and BEFORE the draw, so a step that changes
    // the camera changes the frame that is drawn next -- which is what makes
    // "two jumps to the same bookmark capture the same frame" a statement about
    // the same code path a user takes.
    if (g_cameraScriptMode) {
      if (elapsed >= targetFrameSeconds) runCameraScriptStep();
      if (g_cameraScriptDone) break;
    }
    if (elapsed >= targetFrameSeconds) {
      traceFmt("draw: begin tick=%d frames=%llu", static_cast<int>(g_playback.tick),
        static_cast<unsigned long long>(renderedFrames));
      // A script capture is armed on the frame the step ran, so the frame that
      // is drawn is the frame the step asked for.
      if (g_renderer && g_scriptCapturePending) {
        const std::wstring path(g_scriptCapturePath.begin(), g_scriptCapturePath.end());
        renderer.requestFrameCapture(path);
        g_scriptCapturePending = false;
        ++g_cameraCaptures;
        traceFmt("camera: capture label=%s tick=%d paused=%d frames=%llu path=%s",
          g_scriptCaptureLabel.c_str(), static_cast<int>(g_playback.tick),
          g_playback.paused ? 1 : 0, static_cast<unsigned long long>(renderedFrames),
          g_scriptCapturePath.c_str());
        cameraSnapshot(g_scriptCaptureLabel);
      }
      // T51: the HUD rectangles are re-resolved against the CURRENT client size on
      // the frame that is about to be written. WM_SIZE covers a user resize; this
      // covers the capture path, where a hidden window can bring the first draw at
      // a different size than the one the import resolved against, and where a
      // stale rectangle would make the frame comparison measure the wrong region.
      armCapture(capturePlan);
      if (g_renderer) {
        // T10 diagnostic: the cull mode is a property of the capture, so it is
        // (re)stated with the clip -- idempotent, and the reading the trace
        // prints comes from the renderer after the draw, not from this flag.
        renderer.setWorldBackfaceCull(worldCullGiven ? worldCullRequested : true);
        // T11 diagnostic: same shape for the flat/depth view; the reading is
        // taken from the renderer after the draw.
        renderer.setWorldDebugView(worldDebugView);
      }
      // T8 (2026-10-16) diagnostic, the second half of the pair above: if this
      // fires the error was already set when the frame began, so it came from a
      // load-time upload and the policy is about to kill the program for a
      // resource it had already refused. If the arm above fires but this one
      // never does, Present itself returned the failure.
      if (g_renderer && renderer.lastError() != S_OK) {
        traceFmt("gpu: pre-draw error hresult=0x%08lX drawn=%llu",
          static_cast<unsigned long>(renderer.lastError()),
          static_cast<unsigned long long>(renderedFrames));
      }
      // T84 diagnostic camera, re-stated immediately before the draw: the
      // per-frame apply in the scene tick is not enough. Everything between
      // that tick and this line -- the camera director's pose sync, the orbit
      // pose the relay writes -- can clear the demo view, and a cleared view
      // silently falls back to the orbit camera. Measured before this line
      // existed: two --debug-camera eyes 1500 units apart produced
      // byte-identical frames at the same tick, and the trace still said
      // src=debug, because the trace reports the REQUEST, not the camera the
      // frame was drawn with.
      // Everything between the scene tick and this line can clear the demo
      // view, so the diagnostic pose is re-stated immediately before the draw.
      if (g_renderer) applyDiagnosticView(*g_renderer);
      if (primaryPaneChaseEnabled && g_cameraMode.mode() == tf2::native::CameraMode::ThirdPerson) {
        const auto target = g_spectateDirector.targetIndex();
        if (g_workspaceCameraEnabled || lastWorkspaceChaseTick != g_playback.tick
            || lastWorkspaceChaseTarget != target) {
          lastWorkspaceChaseTick = g_playback.tick;
          lastWorkspaceChaseTarget = target;
          float targetEye[3]{};
          float angles[2]{};
          bool resolved = false;
          // §17.3b: the pose arm below decides WHICH entity the camera is placed
          // behind; this is that decision's identity, handed to applyChaseCamera so
          // it cannot state a different entity than the pose it was given.
          std::int32_t viewEntity = -1;
          if (g_cameraDemoViewUsable && g_scenePovEye.hasOrigin) {
            resolved = true;
            std::copy_n(g_scenePovEye.eye, 3, targetEye);
            std::copy_n(g_workspaceDemoAngles, 2, angles);
            viewEntity = static_cast<std::int32_t>(g_scenePovEye.entityIndex);
          } else if (g_spectateDirector.focusValid() && target >= 0) {
            float focus[3]{};
            g_spectateDirector.focus(focus);
            resolved = placeSpectatorView(renderer, currentEntityStates, target, focus,
              targetEye, angles, demoNetworkSummary, g_sceneResolvedServerTick);
            viewEntity = static_cast<std::int32_t>(target);
          }
          if (g_workspaceCameraEnabled && resolved) {
            if (!workspaceChaseYawValid) {
              workspaceChaseYaw = angles[1];
              workspaceChaseYawValid = true;
            }
            if (!g_cameraDemoViewUsable && viewEntity >= 0
                && static_cast<std::size_t>(viewEntity) < spectateSlots.size()
                && spectateSlots[viewEntity].hasOrigin) {
              const auto& origin = spectateSlots[viewEntity].origin;
              targetEye[0] = origin[0];
              targetEye[1] = origin[1];
              targetEye[2] = origin[2] + g_sceneRelayEye.offsetZ;
            }
          }
          const float yaw = g_workspaceCameraEnabled
            ? workspaceChaseYaw + g_workspaceChaseYawOffset : angles[1];
          const float pitch = g_workspaceCameraEnabled ? g_workspaceChasePitch : 0.0f;
          applyChaseCamera(renderer, targetEye, resolved, pitch, yaw,
            g_sceneResolvedServerTick, viewEntity, -1, "workspace");
          // The workspace chase is the one arm that runs at draw time, so it is also
          // the last word on which entity this frame's pose came from.
          g_hudPoseEntity = g_chaseCameraHasPose ? viewEntity : -1;
        }
        g_spectateCameraHiddenEntity = -1;
        if (g_chaseCameraHasPose) {
          renderer.setObserverDemoViewWorld(g_chaseCameraEye[0], g_chaseCameraEye[1],
            g_chaseCameraEye[2], g_chaseCameraPitch, g_chaseCameraYaw);
        } else {
          renderer.setObserverOrbitDistanceWorld(kSpectateOrbitWorldUnits);
        }
      }
      if ((g_workspaceCameraEnabled || windowFullscreen())
          && g_cameraMode.mode() == tf2::native::CameraMode::FreeLook) {
        auto& camera = g_workspaceFreeCamera;
        if (!camera.valid) camera.valid = renderer.cameraPoseMapWorld(camera.eye, camera.pitch, camera.yaw);
        if (camera.valid) {
          // §17.4: only the selected pane's keys move it. In a single-pane window
          // pane0Steers is constant-true, so this is the run it always was; the
          // arithmetic now comes from the shared helper, with the same expression
          // order (see free_camera_step.h).
          const bool pane0Steers = !g_paneSplit || g_popout.active || g_activePane == 0u
            || g_pane1CameraMode.mode() != tf2::native::CameraMode::FreeLook;
          auto keyDown = [](int key) { return (GetAsyncKeyState(key) & 0x8000) ? 1 : 0; };
          if (pane0Steers && GetForegroundWindow() == window
              && (!isTextFieldFocused() || windowFullscreen())) {
            const int forward = keyDown('W') - keyDown('S');
            const int right = keyDown('D') - keyDown('A');
            tf2::native::computeFreeCameraStep(camera.eye, camera.pitch, camera.yaw,
              forward, right,
              tf2::native::freeCameraStepDistance(keyDown(VK_SHIFT) != 0,
                forward != 0 && right != 0, static_cast<float>(elapsed)) * g_freeCameraSpeedScale);
          }
          if (g_workspaceFreeDrag && g_freeCamLock.dragPane == 0u) {
            g_freeCameraDampedLook.step(camera.pitch, camera.yaw,
              static_cast<float>(elapsed), interactivePlayback && g_freeCameraSmoothEnabled);
          }
          renderer.setObserverDemoViewWorld(camera.eye[0], camera.eye[1], camera.eye[2], camera.pitch, camera.yaw);
        }
      }
      // T52 (2026-11-02): a --world-depth frame clears to black. The depth view
      // writes one scalar into R, G and B, so every non-grey pixel in a real
      // capture was the tinted clear colour showing through where the world drew
      // nothing (measured on a 1264x681 capture: 26.35% of pixels, all exactly
      // 14,18,22 -- the tint, not geometry). "No geometry" now reads as 0 depth
      // instead of as a colour, which is what makes the capture a scalar image
      // and what the occluded region needs in order to tell "behind a wall" from
      // "outside the map". Only the depth view is affected.
      const float clearR = worldDebugView == 2 ? 0.0f : 0.055f;
      const float clearG = worldDebugView == 2 ? 0.0f : 0.07f;
      const float clearB = worldDebugView == 2 ? 0.0f : 0.085f;
      // U4 step 2b: one window, one surface, one frame -- composed from two
      // viewports when --pane-split asked for it. Same clear colour and same demo
      // clock; the panes differ only in the camera each one draws with.
      // D2D shell (plan B): the Direct2D window owns the chrome and, in the
      // workspace, the player/panel surfaces. The legacy D3D HUD would otherwise
      // stay composed and leave stale text over the new window (owner 2026-12-03:
      // residual NAME/HP/RED/BLU text at the top-left). Disabled per frame -- the
      // HUD push above re-enables it, so a one-time call would not hold.
      if (g_d2dShellMode && g_renderer && !windowFullscreen()) {
        if (g_d2dRuntime.stage() == tf2::native::ShellStage::Workspace) {
          const bool workspaceVitalsVisible = !hudOffCli && !g_debugCamera
            && !g_workspaceDeathCamera.valid
            && g_cameraMode.mode() != tf2::native::CameraMode::FreeLook;
          hudApplyWorkspaceOverlays(window, workspaceVitalsVisible ? &hudState : nullptr,
            demoNetworkSummary, workspaceHudEntity, g_playback.tick);
        } else {
          g_renderer->setHudEnabled(false);
        }
      }
      // Test-only (env, no product path): drive the D2D startup flow without a
      // mouse so the workspace smoke can capture two frames. TF2_D2D_AUTO_DEMO
      // opens that recording; the first anomaly row is activated 30 frames later.
      if (g_d2dShellMode) {
        static int d2dAutoStage = 0;
        static int d2dAutoFrames = 0;
        ++d2dAutoFrames;
        if (d2dAutoStage == 0 && !g_playback.enabled) {
          if (const char* autoDemo = std::getenv("TF2_D2D_AUTO_DEMO")) {
            if (*autoDemo) {
              (void)d2dOpenDemoPath(std::filesystem::u8path(autoDemo));
              d2dAutoStage = 1;
            }
          }
        } else if (d2dAutoStage < 2 && g_playback.enabled && d2dAutoFrames > 30
            && std::getenv("TF2_D2D_AUTO_ROW") && !g_analysisResultRows.empty()) {
          (void)d2dActivateRowCallback(nullptr, 0);
          d2dAutoStage = 2;
        }
      }
      g_freeCamLock.syncFrameState(window, g_playback.enabled, g_workspaceSplitDrag,
        g_textFieldFocused, isFreeCamPaneInFreeLook, computeViewportScreenRect, resetFreeCamLookState);
      if (g_workspaceDeathCamera.valid && g_cameraMode.mode() != tf2::native::CameraMode::FreeLook) {
        const auto& hold = g_workspaceDeathCamera;
        renderer.setObserverDemoViewWorld(hold.eye[0], hold.eye[1], hold.eye[2], hold.pitch, hold.yaw);
        g_spectateCameraHiddenEntity = -1;
      } else if (g_povTargetLeftPvs && g_povHoldCamera.valid
                 && g_cameraMode.mode() != tf2::native::CameraMode::FreeLook) {
        renderer.setObserverDemoViewWorld(g_povHoldCamera.eye[0], g_povHoldCamera.eye[1],
          g_povHoldCamera.eye[2], g_povHoldCamera.pitch, g_povHoldCamera.yaw);
        g_spectateCameraHiddenEntity = -1;
      }
      // Read visibility from the final camera, including the death hold pose.
      if (g_renderer) applyWorldVisClip();
      firstPersonGate(renderer);
      gameplayFxFirstPerson(renderer);
      const RECT* sceneViewport = interactivePlayback && hudViewport.right > hudViewport.left
        && hudViewport.bottom > hudViewport.top ? &hudViewport : nullptr;
      renderer.setSceneTextHiddenPlayers(g_spectateCameraHiddenEntity, g_pane1CameraHiddenEntity);
      const auto mode = g_cameraMode.mode();
      const auto watched = g_cameraDemoViewUsable && g_scenePovEye.offsetApplied
        ? static_cast<std::int32_t>(g_scenePovEye.entityIndex) : g_spectateDirector.targetIndex();
      renderer.setSceneDamageObservers(
        (mode == tf2::native::CameraMode::FreeLook || g_debugCamera || g_chaseCamera) ? 0
          : g_workspaceDeathCamera.valid || watched <= 0 ? -1 : watched,
        g_pane1CameraMode.mode() == tf2::native::CameraMode::FreeLook ? 0
          : (std::max)(-1, g_pane1Director.targetIndex()));
      if (interactivePlayback || overviewOpen) {
        const bool workspaceVisible = !g_d2dShellMode || windowFullscreen()
          || g_d2dRuntime.stage() == tf2::native::ShellStage::Workspace;
        renderer.setMapOverviewBlurOpen(g_playback.enabled && workspaceVisible && overviewOpen);
      }
      const double sm5T6 = pacingNowMs();
      sm5PostSceneMs = (sm5UploadVmFxMs > 0.0 || sm5SnapInterpMs > 0.0) ? (sm5T6 - (sm5LoopStartMs + sm5PreSceneMs + sm5SnapInterpMs + sm5BuildInstMs + sm5AttachMs + sm5AnimDrawsMs + sm5UploadVmFxMs)) : (sm5T6 - sm5LoopStartMs);
      const double latencyWaitMs = (interactivePacing && g_renderer) ? renderer.waitForFrameLatency(16u) : 0.0;
      const bool drewFrame = g_renderer && ((g_paneSplit && !g_popout.active)
        ? renderer.drawSplit(clearR, clearG, clearB, sceneViewport, g_workspaceSplitFraction)
        : renderer.draw(clearR, clearG, clearB, sceneViewport));
      if (drewFrame && g_paneSplit && g_popout.active && g_popout.window
          && IsWindowVisible(g_popout.window) && !IsIconic(g_popout.window)
          && renderer.hasPopoutWindow()) {
        renderer.drawPopout(clearR, clearG, clearB);
        updatePopoutWindowTitle();
      }
      if (drewFrame) {
        if (framePacingMonitor.enabled() && interactivePacing && g_playback.enabled && renderedFrames > 0u) {
          const auto& timing = renderer.frameTimingStats();
          tf2::native::FramePacingMonitor::Sample sample;
          sample.frameMs = measuredElapsed * 1000.0;
          tf2::native::setSettingsLiveFrameMs(sample.frameMs);
          sample.interpMs = g_perfScene.interpMs;
          sample.uploadMs = g_perfScene.attachUploadMs
            + timing.uploadEntityMeshMs + timing.uploadEntityTextureMs
            + timing.uploadEntityInstanceMs + timing.uploadEntityBoneMs
            + timing.uploadViewModelMeshMs + timing.uploadViewModelTextureMs + timing.uploadViewModelBoneMs;
          sample.drawPresentMs = timing.drawD3dMs + timing.drawPresentMs;
          sample.uiD2dMs = timing.drawD2dMs;
          sample.latencyWaitMs = latencyWaitMs;
          framePacingMonitor.record(sample);
          ++sm5Samples;
          sm5SumPre += sm5PreSceneMs; sm5SumSnap += sm5SnapInterpMs; sm5SumBuild += sm5BuildInstMs;
          sm5SumAttach += sm5AttachMs; sm5SumAnim += sm5AnimDrawsMs; sm5SumUp += sm5UploadVmFxMs; sm5SumPost += sm5PostSceneMs;
          sm5SumDynBrush += sm5DynBrushMs; sm5SumPlayerAnim += sm5PlayerAnimMs; sm5SumStaticProp += sm5StaticPropMs;
          if (framePacingMonitor.shouldEmitPeriodic(120u)) {
            const std::string line = framePacingMonitor.formatSummaryLine("periodic");
            OutputDebugStringA((line + "\n").c_str());
            std::fprintf(stderr, "%s\n", line.c_str());
            traceFmt("%s", line.c_str());
            if (sm5Samples > 0) {
              const double invS = 1.0 / static_cast<double>(sm5Samples);
              std::fprintf(stderr, "frame-pacing-cpu: n=%d pre=%.2f snapFx=%.2f(db=%.2f) buildInst=%.2f attach=%.2f animDraws=%.2f(pa=%.2f,sp=%.2f) uploadVmFx=%.2f postHud=%.2f sum=%.2f\n",
                sm5Samples, sm5SumPre*invS, sm5SumSnap*invS, sm5SumDynBrush*invS, sm5SumBuild*invS, sm5SumAttach*invS,
                sm5SumAnim*invS, sm5SumPlayerAnim*invS, sm5SumStaticProp*invS, sm5SumUp*invS, sm5SumPost*invS,
                (sm5SumPre+sm5SumSnap+sm5SumBuild+sm5SumAttach+sm5SumAnim+sm5SumUp+sm5SumPost)*invS);
              sm5Samples = 0;
              sm5SumPre = sm5SumSnap = sm5SumBuild = sm5SumAttach = sm5SumAnim = sm5SumUp = sm5SumPost = 0.0;
              sm5SumDynBrush = sm5SumPlayerAnim = sm5SumStaticProp = 0.0;
            }
          }
        }
        if (g_paneSplit && !g_popout.active && sceneViewport) {
          const auto& panes = renderer.paneBoundary();
          if (panes.panes[0].width != reportedWorkspaceLeftWidth
              || panes.panes[1].width != reportedWorkspaceRightWidth) {
            reportedWorkspaceLeftWidth = panes.panes[0].width;
            reportedWorkspaceRightWidth = panes.panes[1].width;
            traceFmt("workspace: split left=%u right=%u height=%u mismatches=0x%x",
              reportedWorkspaceLeftWidth, reportedWorkspaceRightWidth,
              panes.panes[0].height, renderer.paneBoundaryMismatches());
          }
        } else {
          reportedWorkspaceLeftWidth = reportedWorkspaceRightWidth = 0;
        }
        ++renderedFrames;
        if (tf2::native::main_internal::traceActive()) {
          const double nowMs = tf2::native::main_internal::traceNowMs();
          const auto& drawTiming = renderer.frameTimingStats();
          traceFmt("perf: draw frame=%llu tick=%d d3dMs=%.2f d2dMs=%.2f presentMs=%.2f captureMs=%.2f totalDrawMs=%.2f",
            static_cast<unsigned long long>(renderedFrames), static_cast<int>(g_playback.tick),
            drawTiming.drawD3dMs, drawTiming.drawD2dMs, drawTiming.drawPresentMs,
            drawTiming.drawCaptureMs, drawTiming.drawTotalMs);
          if (drawTiming.gpuDrawFrame != 0) {
            traceFmt("perf: gpuDraw submittedFrame=%llu sceneGpuMs=%.3f",
              static_cast<unsigned long long>(drawTiming.gpuDrawFrame), drawTiming.gpuDrawMs);
          }
          if (!g_perfMilestones.firstFrameDone) {
            g_perfMilestones.firstFrameDone = true;
            traceFmt("perf: firstFrame frame=%llu tick=%d sceneTick=%d drawable=%d sinceLaunchMs=%.1f sincePrepMs=%.1f",
              static_cast<unsigned long long>(renderedFrames), static_cast<int>(g_playback.tick),
              static_cast<int>(lastSceneTick), g_perfMilestones.lastSnapshotDrawable ? 1 : 0,
              nowMs, nowMs - g_perfMilestones.prepStartMs);
          }
          if (!g_perfMilestones.firstValidWorldDone && lastSceneTick >= 0
              && g_perfMilestones.lastSnapshotDrawable) {
            g_perfMilestones.firstValidWorldDone = true;
            traceFmt("perf: firstValidWorldFrame frame=%llu tick=%d sceneTick=%d sinceLaunchMs=%.1f sincePrepMs=%.1f",
              static_cast<unsigned long long>(renderedFrames), static_cast<int>(g_playback.tick),
              static_cast<int>(lastSceneTick), nowMs, nowMs - g_perfMilestones.prepStartMs);
          }
          const bool armedNow = renderer.viewModelArmDrawCallCount() > 0
            && renderer.viewModelWeaponDrawCallCount() > 0 && g_perfMilestones.lastVmAnimated;
          if (armedNow && !g_perfMilestones.firstArmedDone) {
            g_perfMilestones.firstArmedDone = true;
            traceFmt("perf: firstArmedFrame frame=%llu tick=%d owner=%d arms=%s weapon=%s sinceLaunchMs=%.1f sincePrepMs=%.1f",
              static_cast<unsigned long long>(renderedFrames), static_cast<int>(g_playback.tick),
              static_cast<int>(g_perfMilestones.lastObservedOwner),
              g_perfMilestones.lastArmsPath.empty() ? "-" : g_perfMilestones.lastArmsPath.c_str(),
              g_perfMilestones.lastWeaponPath.empty() ? "-" : g_perfMilestones.lastWeaponPath.c_str(),
              nowMs, nowMs - g_perfMilestones.prepStartMs);
          }
          if (g_perfMilestones.armedWatchActive) {
            ++g_perfMilestones.armedWatchFrames;
            const bool targetMatched = g_perfMilestones.armedWatchOwner < 0
              || g_perfMilestones.lastObservedOwner == g_perfMilestones.armedWatchOwner;
            if (armedNow && targetMatched) {
              traceFmt("perf: viewmodelArmed source=%s tick=%d owner=%d arms=%s weapon=%s readyMs=%.1f framesWaited=%u",
                g_perfMilestones.armedWatchSource.c_str(), static_cast<int>(g_playback.tick),
                static_cast<int>(g_perfMilestones.lastObservedOwner),
                g_perfMilestones.lastArmsPath.empty() ? "-" : g_perfMilestones.lastArmsPath.c_str(),
                g_perfMilestones.lastWeaponPath.empty() ? "-" : g_perfMilestones.lastWeaponPath.c_str(),
                nowMs - g_perfMilestones.armedWatchStartMs, g_perfMilestones.armedWatchFrames);
              g_perfMilestones.armedWatchActive = false;
            }
          }
        }
        const auto& gameplayFx = renderer.gameplayFxReading();
        if (interactivePlayback && gameplayFx.drew && gameplayFx.viewModelBeamOwner >= 0) {
          traceFmt("workspace: healing beam drawn tick=%d owner=%d ribbons=%zu",
            g_playback.tick, gameplayFx.viewModelBeamOwner, gameplayFx.ribbons);
        }
        // T54: the responsiveness reading, taken where a FRAME exists. The
        // interval is the time since the previous draw (lastFrame is only moved
        // by the draw branch below), so it is a frame interval and not a loop
        // iteration, and the window it lands in is chosen by whether the panel
        // is open -- which is what makes "closed" and "open" the two halves of
        // one measurement rather than two different instruments.
        tf2::native::logsPanelSampleFrame(measuredElapsed * 1000.0);
        // After the draw, not before it: both readings count calls the passes
        // made, and a pass that has not run yet counts as zero. Taken here, the
        // line describes a frame that exists.
        traceWorldDraw();
        traceOutlineDraw();
        // G-2: prove the upright reading measured the matrix the GPU was
        // handed, not merely one built by the same recipe. Consumed and
        // cleared here, so an entity the renderer refused shows as gpu=-
        // rather than as a silent pass.
        if (!g_tracedRowsHashes.empty()) {
          std::size_t rowsChecked = 0;
          std::size_t rowsMismatched = 0;
          std::size_t rowsUnverified = 0;
          std::size_t overlayChecked = 0;
          std::size_t overlayMismatched = 0;
          for (const auto& traced : g_tracedRowsHashes) {
            std::uint32_t uploadedRowsHash = 0;
            const bool uploaded = g_renderer->entityModelUploadedRowsHash(
              traced.entityIndex, uploadedRowsHash);
            // A1d: the silhouette pass's own reading. The body's match= keeps its
            // original meaning; this is a second, independent check that the
            // silhouette was built from the placement the body was drawn with.
            std::uint32_t uploadedOverlayRowsHash = 0;
            const bool overlayUploaded = g_renderer->overlayModelUploadedRowsHash(
              traced.entityIndex, uploadedOverlayRowsHash);
            const bool overlayMatch = overlayUploaded && traced.overlayRowsHash != 0u
              && uploadedOverlayRowsHash == traced.overlayRowsHash;
            if (overlayUploaded) {
              ++overlayChecked;
              if (!overlayMatch) ++overlayMismatched;
            }
            if (!uploaded) {
              ++rowsUnverified;
              if (overlayUploaded) {
                traceFmt("anim: rowscheck ent=%d trace=%08x gpu=- match=0 overlay=%08x overlayMatch=%d",
                  static_cast<int>(traced.entityIndex),
                  static_cast<unsigned>(traced.rowsHash),
                  static_cast<unsigned>(uploadedOverlayRowsHash),
                  overlayMatch ? 1 : 0);
              } else {
                traceFmt("anim: rowscheck ent=%d trace=%08x gpu=- match=0 overlay=- overlayMatch=0",
                  static_cast<int>(traced.entityIndex),
                  static_cast<unsigned>(traced.rowsHash));
              }
              continue;
            }
            const bool match = uploadedRowsHash == traced.rowsHash;
            ++rowsChecked;
            if (!match) ++rowsMismatched;
            if (overlayUploaded) {
              traceFmt("anim: rowscheck ent=%d trace=%08x gpu=%08x match=%d overlay=%08x overlayMatch=%d",
                static_cast<int>(traced.entityIndex),
                static_cast<unsigned>(traced.rowsHash),
                static_cast<unsigned>(uploadedRowsHash),
                match ? 1 : 0,
                static_cast<unsigned>(uploadedOverlayRowsHash),
                overlayMatch ? 1 : 0);
            } else {
              traceFmt("anim: rowscheck ent=%d trace=%08x gpu=%08x match=%d overlay=- overlayMatch=0",
                static_cast<int>(traced.entityIndex),
                static_cast<unsigned>(traced.rowsHash),
                static_cast<unsigned>(uploadedRowsHash),
                match ? 1 : 0);
            }
          }
          traceFmt("anim: rowscheck summary checked=%zu mismatched=%zu unverified=%zu overlayChecked=%zu overlayMismatched=%zu",
            rowsChecked, rowsMismatched, rowsUnverified, overlayChecked, overlayMismatched);
          g_tracedRowsHashes.clear();
        }
        // F0-c: the renderer cannot write the trace itself, so the frame that lost a
        // resource says so here. Printed on the frame the totals moved, so a healthy
        // run pays nothing for it.
        if (renderer.resourceRefusals() != tracedResourceRefusals
            || renderer.resourceMapRefusals() != tracedResourceMapRefusals) {
          tracedResourceRefusals = renderer.resourceRefusals();
          tracedResourceMapRefusals = renderer.resourceMapRefusals();
          traceFmt("frame: resource createFailures=%zu mapFailures=%zu drawn=%llu",
            tracedResourceRefusals, tracedResourceMapRefusals,
            static_cast<unsigned long long>(renderedFrames));
        }
      }
      // Emitted on the frame the capture was requested for, so the readings and
      // the bitmap on disk describe the same frame.
      // T51: the HUD pass ordinal and drawn-rect count for the frame on disk.
      // Taken here, after the draw and only on the captured frame, so the reading
      // and the bitmap describe the same frame -- the same rule the two lines
      // below follow for the world and the ViewModel.
      // The size of the frame that was just written, as a reading and not an
      // assumption: the pixel gates compare bitmaps across runs and across
      // playback speeds, and a window that resized itself mid-run (a DPI event, a
      // display change) moves every pixel index while the content stays the same.
      // With --window-size pinned this is a constant; this line proves the capture
      // came out at that size instead of trusting that it did.
      if (captureRequested && g_renderer) {
        traceFmt("capture: frame width=%d height=%d dpi=%u",
          g_renderer->frameWidth(), g_renderer->frameHeight(),
          window ? GetDpiForWindow(window) : 0u);
      }
      if (captureRequested && g_renderer) {
        // U4 step 1: the single-surface pane contract, read from the draw that
        // produced the frame on disk (see native/include/pane_boundary.h). This
        // line is additive: every camera/viewport/depth binding the frame used is
        // printed with whether it still describes ONE surface, so the boundary a
        // second pane has to change is visible before that pane exists.
        const tf2::native::PaneBoundaryReadings pane = g_renderer->paneBoundary();
        traceFmt("pane: draw=%u viewport=%ux%u client=%ux%u targets=%u depth=%u"
          " viewports=%u camera=%s hud=%u scissor=%u mismatches=0x%x",
          pane.drawOrdinal, pane.viewportWidth, pane.viewportHeight,
          pane.clientWidth, pane.clientHeight, pane.renderTargets, pane.depthViews,
          pane.viewports, tf2::native::paneCameraSourceName(pane.camera),
          pane.hudPasses, pane.hudScissorApplied ? 1 : 0,
          g_renderer->paneBoundaryMismatches());
        // N16 (2026-11-23): the rectangles the frame actually bound, one pane at a
        // time, and which layout R8 checked them against. Additive on purpose: the
        // line above is what the existing gates read, so picture in picture gets
        // its own line rather than a wider one.
        traceFmt("pane: layout=%s draw=%u panes=%u p0=%u,%u,%ux%u p1=%u,%u,%ux%u"
          " client=%ux%u mismatches=0x%x",
          tf2::native::paneLayoutName(pane.layout), pane.drawOrdinal, pane.paneCount,
          pane.panes[0].x, pane.panes[0].y, pane.panes[0].width, pane.panes[0].height,
          pane.panes[1].x, pane.panes[1].y, pane.panes[1].width, pane.panes[1].height,
          pane.clientWidth, pane.clientHeight, g_renderer->paneBoundaryMismatches());
      }
      if (captureRequested && g_renderer) {
        // U4 step 2b: the budget readings the split introduced. depthTargets is the
        // surface count (one; panes share it by design through disjoint
        // viewports), depthClears counts every full-surface depth clear in the
        // frame (frame start + the ViewModel pass), passes is the sum of every pass
        // ordinal handed out across the panes, and hud is the number of HUD passes.
        // Those four numbers are what a PIP->four-window budget has to be able to
        // count before it can argue one, and they are on the captured frame.
        const tf2::native::PaneBoundaryReadings panesBudget = g_renderer->paneBoundary();
        // U4 step 3 adds the interaction readings to the same line: which pane
        // the pointer/keyboard is addressing, pane 1's mode and its director's
        // target, the two counters that make "the command reached its pane" a
        // number instead of a claim, and the two bodies the frame's instance list
        // withheld because a camera stands inside them. Everything before active=
        // is step 2b's budget readings, unchanged.
        traceFmt("panes: count=%u viewports=%u depthTargets=%u depthClears=%u passes=%u hud=%u"
          " active=%u mode1=%s target1=%d applies1=%u commands1=%u rejected1=%u"
          " hidden0=%d hidden1=%d",
          g_renderer->paneCountLastFrame(), panesBudget.viewports, panesBudget.renderTargets,
          g_renderer->paneDepthClearsLastFrame(), g_renderer->panePassesLastFrame(),
          panesBudget.hudPasses, g_activePane,
          tf2::native::cameraModeName(g_pane1CameraMode.mode()),
          static_cast<int>(g_pane1Director.targetIndex()), g_pane1ModeApplies,
          g_pane1Commands, g_pane1CommandRejected,
          static_cast<int>(g_spectateCameraHiddenEntity),
          static_cast<int>(g_pane1CameraHiddenEntity));
      }
      const CaptureReportResult captureReport = reportCapture(capturePlan);
      if (captureReport.outcome == CaptureOutcome::Exit) {
        PostQuitMessage(captureReport.exitCode);
        continue;
      }
      lastFrame = now;
      continue;
    }

    LARGE_INTEGER frameWorkEnd{};
    QueryPerformanceCounter(&frameWorkEnd);
    const double frameWorkSeconds = static_cast<double>(frameWorkEnd.QuadPart - now.QuadPart)
      / static_cast<double>(frequency.QuadPart);
    const double remainingFrameMs = (targetFrameSeconds - frameWorkSeconds) * 1000.0;
    const DWORD waitMs = (precisePlaybackPacing && !renderer.settings().vsync)
      ? 0u
      : (precisePlaybackPacing
          ? frameWaiter.waitPrecisely(remainingFrameMs, now, frequency)
          : frameWaiter.wait(remainingFrameMs, now, frequency));
    if (waitMs != 0) {
      ++waitCalls;
      waitMsTotal += waitMs;
    }

    if (g_renderer && renderer.lastError() != S_OK) {
      const HRESULT error = renderer.lastError();
      // T8 (2026-10-16) diagnostic: the policy above can only report which arm
      // it took, so a run that dies here has been naming the branch and never the
      // error. Print the HRESULT itself -- DEVICE_HUNG (0x887A0006) is a device
      // loss the policy does not classify as one, DXGI_ERROR_INVALID_CALL
      // (0x887A0001) is a renderer state bug, and E_INVALIDARG / E_FAIL come
      // from a resource upload or the swap-chain target. `drawn` says whether
      // the failure is the first frame's or a later one's.
      traceFmt("gpu: device-error-policy hresult=0x%08lX drawn=%llu",
        static_cast<unsigned long>(error),
        static_cast<unsigned long long>(renderedFrames));
      if (error == DXGI_ERROR_DEVICE_REMOVED || error == DXGI_ERROR_DEVICE_RESET) {
        if (deviceRecoveryAttempts++ >= 3) {
          traceFmt("gpu: recovery exhausted attempts=%d", deviceRecoveryAttempts);
          MessageBoxW(window,
            L"GPU \u8bbe\u5907\u4e22\u5931\u4e14\u91cd\u8bd5 3 \u6b21\u540e\u4ecd\u672a\u6062\u590d\uff0c\u7a0b\u5e8f\u5c06\u9000\u51fa\u3002",
            L"TF2 Demo Player Native", MB_OK | MB_ICONERROR);
          PostQuitMessage(4);
          continue;
        }
        tf2::native::popout::destroyWindow(g_popout, g_freeCamLock,
          []() { if (g_renderer) g_renderer->detachPopoutWindow(); },
          &releaseFreeCamMouseLock, g_paneSplit, g_activePane);
        renderer.shutdown();
        resetAttachMeshes();
        asyncAttach.readyPayloads.clear();
        worldVisAppliedClusters = {-2, -2};
        if (!renderer.initialize(window) || !reloadGpuResources()) {
          MessageBoxW(window,
            L"GPU \u8bbe\u5907\u91cd\u5efa\u5931\u8d25\uff0c\u7a0b\u5e8f\u5c06\u9000\u51fa\u3002",
            L"TF2 Demo Player Native", MB_OK | MB_ICONERROR);
          PostQuitMessage(2);
        }
      } else {
        wchar_t errBuf[192]{};
        _snwprintf_s(errBuf, _TRUNCATE,
          L"\u6e32\u67d3\u8bbe\u5907\u8fd4\u56de\u9519\u8bef\uff08HRESULT 0x%08lX\uff09\uff0c\u7a0b\u5e8f\u5c06\u9000\u51fa\u3002",
          static_cast<unsigned long>(error));
        MessageBoxW(window, errBuf, L"TF2 Demo Player Native", MB_OK | MB_ICONERROR);
        PostQuitMessage(3);
      }
    }
