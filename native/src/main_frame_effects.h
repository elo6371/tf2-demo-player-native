// Extracted from main.cpp: per-frame projectile/particle timelines, P4 gameplay-effects draw list & upload timings.
      {
        static std::int32_t s_lastFxProjTick = -1;
        static std::uint64_t s_lastFxProjGen = 0;
        static bool s_lastFxTrajOn = false;
        const bool fxTrajOn = !(g_workspaceCameraEnabled && !persistent.render.projectileTrajectory);
        if (renderedFrames == 0u || sceneTick != s_lastFxProjTick
            || g_demoSessionGeneration != s_lastFxProjGen || fxTrajOn != s_lastFxTrajOn) {
          if (!fxTrajOn) {
            renderer.setProjectileTimeline({}, sceneTick);
          } else {
            renderer.setProjectileTimeline(demoNetworkSummary.projectileTimeline, sceneTick);
          }
          renderer.setCpuParticleTimeline(demoNetworkSummary.projectileTimeline, sceneTick);
          s_lastFxProjTick = sceneTick;
          s_lastFxProjGen = g_demoSessionGeneration;
          s_lastFxTrajOn = fxTrajOn;
        }
      }
      // ---- P4: the gameplay-effects draw list ----------------------------------
      {
        static std::int32_t s_lastGpFxTick = -2;
        static std::uint64_t s_lastGpFxGen = 0;
        static unsigned s_lastGpFxParts = 0;
        static bool s_lastGpFxCli = false;
        static bool s_lastGpFxInteractive = false;
        static bool s_lastGpFxValid = false;
        static std::size_t s_lastSentryLaserCount = 0;
        const unsigned curFxParts = tf2::native::main_internal::g_cliGameplayFxParts;
        const bool needGpFxRebuild = !s_lastGpFxValid
          || sentryLasers.size() != s_lastSentryLaserCount
          || s_lastGpFxGen != g_demoSessionGeneration
          || s_lastGpFxTick != sceneTick
          || s_lastGpFxParts != curFxParts
          || s_lastGpFxCli != tf2::native::main_internal::g_cliGameplayFx
          || s_lastGpFxInteractive != interactivePlayback;
      if (needGpFxRebuild && (tf2::native::main_internal::g_cliGameplayFx || (interactivePlayback && sceneTickKnown)
          || !sentryLasers.empty())) {
        const unsigned fxParts = curFxParts;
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
          const auto& allProjSamples = demoNetworkSummary.projectileTrackSamples;
          static std::uint64_t s_rocketClsGen = 0;
          static std::int32_t s_rocketClsId = -1;
          static std::int32_t s_sentryRocketClsId = -1;
          if (s_rocketClsGen != g_demoSessionGeneration) {
            s_rocketClsGen = g_demoSessionGeneration;
            s_rocketClsId = -1;
            s_sentryRocketClsId = -1;
            for (std::size_t ci = 0; ci < demoNetworkSummary.serverClassSchemas.size(); ++ci) {
              const auto& cn = demoNetworkSummary.serverClassSchemas[ci].name;
              if (cn == "CTFProjectile_Rocket") s_rocketClsId = static_cast<std::int32_t>(ci);
              else if (cn == "CTFProjectile_SentryRocket") s_sentryRocketClsId = static_cast<std::int32_t>(ci);
            }
          }
          const auto trailBegin = std::lower_bound(allProjSamples.begin(), allProjSamples.end(), sceneTick - trailTicks,
            [](const tf2::native::ProjectileTrackSample& s, std::int32_t t) { return s.tick < t; });
          const auto trailEnd = std::upper_bound(trailBegin, allProjSamples.end(), sceneTick,
            [](std::int32_t t, const tf2::native::ProjectileTrackSample& s) { return t < s.tick; });
          for (auto trailIt = trailBegin; trailIt != trailEnd; ++trailIt) {
            const auto& row = *trailIt;
            if ((row.classId != s_rocketClsId && row.classId != s_sentryRocketClsId)
                || row.classId < 0 || (row.tick % 3) != 0) continue;
            if (tf2::native::isEntityCulledOutOfPvs(g_recordingClassification, demoNetworkSummary,
                  row.entityIndex, sceneTick, &sceneDormantByIndex, &currentEntityStates)) continue;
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
          const auto& projTimeline = demoNetworkSummary.projectileTimeline;
          const bool projTimelineSorted = projTimeline.size() <= 1u
            || projTimeline.front().tick <= projTimeline.back().tick;
          auto expBegin = projTimeline.begin();
          auto expEnd = projTimeline.end();
          if (projTimelineSorted && !projTimeline.empty()) {
            expBegin = std::lower_bound(projTimeline.begin(), projTimeline.end(), sceneTick - explosionTicks,
              [](const tf2::native::ProjectileTimelineEvent& e, std::int32_t t) { return e.tick < t; });
            expEnd = std::upper_bound(expBegin, projTimeline.end(), sceneTick,
              [](std::int32_t t, const tf2::native::ProjectileTimelineEvent& e) { return t < e.tick; });
          }
          for (auto expIt = expBegin; expIt != expEnd; ++expIt) {
            const auto& ev = *expIt;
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
              const auto& pSamples = demoNetworkSummary.projectileTrackSamples;
              const auto pBegin = std::lower_bound(pSamples.begin(), pSamples.end(), ev.tick - 12,
                [](const tf2::native::ProjectileTrackSample& s, std::int32_t t) { return s.tick < t; });
              const auto pEnd = std::upper_bound(pBegin, pSamples.end(), ev.tick + 2,
                [](std::int32_t t, const tf2::native::ProjectileTrackSample& s) { return t < s.tick; });
              for (auto pIt = pBegin; pIt != pEnd; ++pIt) {
                const auto& prow = *pIt;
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
        s_lastGpFxGen = g_demoSessionGeneration;
        s_lastGpFxTick = sceneTick;
        s_lastGpFxParts = curFxParts;
        s_lastGpFxCli = tf2::native::main_internal::g_cliGameplayFx;
        s_lastGpFxInteractive = interactivePlayback;
        s_lastGpFxValid = sceneTickKnown;
        s_lastSentryLaserCount = sentryLasers.size();
      }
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
      {
        static std::int32_t s_lastTrajTick = -2;
        static std::uint64_t s_lastTrajGen = 0;
        static bool s_lastTrajEnabled = false;
        static std::int32_t s_lastTrajSel = -999;
        static int s_lastTrajLinger = -1;
        static int s_lastTrajQual = -1;
        static bool s_lastTrajValid = false;
        static std::size_t s_lastTrajPoints = 0;
        const int curTrajQual = static_cast<int>(persistent.render.trajectoryQuality);
        const bool trajCacheHit = s_lastTrajValid && sceneTickKnown
          && s_lastTrajGen == g_demoSessionGeneration
          && s_lastTrajTick == sceneTick
          && s_lastTrajEnabled == persistent.render.projectileTrajectory
          && s_lastTrajSel == persistent.render.selectedPlayerEntity
          && s_lastTrajLinger == persistent.render.trajectoryLingerMs
          && s_lastTrajQual == curTrajQual;
        if (trajCacheHit) {
          hudTrajectoryPoints = s_lastTrajPoints;
          hudTrajectoryVertices = renderer.projectileTrackVertexCount();
        } else {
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
            hudTrajectoryPoints = track.size();
            renderer.setProjectileTrackPoints(track, sceneTick);
          } else {
            renderer.setProjectileTrackPoints({}, sceneTick);
          }
          hudTrajectoryVertices = renderer.projectileTrackVertexCount();
          s_lastTrajGen = g_demoSessionGeneration;
          s_lastTrajTick = sceneTick;
          s_lastTrajEnabled = persistent.render.projectileTrajectory;
          s_lastTrajSel = persistent.render.selectedPlayerEntity;
          s_lastTrajLinger = persistent.render.trajectoryLingerMs;
          s_lastTrajQual = curTrajQual;
          s_lastTrajPoints = hudTrajectoryPoints;
          s_lastTrajValid = sceneTickKnown;
        }
      }
      // A15: hitscan bullet tracers, fed from the decoded CTEFireBullets events
      // and independent of the observed projectile track above. When the setting
      // is false the list is empty and setBulletTracerSegments leaves the pass
      // with zero vertices, so the frame is what it was before this feature.
      {
        static const void* s_tracerPropMapPtr = nullptr;
        static std::size_t s_tracerPropSrcCount = 0;
        static std::size_t s_tracerPropMeshCount = 0;
        static std::size_t s_tracerSkyMaskCount = 0;
        static std::vector<tf2::native::TracerStaticPropObb> s_tracerPropObbs;
        if (persistent.render.bulletTracer || persistent.render.playerSightLines) {
          const void* curMapPtr = static_cast<const void*>(&displayMap);
          if (s_tracerPropMapPtr != curMapPtr
              || s_tracerPropSrcCount != displayMap.staticProps.size()
              || s_tracerPropMeshCount != staticPropMeshes.size()
              || s_tracerSkyMaskCount != skyboxStaticProps.size()) {
            s_tracerPropMapPtr = curMapPtr;
            s_tracerPropSrcCount = displayMap.staticProps.size();
            s_tracerPropMeshCount = staticPropMeshes.size();
            s_tracerSkyMaskCount = skyboxStaticProps.size();
            s_tracerPropObbs.clear();
            struct LocalBounds { bool valid = false; float minP[3]{}; float maxP[3]{}; };
            std::vector<LocalBounds> meshBounds(staticPropMeshes.size());
            std::vector<std::uint8_t> meshScanned(staticPropMeshes.size(), 0u);
            s_tracerPropObbs.reserve(displayMap.staticProps.size());
            for (std::size_t idx = 0; idx < displayMap.staticProps.size(); ++idx) {
              const auto& prop = displayMap.staticProps[idx];
              if (prop.solid == 0u) continue;
              if (idx < skyboxStaticProps.size() && skyboxStaticProps[idx] != 0u) continue;
              const auto found = staticPropMeshByPath.find(tf2::native::normalizeModelPath(prop.modelPath));
              if (found == staticPropMeshByPath.end() || found->second >= staticPropMeshes.size()) continue;
              const std::size_t meshIdx = found->second;
              if (meshScanned[meshIdx] == 0u) {
                meshScanned[meshIdx] = 1u;
                const auto& verts = staticPropMeshes[meshIdx].vertices;
                if (!verts.empty()) {
                  LocalBounds b;
                  b.valid = true;
                  for (int a = 0; a < 3; ++a) {
                    b.minP[a] = verts[0].position[a];
                    b.maxP[a] = verts[0].position[a];
                  }
                  for (std::size_t vi = 1u; vi < verts.size(); ++vi) {
                    for (int a = 0; a < 3; ++a) {
                      b.minP[a] = (std::min)(b.minP[a], verts[vi].position[a]);
                      b.maxP[a] = (std::max)(b.maxP[a], verts[vi].position[a]);
                    }
                  }
                  meshBounds[meshIdx] = b;
                }
              }
              const LocalBounds& b = meshBounds[meshIdx];
              if (!b.valid) continue;
              s_tracerPropObbs.push_back(tf2::native::buildTracerStaticPropObb(
                prop.origin, prop.angles, b.minP, b.maxP));
            }
          }
        }
        const std::vector<tf2::native::TracerStaticPropObb>* tracerPropObbsPtr =
          s_tracerPropObbs.empty() ? nullptr : &s_tracerPropObbs;
        static std::int32_t s_lastTracerTick = -2;
        static std::uint64_t s_lastTracerGen = 0;
        static bool s_lastTracerEnabled = false;
        static bool s_lastSightEnabled = false;
        static std::size_t s_lastTracerPropObbCount = 0;
        static bool s_lastTracerValid = false;
        const bool tracerCacheHit = s_lastTracerValid && sceneTickKnown
          && s_lastTracerGen == g_demoSessionGeneration
          && s_lastTracerTick == sceneTick
          && s_lastTracerEnabled == persistent.render.bulletTracer
          && s_lastSightEnabled == persistent.render.playerSightLines
          && s_lastTracerPropObbCount == s_tracerPropObbs.size();
        if (!tracerCacheHit) {
        tf2::native::BulletTracerBuildRequest tracerRequest;
        tf2::native::BulletTracerBuildStats tracerStats{};
        std::vector<tf2::native::BulletTracerSegment> tracerSegments;
        if (persistent.render.bulletTracer && sceneTickKnown) {
          tracerSegments = tf2::native::buildBulletTracerSegments(
            effectTimeline, currentEntityStates, sceneTick,
            static_cast<double>(g_playback.tickRate), tracerRequest, &tracerStats,
            displayMap.valid ? &displayMap : nullptr, tracerPropObbsPtr);
        }
        if (persistent.render.playerSightLines && sceneTickKnown) {
          constexpr float kSightMaxDist = 1200.0f;
          constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
          for (std::size_t slot = 1; slot <= 33 && slot < currentEntityStates.size(); ++slot) {
            if (static_cast<std::int32_t>(slot) == g_spectateCameraHiddenEntity) continue;
            const auto& pState = currentEntityStates[slot];
            if (pState.classId < 0) continue;
            if (!tf2::native::entityDormantShouldDraw(sceneDormantByIndex, slot)) continue;
            const auto* lsProp = tf2::native::findPropertyCandidate(pState, "m_lifeState");
            if (lsProp && lsProp->type == tf2::native::SendPropType::Int && lsProp->intValue != 0) continue;
            const auto pTransform = tf2::native::EntityModelResolver::extractTransform(pState);
            if (!pTransform.hasOrigin) continue;
            float pitch = 0.0f, yaw = 0.0f;
            bool hasEyeAngles = false;
            const auto* eye0 = tf2::native::findPropertyCandidate(pState, "m_angEyeAngles[0]");
            const auto* eye1 = tf2::native::findPropertyCandidate(pState, "m_angEyeAngles[1]");
            if (eye0 && eye0->type == tf2::native::SendPropType::Float
                && eye1 && eye1->type == tf2::native::SendPropType::Float) {
              pitch = eye0->x;
              yaw = eye1->x;
              hasEyeAngles = true;
            } else if (pTransform.hasAngles) {
              pitch = pTransform.angles[0];
              yaw = pTransform.angles[1];
              hasEyeAngles = true;
            }
            if (!hasEyeAngles) continue;
            float eyeZ = 68.0f;
            if (const auto* vo = tf2::native::findPropertyCandidate(pState, "m_vecViewOffset[2]");
                vo && vo->type == tf2::native::SendPropType::Float && vo->x > 10.0f && vo->x < 90.0f) {
              eyeZ = vo->x;
            }
            const float start[3] = {pTransform.origin[0], pTransform.origin[1], pTransform.origin[2] + eyeZ};
            const float pRad = pitch * kDegToRad;
            const float yRad = yaw * kDegToRad;
            const float cp = std::cos(pRad);
            const float dir[3] = {cp * std::cos(yRad), cp * std::sin(yRad), -std::sin(pRad)};
            struct SightRayCacheEntry {
              const void* mapPtr = nullptr;
              std::size_t mapNodes = 0;
              std::size_t mapTris = 0;
              std::size_t propObbs = 0;
              float start[3] = {0.0f, 0.0f, 0.0f};
              float pitch = 0.0f;
              float yaw = 0.0f;
              float clippedDist = kSightMaxDist;
              bool valid = false;
            };
            static std::array<SightRayCacheEntry, 34> s_sightRayCache{};
            const void* curMapPtr = displayMap.nodes.empty() ? nullptr : static_cast<const void*>(displayMap.nodes.data());
            const std::size_t curMapNodes = displayMap.nodes.size();
            const std::size_t curMapTris = displayMap.triangles.size();
            const std::size_t curPropObbs = s_tracerPropObbs.size();
            float clippedDist = kSightMaxDist;
            auto& cacheSlot = s_sightRayCache[slot < s_sightRayCache.size() ? slot : 0u];
            const bool cacheHit = slot < s_sightRayCache.size()
              && cacheSlot.valid
              && cacheSlot.mapPtr == curMapPtr
              && cacheSlot.mapNodes == curMapNodes
              && cacheSlot.mapTris == curMapTris
              && cacheSlot.propObbs == curPropObbs
              && std::fabs(cacheSlot.start[0] - start[0]) < 0.05f
              && std::fabs(cacheSlot.start[1] - start[1]) < 0.05f
              && std::fabs(cacheSlot.start[2] - start[2]) < 0.05f
              && std::fabs(cacheSlot.pitch - pitch) < 0.02f
              && std::fabs(cacheSlot.yaw - yaw) < 0.02f;
            if (cacheHit) {
              clippedDist = cacheSlot.clippedDist;
            } else if (displayMap.valid) {
              clippedDist = tf2::native::clipTracerRayToWorld(
                &displayMap, tracerPropObbsPtr,
                start[0], start[1], start[2],
                dir[0], dir[1], dir[2], kSightMaxDist);
              if (slot < s_sightRayCache.size()) {
                cacheSlot.mapPtr = curMapPtr;
                cacheSlot.mapNodes = curMapNodes;
                cacheSlot.mapTris = curMapTris;
                cacheSlot.propObbs = curPropObbs;
                cacheSlot.start[0] = start[0]; cacheSlot.start[1] = start[1]; cacheSlot.start[2] = start[2];
                cacheSlot.pitch = pitch; cacheSlot.yaw = yaw;
                cacheSlot.clippedDist = clippedDist;
                cacheSlot.valid = true;
              }
            }
            std::int32_t team = 0;
            if (const auto* tp = tf2::native::findPropertyCandidate(pState, "m_iTeamNum");
                tp && tp->type == tf2::native::SendPropType::Int) {
              team = static_cast<std::int32_t>(tp->intValue);
            }
            tf2::native::BulletTracerSegment ray{};
            ray.start[0] = start[0]; ray.start[1] = start[1]; ray.start[2] = start[2];
            ray.end[0] = start[0] + dir[0] * clippedDist;
            ray.end[1] = start[1] + dir[1] * clippedDist;
            ray.end[2] = start[2] + dir[2] * clippedDist;
            if (team == 2) {
              ray.color[0] = 1.00f; ray.color[1] = 0.34f; ray.color[2] = 0.28f;
            } else if (team == 3) {
              ray.color[0] = 0.32f; ray.color[1] = 0.68f; ray.color[2] = 1.00f;
            } else {
              ray.color[0] = 0.90f; ray.color[1] = 0.90f; ray.color[2] = 0.92f;
            }
            ray.color[3] = 0.62f;
            ray.endAlpha = 0.10f;
            ray.halfWidth = 0.72f;
            tracerSegments.push_back(ray);
          }
        }
        renderer.setBulletTracerSegments(tracerSegments, sceneTick);
        traceFmt("tracer: tick=%d segments=%zu window=%d events=%zu expired=%zu missing=%zu filter=%zu",
          static_cast<int>(sceneTick), tracerSegments.size(),
          static_cast<int>(tracerStats.windowTicks), tracerStats.eventsInWindow,
          tracerStats.skippedExpired, tracerStats.skippedMissingFields,
          tracerStats.skippedFilter);
        s_lastTracerGen = g_demoSessionGeneration;
        s_lastTracerTick = sceneTick;
        s_lastTracerEnabled = persistent.render.bulletTracer;
        s_lastSightEnabled = persistent.render.playerSightLines;
        s_lastTracerPropObbCount = s_tracerPropObbs.size();
        s_lastTracerValid = sceneTickKnown;
        }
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
