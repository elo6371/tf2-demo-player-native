struct LiveRagdollCapture {
  const tf2::native::AnimationBinding* binding = nullptr;
  std::vector<std::array<float, 12>> boneModelMatrices;
  std::int32_t capturedTick = -1;
};
static std::array<LiveRagdollCapture, 34> s_liveRagdollCaptures{};
static std::uint64_t s_ragdollSessionGen = 0;
if (s_ragdollSessionGen != g_demoSessionGeneration) {
  s_ragdollSessionGen = g_demoSessionGeneration;
  s_liveRagdollCaptures = {};
}
// Modularized from main.cpp: Per-frame entity snapshot, player pose/animation/ragdoll/weapons/cosmetics/projectiles
      if (snapshotDrawable) {
        // TEMP DIAGNOSTIC: the last checkpoint before the unhandled 0xE06D7363
        // is the one above, so the throw is inside this call. Print what() and
        // both sizes before rethrowing, so nothing is hidden by the tracing.
        const auto buildGuarded = [&]() {
          try {
            return tf2::native::EntityModelResolver::buildInstances(
              modelRenderRequests, currentEntityStates, demoNetworkSummary.serverClassSchemas,
              tf2::native::EntityModelResolver::kMaxInstances, &entityFieldCache,
              &demoNetworkSummary.modelPrecache);
          } catch (const std::exception& error) {
            traceFmt("scene: buildInstances THREW %s requests=%zu states=%zu schemas=%zu",
              error.what(), modelRenderRequests.size(), currentEntityStates.size(),
              demoNetworkSummary.serverClassSchemas.size());
            throw;
          } catch (...) {
            traceFmt("scene: buildInstances THREW non-std requests=%zu states=%zu",
              modelRenderRequests.size(), currentEntityStates.size());
            throw;
          }
        };
        static std::vector<tf2::native::ModelInstance> s_cachedModelInstances;
        static std::uint64_t s_cachedInstSessionGen = 0;
        static std::int32_t s_cachedInstTick = -2;
        static std::int32_t s_cachedInstResolvedTick = -2;
        static std::size_t s_cachedInstReqSize = 0;
        static std::size_t s_cachedInstPrecacheSize = 0;
        static bool s_cachedInstValid = false;
        const bool canReuseSubTickScene = interactivePacing && s_cachedInstValid
          && g_playback.tick == lastSceneTick && sceneTickKnown
          && sceneTick == s_cachedInstTick && resolvedSceneTick == s_cachedInstResolvedTick
          && g_demoSessionGeneration == s_cachedInstSessionGen
          && entitySnapshotStatus == tf2::native::EntitySnapshotQueryStatus::Available
          && modelRenderRequests.size() == s_cachedInstReqSize
          && demoNetworkSummary.modelPrecache.size() == s_cachedInstPrecacheSize
          && !outlineChanged && !attachLoadReady && !viewModelLoadReady && !observerChanged;
        if (canReuseSubTickScene) {
          for (auto& inst : s_cachedModelInstances) {
            const std::size_t idx = inst.entityIndex;
            const bool wasInterp = (idx < interpolatedPoseSlots.size() && interpolatedPoseSlots[idx] != 0u)
                || (idx < packedInterpolatedSlots.size() && packedInterpolatedSlots[idx] != 0u);
            if (wasInterp && idx < currentEntityStates.size()) {
              inst.transform = entityFieldCache.transform(idx);
            }
          }
        } else {
          s_cachedModelInstances = buildGuarded();
          s_cachedInstSessionGen = g_demoSessionGeneration;
          s_cachedInstTick = sceneTickKnown ? sceneTick : -2;
          s_cachedInstResolvedTick = resolvedSceneTick;
          s_cachedInstReqSize = modelRenderRequests.size();
          s_cachedInstPrecacheSize = demoNetworkSummary.modelPrecache.size();
          s_cachedInstValid = sceneTickKnown
            && entitySnapshotStatus == tf2::native::EntitySnapshotQueryStatus::Available;
        }
        const auto& modelInstances = s_cachedModelInstances;
        // Map actors use the current snapshot's model and skin, not a historic
        // asset reference at the same entity slot. Their meshes share the map
        // residency allowance, leaving the player/held-weapon budgets intact.
        // T105/task-37 Half B: the per-leaf ambient cube for one draw, resolved
        // here because this is the only place that holds both the draw list and
        // the BspMap the draws live in. The renderer never sees a BspMap, which
        // is the point: it takes cubes and slots, not maps and leaves.
        //
        // The three absences are resolved in order and recorded apart, because
        // they are three different facts and only one of them is a defect here:
        //
        //   the map shipped no leaf-ambient lumps -> MapWithoutLump
        //   the point is inside no leaf at all     -> OutsideLeaf
        //   the leaf it hit ships no cube          -> LeafWithoutCube
        //
        // leafAt() is asked FIRST and leafAmbientAtLeaf() second on purpose.
        // leafAmbientAt() would answer both questions at once but it counts a
        // hit-or-miss pair of its own, and it cannot tell "no leaf" from "leaf
        // with no cube" -- it returns the same false for both, so a broken
        // coordinate space would hide inside a map property. The half-A test
        // (evidence/leaf-ambient/self-test.txt) pins that leafAmbientAtLeaf
        // leaves the caller value untouched on a miss, so `out` is only read
        // when the call returns true.
        const auto resolveLeafCube = [&displayMap](float x, float y, float z,
            tf2::native::EntityModelDrawInstance& draw, StaticPropLighting* cached = nullptr) {
          draw.hasLeafCube = false;
          draw.leafCubeIndex = -1;
          draw.leafCubePoint[0] = x;
          draw.leafCubePoint[1] = y;
          draw.leafCubePoint[2] = z;
          tf2::native::BspLeafAmbientCube cube;
          if (g_cliLightingPresetDa) {
            StaticPropLighting current;
            auto& lighting = cached ? *cached : current;
            if (!lighting.resolved) {
              lighting.sunVisible = tf2::native::BspParser::seesSun(displayMap, draw.leafCubePoint);
              tf2::native::BspParser::leafAmbientAt(displayMap, x, y, z, lighting.cube);
              lighting.resolved = true;
            }
            draw.daSunVisible = lighting.sunVisible;
            if (lighting.cube.available) {
              draw.hasLeafCube = true;
              draw.leafCubeIndex = lighting.cube.leafIndex;
              std::memcpy(draw.leafCubeColor, lighting.cube.color, sizeof(lighting.cube.color));
            }
            return;
          }
          // A map whose leaf-ambient lump is absent has no leaves to be inside
          // of either, so this answer comes before the leaf lookup rather than
          // being inferred from its failure.
          if (displayMap.leafAmbientMode != tf2::native::BspLeafAmbientMode::RgbExp32) {
            draw.leafCubeAbsence = tf2::native::EntityLeafCubeAbsence::MapWithoutLump;
            return;
          }
          const int leaf = tf2::native::BspParser::leafAt(displayMap, x, y, z);
          if (leaf < 0) {
            draw.leafCubeAbsence = tf2::native::EntityLeafCubeAbsence::OutsideLeaf;
            return;
          }
          if (!tf2::native::BspParser::leafAmbientAtLeaf(displayMap, leaf, cube)) {
            draw.leafCubeAbsence = tf2::native::EntityLeafCubeAbsence::LeafWithoutCube;
            return;
          }
          draw.hasLeafCube = true;
          draw.leafCubeIndex = cube.leafIndex;
          for (int direction = 0; direction < 6; ++direction) {
            for (int channel = 0; channel < 3; ++channel) {
              draw.leafCubeColor[direction][channel] = cube.color[direction][channel];
            }
          }
        };
        static std::unordered_set<std::size_t> mapNetworkEntities;
        static std::vector<tf2::native::EntityModelDrawInstance> mapNetworkDraws;
        static std::unordered_map<std::size_t, std::size_t> sapperParents;
        static std::uint64_t s_mapNetScratchSessionGen = 0;
        if (s_mapNetScratchSessionGen != g_demoSessionGeneration) {
          s_mapNetScratchSessionGen = g_demoSessionGeneration;
          mapNetworkEntities.clear();
          mapNetworkDraws.clear();
          sapperParents.clear();
          mapNetworkEntities.reserve(128);
          mapNetworkDraws.reserve(128);
          sapperParents.reserve(16);
        }
        static std::uint64_t s_cachedMapNetTickGen = 0;
        static std::int32_t s_cachedMapNetTick = -2;
        static bool s_cachedMapNetIdPass = false;
        static bool s_cachedMapNetDaLight = false;
        static bool s_cachedMapNetValid = false;
        bool mapNetInterpTouched = false;
        if (canReuseSubTickScene && s_cachedMapNetValid
            && s_cachedMapNetTickGen == g_demoSessionGeneration
            && s_cachedMapNetTick == sceneTick
            && s_cachedMapNetDaLight == g_cliLightingPresetDa) {
          for (const auto slot : mapNetworkEntities) {
            if ((slot < interpolatedPoseSlots.size() && interpolatedPoseSlots[slot] != 0u)
                || (slot < packedInterpolatedSlots.size() && packedInterpolatedSlots[slot] != 0u)) {
              mapNetInterpTouched = true;
              break;
            }
          }
        }
        // T62: the entity-id capture pass (view 9) measures bodies by their id
        // colour. Every instance that carries no id -- map models, BSP static
        // props, cosmetics -- is submitted with its OWN palette colour, which for
        // a paint-family-tinted mesh is white (1,1,1), and the shader's id branch
        // returns it verbatim. Measured on cp_snakewater tick 64161 that made the
        // frame 100% white and the body mask empty: the pass was reading its own
        // props instead of the players. So the pass withholds those populations
        // and counts what it withheld; the numbers go out on the instance line,
        // because a silently smaller draw list is not a reading.
        const bool idPassWithholdsProps = worldDebugView == 9 && captureArmed
          && captureTick >= 0 && g_playback.tick >= captureTick;
        std::size_t idPassWithheldMapModels = 0;
        std::size_t idPassWithheldStaticProps = 0;
        std::size_t idPassWithheldCosmetics = 0;
        std::size_t mapNetworkHidden = 0, mapNetworkMissing = 0, mapNetworkPoseRefused = 0;
        const auto renderSample = [&](std::size_t slot) -> const tf2::native::RenderTrackSample* {
          if (!interactivePacing || resolvedSceneTick != sceneTick
              || entitySnapshotStatus != tf2::native::EntitySnapshotQueryStatus::Available
              || slot >= currentEntityStates.size() || slot >= 2048) return nullptr;
          return tf2::native::queryRenderTrack(demoNetworkSummary, static_cast<std::uint16_t>(slot),
            sceneTick, currentEntityStates[slot].classId);
        };
        const auto readMapInt = [](const tf2::native::EntityState& state,
            const char* suffix, std::int64_t fallback) {
          return readMapIntFast(state, suffix, fallback);
        };
        const bool reuseMapNet = canReuseSubTickScene && s_cachedMapNetValid
          && s_cachedMapNetTickGen == g_demoSessionGeneration
          && s_cachedMapNetTick == sceneTick
          && s_cachedMapNetIdPass == idPassWithholdsProps
          && s_cachedMapNetDaLight == g_cliLightingPresetDa
          && !mapNetInterpTouched;
        #include "main_frame_map_props.h"
        animationStats.hasObservedTick = true;
        animationStats.lastObservedTick = sceneTick;
        animationStats.resetPerUpdate();
        // The properties that drive playback, read through the same resolver
        // suffix rule the transform path uses. A property the entity does not
        // carry is reported as missing rather than defaulted to sequence 0 --
        // "no sequence" and "sequence 0" are different states and only one of
        // them means the model should move.
        // T84: the player's own SERVER state, read through the same suffix rule
        // as the playback reader above. Everything here was measured on the wire
        // first (P2-1 census, evidence/t62-p2-server-anim/report.tsv): CTFPlayer
        // really does carry m_fFlags, m_bDucked, m_bDucking, m_flDucktime,
        // m_iHealth and m_lifeState, while m_nSequence / m_flCycle do not come
        // from the server at all. "Carries" is why this layer can be driven by
        // data; "missing" stays a distinct answer so the trace can name the
        // signal instead of guessing one.
        struct PlayerDriveSignals {
          bool hasFlags = false;
          std::int32_t flags = 0;
          bool hasDucked = false;
          bool ducked = false;
          bool hasDucking = false;
          bool ducking = false;
          bool hasDucktime = false;
          float ducktime = 0.0f;
          bool hasHealth = false;
          std::int32_t health = 0;
          bool hasLifeState = false;
          std::int32_t lifeState = 0;
        };
        const auto readPlayerDriveSignals = [&](std::uint16_t entityIndex, PlayerDriveSignals& signals) {
          if (entityIndex >= currentEntityStates.size()) return;
          const auto& packed = entityFieldCache.fields(entityIndex);
          signals.hasFlags = packed.hasFlags;
          signals.flags = packed.flags;
          signals.hasDucked = packed.hasDucked;
          signals.ducked = packed.ducked;
          signals.hasDucking = packed.hasDucking;
          signals.ducking = packed.ducking;
          signals.hasDucktime = packed.hasDucktime;
          signals.ducktime = packed.ducktime;
          signals.hasHealth = packed.hasHealth;
          signals.health = packed.health;
          signals.hasLifeState = packed.hasLifeState;
          signals.lifeState = packed.lifeState;
        };
        const auto readPlaybackState = [&](std::uint16_t entityIndex,
            tf2::native::AnimationSampleRequest& request, std::string& missingReason) {
          request.sequence = -1;
          request.hasCycle = false;
          request.hasPlaybackRate = false;
          if (entityIndex >= currentEntityStates.size()) { missingReason = "no entity state"; return; }
          const auto& packed = entityFieldCache.fields(entityIndex);
          auto* track = renderSample(entityIndex);
          if (track && g_perfScene.active
              && (track->sequence != (packed.hasSequence ? packed.sequence : -1)
                  || track->hasCycle != packed.hasCycle || track->hasPlaybackRate != packed.hasPlaybackRate
                  || (packed.hasCycle && std::memcmp(&track->cycle, &packed.cycle, sizeof(float)) != 0)
                  || (packed.hasPlaybackRate
                      && std::memcmp(&track->playbackRate, &packed.playbackRate, sizeof(float)) != 0))) {
            traceFmt("render-track: mismatch field=animation slot=%u tick=%d",
              static_cast<unsigned>(entityIndex), sceneTick);
            track = nullptr;
          }
          request.sequence = track ? track->sequence : (packed.hasSequence ? packed.sequence : -1);
          request.hasCycle = track ? track->hasCycle : packed.hasCycle;
          if (request.hasCycle) request.cycle = track ? track->cycle : packed.cycle;
          request.hasPlaybackRate = track ? track->hasPlaybackRate : packed.hasPlaybackRate;
          if (request.hasPlaybackRate) request.playbackRate = track ? track->playbackRate : packed.playbackRate;
          if (request.sequence < 0) missingReason = "m_nSequence is absent";
        };
        // D-26: the stance window, read from ONE load-time track. Both phase
        // consumers (a player and a non-player skinned entity) call this, so
        // they cannot classify the same body differently. Everything here is a
        // function of (track, tick): no drawn-frame delta, no call history.
        // A tick the track cannot answer is FALSE, never a fabricated zero --
        // the caller then keeps the legacy reading.
        const auto readPureTrackMotion = [&](const tf2::native::PhaseTickTrack& track,
                                             std::int32_t tick, float* travelled,
                                             float* speed, bool* moving) -> bool {
          if (!tickPhasePure) return false;
          if (!track.valid() || track.sampleCount() == 0) return false;
          if (tick < track.firstSampleTick()) return false;
          if (demoNetworkSummary.travelledTrackCaptureStopped
              && tick > track.lastSampleTick()) return false;
          constexpr std::int32_t kSpeedWindowTicks = 8;
          const std::int32_t windowStartTick = tick - kSpeedWindowTicks;
          const float trackTickRate = static_cast<float>(g_playback.tickRate);
          if (trackTickRate <= 0.0f || windowStartTick < track.firstTick()) return false;
          const float atTick = track.travelledAt(tick);
          const float beforeTick = track.travelledAt(windowStartTick);
          const float travelledDelta = atTick - beforeTick;
          const float windowSeconds =
            static_cast<float>(kSpeedWindowTicks) / trackTickRate;
          if (!std::isfinite(travelledDelta) || travelledDelta < 0.0f) return false;
          if (!(windowSeconds > 0.0f)) return false;
          const float trackSpeed = travelledDelta / windowSeconds;
          if (!std::isfinite(trackSpeed)) return false;
          if (travelled != nullptr) *travelled = atTick;
          if (speed != nullptr) *speed = trackSpeed;
          if (moving != nullptr) {
            *moving = trackSpeed >= playerAnimationConfig.movingSpeedThreshold;
          }
          return true;
        };
        // T66: the SourceTV relay. The demo names ONE entity (svc_SetView ->
        // lastViewEntity) and on this recording that entity is the camera's own
        // spectator slot, dead at every tick -- so the observed player is a
        // decision, not a reading. Everything below is the director's input and
        // output: the snapshot reduced to player rows, the demo's own observer
        // handle, the wall clock, and the focus the renderer must use.
        static std::vector<std::uint8_t> s_isPlayerClassId;
        static std::vector<std::uint8_t> s_isMedigunClassId;
        static std::uint64_t s_classMaskSessionGen = 0;
        static std::size_t s_classMaskSchemaSize = 0;
        if (s_classMaskSessionGen != g_demoSessionGeneration
            || s_classMaskSchemaSize != demoNetworkSummary.serverClassSchemas.size()) {
          s_classMaskSessionGen = g_demoSessionGeneration;
          s_classMaskSchemaSize = demoNetworkSummary.serverClassSchemas.size();
          s_isPlayerClassId.assign(s_classMaskSchemaSize, 0u);
          s_isMedigunClassId.assign(s_classMaskSchemaSize, 0u);
          bool anyMedigun = false;
          for (std::size_t ci = 0; ci < s_classMaskSchemaSize; ++ci) {
            const auto& cn = demoNetworkSummary.serverClassSchemas[ci].name;
            if (cn.find("Player") != std::string::npos) s_isPlayerClassId[ci] = 1u;
            if (cn.find("Medigun") != std::string::npos || cn.find("medigun") != std::string::npos) {
              s_isMedigunClassId[ci] = 1u;
              anyMedigun = true;
            }
          }
          if (!anyMedigun) s_isMedigunClassId.clear();
        }
        static std::uint64_t s_spectateFastGen = 0;
        const bool spectateInPlace = g_workspaceCameraEnabled
          && s_spectateFastGen == g_demoSessionGeneration
          && spectateSlots.size() == currentEntityStates.size();
        if (!spectateInPlace) {
          spectateSlots.resize(currentEntityStates.size());
          for (std::size_t si = 0; si < spectateSlots.size(); ++si) {
            spectateSlots[si] = tf2::native::SpectateSlot{};
            spectateSlots[si].entityIndex = static_cast<std::int32_t>(si);
          }
          s_spectateFastGen = g_demoSessionGeneration;
        }
        const std::size_t spectateLoopLimit = (spectateInPlace && canReuseSubTickScene)
          ? (std::min)(currentEntityStates.size(), static_cast<std::size_t>(35u))
          : currentEntityStates.size();
        for (std::size_t slotIndex = 0; slotIndex < spectateLoopLimit; ++slotIndex) {
          const auto& slotState = currentEntityStates[slotIndex];
          const bool isPl = slotState.classId >= 0
            && static_cast<std::size_t>(slotState.classId) < s_isPlayerClassId.size()
            && s_isPlayerClassId[static_cast<std::size_t>(slotState.classId)] != 0u;
          if (!isPl && g_workspaceCameraEnabled) {
            if (spectateSlots[slotIndex].isPlayer) {
              spectateSlots[slotIndex] = tf2::native::SpectateSlot{};
              spectateSlots[slotIndex].entityIndex = static_cast<std::int32_t>(slotIndex);
            }
            continue;
          }
          tf2::native::SpectateSlot slot;
          slot.entityIndex = static_cast<std::int32_t>(slotIndex);
          slot.isPlayer = isPl;
          // A7: read spectate scalars and transform from the shared packed cache.
          const auto& packedFields = entityFieldCache.fields(slotIndex);
          slot.hasHealth = packedFields.hasSpectateHealth;
          if (slot.hasHealth) slot.health = packedFields.spectateHealth;
          slot.hasLifeState = packedFields.hasSpectateLifeState;
          if (slot.hasLifeState) slot.lifeState = packedFields.spectateLifeState;
          if (tf2::native::main_internal::g_cliDeathVisibility && slot.isPlayer
              && playerVisibilityAtTick(static_cast<std::uint16_t>(slotIndex))
              == tf2::native::PlayerVisibility::Hidden) {
            if ((!slot.hasLifeState || slot.lifeState == 0) && (!slot.hasHealth || slot.health > 0)) {
              traceFmt("scene: death removed entity=%zu sceneTick=%d snapshotTick=%d",
                slotIndex, sceneTick, resolvedSceneTick);
            }
            slot.hasLifeState = true;
            slot.lifeState = 1;
          }
          slot.hasTeam = packedFields.hasSpectateTeam;
          if (slot.hasTeam) slot.team = packedFields.spectateTeam;
          const auto slotTransform = entityFieldCache.transform(slotIndex);
          if (slotTransform.hasOrigin) {
            slot.hasOrigin = true;
            slot.origin[0] = slotTransform.origin[0];
            slot.origin[1] = slotTransform.origin[1];
            slot.origin[2] = slotTransform.origin[2];
          }
          if (slot.isPlayer && tf2::native::isEntityCulledOutOfPvs(g_recordingClassification,
                demoNetworkSummary, slotIndex, sceneTick, &sceneDormantByIndex, &currentEntityStates)) {
            slot.hasOrigin = false;
          }
          spectateSlots[slotIndex] = slot;
        }
        spectateDirectorHandle = 0;
        if (demoNetworkSummary.lastViewEntity >= 0
            && static_cast<std::size_t>(demoNetworkSummary.lastViewEntity) < currentEntityStates.size()) {
          const std::size_t handleLength = std::strlen("m_hObserverTarget");
          for (const auto& entry : currentEntityStates[static_cast<std::size_t>(demoNetworkSummary.lastViewEntity)].properties) {
            const auto& name = entry.first;
            if (name.size() < handleLength) continue;
            if (name.compare(name.size() - handleLength, handleLength, "m_hObserverTarget") != 0) continue;
            if (!(name.size() == handleLength || name[name.size() - handleLength - 1] == '.')) continue;
            spectateDirectorHandle = entry.second.intValue;
            break;
          }
        }
        // Hand the snapshot to the frame loop below. The decision is NOT taken
        // here: this block only runs when the demo clock advances, and a handover
        // that only advances with the demo clock stands still exactly when the
        // user pauses -- which is the situation the requirement calls out.
        spectateSceneTick = sceneTick;
        spectateSnapshotDrawable = snapshotDrawable;
        // T66/T62: the corpse filter must read THIS snapshot, not the previous
        // frame's verdict. update() below runs after the draw and on the wall
        // clock (so a paused demo still hands over); using its dead set here meant
        // a body that died on this tick was drawn on the frame that first saw the
        // death and hidden on the next. That one frame of difference followed how
        // far the wall clock had let playback run, not the recording, and the same
        // command could produce either frame. Asking the director to recompute the
        // set from the slots just built makes the picture a function of the tick.
        g_spectateDirector.refreshDead(spectateSlots);
        if (g_workspaceCameraEnabled) {
          const std::int32_t curSpecTarget = g_spectateDirector.targetIndex();
          const int curSpecMode = static_cast<int>(g_cameraMode.mode());
          if (!snapshotDrawable) {
            g_workspacePlayerRows.clear();
            cachedWorkspaceRosterValid = false;
          } else if (!cachedWorkspaceRosterValid || cachedWorkspaceRosterTick != resolvedSceneTick || cachedWorkspaceRosterTarget != curSpecTarget || cachedWorkspaceRosterMode != curSpecMode) {
            g_workspacePlayerRows.clear();
            cachedWorkspaceRosterValid = true;
            cachedWorkspaceRosterTick = resolvedSceneTick;
            cachedWorkspaceRosterTarget = curSpecTarget;
            cachedWorkspaceRosterMode = curSpecMode;
            const std::int32_t rosterServerTick = sceneTickKnown
              ? sceneTick : (resolvedSceneTick >= 0 ? resolvedSceneTick : g_playback.tick);
            const auto roster = tf2::native::mapOverviewBuildInput(currentEntityStates,
              demoNetworkSummary, demoHeader.mapName, 0, 0, rosterServerTick, g_playback.tickRate,
              &g_recordingClassification);
            const auto medigunUbers = tf2::native::buildMedigunUberMap(currentEntityStates, s_isMedigunClassId.empty() ? nullptr : &s_isMedigunClassId);
            for (const auto& player : roster.players) {
              tf2::native::D2dPlayerRow row;
              row.entity = player.entity;
              row.team = player.team;
              row.cls = player.cls;
              row.health = player.health;
              row.maxHealth = player.maxHealth;
              row.alive = player.alive && !g_spectateDirector.hidesModel(player.entity);
              row.inPvs = (g_recordingClassification.kind != tf2::native::DemoRecordingKind::Pov)
                || (player.inPvs && !tf2::native::isEntityCulledOutOfPvs(
                  g_recordingClassification, demoNetworkSummary, static_cast<std::size_t>(player.entity),
                  sceneTick, &sceneDormantByIndex, &currentEntityStates));
              row.name = player.nameKnown ? player.name : "#" + std::to_string(player.entity);
              if (row.alive && row.cls == 5 && row.entity > 0) {
                const auto uberIt = medigunUbers.find(row.entity);
                if (uberIt != medigunUbers.end()) {
                  row.uberKnown = true;
                  row.uberPercent = std::clamp(static_cast<int>(std::lround(uberIt->second.charge * 100.0f)), 0, 100);
                  row.uberActive = uberIt->second.active;
                  row.medigunKind = uberIt->second.medigunKind;
                }
              }
              tf2::native::DemoUserInfoEntry identity;
              if (player.entity > 0 && tf2::native::findUserInfoAtTick(demoNetworkSummary, sceneTick,
                  static_cast<std::uint32_t>(player.entity - 1), identity)) {
                row.userId = static_cast<std::int32_t>(identity.userId);
                if (!identity.name.empty()) row.name = identity.name;
              }
              g_workspacePlayerRows.push_back(std::move(row));
            }
          }
        }
        if (g_workspaceCameraEnabled && snapshotDrawable) {
          const bool seek = sceneRequestId != 0 || sceneEntryTick < previousWorkspaceTick;
          if (seek) {
            const std::int32_t lockedEnt = g_workspaceDeathCamera.valid && g_workspaceDeathCamera.entityIndex > 0
              ? g_workspaceDeathCamera.entityIndex
              : g_spectateDirector.targetIndex();
            bool lockedDead = false;
            if (lockedEnt > 0 && static_cast<std::size_t>(lockedEnt) < spectateSlots.size()) {
              const auto& ls = spectateSlots[static_cast<std::size_t>(lockedEnt)];
              const bool lsAlive = ls.isPlayer
                && (!ls.hasLifeState || ls.lifeState == 0)
                && (!ls.hasHealth || ls.health > 0)
                && !g_spectateDirector.hidesModel(lockedEnt);
              lockedDead = ls.isPlayer && !lsAlive;
              if (lockedDead && !g_workspaceDeathCamera.valid) {
                if (previousWorkspacePose.valid && previousWorkspaceTarget == lockedEnt) {
                  g_workspaceDeathCamera = previousWorkspacePose;
                } else if (ls.hasOrigin) {
                  g_workspaceDeathCamera.valid = true;
                  g_workspaceDeathCamera.eye[0] = ls.origin[0];
                  g_workspaceDeathCamera.eye[1] = ls.origin[1];
                  g_workspaceDeathCamera.eye[2] = ls.origin[2] + 64.0f;
                  g_workspaceDeathCamera.pitch = 15.0f;
                  g_workspaceDeathCamera.yaw = 0.0f;
                }
                g_workspaceDeathCamera.entityIndex = lockedEnt;
                g_workspaceDeathCamera.deathTick = sceneEntryTick;
                g_workspaceDeathCamera.observedDead = true;
              } else if (lockedDead && g_workspaceDeathCamera.valid) {
                g_workspaceDeathCamera.observedDead = true;
              }
            }
            if (!lockedDead) {
              g_workspaceDeathCamera.valid = false;
              g_workspaceDeathCamera.observedDead = false;
            }
            g_povHeldTargetDead = false;
          }
          if (!seek && g_povTargetLeftPvs && g_povDesiredTargetEntity > 0
              && sceneEntryTick > previousWorkspaceTick && previousWorkspaceTick >= 0) {
            const auto& kills = g_launcherImport.skipAnalysis ? g_launcherImport.playbackKills
              : tf2::native::main_internal::uiShellMatchTimeline().kills;
            const auto entryTick = sceneEntryTick;
            const auto first = std::upper_bound(kills.begin(), kills.end(), previousWorkspaceTick,
              [](std::int32_t tick, const auto& kill) { return tick < kill.serverTick; });
            const auto after = std::upper_bound(first, kills.end(), entryTick,
              [](std::int32_t tick, const auto& kill) { return tick < kill.serverTick; });
            auto death = std::find_if(first, after, [&](const auto& kill) {
              return kill.victimEntity == g_povDesiredTargetEntity;
            });
            if (death == after && first != after) {
              const auto identities = tf2::native::userInfosAtTick(demoNetworkSummary, sceneTick);
              const auto victim = std::find_if(identities.begin(), identities.end(), [&](const auto& info) {
                return info.entityIndex == static_cast<std::uint32_t>(g_povDesiredTargetEntity);
              });
              if (victim != identities.end()) {
                death = std::find_if(first, after, [&](const auto& kill) {
                  return kill.victimEntity <= 0 && kill.victimUserid >= 0
                    && static_cast<std::uint32_t>(kill.victimUserid) == victim->userId;
                });
              }
            }
            if (death != after) g_povHeldTargetDead = true;
          }
          if (!seek && !g_workspaceDeathCamera.valid && !g_povTargetLeftPvs
              && sceneEntryTick > previousWorkspaceTick
              && previousWorkspaceTick >= 0 && previousWorkspaceTarget > 0
              && static_cast<std::size_t>(previousWorkspaceTarget) < spectateSlots.size()
              && g_cameraMode.mode() != tf2::native::CameraMode::FreeLook) {
            const auto& kills = g_launcherImport.skipAnalysis ? g_launcherImport.playbackKills
              : tf2::native::main_internal::uiShellMatchTimeline().kills;
            // DemoGameEvent retains entry ticks, while entity and userinfo
            // samples use server ticks.
            const auto entryTick = sceneEntryTick;
            const auto first = std::upper_bound(kills.begin(), kills.end(), previousWorkspaceTick,
              [](std::int32_t tick, const auto& kill) { return tick < kill.serverTick; });
            const auto after = std::upper_bound(first, kills.end(), entryTick,
              [](std::int32_t tick, const auto& kill) { return tick < kill.serverTick; });
            auto death = std::find_if(first, after, [&](const auto& kill) {
              return kill.victimEntity == previousWorkspaceTarget;
            });
            if (death == after && first != after) {
              const auto identities = tf2::native::userInfosAtTick(demoNetworkSummary, sceneTick);
              const auto victim = std::find_if(identities.begin(), identities.end(), [&](const auto& info) {
                return info.entityIndex == static_cast<std::uint32_t>(previousWorkspaceTarget);
              });
              if (victim != identities.end()) {
                death = std::find_if(first, after, [&](const auto& kill) {
                  return kill.victimEntity <= 0 && kill.victimUserid >= 0
                    && static_cast<std::uint32_t>(kill.victimUserid) == victim->userId;
                });
              }
            }
            if (death != after) {
              const auto observable = [&](std::int32_t entity) {
                return entity > 0 && static_cast<std::size_t>(entity) < spectateSlots.size()
                  && entity != previousWorkspaceTarget && spectateSlots[entity].isPlayer
                  && spectateSlots[entity].hasOrigin && !g_spectateDirector.hidesModel(entity);
              };
              std::int32_t next = -1;
              if (g_workspaceDeathView == WorkspaceDeathView::Killer && death->attackerKnown) {
                // MatchTimelineKill::serverTick retains demo_header event.tick (entry tick);
                // map via packetServerTicks so pauses/drops between death and sceneTick don't skew userinfo lookup.
                std::int32_t deathServerTick = death->serverTick + (sceneTick - entryTick);
                (void)tf2::native::lookupPacketServerTick(
                  demoNetworkSummary.packetServerTicks, demoNetworkSummary.packetServerTickKnown,
                  demoNetworkSummary.firstDataEntryTick, death->serverTick, deathServerTick);
                for (const auto& info : tf2::native::userInfosAtTick(demoNetworkSummary, deathServerTick)) {
                  if (info.userId == static_cast<std::uint32_t>(death->attackerUserid)
                      && observable(info.entityIndex)) {
                    next = info.entityIndex;
                    break;
                  }
                }
              }
              if (next < 0 && g_workspaceDeathView != WorkspaceDeathView::Hold) {
                const auto& victim = spectateSlots[previousWorkspaceTarget];
                if (victim.hasTeam && (victim.team == 2 || victim.team == 3)) {
                  for (const auto& slot : spectateSlots) {
                    if (slot.hasTeam && slot.team == victim.team && observable(slot.entityIndex)) {
                      next = slot.entityIndex;
                      break;
                    }
                  }
                }
              }
              if (next >= 0) {
                g_spectateManualTarget = next;
                if (g_recordingClassification.kind == tf2::native::DemoRecordingKind::Pov
                    && next != g_recordingClassification.recorderEntityIndex) {
                  g_povDesiredTargetEntity = next;
                  g_povHeldTargetDead = false;
                }
              } else {
                g_workspaceDeathCamera = previousWorkspacePose;
                g_workspaceDeathCamera.entityIndex = previousWorkspaceTarget;
                g_workspaceDeathCamera.deathTick = sceneEntryTick;
                g_workspaceDeathCamera.observedDead = false;
              }
              traceFmt("workspace: death tick=%d victim=%d choice=%u next=%d hold=%d",
                death->serverTick, previousWorkspaceTarget, static_cast<unsigned>(g_workspaceDeathView),
                next, g_workspaceDeathCamera.valid ? 1 : 0);
            }
          }
          previousWorkspaceTick = sceneEntryTick;
          previousWorkspaceTarget = g_cameraDemoViewUsable && g_scenePovEye.offsetApplied
            ? static_cast<std::int32_t>(g_scenePovEye.entityIndex) : g_spectateDirector.targetIndex();
        }
        // T66 rule 1 removes a dead player from the SUBMITTED set here, before the
        // budget and focus passes see it, instead of skipping it inside the draw
        // loop. A skip and a removal leave the same picture, but only a removal can
        // be counted, and the count is the evidence: corpses=0 with the camera
        // pointed somewhere else entirely still has to say "this player's model is
        // not in this frame". Skipping inside the loop could only prove that the
        // instances we skipped were the ones we skipped.
        static std::vector<tf2::native::ModelInstance> drawCandidates;
        static std::uint64_t s_drawCandSessionGen = 0;
        if (s_drawCandSessionGen != g_demoSessionGeneration) {
          s_drawCandSessionGen = g_demoSessionGeneration;
          drawCandidates.clear();
          drawCandidates.reserve(256);
        }
        drawCandidates.clear();
        static std::string corpseSignature;
        static std::string cameraSignature;
        corpseSignature.clear();
        cameraSignature.clear();
        drawCandidates.reserve(modelInstances.size());
        for (const auto& candidate : modelInstances) {
          // T81: the relay camera stands in one player's eye; that player's body
          // is hidden whether they are alive or not (see g_spectateCameraHiddenEntity).
          // U4 step 3: the same rule for pane 1's own eye. The candidate list is one
          // list for the whole frame -- the panes share the surface, the instance
          // buffer and the constants -- so the hide is the UNION of both panes'
          // bodies. A per-pane list is the correct fix and is not this step: what
          // this step has to guarantee is that a first-person pane is never drawn
          // from inside a body, which the union does.
          const bool hiddenForCamera =
            (g_spectateCameraHiddenEntity >= 0
             && static_cast<std::int32_t>(candidate.entityIndex) == g_spectateCameraHiddenEntity)
            || (g_paneSplit && g_pane1CameraHiddenEntity >= 0
                && static_cast<std::int32_t>(candidate.entityIndex) == g_pane1CameraHiddenEntity);
          if (hiddenForCamera) {
            // Counted separately from the corpse rule: the corpse counters are a
            // T66 contract with fixed meanings, and "the camera is inside this
            // player" is a different statement from "this player is dead".
            ++g_spectateCameraHiddenInstances;
            if (!cameraSignature.empty()) cameraSignature += ',';
            cameraSignature += std::to_string(candidate.entityIndex);
            continue;
          }
          if (!g_spectateShowCorpses
              && (candidate.className == "CTFRagdoll"
                  || g_spectateDirector.hidesModel(static_cast<std::int32_t>(candidate.entityIndex)))) {
            ++g_spectateHiddenInstances;
            if (!corpseSignature.empty()) corpseSignature += ',';
            corpseSignature += std::to_string(candidate.entityIndex);
            continue;
          }
          if (tf2::native::isEntityCulledOutOfPvs(g_recordingClassification, demoNetworkSummary,
                static_cast<std::size_t>(candidate.entityIndex), sceneTick,
                &sceneDormantByIndex, &currentEntityStates)) {
            continue;
          }
          drawCandidates.push_back(candidate);
        }
        // The union hide set's two sources are part of the change key: a pane whose
        // eye moved off a body changes this line even when the instance count it
        // removed happens to be the same as last frame's.
        static std::string cameraKey;
        cameraKey.clear();
        cameraKey.append(cameraSignature);
        cameraKey.push_back('|');
        cameraKey.append(std::to_string(g_spectateCameraHiddenEntity));
        cameraKey.push_back(',');
        cameraKey.append(std::to_string(g_pane1CameraHiddenEntity));
        static std::string lastCameraKey;
        static std::string lastCorpseSignature;
        static std::uint64_t lastFilterSessionGen = 0;
        if (lastFilterSessionGen != g_demoSessionGeneration) {
          lastFilterSessionGen = g_demoSessionGeneration;
          lastCameraKey.clear();
          lastCorpseSignature.clear();
        }
        if (cameraKey != lastCameraKey) {
          lastCameraKey = cameraKey;
          traceFmt("scene: cameraFilter removed=%zu indices=%s candidates=%zu submitted=%zu hidden0=%d hidden1=%d",
            cameraSignature.empty() ? 0 : std::count(cameraSignature.begin(), cameraSignature.end(), ',') + 1,
            cameraSignature.empty() ? "-" : cameraSignature.c_str(),
            drawCandidates.size(), modelInstances.size(),
            static_cast<int>(g_spectateCameraHiddenEntity),
            static_cast<int>(g_pane1CameraHiddenEntity));
        }
        if (corpseSignature != lastCorpseSignature) {
          lastCorpseSignature = corpseSignature;
          traceFmt("scene: corpseFilter removed=%zu indices=%s candidates=%zu submitted=%zu",
            corpseSignature.empty() ? 0 : std::count(corpseSignature.begin(), corpseSignature.end(), ',') + 1,
            corpseSignature.empty() ? "-" : corpseSignature.c_str(),
            drawCandidates.size(), modelInstances.size());
        }

        // A valid relay focus is already applied above; the fallbacks below only
        // run when the director has no answer (pre-snapshot or unresolved world).
        bool focused = g_spectateDirector.focusValid();
        const auto tryFocusOrigin = [&](float x, float y, float z) {
          if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return false;
          renderer.setObserverFocusWorld(x, y, z);
          return true;
        };
        // T66: the relay decision wins. The old unconditional focus on the
        // svc_SetView entity is the fallback for the frames the director has no
        // answer for (before the first snapshot, or a world it cannot resolve).
        if (!focused && demoNetworkSummary.lastViewEntity < currentEntityStates.size()) {
          const auto focus = tf2::native::EntityModelResolver::extractTransform(
            currentEntityStates[demoNetworkSummary.lastViewEntity]);
          if (focus.hasOrigin) focused = tryFocusOrigin(focus.origin[0], focus.origin[1], focus.origin[2]);
        }
        // T61 per-update readings for the anim:/animsum: lines. They are
        // local to this scene update on purpose: a per-frame line that
        // accumulated across frames would report "moving" for a player that
        // stopped ten seconds ago.
        std::size_t animTraceLines = 0;
        std::size_t playerAnimEntities = 0;
        std::size_t playerAnimMoving = 0;
        std::size_t playerAnimIdle = 0;
        std::size_t playerAnimAdvanced = 0;
        std::size_t playerAnimSkipped = 0;
        float playerAnimMaxDelta = 0.0f;
        // T84 state-layer readings. Instance counts, not bodies: one body can be
        // counted on several frames of the same tick, which is what the byte
        // assertion in the gate wants to see ("it kept moving"), not a headcount.
        std::size_t playerAnimCrouch = 0;
        std::size_t playerAnimCrouchWalk = 0;
        std::size_t playerAnimFlinch = 0;
        std::size_t playerAnimFlinchStarts = 0;
        std::size_t playerAnimFallback = 0;
        std::size_t stateTraceLines = 0;
        std::size_t blendTraceLines = 0;
        std::size_t poseGridTraceLines = 0;
        // D84-3/X1: same cap as the other trace counters. Only incremented when
        // --tick-phase-pure is armed, so a default run cannot emit the line.
        std::size_t tickPhaseTraceLines = 0;
        // D-26 item 3: the non-player submissions get their OWN cap. Sharing
        // the counter above let hundreds of props fill it before the player
        // block ran, which suppressed the player's tickphase evidence at the
        // exact ticks it became valid.
        std::size_t tickPhaseNpTraceLines = 0;
        // D84-3/B6: the pure validity counts the review asked for (C6-1 / G-4).
        // Same rule as the line above: only a --tick-phase-pure run can reach the
        // increments, so a default run cannot emit the tickpure line that prints
        // them.
        std::size_t tickPureValid = 0;
        std::size_t tickPureInvalid = 0;
        // PHASEC-TEMP (evidence only): env-gated pose check readings. Unset in
        // every default run, so this block cannot move a product pixel.
        static const bool poseCheckTrace = std::getenv("TF2_NATIVE_POSECHECK") != nullptr;
        std::size_t frameTraceLines = 0;
        // A11: its own cap, so the posecheck line below keeps its own 8 lines.
        std::size_t footTraceLines = 0;
        // A12: one bounded gesture-transition trace per run.
        std::size_t gestureTraceLines = 0;
        // T61: the draw budget. The renderer accepts 96 instances per update
        // and the resolver appends the player-class bodies AFTER every world
        // prop, so a first-come-first-served ceiling spends the whole budget on
        // props and the bodies this build is about never reach the drive block
        // below. Count the bodies first and hold their slots back; the total
        // stays inside the same ceiling.
        constexpr std::size_t kDrawBudget = 96;
        std::size_t playerBudget = 0;
        for (const auto& bodyCandidate : drawCandidates) {
          if (!bodyCandidate.transform.hasOrigin || bodyCandidate.viewModelSkipped) continue;
          const bool body = bodyCandidate.className.find("Player") != std::string::npos
            || bodyCandidate.className.find("TFPlayer") != std::string::npos
            || bodyCandidate.playerClassFallback;
          if (body) ++playerBudget;
        }
        if (playerBudget > kDrawBudget) playerBudget = kDrawBudget;
        std::size_t propBudget = kDrawBudget - playerBudget;
        std::size_t playerDraws = 0;
        std::size_t propDraws = 0;
        // T85 8.3-2: the world pass now proves the identity it is about to draw.
        std::size_t playerModelChecked = 0;
        std::size_t playerModelIndexResolved = 0;
        std::size_t playerModelNoIndex = 0;
        std::size_t playerModelClassFallback = 0;
        std::size_t playerModelMismatched = 0;
        std::size_t playerModelUnresolved = 0;
        std::string playerModelFirstMismatch;
        // T85 P0: layer D's refusals. "has a mesh, gets no slot" used to be the
        // end of the story for that entity -- a hole in the frame with no
        // counter behind it. The two counters are what let a gate say which kind
        // of draw the budget spent itself on.
        std::size_t playerDroppedByBudget = 0;
        std::size_t propDroppedByBudget = 0;
        // T83: who is holding what, resolved BEFORE the draw loop, for one
        // reason: a weapon that is about to appear in a hand must not also be
        // drawn standing where the demo left it. Both instances are in the
        // candidate set -- the world pass prepares the c_ model and the demo
        // carries a weapon entity per armed player -- so the standalone one has
        // to be dropped here, before its slot in the prop budget is spent.
        // Doing it mid-loop would draw the weapon twice on any frame where the
        // body is budget-dropped after the weapon was already accepted.
        //
        // The hold point is read from the BODY's own rig tables. Two readings of
        // the same name, in this order: an ATTACHMENT called weapon_bone (scout
        // 16->bone 23, soldier->24, pyro 5->25, spy->22 ship one), else the BONE
        // called weapon_bone with an identity local (all player models have it,
        // parented to bip_hand_R). Both live in model space, so both compose the
        // same way with the bone frame; the attachment's local is the grip offset
        // the rig already authored. A model with neither is not attached -- no
        // guessed bone, no weapon at the origin.
        const auto findHoldPoint = [&](const std::string& bodyKey, std::int32_t& boneOut,
                                       std::array<float, 12>& localOut, std::string& sourceOut) {
          const auto attachments = entityAttachmentsByCacheKey.find(bodyKey);
          if (attachments != entityAttachmentsByCacheKey.end()) {
            for (const auto& attachment : attachments->second) {
              if (attachment.name != "weapon_bone" || attachment.bone < 0) continue;
              boneOut = attachment.bone;
              localOut = attachment.local;
              sourceOut = "attachment";
              return true;
            }
          }
          const auto bones = entityBoneNamesByCacheKey.find(bodyKey);
          if (bones != entityBoneNamesByCacheKey.end()) {
            for (std::size_t boneIndex = 0; boneIndex < bones->second.size(); ++boneIndex) {
              if (bones->second[boneIndex] != "weapon_bone") continue;
              boneOut = static_cast<std::int32_t>(boneIndex);
              localOut = {1.0f, 0.0f, 0.0f, 0.0f,
                          0.0f, 1.0f, 0.0f, 0.0f,
                          0.0f, 0.0f, 1.0f, 0.0f};
              sourceOut = "bone";
              return true;
            }
          }
          return false;
        };
        struct WeaponAttrSummary {
          int itemDefIndex = -1;
          int entitySkin = -1;
          bool isAustralium = false;
          bool isFestivized = false;
        };
        const auto inspectWeaponAttrs = [](const tf2::native::EntityState* ws) -> WeaponAttrSummary {
          WeaponAttrSummary out;
          if (!ws) return out;
          if (const auto* p = tf2::native::findPropertyCandidate(*ws, "m_iItemDefinitionIndex");
              p && p->type == tf2::native::SendPropType::Int && p->intValue >= 0 && p->intValue <= 1000000) {
            out.itemDefIndex = static_cast<int>(p->intValue);
          }
          if (const auto* p = tf2::native::findPropertyCandidate(*ws, "m_nSkin");
              p && p->type == tf2::native::SendPropType::Int && p->intValue >= 0) {
            out.entitySkin = static_cast<int>(p->intValue);
          }
          if (const auto* p = tf2::native::findPropertyCandidate(*ws, "m_bIsFestivized");
              p && p->type == tf2::native::SendPropType::Int && p->intValue != 0) {
            out.isFestivized = true;
          }
          for (const auto& [k, v] : ws->properties) {
            if (v.type == tf2::native::SendPropType::Int
                && k.size() >= 25
                && k.compare(k.size() - 25, 25, "m_iAttributeDefinitionIndex") == 0) {
              if (v.intValue == 2027) out.isAustralium = true;
              else if (v.intValue == 2053) out.isFestivized = true;
            }
          }
          return out;
        };
        struct HeldWeapon {
          tf2::native::PlayerWeaponLookup lookup;
          std::int32_t holdBone = -1;
          std::array<float, 12> holdLocal{};
          std::string holdSource;
          std::string weaponCacheKey;
          std::string extraCacheKey;
          int weaponSkinOverride = -1;
          int extraSkinOverride = -1;
        };
        static std::unordered_map<std::int32_t, HeldWeapon> heldByPlayer;
        static std::unordered_set<std::int32_t> heldWeaponEntities;
        static std::uint64_t s_heldScratchSessionGen = 0;
        if (s_heldScratchSessionGen != g_demoSessionGeneration) {
          s_heldScratchSessionGen = g_demoSessionGeneration;
          heldByPlayer.clear();
          heldWeaponEntities.clear();
          heldByPlayer.reserve(48);
          heldWeaponEntities.reserve(64);
        }
        static std::uint64_t s_attachReuseGen = 0;
        static std::int32_t s_attachReuseTick = -2;
        static bool s_attachReuseWeaponOn = false;
        static bool s_attachReuseCosmOn = false;
        static bool s_attachReuseValid = false;
        static std::size_t s_attachReuseCosmExamined = 0;
        static std::size_t s_attachReuseCosmRenderable = 0;
        static std::size_t s_attachReuseCosmWorldRenderable = 0;
        static std::size_t s_attachReuseCosmNoOwnerBody = 0;
        static std::size_t s_attachReuseCosmNoMesh = 0;
        static std::size_t s_attachReuseCosmDemand = 0;
        static std::size_t s_attachReuseCosmTemplateRefused = 0;
        static std::size_t s_attachReuseCosmBudget = 0;
        const bool canReuseSubTickAttach = canReuseSubTickScene && s_attachReuseValid
          && !attachLoadReady && pendingSceneAttach.empty()
          && s_attachReuseGen == g_demoSessionGeneration
          && s_attachReuseTick == resolvedSceneTick
          && s_attachReuseWeaponOn == playerWeaponAttachEnabled
          && s_attachReuseCosmOn == tf2::native::main_internal::g_cliCosmetics;
        if (!canReuseSubTickAttach) {
          heldByPlayer.clear();
          heldWeaponEntities.clear();
        }
        std::size_t attachRefused = 0;
        std::size_t attachNoHoldPoint = 0;
        std::size_t attachNoWorldMesh = 0;
        // A2 WA-1: the two admission refusals get their own counters because the
        // remedy differs -- a NODRAW weapon is still in its holder's hand and
        // hidden on purpose (EF_NODRAW, [S] game/client/c_basecombatweapon.cpp:407),
        // a not-active one is holstered (m_iState != WEAPON_IS_ACTIVE, [S] :416).
        // Folding both into refused= would make "empty hands" unreadable again,
        // which is the state this counter line exists to end.
        std::size_t attachRefusedNoDraw = 0;
        std::size_t attachRefusedInactive = 0;
        std::string attachRefusalFirst = "-";
        // A2 WA-1, lead decision 1 (2026-11-29): the two admissions below fail
        // OPEN when the snapshot does not carry the slot -- an absent slot is not
        // a reading, and refusing on one would empty every hand in a demo that
        // simply did not describe them (a WA-gate regression wearing this bug's
        // name). The price of that choice is that a silent pass looks exactly
        // like code that never ran, so every miss is counted here and the first
        // one is named on the trace. "no slot" stays distinguishable from
        // "slot read as 0".
        std::size_t attachSlotMissing = 0;
        std::string attachSlotMissingFirst = "-";
        const double attachTexBudgetMs = (interactivePacing && !captureArmed) ? 3.0 : 0.0;
        drainPendingAttachTextures(attachTexBudgetMs);
        for (auto& readyPayload : asyncAttach.readyPayloads) {
          if (readyPayload.isCosmetic) {
            commitAttachMeshPayload(std::move(readyPayload), cosmeticMeshBooks, cosmeticMeshTried, attachTexBudgetMs);
          } else {
            commitAttachMeshPayload(std::move(readyPayload), attachMeshBooks, attachMeshTried, attachTexBudgetMs);
          }
        }
        asyncAttach.readyPayloads.clear();
        const std::int32_t attachActiveOwner = observedPlayer >= 0
          ? observedPlayer : g_spectateDirector.targetIndex();
        float attachCamEye[3] = {0.0f, 0.0f, 0.0f};
        float attachCamPitchDeg = 0.0f;
        float attachCamYawDeg = 0.0f;
        const bool attachCamPoseValid = renderer.cameraPoseMapWorld(
          attachCamEye, attachCamPitchDeg, attachCamYawDeg);
        float attachCamFwd[3] = {1.0f, 0.0f, 0.0f};
        if (attachCamPoseValid) {
          constexpr float kRadPerDeg = 3.14159265358979323846f / 180.0f;
          const float pitchRad = attachCamPitchDeg * kRadPerDeg;
          const float yawRad = attachCamYawDeg * kRadPerDeg;
          const float cp = std::cos(pitchRad);
          attachCamFwd[0] = cp * std::cos(yawRad);
          attachCamFwd[1] = cp * std::sin(yawRad);
          attachCamFwd[2] = -std::sin(pitchRad);
        }
        auto& attachOwnerVisibility = scratchAttachOwnerVisibility;
        attachOwnerVisibility.clear();
        const auto classifyAttachOrigin = [&](std::int32_t entityId,
            const float (&originVec)[3]) -> std::pair<int, float> {
          if (entityId >= 0 && entityId == attachActiveOwner) {
            return {0, 0.0f};
          }
          if (!attachCamPoseValid) {
            return {1, 0.0f};
          }
          const float dx = originVec[0] - attachCamEye[0];
          const float dy = originVec[1] - attachCamEye[1];
          const float dz = originVec[2] - attachCamEye[2];
          const float distSq = dx * dx + dy * dy + dz * dz;
          const float fwdDot = dx * attachCamFwd[0] + dy * attachCamFwd[1] + dz * attachCamFwd[2];
          const int visTier = fwdDot > -64.0f ? 1 : 2;
          return {visTier, distSq};
        };
        const double sm5T2 = pacingNowMs();
        sm5BuildInstMs = sm5T2 - sm5T1;
        static std::int32_t cachedWeaponLookupTick = -2;
        static std::size_t cachedWeaponLookupPrecacheCount = 0;
        static std::unordered_map<int, tf2::native::PlayerWeaponLookup> cachedWeaponLookups;
        static std::uint64_t cachedWeaponLookupSessionGen = 0;
        if (cachedWeaponLookupSessionGen != g_demoSessionGeneration) {
          cachedWeaponLookupSessionGen = g_demoSessionGeneration;
          cachedWeaponLookupTick = -2;
          cachedWeaponLookupPrecacheCount = 0;
          cachedWeaponLookups.clear();
        }
        if (cachedWeaponLookupTick != resolvedSceneTick
            || cachedWeaponLookupPrecacheCount != demoNetworkSummary.modelPrecache.size()) {
          cachedWeaponLookups.clear();
          cachedWeaponLookupTick = resolvedSceneTick;
          cachedWeaponLookupPrecacheCount = demoNetworkSummary.modelPrecache.size();
        }
        const auto findPlayerWeaponCached = [&](int playerIdx) -> const tf2::native::PlayerWeaponLookup& {
          auto it = cachedWeaponLookups.find(playerIdx);
          if (it != cachedWeaponLookups.end()) return it->second;
          auto res = cachedWeaponLookups.emplace(playerIdx,
            tf2::native::findPlayerWeaponInput(currentEntityStates,
              demoNetworkSummary.serverClassSchemas, playerIdx, demoNetworkSummary.modelPrecache));
          return res.first->second;
        };
        if (playerWeaponAttachEnabled && !canReuseSubTickAttach) {
          auto& rankedHolders = scratchRankedHolders;
          rankedHolders.clear();
          for (std::size_t idx = 0; idx < drawCandidates.size(); ++idx) {
            const auto& holder = drawCandidates[idx];
            if (!holder.transform.hasOrigin || holder.viewModelSkipped) continue;
            const bool holderIsPlayer = holder.className.find("Player") != std::string::npos
              || holder.className.find("TFPlayer") != std::string::npos
              || holder.playerClassFallback;
            if (!holderIsPlayer) continue;
            const auto vis = classifyAttachOrigin(
              static_cast<std::int32_t>(holder.entityIndex), holder.transform.origin);
            attachOwnerVisibility[static_cast<std::int32_t>(holder.entityIndex)] = vis;
            rankedHolders.push_back({idx, vis.first, vis.second, holder.entityIndex});
          }
          std::stable_sort(rankedHolders.begin(), rankedHolders.end(),
            [](const RankedHolder& lhs, const RankedHolder& rhs) {
              if (lhs.tier != rhs.tier) return lhs.tier < rhs.tier;
              if (lhs.distSq != rhs.distSq) return lhs.distSq < rhs.distSq;
              return lhs.entityIdx < rhs.entityIdx;
            });
          for (const auto& ranked : rankedHolders) {
            const auto& holder = drawCandidates[ranked.candidateIdx];
            std::string bodyKey = holder.cacheKey;
            if (bodyKey.empty() || entityMeshKeyByPath.count(holder.modelPath)) {
              const auto found = entityMeshKeyByPath.find(holder.modelPath);
              if (found != entityMeshKeyByPath.end()) bodyKey = found->second;
            }
            HeldWeapon held;
            if (bodyKey.empty()
                || !findHoldPoint(bodyKey, held.holdBone, held.holdLocal, held.holdSource)) {
              ++attachNoHoldPoint;
              continue;
            }
            const double lookStartMs = g_perfScene.active ? tf2::native::main_internal::traceNowMs() : 0.0;
            held.lookup = findPlayerWeaponCached(static_cast<int>(holder.entityIndex));
            if (g_perfScene.active) {
              g_perfScene.attachLookupMs += tf2::native::main_internal::traceNowMs() - lookStartMs;
            }
            if (held.lookup.refusal != tf2::native::PlayerWeaponRefusal::None) {
              ++attachRefused;
              if (held.lookup.refusal == tf2::native::PlayerWeaponRefusal::EffectNoDraw) {
                ++attachRefusedNoDraw;
              } else if (held.lookup.refusal == tf2::native::PlayerWeaponRefusal::WeaponNotActive) {
                ++attachRefusedInactive;
              }
              if (attachRefusalFirst == "-") {
                attachRefusalFirst = std::string("ent=") + std::to_string(holder.entityIndex)
                  + ":" + tf2::native::playerWeaponRefusalName(held.lookup.refusal);
              }
              continue;
            }
            if (!held.lookup.hasEffectsSlot || !held.lookup.hasWeaponStateSlot) {
              ++attachSlotMissing;
              if (attachSlotMissingFirst == "-") {
                attachSlotMissingFirst = std::string("ent=") + std::to_string(holder.entityIndex)
                  + ":hasEffects=" + (held.lookup.hasEffectsSlot ? "1" : "0")
                  + ":hasState=" + (held.lookup.hasWeaponStateSlot ? "1" : "0");
                traceFmt("wa1: slotMissing weapon=%zu hasEffects=%d hasState=%d",
                  holder.entityIndex,
                  held.lookup.hasEffectsSlot ? 1 : 0,
                  held.lookup.hasWeaponStateSlot ? 1 : 0);
              }
            }
            std::string weaponCacheKey;
            if (interactivePlayback) {
              std::string normalizedPath;
              bool deferred = false;
              const bool resolvedFast = tryResolveAttachMeshFast(
                held.lookup.worldModelPath, attachMeshBooks, attachMeshTried,
                weaponCacheKey, normalizedPath, deferred, true);
              if (g_perfScene.active && !held.lookup.worldModelPath.empty()) ++g_perfScene.attachCalls;
              if (!resolvedFast && deferred) {
                pendingSceneAttach.push_back({
                  held.lookup.worldModelPath, std::move(normalizedPath),
                  tf2::native::EntityMeshPriority::HeldWeapon, "attach", false,
                  static_cast<std::int32_t>(holder.entityIndex), ranked.tier, ranked.distSq});
              }
            } else {
              weaponCacheKey = supplyAttachMesh(
                held.lookup.worldModelPath, attachMeshBooks, attachMeshTried,
                tf2::native::EntityMeshPriority::HeldWeapon, "attach");
            }
            if (weaponCacheKey.empty()) {
              ++attachNoWorldMesh;
              continue;
            }
            held.weaponCacheKey = weaponCacheKey;
            if (itemSchema && held.lookup.weaponEntityPresent
                && held.lookup.weaponEntityIndex >= 0
                && static_cast<std::size_t>(held.lookup.weaponEntityIndex) < currentEntityStates.size()) {
              const auto& wState = currentEntityStates[static_cast<std::size_t>(held.lookup.weaponEntityIndex)];
              const auto wAttrs = inspectWeaponAttrs(&wState);
              const int hTeam = holder.transform.hasTeam ? static_cast<int>(holder.transform.team) : 0;
              const auto extras = itemSchema->weaponExtras(wAttrs.itemDefIndex, hTeam, wAttrs.isFestivized, wAttrs.isAustralium);
              if (extras.weaponSkinOverride >= 0) held.weaponSkinOverride = extras.weaponSkinOverride;
              else if (wAttrs.entitySkin > 0) held.weaponSkinOverride = wAttrs.entitySkin;
              held.extraSkinOverride = extras.attachedSkinOverride;
              if (!extras.attachedModel.empty()) {
                std::string extraKey;
                if (interactivePlayback) {
                  std::string extraNorm;
                  bool extraDef = false;
                  const bool extraFast = tryResolveAttachMeshFast(
                    extras.attachedModel, attachMeshBooks, attachMeshTried,
                    extraKey, extraNorm, extraDef, true);
                  if (!extraFast && extraDef) {
                    pendingSceneAttach.push_back({
                      extras.attachedModel, std::move(extraNorm),
                      tf2::native::EntityMeshPriority::HeldWeapon, "attach-extra", false,
                      static_cast<std::int32_t>(holder.entityIndex), ranked.tier, ranked.distSq});
                  }
                } else {
                  extraKey = supplyAttachMesh(
                    extras.attachedModel, attachMeshBooks, attachMeshTried,
                    tf2::native::EntityMeshPriority::HeldWeapon, "attach-extra");
                }
                held.extraCacheKey = std::move(extraKey);
              }
            }
            heldWeaponEntities.insert(held.lookup.weaponEntityIndex);
            heldByPlayer[static_cast<std::int32_t>(holder.entityIndex)] = std::move(held);
          }
        }
        // One reserved instance per attach, taken out of the PROP budget: the
        // bodies keep the slots they already had, so enabling the attach cannot
        // push a player body out of the frame it is the subject of.
        const std::size_t attachBudget = std::min(heldByPlayer.size(), propBudget);
        propBudget -= attachBudget;
        // task-41: the value the `budget:` ledger line has always reported --
        // "what was left once the held-weapon instances took their reserved
        // slots". Cosmetics below take from propBudget too, and without this
        // snapshot that line would silently start meaning something else the day
        // a hat was switched on. With cosmetics off the two are equal, so the
        // line's text does not move.
        const std::size_t propBudgetAfterAttach = propBudget;
        std::size_t mapNetworkSubmitted = std::min(
          renderer.mapStaticPropInstanceCapacityLimit, mapNetworkDraws.size());
        const std::size_t staticPropBudget = renderer.mapStaticPropInstanceCapacityLimit - mapNetworkSubmitted;
        std::size_t attachDrawn = 0;
        std::size_t attachPoseMissing = 0;
        std::size_t attachOverBudget = 0;
        std::size_t attachSkippedStandalone = 0;
        auto& attachSignatures = scratchAttachSignatures;
        attachSignatures.clear();
        auto& cosmeticsByOwner = scratchCosmeticsByOwner;
        auto& cosmeticItemsByOwner = scratchCosmeticItemsByOwner;
        auto& cosmeticOwnedEntities = scratchCosmeticOwnedEntities;
        if (!canReuseSubTickAttach) {
          cosmeticsByOwner.clear();
          cosmeticItemsByOwner.clear();
          cosmeticOwnedEntities.clear();
        }
        std::size_t cosmeticExamined = 0;
        // renderable is the TABLE's count and includes rows task-40 routes to the
        // view-model pass; worldRenderable is the subset this stage may touch. The
        // two are printed side by side so the ledger's account stays closed:
        // worldRenderable = noOwnerBody + templateRefused + noMesh
        //                   + drawn + overBudget + poseUnavailable.
        std::size_t cosmeticRenderable = 0;
        std::size_t cosmeticWorldRenderable = 0;
        std::size_t cosmeticPoseUnavailable = 0;
        std::size_t cosmeticNoOwnerBody = 0;
        std::size_t cosmeticNoMesh = 0;
        std::size_t cosmeticOverBudget = 0;
        std::size_t cosmeticDrawn = 0;
        // How many standalone instances the prop pass gave up because the piece
        // is riding an owner's skeleton. Mirrors attachSkippedStandalone in the
        // held-weapon arm: this count is the proof the cull actually fired, and
        // it is the only way to separate "no hat on the floor" from "no hat at
        // all". It is deliberately NOT part of the worldRenderable identity --
        // that identity accounts for the table's rows, this accounts for the
        // entities the prop pass no longer sees.
        std::size_t cosmeticSkippedStandalone = 0;
        // How many of the frame's instance slots the cosmetics may occupy. Set
        // after the pre-pass, once the frame's demand is known.
        std::size_t cosmeticBudget = 0;
        std::size_t cosmeticDemand = 0;
        std::size_t cosmeticBonesMerged = 0;
        std::size_t cosmeticBonesBindPose = 0;
        std::size_t cosmeticBonesInvalid = 0;
        auto& cosmeticSignatures = scratchCosmeticSignatures;
        cosmeticSignatures.clear();
        // task-41: the TEMPLATE GUARD. task-40 left %s substitution unimplemented,
        // and its resolveWearablePath refuses to set a path source unless the
        // winning candidate is free of placeholders -- so no renderable row can
        // carry one. This is the second check, at the boundary where a string
        // becomes a file to open: if a template ever arrived here it would be
        // counted and REFUSED, never handed to the loader, because opening
        // "ring_%s.mdl" cannot succeed and a silent miss looks like a missing
        // asset rather than a bug in the table.
        std::size_t cosmeticTemplateRefused = 0;
        const auto hasPlaceholder = [](const std::string& value) {
          return value.find("%s") != std::string::npos
            || value.find('%') != std::string::npos;
        };
        if (canReuseSubTickAttach) {
          cosmeticExamined = s_attachReuseCosmExamined;
          cosmeticRenderable = s_attachReuseCosmRenderable;
          cosmeticWorldRenderable = s_attachReuseCosmWorldRenderable;
          cosmeticNoOwnerBody = s_attachReuseCosmNoOwnerBody;
          cosmeticNoMesh = s_attachReuseCosmNoMesh;
          cosmeticDemand = s_attachReuseCosmDemand;
          cosmeticTemplateRefused = s_attachReuseCosmTemplateRefused;
          cosmeticBudget = s_attachReuseCosmBudget;
          propBudget = (propBudget > cosmeticBudget) ? (propBudget - cosmeticBudget) : 0;
        } else {
          #include "main_frame_cosmetics.h"
          s_attachReuseGen = g_demoSessionGeneration;
          s_attachReuseTick = resolvedSceneTick;
          s_attachReuseWeaponOn = playerWeaponAttachEnabled;
          s_attachReuseCosmOn = tf2::native::main_internal::g_cliCosmetics;
          s_attachReuseCosmExamined = cosmeticExamined;
          s_attachReuseCosmRenderable = cosmeticRenderable;
          s_attachReuseCosmWorldRenderable = cosmeticWorldRenderable;
          s_attachReuseCosmNoOwnerBody = cosmeticNoOwnerBody;
          s_attachReuseCosmNoMesh = cosmeticNoMesh;
          s_attachReuseCosmDemand = cosmeticDemand;
          s_attachReuseCosmTemplateRefused = cosmeticTemplateRefused;
          s_attachReuseCosmBudget = cosmeticBudget;
          s_attachReuseValid = pendingSceneAttach.empty() && sceneTickResolved;
        }
        const double sm5T3 = pacingNowMs();
        sm5AttachMs = sm5T3 - sm5T2;
        // Map-placed ammo/health pack respawn tracker (TF2 game time: 10.0s, reset on round start).
        struct MapPickupEventRow {
          std::int32_t tick = -1;
          std::int32_t userId = -1;
          bool isAmmo = false;
          bool isHealth = false;
        };
        static const void* cachedPickupDemoPtr = nullptr;
        static std::size_t cachedPickupEventCount = static_cast<std::size_t>(-1);
        static std::uint64_t cachedPickupSessionGen = 0;
        static std::vector<MapPickupEventRow> cachedPickupEvents;
        static std::vector<std::int32_t> cachedRoundStartTicks;
        struct PickupHideWindow {
          std::int32_t startTick = -1;
          std::int32_t endTick = -1;
        };
        static std::unordered_map<std::uint16_t, PickupHideWindow> mapPickupHideWindows;
        static std::int32_t lastPickupTrackerTick = -1;
        const void* pickupDemoPtr = demoNetworkSummary.gameEvents.empty()
          ? nullptr : static_cast<const void*>(demoNetworkSummary.gameEvents.data());
        if (cachedPickupSessionGen != g_demoSessionGeneration
            || cachedPickupDemoPtr != pickupDemoPtr
            || cachedPickupEventCount != demoNetworkSummary.gameEvents.size()) {
          cachedPickupSessionGen = g_demoSessionGeneration;
          cachedPickupDemoPtr = pickupDemoPtr;
          cachedPickupEventCount = demoNetworkSummary.gameEvents.size();
          cachedPickupEvents.clear();
          cachedRoundStartTicks.clear();
          mapPickupHideWindows.clear();
          lastPickupTrackerTick = -1;
          for (const auto& ev : demoNetworkSummary.gameEvents) {
            if (ev.name == "teamplay_round_start") {
              cachedRoundStartTicks.push_back(ev.tick);
            } else if (ev.name == "item_pickup") {
              std::string itemName;
              std::int32_t uid = -1;
              for (const auto& f : ev.fields) {
                if (f.first == "item") itemName = f.second;
                else if (f.first == "userid") uid = static_cast<std::int32_t>(std::strtol(f.second.c_str(), nullptr, 10));
              }
              const bool isAmmo = itemName.rfind("ammopack_", 0) == 0;
              const bool isHealth = itemName.rfind("medkit_", 0) == 0 || itemName == "tf_health_pack";
              if ((isAmmo || isHealth) && uid > 0) {
                cachedPickupEvents.push_back(MapPickupEventRow{ev.tick, uid, isAmmo, isHealth});
              }
            }
          }
        }
        if (sceneTickKnown) {
          if (lastPickupTrackerTick >= 0 && sceneTick < lastPickupTrackerTick) {
            mapPickupHideWindows.clear();
          }
          lastPickupTrackerTick = sceneTick;
          const double pickupTickRate = g_playback.tickRate > 0.0 ? g_playback.tickRate : 66.6666667;
          const std::int32_t respawnTicks = static_cast<std::int32_t>(std::lround(10.0 * pickupTickRate));
          // Latest round start at or before sceneTick resets all map pickups.
          std::int32_t latestRoundStart = -1;
          for (const std::int32_t rs : cachedRoundStartTicks) {
            if (rs <= sceneTick && rs > latestRoundStart) latestRoundStart = rs;
          }
          // Record newly observed item_pickup events whose player is near a map pickup entity.
          const std::int32_t matchWindowTicks = static_cast<std::int32_t>(std::lround(0.45 * pickupTickRate));
          auto itEv = std::lower_bound(cachedPickupEvents.begin(), cachedPickupEvents.end(),
            sceneTick - matchWindowTicks,
            [](const MapPickupEventRow& row, std::int32_t t) { return row.tick < t; });
          for (; itEv != cachedPickupEvents.end() && itEv->tick <= sceneTick; ++itEv) {
            if (itEv->tick < latestRoundStart) continue;
            std::int32_t pickerEntity = -1;
            for (const auto& info : tf2::native::userInfosAtTick(demoNetworkSummary, itEv->tick)) {
              if (info.userId == static_cast<std::uint32_t>(itEv->userId)) {
                pickerEntity = info.entityIndex;
                break;
              }
            }
            if (pickerEntity <= 0 || static_cast<std::size_t>(pickerEntity) >= spectateSlots.size()
                || !spectateSlots[static_cast<std::size_t>(pickerEntity)].hasOrigin) {
              continue;
            }
            const auto& pOrig = spectateSlots[static_cast<std::size_t>(pickerEntity)].origin;
            std::uint16_t bestEnt = 0;
            float bestDist2 = 140.0f * 140.0f;
            bool foundBest = false;
            for (const auto& cand : drawCandidates) {
              if (!cand.transform.hasOrigin) continue;
              const bool candAmmo = cand.className.rfind("CItemAmmoPack", 0) == 0;
              const bool candHealth = cand.className.rfind("CItemHealthKit", 0) == 0;
              if ((itEv->isAmmo && !candAmmo) || (itEv->isHealth && !candHealth)) continue;
              const float dx = cand.transform.origin[0] - pOrig[0];
              const float dy = cand.transform.origin[1] - pOrig[1];
              const float dz = cand.transform.origin[2] - pOrig[2];
              const float d2 = dx * dx + dy * dy + dz * dz;
              if (d2 < bestDist2) {
                bestDist2 = d2;
                bestEnt = cand.entityIndex;
                foundBest = true;
              }
            }
            if (foundBest) {
              auto& win = mapPickupHideWindows[bestEnt];
              if (itEv->tick > win.startTick) {
                win.startTick = itEv->tick;
                win.endTick = itEv->tick + respawnTicks;
              }
            }
          }
          // Prune expired or pre-round-start windows.
          for (auto itW = mapPickupHideWindows.begin(); itW != mapPickupHideWindows.end(); ) {
            if (sceneTick < itW->second.startTick || sceneTick >= itW->second.endTick
                || itW->second.startTick < latestRoundStart) {
              itW = mapPickupHideWindows.erase(itW);
            } else {
              ++itW;
            }
          }
          if (!mapPickupHideWindows.empty() && !mapNetworkDraws.empty()) {
            const auto removedBegin = std::remove_if(mapNetworkDraws.begin(), mapNetworkDraws.end(),
              [&](const tf2::native::EntityModelDrawInstance& d) {
                return d.entityIndex >= 0
                  && mapPickupHideWindows.count(static_cast<std::uint16_t>(d.entityIndex)) != 0;
              });
            mapNetworkDraws.erase(removedBegin, mapNetworkDraws.end());
            mapNetworkSubmitted = std::min(mapNetworkSubmitted, mapNetworkDraws.size());
          }
        }
        for (const auto& instance : drawCandidates) {
          if (mapNetworkEntities.count(instance.entityIndex)) continue;
          const bool isMapRespawnPickup = instance.className.rfind("CItemAmmoPack", 0) == 0
            || instance.className.rfind("CItemHealthKit", 0) == 0;
          if (isMapRespawnPickup) {
            if (!tf2::native::entityDormantShouldDraw(sceneDormantByIndex, instance.entityIndex)) {
              continue;
            }
            if (mapPickupHideWindows.count(instance.entityIndex) != 0) {
              continue;
            }
          }
          if (tf2::native::main_internal::g_cliProjectileModels
              && tf2::native::isProjectileTrackClass(instance.className)) continue;
          if (!instance.transform.hasOrigin) continue;
          // T66 rule 1: a dead player left the candidate set above, at the tick
          // m_lifeState stopped being 0, so it can neither be drawn nor become the
          // camera target.
          const bool player = instance.className.find("Player") != std::string::npos
            || instance.className.find("TFPlayer") != std::string::npos
            || instance.playerClassFallback;
          if (!focused && player) {
            focused = tryFocusOrigin(instance.transform.origin[0], instance.transform.origin[1], instance.transform.origin[2]);
          }
          if (instance.viewModelSkipped) continue;
          if (playerWeaponAttachEnabled
              && heldWeaponEntities.count(static_cast<std::int32_t>(instance.entityIndex))) {
            // This weapon entity is in someone's hand this frame. Drawing it here
            // as well is the "two of the same gun in one frame" defect the attach
            // exists to avoid -- and the reason the skip is decided in the pre-pass
            // rather than after the fact.
            ++attachSkippedStandalone;
            continue;
          }
          // When weapon attachment is active, hide EF_NODRAW entities, carried
          // weapons (m_iState=1/2 or EF_BONEMERGE with owner), and inactive or
          // projectile-occupied slots so they do not pile up at (0,0,0) or float
          // when a player dies or switches, while real CTFDroppedWeapon entities
          // stay visible. Gated on playerWeaponAttachEnabled so off-baseline
          // gates keep identical pixels.
          if (static_cast<std::size_t>(instance.entityIndex) < currentEntityStates.size()) {
            const auto& liveState =
              currentEntityStates[static_cast<std::size_t>(instance.entityIndex)];
            if (liveState.classId < 0) continue;
            const auto& livePacked = entityFieldCache.fields(static_cast<std::size_t>(instance.entityIndex));
            if (livePacked.hasEffects && (livePacked.effects & 0x20) != 0) {
              continue;
            }
            if (livePacked.hasRenderMode && livePacked.renderMode == 10) {
              continue;
            }
            if (playerWeaponAttachEnabled && !player) {
              if (livePacked.hasEffects && (livePacked.effects & 0x01) != 0) {
                continue;
              }
              if (livePacked.hasMoveParent && livePacked.moveParent > 0) {
                const std::uint32_t parentSlot = static_cast<std::uint32_t>(livePacked.moveParent) & 0x7ffu;
                if (parentSlot > 0u && parentSlot <= 33u) {
                  continue;
                }
              }
            }
          }
          if ((playerWeaponAttachEnabled || interactivePlayback)
              && static_cast<std::size_t>(instance.entityIndex) < currentEntityStates.size()) {
            const auto& liveState =
              currentEntityStates[static_cast<std::size_t>(instance.entityIndex)];
            if (liveState.classId < 0) continue;
            const std::string* liveClass =
              static_cast<std::size_t>(liveState.classId)
                < demoNetworkSummary.serverClassSchemas.size()
              ? &demoNetworkSummary.serverClassSchemas[static_cast<std::size_t>(liveState.classId)].name
              : nullptr;
            const bool liveProjectile = liveClass && tf2::native::isProjectileTrackClass(*liveClass);
            if (!liveClass || (liveProjectile && playerWeaponAttachEnabled)) continue;
            const auto readStandaloneInt = [&liveState](const char* propName,
                                                        std::int64_t& outValue) {
              const auto* prop = tf2::native::findPropertyCandidate(liveState, propName);
              if (!prop || prop->type != tf2::native::SendPropType::Int) return false;
              outValue = prop->intValue;
              return true;
            };
            std::int64_t liveEffects = 0;
            const bool hasEffects = readStandaloneInt("m_fEffects", liveEffects);
            if (hasEffects && (liveEffects & 0x20) != 0) {
              continue;
            }
            // Ammo packs may reuse the dropped weapon's model path and slot.
            // Only the live weapon properties identify a carried weapon here.
            const bool isDroppedPickup = *liveClass == "CTFDroppedWeapon" || *liveClass == "CTFAmmoPack";
            if (isDroppedPickup && instance.transform.hasOrigin
                && std::fabs(instance.transform.origin[0]) < 1e-3f
                && std::fabs(instance.transform.origin[1]) < 1e-3f
                && std::fabs(instance.transform.origin[2]) < 1e-3f) {
              continue;
            }
            const bool isWeaponModelPath = instance.modelPath.rfind("models/weapons/", 0) == 0
              || instance.modelPath.rfind("models\\weapons\\", 0) == 0
              || instance.modelPath.rfind("models/workshop/weapons/", 0) == 0
              || instance.modelPath.rfind("models\\workshop\\weapons\\", 0) == 0
              || instance.modelPath.rfind("models/workshop_partner/weapons/", 0) == 0
              || instance.modelPath.rfind("models\\workshop_partner\\weapons\\", 0) == 0;
            const bool weaponCandidate = !liveProjectile && !isDroppedPickup
              && (liveClass->rfind("CWeapon", 0) == 0
                  || liveClass->rfind("CTFWeapon", 0) == 0
                  || isWeaponModelPath
                  || tf2::native::findPropertyCandidate(liveState, "m_iWorldModelIndex")
                  || tf2::native::findPropertyCandidate(liveState, "m_iClip1"));
            if (weaponCandidate) {
              if (playerWeaponAttachEnabled) {
                continue;
              }
              std::int64_t weaponState = -1;
              const bool stateKnown = readStandaloneInt("m_iState", weaponState);
              std::int64_t ownerHandle = -1;
              const bool ownerKnown = readStandaloneInt("m_hOwner", ownerHandle)
                || readStandaloneInt("m_hOwnerEntity", ownerHandle);
              const auto owner = static_cast<std::size_t>(ownerHandle & 0x7ff);
              const bool hasOwner = ownerKnown && ownerHandle >= 0
                && owner > 0 && owner < 0x7ff && owner < currentEntityStates.size()
                && currentEntityStates[owner].classId >= 0;
              if (interactivePlayback && hasOwner && (stateKnown || instance.worldModelIndexPath)) {
                const auto* active = tf2::native::findPropertyCandidate(
                  currentEntityStates[owner], "m_hActiveWeapon");
                const bool activeKnown = active && active->type == tf2::native::SendPropType::Int;
                const bool isActive = activeKnown
                  ? (active->intValue & 0x7ff) == instance.entityIndex
                  : stateKnown && weaponState == 2;
                const bool viewedOwner = static_cast<std::int32_t>(owner) == observedPlayer;
                const bool holstered = (activeKnown && !isActive) || (stateKnown && weaponState != 2);
                if (holstered || (isActive && viewedOwner)) {
                  traceFmt("weapon: standalone hidden tick=%d entity=%u owner=%zu class=%s active=%lld state=%lld reason=%s",
                    sceneTick, static_cast<unsigned>(instance.entityIndex), owner, liveClass->c_str(),
                    static_cast<long long>(activeKnown ? active->intValue & 0x7ff : -1),
                    static_cast<long long>(weaponState), holstered ? "holstered" : "first-person");
                  continue;
                }
              }
            }
          }
          {
            const bool isWearableClass =
              instance.className.rfind("CTFWearable", 0) == 0
              || instance.className == "CTFPowerupBottle"
              || instance.className == "CTFSpellBook";
            if (isWearableClass) {
              ++cosmeticSkippedStandalone;
              continue;
            }
          }
          if (tf2::native::main_internal::g_cliCosmetics
              && cosmeticOwnedEntities.count(static_cast<std::int32_t>(instance.entityIndex))) {
            // task-41, T83 shape: this wearable is about to ride its owner's
            // skeleton. Drawing it here as well would put the same hat on the map
            // origin AND on the player's head in one frame -- and the cull is
            // decided in the pre-pass rather than after the fact for the same
            // reason the weapon cull is: a body budget-dropped later must not
            // leave the piece drawn twice.
            ++cosmeticSkippedStandalone;
            continue;
          }
          std::string cacheKey = instance.cacheKey;
          if (cacheKey.empty() || entityMeshKeyByPath.count(instance.modelPath)) {
            const auto found = entityMeshKeyByPath.find(instance.modelPath);
            if (found != entityMeshKeyByPath.end()) cacheKey = found->second;
          }
          // T105: normalise once -- the deferral classification, the draw-stage
          // model identity and the paint lookup all want the same spelling.
          const std::string entityMeshNormalizedPath =
            tf2::native::normalizeModelPath(instance.modelPath);
          const bool hasMesh = !cacheKey.empty() && !instance.viewModelSkipped
            && (instance.renderable || instance.playerClassFallback);
          // Was THIS model left out by layer A's budget? The check is by the
          // model's own path, not by the demo's cache-key spelling, because the
          // deferred decision was made on the path and the draw's key came from
          // the precache table. Only consulted when the instance is actually
          // being submitted, so a model that the attach supplied on demand (and
          // is therefore resident) never reaches this classification at all.
          const bool budgetDeferred = hasMesh
            && prepareDeferredPaths.count(entityMeshNormalizedPath) != 0;
          const bool hasDrawSlot = player ? playerDraws < playerBudget : propDraws < propBudget;
          if (hasMesh && !hasDrawSlot) {
            if (player) { ++playerDroppedByBudget; } else { ++propDroppedByBudget; }
          }
          if (hasMesh && hasDrawSlot) {
            if (player) { ++playerDraws; } else { ++propDraws; }
            if (player) {
              // T85 8.3-2: a player body is drawn from ONE of two named sources,
              // never from an untraceable default. Either the entity carried
              // m_nModelIndex and the precache names the same path the pass drew,
              // or it carried no index and the class fallback named the class's
              // own model. "drawn, but neither proven" counts as unresolved, not
              // as a pass.
              ++playerModelChecked;
              bool hasOwnModelIndex = false;
              std::int64_t ownModelIndex = 0;
              if (static_cast<std::size_t>(instance.entityIndex) < currentEntityStates.size()) {
                const auto& entityState =
                  currentEntityStates[static_cast<std::size_t>(instance.entityIndex)];
                const auto modelIndexCandidates =
                  tf2::native::rankPropertyCandidates(entityState, "m_nModelIndex");
                if (!modelIndexCandidates.empty()) {
                  const auto modelIndexProperty =
                    entityState.properties.find(modelIndexCandidates.front().name);
                  if (modelIndexProperty != entityState.properties.end()) {
                    ownModelIndex =
                      modelIndexProperty->second.type == tf2::native::SendPropType::Float
                        ? static_cast<std::int64_t>(modelIndexProperty->second.x)
                        : modelIndexProperty->second.intValue;
                    hasOwnModelIndex = true;
                  }
                }
              }
              if (!hasOwnModelIndex) ++playerModelNoIndex;
              const std::string drawnModel = entityMeshNormalizedPath;
              std::string expectedModel;
              std::string statusText = "unresolved";
              if (hasOwnModelIndex) {
                const auto cachedModel = demoNetworkSummary.modelPrecache.find(
                  static_cast<std::uint16_t>(ownModelIndex));
                if (cachedModel == demoNetworkSummary.modelPrecache.end()) {
                  statusText = "index-missing-from-precache";
                } else {
                  expectedModel = tf2::native::normalizeModelPath(cachedModel->second);
                  statusText = expectedModel == drawnModel ? "index" : "index-mismatch";
                }
              } else if (instance.playerClassFallback && instance.transform.hasPlayerClass) {
                expectedModel = tf2::native::normalizeModelPath(
                  tf2::native::EntityModelResolver::defaultPlayerModelPath(
                    instance.transform.playerClass));
                statusText = expectedModel == drawnModel ? "class-fallback" : "class-mismatch";
              }
              if (statusText == "index") {
                ++playerModelIndexResolved;
              } else if (statusText == "class-fallback") {
                ++playerModelClassFallback;
              } else if (statusText == "unresolved") {
                ++playerModelUnresolved;
              } else {
                ++playerModelMismatched;
              }
              if (playerModelFirstMismatch.empty()
                  && (statusText == "unresolved" || statusText == "class-mismatch"
                      || statusText == "index-mismatch"
                      || statusText == "index-missing-from-precache")) {
                playerModelFirstMismatch = "ent=" + std::to_string(instance.entityIndex)
                  + " status=" + statusText
                  + " expected=" + (expectedModel.empty() ? std::string("-") : expectedModel)
                  + " drawn=" + (drawnModel.empty() ? std::string("-") : drawnModel);
              }
            }
            tf2::native::EntityModelDrawInstance draw;
            draw.cacheKey = cacheKey;
            draw.budgetDeferred = budgetDeferred;
            draw.entityIndex = static_cast<std::int32_t>(instance.entityIndex);
            draw.origin[0] = instance.transform.origin[0];
            draw.origin[1] = instance.transform.origin[1];
            draw.origin[2] = instance.transform.origin[2];
            draw.hasAngles = instance.transform.hasAngles;
            // A1c: a player body is DRAWN at its yaw, never at the eye angles.
            // Source feeds the view's pitch to the body_pitch pose parameter
            // (request.pose.aimPitch below already does exactly that); putting
            // m_angEyeAngles[0] into the draw matrix as well rotated the whole
            // body by the view pitch -- the gate traces carried pitch=51.176 at
            // ent=2/tick=17895 and pitch=84.353 at ent=8/tick=26866, and the
            // upright reading built from these rows inherited that tilt, so the
            // same pitch was counted twice. Roll is the same kind of view
            // instance, so both are zeroed here; only yaw places a CTFPlayer
            // body (T105-n30: the drawn body's yaw IS viewYaw).
            // A1c: a player BODY is drawn at its yaw. This loop also draws
            // props that reach the entity pass; their transform angles are
            // m_angRotation (a dropped weapon's or a grenade's real pitch and
            // roll), so the clean-up is gated on the same `player` flag the
            // budget split uses -- only a player's eye angles are the view.
            // A1d: one rule, one function (entity_model.h). The hat, the held
            // weapon and the overlay silhouette call the same one below; a call
            // site that spelled the rule again is how the overlay drifted.
            float bodyDrawAngles[3];
            tf2::native::playerBodyDrawAngles(
              player, instance.transform.angles, bodyDrawAngles);
            draw.angles[0] = bodyDrawAngles[0];
            draw.angles[1] = bodyDrawAngles[1];
            draw.angles[2] = bodyDrawAngles[2];
            // T105/task-37 Half B: the player's own leaf bake. The origin is the
            // entity's, not the eye's -- a model is lit where it stands, and the
            // eye can be a view-height above the floor in a different leaf.
            {
              struct EntityLeafCache {
                std::uint64_t gen = 0;
                bool daLight = false;
                bool valid = false;
                float x = 0.0f, y = 0.0f, z = 0.0f;
                bool hasLeafCube = false;
                int leafCubeIndex = -1;
                bool daSunVisible = false;
                tf2::native::EntityLeafCubeAbsence absence{};
                float color[6][3] = {};
              };
              static std::array<EntityLeafCache, 2048> s_entityLeafCache{};
              const std::size_t eIdx = static_cast<std::size_t>(instance.entityIndex);
              bool leafHit = false;
              if (eIdx < s_entityLeafCache.size()) {
                const auto& lc = s_entityLeafCache[eIdx];
                if (lc.valid && lc.gen == g_demoSessionGeneration && lc.daLight == g_cliLightingPresetDa) {
                  const float ldx = draw.origin[0] - lc.x;
                  const float ldy = draw.origin[1] - lc.y;
                  const float ldz = draw.origin[2] - lc.z;
                  if (ldx * ldx + ldy * ldy + ldz * ldz <= 1.0f) {
                    draw.hasLeafCube = lc.hasLeafCube;
                    draw.leafCubeIndex = lc.leafCubeIndex;
                    draw.leafCubePoint[0] = draw.origin[0];
                    draw.leafCubePoint[1] = draw.origin[1];
                    draw.leafCubePoint[2] = draw.origin[2];
                    draw.daSunVisible = lc.daSunVisible;
                    draw.leafCubeAbsence = lc.absence;
                    if (lc.hasLeafCube) std::memcpy(draw.leafCubeColor, lc.color, sizeof(draw.leafCubeColor));
                    leafHit = true;
                  }
                }
              }
              if (!leafHit) {
                resolveLeafCube(draw.origin[0], draw.origin[1], draw.origin[2], draw);
                if (eIdx < s_entityLeafCache.size()) {
                  auto& lc = s_entityLeafCache[eIdx];
                  lc.gen = g_demoSessionGeneration;
                  lc.daLight = g_cliLightingPresetDa;
                  lc.x = draw.origin[0]; lc.y = draw.origin[1]; lc.z = draw.origin[2];
                  lc.hasLeafCube = draw.hasLeafCube;
                  lc.leafCubeIndex = draw.leafCubeIndex;
                  lc.daSunVisible = draw.daSunVisible;
                  lc.absence = draw.leafCubeAbsence;
                  if (draw.hasLeafCube) std::memcpy(lc.color, draw.leafCubeColor, sizeof(lc.color));
                  lc.valid = true;
                }
              }
            }
            // N17 item 3: the player's bodygroup selector. m_nBody picks which
            // model of each bodypart group to draw; it was read only for map
            // models, so every subgroup of a player body drew at once. The model's
            // own table decides what the value means -- a model with no bodygroup
            // table has bodyCount == 0 and ignores it.
            if (static_cast<std::size_t>(instance.entityIndex) < currentEntityStates.size()) {
              const auto& bodyState =
                currentEntityStates[static_cast<std::size_t>(instance.entityIndex)];
              const auto bodyCandidates =
                tf2::native::rankPropertyCandidates(bodyState, "m_nBody");
              std::int64_t bodyValue = 0;
              if (!bodyCandidates.empty()) {
                const auto bodyProperty = bodyState.properties.find(bodyCandidates.front().name);
                if (bodyProperty != bodyState.properties.end()) {
                  bodyValue = bodyProperty->second.type == tf2::native::SendPropType::Float
                    ? static_cast<std::int64_t>(bodyProperty->second.x)
                    : bodyProperty->second.intValue;
                }
              }
              draw.body = bodyValue > 0 ? static_cast<std::uint32_t>(bodyValue) : 0u;
            }
            if (player && !tf2::native::main_internal::g_cliCosmetics) {
              draw.body = 0u;
            }
            if (player && itemSchema) {
              const auto parts = entityBodyPartsByCacheKey.find(cacheKey);
              if (parts != entityBodyPartsByCacheKey.end()) {
                const auto entity = static_cast<int>(instance.entityIndex);
                const auto held = heldByPlayer.find(entity);
                const auto weapon = held == heldByPlayer.end()
                  ? findPlayerWeaponCached(entity)
                  : held->second.lookup;
                int weaponItem = -1;
                if (weapon.weaponEntityPresent && weapon.refusal != tf2::native::PlayerWeaponRefusal::EffectNoDraw
                    && weapon.refusal != tf2::native::PlayerWeaponRefusal::WeaponNotActive) {
                  const auto* definition = tf2::native::findPropertyCandidate(
                    currentEntityStates[weapon.weaponEntityIndex], "m_iItemDefinitionIndex");
                  if (definition && definition->type == tf2::native::SendPropType::Int
                      && definition->intValue >= 0 && definition->intValue <= (std::numeric_limits<int>::max)()) {
                    weaponItem = static_cast<int>(definition->intValue);
                  }
                }
                struct CachedOwnedWeapons {
                  std::int32_t tick = -1;
                  std::int32_t weaponEnt = -2;
                  std::vector<int> items;
                };
                static std::unordered_map<int, CachedOwnedWeapons> s_ownedWeaponCache;
                static std::uint64_t s_ownedWeaponSessionGen = 0;
                if (s_ownedWeaponSessionGen != g_demoSessionGeneration) {
                  s_ownedWeaponSessionGen = g_demoSessionGeneration;
                  s_ownedWeaponCache.clear();
                }
                auto& cachedOwned = s_ownedWeaponCache[entity];
                if (cachedOwned.tick != resolvedSceneTick || cachedOwned.weaponEnt != weapon.weaponEntityIndex) {
                  cachedOwned.tick = resolvedSceneTick;
                  cachedOwned.weaponEnt = weapon.weaponEntityIndex;
                  cachedOwned.items.clear();
                  if (static_cast<std::size_t>(entity) < currentEntityStates.size()) {
                    const auto& pState = currentEntityStates[static_cast<std::size_t>(entity)];
                    for (const auto& [propName, propVal] : pState.properties) {
                      if (propVal.type != tf2::native::SendPropType::Int) continue;
                      if (propName.find("m_hMyWeapons.") == std::string::npos) continue;
                      const std::uint32_t handle = static_cast<std::uint32_t>(propVal.intValue);
                      if (handle == 0 || handle == 0x1fffffu || handle == 0xffffffffu) continue;
                      const std::size_t wIdx = static_cast<std::size_t>(handle & 0x7ffu);
                      if (wIdx >= currentEntityStates.size() || currentEntityStates[wIdx].classId < 0) continue;
                      const auto* def = tf2::native::findPropertyCandidate(currentEntityStates[wIdx], "m_iItemDefinitionIndex");
                      if (def && def->type == tf2::native::SendPropType::Int
                          && def->intValue >= 0 && def->intValue <= (std::numeric_limits<int>::max)()) {
                        cachedOwned.items.push_back(static_cast<int>(def->intValue));
                      }
                    }
                  }
                }
                static const std::vector<int> noCosmeticItems;
                const auto items = cosmeticItemsByOwner.find(entity);
                const auto& wearables = (!tf2::native::main_internal::g_cliCosmetics || items == cosmeticItemsByOwner.end())
                  ? noCosmeticItems : items->second;
                const int team = instance.transform.hasTeam && instance.transform.team == 2 ? 2
                  : instance.transform.hasTeam && instance.transform.team == 3 ? 3 : 0;
                draw.body = tf2::native::computePlayerBody(parts->second, *itemSchema, team, wearables, weaponItem, draw.body, &cachedOwned.items);
                auto& previousBody = tracedPlayerBodies[entity];
                if (previousBody != draw.body) {
                  previousBody = draw.body;
                  std::string itemIds;
                  for (int item : wearables) {
                    if (!itemIds.empty()) itemIds += ',';
                    itemIds += std::to_string(item);
                  }
                  traceFmt("bodygroup: ent=%d class=%s body=%u hidden=%s items=%s weapon=%d style=default",
                    entity, instance.modelPath.c_str(), draw.body,
                    tf2::native::selectedPlayerBodygroups(parts->second, draw.body).c_str(),
                    itemIds.empty() ? "-" : itemIds.c_str(), weaponItem);
                }
              }
            }
            // N17 item 3 positive control. The demo's players all report m_nBody = 0,
            // so the selector's non-zero half cannot be exercised from the recording.
            // This override names the value to force for every player draw; with it a
            // single frame shows both sides -- the class whose bodypart model 1 is
            // empty keeps its picture, the class whose model 1 is a different mesh
            // changes -- which is what separates "the selector is consumed" from
            // "the selector is parsed and dropped". Off unless the env names a value.
            static const char* const bodyMutationEnv = std::getenv("TF2_NATIVE_BODY_MUTATION");
            if (bodyMutationEnv != nullptr) {
              const long forcedBody = std::strtol(bodyMutationEnv, nullptr, 0);
              if (forcedBody >= 0) {
                draw.body = static_cast<std::uint32_t>(forcedBody);
                ++entityBodyMutationInstances;
              }
            }
            // T105: the team colour below is a FALLBACK for a mesh with no
            // texture (the original note two lines down says the skin family is
            // the paint index, not a tint, and it is right). The pixel shader
            // consumes this as `albedo = sampled * colour.rgb` when colour.a is
            // 1, so applying it to a painted mesh darkened every player to a
            // single-team silhouette: red skin, red cap, red shoes. A painted
            // mesh draws white and lets the skin family's own colour through.
            // T105: the key the paint stage published is not always the key this
            // stage holds -- the demo's spelling and the prepared mesh's spelling
            // both reach here. Measured: 35 instances still counted as fallback
            // while every prepared model reported painted slots, so the lookup
            // falls back to the normalised model path and only a model with no
            // painted slot ANYWHERE keeps the tint.
            std::uint32_t paintedSlotCount = 0u;
            const auto paintedSlotsForKey = entityPaintedSlotCountByKey.find(cacheKey);
            if (paintedSlotsForKey != entityPaintedSlotCountByKey.end()) {
              paintedSlotCount = paintedSlotsForKey->second;
            }
            if (paintedSlotCount == 0u) {
              const auto paintedSlotsForPath =
                entityPaintedSlotCountByNormalizedPath.find(entityMeshNormalizedPath);
              if (paintedSlotsForPath != entityPaintedSlotCountByNormalizedPath.end()) {
                paintedSlotCount = paintedSlotsForPath->second;
              }
            }
            const bool entityIsPainted = paintedSlotCount > 0u;
            if (budgetDeferred) {
              // Not resident this frame: nothing is drawn, so this instance is
              // neither white nor tinted. White is set anyway so no future code
              // path can inherit a team colour through it.
              draw.color[0] = 1.0f; draw.color[1] = 1.0f; draw.color[2] = 1.0f; draw.color[3] = 1.0f;
              ++entityTintDeferredInstances;
            } else if (entityIsPainted && !entityTintMutation) {
              draw.color[0] = 1.0f; draw.color[1] = 1.0f; draw.color[2] = 1.0f; draw.color[3] = 1.0f;
              ++entityTintWhiteInstances;
            } else {
              if (instance.transform.hasTeam && instance.transform.team == 2) {
                draw.color[0] = 0.86f; draw.color[1] = 0.28f; draw.color[2] = 0.22f;
              } else if (instance.transform.hasTeam && instance.transform.team == 3) {
                draw.color[0] = 0.28f; draw.color[1] = 0.52f; draw.color[2] = 0.86f;
              } else {
                draw.color[0] = 0.72f; draw.color[1] = 0.74f; draw.color[2] = 0.70f;
              }
              draw.color[3] = 1.0f;
              ++entityTintFallbackInstances;
              ++entityTintFallbackKeyCounts[(player ? "player:" : "prop:")
                + entityMeshNormalizedPath];
            }
            // Player combat status glow tint:
            //   TF_COND_INVULNERABLE (bit 5)  -> bright metallic team Uber sheen
            //   TF_COND_CRITBOOSTED (11,33-40,44,56,105) -> pulsing Kritzkrieg crit tint
            //   Mini-Crit / Jarate (16,19,24) -> golden-yellow tint
            if (player && !budgetDeferred && instance.entityIndex > 0
                && static_cast<std::size_t>(instance.entityIndex) < currentEntityStates.size()) {
              struct CachedPlayerCond {
                std::uint64_t gen = 0;
                std::int32_t tick = -2;
                std::uint32_t bits[4] = {0u, 0u, 0u, 0u};
              };
              static std::array<CachedPlayerCond, 64> s_playerCondCache{};
              std::uint32_t pCond[4] = {0u, 0u, 0u, 0u};
              const std::size_t pSlot = static_cast<std::size_t>(instance.entityIndex);
              if (pSlot < s_playerCondCache.size()
                  && s_playerCondCache[pSlot].gen == g_demoSessionGeneration
                  && s_playerCondCache[pSlot].tick == resolvedSceneTick) {
                std::memcpy(pCond, s_playerCondCache[pSlot].bits, sizeof(pCond));
              } else {
                const auto& pProps = currentEntityStates[pSlot].properties;
                for (const auto& [pk, pv] : pProps) {
                  if (pv.type != tf2::native::SendPropType::Int) continue;
                  const std::uint32_t bits = static_cast<std::uint32_t>(pv.intValue & 0xFFFFFFFFll);
                  const auto hasSuffix = [&](const char* suf, std::size_t len) {
                    return pk == suf || (pk.size() > len + 1 && pk[pk.size() - len - 1] == '.'
                      && pk.compare(pk.size() - len, len, suf) == 0);
                  };
                  if (hasSuffix("m_nPlayerCond", 13) || hasSuffix("_condition_bits", 15)) pCond[0] |= bits;
                  else if (hasSuffix("m_nPlayerCondEx", 15)) pCond[1] |= bits;
                  else if (hasSuffix("m_nPlayerCondEx2", 16)) pCond[2] |= bits;
                  else if (hasSuffix("m_nPlayerCondEx3", 16)) pCond[3] |= bits;
                }
                if (pSlot < s_playerCondCache.size()) {
                  s_playerCondCache[pSlot].gen = g_demoSessionGeneration;
                  s_playerCondCache[pSlot].tick = resolvedSceneTick;
                  std::memcpy(s_playerCondCache[pSlot].bits, pCond, sizeof(pCond));
                }
              }
              const auto hasCondBit = [&](std::uint32_t b) {
                return b < 128u && ((pCond[b / 32u] >> (b % 32u)) & 1u) != 0u;
              };
              const bool uberInvuln = hasCondBit(5u);
              const bool critBoost = hasCondBit(11u) || hasCondBit(33u) || hasCondBit(34u)
                || hasCondBit(35u) || hasCondBit(37u) || hasCondBit(38u) || hasCondBit(39u)
                || hasCondBit(40u) || hasCondBit(44u) || hasCondBit(56u) || hasCondBit(105u);
              const bool miniCritOrJarate = hasCondBit(16u) || hasCondBit(19u) || hasCondBit(24u);
              if (uberInvuln) {
                if (instance.transform.hasTeam && instance.transform.team == 2) {
                  draw.color[0] = 1.45f; draw.color[1] = 0.55f; draw.color[2] = 0.48f;
                } else if (instance.transform.hasTeam && instance.transform.team == 3) {
                  draw.color[0] = 0.52f; draw.color[1] = 0.92f; draw.color[2] = 1.50f;
                } else {
                  draw.color[0] = 1.35f; draw.color[1] = 1.35f; draw.color[2] = 1.10f;
                }
              } else if (critBoost) {
                const float pulse = 0.85f + 0.25f * std::sin(static_cast<float>(sceneTick) * 0.25f);
                if (instance.transform.hasTeam && instance.transform.team == 2) {
                  draw.color[0] = 1.38f * pulse; draw.color[1] = 0.42f * pulse; draw.color[2] = 0.42f * pulse;
                } else if (instance.transform.hasTeam && instance.transform.team == 3) {
                  draw.color[0] = 0.44f * pulse; draw.color[1] = 0.78f * pulse; draw.color[2] = 1.42f * pulse;
                } else {
                  draw.color[0] = 1.30f * pulse; draw.color[1] = 1.15f * pulse; draw.color[2] = 0.50f * pulse;
                }
              } else if (miniCritOrJarate) {
                draw.color[0] = 1.25f; draw.color[1] = 1.12f; draw.color[2] = 0.45f;
              }
            }
            // T60: the skin family is the paint index, not a tint. Family 0 is
            // red and family 1 is blu in every class model's table; an entity
            // whose team is unknown keeps family 0 rather than a colour average.
            // A model that ships ONE family has no blu family, and asking for one
            // is what left 5 of 96 instances atlas-painted on 2026-10-28: the
            // engine clamps an out-of-range paint index to the model's default
            // family, so the request is clamped before the bucket key is built --
            // the same rule the paint stage used to decide which keys to upload.
            const std::uint32_t requestedSkinFamily = !player && instance.transform.hasSkin
              && instance.transform.skin >= 0
              && static_cast<std::uint64_t>(instance.transform.skin) <= UINT32_MAX
              ? static_cast<std::uint32_t>(instance.transform.skin)
              : (instance.transform.hasTeam && instance.transform.team == 3) ? 1u : 0u;
            std::uint32_t drawnSkinFamilyCount = 0;
            const auto drawnFamilyCount = entitySkinFamilyCountByKey.find(cacheKey);
            if (drawnFamilyCount != entitySkinFamilyCountByKey.end()) {
              drawnSkinFamilyCount = drawnFamilyCount->second;
            }
            draw.skinFamily = tf2::native::effectiveSkinFamily(drawnSkinFamilyCount, requestedSkinFamily);
            // Animation, when this entity has a sequence and the model has a
            // table to look it up in. Anything short of a complete pose leaves
            // the instance in the bind-pose path and records why.
            // T61.1: what THIS entity sampled. Declared outside the drive
            // block because the ledger below is printed after it, and a
            // reading that says "a sequence was resolved" without saying
            // which entity sampled it is the hole this closes.
            std::string ledgerState = "-";
            std::int32_t ledgerSeq = -1;
            std::string ledgerLabel = "-";
            // T61.1: the clip the drive block ACTUALLY submitted this frame. It is
            // not sampled.sequenceLabel: under the pose-grid blend that name is the
            // heaviest contributing layer, so a body that is walking reports
            // stand_PRIMARY while its pixels move (that is the false red T62 hit on
            // soldier and medic). The gate joins the ledger's label= to the anim:
            // pick line's movingLabel/idleLabel, which is the CHOSEN clip, and this
            // is the only place where the chosen clip is still in scope when the
            // ledger prints -- the PlayerAnimationRuntime reference lives inside the
            // drive block, one scope down.
            std::string ledgerPickedLabel = "-";
            // T61.1: the state layer the drive block picked through ("crouch",
            // "crouchwalk", "flinch"), or "-" when it picked none. The gate joins
            // this tag to the matching pick so a crouch-walk body is not read as a
            // mismatch against the plain moving pick.
            std::string ledgerLayerTag = "-";
            std::int32_t ledgerFrame = -1;
            std::int32_t ledgerFrameCount = 0;
            std::int32_t ledgerLocalFrame = -1;
            std::int32_t ledgerSectionFrames = 0;
            std::size_t ledgerSkinBones = 0;
            std::size_t ledgerValidBones = 0;
            float ledgerCycle = -1.0f;
            // T105-n17: filled by the drive block, printed by the blend trace
            // after the pose is sampled (the sampler is what drops layers).
            PlayerBlendReading blendReading;
            tf2::native::AnimationInputStatus animStatus = tf2::native::AnimationInputStatus::ModelMissing;
            std::string animReason;
            const auto* binding = animationBindings.resolve(instance.modelPath, animStatus, animReason);
            ++animationStats.bindingsResolved;
            if (binding != nullptr) ++animationStats.bindingsUsable;
            tf2::native::AnimationSampleRequest request;
            tf2::native::AnimationSequenceTransition* sequenceTransition = nullptr;
            request.tick = resolvedSceneTick;
            // The demo's own tick rate, not a constant: it is what turns a tick
            // into an animation cursor, and it varies with the recording.
            request.tickRate = static_cast<float>(g_playback.tickRate);
            std::string missingReason;
            readPlaybackState(instance.entityIndex, request, missingReason);
            // ===== D-26 item 3: non-player skinned entities ===================
            // Before this block a prop/vehicle/buildable submitted only the
            // server's m_flCycle (when the demo carried one) or nothing. D-26's
            // rule is the same arithmetic for every skinned entity, so a
            // non-player gets the tick-pure cycle from its load-time track.
            //
            // Inputs and where they come from:
            //   tick      resolvedSceneTick (the drawn tick)
            //   travelled the change-only sink, replayed by PhaseTickTrack
            //   stance    the same 8-tick window the player path uses
            //   clip      the clip the entity is already playing (m_nSequence)
            //   kind      skinnedEntityKindForClass() from the server class name
            //   runSpeed  0 -> phaseForTick's documented 300 fallback: the clip
            //             ground-speed source is D-26 item 7 and still needs an
            //             owner decision. This is recorded, not silently guessed.
            // OFF: the whole block is skipped and the server cycle is untouched.
            if (tickPhasePure && playerAnimationEnabled && !player && binding != nullptr) {
              const std::size_t pureSlot = static_cast<std::size_t>(instance.entityIndex);
              if (pureSlot < tickPhaseTracks.size()
                  && request.sequence >= 0
                  && static_cast<std::size_t>(request.sequence)
                       < binding->anims.sequences.size()) {
                const tf2::native::PhaseTickTrack& pureTrack = tickPhaseTracks[pureSlot];
                const std::int32_t npDesc =
                  binding->anims.sequences[static_cast<std::size_t>(request.sequence)].animDesc;
                float npTravelled = 0.0f;
                float npSpeed = 0.0f;
                bool npMoving = false;
                if (npDesc >= 0
                    && static_cast<std::size_t>(npDesc) < binding->anims.animations.size()
                    && readPureTrackMotion(pureTrack, resolvedSceneTick, &npTravelled,
                                           &npSpeed, &npMoving)) {
                  const auto& npAnim = binding->anims.animations[static_cast<std::size_t>(npDesc)];
                  if (npAnim.fps > 0.0f && npAnim.frameCount > 0) {
                    const float npClipSeconds = static_cast<float>(
                      static_cast<double>(npAnim.frameCount) / static_cast<double>(npAnim.fps));
                    const tf2::native::TickPhaseStance npStance =
                      tf2::native::phaseStanceForDrive(pureTrack.kind(), npMoving,
                                                       false, false, false, false);
                    const tf2::native::TickPhaseResult npPhase = pureTrack.phaseAt(
                      resolvedSceneTick, npStance, npClipSeconds, 0.0f);
                    if (npPhase.valid) {
                      request.cycle = npPhase.cycle;
                      request.hasCycle = true;
                      if (tickPhaseNpTraceLines < 24) {
                        ++tickPhaseNpTraceLines;
                        traceFmt("tickphase-np: ent=%d tick=%d kind=%s stance=%s valid=1 cycle=%.6f time=%.6f rate=%.6f travelled=%.3f clip=%.6f runSpeed=%.1f slot=%d speed=%.3f",
                          static_cast<int>(instance.entityIndex),
                          static_cast<int>(resolvedSceneTick),
                          tf2::native::skinnedEntityKindName(pureTrack.kind()),
                          tf2::native::tickPhaseStanceName(npStance),
                          static_cast<double>(npPhase.cycle),
                          static_cast<double>(npPhase.time),
                          static_cast<double>(npPhase.rate),
                          static_cast<double>(npTravelled),
                          static_cast<double>(npClipSeconds),
                          0.0,
                          static_cast<int>(instance.entityIndex),
                          static_cast<double>(npSpeed));
                      }
                    }
                  }
                }
              }
            }
            // T61: the third-person drive. Only when asked for, only for a
            // player body, and only once the binding resolved -- a clock whose
            // cycle nothing samples is a number with no picture behind it.
            // The speed is the origin delta over the ticks that actually
            // elapsed, not over one frame: a demo whose scene update runs at a
            // different cadence than its packets must still report units per
            // second.
            if (playerAnimationEnabled && player && binding != nullptr) {
              ++playerAnimEntities;
              PlayerAnimationRuntime& runtime = playerAnimationRuntimes[instance.entityIndex];
              // T105-n17: the clock step MOVED below the sequence pick (see the
              // block after the choice resolution). It cannot run here any more:
              // the idle rate is derived from the idle clip's own duration, and
              // the picker is what resolves which clip that is.
              const auto heldForPose = heldByPlayer.find(static_cast<std::int32_t>(instance.entityIndex));
              tf2::native::PlayerWeaponLookup fallbackWeapon;
              if (heldForPose == heldByPlayer.end()) {
                fallbackWeapon = findPlayerWeaponCached(static_cast<int>(instance.entityIndex));
              }
              const auto& poseWeapon = heldForPose != heldByPlayer.end()
                ? heldForPose->second.lookup : fallbackWeapon;
              std::string weaponPoseFamily;
              if (itemSchema && poseWeapon.weaponEntityIndex >= 0
                  && static_cast<std::size_t>(poseWeapon.weaponEntityIndex) < currentEntityStates.size()) {
                const auto* definition = tf2::native::findPropertyCandidate(
                  currentEntityStates[poseWeapon.weaponEntityIndex], "m_iItemDefinitionIndex");
                if (definition && definition->type == tf2::native::SendPropType::Int
                    && definition->intValue >= 0
                    && definition->intValue <= (std::numeric_limits<int>::max)()) {
                  const auto itemId = static_cast<int>(definition->intValue);
                  auto [slot, inserted] = playerWeaponAnimationSlots.try_emplace(itemId);
                  if (inserted) slot->second = itemSchema->modelCandidates(itemId).animationSlot;
                  weaponPoseFamily = slot->second;
                }
              }
              weaponPoseFamily = tf2::native::resolveWeaponPoseFamily(
                instance.modelPath, poseWeapon.weaponClassName, weaponPoseFamily);
              // Hauling a built Sentry/Dispenser/Teleporter switches Engineer onto BUILDING_DEPLOYED.
              if (instance.modelPath == "models/player/engineer.mdl"
                  && static_cast<std::size_t>(instance.entityIndex) < currentEntityStates.size()) {
                const auto* carrying = tf2::native::findPropertyCandidate(
                  currentEntityStates[static_cast<std::size_t>(instance.entityIndex)], "m_bCarryingObject");
                if (carrying && carrying->type == tf2::native::SendPropType::Int && carrying->intValue != 0) {
                  weaponPoseFamily = "building_deployed";
                }
              }
              const bool demoGrenadeReload = instance.modelPath == "models/player/demo.mdl"
                && (poseWeapon.weaponClassName == "CTFGrenadeLauncher"
                  || poseWeapon.weaponClassName == "CTFCannon");
              const bool stickyReload = instance.modelPath == "models/player/demo.mdl"
                && poseWeapon.weaponClassName == "CTFPipebombLauncher";
              const bool scoutPistolReload = instance.modelPath == "models/player/scout.mdl"
                && (poseWeapon.weaponClassName == "CTFPistol_Scout"
                  || poseWeapon.weaponClassName == "CTFPistol_ScoutSecondary");
              const bool engineerShotgunReload = instance.modelPath == "models/player/engineer.mdl"
                && weaponPoseFamily == "primary";
              const bool engineerPistolReload = instance.modelPath == "models/player/engineer.mdl"
                && poseWeapon.weaponClassName.rfind("CTFPistol", 0) == 0;
              const bool soldierRocketReload = instance.modelPath == "models/player/soldier.mdl"
                && (poseWeapon.weaponClassName.rfind("CTFRocketLauncher", 0) == 0
                  || poseWeapon.weaponClassName == "CTFParticleCannon");
              const bool familyHasNoReload = weaponPoseFamily == "melee"
                || weaponPoseFamily == "melee_allclass"
                || weaponPoseFamily == "pda"
                || weaponPoseFamily == "building"
                || weaponPoseFamily == "building_deployed"
                || (instance.modelPath == "models/player/engineer.mdl"
                    && (weaponPoseFamily == "item1" || weaponPoseFamily == "item2"));
              const bool engineerNoAttackFallback = instance.modelPath == "models/player/engineer.mdl"
                && (weaponPoseFamily == "item1" || weaponPoseFamily == "building"
                    || weaponPoseFamily == "building_deployed");
              PlayerSequenceChoice& choice = playerSequenceChoices[
                instance.modelPath + weaponPoseFamily + (soldierRocketReload ? ":rocket" : "")
                + (demoGrenadeReload ? ":grenade" : "")
                + (stickyReload ? ":sticky" : "") + (scoutPistolReload ? ":pistol" : "")
                + (engineerShotgunReload ? ":engshotgun" : "")
                + (engineerPistolReload ? ":engpistol" : "")];
              if (!choice.resolved) {
                choice.resolved = true;
                choice.idle = choosePlayerAnimationSequence(*binding, false, &choice.idleLabel);
                choice.moving = choosePlayerAnimationSequence(*binding, true, &choice.movingLabel);
                // T84: the state layers come from the SAME table and the same
                // matcher header; the predicates there are what keep
                // AttackCrouch_* out of the crouch pick. Frame counts travel
                // with the pick because the one-shot window is sized from them.
                const auto frameCountAt = [&binding](std::size_t index) -> std::int32_t {
                  const auto& sequence = binding->anims.sequences[index];
                  if (sequence.animDesc < 0
                      || static_cast<std::size_t>(sequence.animDesc) >= binding->anims.animations.size()) {
                    return 0;
                  }
                  return binding->anims.animations[static_cast<std::size_t>(sequence.animDesc)].frameCount;
                };
                const auto labelAt = [&binding](std::size_t index) -> const std::string& {
                  return binding->anims.sequences[index].label;
                };
                if (instance.modelPath == "models/player/sniper.mdl") {
                  const auto exact = [&](const char* label) {
                    return tf2::native::chooseExactPlayerSequence(
                      binding->anims.sequences.size(), labelAt, frameCountAt, label, nullptr);
                  };
                  choice.scopedBase = {exact("stand_deployed_PRIMARY"), exact("PRIMARY_deployed_movement"),
                    exact("crouch_deployed_PRIMARY"), exact("deployed_crouch_walk_PRIMARY"),
                    exact("swim_PRIMARY_DEPLOYED")};
                  choice.scopedAim = {exact("PRIMARY_aimmatrix_deployed"),
                    exact("PRIMARY_crouch_aimmatrix_deployed"), exact("PRIMARY_DEPLOYED_aimmatrix_swim")};
                } else if (instance.modelPath == "models/player/heavy.mdl") {
                  const auto exact = [&](const char* label) {
                    return tf2::native::chooseExactPlayerSequence(
                      binding->anims.sequences.size(), labelAt, frameCountAt, label, nullptr);
                  };
                  const std::int32_t crouchDeployed = exact("crouch_deployed_PRIMARY");
                  choice.scopedBase = {exact("stand_deployed_PRIMARY"), exact("PRIMARY_deployed_movement"),
                    crouchDeployed, crouchDeployed,
                    exact("PRIMARY_swim_deployed_movement")};
                  choice.scopedAim = {exact("PRIMARY_aimmatrix_deployed"),
                    exact("PRIMARY_aimmatrix_deployed_crouch"), exact("PRIMARY_aimmatrix_swim_deployed")};
                }
                if (playerAirAnimationEnabled) {
                  choice.air = tf2::native::choosePlayerAirSequences(
                    binding->anims.sequences.size(), weaponPoseFamily, labelAt, frameCountAt);
                  const auto swimSequence = [&](const std::string& family) {
                    return tf2::native::chooseExactPlayerSequence(
                      binding->anims.sequences.size(), labelAt, frameCountAt, "swim_" + family, nullptr);
                  };
                  if (!weaponPoseFamily.empty()) choice.swim = swimSequence(weaponPoseFamily);
                  if (choice.swim < 0) choice.swim = swimSequence("primary");
                  if (choice.swim < 0) choice.swim = swimSequence("secondary");
                  if (instance.modelPath == "models/player/scout.mdl") {
                    choice.doubleJump = tf2::native::chooseExactPlayerSequence(
                      binding->anims.sequences.size(), labelAt, frameCountAt, "jump_double_primary", nullptr);
                  }
                }
                const auto usableLeafAt = [&binding](std::size_t index) {
                  if (index >= binding->anims.sequences.size()) return false;
                  const auto& sequence = binding->anims.sequences[index];
                  if (sequence.weights.readable && sequence.weights.sum <= 0.0f) return false;
                  if (sequence.animDesc < 0) return false;
                  tf2::native::AnimationChannelCensus channels;
                  return tf2::native::censusAnimationChannels(binding->anims,
                    sequence.animDesc, channels) && channels.ok && channels.animatedBones > 0;
                };
                const auto usableActionAt = [&binding, &usableLeafAt](std::size_t index) {
                  if (usableLeafAt(index)) return true;
                  if (index >= binding->anims.sequences.size()) return false;
                  const auto& sequence = binding->anims.sequences[index];
                  for (const auto& al : sequence.autoLayers) {
                    if (al.sequence >= 0 && usableLeafAt(static_cast<std::size_t>(al.sequence))) return true;
                  }
                  return false;
                };
                std::int32_t crouchLocomotion = -1;
                std::string crouchLocomotionLabel;
                crouchLocomotion = tf2::native::chooseCrouchLocomotionSequence(
                  binding->anims.sequences.size(), labelAt, frameCountAt, &crouchLocomotionLabel);
                choice.crouchMoving = crouchLocomotion;
                choice.crouchMovingLabel = crouchLocomotionLabel;
                if (useAuthoredGait) {
                  tf2::native::AnimationPoseInput forward;
                  forward.hasMove = true;
                  forward.moveX = 1.0f;
                  for (std::size_t index = 0; index < binding->anims.sequences.size(); ++index) {
                    const auto& label = labelAt(index);
                    if (!tf2::native::sequenceLabelPrimaryTokenMatches(label, "crouch")
                        || !tf2::native::sequenceLabelHasSubstring(label, "crouch_walk_")) continue;
                    const auto sequence = static_cast<std::int32_t>(index);
                    if (tf2::native::animationMovementTiming(binding->anims, sequence, forward).groundSpeed <= 0.0f) continue;
                    choice.crouchMoving = sequence;
                    choice.crouchMovingLabel = label;
                    break;
                  }
                }
                const std::int32_t crouchPose = tf2::native::chooseCrouchPoseSequence(
                  binding->anims.sequences.size(), labelAt, frameCountAt, &choice.crouchIdleLabel);
                // Standing still: the pose wins when there is one, because a
                // locomotion cycle frozen at cycle 0 reads as a crouched run.
                choice.crouchIdle = crouchPose >= 0 ? crouchPose : crouchLocomotion;
                if (crouchPose < 0 && crouchLocomotion >= 0) {
                  choice.crouchIdleLabel = crouchLocomotionLabel;
                }
                choice.flinch = tf2::native::chooseFlinchSequence(
                  binding->anims.sequences.size(), labelAt, frameCountAt,
                  &choice.flinchLabel, &choice.flinchTicks);
                // T105-n17: the walk rung and the aim layer, from the same table
                // and the same header as every other pick. walk stays -1 on a
                // table with no standing walk cycle; the blend then reuses the
                // run clip for that rung and says walkFallback=1 in its trace
                // instead of pretending a clip exists.
                choice.walk = tf2::native::chooseWalkSequence(
                  binding->anims.sequences.size(), labelAt, frameCountAt, &choice.walkLabel);
                choice.aimIdle = tf2::native::chooseAimMatrixSequence(
                  binding->anims.sequences.size(), labelAt, frameCountAt, false,
                  &choice.aimIdleLabel);
                choice.aimMoving = tf2::native::chooseAimMatrixSequence(
                  binding->anims.sequences.size(), labelAt, frameCountAt, true,
                  &choice.aimMovingLabel);
                if (!weaponPoseFamily.empty()) {
                  const auto& family = weaponPoseFamily;
                  const auto usePose = [&](const std::string& wanted, std::int32_t& sequence,
                                           std::string& label) {
                    const auto match = tf2::native::chooseExactPlayerSequence(
                      binding->anims.sequences.size(), labelAt, frameCountAt, wanted, &label);
                    if (match >= 0) sequence = match;
                  };
                  usePose("stand_" + family, choice.idle, choice.idleLabel);
                  usePose("run_" + family, choice.moving, choice.movingLabel);
                  usePose("walk_" + family, choice.walk, choice.walkLabel);
                  usePose("crouch_" + family, choice.crouchIdle, choice.crouchIdleLabel);
                  usePose("crouch_walk_" + family, choice.crouchMoving, choice.crouchMovingLabel);
                  usePose(family + "_aimmatrix_idle", choice.aimIdle, choice.aimIdleLabel);
                  usePose(family + "_aimmatrix_run", choice.aimMoving, choice.aimMovingLabel);
                  // engineer.mdl ships BUILDING_DEPLOYED_aimmatrix_idle without _run; avoid PRIMARY_aimmatrix_run bleed.
                  if (family == "building_deployed" && choice.aimIdle >= 0
                      && choice.aimMovingLabel.rfind("BUILDING_DEPLOYED_", 0) != 0
                      && choice.aimMovingLabel.rfind("building_deployed_", 0) != 0) {
                    choice.aimMoving = choice.aimIdle;
                    choice.aimMovingLabel = choice.aimIdleLabel;
                  }
                }
                choice.attackPrimary = tf2::native::choosePlayerActionSequence(
                  binding->anims.sequences.size(), labelAt, frameCountAt,
                  tf2::native::PlayerActionKind::AttackPrimary, usableActionAt,
                  &choice.attackPrimaryLabel);
                if (!weaponPoseFamily.empty()) {
                  std::string famAttackLabel;
                  const std::int32_t famAttack = tf2::native::pickFamilyAttackSequence(
                    binding->anims.sequences.size(), labelAt, frameCountAt, usableActionAt,
                    weaponPoseFamily, false, famAttackLabel);
                  if (famAttack >= 0) {
                    choice.attackPrimary = famAttack;
                    choice.attackPrimaryLabel = famAttackLabel;
                  } else if (engineerNoAttackFallback) {
                    choice.attackPrimary = -1;
                    choice.attackPrimaryLabel.clear();
                  }
                }
                if (!familyHasNoReload) {
                  choice.reloadStart = tf2::native::choosePlayerActionSequence(
                    binding->anims.sequences.size(), labelAt, frameCountAt,
                    tf2::native::PlayerActionKind::ReloadStart, usableActionAt,
                    &choice.reloadStartLabel);
                  choice.reloadLoop = tf2::native::choosePlayerActionSequence(
                    binding->anims.sequences.size(), labelAt, frameCountAt,
                    tf2::native::PlayerActionKind::ReloadLoop, usableActionAt,
                    &choice.reloadLoopLabel);
                  choice.reloadEnd = tf2::native::choosePlayerActionSequence(
                    binding->anims.sequences.size(), labelAt, frameCountAt,
                    tf2::native::PlayerActionKind::ReloadEnd, usableActionAt,
                    &choice.reloadEndLabel);
                }
                // §19.1: the stance-aware picks, made once per model beside the
                // standing ones. The source state machine commits to a stance
                // family before it consults any clip ([S] tf_playeranimstate.cpp:
                // 939-941 for the attack family, multiplayer_animstate.cpp:179 for
                // reload), so a ducked body must not be handed the standing
                // sequence: the gesture layer applies a clip's delta over the T84
                // crouch base pose, and a standing delta over a crouched base is
                // the twist the owner reported. Guarded so a layer-off run does no
                // extra work and prints nothing new.
                if (tf2::native::main_internal::g_cliGestureLayer) {
                  using ActionKind = tf2::native::PlayerActionKind;
                  const std::string swimFamily = weaponPoseFamily.empty() ? "primary" : weaponPoseFamily;
                  const auto swimAction = [&](ActionKind action, const std::string& family, bool deployed = false) {
                    return tf2::native::choosePlayerSwimActionSequence(
                      binding->anims.sequences.size(), labelAt, usableActionAt, action, family, deployed);
                  };
                  choice.swimAttack = swimAction(ActionKind::AttackPrimary, swimFamily);
                  choice.swimAttackDeployed = swimAction(ActionKind::AttackPrimary, swimFamily, true);
                  choice.swimMelee = swimAction(ActionKind::AttackMelee,
                    tf2::native::sequenceLabelHasToken(swimFamily, "melee") ? swimFamily : "melee");
                  if (!familyHasNoReload) {
                    choice.swimReloadStart = swimAction(ActionKind::ReloadStart, swimFamily);
                    choice.swimReloadLoop = swimAction(ActionKind::ReloadLoop, swimFamily);
                    choice.swimReloadEnd = swimAction(ActionKind::ReloadEnd, swimFamily);
                  }
                  if (instance.modelPath == "models/player/scout.mdl") {
                    const auto pickScoutStunSwing = [&](const char* name) -> std::int32_t {
                      const auto seq = tf2::native::chooseExactPlayerSequence(
                        binding->anims.sequences.size(), labelAt, frameCountAt, name, nullptr);
                      if (seq >= 0 && usableActionAt(static_cast<std::size_t>(seq))) return seq;
                      return -1;
                    };
                    choice.scoutBallThrow = pickScoutStunSwing("stun_swing");
                    if (choice.scoutBallThrow < 0) choice.scoutBallThrow = pickScoutStunSwing("layer_stun_swing");
                    choice.scoutBallThrowCrouched = pickScoutStunSwing("stun_swing_crouch");
                    if (choice.scoutBallThrowCrouched < 0) choice.scoutBallThrowCrouched = choice.scoutBallThrow;
                  }
                  if (instance.modelPath == "models/player/medic.mdl") {
                    for (std::size_t crouched = 0; crouched < choice.medigunGestures.size(); ++crouched) {
                      for (std::size_t postfire = 0; postfire < choice.medigunGestures[crouched].size(); ++postfire) {
                        choice.medigunGestures[crouched][postfire] = tf2::native::chooseMedigunGestureSequence(
                          binding->anims.sequences.size(), labelAt, usableActionAt, crouched != 0, postfire != 0);
                      }
                    }
                  }
                  choice.attackMelee = tf2::native::choosePlayerActionSequence(
                    binding->anims.sequences.size(), labelAt, frameCountAt,
                    tf2::native::PlayerActionKind::AttackMelee, usableActionAt, nullptr);
                  choice.attackMeleeCrouched = tf2::native::choosePlayerActionSequence(
                    binding->anims.sequences.size(), labelAt, frameCountAt,
                    tf2::native::PlayerActionKind::AttackMelee, usableActionAt, nullptr, true);
                  choice.attackPrimaryCrouched = tf2::native::choosePlayerActionSequence(
                    binding->anims.sequences.size(), labelAt, frameCountAt,
                    tf2::native::PlayerActionKind::AttackPrimary, usableActionAt,
                    &choice.attackPrimaryCrouchedLabel, true);
                  if (!weaponPoseFamily.empty()) {
                    std::string famCrouchLabel;
                    const std::int32_t famCrouch = tf2::native::pickFamilyAttackSequence(
                      binding->anims.sequences.size(), labelAt, frameCountAt, usableActionAt,
                      weaponPoseFamily, true, famCrouchLabel);
                    if (famCrouch >= 0) {
                      choice.attackPrimaryCrouched = famCrouch;
                      choice.attackPrimaryCrouchedLabel = famCrouchLabel;
                    } else if (engineerNoAttackFallback) {
                      choice.attackPrimaryCrouched = -1;
                      choice.attackPrimaryCrouchedLabel.clear();
                    }
                  }
                  if (!familyHasNoReload) {
                    choice.reloadStartCrouched = tf2::native::choosePlayerActionSequence(
                      binding->anims.sequences.size(), labelAt, frameCountAt,
                      tf2::native::PlayerActionKind::ReloadStart, usableActionAt,
                      &choice.reloadStartCrouchedLabel, true);
                    choice.reloadLoopCrouched = tf2::native::choosePlayerActionSequence(
                      binding->anims.sequences.size(), labelAt, frameCountAt,
                      tf2::native::PlayerActionKind::ReloadLoop, usableActionAt,
                      &choice.reloadLoopCrouchedLabel, true);
                    choice.reloadEndCrouched = tf2::native::choosePlayerActionSequence(
                      binding->anims.sequences.size(), labelAt, frameCountAt,
                      tf2::native::PlayerActionKind::ReloadEnd, usableActionAt,
                      &choice.reloadEndCrouchedLabel, true);
                  }
                  if (soldierRocketReload) {
                    const auto rocketReload = [&](const char* label, std::string& selectedLabel) {
                      const auto sequence = tf2::native::chooseExactPlayerSequence(
                        binding->anims.sequences.size(), labelAt, frameCountAt, label, nullptr);
                      const bool usable = sequence >= 0 && usableActionAt(static_cast<std::size_t>(sequence));
                      selectedLabel = usable ? labelAt(static_cast<std::size_t>(sequence)) : "";
                      return usable ? sequence : -1;
                    };
                    choice.reloadStartCrouched = rocketReload("ReloadCrouch_PRIMARY", choice.reloadStartCrouchedLabel);
                    choice.reloadLoopCrouched = rocketReload("ReloadCrouch_PRIMARY_loop", choice.reloadLoopCrouchedLabel);
                    choice.reloadEndCrouched = rocketReload("ReloadCrouch_PRIMARY_end", choice.reloadEndCrouchedLabel);
                    choice.reloadStartAirborne = rocketReload("ReloadAirwalk_PRIMARY", choice.reloadStartAirborneLabel);
                    choice.reloadLoopAirborne = rocketReload("ReloadAirwalk_PRIMARY_loop", choice.reloadLoopAirborneLabel);
                    choice.reloadEndAirborne = rocketReload("ReloadAirwalk_PRIMARY_end", choice.reloadEndAirborneLabel);
                  }
                  if (demoGrenadeReload || stickyReload || scoutPistolReload
                      || engineerShotgunReload || engineerPistolReload) {
                    const auto pickReload = [&](const char* wanted, std::string& selectedLabel) {
                      const auto sequence = tf2::native::chooseExactPlayerSequence(
                        binding->anims.sequences.size(), labelAt, frameCountAt, wanted, nullptr);
                      const bool usable = sequence >= 0 && usableActionAt(static_cast<std::size_t>(sequence));
                      selectedLabel = usable ? labelAt(static_cast<std::size_t>(sequence)) : "";
                      return usable ? sequence : -1;
                    };
                    if (engineerShotgunReload) {
                      choice.reloadStart = pickReload("ReloadStand_PRIMARY", choice.reloadStartLabel);
                      if (choice.reloadStart < 0) choice.reloadStart = pickReload("layer_reload_arms_PRIMARY", choice.reloadStartLabel);
                      choice.reloadLoop = pickReload("a_PRIMARY_reload_loop", choice.reloadLoopLabel);
                      if (choice.reloadLoop < 0) choice.reloadLoop = pickReload("layer_reload_arms_PRIMARY_loop", choice.reloadLoopLabel);
                      choice.reloadEnd = pickReload("PRIMARY_reload_end", choice.reloadEndLabel);
                      if (choice.reloadEnd < 0) choice.reloadEnd = pickReload("layer_reload_arms_PRIMARY_end", choice.reloadEndLabel);
                      choice.reloadStartCrouched = pickReload("ReloadCrouch_PRIMARY", choice.reloadStartCrouchedLabel);
                      if (choice.reloadStartCrouched < 0) choice.reloadStartCrouched = pickReload("PRIMARY_reloadcrouch", choice.reloadStartCrouchedLabel);
                      choice.reloadLoopCrouched = pickReload("a_PRIMARY_reloadcrouch_loop", choice.reloadLoopCrouchedLabel);
                      if (choice.reloadLoopCrouched < 0) choice.reloadLoopCrouched = pickReload("b_PRIMARY_reloadcrouch_loop", choice.reloadLoopCrouchedLabel);
                      choice.reloadEndCrouched = pickReload("reloadcrouch_PRIMARY_end", choice.reloadEndCrouchedLabel);
                      choice.reloadStartAirborne = pickReload("PRIMARY_reload_airwalk", choice.reloadStartAirborneLabel);
                      choice.reloadLoopAirborne = pickReload("PRIMARY_reload_airwalk_loop", choice.reloadLoopAirborneLabel);
                      choice.reloadEndAirborne = pickReload("PRIMARY_reload_airwalk_end", choice.reloadEndAirborneLabel);
                      std::string swimLabel;
                      choice.swimReloadStart = pickReload("ReloadSwim_PRIMARY", swimLabel);
                      if (choice.swimReloadStart < 0) choice.swimReloadStart = pickReload("PRIMARY_reload_swim", swimLabel);
                      choice.swimReloadLoop = pickReload("PRIMARY_reload_swim_loop", swimLabel);
                      choice.swimReloadEnd = pickReload("PRIMARY_reload_swim_end", swimLabel);
                    } else if (engineerPistolReload) {
                      choice.reloadStart = pickReload("layer_reload_standing_arms_SECONDARY", choice.reloadStartLabel);
                      if (choice.reloadStart < 0) choice.reloadStart = pickReload("ReloadStand_SECONDARY", choice.reloadStartLabel);
                      choice.reloadStartCrouched = pickReload("layer_reload_crouch_arms_SECONDARY", choice.reloadStartCrouchedLabel);
                      if (choice.reloadStartCrouched < 0) choice.reloadStartCrouched = pickReload("ReloadCrouch_SECONDARY", choice.reloadStartCrouchedLabel);
                      choice.reloadStartAirborne = pickReload("layer_reload_airwalk_arms_SECONDARY", choice.reloadStartAirborneLabel);
                      if (choice.reloadStartAirborne < 0) choice.reloadStartAirborne = pickReload("ReloadAirwalk_SECONDARY", choice.reloadStartAirborneLabel);
                      std::string swimLabel;
                      choice.swimReloadStart = pickReload("ReloadSwim_SECONDARY", swimLabel);
                      choice.reloadLoop = choice.reloadLoopCrouched = choice.reloadLoopAirborne = choice.swimReloadLoop = -1;
                      choice.reloadEnd = choice.reloadEndCrouched = choice.reloadEndAirborne = choice.swimReloadEnd = -1;
                      choice.reloadLoopLabel.clear();
                      choice.reloadLoopCrouchedLabel.clear();
                      choice.reloadLoopAirborneLabel.clear();
                      choice.reloadEndLabel.clear();
                      choice.reloadEndCrouchedLabel.clear();
                      choice.reloadEndAirborneLabel.clear();
                    } else if (scoutPistolReload) {
                      choice.reloadStart = pickReload("layer_reload_standing_arms_secondary", choice.reloadStartLabel);
                      if (choice.reloadStart < 0) {
                        choice.reloadStart = pickReload("ReloadStand_SECONDARY", choice.reloadStartLabel);
                      }
                      choice.reloadStartCrouched = pickReload("ReloadCrouch_SECONDARY", choice.reloadStartCrouchedLabel);
                      choice.reloadStartAirborne = pickReload("ReloadAirwalk_SECONDARY", choice.reloadStartAirborneLabel);
                      std::string swimLabel;
                      choice.swimReloadStart = pickReload("ReloadSwim_SECONDARY", swimLabel);
                      choice.reloadLoop = choice.reloadLoopCrouched = choice.swimReloadLoop = -1;
                      choice.reloadEnd = choice.reloadEndCrouched = choice.swimReloadEnd = -1;
                      choice.reloadLoopLabel.clear();
                      choice.reloadLoopCrouchedLabel.clear();
                      choice.reloadEndLabel.clear();
                      choice.reloadEndCrouchedLabel.clear();
                    } else if (demoGrenadeReload) {
                      choice.reloadStart = pickReload("SECONDARY_reload", choice.reloadStartLabel);
                      choice.reloadLoop = pickReload("SECONDARY_reload_loop", choice.reloadLoopLabel);
                      choice.reloadEnd = pickReload("a_SECONDARY_reload_end", choice.reloadEndLabel);
                      choice.reloadStartCrouched = pickReload("SECONDARY_crouch_reload", choice.reloadStartCrouchedLabel);
                      choice.reloadLoopCrouched = pickReload("a_SECONDARY_crouch_reload_loop", choice.reloadLoopCrouchedLabel);
                      choice.reloadEndCrouched = pickReload("a_SECONDARY_crouch_reload_end", choice.reloadEndCrouchedLabel);
                      choice.reloadStartAirborne = pickReload("SECONDARY_reload_airwalk", choice.reloadStartAirborneLabel);
                      choice.reloadLoopAirborne = pickReload("a_SECONDARY_reload_airwalk_loop", choice.reloadLoopAirborneLabel);
                      choice.reloadEndAirborne = pickReload("a_SECONDARY_reload_airwalk_end", choice.reloadEndAirborneLabel);
                      std::string swimLabel;
                      choice.swimReloadStart = pickReload("SECONDARY_swim_reload", swimLabel);
                      choice.swimReloadLoop = pickReload("a_SECONDARY_swim_reload_loop", swimLabel);
                      choice.swimReloadEnd = pickReload("a_SECONDARY_swim_reload_end", swimLabel);
                    } else {
                      choice.reloadStart = pickReload("PRIMARY_reload", choice.reloadStartLabel);
                      choice.reloadLoop = pickReload("a_PRIMARY_reload_loop", choice.reloadLoopLabel);
                      choice.reloadEnd = pickReload("a_PRIMARY_reload_end", choice.reloadEndLabel);
                      choice.reloadStartCrouched = pickReload("PRIMARY_crouch_reload", choice.reloadStartCrouchedLabel);
                      choice.reloadLoopCrouched = pickReload("a_PRIMARY_crouch_reload_loop", choice.reloadLoopCrouchedLabel);
                      choice.reloadEndCrouched = pickReload("a_PRIMARY_crouch_reload_end", choice.reloadEndCrouchedLabel);
                      choice.reloadStartAirborne = pickReload("PRIMARY_reload_airwalk", choice.reloadStartAirborneLabel);
                      choice.reloadLoopAirborne = pickReload("a_PRIMARY_reload_airwalk_loop", choice.reloadLoopAirborneLabel);
                      choice.reloadEndAirborne = pickReload("a_PRIMARY_reload_airwalk_end", choice.reloadEndAirborneLabel);
                      std::string swimLabel;
                      choice.swimReloadStart = pickReload("PRIMARY_swim_reload", swimLabel);
                      choice.swimReloadLoop = pickReload("a_PRIMARY_swim_reload_loop", swimLabel);
                      choice.swimReloadEnd = pickReload("a_PRIMARY_swim_reload_end", swimLabel);
                    }
                  } else if (!weaponPoseFamily.empty() && !familyHasNoReload) {
                    const auto famReload = tf2::native::pickFamilyReloadSequences(
                      binding->anims.sequences.size(), labelAt, frameCountAt, usableActionAt, weaponPoseFamily);
                    if (famReload.standStart >= 0) {
                      choice.reloadStart = famReload.standStart;
                      choice.reloadStartLabel = famReload.standStartLabel;
                      choice.reloadLoop = famReload.standLoop;
                      choice.reloadLoopLabel = famReload.standLoop >= 0 ? famReload.standLoopLabel : "";
                      choice.reloadEnd = famReload.standEnd;
                      choice.reloadEndLabel = famReload.standEnd >= 0 ? famReload.standEndLabel : "";
                    }
                    if (famReload.crouchStart >= 0) {
                      choice.reloadStartCrouched = famReload.crouchStart;
                      choice.reloadStartCrouchedLabel = famReload.crouchStartLabel;
                      choice.reloadLoopCrouched = famReload.crouchLoop;
                      choice.reloadLoopCrouchedLabel = famReload.crouchLoop >= 0 ? famReload.crouchLoopLabel : "";
                      choice.reloadEndCrouched = famReload.crouchEnd;
                      choice.reloadEndCrouchedLabel = famReload.crouchEnd >= 0 ? famReload.crouchEndLabel : "";
                    }
                    if (famReload.airStart >= 0) {
                      choice.reloadStartAirborne = famReload.airStart;
                      choice.reloadStartAirborneLabel = famReload.airStartLabel;
                      choice.reloadLoopAirborne = famReload.airLoop;
                      choice.reloadLoopAirborneLabel = famReload.airLoop >= 0 ? famReload.airLoopLabel : "";
                      choice.reloadEndAirborne = famReload.airEnd;
                      choice.reloadEndAirborneLabel = famReload.airEnd >= 0 ? famReload.airEndLabel : "";
                    }
                    if (famReload.swimStart >= 0) {
                      choice.swimReloadStart = famReload.swimStart;
                      choice.swimReloadLoop = famReload.swimLoop;
                      choice.swimReloadEnd = famReload.swimEnd;
                    }
                  }
                  // §19.2 (2026-12-08): the aimed ("deployed") attack pick. One
                  // call, not a stance family like the four above, because the
                  // source restarts exactly one gesture with a deployed variant:
                  // [S] tf_playeranimstate.cpp:920-935 restarts
                  // GESTURE_SLOT_ATTACK_AND_RELOAD with ACT_MP_ATTACK_STAND_ or
                  // _CROUCH_PRIMARYFIRE_DEPLOYED while the sniper is zoomed, and
                  // nothing in this tree restarts a reload with one (grep for
                  // ACT_MP_RELOAD.*DEPLOYED over the reference source is empty).
                  // It is otherwise the same contract as the four crouched picks:
                  // made once per model, guarded by the same layer flag, and -1
                  // when the model ships no deployed attack clip, in which case
                  // gestureClipFor keeps the standing pick.
                  if (instance.modelPath != "models/player/engineer.mdl") {
                    choice.attackPrimaryDeployed = tf2::native::choosePlayerActionSequence(
                      binding->anims.sequences.size(), labelAt, frameCountAt,
                      tf2::native::PlayerActionKind::AttackPrimary, usableActionAt,
                      &choice.attackPrimaryDeployedLabel, false, true);
                  }
                  // T122: the windup family, picked by needle because the table
                  // spells the windup per stance (heavy-sequences.txt:139-149) and
                  // the needle is the only token they share. The count is derived
                  // from this array, and the array is built from the header's
                  // accessor, so a second spelling joins the pick without a second
                  // call site and without a second constant here.
                  const char* const prefireNeedles[] = {
                    tf2::native::gesturePrefireLabelTokens()};
                  choice.attackPre = tf2::native::chooseSequenceByNeedles(
                    binding->anims.sequences.size(), labelAt, frameCountAt, prefireNeedles,
                    sizeof(prefireNeedles) / sizeof(prefireNeedles[0]),
                    tf2::native::SequenceMatchMode::WholeToken, &choice.attackPreLabel);
                  traceFmt("anim: gesture-pick model=%s attackCrouchSeq=%d attackCrouchLabel=%s"
                    " reloadStartCrouchSeq=%d reloadStartCrouchLabel=%s"
                    " reloadLoopCrouchSeq=%d reloadLoopCrouchLabel=%s"
                    " reloadEndCrouchSeq=%d reloadEndCrouchLabel=%s"
                    " attackDeployedSeq=%d attackDeployedLabel=%s"
                    " attackPreSeq=%d attackPreLabel=%s",
                    instance.modelPath.c_str(), choice.attackPrimaryCrouched,
                    choice.attackPrimaryCrouchedLabel.c_str(), choice.reloadStartCrouched,
                    choice.reloadStartCrouchedLabel.c_str(), choice.reloadLoopCrouched,
                    choice.reloadLoopCrouchedLabel.c_str(), choice.reloadEndCrouched,
                    choice.reloadEndCrouchedLabel.c_str(), choice.attackPrimaryDeployed,
                    choice.attackPrimaryDeployedLabel.c_str(), choice.attackPre,
                    choice.attackPreLabel.c_str());
                }
                // T61.1: one line per model, whatever the per-entity trace cap
                // is. The pick is per modelPath and resolved once, so the
                // capped "anim: ent=" lines can only ever show the first eight
                // bodies; a gate that wants to assert what the product plays
                // needs a line that is always present exactly once per model.
                traceFmt("anim: pick model=%s idleSeq=%d idleLabel=%s movingSeq=%d movingLabel=%s walkSeq=%d walkLabel=%s aimIdleSeq=%d aimIdleLabel=%s aimMoveSeq=%d aimMoveLabel=%s attackSeq=%d attackLabel=%s reloadStartSeq=%d reloadStartLabel=%s reloadLoopSeq=%d reloadLoopLabel=%s reloadEndSeq=%d reloadEndLabel=%s",
                  instance.modelPath.c_str(), choice.idle, choice.idleLabel.c_str(),
                  choice.moving, choice.movingLabel.c_str(),
                  choice.walk, choice.walkLabel.c_str(),
                  choice.aimIdle, choice.aimIdleLabel.c_str(),
                  choice.aimMoving, choice.aimMovingLabel.c_str(),
                  choice.attackPrimary, choice.attackPrimaryLabel.c_str(),
                  choice.reloadStart, choice.reloadStartLabel.c_str(),
                  choice.reloadLoop, choice.reloadLoopLabel.c_str(),
                  choice.reloadEnd, choice.reloadEndLabel.c_str());
                if (animationDriveStates
                    || (tf2::native::main_internal::g_cliFootOrientation
                        && animationBlendMode == tf2::native::AnimationBlendMode::PoseGrid)) {
                  // One line per model for the state picks, so a gate can name
                  // the clip each layer would play WITHOUT relying on a body
                  // being on screen at that tick.
                  traceFmt("anim: staterefs model=%s crouchPoseSeq=%d crouchPoseLabel=%s crouchMoveSeq=%d crouchMoveLabel=%s flinchSeq=%d flinchLabel=%s flinchTicks=%d",
                    instance.modelPath.c_str(), choice.crouchIdle, choice.crouchIdleLabel.c_str(),
                    choice.crouchMoving, choice.crouchMovingLabel.c_str(),
                    choice.flinch, choice.flinchLabel.c_str(), choice.flinchTicks);
                }
                // T105-n17 Step 1: the decoded blend grids, once per model. A
                // reading of the FILE, not of a pose, so it cannot move a hash.
                std::vector<std::string> gridCensus;
                tf2::native::animationGridCensus(*binding, gridCensus);
                for (const auto& gridLine : gridCensus) traceFmt("anim: %s", gridLine.c_str());
              }
              // T105-n17: the clock step runs AFTER the sequence pick, because
              // the idle rate is derived from the idle clip's own duration (one
              // section = one cycle, so rate = fps / frameCount). Stepping
              // before the pick meant stepping at an idle rate nobody had
              // resolved yet -- which is why a standing body stayed at cycle 0.
              const float tickRate = static_cast<float>(g_playback.tickRate);
              const auto animationSlot = static_cast<std::size_t>(instance.entityIndex);
              const bool isPovRecording =
                  g_recordingClassification.kind == tf2::native::DemoRecordingKind::Pov;
              const bool usesInterpolatedOrigin = animationSlot < interpolatedPoseSlots.size()
                  && (interpolatedPoseSlots[animationSlot] & kInterpolatedOrigin) != 0;
              // The position sampled at the scene tick and its locomotion clock
              // must advance together, even while other properties use a checkpoint.
              const std::int32_t locomotionTick = usesInterpolatedOrigin ? sceneTick : resolvedSceneTick;
              const bool useSpeedWindow = usesInterpolatedOrigin && animationClockSample.known;
              const double animationTick = animationClockSample.known
                ? animationClockSample.tick : static_cast<double>(locomotionTick);
              const bool interpolationChanged = !isPovRecording && runtime.hasLastOrigin
                  && usesInterpolatedOrigin != runtime.lastOriginInterpolated;
              if (!useSequenceTransitions || sceneRequestId != 0 || interpolationChanged) {
                runtime.sequenceTransition = {};
              }
              const bool speedTimebaseChanged = !isPovRecording && runtime.hasLastOrigin
                  && useSpeedWindow != runtime.lastOriginFractional;
              const bool motionJump = sceneRequestId != 0;
              const bool continuousMotion = runtime.hasLastOrigin && !interpolationChanged
                  && !speedTimebaseChanged && !motionJump;
              float speed = 0.0f;
              bool hasBodyHeading = false;
              double bodyHeadingDegrees = 0.0;
              if (interpolationChanged) runtime.clock.hasPrevious = false;
              if (continuousMotion && animationTick > runtime.lastOriginTick) {
                const double dx = static_cast<double>(instance.transform.origin[0])
                  - static_cast<double>(runtime.lastOrigin[0]);
                const double dy = static_cast<double>(instance.transform.origin[1])
                  - static_cast<double>(runtime.lastOrigin[1]);
                const double dz = static_cast<double>(instance.transform.origin[2])
                  - static_cast<double>(runtime.lastOrigin[2]);
                const double elapsedTicks = animationTick - runtime.lastOriginTick;
                const double distance = usesInterpolatedOrigin
                    ? std::hypot(dx, dy) : std::sqrt(dx * dx + dy * dy + dz * dz);
                speed = static_cast<float>(distance * static_cast<double>(tickRate) / elapsedTicks);
                const bool invalidMotion = !std::isfinite(speed)
                    || (usesInterpolatedOrigin && (speed > g_entityInterpLimits.playerSpeedLimit
                        || elapsedTicks > g_entityInterpLimits.maxGapTicks));
                if (invalidMotion) {
                  speed = 0.0f;
                  runtime.clock.hasPrevious = false;
                  runtime.speedWindow.clear();
                  runtime.sequenceTransition = {};
                }
                // T105-n17: the body's heading comes from the direction it
                // actually travelled. CTFPlayer does not network m_angRotation,
                // so the origin delta is the only heading the demo carries;
                // m_angEyeAngles is the VIEW, which is the other side of the
                // aim comparison.
                if (speed > 0.0f && distance > 1.0e-6) {
                  bodyHeadingDegrees = std::atan2(dy, dx) * (180.0 / 3.14159265358979323846);
                  hasBodyHeading = true;
                  runtime.hasHeading = true;
                  runtime.headingDegrees = static_cast<float>(bodyHeadingDegrees);
                }
                if ((useSpeedWindow || isPovRecording) && !invalidMotion && tickRate > 0.0f) {
                  speed = runtime.speedWindow.advance(distance, elapsedTicks / tickRate);
                }
              } else {
                const bool sameSample = continuousMotion && animationTick == runtime.lastOriginTick;
                if (!sameSample && (motionJump || useSpeedWindow || runtime.lastOriginFractional || isPovRecording)) {
                  runtime.speedWindow.clear();
                }
                // Redrawing the same sample or pausing without a seek retains its speed.
                if (sameSample || (speedTimebaseChanged && !interpolationChanged && !motionJump)) {
                  speed = runtime.speed;
                }
              }
              // T105-n17: a body that did not move on this update still has the
              // heading it was last observed travelling in, and the aim layer is
              // defined by that heading -- not by this frame's delta. Reuse the
              // persisted one so every update at a given tick weighs the blend
              // the same way. hasHeading stays false only for a body that has
              // never been seen moving, which keeps a standing body unaimed.
              hasBodyHeading = runtime.hasHeading;
              bodyHeadingDegrees = static_cast<double>(runtime.headingDegrees);
              runtime.hasLastOrigin = true;
              runtime.lastOrigin[0] = instance.transform.origin[0];
              runtime.lastOrigin[1] = instance.transform.origin[1];
              runtime.lastOrigin[2] = instance.transform.origin[2];
              runtime.lastOriginTick = animationTick;
              runtime.lastOriginInterpolated = usesInterpolatedOrigin;
              runtime.lastOriginFractional = useSpeedWindow;
              // A11: the foot-orientation state machine. Source's render yaw is
              // the FEET yaw, not the eye yaw, and the body_yaw pose parameter is
              // the eye-feet offset ([S] multiplayer_animstate.cpp:1662-1722,
              // 1743-1769; tf_playeranimstate.cpp:47 for the 720 deg/s rate).
              // `speed > 1.0` is Source's bMoving test on the outer velocity.
              const float footEyeYaw = instance.transform.hasAngles
                ? instance.transform.angles[1] : 0.0f;
              const float footEyePitch = instance.transform.hasAngles
                ? instance.transform.angles[0] : 0.0f;
              const tf2::native::FootYawResult foot = tf2::native::advanceFootYaw(
                runtime.footYaw, locomotionTick,
                static_cast<float>(g_playback.tickRate), footEyeYaw, footEyePitch,
                speed > 1.0f, false, &runtime.footYawCache);
              // A11 switch: replace the view yaw the body is drawn at with the
              // feet yaw the state machine produced. The hat and the held weapon
              // read bodyDrawAngles / ask playerBodyDrawAngles below, so they
              // follow the same placement. Off is byte-identical.
              if (tf2::native::main_internal::g_cliFootOrientation
                  && instance.transform.hasAngles) {
                draw.angles[1] = foot.currentFeetYaw;
                bodyDrawAngles[1] = foot.currentFeetYaw;
                if (footTraceLines < 48) {
                  ++footTraceLines;
                  traceFmt("anim: foot ent=%d tick=%d eye=%.3f feet=%.3f aim=%.3f phase=%s clamped=%d",
                    static_cast<int>(instance.entityIndex), static_cast<int>(resolvedSceneTick),
                    static_cast<double>(footEyeYaw),
                    static_cast<double>(foot.currentFeetYaw),
                    static_cast<double>(foot.aimYaw),
                    tf2::native::footYawPhaseName(foot.phase), foot.clamped ? 1 : 0);
                }
              }
              const auto clipCycleRate = [&](std::int32_t sequence) {
                const auto index = static_cast<std::size_t>(sequence);
                if (index >= binding->anims.sequences.size()) return 0.0f;
                const auto desc = static_cast<std::size_t>(binding->anims.sequences[index].animDesc);
                if (desc >= binding->anims.animations.size()) return 0.0f;
                const auto& anim = binding->anims.animations[desc];
                return tf2::native::animationCycleRate(anim.frameCount, anim.fps);
              };
              tf2::native::AnimationClockConfig clockConfig = playerAnimationConfig;
              const float idleRate = clipCycleRate(choice.idle);
              clockConfig.idleRate = idleRate;
              if (usesInterpolatedOrigin) {
                const float runRate = clipCycleRate(choice.moving);
                const auto playerClass = static_cast<std::uint8_t>(
                    std::clamp<std::int64_t>(instance.transform.playerClass, 0, 255));
                const float classSpeed = instance.transform.hasPlayerClass
                    ? tf2::native::tickPhaseRunSpeedForClass(playerClass) : 0.0f;
                const float referenceSpeed = classSpeed > 0.0f ? classSpeed : 300.0f;
                if (runRate > 0.0f && referenceSpeed > 0.0f) {
                  // Use the authored cadence as a ceiling. The replay does not
                  // yet have per-direction sequence ground speed.
                  clockConfig.strideUnits = referenceSpeed / runRate;
                  clockConfig.maxMovingRate = (std::min)(clockConfig.maxMovingRate, runRate);
                  clockConfig.minMovingRate = (std::min)(clockConfig.minMovingRate,
                      clockConfig.maxMovingRate);
                }
              }
              const bool useDriveStates = animationDriveStates
                || (tf2::native::main_internal::g_cliFootOrientation
                    && animationBlendMode == tf2::native::AnimationBlendMode::PoseGrid);
              PlayerDriveSignals signals;
              if (useDriveStates || playerAirAnimationEnabled) readPlayerDriveSignals(instance.entityIndex, signals);
              const bool alive = !signals.hasLifeState || signals.lifeState == 0;
              const auto waterLevel = instance.entityIndex < currentEntityStates.size()
                ? readMapInt(currentEntityStates[instance.entityIndex], "m_nWaterLevel", -1) : -1;
              constexpr std::int32_t inWaterFlag = 1 << 9;
              const bool swimming = alive && (waterLevel >= 0 && waterLevel <= 3
                ? waterLevel >= 2 : signals.hasFlags && (signals.flags & inWaterFlag) != 0);
              if (!alive) runtime.sequenceTransition = {};
              const bool duckFlags = signals.hasFlags && (signals.flags & 0x2) != 0;
              const bool duckFields = (signals.hasDucked && signals.ducked)
                || (signals.hasDucking && signals.ducking)
                || (signals.hasDucktime && signals.ducktime > 0.0f);
              const auto* recordedStance = useDriveStates && !tickPhasePure && sceneTickKnown
                    && entitySnapshotStatus == tf2::native::EntitySnapshotQueryStatus::Checkpoint
                ? tf2::native::queryPlayerStance(demoNetworkSummary, instance.entityIndex,
                                                 resolvedSceneTick, sceneTick)
                : nullptr;
              const bool stanceKnown = recordedStance && recordedStance->known;
              const bool crouched = stanceKnown ? recordedStance->crouched : (duckFlags || duckFields);
              const char* crouchReason = stanceKnown ? "recorded-stance"
                : (duckFlags ? "flags-duck" : "duck-fields");
              const auto gaitSequence = crouched && alive ? choice.crouchMoving : choice.moving;
              tf2::native::SourceMoveBlend authoredMove;
              tf2::native::AnimationMovementTiming authoredTiming;
              if (useAuthoredGait && usesInterpolatedOrigin && hasBodyHeading
                  && speed > tf2::native::kSourceMovingMinimumSpeed) {
                tf2::native::SourceMoveBlendInput move;
                move.eyeYaw = footEyeYaw;
                move.gaitYaw = static_cast<float>(bodyHeadingDegrees);
                move.speed = speed;
                move.moving = true;
                const auto direction = tf2::native::computeSourceMoveBlend(move);
                tf2::native::AnimationPoseInput movementPose;
                movementPose.hasMove = true;
                movementPose.moveX = direction.moveX;
                movementPose.moveY = direction.moveY;
                const auto fullSpeedTiming =
                  tf2::native::animationMovementTiming(binding->anims, gaitSequence, movementPose);
                if (fullSpeedTiming.groundSpeed > 0.0f) {
                  move.maxGroundSpeed = fullSpeedTiming.groundSpeed;
                  authoredMove = tf2::native::computeSourceMoveBlend(move);
                  movementPose.moveX = authoredMove.moveX;
                  movementPose.moveY = authoredMove.moveY;
                  authoredTiming =
                    tf2::native::animationMovementTiming(binding->anims, gaitSequence, movementPose);
                  if (authoredTiming.cycleRate > 0.0f) {
                    // Nine-way TF2 varies the stride with its pose parameters.
                    // Advance at the blended clip's CPS without scaling it a
                    // second time by player speed.
                    clockConfig.strideUnits = speed / authoredTiming.cycleRate;
                    clockConfig.minMovingRate = 0.0f;
                    clockConfig.maxMovingRate = playerAnimationConfig.maxMovingRate;
                    static const bool traceGait = std::getenv("TF2_NATIVE_POSECHECK2") != nullptr;
                    if (traceGait) {
                      traceFmt("anim: gait ent=%d groundSpeed=%.4f cycleRate=%.6f move=%.6f,%.6f",
                        instance.entityIndex, fullSpeedTiming.groundSpeed,
                        authoredTiming.cycleRate, authoredMove.moveX, authoredMove.moveY);
                    }
                  }
                }
              }
              // D-26 item 2: the clock is still stepped on the OFF path and for
              // the speed/drive-state it derives here. When --tick-phase-pure
              // is armed the CYCLE is taken from PhaseTickTrack::phaseAt below
              // (purePhaseFor), so this integral value is only the fallback for
              // a tick the track cannot prove -- not the phase source.
              if (useAuthoredGait) {
                const auto activeGait = authoredTiming.cycleRate > 0.0f ? gaitSequence : -1;
                if (!useSequenceTransitions && activeGait >= 0 && activeGait != runtime.lastAuthoredGaitSequence) {
                  // Preserve the scripted capture clock on clip changes.
                  runtime.clock.cycle = 0.0f;
                  runtime.clock.hasPrevious = false;
                }
                runtime.lastAuthoredGaitSequence = activeGait;
              }
              const tf2::native::AnimationClockStep step = tf2::native::advanceAnimationClock(
                runtime.clock, animationTick, tickRate, speed, clockConfig);
              runtime.speed = step.speed;
              runtime.moving = step.state == tf2::native::AnimationDriveState::Moving;
              ledgerState = tf2::native::animationDriveStateName(step.state);
              // ===== D84-3/X1 -- TICK-PURE PHASE (default off) ==================
              // Armed only by --tick-phase-pure. The cycle becomes a pure function
              // of (tick, travelled, class, clip length): travelled comes from the
              // tick-indexed sink built during the scan, the class run speed from
              // the [DA] table, the clip length from the clip that is being
              // submitted. NONE of the inputs is the drawn-tick delta above --
              // that quantity is exactly what made two runs differ (D-84).
              // OFF: this lambda returns on its first line, so every reading below
              // keeps the legacy value and no pixel can move.
              float pureLastTravelled = 0.0f;
              float pureLastClipSeconds = 0.0f;
              float pureLastRunSpeed = 0.0f;
              // D84-3/B1+B3: the three inputs the review still called draw-derived are
              // read ONCE per instance, from sources that are tick-indexed or provably
              // exact at this tick, and they carry their OWN verdict. `settled` false
              // means "no source can prove these for this tick", and the phase is then
              // INVALID -- it does not quietly reuse the values that were rejected.
              struct PureInputs {
                bool settled = false;    // every input below proven for this tick
                bool moving = false;     // sink travelled says the body is moving
                bool ducked = false;     // duck state, from an exact-at-tick snapshot
                std::uint16_t slot = 0;
                float travelled = 0.0f;  // cumulative sink distance at this tick
                float speed = 0.0f;      // sink speed over the window, units/second
              };
              const auto readPureInputs = [&]() -> PureInputs {
                PureInputs inputs;
                inputs.slot = static_cast<std::uint16_t>(instance.entityIndex);
                if (!tickPhasePure) return inputs;
                const std::size_t pureSlot = static_cast<std::size_t>(inputs.slot);
                if (pureSlot >= tickPhaseTracks.size()) return inputs;
                // R-D26-SNAPSHOT-1 (owner ruling, 2026-12-02): the snapshot may be
                // Available OR Checkpoint. The phase is derived from the tick and the
                // sink's position track, not from a decoded live pose, so a Checkpoint's
                // stale-by-construction properties (duck and class) are acceptable
                // inputs for it; the phase is queried at resolvedSceneTick, the tick the
                // whole drawn scene actually came from, so the staleness cannot move the
                // phase off the body the frame shows. D84-3/B1's exact-tick rule is
                // superseded for the phase path by this ruling. Before it the
                // capture-stepped recording resolved a Checkpoint on 501 of 502 updates
                // and the player phase activated on only 1.
                if (entitySnapshotStatus != tf2::native::EntitySnapshotQueryStatus::Available
                    && entitySnapshotStatus != tf2::native::EntitySnapshotQueryStatus::Checkpoint) {
                  return inputs;
                }
                // B2: the motion verdict is the SINK's distance delta, read
                // through the load-time track, not the drawn-origin delta above.
                // That one is a difference of two DRAWN frames, which is exactly
                // the quantity that made two runs of the same tick disagree
                // (D-84). A window that cannot be read back, or whose delta is
                // negative (a lifetime reset / teleport the sink zeroed), proves
                // nothing and leaves the phase invalid.
                float travelled = 0.0f;
                float sinkSpeed = 0.0f;
                bool moving = false;
                if (!readPureTrackMotion(tickPhaseTracks[pureSlot], resolvedSceneTick,
                                         &travelled, &sinkSpeed, &moving)) {
                  return inputs;
                }
                // The duck read is a player signal. A prop/vehicle has no such
                // property and keeps ducked=false, which phaseStanceForDrive
                // classifies with the same rule.
                if (tickPhaseTracks[pureSlot].kind() == tf2::native::SkinnedEntityKind::Player) {
                  PlayerDriveSignals pureSignals;
                  readPlayerDriveSignals(instance.entityIndex, pureSignals);
                  const bool pureDuckFlags = pureSignals.hasFlags
                    && (pureSignals.flags & 0x2) != 0;
                  const bool pureDuckFields = (pureSignals.hasDucked && pureSignals.ducked)
                    || (pureSignals.hasDucking && pureSignals.ducking)
                    || (pureSignals.hasDucktime && pureSignals.ducktime > 0.0f);
                  inputs.ducked = pureDuckFlags || pureDuckFields;
                }
                inputs.moving = moving;
                inputs.travelled = travelled;
                inputs.speed = sinkSpeed;
                inputs.settled = true;
                return inputs;
              };
              const PureInputs pureInputs = readPureInputs();
              // B2 (the clip half): the clip is picked from the SAME verdict the phase
              // uses, so the submitted clip and the submitted cycle can never describe
              // different motion. OFF: settled is always false, so this is
              // runtime.moving bit for bit.
              const bool driveMoving = pureInputs.settled ? pureInputs.moving : runtime.moving;
              const auto purePhaseFor = [&](std::int32_t seqIndex,
                                            tf2::native::TickPhaseResult& out) -> void {
                out = tf2::native::TickPhaseResult{};
                if (!tickPhasePure || binding == nullptr || seqIndex < 0) return;
                if (!pureInputs.settled) return;
                const std::size_t pureSlot = static_cast<std::size_t>(instance.entityIndex);
                if (pureSlot >= tickPhaseTracks.size()) return;
                const tf2::native::PhaseTickTrack& pureTrack = tickPhaseTracks[pureSlot];
                if (!pureTrack.valid() || pureTrack.sampleCount() == 0) return;
                const std::size_t seq = static_cast<std::size_t>(seqIndex);
                if (seq >= binding->anims.sequences.size()) return;
                const std::int32_t desc = binding->anims.sequences[seq].animDesc;
                if (desc < 0
                    || static_cast<std::size_t>(desc) >= binding->anims.animations.size()) return;
                const auto& phaseAnim = binding->anims.animations[static_cast<std::size_t>(desc)];
                if (phaseAnim.fps <= 0.0f || phaseAnim.frameCount <= 0) return;
                const float clipSeconds = static_cast<float>(
                  static_cast<double>(phaseAnim.frameCount) / static_cast<double>(phaseAnim.fps));
                // D-26 item 2: the phase comes from the load-time track, not a
                // per-frame TickPhaseInput. The track owns firstTick/tickRate
                // (recording-fixed) and the kind, so the product and the probe
                // run the same arithmetic on the same time base.
                const tf2::native::SkinnedEntityKind phaseKind = pureTrack.kind();
                const tf2::native::TickPhaseStance phaseStance =
                  tf2::native::phaseStanceForDrive(phaseKind, pureInputs.moving,
                                                   pureInputs.ducked, false, false, false);
                float phaseRunSpeed = 0.0f;
                if (phaseKind == tf2::native::SkinnedEntityKind::Player) {
                  // The class is a property read too (entity_model.cpp takes m_iClass out of
                  // the same snapshot), and it is only reached when the B1 gate above proved
                  // that snapshot exact at this tick.
                  std::int64_t phaseClass = 0;
                  if (instance.transform.hasPlayerClass) phaseClass = instance.transform.playerClass;
                  if (phaseClass < 0) phaseClass = 0;
                  if (phaseClass > 255) phaseClass = 255;
                  phaseRunSpeed = tf2::native::tickPhaseRunSpeedForClass(
                    static_cast<std::uint8_t>(phaseClass));
                }
                // A non-player clip has no resolved ground-speed source yet
                // (D-26 item 7, owner decision). 0 makes phaseForTick use its
                // documented 300 u/s fallback instead of an invented constant.
                pureLastTravelled = pureInputs.travelled;
                pureLastClipSeconds = clipSeconds;
                pureLastRunSpeed = phaseRunSpeed;
                out = pureTrack.phaseAt(resolvedSceneTick, phaseStance, clipSeconds,
                                        phaseRunSpeed);
              };
              tf2::native::TickPhaseResult purePhase;
              purePhaseFor(driveMoving ? choice.moving : choice.idle, purePhase);
              const bool purePhaseActive = purePhase.valid;
              if (tickPhasePure) {
                // B6: the pure/invalid census the review asked for. Reached only when
                // the switch is armed, and counted once per instance per update -- the
                // two crouch re-evaluations below are deliberately not counted, they
                // re-run the same inputs against a different clip.
                if (purePhaseActive) ++tickPureValid;
                else ++tickPureInvalid;
              }
              if (tickPhasePure && tickPhaseTraceLines < 24) {
                ++tickPhaseTraceLines;
                // The trailing speed= is the SINK's measured speed for this tick (the
                // quantity the stance was decided from), added by D84-3/B2 so a reader
                // can tell a wrong stance from a wrong distance. No gate parses this
                // record; it only exists in an armed run.
                traceFmt("tickphase: ent=%d tick=%d stance=%s valid=%d cycle=%.6f time=%.6f rate=%.6f travelled=%.3f clip=%.6f runSpeed=%.1f slot=%d speed=%.3f",
                  static_cast<int>(instance.entityIndex), static_cast<int>(resolvedSceneTick),
                  tf2::native::tickPhaseStanceName(purePhase.stance),
                  purePhase.valid ? 1 : 0,
                  static_cast<double>(purePhase.cycle),
                  static_cast<double>(purePhase.time),
                  static_cast<double>(purePhase.rate),
                  static_cast<double>(pureLastTravelled),
                  static_cast<double>(pureLastClipSeconds),
                  static_cast<double>(pureLastRunSpeed),
                  static_cast<int>(instance.entityIndex),
                  static_cast<double>(pureInputs.speed));
              }
              // ===== end D84-3/X1 =============================================

              // T105-n17: the locomotion blend. Two ramps over speed give each
              // rung a weight and the three sum to one by construction; the aim
              // layer then takes a share of that sum and the locomotion rungs
              // give it up, so the four weights still sum to one.
              const tf2::native::LocomotionWeights locomotion =
                tf2::native::locomotionBlendWeights(step.speed);
              const float viewYaw = instance.transform.hasAngles
                ? instance.transform.angles[1] : 0.0f;
              // B-1 (A11): with the body drawn at its feet yaw, the aim layer's
              // weight is measured against THAT yaw, not the old velocity heading;
              // forcing `view` would keep the weight at zero and leave the aim
              // matrix undriven. Off (foot orientation) keeps the existing policy
              // and every pin. --aim-layer-heading still wins when given.
              const bool aimAgainstView = tf2::native::main_internal::g_cliAimHeadingView
                && !tf2::native::main_internal::g_cliFootOrientation;
              const float aimBodyYaw = tf2::native::main_internal::g_cliFootOrientation
                ? foot.currentFeetYaw : static_cast<float>(bodyHeadingDegrees);
              const float aimDegrees = (!aimAgainstView
                  && (hasBodyHeading || tf2::native::main_internal::g_cliFootOrientation))
                ? tf2::native::aimLayerWeightDegrees(viewYaw, aimBodyYaw)
                : 0.0f;
              const std::int32_t aimSequence = runtime.moving ? choice.aimMoving : choice.aimIdle;
              const bool additiveAim = animationBlendMode == tf2::native::AnimationBlendMode::PoseGrid
                && aimSequence >= 0 && std::getenv("TF2_NATIVE_NO_AIM_MATRIX") == nullptr;
              float aimWeight = additiveAim ? 1.0f : aimDegrees;
              if (!additiveAim && aimWeight > tf2::native::kAimLayerWeightCap) {
                aimWeight = tf2::native::kAimLayerWeightCap;
              }
              const bool haveAimLayer = aimSequence >= 0 && aimWeight > 0.0f;
              const float locomotionShare = haveAimLayer && !additiveAim ? 1.0f - aimWeight : 1.0f;
              const std::int32_t walkRung = choice.walk >= 0 ? choice.walk : choice.moving;
              blendReading.idle = locomotion.idle * locomotionShare;
              blendReading.walk = locomotion.walk * locomotionShare;
              blendReading.run = locomotion.run * locomotionShare;
              blendReading.aim = haveAimLayer ? aimWeight : 0.0f;
              blendReading.sum = blendReading.idle + blendReading.walk
                + blendReading.run + (additiveAim ? 0.0f : blendReading.aim);
              blendReading.idleRate = idleRate;
              blendReading.rate = purePhaseActive ? purePhase.rate : step.rate;
              blendReading.viewYaw = viewYaw;
              blendReading.bodyYaw = hasBodyHeading ? static_cast<float>(bodyHeadingDegrees) : 0.0f;
              blendReading.seqIdle = choice.idle;
              blendReading.seqWalk = walkRung;
              blendReading.seqRun = choice.moving;
              if (useAuthoredGait && authoredTiming.cycleRate > 0.0f) {
                blendReading.idle = 0.0f;
                blendReading.walk = 0.0f;
                blendReading.run = locomotionShare;
                blendReading.sum = locomotionShare + (additiveAim ? 0.0f : blendReading.aim);
              }
              blendReading.seqAim = haveAimLayer ? aimSequence : -1;
              blendReading.walkFallback = choice.walk < 0;
              // B2 (the clip half): the SAME verdict the phase used, so a body can
              // never be submitted with a run clip and a stand cycle. OFF: driveMoving
              // is runtime.moving, so both lines are the legacy pick exactly.
              std::int32_t chosen = driveMoving ? choice.moving : choice.idle;
              std::string chosenLabel = driveMoving ? choice.movingLabel : choice.idleLabel;
              float chosenCycle = purePhaseActive ? purePhase.cycle : step.cycle;
              float chosenCycleRate = purePhaseActive ? purePhase.rate : step.rate;
              // T105-n17: crouch / flinch hand-pick ONE sequence for the whole
              // body, so the blend must not stack its rungs over them. Set by
              // the state block, read by the submit block below.
              bool driveLayerApplied = false;
              // T61.1: WHICH state layer picked this frame's clip, as a tag both
              // the per-entity sample line and the id ledger line can carry. "-"
              // means the drive block chose nothing, so the plain idle/moving pick
              // from "anim: pick" is what played. Without this tag a crouch-walk
              // body reports a clip that no published pick names, and a gate that
              // joins sample-to-pick reads the honest choice as a mismatch.
              const char* driveLayerTag = "-";
              // T84: the server-data-driven layer. legacy never enters this
              // block, so the pre-T84 pick -- and the picture it produced -- is
              // untouched by the flag being absent.
              //
              // WHAT DRIVES WHAT. Crouch comes from the player entity's own
              // properties: m_fFlags bit 1 (FL_DUCKING) OR the duck fields the
              // server actually animates (m_bDucked / m_bDucking /
              // m_flDucktime). The OR is not belt-and-braces: the P2-1 census
              // measured a mid-duck body at m_fFlags=131329 (bit 1 CLEAR) with
              // m_bDucking=1 and m_flDucktime=940, so a flags-only trigger would
              // have missed the state it exists for.
              //
              // Flinch comes from m_iHealth DECREASING between two observed
              // scene ticks on a living body. CTEPlayerAnimEvent is deliberately
              // NOT used: the census over these recordings found no value that
              // maps to die / hurt / attack (109 player_death events against 545
              // occurrences of the only die-sized candidate, and the event's
              // player field never equals the game event's userid), so reading
              // an enum out of it would be a guess wearing a number.
              // A11: the crouch/flinch pose family is the pose-grid BYPASS. The
              // T84 matchers already decode these clips; running the state block
              // only under --animation-drive left a crouched body sampling the
              // standing grid. The server-state block is the same code, so the
              // family names, reasons and counters stay one implementation.
              if (useDriveStates) {
                const bool newTick = !runtime.hasLastHealth || runtime.lastHealthTick != resolvedSceneTick;
                if (signals.hasHealth && newTick) {
                  if (!tf2::native::main_internal::g_cliGestureLayer
                      && runtime.hasLastHealth && signals.health < runtime.lastHealth
                      && alive && choice.flinch >= 0 && !runtime.oneShotActive) {
                    runtime.oneShotActive = true;
                    runtime.oneShotStartTick = resolvedSceneTick;
                    runtime.oneShotTicks = choice.flinchTicks > 0 ? choice.flinchTicks : 13;
                    runtime.oneShotLabel = choice.flinchLabel;
                    ++playerAnimFlinchStarts;
                  }
                  runtime.hasLastHealth = true;
                  runtime.lastHealth = signals.health;
                  runtime.lastHealthTick = resolvedSceneTick;
                }
                // D84-3/N-1: the crouch layer's ENTRY test was still reading duck out of
                // the same snapshot B1 taught the phase to refuse. With the switch armed
                // and the snapshot a Checkpoint, the two duck verdicts could disagree --
                // a crouch clip submitted with a Run/Stand cycle, or a stand clip carrying
                // a CrouchWalk stance. That is exactly the "clip and cycle describe
                // different motion" failure B2 removed from the speed axis, so the entry
                // test now takes the phase's own verdict whenever the phase proved it.
                // OFF: settled is always false, so this is `crouched` bit for bit.
                const bool crouchVerdict = pureInputs.settled ? pureInputs.ducked : crouched;
                bool layered = false;
                const char* layerName = nullptr;
                const char* layerReason = nullptr;
                if (runtime.oneShotActive) {
                  const std::int32_t flinchElapsed = resolvedSceneTick - runtime.oneShotStartTick;
                  if (flinchElapsed >= 0 && flinchElapsed < runtime.oneShotTicks && choice.flinch >= 0) {
                    layered = true;
                    layerName = "flinch";
                    layerReason = "health-drop";
                    chosen = choice.flinch;
                    chosenLabel = choice.flinchLabel;
                    chosenCycle = runtime.oneShotTicks > 0
                      ? static_cast<float>(flinchElapsed) / static_cast<float>(runtime.oneShotTicks) : 0.0f;
                    chosenCycleRate = runtime.oneShotTicks > 0
                      ? static_cast<float>(g_playback.tickRate / runtime.oneShotTicks) : 0.0f;
                    ++playerAnimFlinch;
                  } else {
                    // The clip ended (or the body stopped being drawn): the
                    // movement layer takes over on the next frame, which is the
                    // "returns to the movement layer" requirement.
                    runtime.oneShotActive = false;
                  }
                }
                if (!layered && crouchVerdict && alive) {
                  // The state names the SERVER state, not the clip: a crouched
                  // body that is moving is crouch-walking whether or not its
                  // class table carries a crouch locomotion cycle. The clip that
                  // was actually chosen is in the label= of the trace line, and
                  // when the class has no such cycle the reason says
                  // no-crouch-locomotion, so the state name can never be read as
                  // a claim about a clip that is not there.
                  // B2 (the crouch half): which crouch pose the sink's own travelled
                  // delta says the body is in. OFF: driveMoving is runtime.moving.
                  if (driveMoving) {
                    if (choice.crouchMoving >= 0) {
                      layered = true;
                      layerName = "crouchwalk";
                      layerReason = pureInputs.settled
                        ? "duck-pure"
                        : crouchReason;
                      chosen = choice.crouchMoving;
                      chosenLabel = choice.crouchMovingLabel;
                    } else if (choice.crouchIdle >= 0) {
                      // Six of the nine classes have no crouch-walk cycle: the
                      // crouch pose is the fallback and the reason names it.
                      layered = true;
                      layerName = "crouchwalk";
                      layerReason = "no-crouch-locomotion";
                      chosen = choice.crouchIdle;
                      chosenLabel = choice.crouchIdleLabel;
                    }
                    if (layered) {
                      // D84-3/X1: the crouch clip is a DIFFERENT clip than the one
                      // purePhase was computed for, so its own length is the honest
                      // time base. OFF keeps step.cycle untouched.
                      tf2::native::TickPhaseResult crouchPhase;
                      purePhaseFor(chosen, crouchPhase);
                      chosenCycle = crouchPhase.valid ? crouchPhase.cycle : step.cycle;
                      chosenCycleRate = crouchPhase.valid ? crouchPhase.rate : step.rate;
                      ++playerAnimCrouchWalk;
                    }
                  } else if (choice.crouchIdle >= 0) {
                    layered = true;
                    layerName = "crouch";
                    layerReason = crouchReason;
                    chosen = choice.crouchIdle;
                    chosenLabel = choice.crouchIdleLabel;
                    tf2::native::TickPhaseResult crouchPhase;
                    purePhaseFor(chosen, crouchPhase);
                    chosenCycle = crouchPhase.valid ? crouchPhase.cycle : step.cycle;
                    chosenCycleRate = crouchPhase.valid ? crouchPhase.rate : step.rate;
                    ++playerAnimCrouch;
                  }
                }
                if (!layered) ++playerAnimFallback;
                driveLayerApplied = layered;
                if (layered && layerName != nullptr) driveLayerTag = layerName;
                // T84: trace state TRANSITIONS per entity, not every frame. A
                // full-playback cover run draws bodies on thousands of frames; a
                // line per frame would be a huge trace that hides the one thing a
                // gate can assert. Fallback frames are counted, never traced.
                if (layerName != nullptr) {
                  // static on purpose (function scope): it survives frames and
                  // answers "did this entity's layered state change since it was
                  // last reported".
                  static std::unordered_map<std::uint16_t, std::string> lastTracedDriveState;
                  static std::uint64_t lastTracedDriveSessionGen = 0;
                  if (lastTracedDriveSessionGen != g_demoSessionGeneration) {
                    lastTracedDriveSessionGen = g_demoSessionGeneration;
                    lastTracedDriveState.clear();
                  }
                  const std::uint16_t traceEntity = instance.entityIndex;
                  const auto traced = lastTracedDriveState.find(traceEntity);
                  if (traced == lastTracedDriveState.end() || traced->second != layerName) {
                    lastTracedDriveState[traceEntity] = layerName;
                    if (stateTraceLines < 24) {
                      ++stateTraceLines;
                      // The needle is the literal the gate asserts against: the
                      // chosen label must CONTAIN it, which is what makes the line
                      // evidence of the clip rather than a claim about it.
                      const char* needle = "idle|moving";
                      if (std::strcmp(layerName, "crouchwalk") == 0) needle = "crouch";
                      else if (std::strcmp(layerName, "crouch") == 0) needle = "crouch";
                      else if (std::strcmp(layerName, "flinch") == 0) needle = "flinch";
                      // speed is the number that decided crouch vs crouchwalk, so
                      // the line carries it instead of asking the reader to trust
                      // the state name.
                      traceFmt("anim: state ent=%d tick=%d state=%s reason=%s crouchSig=%d flags=%d ducked=%d ducking=%d ducktime=%.1f health=%d alive=%d speed=%.2f seq=%d label=%s cycle=%.6f needle=%s",
                        static_cast<int>(instance.entityIndex), static_cast<int>(resolvedSceneTick),
                        layerName,
                        layerReason != nullptr ? layerReason : "no-state",
                        crouched ? 1 : 0,
                        signals.hasFlags ? static_cast<int>(signals.flags) : -1,
                        signals.hasDucked ? (signals.ducked ? 1 : 0) : -1,
                        signals.hasDucking ? (signals.ducking ? 1 : 0) : -1,
                        signals.hasDucktime ? static_cast<double>(signals.ducktime) : -1.0,
                        signals.hasHealth ? static_cast<int>(signals.health) : -1,
                        alive ? 1 : 0,
                        static_cast<double>(runtime.speed),
                        static_cast<int>(chosen),
                        chosenLabel.empty() ? "-" : chosenLabel.c_str(),
                        static_cast<double>(chosenCycle), needle);
                    }
                  }
                }
              }
              if (playerAirAnimationEnabled) {
                using Phase = tf2::native::PlayerAirPhase;
                const Phase previous = runtime.air.phase;
                const std::int32_t airUpdateTick = isPovRecording ? locomotionTick : resolvedSceneTick;
                const Phase phase = runtime.air.update(airUpdateTick,
                  signals.hasFlags && alive && sceneTickResolved && !swimming, (signals.flags & 1) != 0,
                  sceneRequestId != 0 || interpolationChanged, tickRate);
                std::int32_t airSequence = -1;
                const char* airLabel = nullptr;
                if (phase == Phase::Takeoff) {
                  airSequence = choice.air.takeoff >= 0 ? choice.air.takeoff : choice.air.airborne;
                  airLabel = "takeoff";
                } else if (phase == Phase::Airborne) {
                  airSequence = choice.air.airborne;
                  airLabel = "airborne";
                } else if (phase == Phase::Landing && choice.air.landing >= 0 && chosen >= 0) {
                  const double seconds = (std::max)(0.0, animationTick - runtime.air.phaseTick)
                    / (std::max)(1.0f, tickRate);
                  request.jumpAction.sequence = choice.air.landing;
                  request.jumpAction.eventTick = runtime.air.phaseTick;
                  request.jumpAction.cycle = static_cast<float>(
                    std::clamp(seconds * clipCycleRate(choice.air.landing), 0.0, 1.0));
                  request.jumpAction.weight = static_cast<float>(std::clamp((0.25 - seconds) / 0.08, 0.0, 1.0));
                  request.jumpAction.interpolateCycle = smoothStvAnimation;
                  request.action.preserveLowerBody = true;
                  if (phase != previous) {
                    traceFmt("anim: air ent=%u model=%s tick=%d phase=landing label=%s",
                      static_cast<unsigned>(instance.entityIndex), instance.modelPath.c_str(),
                      resolvedSceneTick, binding->anims.sequences[static_cast<std::size_t>(choice.air.landing)].label.c_str());
                  }
                }
                if (swimming && choice.swim >= 0) {
                  chosen = choice.swim;
                  chosenLabel = binding->anims.sequences[static_cast<std::size_t>(chosen)].label;
                  chosenCycleRate = clipCycleRate(chosen);
                  const double cycles = (std::max)(0.0, animationTick) * chosenCycleRate
                    / (std::max)(1.0f, tickRate);
                  chosenCycle = static_cast<float>(cycles - std::floor(cycles));
                  request.action.preserveLowerBody = true;
                  driveLayerApplied = true;
                  driveLayerTag = "swim";
                } else if (airSequence >= 0) {
                  request.action.preserveLowerBody = true;
                  chosen = airSequence;
                  chosenLabel = binding->anims.sequences[static_cast<std::size_t>(chosen)].label;
                  chosenCycleRate = clipCycleRate(chosen);
                  const double time = (std::max)(0.0, animationTick - runtime.air.phaseTick)
                    / (std::max)(1.0f, tickRate);
                  chosenCycle = static_cast<float>((std::min)(time * chosenCycleRate, 1.0));
                  driveLayerApplied = true;
                  driveLayerTag = airLabel;
                  if (phase != previous) {
                    traceFmt("anim: air ent=%u model=%s tick=%d phase=%s label=%s",
                      static_cast<unsigned>(instance.entityIndex), instance.modelPath.c_str(),
                      resolvedSceneTick, airLabel, chosenLabel.c_str());
                  }
                }
              }
              const bool playerIsAirborne = playerAirAnimationEnabled
                && (runtime.air.phase == tf2::native::PlayerAirPhase::Takeoff
                    || runtime.air.phase == tf2::native::PlayerAirPhase::Airborne);
              const auto* fxPlayer = g_gameplayFxReadingValid
                ? g_gameplayFxReading.player(instance.entityIndex) : nullptr;
              std::int64_t minigunWeaponState = 0;
              bool hasMinigunWeaponState = false;
              if (poseWeapon.weaponClassName == "CTFMinigun" && poseWeapon.weaponEntityIndex >= 0
                  && static_cast<std::size_t>(poseWeapon.weaponEntityIndex) < currentEntityStates.size()) {
                const auto* wsProp = tf2::native::findPropertyCandidate(
                  currentEntityStates[static_cast<std::size_t>(poseWeapon.weaponEntityIndex)], "m_iWeaponState");
                if (wsProp && wsProp->type == tf2::native::SendPropType::Int) {
                  minigunWeaponState = wsProp->intValue;
                  hasMinigunWeaponState = true;
                }
              }
              const bool sniperScoped = alive && fxPlayer && fxPlayer->hasCond
                && instance.modelPath == "models/player/sniper.mdl"
                && (fxPlayer->cond[0] & (1u << tf2::native::kFxCondZoomed)) != 0
                && (poseWeapon.weaponClassName == "CTFSniperRifle"
                  || poseWeapon.weaponClassName == "CTFSniperRifleClassic"
                  || poseWeapon.weaponClassName == "CTFSniperRifleDecap");
              const bool heavyMinigunAiming = alive
                && instance.modelPath == "models/player/heavy.mdl"
                && poseWeapon.weaponClassName == "CTFMinigun"
                && ((fxPlayer && (fxPlayer->minigunWindup
                      || (fxPlayer->hasCond && (fxPlayer->cond[0] & (1u << tf2::native::kFxCondAiming)) != 0)))
                  || (hasMinigunWeaponState && minigunWeaponState >= 1 && minigunWeaponState <= 4));
              const bool scoped = sniperScoped || heavyMinigunAiming;
              std::int32_t scopedAim = -1;
              bool scopedMovement = false;
              if (scoped) {
                const bool scopedCrouch = pureInputs.settled ? pureInputs.ducked : crouched;
                const auto airPhase = runtime.air.phase;
                const bool airborne = playerAirAnimationEnabled && (airPhase == tf2::native::PlayerAirPhase::Takeoff
                  || airPhase == tf2::native::PlayerAirPhase::Airborne);
                const std::size_t stance = swimming ? 4u : (scopedCrouch ? 2u : 0u) + (driveMoving ? 1u : 0u);
                scopedAim = choice.scopedAim[swimming ? 2u : scopedCrouch ? 1u : 0u];
                if ((!airborne || swimming) && choice.scopedBase[stance] >= 0) {
                  chosen = choice.scopedBase[stance];
                  chosenLabel = binding->anims.sequences[static_cast<std::size_t>(chosen)].label;
                  chosenCycleRate = clipCycleRate(chosen);
                  scopedMovement = stance == 1u || stance == 3u || stance == 4u;
                  if (stance == 4u) {
                    const double cycles = (std::max)(0.0, animationTick) * chosenCycleRate
                      / (std::max)(1.0f, tickRate);
                    chosenCycle = static_cast<float>(cycles - std::floor(cycles));
                  }
                  driveLayerApplied = true;
                  driveLayerTag = heavyMinigunAiming ? "deployed" : "scoped";
                }
                if (poseCheckTrace) {
                  traceFmt("anim: %s aim entity=%u tick=%d stance=%zu airborne=%d base=%s aim=%d",
                    heavyMinigunAiming ? "heavy" : "sniper",
                    static_cast<unsigned>(instance.entityIndex), resolvedSceneTick, stance,
                    airborne ? 1 : 0, chosenLabel.c_str(), scopedAim);
                }
              }
              if (chosen >= 0) {
                if (useSequenceTransitions && alive) sequenceTransition = &runtime.sequenceTransition;
                runtime.sequence = chosen;
                runtime.sequenceLabel = chosenLabel;
                ledgerPickedLabel = chosenLabel;
                ledgerLayerTag = driveLayerTag;
                // Feed the clock's cycle through the existing sampling path:
                // the sequence and cycle the demo would have supplied are
                // replaced, everything downstream (binding, sampling, upload)
                // is the code the weapon entities already use.
                request.sequence = chosen;
                request.weaponHandle = poseWeapon.weaponEntityPresent ? poseWeapon.weaponHandle : -1;
                request.hasCycle = true;
                request.cycle = chosenCycle;
                request.transitionCycleRate = chosenCycleRate;
                request.hasPlaybackRate = false;
                request.interpolateBaseCycle = smoothStvAnimation;
                request.interpolateGridCycle = smoothStvAnimation;
                // T105-n17: submit the blend. The state layers above hand-pick a
                // single clip, so their frames keep the single-sequence path and
                // stay bit-identical to the pre-blend build; everything else goes
                // through the sampler's weighted mix.
                request.blendLayerCount = 0;
                if (!driveLayerApplied && blendReading.sum > 0.0f) {
                  // Slot order is fixed in the sampler (idle, walk, run, aim), so
                  // two runs over the same input can only agree here.
                  request.blendLayerCount = blendReading.seqAim >= 0 ? 4u : 3u;
                  // D84-3/X1: one tick-pure cycle for every locomotion rung. The
                  // rungs share a phase in the legacy path too (all three read
                  // step.cycle), so this keeps the shape and only changes where the
                  // number comes from.
                  const float blendCycle = purePhaseActive ? purePhase.cycle : step.cycle;
                  request.blendLayers[0] = {blendReading.seqIdle, blendCycle, blendReading.idle};
                  request.blendLayers[1] = {blendReading.seqWalk, blendCycle, blendReading.walk};
                  request.blendLayers[2] = {blendReading.seqRun, blendCycle, blendReading.run};
                  request.blendLayers[3] = {blendReading.seqAim, 0.0f, blendReading.aim};
                }
                // T105-n17 Step 2/3: the grid sampler reads two analog inputs
                // and the weight_list gate. Only this mode has them; in legacy
                // every field stays at its default so the sample is the pre-grid
                // one. move_x/move_y are [-1..1] in the files (GRID-POSE-PARAMS),
                // so a normalised velocity is the right unit; the run speed the
                // normalisation divides by is the fastest replayed class, not a
                // per-class one, because the demo carries no class speed table.
                if (scopedAim >= 0) {
                  request.blendLayerCount = 4;
                  request.blendLayers[0] = {chosen, chosenCycle, 1.0f};
                  request.blendLayers[1] = {};
                  request.blendLayers[2] = {};
                  request.blendLayers[3] = {scopedAim, 0.0f, 1.0f};
                }
                if (scopedAim >= 0 || animationBlendMode == tf2::native::AnimationBlendMode::PoseGrid) {
                  const float normalisedSpeed = std::min(1.0f, step.speed / 300.0f);
                  const double relative = (static_cast<double>(viewYaw) - bodyHeadingDegrees)
                    * (3.14159265358979323846 / 180.0);
                  request.blendMode = tf2::native::AnimationBlendMode::PoseGrid;
                  request.pose.hasMove = scopedMovement || step.speed > 0.0f;
                  // A8: Source's movement rule, off by default. On, the heading
                  // is pushed onto the [-1,1] box edge and scaled by speed/ground
                  // speed ([S] multiplayer_animstate.cpp:1516-1599), and an
                  // interior lookup uses the 3-way triangle instead of bilinear
                  // ([S] public/bone_setup.cpp:1845-1922). Off keeps the two
                  // legacy expressions below byte-identical.
                  if (useAuthoredGait && authoredTiming.cycleRate > 0.0f && chosen == gaitSequence) {
                    request.pose.moveX = authoredMove.moveX;
                    request.pose.moveY = authoredMove.moveY;
                    request.pose.sourceThreeWay = true;
                    request.interpolateGridCycle = true;
                  } else if (tf2::native::main_internal::g_cliMoveBlendSource || useAuthoredGait) {
                    tf2::native::SourceMoveBlendInput moveInput;
                    moveInput.eyeYaw = viewYaw;
                    moveInput.gaitYaw = static_cast<float>(bodyHeadingDegrees);
                    moveInput.speed = step.speed;
                    // The demo carries no per-class ground-speed table, so this
                    // is the same 300 the legacy normalisation above divides by.
                    moveInput.maxGroundSpeed = 300.0f;
                    moveInput.moving = step.speed > tf2::native::kSourceMovingMinimumSpeed;
                    const tf2::native::SourceMoveBlend moveBlend =
                      tf2::native::computeSourceMoveBlend(moveInput);
                    request.pose.moveX = moveBlend.moveX;
                    request.pose.moveY = moveBlend.moveY;
                    request.pose.sourceThreeWay = true;
                  } else {
                    request.pose.moveX = normalisedSpeed * static_cast<float>(std::cos(relative));
                    // T105-n30: the grid's lateral contract is move_y positive = right,
                    // and right is +sin(viewYaw - heading). The old leading minus made the
                    // lateral input the exact negation of the direction the body travels:
                    // a right strafe was fed as a left one, which is what a per-cell
                    // walk/run pick keys on. The forward component was already correct.
                    request.pose.moveY = normalisedSpeed * static_cast<float>(std::sin(relative));
                  }
                  // B-1 (A11): with --foot-orientation on the pose angles come
                  // from the foot state machine, NOT from the weight strategy.
                  // The old expression gated aimYaw on aimAgainstView (the default
                  // `view`) and therefore pinned it at zero -- the bug B-1 names.
                  // body_yaw = -(eye - feet) and body_pitch = -eye pitch, exactly
                  // what Source writes to the pose parameters ([S] :1718-1722,
                  // :1640-1646). Off keeps the old expression so every posegrid
                  // pin (not just the legacy ones) stays byte-identical.
                  const bool footOn = tf2::native::main_internal::g_cliFootOrientation;
                  request.pose.hasAim = scopedAim >= 0 || (footOn ? instance.transform.hasAngles : haveAimLayer);
                  request.pose.aimYaw = footOn ? foot.poseAimYaw
                    : (aimAgainstView || !hasBodyHeading ? 0.0f
                        : -tf2::native::wrappedDegreeDifference(viewYaw,
                            static_cast<float>(bodyHeadingDegrees)));
                  request.pose.aimPitch = footOn ? foot.poseAimPitch
                    : -instance.transform.angles[0];
                  if (std::getenv("TF2_NATIVE_NEUTRAL_AIM") != nullptr) {
                    request.pose.aimYaw = 0.0f;
                    request.pose.aimPitch = 0.0f;
                  }
                  if (std::getenv("TF2_NATIVE_ZERO_AIM_YAW") != nullptr) request.pose.aimYaw = 0.0f;
                  if (std::getenv("TF2_NATIVE_ZERO_AIM_PITCH") != nullptr) request.pose.aimPitch = 0.0f;
                  request.poseBoneMask = true;
                }
                const auto playerEvents = playerAnimationEvents.find(instance.entityIndex);
                if (!tf2::native::main_internal::g_cliGestureLayer
                    && playerEvents != playerAnimationEvents.end()) {
                  const std::int32_t actionSampleTick = isPovRecording ? locomotionTick : resolvedSceneTick;
                  const auto eventAfterTick = std::upper_bound(playerEvents->second.begin(),
                    playerEvents->second.end(), actionSampleTick,
                    [](std::int32_t tick, const tf2::native::PlayerAnimEventSample* event) {
                      return tick < event->tick;
                    });
                  if (eventAfterTick != playerEvents->second.begin()) {
                    const tf2::native::PlayerAnimEventSample& event = **(eventAfterTick - 1);
                    tf2::native::PlayerActionKind action = tf2::native::PlayerActionKind::AttackPrimary;
                    std::int32_t actionSequence = -1;
                    if (event.event == tf2::native::kPlayerAnimEventAttackPrimary) {
                      actionSequence = choice.attackPrimary;
                    } else if (event.event == tf2::native::kPlayerAnimEventReload) {
                      action = tf2::native::PlayerActionKind::ReloadStart;
                      actionSequence = (playerIsAirborne && choice.reloadStartAirborne >= 0)
                        ? choice.reloadStartAirborne : choice.reloadStart;
                    } else if (event.event == tf2::native::kPlayerAnimEventReloadLoop) {
                      action = tf2::native::PlayerActionKind::ReloadLoop;
                      actionSequence = (playerIsAirborne && choice.reloadLoopAirborne >= 0)
                        ? choice.reloadLoopAirborne : choice.reloadLoop;
                    } else if (event.event == tf2::native::kPlayerAnimEventReloadEnd) {
                      action = tf2::native::PlayerActionKind::ReloadEnd;
                      actionSequence = (playerIsAirborne && choice.reloadEndAirborne >= 0)
                        ? choice.reloadEndAirborne : choice.reloadEnd;
                    }
                    if (actionSequence >= 0
                        && static_cast<std::size_t>(actionSequence) < binding->anims.sequences.size()) {
                      const auto& actionDesc = binding->anims.sequences[
                        static_cast<std::size_t>(actionSequence)];
                      if (actionDesc.animDesc >= 0
                          && static_cast<std::size_t>(actionDesc.animDesc) < binding->anims.animations.size()) {
                        const auto& actionAnim = binding->anims.animations[
                          static_cast<std::size_t>(actionDesc.animDesc)];
                        const double durationTicks = actionAnim.fps > 0.0f
                          ? static_cast<double>(actionAnim.frameCount) / actionAnim.fps * tickRate : 0.0;
                        const double elapsedTicks = std::max(0,
                          actionSampleTick - event.tick);
                        if (durationTicks > 0.0 && std::isfinite(durationTicks)
                            && (action == tf2::native::PlayerActionKind::ReloadLoop
                                || elapsedTicks < durationTicks)) {
                          double cycle = elapsedTicks / durationTicks;
                          if (action == tf2::native::PlayerActionKind::ReloadLoop) {
                            cycle = std::fmod(cycle, 1.0);
                          }
                          request.action.sequence = actionSequence;
                          request.action.event = static_cast<std::int32_t>(event.event);
                          request.action.eventTick = event.tick;
                          request.action.cycle = static_cast<float>(std::max(0.0, std::min(1.0, cycle)));
                          request.action.weight = 1.0f;
                        }
                      }
                    }
                  }
                }
                // A12: the TE-driven gesture layer. Every CTEPlayerAnimEvent
                // value for this body is applied at its own demo tick through
                // the same pure state machine the probe and the gate replay
                // ([S] multiplayer_animstate.cpp:152-353, :549-655;
                // tf_playeranimstate.cpp:876-1147). FLINCH_* starts the flinch
                // slot instead of the old health-drop window, and the top
                // active slot (highest order) becomes the one action layer the
                // product can draw. Off keeps every pinned frame byte-identical.
                if (tf2::native::main_internal::g_cliGestureLayer) {
                  const auto gestureEvents = playerGestureEvents.find(instance.entityIndex);
                  if (gestureEvents != playerGestureEvents.end()) {
                    if (runtime.gestureHasLastTick && resolvedSceneTick < runtime.gestureLastTick) {
                      tf2::native::resetGestureLayer(runtime.gesture);
                      runtime.gestureEventCursor = 0;
                    }
                    PlayerDriveSignals gestureSignals;
                    readPlayerDriveSignals(instance.entityIndex, gestureSignals);
                    tf2::native::GestureContext gestureContext;
                    gestureContext.ducked = (gestureSignals.hasFlags
                        && (gestureSignals.flags & 0x2) != 0)
                      || (gestureSignals.hasDucked && gestureSignals.ducked)
                      || (gestureSignals.hasDucking && gestureSignals.ducking)
                      || (gestureSignals.hasDucktime && gestureSignals.ducktime > 0.0f);
                    gestureContext.swimming = swimming;
                    // §19.2 (2026-12-08): the two readings that make the aimed
                    // ("deployed") family, both off THIS body and both already
                    // resolved by the gameplay-fx reading the gesture layer asks
                    // for by itself (main.cpp, gestureNeedsFxReading):
                    //   * TF_COND_ZOOMED is condition bit 1 of this body's own
                    //     condition words. [S] tf_playeranimstate.cpp:920 --
                    //     "bIsSniperRifle && pPlayer->m_Shared.InCond(
                    //     TF_COND_ZOOMED)"; the bit index is the same one the
                    //     demo-visibility capture uses (demo_header_entity.cpp:739).
                    //   * the sniper rifle, which Source reads as a WEAPON ID
                    //     (tf_weaponbase.cpp:5869-5892 WeaponID_IsSniperRifle /
                    //     ...OrBow). This tree carries no weapon ids, only class
                    //     names, so the honest reading here is the four weapon
                    //     class names that stand for those three ids plus the bow
                    //     (oracle-all-classes.txt:43268 CTFSniperRifle, :43529
                    //     CTFSniperRifleClassic, id 309 CTFSniperRifleDecap, id 200
                    //     CTFCompoundBow) on the weapon THIS body holds. It is a
                    //     class-name mapping of an id predicate and is documented
                    //     as such, not passed off as an id read in disguise.
                    //
                    // §19.3: the minigun spin-up is a STATE, not an event. The
                    // reading already resolved the networked m_iWeaponState and
                    // attributed it to this body ([S] tf_weapon_minigun.h:27-35,
                    // tf_weapon_minigun.cpp:51), so the context field that was
                    // declared for this branch takes it from there.
                    //
                    // All three are false when the reading has no row for this
                    // body, which is every body on a tick the reading could not
                    // resolve: the event then routes to the same slot it always
                    // did, and every pre-T119 frame is unchanged.
                    // Kept outside the braces below because the per-event trace
                    // names the weapon the deployed decision was made from.
                    std::string gestureWeaponClass;
                    bool gestureMeleeWeapon = false;
                    {
                      const tf2::native::FxPlayer* gesturePlayer = g_gameplayFxReadingValid
                        ? g_gameplayFxReading.player(instance.entityIndex) : nullptr;
                      const auto gestureHeld = heldByPlayer.find(
                        static_cast<std::int32_t>(instance.entityIndex));
                      gestureWeaponClass = gestureHeld != heldByPlayer.end()
                        ? gestureHeld->second.lookup.weaponClassName : poseWeapon.weaponClassName;
                      const bool isMinigunClass = gestureWeaponClass == "CTFMinigun";
                      const bool minigunWindingUp = (gesturePlayer != nullptr && gesturePlayer->minigunWindup)
                        || (isMinigunClass && hasMinigunWeaponState && minigunWeaponState == 1);
                      const bool minigunSpunUp = minigunWindingUp
                        || (isMinigunClass
                          && ((hasMinigunWeaponState && minigunWeaponState >= 1 && minigunWeaponState <= 4)
                            || (gesturePlayer != nullptr && gesturePlayer->hasCond
                              && ((gesturePlayer->cond[tf2::native::kFxCondAiming / 32u]
                                  >> (tf2::native::kFxCondAiming % 32u)) & 1u) != 0u)));
                      gestureContext.minigun = minigunSpunUp;
                      gestureContext.zoomed = gesturePlayer != nullptr
                        && gesturePlayer->hasCond
                        && (gesturePlayer->cond[tf2::native::kFxCondZoomed / 32u]
                            >> (tf2::native::kFxCondZoomed % 32u) & 1u) != 0u;
                      gestureContext.sniperRifle = gestureWeaponClass == "CTFSniperRifle"
                        || gestureWeaponClass == "CTFSniperRifleClassic"
                        || gestureWeaponClass == "CTFSniperRifleDecap"
                        || gestureWeaponClass == "CTFCompoundBow";
                    }
                    const auto gestureClipFor = [&](tf2::native::GestureActivity activity,
                        tf2::native::GestureStance stance, std::int32_t eventData = 0) {
                      return tf2::native::resolvePlayerGestureClip(
                        choice, *binding, activity, stance, eventData,
                        gestureMeleeWeapon, gestureContext.deployed(),
                        gestureWeaponClass, poseWeapon.weaponClassName,
                        instance.modelPath, weaponPoseFamily, tickRate,
                        playerIsAirborne);
                    };
                    // Fast-forward ancient gesture events when entering view or jumping forward so old
                    // weapon events do not replay against whatever weapon the player holds now.
                    if (!runtime.gestureHasLastTick || resolvedSceneTick > runtime.gestureLastTick + 128) {
                      const std::int32_t minGestureTick = resolvedSceneTick - 128;
                      while (runtime.gestureEventCursor
                          < static_cast<std::int32_t>(gestureEvents->second.size())
                          && gestureEvents->second[static_cast<std::size_t>(
                               runtime.gestureEventCursor)]->tick < minGestureTick) {
                        ++runtime.gestureEventCursor;
                      }
                    }
                    while (runtime.gestureEventCursor
                        < static_cast<std::int32_t>(gestureEvents->second.size())
                        && gestureEvents->second[static_cast<std::size_t>(
                             runtime.gestureEventCursor)]->tick <= resolvedSceneTick) {
                      const tf2::native::PlayerAnimEventSample& gestureEvent =
                        *gestureEvents->second[static_cast<std::size_t>(
                          runtime.gestureEventCursor)];
                      const tf2::native::GestureIntent gestureIntent =
                        tf2::native::gestureIntentForEvent(
                          static_cast<std::int32_t>(gestureEvent.event), gestureContext);
                      if (gestureIntent.activity == tf2::native::GestureActivity::AttackPrimary) {
                        // The weapon attachment path can reject a still-active weapon
                        // when its model is unavailable, so resolve the class directly.
                        if (gestureWeaponClass == instance.className) {
                          gestureWeaponClass = findPlayerWeaponCached(static_cast<int>(instance.entityIndex)).weaponClassName;
                        }
                        gestureMeleeWeapon = tf2::native::isMeleeWeaponClassName(gestureWeaponClass);
                      }
                      // §19.2: the clip the event resolved to is held in a
                      // local so the trace can name it. applyGestureEvent takes
                      // the same info either way; nothing about the state machine
                      // changes, and the line is what makes "a zoomed sniper plays
                      // the deployed clip" an assertion over a real recording
                      // instead of an inference from the rule name.
                      tf2::native::GestureClipInfo gestureClipInfo =
                        gestureClipFor(gestureIntent.activity, gestureIntent.stance, gestureEvent.data);
                      using Activity = tf2::native::GestureActivity;
                      if (gestureClipInfo.durationTicks > 0
                          && (gestureIntent.activity == Activity::Reload
                            || gestureIntent.activity == Activity::ReloadLoop)) {
                        const auto& events = gestureEvents->second;
                        auto next = static_cast<std::size_t>(runtime.gestureEventCursor) + 1;
                        while (next < events.size() && tf2::native::gestureEventIsFlinch(events[next]->event)) {
                          ++next;
                        }
                        if (next < events.size()) {
                          const auto& nextEvent = *events[next];
                          const auto span = static_cast<std::int64_t>(nextEvent.tick) - gestureEvent.tick;
                          const auto authored = gestureClipInfo.durationTicks;
                          const auto nextIntent = tf2::native::gestureIntentForEvent(nextEvent.event, gestureContext);
                          // Match recorded shell cadence without stretching a lone clip across a gap.
                          if (span >= (std::max)(1, authored / 2) && span <= authored * 3LL / 2
                              && (nextIntent.activity == Activity::ReloadLoop
                                || nextIntent.activity == Activity::ReloadEnd)
                              && gestureClipFor(nextIntent.activity, nextIntent.stance).sequence > 0) {
                            gestureClipInfo.durationTicks = static_cast<std::int32_t>(span);
                          }
                        }
                      }
                      tf2::native::applyGestureEvent(runtime.gesture, gestureEvent.tick,
                        static_cast<std::int32_t>(gestureEvent.event), gestureContext,
                        gestureClipInfo);
                      ++runtime.gestureEventCursor;
                      const char* gestureSeqLabel = "-";
                      if (gestureClipInfo.sequence >= 0
                          && static_cast<std::size_t>(gestureClipInfo.sequence)
                            < binding->anims.sequences.size()) {
                        gestureSeqLabel = binding->anims.sequences[
                          static_cast<std::size_t>(gestureClipInfo.sequence)].label.c_str();
                      }
                      // §19.2: one line per CONSUMED event, printed only under
                      // the trace, naming the reading the deployed family was
                      // decided from — the condition bit on this body and the
                      // weapon class this body holds — next to the rule the event
                      // routed to. A run without the layer prints nothing, and a
                      // body with no fx row prints zoomed=0 weapon=-.
                      traceFmt("anim: gesture-event entity=%u event=%s rule=%s"
                        " zoomed=%d sniper=%d deployed=%d weapon=%s stance=%s"
                        " seq=%d seqLabel=%s tick=%d data=%d",
                        static_cast<unsigned>(instance.entityIndex),
                        tf2::native::gestureEventName(
                          static_cast<std::int32_t>(gestureEvent.event)),
                        gestureIntent.rule, gestureContext.zoomed ? 1 : 0,
                        gestureContext.sniperRifle ? 1 : 0,
                        gestureContext.deployed() ? 1 : 0,
                        gestureWeaponClass.empty() ? "-" : gestureWeaponClass.c_str(),
                        tf2::native::gestureStanceName(gestureIntent.stance),
                        static_cast<int>(gestureClipInfo.sequence), gestureSeqLabel,
                        static_cast<int>(gestureEvent.tick), static_cast<int>(gestureEvent.data));
                    }
                    // §19.3: hold the windup while the state reports it. The
                    // minigun dispatches ATTACK_PRE once at spin-up start
                    // ([S] tf_weapon_minigun.cpp:276) and m_iWeaponState stays
                    // AC_STATE_STARTFIRING until the barrel is hot; the feed
                    // restarts the spoolup clip when its 16-frame cycle ends so
                    // the pose survives a windup longer than one clip. For every
                    // other body it is a no-op.
                    const bool isHeavyMinigun = gestureWeaponClass == "CTFMinigun"
                      && instance.modelPath == "models/player/heavy.mdl";
                    const bool isMinigunWindup = (g_gameplayFxReadingValid
                      && g_gameplayFxReading.player(instance.entityIndex) != nullptr
                      && g_gameplayFxReading.player(instance.entityIndex)->minigunWindup)
                      || (isHeavyMinigun && hasMinigunWeaponState && minigunWeaponState == 1);
                    if (isMinigunWindup) {
                      tf2::native::applyGestureWindup(runtime.gesture, resolvedSceneTick,
                        gestureContext,
                        gestureClipFor(tf2::native::GestureActivity::AttackPre,
                          gestureContext.stance()));
                    } else if (isHeavyMinigun && runtime.minigunWasSpunUp && !gestureContext.minigun) {
                      tf2::native::applyGestureEvent(runtime.gesture, resolvedSceneTick,
                        tf2::native::kAnimEventAttackPost, gestureContext,
                        gestureClipFor(tf2::native::GestureActivity::AttackPost,
                          gestureContext.stance()));
                    }
                    runtime.minigunWasSpunUp = isHeavyMinigun && gestureContext.minigun;
                    // Cancel stale AttackAndReload gesture immediately on weapon switch
                    // (e.g. Soldier reloading Rocket Launcher then switching to Melee) so
                    // the old weapon's reload/attack never overlays onto the new weapon pose;
                    // animation_binding.cpp smoothly crossfades the outgoing action pose out.
                    const bool gestureWeaponSwitched =
                      (runtime.lastGestureWeaponEntity >= 0
                        && poseWeapon.weaponEntityIndex >= 0
                        && poseWeapon.weaponEntityIndex != runtime.lastGestureWeaponEntity)
                      || (!runtime.lastGestureWeaponFamily.empty()
                        && !weaponPoseFamily.empty()
                        && weaponPoseFamily != runtime.lastGestureWeaponFamily);
                    if (gestureWeaponSwitched) {
                      tf2::native::resetGestureSlot(runtime.gesture, tf2::native::GestureSlot::AttackAndReload);
                      runtime.minigunWasSpunUp = false;
                    }
                    if (poseWeapon.weaponEntityIndex >= 0) {
                      runtime.lastGestureWeaponEntity = poseWeapon.weaponEntityIndex;
                    }
                    if (!weaponPoseFamily.empty()) {
                      runtime.lastGestureWeaponFamily = weaponPoseFamily;
                    }
                    // T6.13: synchronize networked weapon reload state when CTEPlayerAnimEvent
                    // was missed or player entered PVS mid-reload.
                    if (poseWeapon.weaponEntityIndex >= 0
                        && static_cast<std::size_t>(poseWeapon.weaponEntityIndex) < currentEntityStates.size()) {
                      const auto& weapState = currentEntityStates[static_cast<std::size_t>(poseWeapon.weaponEntityIndex)];
                      std::int32_t reloadMode = 0;
                      bool inReload = false;
                      bool hasReloadStateNet = false;
                      std::int32_t clip1 = -1;
                      float nextPrimaryAttack = -1.0f;
                      if (const auto* rmProp = tf2::native::findPropertyCandidate(weapState, "m_iReloadMode")) {
                        if (rmProp->type == tf2::native::SendPropType::Int) {
                          reloadMode = static_cast<std::int32_t>(rmProp->intValue);
                          hasReloadStateNet = true;
                        }
                      }
                      if (const auto* irProp = tf2::native::findPropertyCandidate(weapState, "m_bInReload")) {
                        if (irProp->type == tf2::native::SendPropType::Int) {
                          inReload = irProp->intValue != 0;
                          hasReloadStateNet = true;
                        }
                      }
                      if (const auto* clProp = tf2::native::findPropertyCandidate(weapState, "m_iClip1")) {
                        if (clProp->type == tf2::native::SendPropType::Int) clip1 = static_cast<std::int32_t>(clProp->intValue);
                      }
                      if (const auto* npaProp = tf2::native::findPropertyCandidate(weapState, "m_flNextPrimaryAttack")) {
                        if (npaProp->type == tf2::native::SendPropType::Float) nextPrimaryAttack = npaProp->x;
                      }
                      if (poseWeapon.weaponEntityIndex != runtime.reloadSyncWeapon) {
                        runtime.reloadSyncWeapon = poseWeapon.weaponEntityIndex;
                        runtime.reloadSyncMode = 0;
                        runtime.reloadSyncInReload = false;
                        runtime.reloadSyncClip = clip1;
                        runtime.reloadSyncNextPrimaryAttack = nextPrimaryAttack;
                      }
                      const bool slotActive = tf2::native::gestureSlotActive(
                        runtime.gesture, tf2::native::GestureSlot::AttackAndReload, resolvedSceneTick);
                      const auto currentAct = runtime.gesture.slots[
                        static_cast<std::size_t>(tf2::native::GestureSlot::AttackAndReload)].activity;
                      const bool inReloadAct = slotActive
                        && (currentAct == tf2::native::GestureActivity::Reload
                          || currentAct == tf2::native::GestureActivity::ReloadLoop
                          || currentAct == tf2::native::GestureActivity::ReloadEnd);
                      const bool firedByClipDrop = clip1 >= 0 && runtime.reloadSyncClip >= 0
                        && clip1 < runtime.reloadSyncClip
                        && !(slotActive && currentAct == tf2::native::GestureActivity::AttackPrimary
                             && runtime.gesture.slots[static_cast<std::size_t>(tf2::native::GestureSlot::AttackAndReload)].startTick >= resolvedSceneTick - 2);
                      const bool isMeleePoseWeapon = tf2::native::isMeleeWeaponClassName(poseWeapon.weaponClassName);
                      const bool firedByMeleeNextAttack = isMeleePoseWeapon
                        && nextPrimaryAttack > 0.0f
                        && runtime.reloadSyncNextPrimaryAttack > 0.0f
                        && nextPrimaryAttack > runtime.reloadSyncNextPrimaryAttack + 0.05f
                        && !(slotActive && currentAct == tf2::native::GestureActivity::AttackPrimary
                             && runtime.gesture.slots[static_cast<std::size_t>(tf2::native::GestureSlot::AttackAndReload)].startTick >= resolvedSceneTick - 3);
                      if (firedByClipDrop || firedByMeleeNextAttack) {
                        if (firedByMeleeNextAttack) gestureMeleeWeapon = true;
                        tf2::native::applyGestureEvent(runtime.gesture, resolvedSceneTick,
                          tf2::native::kAnimEventAttackPrimary, gestureContext,
                          gestureClipFor(tf2::native::GestureActivity::AttackPrimary, gestureContext.stance()));
                      }
                      if (hasReloadStateNet) {
                        if (reloadMode == 1 && runtime.reloadSyncMode != 1 && !inReloadAct) {
                          tf2::native::applyGestureEvent(runtime.gesture, resolvedSceneTick,
                            tf2::native::kAnimEventReload, gestureContext,
                            gestureClipFor(tf2::native::GestureActivity::Reload, gestureContext.stance()));
                        } else if ((reloadMode == 2 || inReload)
                            && (!inReloadAct || (clip1 > runtime.reloadSyncClip && runtime.reloadSyncClip >= 0 && !slotActive))) {
                          tf2::native::applyGestureEvent(runtime.gesture, resolvedSceneTick,
                            tf2::native::kAnimEventReloadLoop, gestureContext,
                            gestureClipFor(tf2::native::GestureActivity::ReloadLoop, gestureContext.stance()));
                        } else if (reloadMode == 3 && runtime.reloadSyncMode != 3 && currentAct != tf2::native::GestureActivity::ReloadEnd) {
                          tf2::native::applyGestureEvent(runtime.gesture, resolvedSceneTick,
                            tf2::native::kAnimEventReloadEnd, gestureContext,
                            gestureClipFor(tf2::native::GestureActivity::ReloadEnd, gestureContext.stance()));
                        } else if (reloadMode == 0 && !inReload && slotActive
                            && (currentAct == tf2::native::GestureActivity::Reload
                              || currentAct == tf2::native::GestureActivity::ReloadLoop)
                            && resolvedSceneTick - runtime.gesture.slots[static_cast<std::size_t>(tf2::native::GestureSlot::AttackAndReload)].startTick >= 3) {
                          tf2::native::resetGestureSlot(runtime.gesture, tf2::native::GestureSlot::AttackAndReload);
                        }
                      }
                      runtime.reloadSyncMode = reloadMode;
                      runtime.reloadSyncInReload = inReload;
                      if (clip1 >= 0) runtime.reloadSyncClip = clip1;
                      if (nextPrimaryAttack > 0.0f) runtime.reloadSyncNextPrimaryAttack = nextPrimaryAttack;
                    }
                    runtime.gestureLastTick = resolvedSceneTick;
                    runtime.gestureHasLastTick = true;
                  }
                  const tf2::native::GestureFrame gestureFrame =
                    tf2::native::advanceGestureLayer(runtime.gesture, resolvedSceneTick,
                      smoothStvAnimation ? static_cast<float>(std::clamp(
                        animationClockSample.tick - resolvedSceneTick, 0.0, 4.0)) : 0.0f);
                  using GestureSlot = tf2::native::GestureSlot;
                  const auto& jump = gestureFrame.slots[static_cast<std::size_t>(GestureSlot::Jump)];
                  if (jump.active && jump.activity == tf2::native::GestureActivity::DoubleJump
                      && (runtime.air.phase == tf2::native::PlayerAirPhase::Takeoff
                        || runtime.air.phase == tf2::native::PlayerAirPhase::Airborne)) {
                    request.jumpAction.sequence = jump.sequence;
                    request.jumpAction.eventTick = jump.startTick;
                    request.jumpAction.cycle = jump.cycle;
                    request.jumpAction.weight = 1.0f;
                    request.jumpAction.interpolateCycle = smoothStvAnimation;
                  }
                  auto top = gestureFrame.top;
                  if (top == GestureSlot::Jump
                      && jump.activity == tf2::native::GestureActivity::DoubleJump) {
                    top = GestureSlot::Count;
                    for (const auto slot : {GestureSlot::Grenade, GestureSlot::AttackAndReload}) {
                      if (!gestureFrame.slots[static_cast<std::size_t>(slot)].active) continue;
                      top = slot;
                      break;
                    }
                  }
                  if (top != GestureSlot::Count) {
                    const tf2::native::GestureSlotReading& topSlot = gestureFrame.slots[
                      static_cast<std::size_t>(top)];
                    if (topSlot.sequence >= 0) {
                      std::int32_t liveSeq = topSlot.sequence;
                      if (playerIsAirborne) {
                        if (topSlot.activity == tf2::native::GestureActivity::Reload
                            && choice.reloadStartAirborne >= 0) {
                          liveSeq = choice.reloadStartAirborne;
                        } else if (topSlot.activity == tf2::native::GestureActivity::ReloadLoop
                            && choice.reloadLoopAirborne >= 0) {
                          liveSeq = choice.reloadLoopAirborne;
                        } else if (topSlot.activity == tf2::native::GestureActivity::ReloadEnd
                            && choice.reloadEndAirborne >= 0) {
                          liveSeq = choice.reloadEndAirborne;
                        }
                      }
                      request.action.sequence = liveSeq;
                      request.action.event = -1;
                      request.action.eventTick = topSlot.startTick;
                      request.action.cycle = topSlot.cycle;
                      float actionWeight = 1.0f;
                      const float cyc = std::clamp(topSlot.cycle, 0.0f, 1.0f);
                      const auto smooth01 = [](float x) -> float {
                        const float t = std::clamp(x, 0.0f, 1.0f);
                        return t * t * (3.0f - 2.0f * t);
                      };
                      const bool hasMultiStageReload = choice.reloadLoop >= 0 || choice.reloadEnd >= 0;
                      if (topSlot.activity == tf2::native::GestureActivity::Reload) {
                        actionWeight *= smooth01(cyc / 0.22f);
                        if (!hasMultiStageReload && cyc > 0.78f) {
                          actionWeight *= smooth01((1.0f - cyc) / 0.22f);
                        }
                      } else if (topSlot.activity == tf2::native::GestureActivity::ReloadLoop) {
                        if (choice.reloadEnd < 0 && cyc > 0.82f) {
                          actionWeight *= smooth01((1.0f - cyc) / 0.18f);
                        }
                      } else if (topSlot.activity == tf2::native::GestureActivity::ReloadEnd) {
                        if (cyc > 0.68f) {
                          actionWeight *= smooth01((1.0f - cyc) / 0.32f);
                        }
                      } else if (topSlot.activity == tf2::native::GestureActivity::AttackPrimary
                          || topSlot.activity == tf2::native::GestureActivity::AttackSecondary) {
                        if (cyc < 0.06f) actionWeight *= smooth01(cyc / 0.06f);
                        if (cyc > 0.78f) actionWeight *= smooth01((1.0f - cyc) / 0.22f);
                      }
                      request.action.weight = actionWeight;
                      request.action.interpolateCycle = smoothStvAnimation;
                    }
                    static std::unordered_map<std::uint16_t, std::string> lastGestureTrace;
                    static std::uint64_t lastGestureTraceSessionGen = 0;
                    if (lastGestureTraceSessionGen != g_demoSessionGeneration) {
                      lastGestureTraceSessionGen = g_demoSessionGeneration;
                      lastGestureTrace.clear();
                    }
                    std::string gestureKey = std::string(
                      tf2::native::gestureSlotName(top)) + ":"
                      + tf2::native::gestureActivityName(topSlot.activity) + ":"
                      + std::to_string(topSlot.startTick);
                    const auto tracedGesture = lastGestureTrace.find(instance.entityIndex);
                    if ((tracedGesture == lastGestureTrace.end()
                          || tracedGesture->second != gestureKey)
                        && gestureTraceLines < 48) {
                      lastGestureTrace[instance.entityIndex] = gestureKey;
                      ++gestureTraceLines;
                      traceFmt("anim: gesture ent=%d tick=%d top=%s activity=%s "
                        "state=%s seq=%d cycle=%.6f start=%d duration=%d autoKill=%d "
                        "active=%zu blocked=%llu noClip=%llu",
                        static_cast<int>(instance.entityIndex),
                        static_cast<int>(resolvedSceneTick),
                        tf2::native::gestureSlotName(top),
                        tf2::native::gestureActivityName(topSlot.activity),
                        topSlot.finished ? "finish" : "active",
                        static_cast<int>(topSlot.sequence),
                        static_cast<double>(topSlot.cycle),
                        static_cast<int>(topSlot.startTick),
                        static_cast<int>(topSlot.durationTicks),
                        topSlot.autoKill ? 1 : 0, gestureFrame.activeSlots,
                        static_cast<unsigned long long>(runtime.gesture.flinchBlocked),
                        static_cast<unsigned long long>(runtime.gesture.noClip));
                    }
                  }
                }
              } else {
                ++playerAnimSkipped;
              }
              if (runtime.moving) ++playerAnimMoving;
              else ++playerAnimIdle;
              if (step.advanced) ++playerAnimAdvanced;
              if (step.deltaCycle > playerAnimMaxDelta) playerAnimMaxDelta = step.deltaCycle;
              if (animTraceLines < 8) {
                ++animTraceLines;
                // The trailing origin= is the body own MAP position, not the eye
                // and not a screen coordinate: it is what lets a reader point a
                // diagnostic camera at THIS body. Without it the only map
                // positions in the trace belong to the camera, and "frame the
                // subject" becomes a guess made from a screen-space box.
                traceFmt("anim: ent=%d model=%s state=%s layer=%s speed=%.3f rate=%.6f cycle=%.6f delta=%.6f seq=%d label=%s advanced=%d origin=%.1f,%.1f,%.1f",
                  static_cast<int>(instance.entityIndex), instance.modelPath.c_str(),
                  tf2::native::animationDriveStateName(step.state), driveLayerTag,
                  step.speed, step.rate, step.cycle, step.deltaCycle,
                  static_cast<int>(request.sequence),
                  runtime.sequenceLabel.empty() ? "-" : runtime.sequenceLabel.c_str(),
                  step.advanced ? 1 : 0,
                  static_cast<double>(instance.transform.origin[0]),
                  static_cast<double>(instance.transform.origin[1]),
                  static_cast<double>(instance.transform.origin[2]));
              }
            }
            if (request.hasCycle) {
              ++animationStats.cycleInstances;
              if (request.cycle != 0.0f) ++animationStats.cycleNonZero;
              const auto previousCycle = animationStats.lastCycleByEntity.find(instance.entityIndex);
              if (previousCycle != animationStats.lastCycleByEntity.end()
                  && previousCycle->second != request.cycle) {
                ++animationStats.cycleChanges;
              }
              animationStats.lastCycleByEntity[instance.entityIndex] = request.cycle;
            }
            // T83: the held weapon this body would carry. The hand's frame only
            // exists after sampling, so the instance is prepared inside the pose
            // block and pushed AFTER the body: the body keeps the draw index (and
            // the debug entity id) it had before the attach existed.
            const bool attachWanted = playerWeaponAttachEnabled
              && heldByPlayer.count(static_cast<std::int32_t>(instance.entityIndex)) != 0;
            bool attachReady = false;
            tf2::native::EntityModelDrawInstance attachDraw;
            static thread_local std::vector<std::array<float, 12>> ownerBoneModelMatrices;
            ownerBoneModelMatrices.clear();
            // task-41: the cosmetic instances this body carries, built inside the
            // pose block (they need the body's sampled bone frames) and pushed
            // after the body's own draw below.
            static thread_local std::vector<tf2::native::EntityModelDrawInstance> cosmeticDraws;
            cosmeticDraws.clear();
            // task-41: a body can be DRAWN and still have no bone table this
            // instance may ride -- no animation binding at all, bind pose, or the
            // mutation control that samples the pose and withholds the matrices.
            // The cosmetics hook only runs on the skinned arm, so the pieces of a
            // body in any other arm used to disappear with NO counter: drawn=0 and
            // every other number looking innocent. Counted here instead, so the
            // ledger's account closes in every arm:
            //   worldRenderable = noOwnerBody + templateRefused + noMesh
            //                     + drawn + overBudget + poseUnavailable.
            const auto notePiecesWithoutOwnerPose = [&]() {
              if (!tf2::native::main_internal::g_cliCosmetics) return;
              const auto owned = cosmeticsByOwner.find(
                static_cast<std::int32_t>(instance.entityIndex));
              if (owned != cosmeticsByOwner.end()) {
                cosmeticPoseUnavailable += owned->second.size();
              }
            };
            if (binding != nullptr) {
              // PERF-2: throttle bone pose evaluation to every 2nd tick for distant non-observed 3P players (>1600 HU).
              const auto perfRtIt = playerAnimationRuntimes.find(static_cast<std::int32_t>(instance.entityIndex));
              bool perfReuseSample = false;
              if (perfRtIt != playerAnimationRuntimes.end()
                  && !perfRtIt->second.cachedSample.skinMatrices.empty()
                  && perfRtIt->second.cachedSampleBinding == binding
                  && perfRtIt->second.cachedSampleSequence == request.sequence) {
                if (canReuseSubTickScene
                    && (!sequenceTransition || sequenceTransition->outgoing.empty())
                    && perfRtIt->second.cachedSampleTick == resolvedSceneTick
                    && std::fabs(perfRtIt->second.cachedSampleCycle - request.cycle) < 1e-6f
                    && request.action.sequence < 0
                    && request.jumpAction.sequence < 0
                    && perfRtIt->second.cachedSampleActionSeq == request.action.sequence
                    && perfRtIt->second.cachedSampleJumpSeq == request.jumpAction.sequence
                    && perfRtIt->second.cachedSampleWeaponHandle == request.weaponHandle
                    && perfRtIt->second.cachedSampleBlendCount == request.blendLayerCount
                    && std::memcmp(&perfRtIt->second.cachedSamplePose, &request.pose, sizeof(request.pose)) == 0) {
                  perfReuseSample = true;
                } else if (!poseCheckTrace && !captureAirAnimation && !tickPhasePure
                    && g_playback.speed >= 0.99
                    && ((static_cast<std::uint64_t>(resolvedSceneTick) + instance.entityIndex) & 1u) != 0u) {
                  const float pdx = instance.transform.origin[0] - worldVisCameraEye[0]; const float pdy = instance.transform.origin[1] - worldVisCameraEye[1]; const float pdz = instance.transform.origin[2] - worldVisCameraEye[2];
                  if ((pdx * pdx + pdy * pdy + pdz * pdz) > 1600.0f * 1600.0f) perfReuseSample = true;
                }
              }
              tf2::native::AnimationSampleResult freshSample;
              bool storedInRuntimeCache = false;
              if (!perfReuseSample) {
                freshSample = tf2::native::buildAnimationSkinMatrices(binding, request, sequenceTransition, sequenceTransitionSeconds);
                if (perfRtIt != playerAnimationRuntimes.end() && !freshSample.bindPose && !freshSample.skinMatrices.empty()) {
                  perfRtIt->second.cachedSample = std::move(freshSample);
                  perfRtIt->second.cachedSampleSequence = request.sequence;
                  perfRtIt->second.cachedSampleTick = resolvedSceneTick;
                  perfRtIt->second.cachedSampleBinding = binding;
                  perfRtIt->second.cachedSampleCycle = request.cycle;
                  perfRtIt->second.cachedSampleActionSeq = request.action.sequence;
                  perfRtIt->second.cachedSampleJumpSeq = request.jumpAction.sequence;
                  perfRtIt->second.cachedSampleWeaponHandle = request.weaponHandle;
                  perfRtIt->second.cachedSampleBlendCount = request.blendLayerCount;
                  perfRtIt->second.cachedSamplePose = request.pose;
                  storedInRuntimeCache = true;
                }
              }
              const auto& sampled = (perfReuseSample || storedInRuntimeCache) ? perfRtIt->second.cachedSample : freshSample;
              if (instance.entityIndex > 0 && instance.entityIndex <= 33
                  && binding != nullptr && !sampled.boneModelMatrices.empty()
                  && s_liveRagdollCaptures[instance.entityIndex].capturedTick != sceneTick) {
                auto& cap = s_liveRagdollCaptures[instance.entityIndex];
                cap.binding = binding;
                cap.boneModelMatrices = sampled.boneModelMatrices;
                cap.capturedTick = sceneTick;
              }
              if (poseCheckTrace && sampled.outgoingSequenceWeight > 0.0f) {
                traceFmt("anim: transition tick=%d ent=%d seq=%d oldWeight=%.6f",
                  static_cast<int>(resolvedSceneTick), static_cast<int>(instance.entityIndex),
                  request.sequence, static_cast<double>(sampled.outgoingSequenceWeight));
              }
              if (request.jumpAction.sequence >= 0) {
                static std::unordered_map<std::uint16_t, int> lastJumpTrace;
                static std::uint64_t lastJumpTraceSessionGen = 0;
                if (lastJumpTraceSessionGen != g_demoSessionGeneration) {
                  lastJumpTraceSessionGen = g_demoSessionGeneration;
                  lastJumpTrace.clear();
                }
                const auto previous = lastJumpTrace.find(instance.entityIndex);
                if (previous == lastJumpTrace.end() || previous->second != request.jumpAction.eventTick) {
                  lastJumpTrace[instance.entityIndex] = request.jumpAction.eventTick;
                  traceFmt("anim: jump layer tick=%d ent=%d start=%d seq=%d applied=%d",
                    static_cast<int>(resolvedSceneTick), static_cast<int>(instance.entityIndex),
                    request.jumpAction.eventTick, request.jumpAction.sequence, sampled.jumpActionApplied ? 1 : 0);
                }
              }
              if (request.action.sequence >= 0) {
                static std::unordered_map<std::int32_t, std::int64_t> lastActionTrace;
                static std::uint64_t lastActionTraceSessionGen = 0;
                if (lastActionTraceSessionGen != g_demoSessionGeneration) {
                  lastActionTraceSessionGen = g_demoSessionGeneration;
                  lastActionTrace.clear();
                }
                const std::int64_t signature = static_cast<std::int64_t>(request.action.eventTick) * 8
                  + request.action.event;
                if ((poseCheckTrace && request.action.interpolateCycle)
                    || lastActionTrace[instance.entityIndex] != signature) {
                  lastActionTrace[instance.entityIndex] = signature;
                  const std::string& actionLabel = binding->anims.sequences[
                    static_cast<std::size_t>(request.action.sequence)].label;
                  traceFmt("anim: action tick=%d ent=%d event=%d eventTick=%d seq=%d label=%s cycle=%.6f applied=%d reason=%s preserveLowerBody=%d baseSeq=%d jumpApplied=%d",
                    static_cast<int>(resolvedSceneTick), static_cast<int>(instance.entityIndex),
                    request.action.event, request.action.eventTick, request.action.sequence,
                    actionLabel.c_str(), static_cast<double>(request.action.cycle),
                    sampled.actionApplied ? 1 : 0,
                    sampled.actionReason.empty() ? "-" : sampled.actionReason.c_str(),
                    request.action.preserveLowerBody ? 1 : 0, request.sequence, sampled.jumpActionApplied ? 1 : 0);
                }
              }
              ledgerFrame = sampled.frame;
              ledgerFrameCount = sampled.frameCount;
              ledgerLocalFrame = sampled.localFrame;
              ledgerSectionFrames = sampled.sectionFrames;
              ledgerSkinBones = sampled.skinBones;
              ledgerValidBones = sampled.validBones;
              if (request.hasCycle) ledgerCycle = request.cycle;
              // T105-n17: what this body asked the blender for, and what the
              // blender applied. `sum` is the submitted weights' sum (1 by
              // construction); appliedSum is the sampler's normalised sum after
              // dropping layers it could not sample, and layers/dropped say how
              // many layers survived. Every field is a pure function of the tick
              // and the entity state, so two runs over the same tick agree here
              // bit for bit -- that is what makes the weights assertable.
              if (request.blendLayerCount > 0 && blendTraceLines < 8) {
                ++blendTraceLines;
                float appliedSum = 0.0f;
                for (std::size_t slot = 0; slot < sampled.blendWeights.size(); ++slot) {
                  appliedSum += sampled.blendWeights[slot];
                }
                traceFmt("anim: blend tick=%d ent=%d model=%s state=%s idle=%.6f walk=%.6f run=%.6f aim=%.6f sum=%.6f rate=%.6f cycle=%.6f idleRate=%.6f viewYaw=%.3f bodyYaw=%.3f seqs=%d,%d,%d,%d walkFallback=%d layers=%zu dropped=%zu appliedSum=%.6f blendReason=%s",
                  static_cast<int>(resolvedSceneTick),
                  static_cast<int>(instance.entityIndex),
                  instance.modelPath.c_str(),
                  ledgerState.c_str(),
                  static_cast<double>(blendReading.idle),
                  static_cast<double>(blendReading.walk),
                  static_cast<double>(blendReading.run),
                  static_cast<double>(blendReading.aim),
                  static_cast<double>(blendReading.sum),
                  static_cast<double>(blendReading.rate),
                  static_cast<double>(request.cycle),
                  static_cast<double>(blendReading.idleRate),
                  static_cast<double>(blendReading.viewYaw),
                  static_cast<double>(blendReading.bodyYaw),
                  static_cast<int>(blendReading.seqIdle),
                  static_cast<int>(blendReading.seqWalk),
                  static_cast<int>(blendReading.seqRun),
                  static_cast<int>(blendReading.seqAim),
                  blendReading.walkFallback ? 1 : 0,
                  sampled.blendLayers,
                  sampled.blendDropped,
                  static_cast<double>(appliedSum),
                  sampled.blendReason.empty() ? "-" : sampled.blendReason.c_str());
              }
              if (request.blendMode == tf2::native::AnimationBlendMode::PoseGrid
                  && poseGridTraceLines < 8) {
                ++poseGridTraceLines;
                traceFmt("anim: posegrid tick=%d ent=%d model=%s applied=%d layers=%zu idx=%d,%d frac=%.3f,%.3f cells=%d,%d,%d,%d w=%.3f,%.3f,%.3f,%.3f roles=%d,%d clamp=%d,%d gated=%zu isolated=%zu reason=%s",
                  static_cast<int>(resolvedSceneTick),
                  static_cast<int>(instance.entityIndex),
                  instance.modelPath.c_str(),
                  sampled.poseGridApplied ? 1 : 0,
                  sampled.poseGridLayers,
                  static_cast<int>(sampled.poseGridIndex[0]),
                  static_cast<int>(sampled.poseGridIndex[1]),
                  static_cast<double>(sampled.poseGridFraction[0]),
                  static_cast<double>(sampled.poseGridFraction[1]),
                  static_cast<int>(sampled.poseGridCells[0]),
                  static_cast<int>(sampled.poseGridCells[1]),
                  static_cast<int>(sampled.poseGridCells[2]),
                  static_cast<int>(sampled.poseGridCells[3]),
                  static_cast<double>(sampled.poseGridWeights[0]),
                  static_cast<double>(sampled.poseGridWeights[1]),
                  static_cast<double>(sampled.poseGridWeights[2]),
                  static_cast<double>(sampled.poseGridWeights[3]),
                  static_cast<int>(sampled.poseGridRoles[0]),
                  static_cast<int>(sampled.poseGridRoles[1]),
                  sampled.poseGridClamped[0] ? 1 : 0,
                  sampled.poseGridClamped[1] ? 1 : 0,
                  sampled.poseMaskGatedBones,
                  sampled.poseMaskIsolatedBones,
                  sampled.poseGridReason.empty() ? "-" : sampled.poseGridReason.c_str());
              }
              if (poseCheckTrace) {
                const auto& pelvisMatrices = sampled.boneModelMatrices;
                const double pelvisX = pelvisMatrices.empty() ? 0.0
                  : static_cast<double>(pelvisMatrices[0][3]);
                const double pelvisY = pelvisMatrices.empty() ? 0.0
                  : static_cast<double>(pelvisMatrices[0][7]);
                const double pelvisZ = pelvisMatrices.empty() ? 0.0
                  : static_cast<double>(pelvisMatrices[0][11]);
                // G-8: the old name `drawPitch` claimed the pose was drawn at
                // the demo's view pitch. It was not: this is the eye pitch
                // (m_angEyeAngles[0]) that feeds body_pitch, while a player body
                // is drawn at its yaw only (A1c). Keep both numbers side by side
                // so a reader can tell a pose reading apart from a draw angle.
                const double eyePitch = instance.transform.hasAngles
                  ? static_cast<double>(instance.transform.angles[0]) : 0.0;
                const double drawnPitch = static_cast<double>(draw.angles[0]);
                const double drawYaw = instance.transform.hasAngles
                  ? static_cast<double>(instance.transform.angles[1]) : 0.0;
                traceFmt("anim: posecheck tick=%d sceneTick=%d serverTick=%d ent=%d model=%s mode=%s state=%s pitch=%.3f drawnPitch=%.3f yaw=%.3f cycle=%.6f frame=%d localFrame=%d moveX=%.4f moveY=%.4f aimYaw=%.3f aimPitch=%.3f aimW=%.4f pelvis=%.4f,%.4f,%.4f bones=%zu origin=%.3f,%.3f,%.3f",
                  static_cast<int>(resolvedSceneTick),
                  static_cast<int>(resolvedSceneTick),
                  static_cast<int>(g_sceneResolvedServerTick),
                  static_cast<int>(instance.entityIndex),
                  instance.modelPath.c_str(),
                  request.blendMode == tf2::native::AnimationBlendMode::PoseGrid
                    ? "posegrid" : "legacy",
                  ledgerState.c_str(),
                  eyePitch,
                  drawnPitch,
                  drawYaw,
                  static_cast<double>(request.cycle),
                  sampled.frame,
                  sampled.localFrame,
                  static_cast<double>(request.pose.moveX),
                  static_cast<double>(request.pose.moveY),
                  static_cast<double>(request.pose.aimYaw),
                  static_cast<double>(request.pose.aimPitch),
                  static_cast<double>(blendReading.aim),
                  pelvisX, pelvisY, pelvisZ,
                  pelvisMatrices.size(),
                  static_cast<double>(instance.transform.origin[0]),
                  static_cast<double>(instance.transform.origin[1]),
                  static_cast<double>(instance.transform.origin[2]));
                            }
              {
                static const bool poseCheckBones =
                  std::getenv("TF2_NATIVE_POSECHECK2") != nullptr;
                if (poseCheckBones
                    && instance.modelPath.find("/player/") != std::string::npos
                    && !sampled.boneModelMatrices.empty()) {
                  const auto& bm = sampled.boneModelMatrices;
                  double lo[3] = {1e30, 1e30, 1e30};
                  double hi[3] = {-1e30, -1e30, -1e30};
                  for (const auto& m : bm) {
                    for (int axis = 0; axis < 3; ++axis) {
                      const double v = static_cast<double>(m[3 + axis * 4]);
                      if (v < lo[axis]) lo[axis] = v;
                      if (v > hi[axis]) hi[axis] = v;
                    }
                  }
                  auto boneAt = [&](std::size_t idx) {
                    if (idx >= bm.size()) return std::array<double, 3>{0.0, 0.0, 0.0};
                    return std::array<double, 3>{static_cast<double>(bm[idx][3]),
                                                 static_cast<double>(bm[idx][7]),
                                                 static_cast<double>(bm[idx][11])};
                  };
                  // G-8: a fixed matrix slot is not a bone. demo.mdl's slot 6 is
                  // bip_upperArm_L (its head is 16) while soldier.mdl happens to
                  // have the head at 6, so the old slot read passed one model and
                  // lied about the other. Resolve by name; keep the old slot only
                  // as a fallback so a model missing the name still prints a row,
                  // and let bonesByName expose that a fallback happened.
                  int bonesByName = 0;
                  auto namedBone = [&](const char* name, std::size_t legacy) {
                    const int idx = tf2::native::pose_upright_detail::renderBone(*binding, name);
                    if (idx >= 0) { ++bonesByName; return static_cast<std::size_t>(idx); }
                    return legacy;
                  };
                  const auto headPos = boneAt(namedBone("bip_head", 6));
                  const auto neckPos = boneAt(namedBone("bip_neck", 5));
                  const auto hipLPos = boneAt(namedBone("bip_hip_L", 13));
                  const int leftFoot = tf2::native::pose_upright_detail::renderBone(*binding, "bip_foot_L");
                  const int rightFoot = tf2::native::pose_upright_detail::renderBone(*binding, "bip_foot_R");
                  if (leftFoot >= 0 && rightFoot >= 0) {
                    const auto left = boneAt(static_cast<std::size_t>(leftFoot));
                    const auto right = boneAt(static_cast<std::size_t>(rightFoot));
                    traceFmt("anim: gait-feet ent=%d left=(%.3f,%.3f,%.3f) right=(%.3f,%.3f,%.3f)",
                      instance.entityIndex, left[0], left[1], left[2], right[0], right[1], right[2]);
                  }
                  const auto handLPos = boneAt(namedBone("bip_hand_L", 19));
                  const auto handRPos = boneAt(namedBone("bip_hand_R", 20));
                  traceFmt("anim: posebones tick=%d sceneTick=%d serverTick=%d ent=%d model=%s mode=%s bones=%zu bonesByName=%d bbox=(%.3f,%.3f,%.3f)..(%.3f,%.3f,%.3f) head=(%.3f,%.3f,%.3f) neck=(%.3f,%.3f,%.3f) hipL=(%.3f,%.3f,%.3f) handL=(%.3f,%.3f,%.3f) handR=(%.3f,%.3f,%.3f)",
                    static_cast<int>(resolvedSceneTick),
                    static_cast<int>(resolvedSceneTick),
                    static_cast<int>(g_sceneResolvedServerTick),
                    static_cast<int>(instance.entityIndex),
                    instance.modelPath.c_str(),
                    request.blendMode == tf2::native::AnimationBlendMode::PoseGrid
                      ? "posegrid" : "legacy",
                    bm.size(),
                    bonesByName,
                    lo[0], lo[1], lo[2], hi[0], hi[1], hi[2],
                    headPos[0], headPos[1], headPos[2],
                    neckPos[0], neckPos[1], neckPos[2],
                    hipLPos[0], hipLPos[1], hipLPos[2],
                    handLPos[0], handLPos[1], handLPos[2],
                    handRPos[0], handRPos[1], handRPos[2]);
                }
              }
              // F-group wiring (t108 pose gate): the drawn body's upright reading.
              // Under the same env-gated switch as `anim: posecheck` (taken as a
              // static, so a default run is byte-for-byte unchanged). The matrix
              // is built by the renderer's own recipe
              // (native/src/native_renderer_entity.cpp:585-590) from THIS
              // instance's real placement -- origin/angles/hasAngles and its own
              // sourceModelSpace flag -- against the world the renderer normalizes
              // with, so a mutation on either side moves this reading.
              {
                static const bool uprightTrace = poseCheckTrace
                  || std::getenv("TF2_NATIVE_POSECHECK2") != nullptr;
                if (uprightTrace) {
                  tf2::native::EntityModelWorldMap uprightWorld;
                  uprightWorld.centerX = renderer.worldCenterX();
                  uprightWorld.centerY = renderer.worldCenterY();
                  uprightWorld.minZ = renderer.worldMinZ();
                  uprightWorld.horizontalScale = renderer.worldHorizontalScale();
                  uprightWorld.zScale = renderer.worldHorizontalScale();
                  tf2::native::EntityModelInstanceRows uprightRows;
                  // The ruler asks the product which rule this frame is drawn
                  // by: entityDrawSkipsPermutation is the same function the
                  // renderer calls, so a tree without the skinned term builds
                  // Y-up rows and says so, and an A1b tree builds the pure
                  // placement. Never hard-code either answer here -- a ruler
                  // that assumes the new rule reads the old product as fallen,
                  // and one that assumes the old rule cancels the product's own
                  // compensation and reads the old product as standing.
                  // G-2: one predicate, shared with the renderer. The skinned
                  // term is true only when the pose actually reaches the screen:
                  // the bind-pose mutation withholds the skin matrices, so that
                  // frame is drawn through the bind path and keeps the
                  // permutation -- the ruler must build what was drawn.
                  const bool uprightSkinnedDraw = !sampled.bindPose
                    && !sampled.skinMatrices.empty() && !entityBindPoseMutation;
                  const bool uprightRowsBuilt = tf2::native::buildEntityModelInstanceRows(
                    draw.origin, draw.angles, draw.hasAngles, uprightWorld, uprightRows,
                    tf2::native::entityDrawSkipsPermutation(
                      draw.sourceModelSpace, uprightSkinnedDraw));
                  // G-2: the hash of the rows this reading was taken from is
                  // printed here and compared with the renderer's uploaded hash
                  // after the draw. The mutation flips one bit on purpose so the
                  // comparison itself can be proved to catch drift.
                  std::uint32_t uprightRowsHash = 0u;
                  if (uprightRowsBuilt) {
                    uprightRowsHash = tf2::native::hashEntityModelInstanceRows(uprightRows);
                    if (std::getenv("TF2_NATIVE_ROWSHASH_MUTATION") != nullptr) {
                      uprightRowsHash ^= 1u;
                    }
                  }
                  draw.traceRowsHash = uprightRowsHash;
                  // A1d: the silhouette's expectation, built from the SAME
                  // placement through the overlay's own rule. The overlay joins
                  // each silhouette to its draw by entity index and copies that
                  // draw's skinning decision (main.cpp:17164-17166), so a
                  // silhouette is skinned exactly when the body is and drops the
                  // Y-up permutation with it. An earlier version of this block
                  // assumed the silhouette always keeps the permutation (that it
                  // is drawn unskinned); the join happens before the buffers are
                  // built, so that premise was false and the expectation then
                  // measured rows the pass never uploaded. The skinned term below
                  // is the draw's own -- uprightSkinnedDraw is the predicate that
                  // sets draw.skinningEnabled -- so both sides ask
                  // entityDrawSkipsPermutation the same question.
                  std::uint32_t uprightOverlayRowsHash = 0u;
                  if (uprightRowsBuilt) {
                    tf2::native::EntityModelInstanceRows overlayRows;
                    if (tf2::native::buildEntityModelInstanceRows(
                          draw.origin, draw.angles, draw.hasAngles, uprightWorld, overlayRows,
                          tf2::native::entityDrawSkipsPermutation(false, uprightSkinnedDraw))) {
                      uprightOverlayRowsHash =
                        tf2::native::hashEntityModelInstanceRows(overlayRows);
                    }
                  }
                  if (uprightRowsHash != 0u) {
                    g_tracedRowsHashes.push_back({
                      static_cast<std::int32_t>(instance.entityIndex), uprightRowsHash,
                      uprightOverlayRowsHash});
                  }
                  // This is the draw's own decision, one line below: when it fires,
                  // the entity is drawn through the mesh's bind matrices and the
                  // animated pose never reaches the screen. The line then says
                  // drawn=bind -- with the frame's real instance matrix still
                  // supplied, so found=1 -- and the gate rejects the reading on
                  // that token alone (pose-invariant-check.sh, "drawn-with-bind-
                  // matrices"), which is what the negative control greps for.
                  const bool uprightDrawnWithBind = !sampled.bindPose
                    && !sampled.skinMatrices.empty() && entityBindPoseMutation;
                  // Always hand over the matrix this frame is actually drawn
                  // with. The bind-pose mutation withholds the *skin* matrices;
                  // it does not move the instance. Passing nullptr here made the
                  // negative control fail on bones-missing:model-to-world instead
                  // of on drawn-with-bind-matrices -- i.e. it blamed the ruler
                  // for the very switch the control exists to test.
                  const tf2::native::PoseUprightReading upright =
                    tf2::native::measurePoseUpright(*binding,
                      sampled.boneModelMatrices,
                      uprightRowsBuilt ? uprightRows.positionRows : nullptr);
                  traceFmt("anim: upright tick=%d ent=%d model=%s mode=%s state=%s drawn=%s found=%d missing=%s ordered=%d upDot=%.4f height=%.4f legs=%d legDev=%.4f nonFinite=%zu rowsHash=%08x",
                    static_cast<int>(resolvedSceneTick),
                    static_cast<int>(instance.entityIndex),
                    instance.modelPath.c_str(),
                    request.blendMode == tf2::native::AnimationBlendMode::PoseGrid
                      ? "posegrid" : "legacy",
                    ledgerState == "moving" ? "moving" : "idle",
                    uprightDrawnWithBind ? "bind" : "skin",
                    upright.found ? 1 : 0,
                    upright.missing.c_str(),
                    upright.ordered ? 1 : 0,
                    static_cast<double>(upright.upDot),
                    static_cast<double>(upright.heightRatio),
                    upright.legsFound ? 1 : 0,
                    static_cast<double>(upright.legDevDeg),
                    upright.nonFinite,
                    static_cast<unsigned>(uprightRowsHash));
                }
              }
              if (!sampled.bindPose && !sampled.skinMatrices.empty()
                  && entityBindPoseMutation) {
                // The pose is still sampled so the instance is otherwise identical;
                // only the matrices are withheld. Nothing is appended to
                // entityBoneMatrices, so no other instance's offset moves.
                ++entityBindPoseMutationInstances;
                notePiecesWithoutOwnerPose();
              } else if (!sampled.bindPose && !sampled.skinMatrices.empty()) {
                draw.skinningEnabled = true;
                draw.boneOffset = static_cast<std::uint32_t>(entityBoneMatrices.size());
                draw.boneCount = static_cast<std::uint32_t>(sampled.skinMatrices.size());
                if (sampled.skinBones != sampled.validBones
                    || sampled.skinBones != sampled.skinMatrices.size()) {
                  ++animationStats.boneCountMismatches;
                }
                entityBoneMatrices.insert(entityBoneMatrices.end(),
                  sampled.skinMatrices.begin(), sampled.skinMatrices.end());
                ++animationStats.instancesSkinned;
                animationStats.lastSequence = request.sequence;
                animationStats.lastFrame = sampled.frame;
                animationStats.lastFrameCount = sampled.frameCount;
                animationStats.lastStatus = tf2::native::animationInputStatusName(sampled.status);
                animationStats.lastModel = instance.modelPath;
                animationStats.lastReason = sampled.sequenceLabel;
                ledgerSeq = request.sequence;
                // T61.1: label= is the chosen clip (what anim: pick published) and
                // only falls back to the sampler's layer name when the drive block
                // did not choose one.
                ledgerLabel = ledgerPickedLabel.empty() || ledgerPickedLabel == "-"
                  ? sampled.sequenceLabel : ledgerPickedLabel;
                // Two readings that fail independently, kept apart on purpose:
                //   * the frame cursor advancing per tick (advances / target)
                //   * the uploaded pose actually changing (poseChanges / witness)
                // A sequence can advance its cursor through a block whose bone
                // data is one raw pose -- TF2 props do exactly that -- in which
                // case the first is true and the second is false. That is a
                // property of the asset, not of the wiring, and collapsing the
                // two into one number would report a static asset as a wiring
                // failure.
                const auto previous = animationStats.lastFrameByEntity.find(instance.entityIndex);
                const bool frameAdvanced = previous != animationStats.lastFrameByEntity.end()
                  && previous->second != sampled.frame;
                if (frameAdvanced) {
                  ++animationStats.frameAdvances;
                  ++animationStats.changesByEntity[instance.entityIndex];
                }

                std::uint64_t poseHash = 1469598103934665603ull;
                if (tf2::native::main_internal::traceActive()) {
                  for (const auto& matrix : sampled.skinMatrices) {
                    for (const float value : matrix) {
                      std::uint32_t bits = 0;
                      std::memcpy(&bits, &value, sizeof(bits));
                      poseHash = (poseHash ^ bits) * 1099511628211ull;
                    }
                  }
                }
                // D84-1: one digest line per drawn animated instance, only for the
                // frame that the pending one-shot/sequence capture will consume.
                // All inputs are the values this instance actually drew: ent/model,
                // the sequence and cycle submitted to the sampler, the blend layer
                // reading, and the uploaded bone matrices' bit-pattern hash.
                if (traceInstanceDigest && captureArmed && captureTick >= 0
                    && g_playback.tick >= captureTick) {
                  tf2::native::InstanceDigestInput digestInput;
                  digestInput.entityIndex = static_cast<int>(instance.entityIndex);
                  digestInput.modelPath = instance.modelPath;
                  digestInput.sequence = request.sequence;
                  digestInput.cycle = request.cycle;
                  char poseParams[256] = {};
                  std::snprintf(poseParams, sizeof(poseParams),
                    "seq=%d/%d/%d/%d w=%.9f/%.9f/%.9f/%.9f cycle=%.9f",
                    blendReading.seqIdle, blendReading.seqWalk, blendReading.seqRun,
                    blendReading.seqAim, static_cast<double>(blendReading.idle),
                    static_cast<double>(blendReading.walk),
                    static_cast<double>(blendReading.run),
                    static_cast<double>(blendReading.aim),
                    static_cast<double>(request.cycle));
                  digestInput.poseParams = poseParams;
                  digestInput.bonesHash = tf2::native::boneMatricesHash(sampled.skinMatrices);
                  const std::string digestHex = tf2::native::instanceDigestHex(digestInput);
                  traceFmt("%s", tf2::native::formatInstanceDigestLine(digestInput, digestHex).c_str());
                }
                const auto previousPose = animationStats.poseHashByEntity.find(instance.entityIndex);
                const bool poseChanged = previousPose != animationStats.poseHashByEntity.end()
                  && previousPose->second != poseHash;
                animationStats.poseHashByEntity[instance.entityIndex] = poseHash;
                // T105-n17: one per-body reading of what the sampler returned for
                // the cycle the clock asked for, next to the hash of the pose it
                // uploaded. The "anim: ent=" line says the cursor moved; this
                // line says what frame that cursor landed on and whether the
                // uploaded skin matrices actually changed because of it. Capped
                // like the other per-frame lines, so it covers the first eight
                // bodies of each update.
                // Only bodies the animation clock drives, so the cap below is
                // spent on players instead of the first eight world props.
                const bool clockDrivenBody =
                  playerAnimationRuntimes.find(instance.entityIndex) != playerAnimationRuntimes.end();
                if (clockDrivenBody && frameTraceLines < 8) {
                  ++frameTraceLines;
                  traceFmt("anim: frame tick=%d ent=%d model=%s seq=%d frame=%d/%d localFrame=%d sectionFrames=%d cycle=%.6f frameAdvanced=%d poseChanged=%d poseHash=%016llx",
                    static_cast<int>(resolvedSceneTick),
                    static_cast<int>(instance.entityIndex),
                    instance.modelPath.c_str(),
                    request.sequence,
                    sampled.frame, sampled.frameCount,
                    sampled.localFrame, sampled.sectionFrames,
                    static_cast<double>(request.cycle),
                    frameAdvanced ? 1 : 0,
                    poseChanged ? 1 : 0,
                    static_cast<unsigned long long>(poseHash));
                }
                if (poseChanged) {
                  ++animationStats.poseChanges;
                  // The witness is the entity whose uploaded pose has been
                  // caught changing most often: the one the picture visibly
                  // moves for.
                  const int changes = ++animationStats.poseChangesByEntity[instance.entityIndex];
                  if (changes > static_cast<int>(animationStats.witnessChanges)) {
                    animationStats.witnessChanges = static_cast<std::size_t>(changes);
                    animationStats.witnessEntity = instance.entityIndex;
                    animationStats.witnessModel = instance.modelPath;
                    animationStats.witnessSequence = request.sequence;
                    animationStats.witnessFrameCount = sampled.frameCount;
                    animationStats.witnessPoseChanges = static_cast<std::size_t>(changes);
                  }
                }
                if (instance.entityIndex == animationStats.witnessEntity) {
                  animationStats.witnessFrame = sampled.frame;
                  animationStats.witnessLocalFrame = sampled.localFrame;
                  animationStats.witnessSectionFrames = sampled.sectionFrames;
                  ++animationStats.witnessObservations;
                }
                // The plan's target class: weapons, projectiles, wearables. The
                // paths are the ones the demo and the item schema actually use;
                // a model that matches none of them still counts in frameAdvances
                // and poseChanges, it just is not allowed to be the witness.
                const bool targetClass = instance.modelPath.find("models/weapons/") != std::string::npos
                  || instance.modelPath.find("models/workshop/weapons/") != std::string::npos
                  || instance.modelPath.find("models/player/items/") != std::string::npos
                  || instance.modelPath.find("models/workshop/player/items/") != std::string::npos;
                if (targetClass && poseChanged) ++animationStats.targetPoseChanges;
                if (targetClass) ++animationStats.targetClassInstances;
                if (targetClass && frameAdvanced) {
                  ++animationStats.targetAdvances;
                  const int changes = animationStats.changesByEntity[instance.entityIndex];
                  if (changes > static_cast<int>(animationStats.targetWitnessChanges)) {
                    animationStats.targetWitnessChanges = static_cast<std::size_t>(changes);
                    animationStats.targetWitnessEntity = instance.entityIndex;
                    animationStats.targetWitnessModel = instance.modelPath;
                    animationStats.targetWitnessSequence = request.sequence;
                    animationStats.targetWitnessFrameCount = sampled.frameCount;
                  }
                }
                if (targetClass && instance.entityIndex == animationStats.targetWitnessEntity) {
                  animationStats.targetWitnessFrame = sampled.frame;
                  animationStats.targetWitnessLocalFrame = sampled.localFrame;
                  animationStats.targetWitnessSectionFrames = sampled.sectionFrames;
                  ++animationStats.targetWitnessObservations;
                }
                animationStats.lastFrameByEntity[instance.entityIndex] = sampled.frame;
                // -------------------------------------------- task-41 cosmetics
                // A cosmetic rides its owner's SKELETON: for every bone of the
                // wearable model, the owner's frame for the bone of the SAME NAME
                // replaces the wearable's own. No origin, no angles, no guessed
                // bone -- measured origin/angles on every wearable instance of this
                // recording is 0,0,0, so there is no other placement to fall back
                // to, and placing by them would stand the hat on the map origin.
                if (tf2::native::main_internal::g_cliCosmetics) {
                  const auto ownedCosmetics =
                    cosmeticsByOwner.find(static_cast<std::int32_t>(instance.entityIndex));
                  if (ownedCosmetics != cosmeticsByOwner.end()) {
                    const auto ownerBoneNames = entityBoneNamesByCacheKey.find(cacheKey);
                    for (const CosmeticDraw& cosmetic : ownedCosmetics->second) {
                      const auto wearableBindings =
                        entityWearableBindingsByCacheKey.find(cosmetic.cacheKey);
                      if (wearableBindings == entityWearableBindingsByCacheKey.end()
                          || ownerBoneNames == entityBoneNamesByCacheKey.end()) {
                        // The mesh resolved but its rig table did not: a piece with
                        // no bones to place is not drawn. Counted, never guessed.
                        ++cosmeticPoseUnavailable;
                        continue;
                      }
                      const tf2::native::WearableBoneMerge merge =
                        tf2::native::buildWearableBoneMatrices(
                          wearableBindings->second, ownerBoneNames->second,
                          sampled.boneModelMatrices);
                      if (!merge.ownerPoseAvailable || merge.matrices.empty() || merge.mergedBones == 0
                          || (merge.bindPoseBones > 0 && merge.bindPoseBones >= merge.mergedBones)) {
                        // The owner has no usable pose this frame, or orphan/unmatched root bones
                        // would strand the wearable at (0,0,0) between the player's feet.
                        ++cosmeticPoseUnavailable;
                        continue;
                      }
                      cosmeticBonesMerged += merge.mergedBones;
                      cosmeticBonesBindPose += merge.bindPoseBones;
                      cosmeticBonesInvalid += merge.invalidBones;
                      tf2::native::EntityModelDrawInstance cosmeticDraw;
                      cosmeticDraw.cacheKey = cosmetic.cacheKey;
                      cosmeticDraw.entityIndex = cosmetic.wearableEntityIndex;
                      // The instance transform is the BODY's: the merged bone table
                      // is already in the body's model space, and the instance rows
                      // then place that model in the world exactly as they place the
                      // body it belongs to.
                      cosmeticDraw.origin[0] = instance.transform.origin[0];
                      cosmeticDraw.origin[1] = instance.transform.origin[1];
                      cosmeticDraw.origin[2] = instance.transform.origin[2];
                      cosmeticDraw.hasAngles = instance.transform.hasAngles;
                      // A1d: the piece rides the body's drawn placement through
                      // the same function the body used, not through a copy of
                      // whatever array happened to be in scope.
                      float cosmeticAngles[3];
                      tf2::native::playerBodyDrawAngles(
                        player, instance.transform.angles, cosmeticAngles);
                      if (tf2::native::main_internal::g_cliFootOrientation) {
                        const auto footIt = playerAnimationRuntimes.find(
                          static_cast<std::int32_t>(instance.entityIndex));
                        if (footIt != playerAnimationRuntimes.end()
                            && footIt->second.footYaw.initialized) {
                          cosmeticAngles[1] = footIt->second.footYaw.currentFeetYaw;
                        }
                      }
                      cosmeticDraw.angles[0] = cosmeticAngles[0];
                      cosmeticDraw.angles[1] = cosmeticAngles[1];
                      cosmeticDraw.angles[2] = cosmeticAngles[2];
                      // The world pass's colour rule, unchanged: a mesh with painted
                      // slots already carries its colour in the paint family, so
                      // tinting it again would double-paint the piece.
                      std::uint32_t cosmeticPainted = 0u;
                      const auto paintedForKey =
                        entityPaintedSlotCountByKey.find(cosmetic.cacheKey);
                      if (paintedForKey != entityPaintedSlotCountByKey.end()) {
                        cosmeticPainted = paintedForKey->second;
                      }
                      if (cosmeticPainted > 0u) {
                        cosmeticDraw.color[0] = 1.0f; cosmeticDraw.color[1] = 1.0f;
                        cosmeticDraw.color[2] = 1.0f; cosmeticDraw.color[3] = 1.0f;
                      } else {
                        cosmeticDraw.color[0] = draw.color[0];
                        cosmeticDraw.color[1] = draw.color[1];
                        cosmeticDraw.color[2] = draw.color[2];
                        cosmeticDraw.color[3] = draw.color[3];
                      }
                      // The piece keeps its OWN paint table, clamped by the same rule
                      // the body and the held weapon use: asking for a family the
                      // model does not have is what left instances atlas-painted.
                      const std::uint32_t desiredCosSkin = (cosmetic.skin > 0)
                        ? static_cast<std::uint32_t>(cosmetic.skin) : requestedSkinFamily;
                      cosmeticDraw.skinFamily = tf2::native::effectiveSkinFamily(
                        cosmetic.familyCount, desiredCosSkin);
                      cosmeticDraw.body = cosmetic.body;
                      cosmeticDraw.skinningEnabled = true;
                      cosmeticDraw.boneOffset =
                        static_cast<std::uint32_t>(entityBoneMatrices.size());
                      cosmeticDraw.boneCount =
                        static_cast<std::uint32_t>(merge.matrices.size());
                      entityBoneMatrices.insert(entityBoneMatrices.end(),
                        merge.matrices.begin(), merge.matrices.end());
                      char cosmeticLine[384];
                      std::snprintf(cosmeticLine, sizeof(cosmeticLine),
                        "%s|owner=%d|wear=%d|%s|bones=%zu|merged=%zu|bind=%zu|invalid=%zu",
                        instance.className.c_str(), static_cast<int>(instance.entityIndex),
                        static_cast<int>(cosmetic.wearableEntityIndex),
                        cosmetic.modelPath.c_str(), merge.bones, merge.mergedBones,
                        merge.bindPoseBones, merge.invalidBones);
                      if (cosmeticSignatures.insert(cosmeticLine).second) {
                        // One line per (class, owner entity, wearable entity, model):
                        // the reading a reviewer uses to check that a piece landed on
                        // the body it belongs to, and how much of it the owner's pose
                        // actually drove rather than leaving it in its authored frame.
                        traceFmt("cosmetic: class=%s owner=%d wearable=%d model=%s "
                          "bones=%zu merged=%zu bindPose=%zu invalid=%zu reason=%s "
                          "family=%u skinned=1",
                          instance.className.c_str(), static_cast<int>(instance.entityIndex),
                          static_cast<int>(cosmetic.wearableEntityIndex),
                          cosmetic.modelPath.c_str(), merge.bones, merge.mergedBones,
                          merge.bindPoseBones, merge.invalidBones, merge.reason,
                          static_cast<unsigned>(cosmeticDraw.skinFamily));
                      }
                      cosmeticDraws.push_back(std::move(cosmeticDraw));
                    }
                  }
                }
                // T83: L = boneFrame(holdBone) * holdLocal, in model space. The
                // bone frame is the model-space matrix the pose pass just produced
                // (bone-local -> model at THIS tick), so composing it with the rig's
                // own attachment local is Source's ConcatTransforms(pBoneToWorld[bone],
                // att->local) with the same operand order. The renderer then puts the
                // body's own origin/angles (rows) around that local, which is exactly
                // how every other instance in the frame is placed.
                if (attachWanted) {
                  const auto held = heldByPlayer.find(static_cast<std::int32_t>(instance.entityIndex));
                  if (held != heldByPlayer.end()
                      && held->second.holdBone >= 0
                      && static_cast<std::size_t>(held->second.holdBone) < sampled.boneModelMatrices.size()) {
                    const auto holdMatrix = tf2::native::multiplyTransforms(
                      sampled.boneModelMatrices[static_cast<std::size_t>(held->second.holdBone)],
                      held->second.holdLocal);
                    attachDraw.cacheKey = held->second.weaponCacheKey;
                    attachDraw.entityIndex =
                      static_cast<std::int32_t>(held->second.lookup.weaponEntityIndex);
                    attachDraw.origin[0] = instance.transform.origin[0];
                    attachDraw.origin[1] = instance.transform.origin[1];
                    attachDraw.origin[2] = instance.transform.origin[2];
                    attachDraw.hasAngles = instance.transform.hasAngles;
                    // A1d: the held weapon is placed by the body's own rows, so
                    // it asks the same function the body asked instead of reusing
                    // an array by scope. A prop's real angles and a player's
                    // yaw-only placement both go through one rule.
                    float attachAngles[3];
                    tf2::native::playerBodyDrawAngles(
                      player, instance.transform.angles, attachAngles);
                    if (tf2::native::main_internal::g_cliFootOrientation) {
                      const auto footIt = playerAnimationRuntimes.find(
                        static_cast<std::int32_t>(instance.entityIndex));
                      if (footIt != playerAnimationRuntimes.end()
                          && footIt->second.footYaw.initialized) {
                        attachAngles[1] = footIt->second.footYaw.currentFeetYaw;
                      }
                    }
                    attachDraw.angles[0] = attachAngles[0];
                    attachDraw.angles[1] = attachAngles[1];
                    attachDraw.angles[2] = attachAngles[2];
                    // T105/task-37 Half B: the held weapon is lit by the leaf the
                    // HAND is in, read from the body's origin, not by a leaf
                    // lookup of its own -- the weapon's placed position is the
                    // body origin plus a bone-relative offset, and resolving that
                    // would need the pose composed here for a cube that is
                    // almost always the body's own. The body already resolved
                    // exactly this point above.
                    attachDraw.leafCubeAbsence = draw.leafCubeAbsence;
                    attachDraw.hasLeafCube = draw.hasLeafCube;
                    attachDraw.daSunVisible = draw.daSunVisible;
                    attachDraw.leafCubeIndex = draw.leafCubeIndex;
                    // The point travels with the cube: the weapon is lit where
                    // the body stands, and a reader comparing the two trace
                    // lines has to see the same coordinates or the "inherited"
                    // claim is just an assertion.
                    attachDraw.leafCubePoint[0] = draw.leafCubePoint[0];
                    attachDraw.leafCubePoint[1] = draw.leafCubePoint[1];
                    attachDraw.leafCubePoint[2] = draw.leafCubePoint[2];
                    for (int direction = 0; direction < 6; ++direction) {
                      for (int channel = 0; channel < 3; ++channel) {
                        attachDraw.leafCubeColor[direction][channel] = draw.leafCubeColor[direction][channel];
                      }
                    }
                    attachDraw.color[0] = draw.color[0];
                    attachDraw.color[1] = draw.color[1];
                    attachDraw.color[2] = draw.color[2];
                    attachDraw.color[3] = draw.color[3];
                    // The weapon keeps its OWN paint table (its team skin family),
                    // clamped by the same rule the standalone draw used.
                    std::uint32_t weaponFamilyCount = 0;
                    const auto weaponFamily = entitySkinFamilyCountByKey.find(held->second.weaponCacheKey);
                    if (weaponFamily != entitySkinFamilyCountByKey.end()) weaponFamilyCount = weaponFamily->second;
                    const std::uint32_t effectiveWeaponReqSkin = held->second.weaponSkinOverride >= 0
                      ? static_cast<std::uint32_t>(held->second.weaponSkinOverride) : requestedSkinFamily;
                    attachDraw.skinFamily =
                      tf2::native::effectiveSkinFamily(weaponFamilyCount, effectiveWeaponReqSkin);
                    // No skinning: a held weapon is rigid in the hand. Its own
                    // sequences (idle sway) would need a second binding and are not
                    // part of this feature; the bind pose IS the grip frame.
                    attachDraw.hasLocalMatrix = true;
                    std::copy(holdMatrix.begin(), holdMatrix.end(), attachDraw.localPositionRows);
                    [&] {
                      const bool isMinigun = held->second.lookup.weaponClassName == "CTFMinigun";
                      const bool isFists = held->second.lookup.weaponClassName == "CTFFists";
                      ownerBoneModelMatrices = sampled.boneModelMatrices;
                      const auto weaponBones = entityWearableBindingsByCacheKey.find(
                        held->second.weaponCacheKey);
                      const auto ownerNames = entityBoneNamesByCacheKey.find(cacheKey);
                      if (weaponBones == entityWearableBindingsByCacheKey.end()
                          || ownerNames == entityBoneNamesByCacheKey.end()) return;
                      // Bonemerge all c_models held weapons whose bones match the owner skeleton
                      // (including Demoman grenade/sticky launchers, Medigun, Minigun, Fists) so
                      // every weapon bone (weapon_bone, weapon_bone_1/2/L) follows 3P animations.
                      const auto merge = tf2::native::buildWearableBoneMatrices(
                        weaponBones->second, ownerNames->second, sampled.boneModelMatrices);
                      if (!merge.ownerPoseAvailable || merge.bones == 0
                          || (!isFists && merge.mergedBones != merge.bones)
                          || (isFists && merge.mergedBones == 0)) return;
                      auto matrices = merge.matrices;
                      if (isMinigun) {
                        std::size_t barrelBone = weaponBones->second.size();
                        for (std::size_t b = 0; b < weaponBones->second.size(); ++b) {
                          if (weaponBones->second[b].name == "barrel") {
                            barrelBone = b;
                            break;
                          }
                        }
                        if (barrelBone < weaponBones->second.size()) {
                          bool spunUp = false;
                          if (g_gameplayFxReadingValid) {
                            if (const auto* fxP = g_gameplayFxReading.player(instance.entityIndex)) {
                              spunUp = fxP->minigunWindup
                                || (fxP->hasCond && (fxP->cond[0] & (1u << tf2::native::kFxCondAiming)) != 0);
                            }
                          }
                          const int wEnt = held->second.lookup.weaponEntityIndex;
                          if (!spunUp && wEnt >= 0 && static_cast<std::size_t>(wEnt) < currentEntityStates.size()) {
                            if (const auto* ws = tf2::native::findPropertyCandidate(
                                  currentEntityStates[static_cast<std::size_t>(wEnt)], "m_iWeaponState")) {
                              if (ws->type == tf2::native::SendPropType::Int && ws->intValue >= 1 && ws->intValue <= 4) {
                                spunUp = true;
                              }
                            }
                          }
                          auto& animRt = playerAnimationRuntimes[instance.entityIndex];
                          const float tRate = static_cast<float>((std::max)(1.0, g_playback.tickRate));
                          const float dt = animRt.minigunLastTick >= 0 && resolvedSceneTick >= animRt.minigunLastTick
                            ? std::clamp(static_cast<float>(resolvedSceneTick - animRt.minigunLastTick) / tRate, 0.0f, 0.25f)
                            : 0.0f;
                          animRt.minigunLastTick = resolvedSceneTick;
                          constexpr float kMaxBarrelRadPerSec = 14.0f;
                          if (spunUp) {
                            animRt.minigunBarrelSpeedRadPerSec = (std::min)(
                              kMaxBarrelRadPerSec, animRt.minigunBarrelSpeedRadPerSec + 20.0f * dt);
                          } else {
                            animRt.minigunBarrelSpeedRadPerSec = (std::max)(
                              0.0f, animRt.minigunBarrelSpeedRadPerSec - 24.0f * dt);
                          }
                          animRt.minigunBarrelAngleRad += animRt.minigunBarrelSpeedRadPerSec * dt;
                          if (animRt.minigunBarrelAngleRad > 62.831853f) {
                            animRt.minigunBarrelAngleRad = std::fmod(animRt.minigunBarrelAngleRad, 6.2831853f);
                          }
                          tf2::native::GrenadeBarrelApplyReport barrelReport;
                          tf2::native::applyGrenadeBarrelRotation(
                            matrices, weaponBones->second, barrelBone,
                            animRt.minigunBarrelAngleRad, barrelReport);
                        }
                      }
                      attachDraw.hasLocalMatrix = false;
                      attachDraw.skinningEnabled = true;
                      attachDraw.boneOffset = static_cast<std::uint32_t>(entityBoneMatrices.size());
                      attachDraw.boneCount = static_cast<std::uint32_t>(matrices.size());
                      entityBoneMatrices.insert(entityBoneMatrices.end(),
                        matrices.begin(), matrices.end());
                    }();
                    // T108/A1b: the hold matrix is a BONE frame composed with the
                    // body's own pose, so it lives in the same model space the
                    // skin matrices land in -- Source Z-up, with the animated root
                    // now kept. The weapon's raw mesh positions are not permuted
                    // here: holdLocal already carries the weapon's own bind frame
                    // into the hand's bone space (T83), exactly like poseToBone
                    // does for the body. Applying the historical Y-up permutation
                    // to these rows would rotate the weapon a second time and it
                    // would leave the hand; the body's rows are placement-only for
                    // the same reason, so the weapon stays in that frame.
                    attachDraw.sourceModelSpace = true;
                    attachReady = true;
                    if (traceActive()) {
                    char attachLine[384];
                    const auto& boneFrame =
                      sampled.boneModelMatrices[static_cast<std::size_t>(held->second.holdBone)];
                    std::snprintf(attachLine, sizeof(attachLine),
                      "%s|%s|bone=%d|weapon=%s|boneAt=%.1f,%.1f,%.1f|holdAt=%.1f,%.1f,%.1f",
                      instance.className.c_str(),
                      held->second.holdSource.c_str(), static_cast<int>(held->second.holdBone),
                      held->second.lookup.worldModelPath.c_str(),
                      static_cast<double>(boneFrame[3]), static_cast<double>(boneFrame[7]),
                      static_cast<double>(boneFrame[11]),
                      static_cast<double>(holdMatrix[3]), static_cast<double>(holdMatrix[7]),
                      static_cast<double>(holdMatrix[11]));
                    if (attachSignatures.insert(attachLine).second) {
                      // One line per (class, hold source, bone, weapon) actually
                      // placed: the reading a reviewer uses to check that each class
                      // got a WEAPON and not an arbitrary bone.
                      // The tick pair is the instant this signature was first
                      // placed, not a per-tick sample: the line is deduplicated
                      // per (class, source, bone, weapon). It is here so a
                      // reader can tell how far the snapshot behind an
                      // attachment reading lags the scene clock.
                      traceFmt("weaponAttach: class=%s ent=%d sceneTick=%d serverTick=%d source=%s bone=%d body=%s "
                        "weaponEnt=%d weaponClass=%s weapon=%s worldIndex=%d family=%u "
                        "boneAt=%.1f,%.1f,%.1f holdAt=%.1f,%.1f,%.1f",
                        instance.className.c_str(), static_cast<int>(instance.entityIndex),
                        static_cast<int>(resolvedSceneTick),
                        static_cast<int>(g_sceneResolvedServerTick),
                        held->second.holdSource.c_str(), static_cast<int>(held->second.holdBone),
                        instance.modelPath.c_str(), attachDraw.entityIndex,
                        held->second.lookup.weaponClassName.c_str(),
                        held->second.lookup.worldModelPath.c_str(),
                        static_cast<int>(held->second.lookup.worldModelIndex),
                        static_cast<unsigned>(attachDraw.skinFamily),
                        static_cast<double>(boneFrame[3]), static_cast<double>(boneFrame[7]),
                        static_cast<double>(boneFrame[11]),
                        static_cast<double>(holdMatrix[3]), static_cast<double>(holdMatrix[7]),
                        static_cast<double>(holdMatrix[11]));
                    }
                    }
                  }
                }
              } else {
                ++animationStats.instancesBindPose;
                // A bind-pose body is drawn but has no bone table: its pieces are
                // dropped AND counted, never placed at the entity origin.
                notePiecesWithoutOwnerPose();
                animationStats.lastStatus = tf2::native::animationInputStatusName(sampled.status);
                animationStats.lastReason = sampled.reason;
                animationStats.lastModel = instance.modelPath;
                ledgerSeq = request.sequence;
                // T61.1: no sampled sequence means no clip, and the ledger's label=
                // is read as a clip name by the gate. sampled.reason is a diagnostic
                // sentence ("sequence 26 is past the model's 1 sequences"), so it
                // stays on lastReason and the label says there is none.
                ledgerLabel = "-";
              }
            } else {
              ++animationStats.instancesBindPose;
              // No animation binding for this model: the body is still drawn, in
              // bind pose. Its pieces have no frame to ride and are dropped AND
              // counted, never placed at the entity origin.
              notePiecesWithoutOwnerPose();
              animationStats.lastStatus = tf2::native::animationInputStatusName(animStatus);
              animationStats.lastReason = animReason;
              animationStats.lastModel = instance.modelPath;
              ledgerSeq = request.sequence;
              // T61.1: no binding, no clip; see the bind-pose branch above.
              ledgerLabel = "-";
            }
            if (request.sequence >= 0) ++animationStats.instancesWithAnimationInput;
            // T61.1: the per-entity id. A unique red channel per drawn
            // instance, written where the instance colour is already
            // decided, plus one ledger line so a colour in the frame
            // decodes back to an entity and the sequence it sampled.
            // Only on the frame that is about to be captured: the capture
            // arms on this same iteration and prints its own frame_tick,
            // so the ledger and the picture are the same moment.
            // T62: an instance that carries no id must not be given one here. The
            // populations that do that are already withheld at their push sites;
            // this is the second line of defence at the single place the id colour
            // is written, so a new pusher cannot silently paint white over a body.
            if (worldDebugView == 9 && !draw.mapStaticProp && captureArmed && captureTick >= 0
                && g_playback.tick >= captureTick) {
              const int entityId = static_cast<int>(draws.size()) + 1;
              if (tf2::native::encodeEntityId(entityId, draw.color)) {
                // T62: the team the body was dressed for, the paint family that
                // team selected, and the origin the camera has to be derived
                // from. A pixel test of team paint needs all three on the same
                // line as the id: family is what the draw asked the material
                // atlas for, team is the demo's own m_iTeamNum, and the id is
                // only meaningful for the pixels if it can be located.
                traceFmt("entity: id=%d ent=%d model=%s team=%d family=%d state=%s layer=%s seq=%d label=%s skinned=%d origin=%.1f,%.1f,%.1f frame_tick=%d cycle=%.6f frame=%d/%d localFrame=%d sectionFrames=%d skinBones=%zu validBones=%zu",
                  entityId, static_cast<int>(instance.entityIndex), instance.modelPath.c_str(),
                  instance.transform.hasTeam ? static_cast<int>(instance.transform.team) : -1,
                  static_cast<int>(draw.skinFamily),
                  ledgerState.c_str(), ledgerLayerTag.c_str(), static_cast<int>(ledgerSeq), ledgerLabel.c_str(),
                  draw.skinningEnabled ? 1 : 0,
                  instance.transform.origin[0], instance.transform.origin[1],
                  instance.transform.origin[2], static_cast<int>(g_playback.tick),
                  static_cast<double>(ledgerCycle), ledgerFrame, ledgerFrameCount,
                  ledgerLocalFrame, ledgerSectionFrames, ledgerSkinBones, ledgerValidBones);
              } else {
                // More bodies than one red byte can name. Refusing is the only
                // honest option: clamping would paint two bodies the same colour
                // and the reader would decode one entity's pixels as the other's,
                // which is a reading that looks like a pass.
                entityIdOverflow = true;
                traceFmt("entity: overflow id=%d max=%d ent=%d model=%s draws=%zu",
                  entityId, tf2::native::kEntityIdMax,
                  static_cast<int>(instance.entityIndex), instance.modelPath.c_str(),
                  draws.size());
              }
            }
            draws.push_back(draw);
            // T83: the weapon rides after its body. Counted, never silent: a held
            // weapon that could not be placed this frame is a number in the trace,
            // not an empty hand the reviewer has to guess about.
            if (attachReady) {
              if (attachDrawn < attachBudget) {
                // T83: the held weapon needs its OWN colour in the identity view,
                // or it paints itself the body's colour and a pixel test cannot
                // tell "the gun is in the hand" from "the body got wider". The id
                // is taken the same way the ledger takes a body's (draws.size()+1
                // at the moment of the push), and the line carries attach=1 plus
                // the body's entity so a reader can join it to that body.
                if (worldDebugView == 9 && captureArmed && captureTick >= 0
                    && g_playback.tick >= captureTick) {
                  const int attachId = static_cast<int>(draws.size()) + 1;
                  if (tf2::native::encodeEntityId(attachId, attachDraw.color)) {
                    traceFmt("entity: id=%d ent=%d model=%s team=%d family=%d state=attached "
                      "seq=-1 label=weaponAttach skinned=0 origin=%.1f,%.1f,%.1f "
                      "attach=1 heldEnt=%d source=%s bone=%d frame_tick=%d",
                      attachId, attachDraw.entityIndex, attachDraw.cacheKey.c_str(),
                      instance.transform.hasTeam ? static_cast<int>(instance.transform.team) : -1,
                      static_cast<int>(attachDraw.skinFamily),
                      instance.transform.origin[0], instance.transform.origin[1],
                      instance.transform.origin[2],
                      static_cast<int>(instance.entityIndex),
                      heldByPlayer[static_cast<std::int32_t>(instance.entityIndex)].holdSource.c_str(),
                      static_cast<int>(heldByPlayer[static_cast<std::int32_t>(instance.entityIndex)].holdBone),
                      static_cast<int>(g_playback.tick));
                  }
                }
                draws.push_back(attachDraw);
                ++attachDrawn;
                if (const auto heldExtra = heldByPlayer.find(static_cast<std::int32_t>(instance.entityIndex));
                    heldExtra != heldByPlayer.end() && !heldExtra->second.extraCacheKey.empty()) {
                  bool alreadyInCosmetics = false;
                  if (const auto oc = cosmeticsByOwner.find(static_cast<std::int32_t>(instance.entityIndex));
                      oc != cosmeticsByOwner.end()) {
                    for (const auto& c : oc->second) {
                      if (c.cacheKey == heldExtra->second.extraCacheKey) {
                        alreadyInCosmetics = true;
                        break;
                      }
                    }
                  }
                  if (!alreadyInCosmetics) {
                    auto extraDraw = attachDraw;
                    extraDraw.cacheKey = heldExtra->second.extraCacheKey;
                    extraDraw.skinningEnabled = false;
                    extraDraw.boneOffset = 0;
                    extraDraw.boneCount = 0;
                    extraDraw.hasLocalMatrix = true;
                    const auto extraBones = entityWearableBindingsByCacheKey.find(heldExtra->second.extraCacheKey);
                    const auto ownerNames = entityBoneNamesByCacheKey.find(cacheKey);
                    if (extraBones != entityWearableBindingsByCacheKey.end()
                        && ownerNames != entityBoneNamesByCacheKey.end()) {
                      const auto em = tf2::native::buildWearableBoneMatrices(
                        extraBones->second, ownerNames->second, ownerBoneModelMatrices);
                      if (em.ownerPoseAvailable && em.bones > 0 && em.mergedBones == em.bones) {
                        extraDraw.hasLocalMatrix = false;
                        extraDraw.skinningEnabled = true;
                        extraDraw.boneOffset = static_cast<std::uint32_t>(entityBoneMatrices.size());
                        extraDraw.boneCount = static_cast<std::uint32_t>(em.matrices.size());
                        entityBoneMatrices.insert(entityBoneMatrices.end(), em.matrices.begin(), em.matrices.end());
                      }
                    }
                    std::uint32_t extraFamilyCount = 0;
                    const auto ef = entitySkinFamilyCountByKey.find(heldExtra->second.extraCacheKey);
                    if (ef != entitySkinFamilyCountByKey.end()) extraFamilyCount = ef->second;
                    const std::uint32_t extraReqSkin = heldExtra->second.extraSkinOverride >= 0
                      ? static_cast<std::uint32_t>(heldExtra->second.extraSkinOverride) : requestedSkinFamily;
                    extraDraw.skinFamily = tf2::native::effectiveSkinFamily(extraFamilyCount, extraReqSkin);
                    draws.push_back(std::move(extraDraw));
                  }
                }
              } else {
                ++attachOverBudget;
              }
            } else if (attachWanted) {
              ++attachPoseMissing;
            }
            // task-41/A16: the pieces ride AFTER their body and after its weapon,
            // so the body keeps the draw index (and the debug entity id) it had
            // before this feature existed. A piece with no slot left is counted,
            // not dropped quietly -- an unhatted player and a budget refusal look
            // identical in a frame, and only the counter tells them apart.
            //
            // A16: the DRAW ENTRY itself is behind the switch, not just the fill
            // above. With `--cosmetics off` the vector is empty anyway, but a
            // gate that mutates the fill must not leave this loop able to submit
            // a stale piece: the submission is the operation the toggle names.
            if (idPassWithholdsProps) {
              // T62: a painted piece is submitted white (see the colour rule
              // above), and a white piece sits ON its owner's body: in the id view
              // it eats the very mask the frame exists to measure. Counted, not
              // dropped quietly.
              idPassWithheldCosmetics += cosmeticDraws.size();
            }
            if (tf2::native::main_internal::g_cliCosmetics && !idPassWithholdsProps) {
              for (auto& cosmeticDraw : cosmeticDraws) {
                if (cosmeticDrawn < cosmeticBudget) {
                  draws.push_back(std::move(cosmeticDraw));
                  ++cosmeticDrawn;
                } else {
                  ++cosmeticOverBudget;
                }
              }
            }
          } else if (fallbackMarkers.size() < 32) {
            tf2::native::EntityMarker marker;
            marker.position[0] = instance.transform.origin[0];
            marker.position[1] = instance.transform.origin[1];
            marker.position[2] = instance.transform.origin[2];
            marker.color[0] = 0.95f; marker.color[1] = 0.75f; marker.color[2] = 0.15f; marker.color[3] = 0.0f;
            fallbackMarkers.push_back(marker);
          }
        }
        float staticPropEye[3] = {worldVisCameraEye[0], worldVisCameraEye[1], worldVisCameraEye[2]};
        if (g_debugCamera) {
          std::copy(std::begin(g_debugCameraEye), std::end(g_debugCameraEye), staticPropEye);
        } else if (g_cameraMode.mode() == tf2::native::CameraMode::FreeLook && g_workspaceFreeCamera.valid) {
          std::copy(std::begin(g_workspaceFreeCamera.eye), std::end(g_workspaceFreeCamera.eye), staticPropEye);
        } else {
          renderer.cameraEyeMapWorld(staticPropEye[0], staticPropEye[1], staticPropEye[2]);
        }
        const int eyeCluster = tf2::native::BspParser::clusterAt(displayMap,
          staticPropEye[0], staticPropEye[1], staticPropEye[2]);
        lastStaticPropEyeCluster = eyeCluster;
        const bool gatherStaticProps = staticPropBudget > 0 && displayMap.staticPropsAvailable;
        const std::vector<VisibleStaticProp> noStaticProps;
        const int propQueryCluster =
          g_recordingClassification.kind == tf2::native::DemoRecordingKind::Pov ? -1 : eyeCluster;
        const auto& visibleStaticProps = gatherStaticProps
          ? staticPropVisibility.rank(propQueryCluster, staticPropEye) : noStaticProps;
        const auto staticPropPvsRejected = gatherStaticProps
          ? displayMap.staticProps.size() - visibleStaticProps.size() : 0u;
        std::size_t staticPropDrawn = 0;
        std::size_t staticPropMissingMesh = 0;
        std::size_t skyPropsSubmitted = 0;
        const double sm5StaticPropStart = pacingNowMs();
        sm5PlayerAnimMs = sm5StaticPropStart - sm5T3;
        if (cachedStaticPropMapPtr != static_cast<const void*>(&displayMap)
            || cachedStaticPropCount != displayMap.staticProps.size()
            || cachedStaticPropMeshCount != staticPropMeshes.size()
            || cachedStaticPropDaPreset != g_cliLightingPresetDa) {
          cachedStaticPropMapPtr = static_cast<const void*>(&displayMap);
          cachedStaticPropCount = displayMap.staticProps.size();
          cachedStaticPropMeshCount = staticPropMeshes.size();
          cachedStaticPropDaPreset = g_cliLightingPresetDa;
          cachedStaticPropTemplates.assign(displayMap.staticProps.size(), StaticPropTemplate{});
          for (std::size_t idx = 0; idx < displayMap.staticProps.size(); ++idx) {
            const auto& prop = displayMap.staticProps[idx];
            const auto found = staticPropMeshByPath.find(tf2::native::normalizeModelPath(prop.modelPath));
            if (found == staticPropMeshByPath.end()) continue;
            const auto& mesh = staticPropMeshes[found->second];
            auto& tmpl = cachedStaticPropTemplates[idx];
            tmpl.valid = true;
            tmpl.draw.cacheKey = mesh.cacheKey;
            tmpl.draw.mapStaticProp = true;
            tmpl.draw.sourceModelSpace = true;
            tmpl.draw.skinFamily = tf2::native::effectiveSkinFamily(
              std::max(1u, mesh.skinFamilies.skinFamilyCount),
              prop.skin < 0 ? 0u : static_cast<std::uint32_t>(prop.skin));
            tmpl.draw.color[0] = tmpl.draw.color[1] = tmpl.draw.color[2] = tmpl.draw.color[3] = 1.0f;
            tmpl.draw.entityIndex = -1;
            tmpl.draw.hasAngles = true;
            for (int axis = 0; axis < 3; ++axis) {
              tmpl.draw.origin[axis] = prop.origin[axis];
              tmpl.draw.angles[axis] = prop.angles[axis];
            }
            resolveLeafCube(tmpl.draw.origin[0], tmpl.draw.origin[1], tmpl.draw.origin[2], tmpl.draw,
              g_cliLightingPresetDa ? &staticPropLighting[idx] : nullptr);
          }
        }
        const auto submitStaticProp = [&](std::size_t index, bool skybox) {
          if (index >= cachedStaticPropTemplates.size() || !cachedStaticPropTemplates[index].valid) {
            ++staticPropMissingMesh; return;
          }
          if (idPassWithholdsProps) { ++idPassWithheldStaticProps; return; }
          if (staticPropDrawn >= staticPropBudget) return;
          draws.push_back(cachedStaticPropTemplates[index].draw);
          draws.back().skybox = skybox;
          ++staticPropDrawn;
          if (skybox) ++skyPropsSubmitted;
        };
        if (worldDebugView == 0) {
          for (std::size_t index = 0; index < skyboxStaticProps.size(); ++index) {
            if (skyboxStaticProps[index]) submitStaticProp(index, true);
          }
        }
        for (const auto& candidate : visibleStaticProps) {
          if (candidate.index < skyboxStaticProps.size() && skyboxStaticProps[candidate.index]) continue;
          submitStaticProp(candidate.index, false);
        }
        sm5StaticPropMs = pacingNowMs() - sm5StaticPropStart;
        if (!skyboxStaticProps.empty()) traceFmt("sky3d: staticPropsSubmitted=%zu", skyPropsSubmitted);
        traceFmt("scene: staticProps available=%d instances=%zu visible=%zu pvsRejected=%zu drawn=%zu missingMesh=%zu budget=%zu eyeCluster=%d eye=%.1f,%.1f,%.1f",
          displayMap.staticPropsAvailable ? 1 : 0, displayMap.staticProps.size(),
          visibleStaticProps.size(), staticPropPvsRejected, staticPropDrawn,
          staticPropMissingMesh, staticPropBudget,
          eyeCluster,
          staticPropEye[0], staticPropEye[1], staticPropEye[2]);
        {
          // T85 8.3-2: the gate anchor. PASS requires at least one player body to
          // have been checked and ZERO bodies whose drawn model had no provable
          // source; a frame that checks nothing cannot pass silently.
          const bool playerModelAssertPass = playerModelChecked > 0
            && playerModelMismatched == 0 && playerModelUnresolved == 0;
          traceFmt("scene: PLAYER-MODEL-ASSERT=%s tick=%d checked=%zu indexResolved=%zu noIndex=%zu classFallback=%zu mismatched=%zu unresolved=%zu firstMismatch=%s",
            playerModelAssertPass ? "PASS" : "FAIL",
            static_cast<int>(resolvedSceneTick),
            playerModelChecked, playerModelIndexResolved, playerModelNoIndex,
            playerModelClassFallback, playerModelMismatched, playerModelUnresolved,
            playerModelFirstMismatch.empty() ? "-" : playerModelFirstMismatch.c_str());
        }
        if (playerAnimationEnabled) {
          traceFmt("animsum: tick=%d players=%zu moving=%zu idle=%zu advanced=%zu skipped=%zu maxDeltaCycle=%.6f",
            static_cast<int>(resolvedSceneTick), playerAnimEntities, playerAnimMoving,
            playerAnimIdle, playerAnimAdvanced, playerAnimSkipped, playerAnimMaxDelta);
        }
        if (animationDriveStates) {
          // A separate line, not extra fields on animsum: the legacy gate reads
          // animsum as a fixed record, and this switch must not change it.
          traceFmt("animdsum: tick=%d crouch=%zu crouchwalk=%zu flinch=%zu flinchStarts=%zu fallback=%zu",
            static_cast<int>(resolvedSceneTick), playerAnimCrouch, playerAnimCrouchWalk,
            playerAnimFlinch, playerAnimFlinchStarts, playerAnimFallback);
        }
        if (tickPhasePure) {
          // D84-3/B5: the sink's own state -- rows, drops, resets, and the named reason
          // it stopped if it did. Until this line existed the overflow that silently
          // turns every later tick into a tail reading was invisible in the trace.
          // Printed ONCE: the table is built during the load scan and cannot change
          // afterwards, so a per-tick copy of these numbers would bury them.
          static bool tickPhaseSinkReported = false;
          if (!tickPhaseSinkReported) {
            tickPhaseSinkReported = true;
            traceFmt("tickphase-sink: rows=%zu dropped=%zu resets=%zu stopped=%d reason=%s firstTick=%d lastTick=%d packets=%zu walked=%zu skipped=%zu",
              demoNetworkSummary.travelledTrackRows, demoNetworkSummary.travelledRowsDropped,
              demoNetworkSummary.travelledTrackResets,
              demoNetworkSummary.travelledTrackCaptureStopped ? 1 : 0,
              demoNetworkSummary.travelledTrackRejectReason != nullptr
                ? demoNetworkSummary.travelledTrackRejectReason : "-",
              static_cast<int>(demoNetworkSummary.travelledTrackFirstTick),
              static_cast<int>(demoNetworkSummary.travelledTrackLastTick),
              demoNetworkSummary.travelledTrackPacketsScanned,
              demoNetworkSummary.travelledTrackSlotsWalked,
              demoNetworkSummary.travelledTrackSlotsSkipped);
          }
          // D84-3/B6: the census the review asked for -- how many player instances this
          // update got a usable pure phase for, and how many kept the legacy reading.
          traceFmt("tickpure: tick=%d valid=%zu invalid=%zu",
            static_cast<int>(resolvedSceneTick), tickPureValid, tickPureInvalid);
        }
        traceFmt("scene: setInstances draws=%zu markers=%zu playerDraws=%zu propDraws=%zu playerBudget=%zu propBudget=%zu",
          draws.size(), fallbackMarkers.size(), playerDraws, propDraws, playerBudget, propBudget);
        {
          // Real articulated 16-joint Verlet ragdoll physics when persistent.render.ragdolls is enabled:
          // limbs go limp under gravity, collide per-bone with BSP floors/walls and displacement terrain,
          // and conform naturally to the ground for 6 seconds before fading out.
          struct RagdollJoint {
            int renderBone = -1;
            int childJoint = -1;
            int parentJoint = -1;
            float radius = 5.0f;
            float curPos[3] = {0.0f, 0.0f, 0.0f};
            float prevPos[3] = {0.0f, 0.0f, 0.0f};
            float groundZ = 0.0f;
            float groundProbeXY[2] = {0.0f, 0.0f};
            bool hasGroundZ = false;
            float restDir[3] = {0.0f, 0.0f, 1.0f};
            float deathWorldRot[9] = {1,0,0, 0,1,0, 0,0,1};
            float lastDeltaRot[9] = {1,0,0, 0,1,0, 0,0,1};
          };
          struct RagdollConstraint {
            int a = -1;
            int b = -1;
            float restLen = 0.0f;
            bool minOnly = false;
          };
          struct DeadPlayerFadeEntry {
            tf2::native::EntityModelDrawInstance draw;
            std::vector<std::array<float, 16>> bones;
            const tf2::native::AnimationBinding* binding = nullptr;
            std::vector<std::array<float, 12>> deathBoneModelMatrices;
            std::vector<std::array<float, 12>> localRest;
            std::array<RagdollJoint, 16> joints{};
            std::vector<RagdollConstraint> constraints;
            bool articulated = false;
            float prevOrigin[3] = {0.0f, 0.0f, 0.0f};
            float velocity[3] = {0.0f, 0.0f, 0.0f};
            float pos[3] = {0.0f, 0.0f, 0.0f};
            float groundZ = 0.0f;
            float groundProbeXY[2] = {0.0f, 0.0f};
            float fallPitch = 0.0f;
            float fallDir = 1.0f;
            float calmSec = 0.0f;
            std::int32_t lastAliveTick = -1;
            double deathStartTickF = -1.0;
            double lastSimTickF = -1.0;
            bool hasPrevOrigin = false;
            bool hasGroundZ = false;
            bool dying = false;
            bool settled = false;
          };
          static std::unordered_map<std::int32_t, DeadPlayerFadeEntry> s_deadPlayerFades;
          static std::int32_t s_lastFadeTick = -1;
          static std::uint64_t s_fadeSessionGen = 0;
          if (s_fadeSessionGen != g_demoSessionGeneration) {
            s_fadeSessionGen = g_demoSessionGeneration;
            s_deadPlayerFades.clear();
            s_lastFadeTick = -1;
          }
          if (s_lastFadeTick >= 0 && (sceneTick < s_lastFadeTick || sceneTick - s_lastFadeTick > 66)) {
            s_deadPlayerFades.clear();
          }
          s_lastFadeTick = sceneTick;
          const double fadeTickRate = g_playback.tickRate > 0.0 ? g_playback.tickRate : 66.6667;
          bool aliveDrawnEntities[34]{};
          for (const auto& d : draws) {
            if (d.entityIndex <= 0 || d.entityIndex > 33) continue;
            if (d.mapStaticProp || g_spectateDirector.hidesModel(d.entityIndex)) continue;
            if (aliveDrawnEntities[d.entityIndex]) continue;
            aliveDrawnEntities[d.entityIndex] = true;
            auto& entry = s_deadPlayerFades[d.entityIndex];
            const bool sameTick = (entry.lastAliveTick == sceneTick && !entry.dying);
            if (!sameTick && entry.hasPrevOrigin && entry.lastAliveTick >= 0 && sceneTick > entry.lastAliveTick) {
              const float dt = std::max(1.0f / static_cast<float>(fadeTickRate),
                static_cast<float>(sceneTick - entry.lastAliveTick) / static_cast<float>(fadeTickRate));
              if (dt <= 0.35f) {
                for (int k = 0; k < 3; ++k) {
                  entry.velocity[k] = std::clamp((d.origin[k] - entry.prevOrigin[k]) / dt, -650.0f, 650.0f);
                }
              }
            }
            for (int k = 0; k < 3; ++k) entry.prevOrigin[k] = d.origin[k];
            entry.hasPrevOrigin = true;
            if (!sameTick) {
              entry.draw = d;
              if (d.skinningEnabled && d.boneCount > 0 && d.boneOffset + d.boneCount <= entityBoneMatrices.size()) {
                entry.bones.assign(entityBoneMatrices.begin() + d.boneOffset,
                  entityBoneMatrices.begin() + d.boneOffset + d.boneCount);
              } else {
                entry.bones.clear();
              }
              entry.lastAliveTick = sceneTick;
            }
            entry.dying = false;
            entry.settled = false;
            entry.articulated = false;
            entry.hasGroundZ = false;
            entry.deathStartTickF = -1.0;
            entry.lastSimTickF = -1.0;
            entry.fallPitch = 0.0f;
            entry.calmSec = 0.0f;
          }
          const bool ragdollsEnabled = persistent.render.ragdolls;
          const double ragdollLifeSec = ragdollsEnabled ? 6.0 : 0.12;
          const double fadeTailSec = ragdollsEnabled ? 0.65 : 0.12;
          constexpr int kMaxActiveRagdolls = 12;
          const double currentRagdollTickF = animationClockSample.known
            ? animationClockSample.tick : static_cast<double>(sceneTick);

          auto probeRagdollFloorZ = [&](float px, float py, float startZ, float fallbackZ) -> float {
            float bestZ = -1e9f;
            bool found = false;
            if (displayMap.valid && !displayMap.nodes.empty() && !displayMap.leaves.empty()) {
              float z = startZ + 18.0f;
              const float minZ = startZ - 512.0f;
              bool wasAir = !tf2::native::bspPointIsSolid(displayMap, px, py, z);
              for (int step = 0; step < 96 && z >= minZ; ++step) {
                z -= 6.0f;
                const bool solid = tf2::native::bspPointIsSolid(displayMap, px, py, z);
                if (solid && wasAir) {
                  float lo = z, hi = z + 6.0f;
                  for (int bi = 0; bi < 4; ++bi) {
                    const float mid = 0.5f * (lo + hi);
                    if (tf2::native::bspPointIsSolid(displayMap, px, py, mid)) lo = mid;
                    else hi = mid;
                  }
                  bestZ = hi;
                  found = true;
                  break;
                }
                wasAir = !solid;
              }
            }
            if (displayMap.valid && !displayMap.triangles.empty()) {
              const float topLimit = startZ + 20.0f;
              const float botLimit = found ? (bestZ - 2.0f) : (startZ - 512.0f);
              for (const auto& tri : displayMap.triangles) {
                const float minX = std::min({tri.a.x, tri.b.x, tri.c.x});
                const float maxX = std::max({tri.a.x, tri.b.x, tri.c.x});
                if (px < minX || px > maxX) continue;
                const float minY = std::min({tri.a.y, tri.b.y, tri.c.y});
                const float maxY = std::max({tri.a.y, tri.b.y, tri.c.y});
                if (py < minY || py > maxY) continue;
                const float maxZ = std::max({tri.a.z, tri.b.z, tri.c.z});
                if (maxZ < botLimit || std::min({tri.a.z, tri.b.z, tri.c.z}) > topLimit) continue;
                const float v0x = tri.c.x - tri.a.x, v0y = tri.c.y - tri.a.y;
                const float v1x = tri.b.x - tri.a.x, v1y = tri.b.y - tri.a.y;
                const float v2x = px - tri.a.x, v2y = py - tri.a.y;
                const float denom = v0x * v1y - v1x * v0y;
                if (std::fabs(denom) < 1e-5f) continue;
                const float v0z = tri.c.z - tri.a.z, v1z = tri.b.z - tri.a.z;
                const float nx = v0y * v1z - v0z * v1y;
                const float ny = v0z * v1x - v0x * v1z;
                const float nLenSq = nx * nx + ny * ny + denom * denom;
                if (nLenSq < 1e-8f || (denom * denom) < 0.20f * nLenSq) continue;
                const float u = (v2x * v1y - v1x * v2y) / denom;
                const float v = (v0x * v2y - v2x * v0y) / denom;
                if (u >= -1e-4f && v >= -1e-4f && (u + v) <= 1.0001f) {
                  const float hitZ = tri.a.z + u * (tri.c.z - tri.a.z) + v * (tri.b.z - tri.a.z);
                  if (hitZ <= topLimit && hitZ > bestZ) {
                    bestZ = hitZ;
                    found = true;
                  }
                }
              }
            }
            return found ? bestZ : fallbackZ;
          };

          auto mul3x4 = [](const std::array<float, 12>& a, const std::array<float, 12>& b) -> std::array<float, 12> {
            std::array<float, 12> r{};
            for (int row = 0; row < 3; ++row) {
              const float a0 = a[row * 4 + 0], a1 = a[row * 4 + 1], a2 = a[row * 4 + 2], a3 = a[row * 4 + 3];
              r[row * 4 + 0] = a0 * b[0] + a1 * b[4] + a2 * b[8];
              r[row * 4 + 1] = a0 * b[1] + a1 * b[5] + a2 * b[9];
              r[row * 4 + 2] = a0 * b[2] + a1 * b[6] + a2 * b[10];
              r[row * 4 + 3] = a0 * b[3] + a1 * b[7] + a2 * b[11] + a3;
            }
            return r;
          };
          auto invRigid3x4 = [](const std::array<float, 12>& m) -> std::array<float, 12> {
            std::array<float, 12> r{};
            r[0] = m[0]; r[1] = m[4]; r[2]  = m[8];
            r[4] = m[1]; r[5] = m[5]; r[6]  = m[9];
            r[8] = m[2]; r[9] = m[6]; r[10] = m[10];
            r[3]  = -(r[0] * m[3] + r[1] * m[7] + r[2]  * m[11]);
            r[7]  = -(r[4] * m[3] + r[5] * m[7] + r[6]  * m[11]);
            r[11] = -(r[8] * m[3] + r[9] * m[7] + r[10] * m[11]);
            return r;
          };
          auto rotFromTo = [](const float a[3], const float b[3], float out[9]) {
            const float dot = std::clamp(a[0] * b[0] + a[1] * b[1] + a[2] * b[2], -1.0f, 1.0f);
            if (dot > 0.9999f) {
              out[0]=1; out[1]=0; out[2]=0; out[3]=0; out[4]=1; out[5]=0; out[6]=0; out[7]=0; out[8]=1;
              return;
            }
            float vx = a[1] * b[2] - a[2] * b[1];
            float vy = a[2] * b[0] - a[0] * b[2];
            float vz = a[0] * b[1] - a[1] * b[0];
            const float sLen = std::sqrt(vx * vx + vy * vy + vz * vz);
            if (sLen < 1e-5f) {
              const float ax = std::fabs(a[0]) < 0.9f ? 1.0f : 0.0f;
              const float ay = std::fabs(a[0]) < 0.9f ? 0.0f : 1.0f;
              vx = a[1] * 0.0f - a[2] * ay;
              vy = a[2] * ax - a[0] * 0.0f;
              vz = a[0] * ay - a[1] * ax;
              const float l = std::sqrt(vx * vx + vy * vy + vz * vz);
              if (l > 1e-5f) { vx /= l; vy /= l; vz /= l; }
              out[0] = 2*vx*vx - 1; out[1] = 2*vx*vy;     out[2] = 2*vx*vz;
              out[3] = 2*vy*vx;     out[4] = 2*vy*vy - 1; out[5] = 2*vy*vz;
              out[6] = 2*vz*vx;     out[7] = 2*vz*vy;     out[8] = 2*vz*vz - 1;
              return;
            }
            const float k = (1.0f - dot) / (sLen * sLen);
            out[0] = 1.0f + k * (-(vy*vy + vz*vz));
            out[1] = -vz  + k * (vx * vy);
            out[2] =  vy  + k * (vx * vz);
            out[3] =  vz  + k * (vy * vx);
            out[4] = 1.0f + k * (-(vx*vx + vz*vz));
            out[5] = -vx  + k * (vy * vz);
            out[6] = -vy  + k * (vz * vx);
            out[7] =  vx  + k * (vz * vy);
            out[8] = 1.0f + k * (-(vx*vx + vy*vy));
          };
          auto mul3x3 = [](const float a[9], const float b[9], float out[9]) {
            for (int r = 0; r < 3; ++r) {
              for (int c = 0; c < 3; ++c) {
                out[r * 3 + c] = a[r * 3 + 0] * b[0 * 3 + c]
                               + a[r * 3 + 1] * b[1 * 3 + c]
                               + a[r * 3 + 2] * b[2 * 3 + c];
              }
            }
          };

          int activeRagdollCount = 0;
          for (auto it = s_deadPlayerFades.begin(); it != s_deadPlayerFades.end();) {
            const std::int32_t entIdx = it->first;
            if (entIdx > 0 && entIdx <= 33 && aliveDrawnEntities[entIdx]) { ++it; continue; }
            const bool hiddenByCam = (g_spectateCameraHiddenEntity >= 0 && entIdx == g_spectateCameraHiddenEntity)
              || (g_paneSplit && g_pane1CameraHiddenEntity >= 0 && entIdx == g_pane1CameraHiddenEntity);
            if (hiddenByCam || !g_spectateDirector.hidesModel(entIdx)) {
              it = s_deadPlayerFades.erase(it);
              continue;
            }
            auto& entry = it->second;
            if (!entry.dying) {
              entry.dying = true;
              entry.settled = false;
              entry.articulated = false;
              entry.calmSec = 0.0f;
              entry.deathStartTickF = currentRagdollTickF;
              entry.lastSimTickF = currentRagdollTickF;
              for (int k = 0; k < 3; ++k) entry.pos[k] = entry.draw.origin[k];
              if (ragdollsEnabled) {
                entry.groundZ = probeRagdollFloorZ(entry.pos[0], entry.pos[1], entry.pos[2], entry.pos[2]);
                entry.groundProbeXY[0] = entry.pos[0];
                entry.groundProbeXY[1] = entry.pos[1];
                entry.hasGroundZ = true;
                entry.velocity[2] = std::clamp(entry.velocity[2] + 70.0f, -450.0f, 280.0f);
                entry.fallDir = ((entIdx + sceneTick) & 1) ? 1.0f : -1.0f;
                entry.fallPitch = 0.0f;

                const auto& cap = (entIdx > 0 && entIdx <= 33) ? s_liveRagdollCaptures[entIdx] : s_liveRagdollCaptures[0];
                if (cap.binding != nullptr && !cap.boneModelMatrices.empty()
                    && cap.boneModelMatrices.size() == cap.binding->poseToBone.size()
                    && cap.boneModelMatrices.size() == entry.bones.size()) {
                  const auto* bnd = cap.binding;
                  auto findBone = [&](const char* primary, const char* fallback = nullptr) -> int {
                    int idx = tf2::native::pose_upright_detail::renderBone(*bnd, primary);
                    if (idx < 0 && fallback) idx = tf2::native::pose_upright_detail::renderBone(*bnd, fallback);
                    return idx;
                  };
                  const int bIdx[16] = {
                    findBone("bip_pelvis"),
                    findBone("bip_spine_1", "bip_spine_0"),
                    findBone("bip_spine_3", "bip_spine_2"),
                    findBone("bip_head", "bip_neck"),
                    findBone("bip_upperArm_L"), findBone("bip_lowerArm_L"), findBone("bip_hand_L"),
                    findBone("bip_upperArm_R"), findBone("bip_lowerArm_R"), findBone("bip_hand_R"),
                    findBone("bip_hip_L"), findBone("bip_knee_L"), findBone("bip_foot_L"),
                    findBone("bip_hip_R"), findBone("bip_knee_R"), findBone("bip_foot_R"),
                  };
                  if (bIdx[0] >= 0 && bIdx[2] >= 0 && bIdx[3] >= 0 && bIdx[4] >= 0 && bIdx[7] >= 0 && bIdx[10] >= 0 && bIdx[13] >= 0) {
                    static constexpr int kParentJ[16] = { -1, 0, 1, 2,  2, 4, 5,  2, 7, 8,  0, 10, 11,  0, 13, 14 };
                    static constexpr int kChildJ[16]  = {  1, 2, 3,-1,  5, 6,-1,  8, 9,-1, 11, 12, -1, 14, 15, -1 };
                    static constexpr float kRadius[16] = { 9.0f, 8.5f, 8.5f, 6.8f,  5.0f, 4.0f, 3.2f,  5.0f, 4.0f, 3.2f,  5.8f, 4.5f, 3.5f,  5.8f, 4.5f, 3.5f };

                    entry.binding = bnd;
                    entry.deathBoneModelMatrices = cap.boneModelMatrices;
                    const std::size_t nBones = bnd->boneParent.size();
                    entry.localRest.resize(nBones);
                    for (std::size_t bi = 0; bi < nBones; ++bi) {
                      const int p = bnd->boneParent[bi];
                      if (p >= 0 && static_cast<std::size_t>(p) < nBones) {
                        entry.localRest[bi] = mul3x4(invRigid3x4(entry.deathBoneModelMatrices[p]), entry.deathBoneModelMatrices[bi]);
                      } else {
                        entry.localRest[bi] = entry.deathBoneModelMatrices[bi];
                      }
                    }

                    const float yawRad = (entry.draw.hasAngles ? entry.draw.angles[1] : 0.0f) * (3.14159265358979323846f / 180.0f);
                    const float cy = std::cos(yawRad), sy = std::sin(yawRad);
                    const float yawRot[9] = { cy, -sy, 0.0f, sy, cy, 0.0f, 0.0f, 0.0f, 1.0f };
                    const float initDt = 1.0f / 60.0f;
                    const float dirAng = yawRad + (entry.fallDir > 0.0f ? 3.14159265f : 0.0f) + ((entIdx % 5) - 2) * 0.25f;
                    const float fx = std::cos(dirAng), fy = std::sin(dirAng);

                    for (int j = 0; j < 16; ++j) {
                      auto& jt = entry.joints[j];
                      jt.renderBone = bIdx[j];
                      jt.parentJoint = kParentJ[j];
                      jt.childJoint = kChildJ[j];
                      jt.radius = kRadius[j];
                      jt.hasGroundZ = false;
                      if (bIdx[j] < 0) continue;
                      const auto& bm = entry.deathBoneModelMatrices[static_cast<std::size_t>(bIdx[j])];
                      jt.curPos[0] = entry.draw.origin[0] + cy * bm[3] - sy * bm[7];
                      jt.curPos[1] = entry.draw.origin[1] + sy * bm[3] + cy * bm[7];
                      jt.curPos[2] = entry.draw.origin[2] + bm[11];
                      float vx = entry.velocity[0];
                      float vy = entry.velocity[1];
                      float vz = entry.velocity[2];
                      if (j == 2 || j == 3) { vx += fx * 65.0f; vy += fy * 65.0f; }
                      else if (j >= 4 && j <= 6) { vx += (-fy * 45.0f + fx * 35.0f); vy += (fx * 45.0f + fy * 35.0f); vz -= 25.0f; }
                      else if (j >= 7 && j <= 9) { vx += ( fy * 45.0f + fx * 35.0f); vy += (-fx * 45.0f + fy * 35.0f); vz -= 25.0f; }
                      else if (j >= 10) { vx -= fx * 25.0f; vy -= fy * 25.0f; }
                      jt.prevPos[0] = jt.curPos[0] - vx * initDt;
                      jt.prevPos[1] = jt.curPos[1] - vy * initDt;
                      jt.prevPos[2] = jt.curPos[2] - vz * initDt;
                      jt.groundZ = entry.groundZ;
                      jt.groundProbeXY[0] = jt.curPos[0];
                      jt.groundProbeXY[1] = jt.curPos[1];
                      jt.hasGroundZ = true;
                      const float bRot[9] = { bm[0], bm[1], bm[2], bm[4], bm[5], bm[6], bm[8], bm[9], bm[10] };
                      mul3x3(yawRot, bRot, jt.deathWorldRot);
                      jt.lastDeltaRot[0]=1; jt.lastDeltaRot[1]=0; jt.lastDeltaRot[2]=0;
                      jt.lastDeltaRot[3]=0; jt.lastDeltaRot[4]=1; jt.lastDeltaRot[5]=0;
                      jt.lastDeltaRot[6]=0; jt.lastDeltaRot[7]=0; jt.lastDeltaRot[8]=1;
                    }
                    entry.constraints.clear();
                    auto addLink = [&](int a, int b, float scale, bool minOnly) {
                      if (a < 0 || b < 0 || entry.joints[a].renderBone < 0 || entry.joints[b].renderBone < 0) return;
                      const float dx = entry.joints[b].curPos[0] - entry.joints[a].curPos[0];
                      const float dy = entry.joints[b].curPos[1] - entry.joints[a].curPos[1];
                      const float dz = entry.joints[b].curPos[2] - entry.joints[a].curPos[2];
                      const float len = std::sqrt(dx * dx + dy * dy + dz * dz);
                      if (len > 0.5f) entry.constraints.push_back({a, b, len * scale, minOnly});
                    };
                    for (int j = 1; j < 16; ++j) {
                      addLink(kParentJ[j], j, 1.0f, false);
                    }
                    addLink(4, 7, 0.92f, true);
                    addLink(10, 13, 0.92f, true);
                    addLink(0, 2, 0.85f, true);
                    addLink(1, 3, 0.80f, true);
                    addLink(4, 10, 0.72f, true);
                    addLink(7, 13, 0.72f, true);

                    for (int j = 0; j < 16; ++j) {
                      const int c = entry.joints[j].childJoint;
                      if (entry.joints[j].renderBone >= 0 && c >= 0 && entry.joints[c].renderBone >= 0) {
                        const float dx = entry.joints[c].curPos[0] - entry.joints[j].curPos[0];
                        const float dy = entry.joints[c].curPos[1] - entry.joints[j].curPos[1];
                        const float dz = entry.joints[c].curPos[2] - entry.joints[j].curPos[2];
                        const float l = std::sqrt(dx * dx + dy * dy + dz * dz);
                        if (l > 1e-4f) {
                          entry.joints[j].restDir[0] = dx / l;
                          entry.joints[j].restDir[1] = dy / l;
                          entry.joints[j].restDir[2] = dz / l;
                        }
                      }
                    }
                    entry.articulated = true;
                  }
                }
              }
            }
            const double elapsedSec = (currentRagdollTickF - entry.deathStartTickF) / fadeTickRate;
            if (elapsedSec < -0.05 || elapsedSec >= ragdollLifeSec || activeRagdollCount >= kMaxActiveRagdolls) {
              it = s_deadPlayerFades.erase(it);
              continue;
            }
            ++activeRagdollCount;

            if (ragdollsEnabled && !entry.settled && currentRagdollTickF > entry.lastSimTickF + 1e-4) {
              double totalDt = std::min(0.10, (currentRagdollTickF - entry.lastSimTickF) / fadeTickRate);
              entry.lastSimTickF = currentRagdollTickF;
              if (entry.articulated) {
                while (totalDt > 1e-5 && !entry.settled) {
                  const float stepDt = static_cast<float>(std::min(totalDt, 1.0 / 60.0));
                  totalDt -= stepDt;
                  const float gravStep = 800.0f * stepDt * stepDt;
                  float maxMoveSq = 0.0f;
                  for (int j = 0; j < 16; ++j) {
                    auto& jt = entry.joints[j];
                    if (jt.renderBone < 0) continue;
                    const float vx = (jt.curPos[0] - jt.prevPos[0]) * 0.990f;
                    const float vy = (jt.curPos[1] - jt.prevPos[1]) * 0.990f;
                    const float vz = (jt.curPos[2] - jt.prevPos[2]) * 0.990f;
                    jt.prevPos[0] = jt.curPos[0];
                    jt.prevPos[1] = jt.curPos[1];
                    jt.prevPos[2] = jt.curPos[2];
                    jt.curPos[0] += vx;
                    jt.curPos[1] += vy;
                    jt.curPos[2] += vz - gravStep;

                    if (displayMap.valid && !displayMap.nodes.empty() && !displayMap.leaves.empty()
                        && tf2::native::bspPointIsSolid(displayMap, jt.curPos[0], jt.curPos[1], jt.curPos[2])) {
                      jt.curPos[0] = jt.prevPos[0];
                      jt.curPos[1] = jt.prevPos[1];
                      jt.prevPos[0] = jt.curPos[0] + vx * 0.25f;
                      jt.prevPos[1] = jt.curPos[1] + vy * 0.25f;
                    }
                    const float dxP = jt.curPos[0] - jt.groundProbeXY[0];
                    const float dyP = jt.curPos[1] - jt.groundProbeXY[1];
                    if (!jt.hasGroundZ || (dxP * dxP + dyP * dyP) > (12.0f * 12.0f)) {
                      jt.groundZ = probeRagdollFloorZ(jt.curPos[0], jt.curPos[1], std::max(jt.prevPos[2], jt.curPos[2]), jt.groundZ);
                      jt.groundProbeXY[0] = jt.curPos[0];
                      jt.groundProbeXY[1] = jt.curPos[1];
                      jt.hasGroundZ = true;
                    }
                    const float minAllowedZ = jt.groundZ + jt.radius;
                    if (jt.curPos[2] < minAllowedZ) {
                      const float dzBefore = jt.curPos[2] - jt.prevPos[2];
                      jt.curPos[2] = minAllowedZ;
                      const float fxD = (jt.curPos[0] - jt.prevPos[0]) * 0.68f;
                      const float fyD = (jt.curPos[1] - jt.prevPos[1]) * 0.68f;
                      jt.prevPos[0] = jt.curPos[0] - fxD;
                      jt.prevPos[1] = jt.curPos[1] - fyD;
                      jt.prevPos[2] = jt.curPos[2] + (dzBefore < -1.5f ? dzBefore * 0.16f : 0.0f);
                    }
                  }
                  for (int iter = 0; iter < 6; ++iter) {
                    for (const auto& c : entry.constraints) {
                      auto& ja = entry.joints[c.a];
                      auto& jb = entry.joints[c.b];
                      const float dx = jb.curPos[0] - ja.curPos[0];
                      const float dy = jb.curPos[1] - ja.curPos[1];
                      const float dz = jb.curPos[2] - ja.curPos[2];
                      const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
                      if (dist < 1e-4f) continue;
                      if (c.minOnly && dist >= c.restLen) continue;
                      const float diff = (dist - c.restLen) / dist;
                      const float corr = 0.5f * diff;
                      ja.curPos[0] += dx * corr; ja.curPos[1] += dy * corr; ja.curPos[2] += dz * corr;
                      jb.curPos[0] -= dx * corr; jb.curPos[1] -= dy * corr; jb.curPos[2] -= dz * corr;
                    }
                    for (int j = 0; j < 16; ++j) {
                      auto& jt = entry.joints[j];
                      if (jt.renderBone < 0 || !jt.hasGroundZ) continue;
                      const float minAllowedZ = jt.groundZ + jt.radius;
                      if (jt.curPos[2] < minAllowedZ) jt.curPos[2] = minAllowedZ;
                    }
                  }
                  for (int j = 0; j < 16; ++j) {
                    const auto& jt = entry.joints[j];
                    if (jt.renderBone < 0) continue;
                    const float d0 = jt.curPos[0] - jt.prevPos[0];
                    const float d1 = jt.curPos[1] - jt.prevPos[1];
                    const float d2 = jt.curPos[2] - jt.prevPos[2];
                    const float mSq = d0 * d0 + d1 * d1 + d2 * d2;
                    if (mSq > maxMoveSq) maxMoveSq = mSq;
                  }
                  if (maxMoveSq < 0.015f) {
                    entry.calmSec += stepDt;
                    if (entry.calmSec > 0.35f) entry.settled = true;
                  } else {
                    entry.calmSec = 0.0f;
                  }
                }
                if (entry.binding != nullptr && !entry.deathBoneModelMatrices.empty()) {
                  const auto* bnd = entry.binding;
                  const std::size_t nBones = entry.deathBoneModelMatrices.size();
                  static thread_local std::vector<std::array<float, 12>> worldBones;
                  static thread_local std::vector<std::uint8_t> simBoneSet;
                  worldBones.resize(nBones);
                  simBoneSet.assign(nBones, 0u);
                  const float originRef[3] = {
                    entry.joints[0].curPos[0], entry.joints[0].curPos[1], entry.joints[0].curPos[2]
                  };
                  for (int j = 0; j < 16; ++j) {
                    auto& jt = entry.joints[j];
                    if (jt.renderBone < 0 || static_cast<std::size_t>(jt.renderBone) >= nBones) continue;
                    const int c = jt.childJoint;
                    float dR[9] = {1,0,0, 0,1,0, 0,0,1};
                    if (c >= 0 && entry.joints[c].renderBone >= 0) {
                      const float dx = entry.joints[c].curPos[0] - jt.curPos[0];
                      const float dy = entry.joints[c].curPos[1] - jt.curPos[1];
                      const float dz = entry.joints[c].curPos[2] - jt.curPos[2];
                      const float l = std::sqrt(dx * dx + dy * dy + dz * dz);
                      if (l > 1e-4f) {
                        const float curDir[3] = {dx / l, dy / l, dz / l};
                        rotFromTo(jt.restDir, curDir, dR);
                      }
                    } else if (jt.parentJoint >= 0) {
                      std::copy(entry.joints[jt.parentJoint].lastDeltaRot,
                        entry.joints[jt.parentJoint].lastDeltaRot + 9, dR);
                    }
                    std::copy(dR, dR + 9, jt.lastDeltaRot);
                    float newRot[9];
                    mul3x3(dR, jt.deathWorldRot, newRot);
                    auto& wb = worldBones[static_cast<std::size_t>(jt.renderBone)];
                    wb[0] = newRot[0]; wb[1] = newRot[1]; wb[2]  = newRot[2]; wb[3]  = jt.curPos[0] - originRef[0];
                    wb[4] = newRot[3]; wb[5] = newRot[4]; wb[6]  = newRot[5]; wb[7]  = jt.curPos[1] - originRef[1];
                    wb[8] = newRot[6]; wb[9] = newRot[7]; wb[10] = newRot[8]; wb[11] = jt.curPos[2] - originRef[2];
                    simBoneSet[static_cast<std::size_t>(jt.renderBone)] = 1u;
                  }
                  for (std::size_t bi = 0; bi < nBones; ++bi) {
                    if (simBoneSet[bi]) continue;
                    const int p = bnd->boneParent[bi];
                    if (p >= 0 && static_cast<std::size_t>(p) < nBones) {
                      worldBones[bi] = mul3x4(worldBones[static_cast<std::size_t>(p)], entry.localRest[bi]);
                    } else {
                      worldBones[bi] = entry.deathBoneModelMatrices[bi];
                    }
                    simBoneSet[bi] = 1u;
                  }
                  for (std::size_t bi = 0; bi < nBones && bi < entry.bones.size(); ++bi) {
                    if (!bnd->poseToBoneValid[bi]) continue;
                    const auto skin = mul3x4(worldBones[bi], bnd->poseToBone[bi]);
                    entry.bones[bi] = {
                      skin[0], skin[4], skin[8],  0.0f,
                      skin[1], skin[5], skin[9],  0.0f,
                      skin[2], skin[6], skin[10], 0.0f,
                      skin[3], skin[7], skin[11], 1.0f
                    };
                  }
                }
              } else {
                while (totalDt > 1e-5 && !entry.settled) {
                  const float stepDt = static_cast<float>(std::min(totalDt, 1.0 / 60.0));
                  totalDt -= stepDt;
                  entry.velocity[2] -= 800.0f * stepDt;
                  float nextPos[3] = {
                    entry.pos[0] + entry.velocity[0] * stepDt,
                    entry.pos[1] + entry.velocity[1] * stepDt,
                    entry.pos[2] + entry.velocity[2] * stepDt
                  };
                  if (displayMap.valid && !displayMap.nodes.empty() && !displayMap.leaves.empty()
                      && tf2::native::bspPointIsSolid(displayMap, nextPos[0], nextPos[1], entry.pos[2] + 24.0f)) {
                    nextPos[0] = entry.pos[0];
                    nextPos[1] = entry.pos[1];
                    entry.velocity[0] *= -0.25f;
                    entry.velocity[1] *= -0.25f;
                  }
                  const float dxProbe = nextPos[0] - entry.groundProbeXY[0];
                  const float dyProbe = nextPos[1] - entry.groundProbeXY[1];
                  if (!entry.hasGroundZ || (dxProbe * dxProbe + dyProbe * dyProbe) > (24.0f * 24.0f)) {
                    entry.groundZ = probeRagdollFloorZ(nextPos[0], nextPos[1], std::max(entry.pos[2], nextPos[2]), entry.groundZ);
                    entry.groundProbeXY[0] = nextPos[0];
                    entry.groundProbeXY[1] = nextPos[1];
                    entry.hasGroundZ = true;
                  }
                  bool hitFloor = false;
                  if (nextPos[2] <= entry.groundZ) { nextPos[2] = entry.groundZ; hitFloor = true; }
                  entry.pos[0] = nextPos[0]; entry.pos[1] = nextPos[1]; entry.pos[2] = nextPos[2];
                  if (hitFloor) {
                    entry.velocity[2] = entry.velocity[2] < -45.0f ? (-entry.velocity[2] * 0.22f) : 0.0f;
                    const float drag = std::exp(-8.5f * stepDt);
                    entry.velocity[0] *= drag; entry.velocity[1] *= drag;
                    const float speedSq = entry.velocity[0]*entry.velocity[0] + entry.velocity[1]*entry.velocity[1] + entry.velocity[2]*entry.velocity[2];
                    if (speedSq < 12.0f && std::fabs(entry.fallPitch) >= 86.5f) entry.settled = true;
                  }
                  const float targetPitch = entry.fallDir * 88.0f;
                  entry.fallPitch += (targetPitch - entry.fallPitch) * (1.0f - std::exp(-7.0f * stepDt));
                }
              }
            }
            float alpha = 1.0f;
            if (elapsedSec > ragdollLifeSec - fadeTailSec) {
              alpha = std::clamp(static_cast<float>((ragdollLifeSec - elapsedSec) / fadeTailSec), 0.0f, 1.0f);
            }
            if (alpha > 0.02f) {
              auto faded = entry.draw;
              if (ragdollsEnabled) {
                if (entry.articulated) {
                  faded.origin[0] = entry.joints[0].curPos[0];
                  faded.origin[1] = entry.joints[0].curPos[1];
                  faded.origin[2] = entry.joints[0].curPos[2];
                  faded.angles[0] = 0.0f;
                  faded.angles[1] = 0.0f;
                  faded.angles[2] = 0.0f;
                  faded.hasAngles = true;
                  faded.hasLocalMatrix = false;
                } else {
                  const float lieFrac = std::clamp(std::fabs(entry.fallPitch) / 88.0f, 0.0f, 1.0f);
                  faded.origin[0] = entry.pos[0];
                  faded.origin[1] = entry.pos[1];
                  faded.origin[2] = entry.pos[2] + 12.0f * lieFrac;
                  faded.angles[0] = entry.fallPitch;
                  faded.hasLocalMatrix = false;
                }
              }
              faded.color[3] = alpha;
              faded.cloakOpacity = alpha;
              if (faded.skinningEnabled && !entry.bones.empty()) {
                faded.boneOffset = static_cast<std::uint32_t>(entityBoneMatrices.size());
                faded.boneCount = static_cast<std::uint16_t>(entry.bones.size());
                entityBoneMatrices.insert(entityBoneMatrices.end(), entry.bones.begin(), entry.bones.end());
              }
              draws.push_back(std::move(faded));
            }
            ++it;
          }
        }
        if (idPassWithholdsProps) {
          traceFmt("scene: idPass withholds mapModels=%zu staticProps=%zu cosmetics=%zu:"
                   " this pass paints only instances that carry an id",
            idPassWithheldMapModels, idPassWithheldStaticProps, idPassWithheldCosmetics);
        }
        // T85 P0: LAYER D'S LEDGER. The draw budget is the THIRD capacity in the
        // chain (prepare 64, cache 96, instances 96, draw 96) and the one a
        // viewer sees: what the frame spent its slots on. playerBudget and
        // propBudget are the split the loop above actually ran with;
        // propBudgetAfterAttach is what was left once the held-weapon instances
        // took their reserved slots. dropped* are entities that HAD a mesh and
        // got no slot -- the frame's visible holes, counted by kind.
        traceFmt("budget: draw capacity=%zu playerBudget=%zu propBudgetAfterAttach=%zu playerDrawn=%zu propDrawn=%zu attachReserved=%zu attachDrawn=%zu droppedPlayers=%zu droppedProps=%zu",
          kDrawBudget, playerBudget, propBudgetAfterAttach, playerDraws, propDraws,
          attachBudget, attachDrawn, playerDroppedByBudget, propDroppedByBudget);
        if (playerWeaponAttachEnabled) {
          // One reading per frame, every count additive: held = players whose body
          // carries a hold point AND whose m_hActiveWeapon resolved to a prepared
          // world model; drawn = instances appended; the rest say exactly which
          // step dropped a weapon, so "some players have empty hands" is never a
          // mystery in the picture.
          traceFmt("scene: weaponAttach on=1 held=%zu drawn=%zu poseMissing=%zu overBudget=%zu "
            "refused=%zu noHoldPoint=%zu noWorldMesh=%zu skippedStandalone=%zu "
            "firstRefusal=%s refusedNoDraw=%zu refusedInactive=%zu slotMissing=%zu "
            "slotMissingFirst=%s",
            heldByPlayer.size(), attachDrawn, attachPoseMissing, attachOverBudget,
            attachRefused, attachNoHoldPoint, attachNoWorldMesh, attachSkippedStandalone,
            attachRefusalFirst.c_str(), attachRefusedNoDraw, attachRefusedInactive,
            attachSlotMissing, attachSlotMissingFirst.c_str());
          // The mesh source's own books, on their own line: how many weapon
          // models this stage had to build because the world pass did not, and
          // how many it could not build. Counters, so they read the same on
          // every frame; the per-model reasons are printed once, when they
          // happen.
          traceFmt("attach: meshSource supplied=%zu refused=%zu meshes=%zu resupply=%zu",
            attachMeshSupplied, attachMeshRefused, attachEntityMeshes.size(), attachMeshResupply);
          // T85 P0 (lead m01475): coverage beside churn. "supplied" counts meshes
          // this stage had to BUILD; a mesh the world pass already prepared is
          // resolvedFromWorld and just as present in the hand. The pair
          // (uploaded + resolvedFromWorld) is the frame's weapon-world-model
          // coverage and must never fall below the frozen exe's supplied count,
          // which is what the retired "supplied=23" reading really measured.
          traceFmt("attach: coverage requested=%zu resolvedFromWorld=%zu uploaded=%zu refused=%zu retrySkipped=%zu unresolvedPath=%zu meshes=%zu",
            attachMeshBooks.requests, attachMeshBooks.resolvedFromWorld, attachMeshSupplied, attachMeshRefused,
            attachMeshBooks.retrySkipped, attachMeshBooks.unresolvedPath, attachEntityMeshes.size());
          // (The layer-B ledger is printed once per frame at the settle point below,
          // after every upload site and after the instance list -- not here, where it
          // would duplicate the same account from a half-built frame.)
        }
        if (tf2::native::main_internal::g_cliCosmetics) {
          // task-41 RECONCILIATION. The two identities the ledger promises are
          // closed here, not hoped for:
          //   worldRenderable = noOwnerBody + templateRefused + noMesh + demand
          //   demand          = drawn + overBudget + poseUnavailable
          // The first holds by construction above (every world-path row either
          // refuses before the owner check or becomes exactly one CosmeticDraw).
          // The second needs this sweep: a piece whose owner body was in the
          // candidate set but which never reached a draw of its own -- no mesh, or
          // budget-dropped after the pre-pass -- has no owner pose for the same
          // reason a bind-pose body does not, so it is counted poseUnavailable. A
          // piece is never left uncounted and never placed at an origin.
          const std::size_t cosmeticAccounted =
            cosmeticDrawn + cosmeticOverBudget + cosmeticPoseUnavailable;
          if (cosmeticDemand > cosmeticAccounted) {
            cosmeticPoseUnavailable += cosmeticDemand - cosmeticAccounted;
          }
        }
        if (tf2::native::main_internal::g_cliCosmetics) {
          // task-41. One reading per frame, every count additive, and the same
          // vocabulary the weapon attach uses (drawn / poseUnavailable /
          // overBudget) so a reviewer reads one dialect for both riders.
          //
          // examined  = wearable rows the table produced from THIS frame's snapshot
          // renderable= rows that named an allowed class, an owner and a real path
          // worldRenderable = those rows minus the ones task-40 routes to the
          //               VIEW-MODEL pass, which this stage must not join to a world
          //               body. renderable - worldRenderable is that routed count.
          // noOwnerBody = the owner body is not in this frame, so there is no pose
          //               to ride; the piece is dropped, not placed
          // noMesh    = the model could not be made drawable (counted, never
          //               substituted -- a placeholder in a hat slot is a lie)
          // templateRefused = a path still carrying %s reached the boundary; it is
          //               refused there. Must stay 0.
          // poseUnavailable = the owner body drew but had no usable pose for it
          // skippedStandalone = the standalone instance of a piece that IS riding
          //               an owner was culled from the prop pass (the T83 shape,
          //               same as attachSkippedStandalone). This is the counter
          //               that proves a resolved wearable is not ALSO drawn at
          //               the map origin this frame.
          // drawn/overBudget = the piece got a slot / ran out of the frame's
          //               leftover budget (bodies and weapons never give one up)
          // mergedBones/bindPoseBones/invalidBones = how much of the geometry the
          //               OWNER's pose actually drove. A piece that is mostly
          //               bindPose is mostly unposed, and that is a finding.
          traceFmt("scene: cosmetics on=1 examined=%zu renderable=%zu worldRenderable=%zu "
            "drawn=%zu poseUnavailable=%zu skippedStandalone=%zu noOwnerBody=%zu noMesh=%zu overBudget=%zu "
            "templateRefused=%zu reserved=%zu demand=%zu "
            "bonesMerged=%zu bonesBindPose=%zu bonesInvalid=%zu "
            "meshSupplied=%zu meshRefused=%zu",
            cosmeticExamined, cosmeticRenderable, cosmeticWorldRenderable, cosmeticDrawn,
            cosmeticPoseUnavailable, cosmeticSkippedStandalone, cosmeticNoOwnerBody, cosmeticNoMesh,
            cosmeticOverBudget, cosmeticTemplateRefused, cosmeticBudget, cosmeticDemand,
            cosmeticBonesMerged, cosmeticBonesBindPose, cosmeticBonesInvalid,
            cosmeticMeshBooks.supplied, cosmeticMeshBooks.refused);
          // The mesh source's own books on their own line, mirroring the weapon
          // attach's, so the two populations' build counts are never confused.
          traceFmt("cosmetic: meshSource requested=%zu resolvedFromWorld=%zu uploaded=%zu "
            "refused=%zu retrySkipped=%zu unresolvedPath=%zu",
            cosmeticMeshBooks.requests, cosmeticMeshBooks.resolvedFromWorld,
            cosmeticMeshBooks.supplied, cosmeticMeshBooks.refused,
            cosmeticMeshBooks.retrySkipped, cosmeticMeshBooks.unresolvedPath);
        }
        // The regenerate trigger animates the cabinet doors through the prop's
        // networked sequence and cycle. Its origin and yaw remain in the map matrix.
        static std::unordered_map<std::size_t, std::array<float, 12>> sapperWorld;
        static std::vector<tf2::native::EntityModelDrawInstance> sentryShields;
        static std::uint64_t s_sapperScratchSessionGen = 0;
        if (s_sapperScratchSessionGen != g_demoSessionGeneration) {
          s_sapperScratchSessionGen = g_demoSessionGeneration;
          sapperWorld.clear();
          sentryShields.clear();
          sapperWorld.reserve(16);
          sentryShields.reserve(16);
        }
        sapperWorld.clear();
        sentryShields.clear();
        for (std::size_t index = 0; index < mapNetworkSubmitted; ++index) {
          auto& prop = mapNetworkDraws[index];
          if (prop.entityIndex < 0
              || static_cast<std::size_t>(prop.entityIndex) >= currentEntityStates.size()) continue;
          const auto& state = currentEntityStates[static_cast<std::size_t>(prop.entityIndex)];
          const auto modelIndex = readMapInt(state, "m_nModelIndex", -1);
          if (modelIndex < 0 || modelIndex > 0xffff) continue;
          const auto model = demoNetworkSummary.modelPrecache.find(static_cast<std::uint16_t>(modelIndex));
          if (model == demoNetworkSummary.modelPrecache.end()) continue;
          const auto path = tf2::native::normalizeModelPath(model->second);
          const bool building = path.rfind("models/buildables/", 0) == 0;
          const auto classIndex = static_cast<std::size_t>(state.classId);
          const bool sentry = building && classIndex < demoNetworkSummary.serverClassSchemas.size()
            && demoNetworkSummary.serverClassSchemas[classIndex].name == "CObjectSentrygun";
          const std::uint8_t propFlags = tf2::native::main_internal::lookupPropPathFlags(path);
          const bool animatedDoor = (propFlags & tf2::native::main_internal::kPropPathFlagAnimatedDoor) != 0u;
          const bool resupplyLocker = (propFlags & tf2::native::main_internal::kPropPathFlagResupplyLocker) != 0u;
          if (!resupplyLocker && !building && !animatedDoor) continue;
          tf2::native::AnimationSampleRequest request;
          std::string reason;
          readPlaybackState(static_cast<std::uint16_t>(prop.entityIndex), request, reason);
          const char* cycleField = sentry ? "DT_ServerAnimationData.m_flCycle" : "m_flCycle";
          if (sentry) {
            request.sequence = static_cast<std::int32_t>(readMapInt(state, "DT_BaseAnimating.m_nSequence", -1));
            const auto* cycle = tf2::native::findPropertyCandidate(state, cycleField);
            request.hasCycle = cycle && cycle->type == tf2::native::SendPropType::Float
              && std::isfinite(cycle->x);
            request.cycle = request.hasCycle ? cycle->x : 0.0f;
          }
          tf2::native::BuildingAnimationInput buildingInput;
          if (building) {
            buildingInput.isBuilding = readMapInt(state, "m_bBuilding", 0) != 0;
            const auto* pct = tf2::native::findPropertyCandidate(state, "m_flPercentageConstructed");
            buildingInput.hasPercentageConstructed = pct != nullptr
              && pct->type == tf2::native::SendPropType::Float && std::isfinite(pct->x);
            buildingInput.percentageConstructed = buildingInput.hasPercentageConstructed ? pct->x : 0.0f;
            buildingInput.upgradeLevel = readMapInt(state, "m_iUpgradeLevel", 1);
            buildingInput.modelIndex = modelIndex;
            buildingInput.sequence = request.sequence;
          }
          const bool constructionCycleApplied = building
            && tf2::native::applyBuildingConstructionCycle(buildingInput, request);
          if (building && !constructionCycleApplied && request.hasCycle) {
            const auto* cycle = tf2::native::findPropertyCandidate(state, cycleField);
            for (const char* name : {"m_nModelIndex",
                 sentry ? "DT_BaseAnimating.m_nSequence" : "m_nSequence", "m_nNewSequenceParity",
                 "m_iUpgradeLevel", "m_bBuilding"}) {
              const auto* value = tf2::native::findPropertyCandidate(state, name);
              if (cycle && value && value->lastWriteTick > cycle->lastWriteTick) {
                request.hasCycle = false;
                request.cycle = 0.0f;
                break;
              }
            }
          }
          if (request.sequence < 0) {
            if (!captureFramePath.empty()) {
              traceFmt("map: locker pose unavailable entity=%d sequence=%d hasCycle=%d",
                prop.entityIndex, request.sequence, request.hasCycle ? 1 : 0);
            }
            continue;
          }
          if (!request.hasCycle) {
            if (request.sequence == 0 && !(sentry && (propFlags & tf2::native::main_internal::kPropPathFlagHeavySentry) != 0u)) {
              request.hasCycle = true;
            } else {
              std::int32_t startTick = -1;
              for (const char* name : {sentry ? "DT_BaseAnimating.m_nSequence" : "m_nSequence",
                   "m_nNewSequenceParity", "m_nModelIndex"}) {
                if (!building && std::strcmp(name, "m_nModelIndex") == 0) continue;
                const auto slots = tf2::native::rankPropertyCandidates(state, name);
                if (!slots.empty()) {
                  startTick = (std::max)(startTick, state.properties.at(slots.front().name).lastWriteTick);
                }
              }
              if (!sceneTickKnown || startTick < 0 || startTick > sceneTick) continue;
              const double rate = request.hasPlaybackRate && std::isfinite(request.playbackRate)
                && request.playbackRate >= 0.0f ? request.playbackRate : 1.0;
              request.tick = static_cast<std::int32_t>((std::min)(
                (static_cast<double>(sceneTick) - startTick) * rate,
                static_cast<double>((std::numeric_limits<std::int32_t>::max)())));
              request.tickRate = static_cast<float>(g_playback.tickRate);
            }
          }
          tf2::native::AnimationInputStatus bindingStatus{};
          const auto* binding = animationBindings.resolve(model->second, bindingStatus, reason);
          if (!binding) continue;
          if (sentry) {
            const auto shieldMesh = staticPropMeshByPath.find(sentryShieldPath);
            if (readMapInt(state, "m_nShieldLevel", 0) > 0 && shieldMesh != staticPropMeshByPath.end()) {
              auto shield = prop;
              const auto& mesh = staticPropMeshes[shieldMesh->second];
              shield.cacheKey = mesh.cacheKey;
              shield.body = 0;
              // The shield VVD is Y-up. Compose its model-to-Source basis
              // inside the sentry's already Source-space world matrix.
              for (std::size_t row = 0; row < 3; ++row) {
                auto* basis = shield.localPositionRows + 4 * row;
                std::rotate(basis, basis + 1, basis + 3);
              }
              shield.skinFamily = tf2::native::effectiveSkinFamily(
                std::max(1u, mesh.skinFamilies.skinFamilyCount),
                readMapInt(state, "m_iTeamNum", 0) == 3 ? 1u : 0u);
              sentryShields.push_back(std::move(shield));
              if (!captureFramePath.empty()) {
                traceFmt("map: sentry shield entity=%d level=%lld skin=%u",
                  prop.entityIndex, static_cast<long long>(readMapInt(state, "m_nShieldLevel", 0)),
                  sentryShields.back().skinFamily);
              }
            }
          }
          if (building) {
            const auto* parameters = tf2::native::findPropertyCandidate(state, "m_flPoseParameter");
            const auto& descriptors = binding->anims.poseParameters;
            for (std::size_t slot = 0; slot < descriptors.size(); ++slot) {
                const auto& descriptor = descriptors[slot];
                if (descriptor.name != "aim_yaw" && descriptor.name != "body_yaw"
                    && descriptor.name != "aim_pitch" && descriptor.name != "body_pitch") continue;
                const tf2::native::EntityPropertyValue* value = nullptr;
                if (parameters && parameters->type == tf2::native::SendPropType::Array
                    && slot < parameters->arrayElements().size()) value = &parameters->arrayElements()[slot];
                if (!value && slot < 1000) {
                  char name[32];
                  std::snprintf(name, sizeof(name), "m_flPoseParameter.%03u", static_cast<unsigned>(slot));
                  value = tf2::native::findPropertyCandidate(state, name);
                }
                if (!value || value->type != tf2::native::SendPropType::Float || !std::isfinite(value->x)) continue;
                const float angle = descriptor.start
                  + (descriptor.end - descriptor.start) * std::clamp(value->x, 0.0f, 1.0f);
                if (descriptor.name == "aim_yaw" || descriptor.name == "body_yaw") {
                  request.pose.aimYaw = angle;
                } else if (descriptor.name == "aim_pitch" || descriptor.name == "body_pitch") {
                  request.pose.aimPitch = angle;
                } else {
                  continue;
                }
                request.pose.hasAim = true;
            }
            if (request.pose.hasAim) request.blendMode = tf2::native::AnimationBlendMode::PoseGrid;
          }
          if (sentry && request.pose.hasAim) {
            const auto& sequences = binding->anims.sequences;
            for (std::size_t i = 0; i < sequences.size(); ++i) {
              if (sequences[i].label != "layer_aim_yaw" && sequences[i].label != "layer_aim_pitch") continue;
              request.blendLayers[request.blendLayerCount++] = {static_cast<std::int32_t>(i), 0.0f, 1.0f};
              if (request.blendLayerCount == 2u) break;
            }
          }
          tf2::native::AnimationSequenceTransition* buildingTransitionPtr = nullptr;
          double buildingDemoSeconds = 0.0;
          if (building) {
            auto& tracker = buildingTransitions[prop.entityIndex];
            tf2::native::syncBuildingTransition(tracker, buildingInput);
            buildingTransitionPtr = &tracker.transition;
            buildingDemoSeconds = sceneTickKnown && g_playback.tickRate > 0.0
              ? static_cast<double>(sceneTick) / g_playback.tickRate : 0.0;
          }
          const auto pose = tf2::native::buildAnimationSkinMatrices(
            binding, request, buildingTransitionPtr, buildingDemoSeconds);
          const auto laserAttachment = sentryLaserAttachments.find(path + ":laser_origin");
          if (sentry && readMapInt(state, "m_bPlayerControlled", 0) != 0
              && laserAttachment != sentryLaserAttachments.end()
              && static_cast<std::size_t>(laserAttachment->second.bone) < pose.boneModelMatrices.size()) {
            std::array<float, 12> world;
            std::copy_n(prop.localPositionRows, world.size(), world.begin());
            const auto local = tf2::native::multiplyTransforms(
              pose.boneModelMatrices[static_cast<std::size_t>(laserAttachment->second.bone)],
              laserAttachment->second.local);
            const auto emitter = tf2::native::multiplyTransforms(world, local);
            const auto targetEntity = [&](const char* handleName) -> std::size_t {
              const auto slot = static_cast<std::size_t>(readMapInt(state, handleName, -1) & 0x7ff);
              return slot > 0 && slot < 0x7ff && slot < currentEntityStates.size()
                && currentEntityStates[slot].classId >= 0 ? slot : 0u;
            };
            const auto autoAim = targetEntity("m_hAutoAimTarget");
            const auto enemy = targetEntity("m_hEnemy");
            const auto target = autoAim ? autoAim : enemy;
            std::array<float, 12> targetWorld;
            if (target != 0 && tf2::native::resolveEntityWorldMatrix(
                  currentEntityStates, target, targetWorld, reason)) {
              const auto& targetState = currentEntityStates[target];
              const auto* mins = tf2::native::findPropertyCandidate(targetState, "m_vecMins");
              const auto* maxs = tf2::native::findPropertyCandidate(targetState, "m_vecMaxs");
              const auto eye = readEyeOffsetZ(targetState);
              tf2::native::CollisionRay ray;
              ray.start = {emitter[3], emitter[7], emitter[11]};
              ray.end = {targetWorld[3], targetWorld[7], targetWorld[11]};
              if (autoAim && eye.hasValue) {
                ray.end.z += 0.75f * eye.z;
              } else if (mins && maxs && mins->type == tf2::native::SendPropType::Vector
                  && maxs->type == tf2::native::SendPropType::Vector) {
                ray.end.x += (mins->x + maxs->x) * 0.5f;
                ray.end.y += (mins->y + maxs->y) * 0.5f;
                ray.end.z += (mins->z + maxs->z) * 0.5f;
              } else if (eye.hasValue) {
                ray.end.z += 0.5f * eye.z;
              }
              const auto level = readMapInt(state, "m_iUpgradeLevel", 1);
              const char* muzzleName = level == 3 ? "rocket_l" : level == 2 ? "muzzle_l" : "muzzle";
              const auto muzzle = sentryLaserAttachments.find(path + ":" + muzzleName);
              if (muzzle != sentryLaserAttachments.end()
                  && static_cast<std::size_t>(muzzle->second.bone) < pose.boneModelMatrices.size()) {
                const auto muzzleLocal = tf2::native::multiplyTransforms(
                  pose.boneModelMatrices[static_cast<std::size_t>(muzzle->second.bone)], muzzle->second.local);
                const auto muzzleWorld = tf2::native::multiplyTransforms(world, muzzleLocal);
                ray.start = {muzzleWorld[3], muzzleWorld[7], muzzleWorld[11]};
              }
              const auto end = g_chaseCollisionWorld.empty() ? ray.end
                : tf2::native::traceCollisionHull(g_chaseCollisionWorld, ray).endPosition;
              tf2::native::FxRibbon laser;
              laser.a[0] = emitter[3]; laser.a[1] = emitter[7]; laser.a[2] = emitter[11];
              laser.b[0] = end.x; laser.b[1] = end.y; laser.b[2] = end.z;
              laser.color[0] = 1.0f; laser.color[1] = 0.08f; laser.color[2] = 0.04f; laser.color[3] = 0.75f;
              laser.width = 0.8f;
              sentryLasers.push_back(laser);
              if (!captureFramePath.empty()) {
                traceFmt("map: sentry laser entity=%d target=%zu start=%.2f,%.2f,%.2f end=%.2f,%.2f,%.2f",
                  prop.entityIndex, target, laser.a[0], laser.a[1], laser.a[2], end.x, end.y, end.z);
              }
            }
          }
          const auto attachment = sapperAttachments.find(path);
          if (attachment != sapperAttachments.end()
              && static_cast<std::size_t>(attachment->second.bone) < pose.boneModelMatrices.size()) {
            std::array<float, 12> world;
            std::copy_n(prop.localPositionRows, world.size(), world.begin());
            const auto local = tf2::native::multiplyTransforms(
              pose.boneModelMatrices[static_cast<std::size_t>(attachment->second.bone)], attachment->second.local);
            sapperWorld.emplace(static_cast<std::size_t>(prop.entityIndex), tf2::native::multiplyTransforms(world, local));
          }
          if (pose.bindPose || pose.skinMatrices.empty()
              || pose.skinMatrices.size() > tf2::native::kMaxSkinningBones) {
            traceFmt("map: locker pose refused entity=%d sequence=%d reason=%s",
              prop.entityIndex, request.sequence, pose.reason.c_str());
            if (path == "models/props_well/main_entrance_door.mdl"
                || path == "models/props_gameplay/door_slide_large_dynamic.mdl"
                || path == "models/props_gameplay/door_slide_small_dynamic.mdl") {
              for (std::size_t row = 0; row < 3; ++row) {
                auto* basis = prop.localPositionRows + 4 * row;
                std::rotate(basis, basis + 1, basis + 3);
              }
            }
            continue;
          }
          prop.boneOffset = static_cast<std::uint32_t>(entityBoneMatrices.size());
          prop.boneCount = static_cast<std::uint16_t>(pose.skinMatrices.size());
          prop.skinningEnabled = true;
          if (path == "models/props_gameplay/resupply_locker.mdl" && !pose.skinMatrices.empty()) {
            // Cancel spurious root-bone -90deg X rotation from poseToBone[0] so the
            // resupply locker stays upright inside spawn instead of lying horizontally
            // through adjacent walls, while preserving relative door open animations.
            const auto& r0 = pose.skinMatrices[0]; // column-major 4x4
            std::array<float, 16> invR0{};
            invR0[0] = r0[0]; invR0[1] = r0[4]; invR0[2] = r0[8];  invR0[3] = 0.0f;
            invR0[4] = r0[1]; invR0[5] = r0[5]; invR0[6] = r0[9];  invR0[7] = 0.0f;
            invR0[8] = r0[2]; invR0[9] = r0[6]; invR0[10] = r0[10]; invR0[11] = 0.0f;
            invR0[12] = -(invR0[0] * r0[12] + invR0[4] * r0[13] + invR0[8] * r0[14]);
            invR0[13] = -(invR0[1] * r0[12] + invR0[5] * r0[13] + invR0[9] * r0[14]);
            invR0[14] = -(invR0[2] * r0[12] + invR0[6] * r0[13] + invR0[10] * r0[14]);
            invR0[15] = 1.0f;
            for (const auto& sm : pose.skinMatrices) {
              std::array<float, 16> fixed{};
              for (int col = 0; col < 4; ++col) {
                for (int row = 0; row < 4; ++row) {
                  float sum = 0.0f;
                  for (int k = 0; k < 4; ++k) sum += invR0[k * 4 + row] * sm[col * 4 + k];
                  fixed[col * 4 + row] = sum;
                }
              }
              entityBoneMatrices.push_back(fixed);
            }
          } else {
            entityBoneMatrices.insert(entityBoneMatrices.end(), pose.skinMatrices.begin(), pose.skinMatrices.end());
          }
          if (!captureFramePath.empty()) {
            traceFmt("map: %s pose entity=%d sequence=%d cycle=%.5f bones=%u frame=%d/%d source=%s",
              building ? "building" : "locker",
              prop.entityIndex, request.sequence, request.cycle, static_cast<unsigned>(prop.boneCount),
              pose.frame, pose.frameCount, request.hasCycle ? "cycle" : "elapsed");
            if (building && request.pose.hasAim) {
              traceFmt("map: building aim entity=%d yaw=%.2f pitch=%.2f grid=%d",
                prop.entityIndex, request.pose.aimYaw, request.pose.aimPitch, pose.poseGridApplied ? 1 : 0);
            }
          }
        }
        const auto submittedEnd = mapNetworkDraws.begin() + static_cast<std::ptrdiff_t>(mapNetworkSubmitted);
        const auto keptEnd = std::remove_if(mapNetworkDraws.begin(), submittedEnd, [&](auto& prop) {
          const auto parent = sapperParents.find(static_cast<std::size_t>(prop.entityIndex));
          if (parent == sapperParents.end()) return false;
          const auto world = sapperWorld.find(parent->second);
          if (world == sapperWorld.end()) return true;
          const auto& matrix = world->second;
          std::copy(matrix.begin(), matrix.end(), prop.localPositionRows);
          resolveLeafCube(matrix[3], matrix[7], matrix[11], prop);
          traceFmt("map: sapper attached entity=%d parent=%zu", prop.entityIndex, parent->second);
          return false;
        });
        mapNetworkSubmitted = static_cast<std::size_t>(keptEnd - mapNetworkDraws.begin());
        mapNetworkDraws.erase(keptEnd, mapNetworkDraws.end());
        const auto shieldCount = std::min(sentryShields.size(),
          renderer.mapStaticPropInstanceCapacityLimit - staticPropDrawn - mapNetworkSubmitted);
        mapNetworkDraws.insert(mapNetworkDraws.end(), sentryShields.begin(),
          sentryShields.begin() + static_cast<std::ptrdiff_t>(shieldCount));
        mapNetworkSubmitted += shieldCount;
        sm5T4 = pacingNowMs();
        sm5AnimDrawsMs = sm5T4 - sm5T3;
        renderer.setEntityBoneMatrices(entityBoneMatrices);
        renderer.setEntityModelTime(sceneTickKnown && g_playback.tickRate > 0.0
          ? static_cast<double>(sceneTick) / g_playback.tickRate : 0.0);
        // T62: with the instance-id view armed the map models were withheld
        // (idPassWithholdsProps), so the whole vector is empty and this merge is a
        // no-op; the iterator form is kept so the ordinary path still honours the
        // instance-capacity read.
        draws.insert(draws.end(), mapNetworkDraws.begin(),
          idPassWithholdsProps ? mapNetworkDraws.begin()
                               : mapNetworkDraws.begin() + static_cast<std::ptrdiff_t>(mapNetworkSubmitted));
        // T105/task-37 Half B: the per-instance lighting trace follows the
        // capture frame, not the first frame that happens to reach this code.
        //
        // Before this the trace ran on every playback frame and deduped on the
        // printed text, so its 16 lines were spent on world props during the
        // demo's opening frames and a capture-frame player could never appear --
        // which is why every earlier leaf trace reads as props and nothing else.
        // The arm below is the same condition the capture itself uses a few
        // hundred lines further down (armed, tick reached), so the trace and the
        // written frame are the same iteration's work: the draw list built above
        // is what the capture draws.
        //
        // THE FILTER IS THE PLAYER BODIES AND THEIR HELD WEAPONS, and it is
        // built here rather than from silhouettes for the reason the previous
        // version of this comment gave: the overlay pass that produces them runs
        // after this update. But "no filter" was not the same thing as "the
        // players will be there". The trace prints in draw order and the draw
        // list is map models, then props, then items, then bodies -- measured on
        // cp_process_f12 tick 600, the unfiltered run spent all 16 lines on
        // ammopack/medkit props (indices 47..244) and never reached a body. The
        // card asks for one player indoors and one outdoors, so the filter names
        // exactly what that reading needs and nothing else: every draw whose
        // entity is a player body, plus every draw that rides on one (the held
        // weapon inherits its body's cube at the push site below, so a weapon
        // line and a body line are one leaf read twice, which is worth seeing).
        //
        // The set is filled from the same candidate list the draw loop walks and
        // with the same three-way player test that loop uses, so the filter
        // cannot disagree with what was drawn.
        std::unordered_set<std::uint16_t> traceEntities;
        if (captureArmed && captureTick >= 0
            && static_cast<std::int64_t>(g_playback.tick) >= captureTick) {
          for (const auto& traceCandidate : drawCandidates) {
            const bool tracePlayer = traceCandidate.className.find("Player") != std::string::npos
              || traceCandidate.className.find("TFPlayer") != std::string::npos
              || traceCandidate.playerClassFallback;
            if (tracePlayer && traceCandidate.entityIndex >= 0
                && traceCandidate.entityIndex <= 0xffff) {
              traceEntities.insert(static_cast<std::uint16_t>(traceCandidate.entityIndex));
            }
          }
          // The held weapons ride in the same set: the attach draw is the body's
          // leaf read a second time (it copies the body's cube at the push site
          // below), and printing both is how that claim stays checkable.
          for (const auto& traceHeld : heldWeaponEntities) {
            if (traceHeld >= 0 && traceHeld <= 0xffff) {
              traceEntities.insert(static_cast<std::uint16_t>(traceHeld));
            }
          }
          renderer.armModelLightingTrace(
            static_cast<std::int64_t>(g_playback.tick), traceEntities);
        }
        // ---- P4: the Ubercharge / crit look on bodies --------------------------
        // An ubered player's body, weapons and cosmetics are drawn in the team's
        // metal colour; a crit-boosted player's ACTIVE weapon glows. The instance
        // colour is a factor on the albedo (lerp(c, texel*c, c.a) in the entity
        // pixel shader), so this is a multiply. Owned items are found through
        // their own m_hOwnerEntity. Without --gameplay-fx no instance is touched.
        if (tf2::native::main_internal::g_cliGameplayFx && g_gameplayFxReadingValid) {
          const unsigned fxParts = tf2::native::main_internal::g_cliGameplayFxParts;
          std::size_t fxUberTinted = 0;
          std::size_t fxCritTinted = 0;
          const double cloakTime = g_playback.tickRate > 0.0
            ? resolvedSceneTick / g_playback.tickRate : -1.0;
          for (auto& fxDraw : draws) {
            if (fxDraw.entityIndex < 0 || fxDraw.mapStaticProp) continue;
            const tf2::native::FxPlayer* fxPlayer = g_gameplayFxReading.player(fxDraw.entityIndex);
            bool fxOwned = false;
            if (fxPlayer == nullptr
                && static_cast<std::size_t>(fxDraw.entityIndex) < currentEntityStates.size()) {
              const std::int32_t fxOwner = tf2::native::fxOwnerEntity(
                currentEntityStates[static_cast<std::size_t>(fxDraw.entityIndex)]);
              fxPlayer = fxOwner >= 0 ? g_gameplayFxReading.player(fxOwner) : nullptr;
              fxOwned = fxPlayer != nullptr;
            }
            if (fxPlayer == nullptr) continue;
            if ((fxParts & tf2::native::main_internal::kGameplayFxPartCloak) != 0u
                && cloakTime >= 0.0 && !idPassWithholdsProps) {
              const float invis = tf2::native::spyCloakInvisibility(*fxPlayer, cloakTime);
              // Source observer visibility cap (tf_teammate_max_invis).
              fxDraw.cloakOpacity = 1.0f - (std::min)(invis, 0.95f);
              if (invis > 0.0f) {
                traceFmt("cloak: world tick=%d owner=%d draw=%d opacity=%.4f",
                  resolvedSceneTick, fxPlayer->entity, fxDraw.entityIndex, fxDraw.cloakOpacity);
              }
            }
            if ((fxParts & tf2::native::main_internal::kGameplayFxPartUber) != 0u) {
              const tf2::native::FxTint fxTint = tf2::native::uberBodyTint(*fxPlayer, g_gameplayFxReading.tick);
              if (fxTint.active) {
                for (int channel = 0; channel < 3; ++channel) fxDraw.color[channel] *= fxTint.rgb[channel];
                ++fxUberTinted;
                continue;
              }
            }
            if ((fxParts & tf2::native::main_internal::kGameplayFxPartKritz) != 0u && fxOwned
                && fxPlayer->activeWeapon == fxDraw.entityIndex) {
              const tf2::native::FxTint fxTint = tf2::native::critWeaponTint(*fxPlayer, g_gameplayFxReading.tick);
              if (fxTint.active) {
                for (int channel = 0; channel < 3; ++channel) fxDraw.color[channel] *= fxTint.rgb[channel];
                ++fxCritTinted;
              }
            }
          }
          const std::string fxTintLine = "fx: tint uber=" + std::to_string(fxUberTinted)
            + " crit=" + std::to_string(fxCritTinted);
          if (fxTintLine != g_gameplayFxLastTintLine) {
            g_gameplayFxLastTintLine = fxTintLine;
            traceFmt("%s tick=%d", fxTintLine.c_str(), static_cast<int>(g_gameplayFxReading.tick));
          }
        }
        renderer.setEntityModelInstances(draws);
        if (worldDebugView == tf2::native::kWorldDebugViewPropId) {
          // D-21: how many props the renderer gave an exact one-byte id (and
          // how many the 255 ceiling refused). Gated, so no ordinary trace moves.
          traceFmt("D-21: prop-id assigned=%zu overflow=%zu",
            renderer.worldPropIdInstanceCount(), renderer.worldPropIdOverflowCount());
        }
        // T85 P0: LAYER C'S LEDGER. The instance update is the last place an
        // entity can disappear between the draw list and the GPU, and until this
        // change every reason it could disappear was a bare `continue`. The
        // four rejection counters are the difference between "the frame is
        // short" and "the frame is short because a key was missing / a buffer
        // was bad / a matrix was non-finite / the 96-instance budget ran out".
        // missingMesh is the one this task is judged on: it must stay 0 on the
        // reference recording, including after any eviction.
        // T85 P0 (lead review, point 2): deferredNotResident is layer A's own
        // published deferral seen at the instance stage, kept apart from
        // missingMesh so the m8 detector ("submitted a key, drew nothing") stays
        // sharp: a deferred model is a bounded decision, a missing mesh is a hole.
        // T85 P0 (lead review: "instance refuses must be a closed account"): `submitted`
        // is how many draw instances the stage handed over; accepted + the four refusal
        // counters must add up to it exactly. `slots` is NOT that number -- it counts one
        // instance row per material run (packed.size()), so accepted==slots is false for
        // every multi-run model and a sum-against-slots assertion is a tautology trap.
        traceFmt("budget: instances capacity=%zu submitted=%zu accepted=%zu slots=%zu rejected=missingMesh:%zu,deferredNotResident:%zu,badMesh:%zu,nonFinite:%zu,budget:%zu",
          renderer.entityModelInstanceCapacityLimit, draws.size() - staticPropDrawn - mapNetworkSubmitted,
          renderer.entityModelInstanceCount(),
          renderer.entityModelInstanceSlotCount(),
          renderer.entityModelInstanceRejectedMissingMesh(),
          renderer.entityModelInstanceRejectedDeferredNotResident(),
          renderer.entityModelInstanceRejectedBadMesh(),
          renderer.entityModelInstanceRejectedNonFinite(),
          renderer.entityModelInstanceRejectedBudget());
        traceFmt("budget: mapModels meshCapacity=%zu resident=%zu instanceCapacity=%zu submitted=%zu accepted=%zu rejected=%zu",
          renderer.mapStaticPropMeshCapacityLimit, renderer.mapStaticPropMeshCount(),
          renderer.mapStaticPropInstanceCapacityLimit, staticPropDrawn + mapNetworkSubmitted,
          renderer.mapStaticPropInstanceCount(), renderer.mapStaticPropInstanceRejected());
        // T85 P0 review B3/B4: settle the eviction books BEFORE the ledger, so an
        // eviction created by this frame's uploads (world, overlay or attach) has
        // already unpublished its path->key mapping and printed its NAMED line
        // ("budget: eviction key=... action=unpublish,resupply") by the time the
        // account below is printed. Doing it here and not only in the attach path
        // matters for builds where the attach does not run: a narrowed table still
        // has to report WHY a key left, not only that the counter moved.
        reconcileEvictedEntityMeshes();
        // T85 P0 review B3: layer B's settled reading for THIS frame, printed
        // after the instance upload and therefore after every upload site that
        // can change the table (world pass, overlay, attach). The startup print
        // ("gpu: reload-stage") is a snapshot of a table that is still filling, so
        // evictions/refusals there are structurally zero; a gate that read only
        // that print would assert on a constant. This is the LAST
        // "budget: meshTable" line of every frame, and it carries the refusal and
        // eviction counters as well as who owns the resident slots.
        traceFmt("budget: meshTable capacity=%zu resident=%zu evictions=%zu capacityRefusals=%zu reuploads=%zu resupply=%zu"
          " residentByPriority=player:%zu,weapon:%zu,overlay:%zu,prop:%zu,firstPersonOnly:%zu",
          renderer.entityModelMeshCapacity(), renderer.entityModelMeshCount(),
          renderer.entityModelMeshEvictions(), renderer.entityModelMeshCapacityRefusals(),
          renderer.entityModelMeshReuploads(), attachMeshResupply,
          renderer.entityModelMeshResident(tf2::native::EntityMeshPriority::PlayerBody),
          renderer.entityModelMeshResident(tf2::native::EntityMeshPriority::HeldWeapon),
          renderer.entityModelMeshResident(tf2::native::EntityMeshPriority::Overlay),
          renderer.entityModelMeshResident(tf2::native::EntityMeshPriority::WorldProp),
          renderer.entityModelMeshResident(tf2::native::EntityMeshPriority::Deferred));
        renderer.setEntityMarkers(fallbackMarkers);
        animationStats.boneMatricesUploaded = entityBoneMatrices.size();
        // What the renderer actually accepted, not what the caller offered: an
        // instance whose bone range ran past the uploaded buffer is drawn
        // unskinned, and only the renderer knows that.
        animationStats.gpuSkinnedInstances = renderer.entitySkinnedInstanceCount();
        animationStats.gpuBoneMatrices = renderer.entityBoneMatrixCount();
        // T61 diagnostic: what the renderer actually built from the draw list.
        // A range with no textureView is skipped by the entity pass, so a black
        // body with texturedRanges=0 means the material bind missed, not that
        // the shading is dark. This is printed here, after the upload, because
        // the counters describe the ranges the renderer made, not the caller's.
        traceFmt("scene: entityRanges ranges=%zu texturedRanges=%zu texturedInstances=%zu skinnedInstances=%zu meshes=%zu textures=%zu",
          renderer.entityModelDrawRangeCount(), renderer.entityModelTexturedRangeCount(),
          renderer.entityModelTexturedInstanceCount(), renderer.entitySkinnedInstanceCount(),
          renderer.entityModelMeshCount(), renderer.entityModelTextureCount());
        // N17 item 4: the entity pass silently skips a range with no material, so
        // ranges == texturedRanges + untextured. Name the untextured ones instead
        // of leaving the difference to arithmetic.
        if (renderer.entityModelUntexturedRangeCount() > 0) {
          traceFmt("scene: entityRanges untextured=%zu first=%s",
            renderer.entityModelUntexturedRangeCount(),
            renderer.entityModelFirstUntexturedRange().c_str());
        }
        animationStats.bindingsResolved = animationBindings.resolveCalls();
        animationStats.cacheHits = animationBindings.cacheHits();
        animationStats.archiveReads = animationBindings.archiveReads();
        traceFmt("scene: anim skinned=%zu bindPose=%zu matrices=%zu gpuSkin=%zu/%zu boneMismatch=%zu poseChanges=%zu targetInstances=%zu targetPose=%zu advances=%zu targetAdv=%zu cycle=%zu/%zu tick=%d status=%s reason=%s",
          animationStats.instancesSkinned, animationStats.instancesBindPose,
          animationStats.boneMatricesUploaded, animationStats.gpuSkinnedInstances,
          animationStats.gpuBoneMatrices, animationStats.boneCountMismatches,
          animationStats.poseChanges, animationStats.targetClassInstances,
          animationStats.targetPoseChanges,
          animationStats.frameAdvances, animationStats.targetAdvances,
          animationStats.cycleInstances, animationStats.cycleNonZero,
          static_cast<int>(resolvedSceneTick),
          animationStats.lastStatus.c_str(), animationStats.lastReason.c_str());
        // The witnesses on their own line. `any` is the entity whose uploaded
        // pose changed most often -- the picture that visibly moves. `target`
        // is the best weapon/projectile/wearable by frame cursor, with the
        // decoder's localFrame/sectionFrames so "the cursor moved but the pose
        // did not" names its own cause instead of looking like a wiring gap.
        traceFmt("scene: animwitness any=%s ent=%d seq=%d frame=%d/%d lf=%d/%d poseChanges=%zu seen=%zu target=%s ent=%d seq=%d frame=%d/%d lf=%d/%d seen=%zu",
          animationStats.witnessModel.empty() ? "-" : animationStats.witnessModel.c_str(),
          static_cast<int>(animationStats.witnessEntity), static_cast<int>(animationStats.witnessSequence),
          animationStats.witnessFrame, animationStats.witnessFrameCount,
          animationStats.witnessLocalFrame, animationStats.witnessSectionFrames,
          animationStats.witnessPoseChanges, animationStats.witnessObservations,
          animationStats.targetWitnessModel.empty() ? "-" : animationStats.targetWitnessModel.c_str(),
          static_cast<int>(animationStats.targetWitnessEntity), static_cast<int>(animationStats.targetWitnessSequence),
          animationStats.targetWitnessFrame, animationStats.targetWitnessFrameCount,
          animationStats.targetWitnessLocalFrame, animationStats.targetWitnessSectionFrames,
          animationStats.targetWitnessObservations);
        traceCheckpoint("scene: instances set");
        // ---- T52: the overlay's per-tick build --------------------------------
        // Built here, where the snapshot and the uploaded meshes are both already
        // in hand, and only on a tick the sampling policy selects. A skipped tick
        // does not clear the list: the overlay keeps drawing what it was last told,
        // which is what makes a stride a cost saving rather than a flicker.
        {
          const bool sampled = tf2::native::overlayTickSampled(overlaySampleTier, sceneTick);
          const bool needOverlayBuild = (g_overlayToggle.enabled() && sampled) || outlineChanged || traceActive();
          if (needOverlayBuild) {
            ++g_overlaySampledTicks;
            std::vector<tf2::native::OverlayEntitySample> samples = tf2::native::sampleOverlayEntities(
              currentEntityStates, demoNetworkSummary.serverClassSchemas,
              demoNetworkSummary.modelPrecache, tf2::native::OverlayEntityFilter::Players,
              nullptr, nullptr);
            // T52 A3b: THE SILHOUETTE FOLLOWS THE BODY.
            //
            // The world pass drops two kinds of entity before it draws anything
            // (main.cpp, the drawCandidates loop above): the player the relay
            // camera stands inside (T81), and every player the director hides as
            // a corpse (T66 rule 1). Both were still in this sample set, so the
            // overlay submitted silhouettes for entities the picture does not
            // contain -- drawn at bind pose, because the join below found no draw
            // -- and the reading blamed the skeleton for it. Drop the same
            // entities here, with the same two predicates, so the silhouette set
            // is a subset of the body set by construction rather than by luck.
            const std::size_t samplesSampled = samples.size();
            for (std::size_t i = 0; i < samples.size();) {
              const auto entityIndex = static_cast<std::int32_t>(samples[i].entityIndex);
              // U4 step 3: both panes' camera-hidden bodies, the same union the world
              // pass removes above -- the silhouette set has to stay a subset of the
              // body set, and with two panes there are two bodies to drop.
              const bool cameraHides =
                (g_spectateCameraHiddenEntity >= 0 && entityIndex == g_spectateCameraHiddenEntity)
                || (g_paneSplit && g_pane1CameraHiddenEntity >= 0
                    && entityIndex == g_pane1CameraHiddenEntity);
              const bool corpseHides =
                !g_spectateShowCorpses && g_spectateDirector.hidesModel(entityIndex);
              const bool pvsHides = entityIndex >= 0 && tf2::native::isEntityCulledOutOfPvs(
                g_recordingClassification, demoNetworkSummary, static_cast<std::size_t>(entityIndex),
                sceneTick, &sceneDormantByIndex, &currentEntityStates);
              if (cameraHides || corpseHides || pvsHides) {
                samples.erase(samples.begin() + static_cast<std::ptrdiff_t>(i));
              } else {
                ++i;
              }
            }
            if (samples.size() != samplesSampled) {
              traceFmt("overlay: corpseFilter removed=%zu samples=%zu kept=%zu",
                samplesSampled - samples.size(), samplesSampled, samples.size());
            }
            // WORLD FIRST, BIND SECOND, and the builder is told which is which
            // rather than being handed one merged set: the item records the
            // source, the line prints the split, and a future world pass that
            // draws player bodies moves every item from bind to world without a
            // code change here.
            std::vector<std::string> worldMeshes;
            worldMeshes.reserve(draws.size());
            for (const auto& draw : draws) worldMeshes.push_back(draw.cacheKey);
            tf2::native::OverlayDrawList list = tf2::native::buildOutlineDrawList(
              samples, worldMeshes, g_overlayBindMeshes, g_overlayToggle.enabled(), outlineDepthMode);
            // The pose the silhouettes are drawn at is the pose the MESH was drawn
            // at: the entity pass already resolved a transform per instance, and a
            // second resolution here would be a second answer to "where is
            // entity N". Matching by cache key is not enough -- two players of the
            // same class share one -- and matching by origin is not either, because
            // the silhouette's origin is copied from the draw it is meant to join:
            // the check could only ever pass where it was already known to pass. The
            // entity index is the identity both sides already carry.
            std::size_t poseJoinMissed = 0;
            for (auto& item : list.items) {
              bool joined = false;
              for (const auto& draw : draws) {
                if (draw.entityIndex < 0) continue;
                if (static_cast<std::uint16_t>(draw.entityIndex) != item.entityIndex) continue;
                item.skinned = draw.skinningEnabled;
                item.boneOffset = draw.boneOffset;
                item.boneCount = draw.boneCount;
                joined = true;
                break;
              }
              if (!joined) ++poseJoinMissed;
            }
            // T52 A3: THE LABEL FOLLOWS THE JOIN, NOT THE KEY MATCH.
            //
            // "World" is a claim about the pose the silhouette is DRAWN at, and that
            // pose comes from the bone range the loop above copies off the matching
            // draw. A world key that no draw matches (two players of one class, only
            // one of them inside the draw budget) is the world MESH drawn at bind
            // pose; calling it World would be the reading-disagrees-with-the-pixels
            // shape this feature keeps paying for. So: World only with a bone range,
            // Bind otherwise, and the two numbers still sum to "submitted".
            std::size_t poseWorldItems = 0;
            std::size_t poseBindItems = 0;
            for (auto& item : list.items) {
              const bool posed = item.poseSource == tf2::native::OverlayPoseSource::World
                && item.skinned && item.boneCount > 0;
              if (posed) {
                ++poseWorldItems;
              } else {
                if (item.poseSource == tf2::native::OverlayPoseSource::World) {
                  item.poseSource = tf2::native::OverlayPoseSource::Bind;
                }
                ++poseBindItems;
              }
            }
            outlineStats.lastSubmitted = list.items.size();
            outlineStats.lastRed = list.submittedByTeam[1];
            outlineStats.lastBlue = list.submittedByTeam[2];
            outlineStats.lastUnknown = list.submittedByTeam[0];
            outlineStats.lastNoMesh = list.rejectedNoMesh;
            outlineStats.lastNoOrigin = list.rejectedNoOrigin;
            outlineStats.lastDisabled = list.rejectedDisabled;
            outlineStats.lastPoseWorld = poseWorldItems;
            outlineStats.lastPoseBind = poseBindItems;
            outlineStats.lastJoinMissed = poseJoinMissed;
            outlineStats.lastSamples = samples.size();
            // Where the region comes from, set with the list so the pass and the reading
            // cannot disagree about which rule produced the box.
            renderer.setOverlayVertexExtent(outlineVertexExtent);
            renderer.setOverlayDrawList(list);
            ++g_overlayFramesWithList;
          }
        }
      } else {
        renderer.setEntityBoneMatrices({});
        renderer.setEntityModelInstances({});
        renderer.setEntityMarkers({});
      }
