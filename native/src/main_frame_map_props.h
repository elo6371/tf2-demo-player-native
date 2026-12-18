// Extracted from main_frame_entities.h (architecture modularization)
        static std::unordered_map<std::uint16_t, std::string> cachedMapNetPathByModelIdx;
        static std::size_t cachedMapNetPrecacheCount = static_cast<std::size_t>(-1);
        static std::size_t cachedMapNetPathsCount = static_cast<std::size_t>(-1);
        static std::uintptr_t cachedMapNetDemoPtr = 0;
        if (cachedMapNetPrecacheCount != demoNetworkSummary.modelPrecache.size()
            || cachedMapNetPathsCount != mapNetworkModelPaths.size()
            || cachedMapNetDemoPtr != reinterpret_cast<std::uintptr_t>(demoNetworkSummary.modelPrecache.empty() ? nullptr : &*demoNetworkSummary.modelPrecache.begin())) {
          cachedMapNetPathByModelIdx.clear();
          for (const auto& [mid, rawPath] : demoNetworkSummary.modelPrecache) {
            const auto normP = tf2::native::normalizeModelPath(rawPath);
            if (mapNetworkModelPaths.count(normP)) cachedMapNetPathByModelIdx.emplace(mid, normP);
          }
          cachedMapNetPrecacheCount = demoNetworkSummary.modelPrecache.size();
          cachedMapNetPathsCount = mapNetworkModelPaths.size();
          cachedMapNetDemoPtr = reinterpret_cast<std::uintptr_t>(demoNetworkSummary.modelPrecache.empty() ? nullptr : &*demoNetworkSummary.modelPrecache.begin());
        }
        const bool verifyRenderTrack = tf2::native::main_internal::traceActive();
        for (std::size_t entity = 0; entity < currentEntityStates.size(); ++entity) {
          const auto& state = currentEntityStates[entity];
          if (state.classId < 0) continue;
          auto* track = renderSample(entity);
          if (track && verifyRenderTrack
              && (track->modelIndex != readMapInt(state, "m_nModelIndex", -1)
                  || track->effects != readMapInt(state, "m_fEffects", 0))) {
            traceFmt("render-track: mismatch field=model-effects slot=%zu tick=%d", entity, sceneTick);
            track = nullptr;
          }
          const auto modelIndex = track ? track->modelIndex : readMapInt(state, "m_nModelIndex", -1);
          if (modelIndex < 0 || modelIndex > 0xffff) continue;
          const auto cachedNetIt = cachedMapNetPathByModelIdx.find(static_cast<std::uint16_t>(modelIndex));
          if (cachedNetIt == cachedMapNetPathByModelIdx.end()) continue;
          const std::string& path = cachedNetIt->second;
          const bool building = path.rfind("models/buildables/", 0) == 0;
          bool sapper = false;
          if (building) {
            const auto classIndex = static_cast<std::size_t>(state.classId);
            if (classIndex >= demoNetworkSummary.serverClassSchemas.size()) continue;
            const auto& name = demoNetworkSummary.serverClassSchemas[classIndex].name;
            sapper = name == "CObjectSapper";
            if (name != "CObjectSentrygun" && name != "CObjectDispenser"
                && name != "CObjectTeleporter" && name != "CObjectSapper") continue;
          }
          mapNetworkEntities.insert(entity);
          bool exemptPovStatic = false;
          if (g_recordingClassification.kind == tf2::native::DemoRecordingKind::Pov
              && state.classId >= 0) {
            const std::size_t classIndex = static_cast<std::size_t>(state.classId);
            if (classIndex < demoNetworkSummary.serverClassSchemas.size()) {
              exemptPovStatic = tf2::native::isStaticMapObjectClass(
                demoNetworkSummary.serverClassSchemas[classIndex].name);
            }
          }
          if (!exemptPovStatic
              && (!tf2::native::entityDormantShouldDraw(sceneDormantByIndex, entity)
                  || tf2::native::isEntityCulledOutOfPvs(g_recordingClassification, demoNetworkSummary,
                       entity, sceneTick, &sceneDormantByIndex, &currentEntityStates))) {
            ++mapNetworkHidden;
            continue;
          }
          const bool hasCachedFields = entity < entityFieldCache.size();
          const auto renderMode = hasCachedFields
            ? (entityFieldCache.fields(entity).hasRenderMode ? entityFieldCache.fields(entity).renderMode : std::int64_t{0})
            : readMapInt(state, "m_nRenderMode", 0);
          float clrRgba[4]{1.0f, 1.0f, 1.0f, 1.0f};
          std::uint8_t clrAlpha = 255u;
          const bool hasClrRender = readClrRenderRgba(state, clrRgba, clrAlpha);
          if (renderMode == 10 || (renderMode != 0 && hasClrRender && clrAlpha == 0)) {
            ++mapNetworkHidden;
            continue;
          }
          if (building && (readMapInt(state, "m_bCarried", 0) != 0
              || readMapInt(state, "m_bPlacing", 0) != 0)) {
            ++mapNetworkHidden;
            continue;
          }
          const std::int64_t effVal = track ? track->effects
            : (hasCachedFields ? (entityFieldCache.fields(entity).hasEffects ? entityFieldCache.fields(entity).effects : std::int64_t{0})
                               : readMapInt(state, "m_fEffects", 0));
          if ((effVal & 0x20) != 0) { ++mapNetworkHidden; continue; }
          const auto meshIndex = staticPropMeshByPath.find(path);
          if (meshIndex == staticPropMeshByPath.end()) { ++mapNetworkMissing; continue; }
          const auto& mesh = staticPropMeshes[meshIndex->second];
          std::array<float, 12> matrix{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
          std::string reason;
          if (sapper) {
            const auto parent = readMapInt(state, "m_hBuiltOnEntity", -1);
            const auto handle = parent >= 0 && (parent & 0x7ff) != 0x7ff ? parent
              : readMapInt(state, "moveparent", readMapInt(state, "m_hMoveParent", -1));
            if (handle <= 0 || (handle & 0x7ff) == 0x7ff || (handle & 0x7ff) == static_cast<std::int64_t>(entity)) continue;
            sapperParents.emplace(entity, static_cast<std::size_t>(handle & 0x7ff));
          }
          bool parentDormant = false;
          {
            std::size_t walk = entity;
            for (std::size_t depth = 0; depth < 32; ++depth) {
              const auto pHandle = walk < entityFieldCache.size()
                ? (entityFieldCache.fields(walk).hasMoveParent ? entityFieldCache.fields(walk).moveParent : std::int64_t{-1})
                : readMapInt(currentEntityStates[walk], "moveparent", readMapInt(currentEntityStates[walk], "m_hMoveParent", -1));
              const auto pBits = static_cast<std::uint32_t>(pHandle);
              if (pHandle < 0 || pBits == 0x1fffffu || pBits == UINT32_MAX) break;
              const std::size_t pIdx = static_cast<std::size_t>(pBits & 0x7ffu);
              if (pIdx >= currentEntityStates.size()) break;
              if (!exemptPovStatic && !tf2::native::entityDormantShouldDraw(sceneDormantByIndex, pIdx)) {
                parentDormant = true;
                break;
              }
              walk = pIdx;
            }
          }
          if (parentDormant) {
            ++mapNetworkHidden;
            continue;
          }
          if (!sapper && !tf2::native::resolveEntityWorldMatrix(currentEntityStates, entity, matrix, reason, true)) {
            ++mapNetworkPoseRefused;
            traceFmt("map: model pose-refused entity=%zu path=%s reason=%s", entity, path.c_str(), reason.c_str());
            continue;
          }
          // T62: a map model has no id in this pass (it is named by the
          // world-prop view, not this one), so submitting it here paints an
          // opaque block over the body the frame is measuring. Withheld, counted.
          if (idPassWithholdsProps) {
            ++idPassWithheldMapModels;
            continue;
          }
          tf2::native::EntityModelDrawInstance draw;
          draw.entityIndex = static_cast<std::int32_t>(entity);
          draw.cacheKey = mesh.cacheKey;
          draw.mapStaticProp = true;
          draw.sourceModelSpace = true;
          // The local matrix already includes the live map-space translation.
          // Keep the outer origin at zero: its -center/-minZ terms normalize
          // that map-space result exactly once.
          draw.hasLocalMatrix = true;
          if (building) {
            const auto* value = tf2::native::findPropertyCandidate(state, "m_flModelScale");
            const float scale = value && value->type == tf2::native::SendPropType::Float
                && std::isfinite(value->x) && value->x > 0.0f
              ? value->x : readMapInt(state, "m_bMiniBuilding", 0) != 0 ? 0.75f : 1.0f;
            for (std::size_t i = 0; i < matrix.size(); ++i) {
              if (i % 4 != 3) matrix[i] *= scale;
            }
          }
          std::copy(matrix.begin(), matrix.end(), draw.localPositionRows);
          // Y-up animated door models (e.g. main_entrance_door.mdl, door_slide_large_dynamic.mdl)
          // author both VVD bind vertices and bone[0] in Y-up model space (hull = (z, x, y)).
          // Compose the model-to-Source basis permutation inside the already Source-space world matrix.
          if (path == "models/props_well/main_entrance_door.mdl"
              || path == "models/props_gameplay/door_slide_large_dynamic.mdl") {
            // Both doors author VVD in Y-up space where +VVD X->+Source Y, +VVD Y->+Source Z, +VVD Z->+Source X.
            for (std::size_t row = 0; row < 3; ++row) {
              auto* basis = draw.localPositionRows + 4 * row;
              std::rotate(basis, basis + 1, basis + 3);
            }
          }
          // Map-model VVD positions are Source Z-up, including animated props
          // and cap-point holograms; STUDIOHDR_FLAGS_STATIC_PROP does not select
          // a coordinate system. The player's historical permutation is not
          // applicable to this model bank.
          const auto skin = readMapInt(state, "m_nSkin", 0);
          const auto body = readMapInt(state, "m_nBody", 0);
          draw.body = body >= 0 && static_cast<std::uint64_t>(body) <= UINT32_MAX
            ? static_cast<std::uint32_t>(body) : 0u;
          draw.skinFamily = tf2::native::effectiveSkinFamily(
            std::max(1u, mesh.skinFamilies.skinFamilyCount),
            skin >= 0 && static_cast<std::uint64_t>(skin) <= UINT32_MAX ? static_cast<std::uint32_t>(skin) : 0u);
          if (hasClrRender && (clrAlpha < 255u || (clrRgba[0] + clrRgba[1] + clrRgba[2]) > 0.0f)) {
            draw.color[0] = clrRgba[0];
            draw.color[1] = clrRgba[1];
            draw.color[2] = clrRgba[2];
            draw.color[3] = renderMode != 0 ? clrRgba[3] : 1.0f;
          } else {
            draw.color[0] = draw.color[1] = draw.color[2] = draw.color[3] = 1.0f;
          }
          if (tf2::native::main_internal::traceActive()) {
            traceFmt("map: model entity=%zu path=%s skin=%u body=%u origin=%.2f,%.2f,%.2f parent=%lld",
              entity, path.c_str(), draw.skinFamily, draw.body, matrix[3], matrix[7], matrix[11],
              static_cast<long long>(readMapInt(state, "moveparent", -1)));
          }
          // The leaf lookup takes the matrix's translation, not draw.origin: this
          // draw keeps origin at zero on purpose (the local matrix already
          // carries the map-space position) and asking the BSP about [0,0,0]
          // would resolve every map model to whatever leaf sits at the map
          // origin -- which is a real leaf, so it would answer with a cube and
          // look correct.
          resolveLeafCube(matrix[3], matrix[7], matrix[11], draw);
          mapNetworkDraws.push_back(std::move(draw));
        }
        if (sceneTickKnown && !idPassWithholdsProps
            && (demoNetworkSummary.projectileModelLimitTick < 0
                || sceneTick < demoNetworkSummary.projectileModelLimitTick)) {
          const auto fractionalSample = tf2::native::mapPlaybackTickToServerTick(
              demoNetworkSummary.packetServerTicks, demoNetworkSummary.packetServerTickKnown,
              g_playbackControl.fractionalTick());
          const double evalTick = fractionalSample.known
              ? fractionalSample.tick : static_cast<double>(sceneTick);
          const double tickInterval = g_playback.tickRate > 0.0
              ? (1.0 / g_playback.tickRate)
              : (1.0 / 66.6666667);
          for (const auto& entry : demoNetworkSummary.projectileModels) {
            const auto& rows = entry.second;
            const auto next = std::upper_bound(rows.begin(), rows.end(), evalTick,
              [](double tick, const tf2::native::ProjectileModelSample& row) {
                return tick < static_cast<double>(row.tick);
              });
            if (next == rows.begin()) continue;
            const auto& prevSample = *std::prev(next);
            if (prevSample.modelIndex == 0) continue;
            if (prevSample.spawnTick >= 0 && prevSample.hideSeconds > 0.0f) {
              const double ageSeconds =
                (evalTick - static_cast<double>(prevSample.spawnTick)) * tickInterval;
              if (ageSeconds < static_cast<double>(prevSample.hideSeconds)) continue;
            }
            std::array<float, 12> renderMatrix = prevSample.matrix;
            if (next != rows.end() && next->modelIndex == prevSample.modelIndex
                && next->classId == prevSample.classId && next->tick > prevSample.tick) {
              const double spanTicks = static_cast<double>(next->tick - prevSample.tick);
              if (spanTicks <= 66.0) {
                const double dx = static_cast<double>(next->matrix[3] - prevSample.matrix[3]);
                const double dy = static_cast<double>(next->matrix[7] - prevSample.matrix[7]);
                const double dz = static_cast<double>(next->matrix[11] - prevSample.matrix[11]);
                const double dist = std::sqrt(dx * dx + dy * dy + dz * dz);
                const double maxStep = 4000.0 * spanTicks * tickInterval;
                if (dist <= maxStep) {
                  const double frac = (evalTick - static_cast<double>(prevSample.tick)) / spanTicks;
                  tf2::native::interp_quat::slerpTransformRows(
                    prevSample.matrix.data(), next->matrix.data(), frac, renderMatrix.data());
                  if (dist >= 1.0 && prevSample.classId >= 0
                      && static_cast<std::size_t>(prevSample.classId) < demoNetworkSummary.serverClassSchemas.size()) {
                    const auto& projCls = demoNetworkSummary.serverClassSchemas[static_cast<std::size_t>(prevSample.classId)].name;
                    if (projCls == "CTFProjectile_SentryRocket" || projCls == "CTFProjectile_Rocket") {
                      const double invDist = 1.0 / dist;
                      const double fx = dx * invDist, fy = dy * invDist, fz = dz * invDist;
                      const double dotFwd = static_cast<double>(renderMatrix[0]) * fx
                        + static_cast<double>(renderMatrix[4]) * fy
                        + static_cast<double>(renderMatrix[8]) * fz;
                      if (dotFwd < 0.85) {
                        constexpr float kRadToDeg = 57.295779513f;
                        const float yaw = static_cast<float>(std::atan2(fy, fx)) * kRadToDeg;
                        const float pitch = static_cast<float>(std::atan2(-fz, std::hypot(fx, fy))) * kRadToDeg;
                        const float originZero[3] = {0.0f, 0.0f, 0.0f};
                        const float velAngles[3] = {pitch, yaw, 0.0f};
                        tf2::native::EntityModelWorldMap unitWorld{};
                        unitWorld.horizontalScale = 1.0f;
                        unitWorld.zScale = 1.0f;
                        tf2::native::EntityModelInstanceRows velRows{};
                        if (tf2::native::buildEntityModelInstanceRows(
                              originZero, velAngles, true, unitWorld, velRows, true)) {
                          for (int r = 0; r < 3; ++r) {
                            renderMatrix[r * 4 + 0] = velRows.positionRows[r * 4 + 0];
                            renderMatrix[r * 4 + 1] = velRows.positionRows[r * 4 + 1];
                            renderMatrix[r * 4 + 2] = velRows.positionRows[r * 4 + 2];
                          }
                        }
                      }
                    }
                  }
                }
              }
            }
            const auto precache = demoNetworkSummary.modelPrecache.find(prevSample.modelIndex);
            if (precache == demoNetworkSummary.modelPrecache.end()) continue;
            const auto path = tf2::native::normalizeModelPath(precache->second);
            const auto found = staticPropMeshByPath.find(path);
            if (found == staticPropMeshByPath.end()) continue;
            const auto& mesh = staticPropMeshes[found->second];
            tf2::native::EntityModelDrawInstance draw;
            draw.entityIndex = entry.first;
            draw.cacheKey = mesh.cacheKey;
            draw.mapStaticProp = true;
            draw.sourceModelSpace = true;
            draw.hasLocalMatrix = true;
            std::copy(renderMatrix.begin(), renderMatrix.end(), draw.localPositionRows);
            draw.body = prevSample.body;
            draw.skinFamily = tf2::native::effectiveSkinFamily(
              std::max(1u, mesh.skinFamilies.skinFamilyCount), prevSample.skin);
            draw.color[0] = draw.color[1] = draw.color[2] = draw.color[3] = 1.0f;
            resolveLeafCube(renderMatrix[3], renderMatrix[7], renderMatrix[11], draw);
            mapNetworkDraws.push_back(std::move(draw));
            traceFmt("projectile: model entity=%u path=%s sceneTick=%d sampleTick=%d origin=%.2f,%.2f,%.2f",
              static_cast<unsigned>(entry.first), path.c_str(), sceneTick, prevSample.tick,
              renderMatrix[3], renderMatrix[7], renderMatrix[11]);
          }
        }
        traceFmt("scene: mapModels observed=%zu submitted=%zu hidden=%zu missingMesh=%zu poseRefused=%zu",
          mapNetworkEntities.size(), mapNetworkDraws.size(), mapNetworkHidden, mapNetworkMissing, mapNetworkPoseRefused);
        if (idPassWithholdsProps) {
          traceFmt("scene: idPass withheld mapModels=%zu: the instance-id view paints"
                   " only instances that carry an id", idPassWithheldMapModels);
        }
        // The cap is a reading, not a constant: when the request loop fills it,
        // the player-class sweep below never runs and every player silently
        // vanishes while the instance count still looks healthy. Publish the
        // resolver counters that make that starvation visible.
        const auto& resolverStats = tf2::native::lastResolverStats();
        traceFmt("scene: buildInstances=%zu requests=%zu states=%zu scanned=%zu classLookups=%zu cap=256",
          modelInstances.size(), resolverStats.instanceRequests, currentEntityStates.size(),
          resolverStats.fallbackEntitiesScanned, resolverStats.classLookups);
        auto& draws = scratchEntityDraws;
        auto& fallbackMarkers = scratchFallbackMarkers;
        auto& entityBoneMatrices = scratchEntityBoneMatrices;
        draws.clear();
        fallbackMarkers.clear();
        entityBoneMatrices.clear();
        if (animationStats.hasObservedTick && sceneTick < animationStats.lastObservedTick) {
          animationStats = AnimationSceneStats{};
          // D-26 item 1: the pure phase is a function of the tick and the
          // read-only load-time track in demoNetworkSummary, so a backwards
          // seek cannot reset it. Keep the legacy clear only on the OFF path:
          // there the per-player clocks would integrate across the seek and
          // report a cycle the new run never produced, and clearing them is
          // what keeps the default pins byte-identical.
          if (!tickPhasePure) playerAnimationRuntimes.clear();
        }
