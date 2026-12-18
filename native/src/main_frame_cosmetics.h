// Extracted from main_frame_entities.h (architecture modularization)
        if (tf2::native::main_internal::g_cliCosmetics && sceneTickResolved) {
          tf2::native::WearableTableRequest cosmeticRequest;
          cosmeticRequest.tick = resolvedSceneTick;
          cosmeticRequest.schema = itemSchema.get();
          cosmeticRequest.assetRootValid = assets.valid();
          cosmeticRequest.schemaError = itemSchemaStatus;
          cosmeticRequest.allowOwnerGenerationChange =
            (g_recordingClassification.kind == tf2::native::DemoRecordingKind::Pov);
          cosmeticRequest.includeHalloween = tf2::native::main_internal::g_cliHalloweenCosmetics;
          const double cosLookStartMs = g_perfScene.active ? tf2::native::main_internal::traceNowMs() : 0.0;
          static std::int32_t cachedCosmeticTick = -2;
          static bool cachedCosmeticAllowGen = false;
          static bool cachedCosmeticHalloween = true;
          static const void* cachedCosmeticSchema = nullptr;
          static bool cachedCosmeticRootValid = false;
          static tf2::native::WearableInstanceTable cachedCosmeticTable;
          if (cachedCosmeticTick != resolvedSceneTick
              || cachedCosmeticAllowGen != cosmeticRequest.allowOwnerGenerationChange
              || cachedCosmeticHalloween != cosmeticRequest.includeHalloween
              || cachedCosmeticSchema != static_cast<const void*>(cosmeticRequest.schema)
              || cachedCosmeticRootValid != cosmeticRequest.assetRootValid) {
            cachedCosmeticTable = tf2::native::buildWearableInstanceTableFromStates(
              demoNetworkSummary, cosmeticRequest, currentEntityStates, resolvedSceneTick, true);
            cachedCosmeticTick = resolvedSceneTick;
            cachedCosmeticAllowGen = cosmeticRequest.allowOwnerGenerationChange;
            cachedCosmeticHalloween = cosmeticRequest.includeHalloween;
            cachedCosmeticSchema = static_cast<const void*>(cosmeticRequest.schema);
            cachedCosmeticRootValid = cosmeticRequest.assetRootValid;
          }
          const tf2::native::WearableInstanceTable& cosmeticTable = cachedCosmeticTable;
          if (g_perfScene.active) {
            g_perfScene.attachLookupMs += tf2::native::main_internal::traceNowMs() - cosLookStartMs;
          }
          cosmeticExamined = cosmeticTable.counters.examined;
          cosmeticRenderable = cosmeticTable.counters.renderable;
          cosmeticWorldRenderable = cosmeticTable.counters.drawPathWorld;
          auto& drawnBodyEntities = scratchDrawnBodyEntities;
          drawnBodyEntities.clear();
          for (const auto& body : drawCandidates) {
            if (!body.transform.hasOrigin || body.viewModelSkipped) continue;
            const bool bodyIsPlayer = body.className.find("Player") != std::string::npos
              || body.className.find("TFPlayer") != std::string::npos
              || body.playerClassFallback;
            if (bodyIsPlayer) {
              const std::int32_t bodyEnt = static_cast<std::int32_t>(body.entityIndex);
              drawnBodyEntities.insert(bodyEnt);
              if (attachOwnerVisibility.find(bodyEnt) == attachOwnerVisibility.end()) {
                attachOwnerVisibility[bodyEnt] = classifyAttachOrigin(bodyEnt, body.transform.origin);
              }
            }
          }
          auto& rankedCosmetics = scratchRankedCosmetics;
          rankedCosmetics.clear();
          for (std::size_t rowIdx = 0; rowIdx < cosmeticTable.rows.size(); ++rowIdx) {
            const auto& row = cosmeticTable.rows[rowIdx];
            if (!row.renderable || row.path != tf2::native::WearableDrawPath::World) continue;
            const std::int32_t ownerIndex = row.attribution.ownerIndex;
            if (ownerIndex < 0 || drawnBodyEntities.count(ownerIndex) == 0) {
              ++cosmeticNoOwnerBody;
              continue;
            }
            if (hasPlaceholder(row.model.path)) {
              ++cosmeticTemplateRefused;
              continue;
            }
            const auto visIt = attachOwnerVisibility.find(ownerIndex);
            const auto vis = visIt != attachOwnerVisibility.end() ? visIt->second : std::pair<int, float>{2, 0.0f};
            rankedCosmetics.push_back({rowIdx, vis.first, vis.second, ownerIndex});
          }
          std::stable_sort(rankedCosmetics.begin(), rankedCosmetics.end(),
            [](const RankedCosmetic& lhs, const RankedCosmetic& rhs) {
              if (lhs.tier != rhs.tier) return lhs.tier < rhs.tier;
              if (lhs.distSq != rhs.distSq) return lhs.distSq < rhs.distSq;
              return lhs.ownerIndex < rhs.ownerIndex;
            });
          for (const auto& rankedRow : rankedCosmetics) {
            const auto& row = cosmeticTable.rows[rankedRow.rowIdx];
            const std::int32_t ownerIndex = rankedRow.ownerIndex;
            CosmeticDraw cosmetic;
            cosmetic.ownerEntityIndex = ownerIndex;
            cosmetic.wearableEntityIndex = row.entityIndex;
            cosmetic.modelPath = row.model.path;
            cosmetic.body = row.body;
            cosmetic.skin = row.skin;
            if (row.model.hasItemDefinitionIndex) {
              cosmeticItemsByOwner[ownerIndex].push_back(row.model.itemDefinitionIndex);
            }
            if (interactivePlayback) {
              std::string normalizedPath;
              bool deferred = false;
              const bool resolvedFast = tryResolveAttachMeshFast(
                cosmetic.modelPath, cosmeticMeshBooks, cosmeticMeshTried,
                cosmetic.cacheKey, normalizedPath, deferred, true);
              if (g_perfScene.active && !cosmetic.modelPath.empty()) ++g_perfScene.attachCalls;
              if (!resolvedFast && deferred) {
                pendingSceneAttach.push_back({
                  cosmetic.modelPath, std::move(normalizedPath),
                  tf2::native::EntityMeshPriority::WorldProp, "cosmetic", true,
                  ownerIndex, rankedRow.tier, rankedRow.distSq});
              }
            } else {
              cosmetic.cacheKey = supplyAttachMesh(
                cosmetic.modelPath, cosmeticMeshBooks, cosmeticMeshTried,
                tf2::native::EntityMeshPriority::WorldProp, "cosmetic");
            }
            if (cosmetic.cacheKey.empty()) {
              ++cosmeticNoMesh;
              continue;
            }
            const auto familyCount = entitySkinFamilyCountByKey.find(cosmetic.cacheKey);
            if (familyCount != entitySkinFamilyCountByKey.end()) {
              cosmetic.familyCount = familyCount->second;
            }
            cosmeticOwnedEntities.insert(row.entityIndex);
            cosmeticsByOwner[ownerIndex].push_back(std::move(cosmetic));
          }
          for (const auto& entry : cosmeticsByOwner) {
            cosmeticDemand += entry.second.size();
          }
          // BUDGET, task-41. A cosmetic joins the PLAYER draw group -- it is part
          // of a body, not scenery -- but it may never take a slot from a body:
          // the bodies keep exactly the player budget they had before this feature
          // existed, and the pieces take what is left of the frame's draw budget
          // AFTER the held weapons have taken theirs. That is what the props give
          // up. So the populations lose in a fixed order -- bodies, then weapons,
          // then cosmetics, then props -- and a body is never dropped in favour of
          // a hat. A piece that finds no slot is counted in cosmeticOverBudget
          // rather than silently vanishing.
          cosmeticBudget = std::min(cosmeticDemand, propBudget);
          propBudget -= cosmeticBudget;
        }
