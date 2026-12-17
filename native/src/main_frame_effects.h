// Extracted from main.cpp: per-frame projectile/particle timelines, P4 gameplay-effects draw list & upload timings.
      if (g_workspaceCameraEnabled && !persistent.render.projectileTrajectory) {
        renderer.setProjectileTimeline({}, sceneTick);
      } else {
        renderer.setProjectileTimeline(demoNetworkSummary.projectileTimeline, sceneTick);
      }
      renderer.setCpuParticleTimeline(demoNetworkSummary.projectileTimeline, sceneTick);
      // ---- P4: the gameplay-effects draw list ----------------------------------
      if (tf2::native::main_internal::g_cliGameplayFx || (interactivePlayback && sceneTickKnown)
          || !sentryLasers.empty()) {
        const unsigned fxParts = tf2::native::main_internal::g_cliGameplayFxParts;
        tf2::native::FxBuildOptions fxOptions;
        fxOptions.beam = (fxParts & tf2::native::main_internal::kGameplayFxPartBeam) != 0u;
        fxOptions.flame = (fxParts & tf2::native::main_internal::kGameplayFxPartFlame) != 0u;
        fxOptions.kritz = (fxParts & tf2::native::main_internal::kGameplayFxPartKritz) != 0u;
        fxOptions.uberAura = (fxParts & tf2::native::main_internal::kGameplayFxPartUber) != 0u;
        tf2::native::GameplayFxDrawList fxList;
        if (tf2::native::main_internal::g_cliGameplayFx && g_gameplayFxReadingValid && sceneTickKnown) {
          fxList = tf2::native::buildGameplayFxDrawList(g_gameplayFxReading, sceneTick, fxOptions);
        }
        if (!sentryLasers.empty()) {
          fxList.enabled = true;
          fxList.tick = sceneTick;
          fxList.ribbons.insert(fxList.ribbons.end(), sentryLasers.begin(), sentryLasers.end());
        }
        if (interactivePlayback && sceneTickKnown) {
          const int trailTicks = tf2::native::trajectoryLingerTicks(280, g_playback.tickRate);
          for (const auto& row : tf2::native::queryProjectileTracksInRange(
                demoNetworkSummary, sceneTick - trailTicks, sceneTick)) {
            if (row.classId < 0 || (row.tick % 3) != 0
                || static_cast<std::size_t>(row.classId) >= demoNetworkSummary.serverClassSchemas.size()) continue;
            if (tf2::native::isEntityCulledOutOfPvs(g_recordingClassification, demoNetworkSummary,
                  row.entityIndex, sceneTick, &sceneDormantByIndex, &currentEntityStates)) continue;
            const auto& projectileClass = demoNetworkSummary.serverClassSchemas[row.classId].name;
            if (projectileClass != "CTFProjectile_Rocket"
                && projectileClass != "CTFProjectile_SentryRocket") continue;
            const float age = static_cast<float>(sceneTick - row.tick) / std::max(1, trailTicks);
            tf2::native::FxSprite smoke;
            std::copy_n(row.origin, 3, smoke.center);
            smoke.radius = 6.0f + 14.0f * age;
            smoke.color[0] = 0.76f;
            smoke.color[1] = 0.73f;
            smoke.color[2] = 0.70f;
            smoke.color[3] = 0.32f * (1.0f - age);
            smoke.blend = tf2::native::FxBlend::Alpha;
            fxList.sprites.push_back(smoke);
            fxList.enabled = true;
            fxList.tick = sceneTick;
          }
          // v0.1.5: RED/BLU spherical explosion FX for rockets, stickies, and grenades.
          // Pop-in (~0.06s) followed by quadratic fade-out (~0.32s), total ~0.38s matching TF2.
          const int explosionTicks = std::max(
            1, static_cast<int>(std::lround(0.38 * g_playback.tickRate)));
          for (const auto& ev : demoNetworkSummary.projectileTimeline) {
            if (!ev.hasOrigin) continue;
            if (ev.className != "CTETFExplosion" && ev.className != "CTEExplosion") continue;
            const std::int32_t dt = sceneTick - ev.tick;
            if (dt < 0 || dt > explosionTicks) continue;
            std::int32_t team = 0;
            if (ev.hasOwner && ev.owner >= 1) {
              const std::size_t ownerSlot = static_cast<std::size_t>(ev.owner);
              if (ownerSlot < currentEntityStates.size() && currentEntityStates[ownerSlot].classId >= 0) {
                const auto& props = currentEntityStates[ownerSlot].properties;
                auto it = props.find("m_iTeamNum");
                if (it == props.end()) it = props.find("DT_BaseEntity.m_iTeamNum");
                if (it != props.end() && it->second.type == tf2::native::SendPropType::Int) {
                  team = static_cast<std::int32_t>(it->second.intValue);
                }
              }
            }
            if (team != 2 && team != 3) {
              float bestDistSq = 240.0f * 240.0f;
              for (const auto& prow : tf2::native::queryProjectileTracksInRange(
                     demoNetworkSummary, ev.tick - 12, ev.tick + 2)) {
                std::int32_t pteam = prow.hasTeam ? static_cast<std::int32_t>(prow.teamRaw) : 0;
                if (pteam != 2 && pteam != 3 && prow.hasOwner && prow.ownerIndex >= 1
                    && static_cast<std::size_t>(prow.ownerIndex) < currentEntityStates.size()) {
                  const auto& props = currentEntityStates[prow.ownerIndex].properties;
                  auto it = props.find("m_iTeamNum");
                  if (it == props.end()) it = props.find("DT_BaseEntity.m_iTeamNum");
                  if (it != props.end() && it->second.type == tf2::native::SendPropType::Int) {
                    pteam = static_cast<std::int32_t>(it->second.intValue);
                  }
                }
                if (pteam != 2 && pteam != 3) continue;
                const float dx = prow.origin[0] - ev.origin[0];
                const float dy = prow.origin[1] - ev.origin[1];
                const float dz = prow.origin[2] - ev.origin[2];
                const float d2 = dx * dx + dy * dy + dz * dz;
                if (d2 < bestDistSq) {
                  bestDistSq = d2;
                  team = pteam;
                }
              }
            }
            const float t = static_cast<float>(dt) / static_cast<float>(explosionTicks);
            float fade = 0.0f;
            float scale = 1.0f;
            if (t < 0.16f) {
              fade = t / 0.16f;
              scale = 0.35f + 0.65f * fade;
            } else {
              const float u = (t - 0.16f) / 0.84f;
              fade = (1.0f - u) * (1.0f - u);
              scale = 1.0f + 0.30f * u;
            }
            const float baseR = ev.hasRadius
              ? std::clamp(static_cast<float>(ev.radius) * 0.42f, 40.0f, 96.0f)
              : 64.0f;
            tf2::native::FxSprite outer{};
            std::copy_n(ev.origin, 3, outer.center);
            outer.radius = baseR * scale;
            outer.blend = tf2::native::FxBlend::Alpha;
            tf2::native::FxSprite core{};
            std::copy_n(ev.origin, 3, core.center);
            core.radius = baseR * 0.56f * scale;
            core.blend = tf2::native::FxBlend::Additive;
            if (team == 2) {
              outer.color[0] = 0.96f; outer.color[1] = 0.24f; outer.color[2] = 0.16f;
              core.color[0] = 1.00f; core.color[1] = 0.72f; core.color[2] = 0.40f;
            } else if (team == 3) {
              outer.color[0] = 0.18f; outer.color[1] = 0.56f; outer.color[2] = 0.98f;
              core.color[0] = 0.62f; core.color[1] = 0.88f; core.color[2] = 1.00f;
            } else {
              outer.color[0] = 1.00f; outer.color[1] = 0.56f; outer.color[2] = 0.16f;
              core.color[0] = 1.00f; core.color[1] = 0.90f; core.color[2] = 0.64f;
            }
            outer.color[3] = 0.72f * fade;
            core.color[3] = 0.85f * fade * (1.0f - 0.35f * t);
            fxList.sprites.push_back(outer);
            fxList.sprites.push_back(core);
            fxList.enabled = true;
            fxList.tick = sceneTick;
          }
        }
        char fxLine[256];
        std::snprintf(fxLine, sizeof(fxLine),
          "fx: list beams=%zu charged=%zu flames=%zu airblasts=%zu kritz=%zu auras=%zu skippedNoOrigin=%zu",
          fxList.beams, fxList.chargedBeams, fxList.flames, fxList.airblasts, fxList.kritzSparks,
          fxList.auras, fxList.skippedNoOrigin);
        if (g_gameplayFxLastListLine != fxLine) {
          g_gameplayFxLastListLine = fxLine;
          traceFmt("%s tick=%d sprites=%zu ribbons=%zu", fxLine, static_cast<int>(sceneTick),
            fxList.sprites.size(), fxList.ribbons.size());
        }
        // P4 evidence: where the sprites actually sit, in map units, on EVERY
        // frame rather than only when the counts change. A camera aimed at the
        // aura has to be aimed at the position the captured frame used, and the
        // counts stay equal across the whole charge while the sprite moves with
        // its player -- so the change-gated line above cannot answer that
        // question, and the last one in the trace is the frame on disk.
        for (std::size_t spriteIndex = 0; spriteIndex < fxList.sprites.size() && spriteIndex < 8u;
             ++spriteIndex) {
          const tf2::native::FxSprite& sprite = fxList.sprites[spriteIndex];
          traceFmt("fx: sprite i=%zu x=%.2f y=%.2f z=%.2f r=%.2f blend=%d a=%.3f",
            spriteIndex, static_cast<double>(sprite.center[0]),
            static_cast<double>(sprite.center[1]), static_cast<double>(sprite.center[2]),
            static_cast<double>(sprite.radius), static_cast<int>(sprite.blend),
            static_cast<double>(sprite.color[3]));
        }
        renderer.setGameplayFx(fxList);
      }
      hudTrailVertices = renderer.projectileVertexCount();
      // T53: the observed trajectory pass, fed from the retained per-tick rows
      // rather than from the TempEntity generation events above. Separate call,
      // separate buffer, separate reading -- the line above keeps its exact
      // behaviour so a recording whose projectiles have no observed rows still
      // draws the way it always did.
      //
      // OFF BY DEFAULT. When the setting is false this block submits nothing, and
      // setProjectileTrackPoints with an empty list leaves the pass with zero
      // vertices, so the frame is what it was before this feature existed.
      hudTrajectoryPoints = 0;
      hudTrajectoryVertices = 0;
      if (persistent.render.projectileTrajectory) {
        tf2::native::TrajectoryBuildRequest trackRequest;
        trackRequest.selectedPlayerEntity = persistent.render.selectedPlayerEntity;
        trackRequest.lingerMs = persistent.render.trajectoryLingerMs;
        trackRequest.lowQuality =
          persistent.render.trajectoryQuality == tf2::native::RenderSettings::TrajectoryQuality::Low;
        trackRequest.tickRate = g_playback.tickRate;
        auto track = tf2::native::buildProjectileTrajectoryPoints(
          demoNetworkSummary, sceneTick, trackRequest, &hudTrajectoryStats);
        track.erase(std::remove_if(track.begin(), track.end(), [&](const auto& pt) {
          return tf2::native::isEntityCulledOutOfPvs(g_recordingClassification, demoNetworkSummary,
            pt.entityIndex, sceneTick, &sceneDormantByIndex, &currentEntityStates);
        }), track.end());
        // Counted before the upload, so "how many rows the quality tier sampled"
        // is a reading even when the pass then draws nothing.
        hudTrajectoryPoints = track.size();
        renderer.setProjectileTrackPoints(track, sceneTick);
      } else {
        renderer.setProjectileTrackPoints({}, sceneTick);
      }
      hudTrajectoryVertices = renderer.projectileTrackVertexCount();
      // A15: hitscan bullet tracers, fed from the decoded CTEFireBullets events
      // and independent of the observed projectile track above. When the setting
      // is false the list is empty and setBulletTracerSegments leaves the pass
      // with zero vertices, so the frame is what it was before this feature.
      {
        tf2::native::BulletTracerBuildRequest tracerRequest;
        tf2::native::BulletTracerBuildStats tracerStats{};
        std::vector<tf2::native::BulletTracerSegment> tracerSegments;
        if (persistent.render.bulletTracer && sceneTickKnown) {
          tracerSegments = tf2::native::buildBulletTracerSegments(
            effectTimeline, currentEntityStates, sceneTick,
            static_cast<double>(g_playback.tickRate), tracerRequest, &tracerStats,
            displayMap.valid ? &displayMap : nullptr);
        }
        renderer.setBulletTracerSegments(tracerSegments, sceneTick);
        traceFmt("tracer: tick=%d segments=%zu window=%d events=%zu expired=%zu missing=%zu filter=%zu",
          static_cast<int>(sceneTick), tracerSegments.size(),
          static_cast<int>(tracerStats.windowTicks), tracerStats.eventsInWindow,
          tracerStats.skippedExpired, tracerStats.skippedMissingFields,
          tracerStats.skippedFilter);
      }
      if (interactivePlayback && !pendingSceneAttach.empty()) {
        std::sort(pendingSceneAttach.begin(), pendingSceneAttach.end(),
          [](const AttachCandidateRequest& lhs, const AttachCandidateRequest& rhs) {
            if (lhs.visibilityTier != rhs.visibilityTier) return lhs.visibilityTier < rhs.visibilityTier;
            const auto lhsRank = static_cast<int>(lhs.priority);
            const auto rhsRank = static_cast<int>(rhs.priority);
            if (lhsRank != rhsRank) return lhsRank < rhsRank;
            if (lhs.distSq != rhs.distSq) return lhs.distSq < rhs.distSq;
            return lhs.ownerEntity < rhs.ownerEntity;
          });
        dedupedAttachQueue.clear();
        dedupedAttachQueue.reserve(pendingSceneAttach.size());
        std::unordered_set<std::string> seenAttachKeys;
        for (auto& cand : pendingSceneAttach) {
          const std::string key = (cand.isCosmetic ? "C:" : "W:") + cand.normalizedPath;
          if (!seenAttachKeys.insert(key).second) continue;
          if (asyncAttach.worker.valid() && asyncAttach.inFlightNormalized == cand.normalizedPath
              && asyncAttach.inFlightIsCosmetic == cand.isCosmetic) {
            continue;
          }
          dedupedAttachQueue.push_back(std::move(cand));
        }
        if (!dedupedAttachQueue.empty()) {
          const auto& top = dedupedAttachQueue.front();
          const std::string queueSig = std::to_string(dedupedAttachQueue.size()) + "|"
            + top.stage + "|" + std::to_string(top.visibilityTier) + "|" + top.normalizedPath;
          if (queueSig != asyncAttach.lastQueueTraceSignature) {
            asyncAttach.lastQueueTraceSignature = queueSig;
            traceFmt("attach: priority-queue count=%zu top=%s stage=%s tier=%d owner=%d dist=%.0f",
              dedupedAttachQueue.size(), top.normalizedPath.c_str(), top.stage,
              top.visibilityTier, static_cast<int>(top.ownerEntity),
              static_cast<double>(std::sqrt((std::max)(0.0f, top.distSq))));
          }
          if (!asyncAttach.worker.valid()
              && !viewModelCompanion.loading && !viewModelWeaponBody.loading) {
            const bool lowMemCap = renderer.settings().preset == tf2::native::QualityPreset::LowMemory;
            try {
              asyncAttach.inFlightNormalized = top.normalizedPath;
              asyncAttach.inFlightIsCosmetic = top.isCosmetic;
              asyncAttach.worker = std::async(std::launch::async, prepareAttachMeshPayload,
                assets, assetChain, itemSchema.get(), top.modelPath, top.normalizedPath,
                top.priority, lowMemCap, tf2::native::main_internal::g_cliCosmetics,
                top.isCosmetic, top.stage);
              traceFmt("attach: async queued path=%s stage=%s tier=%d owner=%d",
                top.normalizedPath.c_str(), top.stage, top.visibilityTier,
                static_cast<int>(top.ownerEntity));
            } catch (const std::system_error& attachAsyncErr) {
              asyncAttach.inFlightNormalized.clear();
              traceFmt("attach: async unavailable path=%s reason=%s",
                top.normalizedPath.c_str(), attachAsyncErr.what());
            }
          }
        }
      }
      packedInterpolatedSlots = std::move(interpolatedPoseSlots);
      lastSceneTick = g_playback.tick;
      if (g_perfScene.active) {
        const auto& gpuStats = renderer.frameTimingStats();
        const double entityGpuUpMs = gpuStats.uploadEntityMeshMs + gpuStats.uploadEntityTextureMs
          + gpuStats.uploadEntityInstanceMs + gpuStats.uploadEntityBoneMs;
        const double vmGpuUpMs = gpuStats.uploadViewModelMeshMs + gpuStats.uploadViewModelTextureMs
          + gpuStats.uploadViewModelBoneMs;
        traceFmt("perf: scene tick=%d sceneTick=%d snapshotMs=%.2f interpMs=%.2f attachLookupMs=%.2f attachBuildMs=%.2f attachTexDecodeMs=%.2f attachUploadMs=%.2f attachCalls=%zu attachBuilt=%zu vmDecodeMs=%.2f vmBumpMs=%.2f entityUploadMs=%.2f vmUploadMs=%.2f",
          static_cast<int>(g_playback.tick), static_cast<int>(sceneTick),
          g_perfScene.snapshotMs, g_perfScene.interpMs, g_perfScene.attachLookupMs,
          g_perfScene.attachBuildMs, g_perfScene.attachTexDecodeMs, g_perfScene.attachUploadMs,
          g_perfScene.attachCalls, g_perfScene.attachBuilt,
          g_perfScene.vmBaseDecodeMs, g_perfScene.vmBumpDecodeMs,
          entityGpuUpMs, vmGpuUpMs);
      }
      const double sm5T5 = pacingNowMs();
      sm5UploadVmFxMs = sm5T5 - sm5T4;
      traceCheckpoint("scene: done");
