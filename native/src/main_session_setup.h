// Extracted from main.cpp: CLI post-processing, demo/map session open, launcher import & playback/camera setup.
  // G8 (N18 viewmodel latch): allow TF2_NATIVE_VIEWMODEL_PATH to opt into
  // first-person viewmodel drawing without adding a CLI switch (C1061).
  // Explicit --viewmodel always wins so A/B CLI runs never read the env path;
  // unset or empty leaves commandViewModel and viewModelApplyAnimation at
  // their defaults so the baseline frame is byte-for-byte unchanged.
  if (commandViewModel.empty()) {
    static const std::wstring envViewModelPath = [] {
      wchar_t* raw = nullptr;
      std::size_t length = 0;
      if (_wdupenv_s(&raw, &length, L"TF2_NATIVE_VIEWMODEL_PATH") != 0
          || raw == nullptr) {
        return std::wstring();
      }
      std::wstring value(raw);
      std::free(raw);
      return value;
    }();
    if (!envViewModelPath.empty()) {
      commandViewModel = envViewModelPath;
      viewModelApplyAnimation = true;
    }
  }
  // --first-person on: the same latch, without a model the caller has to name.
  // The pass draws the ViewModel ENTITY's own model (--viewmodel-render companion
  // is the default), so the path below is only the switch that opens the pass: it
  // names no file, its request reports `viewmodel was not found`, and if the
  // entity's model cannot be drawn either the pass draws nothing rather than some
  // other class's arms. An explicit --viewmodel (or the env path) still wins.
  const bool isAutoFirstPersonPlaceholder =
    (commandViewModel == L"models/weapons/c_models/first_person_entity_model.mdl");
  tf2::native::main_internal::g_cliExplicitViewModel =
    !commandViewModel.empty() && !isAutoFirstPersonPlaceholder;
  const bool useFirstPersonEntityModel =
    (commandViewModel.empty() || isAutoFirstPersonPlaceholder)
    && tf2::native::main_internal::g_cliFirstPerson;
  if (useFirstPersonEntityModel) {
    commandViewModel = L"models/weapons/c_models/first_person_entity_model.mdl";
    viewModelApplyAnimation = true;
    traceFmt("viewmodel: first-person on (entity model, animation applied, held off-player)");
  }
  // D-23: printed unconditionally, including the zero case, so that "the loop
  // recognised the argument" and "the trace lost the line" cannot look alike.
  // The first name is repeated outside the list because the list is capped; a
  // reader that only wants to know WHICH switch it was should not have to parse
  // a joined string.
  char unrecognizedNames[512];
  unrecognizedNames[0] = '\0';
  {
    std::size_t offset = 0;
    const std::size_t listed = unrecognizedArguments.size() < 16
      ? unrecognizedArguments.size() : 16;
    for (std::size_t i = 0; i < listed; ++i) {
      const std::string name = narrowAscii(unrecognizedArguments[i].c_str());
      const int written = std::snprintf(unrecognizedNames + offset,
        sizeof(unrecognizedNames) - offset, "%s%s", i == 0 ? "" : ",", name.c_str());
      if (written <= 0) break;
      offset += static_cast<std::size_t>(written);
      if (offset >= sizeof(unrecognizedNames)) {
        offset = sizeof(unrecognizedNames) - 1;
        break;
      }
    }
    if (unrecognizedArguments.size() > listed
        && offset + 24 < sizeof(unrecognizedNames)) {
      std::snprintf(unrecognizedNames + offset, sizeof(unrecognizedNames) - offset,
        ",...+%zu more", unrecognizedArguments.size() - listed);
    }
    if (unrecognizedNames[0] == '\0') {
      std::snprintf(unrecognizedNames, sizeof(unrecognizedNames), "-");
    }
  }
  const std::string firstUnrecognized = unrecognizedArguments.empty()
    ? std::string("-") : narrowAscii(unrecognizedArguments.front().c_str());
  traceFmt("args: unrecognized=%zu first=%s all=%s",
    unrecognizedArguments.size(), firstUnrecognized.c_str(), unrecognizedNames);
  if (strictArguments && !unrecognizedArguments.empty()) {
    // D-23: 2, not 13. Every rejection above returns 13 -- "the product refused a
    // value it understood". This one is different in kind: the caller asked for
    // strictness, so the command line it wrote is not the command line the
    // product would have run. A script must be able to tell that apart from a bad
    // setting value, and the name has to be in the message: the typo is the point.
    std::fprintf(stderr,
      "TF2 Demo Player: unrecognized argument(s) refused by --strict-args: %s\n",
      unrecognizedNames);
    std::fflush(stderr);
    return 2;
  }
  // T105: a switch that starts with `--` and was not recognised is refused, named
  // and fatal. This product has always tolerated extra arguments (D-23 records
  // them and draws on) and that leniency has a cost that was paid in evidence:
  // the T105 defect pass wrote `--world-flat=1` -- the form that takes a value --
  // against a switch that takes none, and the product drew four frames that were
  // byte-identical across "four diagnostic modes" without saying a word. A
  // switch nobody parsed is a measurement nobody took, so a run that asks for one
  // now stops here instead of producing a picture of the wrong thing. The name is
  // in the message because the typo is the point.
  // MSVC counts block depth, and this function is already at the limit (C1061),
  // so the refusal is spelled without a scope of its own.
  std::wstring firstUnknownSwitch;
  std::size_t unknownSwitchCount = 0;
  for (const auto& unknownArgument : unrecognizedArguments) {
    if (unknownArgument.rfind(L"--", 0) != 0) continue;
    if (unknownSwitchCount == 0) firstUnknownSwitch = unknownArgument;
    ++unknownSwitchCount;
  }
  if (unknownSwitchCount > 0) {
    const std::string namedSwitch = narrowAscii(firstUnknownSwitch.c_str());
    traceFmt("args: refused switch count=%zu first=%s", unknownSwitchCount, namedSwitch.c_str());
    OutputDebugStringW((L"TF2 Demo Player: unrecognized switch refused: " + firstUnknownSwitch
      + L" (the product does not have that switch; a run asked for it would draw"
      L" through the default path and read as a measurement)\n").c_str());
    return 13;
  }
  if (tf2::native::main_internal::g_cliAuditMapsDirRejected) {
    traceFmt("args: refused --audit-maps-dir missing or empty value");
    return 13;
  }
  if (!tf2::native::main_internal::g_cliAuditMapsDir.empty()) {
    return tf2::native::main_internal::runAuditMapsDirectory(
      tf2::native::main_internal::g_cliAuditMapsDir, commandTfRoot);
  }
  // Owner 2026-11-26 19:45: the two texture knobs land here -- after every arm that
  // can replace RenderSettings wholesale (--quality) and before anything reads the
  // settings -- so the value is the one the command line asked for regardless of the
  // order the switches appeared in. A run with neither switch emits no new trace
  // line, so its trace and its frames stay the ones the pinned captures were made
  // with.
  if (textureMipBiasGiven) {
    persistent.render.textureMipBias = textureMipBiasValue;
    // Recorded separately from the value: the exit-time save writes a key only when
    // the run asked for it, and "asked" cannot be recovered from the number (the
    // Standard preset writes 0 into the same field).
    persistent.textureMipBiasGiven = true;
    traceFmt("texture: mipBias=%d source=--texture-mip-bias preset=%s",
      persistent.render.textureMipBias,
      tf2::native::qualityPresetName(persistent.render.preset));
  }
  if (textureAtlasMaxGiven) {
    persistent.render.textureAtlasMax = textureAtlasMaxValue;
    persistent.textureAtlasMaxGiven = true;
    traceFmt("texture: atlasMax=%d source=--texture-atlas-max",
      persistent.render.textureAtlasMax);
  }
  // T52: the outline takes the overlay slot at startup, before anything can draw.
  // kUiPlay/F12 can then only change the FLAG; ownership is what makes "who is
  // driving the overlay" a field rather than an assumption. Applied AFTER the
  // argument loop so the command line can override the stored value, and "no
  // --outline given" keeps the stored one -- a run that was asked for off and
  // drew on must be distinguishable from a run with a stale ini.
  g_overlayToggle.acquire(tf2::native::OverlaySlotOwner::Outline);
  g_overlayToggle.setStartupDefault(outlineGiven ? outlineRequested : persistent.render.outlineEnabled);
  if (!outlineDepthGiven) {
    outlineDepthMode = persistent.render.outlineDepthTested
      ? tf2::native::OverlayDepthMode::DepthTested : tf2::native::OverlayDepthMode::XRay;
  }
  // The world's cutout bit is baked into the vertex buffer when the geometry is
  // uploaded, so this arm has to be stated once, before the map loads -- beside
  // the per-frame cull switch it would arrive after every vertex was already
  // marked. --world-no-alpha-test is for attribution, not for a live toggle.
  {
    const bool alphaTestEnabled = worldAlphaTestGiven ? worldAlphaTestRequested : true;
    renderer.setWorldAlphaTest(alphaTestEnabled);
    traceFmt("args: world alpha test=%d", alphaTestEnabled ? 1 : 0);
    traceFmt("args: world show own body=%d", g_worldShowOwnBody ? 1 : 0);
  }
  if (worldDebugViewGiven > 1) ++invalidWorldDebugArgument;
  if (worldRefusedMaskGiven > 1) ++invalidWorldDebugArgument;
  if (audioDeviceRejected) {
    OutputDebugStringW(L"TF2 Demo Player: invalid --audio-device; default device not used.\n");
    return 13;
  }
  if (audioSpatialRejected) {
    OutputDebugStringW(L"TF2 Demo Player: invalid --audio-spatial; expected 'linear' or 'reference'.\n");
    return 13;
  }
  if (captureTickRejected) {
    OutputDebugStringW(L"TF2 Demo Player: invalid --capture-tick; refusing to guess a tick.\n");
    return 13;
  }
  if (animationDriveArgumentRejected) {
    OutputDebugStringW(L"TF2 Demo Player: invalid --animation-drive; expected 'states' or 'legacy'.\n");
    return 13;
  }
  if (animationBlendArgumentRejected) {
    OutputDebugStringW(L"TF2 Demo Player: invalid --animation-blend; expected 'posegrid' or 'legacy'.\n");
    return 13;
  }
  if (!captureDepthPath.empty() && captureFramePath.empty()) {
    // A depth plane belongs to a frame. Asking for one without the picture would
    // write nothing and exit 0, and a gate that forgot --capture-frame would
    // read that absence as "the flag is ignored" instead of as its own mistake.
    captureDepthRejected = true;
  }
  if (captureDepthRejected) {
    OutputDebugStringW(L"TF2 Demo Player: invalid --capture-depth; it needs a path and a --capture-frame.\n");
    return 13;
  }
  if (!capturePassDepthPrefix.empty() && captureFramePath.empty()) {
    // Same rule as the depth plane above: a pass family is an account of ONE
    // frame's depth, so without that frame it would write nothing and exit 0.
    capturePassDepthRejected = true;
  }
  if (capturePassDepthRejected) {
    OutputDebugStringW(L"TF2 Demo Player: invalid --capture-pass-depth; it needs a prefix and a --capture-frame.\n");
    return 13;
  }
  if (!captureRangeDepthPrefix.empty() && captureFramePath.empty()) {
    // R1b: the range family is a per-draw account of ONE frame's depth, so like
    // the pass family it must be refused rather than silently write nothing.
    captureRangeRejected = true;
  }
  if (captureRangeRejected) {
    OutputDebugStringW(L"TF2 Demo Player: invalid --capture-range-depth family; it needs a prefix "
      L"and a --capture-frame (the window is x,y,width,height, the skip a drawn-range index).\n");
    return 13;
  }
  if (!captureSequenceDir.empty() && !captureFramePath.empty()) {
    // N27: one armed tick can only write one picture. Mixing the sequence with a
    // single-frame capture would make the product decide which one wins, so it is
    // a refusal instead of a priority rule.
    captureSequenceRejected = true;
  }
  if (!captureSequenceDir.empty() && captureTick >= 0) {
    // Same reason: --capture-tick names one tick and the sequence names all of
    // them from <startTick>. Two answers to the same question is a refusal.
    captureSequenceRejected = true;
  }
  if (captureSequenceRejected) {
    OutputDebugStringW(L"TF2 Demo Player: invalid --capture-sequence; it needs <dir> <startTick> <count> "
      L"and cannot be combined with --capture-frame or --capture-tick.\n");
    return 13;
  }
  if (cameraInterpRejected) {
    OutputDebugStringW(L"TF2 Demo Player: invalid --camera-interp; use on or off.\n");
    return 13;
  }
  if (cameraScriptRejected) {
    OutputDebugStringW(L"TF2 Demo Player: --camera-script needs a path.\n");
    return 13;
  }
  if (workspaceRejected) {
    OutputDebugStringW(L"TF2 Demo Player: --workspace needs a path.\n");
    return 13;
  }
  if (hudArgumentRejected) {
    OutputDebugStringW(L"TF2 Demo Player: invalid --hud-root/--hud-layout/--hud-scale; refusing to guess.\n");
    return 13;
  }
  if (playbackSpeedRejected) {
    // Same rule: a typo that quietly fell back to 1x would turn a bounded capture
    // run into a sixteen-minute one and the harness would read the timeout as
    // "the feature is broken".
    OutputDebugStringW(L"TF2 Demo Player: invalid --playback-speed; expected a positive multiplier.\n");
    return 13;
  }
  if (outlineArgumentRejected) {
    // Same rule as --world-water: a typo that fell back to `on` or to x-ray
    // would make two frames that were meant to differ identical, and the gate
    // would report "no difference" as a pass.
    OutputDebugStringW(L"TF2 Demo Player: invalid --outline/--outline-depth; --outline takes on|off, --outline-depth takes xray|tested.\n");
    return 13;
  }
  if (playerWeaponAttachArgumentRejected) {
    // Same rule as --outline: a value that fell back to a mode the caller did not
    // ask for would make an on/off A/B pair identical.
    OutputDebugStringW(L"TF2 Demo Player: invalid --player-weapon-attach; it takes on|off.\n");
    return 13;
  }

  if (modelArgumentRejected) {
    OutputDebugStringW(L"TF2 Demo Player: invalid --model-sequence/--model-tick/--model-skinning; refusing to guess.\n");
    return 13;
  }
  if (viewModelArgumentRejected) {
    OutputDebugStringW(L"TF2 Demo Player: invalid --viewmodel/--viewmodel-hand/--viewmodel-fov/--viewmodel-render/--viewmodel-weapon-body/--viewmodel-weapon-attach/--viewmodel-sequence; refusing to guess.\n");
    return 13;
  }
  if (g_logsPanelArgumentRejected) {
    // T54: a rejected argument is a refusal, not a default. A gate that asked
    // for a width and got one the parser invented would measure the inventor.
    OutputDebugStringW(L"TF2 Demo Player: invalid --logstf-width/--logstf-pump-ms; refusing to guess.\n");
    return 13;
  }
  // T54: now that the logstf arguments have been read, attach the panel. Creating
  // its controls is not creating a browser -- the WebView2 object exists only
  // after a URL is imported, which is what makes "an empty panel fetches nothing"
  // true of the product and not only of the controller the probe drives.
  //
  // Anything added between the window's creation and this line that calls
  // logsPanelLayout/Mouse/Command is a silent no-op: those functions return
  // early while g_controller is null. That is the correct behaviour during
  // creation, and it is also why this attach point -- not the earlier one -- is
  // where the options become real.
  {
    static bool s_logsPanelAttached = false;
    if (!s_logsPanelAttached) {
      s_logsPanelAttached = true;
      tf2::native::logsPanelAttach(window, processInstance, g_logsPanelOptions);
    }
  }
  if (invalidWorldWaterArgument) {
    // T2 (2026-10-14): `--world-water` takes on|off and nothing else. Refusing
    // rather than defaulting matters because the pixel claim compares a water-on
    // frame against a water-off frame; a run that was asked for off and drew on
    // would compare a frame with itself and report no difference.
    OutputDebugStringW(L"TF2 Demo Player: invalid --world-water; it takes on or off and nothing else.\n");
    return 13;
  }
  if (invalidWorldDebugArgument) {
    // T11 diagnostic: --world-flat and --world-depth are two answers to the
    // same question and a run may state one. Asking for both would make the
    // capture's meaning depend on argument order, so it is refused.
    OutputDebugStringW(L"TF2 Demo Player: --world-flat and --world-depth cannot be combined.\n");
    return 13;
  }
  if (invalidWorldBlendArgument) {
    // T12 (2026-10-18): same rule, same reason. The terrain on/off pair is the
    // only evidence that the second layer reaches a pixel, so a typo that fell
    // back to `on` would silently produce two identical frames and a gate that
    // reported "no difference" as a pass.
    OutputDebugStringW(L"TF2 Demo Player: invalid --world-blend; it takes on or off and nothing else.\n");
    return 13;
  }
  if (invalidWorldLightmapArgument) {
    // T17: same rule. A typo that fell back to `on` would make the lightmap A/B
    // two copies of one frame and read as "the lightmap changes nothing".
    OutputDebugStringW(L"TF2 Demo Player: invalid --world-lightmap; it takes on or off and nothing else.\n");
    return 13;
  }
  if (invalidWorldLightingArgument) {
    // T24: same rule, and here it decides whether the A/B means anything. A
    // typo that fell back to `off` would produce two copies of the baseline and
    // the gate would report "this semantic changes no pixel" as a measurement.
    OutputDebugStringW(L"TF2 Demo Player: invalid --world-dynamic-light/--world-specular/--world-bump/"
      L"--world-material-bump/--world-bump2/--world-detail; each takes on or off and nothing else.\n");
    return 13;
  }
  // Applied after the argument loop and after normalize(), so an override is
  // the last word on its own field and nothing else. `--quality standard`
  // followed by `--world-bump off` is a valid A/B: the preset sets the other
  // seven fields, the switch removes this one.
  if (worldDynamicLightGiven) persistent.render.dynamicLighting = worldDynamicLightRequested;
  if (worldLightsGiven) persistent.render.worldLights = worldLightsRequested;
  if (worldSky3dGiven) persistent.render.worldSky3d = worldSky3dRequested;
  // CA-04/N18 (task-25): applied here, after normalize(), for the reason the
  // block above gives. Both default to false, which is the value every pinned
  // capture was taken with: with them false the renderer takes the pre-change
  // branch (vertical FOV as given, historical per-pass near/far).
  if (viewModelSourceFovGiven) persistent.render.viewModelSourceFov = viewModelSourceFovRequested;
  if (viewModelUnifiedProjectionGiven) {
    persistent.render.viewModelUnifiedProjection = viewModelUnifiedProjectionRequested;
  }
  // T105: the model lighting switch, and its trace. The trace is stored AFTER
  // the arm because it only has a meaning with the arm on -- the refusal below
  // forbids the combination, so this assignment cannot produce a trace of a
  // frame that was not lit.
  if (modelLightingGiven) {
    // Three values, two flags: leaf implies basic (so the global cube, the sun
    // and every "basic is on" test keep working) and then adds the per-leaf
    // override on top. off is the only value that turns basic off.
    if (modelLightingLeafRequested) {
      persistent.render.modelLighting = tf2::native::RenderSettings::ModelLightingMode::Leaf;
    } else {
      persistent.render.modelLighting = modelLightingRequested
        ? tf2::native::RenderSettings::ModelLightingMode::Basic
        : tf2::native::RenderSettings::ModelLightingMode::Off;
    }
  }
  persistent.render.modelLightingTrace = modelLightingTrace;
  // LT-3: the flag reaches RenderSettings here, in the same cluster as every
  // other override, for the reason the LT-1 block below states -- a --quality
  // preset may have replaced RenderSettings wholesale, so a value written at
  // parse time would be gone by now.
  if (g_cliModelLightwarpGiven) persistent.render.modelLightwarp = g_cliModelLightwarpRequested;
  // LT-4: same cluster, same reason -- after `--quality` has had its say.
  if (g_cliAmbientSmoothGiven) persistent.render.ambientSmooth = g_cliAmbientSmoothRequested;
  if (g_cliAmbientBoostGiven) persistent.render.ambientBoost = g_cliAmbientBoostRequested;
  // LT-2: same cluster, same reason -- applied after `--quality` replaced settings.
  if (g_cliWorldLightsBspGiven) persistent.render.worldlightsBsp = g_cliWorldLightsBspRequested;
  if (g_cliModelWorldLightsGiven) persistent.render.modelWorldLights = g_cliModelWorldLightsRequested;
  // CA-03: same cluster, same reason -- applied after `--quality` replaced settings.
  if (g_cliWorldLightmapEncodeGiven) persistent.render.worldLightmapEncodeGamma = g_cliWorldLightmapEncodeRequested;
  // A16 (2026-12-02): the startup value. The command line wins; without it the
  // settings file's `cosmetics` key (default true) supplies the value. Applied
  // here, after the argument loop and after `--quality` may have replaced
  // RenderSettings wholesale, for the same reason every switch in this cluster
  // is applied here rather than at parse time. The field is copied back so the
  // exit-save persists an explicit --cosmetics decision (the "asked" rule in
  // settings_store.cpp decides whether the key is written at all).
  if (!cosmeticsCliGiven) {
    tf2::native::main_internal::g_cliCosmetics = persistent.render.cosmetics;
  }
  persistent.render.cosmetics = tf2::native::main_internal::g_cliCosmetics;
  if (cosmeticsCliGiven) persistent.cosmeticsGiven = true;
  tf2::native::main_internal::g_cliHalloweenCosmetics = persistent.render.halloweenCosmetics;
  persistent.features.halloweenCosmetics = persistent.render.halloweenCosmetics;
  if (worldSpecularGiven) persistent.render.specular = worldSpecularRequested;
  if (worldBumpGiven) persistent.render.bumpMapping = worldBumpRequested;
  if (worldMaterialBumpGiven) persistent.render.materialBump = worldMaterialBumpRequested;
  // Layer 2's normal is a modifier of layer 1's, so asking for it alone is not a
  // frame this pass can draw: the request is recorded and reported, and the
  // effective flag below stays false. That is the same "requested != effective"
  // split T24 established for the pass switches.
  if (worldBump2Given) persistent.render.bumpMap2 = worldBump2Requested;
  if (worldDetailGiven) persistent.render.detailLayer = worldDetailRequested;
  const bool interactivePlayback = cameraScriptPath.empty() && !hiddenWindow && captureTick < 0;
  const bool playerAirAnimationEnabled = interactivePlayback || captureAirAnimation;
  const bool interactiveLighting = interactivePlayback && captureFramePath.empty()
    && captureSequenceDir.empty();
  // A performance quality override is independent of lighting during playback.
  // Honor the legacy capture arguments used by the pixel gates.
  if (!g_cliLightingPresetGiven && (interactiveLighting || !legacyQualityGiven)) {
    g_cliLightingPresetGiven = true;
    g_cliLightingPresetCleanMatte = true;
    g_cliLightingPresetDa = true;
  }
  // LT-1 (Clean-Matte): one switch, every shading field at once. Placed here,
  // after the loop and after normalize(), for the reason the block above gives --
  // and placed LAST among the overrides on purpose, because a preset naming a
  // whole picture has to be the last word on the fields it names or the run that
  // asked for it would silently get half of it. The consequence is stated rather
  // than hidden: argv order does not decide this. `--lighting-preset clean-matte
  // --world-specular on` and `--world-specular on --lighting-preset clean-matte`
  // both end with specular off, because the preset is applied after the
  // single-semantic block whatever order the two switches appeared in. A run that
  // wants one field back has to ask the preset out of the way first
  // (`--lighting-preset default`), and the trace below prints which one was given.
  if (g_cliLightingPresetGiven && g_cliLightingPresetCleanMatte) {
    // What this repository actually draws. Measured, not assumed: `rimlight` has
    // no channel here, hdr and color correction have none either (this renderer
    // writes LDR directly), and `shadows` is a field with no reader -- so those
    // are recorded as "asked for off and nothing to turn off", never claimed as a
    // pass that was removed. The acceptance plan carries them in a separate
    // section from the channels that do move pixels.
    persistent.render.dynamicLighting = false;
    persistent.render.specular = false;
    persistent.render.bumpMapping = false;
    persistent.render.materialBump = false;
    persistent.render.bumpMap2 = false;
    persistent.render.detailLayer = false;
    // Contract item with no reader in this tree: set so the settings struct says
    // what the run asked for, and let the trace say it has no consumer.
    persistent.render.shadows = false;
    // The Cubemap reflection is not reachable from here: it is `envMap`, resolved
    // at main.cpp:8317-8335, and suppressed there. See the block at that site.
  }
  if (g_cliLightingPresetDa) {
    if (!persistent.anisotropicLevelGiven) persistent.render.anisotropicLevel = 8;
    if (!viewModelSourceFovGiven) {
      persistent.render.viewModelSourceFov = !viewModelFovGiven;
    }
    if (!persistent.antiAliasingQualityGiven
        && captureDepthPath.empty() && capturePassDepthPrefix.empty() && captureRangeDepthPrefix.empty()) {
      persistent.render.antiAliasingQuality = 4;
    }
    if (!persistent.textureMipBiasGiven) persistent.render.textureMipBias = 0;
    persistent.render.daModelLighting = true;
    persistent.render.modelLighting = tf2::native::RenderSettings::ModelLightingMode::Leaf;
    persistent.render.modelLightwarp = false;
    persistent.render.ambientSmooth = false;
    persistent.render.ambientBoost = false;
    persistent.render.worldlightsBsp = false;
    persistent.render.modelWorldLights = !g_cliModelWorldLightsGiven || g_cliModelWorldLightsRequested;
    persistent.render.worldLightmapEncodeGamma = false;
  }
  if (invalidWorldGeometryArgument) {
    // T12: `all|terrain|sky|none`. `terrain`, `sky` and `none` are the frames
    // the region and empty-pixel proofs are computed from; a typo that fell back
    // to `all` would make the mask the whole world and the claim vacuous.
    OutputDebugStringW(L"TF2 Demo Player: invalid --world-geometry; it takes all, terrain, sky or none.\n");
    return 13;
  }
  if (invalidWorldHoleTraceArgument) {
    OutputDebugStringW(L"TF2 Demo Player: invalid --world-hole-trace; it takes screen points as x,y;x,y.\n");
    return 13;
  }
  if (invalidWorldFaceTraceArgument) {
    OutputDebugStringW(L"TF2 Demo Player: invalid --world-face-trace-points; it takes screen points as x,y;x,y.\n");
    return 13;
  }
  if (worldFovArgumentRejected) {
    // C2: a refused world FOV must not fall back to the stored one, or a gate
    // that asked for 100 and silently got 90 would measure the wrong picture.
    OutputDebugStringW(L"TF2 Demo Player: invalid --world-fov; it takes a number of degrees (clamped to 40..120).\n");
    return 13;
  }
  if (worldLightsArgumentRejected) {
    // N21: same rule. --world-lights takes on|off and nothing else; falling back
    // to either side would make the A/B meaningless.
    OutputDebugStringW(L"TF2 Demo Player: invalid --world-lights; it takes on or off and nothing else.\n");
    return 13;
  }
  if (worldSky3dArgumentRejected) {
    // T105: same rule, and it matters more here: this switch decides whether a
    // second draw happens at all, so an unreadable value must not leave the
    // pass quietly on or quietly off.
    OutputDebugStringW(L"TF2 Demo Player: invalid --world-sky-3d; it takes on or off and nothing else.\n");
    return 13;
  }
  if (viewModelSourceFovArgumentRejected) {
    // CA-04: same rule. The switch decides whether the FOV number is read as a
    // horizontal 4:3 angle or a vertical one; a value that fell back either way
    // would make the A/B two copies of one projection.
    OutputDebugStringW(L"TF2 Demo Player: invalid --vm-fov-source; it takes on or off and nothing else.\n");
    return 13;
  }
  if (viewModelUnifiedProjectionArgumentRejected) {
    // N18: same rule. Falling back to either side would make the depth-fight
    // A/B meaningless.
    OutputDebugStringW(L"TF2 Demo Player: invalid --vm-unified-projection; it takes on or off and nothing else.\n");
    return 13;
  }
  if (worldDynamicBrushArgumentRejected) {
    // DB-2: same rule. Falling back to either side would make the off-control
    // and the on-arm two copies of the same picture.
    OutputDebugStringW(L"TF2 Demo Player: invalid --world-dynamic-brush; it takes on or off and nothing else.\n");
    return 13;
  }
  if (modelLightingArgumentRejected) {
    // T105: same rule as the switches above. "off" is the value every pinned
    // capture on this tree was taken with, so a run whose value could not be
    // read must fail rather than pick one: picking "off" would make a mistyped
    // --lighting look like a clean baseline re-run, and picking "basic" would
    // move a baseline someone else is comparing against.
    OutputDebugStringW(L"TF2 Demo Player: invalid --lighting; it takes off, basic or leaf and nothing else.\n");
    return 13;
  }
  if (cosmeticsArgumentRejected) {
    // task-41: same rule as the switches above, and it matters more here: this
    // switch decides whether a second draw happens at all, and a silent fallback
    // would make an on/off comparison measure nothing.
    OutputDebugStringW(L"TF2 Demo Player: invalid --cosmetics; it takes on, basic or off and nothing else.\n");
    return 13;
  }
  // SET-1 (wiring for F): the panel's runtime targets. The first-person bundle is
  // ONE checkbox for three flags; A13/A15/A16 are individual switches. All are
  // live pointers, so a checkbox toggles the same value the CLI writes.
  {
    tf2::native::SettingsRuntimeBindings settingsBindings;
    settingsBindings.firstPerson = &tf2::native::main_internal::g_cliFirstPerson;
    settingsBindings.gestureLayer = &tf2::native::main_internal::g_cliGestureLayer;
    settingsBindings.footOrientation = &tf2::native::main_internal::g_cliFootOrientation;
    settingsBindings.switchAnimation = &tf2::native::main_internal::g_cliSwitchAnimation;
    settingsBindings.bulletTracer = &tf2::native::main_internal::g_cliBulletTracer;
    settingsBindings.cosmetics = &tf2::native::main_internal::g_cliCosmetics;
    settingsBindings.halloweenCosmetics = &tf2::native::main_internal::g_cliHalloweenCosmetics;
    settingsBindings.onToggled = [&settingsBindings](
        const char* key, bool value, bool saved) {
      const int switchRuntime = settingsBindings.switchAnimation
        ? (*settingsBindings.switchAnimation ? 1 : 0) : -1;
      const int tracerRuntime = settingsBindings.bulletTracer
        ? (*settingsBindings.bulletTracer ? 1 : 0) : -1;
      traceFmt("settings: toggle key=%s value=%d saved=%d firstPerson=%d gesture=%d foot=%d"
        " switch=%d tracer=%d cosmetics=%d",
        key ? key : "-", value ? 1 : 0, saved ? 1 : 0,
        tf2::native::main_internal::g_cliFirstPerson ? 1 : 0,
        tf2::native::main_internal::g_cliGestureLayer ? 1 : 0,
        tf2::native::main_internal::g_cliFootOrientation ? 1 : 0,
        switchRuntime, tracerRuntime,
        tf2::native::main_internal::g_cliCosmetics ? 1 : 0);
    };
    tf2::native::bindSettingsPanelContext(&persistent, settingsBindings);
  }
  if (persistent.render.modelLightingTrace
      && persistent.render.modelLighting == tf2::native::RenderSettings::ModelLightingMode::Off) {
    // T105: a trace of an unlit frame is a picture of the albedo, not of a
    // normal, and the two are easy to confuse in a report. Refused rather than
    // quietly ignored for exactly that reason.
    OutputDebugStringW(L"TF2 Demo Player: --lighting-trace needs --lighting basic; on its own it would render the ordinary frame.\n");
    return 13;
  }
  if (g_chaseCameraDistanceRejected) {
    traceFmt("chase: switch=distance refused=missing-value");
    std::fprintf(stderr, "TF2 Demo Player: chase distance needs a value.\n");
    std::fflush(stderr);
    return 2;
  }
  if (invalidViewModelEffectArgument) {
    // T2 (2026-10-14): same rule for the three advanced-material switches.
    OutputDebugStringW(L"TF2 Demo Player: invalid --viewmodel-phong/--viewmodel-bump/--viewmodel-selfillum; each takes on or off.\n");
    return 13;
  }
  if (g_cliLightingPresetRejected > 0) {
    // LT-1: `clean-matte|default` and nothing else. Refused rather than falling
    // back to `default`, because a typo that drew the ordinary frame would be
    // read as "the preset does nothing".
    OutputDebugStringW(L"TF2 Demo Player: invalid --lighting-preset; expected da, clean-matte, or default.\n");
    return 13;
  }
  if (g_cliModelLightwarpRejected > 0) {
    // Same rule as the two blocks above: a value this switch does not define is
    // refused rather than read as off, because a typo that drew the ordinary
    // frame would be reported as "the switch does nothing".
    OutputDebugStringW(L"TF2 Demo Player: invalid --model-lightwarp; it takes on or off and nothing else.\n");
    return 13;
  }
  if (g_cliAmbientRejected > 0) {
    // LT-4: both switches take on|off and nothing else. One message for both
    // because the arm is one guard; refused rather than defaulted to off for the
    // reason above.
    OutputDebugStringW(L"TF2 Demo Player: invalid --ambient-smooth/--ambient-boost; each takes on or off and nothing else.\n");
    return 13;
  }
  if (g_cliModelWorldLightsRejected > 0) {
    OutputDebugStringW(L"TF2 Demo Player: invalid --model-worldlights; expected on or off.\n");
    return 13;
  }
  if (g_cliWorldLightsBspRejected > 0) {
    // LT-2: --worldlights-bsp takes on|off only; a typo must not draw the
    // ordinary frame and be reported as "the switch did nothing".
    OutputDebugStringW(L"TF2 Demo Player: invalid --worldlights-bsp; it takes on or off and nothing else.\n");
    return 13;
  }
  if (g_cliWorldLightmapEncodeRejected > 0) {
    // CA-03: --world-lightmap-encode takes linear|gamma only; a typo must not
    // draw the ordinary frame and be reported as "the switch did nothing".
    OutputDebugStringW(L"TF2 Demo Player: invalid --world-lightmap-encode; it takes linear or gamma and nothing else.\n");
    return 13;
  }
  if (tf2::native::main_internal::g_cliUiShellRejected > 0) {
    OutputDebugStringW(L"TF2 Demo Player: invalid --ui-shell; it takes on or off and nothing else.\n");
    return 13;
  }
  if (tf2::native::main_internal::g_cliUiShellD2dRejected > 0) {
    OutputDebugStringW(L"TF2 Demo Player: invalid --ui-shell-d2d; it takes on or off and nothing else.\n");
    return 13;
  }
  if (tf2::native::main_internal::g_cliUiShellD2d
      && tf2::native::main_internal::g_cliUiShellLegacy) {
    OutputDebugStringW(L"TF2 Demo Player: --ui-shell-d2d and --ui-shell-legacy cannot both be on.\n");
    return 13;
  }
  // The legacy switch names the existing Win32 shell explicitly; it must not be
  // defeated by a later --ui-shell off on the same command line.
  if (tf2::native::main_internal::g_cliUiShellLegacy) {
    tf2::native::main_internal::g_cliUiShell = true;
  }
  if (interactivePlayback) {
    // Preserve low, nonzero BSP luxels when packing the 8-bit lightmap atlas.
    if (!g_cliLightingPresetDa && !g_cliWorldLightmapEncodeGiven) {
      persistent.render.worldLightmapEncodeGamma = true;
    }
    if (!g_cliLightingPresetDa && !modelLightingGiven) {
      persistent.render.modelLighting = tf2::native::RenderSettings::ModelLightingMode::Basic;
    }
    if (!worldDynamicBrushGiven) worldDynamicBrushRequested = true;
    const char* lighting = "off";
    if (persistent.render.modelLighting == tf2::native::RenderSettings::ModelLightingMode::Basic) lighting = "basic";
    if (persistent.render.modelLighting == tf2::native::RenderSettings::ModelLightingMode::Leaf) lighting = "leaf";
    traceFmt("gpu: playback rendering lighting=%s dynamicBrush=%d lightmapEncode=%s",
      lighting, worldDynamicBrushRequested ? 1 : 0,
      g_cliLightingPresetDa ? "rgba16f" : (persistent.render.worldLightmapEncodeGamma ? "gamma" : "linear"));
  }
  renderer.setSettings(persistent.render);
  // D-33b: the budget goes in after the settings, so a --quality preset that
  // replaced RenderSettings wholesale cannot drop the value, and before anything
  // uploads, so the world's plan is the first reader. 0 = derive from the adapter.
  renderer.setAtlasBudgetMib(textureBudgetMibGiven ? textureBudgetMibValue : 0);
  g_d2dRelaunchLowMemory = persistent.render.preset == tf2::native::QualityPreset::LowMemory;
  // C2: apply --world-fov once, here -- the settings are in and nothing has drawn
  // yet. The clamp lives with the setter, so 10 is reported as 40 rather than
  // silently kept.
  if (worldFovGiven) {
    renderer.setWorldFovFromCli(worldFovCli);
    traceFmt("camera: world-fov source=cli requested=%.4f applied=%.4f",
      worldFovCli, renderer.worldFov());
  }
  // The native shell uses the installed TF2 `tf` directory as its first
  // resource boundary; Demo header parsing and the first resource selection pass are active.
  std::vector<std::filesystem::path> candidates;
  if (!commandTfRoot.empty()) {
    // An explicit command-line root is an operator decision. Do not silently
    // switch to another Steam installation when that path is moved or missing.
    // The search below is therefore NOT run in this branch: with another
    // install in the list, findInstalled silently connects the D:\SteamLibrary
    // install whenever the operator's path is missing or moved -- the
    // wrong-path use this comment promises not to do. T4 reproduced exactly
    // that: --tf-root pointing at a nonexistent directory still started with
    // the Steam install connected, and the window title read as if the TF2
    // resources were fine. A valid explicit root is unaffected: it is the only
    // candidate here, so findInstalled either returns it or the program reports
    // the root as missing.
    candidates = {commandTfRoot};
  } else {
    // AUTOCFG (owner 2026-12-03): no --tf-root means an ordinary double-click.
    // Search the ordered candidate list the helper builds, remember the answer
    // so the next launch is instant, and refuse with a window (not a console)
    // when there is nothing to connect to.
    const auto startup = tf2::native::resolveStartupTfRoot(
      autoTfRootCandidates(tf2::native::executableDirectory(), persistent.tfRoot), {});
    std::filesystem::path pickedRoot;
    const bool interactiveMissingRoot =
      !startup.found && cameraScriptPath.empty() && !hiddenWindow && captureTick < 0;
    if (interactiveMissingRoot) {
      const int promptChoice = MessageBoxW(
        window,
        (std::wstring(tf2::native::uiText(tf2::native::UiTextId::TfNotFoundIntro))
          + tf2::native::uiText(tf2::native::UiTextId::TfSelectPrompt)).c_str(),
        tf2::native::uiText(tf2::native::UiTextId::TfSelectTitle),
        MB_OKCANCEL | MB_ICONINFORMATION | MB_SETFOREGROUND);
      if (promptChoice == IDOK) {
        BROWSEINFOW browse{};
        browse.hwndOwner = window;
        browse.lpszTitle = tf2::native::uiText(tf2::native::UiTextId::TfSelectBrowse);
        browse.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
        PIDLIST_ABSOLUTE idList = SHBrowseForFolderW(&browse);
        if (idList) {
          wchar_t folderPath[MAX_PATH]{};
          const bool gotPath = SHGetPathFromIDListW(idList, folderPath) != FALSE;
          CoTaskMemFree(idList);
          if (gotPath && folderPath[0] != L'\0') {
            const std::filesystem::path chosen(folderPath);
            if (tf2::native::AssetRoot{chosen}.valid()) {
              pickedRoot = chosen;
            } else if (tf2::native::AssetRoot{chosen / L"tf"}.valid()) {
              pickedRoot = chosen / L"tf";
            }
          }
        }
      }
    }
    if (!startup.found && pickedRoot.empty()) {
      if (arguments) { LocalFree(arguments); arguments = nullptr; }
      showTfRootMissingPopup(startup.searched);
      return 17;
    }
    const std::filesystem::path resolvedStartupRoot = startup.found ? startup.root : pickedRoot;
    candidates = {resolvedStartupRoot};
    if (persistent.tfRoot != resolvedStartupRoot) {
      // Same "asked" discipline as the other persisted keys: only a root this
      // run discovered is written, and it goes through the one ini writer.
      persistent.tfRoot = resolvedStartupRoot;
      tf2::native::saveSettings(persistent);
    }
  }
  // D2D step 2: the startup window reads TF2 Build/Secondary from the same root
  // the renderer is about to load. On a first run the controller was built
  // before AUTOCFG discovered that root, so refresh it here -- D2D mode only, so
  // every other run's controller state is exactly what it was.
  if (g_d2dShellMode && !candidates.empty()) {
    nativeUi.setTfRoot(candidates.front());
  }
  if (arguments) { LocalFree(arguments); arguments = nullptr; }
  tf2::native::AssetRoot assets;
  std::string cacheStatus;
  std::filesystem::path cacheDirectory;
  std::string hashStatus;
  std::string demoSha256;
  std::size_t modelCompanionMissing = 0;
  std::size_t modelVpkHits = 0;
  std::size_t modelLooseHits = 0;
  std::size_t modelUnknownPaths = 0;
  std::size_t itemSchemaHits = 0;
  std::size_t itemSchemaMisses = 0;
  tf2::native::ModelFeatureStatus modelAttachmentStatus = tf2::native::ModelFeatureStatus::Unknown;
  tf2::native::ModelFeatureStatus modelBodygroupStatus = tf2::native::ModelFeatureStatus::Unknown;
  tf2::native::ModelFeatureStatus modelViewModelStatus = tf2::native::ModelFeatureStatus::Unknown;
  std::size_t modelBoneCount = 0;
  std::size_t modelAttachmentCount = 0;
  std::size_t modelBodyPartCount = 0;
  bool modelPosePreflight = false;
  std::string itemSchemaStatus = "missing";
  std::unique_ptr<tf2::native::ItemSchema> itemSchema;
  tf2::native::DemoHeader demoHeader;
  tf2::native::DemoIndex demoIndex;
  tf2::native::DemoNetworkSummary demoNetworkSummary;
  tf2::native::EntityInterpIndex g_entityInterpIndex;
  tf2::native::EntityInterpLimits g_entityInterpLimits;
  g_workspaceCameraEnabled = interactivePlayback && g_d2dShellMode && !g_debugCamera && !g_chaseCamera;
  const bool primaryPaneChaseEnabled = g_workspaceCameraEnabled
    || (primaryPaneThirdRequested && !g_debugCamera && !g_chaseCamera);
  const bool useAuthoredGait = interactivePlayback && !animationBlendModeSpecified && !tickPhasePure;
  if (useAuthoredGait) animationBlendMode = tf2::native::AnimationBlendMode::PoseGrid;
  if (interactivePlayback) {
    // Enable the full interactive playback suite automatically when launching
    // the exe directly without external wrapper switches (headless/gate runs
    // keep interactivePlayback == false so all baselines stay byte-identical).
    if (!tf2::native::main_internal::g_cliMoveBlendGiven) {
      tf2::native::main_internal::g_cliMoveBlendSource = true;
    }
    if (!tf2::native::main_internal::g_cliProjectileModelsGiven) {
      tf2::native::main_internal::g_cliProjectileModels = true;
    }
    if (!tf2::native::main_internal::g_cliDeathVisibilityGiven) {
      tf2::native::main_internal::g_cliDeathVisibility = true;
    }
    if (!tf2::native::main_internal::g_cliHideRagdollsGiven) {
      tf2::native::main_internal::g_cliHideRagdolls = true;
    }
  }
  const bool reviewLauncherImport = g_d2dShellMode && interactivePlayback
    && (launcherImport || commandDemo.empty()
        || (captureFramePath.empty() && !demoTickAuditRequested
            && resultsSelectCli < 0 && g_uiListClickCli < 0));
  const bool analysisScanEnabled = analysisScanRequested || interactivePlayback || reviewLauncherImport;
  const bool defaultEntityInterp =
      interactiveLighting && !tf2::native::main_internal::g_cliEntityInterpSpecified;
  tf2::native::WearableSlotCapture wearableSlotCapture;
  using tf2::native::PredecodedModelTexture;
  using tf2::native::PrebuiltStaticPropModel;
  using tf2::native::PreparedPlaybackMap;
  const auto runParallelRange = [](std::size_t count, auto&& workerFn) {
    tf2::native::runParallelRange(count, workerFn);
  };
  const tf2::native::MapPrepareConfig mapPrepareConfig{
    worldKeepMapWinding, worldFlipDispWinding, worldExtraStaticClasses,
    worldDynamicBrushRequested, worldHoleClassifyRequested,
    persistent.render.worldLightmapEncodeGamma,
    persistent.render.preset == tf2::native::QualityPreset::LowMemory,
    !g_cliLightingPresetGiven || !g_cliLightingPresetCleanMatte || g_cliLightingPresetDa,
    g_cliLightingPresetDa
  };
  const auto prepareMap = [mapPrepareConfig](tf2::native::AssetRoot root, const std::string& name) {
    return tf2::native::preparePlaybackMap(
      mapPrepareConfig, std::move(root), name, mountReplayArchives, traceNowMs);
  };
  std::future<PreparedPlaybackMap> mapPreparation;
  std::string preloadedMap;
  std::filesystem::path preloadedTfRoot;
  DemoSessionRequest demoRequest{commandDemo, candidates, commandTfRoot,
    persistent.tfRoot, nativeUi, g_timelineReview, g_timelineReviewOffset,
    g_timelineReviewOpenedByArgument, demoTickAuditRequested, analysisScanEnabled,
    tf2::native::main_internal::g_cliCosmetics || tickPhasePure, tickPhasePure,
    defaultEntityInterp || tf2::native::main_internal::g_cliEntityInterp, defaultEntityInterp,
    tf2::native::main_internal::g_cliEntityInterpTrace,
    resultsSelectCli, g_cliHudReview, g_cliHudTimelineFocus};
  demoRequest.archiveEntityStatesOnDisk = interactivePlayback
    || persistent.render.preset == tf2::native::QualityPreset::LowMemory;
  demoRequest.retainArchivedEntityDeltas = interactivePlayback;
  demoRequest.captureProjectileModels = tf2::native::main_internal::g_cliProjectileModels;
  demoRequest.capturePlayerVisibility = tf2::native::main_internal::g_cliDeathVisibility
    || tf2::native::main_internal::g_cliFirstPerson;
  demoRequest.captureViewModelSequences = tf2::native::main_internal::g_cliFirstPerson;
  demoRequest.confirmAfterOpen = !reviewLauncherImport;
  if (interactivePlayback) {
    const char* disableProg = std::getenv("TF2_DISABLE_PROGRESSIVE_LOAD");
    demoRequest.progressiveLoad = !(disableProg && disableProg[0] == '1' && disableProg[1] == '\0');
    tf2::native::Renderer::precompileStartupShadersAsync();
    demoRequest.prepareMap = [&](const tf2::native::AssetRoot& root, const std::string& mapName) {
      if (mapPreparation.valid()) mapPreparation = {};
      preloadedMap = mapName;
      preloadedTfRoot = root.tfDirectory;
      try {
        mapPreparation = std::async(std::launch::async, prepareMap, root, mapName);
        traceFmt("perf: mapPrepare queued map=%s", mapName.c_str());
      } catch (const std::system_error& e) {
        traceFmt("perf: mapPrepare queue failed reason=%s", e.what());
      }
    };
  }
  std::unique_ptr<LauncherSurface> launcherSurface;
  DemoSession demoSession{assets, cacheStatus, cacheDirectory, hashStatus,
    demoSha256, itemSchemaStatus, itemSchema, demoHeader, demoIndex, demoNetworkSummary,
    g_entityInterpIndex, g_entityInterpLimits, wearableSlotCapture,
    modelLooseHits, modelVpkHits, modelUnknownPaths, itemSchemaHits, itemSchemaMisses};
  // D2D step 3: the startup window re-opens through this same session object, so
  // the analysis scan and the playback binding see the product's one set of
  // globals. Set before the first ShowWindow, i.e. before a click can arrive.
  g_d2dDemoSession = &demoSession;
  g_d2dTfCandidates = candidates;
  g_d2dRequestedTfRoot = commandTfRoot;
  g_d2dFallbackTfRoot = persistent.tfRoot;
  if (reviewLauncherImport) {
    launcherSurface = std::make_unique<LauncherSurface>();
    if (!launcherSurface->open(window)) {
      MessageBoxW(window, tf2::native::uiText(tf2::native::UiTextId::LauncherInitFailed), L"TF2 Demo Player", MB_OK | MB_ICONERROR);
      return 12;
    }
    g_launcherImport.load = LauncherLoad::ChooseDemo;
    ShowWindow(window, showCommand);
    if (!commandDemo.empty()) {
      d2dOpenDemoPath(commandDemo);
    } else {
      const DWORD autoLen = GetEnvironmentVariableW(L"TF2_D2D_AUTO_DEMO", nullptr, 0);
      if (autoLen > 1) {
        std::wstring autoDemo(autoLen, L'\0');
        const DWORD written = GetEnvironmentVariableW(L"TF2_D2D_AUTO_DEMO", autoDemo.data(), autoLen);
        if (written > 0 && written < autoLen) {
          autoDemo.resize(written);
          d2dOpenDemoPath(std::filesystem::path(autoDemo));
        }
      }
    }
    if (!runLauncherImport(window, *launcherSurface, g_d2dRuntime, g_launcherImport,
          commandDemo, demoSession, demoRequest)) return 0;
  } else if (openDemoSession(demoSession, demoRequest) == DemoSessionStatus::DemoOpenFailed) {
    return 2;
  }
  const double stage2StartMs = tf2::native::main_internal::traceNowMs();
  g_perfMilestones.prepStartMs = stage2StartMs;
  double stage2EntityMs = 0.0;
  double stage2BspVpkMs = 0.0;
  double stage2AudioUiMs = 0.0;
  double stage2GpuReloadMs = 0.0;
  g_d2dBroadcastEnabled = hudBroadcastCli;
  if (g_d2dShellMode && demoHeader.valid) {
    const bool stv = demoHeader.recordingType == tf2::native::DemoRecordingType::SourceTv;
    g_demoBroadcaster = stv ? "SourceTV" : "?";
    for (const auto& identity : demoNetworkSummary.userInfos) {
      if (!identity.parsed || identity.name.empty()) continue;
      if (stv ? identity.isHltv
              : (!identity.isHltv && demoNetworkSummary.setViewCount > 0
                 && identity.entityIndex == demoNetworkSummary.lastViewEntity)) {
        g_demoBroadcaster = identity.name;
        break;
      }
    }
  }
  // T71/T72: bind the workspace to the demo that was just decoded. Done before
  // the loop so a workspace that failed to load is in the trace before any step
  // runs, and because the demo's own event table is what makes an event bookmark
  // verifiable rather than a tick the caller hoped for.
  if (!workspacePath.empty()) {
    const std::int32_t workspaceEndTick = demoHeader.valid ? demoHeader.ticks : -1;
    beginReviewSession(workspacePath, commandDemo, demoSha256, workspaceEndTick,
      demoNetworkSummary.gameEvents);
  }
  auto damageEvents = hudCollectDamageEvents(demoNetworkSummary);
  bool lastSceneOutline = g_overlayToggle.enabled();
  bool lastSceneDamageMode = g_stackDamageNumbers;
  bool lastSceneDamageNumbers = persistent.render.showDamageNumbers;
  bool lastSceneProjectileTrajectory = persistent.render.projectileTrajectory;
  bool lastSceneBulletTracer = persistent.render.bulletTracer;
  tf2::native::ModelRenderRequestStats modelRequestStats;
  std::vector<tf2::native::ModelRenderRequest> modelRenderRequests;
  // Per-modelPath animation cache. It is filled lazily on the first scene update
  // that references a model, so a demo that never spawns a weapon never pays for
  // decoding one, and no model is decoded twice.
  tf2::native::AnimationBindingCache animationBindings;
  animationBindings.reset(&assets);
  // A second cache for the first-person pass, deliberately not the one above:
  // that cache's resolve counters are what weapon-animation-check.sh asserts on,
  // and routing the ViewModel's own model through it would move an entity
  // reading for a first-person reason. The two passes also have different
  // lifetimes -- the entity cache is hit for every instance of every scene
  // update, while this one holds the single model the pass draws.
  tf2::native::AnimationBindingCache viewModelAnimations;
  viewModelAnimations.reset(&assets);
  // What the last scene update actually animated, for the title and the gates.
  // These are the readings that make "the product is animating" checkable from
  // outside the process instead of only from a probe.
  struct AnimationSceneStats {
    std::size_t instancesWithAnimationInput = 0;
    std::size_t instancesSkinned = 0;
    std::size_t instancesBindPose = 0;
    std::size_t boneMatricesUploaded = 0;
    std::size_t bindingsResolved = 0;
    std::size_t bindingsUsable = 0;
    std::size_t cacheHits = 0;
    std::size_t archiveReads = 0;
    std::int32_t lastSequence = -1;
    int lastFrame = 0;
    int lastFrameCount = 0;
    std::string lastStatus = "none";
    std::string lastModel;
    std::string lastReason;
    // The T1 claim is not "matrices were uploaded" -- a bind pose uploads
    // matrices too. It is "the sampled frame of a real weapon/projectile entity
    // moves as the demo advances". That needs a named witness and a count of how
    // many times its frame actually changed, because a single scene update can
    // only ever show one frame.
    std::string witnessModel;
    std::int32_t witnessEntity = -1;
    std::int32_t witnessSequence = -1;
    int witnessFrame = 0;
    int witnessFrameCount = 0;
    std::size_t witnessObservations = 0;
    std::size_t witnessChanges = 0;
    std::size_t frameAdvances = 0;
    // Separates "the demo carries no cycle for these entities" from "it carries
    // one and it never moves". Without both, advances=0 is ambiguous between a
    // wiring gap and a static scene, and the two need different work.
    std::size_t cycleInstances = 0;
    std::size_t cycleNonZero = 0;
    std::size_t cycleChanges = 0;
    std::unordered_map<std::int32_t, int> lastFrameByEntity;
    std::unordered_map<std::int32_t, int> changesByEntity;
    std::unordered_map<std::int32_t, float> lastCycleByEntity;
    // The T1 target class is weapons, projectiles and wearables -- player
    // animation is a separate problem because these demos carry no sequence for
    // CTFPlayer. The witness is therefore restricted to that class, while
    // `frameAdvances` still counts every entity so a demo that only animates
    // world props reads as "advances=N, target witness none" instead of looking
    // like a wiring failure.
    std::size_t targetAdvances = 0;
    // How many weapon/projectile/wearable instances were skinned at all. Without
    // this, `targetAdvances=0` and `targetPose=0` have two opposite readings --
    // "no weapon was drawn in this window" and "weapons were drawn and did not
    // move" -- and the plan's T1 witness question ("is the cursor live, or does
    // the asset have no visible motion?") cannot be answered from the run. One is
    // a demo-content boundary, the other is a wiring defect.
    std::size_t targetClassInstances = 0;
    std::string targetWitnessModel;
    std::int32_t targetWitnessEntity = -1;
    std::int32_t targetWitnessSequence = -1;
    int targetWitnessFrame = 0;
    int targetWitnessFrameCount = 0;
    std::size_t targetWitnessChanges = 0;
    std::size_t targetWitnessObservations = 0;
    // Did the witness's own uploaded pose actually move, and if not, why not:
    // localFrame/sectionFrames come from the decoder and say whether the
    // animation carries one frame block for its whole span.
    int targetWitnessLocalFrame = 0;
    int targetWitnessSectionFrames = 0;
    std::size_t targetWitnessPoseChanges = 0;
    std::size_t targetPoseChanges = 0;
    std::size_t poseChanges = 0;
    std::size_t witnessPoseChanges = 0;
    int witnessLocalFrame = 0;
    int witnessSectionFrames = 0;
    std::unordered_map<std::int32_t, std::uint64_t> poseHashByEntity;
    std::unordered_map<std::int32_t, int> poseChangesByEntity;
    // "The uploaded bone count equals the valid bone count" as a reading rather
    // than as an assumption: every skinned instance must have produced exactly
    // as many matrices as it declared valid bind bones.
    std::size_t boneCountMismatches = 0;
    std::size_t gpuSkinnedInstances = 0;
    std::size_t gpuBoneMatrices = 0;
    // Playback position of the last scene update. A tick that goes backwards
    // means the demo was restarted or rewound, and the per-entity frame/cycle
    // history describes a different run from then on.
    std::int32_t lastObservedTick = 0;
    bool hasObservedTick = false;
    // Per-update readings are cleared before each scene update; the cumulative
    // ones above are not. Assigning a fresh AnimationSceneStats{} every update
    // (which is what this used to do) wiped the per-entity history along with
    // them, so no update could ever compare a frame against the previous one and
    // advances stayed at zero no matter how long the demo ran.
    void resetPerUpdate() {
      instancesWithAnimationInput = 0;
      instancesSkinned = 0;
      instancesBindPose = 0;
      boneMatricesUploaded = 0;
      // `targetClassInstances` is "how many weapon/projectile/wearable models are
      // in this update's draw list", so it belongs with the per-update readings
      // above. Left out, it accumulated across every scene update and read
      // 8139/16588/24637 at the three witness ticks -- a number that looks like
      // "how many weapons are drawn" and is actually a running total. It is
      // deliberately the only field added here: `poseChanges`, `advances`,
      // `targetPose` and `cycle` are cumulative by design (the gates read them as
      // "ever moved", and resetting them would silently change those readings),
      // which is exactly why the new field's kind has to be stated rather than
      // inferred from its neighbours.
      targetClassInstances = 0;
      bindingsResolved = 0;
      bindingsUsable = 0;
      cacheHits = 0;
      archiveReads = 0;
      lastSequence = -1;
      lastFrame = 0;
      lastFrameCount = 0;
      lastStatus = "none";
      lastModel.clear();
      lastReason.clear();
    }
  };
  AnimationSceneStats animationStats;
  // T61: one animation clock per player entity, keyed by entity index, plus the
  // idle/moving sequence choice per model path. The clock state is the thing the
  // product must not lose between scene updates: a cycle that restarts every
  // frame is a pose that never advances, which is the defect the demo-mode
  // continuity reading exists to catch.
  struct PlayerAnimationRuntime {
    tf2::native::AnimationClockState clock;
    tf2::native::AnimationSpeedWindow speedWindow;
    tf2::native::AnimationSequenceTransition sequenceTransition;
    tf2::native::PlayerAirAnimation air;
    bool hasLastOrigin = false;
    float lastOrigin[3] = {0.0f, 0.0f, 0.0f};
    double lastOriginTick = 0.0;
    bool lastOriginInterpolated = false;
    bool lastOriginFractional = false;
    std::int32_t lastAuthoredGaitSequence = -1;
    // T105-n17: the heading this body was last seen travelling in, in degrees,
    // and whether one has ever been measured. The scene update runs several
    // frames per demo tick and only the first frame of a tick can measure an
    // origin delta, so without persisting the heading the aim layer would exist
    // for one frame of the tick and vanish for the next: one server state drawn
    // as two poses.
    bool hasHeading = false;
    float headingDegrees = 0.0f;
    std::int32_t sequence = -1;
    std::string sequenceLabel;
    float speed = 0.0f;
    bool moving = false;
    // T84 state layer. The health pair is the flinch trigger: the server sends
    // m_iHealth on the player every time it changes, so "this body lost health
    // since the previous scene tick" is measurable without the animation-event
    // enum that these demos do not carry a usable mapping for. Both fields are
    // written only when a NEW tick is observed, because the scene update runs
    // several frames per demo tick and a per-frame comparison would fire the
    // one-shot again on every frame of the same damage tick.
    bool hasLastHealth = false;
    std::int32_t lastHealth = 0;
    std::int32_t lastHealthTick = 0;
    // The one-shot window, in demo ticks: start tick and tick count. Zero
    // count means no one-shot is running.
    bool oneShotActive = false;
    std::int32_t oneShotStartTick = 0;
    std::int32_t oneShotTicks = 0;
    std::string oneShotLabel;
    // A11: the foot-orientation state machine and the reading this tick
    // produced. One per entity; the scene update runs several frames per demo
    // tick and a repeat frame must return the cached reading, not integrate.
    tf2::native::FootYawState footYaw;
    tf2::native::FootYawResult footYawCache;
    // A12: the TE-driven gesture layer. Default off; the arm is opt-in
    // because slot contents are a visible picture change. The cursor and
    // last tick make a rewound playback restart the layer instead of
    // skipping events it already consumed.
    tf2::native::GestureLayerState gesture;
    std::int32_t gestureEventCursor = 0;
    std::int32_t gestureLastTick = 0;
    bool gestureHasLastTick = false;
    std::int32_t reloadSyncWeapon = -1;
    std::int32_t reloadSyncMode = 0;
    bool reloadSyncInReload = false;
    std::int32_t reloadSyncClip = -1;
    float reloadSyncNextPrimaryAttack = -1.0f;
    std::int32_t lastGestureWeaponEntity = -1;
    std::string lastGestureWeaponFamily;
    bool minigunWasSpunUp = false;
    float minigunBarrelAngleRad = 0.0f;
    float minigunBarrelSpeedRadPerSec = 0.0f;
    std::int32_t minigunLastTick = -1;
    // PERF-2: cached pose for staggered 2-frame distant 3P player throttling & exact sub-tick reuse.
    tf2::native::AnimationSampleResult cachedSample;
    std::int32_t cachedSampleSequence = -1;
    std::int32_t cachedSampleTick = -2;
    const tf2::native::AnimationBinding* cachedSampleBinding = nullptr;
    float cachedSampleCycle = -1.0f;
    std::int32_t cachedSampleActionSeq = -1;
    std::int32_t cachedSampleJumpSeq = -1;
    std::int64_t cachedSampleWeaponHandle = -1;
    std::size_t cachedSampleBlendCount = 0;
    tf2::native::AnimationPoseInput cachedSamplePose{};
  };
  std::unordered_map<std::int32_t, PlayerAnimationRuntime> playerAnimationRuntimes;
  std::unordered_map<std::uint16_t, std::vector<const tf2::native::PlayerAnimEventSample*>>
    playerAnimationEvents;
  for (const auto& event : demoNetworkSummary.playerAnimEvents) {
    const auto value = event.event;
    if (value != tf2::native::kPlayerAnimEventAttackPrimary
        && value != tf2::native::kPlayerAnimEventAttackSecondary
        && value != tf2::native::kPlayerAnimEventReload
        && value != tf2::native::kPlayerAnimEventReloadLoop
        && value != tf2::native::kPlayerAnimEventReloadEnd) continue;
    playerAnimationEvents[event.entity].push_back(&event);
  }
  for (auto& entry : playerAnimationEvents) {
    std::stable_sort(entry.second.begin(), entry.second.end(),
      [](const auto* left, const auto* right) { return left->tick < right->tick; });
  }
  std::unordered_map<std::uint16_t, std::vector<const tf2::native::DemoWeaponFireEvent*>>
    playerFireBulletEvents;
  for (const auto& fe : demoNetworkSummary.weaponFireEvents) {
    if ((fe.source == 3 || fe.source == 4) && fe.playerEntity > 0) {
      playerFireBulletEvents[fe.playerEntity].push_back(&fe);
    }
  }
  for (auto& entry : playerFireBulletEvents) {
    std::stable_sort(entry.second.begin(), entry.second.end(),
      [](const auto* left, const auto* right) { return left->tick < right->tick; });
  }
  std::unordered_map<std::uint32_t, std::uint16_t> userIdToPlayerEntity;
  for (const auto& ui : demoNetworkSummary.userInfos) {
    if (ui.userId > 0 && ui.entityIndex >= 1u && ui.entityIndex <= 64u) {
      userIdToPlayerEntity[ui.userId] = static_cast<std::uint16_t>(ui.entityIndex);
    }
  }
  std::unordered_map<std::uint16_t, std::vector<std::int32_t>> playerDeathTicks;
  for (const auto& ge : demoNetworkSummary.gameEvents) {
    if (ge.name != "player_death") continue;
    std::int32_t victimUserId = 0;
    std::int32_t deathFlags = 0;
    for (const auto& kv : ge.fields) {
      if (kv.first == "userid") {
        victimUserId = std::atoi(kv.second.c_str());
      } else if (kv.first == "death_flags") {
        deathFlags = std::atoi(kv.second.c_str());
      }
    }
    if ((deathFlags & 32) != 0) continue; // Ignore Spy Dead Ringer feign death
    if (victimUserId > 0) {
      const auto uIt = userIdToPlayerEntity.find(static_cast<std::uint32_t>(victimUserId));
      if (uIt != userIdToPlayerEntity.end()) {
        playerDeathTicks[uIt->second].push_back(ge.tick);
      }
    }
  }
  for (auto& entry : playerDeathTicks) {
    std::sort(entry.second.begin(), entry.second.end());
  }
  // A12: the gesture layer needs every CTEPlayerAnimEvent value (the
  // existing map above keeps only the four the legacy action lane handled).
  // Built only for the opt-in arm, so the default run allocates nothing.
  std::unordered_map<std::uint16_t, std::vector<const tf2::native::PlayerAnimEventSample*>>
    playerGestureEvents;
  if (tf2::native::main_internal::g_cliGestureLayer) {
    for (const auto& event : demoNetworkSummary.playerAnimEvents) {
      playerGestureEvents[event.entity].push_back(&event);
    }
    for (auto& entry : playerGestureEvents) {
      std::stable_sort(entry.second.begin(), entry.second.end(),
        [](const auto* left, const auto* right) { return left->tick < right->tick; });
    }
  }
  struct PlayerSequenceChoice {
    std::array<std::int32_t, 5> scopedBase{{-1, -1, -1, -1, -1}};
    std::array<std::int32_t, 3> scopedAim{{-1, -1, -1}};
    std::int32_t doubleJump = -1;
    std::int32_t scoutBallThrow = -1;
    std::int32_t scoutBallThrowCrouched = -1;
    std::int32_t swim = -1;
    std::int32_t swimAttack = -1;
    std::int32_t swimAttackDeployed = -1;
    std::int32_t swimMelee = -1;
    std::int32_t swimReloadStart = -1;
    std::int32_t swimReloadLoop = -1;
    std::int32_t swimReloadEnd = -1;
    std::array<std::array<int, 2>, 2> medigunGestures{{{{-1, -1}}, {{-1, -1}}}};
    bool resolved = false;
    tf2::native::PlayerAirSequences air;
    std::int32_t idle = -1;
    std::int32_t moving = -1;
    std::string idleLabel;
    std::string movingLabel;
    // T105-n17: the other two locomotion rungs and the aim layer. `walk` is -1
    // when the table has no standing walk cycle (scout has none), in which case
    // the walk rung reuses `moving` and the blend reports walkFallback=1.
    std::int32_t walk = -1;
    std::string walkLabel;
    std::int32_t aimIdle = -1;
    std::int32_t aimMoving = -1;
    std::string aimIdleLabel;
    std::string aimMovingLabel;
    std::int32_t attackPrimary = -1;
    std::int32_t attackMelee = -1;
    std::int32_t attackMeleeCrouched = -1;
    std::int32_t reloadStart = -1;
    std::int32_t reloadLoop = -1;
    std::int32_t reloadEnd = -1;
    std::string attackPrimaryLabel;
    std::string reloadStartLabel;
    std::string reloadLoopLabel;
    std::string reloadEndLabel;
    // §19.1 (2026-12-07): the same four picks with the stance handed in, so a
    // ducked body is not driven by the standing family. -1 means this model has no
    // clip for that stage in the crouch family, in which case the caller keeps the
    // standing pick it has always used; only the gesture layer reads these.
    std::int32_t attackPrimaryCrouched = -1;
    std::int32_t reloadStartCrouched = -1;
    std::int32_t reloadLoopCrouched = -1;
    std::int32_t reloadEndCrouched = -1;
    std::int32_t reloadStartAirborne = -1;
    std::int32_t reloadLoopAirborne = -1;
    std::int32_t reloadEndAirborne = -1;
    std::string reloadStartAirborneLabel;
    std::string reloadLoopAirborneLabel;
    std::string reloadEndAirborneLabel;
    std::string attackPrimaryCrouchedLabel;
    std::string reloadStartCrouchedLabel;
    std::string reloadLoopCrouchedLabel;
    std::string reloadEndCrouchedLabel;
    // T122 (§19.1 follow-up): the windup ("pre-fire") pick. The needle table in
    // the header is not stance-aware -- see kPrefireNeedles -- so the family is
    // checked on the chosen label in gestureClipFor instead. -1 means this model
    // has no spoolup clip at all, which is a real answer and not an error.
    std::int32_t attackPre = -1;
    std::string attackPreLabel;
    // T84: the state layers for this model. -1 is a real answer here and the
    // trace says so ("no crouch label" / "no flinch label"); the caller must not
    // substitute the idle pick for a crouch it could not find, because that is
    // the "wrong clip for the state" defect this layer exists to remove.
    std::int32_t crouchIdle = -1;
    std::int32_t crouchMoving = -1;
    // §19.2 (2026-12-08): the aimed ("deployed") attack pick, beside the standing
    // and crouched ones and made once per model with them. -1 means this model
    // ships no deployed attack clip, in which case the caller keeps the standing
    // pick it has always used -- the same contract the crouched fields above
    // state. Only the gesture layer asks for it, and only after it has read
    // TF_COND_ZOOMED off the body being drawn, so nothing outside that path can
    // see these fields.
    std::int32_t attackPrimaryDeployed = -1;
    std::string attackPrimaryDeployedLabel;
    std::int32_t flinch = -1;
    std::int32_t flinchTicks = 0;
    std::string crouchIdleLabel;
    std::string crouchMovingLabel;
    std::string flinchLabel;
  };
  std::unordered_map<std::string, PlayerSequenceChoice> playerSequenceChoices;
  std::unordered_map<int, std::string> playerWeaponAnimationSlots;
  // T105-n17: what one body actually submitted to the blender. The pose is
  // sampled outside the drive block, so the weights have to outlive it for the
  // one trace line that prints them.
  struct PlayerBlendReading {
    float idle = 0.0f;
    float walk = 0.0f;
    float run = 0.0f;
    float aim = 0.0f;
    float sum = 0.0f;
    float idleRate = 0.0f;
    float rate = 0.0f;
    float viewYaw = 0.0f;
    float bodyYaw = 0.0f;
    std::int32_t seqIdle = -1;
    std::int32_t seqWalk = -1;
    std::int32_t seqRun = -1;
    std::int32_t seqAim = -1;
    bool walkFallback = false;
  };
  const tf2::native::AnimationClockConfig playerAnimationConfig;
  // The T2.5 reading, kept out of AnimationSceneStats on purpose: that struct is
  // the entity pass's account and its counters are what weapon-animation-check.sh
  // asserts on, so a ViewModel field there would move an entity reading for a
  // first-person reason.
  struct ViewModelAnimationStats {
    std::size_t observations = 0;
    std::size_t entitiesFound = 0;
    std::size_t sequencesFound = 0;
    std::size_t cyclesFound = 0;
    std::size_t okPoses = 0;
    std::size_t posesApplied = 0;
    std::size_t outOfRange = 0;
    std::size_t boneMismatch = 0;
    std::size_t missing = 0;
    // The companion proof's own account. `modelMismatch` and `modelMatches`
    // partition the observations by the one question the proof asks first, so a
    // run that never reached the proof at all reads `0/0` rather than borrowing
    // the `missing` count.
    std::size_t modelMismatch = 0;
    std::size_t modelMatches = 0;
    std::size_t companionFrames = 0;
    // The sequence question, counted separately from the pose question. On the
    // pinned recordings the two disagree on every frame: the entity's sequence is
    // inside its own model's table and that entry names no pose, so a single
    // counter would report the model's own content as an index defect.
    std::size_t sequenceInRange = 0;
    // "The cursor moves" is a weaker reading than "the picture moves", and it is
    // the one this pass can honestly offer: the sequence belongs to the entity,
    // and the pose the pass draws comes from the drawn model's own table, which
    // that index does not address.
    std::int32_t lastSequence = -1;
    std::size_t sequenceChanges = 0;
    std::int32_t minSequence = -1;
    std::int32_t maxSequence = -1;
    int lastEntity = -1;
    std::string lastEntityModel;
    std::string lastStatus = "none";
    std::string lastReason;
    bool lastEntityModelMatchesDrawn = false;
    bool lastBindPose = true;
    bool lastSequenceAccepted = false;
    bool lastSequenceInRange = false;
    std::string lastDrawnModel;
  };
  ViewModelAnimationStats viewModelAnimationStats;
  // The weapon body's account, kept separate from the arms' for the same reason
  // the arms' is kept separate from the entity pass's: an arms reading that moved
  // because of a weapon-body event would make both unreadable.
  //
  // WHAT EACH COUNTER IS. `observations` counts scene updates that ran the
  // lookup at all. `refusalCounts` has one bucket per `ViewModelWeaponBodyRefusal`
  // and is indexed by it, so bucket 0 IS the success count and every refusal has
  // its own number: "the body never drew" repairs differently for each (no weapon
  // entity named, the weapon entity absent from the snapshot, the index zero, the
  // index naming nothing in modelprecache, and -- the defect signature -- the
  // index resolving to the arms model itself). A single "not found" counter would
  // make those look like one condition, and adding a refusal to the enum without
  // a bucket here would be a compile error rather than a silent merge.
  struct ViewModelWeaponBodyStats {
    std::size_t observations = 0;
    std::size_t weaponEntityNamed = 0;
    std::size_t weaponEntityPresent = 0;
    std::array<std::size_t, 12> refusalCounts{};
    std::size_t bodiesBuilt = 0;
    std::size_t bodiesUploaded = 0;
    std::size_t buildFailed = 0;
    int lastWeaponEntity = -1;
    int lastWorldModelIndex = 0;
    std::string lastWeaponClass;
    std::string lastPath;
    // P0 (2026-12-05): the procedural drum.
    //
    // Reported in DEGREES from the network counters, not in the radians inserted
    // into the bone: the counters are what the demo carries, 60 degrees per tube is
    // Source's own table, and a reading in the inserted unit would only say "a
    // number was computed". `lastBarrelApplied` is what separates "the drum is
    // settled on tube 3" from "the rotation was refused" -- both draw a drum, and
    // only one of them is the behaviour under test.
    int lastBarrelTube = -1;
    int lastBarrelGoal = -1;
    float lastBarrelAngleDegrees = 0.0f;
    bool lastBarrelApplied = false;
    std::string lastBarrelReason = "off";
    std::string lastReason;
    // The refusal, in the form the reading prints: `-` when the body drew, and
    // the specific condition when it did not. This is the field a gate reads to
    // tell "the body is off by request" from "the body's model was missing".
    std::string lastFallback;
    tf2::native::ViewModelWeaponBodyRefusal lastRefusal =
      tf2::native::ViewModelWeaponBodyRefusal::NoViewModelEntity;
    std::size_t lastMaterialSlots = 0;
    std::size_t lastMaterialNamed = 0;
    std::size_t lastMaterialVmt = 0;
    std::size_t lastMaterialVtf = 0;
    // The first slot that did not reach a .vtf, with the resource it stopped on.
    // It is the field that turns `weaponMaterials=2/2/1/2` into a repairable
    // statement: the count says one material is missing, this says which.
    std::string lastMaterialFailure;
    // T14: the runtime table's own failures, which are not the same question as
    // the reachability counts above. A slot can reach its VTF and still fail to
    // decode, and a slot that resolved but whose range was never drawn is not a
    // drawing failure at all.
    std::string lastRuntimeFailure;
    // Why the first range drew flat colour: the slot's own reason (a missing VMT,
    // a texture that did not decode), so `weaponFallbackRanges=1` is followed by
    // a sentence rather than left as a count to interpret.
    std::string lastUnboundReason;
  };
  ViewModelWeaponBodyStats viewModelWeaponStats;
  // The refusals that actually happened, in the order the enum declares them:
  // `none:41,worldModelIndexZero:3` reads as "41 scene updates resolved a body,
  // 3 were refused because the index was zero". Only non-zero buckets print, so
  // a clean run's text is just `none:<n>`.
