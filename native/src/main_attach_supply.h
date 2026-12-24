// Modularized from main.cpp: Attach mesh supply, VTF decode, material painting, async commit
  const auto viewModelWeaponRefusalText = [&]() -> std::string {
    std::string text;
    for (std::size_t index = 0; index < viewModelWeaponStats.refusalCounts.size(); ++index) {
      const std::size_t count = viewModelWeaponStats.refusalCounts[index];
      if (count == 0) continue;
      if (!text.empty()) text += ",";
      text += tf2::native::viewModelWeaponBodyRefusalName(
        static_cast<tf2::native::ViewModelWeaponBodyRefusal>(index));
      text += ":";
      text += std::to_string(count);
    }
    return text.empty() ? std::string("-") : text;
  };
  struct PreparedEntityMesh {
    std::string path;
    std::string cacheKey;
    std::vector<tf2::native::ModelDrawVertex> vertices;
    StagedMeshVertices stagedVertices;
    // T60: one draw run per mesh material slot, in bind-pose vertex order. The
    // renderer binds one texture per run; without this a model with six meshes
    // and four materials is one draw with one texture.
    std::vector<tf2::native::ModelMeshMaterialRun> runs;
    // Paint resolution for this model, filled from its MDL texture table. The
    // empty materialVtfPath means the model ships no readable main texture and
    // the draw loop keeps the world atlas for its instances.
    std::vector<std::string> materialCandidates;
    std::string materialName;
    std::string materialVmtPath;
    std::string materialVtfPath;
    std::size_t textureSlots = 0;
    std::size_t textureNamesRead = 0;
    // T60: the tables the paint path needs after the loader's metadata is gone.
    // A copy, not a reference: the request's metadata is consumed when its
    // vertices are moved out.
    tf2::native::ModelMetadata::SkinFamilyTable skinFamilies;
    std::vector<std::vector<std::string>> textureCandidates;
    // One entry per (material slot, skin family) whose VMT+VTF read. The upload
    // stage decodes these one at a time; the renderer keys them by the pair.
    struct PaintedSlot {
      std::uint32_t materialSlot = 0;
      std::uint32_t skinFamily = 0;
      std::string vmtPath;
      std::string vtfPath;
      std::uint32_t materialFlags = 0;
      std::string secondVtfPath;
      tf2::native::VmtMaterialProxy proxy;
    };
    std::vector<PaintedSlot> paintedSlots;
    // T85 P0: which budget layer this model belongs to (entity_mesh_budget.h).
    // Carried on the prepared model so the three upload sites can hand the
    // renderer the delivery priority without classifying the path again -- and so
    // the ledger can say WHICH kind of model the budget spent a slot on.
    tf2::native::EntityMeshPriority priority = tf2::native::EntityMeshPriority::WorldProp;
  };
  std::vector<PreparedEntityMesh> preparedEntityMeshes;
  MeshStagingFile meshStagingFile;
  const auto stagePreparedMesh = [&](PreparedEntityMesh& mesh) {
    if (persistent.render.preset == tf2::native::QualityPreset::LowMemory
        && !meshStagingFile.stage(mesh.vertices, mesh.stagedVertices)) {
      traceFmt("gpu: mesh staging fallback key=%s", mesh.cacheKey.c_str());
    }
  };
  // Map-owned models have their own bounded residency and instance allowance;
  // they never take a player's or held weapon's slot or overwrite its path key.
  std::vector<PreparedEntityMesh> staticPropMeshes;
  std::unordered_map<std::string, tf2::native::ModelAttachment> sapperAttachments;
  std::unordered_map<std::string, tf2::native::ModelAttachment> sentryLaserAttachments;
  constexpr char sentryShieldPath[] = "models/buildables/sentry_shield.mdl";
  std::vector<std::uint8_t> skyboxStaticProps;
  std::unordered_map<std::string, std::size_t> staticPropMeshByPath;
  std::unordered_set<std::string> mapNetworkModelPaths;
  std::unordered_set<std::string> projectileModelPaths;
  std::size_t staticPropModelCandidates = 0;
  std::size_t staticPropModelsPrepared = 0;
  // The overlay's own bind-pose player meshes. Separate list so the world pass's
  // model count stays the number other tasks read (see the preparation site).
  std::vector<PreparedEntityMesh> overlayBindMeshes;
  std::unordered_map<std::string, std::string> entityMeshKeyByPath;
  // T83 B1: the same table under the NORMALISED spelling, for the attach's own
  // lookups only. Deliberately a second map rather than extra keys in the one
  // above: that one is read by the draw stage ("if the path is known, take the
  // key from the table" -- the body-key and instance-key sites in the draw
  // loop), so widening it would let a spelling alias decide which cache key a
  // world instance is drawn with. That is a change to frames other gates pin,
  // made by a task that is not about those frames.
  //
  // What it is for: a held weapon's path arrives from m_iWorldModelIndex through
  // the demo's precache table, while a prepared path comes from the asset list.
  // They agree in every recording measured here, but if they ever did not, the
  // attach would rebuild and re-upload a mesh the world pass had already
  // uploaded -- and re-uploading one cache key drops the textures already
  // attached to it (native_renderer_entity.cpp), i.e. a correctly painted gun
  // would quietly go unpainted. Matching a mesh by its own identity rather than
  // by a string spelling is the cheap way to make that impossible.
  std::unordered_map<std::string, std::string> entityMeshKeyByNormalizedPath;
  // T83 B1: the models the third-person attach supplies for ITSELF.
  //
  // A held weapon's world model is not guaranteed to be one of the world pass's
  // prepared meshes: preparation walks the demo's last-state asset list in
  // entity order and stops at 64, so a weapon entity past that cut never gets a
  // mesh and the hand is drawn empty. Measured on pl_upward: pyro's
  // c_flamethrower and spy's c_letranger were not in the set at all while
  // sniper's c_sniperrifle happened to land inside it.
  //
  // These live in their OWN list for the same reason overlayBindMeshes does --
  // the world pass's model count ("gpu: models done N uploaded=M") is a number
  // other tasks assert against, and a fix for this must not move it.
  std::vector<PreparedEntityMesh> attachEntityMeshes;
  // The paths this stage has already asked about, normalised. A model that
  // cannot be prepared is asked about once, not once per frame.
  // task-41: ONE implementation, TWO owners. The books are per owner because the
  // weapon ledger's balance equation
  //   requested == resolvedFromWorld + uploaded + refused + retrySkipped + unresolvedPath
  // is asserted by gates that must not move when a cosmetic is switched on: a
  // shared counter would make `--cosmetics basic` change a weapon reading, and the
  // two populations would then be indistinguishable in the one place a reviewer
  // asks "what did this stage actually build".
  struct MeshSupplyBooks {
    std::size_t requests = 0;
    std::size_t resolvedFromWorld = 0;
    std::size_t retrySkipped = 0;
    std::size_t unresolvedPath = 0;
    std::size_t supplied = 0;
    std::size_t refused = 0;
  };
  MeshSupplyBooks attachMeshBooks;
  MeshSupplyBooks cosmeticMeshBooks;
  std::unordered_set<std::string> attachMeshTried;
  // A cosmetic model and a weapon model are different populations with different
  // failure modes, so each keeps its own "asked already" set: a path refused for
  // one must not be silently skipped for the other.
  std::unordered_set<std::string> cosmeticMeshTried;
  std::size_t attachMeshSupplied = 0;
  std::size_t attachMeshRefused = 0;
  // T85 P0 (lead m01475): the mesh source's COVERAGE books, next to its churn
  // books. `supplied` fell 23 -> 13 between the frozen exe and this one; a raw
  // count cannot say whether the difference is "the world pass already had it"
  // (free) or "this frame has no mesh" (a regression). Every request now leaves
  // through exactly one named exit, so
  //   requested == resolvedFromWorld + uploaded + refused + retrySkipped + unresolvedPath
  // and uploaded + resolvedFromWorld is the frame's real "how many weapon world
  // models the picture has" number. resolvedFromWorld > 0 is the prepare-stage
  // priority budget doing its job, not a missing mesh.
  // 2026-12-07 (outline triage): four counters stood here as mirrors of the books
  // above, and NOTHING incremented them -- the coverage line printed requested=0
  // resolvedFromWorld=0 beside uploaded=6, so the gate's own balance assertion read
  // 235 violations on a ledger that was balanced all along. The books are the one
  // ledger; the duplicate is gone rather than being wired twice.
  // T85 P0 review B4: evicted meshes whose path this stage had already marked
  // "tried" are re-supplied on a later frame, and this counts that churn. Without
  // the unpublish below, an eviction is permanent loss: the mapping in
  // entityMeshKeyByPath resolves a dead key, and attachMeshTried refuses to ask
  // again, so the hand stays empty for the rest of the run even though the table
  // has room. Non-zero here means the policy spent a mesh and the attach bought
  // it back -- visible work, not a silent hole.
  std::size_t attachMeshResupply = 0;
  // How many skin families each prepared mesh actually has. The draw stage needs
  // it to ask for a family that exists (material_slot_resolution.h): a one-family
  // model drawn for BLU asked for family 1, resolved nothing, and its instances
  // fell back to the world atlas.
  std::unordered_map<std::string, std::uint32_t> entitySkinFamilyCountByKey;
  // T105: how many texture slots each prepared mesh actually PAINTED. The draw
  // stage below multiplies every entity instance by a team colour, and that
  // multiplication was only ever meant for a mesh with no texture at all (see
  // the draw site's note). A painted mesh already carries its team colour in the
  // skin family -- family 0 is red, family 1 is blu -- so painting it again with
  // 0.86,0.28,0.22 turned every player into a flat red/blue silhouette. Measured
  // on pl_upward_f12 tick 0: the Scout's shirt texel is 131,41,46 in the raw
  // texel view and 113,11,10 in the shaded frame, which is that texel times
  // exactly that tint. Keyed like entitySkinFamilyCountByKey so the draw stage
  // can answer the question with the same key it already holds.
  std::unordered_map<std::string, std::uint32_t> entityPaintedSlotCountByKey;
  // T105 follow-up: the draw stage's key is the demo's spelling of the path, the
  // paint stage's key is the prepared mesh's; they agreed for the startup models
  // and a frame still counted 35 fallback instances, so the tint is looked up by
  // NORMALISED MODEL PATH when the key misses. Measured, not assumed: the first
  // capture after this was added read fallback=0 and the ledger below empty.
  std::unordered_map<std::string, std::uint32_t> entityPaintedSlotCountByNormalizedPath;
  // T105: which models still take the fallback tint, by (player|prop):path, so a
  // nonzero fallback is a NAME instead of a number.
  std::unordered_map<std::string, std::size_t> entityTintFallbackKeyCounts;
  // T83: the two tables the third-person weapon attach needs after the loader's
  // metadata is gone, keyed the same way the meshes are. The hold point is an
  // ATTACHMENT when the model ships one and a BONE otherwise, so both are kept:
  // measured on eight of the nine player models, attachments named weapon_bone
  // exist on scout(16->bone 23), soldier(->24), pyro(5->25) and spy(->22), while
  // a BONE named weapon_bone exists on all of them, parented to bip_hand_R. The
  // name is what makes this a rule rather than a table: the ninth (demo) is only
  // reachable through the VPK, so it is covered by the bone half of the same rule.
  std::unordered_map<std::string, std::vector<tf2::native::ModelAttachment>> entityAttachmentsByCacheKey;
  std::unordered_map<std::string, std::vector<std::string>> entityBoneNamesByCacheKey;
  std::unordered_map<std::string, std::vector<tf2::native::ModelBodyPart>> entityBodyPartsByCacheKey;
  std::unordered_map<int, std::uint32_t> tracedPlayerBodies;
  // task-41: the wearable side of the bone merge -- each resident model's own
  // render bones with their inverse binds, in vertex bone-index order. Filled by
  // rememberEntityRig beside the two tables above (they come from the same
  // metadata) and erased with them on eviction, so a key that resolves can never
  // name a rig that was dropped.
  std::unordered_map<std::string, std::vector<tf2::native::WearableBoneBinding>>
    entityWearableBindingsByCacheKey;
  const auto rememberEntityRig = [&](const std::string& cacheKey, const tf2::native::ModelMetadata& metadata,
      tf2::native::EntityMeshPriority priority) {
    std::vector<std::string> boneNames;
    boneNames.reserve(metadata.bones.size());
    for (const auto& bone : metadata.bones) boneNames.push_back(bone.name);
    entityBoneNamesByCacheKey[cacheKey] = std::move(boneNames);
    entityAttachmentsByCacheKey[cacheKey] = metadata.attachments;
    if (priority == tf2::native::EntityMeshPriority::PlayerBody && !metadata.bodyParts.empty()) {
      entityBodyPartsByCacheKey[cacheKey] = metadata.bodyParts;
    }
    // task-41: a cosmetic needs the model's OWN inverse binds to place its bones
    // on the owner's skeleton, and the loader's metadata is gone by the time the
    // draw loop runs. Kept only when the switch is on: an `off` run must not pay
    // for a table nothing reads.
    const bool bonemergedWeaponBones = std::any_of(
      metadata.bones.begin(), metadata.bones.end(),
      [](const auto& b) {
        return b.name == "weapon_bone_L" || b.name == "bip_hand_L" || b.name == "bip_hand_R"
          || b.name == "bip_lowerArm_L" || b.name == "bip_lowerArm_R";
      });
    if (tf2::native::main_internal::g_cliCosmetics || bonemergedWeaponBones) {
      entityWearableBindingsByCacheKey[cacheKey] =
        tf2::native::wearableBoneBindings(metadata.bones);
    }
  };
  // Drops every path->key mapping whose VALUE is an evicted key, and forgets the
  // attach's trial mark for that path, so the next frame re-resolves, re-builds
  // and re-uploads the model (counted, never silent). Also drops the cached rig
  // tables for the dead key. Called right after every upload site: an eviction is
  // only ever created by an upload, so the books are settled in the same step.
  const auto reconcileEvictedEntityMeshes = [&]() {
    std::vector<std::string> evicted = renderer.takeEvictedEntityModelMeshKeys();
    for (const std::string& victim : evicted) {
      for (auto it = entityMeshKeyByPath.begin(); it != entityMeshKeyByPath.end();) {
        if (it->second != victim) { ++it; continue; }
        const std::string normalizedVictim = tf2::native::normalizeModelPath(it->first);
        if (!normalizedVictim.empty()) attachMeshTried.erase(normalizedVictim);
        it = entityMeshKeyByPath.erase(it);
      }
      for (auto it = entityMeshKeyByNormalizedPath.begin(); it != entityMeshKeyByNormalizedPath.end();) {
        if (it->second != victim) { ++it; continue; }
        attachMeshTried.erase(it->first);
        entityPaintedSlotCountByNormalizedPath.erase(it->first);
        it = entityMeshKeyByNormalizedPath.erase(it);
      }
      for (auto it = attachEntityMeshes.begin(); it != attachEntityMeshes.end();) {
        if (it->cacheKey != victim) { ++it; continue; }
        it = attachEntityMeshes.erase(it);
      }
      entitySkinFamilyCountByKey.erase(victim);
      entityPaintedSlotCountByKey.erase(victim);
      entityAttachmentsByCacheKey.erase(victim);
      entityBoneNamesByCacheKey.erase(victim);
      entityBodyPartsByCacheKey.erase(victim);
      entityWearableBindingsByCacheKey.erase(victim);
      ++attachMeshResupply;
      traceFmt("budget: eviction key=%s action=unpublish,resupply", victim.c_str());
    }
  };

  // T85 P0 (lead review, point 2): NORMALISED paths of models layer A deferred
  // (not admitted by the 64-slot budget, or admitted but unbuildable). The draw
  // loop consults this so a short frame can say which of its two causes it had:
  // the budget's own published deferral, or a key with no mesh at all.
  std::unordered_set<std::string> prepareDeferredPaths;
  // Paint accounting for the window title: how many prepared models reached a
  // readable VTF, and how many of those became a GPU texture.
  std::size_t entityMaterialResolvedModels = 0;
  std::size_t entityMaterialUploadedModels = 0;
  // T60: how many (model, material slot, skin family) textures actually reached
  // the GPU. The reading that replaced "1" -- the single slot-0 paint.
  std::size_t entityPaintedSlotCount = 0;
  // T105: the two halves of the tint decision, counted per drawn instance. A
  // gate asserts white>0 and fallback==0 for a frame with a player in it; the
  // negative control (--entity-tint-mutation) puts the team tint back and the
  // same reading goes red. Kept as a pair because either number alone is a
  // number with no contrast behind it.
  std::size_t entityTintWhiteInstances = 0;
  std::size_t entityTintFallbackInstances = 0;
  // T105: an instance the draw stage hands over but layer A deferred is not
  // resident, so it paints no pixel. Counting it as "took the tint" made the
  // fallback number describe a draw that never happened (measured: 35 of 96 on
  // pl_upward_f12 tick 0, all item/buildable models). Counted apart.
  std::size_t entityTintDeferredInstances = 0;
  // T105 draw stage: how many player instances --entity-bind-pose-mutation forced to
  // bind pose. The switch separates "the soup holds a slab" from "the bones fold the
  // soup into a slab"; a run where the control never fired would look exactly like a
  // run where it fired and changed nothing, so the count travels with the flag.
  std::size_t entityBindPoseMutationInstances = 0;
  // N17 item 3 positive control: draws whose bodygroup selector was overridden by
  // TF2_NATIVE_BODY_MUTATION. The selector's own effect has to be a pixel reading,
  // not a range count -- a count says the run was filtered, not that the picture
  // followed -- so the control changes the value the draw carries and counts the
  // draws it touched. Zero on every natural run.
  std::size_t entityBodyMutationInstances = 0;
  // One flag per prepared mesh, in the same order, so --dump-entity-materials
  // can say which models reached a GPU texture and which did not.
  std::vector<char> entityMaterialUploadFlags;
  const double stage2EntityStartMs = tf2::native::main_internal::traceNowMs();
  if (assets.valid()) {
    modelRenderRequests = tf2::native::ModelLoader::buildRenderRequests(
      assets, demoNetworkSummary.assetReferences, itemSchema.get(), &modelRequestStats);
    std::vector<tf2::native::AssetReference> classFallbacks;
    for (std::int64_t tfClass = 1; tfClass <= 9; ++tfClass) {
      tf2::native::AssetReference fallback;
      fallback.hasModelPath = true;
      fallback.modelPath = tf2::native::EntityModelResolver::defaultPlayerModelPath(tfClass);
      classFallbacks.push_back(std::move(fallback));
    }
    auto classRequests = tf2::native::ModelLoader::buildRenderRequests(
      assets, classFallbacks, itemSchema.get(), nullptr);
    // Scene lookup needs the request identity and resolution, while mesh
    // preparation owns the geometry and its source files.
    std::vector<tf2::native::ModelRenderRequest> meshSource;
    meshSource.reserve(modelRenderRequests.size() + classRequests.size());
    for (auto& request : modelRenderRequests) {
      auto inspection = std::exchange(request.inspection, {});
      meshSource.push_back(request);
      meshSource.back().inspection = std::move(inspection);
    }
    const auto firstClassRequest = meshSource.size();
    for (auto& request : classRequests) meshSource.push_back(std::move(request));
    // T85 P0: LAYER A IS A BUDGET, NOT A FIRST-COME-FIRST-SERVED CUT.
    //
    // Until this change the loop below walked the demo's asset list in entity
    // order and stopped at 64. A model that sorted past that cut had no mesh at
    // all, and the world pass spent its slots on whatever the demo happened to
    // list first -- on the reference recording that was world props and
    // first-person rigs, while c_flamethrower, c_sapper_xmas and
    // c_shogun_warhorn (all models/weapons/**) had nothing.
    //
    // The capacity stays 64: raising it is the fix the handoff rejects, because
    // it only moves the cut. What changes is who gets the slots and what happens
    // to the rest:
    //   * the candidates are ADMITTED by delivery priority (entity_mesh_budget.h):
    //     player bodies, then held-weapon world models, then everything else,
    //     then first-person-only geometry that can never draw third person;
    //   * a candidate that does not fit is DEFERRED, not refused -- it keeps its
    //     place in the ledger and the attach's on-demand supply can still build
    //     it, and the renderer's cache now admits it by the same priority;
    //   * the ledger is printed ("budget: prepare"), so "the hand is empty"
    //     stops being an unexplained count.
    const std::size_t kPrepareCapacity =
      (persistent.render.preset == tf2::native::QualityPreset::LowMemory) ? 64u : 160u;
    struct PrepareCandidate {
      std::size_t requestIndex = 0;
      tf2::native::EntityMeshPriority priority = tf2::native::EntityMeshPriority::WorldProp;
    };
    std::vector<PrepareCandidate> prepareCandidates;
    {
      std::unordered_set<std::string> seenKeys;
      prepareCandidates.reserve(meshSource.size());
      for (std::size_t requestIndex = 0; requestIndex < meshSource.size(); ++requestIndex) {
        const auto& request = meshSource[requestIndex];
        if (!request.renderable || request.inspection.viewModelPathDetected) continue;
        if (!seenKeys.insert(request.cacheKey).second) continue;
        prepareCandidates.push_back(PrepareCandidate{
          requestIndex, tf2::native::classifyEntityMeshPath(request.modelPath)});
      }
    }
    std::size_t prepareAdmittedByPriority[tf2::native::kEntityMeshPriorityCount] = {0, 0, 0, 0, 0};
    std::size_t prepareDeferredByPriority[tf2::native::kEntityMeshPriorityCount] = {0, 0, 0, 0, 0};
    std::size_t prepareDeferred = 0;
    std::size_t prepareAdmitted = 0;
    std::vector<char> prepareIsAdmitted(prepareCandidates.size(), 0);
    {
      std::vector<std::size_t> admissionOrder(prepareCandidates.size());
      for (std::size_t i = 0; i < admissionOrder.size(); ++i) admissionOrder[i] = i;
      std::stable_sort(admissionOrder.begin(), admissionOrder.end(),
        [&prepareCandidates](std::size_t left, std::size_t right) {
          const auto leftRank = static_cast<std::size_t>(prepareCandidates[left].priority);
          const auto rightRank = static_cast<std::size_t>(prepareCandidates[right].priority);
          if (leftRank != rightRank) return leftRank < rightRank;
          return left < right;  // same priority: the demo's own order decides
        });
      for (const std::size_t candidate : admissionOrder) {
        const auto rank = tf2::native::entityMeshPriorityIndex(prepareCandidates[candidate].priority);
        if (prepareAdmitted < kPrepareCapacity) {
          prepareIsAdmitted[candidate] = 1;
          ++prepareAdmitted;
          ++prepareAdmittedByPriority[rank];
        } else {
          ++prepareDeferred;
          ++prepareDeferredByPriority[rank];
          const std::string normalizedDeferred = tf2::native::normalizeModelPath(
            meshSource[prepareCandidates[candidate].requestIndex].modelPath);
          if (!normalizedDeferred.empty()) prepareDeferredPaths.insert(normalizedDeferred);
        }
      }
    }
    std::unordered_set<std::string> preparedKeys;
    preparedEntityMeshes.reserve(kPrepareCapacity);
    std::size_t prepareBuildFailed = 0;
    struct ParallelEntityBuild {
      bool meshOk = false;
      std::string meshError;
      bool runsOk = false;
      bool bodygroupsFallbackTrace = false;
      std::string bodygroupsError;
      std::string runsError;
      std::vector<tf2::native::ModelMeshMaterialRun> runs;
    };
    std::vector<std::size_t> admittedCandidateIndices;
    admittedCandidateIndices.reserve(kPrepareCapacity);
    for (std::size_t candidateIndex = 0; candidateIndex < prepareCandidates.size(); ++candidateIndex) {
      if (prepareIsAdmitted[candidateIndex]) admittedCandidateIndices.push_back(candidateIndex);
    }
    std::vector<ParallelEntityBuild> parallelEntityBuilds(admittedCandidateIndices.size());
    std::vector<std::string> warmAnimPaths;
    if (interactivePlayback && persistent.render.preset != tf2::native::QualityPreset::LowMemory) {
      warmAnimPaths.reserve(admittedCandidateIndices.size() + 9u);
      for (const std::size_t candidateIndex : admittedCandidateIndices) {
        if (prepareCandidates[candidateIndex].priority == tf2::native::EntityMeshPriority::HeldWeapon) {
          warmAnimPaths.push_back(meshSource[prepareCandidates[candidateIndex].requestIndex].modelPath);
        }
      }
      for (std::int64_t tfClass = 1; tfClass <= 9; ++tfClass) {
        warmAnimPaths.push_back(tf2::native::EntityModelResolver::defaultPlayerModelPath(tfClass));
      }
    }
    animationBindings.warm(warmAnimPaths);
    runParallelRange(admittedCandidateIndices.size(), [&](std::size_t, std::size_t begin, std::size_t end) {
      for (std::size_t idx = begin; idx < end; ++idx) {
        const auto candidateIndex = admittedCandidateIndices[idx];
        auto& request = meshSource[prepareCandidates[candidateIndex].requestIndex];
        auto& out = parallelEntityBuilds[idx];
        out.meshOk = tf2::native::ModelLoader::buildBindPoseMeshLod0(request.inspection.metadata, out.meshError);
        if (!out.meshOk || request.inspection.metadata.bindPoseVertices.size() < 3) continue;
        const auto priority = prepareCandidates[candidateIndex].priority;
        const bool bodygroupsWanted = priority == tf2::native::EntityMeshPriority::WorldProp
          || priority == tf2::native::EntityMeshPriority::PlayerBody;
        out.runsOk = tf2::native::ModelLoader::buildMaterialRuns(
          request.inspection.metadata, out.runs, out.runsError, bodygroupsWanted);
        if (!out.runsOk && bodygroupsWanted) {
          out.bodygroupsFallbackTrace = true;
          out.bodygroupsError = std::move(out.runsError);
          std::string withoutBodygroupsError;
          out.runsOk = tf2::native::ModelLoader::buildMaterialRuns(
            request.inspection.metadata, out.runs, withoutBodygroupsError, false);
          out.runsError = std::move(withoutBodygroupsError);
        }
      }
    });
    for (std::size_t idx = 0; idx < admittedCandidateIndices.size(); ++idx) {
      const std::size_t candidateIndex = admittedCandidateIndices[idx];
      auto& request = meshSource[prepareCandidates[candidateIndex].requestIndex];
      if (preparedKeys.count(request.cacheKey)) continue;
      auto& built = parallelEntityBuilds[idx];
      std::string meshError = std::move(built.meshError);
      if (!built.meshOk || request.inspection.metadata.bindPoseVertices.size() < 3) {
        if (meshError.empty()) meshError = "bind-pose LOD0 produced fewer than 3 vertices";
        traceFmt("prepare: build failed key=%s path=%s priority=%s reason=%s lod0Budget=%zu skipped=%zu",
          request.cacheKey.c_str(), request.modelPath.c_str(),
          tf2::native::entityMeshPriorityName(prepareCandidates[candidateIndex].priority),
          meshError.c_str(), request.inspection.metadata.bindPoseLod0Budget,
          request.inspection.metadata.bindPoseLod0Skipped);
        ++prepareBuildFailed;
        {
          const std::string normalizedFailed = tf2::native::normalizeModelPath(request.modelPath);
          if (!normalizedFailed.empty()) prepareDeferredPaths.insert(normalizedFailed);
        }
        continue;
      }
      PreparedEntityMesh prepared;
      prepared.path = request.modelPath;
      prepared.cacheKey = request.cacheKey;
      prepared.priority = prepareCandidates[candidateIndex].priority;
      prepared.vertices = std::move(request.inspection.metadata.bindPoseVertices);
      prepared.textureSlots = request.inspection.metadata.textureCount;
      prepared.textureNamesRead = request.inspection.metadata.textureNames.size();
      if (built.bodygroupsFallbackTrace) {
        traceFmt("gpu: entity mesh bodygroups-unavailable path=%s reason=%s",
          request.modelPath.c_str(), built.bodygroupsError.c_str());
      }
      if (!built.runsOk) {
        std::string runsError = std::move(built.runsError);
        // Review minor 3: a material-run failure is a build failure like any
        // other. Without this line built+failed < admitted and the ledger does
        // not balance, which is exactly what a budget account must never do.
        ++prepareBuildFailed;
        {
          const std::string normalizedSkipped = tf2::native::normalizeModelPath(request.modelPath);
          if (!normalizedSkipped.empty()) prepareDeferredPaths.insert(normalizedSkipped);
        }
        traceFmt("gpu: entity mesh skipped path=%s reason=%s", request.modelPath.c_str(), runsError.c_str());
        continue;
      }
      prepared.runs = std::move(built.runs);
      prepared.skinFamilies = request.inspection.metadata.skinFamilies;
      prepared.textureCandidates = request.inspection.metadata.textureCandidates;
      if (!request.inspection.metadata.textureCandidates.empty()) {
        prepared.materialCandidates = request.inspection.metadata.textureCandidates.front();
      }
      if (!prepared.materialCandidates.empty()) {
        prepared.materialName = prepared.materialCandidates.front();
      }
      preparedKeys.insert(request.cacheKey);
      entityMeshKeyByPath[request.modelPath] = request.cacheKey;
      // T83 B1: index the same mesh under the normalised spelling, in the table
      // the ATTACH reads -- never in the one the draw stage reads, for the reason
      // at that table's declaration. This is the bookkeeping that lets the attach
      // recognise a weapon the world pass already prepared instead of uploading
      // it a second time.
      {
        const std::string normalizedPrepared =
          tf2::native::normalizeModelPath(request.modelPath);
        if (!normalizedPrepared.empty()) {
          entityMeshKeyByNormalizedPath[normalizedPrepared] = request.cacheKey;
        }
      }
      entitySkinFamilyCountByKey[request.cacheKey] =
        static_cast<std::uint32_t>(prepared.skinFamilies.families.size());
      rememberEntityRig(request.cacheKey, request.inspection.metadata, prepared.priority);
      // A weapon can first appear as a standalone draw on a death tick.
      // Warm the binding while preparing the admitted mesh so that first draw
      // does not need to read and decode the model from the archive.
      if (interactivePlayback && prepared.priority == tf2::native::EntityMeshPriority::HeldWeapon
          && persistent.render.preset != tf2::native::QualityPreset::LowMemory) {
        tf2::native::AnimationInputStatus status;
        std::string reason;
        animationBindings.resolve(request.modelPath, status, reason);
        traceFmt("perf: weapon-animation-warm path=%s", request.modelPath.c_str());
      }
      stagePreparedMesh(prepared);
      preparedEntityMeshes.push_back(std::move(prepared));
    }
    // THE PREPARE LEDGER. One line, every number additive:
    //   candidates = every renderable model the demo named (both sources);
    //   admitted   = the ones the 64-slot budget let through, by priority;
    //   built      = the ones that produced a mesh (a build failure spends a
    //                slot's *permission*, not a slot);
    //   deferred   = admitted nowhere, still drawable on demand, with priorities;
    //   failed     = admitted but unbuildable, with the reason on its own line.
    // Before this line the only reading about layer A was a break statement.
    traceFmt("budget: prepare capacity=%zu candidates=%zu admitted=%zu built=%zu deferred=%zu failed=%zu"
      " admittedByPriority=player:%zu,weapon:%zu,overlay:%zu,prop:%zu,firstPersonOnly:%zu"
      " deferredByPriority=player:%zu,weapon:%zu,overlay:%zu,prop:%zu,firstPersonOnly:%zu",
      kPrepareCapacity, prepareCandidates.size(), prepareAdmitted, preparedEntityMeshes.size(),
      prepareDeferred, prepareBuildFailed,
      prepareAdmittedByPriority[0], prepareAdmittedByPriority[1], prepareAdmittedByPriority[2],
      prepareAdmittedByPriority[3], prepareAdmittedByPriority[4],
      prepareDeferredByPriority[0], prepareDeferredByPriority[1], prepareDeferredByPriority[2],
      prepareDeferredByPriority[3], prepareDeferredByPriority[4]);
    // THE OVERLAY'S OWN MESHES, kept in their OWN list.
    //
    // Not appended to preparedEntityMeshes, on purpose: that vector is the world
    // pass's model set and its size is a reading other tasks assert against
    // ("gpu: models done 59 uploaded=59"). Adding nine player models to it would
    // change a number that belongs to someone else while measuring this feature.
    // They are prepared here, uploaded in the same one-time block as the world
    // meshes, and counted on their own line.
    //
    // Why they exist at all is a reading, not a preference: on the reference
    // recording the entity pass prepares 59 models and the string "models/player"
    // appears ZERO times in a 33-second trace while 21 players are sampled per
    // frame. The outline was written to reuse the world pass's mesh, and on this
    // recording the world pass has none to reuse. See the report's "what the world
    // pass does not draw" section; when that is fixed these uploads retire by
    // themselves (poseSourceBind goes to 0 and a gate that asserted "bind > 0"
    // would be the thing that had to change).
    const std::size_t classCount = meshSource.size() > firstClassRequest
      ? meshSource.size() - firstClassRequest : 0;
    struct ParallelClassBuild {
      bool meshOk = true;
      std::string meshError;
      bool runsOk = false;
      std::string runsError;
      std::vector<tf2::native::ModelMeshMaterialRun> runs;
    };
    std::vector<ParallelClassBuild> parallelClassBuilds(classCount);
    runParallelRange(classCount, [&](std::size_t, std::size_t begin, std::size_t end) {
      for (std::size_t rel = begin; rel < end; ++rel) {
        auto& request = meshSource[firstClassRequest + rel];
        auto& out = parallelClassBuilds[rel];
        if (request.inspection.metadata.bindPoseVertices.size() < 3) {
          out.meshOk = tf2::native::ModelLoader::buildBindPoseMeshLod0(
            request.inspection.metadata, out.meshError);
          if (!out.meshOk || request.inspection.metadata.bindPoseVertices.size() < 3) continue;
        }
        out.runsOk = tf2::native::ModelLoader::buildMaterialRuns(
          request.inspection.metadata, out.runs, out.runsError);
      }
    });
    for (std::size_t rel = 0; rel < classCount; ++rel) {
      auto& request = meshSource[firstClassRequest + rel];
      auto& built = parallelClassBuilds[rel];
      if (!built.meshOk) {
        traceFmt("gpu: overlay mesh unavailable path=%s renderable=%d error=%s %s",
          request.modelPath.c_str(), request.renderable ? 1 : 0, built.meshError.c_str(),
          request.diagnostic.substr(0, 120).c_str());
        continue;
      }
      if (request.inspection.metadata.bindPoseVertices.size() < 3) {
        traceFmt("gpu: overlay mesh unavailable path=%s reason=no-bind-pose-vertices",
          request.modelPath.c_str());
        continue;
      }
      PreparedEntityMesh prepared;
      prepared.path = request.modelPath;
      prepared.cacheKey = request.modelPath + "#class-fallback";
      prepared.priority = tf2::native::EntityMeshPriority::Overlay;
      if (!built.runsOk) {
        traceFmt("gpu: overlay mesh skipped path=%s reason=%s",
          request.modelPath.c_str(), built.runsError.c_str());
        continue;
      }
      prepared.runs = std::move(built.runs);
      prepared.skinFamilies = request.inspection.metadata.skinFamilies;
      prepared.textureCandidates = request.inspection.metadata.textureCandidates;
      if (!request.inspection.metadata.textureCandidates.empty()) {
        prepared.materialCandidates = request.inspection.metadata.textureCandidates.front();
      }
      if (!prepared.materialCandidates.empty()) {
        prepared.materialName = prepared.materialCandidates.front();
      }
      // Before the vertex move: the rig tables are copies, but the metadata is the
      // only place they exist.
      rememberEntityRig(prepared.cacheKey, request.inspection.metadata, prepared.priority);
      prepared.vertices = std::move(request.inspection.metadata.bindPoseVertices);
      prepared.textureSlots = request.inspection.metadata.textureCount;
      prepared.textureNamesRead = request.inspection.metadata.textureNames.size();
      stagePreparedMesh(prepared);
      overlayBindMeshes.push_back(std::move(prepared));
    }
    traceFmt("gpu: overlay meshes prepared=%zu of 9%s", overlayBindMeshes.size(),
      overlayBindMeshes.empty() ? " (NONE -- the outline has no mesh source and will submit nothing)" : "");
  }
  stage2EntityMs = tf2::native::main_internal::traceNowMs() - stage2EntityStartMs;
  std::size_t indexedVpkEntries = 0;
  // T32: archives that are ON DISK but could not be opened. Kept apart from an
  // archive that is simply absent -- the fixed name list this product opens is a
  // superset of what any one install carries, so absence is normal and silent --
  // and surfaced in the title when it is non-zero, because "this install has no
  // VPK" and "this install's VPK is unreadable" need different repairs.
  std::size_t refusedVpkCount = 0;
  std::vector<std::uint8_t> displayRgba;
  UINT displayWidth = 0;
  UINT displayHeight = 0;
  tf2::native::VmtMaterial displayMaterial;
  std::string displayShader;
  std::string displayBaseTexture;
  tf2::native::BspMap displayMap;
  if (g_cliLightingPresetDa) renderer.setDaViewModelMap(&displayMap);
  std::vector<std::uint8_t> mapRgba;
  UINT mapWidth = 0;
  UINT mapHeight = 0;
  std::string mapMaterialName;
  std::string mapTexturePath;
  std::string mapBaseTexture2Path;
  std::string mapBumpMapPath;
  std::string mapEnvMapPath;
  std::vector<std::uint8_t> mapBumpRgba;
  std::vector<std::uint8_t> mapEnvRgba;
  UINT mapBumpWidth = 0, mapBumpHeight = 0, mapEnvWidth = 0, mapEnvHeight = 0;
  // The map's own cubemap: six decoded faces in Source's order (+X,-X,+Y,-Y,+Z,-Z)
  // and the edge of the cube, or nothing when the map has no sample that decodes
  // all six. Decoded once at load and uploaded with the other world textures.
  std::array<std::vector<std::uint8_t>, 6> mapCubemapFaces;
  UINT mapCubemapSize = 0;
  std::string mapCubemapSource;
  std::string mapCubemapReason = "no env_cubemap sample decoded all six faces";
  // T1 (2026-10-13): the skybox's own reason, kept apart from the cubemap's
  // because "the sky has no sides" and "the map has no cube" are two different
  // absences and a shared string would let the gate read one for the other.
  std::string worldSkyReason = "no sky box was uploaded";
  float worldVisCameraEye[3] = {0.0f, 0.0f, 0.0f};
  // ---- T2 (2026-10-14): the water surface ---------------------------------
  // The warp's amplitude in uv units and the tick its phase is derived from.
  // Both are stated here rather than inlined at the call so the gate's fixture
  // can move them and a reader can see which values were used.
  //
  // The amplitude is 0.02 because the bound the task asks for is a *bounded*
  // warp, and a bound only means something next to the number that bounds it:
  // 0.02 is one twentieth of a texture's uv span, which is large enough to move
  // the picture and small enough that a warp that escaped its bound would show
  // up as a texture visibly sliding rather than as a subtle artefact.
  float waterVertexWarpAmplitude = 0.02f;
  // A paused launch is at tick 0, so the phase is 0 and the repeat frame is
  // byte-identical. A demo run advances it, which is what makes `water-on` and
  // `water-repeat` a statement about the warp rather than about a constant.
  std::int64_t waterWarpTick = 0;
  bool waterMaterialResolved_ = false;
  std::size_t waterFacesInMap_ = 0;
  std::string waterSurfaceReason = "no water geometry was built";
  tf2::native::WorldWaterParams waterMaterialParams_;
  bool mapBaseTexture2Found = false;
  bool mapBumpMapFound = false;
  bool mapBaseTexture2Declared = false;
  bool mapBumpMapDeclared = false;
  bool mapBumpTextureForced = false;
  // T27: the layer-2 diagnostic decoded and is in use. Passed to the renderer
  // before the world upload because it decides whether a material without a
  // layer-1 normal may still carry the layer-2 bit (the shader names the base).
  bool worldBump2Diagnostic = false;
  tf2::native::WorldMaterialParams mapMaterialParams;
  std::vector<tf2::native::WorldTexture> worldTextures;
  // T19: every material VMT that parsed, kept for the feature scan. The scan
  // runs after the first draw because `visibleTriangles` only exists once the
  // pvs clip has run; keeping the parsed fields here is what lets it run then
  // without re-reading the archive.
  std::vector<std::pair<std::string, tf2::native::VmtMaterial>> worldFetchedMaterials;
  // T21: the whole chain for every distinct material, in one table: which store
  // answered for the VMT, which for the VTF, what the source texture was, what
  // the atlas did with it, and -- for the materials the old 64-tile ceiling
  // would have dropped -- the position the pre-T19 order would have given it.
  // The face trace names a material per screen point and reads this table; a
  // refusal that is not in here cannot be named by the trace, so every branch
  // of the fetch below writes a reason.
  struct WorldMaterialChainRecord {
    std::string vmtPath;
    std::string vmtStore = "none";
    std::string vtfPath;
    std::string vtfStore = "none";
    std::string baseTexture;
    int sourceWidth = 0;
    int sourceHeight = 0;
    int tileWidth = 0;
    int tileHeight = 0;
    int batch = -1;
    int tile = -1;
    int tileX = 0;
    int tileY = 0;
    int atlasWidth = 0;
    int atlasHeight = 0;
    bool blend = false;
    std::size_t triangles = 0;
    // The index the reverse-alphabetical (pre-T19) fetch order would have
    // accepted this material at, counting only materials that resolve. 0 means
    // "would not have been accepted at all"; 65 and up means "the old cap would
    // have dropped it".
    std::size_t oldOrderAccepted = 0;
    bool beyondOldCap = false;
    // T59: this material's VMT was a `patch` wrapper. Recorded on the chain so the
    // face trace can name what happened to each wrapper instead of only counting
    // them: `patchResolved` says the include was read, not that the material
    // reached the atlas.
    bool patchDeclared = false;
    std::string reason = "not-reached";
  };
  std::unordered_map<std::string, WorldMaterialChainRecord> worldMaterialChain;
  std::vector<std::shared_ptr<const tf2::native::VpkArchive>> soundArchives;
  // The lookup policy as an object rather than as the six copied loops this
  // file used to carry. Sound shares the TF archives and adds a base-game
  // fallback to its own search list.
  tf2::native::AssetStoreChain assetChain(assets.tfDirectory);
  // T24: the map's bytes must outlive the block that loads them. The pakfile
  // reader registered on the chain is its last store and is called from the
  // per-frame feature scan long after that block ends. Capturing `mapBytes` by
  // reference made those lookups a read of freed memory: pl_odyssey's 9
  // pakfile-only `$bumpmap` VTFs came back missing for exactly that reason,
  // while a reader that owns the bytes (the probe) found all 44. The owner
  // below is the fix; `mapPakfileBytes` is what the chain and the scan use.
  std::shared_ptr<std::vector<std::uint8_t>> mapPakfileBytes;
  std::shared_ptr<const tf2::native::BspPakfileIndex> mapPakfileIndex;
  std::unordered_map<std::string, tf2::native::AssetLookup> assetLookupCache;
  std::unordered_map<std::string, PredecodedModelTexture> predecodedPropTextures;
  bool predecodedPropLowMemory = false;
  std::unordered_map<std::string, std::vector<std::uint8_t>> materialVtfCache;
  const bool measureResourceMemory = std::getenv("TF2_NATIVE_MEMORY_TRACE") != nullptr;
  const auto traceResourceMemory = [&](const char* stage) {
    if (!measureResourceMemory) return;
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    if (!K32GetProcessMemoryInfo(GetCurrentProcess(),
          reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters))) {
      traceFmt("memory: stage=%s status=unavailable", stage);
      return;
    }
    std::size_t cachedBytes = 0;
    for (const auto& entry : materialVtfCache) cachedBytes += entry.second.capacity();
    traceFmt("memory: stage=%s privateBytes=%zu workingSetBytes=%zu peakWorkingSetBytes=%zu vtfCacheBytes=%zu",
        stage, static_cast<std::size_t>(counters.PrivateUsage),
        static_cast<std::size_t>(counters.WorkingSetSize),
        static_cast<std::size_t>(counters.PeakWorkingSetSize), cachedBytes);
  };
  traceResourceMemory("before-map-assets");
  const auto lookupCached = [&](const std::string& path) -> const tf2::native::AssetLookup& {
    auto found = assetLookupCache.find(path);
    if (found != assetLookupCache.end()) return found->second;
    return assetLookupCache.emplace(path, assetChain.lookup(path)).first->second;
  };
  const auto readMaterialVtf = [&](const std::string& path) -> const std::vector<std::uint8_t>& {
    auto found = materialVtfCache.find(path);
    if (found != materialVtfCache.end()) return found->second;
    const auto cached = assetLookupCache.find(path);
    if (cached != assetLookupCache.end()) {
      return materialVtfCache.emplace(path, cached->second.bytes).first->second;
    }
    auto looked = assetChain.lookup(path);
    return materialVtfCache.emplace(path, std::move(looked.bytes)).first->second;
  };
  const auto decodeModelVtf = [&](const std::vector<std::uint8_t>& bytes,
      UINT& width, UINT& height, std::size_t* sourcePixels = nullptr,
      std::size_t* decodedPixels = nullptr) -> std::vector<std::uint8_t> {
    tf2::native::VtfTexture texture;
    if (bytes.empty() || !texture.parse(bytes)) return {};
    const auto& header = texture.header();
    width = header.width;
    height = header.height;
    if (renderer.settings().preset != tf2::native::QualityPreset::LowMemory) {
      const UINT cap = static_cast<UINT>(std::clamp(persistent.render.textureAtlasMax, 128, 1024));
      return texture.decodeRgbaAtMost(bytes, cap, width, height);
    }
    auto rgba = texture.decodeRgbaAtMost(bytes, 128u, width, height);
    if (!rgba.empty() && sourcePixels && decodedPixels) {
      *sourcePixels += static_cast<std::size_t>(header.width) * header.height;
      *decodedPixels += static_cast<std::size_t>(width) * height;
    }
    return rgba;
  };
  // T83 B1: THE ATTACH'S OWN MESH SOURCE, built on demand.
  //
  // The world pass prepares at most 64 models and then stops, and a held
  // weapon's world model that falls past that cut has no mesh at all -- the
  // third-person attach then draws an empty hand with no reason recorded. The
  // fix belongs to the stage that needs the mesh, not to the world pass's list:
  // raising 64 would change "gpu: models done N uploaded=M", a number the
  // outline gate pins, and reordering that list would silently change what the
  // world pass draws. So the attach supplies what it needs, when it needs it.
  //
  // Three rules, each from a failure already paid for elsewhere in this file:
  //   * a key is uploaded ONCE. uploadEntityModelMesh drops the mesh's uploaded
  //     textures when the same key is uploaded again (native_renderer_entity.cpp),
  //     so a second upload would quietly unpaint a gun that was already correct.
  //   * a path that cannot be prepared is tried once, then never again, and it
  //     is SAID OUT LOUD. The counter it replaces (noWorldMesh) names no path,
  //     which is why "the hand is empty" took a whole forensic pass to explain.
  //   * the textures are resolved here rather than by a shared helper: the paint
  //     lambda that does this for the world pass is scoped to a block this code
  //     cannot see (main.cpp:3939-5119), and lifting it would move a world-pass
  //     counter. The resolver is the same one, so the pixels cannot disagree.
  const auto uploadAttachMesh = [&](PreparedEntityMesh& prepared,
                                   tf2::native::EntityMeshPriority priority,
                                   const char* stage) -> bool {
    // T85 P0: a held weapon is the second most important model in the product,
    // so the cache admits it ahead of world props and evicts one of those to make
    // room. The refusal below now only means "the table was full of models that
    // outrank this weapon", which is a budget boundary and not a coin flip.
    //
    // task-41: a cosmetic is admitted at the same rank its OWNER's body is
    // (PlayerBody), because a hat that is evicted by a world prop leaves a
    // player's head bare while the prop in front of him keeps its mesh. The
    // priority is a parameter rather than a constant so this stage can say which
    // population a model belonged to when the table refused it.
    const double meshUpStartMs = g_perfScene.active ? tf2::native::main_internal::traceNowMs() : 0.0;
    const bool meshUploaded = renderer.uploadEntityModelMesh(prepared.cacheKey, prepared.vertices, prepared.runs,
          priority, false, stage && std::strcmp(stage, "cosmetic") == 0);
    if (g_perfScene.active) {
      g_perfScene.attachUploadMs += tf2::native::main_internal::traceNowMs() - meshUpStartMs;
    }
    if (!meshUploaded) {
      traceFmt("%s: mesh result=refused stage=upload key=%s lastError=0x%08lX refusal=0x%08lX evictions=%zu capacityRefusals=%zu",
        stage, prepared.cacheKey.c_str(), static_cast<unsigned long>(renderer.lastError()),
        static_cast<unsigned long>(renderer.lastRefusal()),
        renderer.entityModelMeshEvictions(), renderer.entityModelMeshCapacityRefusals());
      return false;
    }
    std::size_t painted = 0;
    const bool lowMemoryAttachment = renderer.settings().preset == tf2::native::QualityPreset::LowMemory;
    for (const auto& paintedSlot : prepared.paintedSlots) {
      const double texDecStartMs = g_perfScene.active ? tf2::native::main_internal::traceNowMs() : 0.0;
      const auto paintedVtf = assetChain.lookup(paintedSlot.vtfPath).bytes;
      UINT width = 0, height = 0;
      tf2::native::VtfCompressedImage paintedCompressed;
      std::vector<std::uint8_t> paintedRgba;
      {
        tf2::native::VtfTexture parsedVtf;
        const UINT cap = lowMemoryAttachment
          ? 128u
          : static_cast<UINT>(std::clamp(persistent.render.textureAtlasMax, 128, 1024));
        if (!paintedVtf.empty() && parsedVtf.parse(paintedVtf)
            && parsedVtf.extractCompressedMipsAtMost(paintedVtf, cap, paintedCompressed)) {
          width = paintedCompressed.width;
          height = paintedCompressed.height;
        } else {
          paintedRgba = decodeModelVtf(paintedVtf, width, height);
        }
      }
      if (g_perfScene.active) {
        g_perfScene.attachTexDecodeMs += tf2::native::main_internal::traceNowMs() - texDecStartMs;
      }
      if (paintedCompressed.empty() && paintedRgba.empty()) {
        traceFmt("attach: texture result=decode-failed key=%s slot=%u family=%u path=%s",
          prepared.cacheKey.c_str(), paintedSlot.materialSlot, paintedSlot.skinFamily,
          paintedSlot.vtfPath.c_str());
        continue;
      }
      const double texUpStartMs = g_perfScene.active ? tf2::native::main_internal::traceNowMs() : 0.0;
      const bool texUploaded = renderer.uploadEntityModelTexture(prepared.cacheKey, paintedSlot.materialSlot,
            paintedSlot.skinFamily, paintedRgba, width, height, 0, {}, 0, 0, {}, nullptr, nullptr,
            paintedCompressed.empty() ? nullptr : &paintedCompressed, nullptr);
      if (g_perfScene.active) {
        g_perfScene.attachUploadMs += tf2::native::main_internal::traceNowMs() - texUpStartMs;
      }
      if (!texUploaded) {
        traceFmt("attach: texture result=refused key=%s slot=%u family=%u lastError=0x%08lX",
          prepared.cacheKey.c_str(), paintedSlot.materialSlot, paintedSlot.skinFamily,
          static_cast<unsigned long>(renderer.lastError()));
        continue;
      }
      ++painted;
    }
    if (lowMemoryAttachment && painted > 0) traceResourceMemory("after-attachment-upload");
    // A mesh with no texture still draws (flat, tinted), and on this product a
    // gun that is present but unpainted is a much smaller error than a gun that
    // is absent: the presence question is what this stage exists to answer.
    return true;
  };
  const auto attachPaintRead = [&assetChain](const std::string& resource) {
    return assetChain.lookup(resource).bytes;
  };
  // Returns the cache key to draw with, or empty when the model cannot be drawn.
  // Paths the world pass already prepared resolve immediately and cost nothing.
  //
  // task-41: `books` and `tried` are the CALLER's, so one implementation serves
  // the held weapon and the cosmetic without either one's counters moving when the
  // other is switched on. `stage` names the population in the refusal traces --
  // a reader chasing "the hand is empty" must not have to guess whether the line
  // was about a gun or a hat.
  const auto tryResolveAttachMeshFast = [&](const std::string& modelPath, MeshSupplyBooks& books,
                                             std::unordered_set<std::string>& tried,
                                             std::string& cacheKeyOut, std::string& normalizedOut,
                                             bool& deferredOut, bool deferOnMiss) -> bool {
    cacheKeyOut.clear();
    normalizedOut.clear();
    deferredOut = false;
    if (modelPath.empty()) return true;
    const auto preparedAlready = entityMeshKeyByPath.find(modelPath);
    if (preparedAlready != entityMeshKeyByPath.end()) {
      ++books.requests;
      ++books.resolvedFromWorld;
      cacheKeyOut = preparedAlready->second;
      return true;
    }
    normalizedOut = tf2::native::normalizeModelPath(modelPath);
    if (normalizedOut.empty()) {
      ++books.requests;
      ++books.unresolvedPath;
      return true;
    }
    const auto preparedNormalized = entityMeshKeyByNormalizedPath.find(normalizedOut);
    if (preparedNormalized != entityMeshKeyByNormalizedPath.end()) {
      ++books.requests;
      ++books.resolvedFromWorld;
      cacheKeyOut = preparedNormalized->second;
      return true;
    }
    if (tried.count(normalizedOut) != 0) {
      ++books.requests;
      ++books.retrySkipped;
      return true;
    }
    if (deferOnMiss) {
      deferredOut = true;
      return false;
    }
    return false;
  };
  struct DeferredAttachTexture {
    std::string cacheKey;
    std::uint32_t materialSlot = 0;
    std::uint32_t skinFamily = 0;
    std::vector<std::uint8_t> rgba;
    UINT width = 0;
    UINT height = 0;
    std::string vtfPath;
    bool lowMemory = false;
  };
  std::deque<DeferredAttachTexture> pendingAttachTextures;
  const auto drainPendingAttachTextures = [&](double budgetMs) {
    const double startMs = tf2::native::main_internal::traceNowMs();
    std::size_t drained = 0;
    while (!pendingAttachTextures.empty()) {
      if (budgetMs > 0.0 && drained > 0u
          && (tf2::native::main_internal::traceNowMs() - startMs) >= budgetMs) {
        break;
      }
      auto tex = std::move(pendingAttachTextures.front());
      pendingAttachTextures.pop_front();
      const double texUpStartMs = g_perfScene.active ? tf2::native::main_internal::traceNowMs() : 0.0;
      const bool texUploaded = renderer.uploadEntityModelTexture(tex.cacheKey, tex.materialSlot,
            tex.skinFamily, tex.rgba, tex.width, tex.height);
      if (g_perfScene.active) {
        g_perfScene.attachUploadMs += tf2::native::main_internal::traceNowMs() - texUpStartMs;
      }
      if (!texUploaded) {
        traceFmt("attach: texture result=refused key=%s slot=%u family=%u lastError=0x%08lX",
          tex.cacheKey.c_str(), tex.materialSlot, tex.skinFamily,
          static_cast<unsigned long>(renderer.lastError()));
      } else if (tex.lowMemory) {
        traceResourceMemory("after-attachment-upload");
      }
      ++drained;
    }
  };
  const auto commitAttachMeshPayload = [&](PreparedAttachPayload&& payload,
                                           MeshSupplyBooks& books,
                                           std::unordered_set<std::string>& tried,
                                           double textureUploadBudgetMs = 0.0) -> std::string {
    const char* stage = payload.stage ? payload.stage : "attach";
    if (!tried.insert(payload.normalizedPath).second) {
      ++books.requests;
      ++books.retrySkipped;
      return std::string();
    }
    ++books.requests;
    for (const auto& paintTrace : payload.unresolvedPaintTraces) {
      traceFmt("%s", paintTrace.c_str());
    }
    if (!payload.ok) {
      ++books.refused;
      if (&books == &attachMeshBooks) {
        attachMeshSupplied = books.supplied;
        attachMeshRefused = books.refused;
      }
      traceFmt("%s: mesh result=refused stage=%s path=%s reason=%s", stage,
        payload.failStage.c_str(), payload.modelPath.c_str(), payload.failReason.c_str());
      return std::string();
    }
    const double commitStartMs = textureUploadBudgetMs > 0.0 ? tf2::native::main_internal::traceNowMs() : 0.0;
    const double meshUpStartMs = g_perfScene.active ? tf2::native::main_internal::traceNowMs() : 0.0;
    const bool meshUploaded = renderer.uploadEntityModelMesh(payload.cacheKey, payload.vertices, payload.runs,
          payload.priority, false, &books == &cosmeticMeshBooks);
    if (g_perfScene.active) {
      g_perfScene.attachUploadMs += tf2::native::main_internal::traceNowMs() - meshUpStartMs;
    }
    if (!meshUploaded) {
      traceFmt("%s: mesh result=refused stage=upload key=%s lastError=0x%08lX refusal=0x%08lX evictions=%zu capacityRefusals=%zu",
        stage, payload.cacheKey.c_str(), static_cast<unsigned long>(renderer.lastError()),
        static_cast<unsigned long>(renderer.lastRefusal()),
        renderer.entityModelMeshEvictions(), renderer.entityModelMeshCapacityRefusals());
      ++books.refused;
      if (&books == &attachMeshBooks) {
        attachMeshSupplied = books.supplied;
        attachMeshRefused = books.refused;
      }
      return std::string();
    }
    std::size_t painted = 0;
    const bool lowMemoryAttachment = renderer.settings().preset == tf2::native::QualityPreset::LowMemory;
    for (auto& tex : payload.decodedTextures) {
      if (!tex.decoded) {
        traceFmt("attach: texture result=decode-failed key=%s slot=%u family=%u path=%s",
          payload.cacheKey.c_str(), tex.materialSlot, tex.skinFamily, tex.vtfPath.c_str());
        continue;
      }
      if (textureUploadBudgetMs > 0.0 && painted > 0u
          && (tf2::native::main_internal::traceNowMs() - commitStartMs) >= textureUploadBudgetMs) {
        pendingAttachTextures.push_back(DeferredAttachTexture{
          payload.cacheKey, tex.materialSlot, tex.skinFamily, std::move(tex.rgba),
          tex.width, tex.height, tex.vtfPath, lowMemoryAttachment});
        continue;
      }
      const double texUpStartMs = g_perfScene.active ? tf2::native::main_internal::traceNowMs() : 0.0;
      const bool texUploaded = renderer.uploadEntityModelTexture(payload.cacheKey, tex.materialSlot,
            tex.skinFamily, tex.rgba, tex.width, tex.height);
      if (g_perfScene.active) {
        g_perfScene.attachUploadMs += tf2::native::main_internal::traceNowMs() - texUpStartMs;
      }
      if (!texUploaded) {
        traceFmt("attach: texture result=refused key=%s slot=%u family=%u lastError=0x%08lX",
          payload.cacheKey.c_str(), tex.materialSlot, tex.skinFamily,
          static_cast<unsigned long>(renderer.lastError()));
        continue;
      }
      ++painted;
    }
    if (lowMemoryAttachment && painted > 0) traceResourceMemory("after-attachment-upload");
    reconcileEvictedEntityMeshes();
    const std::string cacheKey = payload.cacheKey;
    const std::size_t paintedCount = payload.paintedSlots.size();
    entityMeshKeyByPath[payload.modelPath] = cacheKey;
    entityMeshKeyByNormalizedPath[payload.normalizedPath] = cacheKey;
    entitySkinFamilyCountByKey[cacheKey] =
      static_cast<std::uint32_t>(payload.skinFamilies.families.size());
    entityPaintedSlotCountByKey[cacheKey] = static_cast<std::uint32_t>(paintedCount);
    entityPaintedSlotCountByNormalizedPath[payload.normalizedPath] = static_cast<std::uint32_t>(paintedCount);
    entityBoneNamesByCacheKey[cacheKey] = std::move(payload.boneNames);
    entityAttachmentsByCacheKey[cacheKey] = std::move(payload.attachments);
    if (!payload.wearableBindings.empty()) {
      entityWearableBindingsByCacheKey[cacheKey] = std::move(payload.wearableBindings);
    }
    PreparedEntityMesh prepared;
    prepared.path = payload.modelPath;
    prepared.cacheKey = cacheKey;
    prepared.vertices = std::move(payload.vertices);
    prepared.runs = std::move(payload.runs);
    prepared.skinFamilies = std::move(payload.skinFamilies);
    prepared.textureCandidates = std::move(payload.textureCandidates);
    prepared.materialCandidates = std::move(payload.materialCandidates);
    prepared.materialName = std::move(payload.materialName);
    prepared.textureSlots = payload.textureSlots;
    prepared.textureNamesRead = payload.textureNamesRead;
    prepared.priority = payload.priority;
    for (auto& srcSlot : payload.paintedSlots) {
      PreparedEntityMesh::PaintedSlot dstSlot;
      dstSlot.materialSlot = srcSlot.materialSlot;
      dstSlot.skinFamily = srcSlot.skinFamily;
      dstSlot.vmtPath = std::move(srcSlot.vmtPath);
      dstSlot.vtfPath = std::move(srcSlot.vtfPath);
      prepared.paintedSlots.push_back(std::move(dstSlot));
    }
    const auto vertexCount = prepared.vertices.size();
    if (renderer.settings().preset == tf2::native::QualityPreset::LowMemory) {
      std::vector<tf2::native::ModelDrawVertex>{}.swap(prepared.vertices);
    }
    attachEntityMeshes.push_back(std::move(prepared));
    ++books.supplied;
    if (&books == &attachMeshBooks) {
      attachMeshSupplied = books.supplied;
      attachMeshRefused = books.refused;
    }
    traceFmt("%s: mesh result=supplied path=%s key=%s verts=%zu runs=%zu painted=%zu supplied=%zu refused=%zu",
      stage, payload.modelPath.c_str(), cacheKey.c_str(), vertexCount,
      attachEntityMeshes.back().runs.size(), paintedCount, books.supplied, books.refused);
    return cacheKey;
  };
  const auto supplyAttachMesh = [&](const std::string& modelPath, MeshSupplyBooks& books,
                                    std::unordered_set<std::string>& tried,
                                    tf2::native::EntityMeshPriority priority,
                                    const char* stage) -> std::string {
    if (g_perfScene.active && !modelPath.empty()) ++g_perfScene.attachCalls;
    std::string cacheKey;
    std::string normalized;
    bool deferred = false;
    if (tryResolveAttachMeshFast(modelPath, books, tried, cacheKey, normalized, deferred, false)) {
      return cacheKey;
    }
    const double attachBuildStartMs = g_perfScene.active ? tf2::native::main_internal::traceNowMs() : 0.0;
    if (g_perfScene.active) ++g_perfScene.attachBuilt;
    const bool lowMemCap = renderer.settings().preset == tf2::native::QualityPreset::LowMemory;
    PreparedAttachPayload payload = prepareAttachMeshPayload(
      assets, assetChain, itemSchema.get(), modelPath, normalized, priority,
      lowMemCap, tf2::native::main_internal::g_cliCosmetics, &books == &cosmeticMeshBooks, stage);
    if (g_perfScene.active) {
      g_perfScene.attachBuildMs += tf2::native::main_internal::traceNowMs() - attachBuildStartMs;
    }
    return commitAttachMeshPayload(std::move(payload), books, tried);
  };
  // A device reset drops every entity model mesh in the renderer
  // (native_renderer.cpp clears entityModelMeshes_), including the ones this
  // stage uploaded. The world pass rebuilds its list through reloadGpuResources;
  // this stage has no such hook, so a key left in entityMeshKeyByPath would
  // point at a mesh that no longer exists and the hand would go empty again for
  // the rest of the run. Unpublish and let the next frame supply them again.
  const auto resetAttachMeshes = [&]() {
    for (const auto& prepared : attachEntityMeshes) {
      // Both tables this stage may have published into (see the publish site).
      const auto keyedExact = entityMeshKeyByPath.find(prepared.path);
      if (keyedExact != entityMeshKeyByPath.end() && keyedExact->second == prepared.cacheKey) {
        entityMeshKeyByPath.erase(keyedExact);
      }
      const std::string normalizedPath = tf2::native::normalizeModelPath(prepared.path);
      if (!normalizedPath.empty()) {
        const auto keyedNormalized = entityMeshKeyByNormalizedPath.find(normalizedPath);
        if (keyedNormalized != entityMeshKeyByNormalizedPath.end()
            && keyedNormalized->second == prepared.cacheKey) {
          entityMeshKeyByNormalizedPath.erase(keyedNormalized);
        }
      }
      entitySkinFamilyCountByKey.erase(prepared.cacheKey);
      entityPaintedSlotCountByKey.erase(prepared.cacheKey);
      if (!normalizedPath.empty()) entityPaintedSlotCountByNormalizedPath.erase(normalizedPath);
      entityAttachmentsByCacheKey.erase(prepared.cacheKey);
      entityBoneNamesByCacheKey.erase(prepared.cacheKey);
    }
    attachEntityMeshes.clear();
    attachMeshTried.clear();
    attachMeshSupplied = 0;
    attachMeshRefused = 0;
  };
