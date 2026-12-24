// Modularized from main.cpp: BSP/VPK map loading, static props, overlay models, material painting
  if (assets.valid()) {
    const std::string requestedMap = demoHeader.valid ? demoHeader.mapName : "2koth_abbey";
    auto preparedMap = [&] {
      if (mapPreparation.valid() && preloadedMap == requestedMap
          && preloadedTfRoot == assets.tfDirectory) {
        try {
          auto ready = mapPreparation.get();
          traceFmt("perf: mapPrepare reused=1 workerMs=%.1f", ready.elapsedMs);
          return ready;
        } catch (const std::exception& e) {
          traceFmt("perf: mapPrepare failed reason=%s", e.what());
        }
      }
      return prepareMap(assets, requestedMap);
    }();
    traceFmt("map: lookup map=%s store=%s selected=%s bytes=%zu reason=%s",
      requestedMap.c_str(), preparedMap.store.c_str(), preparedMap.selected.empty() ? "-" : preparedMap.selected.c_str(),
      preparedMap.bytesHolder ? preparedMap.bytesHolder->size() : std::size_t{0}, preparedMap.reason.c_str());
    if (preparedMap.usedFallbackVersion) {
      g_mapUsedFallbackVersion = true;
      g_resolvedMapName = preparedMap.resolvedMapName;
      traceFmt("map: version-fallback requested=%s resolved=%s store=%s",
        requestedMap.c_str(), preparedMap.resolvedMapName.c_str(), preparedMap.store.c_str());
      tf2::native::main_internal::hudSetNearbyMapVersionNotice(
        requestedMap, preparedMap.resolvedMapName);
    } else {
      g_mapUsedFallbackVersion = false;
      g_resolvedMapName = preparedMap.resolvedMapName.empty() ? requestedMap : preparedMap.resolvedMapName;
      tf2::native::main_internal::hudSetNearbyMapVersionNotice("", "");
    }
    if (demoHeader.valid && preparedMap.missing) {
      traceFmt("map: playback blocked map=%s reason=missing-bsp", requestedMap.c_str());
      if (interactivePlayback) {
        std::wstring mapName;
        tf2::native::utf8ToWide(requestedMap, mapName);
        const std::wstring message = tf2::native::uiText(tf2::native::UiTextId::MapUnavailable) + mapName;
        MessageBoxW(window, message.c_str(), tf2::native::uiText(tf2::native::UiTextId::CannotOpenDemo), MB_OK | MB_ICONERROR);
      }
      return 2;
    }
    assetChain = std::move(preparedMap.chain);
    soundArchives = std::move(preparedMap.archives);
    assets.mountedArchives = soundArchives;
    refusedVpkCount = preparedMap.refused;
    auto mapPath = std::move(preparedMap.path);
    mapPakfileBytes = preparedMap.bytesHolder
      ? std::move(preparedMap.bytesHolder)
      : std::make_shared<std::vector<std::uint8_t>>();
    mapPakfileIndex = std::move(preparedMap.pakfileIndex);
    if (!mapPakfileIndex && !mapPakfileBytes->empty()) {
      mapPakfileIndex = tf2::native::BspPakfileIndex::build(*mapPakfileBytes);
    }
    assetLookupCache = std::move(preparedMap.preloadedLookups);
    predecodedPropTextures = std::move(preparedMap.predecodedPropTextures);
    predecodedPropLowMemory = preparedMap.predecodedLowMemory;
    displayMap = std::move(preparedMap.map);
    // T88: the budget as a reading, on the map-load path, so every run -- a
    // probe, a normal window, a --capture-frame -- carries it. state=within with
    // requested <= capacity is the pass; state=truncated names the first face
    // and the first brush model the capacity refused.
    traceFmt("map: geometry budget capacity=%zu requested=%zu dropped=%zu facesDropped=%zu"
      " brushFacesDropped=%zu brushModelsDropped=%zu firstFace=%d firstBrush=%s state=%s",
      displayMap.triangleCapacity, displayMap.trianglesRequested, displayMap.trianglesDropped,
      displayMap.facesDroppedByBudget, displayMap.brushFacesDroppedByBudget,
      displayMap.brushModelsDroppedByBudget, static_cast<int>(displayMap.firstDroppedFace),
      displayMap.firstDroppedBrushModel.empty() ? "-" : displayMap.firstDroppedBrushModel.c_str(),
      displayMap.trianglesDropped > 0 ? "truncated" : "within");
    if (worldHoleClassifyRequested) {
      // D-21: the one reading that says the audit parameter reached the parser.
      // Printed only on the diagnostic run, so every pinned trace is unchanged.
      traceFmt("D-21: hole-classify skippedRows=%zu (collectSkippedForAudit=1)",
        displayMap.skippedAuditTriangles.size());
    }
    // W-1 step 2 diagnostic: the reversal rule as a reading, so an A/B capture can
    // prove the flag changed the buffer instead of trusting the pixel diff.
    traceFmt("map: geometry winding keepMapWinding=%d flipDisp=%d flipped=%zu misfaced=%zu misfacedDisplaced=%zu",
      worldKeepMapWinding ? 1 : 0, worldFlipDispWinding ? 1 : 0, displayMap.windingFlippedTriangles,
      displayMap.windingMisfacedTriangles, displayMap.windingMisfacedDisplaced);
    // N14/U3a: the minimap's basemap, sampled ONCE here, where the parsed map still
    // lives locally.
    //
    // Why the geometry has to cross the boundary as data: displayMap is a local of
    // this function and main_hud.cpp has no path to it, the same reason the camera
    // pose is pushed rather than read. Only triangles go over -- not the BspMap, not
    // the material strings, not the plane table -- because whether a face is floor at
    // all is decided here, where the plane table and the material names are.
    //
    // The floor test is the one the offline oracle states (tools/n14-oracle/
    // bsp_oracle.py: 'upward-facing (nz > 0.7), non-tool, non-sky'), and every part of
    // it is load-bearing: a tools/ face is a clip brush that is invisible in game, a
    // skybox face is the 256x-scaled cage overhead (N14 4.1: pl_upward's outer block is
    // exactly 16^2 times the playable area), and a downward face is a ceiling. Drawing
    // any of the three would put a floor where a player cannot stand.
    if (hudMinimapCli || g_d2dShellMode) {
      std::vector<tf2::native::MinimapFloorTriangle> floorTriangles;
      std::size_t floorRejectedSide = 0;
      std::size_t floorRejectedTool = 0;
      std::size_t floorRejectedSky = 0;
      std::size_t floorRejectedPlane = 0;
      // U3a window 2: a census of the whole triangle table before any floor test.
      // The floor counters below cannot say whether the materials the filter looks
      // for exist at all -- a test that rejects nothing is indistinguishable from a
      // test that matches nothing. These counts are taken on every triangle, so
      // "the exclusion had no target on this map" is a reading and not a guess.
      std::vector<std::string> floorTripletKeys;
      std::size_t censusTriangles = 0;
      std::size_t censusToolRaw = 0;
      std::size_t censusToolLower = 0;
      std::size_t censusSkyRaw = 0;
      std::size_t censusSkyLower = 0;
      const auto materialLowered = [](const std::string& text) {
        std::string lowered = text;
        for (char& ch : lowered) {
          ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
        return lowered;
      };
      for (const tf2::native::BspTriangle& triangle : displayMap.triangles) {
        ++censusTriangles;
        if (triangle.material.rfind("tools/", 0) == 0) ++censusToolRaw;
        const std::string loweredMaterial = materialLowered(triangle.material);
        if (loweredMaterial.rfind("tools/", 0) == 0) ++censusToolLower;
        if (triangle.material.find("skybox") != std::string::npos) ++censusSkyRaw;
        if (loweredMaterial.find("skybox") != std::string::npos) ++censusSkyLower;
        if (triangle.planeIndex < 0
            || static_cast<std::size_t>(triangle.planeIndex) >= displayMap.planes.size()) {
          ++floorRejectedPlane;
          continue;
        }
        const tf2::native::BspPlane& plane =
          displayMap.planes[static_cast<std::size_t>(triangle.planeIndex)];
        // A face's stored plane can point the other way; the side flag is which way
        // this face actually looks (the same idiom native/tools/world_geometry_probe.cpp
        // uses). Without the sign the test passes for ceilings as happily as floors.
        const float sideSign = triangle.planeSide == 0 ? 1.0f : -1.0f;
        if (sideSign * plane.normal[2] <= 0.7f) {
          ++floorRejectedSide;
          continue;
        }
        // U3a window 2: the BSP stores texture names uppercase (METAL/...,
        // TOOLS/TOOLSSKYBOX), so a case-sensitive prefix test could never match and
        // the exclusion was dead on every real map -- which is what
        // rejectedTool=0 / rejectedSky=0 were saying. Fold for the comparison and
        // leave the stored name untouched: the renderer resolves material paths
        // from it. Measured targets on the two reference maps: 389 and 86
        // reachable faces carry a tool/editor/skybox name.
        if (loweredMaterial.rfind("tools/", 0) == 0
            || loweredMaterial.rfind("editor/", 0) == 0) {
          ++floorRejectedTool;
          continue;
        }
        if (loweredMaterial.find("skybox") != std::string::npos) {
          ++floorRejectedSky;
          continue;
        }
        // U3a window 2: the identity triple, taken where the triangle still knows
        // its own plane. Compared against the dface header offline, this says
        // whether a triangle's plane pair is its face's, which is the one thing a
        // face count alone cannot show.
        floorTripletKeys.push_back(std::to_string(triangle.faceIndex) + ":"
          + std::to_string(triangle.planeIndex) + ":"
          + std::to_string(static_cast<int>(triangle.planeSide)));
        tf2::native::MinimapFloorTriangle entry;
        entry.ax = triangle.a.x; entry.ay = triangle.a.y; entry.az = triangle.a.z;
        entry.bx = triangle.b.x; entry.by = triangle.b.y; entry.bz = triangle.b.z;
        entry.cx = triangle.c.x; entry.cy = triangle.c.y; entry.cz = triangle.c.z;
        // The surface this triangle belongs to (dface_t index). The HUD judges a
        // face's area and height, not a triangle's -- a displacement face carries
        // 32..512 triangles and up to 1024 u of height, so per-triangle tests would
        // both drop real floor and shred one slope across several z bands. See the
        // comment on MinimapFloorFace in native/include/minimap_linework.h.
        entry.face = triangle.faceIndex;
        floorTriangles.push_back(entry);
      }
      // The counters are printed before the handover, so a basemap that comes out
      // empty can be attributed to the map or to the test without a second run.
      std::size_t floorFaces = 0;
      {
        std::vector<std::int32_t> seen;
        seen.reserve(floorTriangles.size());
        for (const tf2::native::MinimapFloorTriangle& entry : floorTriangles) {
          seen.push_back(entry.face);
        }
        std::sort(seen.begin(), seen.end());
        seen.erase(std::unique(seen.begin(), seen.end()), seen.end());
        floorFaces = seen.size();
      }
      // U3a window 2: the identity reading. A face count below the map's dface
      // count cannot by itself say whether those ids ARE dface ids -- a count over
      // a foreign id space looks the same. These fields make the difference
      // readable against the BSP's own numbers (pl_upward_f12 15155 dface,
      // cp_sunshine 20449), and against displayMap.faceCount which the parser set
      // from the same lump this map was loaded from.
      std::size_t floorIdsOutOfRange = 0;
      std::size_t floorIdsNegative = 0;
      std::int32_t floorIdMin = -1;
      std::int32_t floorIdMax = -1;
      std::size_t floorTriPerFaceMax = 0;
      std::string floorFirstIds;
      {
        std::vector<std::int32_t> ids;
        ids.reserve(floorTriangles.size());
        for (const tf2::native::MinimapFloorTriangle& entry : floorTriangles) {
          ids.push_back(entry.face);
        }
        std::sort(ids.begin(), ids.end());
        if (!ids.empty()) {
          floorIdMin = ids.front();
          floorIdMax = ids.back();
        }
        for (std::size_t index = 0; index < ids.size();) {
          std::size_t end = index;
          while (end < ids.size() && ids[end] == ids[index]) ++end;
          floorTriPerFaceMax = std::max(floorTriPerFaceMax, end - index);
          index = end;
        }
        for (const auto id : ids) {
          if (id < 0) { ++floorIdsNegative; continue; }
          if (static_cast<std::size_t>(id) >= displayMap.faceCount) ++floorIdsOutOfRange;
        }
        std::int32_t last = 0;
        bool haveLast = false;
        std::size_t written = 0;
        for (const auto id : ids) {
          if (haveLast && id == last) continue;
          last = id;
          haveLast = true;
          if (written >= 8) break;
          if (!floorFirstIds.empty()) floorFirstIds += ',';
          floorFirstIds += std::to_string(id);
          ++written;
        }
      }
      traceFmt("minimap: floor triangles=%zu of %zu faces=%zu rejectedPlane=%zu"
        " rejectedSide=%zu rejectedTool=%zu rejectedSky=%zu",
        floorTriangles.size(), displayMap.triangles.size(), floorFaces, floorRejectedPlane,
        floorRejectedSide, floorRejectedTool, floorRejectedSky);
      traceFmt("minimap: floor identity faces=%zu idsOutOfRange=%zu idsNegative=%zu"
        " idMin=%d idMax=%d triPerFaceMax=%zu firstIds=%s mapFaces=%zu worldFaces=%zu"
        " brushFaces=%zu planes=%zu triangles=%zu",
        floorFaces, floorIdsOutOfRange, floorIdsNegative, static_cast<int>(floorIdMin),
        static_cast<int>(floorIdMax), floorTriPerFaceMax, floorFirstIds.c_str(),
        displayMap.faceCount, displayMap.worldFaceCount, displayMap.brushFaceCount,
        displayMap.planes.size(), displayMap.triangleCount);
      {
        std::sort(floorTripletKeys.begin(), floorTripletKeys.end());
        floorTripletKeys.erase(std::unique(floorTripletKeys.begin(), floorTripletKeys.end()),
          floorTripletKeys.end());
        std::string joined;
        for (const std::string& key : floorTripletKeys) {
          if (!joined.empty()) joined += ';';
          joined += key;
        }
        traceFmt("minimap: floor triplets count=%zu list=%s", floorTripletKeys.size(),
          joined.c_str());
      }
      traceFmt("minimap: floor materials allTriangles=%zu toolRaw=%zu toolLower=%zu"
        " skyRaw=%zu skyLower=%zu",
        censusTriangles, censusToolRaw, censusToolLower, censusSkyRaw, censusSkyLower);
      tf2::native::minimapHudSetFloorGeometry(std::move(floorTriangles));
    }
    {
      tf2::native::BasemapBounds autoBounds;
      int autoW = 0;
      int autoH = 0;
      std::vector<std::uint8_t> autoRgba;
      if (tf2::native::main_internal::buildBspAutoBasemapRaster(
            displayMap, &tf2::native::minimapHudFloorGeometryRef(),
            autoBounds, autoW, autoH, autoRgba)) {
        tf2::native::basemapSetBspFallback(
          requestedMap, autoBounds, autoW, autoH, std::move(autoRgba));
      }
    }
    // T24: the bytes now live in an owner that survives this block, because the
    // pakfile reader below is called from outside it. `mapBytesView` is the
    // local name for the same bytes.
    const auto& mapBytesView = *mapPakfileBytes;
    // F1 (owner ruling 2026-11-30): build the chase camera's collision world
    // once from these same BSP bytes. A parse refusal is reported and leaves the
    // world empty, so the sweep honestly reads traced=0 instead of a clear path.
    if (!g_chaseCollisionReady) {
      if (preparedMap.collisionReady) {
        g_chaseCollisionWorld = std::move(preparedMap.collisionWorld);
        g_chaseCollisionReady = true;
        traceFmt("chase: collision world ready brushes=%zu blocking=%u nodes=%zu boxes=%zu",
          g_chaseCollisionWorld.brushes.size(), g_chaseCollisionWorld.blockingBrushes,
          g_chaseCollisionWorld.nodes.size(), g_chaseCollisionWorld.boxes.size());
      } else {
        std::string chaseCollisionReason = preparedMap.collisionReason;
        if (chaseCollisionReason.empty()
            && !tf2::native::loadCollisionWorldFromBspBytes(*mapPakfileBytes,
                  g_chaseCollisionWorld, chaseCollisionReason)) {
          traceFmt("chase: collision world unavailable reason=%s",
            chaseCollisionReason.c_str());
        } else if (chaseCollisionReason.empty()) {
          g_chaseCollisionReady = true;
          traceFmt("chase: collision world ready brushes=%zu blocking=%u nodes=%zu boxes=%zu",
            g_chaseCollisionWorld.brushes.size(), g_chaseCollisionWorld.blockingBrushes,
            g_chaseCollisionWorld.nodes.size(), g_chaseCollisionWorld.boxes.size());
        } else {
          traceFmt("chase: collision world unavailable reason=%s",
            chaseCollisionReason.c_str());
        }
      }
    }
    if (mapPakfileBytes && !mapPakfileBytes->empty()) {
      const std::size_t originalSize = mapPakfileBytes->size();
      if (tf2::native::BspParser::retainRuntimeLumps(*mapPakfileBytes)) {
        mapPakfileIndex = tf2::native::BspPakfileIndex::build(*mapPakfileBytes);
        traceFmt("map: runtime BSP originalBytes=%zu retainedBytes=%zu",
          originalSize, mapPakfileBytes->size());
      }
    }
    // The map's cubemap, resolved the way the capability layer measures it: one
    // file per sample named after the sample's integer coordinates, in the tf
    // tree or the VPKs, and -- for every TF2 map -- inside the BSP's own pakfile
    // lump, which is the only store that has it. The first sample that yields six
    // faces is the one bound. One cube per map, because the world pass has one
    // env slot; which sample it came from is reported rather than assumed.
    for (const auto& sample : displayMap.cubemaps) {
      std::string cubemapPath;
      if (!tf2::native::worldCubemapVtfPath(std::filesystem::path(mapPath).stem().string(),
          sample.origin, cubemapPath)) continue;
      std::vector<std::uint8_t> cubemapBytes = readMaterialVtf(cubemapPath);
      std::string readReason;
      const bool cubemapPakOk = !cubemapBytes.empty()
        || (mapPakfileIndex && mapPakfileIndex->valid()
          ? mapPakfileIndex->readEntry(mapBytesView, cubemapPath, cubemapBytes, &readReason)
          : tf2::native::bspPakfileEntry(mapBytesView, cubemapPath, cubemapBytes, &readReason));
      if (!cubemapPakOk) {
        // The reader's own reason, not "missing": a pakfile entry stored with a
        // method this reader does not decode is not the same finding as a map
        // that has no cubemap, and the difference is the whole of this reading.
        mapCubemapReason = cubemapPath + ": " + readReason;
        continue;
      }
      if (cubemapBytes.empty()) { mapCubemapReason = "unreadable: " + cubemapPath; continue; }
      tf2::native::VtfTexture cube;
      std::string cubeError;
      if (!cube.parse(cubemapBytes, &cubeError)) { mapCubemapReason = cubemapPath + ": " + cubeError; continue; }
      std::array<std::vector<std::uint8_t>, 6> faces;
      bool complete = true;
      for (int face = 0; face < 6 && complete; ++face) {
        std::uint32_t faceWidth = 0, faceHeight = 0;
        faces[face] = cube.decodeCubeFaceRgba(cubemapBytes, face, faceWidth, faceHeight, &cubeError);
        if (faces[face].empty() || faceWidth != faceHeight
            || faceWidth != cube.header().width || faceHeight != cube.header().height) {
          mapCubemapReason = cubemapPath + ": face " + std::to_string(face) + " " + cubeError;
          complete = false;
        }
      }
      if (!complete) continue;
      mapCubemapFaces = std::move(faces);
      mapCubemapSize = cube.header().width;
      mapCubemapSource = cubemapPath;
      mapCubemapReason = "all six faces decoded";
      break;
    }
    const std::string displayVmtPath = "materials/vgui/logos/spray.vmt";
    auto displayVmt = readFile(assets.tfDirectory / L"materials/vgui/logos/spray.vmt");
    if (!displayVmt.empty()) {
      const std::string materialText(displayVmt.begin(), displayVmt.end());
      if (tf2::native::VmtParser::parse(materialText, displayMaterial)) {
        displayShader = displayMaterial.shader;
        displayBaseTexture = displayMaterial.baseTexture;
      }
    }
    const std::string displayPath = tf2::native::VmtParser::resourcePath(
      displayBaseTexture.empty() ? "vgui/logos/spray" : displayBaseTexture, ".vtf");
    auto displayVtf = readFile(assets.tfDirectory / std::filesystem::path(displayPath));
    for (const auto& archive : soundArchives) {
      indexedVpkEntries = std::max(indexedVpkEntries, archive->entryCount());
      if (displayVtf.empty()) displayVtf = archive->read(displayPath);
      if (displayVmt.empty()) displayVmt = archive->read(displayVmtPath);
    }
    if (displayVtf.empty()) displayVtf = readFile(assets.tfDirectory / L"materials/vgui/logos/spray.vtf");
    if (displayMap.valid) {
      for (const auto& triangle : displayMap.triangles) if (!triangle.material.empty()) { mapMaterialName = triangle.material; break; }
      if (!mapMaterialName.empty()) {
        const std::string mapVmtPath = tf2::native::VmtParser::resourcePath(mapMaterialName, ".vmt");
        auto mapVmt = readFile(assets.tfDirectory / std::filesystem::path(mapVmtPath));
        for (const auto& archive : soundArchives) {
          if (!mapVmt.empty()) break;
          mapVmt = archive->read(mapVmtPath);
        }
        tf2::native::VmtMaterial mapMaterial;
        if (!mapVmt.empty() && tf2::native::VmtParser::parse(std::string(mapVmt.begin(), mapVmt.end()), mapMaterial)) {
          mapBaseTexture2Declared = !mapMaterial.baseTexture2.empty();
          mapBumpMapDeclared = !mapMaterial.bumpMap.empty();
          mapMaterialParams.envMap = false;
          mapMaterialParams.waterMaterial = mapMaterial.waterShader;
          mapMaterialParams.selfIllum = mapMaterial.selfIllum;
          mapMaterialParams.bumpMapping = false;
          if (!mapMaterial.selfIllumTint.empty()) {
            std::string tint = mapMaterial.selfIllumTint;
            for (char& character : tint) {
              if (character == ',' || character == '[' || character == ']' || character == '{' || character == '}') character = ' ';
            }
            std::istringstream values(tint);
            float r = 0.0f, g = 0.0f, b = 0.0f;
            std::string trailing;
            if (values >> r >> g >> b && !(values >> trailing)
                && std::isfinite(r) && std::isfinite(g) && std::isfinite(b)) {
              mapMaterialParams.selfIllumR = std::clamp(r, 0.0f, 4.0f);
              mapMaterialParams.selfIllumG = std::clamp(g, 0.0f, 4.0f);
              mapMaterialParams.selfIllumB = std::clamp(b, 0.0f, 4.0f);
            }
          }
        }
        if (!mapVmt.empty() && mapMaterial.valid
            && (!mapMaterial.baseTexture.empty() || !mapMaterial.baseTexture2.empty())) {
          const auto& displayBase = mapMaterial.baseTexture.empty()
            ? mapMaterial.baseTexture2 : mapMaterial.baseTexture;
          mapTexturePath = tf2::native::VmtParser::resourcePath(displayBase, ".vtf");
          const auto& mapVtf = readMaterialVtf(mapTexturePath);
          tf2::native::VtfTexture mapTexture;
          if (!mapVtf.empty() && mapTexture.parse(mapVtf) && !(mapRgba = mapTexture.decodeRgba(mapVtf)).empty()) { mapWidth = mapTexture.header().width; mapHeight = mapTexture.header().height; }
        }
        const auto findMaterialTexture = [&](const std::string& materialName, std::string& path) {
          if (materialName.empty()) return false;
          path = tf2::native::VmtParser::resourcePath(materialName, ".vtf");
          return !readMaterialVtf(path).empty();
        };
        mapBaseTexture2Found = findMaterialTexture(mapMaterial.baseTexture2, mapBaseTexture2Path);
        mapBumpMapFound = findMaterialTexture(mapMaterial.bumpMap, mapBumpMapPath);
        if (!mapBumpMapPath.empty()) {
          const auto& bytes = readMaterialVtf(mapBumpMapPath);
          tf2::native::VtfTexture texture;
          if (!bytes.empty() && texture.parse(bytes) && !texture.header().isCubemap()) {
            mapBumpRgba = texture.decodeRgba(bytes);
            mapBumpWidth = texture.header().width; mapBumpHeight = texture.header().height;
            mapMaterialParams.bumpMapping = !mapBumpRgba.empty();
          }
        }
        // T24: the diagnostic bump binding. The reference frame's first material
        // (WOOD/WALL007A) declares no $bumpmap, so without this the bump branch
        // has no texture to sample and an A/B of the switch measures nothing.
        // The override binds exactly one named VTF for the whole world -- the
        // same one-slot limitation the refusal names -- and the trace says the
        // texture was forced rather than named by a material.
        if (!worldBumpTextureOverride.empty()) {
          const std::string overrideNarrow =
            std::filesystem::path(worldBumpTextureOverride).u8string();
          const std::string overridePath = tf2::native::VmtParser::resourcePath(
            overrideNarrow, ".vtf");
          const auto& bytes = readMaterialVtf(overridePath);
          tf2::native::VtfTexture texture;
          // The chain's pakfile reader is registered later in this block, so a
          // pakfile-only VTF would read as missing here. The owner is already
          // available, so ask it directly -- the same fallback the cubemap loop
          // above uses, for the same reason.
          std::vector<std::uint8_t> pakfileBytes;
          const std::vector<std::uint8_t>* textureBytes = &bytes;
          if (bytes.empty() && mapPakfileBytes
              && tf2::native::bspPakfileEntry(*mapPakfileBytes, overridePath, pakfileBytes, nullptr)) {
            textureBytes = &pakfileBytes;
          }
          if (!textureBytes->empty() && texture.parse(*textureBytes)
              && !texture.header().isCubemap()) {
            auto rgba = texture.decodeRgba(*textureBytes);
            if (!rgba.empty()) {
              mapBumpRgba = std::move(rgba);
              mapBumpWidth = texture.header().width;
              mapBumpHeight = texture.header().height;
              mapBumpMapPath = overridePath;
              mapMaterialParams.bumpMapping = true;
              mapBumpTextureForced = true;
            }
          }
          if (!mapBumpTextureForced) {
            OutputDebugStringW(L"TF2 Demo Player: --world-bump-texture did not decode; the bump branch is unavailable.\n");
          }
        }
        if (forceWorldEnv) mapMaterialParams.envMap = true;
        // LT-1 (Clean-Matte): the Cubemap reflection. 3.1's closed list names
        // "Cubemap reflection", and in this tree that is `envMap` -- the world
        // pass tests `preset == Standard && worldMaterialParams_.envMap` at
        // native_renderer_frame.cpp:865 and native_renderer_world_material.cpp:64,
        // neither of which looks at `specular`, so turning specular off cannot
        // reach it. Pressed here, AFTER the `--world-env-force` line above, so the
        // two switches have one stated order instead of an incidental one: the
        // preset wins, and the run that asked for both is told so rather than
        // given whichever line ran last.
        if (tf2::native::main_internal::g_cliLightingPresetGiven
            && tf2::native::main_internal::g_cliLightingPresetCleanMatte) {
          if (forceWorldEnv) {
            OutputDebugStringW(L"TF2 Demo Player: --world-env-force is overridden by --lighting-preset clean-matte; the environment pass stays closed.\n");
            traceFmt("gpu: lighting-preset conflict --world-env-force is overridden by --lighting-preset clean-matte; the environment pass stays closed");
          }
          mapMaterialParams.envMap = false;
        }
        if (!mapMaterial.envMap.empty()) {
          // `envMap` means the MATERIAL declares an env map, not that the 2D
          // projection of it resolved. The two were the same field while the 2D
          // path was the only one: a material whose $envmap is a cubemap VTF
          // decoded to nothing, so the declaration read as absent and the map's
          // own TextureCube -- the resource built for exactly that material --
          // was never sampled. The renderer now picks between the cube and the
          // 2D texture from what is bound; the declaration only says the pass is
          // wanted at all.
          mapMaterialParams.envMap = true;
          mapEnvMapPath = tf2::native::VmtParser::resourcePath(mapMaterial.envMap, ".vtf");
          const auto& bytes = readMaterialVtf(mapEnvMapPath);
          tf2::native::VtfTexture texture;
          if (!bytes.empty() && texture.parse(bytes) && !texture.header().isCubemap()) {
            mapEnvRgba = texture.decodeRgba(bytes);
            mapEnvWidth = texture.header().width; mapEnvHeight = texture.header().height;
          }
        }
      }
    }
    if (displayMap.valid) {
      // T10: what the texture fetch actually did. The reference frame shows
      // whole surfaces flat, and this loop is where a material leaves the
      // textured path silently -- capped, unreadable, no $basetexture, VTF
      // unreadable, or larger than the 512-texel tile. Each exit is counted, and
      // the counts are printed, so "the map drew flat" becomes a number with a
      // reason instead of a look.
      // 256 is the ceiling, not the policy: the reference frame resolves 148,
      // and 256 tiles at 512 texels is 270 MiB of layer, which is under the
      // planner's 384 MiB budget. A map past it is reported, not truncated in
      // silence.
      constexpr std::size_t kMaxWorldMaterials = 256;
      std::size_t fetchDistinct = 0, fetchCapped = 0, fetchVmtMissing = 0, fetchVmtNoBase = 0;
      // R3: two exits counted apart from "no base texture". A VMT that is present
      // but does not parse, and a Water shader that names no $basetexture on
      // purpose, used to be folded into fetchVmtNoBase -- so one number meant a
      // broken file, a missing key and a shader that never had the key. Each is
      // now its own number, named after what it actually measured.
      std::size_t fetchVmtUnparsable = 0, fetchWaterShader = 0;
      // T59: patch wrappers, counted apart from a plain no-basetexture. Declared is
      // how many materials are wrappers, resolved is how many got their include merged
      // (and so reached the ordinary fetch), unparsable is how many could not. The
      // three numbers are what separates the map patching 17 materials from the patch
      // path working.
      std::size_t fetchPatchDeclared = 0, fetchPatchResolved = 0, fetchPatchUnparsable = 0;
      // T59: a material whose $basetexturetransform is not the identity. Refused by
      // name; drawing it axis-aligned would be a wrong picture, not a missing one.
      // R2: and the ones whose transform this pass CAN read, which are applied by
      // the vertex stage and counted here instead of being refused.
      std::size_t fetchTransformRefused = 0, fetchTransformApplied = 0;
      std::size_t fetchVtfMissing = 0, fetchVtfTooLarge = 0, fetchDecodeEmpty = 0, fetchTiled = 0;
      // T96: the two alpha keys, declared and tiled. Declared is what the VMTs
      // parsed; tiled is what reached an atlas and therefore the vertex buffer.
      std::size_t fetchAlphaDeclared = 0, fetchTranslucentDeclared = 0, fetchAlphaTestDeclared = 0;
      std::size_t fetchTranslucentTiled = 0, fetchAlphaTestTiled = 0;
      std::size_t fetchMaxWidth = 0, fetchMaxHeight = 0;
      std::size_t fetchFromPakfile = 0, fetchDownscaled = 0;
      // T12: the blend path's own counts. Declared is what the VMTs asked for;
      // resolved is what reached the atlas; refused is what did not, each with
      // a named reason on its own trace line.
      std::size_t fetchBlendDeclared = 0, fetchBlendResolved = 0, fetchBlendRefused = 0, fetchBlendResampled = 0;
      // T12 post-merge: the ordering's *outcome*, not just its input. `blendFirst`
      // counts how many materials declare a second layer; that number does not
      // move when the sort ignores the declaration, which is exactly the defect
      // the ordering exists to avoid. `blendLastRank` is the 1-based position of
      // the last blend material in the sorted order (0 when there is none), and
      // `blendCapped` is how many of them were dropped by the cap. With the sort
      // in place the rank is 3 and the cap drops none; with a triangle-count
      // order the rank runs past 64 and the cap drops the map's third terrain
      // material.
      std::size_t fetchBlendFirst = 0;
      std::size_t fetchBlendLastRank = 0;
      std::size_t fetchBlendCapped = 0;
      // T12: a layer skipped because `--world-blend off` asked for it is not a
      // refusal. Counting the two together would make the switch look like a
      // resolution failure in the summary line, which is the reading a reader
      // uses to decide whether the assets are there.
      std::size_t fetchBlendDisabled = 0;
      // T12: the switch's effective value, resolved once. `--world-blend` with
      // no `--world-blend` argument keeps the default (on), which is what every
      // existing gate relies on.
      const bool blendEnabled = worldBlendGiven ? worldBlendRequested : true;
      // task-34: the A/B control arm. Unset (the product path) means every cutout
      // material uses the `$alphatestreference` its own VMT declares, 0.5 when it
      // declares none. Set to a number, every cutout uses that number instead,
      // which is how the frame the old hardcoded 0.5 produced is reproduced on
      // this binary byte for byte: the default path's pixels become a measurement
      // instead of a claim.
      const float forcedAlphaTestReference = [] {
        const char* text = std::getenv("TF2_NATIVE_WORLD_ALPHA_TEST_REFERENCE");
        if (text == nullptr || *text == '\0') return -1.0f;
        char* end = nullptr;
        const double parsed = std::strtod(text, &end);
        if (end == text || *end != '\0' || !std::isfinite(parsed)) return -1.0f;
        return static_cast<float>(std::min(1.0, std::max(0.0, parsed)));
      }();
      std::size_t fetchModulateDeclared = 0, fetchModulateResolved = 0, fetchModulateRefused = 0;
      // T27: the three feature layers, each with its own declared/resolved/
      // refused split. `bumpSsBump` is a refusal that is *not* a missing
      // resource -- the VTF is there and decodes -- so it is counted apart from
      // `bumpMissing`: folding them together would make a semantic refusal look
      // like a broken install.
      std::size_t fetchBumpDeclared = 0, fetchBumpResolved = 0, fetchBumpMissing = 0, fetchBumpSsBump = 0;
      std::size_t fetchBump2Declared = 0, fetchBump2Resolved = 0, fetchBump2Missing = 0;
      std::size_t fetchBump2SsBump = 0, fetchBump2Forced = 0;
      std::size_t fetchDetailDeclared = 0, fetchDetailResolved = 0, fetchDetailNoVmt = 0;
      std::size_t fetchDetailNoBase = 0, fetchDetailModeRefused = 0, fetchDetailForced = 0;
      std::size_t fetchDetailVtfMissing = 0;
      // The modes actually drawn, so the trace can say "2 materials at mode 0,
      // 1 at mode 8" instead of "3 detail layers". `$detailblendmode` decides
      // which branch of TextureCombine runs, so a count without the mode is a
      // count of layers that draw differently from one another.
      std::map<int, std::size_t> detailModeCounts;
      const bool materialBumpEnabled = persistent.render.materialBump;
      const bool bump2Enabled = persistent.render.bumpMap2 && materialBumpEnabled;
      const bool detailEnabled = persistent.render.detailLayer;
      // T27: the layer-2 diagnostic texture, decoded once before the loop.
      std::vector<std::uint8_t> bump2OverridePixels;
      std::string bump2OverridePath;
      UINT bump2OverrideWidth = 0, bump2OverrideHeight = 0;
      if (bump2Enabled && !worldBump2TextureOverride.empty()) {
        bump2OverridePath = tf2::native::VmtParser::resourcePath(
          std::filesystem::path(worldBump2TextureOverride).u8string(), ".vtf");
        const auto overrideBytes = assetChain.lookup(bump2OverridePath).bytes;
        tf2::native::VtfTexture overrideTexture;
        if (!overrideBytes.empty() && overrideTexture.parse(overrideBytes)
            && !overrideTexture.header().isCubemap()) {
          bump2OverridePixels = overrideTexture.decodeRgba(overrideBytes);
          bump2OverrideWidth = overrideTexture.header().width;
          bump2OverrideHeight = overrideTexture.header().height;
          worldBump2Diagnostic = !bump2OverridePixels.empty();
        }
        if (bump2OverridePixels.empty()) {
          // Named rather than ignored: a typo in the path would otherwise look
          // exactly like "the layer drew nothing", which is the failure mode
          // this whole task exists to make impossible to say.
          traceFmt("gpu: world feature layer=bump2 override status=refused path=%s"
            " reason=the --world-bump2-texture VTF did not resolve or decode",
            bump2OverridePath.c_str());
          bump2OverridePath.clear();
        }
      }
      // T19: the fetch no longer stops at 64. The renderer's plan chunks the
      // materials it is handed into as many atlases as they need, so the only
      // bound here is the hard ceiling -- a map with more distinct materials
      // than this is refused by name (`capped`) rather than silently drawn
      // flat, and the fetch order is still coverage order so a ceiling would
      // drop the smallest surfaces first.
      // T12: blend materials are offered before single-layer materials so a
      // future budget refusal cannot silently remove a terrain layer. The
      // blend declaration uses the same store chain as the actual fetch.
      std::unordered_map<std::string, bool> declaresBlend;
      std::vector<std::pair<std::size_t, std::string>> materialOrder;
      // The map's pakfile is the last store in the chain, and it only exists
      // once the map bytes do. Registering it before the declaration scan keeps
      // both the scan and the fetch on one lookup policy. Capturing the shared
      // owner by value keeps it alive for later feature scans as well.
      if (mapPakfileBytes && !mapPakfileBytes->empty()) {
        assetChain.setPakfileReader([mapPakfileBytes, mapPakfileIndex](const std::string& assetPath,
            std::vector<std::uint8_t>& bytes, std::string& reason) {
          if (mapPakfileIndex && mapPakfileIndex->valid()) {
            return mapPakfileIndex->readEntry(*mapPakfileBytes, assetPath, bytes, &reason);
          }
          return tf2::native::bspPakfileEntry(*mapPakfileBytes, assetPath, bytes, &reason);
        });
      }
      const auto readVmt = [&](const std::string& materialName) {
        const auto materialPath = tf2::native::VmtParser::resourcePath(materialName, ".vmt");
        return lookupCached(materialPath).bytes;
      };
      // T59: the store a patch VMT's include is read from. It is the same asset chain
      // the .vtf fetches use, so an include in the map's own pakfile, in a VPK, or
      // loose all resolve exactly the way every other asset does.
      const tf2::native::VmtParser::IncludeReader readInclude =
        [&](const std::string& resourcePath) {
          return lookupCached(resourcePath).bytes;
        };
      {
        std::unordered_map<std::string, std::size_t> coverage;
        for (const auto& triangle : displayMap.triangles) {
          if (triangle.material.empty()) continue;
          ++coverage[triangle.material];
        }
        materialOrder.reserve(coverage.size());
        for (const auto& entry : coverage) materialOrder.emplace_back(entry.second, entry.first);
        // T19: the pair is (triangles, name), so the count is `first`. This
        // compared `second` -- the *name* -- which sorted the fetch into reverse
        // alphabetical order while the comment below called it coverage order.
        // Measured on cp_snakewater: the 64 tiles the old ceiling kept began
        // with `maps/.../blendgroundtograss008_wvt_patch` (117 triangles) and
        // the map's largest material, MEDIEVAL/PLASTERWALL002A at 80256
        // triangles, sat at index 71. The order is what decides which materials
        // a budget refusal drops first, so it has to be the one it claims.
        for (const auto& entry : materialOrder) {
          const auto bytes = readVmt(entry.second);
          if (bytes.empty()) continue;
          tf2::native::VmtMaterial material;
          if (!tf2::native::VmtParser::parse(std::string(bytes.begin(), bytes.end()), material, readInclude)) continue;
          declaresBlend[entry.second] = !material.baseTexture2.empty()
            && material.baseTexture2 != material.baseTexture;
        }
        const auto blendOf = [&](const std::string& name) {
          const auto it = declaresBlend.find(name);
          return it != declaresBlend.end() && it->second;
        };
        std::sort(materialOrder.begin(), materialOrder.end(), [&](const auto& l, const auto& r) {
          const bool lb = blendOf(l.second), rb = blendOf(r.second);
          if (lb != rb) return lb;
          return l.first != r.first ? l.first > r.first : l.second < r.second;
        });
        std::size_t blendFirst = 0;
        for (std::size_t i = 0; i < materialOrder.size(); ++i) {
          if (!blendOf(materialOrder[i].second)) continue;
          ++blendFirst;
          fetchBlendLastRank = i + 1;  // 1-based: "the last blend material is the Nth to be offered a tile"
        }
        fetchBlendFirst = blendFirst;
      }
      // A VTF larger than the tile is downscaled to the tile instead of being
      // dropped: measured on pl_odyssey, 42 of 108 materials shipped
      // 1024-wide/2048-tall textures and every one of them drew flat.
      //
      // T27: `$detailscale` baked into pixels. The SDK multiplies the detail
      // texcoord in the vertex stage (`i.detailOrBumpAndEnvmapMaskTexCoord`),
      // which needs a second texcoord the world vertex does not carry. Repeating
      // the detail texture `repeat` times across the base tile is the same
      // picture, because the atlas uv is normalised over exactly one base tile:
      // source uv = atlas uv * repeat. Bilinear with wrap, so a scale of 1.9
      // reads as a repeat rather than as a seam at the tile edge.
      const auto tileRepeat = [](const std::vector<std::uint8_t>& source, UINT width, UINT height,
                                 float repeat, UINT outWidth, UINT outHeight,
                                 std::vector<std::uint8_t>& out) {
        if (width == 0 || height == 0 || outWidth == 0 || outHeight == 0) return false;
        if (source.size() != static_cast<std::size_t>(width) * height * 4u) return false;
        if (!(repeat > 0.0f) || !std::isfinite(repeat)) return false;
        out.assign(static_cast<std::size_t>(outWidth) * outHeight * 4u, 0);
        const auto wrap = [](int value, int limit) {
          const int period = limit > 0 ? limit : 1;
          int wrapped = value % period;
          if (wrapped < 0) wrapped += period;
          return wrapped;
        };
        for (UINT y = 0; y < outHeight; ++y) {
          const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(outHeight) * repeat;
          const int y0 = static_cast<int>(std::floor(v - 0.5f));
          const float fy = (v - 0.5f) - static_cast<float>(y0);
          for (UINT x = 0; x < outWidth; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(outWidth) * repeat;
            const int x0 = static_cast<int>(std::floor(u - 0.5f));
            const float fx = (u - 0.5f) - static_cast<float>(x0);
            float texel[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            for (int dy = 0; dy < 2; ++dy) {
              for (int dx = 0; dx < 2; ++dx) {
                const int sx = wrap(x0 + dx, static_cast<int>(width));
                const int sy = wrap(y0 + dy, static_cast<int>(height));
                const float weight = (dx == 0 ? 1.0f - fx : fx) * (dy == 0 ? 1.0f - fy : fy);
                const std::size_t at = (static_cast<std::size_t>(sy) * width
                  + static_cast<std::size_t>(sx)) * 4u;
                for (int c = 0; c < 4; ++c) texel[c] += weight * static_cast<float>(source[at + static_cast<std::size_t>(c)]);
              }
            }
            const std::size_t at = (static_cast<std::size_t>(y) * outWidth + x) * 4u;
            for (int c = 0; c < 4; ++c) {
              out[at + static_cast<std::size_t>(c)] = static_cast<std::uint8_t>(
                std::clamp(texel[c] + 0.5f, 0.0f, 255.0f));
            }
          }
        }
        return true;
      };
      for (const auto& entry : materialOrder) {
        const std::string& materialName = entry.second;
        ++fetchDistinct;
        auto& chain = worldMaterialChain[materialName];
        chain.triangles = entry.first;
        if (worldTextures.size() >= kMaxWorldMaterials) {
          if (declaresBlend.count(materialName) && declaresBlend[materialName]) ++fetchBlendCapped;
          ++fetchCapped;
          chain.reason = "world-material-cap";
          continue;
        }
        const auto materialPath = tf2::native::VmtParser::resourcePath(materialName, ".vmt");
        chain.vmtPath = materialPath;
        const auto& materialLookup = lookupCached(materialPath);
        chain.vmtStore = tf2::native::assetStoreName(materialLookup.store);
        const auto& materialBytes = materialLookup.bytes;
        if (materialLookup.store == tf2::native::AssetStore::Pakfile) ++fetchFromPakfile;
        tf2::native::VmtMaterial material;
        if (materialBytes.empty()) { ++fetchVmtMissing; chain.reason = "vmt-missing"; continue; }
        // T59: patch wrappers are resolved through the store above, so a patched
        // material arrives at the fetch below with the include's $basetexture instead
        // of an empty one. A wrapper that cannot be resolved keeps its own name.
        const bool parsed = tf2::native::VmtParser::parse(
          std::string(materialBytes.begin(), materialBytes.end()), material, readInclude);
        if (material.patch.declared) {
          ++fetchPatchDeclared;
          if (material.patch.resolved) ++fetchPatchResolved;
        }
        chain.patchDeclared = material.patch.declared;
        if (!parsed) {
          ++fetchVmtUnparsable;
          chain.reason = material.patch.declared ? "patch-unresolved" : "vmt-unparsable";
          if (material.patch.declared) {
            ++fetchPatchUnparsable;
            traceFmt("gpu: world patch-refused material=%s include=%s cause=%s",
              materialName.c_str(),
              material.patch.includeResource.empty() ? "-" : material.patch.includeResource.c_str(),
              material.error.c_str());
          }
          continue;
        }
        // Recorded before the base-texture check: a material with no
        // `$basetexture` still declares `$detail` or `$ssbump`, and the feature
        // scan's question is what the map's materials ask for.
        worldFetchedMaterials.emplace_back(materialName, material);
        // T96: the declaration side. One line per material that declares either
        // key, printed before the base-texture check so a material refused later
        // still shows what it asked for. Until now the only evidence the parser
        // read `$translucent` was a struct field nothing consumed.
        // task-34: the cutout threshold this material will carry: the VMT's
        // `$alphatestreference` when it declares one, Source's 0.5 when it does
        // not, and the A/B control's value when the env var is set.
        const float alphaTestReference = forcedAlphaTestReference >= 0.0f
          ? forcedAlphaTestReference : material.alphaTestReference;
        if (material.translucent || material.alphaTest) {
          ++fetchAlphaDeclared;
          if (material.translucent) ++fetchTranslucentDeclared;
          if (material.alphaTest) ++fetchAlphaTestDeclared;
          traceFmt("gpu: world alpha material=%s stage=declared translucent=%d alphatest=%d source=%s"
            " reference=%.4f",
            materialName.c_str(), material.translucent ? 1 : 0, material.alphaTest ? 1 : 0,
            materialPath.c_str(), static_cast<double>(alphaTestReference));
        }
        // T96: the pass-level aggregate WorldMaterialParams carries. It is an
        // OR over the materials, not the per-material truth -- see the field's
        // comment in native_renderer.h.
        mapMaterialParams.translucent = mapMaterialParams.translucent || material.translucent;
        mapMaterialParams.alphaTest = mapMaterialParams.alphaTest || material.alphaTest;
        // R3: a Water shader names no $basetexture on purpose. In Source the water
        // surface's colour is the refracted scene, not a texture the material
        // carries, so "declares no base texture" is a reading about a key the
        // shader deliberately leaves out -- not a defect. Counted apart, under its
        // own reason, and the water pass (world water-upload) is what draws the
        // surface. The test is the same pair the no-basetexture exit asks about,
        // so no material that could have been painted is skipped here.
        if (material.waterShader && material.baseTexture.empty() && material.baseTexture2.empty()) {
          ++fetchWaterShader; chain.reason = "water-shader"; continue;
        }
        if (material.baseTexture.empty() && material.baseTexture2.empty()) {
          ++fetchVmtNoBase; chain.reason = "no-basetexture"; continue;
        }
        // T59: the base texture resolved, but the material re-maps its uv before
        // sampling. R2: the world pass now applies that matrix in the vertex stage,
        // so a transform this parser could read into numbers is applied and counted
        // rather than refused. What still refuses is the shape it could not read --
        // an object block, or a word it does not understand -- because drawing a
        // rotated texture axis-aligned is a wrong picture nobody can tell is wrong.
        if (material.baseTextureTransform) {
          if (material.baseTextureTransformParsed) {
            ++fetchTransformApplied;
            traceFmt("gpu: world transform-applied material=%s transform=%s center=%.4f %.4f scale=%.4f %.4f rotate=%.4f translate=%.4f %.4f",
              materialName.c_str(), material.baseTextureTransformText.c_str(),
              static_cast<double>(material.baseTextureTransformCenter[0]),
              static_cast<double>(material.baseTextureTransformCenter[1]),
              static_cast<double>(material.baseTextureTransformScale[0]),
              static_cast<double>(material.baseTextureTransformScale[1]),
              static_cast<double>(material.baseTextureTransformRotate),
              static_cast<double>(material.baseTextureTransformTranslate[0]),
              static_cast<double>(material.baseTextureTransformTranslate[1]));
          } else {
            ++fetchTransformRefused;
            chain.reason = "basetexture-transform";
            traceFmt("gpu: world transform-refused material=%s transform=%s",
              materialName.c_str(), material.baseTextureTransformText.c_str());
            continue;
          }
        }
        // T12: one lookup policy, written once and used for every resource a
        // material names. Loose file, then the archives in the order this file
        // opened them, then the map's own pakfile -- the same order for the
        // first layer, the second layer and the blend mask, so a material
        // cannot resolve one of them from a store the others were never
        // offered.
        const auto resolveTexture = [&](const std::string& name, std::string& path,
                                        std::vector<std::uint8_t>& bytes,
                                        std::string* storeOut = nullptr) {
          if (name.empty()) return false;
          path = tf2::native::VmtParser::resourcePath(name, ".vtf");
          const auto& looked = lookupCached(path);
          if (looked.store == tf2::native::AssetStore::Pakfile) ++fetchFromPakfile;
          if (storeOut) *storeOut = tf2::native::assetStoreName(looked.store);
          bytes = looked.bytes;
          return !bytes.empty();
        };
        std::string texturePath, secondPath, modulatePath;
        std::vector<std::uint8_t> textureBytes, secondBytes, modulateBytes;
        chain.baseTexture = material.baseTexture.empty() ? material.baseTexture2 : material.baseTexture;
        const bool baseResolved = resolveTexture(material.baseTexture, texturePath, textureBytes,
          &chain.vtfStore);
        chain.vtfPath = texturePath;
        // A material is a blend material only when it names a *different*
        // second layer. The comparison is on the declared name, not on the
        // resolved path: `$basetexture` and `$basetexture2` naming the same
        // texture is a single-layer material with a redundant declaration, and
        // blending it toward itself would cost a sampler read and change
        // nothing.
        const bool secondDeclared = !material.baseTexture2.empty()
          && material.baseTexture2 != material.baseTexture;
        std::string secondStore;
        const bool secondResolved = secondDeclared && blendEnabled
          && resolveTexture(material.baseTexture2, secondPath, secondBytes, &secondStore);
        if (secondDeclared) ++fetchBlendDeclared;
        if (!baseResolved) {
          // The old behaviour, kept: a material whose `$basetexture` did not
          // resolve but whose `$basetexture2` did is drawn with the layer it
          // has. It cannot blend -- there is nothing to blend from -- and
          // `blendRefused` below is what says so rather than leaving a reader
          // to assume the second layer became the first.
          if (!secondResolved) { ++fetchVtfMissing; chain.reason = "vtf-missing"; continue; }
          texturePath = secondPath; textureBytes = std::move(secondBytes);
          chain.vtfPath = secondPath;
          chain.vtfStore = secondStore.empty() ? chain.vtfStore : secondStore;
        }
        tf2::native::VtfTexture texture;
        if (textureBytes.empty() || !texture.parse(textureBytes)) {
          ++fetchVtfMissing; chain.reason = "vtf-unreadable"; continue;
        }
        chain.sourceWidth = static_cast<int>(texture.header().width);
        chain.sourceHeight = static_cast<int>(texture.header().height);
        if (texture.header().width > fetchMaxWidth) fetchMaxWidth = texture.header().width;
        if (texture.header().height > fetchMaxHeight) fetchMaxHeight = texture.header().height;
        // Owner 2026-11-26 19:45: the tile extent is a setting now, not a literal.
        // 512 is the number this line held and the field's default is that number,
        // so a run without --texture-atlas-max fetches exactly the tiles it used to.
        const UINT tileExtent = static_cast<UINT>(persistent.render.textureAtlasMax);
        if (texture.header().width > tileExtent || texture.header().height > tileExtent) ++fetchVtfTooLarge;
        std::vector<std::uint8_t> rgba;
        if (const auto preWorldIt = preparedMap.predecodedWorldVtfs.find(texturePath);
            preWorldIt != preparedMap.predecodedWorldVtfs.end() && !preWorldIt->second.empty()) {
          rgba = preWorldIt->second;
        } else {
          rgba = texture.decodeRgba(textureBytes);
        }
        if (rgba.empty()) { ++fetchDecodeEmpty; chain.reason = "decode-empty"; continue; }
        std::vector<std::uint8_t> tiledPixels;
        UINT tiledWidth = texture.header().width, tiledHeight = texture.header().height;
        if (!downscaleWorldTile(rgba, texture.header().width, texture.header().height, tileExtent,
                          tiledPixels, tiledWidth, tiledHeight)) {
          ++fetchDecodeEmpty; chain.reason = "downscale-failed"; continue;
        }
        if (worldTileFillTrace) {
          traceWorldTileFill(materialName, materialPath, texturePath, chain.vtfStore, texture,
            textureBytes, rgba, tiledPixels, tiledWidth, tiledHeight, tileExtent);
        }
        chain.tileWidth = static_cast<int>(tiledWidth);
        chain.tileHeight = static_cast<int>(tiledHeight);
        chain.blend = secondDeclared;
        chain.reason = "tiled";
        // ---- T12: the second layer ------------------------------------------
        // What used to happen here was a CPU fold that used the *first
        // texture's alpha* as the blend mask. That is not what Source does and
        // it is why the terrain read wrong: on the reference map both layers
        // are opaque DXT1, so the mask was 1 everywhere and every displacement
        // drew the second layer flat, ignoring the weight the map author
        // painted into the displacement.
        //
        // The weight is per vertex (`CDispVert::m_flAlpha`), so it cannot be
        // folded into a texture at all. The layer is resampled onto the first
        // layer's tile grid and handed to the renderer, which blends it in the
        // pixel shader by the vertex weight.
        std::vector<std::uint8_t> blendPixels;
        std::vector<std::uint8_t> modulatePixels;
        std::string blendReason;
        UINT blendSourceWidth = 0, blendSourceHeight = 0;
        if (secondDeclared && !blendEnabled) {
          // The switch was asked for, so the layer is not fetched and no
          // reason is invented for it. The material keeps its first layer and
          // its geometry; only the second layer and the per-vertex weight are
          // withheld, which is what makes the two frames differ by the blend
          // alone.
          ++fetchBlendDisabled;
          traceFmt("gpu: world blend material=%s second=%s status=off reason=--world-blend off",
            materialName.c_str(), material.baseTexture2.c_str());
        } else if (secondDeclared) {
          // T12 post-merge: the decision lives in `resolveBlendLayer`, so the
          // six reasons below are the same code the refusal fixtures execute.
          // Inline, the only way to reach one of them was to find a map broken
          // in exactly that way, and on the reference map none was reached.
          const auto outcome = tf2::native::resolveBlendLayer(
            secondPath, secondBytes, baseResolved, tiledWidth, tiledHeight);
          blendReason = outcome.reason;
          if (outcome.status == tf2::native::BlendLayerOutcome::Status::Resolved) {
            blendPixels = outcome.pixels;
            blendSourceWidth = outcome.sourceWidth;
            blendSourceHeight = outcome.sourceHeight;
            ++fetchBlendResolved;
            if (outcome.resampled) ++fetchBlendResampled;
          }
          if (!blendReason.empty()) {
            ++fetchBlendRefused;
            traceFmt("gpu: world blend material=%s second=%s status=refused reason=%s",
              materialName.c_str(), secondPath.empty() ? material.baseTexture2.c_str() : secondPath.c_str(),
              blendReason.c_str());
          } else {
            // The dimensions are the reading the task asks for: what the
            // source layer was, and what it became on the tile grid.
            traceFmt("gpu: world blend material=%s first=%s second=%s source=%zux%zu tile=%zux%zu modulate=%s",
              materialName.c_str(), texturePath.c_str(), secondPath.c_str(),
              static_cast<std::size_t>(blendSourceWidth), static_cast<std::size_t>(blendSourceHeight),
              static_cast<std::size_t>(tiledWidth), static_cast<std::size_t>(tiledHeight),
              material.blendModulateTexture.c_str());
          }
        }
        // ---- T12: `$blendmodulatetexture` ------------------------------------
        // Source reads it as `smoothstep(g - r, g + r, vertexAlpha)`, so it is a
        // third texture on the same grid, not a tint. A material that declares
        // one and is drawn without it gets a hard cut where the map author
        // asked for a soft edge, which is the other half of "the terrain does
        // not look like the terrain".
        if (blendEnabled && !material.blendModulateTexture.empty()) {
          ++fetchModulateDeclared;
          // T12 post-merge: the three reasons live in `resolveBlendModulate`,
          // the same code `terrain_blend_probe --refusal-fixtures` executes.
          // Inline, reaching one of them required a map that ships a broken
          // modulate -- and the reference map has none, so `modulateRefused=0`
          // was a counter with no execution behind it.
          const bool secondResolvedForModulate = !blendPixels.empty();
          if (secondResolvedForModulate) {
            resolveTexture(material.blendModulateTexture, modulatePath, modulateBytes);
          }
          const auto modulateOutcome = tf2::native::resolveBlendModulate(
            material.blendModulateTexture, modulateBytes, secondResolvedForModulate,
            tiledWidth, tiledHeight);
          if (modulateOutcome.status == tf2::native::BlendModulateOutcome::Status::Resolved) {
            modulatePixels = modulateOutcome.pixels;
            ++fetchModulateResolved;
            traceFmt("gpu: world blend-modulate material=%s path=%s source=%zux%zu tile=%zux%zu",
              materialName.c_str(), modulatePath.c_str(),
              static_cast<std::size_t>(modulateOutcome.sourceWidth),
              static_cast<std::size_t>(modulateOutcome.sourceHeight),
              static_cast<std::size_t>(tiledWidth), static_cast<std::size_t>(tiledHeight));
          } else {
            // "No second layer to modulate" is not a resource refusal -- there
            // is nothing the lookup could have found -- so it is traced but not
            // counted, which is the reading the old inline code produced.
            if (modulateOutcome.refusal != tf2::native::BlendModulateOutcome::Refusal::NoSecondLayer) {
              ++fetchModulateRefused;
            }
            if (modulateOutcome.refusal == tf2::native::BlendModulateOutcome::Refusal::NoSecondLayer) {
              traceFmt("gpu: world blend-modulate material=%s status=refused reason=%s",
                materialName.c_str(), modulateOutcome.reason.c_str());
            } else {
              traceFmt("gpu: world blend-modulate material=%s path=%s status=refused reason=%s",
                materialName.c_str(), modulatePath.c_str(), modulateOutcome.reason.c_str());
            }
          }
        }
        // ---- T27: the three feature layers --------------------------------
        // Each is fetched onto the SAME pixel grid as the albedo tile
        // (`tiledWidth` x `tiledHeight`), because the renderer's feature atlas
        // reuses the albedo tile's rectangle: one uv addresses both, and a layer
        // on a different grid would sample the wrong texel. A layer is fetched
        // only when its own switch is on, so a capture changes one semantic and
        // the off frame allocates and samples nothing.
        std::vector<std::uint8_t> bumpPixels, bump2Pixels, detailPixels;
        if (materialBumpEnabled && !material.bumpMap.empty()) {
          ++fetchBumpDeclared;
          if (material.ssBump) {
            // Source compiles `$ssbump` as `BUMPMAP == 2`: the texel is NOT
            // remapped with `* 2 - 1` and is consumed as weights on
            // `bumpBasis[0..2]` against three lightmap directions
            // (lightmappedgeneric_ps2_3_x.h, the `BUMPMAP == 2` block). This
            // pass has one lightmap and no basis, so the material is refused by
            // name instead of being decoded as a tangent-space normal it is not.
            ++fetchBumpSsBump;
            traceFmt("gpu: world feature material=%s layer=bump path=%s status=refused"
              " reason=$ssbump: the texel is a bumpBasis weight, not a tangent-space normal",
              materialName.c_str(), material.bumpMap.c_str());
          } else {
            std::string bumpPath;
            std::vector<std::uint8_t> bumpBytes;
            tf2::native::VtfTexture bumpTexture;
            if (!resolveTexture(material.bumpMap, bumpPath, bumpBytes)
                || !bumpTexture.parse(bumpBytes) || bumpTexture.header().isCubemap()) {
              ++fetchBumpMissing;
              traceFmt("gpu: world feature material=%s layer=bump path=%s status=refused"
                " reason=the $bumpmap VTF did not resolve or decode",
                materialName.c_str(), bumpPath.empty() ? material.bumpMap.c_str() : bumpPath.c_str());
            } else {
              auto bumpRgba = bumpTexture.decodeRgba(bumpBytes);
              std::vector<std::uint8_t> resampled;
              if (bumpRgba.empty()
                  || !tf2::native::resampleRgba(bumpRgba, bumpTexture.header().width, bumpTexture.header().height,
                                 tiledWidth, tiledHeight, resampled)) {
                ++fetchBumpMissing;
                traceFmt("gpu: world feature material=%s layer=bump path=%s status=refused"
                  " reason=the VTF decoded empty or would not resample to the tile grid",
                  materialName.c_str(), bumpPath.c_str());
              } else {
                bumpPixels = std::move(resampled);
                ++fetchBumpResolved;
                // The dimensions are the reading: a normal map on a different
                // grid from its albedo is the failure this line can show.
                traceFmt("gpu: world feature material=%s layer=bump path=%s source=%zux%zu"
                  " tile=%zux%zu ssbump=0 status=resolved",
                  materialName.c_str(), bumpPath.c_str(),
                  static_cast<std::size_t>(bumpTexture.header().width),
                  static_cast<std::size_t>(bumpTexture.header().height),
                  static_cast<std::size_t>(tiledWidth), static_cast<std::size_t>(tiledHeight));
              }
            }
          }
        }
        // T27: `$bumpmap2`, layer 2's normal. Three things can stop it, and each
        // one is counted separately because they mean different things:
        //   * the material declares `$ssbump`, so the DECLARED second-layer
        //     texel is a bumpBasis weight rather than a signed normal (the same
        //     refusal as the `$bumpmap` row, and 4 of this map's 5 $bumpmap2
        //     materials are in this state);
        //   * its VTF did not resolve;
        //   * the diagnostic override replaced the texels.
        // The override is tried first and counted as `bump2Forced`: it exists
        // because the two facts above leave this demo with no visible pixel of
        // the feature at all (the one non-ssbump material is under the map), and
        // a gate that cannot move a pixel cannot tell "implemented" from "counter
        // incremented". It replaces the texels only -- the blend weight the lerp
        // uses is still the material's own vertex alpha.
        if (bump2Enabled && !material.bumpMap2.empty()) {
          ++fetchBump2Declared;
          // `$ssbump` is a property of the material, so it is counted on every
          // path -- including the forced one, where the diagnostic texels mean it
          // does not stop the layer but the declaration is still true. The three
          // path counters (resolved / missing / forced) describe what was
          // sampled; this one describes what was declared.
          if (material.ssBump) ++fetchBump2SsBump;
          if (!bump2OverridePixels.empty()) {
            std::vector<std::uint8_t> resampled;
            if (!tf2::native::resampleRgba(bump2OverridePixels, bump2OverrideWidth, bump2OverrideHeight,
                            tiledWidth, tiledHeight, resampled)) {
              ++fetchBump2Missing;
              traceFmt("gpu: world feature material=%s layer=bump2 path=%s status=refused"
                " reason=the --world-bump2-texture VTF would not resample to the tile grid",
                materialName.c_str(), material.bumpMap2.c_str());
            } else {
              bump2Pixels = std::move(resampled);
              ++fetchBump2Forced;
              traceFmt("gpu: world feature material=%s layer=bump2 path=%s declared=%s"
                " source=diagnostic tile=%zux%zu ssbump=%d status=forced",
                materialName.c_str(), bump2OverridePath.c_str(), material.bumpMap2.c_str(),
                static_cast<std::size_t>(tiledWidth), static_cast<std::size_t>(tiledHeight),
                material.ssBump ? 1 : 0);
            }
          } else if (material.ssBump) {
            traceFmt("gpu: world feature material=%s layer=bump2 path=%s status=refused"
              " reason=$ssbump: layer 2's texel is a bumpBasis weight, not a tangent-space normal",
              materialName.c_str(), material.bumpMap2.c_str());
          } else {
            std::string bump2Path;
            std::vector<std::uint8_t> bump2Bytes;
            tf2::native::VtfTexture bump2Texture;
            if (!resolveTexture(material.bumpMap2, bump2Path, bump2Bytes)
                || !bump2Texture.parse(bump2Bytes) || bump2Texture.header().isCubemap()) {
              ++fetchBump2Missing;
              traceFmt("gpu: world feature material=%s layer=bump2 path=%s status=refused"
                " reason=the $bumpmap2 VTF did not resolve or decode",
                materialName.c_str(), bump2Path.empty() ? material.bumpMap2.c_str() : bump2Path.c_str());
            } else {
              auto bump2Rgba = bump2Texture.decodeRgba(bump2Bytes);
              std::vector<std::uint8_t> resampled;
              if (bump2Rgba.empty()
                  || !tf2::native::resampleRgba(bump2Rgba, bump2Texture.header().width, bump2Texture.header().height,
                                 tiledWidth, tiledHeight, resampled)) {
                ++fetchBump2Missing;
                traceFmt("gpu: world feature material=%s layer=bump2 path=%s status=refused"
                  " reason=the VTF decoded empty or would not resample to the tile grid",
                  materialName.c_str(), bump2Path.c_str());
              } else {
                bump2Pixels = std::move(resampled);
                ++fetchBump2Resolved;
                traceFmt("gpu: world feature material=%s layer=bump2 path=%s source=%zux%zu"
                  " tile=%zux%zu status=resolved",
                  materialName.c_str(), bump2Path.c_str(),
                  static_cast<std::size_t>(bump2Texture.header().width),
                  static_cast<std::size_t>(bump2Texture.header().height),
                  static_cast<std::size_t>(tiledWidth), static_cast<std::size_t>(tiledHeight));
              }
            }
          }
        }
        if (detailEnabled && !material.detailTexture.empty()) {
          ++fetchDetailDeclared;
          if (material.detailBlendModeUnsupported) {
            // TextureCombine has no branch here for the inputs this pass owns:
            // 4 needs the base's alpha, 5/6 run after lighting, 7 selects by
            // base alpha, 9 writes only alpha, 10/11 consume an SSBump detail.
            ++fetchDetailModeRefused;
            traceFmt("gpu: world feature material=%s layer=detail mode=%d status=refused"
              " reason=$detailblendmode has no TextureCombine branch this pass can feed",
              materialName.c_str(), material.detailBlendMode);
          } else {
            // The detail material's own texture. `$detail` names a VMT, not a
            // VTF, so the layer's pixels come from that material's
            // `$basetexture` -- and `%detailtype` is read from the same file.
            const std::string detailVmtPath =
              tf2::native::VmtParser::resourcePath(material.detailTexture, ".vmt");
            std::vector<std::uint8_t> detailRgba;
            tf2::native::VtfTexture detailTexture;
            std::string detailTexturePath;
            std::string detailType;
            std::vector<std::uint8_t> detailSourceBytes;
            UINT detailWidth = 0, detailHeight = 0;
            // The named reason this material's layer did not draw, or null when
            // it did. One variable rather than three counters compared against
            // zero: those counters are cumulative over the loop, so a failure on
            // an earlier material would have relabelled this one.
            const char* detailFailure = nullptr;
            if (!worldDetailTextureOverride.empty()) {
              // The diagnostic source, for the same reason T24's bump override
              // exists: every `$detail` VMT the reference map names is absent
              // from this install, so the branch has no pixels to sample and an
              // A/B would measure nothing.
              const std::string overrideNarrow =
                std::filesystem::path(worldDetailTextureOverride).u8string();
              detailTexturePath = tf2::native::VmtParser::resourcePath(overrideNarrow, ".vtf");
              detailSourceBytes = assetChain.lookup(detailTexturePath).bytes;
              if (!detailSourceBytes.empty() && detailTexture.parse(detailSourceBytes)
                  && !detailTexture.header().isCubemap()) {
                detailRgba = detailTexture.decodeRgba(detailSourceBytes);
                detailWidth = detailTexture.header().width;
                detailHeight = detailTexture.header().height;
              }
              if (detailRgba.empty()) {
                ++fetchDetailVtfMissing;
                detailFailure = "the --world-detail-texture VTF did not resolve or decode";
              } else {
                ++fetchDetailForced;
                // `%detailtype` still comes from the detail VMT when it exists,
                // even though the pixels do not: the type is the declaration
                // under test and the override only replaces the texels.
                const auto forcedVmtBytes = assetChain.lookup(detailVmtPath).bytes;
                tf2::native::VmtMaterial forcedDetail;
                if (!forcedVmtBytes.empty()
                    && tf2::native::VmtParser::parse(
                         std::string(forcedVmtBytes.begin(), forcedVmtBytes.end()), forcedDetail)) {
                  detailType = forcedDetail.detailType;
                }
              }
            } else {
              const auto detailVmtBytes = assetChain.lookup(detailVmtPath).bytes;
              tf2::native::VmtMaterial detailMaterial;
              if (detailVmtBytes.empty()
                  || !tf2::native::VmtParser::parse(
                       std::string(detailVmtBytes.begin(), detailVmtBytes.end()), detailMaterial)) {
                ++fetchDetailNoVmt;
                detailFailure = "the $detail VMT is absent from this install";
              } else {
                detailType = detailMaterial.detailType;
                std::vector<std::uint8_t> detailVtfBytes;
                if (detailMaterial.baseTexture.empty()
                    || !resolveTexture(detailMaterial.baseTexture, detailTexturePath, detailVtfBytes)
                    || !detailTexture.parse(detailVtfBytes)
                    || detailTexture.header().isCubemap()) {
                  ++fetchDetailNoBase;
                  detailFailure = "the detail material's $basetexture VTF did not resolve or decode";
                } else {
                  detailRgba = detailTexture.decodeRgba(detailVtfBytes);
                  detailWidth = detailTexture.header().width;
                  detailHeight = detailTexture.header().height;
                  if (detailRgba.empty()) {
                    ++fetchDetailVtfMissing;
                    detailFailure = "the detail VTF decoded empty";
                  }
                }
              }
            }
            std::vector<std::uint8_t> repeated;
            if (!detailFailure
                && !tileRepeat(detailRgba, detailWidth, detailHeight, material.detailScale,
                               tiledWidth, tiledHeight, repeated)) {
              ++fetchDetailVtfMissing;
              detailFailure = "the detail texture would not repeat onto the tile grid";
            }
            if (detailFailure) {
              traceFmt("gpu: world feature material=%s layer=detail vmt=%s texture=%s detailtype=%s"
                " mode=%d status=refused reason=%s",
                materialName.c_str(), detailVmtPath.c_str(), detailTexturePath.c_str(),
                detailType.empty() ? "-" : detailType.c_str(), material.detailBlendMode,
                detailFailure);
            } else {
              detailPixels = std::move(repeated);
              ++fetchDetailResolved;
              ++detailModeCounts[material.detailBlendMode];
              traceFmt("gpu: world feature material=%s layer=detail vmt=%s texture=%s detailtype=%s"
                " mode=%d factor=%.3f scale=%.3f tile=%zux%zu status=resolved",
                materialName.c_str(), detailVmtPath.c_str(), detailTexturePath.c_str(),
                detailType.empty() ? "-" : detailType.c_str(), material.detailBlendMode,
                static_cast<double>(material.detailBlendFactor),
                static_cast<double>(material.detailScale),
                static_cast<std::size_t>(tiledWidth), static_cast<std::size_t>(tiledHeight));
            }
          }
        }
        if (tiledWidth != texture.header().width || tiledHeight != texture.header().height) ++fetchDownscaled;
        ++fetchTiled;
        {
          tf2::native::WorldTexture tiled;
          tiled.material = materialName;
          tiled.rgba = std::move(tiledPixels);
          tiled.width = tiledWidth;
          tiled.height = tiledHeight;
          // T21: the uv normaliser. The tile was downscaled from these, and a
          // texcoord is in source texels.
          tiled.sourceWidth = texture.header().width;
          tiled.sourceHeight = texture.header().height;
          tiled.blendRgba = std::move(blendPixels);
          tiled.blendDeclared = secondDeclared;
          tiled.blendModulateRgba = std::move(modulatePixels);
          // T27: the three feature layers, already on this tile's grid. The
          // mode and factor are the *material's* `$detailblendmode` and
          // `$detailblendfactor`; the renderer copies them onto every vertex of
          // the material, because the pass has no per-material constant buffer.
          tiled.bumpRgba = std::move(bumpPixels);
          tiled.bumpDeclared = !material.bumpMap.empty();
          tiled.bump2Rgba = std::move(bump2Pixels);
          tiled.bump2Declared = !material.bumpMap2.empty();
          tiled.detailRgba = std::move(detailPixels);
          tiled.detailDeclared = !tiled.detailRgba.empty();
          tiled.detailMode = material.detailBlendMode;
          tiled.detailFactor = material.detailBlendFactor;
          tiled.detailScale = material.detailScale;
          tiled.ssBump = material.ssBump;
          // T96: the two alpha keys reach the renderer as material facts; this is
          // the exit of the jump that used to drop them. The renderer turns them
          // into featureMask bits 8/16 and reports mode=blended|cutout|refused.
          tiled.translucent = material.translucent;
          tiled.additive = material.additive;
          tiled.alphaTest = material.alphaTest;
          tiled.alphaTestReference = alphaTestReference;
          tiled.decal = material.decal;
          tiled.noCull = material.noCull;
          if (material.translucent) ++fetchTranslucentTiled;
          if (material.alphaTest) ++fetchAlphaTestTiled;
          // R2: the uv matrix this material asks for, carried with the tile so the
          // vertex walk can apply it. Only a transform the parser read reaches here;
          // an unreadable one never got this far (it was refused by name above).
          tiled.baseTextureTransform = material.baseTextureTransformParsed;
          tiled.baseTransformCenter[0] = material.baseTextureTransformCenter[0];
          tiled.baseTransformCenter[1] = material.baseTextureTransformCenter[1];
          tiled.baseTransformScale[0] = material.baseTextureTransformScale[0];
          tiled.baseTransformScale[1] = material.baseTextureTransformScale[1];
          tiled.baseTransformRotate = material.baseTextureTransformRotate;
          tiled.baseTransformTranslate[0] = material.baseTextureTransformTranslate[0];
          tiled.baseTransformTranslate[1] = material.baseTextureTransformTranslate[1];
          worldTextures.push_back(std::move(tiled));
        }
      }
      traceFmt("gpu: world material-fetch distinct=%zu tiled=%zu capped=%zu vmtMissing=%zu vmtNoBase=%zu vmtUnparsable=%zu waterShader=%zu vtfMissing=%zu vtfTooLarge=%zu decodeEmpty=%zu maxWidth=%zu maxHeight=%zu fromPakfile=%zu downscaled=%zu blendFirst=%zu blendLastRank=%zu blendCapped=%zu patchDeclared=%zu patchResolved=%zu patchUnparsable=%zu transformRefused=%zu transformApplied=%zu",
        fetchDistinct, fetchTiled, fetchCapped, fetchVmtMissing, fetchVmtNoBase, fetchVmtUnparsable,
        fetchWaterShader, fetchVtfMissing,
        fetchVtfTooLarge, fetchDecodeEmpty, fetchMaxWidth, fetchMaxHeight, fetchFromPakfile, fetchDownscaled,
        fetchBlendFirst, fetchBlendLastRank, fetchBlendCapped, fetchPatchDeclared, fetchPatchResolved, fetchPatchUnparsable, fetchTransformRefused,
        fetchTransformApplied);
      // T96: the aggregate, in one line: what was declared, what got a tile, and
      // the pass-level aggregate the renderer was handed. `declared=3 tiled=0`
      // is the state that used to be invisible.
      traceFmt("gpu: world alpha-fetch declared=%zu translucent=%zu alphatest=%zu tiledTranslucent=%zu tiledAlphatest=%zu aggregateTranslucent=%d aggregateAlphatest=%d",
        fetchAlphaDeclared, fetchTranslucentDeclared, fetchAlphaTestDeclared,
        fetchTranslucentTiled, fetchAlphaTestTiled,
        mapMaterialParams.translucent ? 1 : 0, mapMaterialParams.alphaTest ? 1 : 0);
      traceFmt("gpu: world blend-fetch declared=%zu resolved=%zu refused=%zu disabled=%zu resampled=%zu modulateDeclared=%zu modulateResolved=%zu modulateRefused=%zu",
        fetchBlendDeclared, fetchBlendResolved, fetchBlendRefused, fetchBlendDisabled, fetchBlendResampled,
        fetchModulateDeclared, fetchModulateResolved, fetchModulateRefused);
      // T27: one line per layer, and the switches in it, so a reader can tell
      // "the switch was off" from "the switch was on and the resource was not
      // there" without diffing two traces. The mode histogram is on the detail
      // line because TextureCombine's branch is chosen by it: two detail layers
      // at different modes do not draw the same picture.
      {
        std::string detailModes;
        for (const auto& entry : detailModeCounts) {
          if (!detailModes.empty()) detailModes += ",";
          detailModes += std::to_string(entry.first) + "x" + std::to_string(entry.second);
        }
        if (detailModes.empty()) detailModes = "-";
        traceFmt("gpu: world feature-fetch bumpSwitch=%d bumpDeclared=%zu bumpResolved=%zu"
          " bumpMissing=%zu bumpSsBump=%zu bump2Switch=%d bump2Declared=%zu bump2Resolved=%zu"
          " bump2Missing=%zu bump2SsBump=%zu bump2Forced=%zu detailSwitch=%d detailDeclared=%zu"
          " detailResolved=%zu detailNoVmt=%zu detailNoBase=%zu detailVtfMissing=%zu"
          " detailModeRefused=%zu detailForced=%zu detailModes=%s",
          materialBumpEnabled ? 1 : 0, fetchBumpDeclared, fetchBumpResolved, fetchBumpMissing,
          fetchBumpSsBump, bump2Enabled ? 1 : 0, fetchBump2Declared, fetchBump2Resolved,
          fetchBump2Missing, fetchBump2SsBump, fetchBump2Forced, detailEnabled ? 1 : 0,
          fetchDetailDeclared, fetchDetailResolved,
          fetchDetailNoVmt, fetchDetailNoBase, fetchDetailVtfMissing, fetchDetailModeRefused,
          fetchDetailForced, detailModes.c_str());
      }
      // T21: what the PRE-T19 order would have done with the same materials.
      // The old comparator compared the pair's second field -- the material
      // NAME -- and therefore accepted materials in reverse alphabetical order
      // until `accepted.size()` reached 64. Reconstructing that order here is
      // what lets the trace say, for a face whose pixels moved, whether the
      // movement is a surface the old ceiling dropped (an expected newly
      // covered surface) or a surface that was already textured (a material
      // selection or sampling finding). Counting only materials that resolve
      // is deliberate: the old cap was checked after validation, so a missing
      // VMT did not consume a slot.
      {
        std::vector<std::string> oldOrder;
        oldOrder.reserve(worldMaterialChain.size());
        for (const auto& entry : worldMaterialChain) oldOrder.push_back(entry.first);
        std::sort(oldOrder.begin(), oldOrder.end(), [](const std::string& l, const std::string& r) {
          return l > r;
        });
        std::size_t accepted = 0;
        for (const auto& name : oldOrder) {
          auto found = worldMaterialChain.find(name);
          if (found == worldMaterialChain.end() || found->second.reason != "tiled") continue;
          found->second.oldOrderAccepted = ++accepted;
          found->second.beyondOldCap = accepted > 64;
        }
      }
    }
    if (!displayVtf.empty()) {
      tf2::native::VtfTexture texture;
      if (texture.parse(displayVtf) && !(displayRgba = texture.decodeRgba(displayVtf)).empty()) {
        displayWidth = texture.header().width;
        displayHeight = texture.header().height;
      }
    }
    // Entity model paint, stage one: resolve every material slot the model's
    // LOD0 runs actually use, for BOTH skin families. The slot comes from the
    // mesh table (bodyPart, model, mesh -> material slot), then the skin family
    // table maps it to the texture slot for red (family 0) and blu (family 1).
    // This replaces the "first candidate of slot 0" guess that painted all nine
    // classes with their slot-0 texture -- for heavy and spy that slot is the
    // HEAD, so the body wore a head.
    //
    // The pixels stay unread here; reloadGpuResources decodes and uploads one
    // model at a time so the RGBA buffers are not all alive at once.
    const auto paintRead = [&](const std::string& resource) {
      return lookupCached(resource).bytes;
    };
    // The BSP pakfile reader is now registered. Custom map models often exist
    // only there, so the installation-only demo precache loader cannot supply them.
    if (assets.valid()) {
      std::map<std::string, std::size_t> pathFrequency;
      for (const auto& prop : displayMap.staticProps) ++pathFrequency[tf2::native::normalizeModelPath(prop.modelPath)];
      staticPropModelCandidates = pathFrequency.size();
      for (const auto& precache : demoNetworkSummary.modelPrecache) {
        const auto path = tf2::native::normalizeModelPath(precache.second);
        if (path.rfind("models/props", 0) == 0 || path.rfind("models/models/props", 0) == 0
            || path.rfind("models/effects/cappoint", 0) == 0
            || path.rfind("models/buildables/", 0) == 0
            || path.rfind("models/items/medkit", 0) == 0
            || path.rfind("models/items/ammopack", 0) == 0) {
          mapNetworkModelPaths.insert(path);
          pathFrequency.emplace(path, 0);
          if (path.rfind("models/buildables/sentry", 0) == 0) {
            pathFrequency.emplace(sentryShieldPath, 0);
          }
        }
      }
      std::vector<std::pair<std::string, std::size_t>> rankedPaths(pathFrequency.begin(), pathFrequency.end());
      for (const auto index : demoNetworkSummary.projectileModelIndices) {
        const auto model = demoNetworkSummary.modelPrecache.find(index);
        if (model == demoNetworkSummary.modelPrecache.end()) continue;
        const auto path = tf2::native::normalizeModelPath(model->second);
        if (projectileModelPaths.insert(path).second && !pathFrequency.count(path)) {
          rankedPaths.emplace_back(path, 0);
        }
      }
      std::sort(rankedPaths.begin(), rankedPaths.end(), [](const auto& left, const auto& right) {
        const bool leftBuilding = left.first.rfind("models/buildables/", 0) == 0;
        const bool rightBuilding = right.first.rfind("models/buildables/", 0) == 0;
        if (leftBuilding != rightBuilding) return leftBuilding;
        if (left.second != right.second) return left.second > right.second;
        return left.first < right.first;
      });
      {
        std::vector<std::string> missingRankedPaths;
        std::size_t budgetProbe = 0;
        for (const auto& candidate : rankedPaths) {
          if (budgetProbe >= renderer.mapStaticPropMeshCapacityLimit) break;
          ++budgetProbe;
          if (!preparedMap.prebuiltStaticProps.count(candidate.first)) {
            missingRankedPaths.push_back(candidate.first);
          }
        }
        if (!missingRankedPaths.empty()) {
          std::vector<PrebuiltStaticPropModel> builtMissing(missingRankedPaths.size());
          runParallelRange(missingRankedPaths.size(), [&](std::size_t, std::size_t begin, std::size_t end) {
            std::unordered_map<std::string, std::vector<std::uint8_t>> localReadCache;
            const auto threadRead = [&](const std::string& res) -> std::vector<std::uint8_t> {
              if (const auto cached = assetLookupCache.find(res); cached != assetLookupCache.end()) {
                return cached->second.bytes;
              }
              auto it = localReadCache.find(res);
              if (it != localReadCache.end()) return it->second;
              return localReadCache.emplace(res, assetChain.lookup(res).bytes).first->second;
            };
            for (std::size_t i = begin; i < end; ++i) {
              auto& out = builtMissing[i];
              const auto& propPath = missingRankedPaths[i];
              out.inspection = tf2::native::ModelLoader::inspectResources(propPath, threadRead);
              if (!out.inspection.renderableResourceSet || !out.inspection.metadata.valid) continue;
              out.meshOk = tf2::native::ModelLoader::buildBindPoseMeshLod0(
                out.inspection.metadata, out.meshError);
              if (!out.meshOk || out.inspection.metadata.bindPoseVertices.size() < 3) continue;
              out.runsOk = tf2::native::ModelLoader::buildMaterialRuns(
                out.inspection.metadata, out.runs, out.runsError, true);
            }
          });
          for (std::size_t i = 0; i < missingRankedPaths.size(); ++i) {
            preparedMap.prebuiltStaticProps.emplace(missingRankedPaths[i], std::move(builtMissing[i]));
          }
        }
      }
      for (const auto& candidate : rankedPaths) {
        if (staticPropMeshes.size() >= renderer.mapStaticPropMeshCapacityLimit) break;
        const auto preIt = preparedMap.prebuiltStaticProps.find(candidate.first);
        if (preIt != preparedMap.prebuiltStaticProps.end()) {
          auto& pre = preIt->second;
          if (!pre.inspection.renderableResourceSet || !pre.inspection.metadata.valid) {
            traceFmt("map: static-prop model-refused path=%s stage=resources mdl=%d vvd=%d vtx=%d",
              candidate.first.c_str(), pre.inspection.mdl.signatureValid ? 1 : 0,
              pre.inspection.vvd.signatureValid ? 1 : 0, pre.inspection.vtx.signatureValid ? 1 : 0);
            continue;
          }
          if (!pre.meshOk || pre.inspection.metadata.bindPoseVertices.size() < 3) {
            traceFmt("map: static-prop model-refused path=%s stage=mesh reason=%s",
              candidate.first.c_str(), pre.meshError.empty() ? "empty LOD0" : pre.meshError.c_str());
            continue;
          }
          PreparedEntityMesh prepared;
          prepared.path = candidate.first;
          prepared.cacheKey = "bsp-static:" + tf2::native::normalizeModelPath(candidate.first)
            + "#" + std::to_string(pre.inspection.metadata.checksum);
          prepared.vertices = std::move(pre.inspection.metadata.bindPoseVertices);
          if (projectileModelPaths.count(candidate.first) != 0) {
            tf2::native::AnimationInputStatus projStatus = tf2::native::AnimationInputStatus::ModelMissing;
            std::string projReason;
            const auto* projBinding = animationBindings.resolve(candidate.first, projStatus, projReason);
            if (projBinding != nullptr && !projBinding->anims.sequences.empty()) {
              int idleSeq = 0;
              for (std::size_t sq = 0; sq < projBinding->anims.sequences.size(); ++sq) {
                std::string lowerName = projBinding->anims.sequences[sq].label;
                for (char& ch : lowerName) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                if (lowerName == "idle" || lowerName == "ref") {
                  idleSeq = static_cast<int>(sq);
                  break;
                }
              }
              tf2::native::AnimationSampleRequest req;
              req.sequence = idleSeq;
              req.hasCycle = true;
              req.cycle = 0.0f;
              req.tick = 0;
              req.tickRate = 66.66667f;
              const auto projPose = tf2::native::buildAnimationSkinMatrices(projBinding, req);
              if (!projPose.bindPose && !projPose.skinMatrices.empty()) {
                for (auto& vertex : prepared.vertices) {
                  float px = 0.0f, py = 0.0f, pz = 0.0f;
                  float nx = 0.0f, ny = 0.0f, nz = 0.0f;
                  const std::uint8_t count = std::min<std::uint8_t>(vertex.boneCount, 3u);
                  float totalW = 0.0f;
                  for (std::uint8_t bi = 0; bi < count; ++bi) {
                    const std::uint8_t bone = vertex.boneIndices[bi];
                    const float w = vertex.weights[bi];
                    if (w <= 0.0f || bone >= projPose.skinMatrices.size()) continue;
                    const auto& m = projPose.skinMatrices[bone];
                    px += w * (m[0] * vertex.position[0] + m[4] * vertex.position[1] + m[8] * vertex.position[2] + m[12]);
                    py += w * (m[1] * vertex.position[0] + m[5] * vertex.position[1] + m[9] * vertex.position[2] + m[13]);
                    pz += w * (m[2] * vertex.position[0] + m[6] * vertex.position[1] + m[10] * vertex.position[2] + m[14]);
                    nx += w * (m[0] * vertex.normal[0] + m[4] * vertex.normal[1] + m[8] * vertex.normal[2]);
                    ny += w * (m[1] * vertex.normal[0] + m[5] * vertex.normal[1] + m[9] * vertex.normal[2]);
                    nz += w * (m[2] * vertex.normal[0] + m[6] * vertex.normal[1] + m[10] * vertex.normal[2]);
                    totalW += w;
                  }
                  if (totalW > 0.0f && std::isfinite(px) && std::isfinite(py) && std::isfinite(pz)) {
                    vertex.position[0] = px;
                    vertex.position[1] = py;
                    vertex.position[2] = pz;
                    const float nLen = std::sqrt(nx * nx + ny * ny + nz * nz);
                    if (nLen > 1e-6f && std::isfinite(nLen)) {
                      vertex.normal[0] = nx / nLen;
                      vertex.normal[1] = ny / nLen;
                      vertex.normal[2] = nz / nLen;
                    }
                  }
                }
              }
            }
          }
          if (!pre.runsOk) {
            traceFmt("map: static-prop model-refused path=%s stage=material-runs reason=%s",
              candidate.first.c_str(), pre.runsError.c_str());
            continue;
          }
          prepared.runs = std::move(pre.runs);
          prepared.skinFamilies = std::move(pre.inspection.metadata.skinFamilies);
          prepared.textureCandidates = std::move(pre.inspection.metadata.textureCandidates);
          stagePreparedMesh(prepared);
          staticPropMeshByPath[candidate.first] = staticPropMeshes.size();
          if (candidate.first.rfind("models/buildables/", 0) == 0) {
            for (const auto& attachment : pre.inspection.metadata.attachments) {
              if (attachment.name == "sapper" && attachment.bone >= 0) {
                sapperAttachments.emplace(candidate.first, attachment);
              }
              if ((attachment.name == "laser_origin" || attachment.name == "muzzle"
                   || attachment.name == "muzzle_l" || attachment.name == "rocket_l")
                  && attachment.bone >= 0 && candidate.first.rfind("models/buildables/sentry", 0) == 0) {
                sentryLaserAttachments.emplace(candidate.first + ":" + attachment.name, attachment);
              }
            }
          }
          staticPropMeshes.push_back(std::move(prepared));
          continue;
        }
        auto inspection = tf2::native::ModelLoader::inspectResources(candidate.first, paintRead);
        if (!inspection.renderableResourceSet || !inspection.metadata.valid) {
          traceFmt("map: static-prop model-refused path=%s stage=resources mdl=%d vvd=%d vtx=%d",
            candidate.first.c_str(), inspection.mdl.signatureValid ? 1 : 0,
            inspection.vvd.signatureValid ? 1 : 0, inspection.vtx.signatureValid ? 1 : 0);
          continue;
        }
        std::string error;
        if (!tf2::native::ModelLoader::buildBindPoseMeshLod0(inspection.metadata, error)
            || inspection.metadata.bindPoseVertices.size() < 3) {
          traceFmt("map: static-prop model-refused path=%s stage=mesh reason=%s",
            candidate.first.c_str(), error.empty() ? "empty LOD0" : error.c_str());
          continue;
        }
        PreparedEntityMesh prepared;
        prepared.path = candidate.first;
        prepared.cacheKey = "bsp-static:" + tf2::native::normalizeModelPath(candidate.first)
          + "#" + std::to_string(inspection.metadata.checksum);
        prepared.vertices = std::move(inspection.metadata.bindPoseVertices);
        // Rigidly bake each projectile model's MDL idle/bind bone matrices into
        // its unskinned LOD0 vertices so authored axes (e.g. w_rocket.mdl -Y nose)
        // align with Source +X forward before world AngleMatrix placement.
        if (projectileModelPaths.count(candidate.first) != 0) {
          tf2::native::AnimationInputStatus projStatus = tf2::native::AnimationInputStatus::ModelMissing;
          std::string projReason;
          const auto* projBinding = animationBindings.resolve(candidate.first, projStatus, projReason);
          if (projBinding != nullptr && !projBinding->anims.sequences.empty()) {
            int idleSeq = 0;
            for (std::size_t sq = 0; sq < projBinding->anims.sequences.size(); ++sq) {
              std::string lowerName = projBinding->anims.sequences[sq].label;
              for (char& ch : lowerName) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
              if (lowerName == "idle" || lowerName == "ref") {
                idleSeq = static_cast<int>(sq);
                break;
              }
            }
            tf2::native::AnimationSampleRequest req;
            req.sequence = idleSeq;
            req.hasCycle = true;
            req.cycle = 0.0f;
            req.tick = 0;
            req.tickRate = 66.66667f;
            const auto projPose = tf2::native::buildAnimationSkinMatrices(projBinding, req);
            if (!projPose.bindPose && !projPose.skinMatrices.empty()) {
              for (auto& vertex : prepared.vertices) {
                float px = 0.0f, py = 0.0f, pz = 0.0f;
                float nx = 0.0f, ny = 0.0f, nz = 0.0f;
                const std::uint8_t count = std::min<std::uint8_t>(vertex.boneCount, 3u);
                float totalW = 0.0f;
                for (std::uint8_t bi = 0; bi < count; ++bi) {
                  const std::uint8_t bone = vertex.boneIndices[bi];
                  const float w = vertex.weights[bi];
                  if (w <= 0.0f || bone >= projPose.skinMatrices.size()) continue;
                  const auto& m = projPose.skinMatrices[bone];
                  px += w * (m[0] * vertex.position[0] + m[4] * vertex.position[1] + m[8] * vertex.position[2] + m[12]);
                  py += w * (m[1] * vertex.position[0] + m[5] * vertex.position[1] + m[9] * vertex.position[2] + m[13]);
                  pz += w * (m[2] * vertex.position[0] + m[6] * vertex.position[1] + m[10] * vertex.position[2] + m[14]);
                  nx += w * (m[0] * vertex.normal[0] + m[4] * vertex.normal[1] + m[8] * vertex.normal[2]);
                  ny += w * (m[1] * vertex.normal[0] + m[5] * vertex.normal[1] + m[9] * vertex.normal[2]);
                  nz += w * (m[2] * vertex.normal[0] + m[6] * vertex.normal[1] + m[10] * vertex.normal[2]);
                  totalW += w;
                }
                if (totalW > 0.0f && std::isfinite(px) && std::isfinite(py) && std::isfinite(pz)) {
                  vertex.position[0] = px;
                  vertex.position[1] = py;
                  vertex.position[2] = pz;
                  const float nLen = std::sqrt(nx * nx + ny * ny + nz * nz);
                  if (nLen > 1e-6f && std::isfinite(nLen)) {
                    vertex.normal[0] = nx / nLen;
                    vertex.normal[1] = ny / nLen;
                    vertex.normal[2] = nz / nLen;
                  }
                }
              }
            }
          }
        }
        if (!tf2::native::ModelLoader::buildMaterialRuns(inspection.metadata, prepared.runs, error, true)) {
          traceFmt("map: static-prop model-refused path=%s stage=material-runs reason=%s",
            candidate.first.c_str(), error.c_str());
          continue;
        }
        prepared.skinFamilies = std::move(inspection.metadata.skinFamilies);
        prepared.textureCandidates = std::move(inspection.metadata.textureCandidates);
        stagePreparedMesh(prepared);
        staticPropMeshByPath[candidate.first] = staticPropMeshes.size();
        if (candidate.first.rfind("models/buildables/", 0) == 0) {
          for (const auto& attachment : inspection.metadata.attachments) {
            if (attachment.name == "sapper" && attachment.bone >= 0) {
              sapperAttachments.emplace(candidate.first, attachment);
            }
            if ((attachment.name == "laser_origin" || attachment.name == "muzzle"
                 || attachment.name == "muzzle_l" || attachment.name == "rocket_l")
                && attachment.bone >= 0 && candidate.first.rfind("models/buildables/sentry", 0) == 0) {
              sentryLaserAttachments.emplace(candidate.first + ":" + attachment.name, attachment);
            }
          }
        }
        staticPropMeshes.push_back(std::move(prepared));
      }
      for (const auto& entry : staticPropMeshByPath) {
        const auto count = pathFrequency.find(entry.first);
        if (count != pathFrequency.end() && count->second > 0) ++staticPropModelsPrepared;
      }
    }
    traceFmt("map: static-props available=%d instances=%zu modelCandidates=%zu modelsPrepared=%zu modelBudget=%zu reason=%s",
      displayMap.staticPropsAvailable ? 1 : 0, displayMap.staticProps.size(),
      staticPropModelCandidates, staticPropModelsPrepared, renderer.mapStaticPropMeshCapacityLimit,
      displayMap.staticPropsReason.empty() ? "-" : displayMap.staticPropsReason.c_str());
    traceFmt("map: model-bank networkCandidates=%zu modelsPrepared=%zu meshBudget=%zu projectileCandidates=%zu projectileRows=%zu projectileLimitTick=%d",
      mapNetworkModelPaths.size(), staticPropMeshes.size(), renderer.mapStaticPropMeshCapacityLimit,
      projectileModelPaths.size(), demoNetworkSummary.projectileModelRows,
      demoNetworkSummary.projectileModelLimitTick);
    g_overlayPaintedModels = 0;
    g_overlayPaintedSlots = 0;
    g_staticPropPaintedModels = 0;
    g_staticPropPaintedSlots = 0;
    const auto paintModels = [&](std::vector<PreparedEntityMesh>& models, int category) {
      struct ParallelPaintResult {
        bool hasSkipTrace = false;
        struct UnresolvedEntry {
          std::uint32_t family = 0;
          std::uint32_t slot = 0;
          std::string reason;
        };
        std::vector<UnresolvedEntry> unresolved;
        std::vector<PreparedEntityMesh::PaintedSlot> paintedSlots;
      };
      std::vector<ParallelPaintResult> paintResults(models.size());
      runParallelRange(models.size(), [&](std::size_t, std::size_t begin, std::size_t end) {
        std::unordered_map<std::string, std::vector<std::uint8_t>> localVmtCache;
        const auto threadPaintRead = [&](const std::string& resource) -> std::vector<std::uint8_t> {
          if (const auto cached = assetLookupCache.find(resource); cached != assetLookupCache.end()) {
            return cached->second.bytes;
          }
          auto it = localVmtCache.find(resource);
          if (it != localVmtCache.end()) return it->second;
          return localVmtCache.emplace(resource, assetChain.lookup(resource).bytes).first->second;
        };
        for (std::size_t m = begin; m < end; ++m) {
          const auto& prepared = models[m];
          auto& out = paintResults[m];
          if (!prepared.skinFamilies.available) {
            out.hasSkipTrace = true;
            continue;
          }
          std::set<std::uint32_t> slots;
          for (const auto& run : prepared.runs) slots.insert(run.materialSlot);
          const std::uint32_t familyCount = prepared.priority == tf2::native::EntityMeshPriority::WorldProp
            ? std::max(1u, prepared.skinFamilies.skinFamilyCount)
            : (prepared.priority == tf2::native::EntityMeshPriority::HeldWeapon ? tf2::native::selectableWeaponSkinFamilyCount(prepared.skinFamilies) : tf2::native::selectableSkinFamilyCount(prepared.skinFamilies));
          struct BaseSlotSig { std::string vtf; std::string secondVtf; std::uint32_t flags = 0u; };
          std::unordered_map<std::uint32_t, BaseSlotSig> baseSlotByMat;
          for (std::uint32_t family = 0; family < familyCount; ++family) {
            for (const auto slot : slots) {
              tf2::native::MaterialSlotResolution resolution;
              if (!tf2::native::resolveMaterialSlot(prepared.skinFamilies, prepared.textureCandidates,
                    family, static_cast<std::int32_t>(slot), threadPaintRead, resolution)) {
                out.unresolved.push_back({family, slot, std::move(resolution.reason)});
                continue;
              }
              PreparedEntityMesh::PaintedSlot painted;
              painted.materialSlot = slot;
              painted.skinFamily = family;
              painted.vmtPath = std::move(resolution.vmtPath);
              painted.vtfPath = std::move(resolution.vtfPath);
              if (category == 2 || prepared.priority == tf2::native::EntityMeshPriority::WorldProp) {
                painted.materialFlags = (resolution.alphaTest ? 16u : 0u)
                  | (resolution.translucent ? 8u : 0u) | (resolution.noCull ? 256u : 0u)
                  | (resolution.additive ? 64u : 0u) | (resolution.unlit ? 512u : 0u)
                  | (resolution.modulate ? 1024u : 0u) | (resolution.modulate2x ? 2048u : 0u);
                painted.secondVtfPath = std::move(resolution.secondVtfPath);
                painted.proxy = resolution.proxy;
              }
              if (family == 0u) {
                baseSlotByMat[slot] = {painted.vtfPath, painted.secondVtfPath, painted.materialFlags};
              } else {
                const auto baseIt = baseSlotByMat.find(slot);
                if (baseIt != baseSlotByMat.end()
                    && baseIt->second.vtf == painted.vtfPath
                    && baseIt->second.secondVtf == painted.secondVtfPath
                    && baseIt->second.flags == painted.materialFlags) {
                  continue;
                }
              }
              out.paintedSlots.push_back(std::move(painted));
            }
          }
        }
      });
      for (std::size_t m = 0; m < models.size(); ++m) {
        auto& prepared = models[m];
        auto& out = paintResults[m];
        if (out.hasSkipTrace) {
          traceFmt("gpu: entity paint skipped path=%s reason=skin family table unavailable: %s",
            prepared.path.c_str(), prepared.skinFamilies.reason.c_str());
          continue;
        }
        for (const auto& u : out.unresolved) {
          traceFmt("gpu: entity paint unresolved path=%s family=%u slot=%u reason=%s",
            prepared.path.c_str(), u.family, u.slot, u.reason.c_str());
        }
        if (prepared.path.rfind("models/effects/cappoint", 0) == 0) {
          for (const auto& painted : out.paintedSlots) {
            traceFmt("map: material path=%s slot=%u family=%u shaderFlags=%u second=%s scroll=%d rate=%.3f angle=%.3f sine=%d period=%.3f min=%.3f max=%.3f",
              prepared.path.c_str(), painted.materialSlot, painted.skinFamily, painted.materialFlags,
              painted.secondVtfPath.empty() ? "-" : painted.secondVtfPath.c_str(),
              painted.proxy.textureScroll ? 1 : 0, painted.proxy.textureScrollRate,
              painted.proxy.textureScrollAngle, painted.proxy.sineColor ? 1 : 0,
              painted.proxy.sinePeriod, painted.proxy.sineMin, painted.proxy.sineMax);
          }
        }
        prepared.paintedSlots = std::move(out.paintedSlots);
        entityPaintedSlotCountByKey[prepared.cacheKey] =
          static_cast<std::uint32_t>(prepared.paintedSlots.size());
        entityPaintedSlotCountByNormalizedPath[tf2::native::normalizeModelPath(prepared.path)] =
          static_cast<std::uint32_t>(prepared.paintedSlots.size());
        if (!prepared.paintedSlots.empty()) {
          prepared.materialName = prepared.textureCandidates.empty() || prepared.textureCandidates.front().empty()
            ? std::string() : prepared.textureCandidates.front().front();
          prepared.materialVmtPath = prepared.paintedSlots.front().vmtPath;
          prepared.materialVtfPath = prepared.paintedSlots.front().vtfPath;
          if (category == 0) { ++entityMaterialResolvedModels; }
          else if (category == 1) { ++g_overlayPaintedModels; }
          else { ++g_staticPropPaintedModels; }
        }
      }
    };
    paintModels(preparedEntityMeshes, 0);
    paintModels(overlayBindMeshes, 1);
    paintModels(staticPropMeshes, 2);
    for (const auto& overlayPainted : overlayBindMeshes) g_overlayPaintedSlots += overlayPainted.paintedSlots.size();
    for (const auto& propPainted : staticPropMeshes) g_staticPropPaintedSlots += propPainted.paintedSlots.size();
  }
