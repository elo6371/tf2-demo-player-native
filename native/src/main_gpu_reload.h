// Modularized from main.cpp: GPU resource reload (world, entity, static prop, overlay buffers & textures)
  const auto reloadGpuResources = [&]() {
    traceCheckpoint("gpu: reload begin");
    traceResourceMemory("before-gpu-upload");
    std::vector<tf2::native::ModelDrawVertex> stagedScratch;
    const auto uploadVertices = [&](const PreparedEntityMesh& mesh)
        -> const std::vector<tf2::native::ModelDrawVertex>* {
      if (mesh.stagedVertices.count == 0) return &mesh.vertices;
      if (!meshStagingFile.read(mesh.stagedVertices, stagedScratch)) {
        traceFmt("gpu: staged-mesh read failed key=%s", mesh.cacheKey.c_str());
        return nullptr;
      }
      return &stagedScratch;
    };
    bool uploadedTexture = mapRgba.empty() && displayRgba.empty();
    if (!mapRgba.empty()) uploadedTexture = renderer.uploadTexture(mapRgba, mapWidth, mapHeight);
    else if (!displayRgba.empty()) uploadedTexture = renderer.uploadTexture(displayRgba, displayWidth, displayHeight);
    traceFmt("gpu: reload-stage stage=texture lastError=0x%08lX", static_cast<unsigned long>(renderer.lastError()));
    bool uploadedWorld = displayMap.triangles.empty();
    // D-33b: the refresh below sets these, the budget trace line reads them, so a run
    // can tell a plan that fit from a plan that had to be rebuilt at 512 and why.
    g_worldAtlasFellBack = false;
    g_worldAtlasFallbackReason = nullptr;
    if (!renderer.uploadWorldAuxTextures(mapBumpRgba, mapBumpWidth, mapBumpHeight, mapEnvRgba, mapEnvWidth, mapEnvHeight)) return false;
    traceFmt("gpu: reload-stage stage=aux lastError=0x%08lX", static_cast<unsigned long>(renderer.lastError()));
    if (!renderer.uploadWorldLightmap(displayMap.lightmapAtlas,
        static_cast<UINT>(displayMap.lightmapAtlasWidth), static_cast<UINT>(displayMap.lightmapAtlasHeight),
        displayMap.lightmapAtlasLinearFloat)) return false;
    traceFmt("gpu: reload-stage stage=lightmap lastError=0x%08lX format=%s msaa=%u",
      static_cast<unsigned long>(renderer.lastError()),
      displayMap.lightmapAtlasLinearFloat ? "rgba16f" : "rgba8", renderer.sceneSampleCount());
    // A cube that cannot be built is a capability this map does not get, not a
    // reason to lose the world: reloadGpuResources returning false ends the
    // program (main returns 14), and "this map's cubemap is malformed" has to
    // degrade to the 2D path with a reason attached, which is what the reading
    // is for. uploadWorldCubemap clears what it had before it validates.
    std::string cubemapUploadError;
    if (!renderer.uploadWorldCubemap(mapCubemapFaces, mapCubemapSize, &cubemapUploadError)) {
      mapCubemapReason = "upload refused: " + cubemapUploadError;
    }
    traceFmt("gpu: reload-stage stage=cubemap lastError=0x%08lX", static_cast<unsigned long>(renderer.lastError()));
    // T1 (2026-10-13): the skybox as geometry. The bytes come from
    // captureSkyFaces, which is the same resolve-and-decode walk measureSky
    // counts, so the sides the renderer uploads are the sides the probe reads.
    // The box is built by evaluateSkyDrawRequest -- a pure function with no GPU
    // and no file I/O, which is why the gate can assert the vertex count the
    // product drew.
    {
      // T12: a terrain-only frame has to contain the terrain and nothing else,
      // or the mask derived from it would include whatever else happened to be
      // drawn. The sky and the water are their own passes, so both are forced
      // off here rather than left to the caller's flags.
      // T52 (2026-11-02): and a --world-depth frame is a SCALAR image, so the sky
      // is forced off there for the same reason -- it is a colour pass, not a
      // depth one. Measured at the pinned fixture camera, tick 64250: with the sky
      // drawn, 27.61% of the capture was sky colour (93,94,136 and the sun's
      // glow) over a grey depth render; with --no-world-sky the same run read
      // nonGreyPct=0.00, nonzeroPct=72.39. The gate's depth assertion asks for a
      // scalar image and had been reading the sky since the fixture moved; making
      // the view's own contract explicit fixes it where the defect is, instead of
      // asking every caller to remember a flag.
      const bool skyEnabled = (worldSkyGiven ? worldSkyRequested
        : persistent.render.skybox) && worldGeometry == WorldGeometryFilter::All &&
        worldDebugView != 2;
      const auto skyCapture = tf2::native::captureSkyFaces(displayMap, readMaterialVtf);
      std::vector<tf2::native::WorldSkyVertex> skyVertices;
      tf2::native::WorldSkyDrawRequest skyRequest;
      skyRequest.enabled = skyEnabled;
      skyRequest.faces = skyCapture.faces;
      const auto skyDraw = tf2::native::evaluateSkyDrawRequest(skyRequest, skyVertices);
      std::string skyUploadError;
      const bool skyTextureUploaded = renderer.uploadWorldSky(skyCapture.faces, &skyUploadError);
      const bool skyGeometryUploaded = renderer.uploadWorldSkyGeometry(skyVertices);
    traceFmt("gpu: reload-stage stage=sky lastError=0x%08lX", static_cast<unsigned long>(renderer.lastError()));
      worldSkyReason = skyEnabled ? (skyUploadError.empty() ? skyDraw.reason : skyUploadError)
        : "skybox draw disabled by the caller";
      renderer.setWorldSkyEnabled(skyEnabled && skyTextureUploaded && skyGeometryUploaded, worldSkyReason);
      const auto skySample = renderer.worldMaterialSampleState();
      // Upload facts only: what the box is made of and why it is not drawn when
      // it is not. The draw count is deliberately absent -- this line is emitted
      // before the first frame, so a `draws=` here would be a zero that says
      // nothing about the renderer. The reading the gate asserts is the one
      // traceWorldDraw emits after the frame it describes.
      traceFmt("gpu: world sky-upload state=%s vertices=%u triangles=%u faces=%u side=%u"
        " resampled=%d reason=%s",
        tf2::native::worldSkyStateName(skySample.worldSkyState),
        skySample.worldSkyVertexCount, skySample.worldSkyTriangles, skySample.worldSkyFaces,
        skySample.worldSkySide, skySample.worldSkyResampled ? 1 : 0,
        worldSkyReason.empty() ? "-" : worldSkyReason.c_str());
      // ---- T8 (2026-10-16): which sky file is on which side of the box ----
      // Six lines, one per cube face, each naming the direction the geometry
      // uses, the suffix the naming convention gives that index, the .vmt and
      // .vtf that index resolved, and one sampled pixel. The pixel is the point:
      // the counts above cannot tell `up` from `dn` -- both decode, both upload,
      // both are 512x256 -- so a table with two entries swapped would pass every
      // assertion this file had. Sampled colour can, because the fixture puts a
      // different colour in each file and the gate then asks which index is
      // holding it.
      for (int skyFace = 0; skyFace < 6; ++skyFace) {
        const auto& origin = skyCapture.origins[static_cast<std::size_t>(skyFace)];
        traceFmt("gpu: world sky-face index=%d dir=%s suffix=%s vmt=%s vtf=%s rgba=%s",
          origin.face, origin.direction.c_str(), origin.suffix.c_str(),
          origin.materialPath.c_str(), origin.texturePath.c_str(), origin.sampleRgba.c_str());
      }
    }
    // T12: the two switches reach the renderer before the world is uploaded,
    // because both of them decide what the upload *contains* -- the second
    // layer's tiles and, for `--world-geometry terrain`, which triangles are
    // submitted at all. Setting them afterwards would change the draw without
    // changing the buffer, and the reading would describe the flag rather than
    // the picture.
    renderer.setWorldBlendEnabled(worldBlendGiven ? worldBlendRequested : true);
    renderer.setWorldTerrainOnly(worldGeometry == WorldGeometryFilter::Terrain);
    // T26: the sky mask is its own buffer and its face ids ride the vertex
    // colour, so both are upload-time decisions like the terrain filter.
    renderer.setWorldSkyFaceOnly(worldGeometry == WorldGeometryFilter::Sky);
    // D-21 Step 28: the dropped-face mask takes the same single-material route.
    // The audit vector is non-empty only because --world-hole-classify asked
    // the parser to fill it.
    renderer.setWorldSkippedFaceOnly(worldGeometry == WorldGeometryFilter::Skipped);
    // D-21 Step 28: the prop-id instance filter is decided BEFORE the scene
    // builds instances; setWorldDebugView is a draw-time call, so it cannot
    // carry this decision. The view number selects the shader arm at draw time.
    renderer.setWorldPropIdPass(worldDebugView == tf2::native::kWorldDebugViewPropId);
    renderer.setWorldFaceIdUpload(worldDebugView == 4);
    renderer.setWorldRefusedMask(worldRefusedMask != 0);
    renderer.setWorldAtlasTranslucentRescue(worldAtlasTranslucentRescue);
    renderer.setWorldDiagnosticIsolation(
      worldIsolationRequested || worldGeometry != WorldGeometryFilter::All);
    renderer.setWorldIsolatedTriangle(static_cast<int>(isolatedTriangle));
    renderer.setWorldClipCaptureEnabled(worldClipCaptureRequested && isolatedTriangle >= 0);
    renderer.setRetainWorldTriangleDebugData(worldFaceTraceRequested || worldClipCaptureRequested);
    traceFmt("gpu: world isolation requested=%ld stored=%d",
      isolatedTriangle, renderer.worldIsolatedTriangle());
    // T17: this one changes a draw-time constant, not the upload. It is set here
    // so the reading and the frames of one run describe one configuration.
    renderer.setWorldLightmapEnabled(worldLightmapGiven ? worldLightmapRequested : true);
    // CA-03: the shader's decode arm follows what the parse ACTUALLY packed, not
    // the request alone (a map that packed no face must not claim an encoding).
    renderer.setWorldLightmapGammaEncoded(displayMap.lightmapGammaEncoded);
    // T27: the three feature switches, for the same reason -- all three decide
    // what the upload contains (which feature atlases exist and which vertex
    // bits are set), so setting them after the upload would produce a frame that
    // describes the flag instead of the image.
    renderer.setWorldMaterialBumpEnabled(persistent.render.materialBump);
    renderer.setWorldBump2Enabled(persistent.render.bumpMap2 && persistent.render.materialBump);
    renderer.setWorldBump2Diagnostic(worldBump2Diagnostic);
    renderer.setWorldDetailEnabled(persistent.render.detailLayer);
    // ---- T101: the environment fog -----------------------------------------
    // Read here -- before the upload, and after every other switch that decides
    // what the buffer contains -- because the fog bit is written into the vertex
    // feature mask during uploadWorldGeometry. A state set after the upload would
    // mark no vertex and the pass would be silently unfogged, which is the exact
    // failure mode this comment exists to prevent.
    //
    // The numbers are the map's own (displayMap.fog, parsed from the entity lump),
    // with --fog-start/--fog-end as overrides so a gate can pin values without
    // editing a map. The pass is OFF unless --world-fog is given and the world
    // geometry is unfiltered: in terrain/sky mode the drawn set is not the map,
    // and a fog over a diagnostic subset is a picture of the flag.
    //
    // COVERAGE LIMIT, first version: world brush geometry only. Entity models,
    // the third-person weapon and the sky box are not fogged, and the trace line
    // below carries passes=world-brush-only so the limit travels with the claim.
    {
      tf2::native::WorldFogState fog;
      const bool geometryAll = worldGeometry == WorldGeometryFilter::All;
      const bool mapHasFog = displayMap.fog.present && displayMap.fog.enabled;
      fog.enabled = worldFogGiven && geometryAll && mapHasFog;
      fog.start = displayMap.fog.start;
      fog.end = displayMap.fog.end;
      fog.maxDensity = displayMap.fog.maxDensity;
      fog.color[0] = displayMap.fog.color[0];
      fog.color[1] = displayMap.fog.color[1];
      fog.color[2] = displayMap.fog.color[2];
      if (worldFogStartGiven) fog.start = worldFogStartOverride;
      if (worldFogEndGiven) fog.end = worldFogEndOverride;
      if (!worldFogGiven) {
        fog.source = "off";
        fog.reason = "default off; --world-fog turns it on";
      } else if (!geometryAll) {
        fog.source = "off";
        fog.reason = "world geometry is filtered, so the fogged set is not the map";
      } else if (!mapHasFog) {
        fog.source = "off";
        fog.reason = displayMap.fog.present
          ? "the map's env_fog_controller has fogenable 0"
          : "no env_fog_controller in the entity lump";
      } else {
        fog.source = (worldFogStartGiven || worldFogEndGiven) ? "cli" : "bsp";
        // The map asking for bilateral fog is not a failure of this pass; it is a
        // limitation that has to be visible in the reading rather than in a doc.
        fog.reason = displayMap.fog.blend
          ? "the map also sets fogblend (bilateral fog), which is not implemented" : "";
      }
      renderer.setWorldFog(fog);
    }
    // ---- N21: the map's lights -------------------------------------------
    // Built once from the entity lump: light_environment's sun and ambient term
    // plus every light/light_spot. The renderer owns the normalisation and the
    // per-pane cap (see WorldLightSet), so this block carries what the map said
    // and nothing else. The set is uploaded even when the switch is off -- the
    // switch is a field in it and both the setup trace and every capture print
    // it -- because "the map's lights changed nothing" and "they were never on"
    // must not read the same.
    {
      tf2::native::WorldLightSet lights;
      // LT-2: the BSP arm replaces the entity-light list; both feed the same
      // constant buffer, so the pass is enabled when either arm is asked for.
      lights.enabled = persistent.render.worldLights || persistent.render.worldlightsBsp;
      lights.bspWorldLights = persistent.render.worldlightsBsp;
      lights.bspModelWorldLights = persistent.render.modelWorldLights;
      lights.sunPresent = displayMap.sun.present;
      const auto clampf = [](float value, float low, float high) {
        return value < low ? low : (value > high ? high : value);
      };
      if (displayMap.sun.present) {
        for (int component = 0; component < 3; ++component) {
          lights.sunDirection[component] = displayMap.sun.direction[component];
          lights.sunColor[component] = displayMap.sun.color[component];
          lights.ambientColor[component] = displayMap.sun.ambientColor[component];
        }
        // The two brightness numbers are the map's; the divisors are this
        // renderer's, and the trace names the resulting values rather than the
        // raw ones so a reader cannot mistake a normalised term for parsed data.
        lights.sunIntensity = g_cliLightingPresetDa ? std::max(displayMap.sun.intensity, 0.0f) / 255.0f
          : clampf(displayMap.sun.intensity / 1000.0f, 0.0f, 2.0f);
        lights.ambientIntensity = clampf(displayMap.sun.ambientIntensity / 1000.0f, 0.0f, 2.0f);
      }
      std::size_t spotCount = 0;
      std::size_t bspParsed = 0;
      if (lights.bspWorldLights || lights.bspModelWorldLights) {
        // LT-2: decode the compiled world light list. OFF decodes nothing at
        // all, so an OFF run never pays for the lump and a mutation that deletes
        // the decode reads as parsed=0 rather than as a shorter list.
        std::vector<tf2::native::BspWorldLight> worldLights;
        if (mapPakfileBytes && !mapPakfileBytes->empty()) {
          // Returns the lump actually used (15 LDR, 54 HDR, 0 none).
          lights.bspLump = tf2::native::BspParser::decodeWorldLights(
              *mapPakfileBytes, worldLights);
          bspParsed = worldLights.size();
        }
        lights.lightsDeclared = bspParsed;
        lights.lightsRejected = 0;
        // The lump's numbers are Source's, not a `_light` brightness; the two
        // renderer fields come from the engine's own falloff curve rather than
        // N21's /300 divisor. Both constants are this renderer's and are named
        // as renderer values (runbook §1.3).
        constexpr float kBspReferenceDistance = 512.0f;  // map units, a room
        constexpr float kBspRadiusFloor = 0.02f;         // engine illumination
        constexpr float kBspRadiusMin = 48.0f;
        constexpr float kBspRadiusMax = 1536.0f;
        lights.lights.reserve(worldLights.size());
        for (const auto& record : worldLights) {
          tf2::native::WorldLightSource light;
          light.bspType = record.type;
          light.bspCluster = record.cluster;
          light.bspRadiusCutoff = record.radius;
          light.bspAttenuation[0] = record.constantAttn;
          light.bspAttenuation[1] = record.linearAttn;
          light.bspAttenuation[2] = record.quadraticAttn;
          for (int component = 0; component < 3; ++component) {
            light.position[component] = record.origin[component];
            light.direction[component] = record.normal[component];
            const float channel = record.intensity[component];
            light.bspIntensity[component] = (channel > 0.0f && std::isfinite(channel)) ? channel : 0.0f;
          }
          const float peak = light.bspIntensity[0] > light.bspIntensity[1]
            ? (light.bspIntensity[0] > light.bspIntensity[2] ? light.bspIntensity[0] : light.bspIntensity[2])
            : (light.bspIntensity[1] > light.bspIntensity[2] ? light.bspIntensity[1] : light.bspIntensity[2]);
          for (int component = 0; component < 3; ++component) {
            light.color[component] = peak > 0.0f ? light.bspIntensity[component] / peak : 1.0f;
          }
          light.intensity = clampf(peak * tf2::native::bspWorldLightFalloff(record.type,
            kBspReferenceDistance, record.radius, light.bspAttenuation), 0.0f, 2.0f);
          float radius = kBspRadiusMax;
          for (float distance = 16.0f; distance < kBspRadiusMax; distance *= 2.0f) {
            if (peak * tf2::native::bspWorldLightFalloff(record.type, distance,
                record.radius, light.bspAttenuation) < kBspRadiusFloor) {
              radius = distance;
              break;
            }
          }
          light.radius = clampf(radius, kBspRadiusMin, kBspRadiusMax);
          light.exponent = record.exponent > 1.0f ? record.exponent : 1.0f;
          const float normalLength = std::sqrt(light.direction[0] * light.direction[0]
            + light.direction[1] * light.direction[1] + light.direction[2] * light.direction[2]);
          if (normalLength > 1e-4f && std::isfinite(normalLength)) {
            for (int component = 0; component < 3; ++component) {
              light.direction[component] /= normalLength;
            }
          } else {
            light.direction[0] = 0.0f;
            light.direction[1] = 0.0f;
            light.direction[2] = -1.0f;
          }
          if (record.type == 2 && record.stopdot > 0.0f && record.stopdot2 > 0.0f) {
            light.coneCosInner = clampf(record.stopdot, -1.0f, 1.0f);
            light.coneCosOuter = clampf(record.stopdot2, -1.0f, 1.0f);
            if (light.coneCosOuter > light.coneCosInner) {
              const float swap = light.coneCosOuter;
              light.coneCosOuter = light.coneCosInner;
              light.coneCosInner = swap;
            }
            ++spotCount;
          }
          lights.lights.push_back(light);
        }
        if (lights.bspModelWorldLights) lights.modelLights = lights.lights;
        if (!lights.bspWorldLights) {
          lights.lights.clear();
          spotCount = 0;
        }
      }
      if (!lights.bspWorldLights) {
        lights.lightsDeclared = displayMap.lightsDeclared;
        lights.lightsRejected = displayMap.lightsRejected;
        lights.lights.reserve(displayMap.lights.size());
        for (const auto& parsed : displayMap.lights) {
          tf2::native::WorldLightSource light;
          for (int component = 0; component < 3; ++component) {
            light.position[component] = parsed.origin[component];
            light.color[component] = parsed.color[component];
            light.direction[component] = parsed.direction[component];
          }
          // Brightness -> intensity and radius. 300 is a mid-range TF2 light
          // brightness, so a 300 lamp renders at full strength; the radius is the
          // distance its falloff reaches zero at, clamped so a 30-brightness lamp
          // is not a 20-unit puddle and a 1000 one is not the whole map. Both
          // constants are this renderer's and are documented with WorldLightSource.
          light.intensity = clampf(parsed.intensity / 300.0f, 0.0f, 2.0f);
          light.radius = clampf(parsed.intensity * 1.5f, 48.0f, 1536.0f);
          light.exponent = parsed.exponent > 1.0f ? parsed.exponent : 1.0f;
          if (parsed.spot) {
            const float outer = clampf(parsed.coneDeg, 0.5f, 179.0f);
            const float inner = clampf(parsed.innerConeDeg, 0.0f, outer);
            constexpr float kDegreesToRadians = 3.14159265358979323846f / 180.0f;
            light.coneCosOuter = std::cos(outer * kDegreesToRadians);
            light.coneCosInner = std::cos(inner * kDegreesToRadians);
            ++spotCount;
          }
          lights.lights.push_back(light);
        }
      }
      renderer.setWorldLights(lights);
      traceFmt("modellights: enabled=%d parsed=%zu lump=%d",
        lights.bspModelWorldLights ? 1 : 0, lights.modelLights.size(), lights.bspLump);
      // LT-2: the setup reading goes to the TRACE file, so a default run's
      // stdout stays byte-identical. parsed=0 with arm=1 is the honest reading
      // of a map whose worldlight lump is empty/refused.
      traceFmt("worldlights-bsp: worldlightsBsp=%d arm=%d parsed=%zu lump=%d selected=0 stage=load "
        "source=%s r_worldlights=4 r_worldlightmin=0.0002",
        lights.bspWorldLights ? 1 : 0, lights.bspWorldLights ? 1 : 0, bspParsed,
        lights.bspLump,
        !lights.bspWorldLights ? "off-no-lump-read"
          : (lights.bspLump == 54 ? "lump54" : "lump15"));
      traceFmt("lights: requested=%d read=%zu sun=%d sunIntensity=%.3f ambientIntensity=%.3f "
        "point=%zu spot=%zu rejected=%zu source=bsp",
        lights.enabled ? 1 : 0, lights.lights.size(), lights.sunPresent ? 1 : 0,
        lights.sunIntensity, lights.ambientIntensity,
        lights.lights.size() - spotCount, spotCount, displayMap.lightsRejected);
    }
    // T105: the 3D skybox. Resolved here, before the upload, because the upload
    // is what decides which triangles are the sky's: the cluster is looked up
    // ONCE from the map's sky_camera origin (map units, the only space clusterAt
    // understands) and then travels with the vertex upload, so the pass and the
    // buffer cannot disagree about which triangles they mean.
    std::vector<std::uint8_t> sky3dVisibleFaces;
    {
      tf2::native::WorldSky3dState sky3d;
      // Restricted to the whole map: under --world-geometry terrain|sky|none the
      // upload is a mask, not the map, and a skybox cut from a mask would be a
      // picture of a filter. Those frames stay on the 2D box.
      sky3d.enabled = persistent.render.worldSky3d && worldGeometry == WorldGeometryFilter::All;
      sky3d.present = displayMap.skyCamera.present;
      sky3d.scale = displayMap.skyCamera.scale > 0.0f ? displayMap.skyCamera.scale : 16.0f;
      for (int axis = 0; axis < 3; ++axis) sky3d.origin[axis] = displayMap.skyCamera.origin[axis];
      const int skyLeaf = sky3d.present
        ? tf2::native::BspParser::leafAt(displayMap, sky3d.origin[0], sky3d.origin[1], sky3d.origin[2])
        : -1;
      if (skyLeaf >= 0) sky3d.cluster = displayMap.leaves[static_cast<std::size_t>(skyLeaf)].cluster;
      if (sky3d.enabled && skyLeaf >= 0 && sky3d.cluster >= 0
          && !displayMap.faceClusterOffsets.empty()) {
        const int area = displayMap.leaves[static_cast<std::size_t>(skyLeaf)].area;
        // Source CSkyboxView sets the sky area bit and computes PVS from sky_camera.
        std::vector<std::uint8_t> pvs;
        tf2::native::BspParser::readClusterVisibility(displayMap, sky3d.cluster, pvs);
        const auto visibleSkyLeaf = [&](const tf2::native::BspLeaf& leaf) {
          return leaf.area == area && leaf.cluster >= 0
            && (leaf.cluster == sky3d.cluster || (static_cast<std::size_t>(leaf.cluster) < pvs.size()
                && pvs[static_cast<std::size_t>(leaf.cluster)] != 0));
        };
        sky3d.visibleFaces.resize(displayMap.faceClusterOffsets.size() - 1u, 0);
        for (const auto& leaf : displayMap.leaves) {
          if (!visibleSkyLeaf(leaf)) continue;
          for (int index = 0; index < leaf.faceCount; ++index) {
            const auto slot = static_cast<std::size_t>(leaf.firstFace) + static_cast<std::size_t>(index);
            if (slot >= displayMap.leafFaces.size()) break;
            const auto face = displayMap.leafFaces[slot];
            if (face < sky3d.visibleFaces.size()) sky3d.visibleFaces[face] = 1;
          }
        }
        std::size_t skyProps = 0;
        skyboxStaticProps.resize(displayMap.staticProps.size(), 0);
        for (std::size_t propIndex = 0; propIndex < displayMap.staticProps.size(); ++propIndex) {
          const auto& prop = displayMap.staticProps[propIndex];
          if (std::any_of(prop.leafIndices.begin(), prop.leafIndices.end(), [&](std::uint16_t index) {
            return index < displayMap.leaves.size() && visibleSkyLeaf(displayMap.leaves[index]);
          })) {
            skyboxStaticProps[propIndex] = 1;
            ++skyProps;
          }
        }
        traceFmt("sky3d: area=%d visibleFaces=%zu staticPropCandidates=%zu",
          area, static_cast<std::size_t>(std::count(sky3d.visibleFaces.begin(), sky3d.visibleFaces.end(), 1)),
          skyProps);
      }
      // I5: the sky's fog is the world's, and only when both switches are on. Asked
      // of the renderer rather than of the switch, because --world-fog can still have
      // been refused (filtered geometry, a map without env_fog_controller, fogenable
      // 0) and a sky fogging itself against numbers no surface uses would be a second
      // picture of a flag rather than of the map.
      sky3d.fog = worldSky3dFogGiven && renderer.worldFogState().fog.enabled;
      sky3dVisibleFaces = sky3d.visibleFaces;
      renderer.setWorldSky3d(sky3d);
      // T105 acceptance census (2026-11-23): "enabled=1 present=1 cluster=N
      // vertices=0" is what the first real --world-sky-3d run printed on
      // snakewater, so the pass is switched on and has nothing to draw. The
      // cluster the upload filters on comes from the leaf that holds the
      // sky_camera origin; if the sky brushes are in other leaves of the same
      // area, that filter can never match, and the difference between the two
      // explanations (wrong cluster vs nothing near the camera) is measurable
      // here rather than guessable: count the triangles the filter would keep
      // and the triangles that are simply near the origin.
      if (sky3d.enabled && sky3d.present) {
        std::size_t sameCluster = 0;
        std::size_t nearOrigin = 0;
        std::size_t unknownCluster = 0;
        std::size_t near128 = 0;
        std::size_t near512 = 0;
        std::size_t near2048 = 0;
        double nearest = -1.0;
        const double originX = static_cast<double>(sky3d.origin[0]);
        const double originY = static_cast<double>(sky3d.origin[1]);
        const double originZ = static_cast<double>(sky3d.origin[2]);
        for (const tf2::native::BspTriangle& triangle : displayMap.triangles) {
          if (sky3d.cluster >= 0 && triangle.cluster == sky3d.cluster) ++sameCluster;
          if (triangle.cluster < 0) ++unknownCluster;
          const double cx = (static_cast<double>(triangle.a.x) + static_cast<double>(triangle.b.x)
            + static_cast<double>(triangle.c.x)) / 3.0;
          const double cy = (static_cast<double>(triangle.a.y) + static_cast<double>(triangle.b.y)
            + static_cast<double>(triangle.c.y)) / 3.0;
          const double cz = (static_cast<double>(triangle.a.z) + static_cast<double>(triangle.b.z)
            + static_cast<double>(triangle.c.z)) / 3.0;
          const double dx = cx - originX, dy = cy - originY, dz = cz - originZ;
          const double distance = std::sqrt(dx * dx + dy * dy + dz * dz);
          if (distance <= 8192.0) ++nearOrigin;
          if (distance <= 2048.0) ++near2048;
          if (distance <= 512.0) ++near512;
          if (distance <= 128.0) ++near128;
          if (nearest < 0.0 || distance < nearest) nearest = distance;
        }
        traceFmt("sky3d: census cluster=%d sameCluster=%zu nearOrigin8192=%zu unknownCluster=%zu"
          " near128=%zu near512=%zu near2048=%zu nearest=%.1f triangles=%zu origin=%.1f,%.1f,%.1f",
          sky3d.cluster, sameCluster, nearOrigin, unknownCluster, near128, near512, near2048,
          nearest, displayMap.triangles.size(), originX, originY, originZ);
      }
    }
    if (worldGeometry == WorldGeometryFilter::None) {
      // Nothing is uploaded, so no world vertex buffer exists and the world
      // draw's own guard skips it. That frame is the background measurement the
      // terrain mask is subtracted from; it is a control, not a feature.
      traceFmt("gpu: world geometry=none state=empty reason=--world-geometry none");
    } else if (worldGeometry == WorldGeometryFilter::Sky) {
      // T26: the sky brushes, and only them. The single-material overload is
      // used on purpose -- there is no atlas for sky materials, and the mask
      // pass is flat colour, so a texture would be a second thing to explain.
      uploadedWorld = renderer.uploadWorldGeometry(displayMap, std::string{}, 0, 0);
      traceFmt("gpu: world geometry=sky triangles=%zu faces=%zu state=%s",
        displayMap.skyTriangles.size(), displayMap.skyFaces, uploadedWorld ? "uploaded" : "refused");
    } else if (worldGeometry == WorldGeometryFilter::Skipped) {
      // D-21 Step 28: the faces the parser dropped, through the same
      // single-material upload (and therefore the same world box and camera) as
      // the sky mask. Diagnostic-only: this branch is reachable only with
      // --world-geometry skipped.
      uploadedWorld = renderer.uploadWorldGeometry(displayMap, std::string{}, 0, 0);
      traceFmt("gpu: world geometry=skipped triangles=%zu state=%s",
        displayMap.skippedAuditTriangles.size(), uploadedWorld ? "uploaded" : "refused");
    } else if (!uploadedWorld && !worldTextures.empty()) {
      // D-33b rev7 (C blocking): the answer to THIS upload, carried out through the
      // parameter, not read back from the run-level lastError() afterwards.
      HRESULT atlasUploadError = S_OK;
      uploadedWorld = renderer.uploadWorldGeometry(displayMap, worldTextures, &atlasUploadError);
      // Owner 2026-11-26 19:45: a larger tile is a request, not a promise. When the
      // device refuses the atlas for want of memory, rebuild the same materials at
      // the baseline 512 and try once: a smaller tile is a worse picture, a missing
      // world is a failed run. Only a run that asked for a larger extent can reach
      // this, so a default run's allocation, frames and trace are untouched.
      // D-33b: a plan that priced materials out of the atlas is the second way a
      // larger extent loses the world. The device never saw that allocation, so the
      // upload's HRESULT is S_OK and the upload may even have succeeded with holes:
      // the budget verdict is the reading that says so, and the refresh below is the
      // same one the out-of-memory path already used.
      const bool budgetRefused = renderer.worldTilesRefusedBudget() > 0;
      // C (rev 6): E_INVALIDARG is the device saying this extent cannot be served,
      // not that it is short of memory. A plan that also refused materials by budget
      // must not turn that into a half-size retry: an invalid request stays a failure.
      const bool deviceOutOfMemory = atlasUploadError == E_OUTOFMEMORY;
      // C (rev 7): a plan that accepted NO tile does not report S_OK. It returns
      // ERROR_NO_DATA (native_renderer_world.cpp, the plan-empty return), so the
      // "upload succeeded with holes" arm cannot see the emptiest case of all: a
      // forced budget below the first tile's price would have walked past the 512
      // refresh into the single-material fallback. The plan's refusal count is what
      // makes this a budget answer and not some other empty upload.
      const bool budgetEmptied = budgetRefused
        && atlasUploadError == HRESULT_FROM_WIN32(ERROR_NO_DATA);
      const bool budgetHoles = budgetRefused && atlasUploadError == S_OK;
      if (persistent.render.textureAtlasMax > 512
          && (deviceOutOfMemory || budgetHoles || budgetEmptied)
          && (!uploadedWorld || budgetRefused)) {
        const int requestedExtent = static_cast<int>(persistent.render.textureAtlasMax);
        g_worldAtlasFellBack = true;
        g_worldAtlasFallbackReason = budgetRefused ? "budget" : "EOUTOFMEMORY";
        // C (rev 6): resampling the tiles does not make the *request* smaller. The
        // plan reads textureAtlasMax every frame and the budget reads the forced
        // value, so both come down here or the rebuild runs at 1024 inside a budget
        // that already refused it -- and the trace would call 384 MiB a fallback
        // while the planner still priced 1024. Done before anything is rebuilt.
        persistent.render.textureAtlasMax = 512;
        renderer.setSettings(persistent.render);
        renderer.setAtlasBudgetMib(0);
        const UINT baselineExtent = 512;
        // Resample into `out` and leave `source` alone: a layer is replaced only after
        // every layer of its tile was made, so a tile can never hold a mix of the larger
        // extent and the baseline one. The layers all share the tile's grid (base, blend,
        // modulate, bump, bump2, detail), so they all take the same rectangle.
        const auto resampleInto = [](const std::vector<std::uint8_t>& source, UINT width, UINT height,
                                     UINT outWidth, UINT outHeight, std::vector<std::uint8_t>& out) {
          if (source.empty()) return true;
          return tf2::native::resampleRgba(source, width, height, outWidth, outHeight, out);
        };
        // Release what the larger attempt built before the rebuild starts. Called
        // here rather than left to uploadWorldGeometry, because that clear runs after
        // the rebuild: without it the failed attempt's tiles and the smaller rebuild's
        // tiles are resident together, which is the peak the fallback exists to lower.
        renderer.releaseWorldAtlases();
        // Rebuilt tile by tile into temporaries, not by copying worldTextures: a copy
        // would hold every tile's six layers twice while the first is still resident,
        // which at a 1024 extent is a CPU set measured in gigabytes -- the reverse of
        // what a fallback is for. A tile commits only when all six of its layers made
        // it, and the upload below runs only when every tile committed: a partially
        // converted set is never handed to the device, so no atlas is built from tiles
        // whose width says 512 while some of their pixels are still 1024 rows wide.
        std::size_t rebuilt = 0;
        bool allConverted = true;
        bool allocationFailed = false;
        try {
          for (auto& tile : worldTextures) {
            const UINT sourceWidth = tile.width;
            const UINT sourceHeight = tile.height;
            UINT fitWidth = sourceWidth;
            UINT fitHeight = sourceHeight;
            if (sourceWidth > baselineExtent || sourceHeight > baselineExtent) {
              // The fit-inside-a-limit arithmetic downscaleWorldTile uses, so a rebuilt tile
              // has the bounds a default run would have fetched. The pixels, though,
              // are a reduction of this run's larger tile: downscaleWorldTile and resampleRgba
              // are different kernels, so this reproduces the baseline extent and not
              // the exact bytes a default fetch would have produced.
              const float scale = static_cast<float>(baselineExtent)
                / static_cast<float>(std::max(sourceWidth, sourceHeight));
              fitWidth = std::max<UINT>(1u, static_cast<UINT>(static_cast<float>(sourceWidth) * scale));
              fitHeight = std::max<UINT>(1u, static_cast<UINT>(static_cast<float>(sourceHeight) * scale));
            }
            if (fitWidth == sourceWidth && fitHeight == sourceHeight) {
              // Already inside the baseline: nothing to make, nothing to commit.
              ++rebuilt;
              continue;
            }
            std::vector<std::uint8_t> rgba;
            std::vector<std::uint8_t> blend;
            std::vector<std::uint8_t> blendModulate;
            std::vector<std::uint8_t> bump;
            std::vector<std::uint8_t> bump2;
            std::vector<std::uint8_t> detail;
            const bool layersFit =
              resampleInto(tile.rgba, sourceWidth, sourceHeight, fitWidth, fitHeight, rgba)
              && resampleInto(tile.blendRgba, sourceWidth, sourceHeight, fitWidth, fitHeight, blend)
              && resampleInto(tile.blendModulateRgba, sourceWidth, sourceHeight, fitWidth, fitHeight, blendModulate)
              && resampleInto(tile.bumpRgba, sourceWidth, sourceHeight, fitWidth, fitHeight, bump)
              && resampleInto(tile.bump2Rgba, sourceWidth, sourceHeight, fitWidth, fitHeight, bump2)
              && resampleInto(tile.detailRgba, sourceWidth, sourceHeight, fitWidth, fitHeight, detail);
            if (!layersFit) {
              // Leave this tile exactly as it was: mixing a reduced layer into a tile
              // that keeps its larger dimensions is a worse picture than not rebuilding
              // at all, and allConverted below keeps the retry from running.
              allConverted = false;
              continue;
            }
            tile.rgba.swap(rgba);
            tile.blendRgba.swap(blend);
            tile.blendModulateRgba.swap(blendModulate);
            tile.bumpRgba.swap(bump);
            tile.bump2Rgba.swap(bump2);
            tile.detailRgba.swap(detail);
            tile.width = fitWidth;
            tile.height = fitHeight;
            ++rebuilt;
          }
        } catch (const std::bad_alloc&) {
          // The temporaries bound the working set to one tile's six layers, but the
          // allocation is still real. If they cannot be made, leave the frame to the
          // single-material fallback below instead of ending the process.
          allocationFailed = true;
          allConverted = false;
        }
        if (allConverted) {
          uploadedWorld = renderer.uploadWorldGeometry(displayMap, worldTextures);
          // C (rev 6): "every tile converted" is not "every material fitted". A retry
          // under a forced budget can still price materials out at 384 MiB, and a line
          // that calls that success while the atlas has holes is the one reading this
          // fallback must not produce. The retry's own refusal count is the assertion.
          const std::size_t retryRefused = renderer.worldTilesRefusedBudget();
          // The device-error policy reads lastError_ at the bottom of the loop, so a
          // retry that worked must not leave the first attempt's failure behind: the
          // run would otherwise quit over a failure it had already recovered from.
          // Cleared by value, not outright (C rev 7): a blanket clear would also
          // dismiss a sampler refresh failure patch 09 recorded before the upload.
          if (uploadedWorld) renderer.clearLastErrorIf(atlasUploadError);
          // state=ok is the strongest claim here and it needs both halves: a retry
          // that uploaded nothing (the plan emptied again, or the device refused)
          // is failed, not "holes" -- holes means some tiles landed and some did not.
          traceFmt("atlas: max=%d fallback=512 budget=%llu reason=%s state=%s tiles=%zu"
            " rebuilt=%zu refused=%zu",
            requestedExtent,
            static_cast<unsigned long long>(renderer.atlasBudgetBytes() / (1024ull * 1024ull)),
            g_worldAtlasFallbackReason,
            uploadedWorld && retryRefused == 0 ? "ok" : (uploadedWorld ? "holes" : "failed"),
            worldTextures.size(), rebuilt, retryRefused);
        } else {
          traceFmt("atlas: max=%d fallback=512 budget=%llu reason=%s state=%s tiles=%zu rebuilt=%zu",
            requestedExtent,
            static_cast<unsigned long long>(renderer.atlasBudgetBytes() / (1024ull * 1024ull)),
            g_worldAtlasFallbackReason,
            allocationFailed ? "allocation-failed" : "partial", worldTextures.size(), rebuilt);
        }
      }
    }
    // The single-material overload is a fallback for an atlas that failed, not
    // for a filter that was asked for. Falling back here in `terrain` mode
    // would draw the whole world and call it the terrain mask.
    if (!uploadedWorld && worldGeometry == WorldGeometryFilter::All) {
      uploadedWorld = renderer.uploadWorldGeometry(displayMap, mapMaterialName, mapWidth, mapHeight);
    }
    // N05: outside the fallback branch -- inside it, the reading only existed when
    // the atlas overload had failed, which is the case that never runs here.
    traceFmt("gpu: world isolation indexCount=%u batches=%zu firstBatchIndices=%u isolated=%d",
      renderer.worldIndexCount(), renderer.worldDrawBatchCount(), renderer.worldFirstBatchIndices(),
      renderer.worldIsolatedTriangle());
    traceFmt("gpu: world geometry=%s blend=%s",
      worldGeometry == WorldGeometryFilter::Terrain ? "terrain"
        : worldGeometry == WorldGeometryFilter::Sky ? "sky"
        : worldGeometry == WorldGeometryFilter::Skipped ? "skipped"
        : worldGeometry == WorldGeometryFilter::None ? "none" : "all",
      (worldBlendGiven ? worldBlendRequested : true) ? "on" : "off");
    // T105: the skybox reading, after the upload so vertices/triangles are what
    // the buffer actually carries. enabled is the request as the pass saw it
    // (already ANDed with the geometry filter); present and cluster come from
    // the map's own sky_camera, and source=bsp says where they came from.
    {
      const auto sky3dState = renderer.worldSky3dState();
      traceFmt("sky3d: enabled=%d present=%d scale=%.1f cluster=%d vertices=%zu triangles=%zu "
        "batches=%zu source=bsp",
        sky3dState.enabled ? 1 : 0, sky3dState.present ? 1 : 0,
        static_cast<double>(sky3dState.scale), sky3dState.cluster,
        sky3dState.vertexCount, sky3dState.triangleCount, sky3dState.batches);
      {
        const bool worldFogActive = renderer.worldFogState().fog.enabled;
        const std::string sky3dFogReason = !worldSky3dFogGiven
          ? "default off; --world-sky-3d-fog turns it on"
          : (!worldFogActive
              ? "the world fog is off, so the sky has no fog to copy"
              : (sky3dState.enabled ? "" : "the 3D skybox pass is off"));
        traceFmt("sky3d: fog requested=%d enabled=%d reason=%s",
          worldSky3dFogGiven ? 1 : 0, sky3dState.fog ? 1 : 0, sky3dFogReason.c_str());
      }
    }
    // T101: the fog reading, after the upload so verticesFogged is the number the
    // buffer actually carries. featureMaskFogBit=32 is printed as a constant on
    // purpose: the disabled pass must read verticesFogged=0 AND no vertex may
    // carry that bit, which is a stronger statement than "the shader branch did
    // not run" and is what the disabled control asserts against.
    {
      const auto fogState = renderer.worldFogState();
      const int fogR = static_cast<int>(fogState.fog.color[0] * 255.0f + 0.5f);
      const int fogG = static_cast<int>(fogState.fog.color[1] * 255.0f + 0.5f);
      const int fogB = static_cast<int>(fogState.fog.color[2] * 255.0f + 0.5f);
      traceFmt("gpu: world fog enabled=%d start=%.2f end=%.2f maxdensity=%.3f color=%d,%d,%d"
        " boxScaleXZ=%.6f boxScaleZ=%.6f verticesFogged=%zu featureMaskFogBit=32"
        " source=%s passes=world-brush-only reason=%s",
        fogState.fog.enabled ? 1 : 0, fogState.fog.start, fogState.fog.end,
        fogState.fog.maxDensity, fogR, fogG, fogB,
        fogState.boxToMapXZ, fogState.boxToMapZ, fogState.verticesFogged,
        fogState.fog.source.empty() ? "-" : fogState.fog.source.c_str(),
        fogState.fog.reason.empty() ? "-" : fogState.fog.reason.c_str());
    }
    // ---- T2 (2026-10-14): the water surface --------------------------------
    // The water triangles are taken out of the world buffer and uploaded as
    // their own draw. This is deliberately NOT a split of the world buffer: the
    // world pass still draws every triangle it was given, and the pvs clip's
    // `drawn + hidden == input` identity is untouched by this pass being on or
    // off. What the water pass adds is the surface -- its own texture, its own
    // warped uvs and its own switch -- over the flat shade the world pass draws.
    //
    // The material is the map's own, found by walking the map's water triangles
    // for the first material name they carry rather than by guessing a path:
    // TF2 names it in the BSP like any other face material.
    {
      const bool waterEnabled = (worldWaterGiven ? worldWaterRequested
        : (g_cliLightingPresetDa || persistent.render.waterSurface)) && worldGeometry == WorldGeometryFilter::All;
      // Which material the water faces carry, counted while the buffer is built
      // so the count is of the triangles actually uploaded.
      std::string waterMaterialName;
      std::size_t waterFacesInMap = 0;
      for (const auto& triangle : displayMap.triangles) {
        if (!triangle.water) continue;
        ++waterFacesInMap;
        if (waterMaterialName.empty() && !triangle.material.empty()) {
          waterMaterialName = triangle.material;
        }
      }
      // The material's own parameters, read through the same parser the rest of
      // the material chain uses, so a reading about the water material cannot
      // disagree with a reading about the map's other materials.
      std::string waterVmtText;
      tf2::native::WorldWaterParams waterParams;
      if (!waterMaterialName.empty()) {
        const std::string waterVmtPath = tf2::native::VmtParser::resourcePath(waterMaterialName, ".vmt");
        std::vector<std::uint8_t> waterVmtBytes = assetChain.lookup(waterVmtPath).bytes;
        if (waterVmtBytes.empty()) waterVmtBytes = readMaterialVtf(waterVmtPath);
        waterVmtText.assign(waterVmtBytes.begin(), waterVmtBytes.end());
        waterParams = tf2::native::measureWaterParams(waterVmtText, waterVmtPath);
      } else {
        waterParams.reason = "the map's water triangles name no material";
      }
      // The surface colour. A Water material normally names no `$basetexture`,
      // and that is not an omission to repair by reaching for whatever texture it
      // does name: in Source the surface colour IS the refracted scene, and this
      // renderer has no refraction target, so the fallback has to be a colour
      // texture. Painting `$normalmap`/`$bumpmap` as albedo -- which is what this
      // pass used to do -- draws a reflection-perturbation texture as the surface
      // itself, and the surface reads as one flat blue slab however right the
      // geometry is.
      //
      // So the candidates are ordered by what they are, not by what resolves
      // first: the material's own colour, then the install's water colour
      // texture, then the bump pair as a last resort for a material that names
      // nothing else. Each candidate carries where it came from, because
      // "resolved" has to say WHICH answer it resolved -- a surface painted from
      // a bump texture is a different fact from one painted from a colour.
      struct WaterTextureChoice {
        std::string name;
        const char* source = "none";
      };
      std::vector<WaterTextureChoice> waterTextureChoices;
      if (!waterParams.baseTexture.empty()) {
        waterTextureChoices.push_back({waterParams.baseTexture, "material-basetexture"});
      }
      waterTextureChoices.push_back(
        {tf2::native::kSharedWaterColourTexture, "shipped-water-colour"});
      if (!waterParams.normalMap.empty()) {
        waterTextureChoices.push_back({waterParams.normalMap, "material-normalmap"});
      }
      if (!waterParams.bumpMap.empty()) {
        waterTextureChoices.push_back({waterParams.bumpMap, "material-bumpmap"});
      }
      std::vector<std::uint8_t> waterRgba;
      UINT waterWidth = 0, waterHeight = 0;
      std::string waterTextureName;
      std::string waterTextureSource = "none";
      if (g_cliLightingPresetDa) waterTextureChoices.clear();
      for (const auto& waterChoice : waterTextureChoices) {
        const std::string waterVtfPath =
          tf2::native::VmtParser::resourcePath(waterChoice.name, ".vtf");
        const auto& waterVtf = readMaterialVtf(waterVtfPath);
        if (waterVtf.empty()) continue;
        tf2::native::VtfTexture waterTexture;
        if (!waterTexture.parse(waterVtf)) continue;
        std::vector<std::uint8_t> waterDecoded = waterTexture.decodeRgba(waterVtf);
        if (waterDecoded.empty()) continue;
        waterRgba = std::move(waterDecoded);
        waterWidth = waterTexture.header().width;
        waterHeight = waterTexture.header().height;
        waterTextureName = waterChoice.name;
        waterTextureSource = waterChoice.source;
        break;
      }
      // T78: the material's normal map, kept apart from the colour choice above.
      // It is bound at t1 as a NORMAL, not as albedo: the world pixel shader's
      // legacy bump arm tilts the surface normal by it, and the directional term
      // turns that into the ripple shading a water surface is supposed to have.
      // The colour map alone cannot do it -- the shipped water colour texture is
      // very nearly one flat blue, so a surface painted from it is indistinguishable
      // from the flat shade it replaced. Reflection and refraction stay
      // unimplemented; this is a texture on the surface, which is what a normal map
      // is for.
      std::string waterBumpName;
      std::vector<std::uint8_t> waterBumpRgba;
      UINT waterBumpWidth = 0, waterBumpHeight = 0;
      if (waterEnabled) {
        const std::string& requestedBump =
          !waterParams.normalMap.empty() ? waterParams.normalMap : waterParams.bumpMap;
        if (!requestedBump.empty()) {
          const std::string waterBumpVtfPath =
            tf2::native::VmtParser::resourcePath(requestedBump, ".vtf");
          const auto& waterBumpVtf = readMaterialVtf(waterBumpVtfPath);
          if (!waterBumpVtf.empty()) {
            tf2::native::VtfTexture waterBumpTexture;
            if (waterBumpTexture.parse(waterBumpVtf)) {
              std::vector<std::uint8_t> decodedBump = waterBumpTexture.decodeRgba(waterBumpVtf);
              if (!decodedBump.empty()) {
                waterBumpRgba = std::move(decodedBump);
                waterBumpWidth = waterBumpTexture.header().width;
                waterBumpHeight = waterBumpTexture.header().height;
                waterBumpName = requestedBump;
              }
            }
          }
        }
      }
      // T78: compose the ripple into the colour, because that is where this
      // renderer can show it. A normal map bound at t1 perturbs the surface
      // normal, but the world pixel shader only turns a normal into shading in
      // its dynamic-lighting arm (lightDirectionAndMode.w), which the demo pass
      // leaves off -- measured, not assumed: after binding the water material's
      // normal map at t1 and setting the shader's bump flag, the frame was
      // byte-identical to the frame without it, because an unlit surface does not
      // shade by its normal. Turning dynamic lighting on for the whole world to
      // light one surface would repaint the map.
      //
      // So the same arithmetic the shader would do is applied once here, at load
      // time, to the colour texture: each texel's normal is lit by the renderer's
      // own default light direction, and the colour is scaled by how far that
      // response differs from the flat normal's -- a difference, not an absolute,
      // so the surface keeps the overall brightness the colour map gave it. The
      // result is a water texture with ripples in it, which is what "a texture on
      // the surface" means and what one flat blue map could not provide.
      int waterRippleBaked = 0;
      if (!waterBumpRgba.empty() && waterBumpWidth > 0 && waterBumpHeight > 0
          && !waterRgba.empty() && waterWidth > 0 && waterHeight > 0) {
        const float rippleLight[3] = {0.35f, -0.45f, 0.82f};
        const float rippleFlatResponse = std::clamp(rippleLight[2], 0.0f, 1.0f);
        const float rippleGain = 1.8f;
        for (UINT rippleRow = 0; rippleRow < waterHeight; ++rippleRow) {
          for (UINT rippleColumn = 0; rippleColumn < waterWidth; ++rippleColumn) {
            const auto bumpX = std::min(waterBumpWidth - 1, static_cast<UINT>(
              (static_cast<double>(rippleColumn) + 0.5) / waterWidth * waterBumpWidth));
            const auto bumpY = std::min(waterBumpHeight - 1, static_cast<UINT>(
              (static_cast<double>(rippleRow) + 0.5) / waterHeight * waterBumpHeight));
            const std::size_t bumpIndex =
              (static_cast<std::size_t>(bumpY) * waterBumpWidth + bumpX) * 4u;
            float normal[3] = {
              static_cast<float>(waterBumpRgba[bumpIndex]) / 255.0f * 2.0f - 1.0f,
              static_cast<float>(waterBumpRgba[bumpIndex + 1]) / 255.0f * 2.0f - 1.0f,
              static_cast<float>(waterBumpRgba[bumpIndex + 2]) / 255.0f * 2.0f - 1.0f};
            const float normalLength = std::sqrt(normal[0] * normal[0]
              + normal[1] * normal[1] + normal[2] * normal[2]);
            const float response = normalLength > 1e-5f
              ? std::clamp((normal[0] * rippleLight[0] + normal[1] * rippleLight[1]
                  + normal[2] * rippleLight[2]) / normalLength, 0.0f, 1.0f)
              : rippleFlatResponse;
            const float rippleShade = std::clamp(
              1.0f + rippleGain * (response - rippleFlatResponse), 0.55f, 1.45f);
            const std::size_t colourIndex =
              (static_cast<std::size_t>(rippleRow) * waterWidth + rippleColumn) * 4u;
            for (std::size_t channel = 0; channel < 3u; ++channel) {
              const auto scaled = static_cast<UINT>(std::clamp(
                static_cast<float>(waterRgba[colourIndex + channel]) * rippleShade,
                0.0f, 255.0f));
              waterRgba[colourIndex + channel] = static_cast<std::uint8_t>(scaled);
            }
          }
        }
        waterRippleBaked = 1;
      }
      // A water material with no texture of any kind is a real material and falls
      // back to the flat shade rather than being reported as a failure.
      const bool waterTextureResolved = !waterRgba.empty() && waterWidth > 0 && waterHeight > 0;
      // The vertices, in the same converted space uploadWorldGeometry produces,
      // with the same per-triangle shade so the fallback is visibly water-shaped.
      //
      // The build is guarded on worldBoundsValid() rather than on the transform
      // values: the initial transform is centre 0 / scale 1, which is a
      // legitimate transform, so a water pass that read it before the world
      // upload would place 36 triangles in raw map coordinates, draw them
      // somewhere off screen and report draws=1 with no pixel changed. That is
      // the exact defect this guard exists to make unreachable.
      std::vector<tf2::native::WorldWaterVertex> waterVertices;
      if (waterEnabled && renderer.worldBoundsValid()) {
        // The vertex colour is the flat fallback's entire appearance: a water
        // shape that stays readable when no texture resolved. When one DID
        // resolve, the bound texture is the surface colour, and multiplying the
        // synthetic shade into it would darken the map's own water by 31% and
        // call that a tint. So the tint is neutral exactly when the texture is
        // carrying the colour.
        const float waterShade = waterTextureResolved ? 1.0f : 0.55f;
        const float waterBlue = waterTextureResolved ? 1.0f : 0.72f;
        for (const auto& triangle : displayMap.triangles) {
          if (!triangle.water) continue;
          // T6.9: water faces inside the 3D skybox belong to sky3d (16x skyViewport),
          // not the unscaled foreground world water buffer.
          if (triangle.faceIndex >= 0
              && static_cast<std::size_t>(triangle.faceIndex) < sky3dVisibleFaces.size()
              && sky3dVisibleFaces[static_cast<std::size_t>(triangle.faceIndex)] != 0) {
            continue;
          }
          // The same centring and scaling the world pass applies, read back from
          // the renderer that applied it, so the water surface lands on the water
          // the world pass already drew. A second transform computed here would
          // draw water in a different place from water.
          const auto toWorld = [&](const tf2::native::BspVertex& point) {
            tf2::native::WorldWaterVertex vertex{};
            vertex.x = (point.x - renderer.worldCenterX()) * renderer.worldHorizontalScale();
            vertex.y = (point.y - renderer.worldCenterY()) * renderer.worldHorizontalScale();
            vertex.z = (point.z - renderer.worldMinZ()) * renderer.worldHorizontalScale() + 0.1f;
            vertex.r = g_cliLightingPresetDa ? waterParams.fogColor[0] : waterShade;
            vertex.g = g_cliLightingPresetDa ? waterParams.fogColor[1] : waterShade;
            vertex.b = g_cliLightingPresetDa ? waterParams.fogColor[2] : waterBlue;
            vertex.a = g_cliLightingPresetDa ? 0.65f : 1.0f;
            return vertex;
          };
          const auto ab = tf2::native::BspVertex{triangle.b.x - triangle.a.x, triangle.b.y - triangle.a.y, triangle.b.z - triangle.a.z};
          const auto ac = tf2::native::BspVertex{triangle.c.x - triangle.a.x, triangle.c.y - triangle.a.y, triangle.c.z - triangle.a.z};
          const auto nx = ab.y * ac.z - ab.z * ac.y;
          const auto ny = ab.z * ac.x - ab.x * ac.z;
          const auto nz = ab.x * ac.y - ab.y * ac.x;
          const auto normalLength = std::sqrt(nx * nx + ny * ny + nz * nz);
          const float invNormal = normalLength > 1e-6f ? 1.0f / normalLength : 0.0f;
          auto a = toWorld(triangle.a), b = toWorld(triangle.b), c = toWorld(triangle.c);
          a.nx = static_cast<float>(nx * invNormal); a.ny = static_cast<float>(ny * invNormal); a.nz = static_cast<float>(nz * invNormal);
          b.nx = a.nx; b.ny = a.ny; b.nz = a.nz;
          c.nx = a.nx; c.ny = a.ny; c.nz = a.nz;
          // Normalised into [0,1] by the texture's own dimensions, so the warp's
          // amplitude means the same thing whatever the texture's side is.
          const float invWidth = waterWidth > 0 ? 1.0f / static_cast<float>(waterWidth) : 0.0f;
          const float invHeight = waterHeight > 0 ? 1.0f / static_cast<float>(waterHeight) : 0.0f;
          a.u = triangle.au * invWidth; a.v = triangle.av * invHeight;
          b.u = triangle.bu * invWidth; b.v = triangle.bv * invHeight;
          c.u = triangle.cu * invWidth; c.v = triangle.cv * invHeight;
          waterVertices.push_back(a); waterVertices.push_back(b); waterVertices.push_back(c);
        }
      }
      tf2::native::WorldWaterDrawRequest waterRequest;
      waterRequest.enabled = waterEnabled;
      waterRequest.vertices = waterVertices;
      waterRequest.textureResolved = waterTextureResolved;
      waterRequest.params = waterParams;
      // The amplitude is the material's own when it declared one and the engine
      // default otherwise, and it is stated rather than hard-coded so a fixture
      // can move it.
      waterRequest.warpAmplitude = waterEnabled && !g_cliLightingPresetDa ? waterVertexWarpAmplitude : 0.0f;
      // The phase comes from the playback tick. A paused tick is a fixed phase,
      // which is what makes the repeat frame byte-identical rather than the same
      // wave at a different time.
      waterRequest.warpPhase = static_cast<double>(waterWarpTick) * (1.0 / 66.0);
      std::vector<tf2::native::WorldWaterVertex> warpedVertices;
      const auto waterReading = tf2::native::evaluateWaterDrawRequest(waterRequest, warpedVertices);
      const bool waterGeometryUploaded = renderer.uploadWorldWaterGeometry(warpedVertices);
      // T78: where the water is, in map units. An evidence frame that claims to
      // show the surface's texture has to be aimed at the surface, and aiming one
      // by eye from an unrelated camera is guessing. This is a reading about the
      // map's water faces (the coordinates the parser produced), not about the
      // draw, so it is printed even when the draw is disabled.
      float waterMapMinX = 0.0f, waterMapMinY = 0.0f, waterMapMinZ = 0.0f;
      float waterMapMaxX = 0.0f, waterMapMaxY = 0.0f, waterMapMaxZ = 0.0f;
      bool waterMapBoundsValid = false;
      for (const auto& waterFace : displayMap.triangles) {
        if (!waterFace.water) continue;
        for (const tf2::native::BspVertex* waterCorner : {&waterFace.a, &waterFace.b, &waterFace.c}) {
          if (!waterMapBoundsValid) {
            waterMapMinX = waterMapMaxX = waterCorner->x;
            waterMapMinY = waterMapMaxY = waterCorner->y;
            waterMapMinZ = waterMapMaxZ = waterCorner->z;
            waterMapBoundsValid = true;
            continue;
          }
          waterMapMinX = std::min(waterMapMinX, waterCorner->x);
          waterMapMinY = std::min(waterMapMinY, waterCorner->y);
          waterMapMinZ = std::min(waterMapMinZ, waterCorner->z);
          waterMapMaxX = std::max(waterMapMaxX, waterCorner->x);
          waterMapMaxY = std::max(waterMapMaxY, waterCorner->y);
          waterMapMaxZ = std::max(waterMapMaxZ, waterCorner->z);
        }
      }
      // T78: the uv SPAN this surface will actually sample. A water band that
      // draws as one flat colour with a texture bound has two very different
      // explanations -- "the texture is nearly constant" and "the vertices all
      // read the same texel" -- and only the second one is a defect here. The
      // span is printed as a field so the difference is a reading, not an
      // opinion: a span near zero says the surface samples one texel and no
      // choice of texture can ever put detail on it.
      float waterUvMinU = 0.0f, waterUvMaxU = 0.0f, waterUvMinV = 0.0f, waterUvMaxV = 0.0f;
      for (std::size_t uvIndex = 0; uvIndex < warpedVertices.size(); ++uvIndex) {
        const auto& uvVertex = warpedVertices[uvIndex];
        if (uvIndex == 0) {
          waterUvMinU = waterUvMaxU = uvVertex.u;
          waterUvMinV = waterUvMaxV = uvVertex.v;
          continue;
        }
        waterUvMinU = std::min(waterUvMinU, uvVertex.u);
        waterUvMaxU = std::max(waterUvMaxU, uvVertex.u);
        waterUvMinV = std::min(waterUvMinV, uvVertex.v);
        waterUvMaxV = std::max(waterUvMaxV, uvVertex.v);
      }
    traceFmt("gpu: reload-stage stage=water lastError=0x%08lX", static_cast<unsigned long>(renderer.lastError()));
      const bool waterTextureUploaded = renderer.uploadWorldWaterTexture(waterRgba, waterWidth, waterHeight);
      const bool waterBumpUploaded = renderer.uploadWorldWaterBumpTexture(waterBumpRgba, waterBumpWidth, waterBumpHeight);
      renderer.setWorldWaterWarp(waterRequest.warpPhase, waterRequest.warpAmplitude);
      renderer.setWorldWaterEnabled(waterEnabled && waterGeometryUploaded);
      // The judge's verdict, handed to the renderer rather than recomputed
      // there: the state is a judgement about the request and the draw count is
      // a fact about the pass, and the two have to be able to move separately
      // for the mutation that deletes the Draw call to be visible.
      renderer.setWorldWaterReading(waterReading.state, waterReading.waterReflectionState,
        waterReading.waterRefractionState, waterReading.reason);
      waterSurfaceReason = waterReading.reason;
      waterFacesInMap_ = waterFacesInMap;
      waterMaterialResolved_ = waterTextureResolved;
      waterMaterialParams_ = waterParams;
      // UPLOAD FACTS ONLY, and the name says so. `draws` is deliberately
      // absent: this line is emitted before the first frame, so a draw count
      // here would be the number the request WOULD produce -- a reading that
      // describes its own copy of the guard rather than the pass. Measured:
      // the first version of this line carried `draws=` from the request and a
      // mutation that deleted the Draw call still read draws=1, so the gate
      // could not have caught it. The reading the gate asserts is the one
      // traceWorldDraw emits after the frame it describes.
      //
      // `textureSource`/`texture` are here because "bound" alone hides which answer
      // the pass took: a surface painted from the material's own colour and one
      // painted from a bump texture both read textureBound=1, and the second is
      // the defect the colour fallback exists to remove. The source is one token
      // (no spaces) so it still reads as a field, and the path is printed beside
      // it so the claim can be checked against the install.
      traceFmt("gpu: world water-upload state=%s faces=%zu triangles=%zu"
        " warpPlanned=%d textureBound=%d textureSource=%s texture=%s"
        " uvSpan=%.4f,%.4f uvOrigin=%.4f,%.4f"
        " bumpBound=%d bumpTexture=%s rippleBaked=%d"
        " waterMap=%.1f,%.1f,%.1f..%.1f,%.1f,%.1f"
        " fallback=%d reflection=%s refraction=%s reason=%s",
        tf2::native::worldWaterSurfaceStateName(waterReading.state),
        waterReading.waterFaces, waterReading.waterTriangles,
        waterReading.waterWarpApplied ? 1 : 0,
        waterTextureUploaded ? 1 : 0, waterTextureSource.c_str(),
        waterTextureResolved ? waterTextureName.c_str() : "-",
        waterUvMaxU - waterUvMinU, waterUvMaxV - waterUvMinV, waterUvMinU, waterUvMinV,
        waterBumpUploaded ? 1 : 0, waterBumpName.empty() ? "-" : waterBumpName.c_str(),
        waterRippleBaked,
        waterMapMinX, waterMapMinY, waterMapMinZ, waterMapMaxX, waterMapMaxY, waterMapMaxZ,
        waterReading.waterFallback ? 1 : 0,
        tf2::native::worldWaterSurfaceStateName(waterReading.waterReflectionState),
        tf2::native::worldWaterSurfaceStateName(waterReading.waterRefractionState),
        waterSurfaceReason.empty() ? "-" : waterSurfaceReason.c_str());
    }
    // The lightmap pass, read back from the renderer rather than assumed from
    // the parse. The window title already carries the BSP-side numbers; this is
    // the GPU-side pair (vertices carrying a per-face light uv / vertices
    // uploaded), which is what distinguishes "the atlas is bound" from "the map
    // is lit". It goes to the trace channel because the title is already at
    // capacity and a reading nobody prints is a reading nobody checks.
    {
      const auto worldSample = renderer.worldMaterialSampleState();
      const char* lightmapStatusName = "unknown";
      switch (worldSample.lightmapStatus) {
        case tf2::native::WorldLightmapStatus::Unavailable: lightmapStatusName = "unavailable"; break;
        case tf2::native::WorldLightmapStatus::FallbackUnlit: lightmapStatusName = "fallback-unlit"; break;
        case tf2::native::WorldLightmapStatus::Active: lightmapStatusName = "active"; break;
      }
      traceFmt("gpu: world lightmap status=%s intensity=%.3f atlas=%d bump=%d env=%d vertices=%u lightmapped=%u bounds=(%.2f,%.2f,%.2f)..(%.2f,%.2f,%.2f) lightmapEnabled=%d",
        lightmapStatusName, worldSample.lightmapIntensity,
        worldSample.lightmapAtlasBound ? 1 : 0, worldSample.bumpTextureBound ? 1 : 0,
        worldSample.envTextureBound ? 1 : 0, worldSample.worldVertexCount,
        worldSample.lightmappedVertexCount,
        worldSample.convertedMin[0], worldSample.convertedMin[1], worldSample.convertedMin[2],
        worldSample.convertedMax[0], worldSample.convertedMax[1], worldSample.convertedMax[2],
        worldLightmapGiven ? (worldLightmapRequested ? 1 : 0) : 1);
    // The env pass reads back as a mode rather than as a bound flag: approximate-2d
    // with a texture bound and six-face with a cube bound are the two states the
    // pixel shader branches on, and 'bound' alone cannot tell them apart.
    traceFmt("gpu: world geometry displacedTriangles=%u waterTriangles=%u",
      worldSample.displacedTriangles, worldSample.waterTriangles);
    {
      // T12: what the blend path put on the GPU. `tiles` is materials with a
      // second layer in the atlas; `weighted` is uploaded vertices that carry a
      // real weight. A tile with no weighted vertex would mean the material
      // reached the atlas and no geometry asked for it, which is the failure a
      // count of materials alone cannot see.
      const auto blendSample = renderer.worldBlendState();
      traceFmt("gpu: world blend enabled=%d terrainOnly=%d textures=%zu layers=%zu accepted=%zu acceptedLayers=%zu tiles=%zu modulateTiles=%zu malformedLayers=%zu weightedVertices=%zu modulatedVertices=%zu weightMin=%.3f weightMax=%.3f distinctWeights=%zu",
        blendSample.enabled ? 1 : 0, blendSample.terrainOnly ? 1 : 0,
        blendSample.texturesSeen, blendSample.layersSeen, blendSample.accepted, blendSample.acceptedLayers,
        blendSample.tiles, blendSample.modulateTiles, blendSample.malformedLayers,
        blendSample.weightedVertices, blendSample.modulatedVertices,
        static_cast<double>(blendSample.weightMin), static_cast<double>(blendSample.weightMax),
        blendSample.distinctWeights);
      // The atlas's own identity. A refused atlas is the difference between
      // "the terrain material resolved" and "the terrain material is what the
      // screen shows", and before this line the two read the same.
      traceFmt("gpu: world atlas size=%zu bytes=%zu atlases=%zu totalBytes=%zu state=%s",
        renderer.worldAtlasSize(), static_cast<std::size_t>(renderer.worldAtlasBytes()),
        renderer.worldAtlasCount(), static_cast<std::size_t>(renderer.worldAtlasTotalBytes()),
        renderer.worldAtlasReason().c_str());
      // T83: the brush models, and which of them this build refuses to draw. A
      // refused model is a hole the frame may show, so the reasons are counted
      // separately instead of being folded into "faces skipped".
      // N20: the brush entities are compiled in model space; this says how many
      // of the drawn ones were put back where the mapper placed them.
      traceFmt("gpu: world brush origin applied models=%zu faces=%zu skipped=%zu noOrigin=%zu maxShift=%.1f",
        displayMap.brushOriginModels, displayMap.brushOriginFaces,
        displayMap.brushOriginLodExcluded, displayMap.brushOriginNoOrigin,
        static_cast<double>(displayMap.brushOriginMaxShift));
      // DB-2: the moving half, printed only with the switch on. An off run keeps
      // the exact trace it printed before this change -- the line below and every
      // refusal row after it are unchanged -- which is the trace half of "off is
      // byte-identical".
      if (worldDynamicBrushRequested) {
        traceFmt("gpu: world brush dynamic enabled=1 models=%zu faces=%zu triangles=%zu",
          displayMap.dynamicBrushModels.size(), displayMap.dynamicBrushFaceCount,
          displayMap.dynamicBrushTriangleCount);
        // DB-2 v5: the lane's own budget drops get their own line -- no new field is
        // appended to the header above, so a reader of the counts never has to learn
        // a growing tail.
        traceFmt("gpu: world brush dynamic budget dropped=%zu",
          displayMap.dynamicBrushTrianglesDropped);
        // DB-2 self-check: the rows must tile [0, triangles) in order, each row
        // owning only its own triangles. A row that starts at zero, overlaps its
        // predecessor, or whose bounds are not the zero sentinel is the exact
        // defect this check exists to name -- and it takes two models to show.
        std::size_t rowEnd = 0;
        std::size_t rowTriangles = 0;
        bool rowsOk = displayMap.dynamicBrushTriangleCount == displayMap.dynamicBrushTriangles.size();
        for (const auto& dynamic : displayMap.dynamicBrushModels) {
          rowTriangles += dynamic.triangleCount;
          if (dynamic.triangleCount == 0) {
            if (dynamic.firstTriangle != 0) rowsOk = false;
            for (int axis = 0; axis < 3; ++axis) {
              if (dynamic.boundsMin[axis] != 0.0f || dynamic.boundsMax[axis] != 0.0f) rowsOk = false;
            }
            continue;
          }
          if (dynamic.firstTriangle < rowEnd) rowsOk = false;
          for (int axis = 0; axis < 3; ++axis) {
            if (dynamic.boundsMin[axis] > dynamic.boundsMax[axis]) rowsOk = false;
          }
          rowEnd = dynamic.firstTriangle + dynamic.triangleCount;
        }
        if (rowTriangles != displayMap.dynamicBrushTriangles.size()) rowsOk = false;
        if (rowEnd > displayMap.dynamicBrushTriangles.size()) rowsOk = false;
        traceFmt("gpu: world brush dynamic check=%s rows=%zu covered=%zu triangles=%zu",
          rowsOk ? "pass" : "FAIL", displayMap.dynamicBrushModels.size(), rowEnd,
          displayMap.dynamicBrushTriangles.size());
        for (const auto& dynamic : displayMap.dynamicBrushModels) {
          traceFmt("gpu: world brush dynamic model=*%d entity=%d class=%s firstface=%d faces=%d"
            " triangles=%zu firsttriangle=%zu bounds=(%.1f,%.1f,%.1f)..(%.1f,%.1f,%.1f)",
            dynamic.modelIndex, dynamic.entityIndex,
            dynamic.className.empty() ? "(none)" : dynamic.className.c_str(),
            dynamic.firstFace, dynamic.faceCount, dynamic.triangleCount,
            dynamic.firstTriangle,
            dynamic.boundsMin[0], dynamic.boundsMin[1], dynamic.boundsMin[2],
            dynamic.boundsMax[0], dynamic.boundsMax[1], dynamic.boundsMax[2]);
        }
      }

      // D-14 (2026-11-09): name every refused brush model, one line each, so the
      // counters below can be checked against a map instead of being taken on
      // trust. These lines are additive: nothing reads them, no count above or
      // below changes, and no draw decision depends on them. The summary line
      // keeps its wording and its numbers, so an existing reader of the trace
      // still finds the same reading in the same place; DB-3's census and ledger
      // lines are appended after it and read only the counters above.
      for (const auto& refused : displayMap.brushModelsRefused) {
        traceFmt("gpu: world brush model refused class=%s model=*%d entity=%d firstface=%d faces=%d reason=%s",
          refused.className.empty() ? "(none)" : refused.className.c_str(),
          refused.modelIndex, refused.entityIndex, refused.firstFace, refused.faceCount,
          tf2::native::bspBrushRefusalReasonName(refused.reason));
      }
      traceFmt("gpu: world brush models total=%zu drawn=%zu skippedMoving=%zu skippedUnknown=%zu"
        " facesDrawn=%zu facesSkipped=%zu worldFaces=%zu brushFaces=%zu",
        displayMap.brushModelsTotal, displayMap.brushModelsDrawn,
        displayMap.brushModelsSkippedMoving, displayMap.brushModelsSkippedUnknown,
        displayMap.brushFacesDrawn, displayMap.brushFacesSkipped,
        displayMap.worldFaceCount, displayMap.brushFaceCount);
      // DB-3 S3: per-class census rows, grouped by reason, so the counters above
      // can be summed by a reader instead of taken on trust. A dynamic model is
      // not in here: it is drawn on the switch-on arm and its faces come from
      // its own dynamic row.
      const auto refusedCensusLine = [&displayMap](const std::map<std::string, std::size_t>& models,
                                                    const std::map<std::string, std::size_t>& faces,
                                                    const char* reason) {
        for (const auto& entry : models) {
          const auto face = faces.find(entry.first);
          traceFmt("gpu: world brush refused class=%s models=%zu faces=%zu reason=%s",
            entry.first.c_str(), entry.second, face == faces.end() ? 0 : face->second, reason);
        }
      };
      refusedCensusLine(displayMap.brushRefusedMovingOffCensus,
        displayMap.brushRefusedMovingOffFacesCensus, "dynamic-off");
      refusedCensusLine(displayMap.brushRefusedNoDrawCensus,
        displayMap.brushRefusedNoDrawFacesCensus, "nodraw-clip");
      refusedCensusLine(displayMap.brushRefusedUnknownCensus,
        displayMap.brushRefusedUnknownFacesCensus, "unknown-class");
      // DB-3 S3 ledger: every brush model and every brush face lands in exactly
      // one bucket.
      //   models: total = drawn + dynamic + dynamicOff + nodraw + unknown
      //   legacy: skippedMoving = dynamicOff + nodrawScopeFiltered (both arms)
      //   faces:  brushFaces = facesDrawn + facesSkipped + sum(dynamic row faces)
      // The legacy line is the one that reads the pre-DB-3 fields, so a pin taken
      // before this change can still be re-derived from the trace: skippedMoving
      // keeps the whole refusal on both arms (73/67 off, 47/49 on the two pinned
      // maps) and nodrawScopeFiltered names the part of it that is class-scoped,
      // not motion.
      // The dynamic header above counts the faces that reached the triangle
      // buffer, which is a different number from the row sum whenever a face is
      // dropped, so the balance uses the row sum -- a header that happened to
      // agree would hide exactly the case this tests for.
      std::size_t dynamicFaceRowSum = 0;
      for (const auto& dynamic : displayMap.dynamicBrushModels) {
        dynamicFaceRowSum += static_cast<std::size_t>(dynamic.faceCount);
      }
      const std::size_t dynamicModels = displayMap.dynamicBrushModels.size();
      const std::size_t modelsSum = displayMap.brushModelsDrawn + dynamicModels
        + displayMap.brushModelsDynamicSkippedOff + displayMap.brushModelsRefusedNoDraw
        + displayMap.brushModelsRefusedUnknown;
      traceFmt("gpu: world brush ledger models total=%zu drawn=%zu dynamic=%zu dynamicOff=%zu"
        " nodraw=%zu unknown=%zu balance=%s",
        displayMap.brushModelsTotal, displayMap.brushModelsDrawn, dynamicModels,
        displayMap.brushModelsDynamicSkippedOff, displayMap.brushModelsRefusedNoDraw,
        displayMap.brushModelsRefusedUnknown,
        displayMap.brushModelsTotal == modelsSum ? "pass" : "FAIL");
      const std::size_t refusedSum = displayMap.brushModelsDynamicSkippedOff
        + displayMap.brushModelsRefusedNoDraw + displayMap.brushModelsRefusedUnknown;
      traceFmt("gpu: world brush ledger refused rows=%zu dynamicOff=%zu nodraw=%zu"
        " unknown=%zu balance=%s",
        displayMap.brushModelsRefused.size(), displayMap.brushModelsDynamicSkippedOff,
        displayMap.brushModelsRefusedNoDraw, displayMap.brushModelsRefusedUnknown,
        displayMap.brushModelsRefused.size() == refusedSum ? "pass" : "FAIL");
      const std::size_t facesSum = displayMap.brushFacesDrawn + displayMap.brushFacesSkipped
        + dynamicFaceRowSum;
      traceFmt("gpu: world brush ledger faces brush=%zu drawn=%zu skipped=%zu dynamicRows=%zu"
        " nodraw=%zu balance=%s",
        displayMap.brushFaceCount, displayMap.brushFacesDrawn, displayMap.brushFacesSkipped,
        dynamicFaceRowSum, displayMap.brushFacesRefusedNoDraw,
        displayMap.brushFaceCount == facesSum ? "pass" : "FAIL");
      // DB-3 R2(a): the legacy buckets count NAMES, so a refusal that carried a class
      // name counts in skippedMoving even when the class is unclassifiable. That term
      // (unknownNamed) is printed on its own line rather than folded into
      // nodrawScopeFiltered: on the two pinned maps it is zero, and on a map where it
      // is not, a reader can still see which cause contributed which part.
      const std::size_t legacySum = displayMap.brushModelsDynamicSkippedOff
        + displayMap.brushModelsNoDrawScopeFiltered
        + displayMap.brushModelsRefusedUnknownNamed;
      const std::size_t unnamedUnknown =
        displayMap.brushModelsRefusedUnknown - displayMap.brushModelsRefusedUnknownNamed;
      traceFmt("gpu: world brush ledger legacy skippedMoving=%zu skippedUnknown=%zu"
        " dynamicOff=%zu nodrawScopeFiltered=%zu nodraw=%zu unknown=%zu unknownNamed=%zu"
        " balance=%s",
        displayMap.brushModelsSkippedMoving, displayMap.brushModelsSkippedUnknown,
        displayMap.brushModelsDynamicSkippedOff, displayMap.brushModelsNoDrawScopeFiltered,
        displayMap.brushModelsRefusedNoDraw, displayMap.brushModelsRefusedUnknown,
        displayMap.brushModelsRefusedUnknownNamed,
        (displayMap.brushModelsSkippedMoving == legacySum
         && displayMap.brushModelsSkippedUnknown == unnamedUnknown) ? "pass" : "FAIL");
    }
    {
      // T1 (2026-10-13): the pvs clip no longer measures the price of not
      // clipping -- it clips. The decision is made by clipWorldTrianglesByVis,
      // the same pure function the probe asserts, and the renderer is handed the
      // surviving triangle indices, so the triangles the pvs hid leave the
      // rasteriser as well as the reading. The trace line is emitted from the
      // frame loop instead, once the first clip has run, because a reading about
      // a draw has to be taken from the frame that drew.
      float eyeX = 0.0f, eyeY = 0.0f, eyeZ = 0.0f;
      // T10 fix: the MAP-space eye. observerFocusWorld() hands back the
      // normalized unit-box point the renderer cameras against; clusterAt
      // walks leaves in map units. Feeding it the normalized point pinned the
      // pvs to whatever leaf covers (±0.4, ±0.9, 0.1..0.9) in map coordinates
      // -- cluster 2017 for every camera position this task measured -- and
      // the clip hid an arbitrary half of the map from a place nobody was
      // looking at.
      if (!renderer.observerFocusMapWorld(eyeX, eyeY, eyeZ)) {
        // No observer yet: the first triangle's own vertex is a point the map
        // certainly contains, and clusterAt answers -1 for a point in no leaf,
        // which the line then reports rather than hides.
        eyeX = displayMap.triangles.empty() ? 0.0f : displayMap.triangles.front().a.x;
        eyeY = displayMap.triangles.empty() ? 0.0f : displayMap.triangles.front().a.y;
        eyeZ = displayMap.triangles.empty() ? 0.0f : displayMap.triangles.front().a.z;
      }
      worldVisCameraEye[0] = eyeX; worldVisCameraEye[1] = eyeY; worldVisCameraEye[2] = eyeZ;
    }
    traceFmt("gpu: world cubemap status=%s mode=%u preset=%s declared=%d faces=%u size=%u source=%s reason=%s",
      tf2::native::worldCubemapStatusName(worldSample.cubemapStatus), worldSample.envMode,
      tf2::native::qualityPresetName(renderer.settings().preset),
      renderer.worldMaterialParams().envMap ? 1 : 0,
      worldSample.cubemapFaces, worldSample.cubemapSize,
      mapCubemapSource.empty() ? "-" : mapCubemapSource.c_str(),
      mapCubemapReason.c_str());
    }
    const bool uploadedModel = !modelReady || renderer.uploadBindPoseModel(modelMetadata.bindPoseVertices);
    const bool lowMemoryProps = renderer.settings().preset == tf2::native::QualityPreset::LowMemory;
    std::unordered_map<std::string, PredecodedModelTexture> parallelModelVtfs;
    std::unordered_map<std::string, PredecodedModelTexture> parallelOverlayVtfs;
    {
      if (predecodedPropLowMemory == lowMemoryProps) {
        parallelModelVtfs = std::move(predecodedPropTextures);
      } else {
        predecodedPropTextures.clear();
      }
      struct PendingDecode {
        std::string path;
        std::vector<std::uint8_t> ownedBytes;
        const std::vector<std::uint8_t>* externalBytes = nullptr;
        PredecodedModelTexture decoded;
      };
      std::vector<PendingDecode> pendingModelDecodes;
      std::unordered_set<std::string> queuedModelPaths;
      const auto enqueueModelVtf = [&](const std::string& path, bool fromMaterialCache) {
        if (path.empty() || parallelModelVtfs.count(path) || !queuedModelPaths.insert(path).second) return;
        PendingDecode item;
        item.path = path;
        if (fromMaterialCache) {
          const auto mIt = materialVtfCache.find(path);
          if (mIt != materialVtfCache.end()) {
            item.externalBytes = &mIt->second;
            if (item.externalBytes->empty()) return;
          } else if (const auto lIt = assetLookupCache.find(path); lIt != assetLookupCache.end()) {
            item.externalBytes = &lIt->second.bytes;
            if (item.externalBytes->empty()) return;
          }
        } else if (const auto lIt = assetLookupCache.find(path); lIt != assetLookupCache.end()) {
          item.externalBytes = &lIt->second.bytes;
          if (item.externalBytes->empty()) return;
        }
        pendingModelDecodes.push_back(std::move(item));
      };
      for (const auto& prepared : preparedEntityMeshes) {
        for (const auto& painted : prepared.paintedSlots) {
          enqueueModelVtf(painted.vtfPath, true);
          enqueueModelVtf(painted.secondVtfPath, true);
        }
      }
      for (const auto& prepared : staticPropMeshes) {
        for (const auto& slot : prepared.paintedSlots) {
          enqueueModelVtf(slot.vtfPath, false);
          enqueueModelVtf(slot.secondVtfPath, false);
        }
      }
      runParallelRange(pendingModelDecodes.size(), [&](std::size_t, std::size_t begin, std::size_t end) {
        for (std::size_t i = begin; i < end; ++i) {
          auto& item = pendingModelDecodes[i];
          if (!item.externalBytes && item.ownedBytes.empty()) {
            item.ownedBytes = assetChain.lookup(item.path).bytes;
          }
          const auto& bytes = item.externalBytes ? *item.externalBytes : item.ownedBytes;
          if (bytes.empty()) continue;
          tf2::native::VtfTexture texture;
          if (!texture.parse(bytes)) continue;
          const auto& header = texture.header();
          item.decoded.width = header.width;
          item.decoded.height = header.height;
          const UINT cap = lowMemoryProps
            ? 128u
            : static_cast<UINT>(std::clamp(persistent.render.textureAtlasMax, 128, 1024));
          if (texture.extractCompressedMipsAtMost(bytes, cap, item.decoded.compressed)) {
            item.decoded.width = item.decoded.compressed.width;
            item.decoded.height = item.decoded.compressed.height;
            if (lowMemoryProps) {
              item.decoded.sourcePixels = static_cast<std::size_t>(header.width) * header.height;
              item.decoded.decodedPixels = static_cast<std::size_t>(item.decoded.width) * item.decoded.height;
            }
          } else if (!lowMemoryProps) {
            item.decoded.rgba = texture.decodeRgbaAtMost(bytes, cap, item.decoded.width, item.decoded.height);
          } else {
            item.decoded.rgba = texture.decodeRgbaAtMost(bytes, 128u, item.decoded.width, item.decoded.height);
            if (!item.decoded.rgba.empty()) {
              item.decoded.sourcePixels = static_cast<std::size_t>(header.width) * header.height;
              item.decoded.decodedPixels = static_cast<std::size_t>(item.decoded.width) * item.decoded.height;
            }
          }
        }
      });
      for (auto& item : pendingModelDecodes) {
        if (item.decoded.hasPixels()) {
          parallelModelVtfs.emplace(std::move(item.path), std::move(item.decoded));
        }
      }

      std::vector<PendingDecode> pendingOverlayDecodes;
      std::unordered_set<std::string> queuedOverlayPaths;
      for (const auto& prepared : overlayBindMeshes) {
        for (const auto& painted : prepared.paintedSlots) {
          if (painted.vtfPath.empty() || !queuedOverlayPaths.insert(painted.vtfPath).second) continue;
          if (!lowMemoryProps) {
            const auto preIt = parallelModelVtfs.find(painted.vtfPath);
            if (preIt != parallelModelVtfs.end() && !preIt->second.rgba.empty()) {
              parallelOverlayVtfs.emplace(painted.vtfPath, preIt->second);
              continue;
            }
          }
          PendingDecode item;
          item.path = painted.vtfPath;
          if (const auto mIt = materialVtfCache.find(painted.vtfPath); mIt != materialVtfCache.end()) {
            item.externalBytes = &mIt->second;
            if (item.externalBytes->empty()) continue;
          } else if (const auto lIt = assetLookupCache.find(painted.vtfPath); lIt != assetLookupCache.end()) {
            item.externalBytes = &lIt->second.bytes;
            if (item.externalBytes->empty()) continue;
          }
          pendingOverlayDecodes.push_back(std::move(item));
        }
      }
      runParallelRange(pendingOverlayDecodes.size(), [&](std::size_t, std::size_t begin, std::size_t end) {
        for (std::size_t i = begin; i < end; ++i) {
          auto& item = pendingOverlayDecodes[i];
          if (!item.externalBytes && item.ownedBytes.empty()) {
            item.ownedBytes = assetChain.lookup(item.path).bytes;
          }
          const auto& bytes = item.externalBytes ? *item.externalBytes : item.ownedBytes;
          if (bytes.empty()) continue;
          tf2::native::VtfTexture texture;
          if (!texture.parse(bytes)) continue;
          item.decoded.width = texture.header().width;
          item.decoded.height = texture.header().height;
          item.decoded.rgba = texture.decodeRgba(bytes);
        }
      });
      for (auto& item : pendingOverlayDecodes) {
        if (!item.decoded.rgba.empty()) {
          parallelOverlayVtfs.emplace(std::move(item.path), std::move(item.decoded));
        }
      }
      if (lowMemoryProps) {
        materialVtfCache.clear();
        assetLookupCache.clear();
      }
    }
    entityMaterialUploadFlags.assign(preparedEntityMeshes.size(), 0);
    for (std::size_t preparedIndex = 0; preparedIndex < preparedEntityMeshes.size(); ++preparedIndex) {
      const double modelBeginMs = traceNowMs();
      const auto& prepared = preparedEntityMeshes[preparedIndex];
      const auto* vertices = uploadVertices(prepared);
      if (!vertices) return false;
      if (!renderer.uploadEntityModelMesh(prepared.cacheKey, *vertices, prepared.runs,
            prepared.priority)) {
        traceFmt("gpu: model %zu/%zu mesh-refused key=%s lastError=0x%08lX refusal=0x%08lX", preparedIndex,
          preparedEntityMeshes.size(), prepared.cacheKey.c_str(),
          static_cast<unsigned long>(renderer.lastError()),
          static_cast<unsigned long>(renderer.lastRefusal()));
        continue;
      }
      // Stage two of the paint path: decode one (slot, family) at a time so only
      // one RGBA buffer is alive, then hand it to the renderer keyed by the pair.
      std::size_t preparedPainted = 0;
      for (const auto& painted : prepared.paintedSlots) {
        const auto preFirst = parallelModelVtfs.find(painted.vtfPath);
        if (preFirst == parallelModelVtfs.end() || !preFirst->second.hasPixels()) {
          traceFmt("gpu: model %zu/%zu slot=%u family=%u decode-failed %.1fms %s", preparedIndex,
            preparedEntityMeshes.size(), painted.materialSlot, painted.skinFamily,
            traceNowMs() - modelBeginMs, painted.vtfPath.c_str());
          continue;
        }
        const UINT preparedWidth = preFirst->second.width;
        const UINT preparedHeight = preFirst->second.height;
        const auto& preparedRgba = preFirst->second.rgba;
        const tf2::native::VtfCompressedImage* preparedCompressedPtr =
          preFirst->second.compressed.empty() ? nullptr : &preFirst->second.compressed;
        const std::vector<std::uint8_t>* secondRgbaPtr = nullptr;
        const tf2::native::VtfCompressedImage* secondCompressedPtr = nullptr;
        UINT secondWidth = 0, secondHeight = 0;
        static const std::vector<std::uint8_t> kEmptyRgba;
        if (!painted.secondVtfPath.empty()) {
          const auto preSecond = parallelModelVtfs.find(painted.secondVtfPath);
          if (preSecond == parallelModelVtfs.end() || !preSecond->second.hasPixels()) {
            traceFmt("gpu: map-model second-texture-refused path=%s material=%s texture=%s",
              prepared.path.c_str(), painted.vmtPath.c_str(), painted.secondVtfPath.c_str());
            continue;
          }
          secondRgbaPtr = &preSecond->second.rgba;
          if (!preSecond->second.compressed.empty()) secondCompressedPtr = &preSecond->second.compressed;
          secondWidth = preSecond->second.width;
          secondHeight = preSecond->second.height;
        }
        const auto& secondRgba = secondRgbaPtr ? *secondRgbaPtr : kEmptyRgba;
        if (renderer.uploadEntityModelTexture(prepared.cacheKey, painted.materialSlot, painted.skinFamily,
              preparedRgba, preparedWidth, preparedHeight, painted.materialFlags,
              secondRgba, secondWidth, secondHeight,
              painted.proxy, nullptr, nullptr, preparedCompressedPtr, secondCompressedPtr)) {
          ++preparedPainted;
          if (prepared.path.rfind("models/effects/cappoint", 0) == 0) {
            traceFmt("map: material-upload path=%s slot=%u family=%u flags=%u secondBytes=%zu",
              prepared.path.c_str(), painted.materialSlot, painted.skinFamily,
              painted.materialFlags, secondRgba.size());
          }
        }
      }
      if (preparedPainted > 0) {
        ++entityMaterialUploadedModels;
        entityMaterialUploadFlags[preparedIndex] = 1;
      }
      entityPaintedSlotCount += preparedPainted;
      traceFmt("gpu: model %zu/%zu slots=%zu painted=%zu %.1fms", preparedIndex,
        preparedEntityMeshes.size(), prepared.paintedSlots.size(), preparedPainted,
        traceNowMs() - modelBeginMs);
    }
    traceFmt("gpu: models done %zu uploaded=%zu", preparedEntityMeshes.size(),
      entityMaterialUploadedModels);
    std::size_t staticPropMeshesUploaded = 0;
    std::size_t staticPropMeshesRejected = 0;
    std::unordered_map<std::string, tf2::native::Texture2D> staticPropTextures;
    std::size_t staticPropTextureReuses = 0;
    std::size_t sourcePropPixels = 0;
    std::size_t decodedPropPixels = 0;
    for (const auto& prepared : staticPropMeshes) {
      const auto* vertices = uploadVertices(prepared);
      if (!vertices) return false;
      if (!renderer.uploadEntityModelMesh(prepared.cacheKey, *vertices, prepared.runs,
            tf2::native::EntityMeshPriority::WorldProp, true)) {
        ++staticPropMeshesRejected;
        traceFmt("gpu: static-prop mesh-refused key=%s lastError=0x%08lX refusal=0x%08lX",
          prepared.cacheKey.c_str(), static_cast<unsigned long>(renderer.lastError()),
          static_cast<unsigned long>(renderer.lastRefusal()));
        continue;
      }
      std::size_t painted = 0;
      for (const auto& slot : prepared.paintedSlots) {
        auto& base = staticPropTextures[slot.vtfPath];
        UINT width = 0, height = 0;
        const std::vector<std::uint8_t>* rgbaPtr = nullptr;
        const tf2::native::VtfCompressedImage* compressedPtr = nullptr;
        static const std::vector<std::uint8_t> kEmptyPropRgba;
        if (!base.view()) {
          const auto preIt = parallelModelVtfs.find(slot.vtfPath);
          if (preIt == parallelModelVtfs.end() || !preIt->second.hasPixels()) continue;
          width = preIt->second.width;
          height = preIt->second.height;
          sourcePropPixels += preIt->second.sourcePixels;
          decodedPropPixels += preIt->second.decodedPixels;
          rgbaPtr = &preIt->second.rgba;
          if (!preIt->second.compressed.empty()) compressedPtr = &preIt->second.compressed;
        } else {
          ++staticPropTextureReuses;
        }
        tf2::native::Texture2D* second = nullptr;
        const std::vector<std::uint8_t>* secondRgbaPtr = nullptr;
        const tf2::native::VtfCompressedImage* secondCompressedPtr = nullptr;
        UINT secondWidth = 0, secondHeight = 0;
        if (!slot.secondVtfPath.empty()) {
          second = &staticPropTextures[slot.secondVtfPath];
          if (!second->view()) {
            const auto preSecond = parallelModelVtfs.find(slot.secondVtfPath);
            if (preSecond == parallelModelVtfs.end() || !preSecond->second.hasPixels()) {
              traceFmt("gpu: map-model second-texture-refused path=%s material=%s texture=%s",
                prepared.path.c_str(), slot.vmtPath.c_str(), slot.secondVtfPath.c_str());
              continue;
            }
            secondWidth = preSecond->second.width;
            secondHeight = preSecond->second.height;
            sourcePropPixels += preSecond->second.sourcePixels;
            decodedPropPixels += preSecond->second.decodedPixels;
            secondRgbaPtr = &preSecond->second.rgba;
            if (!preSecond->second.compressed.empty()) secondCompressedPtr = &preSecond->second.compressed;
          } else {
            ++staticPropTextureReuses;
          }
        }
        if (renderer.uploadEntityModelTexture(prepared.cacheKey, slot.materialSlot,
              slot.skinFamily, rgbaPtr ? *rgbaPtr : kEmptyPropRgba, width, height,
              slot.materialFlags, secondRgbaPtr ? *secondRgbaPtr : kEmptyPropRgba,
              secondWidth, secondHeight, slot.proxy, &base, second,
              compressedPtr, secondCompressedPtr)) ++painted;
      }
      if (painted > 0) ++staticPropMeshesUploaded;
    }
    parallelModelVtfs.clear();
    traceFmt("gpu: static-prop textures assets=%zu reuses=%zu",
      staticPropTextures.size(), staticPropTextureReuses);
    staticPropTextures.clear();
    if (lowMemoryProps) {
      traceFmt("gpu: static-prop mip sourcePixels=%zu decodedPixels=%zu", sourcePropPixels, decodedPropPixels);
    }
    traceFmt("gpu: static-prop meshes prepared=%zu uploaded=%zu rejected=%zu paintedModels=%zu paintedSlots=%zu",
      staticPropMeshes.size(), staticPropMeshesUploaded, staticPropMeshesRejected,
      g_staticPropPaintedModels, g_staticPropPaintedSlots);
    // THE OVERLAY'S OWN MESHES GO IN AFTER the world pass's, and the keys that
    // actually landed are the only ones the builder is told about: a key whose
    // upload was refused would be submitted, counted, and drawn from nothing --
    // "the list is right and the frame is empty", which is mutation m8's defect
    // arriving by a different road.
    g_overlayBindMeshes.clear();
    std::size_t overlayMeshesUploaded = 0;
    std::size_t overlayMeshesRejected = 0;
    for (const auto& prepared : overlayBindMeshes) {
      const auto* loadedVertices = uploadVertices(prepared);
      if (!loadedVertices) return false;
      const auto& vertices = *loadedVertices;
      if (!renderer.uploadEntityModelMesh(prepared.cacheKey, vertices, prepared.runs,
            prepared.priority)) {
        ++overlayMeshesRejected;
        traceFmt("gpu: overlay mesh refused key=%s lastError=0x%08lX refusal=0x%08lX",
          prepared.cacheKey.c_str(), static_cast<unsigned long>(renderer.lastError()),
          static_cast<unsigned long>(renderer.lastRefusal()));
        continue;
      }
      // The body is black and the textures are not. Separate the two halves of
      // that sentence: the mesh's own texcoords (a NaN or a wild value samples a
      // texel nobody authored) and the texel at the mesh's first vertex. Both
      // readings are CPU-side and name the same uv the shader will interpolate.
      float overlayUvMin[2] = {1.0e30f, 1.0e30f};
      float overlayUvMax[2] = {-1.0e30f, -1.0e30f};
      std::size_t overlayUvNonFinite = 0;
      for (const auto& overlayVertex : vertices) {
        for (int overlayAxis = 0; overlayAxis < 2; ++overlayAxis) {
          const float overlayUv = overlayVertex.texcoord[overlayAxis];
          if (!std::isfinite(overlayUv)) { ++overlayUvNonFinite; continue; }
          overlayUvMin[overlayAxis] = std::min(overlayUvMin[overlayAxis], overlayUv);
          overlayUvMax[overlayAxis] = std::max(overlayUvMax[overlayAxis], overlayUv);
        }
      }
      traceFmt("gpu: overlay uv key=%s verts=%zu uvMin=%.4f,%.4f uvMax=%.4f,%.4f nonFinite=%zu",
        prepared.cacheKey.c_str(), vertices.size(),
        overlayUvMin[0], overlayUvMin[1], overlayUvMax[0], overlayUvMax[1], overlayUvNonFinite);
      // Same two-stage paint the world pass uses: decode one (slot, family) at a
      // time and hand it over keyed by the pair. A mesh whose ranges carry no
      // texture view is skipped by the entity draw pass, so an upload without
      // this is a body that is accepted, counted and never rasterised.
      for (const auto& painted : prepared.paintedSlots) {
        const auto overlayIt = parallelOverlayVtfs.find(painted.vtfPath);
        if (overlayIt == parallelOverlayVtfs.end() || overlayIt->second.rgba.empty()) {
          traceFmt("gpu: overlay texture decode-failed key=%s slot=%u family=%u %s",
            prepared.cacheKey.c_str(), painted.materialSlot, painted.skinFamily, painted.vtfPath.c_str());
          continue;
        }
        const auto& overlayRgba = overlayIt->second.rgba;
        double overlayR = 0.0, overlayG = 0.0, overlayB = 0.0, overlayA = 0.0;
        std::size_t overlaySamples = 0;
        for (std::size_t sampleIndex = 0; sampleIndex + 3 < overlayRgba.size(); sampleIndex += 4 * 4093) {
          overlayR += overlayRgba[sampleIndex + 0];
          overlayG += overlayRgba[sampleIndex + 1];
          overlayB += overlayRgba[sampleIndex + 2];
          overlayA += overlayRgba[sampleIndex + 3];
          ++overlaySamples;
        }
        const double overlayScale = overlaySamples > 0 ? 1.0 / static_cast<double>(overlaySamples) : 0.0;
        float overlayTexel[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        const UINT overlayTexWidth = overlayIt->second.width;
        const UINT overlayTexHeight = overlayIt->second.height;
        if (!vertices.empty() && overlayTexWidth > 0 && overlayTexHeight > 0) {
          const float overlaySampleU = vertices.front().texcoord[0];
          const float overlaySampleV = vertices.front().texcoord[1];
          if (std::isfinite(overlaySampleU) && std::isfinite(overlaySampleV)) {
            long overlayPx = static_cast<long>(std::floor(
              (overlaySampleU - std::floor(overlaySampleU)) * static_cast<float>(overlayTexWidth)));
            long overlayPy = static_cast<long>(std::floor(
              (overlaySampleV - std::floor(overlaySampleV)) * static_cast<float>(overlayTexHeight)));
            if (overlayPx < 0) overlayPx = 0;
            if (overlayPy < 0) overlayPy = 0;
            if (overlayPx >= static_cast<long>(overlayTexWidth)) overlayPx = static_cast<long>(overlayTexWidth) - 1;
            if (overlayPy >= static_cast<long>(overlayTexHeight)) overlayPy = static_cast<long>(overlayTexHeight) - 1;
            const std::size_t overlayTexelIndex =
              (static_cast<std::size_t>(overlayPy) * overlayTexWidth + static_cast<std::size_t>(overlayPx)) * 4;
            if (overlayTexelIndex + 3 < overlayRgba.size()) {
              overlayTexel[0] = static_cast<float>(overlayRgba[overlayTexelIndex + 0]);
              overlayTexel[1] = static_cast<float>(overlayRgba[overlayTexelIndex + 1]);
              overlayTexel[2] = static_cast<float>(overlayRgba[overlayTexelIndex + 2]);
              overlayTexel[3] = static_cast<float>(overlayRgba[overlayTexelIndex + 3]);
            }
          }
        }
        const bool overlayUploaded = renderer.uploadEntityModelTexture(prepared.cacheKey, painted.materialSlot, painted.skinFamily,
              overlayRgba, overlayTexWidth, overlayTexHeight,
              0, {}, 0, 0, painted.proxy);
        traceFmt("gpu: overlay texture key=%s slot=%u family=%u size=%ux%u uploaded=%d meanRGBA=%.1f,%.1f,%.1f,%.1f samples=%zu vtf=%s",
          prepared.cacheKey.c_str(), painted.materialSlot, painted.skinFamily,
          overlayTexWidth, overlayTexHeight, overlayUploaded ? 1 : 0,
          overlayR * overlayScale, overlayG * overlayScale, overlayB * overlayScale, overlayA * overlayScale,
          overlaySamples, painted.vtfPath.c_str());
        traceFmt("gpu: overlay texel key=%s slot=%u family=%u uv=%.4f,%.4f rgba=%.0f,%.0f,%.0f,%.0f",
          prepared.cacheKey.c_str(), painted.materialSlot, painted.skinFamily,
          vertices.empty() ? 0.0f : vertices.front().texcoord[0],
          vertices.empty() ? 0.0f : vertices.front().texcoord[1],
          overlayTexel[0], overlayTexel[1], overlayTexel[2], overlayTexel[3]);

        // A sheet that is healthy on AVERAGE can still be black everywhere this
        // mesh actually points, and a mesh-level scan cannot see that: the same
        // vertex list paired with the wrong slot's sheet is a different picture
        // than the run that will actually be drawn. So scan PER RUN -- the run's
        // own vertex window against the run's own material slot -- and publish
        // the coverage and black fraction for each. A body whose runs all read
        // near-1.0 black while every sheet mean is healthy is a slot/uv pairing
        // defect; a body whose runs read near-0 black while the frame is black is
        // a GPU bind defect. The two have opposite fixes.
        {
          std::size_t slotRunVertices = 0;
          std::size_t slotRunBlack = 0;
          std::size_t slotRunCount = 0;
          for (const auto& overlayRun : prepared.runs) {
            if (overlayRun.materialSlot != painted.materialSlot) continue;
            ++slotRunCount;
            const std::size_t runEnd = std::min<std::size_t>(
              static_cast<std::size_t>(overlayRun.vertexStart) + overlayRun.vertexCount,
              vertices.size());
            const std::size_t runBegin = std::min<std::size_t>(overlayRun.vertexStart, runEnd);
            const std::size_t runSpan = runEnd - runBegin;
            const std::size_t runStride = runSpan > 512 ? runSpan / 512 : 1;
            for (std::size_t runIndex = runBegin; runIndex < runEnd; runIndex += runStride) {
              const float runU = vertices[runIndex].texcoord[0];
              const float runV = vertices[runIndex].texcoord[1];
              if (!std::isfinite(runU) || !std::isfinite(runV)) continue;
              long runPx = static_cast<long>(std::floor((runU - std::floor(runU)) * static_cast<float>(overlayTexWidth)));
              long runPy = static_cast<long>(std::floor((runV - std::floor(runV)) * static_cast<float>(overlayTexHeight)));
              if (runPx < 0) runPx = 0;
              if (runPy < 0) runPy = 0;
              if (runPx >= static_cast<long>(overlayTexWidth)) runPx = static_cast<long>(overlayTexWidth) - 1;
              if (runPy >= static_cast<long>(overlayTexHeight)) runPy = static_cast<long>(overlayTexHeight) - 1;
              const std::size_t runTexel = (static_cast<std::size_t>(runPy) * overlayTexWidth + static_cast<std::size_t>(runPx)) * 4;
              if (runTexel + 3 >= overlayRgba.size()) continue;
              ++slotRunVertices;
              if (overlayRgba[runTexel + 0] <= 8 && overlayRgba[runTexel + 1] <= 8 && overlayRgba[runTexel + 2] <= 8) {
                ++slotRunBlack;
              }
            }
          }
          const double slotBlackPct = slotRunVertices > 0
            ? (100.0 * static_cast<double>(slotRunBlack) / static_cast<double>(slotRunVertices)) : 0.0;
          traceFmt("gpu: overlay runscan key=%s slot=%u family=%u runs=%zu verts=%zu black=%zu blackPct=%.1f meshVerts=%zu",
            prepared.cacheKey.c_str(), painted.materialSlot, painted.skinFamily,
            slotRunCount, slotRunVertices, slotRunBlack, slotBlackPct, vertices.size());
        }
        if (!overlayUploaded) {
          traceFmt("gpu: overlay texture refused key=%s slot=%u family=%u lastError=0x%08lX",
            prepared.cacheKey.c_str(), painted.materialSlot, painted.skinFamily,
            static_cast<unsigned long>(renderer.lastError()));
        }
      }
      g_overlayBindMeshes.push_back(prepared.cacheKey);
      ++overlayMeshesUploaded;
    }
    // accepted/rejected as a PAIR, because the upload cap is a decision with a
    // cost and the pair is what makes "raise the cap" observable instead of
    // assumed: at cap 64 this recording refuses five of the nine class models
    // (the world pass has already taken 59 of the 64 slots), and a refused key is
    // submitted, counted and drawn from nothing.
    traceFmt("gpu: overlay meshes prepared=%zu uploaded=%zu rejected=%zu painted=%zu paintedSlots=%zu%s",
      overlayBindMeshes.size(), overlayMeshesUploaded, overlayMeshesRejected,
      g_overlayPaintedModels, g_overlayPaintedSlots,
      overlayMeshesUploaded == 0 ? " (NONE -- the outline has no mesh source and will submit nothing)" : "");
    // T85 P0: LAYER B'S LEDGER. The mesh table is a bounded cache shared by the
    // world pass, the overlay and the attach; this line is the whole story of
    // what it holds and what keeping it bounded cost. residentByPriority names
    // WHO owns the 96 slots, which is the reading that makes "the table was full
    // of things nobody needed" impossible to hide: before this change the three
    // held weapons were refused by a table whose contents were never published.
    traceFmt("budget: meshTable capacity=%zu resident=%zu evictions=%zu capacityRefusals=%zu reuploads=%zu"
      " residentByPriority=player:%zu,weapon:%zu,overlay:%zu,prop:%zu,firstPersonOnly:%zu",
      renderer.entityModelMeshCapacity(), renderer.entityModelMeshCount(),
      renderer.entityModelMeshEvictions(), renderer.entityModelMeshCapacityRefusals(),
      renderer.entityModelMeshReuploads(),
      renderer.entityModelMeshResident(tf2::native::EntityMeshPriority::PlayerBody),
      renderer.entityModelMeshResident(tf2::native::EntityMeshPriority::HeldWeapon),
      renderer.entityModelMeshResident(tf2::native::EntityMeshPriority::Overlay),
      renderer.entityModelMeshResident(tf2::native::EntityMeshPriority::WorldProp),
      renderer.entityModelMeshResident(tf2::native::EntityMeshPriority::Deferred));
    traceFmt("gpu: reload-stage stage=models lastError=0x%08lX", static_cast<unsigned long>(renderer.lastError()));
    bool uploadedBones = true;
    modelSkinSource = "none";
    modelSkinReason.clear();
    modelSkinBones = 0;
    modelSkinUploaded = 0;
    if (modelReady && !modelMetadata.bones.empty()) {
      const std::size_t bindBoneCount = modelMetadata.bones.size();
      modelSkinBones = bindBoneCount;
      // The single-model path is a *different* contract from the entity path:
      // it uploads one skeleton into b1, so it can and must turn the skinning
      // branch on explicitly. Two inputs, two poses:
      //   no --model-sequence -> identity skin matrices. Every vertex lands
      //     where the bind pose put it, but the branch really runs.
      //   --model-sequence N  -> skin[i] = animatedWorld[i] * poseToBone[i],
      //     the same product contract the entity instances use.
      // The previous code uploaded poseToBone here with skinning off. That is
      // wrong in both directions: poseToBone is an *inverse* bind matrix, so
      // enabling the branch with it would drag a static model into bone-local
      // space, and leaving the branch off meant this path could not skin at all.
      const auto identityMatrices = [&]() {
        std::vector<std::array<float, 16>> identity;
        identity.reserve(bindBoneCount);
        for (std::size_t i = 0; i < bindBoneCount; ++i) {
          std::array<float, 16> matrix{};
          matrix[0] = 1.0f; matrix[5] = 1.0f; matrix[10] = 1.0f; matrix[15] = 1.0f;
          identity.push_back(matrix);
        }
        return identity;
      };
      std::vector<std::array<float, 16>> boneMatrices;
      if (modelSequence < 0) {
        boneMatrices = identityMatrices();
        modelSkinSource = "identity";
        modelSkinReason = "no --model-sequence";
      } else {
        tf2::native::AnimationInputStatus skinStatus = tf2::native::AnimationInputStatus::ModelMissing;
        std::string skinReason;
        const auto* binding = animationBindings.resolve(
          normalizedModelPath(commandModel.string(), assets.tfDirectory), skinStatus, skinReason);
        tf2::native::AnimationSampleRequest request;
        request.sequence = modelSequence;
        request.tick = static_cast<std::int32_t>(modelTick);
        request.tickRate = 30.0f;
        const auto sampled = binding != nullptr
          ? tf2::native::buildAnimationSkinMatrices(binding, request)
          : tf2::native::AnimationSampleResult{};
        // The matrices are indexed by the render skeleton's bone order, which is
        // the same order the vertex bone indices use. A count that does not
        // match the model's own bone count would silently mis-index every
        // vertex, so it is refused rather than uploaded.
        if (binding != nullptr && !sampled.bindPose && !sampled.skinMatrices.empty()
            && sampled.skinMatrices.size() == bindBoneCount) {
          boneMatrices = sampled.skinMatrices;
          modelSkinSource = "animated";
          modelSkinFrame = sampled.frame;
          modelSkinFrameCount = sampled.frameCount;
          modelSkinReason = sampled.sequenceLabel;
        } else {
          boneMatrices = identityMatrices();
          modelSkinSource = "identity";
          modelSkinReason = binding != nullptr ? sampled.reason : skinReason;
          if (binding != nullptr && !sampled.skinMatrices.empty()
              && sampled.skinMatrices.size() != bindBoneCount) {
            modelSkinReason = "skin bone count does not match the model skeleton";
          }
        }
      }
      const bool matricesUsable = boneMatrices.size() == bindBoneCount
        && boneMatrices.size() <= tf2::native::kMaxSkinningBones;
      uploadedBones = matricesUsable
        && renderer.uploadBoneMatrices(boneMatrices, modelSkinningEnabled);
      if (uploadedBones) modelSkinUploaded = boneMatrices.size();
      traceFmt("gpu: model skin source=%s bones=%zu uploaded=%zu skinning=%d seq=%d frame=%d/%d reason=%s",
        modelSkinSource.c_str(), modelSkinBones, modelSkinUploaded,
        modelSkinningEnabled ? 1 : 0, modelSequence, modelSkinFrame, modelSkinFrameCount,
        modelSkinReason.c_str());
    }
    // First-person ViewModel. Uploaded here so a device reset re-uploads it with
    // everything else. It is deliberately *not* folded into the return value: the
    // plan says a missing or damaged ViewModel disables the ViewModel pass, not
    // the run, and `drawn=false` plus a reason is how that is reported.
    viewModelMeshUploaded = false;
    // Both the buffer and the record of what is in it are invalidated here: a
    // reset frees the buffer, and the scene update re-uploads whichever model it
    // then decides to draw.
    viewModelMeshBufferPath.clear();
    viewModelMeshBufferBody = 0u;
    viewModelOffhandPath.clear();
    viewModelOffhandUploaded = false;
    viewModelWeaponAttachPath.clear();
    viewModelWeaponAttachUploaded = false;
    viewModelAnimTransition = {};
    // The weapon body's slot is freed by the same reset and re-uploaded the same
    // way -- it is a separate buffer, so it needs its own record of what was in
    // it; leaving this one behind would let a post-reset scene update skip the
    // re-upload and draw an empty slot as if it were the body.
    viewModelWeaponMeshBufferPath.clear();
    if (viewModelRequested) {
      tf2::native::ViewModelDrawState& viewModelState = viewModelBaseState;
      viewModelState = viewModelDrawStateFor(viewModelRequest, viewModelLeftHand);
      if (viewModelRequest.status == tf2::native::ViewModelStatus::Ok
          && viewModelRequest.resources.meshReady) {
        // Through the material pass, NOT straight to uploadViewModelMesh.
        //
        // The direct upload this replaces was a real defect rather than a
        // shortcut: it put the mesh in the buffer and recorded the buffer's
        // contents, so when the scene update reached `ensureViewModelMesh` for the
        // same path the early-return fired and the material pass never ran. The
        // drawn model then had no ranges at all, and `--viewmodel-material-slot`
        // and `--viewmodel-material-missing-slot` were both silently ignored --
        // the readings said `slotOverride=-1` on a run that had been given one.
        // It went unnoticed because the shipped recording draws the *companion*,
        // whose path differs from `--viewmodel`, so the pass ran for that one.
        viewModelMeshUploaded = ensureViewModelMesh(viewModelRequest.path, viewModelRequest);
        viewModelState.enabled = viewModelMeshUploaded;
        if (!viewModelMeshUploaded) viewModelState.reason = "the viewmodel mesh did not upload";
      } else {
        viewModelState.enabled = false;
        viewModelState.reason = viewModelRequest.reason.empty()
          ? std::string("the viewmodel request produced no mesh") : viewModelRequest.reason;
      }
      // The T1 instrument, reapplied to this pass: identity skin matrices through
      // the skinning branch must leave the bind pose exactly where it was, while
      // a real pose would move it. It exists because the honest state of this
      // pass is `animationInput=missing` -- nothing drives a ViewModel's sequence
      // -- and "the branch never ran" and "the branch ran and changed nothing"
      // are the two readings that state has to be separated from. The count must
      // cover the whole skeleton: the pass refuses a short table rather than
      // skinning with one.
      if (viewModelIdentityBones && viewModelMeshUploaded && !viewModelRequest.bones.empty()) {
        // The skeleton the mesh declares and the table the pass is handed: they
        // differ only when --viewmodel-bone-limit truncates it. boneCount is the
        // skeleton's size in both cases, which is what makes the pass notice the
        // shortfall instead of skinning with whatever it was given.
        const std::size_t skeletonBones = viewModelRequest.bones.size();
        const std::size_t tableBones = viewModelBoneLimit == 0
          ? skeletonBones : std::min(viewModelBoneLimit, skeletonBones);
        std::vector<std::array<float, 16>> identity;
        identity.reserve(tableBones);
        for (std::size_t index = 0; index < tableBones; ++index) {
          std::array<float, 16> matrix{};
          matrix[0] = 1.0f; matrix[5] = 1.0f; matrix[10] = 1.0f; matrix[15] = 1.0f;
          identity.push_back(matrix);
        }
        const bool bonesUploaded = renderer.uploadViewModelBones(identity);
        viewModelState.skinningEnabled = bonesUploaded;
        viewModelState.boneCount = bonesUploaded
          ? static_cast<std::uint32_t>(skeletonBones) : 0u;
        if (!bonesUploaded) viewModelState.reason = "the identity bone table did not upload";
      }
      renderer.setViewModelState(viewModelState);
      traceFmt("gpu: viewmodel upload mesh=%d vertices=%zu bones=%zu alignment=%s enabled=%d reason=%s",
        viewModelMeshUploaded ? 1 : 0, viewModelRequest.mesh.vertices.size(),
        viewModelRequest.bones.size(),
        viewModelState.attachmentName.empty() ? "-" : viewModelState.attachmentName.c_str(),
        viewModelState.enabled ? 1 : 0,
        viewModelState.reason.empty() ? "-" : viewModelState.reason.c_str());
    }
    traceCheckpoint("gpu: reload end");
    if (measureResourceMemory) {
      traceFmt("gpu: mesh staging bytes=%llu scratchBytes=%zu",
        static_cast<unsigned long long>(meshStagingFile.size()),
        stagedScratch.capacity() * sizeof(tf2::native::ModelDrawVertex));
    }
    std::vector<tf2::native::ModelDrawVertex>{}.swap(stagedScratch);
    // T12: `--world-geometry none` uploads no world on purpose, so its absence
    // is not a reload failure. Every other mode still has to produce a world
    // buffer, which is the invariant this line has always carried.
    const bool worldRequired = worldGeometry != WorldGeometryFilter::None;
    traceResourceMemory("after-gpu-upload");
    decltype(materialVtfCache){}.swap(materialVtfCache);
    decltype(assetLookupCache){}.swap(assetLookupCache);
    K32EmptyWorkingSet(GetCurrentProcess());
    traceResourceMemory("after-vtf-release");
    return uploadedTexture && (uploadedWorld || !worldRequired) && uploadedModel && uploadedBones;
  };
