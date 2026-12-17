// Extracted from main.cpp: first-person ViewModel startup cache and low-memory BSP lump retention.
  // ---- First-person ViewModel (T2) ----------------------------------------
  // Built once, here, rather than per frame. The plan is explicit that the model
  // path, the companion status, the mesh, the attachment table and the bone
  // mapping are resolved when the demo or the TF root changes -- this run has
  // exactly one of each, so "once at startup" *is* the cache. Nothing below
  // re-opens the VPK or re-parses the MDL.
  tf2::native::ViewModelRequest viewModelRequest;
  const bool viewModelRequested = !commandViewModel.empty();
  bool viewModelMeshUploaded = false;
  // The pass state that survives the GPU upload. The animation fields are
  // refreshed on every scene update, so what the upload produced has to live
  // outside the reload lambda -- a local there would be thrown away on the first
  // frame after the upload and every later frame would draw with a
  // default-constructed state.
  tf2::native::ViewModelDrawState viewModelBaseState;
  // The transform the pass consumes, read off a request. Shared by the
  // `--viewmodel` model and the entity's own model so the two cannot disagree
  // about how an attachment becomes a draw state: `mstudioattachment_t::local`
  // as a row-major 3x4, the three basis vectors as its columns and the origin as
  // its translation column -- the "attachment local -> owning bone / model space"
  // stage of the chain.
  const bool viewModelPreferMatchingGrip = (interactivePlayback || useFirstPersonEntityModel)
      && viewModelWeaponAttachMode == ViewModelWeaponAttachMode::Automatic;
  const auto viewModelDrawStateFor = [&](const tf2::native::ViewModelRequest& request, bool leftHand) {
    return buildViewModelDrawState(request, leftHand,
      viewModelWeaponAttachMode == ViewModelWeaponAttachMode::Bone, viewModelPreferMatchingGrip);
  };
  // The entity's own model: built and uploaded at most once per distinct path,
  // and rebuilt only when the path changes. `requestedPath` starts empty, which
  // is not a path any entity can name, so the first scene update always builds.
  //
  // It cannot be built in the startup block with `--viewmodel`: this path comes
  // from a demo entity, and at that point no demo packet has been read. That is
  // also why the upload lives on this side -- the mesh is a property of the
  // recording, not of the command line.
  struct ViewModelCompanionCache {
    std::string requestedPath;
    bool loading = false;
    tf2::native::ViewModelRequest request;
    tf2::native::ViewModelDrawState baseState;
  };
  ViewModelCompanionCache viewModelCompanion;
  // Retain a small LRU of undecoded requests. GPU uploads can still read the
  // original VTF after a device reset, without reloading each model on a swap.
  ObservedViewModelCache viewModelRequestCache;
  const auto observedViewModelHand = viewModelLeftHand
    ? tf2::native::ViewModelHand::Left : tf2::native::ViewModelHand::Right;
  const auto observedViewModelFov = [&]() {
    return viewModelFovGiven ? viewModelFov : persistent.render.viewModelFov;
  };
  const auto requestObservedViewModel = [&](ObservedViewModelCache::Slot slot,
      const std::string& path) {
    return viewModelRequestCache.request(slot, assets, path,
      observedViewModelHand, observedViewModelFov(), interactivePlayback);
  };
  tf2::native::ViewModelRequest viewModelOffhandRequest;
  std::string viewModelOffhandPath;
  bool viewModelOffhandUploaded = false;
  tf2::native::ViewModelRequest viewModelWeaponAttachRequest;
  std::string viewModelWeaponAttachPath;
  bool viewModelWeaponAttachUploaded = false;
  tf2::native::AnimationSequenceTransition viewModelAnimTransition;
  // The primary slot has one vertex buffer, so its model has to be the one
  // in it. This records which mesh is in it, and it is why a switch in either
  // direction -- `--viewmodel` -> companion, or companion -> `--viewmodel` when a
  // recording's entity stops naming a model -- re-uploads instead of drawing the
  // new state through the old model's geometry. Empty means "nothing is in it",
  // which is what a device reset leaves behind.
  std::string viewModelMeshBufferPath;
  // Which material table the periodic trace should describe. Filled by the scene
  // update, which is the only place that knows whether `--viewmodel`'s own model
  // or the entity's companion won; a lambda reading `viewModelRequest` directly
  // would report the model the pass was *told* to draw on a run where it drew the
  // recording's. A pointer rather than a copy, because the tables own the slot
  // vectors and the two requests outlive every frame.
  using tf2::native::main_internal::ViewModelMaterialReadings;
  using tf2::native::main_internal::ViewModelWeaponBodyCache;
  using tf2::native::main_internal::WeaponSwitchRuntime;
  ViewModelMaterialReadings viewModelMaterialReadings;
  tf2::native::Renderer::ViewModelMaterialEffects viewModelEffectsReadings;
  std::int32_t viewModelEffectsSlot = -1;
  bool viewModelEffectsMaterialParsed = false;
  std::string viewModelLightwarpVmtValue;
  std::string viewModelLightwarpVtfPath;
  std::string viewModelLightwarpState = "Absent";
  std::uint32_t viewModelMeshBufferBody = 0u;
  const auto makeViewModelLoaderCfg = [&]() {
    tf2::native::main_internal::ViewModelMeshLoaderConfig cfg;
    cfg.flatColor = viewModelFlatColor;
    cfg.interactivePlayback = interactivePlayback;
    cfg.materialSlotOverride = viewModelMaterialSlotOverride;
    cfg.materialMissingSlot = viewModelMaterialMissingSlot;
    cfg.selfillumForce = viewModelSelfillumForce;
    cfg.phongGiven = viewModelPhongGiven;
    cfg.phongRequested = viewModelPhongRequested;
    cfg.bumpGiven = viewModelBumpGiven;
    cfg.bumpRequested = viewModelBumpRequested;
    cfg.selfillumGiven = viewModelSelfillumGiven;
    cfg.selfillumRequested = viewModelSelfillumRequested;
    cfg.lightingPresetCleanMatte = tf2::native::main_internal::g_cliLightingPresetGiven && tf2::native::main_internal::g_cliLightingPresetCleanMatte;
    cfg.weaponFlatColor = viewModelWeaponFlatColor;
    cfg.weaponMaterialSlotOverride = viewModelWeaponMaterialSlotOverride;
    return cfg;
  };
  const auto ensureViewModelMesh = [&](const std::string& path,
      tf2::native::ViewModelRequest& request, std::uint32_t body = 0u) {
    return tf2::native::main_internal::ensureViewModelMesh(
      renderer, assets, path, request, body, makeViewModelLoaderCfg(),
      viewModelMeshBufferPath, viewModelMeshBufferBody, viewModelMaterialReadings,
      {viewModelEffectsReadings, viewModelEffectsSlot, viewModelEffectsMaterialParsed,
       viewModelLightwarpVmtValue, viewModelLightwarpVtfPath, viewModelLightwarpState},
      {g_perfScene.active, &g_perfScene.vmBaseDecodeMs, &g_perfScene.vmBumpDecodeMs, &g_perfScene.vmTexUploadMs});
  };
  ViewModelWeaponBodyCache viewModelWeaponBody;
  std::string viewModelWeaponMeshBufferPath;
  const auto ensureViewModelWeaponMesh = [&](const std::string& path,
      tf2::native::ViewModelRequest& request,
      const std::vector<tf2::native::ModelDrawVertex>& vertices, bool& uploaded) {
    return tf2::native::main_internal::ensureViewModelWeaponMesh(
      renderer, path, request, vertices, makeViewModelLoaderCfg(),
      viewModelWeaponBody, viewModelWeaponMeshBufferPath,
      viewModelWeaponStats.lastRuntimeFailure, viewModelWeaponStats.lastUnboundReason,
      {g_perfScene.active, &g_perfScene.vmBaseDecodeMs, &g_perfScene.vmBumpDecodeMs, &g_perfScene.vmTexUploadMs},
      uploaded);
  };
  WeaponSwitchRuntime weaponSwitch;
  if (viewModelRequested) {
    const std::string relative = normalizedModelPath(commandViewModel.string(), assets.tfDirectory);
    // The stored setting is the source of truth; --viewmodel-fov is an explicit
    // override. The setting already went through migrateLegacyViewModelFov, so a
    // file written by the old build (which stored 80 as its default) reads as 90
    // here rather than pinning the ViewModel at the retired default.
    const float requestedFov = viewModelFovGiven ? viewModelFov : persistent.render.viewModelFov;
    viewModelRequest = tf2::native::buildViewModelRequest(assets, relative,
      viewModelLeftHand ? tf2::native::ViewModelHand::Left : tf2::native::ViewModelHand::Right,
      requestedFov);
    traceFmt("gpu: viewmodel request path=%s status=%s resolution=%d companions=%d meshReady=%d attachments=%zu valid=%zu partial=%zu invalid=%zu alignment=%s fov=%.1f hand=%s reason=%s",
      viewModelRequest.path.c_str(),
      viewModelRequest.status == tf2::native::ViewModelStatus::Ok ? "ok" : "failed",
      static_cast<int>(viewModelRequest.resolution),
      viewModelRequest.companionsComplete ? 1 : 0,
      viewModelRequest.resources.meshReady ? 1 : 0,
      viewModelRequest.attachmentCount, viewModelRequest.attachmentsValid,
      viewModelRequest.attachmentsPartial, viewModelRequest.attachmentsInvalid,
      viewModelRequest.alignmentName.empty() ? "-" : viewModelRequest.alignmentName.c_str(),
      viewModelRequest.fov, viewModelLeftHand ? "left" : "right",
      viewModelRequest.reason.empty() ? "-" : viewModelRequest.reason.c_str());
  }
  if (persistent.render.preset == tf2::native::QualityPreset::LowMemory && mapPakfileBytes) {
    const std::size_t originalSize = mapPakfileBytes->size();
    if (tf2::native::BspParser::retainRuntimeLumps(*mapPakfileBytes)) {
      traceFmt("map: runtime BSP originalBytes=%zu retainedBytes=%zu",
        originalSize, mapPakfileBytes->size());
    }
  }
