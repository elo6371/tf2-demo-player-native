#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "asset_lookup.h"
#include "bsp_map.h"
#include "entity_overlay.h"
#include "native_renderer.h"
#include "viewmodel.h"
#include "vmt_material.h"
#include "world_lighting.h"
#include "world_material.h"
#include "world_material_features.h"

namespace tf2::native::frame_trace {

struct WorldDrawTraceContext {
  bool& worldDrawTraceEmitted;
  Renderer& renderer;
  const BspMap& displayMap;
  const std::string& worldSkyReason;
  const std::vector<std::pair<std::string, VmtMaterial>>& worldFetchedMaterials;
  bool mapBumpMapDeclared = false;
  const std::string& mapBumpMapPath;
  bool mapBumpTextureForced = false;
  const std::string& mapMaterialName;
  bool worldBump2Diagnostic = false;
  const std::wstring& worldBump2TextureOverride;
  const std::shared_ptr<std::vector<std::uint8_t>>& mapPakfileBytes;
  const std::shared_ptr<const BspPakfileIndex>& mapPakfileIndex;
  const std::vector<std::size_t>& worldVisKeptIndices;
  const float (&worldVisCameraEye)[3];
  bool textureBudgetMibGiven = false;
  bool worldAtlasFellBack = false;
  const char* worldAtlasFallbackReason = nullptr;
  void (*traceFmt)(const char*, ...) = nullptr;
};

template <typename PersistentSettings, typename LookupCachedFn>
inline void traceWorldDraw(const WorldDrawTraceContext& ctx,
                           const PersistentSettings& persistent,
                           LookupCachedFn&& lookupCached) {
  bool& worldDrawTraceEmitted = ctx.worldDrawTraceEmitted;
  auto& renderer = ctx.renderer;
  const auto& displayMap = ctx.displayMap;
  const auto& worldSkyReason = ctx.worldSkyReason;
  const auto& worldFetchedMaterials = ctx.worldFetchedMaterials;
  const bool mapBumpMapDeclared = ctx.mapBumpMapDeclared;
  const auto& mapBumpMapPath = ctx.mapBumpMapPath;
  const bool mapBumpTextureForced = ctx.mapBumpTextureForced;
  const auto& mapMaterialName = ctx.mapMaterialName;
  const bool worldBump2Diagnostic = ctx.worldBump2Diagnostic;
  const auto& worldBump2TextureOverride = ctx.worldBump2TextureOverride;
  const auto& mapPakfileBytes = ctx.mapPakfileBytes;
  const auto& mapPakfileIndex = ctx.mapPakfileIndex;
  const auto& worldVisKeptIndices = ctx.worldVisKeptIndices;
  const auto& worldVisCameraEye = ctx.worldVisCameraEye;
  const bool textureBudgetMibGiven = ctx.textureBudgetMibGiven;
  const auto traceFmt = ctx.traceFmt;
  if (worldDrawTraceEmitted) return;
  worldDrawTraceEmitted = true;
  // T88: the budget again, from the drawn frame rather than from the load. The
  // load line proves what the parser decided; this one proves the frame that
  // was drawn is the one the decision applies to, and it lands in the capture
  // trace where a gate reads frames, not in a startup log nobody keeps.
  traceFmt("gpu: world geometry budget capacity=%zu requested=%zu dropped=%zu"
    " facesDropped=%zu brushFacesDropped=%zu brushModelsDropped=%zu"
    " drawTriangles=%zu state=%s",
    displayMap.triangleCapacity, displayMap.trianglesRequested, displayMap.trianglesDropped,
    displayMap.facesDroppedByBudget, displayMap.brushFacesDroppedByBudget,
    displayMap.brushModelsDroppedByBudget, displayMap.triangles.size(),
    displayMap.trianglesDropped > 0 ? "truncated" : "within");
  const auto sample = renderer.worldMaterialSampleState();
  traceFmt("gpu: world sky state=%s vertices=%u triangles=%u faces=%u draws=%u side=%u"
    " resampled=%d farplane=%d shader=%s reason=%s",
    tf2::native::worldSkyStateName(sample.worldSkyState),
    sample.worldSkyVertexCount, sample.worldSkyTriangles, sample.worldSkyFaces,
    sample.worldSkyDraws, sample.worldSkySide, sample.worldSkyResampled ? 1 : 0,
    sample.worldSkyFarPlane ? 1 : 0,
    sample.worldSkyDedicatedShader ? "dedicated" : (sample.worldSkyDraws ? "world" : "none"),
    worldSkyReason.empty() ? "-" : worldSkyReason.c_str());
  // T29: the world projection's clip planes, in the box unit the matrix takes
  // AND in the map units they mean. uploadWorldGeometry scales the map into a
  // unit box (worldHorizontalScale_ map units per box unit), so a near plane
  // written in box units is a clip distance in MAP units: the shipped 0.05
  // was 611 map units on this map and the room the camera stands in was
  // clipped out of every frame. Read back from the renderer after the draw
  // (this lambda runs once, on the first drawn frame -- the same discipline
  // the sky and water lines here use), so a gate pins what the matrix was
  // built from instead of the constant someone intended.
  {
    const float nearBox = renderer.worldNearPlaneNormalized();
    const float farBox = renderer.worldFarPlaneNormalized();
    const float scale = renderer.worldHorizontalScale();
    const bool haveTransform = std::isfinite(scale) && scale > 0.0f;
    traceFmt("gpu: world clip near=%.8f far=%.6f nearMapUnits=%.2f farMapUnits=%.0f horizontalScale=%.8f state=%s",
      nearBox, farBox,
      haveTransform ? nearBox / scale : -1.0f,
      haveTransform ? farBox / scale : -1.0f,
      scale, haveTransform ? "published" : "no-transform");
    const auto metric = renderer.worldShaderConstants();
    if (haveTransform && metric.valid) {
      traceFmt("gpu: world metric scale=%.9g center=%.9g,%.9g minZ=%.9g spanZ=%.9g",
        scale, renderer.worldCenterX(), renderer.worldCenterY(),
        renderer.worldMinZ(), renderer.worldSpanZ());
      for (int row = 0; row < 4; ++row) {
        traceFmt("gpu: world metric-mvp row=%d values=%.9g,%.9g,%.9g,%.9g", row,
          metric.mvp[row * 4], metric.mvp[row * 4 + 1],
          metric.mvp[row * 4 + 2], metric.mvp[row * 4 + 3]);
      }
    }
  }
  // T2 (2026-10-14): the water surface as a DRAW, read from the renderer
  // after the frame -- the same discipline the sky and vis lines above use.
  // `draws` is set inside the pass itself, so a mutation that deletes the
  // Draw call moves it; the upload line cannot, because it runs first.
  {
    const auto water = renderer.waterSurfaceSampleState();
    traceFmt("gpu: world water state=%s faces=%u triangles=%u draws=%u visible=%d"
      " warp=%d textureBound=%d fallback=%d reflection=%s refraction=%s reason=%s",
      tf2::native::worldWaterSurfaceStateName(water.state),
      water.waterFaces, water.waterTriangles, water.waterDrawCalls,
      water.waterVisible ? 1 : 0, water.waterWarpApplied ? 1 : 0,
      water.waterTextureBound ? 1 : 0, water.waterFallback ? 1 : 0,
      tf2::native::worldWaterSurfaceStateName(water.reflectionState),
      tf2::native::worldWaterSurfaceStateName(water.refractionState),
      water.reason.empty() ? "-" : water.reason.c_str());
  }
  const int cameraCluster = sample.worldVisCameraCluster;
  traceFmt("gpu: world vis cameraCluster=%d visibleFromCamera=%d clusters=%d"
    " clusteredTriangles=%zu hiddenTriangles=%zu withoutCluster=%zu"
    " inputTriangles=%zu drawnTriangles=%zu clipApplied=%d state=%s"
    " eyeMap=(%.1f,%.1f,%.1f) reason=%s",
    cameraCluster,
    cameraCluster >= 0
      ? tf2::native::BspParser::countVisibleClusters(displayMap, cameraCluster) : -1,
    displayMap.visClusterCount,
    sample.worldVisInputTriangles - sample.worldVisTrianglesWithoutCluster,
    sample.worldVisHiddenTriangles, sample.worldVisTrianglesWithoutCluster,
    sample.worldVisInputTriangles, sample.worldVisDrawnTriangles,
    sample.worldVisClipApplied ? 1 : 0,
    tf2::native::worldVisClipStateName(sample.worldVisClipState),
    worldVisCameraEye[0], worldVisCameraEye[1], worldVisCameraEye[2],
    sample.worldVisClipReason.empty() ? "-" : sample.worldVisClipReason.c_str());
  traceFmt("gpu: world cull backfaces=%d mode=%s",
    sample.worldCullBackfaces ? 1 : 0,
    sample.worldCullBackfaces ? "cull-back" : "cull-none");
  traceFmt("gpu: world debug view=%s",
    sample.worldDebugView == tf2::native::kWorldDebugViewPropId ? "prop-id"
      : sample.worldDebugView == 9 ? "entity-id"
      : sample.worldDebugView == 8 ? "entity-coverage"
      : sample.worldDebugView == 7 ? "entity-blend"
      : sample.worldDebugView == 6 ? "uv"
      : sample.worldDebugView == 5 ? "texel"
      : sample.worldDebugView == 4 ? "face-id"
      : sample.worldDebugView == 3 ? "albedo"
      : sample.worldDebugView == 2 ? "depth" : sample.worldDebugView == 1 ? "flat" : "textured");
  // ---- T19: the atlas plan, and the per-material account behind it --------
  // The old reading was one number (`capped=51`) with no names. This is the
  // table that number was hiding: what each material asked for, how much of it
  // the camera's pvs actually reaches, and what the plan did with it. `visible`
  // is computed from the same kept-index list the draw uses, so "this
  // material affects the reference frame" is a count of triangles that
  // survived the clip and not an estimate.
  traceFmt("gpu: world atlas-plan batches=%zu blendBatches=%zu tiled=%zu refused=%zu"
    " malformed=%zu duplicate=%zu budget=%zu translucentRefused=%zu layerBytes=%llu reason=%s",
    sample.worldAtlasBatches, sample.worldAtlasBlendBatches, sample.worldTilesTiled,
    sample.worldTilesRefused, sample.worldTilesRefusedMalformed,
    sample.worldTilesRefusedDuplicate, sample.worldTilesRefusedBudget,
    sample.worldTilesRefusedTranslucent,
    static_cast<unsigned long long>(sample.worldAtlasLayerBytes),
    sample.worldAtlasPlanReason.empty() ? "-" : sample.worldAtlasPlanReason.c_str());
  // ---- D-33b: the budget this plan was priced against, on one line ---------
  // Emitted only when the run asked for more than the baseline extent or forced
  // a budget: the default run's trace is the one the pinned captures were made
  // with, and a new line there is a new trace. `vram=0` means the adapter gave
  // no answer, which is also what makes `budget` fall back to 384 MiB.
  if (persistent.render.textureAtlasMax > 512 || textureBudgetMibGiven || ctx.worldAtlasFellBack) {
    // After a 512 refresh the extent and the budget are the effective 512 / 384, not
    // the values the run asked for: budget is read back from the renderer, and reason
    // names the fallback cause rather than the retry plan's own verdict.
    const char* planReason = sample.worldAtlasPlanReason.empty()
      ? "-" : sample.worldAtlasPlanReason.c_str();
    traceFmt("atlas: vram=%llu budget=%llu max=%u fallback=%u reason=%s",
      static_cast<unsigned long long>(renderer.adapterVideoMemoryBytes() / (1024ull * 1024ull)),
      static_cast<unsigned long long>(renderer.atlasBudgetBytes() / (1024ull * 1024ull)),
      static_cast<unsigned>(renderer.settings().textureAtlasMax),
      ctx.worldAtlasFellBack ? 1u : 0u,
      ctx.worldAtlasFellBack && ctx.worldAtlasFallbackReason ? ctx.worldAtlasFallbackReason : planReason);
  }
  {
    std::unordered_map<std::string, std::size_t> trianglesByMaterial;
    for (const auto& triangle : displayMap.triangles) ++trianglesByMaterial[triangle.material];
    std::unordered_map<std::string, std::size_t> visibleByMaterial;
    for (const std::size_t triangle : worldVisKeptIndices) {
      if (triangle < displayMap.triangles.size()) {
        ++visibleByMaterial[displayMap.triangles[triangle].material];
      }
    }
    for (const auto& row : sample.worldTileTable) {
      traceFmt("gpu: world tile material=%s tris=%zu visible=%zu batch=%d tile=%d"
        " size=%dx%d blend=%d modulate=%d reason=%s",
        row.material.empty() ? "-" : row.material.c_str(),
        trianglesByMaterial[row.material], visibleByMaterial[row.material],
        row.batch, row.tile, row.width, row.height, row.blend ? 1 : 0, row.modulate ? 1 : 0,
        row.reason.c_str());
      // T96: the consumption side for the materials that declare an alpha key.
      // "declared" above is the parser; mode= is what the pass will draw, and
      // refused carries the reason. A gate that sees stage=declared with no
      // mode=blended line has found the old bug's shape.
      if (row.translucent || row.alphaTest) {
        traceFmt("gpu: world alpha material=%s stage=consumed mode=%s reason=%s reference=%.4f",
          row.material.empty() ? "-" : row.material.c_str(),
          row.alphaMode.c_str(), row.alphaReason.c_str(),
          static_cast<double>(row.alphaTestReference));
      }
    }
  }
  // The two cross-pass questions, read from the ledger the draws fill. A
  // zero here is the statement the task asks for; the mutation makes one of
  // them non-zero so the zero can be trusted.
  traceFmt("gpu: world draw branch batchesIndexed=%d indexCount=%u batchDrawCalls=%zu isolated=%d",
    renderer.worldBatchesIndexedAtDraw(), renderer.worldIndexCountAtDraw(),
    renderer.worldBatchDrawCallCount(), renderer.worldIsolatedTriangle());
  traceFmt("gpu: world isolation weaponDrawsWithWorldAtlas=%zu worldDrawsWithWeaponTexture=%zu"
    " slot0Binds=%zu batchDraws=%zu texturedBatchDraws=%zu",
    sample.weaponDrawsWithWorldAtlas, sample.worldDrawsWithWeaponTexture,
    sample.slot0Binds, sample.worldBatchDrawCalls, sample.worldBatchTexturedDrawCalls);
  // T96: the frame side, counted at upload: how many triangles carry the blend
  // bit and the cutout bit, and whether the two device objects exist. The
  // negative control (`$translucent 0`) asserts blendedTriangles == 0 here; the
  // positive one asserts it is non-zero and that the pixels moved.
  traceFmt("gpu: world alpha frame blendedTriangles=%u cutoutTriangles=%u blendedBatches=%u blendState=%d depthWriteOff=%d",
    sample.blendedTriangles, sample.cutoutTriangles, sample.blendedBatches,
    sample.alphaBlendState ? 1 : 0, sample.alphaDepthWriteOff ? 1 : 0);
  // ---- T19: what the materials ask the shader for ------------------------
  // Declared, visible and resolved per feature, with the refusal each one
  // gets. The scan is shared with the probe (world_material_features.cpp), so
  // the gate's numbers and the product's numbers come from one rule.
  {
    std::unordered_map<std::string, std::size_t> visibleByMaterial;
    for (const std::size_t triangle : worldVisKeptIndices) {
      if (triangle < displayMap.triangles.size()) {
        ++visibleByMaterial[displayMap.triangles[triangle].material];
      }
    }
    std::unordered_map<std::string, std::size_t> trianglesByMaterial;
    for (const auto& triangle : displayMap.triangles) ++trianglesByMaterial[triangle.material];
    std::vector<tf2::native::WorldMaterialFeatureInput> inputs;
    inputs.reserve(worldFetchedMaterials.size());
    for (const auto& entry : worldFetchedMaterials) {
      tf2::native::WorldMaterialFeatureInput input;
      input.material = entry.first;
      input.vmt = &entry.second;
      input.triangles = trianglesByMaterial[entry.first];
      input.visibleTriangles = visibleByMaterial[entry.first];
      inputs.push_back(std::move(input));
    }
    tf2::native::WorldFeatureResolvers resolvers;
    // T24: the scan's resource lookup must search the same stores the world
    // material fetch does. It used to read only the AssetStoreChain (loose +
    // global VPKs), while pl_odyssey ships 9 of its 44 `$bumpmap` VTFs in the
    // map's own pakfile -- so the ledger reported `missing=9` for textures
    // that are present, and the refusal sentence blamed absence instead of
    // the one-slot limitation. Measured with
    // `lighting_semantics_probe --list-bump`: chainMissing=9, pakfileOnly=9,
    // absent=0.
    const auto readFeatureResource = [&](const std::string& path) {
      std::vector<std::uint8_t> bytes = lookupCached(path).bytes;
      if (bytes.empty() && mapPakfileBytes && !mapPakfileBytes->empty()) {
        std::vector<std::uint8_t> packed;
        const bool ok = (mapPakfileIndex && mapPakfileIndex->valid())
          ? mapPakfileIndex->readEntry(*mapPakfileBytes, path, packed, nullptr)
          : tf2::native::bspPakfileEntry(*mapPakfileBytes, path, packed, nullptr);
        if (ok) bytes = std::move(packed);
      }
      return bytes;
    };
    resolvers.resourceExists = [&](const std::string& path) {
      return !readFeatureResource(path).empty();
    };
    resolvers.readResource = [&](const std::string& path) {
      return readFeatureResource(path);
    };
    const auto features = tf2::native::scanWorldMaterialFeatures(inputs, resolvers);
    traceFmt("gpu: world features %s", features.summary.c_str());
    const auto emitFeature = [&](const char* name, const tf2::native::WorldMaterialFeatureCount& count) {
      if (count.declared == 0) {
        traceFmt("gpu: world feature feature=%s declared=0 visible=0 resolved=0 missing=0"
          " first=- resource=- reason=-", name);
        return;
      }
      traceFmt("gpu: world feature feature=%s declared=%zu visible=%zu resolved=%zu missing=%zu"
        " first=%s resource=%s reason=%s", name, count.declared, count.visibleDeclared,
        count.resourcesResolved, count.resourcesMissing,
        count.firstMaterial.empty() ? "-" : count.firstMaterial.c_str(),
        count.firstResource.empty() ? "-" : count.firstResource.c_str(),
        count.reason.empty() ? "-" : count.reason.c_str());
    };
    emitFeature("bumpmap", features.bumpMap);
    emitFeature("bumpmap2", features.bumpMap2);
    emitFeature("ssbump", features.ssBump);
    emitFeature("detail", features.detail);
    traceFmt("gpu: world feature-detail distinctBumpPaths=%zu detailTypesRead=%zu firstDetailType=%s",
      features.distinctBumpPaths, features.detailTypesRead,
      features.firstDetailType.empty() ? "-" : features.firstDetailType.c_str());
    // ---- T24: the lighting controls, one row each -----------------------
    // The four feature rows above say what the materials ask for. These six
    // say what the pass does about it, including the three pass switches that
    // have no VMT key (dynamicLighting, specular, bump) and the two values
    // that decide whether a switch reached a constant: `requested` is the
    // settings field, `effective` is the value the shader was given.
    tf2::native::WorldLightingPassState passState;
    // The sample is re-read here rather than carried from the draw block:
    // `worldMaterialSampleState()` reports the constants the last draw
    // uploaded, and this block is outside that block's scope. Reading it at
    // the point of use is what keeps the trace's `effective` from being a
    // copy of an earlier frame.
    const auto lightingSample = renderer.worldMaterialSampleState();
    passState.dynamicLightingRequested = renderer.settings().dynamicLighting;
    passState.dynamicLightingEffective = lightingSample.dynamicLightingMode;
    passState.specularRequested = renderer.settings().specular;
    passState.specularEffective = lightingSample.specularMode;
    passState.bumpRequested = renderer.settings().bumpMapping;
    passState.bumpEffective = lightingSample.bumpMode;
    passState.bumpOwnerDeclared = mapBumpMapDeclared;
    passState.bumpOwnerMaterial = mapMaterialName;
    passState.bumpOwnerTexture = mapBumpMapPath;
    passState.bumpTextureSource = mapBumpMapPath.empty() ? "none"
      : (mapBumpTextureForced ? "forced" : "material");
    // T27: the per-material feature path. `effective` comes from the renderer's
    // post-upload state (atlas present AND a vertex bit set), never from the
    // settings field -- that is the whole point of the split.
    passState.materialBumpRequested = renderer.settings().materialBump;
    passState.materialBumpEffective = lightingSample.materialBumpMode;
    passState.materialBumpMaterials = lightingSample.bumpFeature.materials;
    passState.bump2Requested = renderer.settings().bumpMap2;
    passState.bump2Effective = lightingSample.bump2Mode;
    passState.bump2Materials = lightingSample.bump2Feature.materials;
    passState.bump2Diagnostic = worldBump2Diagnostic;
    // The 4 `$ssbump` materials have no layer-1 normal for the lerp to start
    // from; under the diagnostic they lerp onto the base the frame already
    // computed. The count comes from the same parse the feature rows used.
    passState.bump2DiagnosticBase = worldBump2Diagnostic ? features.bumpMap2SsBump : 0;
    // With an override in hand every effective layer-2 tile sampled it (the
    // fetch takes the override branch before it looks at the material's own
    // VTF), so the forced count is the effective count. With no override it is
    // zero by construction, which is what makes the ledger able to say "layer
    // 2 drew, and it drew from a diagnostic texture" as one sentence.
    passState.bump2Forced = worldBump2TextureOverride.empty()
      ? 0 : lightingSample.bump2Feature.materials;
    passState.detailRequested = renderer.settings().detailLayer;
    passState.detailEffective = lightingSample.detailMode;
    passState.detailMaterials = lightingSample.detailFeature.materials;
    const auto lighting = tf2::native::scanWorldLightingSemantics(inputs, resolvers, passState);
    traceFmt("gpu: world lighting dynamic=%d specular=%d bump=%d requestedDynamic=%d"
      " requestedSpecular=%d requestedBump=%d bumpOwner=%s bumpTexture=%s bumpTextureSource=%s"
      " bumpOwnerDeclared=%d",
      lightingSample.dynamicLightingMode ? 1 : 0, lightingSample.specularMode ? 1 : 0,
      lightingSample.bumpMode ? 1 : 0, renderer.settings().dynamicLighting ? 1 : 0,
      renderer.settings().specular ? 1 : 0, renderer.settings().bumpMapping ? 1 : 0,
      mapMaterialName.empty() ? "-" : mapMaterialName.c_str(),
      mapBumpMapPath.empty() ? "-" : mapBumpMapPath.c_str(),
      passState.bumpTextureSource.c_str(),
      mapBumpMapDeclared ? 1 : 0);
    traceFmt("gpu: world lighting-summary %s", lighting.summary.c_str());
    // T27: what reached the vertex buffer, per feature. These are the numbers
    // between "the material asked" (the feature-fetch line) and "a pixel
    // moved" (the capture): a tile in the atlas with no vertex bit is a
    // texture nothing samples, and a bit with no tile would sample the
    // filler. `*Enabled` here is the renderer's own flag, so a caller that set
    // the switch and skipped the upload reads as 0 rather than as on.
    traceFmt("gpu: world feature-apply bump enabled=%d tiles=%zu materials=%zu vertices=%zu"
      " bump2 enabled=%d tiles=%zu materials=%zu vertices=%zu weights=%zu(%.3f..%.3f)"
      " detail enabled=%d tiles=%zu materials=%zu vertices=%zu",
      lightingSample.bumpFeature.enabled ? 1 : 0, lightingSample.bumpFeature.tiles,
      lightingSample.bumpFeature.materials, lightingSample.bumpFeature.vertices,
      lightingSample.bump2Feature.enabled ? 1 : 0, lightingSample.bump2Feature.tiles,
      lightingSample.bump2Feature.materials, lightingSample.bump2Feature.vertices,
      lightingSample.bump2Feature.bump2DistinctWeights,
      static_cast<double>(lightingSample.bump2Feature.bump2WeightMin),
      static_cast<double>(lightingSample.bump2Feature.bump2WeightMax),
      lightingSample.detailFeature.enabled ? 1 : 0, lightingSample.detailFeature.tiles,
      lightingSample.detailFeature.materials, lightingSample.detailFeature.vertices);
    for (const auto& control : lighting.controls) {
      traceFmt("gpu: world lighting-control control=%s kind=%s state=%s declared=%zu visible=%zu"
        " resolved=%zu missing=%zu materials=%zu triangles=%zu requested=%d effective=%d"
        " parsed=%d first=%s resource=%s reason=%s",
        control.name.c_str(), tf2::native::worldLightingKindName(control.kind),
        tf2::native::worldLightingStateName(control.state), control.declared,
        control.visibleDeclared, control.resolved, control.missing, control.visibleMaterials,
        control.visibleTriangles, control.requested ? 1 : 0, control.effective ? 1 : 0,
        control.parsed ? 1 : 0,
        control.firstMaterial.empty() ? "-" : control.firstMaterial.c_str(),
        control.firstResource.empty() ? "-" : control.firstResource.c_str(),
        control.reason.empty() ? "-" : control.reason.c_str());
    }
  }
}

template <typename OverlayStatsT, typename OverlayToggleT>
inline void traceOutlineDraw(const Renderer& renderer,
                             bool rendererActive,
                             const OverlayStatsT& outlineStats,
                             std::size_t overlaySampledTicks,
                             const OverlayToggleT& overlayToggle,
                             void (*traceFmt)(const char*, ...)) {
  if (!rendererActive) return;
  const auto& pass = renderer.overlayPassReading();
  const bool orderOk = tf2::native::overlayPassOrderValid(
    pass.stageOrdinal, renderer.viewModelPassOrdinal());
  traceFmt("outline: draw enabled=%d depth=%s depthTest=%d depthWrite=%d drew=%d ordinal=%zu vmOrdinal=%zu orderOk=%d"
    " silhouettes=%zu lines=%zu markers=%zu vertexCount=%zu drawCalls=%zu"
    " submitted=%zu red=%zu blue=%zu unknown=%zu noMesh=%zu noOrigin=%zu disabled=%zu"
    " poseWorld=%zu poseBind=%zu poseJoinMissed=%zu"
    " samples=%zu sampledTicks=%zu presses=%u stateChanges=%u refused=%u owner=%s stateTest=%d stateWrite=%d stateBound=%d"
    // T52 (2026-10-23b): the depth-stencil state as the DEVICE reports it (raw mask,
    // 0=ZERO 1=ALL) beside the description it was created from, and one bool that says
    // the two agree. A mutation that flips the mask moves these; a reading that is not
    // wired to the state moves `agree` instead. Either way the gate gets a red.
    " stateEnable=%u stateMask=%u stateCreated=%u agree=%d",
    pass.enabled ? 1 : 0, tf2::native::overlayDepthModeName(pass.depth),
    pass.depthTestEnabled ? 1 : 0, pass.depthWriteEnabled ? 1 : 0,
    pass.drewThisFrame ? 1 : 0, pass.stageOrdinal, renderer.viewModelPassOrdinal(),
    orderOk ? 1 : 0, pass.silhouettes, pass.lines, pass.markers,
    pass.vertexCount, pass.drawCalls,
    outlineStats.lastSubmitted, outlineStats.lastRed, outlineStats.lastBlue,
    outlineStats.lastUnknown, outlineStats.lastNoMesh, outlineStats.lastNoOrigin,
    outlineStats.lastDisabled, outlineStats.lastPoseWorld, outlineStats.lastPoseBind,
    outlineStats.lastJoinMissed,
    outlineStats.lastSamples, overlaySampledTicks,
    overlayToggle.presses(), overlayToggle.stateChanges(),
    overlayToggle.refusedForeignPresses(),
    tf2::native::overlaySlotOwnerName(overlayToggle.owner()),
    renderer.overlayXRayDepthTestEnabled() ? 1 : 0,
    renderer.overlayXRayDepthWriteEnabled() ? 1 : 0,
    renderer.overlayPassReading().stateBoundDepthTest,
    renderer.overlayXRayStateReadDepthEnable(),
    renderer.overlayXRayStateReadWriteMask(),
    renderer.overlayXRayStateCreatedWriteMask(),
    renderer.overlayStateReadbackAgrees() ? 1 : 0);
  // One row per drawn silhouette. The gate joins these to the frame: the box
  // is the pass's own projection of that entity's extent, so "this region is
  // red" is a statement about THIS entity rather than about the picture.
  for (const auto& item : pass.items) {
    // `extent=` says which rule produced the box on this line: 1 = the projected
    // vertices of the mesh the draw consumes, 0 = the entity AABB's corners (the
    // switch was off), 2 = vertices asked for and none in front of the eye. The AABB
    // box rides along as aabb= so a region that is right for the wrong reason can be
    // told from one that was fixed.
    traceFmt("outline: item entity=%u team=%s depth=%s x0=%d y0=%d x1=%d y1=%d depth=%.4f onScreen=%d extent=%d expand=%.3f aabb=%d,%d,%d,%d legacy=%d,%d,%d,%d",
      static_cast<unsigned>(item.entityIndex),
      tf2::native::overlayTeamName(item.team),
      tf2::native::overlayDepthModeName(item.depthMode),
      item.x0, item.y0, item.x1, item.y1, item.depth, item.onScreen ? 1 : 0,
      item.extentSource, item.expandPixels, item.aabbX0, item.aabbY0, item.aabbX1, item.aabbY1,
      item.legacyX0, item.legacyY0, item.legacyX1, item.legacyY1);
    // The attribution line: box vs painted pixels is decided by these numbers,
    // not by another guess. See the report's section 8.0 for the rule that was
    // written before this line existed.
    traceFmt("outline: itemdiag entity=%u key=%08x meshVerts=%u skinned=%u range=%u,%u"
      " box=%dx%d vertexbox=%d,%d,%d,%d vverts=%u ndc=%.4f,%.4f origin=%d,%d corners=%d w=%.2f..%.2f world=%.2f,%.2f,%.2f..%.2f,%.2f,%.2f bmin=%.2f,%.2f,%.2f bmax=%.2f,%.2f,%.2f"
      " mh=%.2f wh=%.2f",
      static_cast<unsigned>(item.entityIndex), static_cast<unsigned>(item.meshKeyHash),
      static_cast<unsigned>(item.meshVertexCount), static_cast<unsigned>(item.skinned),
      static_cast<unsigned>(item.rangeVertexCount), static_cast<unsigned>(item.rangeInstanceCount),
      item.x1 - item.x0 + 1, item.y1 - item.y0 + 1,
      item.vertexX0, item.vertexY0, item.vertexX1, item.vertexY1, item.vertexCountProjected,
      item.ndcWidth, item.ndcHeight,
      item.originX, item.originY, item.cornersProjected, item.cornerWMin, item.cornerWMax,
      item.worldExtent[0], item.worldExtent[1], item.worldExtent[2],
      item.worldExtent[3], item.worldExtent[4], item.worldExtent[5],
      item.meshBoundsMin[0], item.meshBoundsMin[1], item.meshBoundsMin[2],
      item.meshBoundsMax[0], item.meshBoundsMax[1], item.meshBoundsMax[2],
      // The two heights that decide who is measuring the wrong object: the mesh's own
      // model-space height, and the world-space height of the box the pass publishes.
      // A player is 72 Source units tall, so if mh says 31 the box was derived from
      // something that is not the player's render mesh.
      item.meshBoundsMax[1] - item.meshBoundsMin[1],
      item.worldExtent[4] - item.worldExtent[1]);
  }
  // T52 D1: one row per DRAWN instance, read back out of the buffer the draw
  // call consumed. entityIndex is what the GPU record holds (padding[1]);
  // expected is what the CPU published for that slot. The gate asserts the
  // mismatch count is 0 and, when it is not, this table says which slot holds
  // which entity -- the pixel readings cannot say that.
  const auto& identity = renderer.overlayInstanceIdentity();
  for (std::size_t index = 0; index < identity.size(); ++index) {
    traceFmt("overlay: readback i=%zu entityIndex=%u expected=%u match=%d",
      index, static_cast<unsigned>(identity[index].first),
      static_cast<unsigned>(identity[index].second),
      identity[index].first == identity[index].second ? 1 : 0);
  }
  // One level deeper: does the draw consume the SAME transform the box was computed
  // with? Identical rows means the box and the pixels cannot be describing different
  // objects, and the residue has to be found in the projection or in the comparison.
  if (renderer.overlayInstanceRow0Valid()) {
    const float* gpuRow = renderer.overlayInstanceRow0Gpu();
    const float* cpuRow = renderer.overlayInstanceRow0Cpu();
    float worst = 0.0f;
    for (int column = 0; column < 4; ++column) {
      const float gap = std::fabs(gpuRow[column] - cpuRow[column]);
      if (gap > worst) worst = gap;
    }
    traceFmt("overlay: rowcheck gpu=%.6f,%.6f,%.6f,%.6f cpu=%.6f,%.6f,%.6f,%.6f worst=%.6f match=%d",
      gpuRow[0], gpuRow[1], gpuRow[2], gpuRow[3],
      cpuRow[0], cpuRow[1], cpuRow[2], cpuRow[3], worst, worst < 1.0e-6f ? 1 : 0);
  }
}

struct ViewModelTraceConfig {
  bool viewModelRequested = false;
  const ViewModelRequest& viewModelRequest;
  const std::filesystem::path& commandWeaponModel;
  bool viewModelLeftHand = false;
  std::int32_t viewModelSequenceOverride = -1;
  bool viewModelWeaponFlatColor = false;
  std::int32_t viewModelWeaponMaterialSlotOverride = -1;
  bool viewModelPhongGiven = false;
  bool viewModelPhongRequested = true;
  bool viewModelBumpGiven = false;
  bool viewModelBumpRequested = true;
  bool viewModelSelfillumGiven = false;
  bool viewModelSelfillumRequested = true;
  bool viewModelSelfillumForce = false;
  bool cliModelLightwarpGiven = false;
  bool cliModelLightwarpRequested = false;
  std::int32_t viewModelEffectsSlot = -1;
  bool viewModelEffectsMaterialParsed = false;
  const std::string& viewModelLightwarpVmtValue;
  const std::string& viewModelLightwarpVtfPath;
  const std::string& viewModelLightwarpState;
  void (*traceFmt)(const char*, ...) = nullptr;
};

inline std::string viewModelResourceStatusText(bool viewModelRequested,
                                               const ViewModelRequest& viewModelRequest) {
  if (!viewModelRequested) return "none";
  if (viewModelRequest.resources.companionsComplete && viewModelRequest.resources.meshReady) return "ok";
  return "incomplete(mdl=" + std::to_string(viewModelRequest.resources.mdlReadable ? 1 : 0)
    + ",vvd=" + std::to_string(viewModelRequest.resources.vvdPresent ? 1 : 0)
    + ",vtx=" + std::to_string(viewModelRequest.resources.vtxPresent ? 1 : 0)
    + ",mesh=" + std::to_string(viewModelRequest.resources.meshReady ? 1 : 0) + ")";
}

inline std::string viewModelAttachmentStatusText(bool viewModelRequested,
                                                 const ViewModelRequest& viewModelRequest) {
  if (!viewModelRequested) return "none";
  if (viewModelRequest.attachmentCount == 0) return "absent";
  return std::string(viewModelRequest.attachmentsInvalid == 0 && viewModelRequest.attachmentsPartial == 0
    ? "ok" : "degraded")
    + "(valid=" + std::to_string(viewModelRequest.attachmentsValid)
    + ",partial=" + std::to_string(viewModelRequest.attachmentsPartial)
    + ",invalid=" + std::to_string(viewModelRequest.attachmentsInvalid)
    + ",total=" + std::to_string(viewModelRequest.attachmentCount) + ")";
}

template <typename AnimStatsT, typename WeaponStatsT, typename MaterialReadingsT>
inline void writeViewModelReading(const Renderer& renderer,
                                  const ViewModelTraceConfig& cfg,
                                  const AnimStatsT& viewModelAnimationStats,
                                  const WeaponStatsT& viewModelWeaponStats,
                                  const MaterialReadingsT& viewModelMaterialReadings) {
  const bool viewModelRequested = cfg.viewModelRequested;
  const auto& viewModelRequest = cfg.viewModelRequest;
  const auto& commandWeaponModel = cfg.commandWeaponModel;
  const bool viewModelLeftHand = cfg.viewModelLeftHand;
  const std::int32_t viewModelSequenceOverride = cfg.viewModelSequenceOverride;
  const bool viewModelWeaponFlatColor = cfg.viewModelWeaponFlatColor;
  const std::int32_t viewModelWeaponMaterialSlotOverride = cfg.viewModelWeaponMaterialSlotOverride;
  const bool viewModelPhongGiven = cfg.viewModelPhongGiven;
  const bool viewModelPhongRequested = cfg.viewModelPhongRequested;
  const bool viewModelBumpGiven = cfg.viewModelBumpGiven;
  const bool viewModelBumpRequested = cfg.viewModelBumpRequested;
  const bool viewModelSelfillumGiven = cfg.viewModelSelfillumGiven;
  const bool viewModelSelfillumRequested = cfg.viewModelSelfillumRequested;
  const bool viewModelSelfillumForce = cfg.viewModelSelfillumForce;
  const std::int32_t viewModelEffectsSlot = cfg.viewModelEffectsSlot;
  const bool viewModelEffectsMaterialParsed = cfg.viewModelEffectsMaterialParsed;
  const auto& viewModelLightwarpVmtValue = cfg.viewModelLightwarpVmtValue;
  const auto& viewModelLightwarpVtfPath = cfg.viewModelLightwarpVtfPath;
  const auto& viewModelLightwarpState = cfg.viewModelLightwarpState;
  const auto traceFmt = cfg.traceFmt;
  const auto viewModelResourceStatusText = [&]() {
    return tf2::native::frame_trace::viewModelResourceStatusText(viewModelRequested, viewModelRequest);
  };
  const auto viewModelAttachmentStatusText = [&]() {
    return tf2::native::frame_trace::viewModelAttachmentStatusText(viewModelRequested, viewModelRequest);
  };
  if (!viewModelRequested) return;
  // `fov` is the FOV the pass is actually using (the request's, after the
  // clamp), not the settings value: those two differ whenever --viewmodel-fov
  // overrides, and reporting the settings one would have hidden that.
  traceFmt("viewModelPath=%s resourceStatus=%s attachmentStatus=%s sequenceCount=%zu fov=%.1f settingsFov=%.1f hand=%s drawn=%zu reason=%s",
    viewModelRequest.path.empty() ? "-" : viewModelRequest.path.c_str(),
    viewModelResourceStatusText().c_str(),
    viewModelAttachmentStatusText().c_str(),
    viewModelRequest.sequenceLabels.size(),
    renderer.viewModelState().enabled ? renderer.viewModelState().fov : viewModelRequest.fov,
    renderer.viewModelFov(),
    viewModelLeftHand ? "left" : "right",
    renderer.viewModelDrawCount(),
    renderer.viewModelDrawReason().c_str());
  // The nine material readings, on one line, every sample.
  //
  // Eight of the nine describe the table the pass was handed; `texturesUploaded`
  // and `texturesReused` are the renderer's own counters, which is why they can
  // prove "no per-frame recreation" and the table alone cannot: a table that
  // resolved a slot looks identical whether the texture behind it was created
  // once or sixty times a second. `uploaded` is monotonic for the life of the
  // process; `reused` counts binds that found the key already in the cache, so a
  // steady `reused>0 uploaded` across frames is the reading that says so.
  //
  // `passRan=0` is reported rather than omitted: a run that never reached the
  // upload would otherwise print the same zeros as a model with no materials,
  // and those are different states.
  //
  // `phongSlots`/`bumpSlots`/`selfillumSlots` count what the RESOURCE SET
  // DECLARES, not what this pass applies -- on the shipped arms every slot
  // declares both a bumpmap and a phong exponent, so those readings are 3 while
  // the shader reads none of them. They are printed next to `*Applied=0`
  // because a reader who saw `phongSlots=3` alone could take it for support.
  // Phase 1 is albedo, alpha and the fallback; phong, bump and selfillum are
  // NOT implemented, and this line says so on every frame rather than leaving
  // it to a document.
  const auto& materialTable = viewModelMaterialReadings.table;
  traceFmt("gpu: viewmodel materialReadings passRan=%d materialSlots=%zu materialResolved=%zu texturesUploaded=%zu texturesReused=%zu fallbackSlots=%zu alphaSlots=%zu alphaAppliedRanges=%zu phongSlots=%zu phongAppliedRanges=%u bumpSlots=%zu bumpAppliedRanges=%u selfillumSlots=%zu selfillumAppliedRanges=%u decodedSlots=%zu drawRanges=%zu fallbackRanges=%zu boundSlots=%zu blendedRanges=%zu alphaTestedRanges=%zu flatColor=%d slotOverride=%d missingSlotInjected=%d decodeFailure=%s",
    viewModelMaterialReadings.materialPassRan ? 1 : 0,
    materialTable ? materialTable->materialSlots() : 0u,
    materialTable ? materialTable->materialResolved() : 0u,
    renderer.viewModelTexturesUploaded(),
    renderer.viewModelTexturesReused(),
    materialTable ? materialTable->fallbackSlots() : 0u,
    materialTable ? materialTable->alphaSlots() : 0u,
    renderer.viewModelBlendedRanges() + renderer.viewModelAlphaTestedRanges(),
    materialTable ? materialTable->phongSlots() : 0u,
    // T2 (2026-10-14): these three were the literal 0 in phase 1, because
    // nothing applied them. They are now the per-frame range counts the draw
    // itself incremented, and that change is the point of this round: the
    // declared-versus-applied split is only a reading if the applied half can
    // be non-zero. viewmodel-material-check.sh's three "NOT applied (phase 1)"
    // assertions are updated to match, and the report records the change.
    renderer.viewModelMaterialSampleState().phongAppliedRanges,
    materialTable ? materialTable->bumpSlots() : 0u,
    renderer.viewModelMaterialSampleState().bumpAppliedRanges,
    materialTable ? materialTable->selfillumSlots() : 0u,
    renderer.viewModelMaterialSampleState().selfillumAppliedRanges,
    viewModelMaterialReadings.decodedSlots,
    renderer.viewModelDrawRangeCount(),
    renderer.viewModelFallbackRanges(),
    renderer.viewModelBoundSlots(),
    renderer.viewModelBlendedRanges(),
    renderer.viewModelAlphaTestedRanges(),
    viewModelMaterialReadings.flatColorForced ? 1 : 0,
    viewModelMaterialReadings.slotOverride,
    viewModelMaterialReadings.missingSlotInjected,
    viewModelMaterialReadings.decodeFailure.empty()
      ? "-" : viewModelMaterialReadings.decodeFailure.c_str());
  // T2 (2026-10-14): the advanced-material line. A separate line rather than
  // more fields on the one above, so the T2.5 needles that match that line
  // keep matching it byte for byte.
  //
  // Split into two lines on purpose. traceFmt writes through a 512-byte buffer
  // and `vsnprintf` truncates silently, and this reading plus three material
  // reason strings runs past that -- measured, the first version ended mid
  // sentence at `selfillumApplied=0` and the reasons never appeared at all.
  // The counters go on one line and the prose on the next, so neither can
  // push the other off the end.
  {
    const auto fx = renderer.viewModelMaterialSampleState();
    traceFmt("gpu: viewmodel effects slot=%d parsed=%d"
      " phongState=%s phongDeclared=%d phongParsed=%d phongUploaded=%d phongApplied=%d"
      " phongAppliedRanges=%u phongExponent=%.3f phongBoost=%.3f phongFresnel=%.3f..%.3f"
      " bumpState=%s bumpDeclared=%d bumpParsed=%d bumpUploaded=%d bumpApplied=%d"
      " bumpAppliedRanges=%u"
      " selfillumState=%s selfillumDeclared=%d selfillumParsed=%d selfillumUploaded=%d"
      " selfillumApplied=%d selfillumAppliedRanges=%u"
      " selfillumMaskDeclared=%d selfillumMaskBound=%d",
      viewModelEffectsSlot, viewModelEffectsMaterialParsed ? 1 : 0,
      tf2::native::viewModelEffectStateName(fx.phongState),
      fx.phongDeclared ? 1 : 0, fx.phongParsed ? 1 : 0, fx.phongUploaded ? 1 : 0,
      fx.phongApplied ? 1 : 0, fx.phongAppliedRanges,
      fx.phongExponent, fx.phongBoost, fx.phongFresnelMin, fx.phongFresnelMax,
      tf2::native::viewModelEffectStateName(fx.bumpState),
      fx.bumpDeclared ? 1 : 0, fx.bumpParsed ? 1 : 0, fx.bumpUploaded ? 1 : 0,
      fx.bumpApplied ? 1 : 0, fx.bumpAppliedRanges,
      tf2::native::viewModelEffectStateName(fx.selfillumState),
      fx.selfillumDeclared ? 1 : 0, fx.selfillumParsed ? 1 : 0,
      fx.selfillumUploaded ? 1 : 0, fx.selfillumApplied ? 1 : 0,
      fx.selfillumAppliedRanges,
      fx.selfillumMaskDeclared ? 1 : 0, fx.selfillumMaskBound ? 1 : 0);
    // The texture readings and the three fallback flags get their own line.
    // Measured: the counters line above is 519 bytes with them on it and
    // traceFmt's buffer is 512, so `selfillumAppliedRanges` was being cut in
    // half -- the same silent truncation twice over, which is why the line is
    // now split into three rather than two.
    traceFmt("gpu: viewmodel effects-texture"
      " phongFallback=%d bumpFallback=%d selfillumFallback=%d"
      " bumpTextureResolved=%d bumpTextureUploaded=%d bumpTextureReused=%d"
      " bumpUploads=%u",
      fx.phongFallback ? 1 : 0, fx.bumpFallback ? 1 : 0,
      fx.selfillumFallback ? 1 : 0,
      fx.bumpTextureResolved ? 1 : 0, fx.bumpTextureUploaded ? 1 : 0,
      fx.bumpTextureReused ? 1 : 0, renderer.viewModelBumpTextureUploads());
    // The switches and the two whole-run texture counters go on the second
    // line with the prose. Measured: with them on the first line the whole
    // thing ran past traceFmt's 512-byte buffer and the last three fields
    // were silently dropped, which is the same silent truncation that hid
    // the reason strings before it was split.
    // The switches get their own line. Measured: the reasons line runs past
    // traceFmt's 512-byte buffer on the forced-selfillum run, where all three
    // reason strings are at their longest, and the switch fields at the end
    // were the ones dropped -- so a gate reading them saw an empty string and
    // reported "the switch is not off" for a run where it was. Four lines is
    // one more than is pretty and one fewer than a silent truncation.
    traceFmt("gpu: viewmodel effects-switch selfillumForce=%d phongSwitch=%s"
      " bumpSwitch=%s selfillumSwitch=%s texturesUploaded=%u texturesReused=%u",
      viewModelSelfillumForce ? 1 : 0,
      viewModelPhongGiven ? (viewModelPhongRequested ? "on" : "off") : "material",
      viewModelBumpGiven ? (viewModelBumpRequested ? "on" : "off") : "material",
      viewModelSelfillumGiven ? (viewModelSelfillumRequested ? "on" : "off") : "material",
      fx.texturesUploaded, fx.texturesReused);
    traceFmt("gpu: viewmodel effects-reason phong=%s bump=%s selfillum=%s",
      fx.phongReason.empty() ? "-" : fx.phongReason.c_str(),
      fx.bumpReason.empty() ? "-" : fx.bumpReason.c_str(),
      fx.selfillumReason.empty() ? "-" : fx.selfillumReason.c_str());
    // LT-3: the lightwarp reading. switch is what argv asked for (default =
    // the switch was not passed), key is the raw $lightwarptexture value,
    // vtf is what it resolved to, and state is Parsed only when the texture
    // is resident -- the same condition lightingParams.z is written from.
    // resident/uploads/size are the renderer's own counters, so a reader can
    // tell an armed run from one that merely asked.
    traceFmt("gpu: viewmodel lightwarp switch=%s key=%s vtf=%s state=%s resident=%d uploads=%u size=%ux%u",
      cfg.cliModelLightwarpGiven ? (cfg.cliModelLightwarpRequested ? "on" : "off") : "default",
      viewModelLightwarpVmtValue.empty() ? "-" : viewModelLightwarpVmtValue.c_str(),
      viewModelLightwarpVtfPath.empty() ? "-" : viewModelLightwarpVtfPath.c_str(),
      viewModelLightwarpState.c_str(),
      renderer.modelLightwarpLutResident() ? 1 : 0,
      renderer.modelLightwarpLutUploads(),
      renderer.modelLightwarpLutWidth(), renderer.modelLightwarpLutHeight());
  }
  // The draw-order reading: the world pass is ordinal 1 and the ViewModel pass
  // must be later. Without this, "world then ViewModel" would only be a claim
  // about the order of two statements in draw().
  // `skinning` is what the pass *did*; `boneTableCoverage` is the table it was
  // handed against the skeleton the mesh declares. Read together:
  // `skinning=0 boneTableCoverage=1/45` is a refused table, `skinning=0
  // boneTableCoverage=0/0` is no table at all, and `skinning=1
  // boneTableCoverage=45/45` is a skinned draw. Without the pair, the refusal
  // and the no-table case are both just `skinning=0`.
  traceFmt("gpu: viewmodel pass order worldPass=%zu viewModelPass=%zu afterWorld=%d drawCalls=%zu vertices=%zu depthWrite=%d depthFunc=%s skinning=%d boneTableCoverage=%zu/%zu animationInput=%s meshRadius=%.2f alignment=%s vmAnimInput=%s vmAnimApplied=%d drawnModel=%s entityModelMatchesDrawn=%d sequenceInRange=%d sequenceAccepted=%d sequenceOverride=%d modelMismatch=%zu boneMismatch=%zu bindPose=%d ranges=%zu boundSlots=%zu",
    renderer.viewModelWorldPassOrdinal(), renderer.viewModelPassOrdinal(),
    renderer.viewModelPassOrdinal() > renderer.viewModelWorldPassOrdinal() ? 1 : 0,
    renderer.viewModelDrawCallCount(), renderer.viewModelVertexCount(),
    renderer.viewModelDepthWrite() ? 1 : 0, renderer.viewModelDepthFuncName().c_str(),
    renderer.viewModelSkinningEnabled() ? 1 : 0,
    renderer.viewModelBoneUploadCount(),
    // %zu reads a 64-bit value and this field is a uint32_t; on x64 the
    // upper half of the register is not guaranteed zeroed, so the first
    // order line of a run printed a bone count of 4598175219545276416 (the
    // bit pattern of 0.25). The gate read `tail -1` and never saw it.
    static_cast<std::size_t>(renderer.viewModelState().boneCount),
    renderer.viewModelAnimationInput().c_str(),
    renderer.viewModelMeshRadius(),
    renderer.viewModelState().attachmentName.empty() ? "-" : renderer.viewModelState().attachmentName.c_str(),
    renderer.viewModelState().animationStatus.empty() ? "missing" : renderer.viewModelState().animationStatus.c_str(),
    renderer.viewModelState().animationApplied ? 1 : 0,
    // The companion proof, on the pass's own line. `drawnModel` is the model
    // whose mesh is in the vertex buffer, which is what makes
    // `entityModelMatchesDrawn` a statement about the picture rather than about
    // the contract's inputs.
    viewModelAnimationStats.lastDrawnModel.empty() ? "-" : viewModelAnimationStats.lastDrawnModel.c_str(),
    viewModelAnimationStats.lastEntityModelMatchesDrawn ? 1 : 0,
    viewModelAnimationStats.lastSequenceInRange ? 1 : 0,
    viewModelAnimationStats.lastSequenceAccepted ? 1 : 0,
    viewModelSequenceOverride,
    viewModelAnimationStats.modelMismatch,
    viewModelAnimationStats.boneMismatch,
    viewModelAnimationStats.lastBindPose ? 1 : 0,
    // How many ranges the draw actually issued, and how many distinct material
    // slots they bound. Two numbers because they answer different questions:
    // `ranges=2 boundSlots=1` is a model that draws two pieces from one
    // material, and `ranges=2 boundSlots=2` is the multi-material case T13 is
    // about. Read on the pass's own line so a partial range set cannot hide
    // behind an upload that counted all of them.
    renderer.viewModelDrawRangeCount(), renderer.viewModelBoundSlots());
  const auto& clip = renderer.viewModelCenterClip();
  const auto& viewSpace = renderer.viewModelCenterViewSpace();
  const bool onScreen = clip[3] > 0.0f
    && std::fabs(clip[0]) <= clip[3] && std::fabs(clip[1]) <= clip[3];
  const float* eye = renderer.frameEye();
  const float* forward = renderer.frameForward();
  const float* target = renderer.viewModelPlacementTarget();
  const auto& planes = renderer.viewModelFramePlanes();
  const auto& vmState = renderer.viewModelState();
  traceFmt("gpu: viewmodel frame eye=(%.2f,%.2f,%.2f) forward=(%.3f,%.3f,%.3f) placement=(%.2f,%.2f,%.2f) "
    "fov=%.2f near=%.4f far=%.4f distance=%.4f radius=%.4f hand=(%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f) attachment=%s",
    eye[0], eye[1], eye[2], forward[0], forward[1], forward[2],
    target[0], target[1], target[2],
    static_cast<double>(vmState.fov), static_cast<double>(planes[0]),
    static_cast<double>(planes[1]), static_cast<double>(planes[2]),
    static_cast<double>(planes[3]),
    static_cast<double>(vmState.handTransform[0]), static_cast<double>(vmState.handTransform[1]),
    static_cast<double>(vmState.handTransform[2]), static_cast<double>(vmState.handTransform[3]),
    static_cast<double>(vmState.handTransform[4]), static_cast<double>(vmState.handTransform[5]),
    static_cast<double>(vmState.handTransform[6]), static_cast<double>(vmState.handTransform[7]),
    static_cast<double>(vmState.handTransform[8]), static_cast<double>(vmState.handTransform[9]),
    static_cast<double>(vmState.handTransform[10]), static_cast<double>(vmState.handTransform[11]),
    vmState.attachmentName.empty() ? "-" : vmState.attachmentName.c_str());
  traceFmt("gpu: viewmodel centre viewSpace=(%.2f,%.2f,%.2f) clip=(%.3f,%.3f,%.3f,%.3f) ndc=(%.3f,%.3f) onScreen=%d",
    viewSpace[0], viewSpace[1], viewSpace[2],
    clip[0], clip[1], clip[2], clip[3],
    clip[3] != 0.0f ? clip[0] / clip[3] : 0.0f,
    clip[3] != 0.0f ? clip[1] / clip[3] : 0.0f,
    onScreen ? 1 : 0);
  // ---- The weapon body's reading ----------------------------------------
  // One line, and every field is a reading rather than a claim. The two draw
  // call counts are the pass's own counters, each incremented at its own
  // Draw, so "the arms and the body are two draw requests" is a number here
  // and not a statement about the shape of drawViewModel. The index and the
  // path are what the weapon entity said; `weaponMaterials` is how far the
  // .vmt/.vtf chain got, spelled slots/vmt/vtf/named because a bare ratio
  // cannot say whether a model with no material slots and a model whose
  // materials all failed are the same picture (they are the same picture, and
  // they are not the same defect).
  //
  // `weaponVisible` is the body's own centre through its own mvp -- the same
  // on-screen test the arms centre gets -- so "the body drew but landed off
  // screen" stays distinguishable from "the body did not draw". It is only
  // meaningful together with `weaponDrawCalls`: a body that never drew has no
  // clip of its own and reads not-visible, which is why the pair is printed
  // on one line.
  const auto& weaponClip = renderer.viewModelWeaponCenterClip();
  const bool weaponOnScreen = weaponClip[3] > 0.0f
    && std::fabs(weaponClip[0]) <= weaponClip[3] && std::fabs(weaponClip[1]) <= weaponClip[3];
  traceFmt("gpu: viewmodel weaponBodyReading armDrawCalls=%zu weaponDrawCalls=%zu weaponModelIndex=%d weaponModelPath=%s weaponMaterials=%zu/%zu/%zu/%zu weaponFallback=%s weaponVisible=%d weaponReason=%s weaponEntity=%d weaponClass=%s weaponMeshRadius=%.2f weaponVertices=%u weaponClip=(%.3f,%.3f,%.3f,%.3f) weaponMaterialsFailure=%s",
    renderer.viewModelArmDrawCallCount(), renderer.viewModelWeaponDrawCallCount(),
    viewModelWeaponStats.lastWorldModelIndex,
    viewModelWeaponStats.lastPath.empty() ? "-" : viewModelWeaponStats.lastPath.c_str(),
    viewModelWeaponStats.lastMaterialSlots, viewModelWeaponStats.lastMaterialVmt,
    viewModelWeaponStats.lastMaterialVtf, viewModelWeaponStats.lastMaterialNamed,
    viewModelWeaponStats.lastFallback.c_str(),
    weaponOnScreen ? 1 : 0,
    renderer.viewModelWeaponDrawReason().c_str(),
    viewModelWeaponStats.lastWeaponEntity,
    viewModelWeaponStats.lastWeaponClass.empty() ? "-" : viewModelWeaponStats.lastWeaponClass.c_str(),
    renderer.viewModelWeaponMeshRadius(),
    renderer.viewModelWeaponVertexCount(),
    weaponClip[0], weaponClip[1], weaponClip[2], weaponClip[3],
    viewModelWeaponStats.lastMaterialFailure.empty()
      ? "-" : viewModelWeaponStats.lastMaterialFailure.c_str());
  // N18 grip reading: the two anchors the first-person composite is built
  // from, in world space, and the distance between them. `residual=-1` means
  // no body drew this frame, so nothing was compared. The two model-space
  // centres are printed beside them because placing a body by its mesh centre
  // is what went wrong: the arms model stands on the origin (centre y=52) while
  // the c_ weapon model is built around its own grip (centre within 9 units of
  // it), so the two centres are not the same point and never were.
  const auto& gripArms = renderer.viewModelGripArmsWorld();
  const auto& gripWeapon = renderer.viewModelGripWeaponWorld();
  const float* armsCentreModel = renderer.viewModelMeshCenterModel();
  const float* weaponCentreModel = renderer.viewModelWeaponMeshCenterModel();
  traceFmt("gpu: viewmodel grip armsGrip=(%.2f,%.2f,%.2f) weaponGrip=(%.2f,%.2f,%.2f) "
    "residual=%.4f armsCentreModel=(%.2f,%.2f,%.2f) weaponCentreModel=(%.2f,%.2f,%.2f)",
    gripArms[0], gripArms[1], gripArms[2],
    gripWeapon[0], gripWeapon[1], gripWeapon[2],
    static_cast<double>(renderer.viewModelGripResidual()),
    armsCentreModel[0], armsCentreModel[1], armsCentreModel[2],
    weaponCentreModel[0], weaponCentreModel[1], weaponCentreModel[2]);
  // N18 P2: which placement the body actually used, its world origin, and the
  // distance to the arms' hand -- the upstream `GRIP_DISTANCE=12` reading. Its
  // own line for the mechanical reason stated just below for the material
  // line: the grip line above is what every existing gate pins, and
  // `traceFmt`'s 512-byte buffer is not the place to grow a pinned line.
  {
    const std::string& attachSource = renderer.viewModelWeaponAttachSource();
    const std::string& gripBoneName = renderer.viewModelGripBoneName();
    const auto& attachWorld = renderer.viewModelWeaponAttachWorld();
    traceFmt("gpu: viewmodel weaponAttach attachMode=%s gripBone=%s weaponWorld=(%.2f,%.2f,%.2f) gripToHand=%.4f",
      attachSource.c_str(),
      gripBoneName.empty() ? "-" : gripBoneName.c_str(),
      attachWorld[0], attachWorld[1], attachWorld[2],
      static_cast<double>(renderer.viewModelWeaponAttachHandDistance()));
  }
  // T14: what the draw did with the slots above, on its own line.
  //   It is separate from the draw reading for a mechanical reason as well as
  //   a conceptual one: `traceFmt` formats into a 512-byte buffer, and
  //   appending these fields to the line above pushed it to 519 -- the last
  //   field was silently cut mid-path. A reading that is truncated by its own
  //   instrument is worse than no reading, and the existing line's fields are
  //   what every earlier gate pins.
  //
  //   The reachability counts above cannot answer this question: a body whose
  //   two slots both resolve and whose two ranges both bind one slot reads
  //   2/2/2/2 and looks correct. `weaponBoundSlots` and the key list are the
  //   readings that separate the two pictures.
  traceFmt("gpu: viewmodel weaponBodyMaterial ranges=%zu texturedRanges=%zu fallbackRanges=%zu boundSlots=%zu keys=%s runtimeFailure=%s unboundReason=%s flatColor=%d override=%d slotOverride=%d",
    renderer.viewModelWeaponDrawRangeCount(),
    renderer.viewModelWeaponTexturedRanges(),
    renderer.viewModelWeaponFallbackRanges(),
    renderer.viewModelWeaponBoundSlots(),
    renderer.viewModelWeaponMaterialKeys().empty()
      ? "-" : renderer.viewModelWeaponMaterialKeys().c_str(),
    viewModelWeaponStats.lastRuntimeFailure.empty()
      ? "-" : viewModelWeaponStats.lastRuntimeFailure.c_str(),
    viewModelWeaponStats.lastUnboundReason.empty()
      ? "-" : viewModelWeaponStats.lastUnboundReason.c_str(),
    viewModelWeaponFlatColor ? 1 : 0,
    commandWeaponModel.empty() ? 0 : 1,
    viewModelWeaponMaterialSlotOverride);
}

}  // namespace tf2::native::frame_trace
