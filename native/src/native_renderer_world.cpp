// World geometry: unit-box normalisation, sky/water geometry and visibility draw lists.
//
// One translation unit of the renderer split: the bodies were moved verbatim out
// of native_renderer.cpp, so pass order, thresholds and trace text are unchanged.

#include "native_renderer.h"
#include "renderer_internal.h"

#include "entity_model.h"
#include "hud_font.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
// D-33b: the adapter's dedicated video memory is a DXGI reading, not a D3D one.
#include <dxgi.h>
#include <limits>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace tf2::native {


// T26: the face-id frame's encoding, in one place. $colour is unused by the id
// mode, so it carries the BSP face index: 8 bits per channel, and every vertex
// of a triangle carries the same value, so the interpolated result is exact and
// a decode can never be a blend of two faces.
static void writeWorldFaceId(float& r, float& g, float& b, float& a, std::int32_t faceIndex) {
  const std::uint32_t id = static_cast<std::uint32_t>(faceIndex);
  r = static_cast<float>(id & 0xFFu) / 255.0f;
  g = static_cast<float>((id >> 8) & 0xFFu) / 255.0f;
  b = static_cast<float>((id >> 16) & 0xFFu) / 255.0f;
  a = 1.0f;
}

bool Renderer::uploadWorldGeometry(const BspMap& map, const std::string& texturedMaterial, UINT textureWidth, UINT textureHeight) {
  if (!device_ || !map.valid || map.triangles.empty()) {
    lastError_ = E_INVALIDARG;
    return false;
  }
  // T26: `--world-geometry sky` reuses this overload -- one flat colour, no
  // atlas -- over `map.skyTriangles` instead of `map.triangles`. The bounds and
  // the transform still come from the world triangles, so the mask is projected
  // exactly where the world pass would have drawn the same map coordinates; a
  // mask built on its own bounds would be a picture of a different map.
  //
  // D-21 Step 28: `--world-geometry skipped` uses the same overload for the
  // faces the parser dropped. BspSkippedTriangle is a different record (it has
  // no uv, lightmap uv, material or cluster because none of those exist for a
  // face the parser never emitted), so it is converted into the pipeline's own
  // BspTriangle with its faceIndex carried through; `writeWorldFaceId` below
  // then writes the same dface_t index the drawn pass would have written. The
  // bounds/transform scan still walks `map.triangles` on purpose: skipped
  // vertices are already in the same map space (bsp_map.cpp:1198-1207), and a
  // box rebuilt from the skipped subset would move every pixel.
  std::vector<BspTriangle> skippedTriangles;
  if (worldSkippedFaceOnly_) {
    skippedTriangles.reserve(map.skippedAuditTriangles.size());
    for (const auto& skipped : map.skippedAuditTriangles) {
      BspTriangle triangle;
      triangle.a = skipped.a;
      triangle.b = skipped.b;
      triangle.c = skipped.c;
      triangle.faceIndex = skipped.faceIndex;
      skippedTriangles.push_back(std::move(triangle));
    }
  }
  const std::vector<BspTriangle>* sourcePtr = worldSkippedFaceOnly_ ? &skippedTriangles
    : worldSkyFaceOnly_ ? &map.skyTriangles : &map.triangles;
  const std::vector<BspTriangle>& source = *sourcePtr;
  if (source.empty()) {
    lastError_ = E_INVALIDARG;
    return false;
  }
  // This overload draws the world with ONE material's texture. It is the
  // fallback, not the product path, so it says so where a reader will see it.
  worldAtlasReason_ = "the atlas overload was not used; the world was drawn with one material texture";
  worldAtlasSize_ = 0;
  worldAtlasBytes_ = 0;
  worldAtlasCount_ = 0;
  worldAtlasTotalBytes_ = 0;
  // T19: this path has no batches and no index buffer. Leaving the previous
  // upload's in place would make the draw take the batched branch against a
  // vertex buffer that was never laid out for it.
  worldAtlasTextures_.clear();
  worldBlendAtlasTextures_.clear();
  worldModulateAtlasTextures_.clear();
  worldDrawBatches_.clear();
  worldTriangleBatch_.clear();
  worldIndexBuffer_.Reset();
  worldIndexCount_ = 0;
  worldIndexCapacity_ = 0;
  worldTileTable_.clear();
  worldTilesTiled_ = 0;
  worldTilesRefused_ = 0;
  worldTilesRefusedMalformed_ = 0;
  worldTilesRefusedDuplicate_ = 0;
  worldTilesRefusedBudget_ = 0;
  worldAtlasBatches_ = 0;
  worldAtlasBlendBatches_ = 0;
  worldAtlasLayerBytes_ = 0;
  worldAtlasPlanReason_ = "one material texture, so no atlas plan was made";
  float minX = std::numeric_limits<float>::max(), maxX = std::numeric_limits<float>::lowest();
  float minY = std::numeric_limits<float>::max(), maxY = std::numeric_limits<float>::lowest();
  float minZ = std::numeric_limits<float>::max(), maxZ = std::numeric_limits<float>::lowest();
  for (const auto& triangle : map.triangles) {
    for (const auto& point : {triangle.a, triangle.b, triangle.c}) {
      minX = std::min(minX, point.x); maxX = std::max(maxX, point.x);
      minY = std::min(minY, point.y); maxY = std::max(maxY, point.y);
      minZ = std::min(minZ, point.z); maxZ = std::max(maxZ, point.z);
    }
  }
  const float spanX = std::max(maxX - minX, 1.0f), spanY = std::max(maxY - minY, 1.0f), spanZ = std::max(maxZ - minZ, 1.0f);
  const float horizontalSpan = std::max(spanX, spanY), horizontalScale = 1.8f / horizontalSpan;
  const float centerX = (minX + maxX) * 0.5f, centerY = (minY + maxY) * 0.5f;
  std::vector<WorldVertex> vertices;
  vertices.reserve(source.size() * 3);
  std::size_t lightmappedVertices = 0;
  std::size_t displacedTriangles = 0;
  std::size_t waterTriangles = 0;
  // These vertices share one scale on every axis so the camera sees the map's
  // metric proportions instead of stretching elevation to fill a fixed box.
  // The shaders inherit this -- native_renderer_shaders.cpp:36 sets
  // worldPosition = input.position and the camera is written in the same box
  // (native_renderer_frame.cpp:98-105) -- so fog ranges convert with the same
  // inverse scale on every axis. The atlas overload below
  // (~:590) normalizes identically.
  const auto convert = [&](const BspVertex& point, const BspVertex& normal) {
    return WorldVertex{(point.x - centerX) * horizontalScale, (point.y - centerY) * horizontalScale, (point.z - minZ) * horizontalScale + 0.1f, 0.62f, 0.65f, 0.68f, 1.0f, 0.0f, 0.0f, normal.x, normal.y, normal.z};
  };
  for (const auto& triangle : source) {
    const std::uint32_t hash = static_cast<std::uint32_t>(std::hash<std::string>{}(triangle.material));
    const float shade = 0.78f + static_cast<float>(hash % 23) / 100.0f;
    const bool textured = !texturedMaterial.empty() && triangle.material == texturedMaterial && textureWidth > 0 && textureHeight > 0;
    const auto ab = BspVertex{triangle.b.x - triangle.a.x, triangle.b.y - triangle.a.y, triangle.b.z - triangle.a.z};
    const auto ac = BspVertex{triangle.c.x - triangle.a.x, triangle.c.y - triangle.a.y, triangle.c.z - triangle.a.z};
    const auto nx = ab.y * ac.z - ab.z * ac.y;
    const auto ny = ab.z * ac.x - ab.x * ac.z;
    const auto nz = ab.x * ac.y - ab.y * ac.x;
    const auto normalLength = std::sqrt(nx * nx + ny * ny + nz * nz);
    const auto normal = normalLength > 1e-6f ? BspVertex{nx / normalLength, ny / normalLength, nz / normalLength} : BspVertex{0.0f, 0.0f, 1.0f};
    auto a = convert(triangle.a, normal), b = convert(triangle.b, normal), c = convert(triangle.c, normal);
    a.r = shade; a.g = shade; a.b = shade; a.a = textured ? 1.0f : 0.0f;
    b.r = shade; b.g = shade; b.b = shade; b.a = textured ? 1.0f : 0.0f;
    c.r = shade; c.g = shade; c.b = shade; c.a = textured ? 1.0f : 0.0f;
    // T59: the same mask the atlas overload applies, so --world-refused-mask means
    // one thing on both paths. Without this the flag painted 0 px whenever the
    // single-material overload was the one that uploaded (the sky pass and the
    // atlas-failed fallback), and a reading of 0 could not be told apart from
    // "nothing refused is on screen".
    if (worldRefusedMask_ && !textured) {
      a.r = b.r = c.r = 1.0f; a.g = b.g = c.g = 0.0f; a.b = b.b = c.b = 1.0f;
    }
    // T26: the face-id frame. `$colour` is unused by the id mode, so it carries
    // the face index instead. A helper because both upload overloads must agree:
    // the first version of this wrote the id only on the single-material path,
    // and the world capture -- which goes through the atlas overload -- came
    // back pure white, which decodes to face 16,777,215 and does not exist.
    if (worldFaceIdUpload_ && triangle.faceIndex >= 0) {
      writeWorldFaceId(a.r, a.g, a.b, a.a, triangle.faceIndex);
      writeWorldFaceId(b.r, b.g, b.b, b.a, triangle.faceIndex);
      writeWorldFaceId(c.r, c.g, c.b, c.a, triangle.faceIndex);
    }
    const float invWidth = textured ? 1.0f / static_cast<float>(textureWidth) : 0.0f;
    const float invHeight = textured ? 1.0f / static_cast<float>(textureHeight) : 0.0f;
    a.u = triangle.au * invWidth; a.v = triangle.av * invHeight; b.u = triangle.bu * invWidth; b.v = triangle.bv * invHeight; c.u = triangle.cu * invWidth; c.v = triangle.cv * invHeight;
    if (triangle.lightmapped) { a.lu = triangle.alu; a.lv = triangle.alv; b.lu = triangle.blu; b.lv = triangle.blv; c.lu = triangle.clu; c.lv = triangle.clv; }
    // Same outcome-based count as the atlas overload below: keyed on the vertex
    // the pixel shader will actually see, not on the triangle's claim.
    if (a.lu >= 0.0f) lightmappedVertices += 3;
    // Counted here rather than trusted from the parse: this loop is what decides
    // how many triangles exist, and both tags are the parser's own on the
    // triangle it emitted -- a displacement face arrives already subdivided into
    // its grid, so a displaced triangle here is a tessellated one and the count
    // is the geometry the renderer will draw.
    if (triangle.displacement) ++displacedTriangles;
    if (triangle.water) ++waterTriangles;
    vertices.push_back(a); vertices.push_back(b); vertices.push_back(c);
  }
  D3D11_BUFFER_DESC description{};
  description.ByteWidth = static_cast<UINT>(vertices.size() * sizeof(WorldVertex));
  description.Usage = D3D11_USAGE_DEFAULT;
  description.BindFlags = D3D11_BIND_VERTEX_BUFFER;
  D3D11_SUBRESOURCE_DATA initial{}; initial.pSysMem = vertices.data();
  Microsoft::WRL::ComPtr<ID3D11Buffer> buffer;
  if (FAILED(device_->CreateBuffer(&description, &initial, buffer.GetAddressOf()))) {
    lastError_ = E_FAIL;
    return false;
  }
  worldVertexBuffer_ = std::move(buffer);
  worldVertexCount_ = static_cast<UINT>(vertices.size());
  // N05: keep what the shader will receive when face-trace or clip-capture is
  // active; skip on normal playback to avoid retaining ~15-25 MB of debug copies.
  if (retainWorldTriangleDebugData_) {
    worldTriangleColour_.assign(vertices.size() / 3u, {0.0f, 0.0f, 0.0f, 0.0f});
    worldTrianglePosition_.assign(vertices.size() / 3u, {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f});
    for (std::size_t at = 0; at + 2 < vertices.size(); at += 3u) {
      const WorldVertex& v = vertices[at];
      worldTriangleColour_[at / 3u] = {v.r, v.g, v.b, v.a};
      const WorldVertex& vb = vertices[at + 1];
      const WorldVertex& vc = vertices[at + 2];
      worldTrianglePosition_[at / 3u] = {v.x, v.y, v.z, vb.x, vb.y, vb.z, vc.x, vc.y, vc.z};
    }
  } else {
    std::vector<std::array<float, 4>>{}.swap(worldTriangleColour_);
    std::vector<std::array<float, 9>>{}.swap(worldTrianglePosition_);
  }
  worldLightmappedVertexCount_ = static_cast<UINT>(lightmappedVertices);
  {
    float cx0 = 1e30f, cy0 = 1e30f, cz0 = 1e30f, cx1 = -1e30f, cy1 = -1e30f, cz1 = -1e30f;
    for (const auto& v : vertices) {
      cx0 = std::min(cx0, v.x); cy0 = std::min(cy0, v.y); cz0 = std::min(cz0, v.z);
      cx1 = std::max(cx1, v.x); cy1 = std::max(cy1, v.y); cz1 = std::max(cz1, v.z);
    }
    worldConvertedMin_[0] = cx0; worldConvertedMin_[1] = cy0; worldConvertedMin_[2] = cz0;
    worldConvertedMax_[0] = cx1; worldConvertedMax_[1] = cy1; worldConvertedMax_[2] = cz1;
  }
  worldDisplacedTriangleCount_ = static_cast<UINT>(displacedTriangles);
  worldWaterTriangleCount_ = static_cast<UINT>(waterTriangles);
  worldMinX_ = minX; worldMinY_ = minY; worldMinZ_ = minZ;
  worldMaxX_ = maxX; worldMaxY_ = maxY; worldMaxZ_ = maxZ;
  worldCenterX_ = centerX; worldCenterY_ = centerY;
  worldSpanZ_ = spanZ; worldHorizontalScale_ = horizontalScale;
  worldBoundsValid_ = true;
  worldLightmapStatus_ = WorldLightmapStatus::FallbackUnlit;
  worldLightmapIntensity_ = std::clamp(map.lightmapIntensity, 0.15f, 2.0f);
  if (map.lightmapTriangleCount > 0) worldLightmapStatus_ = WorldLightmapStatus::Active;
  return true;
}

void Renderer::releaseWorldAtlases() {
  worldAtlasTextures_.clear();
  worldBlendAtlasTextures_.clear();
  worldModulateAtlasTextures_.clear();
  worldBumpAtlasTextures_.clear();
  worldBump2AtlasTextures_.clear();
  worldDetailAtlasTextures_.clear();
}

bool Renderer::uploadWorldGeometry(const BspMap& map, const std::vector<WorldTexture>& textures,
                                   HRESULT* uploadResult) {
  // D-33b rev7 (C blocking): report this upload's own HRESULT. `lastError_` is a
  // run-level record -- an earlier stage can leave a failure in it, and the
  // plan-refused path below writes ERROR_NO_DATA, so a caller reading the member
  // after this call cannot tell which of the three happened. The guard starts the
  // record at S_OK for the duration of the upload, publishes it to `uploadResult`,
  // and then puts the earlier value back on success: the device-error policy keeps
  // seeing the run-level record it saw before (a recovered atlas does not launder
  // an earlier failure), while the caller gets this call's answer.
  const HRESULT errorBeforeUpload = lastError_;
  lastError_ = S_OK;
  if (uploadResult) *uploadResult = S_OK;
  struct UploadResultScope {
    HRESULT& record;
    HRESULT* out;
    HRESULT prior;
    ~UploadResultScope() {
      if (out) *out = record;
      if (record == S_OK) record = prior;
    }
  } uploadResultScope{lastError_, uploadResult, errorBeforeUpload};
  if (!device_ || !map.valid || map.triangles.empty()) {
    lastError_ = E_INVALIDARG;
    return false;
  }
  // D-21 Step 28: a skipped face was dropped before any material, uv or
  // lightmap was computed, so it has no atlas request to price. The skipped
  // diagnostic runs through the single-material overload above (the same route
  // `--world-geometry sky` takes); falling through to this one would upload
  // `map.triangles` and paint the whole world as if it were the dropped set.
  // Refuse instead. OFF-inert: the flag is false on every product run.
  if (worldSkippedFaceOnly_) {
    lastError_ = E_INVALIDARG;
    return false;
  }
  // Owner 2026-11-26 20:15 (lead): a texture that refuses BEFORE it reaches the
  // device (bad arguments, a buffer that does not match its dimensions, a byte
  // budget) has no HRESULT of its own. Reporting S_OK from here would tell the
  // device-error policy that nothing failed and would make the atlas fallback's
  // "is this out of memory" test read a pre-flight refusal as a device hint.
  const auto deviceError = [](HRESULT reported) {
    return FAILED(reported) ? reported : E_FAIL;
  };
  // The tile size is the plan's (`WorldAtlasPlanOptions::tileSize`), not a
  // second constant kept here: two copies of 514 is one copy that can drift.
  worldBlendTexturesSeen_ = textures.size();
  worldBlendLayersSeen_ = 0;
  for (const auto& source : textures) if (!source.blendRgba.empty()) ++worldBlendLayersSeen_;
  // T27: every feature reading is written by this upload, never inherited: a
  // frame that did not build the atlas must not read the previous frame's
  // tile count as its own.
  worldBumpFeature_ = WorldFeatureState{};
  worldBump2Feature_ = WorldFeatureState{};
  worldDetailFeature_ = WorldFeatureState{};
  // T101: the fog vertex reading is per upload too. A frame that did not fog must
  // not inherit the previous frame's count, and "0 vertices carried the bit"
  // is exactly the structural evidence the disabled pass needs.
  worldFogVertices_ = 0;
  // T96: the alpha readings are per upload too, for the same reason.
  worldBlendedTriangleCount_ = 0;
  worldCutoutTriangleCount_ = 0;
  worldBlendedBatchCount_ = 0;
  worldBumpFeature_.enabled = worldMaterialBumpEnabled_;
  worldBump2Feature_.enabled = worldMaterialBumpEnabled_ && worldBump2Enabled_;
  worldDetailFeature_.enabled = worldDetailEnabled_;
  // T105: the 3D skybox's second copy. Collected inside the upload loop below
  // from the same finished WorldVertex the world buffer gets, and built into its
  // own buffers after them -- so the world's two buffers are byte-identical
  // whether the pass is on or off. Face membership comes from the sky area
  // and PVS computed at sky_camera, including faces that touch several leaves.
  const auto& sky3dFaces = worldSky3d_.visibleFaces;
  std::vector<WorldVertex> sky3dVertices;
  std::vector<int> sky3dBatchForTriangle;
  // ---- T19: the plan, not a capped walk -----------------------------------
  // Before this, `accepted.size() >= kMaxTiles` skipped the material with a
  // `continue` and no counter: measured on cp_snakewater_final1 from the
  // reference frame, 51 of 148 materials were skipped that way while the trace
  // read `capped=51` and named none of them. planWorldTiles gives every source
  // an outcome -- a batch and a tile, or a refusal with a name -- and sizes
  // each atlas to the tiles it actually holds.
  std::vector<WorldTileSource> requests;
  requests.reserve(textures.size());
  for (const auto& source : textures) {
    WorldTileSource request;
    request.material = source.material;
    // I-23: carried into the plan so the rescue pass can name the materials whose
    // alpha path has no tile, rather than guessing from the VMT a second time.
    request.translucent = source.translucent || source.additive;
    request.width = source.width;
    request.height = source.height;
    request.sourceWidth = source.sourceWidth > 0 ? source.sourceWidth : source.width;
    request.sourceHeight = source.sourceHeight > 0 ? source.sourceHeight : source.height;
    request.rgbaBytes = source.rgba.size();
    request.blendDeclared = source.blendDeclared;
    // Only a layer that was fetched enters the plan. `blendRgba` is empty both
    // when the switch withheld it and when it did not resolve, so the atlas a
    // `--world-blend off` run builds has the same rectangles as the on run --
    // which is what keeps the two frames differing by the shader branch alone.
    request.blendBytes = source.blendRgba.size();
    request.modulateBytes = source.blendModulateRgba.size();
    // T27: the two normal layers enter the plan only when their switch is on
    // and main.cpp actually fetched pixels. Both halves matter: with the switch
    // off the atlas must not exist (the default frame is byte-identical), and a
    // declared-but-unresolved `$bumpmap` must not price a texture it cannot
    // fill.
    request.bumpBytes = worldMaterialBumpEnabled_ ? source.bumpRgba.size() : 0;
    request.bump2Bytes = (worldMaterialBumpEnabled_ && worldBump2Enabled_)
      ? source.bump2Rgba.size() : 0;
    requests.push_back(std::move(request));
  }
  // The low-memory fetch already limits tiles to its smaller texture extent.
  // Price those tiles at their actual grid size, including the replicated border.
  WorldAtlasPlanOptions planOptions;
  const bool compactTiles = settings_.preset == QualityPreset::LowMemory;
  if (compactTiles) {
    planOptions.tileSize = static_cast<std::uint32_t>(settings_.textureAtlasMax)
      + 2u * planOptions.tileBorder;
  }
  // D-33b: the budget the plan prices against, from the adapter when the extent
  // asked for is above the baseline and from the historical constant otherwise.
  // Set here, before the tiles raise the ceiling, so the planner sees both the
  // extent it may use and the bytes it may spend in the same call.
  planOptions.budgetBytes = atlasBudgetBytes();
  for (const auto& source : textures) {
    const std::uint32_t extent = std::max(source.width, source.height);
    if (extent + 2u * planOptions.tileBorder > planOptions.tileSize) {
      planOptions.tileSize = extent + 2u * planOptions.tileBorder;
    }
  }
  WorldAtlasPlan plan = planWorldTiles(requests, planOptions);
  // I-23: the budget refusal is charged per batch and ends the plan, so a
  // translucent material in a refused batch never gets a tile and therefore never
  // reaches the tiled alpha branch. Rescue exactly those materials into a batch
  // priced against the budget that is left; the planner itself is unchanged.
  if (worldAtlasTranslucentRescue_) {
    worldTileRescueTranslucent(plan, requests,
      compactTiles ? planOptions : WorldAtlasPlanOptions{});
  }
  worldAtlasPlanReason_ = plan.reason;
  worldTilesTiled_ = plan.accepted;
  worldTilesRefused_ = plan.refused;
  worldTilesRefusedMalformed_ = plan.refusedMalformed;
  worldTilesRefusedDuplicate_ = plan.refusedDuplicate;
  worldTilesRefusedBudget_ = plan.refusedBudget;
  // I-23: the count is taken from the post-rescue slots: a rescued material is
  // tiled, so it is not counted -- but the same loop reports every translucent
  // material still without a tile. That is the number the negative frame pins.
  worldTilesRefusedTranslucent_ = 0;
  for (std::size_t index = 0; index < textures.size(); ++index) {
    if (textures[index].translucent && plan.slots[index].batch < 0) {
      ++worldTilesRefusedTranslucent_;
    }
  }
  worldAtlasBatches_ = plan.batches.size();
  worldAtlasLayerBytes_ = plan.albedoBytes + plan.blendBytes + plan.modulateBytes
    + plan.bumpBytes + plan.bump2Bytes;
  worldTileTable_.clear();
  worldTileTable_.reserve(textures.size());
  for (std::size_t index = 0; index < textures.size(); ++index) {
    WorldTileReading reading;
    reading.material = textures[index].material;
    reading.batch = plan.slots[index].batch;
    reading.tile = plan.slots[index].tile;
    reading.width = static_cast<int>(plan.slots[index].width);
    reading.height = static_cast<int>(plan.slots[index].height);
    reading.x = static_cast<int>(plan.slots[index].x);
    reading.y = static_cast<int>(plan.slots[index].y);
    reading.sourceWidth = static_cast<int>(plan.slots[index].sourceWidth);
    reading.sourceHeight = static_cast<int>(plan.slots[index].sourceHeight);
    if (plan.slots[index].batch >= 0) {
      const auto& placed = plan.batches[static_cast<std::size_t>(plan.slots[index].batch)];
      reading.atlasWidth = static_cast<int>(placed.width);
      reading.atlasHeight = static_cast<int>(placed.height);
    }
    reading.blend = plan.slots[index].blend;
    reading.modulate = plan.slots[index].modulate;
    // T96: the consumption side, decided here because this is the only place
    // that knows both the material's keys and the plan's verdict.
    reading.translucent = textures[index].translucent;
    reading.alphaTest = textures[index].alphaTest;
    // task-34: the threshold the vertex walk bakes into featureMask bits 12..19.
    reading.alphaTestReference = textures[index].alphaTestReference;
    if (plan.slots[index].batch < 0) {
      reading.alphaMode = (reading.translucent || reading.alphaTest) ? "refused" : "opaque";
      reading.alphaReason = reading.translucent || reading.alphaTest
        ? "the material declares an alpha key but got no atlas tile" : "no alpha key";
    } else if (reading.alphaTest) {
      reading.alphaMode = "cutout";
      reading.alphaReason = "$alphatest";
    } else if (reading.translucent && !worldAlphaBlendState_) {
      reading.alphaMode = "refused";
      reading.alphaReason = "the world pass has no alpha blend state";
    } else if (reading.translucent) {
      reading.alphaMode = "blended";
      reading.alphaReason = "$translucent";
    } else if (textures[index].additive) {
      reading.alphaMode = "blended";
      reading.alphaReason = "$additive";
    } else {
      reading.alphaMode = "opaque";
      reading.alphaReason = "no alpha key";
    }
    reading.reason = plan.slots[index].batch >= 0
      ? "tiled" : worldTileRefusalName(plan.refusals[index]);
    worldTileTable_.push_back(std::move(reading));
  }
  worldBlendAccepted_ = plan.accepted;
  worldBlendAcceptedLayers_ = 0;
  for (const auto& slot : plan.slots) if (slot.batch >= 0 && slot.blend) ++worldBlendAcceptedLayers_;
  if (plan.accepted == 0) {
    // Nothing to bind. The caller falls back to the single material texture,
    // and the reason says which refusal emptied the plan rather than "upload
    // failed".
    worldAtlasReason_ = plan.reason;
    worldAtlasSize_ = 0;
    worldAtlasBytes_ = 0;
    worldAtlasCount_ = 0;
    worldAtlasTotalBytes_ = 0;
    lastError_ = HRESULT_FROM_WIN32(ERROR_NO_DATA);
    return false;
  }

  // One CPU-side buffer per batch and layer, painted tile by tile. The batch's
  // own width is the row stride: a batch of 20 tiles is 5x4, and using batch
  // 0's 8x8 stride for it would write past the end.
  std::vector<std::vector<std::uint8_t>> atlasPixels(plan.batches.size());
  std::vector<std::vector<std::uint8_t>> blendPixels(plan.batches.size());
  std::vector<std::vector<std::uint8_t>> modulatePixels(plan.batches.size());
  // T27: the two normal-map layers. Their fill is the neutral normal
  // (128,128,255) rather than the albedo fill (88): a texel a material did not
  // write must decode to "straight up", so a stray sample is a no-op instead of
  // a plausible-looking tilt that a frame would show as shading.
  std::vector<std::vector<std::uint8_t>> bumpPixels(plan.batches.size());
  std::vector<std::vector<std::uint8_t>> bump2Pixels(plan.batches.size());
  // The detail layer's fill is opaque black. No vertex samples it -- bit 2 of
  // the mask is set from the same set of materials that was blitted here -- and
  // black is chosen so that a regression which sampled the fill anyway would
  // show as a crushed surface rather than as a plausible one: the modulate,
  // additive and multiply branches all collapse toward 0 on it.
  std::vector<std::vector<std::uint8_t>> detailPixels(plan.batches.size());
  const auto makeNeutral = [](std::size_t bytes, std::uint8_t r, std::uint8_t g,
                              std::uint8_t b) {
    std::vector<std::uint8_t> pixels(bytes, 0);
    for (std::size_t at = 0; at + 3 < pixels.size(); at += 4u) {
      pixels[at + 0] = r; pixels[at + 1] = g; pixels[at + 2] = b; pixels[at + 3] = 255u;
    }
    return pixels;
  };
  for (std::size_t batch = 0; batch < plan.batches.size(); ++batch) {
    atlasPixels[batch].assign(static_cast<std::size_t>(plan.batches[batch].albedoBytes), worldAtlasFill);
  }
  std::unordered_set<std::string> blendedMaterials;
  std::unordered_set<std::string> modulatedMaterials;
  std::unordered_set<std::string> terrainMaterials;
  std::unordered_set<std::string> bumpMaterials;
  std::unordered_set<std::string> bump2Materials;
  std::unordered_set<std::string> detailBlitMaterials;
  std::size_t blendTiles = 0, blendModulateTiles = 0, malformedLayers = 0;
  for (std::size_t index = 0; index < textures.size(); ++index) {
    const WorldTileSlot& slot = plan.slots[index];
    if (slot.batch < 0) continue;
    const auto& source = textures[index];
    const auto& batch = plan.batches[static_cast<std::size_t>(slot.batch)];
    const std::size_t expected = static_cast<std::size_t>(slot.width) * slot.height * 4u;
    worldTileBlit(atlasPixels[slot.batch], batch.width, slot.x, slot.y, slot.width, slot.height,
      source.rgba);
    // A layer whose byte count does not match its tile is refused rather than
    // sampled: reading past the end of it would paint whatever the allocator
    // left there, and that picture would look like a finding.
    if (source.blendDeclared) terrainMaterials.insert(source.material);
    const bool hasBlend = worldBlendEnabled_ && !source.blendRgba.empty();
    if (hasBlend && source.blendRgba.size() != expected) {
      ++malformedLayers;
    } else if (hasBlend) {
      if (blendPixels[slot.batch].empty()) {
        blendPixels[slot.batch].assign(atlasPixels[slot.batch].size(), worldAtlasFill);
      }
      worldTileBlit(blendPixels[slot.batch], batch.width, slot.x, slot.y, slot.width, slot.height,
        source.blendRgba);
      blendedMaterials.insert(source.material);
      ++blendTiles;
    } else {
      worldTileTable_[index].blend = false;
    }
    const bool hasModulate = !source.blendModulateRgba.empty();
    if (hasModulate && source.blendModulateRgba.size() != expected) {
      ++malformedLayers;
    } else if (hasModulate && blendedMaterials.count(source.material)) {
      if (modulatePixels[slot.batch].empty()) {
        modulatePixels[slot.batch].assign(atlasPixels[slot.batch].size(), worldAtlasFill);
      }
      worldTileBlit(modulatePixels[slot.batch], batch.width, slot.x, slot.y, slot.width, slot.height,
        source.blendModulateRgba);
      modulatedMaterials.insert(source.material);
      ++blendModulateTiles;
    } else {
      worldTileTable_[index].modulate = false;
    }
    if (!blendedMaterials.count(source.material)) worldTileTable_[index].blend = false;
    // ---- T27: the two normal layers ---------------------------------------
    // Each is resampled from the material's tile grid (where main.cpp put it)
    // into the feature atlas' own rectangle. The feature atlas is the same
    // rectangles in normalised space at 1/featureScale the resolution, so the
    // albedo uv addresses it without a second texcoord. A rectangle that cannot
    // be placed leaves the material's bit clear (the atlas has no texel under
    // its uv, and "sampled the filler" would be reported as applied).
    const auto blitFeature = [&](const std::vector<std::uint8_t>& rgba,
                                 std::vector<std::uint8_t>& target, WorldFeatureState& state,
                                 std::uint8_t fill) {
      if (rgba.empty()) return false;
      if (rgba.size() != expected) return false;
      WorldFeatureTileRect rect;
      if (!worldFeatureTileRect(slot, batch.width, batch.height, batch.featureWidth,
                                batch.featureHeight, rect)) {
        return false;
      }
      std::vector<std::uint8_t> resampled;
      if (!resampleRgba(rgba, slot.width, slot.height, rect.width, rect.height, resampled)) {
        return false;
      }
      if (target.empty()) target = makeNeutral(static_cast<std::size_t>(batch.featureBytes),
                                               fill, fill, fill);
      worldTileBlit(target, batch.featureWidth, rect.x, rect.y, rect.width, rect.height, resampled);
      ++state.tiles;
      return true;
    };
    if (worldMaterialBumpEnabled_ && blitFeature(source.bumpRgba, bumpPixels[slot.batch],
                                                 worldBumpFeature_, 128u)) {
      worldTileTable_[index].bump = true;
      bumpMaterials.insert(source.material);
    }
    if (worldMaterialBumpEnabled_ && worldBump2Enabled_
        && blitFeature(source.bump2Rgba, bump2Pixels[slot.batch], worldBump2Feature_, 128u)) {
      worldTileTable_[index].bump2 = true;
      bump2Materials.insert(source.material);
    }
    if (worldDetailEnabled_ && blitFeature(source.detailRgba, detailPixels[slot.batch],
                                           worldDetailFeature_, 0u)) {
      worldTileTable_[index].detail = true;
      detailBlitMaterials.insert(source.material);
    }
  }
  worldBlendTiles_ = blendTiles;
  worldBlendModulateTiles_ = blendModulateTiles;
  worldBlendMalformedLayers_ = malformedLayers;
  worldBlendVertices_ = 0;
  worldBlendModulateVertices_ = 0;
  worldBumpFeature_.materials = bumpMaterials.size();
  worldBump2Feature_.materials = bump2Materials.size();
  worldDetailFeature_.materials = detailBlitMaterials.size();
  // Diagnostic: `TF2_NATIVE_DUMP_ATLAS=<dir>` writes each batch's CPU-side
  // layers as PPM plus a text map of where every tile landed. A layer whose
  // pixels disagree with what the frame shows can then be looked at directly
  // instead of inferred from the picture it produces; the file names carry the
  // batch and the map carries the tile rectangle, so a noisy region of a frame
  // can be traced back to the exact texels that fed it.
  if (const char* dumpDirectory = std::getenv("TF2_NATIVE_DUMP_ATLAS")) {
    // `alpha` writes the alpha channel as a grey image: the cutout a
    // `$alphatest` material's discard is decided by is the one channel a PPM of
    // the colour cannot show, and a fence whose alpha is wrong looks like a
    // correct texture in every colour dump.
    const auto writePpm = [](const std::string& path, const std::vector<std::uint8_t>& pixels,
                             std::uint32_t width, std::uint32_t height, bool alpha = false) {
      std::FILE* file = std::fopen(path.c_str(), "wb");
      if (file == nullptr) return;
      std::fprintf(file, "P6\n%u %u\n255\n", width, height);
      for (std::size_t at = 0; at + 3 < pixels.size(); at += 4u) {
        if (alpha) {
          const std::uint8_t grey = pixels[at + 3];
          const std::uint8_t triple[3] = {grey, grey, grey};
          std::fwrite(triple, 1, 3, file);
        } else {
          std::fwrite(&pixels[at], 1, 3, file);
        }
      }
      std::fclose(file);
    };
    std::string atlasMap;
    atlasMap += "TF2 native world atlas dump\n";
    for (std::size_t batch = 0; batch < plan.batches.size(); ++batch) {
      const auto& layout = plan.batches[batch];
      char name[64];
      std::snprintf(name, sizeof(name), "\\batch%zu", batch);
      const std::string prefix = std::string(dumpDirectory) + name;
      writePpm(prefix + "-albedo.ppm", atlasPixels[batch], layout.width, layout.height);
      writePpm(prefix + "-albedo-alpha.ppm", atlasPixels[batch], layout.width, layout.height, true);
      if (!blendPixels[batch].empty()) writePpm(prefix + "-blend.ppm", blendPixels[batch], layout.width, layout.height);
      if (!modulatePixels[batch].empty()) writePpm(prefix + "-modulate.ppm", modulatePixels[batch], layout.width, layout.height);
      if (!bumpPixels[batch].empty()) writePpm(prefix + "-bump.ppm", bumpPixels[batch], layout.width, layout.height);
      if (!bump2Pixels[batch].empty()) writePpm(prefix + "-bump2.ppm", bump2Pixels[batch], layout.width, layout.height);
      char line[256];
      std::snprintf(line, sizeof(line), "batch %zu %ux%u tiles=%d\n", batch, layout.width, layout.height, layout.tiles);
      atlasMap += line;
    }
    for (std::size_t index = 0; index < plan.slots.size(); ++index) {
      const auto& slot = plan.slots[index];
      if (slot.batch < 0) continue;
      char line[512];
      std::snprintf(line, sizeof(line), "tile %d batch %d x=%u y=%u w=%u h=%u src=%ux%u blend=%d modulate=%d material=%s\n",
        slot.tile, slot.batch, slot.x, slot.y, slot.width, slot.height,
        slot.sourceWidth, slot.sourceHeight, slot.blend ? 1 : 0, slot.modulate ? 1 : 0,
        index < textures.size() ? textures[index].material.c_str() : "?");
      atlasMap += line;
    }
    const std::string mapPath = std::string(dumpDirectory) + "\\atlas-map.txt";
    if (std::FILE* file = std::fopen(mapPath.c_str(), "wb")) {
      std::fwrite(atlasMap.data(), 1, atlasMap.size(), file);
      std::fclose(file);
    }
  }
  // T12's 67.6 MiB note still applies per batch: a batch of 64 tiles is over the
  // 64 MiB guard the ordinary textures use, and that guard exists to catch a
  // runaway allocation rather than to refuse the size this pass is built around.
  // The whole plan's cost is bounded by the planner's budget and reported.
  worldAtlasTextures_.clear();
  worldBlendAtlasTextures_.clear();
  worldModulateAtlasTextures_.clear();
  worldBumpAtlasTextures_.clear();
  worldBump2AtlasTextures_.clear();
  // Owner 2026-11-26 20:15 (lead): the detail layer belongs to the same set. The old
  // five-line clear left it behind, so a second upload appended to the previous
  // upload's list and the per-batch draw indexed the wrong view.
  worldDetailAtlasTextures_.clear();
  // The single-atlas readings are the largest atlas, not batch 0's: a gate that
  // asked "is there a 4112-wide, 64-MiB atlas" still gets the atlas it meant,
  // and the total is reported separately.
  worldAtlasSize_ = 0;
  worldAtlasBytes_ = 0;
  worldAtlasCount_ = plan.batches.size();
  worldAtlasTotalBytes_ = plan.albedoBytes;
  for (const auto& layout : plan.batches) {
    worldAtlasSize_ = std::max(worldAtlasSize_, static_cast<std::size_t>(layout.width));
    worldAtlasBytes_ = std::max(worldAtlasBytes_, layout.albedoBytes);
  }
  worldAtlasBlendBatches_ = 0;
  std::string atlasError;
  for (std::size_t batch = 0; batch < plan.batches.size(); ++batch) {
    const auto& layout = plan.batches[batch];
    const std::uint64_t atlasBudget = std::max<std::uint64_t>(64ull * 1024ull * 1024ull,
      layout.albedoBytes);
    Texture2D albedo;
    if (!albedo.createMipped(device_.Get(), context_.Get(), atlasPixels[batch], layout.width, layout.height,
                       &atlasError, atlasBudget)) {
      worldAtlasReason_ = atlasError.empty() ? "the world atlas texture was refused" : atlasError;
      // Owner 2026-11-26 19:45: keep the device's own HRESULT rather than a blanket
      // E_FAIL. E_OUTOFMEMORY is the one refusal the caller can answer with a
      // smaller request, and main.cpp asks exactly that question.
      lastError_ = deviceError(albedo.failureHresult());
      return false;
    }
    worldAtlasTextures_.push_back(std::move(albedo));
    if (!blendPixels[batch].empty()) {
      Texture2D blend;
      if (!blend.createMipped(device_.Get(), context_.Get(), blendPixels[batch], layout.width, layout.height,
                        &atlasError, atlasBudget)) {
        worldAtlasReason_ = atlasError.empty() ? "the blend atlas texture was refused" : atlasError;
        lastError_ = deviceError(blend.failureHresult());
        return false;
      }
      worldBlendAtlasTextures_.push_back(std::move(blend));
      ++worldAtlasBlendBatches_;
    } else {
      worldBlendAtlasTextures_.emplace_back();
    }
    if (!modulatePixels[batch].empty()) {
      Texture2D modulate;
      if (!modulate.createMipped(device_.Get(), context_.Get(), modulatePixels[batch], layout.width, layout.height,
                           &atlasError, atlasBudget)) {
        worldAtlasReason_ = atlasError.empty()
          ? "the blend modulate atlas texture was refused" : atlasError;
        lastError_ = deviceError(modulate.failureHresult());
        return false;
      }
      worldModulateAtlasTextures_.push_back(std::move(modulate));
    } else {
      worldModulateAtlasTextures_.emplace_back();
    }
    // T27: the normal-map layers, one texture per batch at the feature
    // resolution. Empty when the switch was off or no tile in this batch asked
    // for the layer, which is what keeps an off run's allocation identical to
    // the pre-T27 build.
    const std::uint64_t featureBudget = std::max<std::uint64_t>(64ull * 1024ull * 1024ull,
      layout.featureBytes);
    if (!bumpPixels[batch].empty()) {
      Texture2D bump;
      if (!bump.createMipped(device_.Get(), context_.Get(), bumpPixels[batch], layout.featureWidth,
                       layout.featureHeight, &atlasError, featureBudget)) {
        worldAtlasReason_ = atlasError.empty()
          ? "the bump atlas texture was refused" : atlasError;
        lastError_ = deviceError(bump.failureHresult());
        return false;
      }
      worldBumpAtlasTextures_.push_back(std::move(bump));
    } else {
      worldBumpAtlasTextures_.emplace_back();
    }
    if (!bump2Pixels[batch].empty()) {
      Texture2D bump2;
      if (!bump2.createMipped(device_.Get(), context_.Get(), bump2Pixels[batch], layout.featureWidth,
                        layout.featureHeight, &atlasError, featureBudget)) {
        worldAtlasReason_ = atlasError.empty()
          ? "the bump2 atlas texture was refused" : atlasError;
        lastError_ = deviceError(bump2.failureHresult());
        return false;
      }
      worldBump2AtlasTextures_.push_back(std::move(bump2));
    } else {
      worldBump2AtlasTextures_.emplace_back();
    }
    // The detail layer, same rectangle rule and same budget as the normals.
    if (!detailPixels[batch].empty()) {
      Texture2D detail;
      if (!detail.createMipped(device_.Get(), context_.Get(), detailPixels[batch], layout.featureWidth,
                         layout.featureHeight, &atlasError, featureBudget)) {
        worldAtlasReason_ = atlasError.empty()
          ? "the detail atlas texture was refused" : atlasError;
        lastError_ = deviceError(detail.failureHresult());
        return false;
      }
      worldDetailAtlasTextures_.push_back(std::move(detail));
    } else {
      worldDetailAtlasTextures_.emplace_back();
    }
    // These staging pixels have been copied into the device textures. Release
    // them before allocating the world geometry buffers below.
    std::vector<std::uint8_t>{}.swap(atlasPixels[batch]);
    std::vector<std::uint8_t>{}.swap(blendPixels[batch]);
    std::vector<std::uint8_t>{}.swap(modulatePixels[batch]);
    std::vector<std::uint8_t>{}.swap(bumpPixels[batch]);
    std::vector<std::uint8_t>{}.swap(bump2Pixels[batch]);
    std::vector<std::uint8_t>{}.swap(detailPixels[batch]);
  }
  worldAtlasReason_ = "bound";
  // The old single-atlas members keep their meaning for the two other passes
  // that still sample one texture (the entity and projectile draws use
  // `texture_`, not these). Batch 0 is what they would need if they ever did.
  worldBlendTexture_.reset();
  worldBlendModulateTexture_.reset();

  float minX = std::numeric_limits<float>::max(), maxX = std::numeric_limits<float>::lowest();
  float minY = std::numeric_limits<float>::max(), maxY = std::numeric_limits<float>::lowest();
  float minZ = std::numeric_limits<float>::max(), maxZ = std::numeric_limits<float>::lowest();
  for (const auto& triangle : map.triangles) for (const auto& point : {triangle.a, triangle.b, triangle.c}) {
    minX = std::min(minX, point.x); maxX = std::max(maxX, point.x);
    minY = std::min(minY, point.y); maxY = std::max(maxY, point.y);
    minZ = std::min(minZ, point.z); maxZ = std::max(maxZ, point.z);
  }
  const float spanX = std::max(maxX - minX, 1.0f), spanY = std::max(maxY - minY, 1.0f), spanZ = std::max(maxZ - minZ, 1.0f);
  const float horizontalSpan = std::max(spanX, spanY), horizontalScale = 1.8f / horizontalSpan;
  const float centerX = (minX + maxX) * 0.5f, centerY = (minY + maxY) * 0.5f;
  std::vector<WorldVertex> vertices;
  vertices.reserve(map.triangles.size() * 3);
  // T27: the feature material counts are counted off the BITS THE VERTICES
  // CARRY, not off the blit set. A material can be blitted into an atlas and
  // still have no vertex that samples it (the product path refuses layer 2 when
  // layer 1 is absent); reporting the blit set would say five materials apply
  // while the shader sees one.
  std::unordered_set<std::string> bumpVertexMaterials;
  std::unordered_set<std::string> bump2VertexMaterials;
  std::unordered_set<std::string> detailVertexMaterials;
  // T12: 256 buckets over [0,1]. The count of distinct buckets is what
  // separates "the painted weights arrived" from "a constant was written".
  std::vector<unsigned char> weightBuckets(256, 0);
  // T27: the same instrument for `$bumpmap2`'s lerp weight, because the SDK
  // blends layer 2's normal by the vertex's blend factor -- a constant 1 and a
  // painted gradient both draw a picture, and only the distribution tells them
  // apart.
  std::vector<unsigned char> bump2WeightBuckets(256, 0);
  std::unordered_set<std::string> detailMaterials;
  std::size_t lightmappedVertices = 0;
  std::size_t displacedTriangles = 0;
  std::size_t waterTriangles = 0;
  const auto convert = [&](const BspVertex& point, const BspVertex& normal) {
    return WorldVertex{(point.x - centerX) * horizontalScale, (point.y - centerY) * horizontalScale, (point.z - minZ) * horizontalScale + 0.1f, 0.62f, 0.65f, 0.68f, 0.0f, 0.0f, 0.0f, normal.x, normal.y, normal.z};
  };
  // T19: material -> its slot in the plan. A material the plan refused is
  // absent here, and the vertex loop's else branch is then the flat fallback the
  // shader already implements -- the same branch a material with no texture has
  // always taken, which is why an omission is a shade and not a wrong tile.
  std::unordered_map<std::string, std::size_t> tileByMaterial;
  tileByMaterial.reserve(plan.accepted);
  for (std::size_t index = 0; index < textures.size(); ++index) {
    if (plan.slots[index].batch >= 0) tileByMaterial.emplace(textures[index].material, index);
  }
  // A triangle whose material got no tile is still drawn: its vertex alpha is
  // 0, the pixel shader's `lerp(colour.rgb, sampled * colour.rgb, alpha)` then
  // uses the flat shade, and untiled geometry is a picture of the map rather
  // than a hole. It rides in batch 0 so it has an atlas to be drawn with, and
  // the flat branch is what keeps that atlas from painting it.
  const std::int16_t untiledBatch = plan.batches.empty() ? -1 : 0;
  worldTriangleBatch_.assign(map.triangles.size(), untiledBatch);
  // The ordinal of the triangle inside the buffer being uploaded, which is what
  // an index has to be built from. It equals the map's own ordinal unless the
  // terrain filter drops a triangle, and in that mode no batch is built at all
  // (see below), so the two never disagree where it matters.
  std::size_t uploadedTriangle = 0;
  // T101: how many vertices carry the fog bit in THIS upload. Declared here, next
  // to the ordinal it is read beside, because the single-material overload above
  // has its own copy of the same locals and a shared name would be two counters.
  std::size_t fogVertices = 0;
  for (const auto& triangle : map.triangles) {
    // T12: the terrain-only frame. The bounds above were taken over every
    // triangle on purpose, so filtering here leaves the terrain at exactly the
    // position and scale it has in the full frame -- a mask taken from a
    // re-centred world would not overlay the picture it is meant to bound.
    if (worldTerrainOnly_ && terrainMaterials.count(triangle.material) == 0) continue;
    // N06 diagnostic: drop every triangle of one material by substring, so the
    // geometry a cutout material hides can be seen and traced directly. The
    // command line cannot take another switch (MSVC C1061 on main.cpp's chain),
    // so it is an environment knob; empty is off and the upload is unchanged.
    static const std::string hiddenMaterial = [] {
      const char* raw = std::getenv("TF2_NATIVE_HIDE_MATERIAL");
      return std::string(raw != nullptr ? raw : "");
    }();
    if (!hiddenMaterial.empty() && triangle.material.find(hiddenMaterial) != std::string::npos) continue;
    // N06 diagnostic, the inverse of the knob above: keep only the triangles of
    // one material so its raster can be looked at on its own, with nothing
    // behind it. Empty is off.
    static const std::string onlyMaterial = [] {
      const char* raw = std::getenv("TF2_NATIVE_ONLY_MATERIAL");
      return std::string(raw != nullptr ? raw : "");
    }();
    if (!onlyMaterial.empty() && triangle.material.find(onlyMaterial) == std::string::npos) continue;
    const auto ab = BspVertex{triangle.b.x - triangle.a.x, triangle.b.y - triangle.a.y, triangle.b.z - triangle.a.z};
    const auto ac = BspVertex{triangle.c.x - triangle.a.x, triangle.c.y - triangle.a.y, triangle.c.z - triangle.a.z};
    const float nx = ab.y * ac.z - ab.z * ac.y, ny = ab.z * ac.x - ab.x * ac.z, nz = ab.x * ac.y - ab.y * ac.x;
    const float normalLength = std::sqrt(nx * nx + ny * ny + nz * nz);
    const auto normal = normalLength > 1e-6f ? BspVertex{nx / normalLength, ny / normalLength, nz / normalLength} : BspVertex{0.0f, 0.0f, 1.0f};
    auto a = convert(triangle.a, normal), b = convert(triangle.b, normal), c = convert(triangle.c, normal);
    const auto tile = tileByMaterial.find(triangle.material);
    if (tile != tileByMaterial.end()) {
      const WorldTileSlot& t = plan.slots[tile->second];
      const WorldTileBatch& batch = plan.batches[static_cast<std::size_t>(t.batch)];
      a.r = a.g = a.b = b.r = b.g = b.b = c.r = c.g = c.b = 1.0f;
      a.a = b.a = c.a = 1.0f;
      // The uv is normalised by THIS batch's atlas: a batch of 20 tiles is
      // 5x4, so its v is divided by four tile heights and not by the width of
      // the first atlas. T21: and it is normalised by the SOURCE size, not the
      // tile size -- `worldTileCoord` scales the wrapped texcoord by
      // extent/sourceSize, which is the downscale. Passing the tile size in
      // both places collapsed that ratio to 1 and made every downscaled
      // texture repeat: 70 of the 85 tiled materials on pl_odyssey.
      // ---- R2: `$basetexturetransform` -----------------------------------
      // Source re-maps the material's texcoord before the sampler ever sees it:
      // the shader computes p = (uv - center) * scale, rotates p, and adds
      // center + translate back (lightmappedgeneric_vs20.fxc:149-150). This is
      // applied to the texcoord handed to the atlas walk, so the wrap/tile
      // arithmetic below is unchanged. It is NOT applied to the lightmap uv,
      // which is a separate attribute assigned further down: the VMT defines the
      // transform as not affecting lightmaps.
      float au = triangle.au, av = triangle.av;
      float bu = triangle.bu, bv = triangle.bv;
      float cu = triangle.cu, cv = triangle.cv;
      {
        const WorldTexture& tiledMaterial = textures[tile->second];
        // The transform is normalised by the SOURCE size, the same denominator
        // `worldTileCoord` uses. Zero means this tile never recorded one (the tile
        // is its own source); without the number there is no normalised uv to
        // rotate, and inventing one would move the texture without saying so, so
        // the walk falls back to the face's own axes.
        if (tiledMaterial.baseTextureTransform && t.sourceWidth != 0 && t.sourceHeight != 0) {
          constexpr float kPi = 3.14159265358979323846f;
          const float angle = tiledMaterial.baseTransformRotate * kPi / 180.0f;
          const float cosAngle = std::cos(angle), sinAngle = std::sin(angle);
          const float sourceW = static_cast<float>(t.sourceWidth);
          const float sourceH = static_cast<float>(t.sourceHeight);
          const float centerU = tiledMaterial.baseTransformCenter[0];
          const float centerV = tiledMaterial.baseTransformCenter[1];
          const auto applyTransform = [&](float u, float v, float* outU, float* outV) {
            const float x = (u / sourceW - centerU) * tiledMaterial.baseTransformScale[0];
            const float y = (v / sourceH - centerV) * tiledMaterial.baseTransformScale[1];
            // Positive rotate turns the texture counter-clockwise as the player
            // sees it, and v runs down the image, so the rotation below is the
            // visual one (see the note in vmt_material.cpp).
            const float rx = x * cosAngle - y * sinAngle;
            const float ry = x * sinAngle + y * cosAngle;
            *outU = (rx + centerU + tiledMaterial.baseTransformTranslate[0]) * sourceW;
            *outV = (ry + centerV + tiledMaterial.baseTransformTranslate[1]) * sourceH;
          };
          applyTransform(triangle.au, triangle.av, &au, &av);
          applyTransform(triangle.bu, triangle.bv, &bu, &bv);
          applyTransform(triangle.cu, triangle.cv, &cu, &cv);
        }
      }
      if (worldUvPsEnabled() && t.sourceWidth != 0 && t.sourceHeight != 0
          && batch.width != 0 && batch.height != 0) {
        // G7: hand the shader the unwrapped uv plus the tile rectangle. The
        // mapping is worldTileCoord's own -- atlas = (tile + 0.5)/atlasSize +
        // frac(uv) * extent/atlasSize -- with the frac left to the sampler, so a
        // quad inside one tile rasterises exactly as it did before and only a
        // quad that crosses a tile boundary changes (it tiles instead of
        // stretching one copy of the texture across the whole face).
        const float invSourceW = 1.0f / static_cast<float>(t.sourceWidth);
        const float invSourceH = 1.0f / static_cast<float>(t.sourceHeight);
        const float invAtlasW = 1.0f / static_cast<float>(batch.width);
        const float invAtlasH = 1.0f / static_cast<float>(batch.height);
        const float tileU0 = (static_cast<float>(t.x) + 0.5f) * invAtlasW;
        const float tileV0 = (static_cast<float>(t.y) + 0.5f) * invAtlasH;
        const float tileUSpan = static_cast<float>(t.width) * invAtlasW;
        const float tileVSpan = static_cast<float>(t.height) * invAtlasH;
        a.u = au * invSourceW; a.v = av * invSourceH;
        b.u = bu * invSourceW; b.v = bv * invSourceH;
        c.u = cu * invSourceW; c.v = cv * invSourceH;
        a.tileU0 = b.tileU0 = c.tileU0 = tileU0;
        a.tileV0 = b.tileV0 = c.tileV0 = tileV0;
        a.tileUSpan = b.tileUSpan = c.tileUSpan = tileUSpan;
        a.tileVSpan = b.tileVSpan = c.tileVSpan = tileVSpan;
      } else {
        a.u = worldTileCoord(au, t.sourceWidth, t.x, t.width, batch.width);
        a.v = worldTileCoord(av, t.sourceHeight, t.y, t.height, batch.height);
        b.u = worldTileCoord(bu, t.sourceWidth, t.x, t.width, batch.width);
        b.v = worldTileCoord(bv, t.sourceHeight, t.y, t.height, batch.height);
        c.u = worldTileCoord(cu, t.sourceWidth, t.x, t.width, batch.width);
        c.v = worldTileCoord(cv, t.sourceHeight, t.y, t.height, batch.height);
      }
      // T12: a weight is handed to the shader only for a material that shipped
      // a second layer. A displacement whose VMT names one layer keeps the
      // sentinel, because the blend atlas has no tile under its uv and the
      // branch would sample the filler.
      if (blendedMaterials.count(triangle.material)) {
        a.blend = triangle.aAlpha; b.blend = triangle.bAlpha; c.blend = triangle.cAlpha;
        const float modulate = modulatedMaterials.count(triangle.material) ? 1.0f : 0.0f;
        a.blendModulate = b.blendModulate = c.blendModulate = modulate;
      } else {
        // T6.6: when $basetexture2 is missing or disabled, force single-layer
        // sentinel (-1) and disable modulate so the shader never samples an
        // unpopulated blend atlas slot as black.
        a.blend = b.blend = c.blend = -1.0f;
        a.blendModulate = b.blendModulate = c.blendModulate = 0.0f;
      }
      // T12: counted off the *vertex*, not off the triangle. The first version of
      // this loop read `triangle.aAlpha` here, so a mutation that forced the
      // vertex weight to a constant moved no reading at all -- measured, m3 read
      // distinctWeights=9 with every uploaded weight at 1. What reaches the
      // shader is the vertex, so the vertex is what is counted; the same rule the
      // lightmap counter above states.
      for (const float weight : {a.blend, b.blend, c.blend}) {
        if (!(weight >= 0.0f)) continue;
        ++worldBlendVertices_;
        if (a.blendModulate > 0.5f) ++worldBlendModulateVertices_;
        const float clamped = std::min(std::max(weight, 0.0f), 1.0f);
        weightBuckets[static_cast<std::size_t>(clamped * 255.0f + 0.5f)] = 1;
      }
      if (triangle.lightmapped) { a.lu = triangle.alu; a.lv = triangle.alv; b.lu = triangle.blu; b.lv = triangle.blv; c.lu = triangle.clu; c.lv = triangle.clv; }
      // ---- T27: the per-material feature inputs ---------------------------
      // The mask is built from the blits this upload performed, not from the
      // VMTs: `bumpMaterials` is filled in the same loop that wrote the atlas,
      // so "the bit is set" and "there is a texel under this uv" are the same
      // statement by construction.
      {
        const WorldTexture& material = textures[tile->second];
        int mask = 0;
        if (bumpMaterials.count(triangle.material)) mask |= 1;
        // T27: layer 2 has no base normal unless layer 1 was blitted, so the
        // product path only sets bit 2 when bit 0 is set. The diagnostic does
        // NOT set bit 2 on a material without layer 1: measured on this machine,
        // that state moved 38,538 px even with the layer-2 arm deleted, and it
        // still did after the layer-1 writes were made selects -- the state
        // itself, not one write, and the mechanism was not isolated. So the
        // diagnostic instead sets `featureDiag` (the shader's `feature.w`) and
        // lerps onto the base the frame already computed.
        const bool layer2Declared = bump2Materials.count(triangle.material) != 0;
        if (layer2Declared && (mask & 1) != 0) mask |= 2;
        const bool layer2Diagnostic = layer2Declared && worldBump2Diagnostic_;
        const bool detailDrawn = worldDetailEnabled_
          && detailBlitMaterials.count(triangle.material) != 0;
        if (detailDrawn) mask |= 4;
        // T96: the alpha keys, same per-vertex channel as the feature bits
        // above. Bit 8 = `$translucent`, bit 16 = `$alphatest`, set from the
        // VMT's own keys rather than from a global switch: the keys are per
        // material and the shader is told per vertex. This branch is reached only
        // for a material the plan gave a tile: a refused translucent material is
        // drawn by the untiled flat branch below with alpha=0 (opaque), and its
        // consumption row says mode=refused. That is why the I-23 rescue batch
        // exists -- a material refused by budget cannot be fixed by the shader,
        // because no texture rectangle holds its pixels. With
        // `--world-atlas-no-translucent-rescue` they stay refused and
        // `translucentRefused` counts exactly them.
        const bool isWorldGrate = (material.translucent || material.alphaTest) && !material.decal
          && (triangle.material.find("GRATE") != std::string::npos
              || triangle.material.find("grate") != std::string::npos);
        const bool alphaCutout = (material.alphaTest || isWorldGrate) && worldAlphaTest_;
        // Source prioritizes $alphatest over $translucent when both are declared
        // (e.g. sultry/fix/grate_nomipmaps), and metal grates (e.g. metalgrate013a2)
        // must write depth so static props behind them cannot overwrite the mesh.
        const bool alphaBlended = (material.translucent || material.additive) && !material.alphaTest && !isWorldGrate;
        if (alphaBlended) {
          mask |= 8;
          if (!material.decal
              && (triangle.material.find("GLASS") != std::string::npos
                  || triangle.material.find("glass") != std::string::npos
                  || triangle.material.find("WINDOW") != std::string::npos
                  || triangle.material.find("window") != std::string::npos)) {
            mask |= 2048;
          }
        }
        if (alphaCutout) {
          mask |= 16;
          // task-34: the material's own `$alphatestreference` rides the vertex:
          // bits 12..19 are q = round(reference * 255), bit 20 says a reference
          // is present at all. When the VMT declares none -- or declares exactly
          // Source's default 0.5 -- no bit is set and the shader keeps its
          // literal 0.5, so the frame the old hardcoded test produced is
          // reproduced bit for bit instead of being re-derived from q/255 (the
          // sampler is bilinear, so texel alpha is not always a multiple of
          // 1/255 and 128/255 would not be the same cut as 0.5).
          // 0.2 is exactly 51/255; the other map values land within 1/255.
          const float reference = std::isfinite(material.alphaTestReference)
            ? std::min(1.0f, std::max(0.0f, material.alphaTestReference)) : 0.5f;
          if (reference != 0.5f) {
            mask |= 1 << 20;
            mask |= static_cast<int>(reference * 255.0f + 0.5f) << 12;
          }
        }
        a.featureMask = b.featureMask = c.featureMask = static_cast<float>(mask);
        // Counted off what reached the vertex buffer, the same rule the feature
        // counters use: a declared material whose triangle never got here is
        // not a drawn triangle.
        if (alphaBlended) ++worldBlendedTriangleCount_;
        else if (alphaCutout) ++worldCutoutTriangleCount_;
        a.detailMode = b.detailMode = c.detailMode = static_cast<float>(material.detailMode);
        a.detailFactor = b.detailFactor = c.detailFactor = material.detailFactor;
        a.featureDiag = b.featureDiag = c.featureDiag = layer2Diagnostic ? 1.0f : 0.0f;
        // The face's own texture basis. Normalised here rather than in the
        // shader because it is constant across the face and already in map
        // space, which is the space the uv was computed in.
        float tx = triangle.uAxis[0], ty = triangle.uAxis[1], tz = triangle.uAxis[2];
        const float tlen = std::sqrt(tx * tx + ty * ty + tz * tz);
        if (tlen > 1.0e-6f) { tx /= tlen; ty /= tlen; tz /= tlen; }
        else { tx = 0.0f; ty = 0.0f; tz = 1.0f; }
        // The bitangent's sign: does cross(N, T) point along the map's +v axis?
        const float bx = normal.y * tz - normal.z * ty;
        const float by = normal.z * tx - normal.x * tz;
        const float bz = normal.x * ty - normal.y * tx;
        const float vSign = (bx * triangle.vAxis[0] + by * triangle.vAxis[1]
          + bz * triangle.vAxis[2]) < 0.0f ? -1.0f : 1.0f;
        a.tangentX = b.tangentX = c.tangentX = tx;
        a.tangentY = b.tangentY = c.tangentY = ty;
        a.tangentZ = b.tangentZ = c.tangentZ = tz;
        a.tangentSign = b.tangentSign = c.tangentSign = vSign;
        // Counted off the vertices, the same rule the blend weights above use:
        // a material in the set whose triangle never reached the buffer must not
        // read as applied.
        if ((mask & 1) != 0) {
          worldBumpFeature_.vertices += 3;
          bumpVertexMaterials.insert(triangle.material);
        }
        if ((mask & 2) != 0 || layer2Diagnostic) {
          worldBump2Feature_.vertices += 3;
          bump2VertexMaterials.insert(triangle.material);
          // The weight the shader will lerp layer 2's normal by: `max(blend,0)`,
          // saturate, exactly what the pixel shader computes.
          const float clamped = std::min(std::max(a.blend, 0.0f), 1.0f);
          bump2WeightBuckets[static_cast<std::size_t>(clamped * 255.0f + 0.5f)] = 1;
        }
        if ((mask & 4) != 0) {
          worldDetailFeature_.vertices += 3;
          detailMaterials.insert(triangle.material);
          detailVertexMaterials.insert(triangle.material);
        }
      }
      // T96 / T6.5: the value encodes (atlas batch * 8 + subMode), where
      // subMode = alphaMode * 2 + noCull, and alphaMode is
      // 0 = opaque, 1 = translucent, 2 = $decal, 3 = $additive.
      constexpr int kWorldSubModes = 8;
      const bool isTileGrate = (textures[tile->second].translucent || textures[tile->second].alphaTest)
        && !textures[tile->second].decal
        && (triangle.material.find("GRATE") != std::string::npos
            || triangle.material.find("grate") != std::string::npos);
      const bool isTileGlass = (textures[tile->second].translucent || textures[tile->second].additive)
        && !textures[tile->second].decal
        && (triangle.material.find("GLASS") != std::string::npos
            || triangle.material.find("glass") != std::string::npos
            || triangle.material.find("WINDOW") != std::string::npos
            || triangle.material.find("window") != std::string::npos);
      const int alphaMode = textures[tile->second].decal
        ? 2
        : ((textures[tile->second].additive && !textures[tile->second].alphaTest && !isTileGrate)
            ? 3
            : ((textures[tile->second].translucent && !textures[tile->second].alphaTest && !isTileGrate) ? 1 : 0));
      const int subMode = alphaMode * 2 + ((textures[tile->second].noCull || isTileGrate || isTileGlass) ? 1 : 0);
      worldTriangleBatch_[uploadedTriangle] = static_cast<std::int16_t>(
        static_cast<int>(t.batch) * kWorldSubModes + subMode);
    } else {
      const std::uint32_t hash = static_cast<std::uint32_t>(std::hash<std::string>{}(triangle.material));
      const float shade = 0.78f + static_cast<float>(hash % 23) / 100.0f;
      a.r = a.g = a.b = b.r = b.g = b.b = c.r = c.g = c.b = shade;
      // T59 diagnostic: the same shade, replaced by magenta on request so the untiled
      // set is countable in pixels. The alpha stays 0 -- that is what makes the pixel
      // shader take the flat branch at all.
      if (worldRefusedMask_) {
        a.r = b.r = c.r = 1.0f;
        a.g = b.g = c.g = 0.0f;
        a.b = b.b = c.b = 1.0f;
      }
      // The lightmap is per *face*, not per *texture*: a face whose material
      // was refused a tile still has its own RGBExp32 slice, and dropping its
      // light uv here would draw it flat. On snakewater the atlas covered 64 of
      // 148 materials before T19, so this branch was where most of the map's
      // lightmapped triangles lost their lighting -- the atlas was bound, the
      // status read Active, and most of the map sampled nothing.
      if (triangle.lightmapped) { a.lu = triangle.alu; a.lv = triangle.alv; b.lu = triangle.blu; b.lv = triangle.blv; c.lu = triangle.clu; c.lv = triangle.clv; }
    }
    // T101: the fog bit, after both the tiled and the untiled branch so it lands
    // on every triangle this pass draws -- an untiled material is still world
    // brush geometry drawn by the world pass, and a fog that skipped exactly the
    // surfaces the atlas refused would have a hole in the shape of a bug. The
    // bit is the only fog condition decided here; the pass-level switch rides the
    // constant's w, so a stale bit cannot fog an unfogged pass.
    if (worldFog_.enabled) {
      a.featureMask = static_cast<float>(static_cast<int>(a.featureMask) | 32);
      b.featureMask = static_cast<float>(static_cast<int>(b.featureMask) | 32);
      c.featureMask = static_cast<float>(static_cast<int>(c.featureMask) | 32);
      fogVertices += 3;
    }
    // Counted off the vertex, not off the triangle: the pixel shader samples
    // the lightmap when lightUv.x >= 0.0, so a counter keyed on
    // triangle.lightmapped would keep reporting the intent after the uv had
    // been dropped -- which is how a regression injection went unnoticed the
    // first time this instrument was written.
    if (a.lu >= 0.0f) lightmappedVertices += 3;
    // Counted here rather than trusted from the parse: this loop is what decides
    // how many triangles exist, and both tags are the parser's own on the
    // triangle it emitted -- a displacement face arrives already subdivided into
    // its grid, so a displaced triangle here is a tessellated one and the count
    // is the geometry the renderer will draw.
    if (triangle.displacement) ++displacedTriangles;
    if (triangle.water) ++waterTriangles;
    // T26: the same id write as the single-material overload above. Without it
    // `--world-face-id` is white on the product path, which is the path the
    // seam trace has to read.
    if (worldFaceIdUpload_ && triangle.faceIndex >= 0) {
      writeWorldFaceId(a.r, a.g, a.b, a.a, triangle.faceIndex);
      writeWorldFaceId(b.r, b.g, b.b, b.a, triangle.faceIndex);
      writeWorldFaceId(c.r, c.g, c.b, c.a, triangle.faceIndex);
    }
    vertices.push_back(a); vertices.push_back(b); vertices.push_back(c);
    // T105: the sky-3d copy, from the vertices that were just pushed rather than
    // from a second derivation: the atlas uv rewrite, the lightmap uv, the fog
    // bit and the box conversion are already in `a`, `b` and `c`. The sub-batch
    // is the same key the index buffer uses, recorded so the draw can bind that
    // batch's own atlas and feature views.
    if (triangle.faceIndex >= 0 && static_cast<std::size_t>(triangle.faceIndex) < sky3dFaces.size()
        && sky3dFaces[static_cast<std::size_t>(triangle.faceIndex)] != 0) {
      // I5: --world-sky-3d-fog. The world's own vertices get the fog bit when the
      // world pass is fogged, but an explicit sky-fog request has to be able to mark
      // the sky on its own terms, and this loop is the only place the sky's copy is
      // written. Mutating a/b/c here is safe: they were pushed into the world buffer
      // above, and what is being marked is this copy alone.
      if (worldSky3d_.fog) {
        a.featureMask = static_cast<float>(static_cast<int>(a.featureMask) | 32);
        b.featureMask = static_cast<float>(static_cast<int>(b.featureMask) | 32);
        c.featureMask = static_cast<float>(static_cast<int>(c.featureMask) | 32);
      }
      sky3dVertices.push_back(a);
      sky3dVertices.push_back(b);
      sky3dVertices.push_back(c);
      const int encoded = static_cast<int>(worldTriangleBatch_[uploadedTriangle]);
      const int subBatch = encoded >= 0
        ? (encoded % 8) * static_cast<int>(plan.batches.size()) + (encoded / 8)
        : -1;
      sky3dBatchForTriangle.push_back(subBatch);
    }
    ++uploadedTriangle;
  }
  // T12: the weight distribution, summarised from the buckets the loop filled.
  // Computed here rather than in the pixel shader because it is a fact about
  // what was uploaded, and a shader-side counter would be a reading about the
  // branch rather than about the geometry.
  worldBlendWeightMin_ = -1.0f;
  worldBlendWeightMax_ = -1.0f;
  worldBlendDistinctWeights_ = 0;
  for (std::size_t bucket = 0; bucket < weightBuckets.size(); ++bucket) {
    if (!weightBuckets[bucket]) continue;
    const float value = static_cast<float>(bucket) / 255.0f;
    if (worldBlendWeightMin_ < 0.0f || value < worldBlendWeightMin_) worldBlendWeightMin_ = value;
    if (value > worldBlendWeightMax_) worldBlendWeightMax_ = value;
    ++worldBlendDistinctWeights_;
  }
  // T27: the detail layer's material count, and `$bumpmap2`'s weight
  // distribution -- the reading that separates the painted blend from a
  // constant.
  worldBumpFeature_.materials = bumpVertexMaterials.size();
  worldBump2Feature_.materials = bump2VertexMaterials.size();
  worldDetailFeature_.materials = detailVertexMaterials.size();
  worldDetailFeature_.tiles = detailMaterials.size();
  worldBump2Feature_.bump2WeightMin = -1.0f;
  worldBump2Feature_.bump2WeightMax = -1.0f;
  worldBump2Feature_.bump2DistinctWeights = 0;
  for (std::size_t bucket = 0; bucket < bump2WeightBuckets.size(); ++bucket) {
    if (!bump2WeightBuckets[bucket]) continue;
    const float value = static_cast<float>(bucket) / 255.0f;
    if (worldBump2Feature_.bump2WeightMin < 0.0f
        || value < worldBump2Feature_.bump2WeightMin) {
      worldBump2Feature_.bump2WeightMin = value;
    }
    if (value > worldBump2Feature_.bump2WeightMax) worldBump2Feature_.bump2WeightMax = value;
    ++worldBump2Feature_.bump2DistinctWeights;
  }
  // T12: an empty filter result is a refusal, not a zero-triangle buffer.
  // CreateBuffer with ByteWidth 0 fails on its own, but it fails with E_FAIL
  // and no reason; the caller would then see `uploadedWorld == false` and,
  // before the fallback was guarded, draw the whole world in `terrain` mode.
  if (vertices.empty()) {
    worldAtlasReason_ = worldTerrainOnly_
      ? "the terrain filter kept no triangle, so nothing was uploaded"
      : "the map produced no vertex, so nothing was uploaded";
    lastError_ = HRESULT_FROM_WIN32(ERROR_NO_DATA);
    return false;
  }
  D3D11_BUFFER_DESC description{};
  description.ByteWidth = static_cast<UINT>(vertices.size() * sizeof(WorldVertex));
  description.Usage = D3D11_USAGE_DEFAULT;
  description.BindFlags = D3D11_BIND_VERTEX_BUFFER;
  D3D11_SUBRESOURCE_DATA initial{}; initial.pSysMem = vertices.data();
  Microsoft::WRL::ComPtr<ID3D11Buffer> buffer;
  if (FAILED(device_->CreateBuffer(&description, &initial, buffer.GetAddressOf()))) {
    lastError_ = E_FAIL;
    return false;
  }
  worldVertexBuffer_ = std::move(buffer);
  worldVertexCount_ = static_cast<UINT>(vertices.size());
  // ---- T105: the sky-3d buffers -------------------------------------------
  // Built after the world's own vertex buffer from the same values. Nothing here
  // touches the two buffers above, which is what keeps an off run identical:
  // with the pass off `sky3dVertices` is empty and this block does nothing.
  if (!sky3dVertices.empty()) {
    D3D11_BUFFER_DESC skyDescription{};
    skyDescription.ByteWidth = static_cast<UINT>(sky3dVertices.size() * sizeof(WorldVertex));
    skyDescription.Usage = D3D11_USAGE_DEFAULT;
    skyDescription.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    D3D11_SUBRESOURCE_DATA skyInitial{}; skyInitial.pSysMem = sky3dVertices.data();
    Microsoft::WRL::ComPtr<ID3D11Buffer> skyBuffer;
    if (FAILED(device_->CreateBuffer(&skyDescription, &skyInitial, skyBuffer.GetAddressOf()))) {
      lastError_ = E_FAIL;
      return false;
    }
    worldSky3dVertexBuffer_ = std::move(skyBuffer);
    worldSky3dVertexCount_ = static_cast<UINT>(sky3dVertices.size());
    worldSky3dTriangleCount_ = sky3dBatchForTriangle.size();
    // Grouped by sub-batch: one draw can bind one atlas and one set of feature
    // views, so a sky that spans batches is drawn once per batch rather than all
    // of it with the first batch's textures.
    worldSky3dBatches_.clear();
    std::vector<unsigned int> filled;
    for (const int subBatch : sky3dBatchForTriangle) {
      std::size_t slot = 0;
      while (slot < worldSky3dBatches_.size() && worldSky3dBatches_[slot].subBatch != subBatch) ++slot;
      if (slot == worldSky3dBatches_.size()) {
        worldSky3dBatches_.push_back(WorldSky3dRange{subBatch, 0u, 0u});
        filled.push_back(0u);
      }
      worldSky3dBatches_[slot].indexCount += 3u;
    }
    unsigned int cursor = 0;
    for (auto& range : worldSky3dBatches_) {
      range.firstIndex = cursor;
      cursor += range.indexCount;
    }
    std::vector<unsigned int> indices(cursor, 0u);
    for (std::size_t at = 0; at < sky3dBatchForTriangle.size(); ++at) {
      const int subBatch = sky3dBatchForTriangle[at];
      std::size_t slot = 0;
      while (worldSky3dBatches_[slot].subBatch != subBatch) ++slot;
      const unsigned int target = worldSky3dBatches_[slot].firstIndex + filled[slot];
      const unsigned int base = static_cast<unsigned int>(at * 3u);
      indices[target] = base;
      indices[target + 1u] = base + 1u;
      indices[target + 2u] = base + 2u;
      filled[slot] += 3u;
    }
    D3D11_BUFFER_DESC indexDescription{};
    indexDescription.ByteWidth = static_cast<UINT>(indices.size() * sizeof(unsigned int));
    indexDescription.Usage = D3D11_USAGE_DEFAULT;
    indexDescription.BindFlags = D3D11_BIND_INDEX_BUFFER;
    D3D11_SUBRESOURCE_DATA indexInitial{}; indexInitial.pSysMem = indices.data();
    Microsoft::WRL::ComPtr<ID3D11Buffer> skyIndexBuffer;
    if (FAILED(device_->CreateBuffer(&indexDescription, &indexInitial, skyIndexBuffer.GetAddressOf()))) {
      lastError_ = E_FAIL;
      return false;
    }
    worldSky3dIndexBuffer_ = std::move(skyIndexBuffer);
  }
  // N05: same table as the first upload path -- only populated when face-trace
  // or clip-capture diagnostics are active, saving ~15-25 MB on normal playback.
  if (retainWorldTriangleDebugData_) {
    worldTriangleColour_.assign(vertices.size() / 3u, {0.0f, 0.0f, 0.0f, 0.0f});
    worldTrianglePosition_.assign(vertices.size() / 3u, {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f});
    for (std::size_t at = 0; at + 2 < vertices.size(); at += 3u) {
      const WorldVertex& v = vertices[at];
      worldTriangleColour_[at / 3u] = {v.r, v.g, v.b, v.a};
      const WorldVertex& vb = vertices[at + 1];
      const WorldVertex& vc = vertices[at + 2];
      worldTrianglePosition_[at / 3u] = {v.x, v.y, v.z, vb.x, vb.y, vb.z, vc.x, vc.y, vc.z};
    }
  } else {
    std::vector<std::array<float, 4>>{}.swap(worldTriangleColour_);
    std::vector<std::array<float, 9>>{}.swap(worldTrianglePosition_);
  }
  worldLightmappedVertexCount_ = static_cast<UINT>(lightmappedVertices);
  // ---- T19: the index buffer, grouped by batch -----------------------------
  if (worldTerrainOnly_)
  {
    // `--world-geometry terrain` uploads a *filtered* vertex buffer while the
    // pvs draw list and the batch table are indexed by the map's own triangle
    // numbers, so an index buffer built from that table would point past the
    // end of what was uploaded -- measured: the terrain-only frame lost a third
    // of its terrain region and the blend gate's on/off pair fell from 1930
    // changed pixels to 470. This mode draws the whole filtered buffer, which is
    // what it did before batching existed.
    worldDrawBatches_.clear();
    worldIndexCount_ = 0;
  }
  else
  // The vertex buffer keeps map.triangles order (the pvs draw list indexes it as
  // triangle*3, and reordering would make every index main.cpp hands over
  // wrong), so batching is expressed in the index buffer instead: batch 0's
  // triangles come first, then batch 1's, and each batch is one contiguous
  // DrawIndexed range with its own atlas. This buffer is also what the pass
  // draws with no clip at all, which is why it is built here rather than in
  // setWorldVisDrawList.
  {
    // T96 / T6.5: four alpha sub-batches per atlas batch -- opaque (0),
    // blended (1), decal (2), and additive (3), each split by noCull.
    constexpr std::size_t kWorldSubModes = 8u;
    std::vector<std::vector<std::uint32_t>> perBatch(plan.batches.size() * kWorldSubModes);
    for (std::size_t triangle = 0; triangle < worldTriangleBatch_.size(); ++triangle) {
      // N05 step 2: one triangle, nothing else. This is the default index path --
      // the filter in setWorldVisDrawList only covers the pvs-clipped one, and
      // without this the "isolated" frame still drew 1027 distinct faces.
      if (worldIsolatedTriangle_ >= 0 && triangle != static_cast<std::size_t>(worldIsolatedTriangle_)) continue;
      const int batch = worldTriangleBatch_[triangle];
      if (batch < 0) continue;
      auto& target = perBatch[static_cast<std::size_t>(batch)];
      const auto base = static_cast<std::uint32_t>(triangle * 3u);
      target.push_back(base);
      target.push_back(base + 1u);
      target.push_back(base + 2u);
    }
    std::vector<std::uint32_t> grouped;
    grouped.reserve(map.triangles.size() * 3u);
    worldDrawBatches_.clear();
    // T96: opaque sub-batches first, blended last. `perBatch` is indexed by
    // (batch, mode); the atlas views are the batch's, the mode is the only thing
    // the draw call adds. This ordering is the minimum the blend equation needs:
    // every blended range is drawn after every opaque one. Per-triangle
    // back-to-front sorting is NOT done here (the pass has no per-triangle sort)
    // and that limit is stated in docs/T96-ALPHA-PLAN.md.
    for (int subMode = 0; subMode < static_cast<int>(kWorldSubModes); ++subMode) {
      const int alphaMode = subMode / 2;
      const bool noCull = (subMode % 2) != 0;
      for (std::size_t batch = 0; batch < plan.batches.size(); ++batch) {
        const std::size_t sub = batch * kWorldSubModes + static_cast<std::size_t>(subMode);
        if (sub >= perBatch.size()) continue;
        WorldDrawBatch draw;
        draw.alphaMode = alphaMode;
        draw.noCull = noCull;
        draw.tiles = plan.batches[batch].tiles;
        draw.firstIndex = static_cast<UINT>(grouped.size());
        draw.indexCount = static_cast<UINT>(perBatch[sub].size());
        draw.albedoView = worldAtlasTextures_[batch].view();
        draw.blendView = batch < worldBlendAtlasTextures_.size()
          ? worldBlendAtlasTextures_[batch].view() : nullptr;
        draw.modulateView = batch < worldModulateAtlasTextures_.size()
          ? worldModulateAtlasTextures_[batch].view() : nullptr;
        // T27: the feature views are bound per batch for the same reason the
        // blend atlas is: a batch that holds no bump tile must not sample the
        // previous batch's normal map.
        draw.bumpView = batch < worldBumpAtlasTextures_.size()
          ? worldBumpAtlasTextures_[batch].view() : nullptr;
        draw.bump2View = batch < worldBump2AtlasTextures_.size()
          ? worldBump2AtlasTextures_[batch].view() : nullptr;
        draw.detailView = batch < worldDetailAtlasTextures_.size()
          ? worldDetailAtlasTextures_[batch].view() : nullptr;
        // Dense on purpose: this table gets one entry per (mode, batch) pair
        // even when the sub-batch holds no triangle, so its size is exactly
        // 2 * plan.batches.size() and the entry for a sub index is a closed
        // form instead of a search (setWorldVisDrawList maps it back).
        // Emitting only the non-empty pairs made the table a different
        // length AND a different order from the sub index, and the pvs
        // regroup then read entry N for sub-batch N -- a permutation of the
        // atlas views, so a batch drew against another batch's atlas and
        // its uv landed on the filler (measured: the include-pose
        // --world-albedo frame collapsed to a single colour, 88,88,88).
        // The draw loop skips a zero-length range anyway.
        worldDrawBatches_.push_back(draw);
        if ((alphaMode == 1 || alphaMode == 2 || alphaMode == 3) && draw.indexCount > 0) ++worldBlendedBatchCount_;
        if (!perBatch[sub].empty()) {
          grouped.insert(grouped.end(), perBatch[sub].begin(), perBatch[sub].end());
        }
      }
    }
    if (!grouped.empty()) {
      D3D11_BUFFER_DESC indexDescription{};
      indexDescription.ByteWidth = static_cast<UINT>(grouped.size() * sizeof(std::uint32_t));
      indexDescription.Usage = D3D11_USAGE_DYNAMIC;
      indexDescription.BindFlags = D3D11_BIND_INDEX_BUFFER;
      indexDescription.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
      Microsoft::WRL::ComPtr<ID3D11Buffer> indexBuffer;
      if (FAILED(device_->CreateBuffer(&indexDescription, nullptr, indexBuffer.GetAddressOf()))) {
        lastError_ = E_FAIL;
        return false;
      }
      D3D11_MAPPED_SUBRESOURCE mapped{};
      if (FAILED(context_->Map(indexBuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)) || !mapped.pData) {
        lastError_ = E_FAIL;
        return false;
      }
      std::memcpy(mapped.pData, grouped.data(), grouped.size() * sizeof(std::uint32_t));
      context_->Unmap(indexBuffer.Get(), 0);
      worldIndexBuffer_ = std::move(indexBuffer);
      worldIndexCapacity_ = static_cast<UINT>(grouped.size());
      worldIndexCount_ = static_cast<UINT>(grouped.size());
    }
  }
  {
    float cx0 = 1e30f, cy0 = 1e30f, cz0 = 1e30f, cx1 = -1e30f, cy1 = -1e30f, cz1 = -1e30f;
    for (const auto& v : vertices) {
      cx0 = std::min(cx0, v.x); cy0 = std::min(cy0, v.y); cz0 = std::min(cz0, v.z);
      cx1 = std::max(cx1, v.x); cy1 = std::max(cy1, v.y); cz1 = std::max(cz1, v.z);
    }
    worldConvertedMin_[0] = cx0; worldConvertedMin_[1] = cy0; worldConvertedMin_[2] = cz0;
    worldConvertedMax_[0] = cx1; worldConvertedMax_[1] = cy1; worldConvertedMax_[2] = cz1;
  }
  worldDisplacedTriangleCount_ = static_cast<UINT>(displacedTriangles);
  worldWaterTriangleCount_ = static_cast<UINT>(waterTriangles);
  // T101: the count the trace reports, taken from the loop that wrote the bits.
  worldFogVertices_ = fogVertices;
  worldMinX_ = minX; worldMinY_ = minY; worldMinZ_ = minZ;
  worldMaxX_ = maxX; worldMaxY_ = maxY; worldMaxZ_ = maxZ;
  worldCenterX_ = centerX; worldCenterY_ = centerY;
  worldSpanZ_ = spanZ; worldHorizontalScale_ = horizontalScale;
  worldBoundsValid_ = true;
  worldLightmapStatus_ = WorldLightmapStatus::FallbackUnlit;
  worldLightmapIntensity_ = std::clamp(map.lightmapIntensity, 0.15f, 2.0f);
  if (map.lightmapTriangleCount > 0) worldLightmapStatus_ = WorldLightmapStatus::Active;
  worldDynamicBrushStaticTriangles_ = nullptr;
  worldDynamicBrushStaticTriangleCount_ = 0;
  worldDynamicBrushStaticModels_ = nullptr;
  worldDynamicBrushStaticModelCount_ = 0;
  worldDynamicBrushModelSpans_.clear();
  worldDynamicBrushDrawEntries_.clear();
  return true;
}

bool Renderer::setWorldDynamicBrushes(const std::vector<BspTriangle>& triangles,
    const std::vector<BspDynamicBrushModel>& models,
    const std::vector<DynamicBrushDraw>& draws) {
  // T1.4: Upload static model-space triangles for all dynamic brush models ONCE
  // when the map geometry changes; per-tick updates only rebuild the tiny
  // matrix draw-entry list rendered via b1 constant buffer in drawDynamicBrushPass().
  worldDynamicBrushDrawEntries_.clear();
  worldDynamicBrushVertexCount_ = 0;
  worldDynamicBrushDrawCalls_ = 0;
  worldDynamicBrushSampleVertex_[0] = worldDynamicBrushSampleVertex_[1] = worldDynamicBrushSampleVertex_[2] = 0.0f;
  if (draws.empty() || triangles.empty() || models.empty()) {
    return true;
  }
  if (!device_ || !context_ || !worldBoundsValid_) return false;

  const bool geometryChanged =
    worldDynamicBrushStaticTriangles_ != triangles.data()
    || worldDynamicBrushStaticTriangleCount_ != triangles.size()
    || worldDynamicBrushStaticModels_ != models.data()
    || worldDynamicBrushStaticModelCount_ != models.size()
    || !worldDynamicBrushVertexBuffer_;
  if (geometryChanged) {
    worldDynamicBrushModelSpans_.assign(models.size(), DynamicBrushGpuSpan{});
    std::size_t totalVertices = 0;
    for (const auto& model : models) {
      const std::size_t first = std::min(model.firstTriangle, triangles.size());
      const std::size_t last = std::min(first + model.triangleCount, triangles.size());
      if (last > first) totalVertices += (last - first) * 3u;
    }
    if (totalVertices > (std::numeric_limits<UINT>::max)() / sizeof(WorldVertex)) {
      lastError_ = E_INVALIDARG;
      return false;
    }
    std::vector<WorldVertex> vertices;
    vertices.reserve(totalVertices);
    for (std::size_t m = 0; m < models.size(); ++m) {
      const auto& model = models[m];
      const std::size_t first = std::min(model.firstTriangle, triangles.size());
      const std::size_t last = std::min(first + model.triangleCount, triangles.size());
      auto& span = worldDynamicBrushModelSpans_[m];
      span.vertexStart = static_cast<UINT>(vertices.size());
      if (last <= first) {
        span.vertexCount = 0;
        continue;
      }
      for (std::size_t at = first; at < last; ++at) {
        const auto& triangle = triangles[at];
        const float abx = triangle.b.x - triangle.a.x, aby = triangle.b.y - triangle.a.y, abz = triangle.b.z - triangle.a.z;
        const float acx = triangle.c.x - triangle.a.x, acy = triangle.c.y - triangle.a.y, acz = triangle.c.z - triangle.a.z;
        float nx = aby * acz - abz * acy;
        float ny = abz * acx - abx * acz;
        float nz = abx * acy - aby * acx;
        const float nlen = std::sqrt(nx * nx + ny * ny + nz * nz);
        if (nlen > 1.0e-6f) { nx /= nlen; ny /= nlen; nz /= nlen; }
        else { nx = 0.0f; ny = 0.0f; nz = 1.0f; }
        const std::uint32_t hash = static_cast<std::uint32_t>(
          std::hash<std::string>{}(triangle.material));
        const float shade = 0.78f + static_cast<float>(hash % 23) / 100.0f;
        const auto pushRaw = [&](const BspVertex& point, float u, float v, float lu, float lv) {
          WorldVertex vertex{};
          vertex.x = point.x; vertex.y = point.y; vertex.z = point.z;
          vertex.r = vertex.g = vertex.b = shade;
          vertex.a = 0.0f;
          vertex.u = u; vertex.v = v;
          vertex.nx = nx; vertex.ny = ny; vertex.nz = nz;
          vertex.lu = lu; vertex.lv = lv;
          vertex.featureMask = 0.0f;
          vertices.push_back(vertex);
        };
        if (!span.hasFirstPoint) {
          span.firstPoint[0] = triangle.a.x;
          span.firstPoint[1] = triangle.a.y;
          span.firstPoint[2] = triangle.a.z;
          span.hasFirstPoint = true;
        }
        pushRaw(triangle.a, triangle.au, triangle.av,
          triangle.lightmapped ? triangle.alu : -1.0f, triangle.lightmapped ? triangle.alv : -1.0f);
        pushRaw(triangle.b, triangle.bu, triangle.bv,
          triangle.lightmapped ? triangle.blu : -1.0f, triangle.lightmapped ? triangle.blv : -1.0f);
        pushRaw(triangle.c, triangle.cu, triangle.cv,
          triangle.lightmapped ? triangle.clu : -1.0f, triangle.lightmapped ? triangle.clv : -1.0f);
      }
      span.vertexCount = static_cast<UINT>(vertices.size()) - span.vertexStart;
    }
    worldDynamicBrushVertexBuffer_.Reset();
    worldDynamicBrushVertexCapacity_ = 0;
    if (!vertices.empty()) {
      D3D11_BUFFER_DESC description{};
      description.ByteWidth = static_cast<UINT>(vertices.size() * sizeof(WorldVertex));
      description.Usage = D3D11_USAGE_IMMUTABLE;
      description.BindFlags = D3D11_BIND_VERTEX_BUFFER;
      D3D11_SUBRESOURCE_DATA initData{};
      initData.pSysMem = vertices.data();
      if (FAILED(device_->CreateBuffer(&description, &initData,
          worldDynamicBrushVertexBuffer_.GetAddressOf()))) {
        worldDynamicBrushVertexBuffer_.Reset();
        lastError_ = E_FAIL;
        return false;
      }
      worldDynamicBrushVertexCapacity_ = static_cast<UINT>(vertices.size());
    }
    worldDynamicBrushStaticTriangles_ = triangles.data();
    worldDynamicBrushStaticTriangleCount_ = triangles.size();
    worldDynamicBrushStaticModels_ = models.data();
    worldDynamicBrushStaticModelCount_ = models.size();
  }

  worldDynamicBrushDrawEntries_.reserve(draws.size());
  bool sampleCaptured = false;
  for (const auto& draw : draws) {
    if (!draw.visible || draw.modelRow >= worldDynamicBrushModelSpans_.size()) continue;
    const auto& span = worldDynamicBrushModelSpans_[draw.modelRow];
    if (span.vertexCount == 0) continue;
    DynamicBrushDrawEntry entry;
    entry.vertexStart = span.vertexStart;
    entry.vertexCount = span.vertexCount;
    for (int row = 0; row < 12; ++row) entry.rows[row] = draw.rows[row];
    for (const int axis : {3, 7, 11}) entry.rows[axis] = std::round(draw.rows[axis] * 16.0f) / 16.0f;
    if (!sampleCaptured && span.hasFirstPoint) {
      const float mx = entry.rows[0] * span.firstPoint[0] + entry.rows[1] * span.firstPoint[1]
        + entry.rows[2] * span.firstPoint[2] + entry.rows[3];
      const float my = entry.rows[4] * span.firstPoint[0] + entry.rows[5] * span.firstPoint[1]
        + entry.rows[6] * span.firstPoint[2] + entry.rows[7];
      const float mz = entry.rows[8] * span.firstPoint[0] + entry.rows[9] * span.firstPoint[1]
        + entry.rows[10] * span.firstPoint[2] + entry.rows[11];
      worldDynamicBrushSampleVertex_[0] = (mx - worldCenterX_) * worldHorizontalScale_;
      worldDynamicBrushSampleVertex_[1] = (my - worldCenterY_) * worldHorizontalScale_;
      worldDynamicBrushSampleVertex_[2] = (mz - worldMinZ_) * worldHorizontalScale_ + 0.1f;
      sampleCaptured = true;
    }
    worldDynamicBrushVertexCount_ += span.vertexCount;
    worldDynamicBrushDrawEntries_.push_back(entry);
  }
  return true;
}

bool Renderer::uploadWorldSkyGeometry(const std::vector<WorldSkyVertex>& vertices) {
  worldSkyVertexBuffer_.Reset();
  worldSkyVertexCount_ = 0;
  if (vertices.empty()) {
    worldSkyReason_ = "no sky vertices were built";
    return true;
  }
  if (vertices.size() > (std::numeric_limits<UINT>::max)() / sizeof(WorldVertex)) {
    worldSkyReason_ = "the sky box is too large to upload";
    return false;
  }
  // Uploaded as WorldVertex, not as a sky-specific layout: the pass reuses the
  // world shader and its input layout, and a second vertex layout for six quads
  // would be one more thing to keep in step with the shader. The fields the sky
  // does not use are left at the values the shader ignores in sky mode.
  std::vector<WorldVertex> gpu;
  gpu.reserve(vertices.size());
  for (const auto& vertex : vertices) {
    WorldVertex converted{};
    converted.x = vertex.x; converted.y = vertex.y; converted.z = vertex.z;
    converted.r = 1.0f; converted.g = 1.0f; converted.b = 1.0f; converted.a = 0.0f;
    converted.u = vertex.u; converted.v = vertex.v;
    converted.nx = 0.0f; converted.ny = 0.0f; converted.nz = 0.0f;
    converted.lu = -1.0f; converted.lv = -1.0f;
    gpu.push_back(converted);
  }
  D3D11_BUFFER_DESC description{};
  description.ByteWidth = static_cast<UINT>(gpu.size() * sizeof(WorldVertex));
  description.Usage = D3D11_USAGE_DEFAULT;
  description.BindFlags = D3D11_BIND_VERTEX_BUFFER;
  D3D11_SUBRESOURCE_DATA initial{};
  initial.pSysMem = gpu.data();
  Microsoft::WRL::ComPtr<ID3D11Buffer> buffer;
  if (FAILED(device_->CreateBuffer(&description, &initial, buffer.GetAddressOf()))) {
    worldSkyReason_ = "CreateBuffer refused the sky box";
    return false;
  }
  worldSkyVertexBuffer_ = std::move(buffer);
  worldSkyVertexCount_ = static_cast<UINT>(gpu.size());
  return true;
}

void Renderer::setWorldVisClipEnabled(bool enabled) {
  worldVisClipEnabled_ = enabled;
  if (!enabled) {
    worldVisClipApplied_ = false;
    worldVisClipState_ = WorldVisClipState::Disabled;
    worldVisClipReason_ = "vis clip disabled by the caller";
  }
}

// ---------------------------------------------------------------------------
// T2 (2026-10-14): the water surface
// ---------------------------------------------------------------------------
// A second world buffer holding only the water triangles, in the same converted
// space and the same vertex layout as the world buffer. The layout is shared on
// purpose (see the static_assert at the top of this file) and the buffer is
// separate on purpose: the water pass draws its own subset, so switching it off
// cannot change a single triangle the world pass draws and cannot move the pvs
// clip's `drawn + hidden == input` identity.

bool Renderer::uploadWorldWaterGeometry(const std::vector<WorldWaterVertex>& vertices) {
  worldWaterVertexBuffer_.Reset();
  worldWaterVertexCount_ = 0;
  worldWaterDrewThisFrame_ = false;
  if (vertices.empty()) {
    worldWaterState_ = WorldWaterSurfaceState::Unavailable;
    worldWaterReason_ = "no water geometry was built";
    return true;
  }
  // Not a whole number of triangles is a corrupted buffer, not water. Refusing
  // by name is what stops a truncated upload from drawing half a surface and
  // still counting as a face.
  if (vertices.size() % 3u != 0u || vertices.size() % 2u != 0u) {
    worldWaterState_ = WorldWaterSurfaceState::Unavailable;
    worldWaterReason_ = "the water buffer holds " + std::to_string(vertices.size())
      + " vertices, which is not a whole number of faces";
    return false;
  }
  if (vertices.size() > (std::numeric_limits<UINT>::max)() / sizeof(WorldVertex)) {
    worldWaterState_ = WorldWaterSurfaceState::Unavailable;
    worldWaterReason_ = "the water surface is too large to upload";
    return false;
  }
  D3D11_BUFFER_DESC description{};
  description.ByteWidth = static_cast<UINT>(vertices.size() * sizeof(WorldVertex));
  description.Usage = D3D11_USAGE_DEFAULT;
  description.BindFlags = D3D11_BIND_VERTEX_BUFFER;
  D3D11_SUBRESOURCE_DATA initial{};
  initial.pSysMem = vertices.data();
  Microsoft::WRL::ComPtr<ID3D11Buffer> buffer;
  if (FAILED(device_->CreateBuffer(&description, &initial, buffer.GetAddressOf()))) {
    worldWaterState_ = WorldWaterSurfaceState::Unavailable;
    worldWaterReason_ = "CreateBuffer refused the water surface";
    return false;
  }
  worldWaterVertexBuffer_ = std::move(buffer);
  worldWaterVertexCount_ = static_cast<UINT>(vertices.size());
  return true;
}

bool Renderer::setWorldVisDrawList(const WorldVisClipReading& reading,
    const std::vector<std::size_t>& triangles) {
  worldVisClipState_ = reading.state;
  worldVisHiddenTriangles_ = reading.hiddenTriangles;
  worldVisTrianglesWithoutCluster_ = reading.trianglesWithoutCluster;
  worldVisInputTriangles_ = reading.inputTriangles;
  worldVisCameraCluster_ = reading.cameraCluster;
  worldVisClipReason_ = reading.reason;
  if (!worldVisClipEnabled_ || !reading.clipApplied || triangles.empty()) {
    // Everything is drawn, which is what the pass did before the clip existed.
    // The reason word still says why, so "off" and "the pvs could not answer"
    // are not the same line.
    worldVisClipApplied_ = false;
    worldVisDrawnTriangles_ = worldVertexCount_ / 3u;
    return true;
  }
  if (worldDrawBatches_.empty()) {
    // No batch table: `--world-geometry terrain` filtered the vertex buffer and
    // the list was computed against the full triangle set, so applying it here
    // would index past the buffer. The whole filtered buffer is drawn, which is
    // this mode's behaviour from before batching.
    worldVisClipApplied_ = false;
    worldVisClipReason_ = "this geometry carries no batch table, so the whole buffer is drawn";
    worldVisDrawnTriangles_ = worldVertexCount_ / 3u;
    return true;
  }
  // The draw table stores opaque, blended, decal, then additive entries.
  constexpr std::size_t kWorldSubModes = 8u;
  const std::size_t entryCount = worldDrawBatches_.size();
  const std::size_t atlasBatches = entryCount / kWorldSubModes;
  const auto entryFor = [&](std::size_t triangle) -> std::size_t {
    if (worldIsolatedTriangle_ >= 0 && triangle != static_cast<std::size_t>(worldIsolatedTriangle_)) {
      return entryCount;
    }
    const int sub = triangle < worldTriangleBatch_.size() ? worldTriangleBatch_[triangle] : 0;
    if (sub < 0) return entryCount;
    const auto at = static_cast<std::size_t>(sub);
    return (at % kWorldSubModes) * atlasBatches + at / kWorldSubModes;
  };
  std::vector<UINT> cursors(entryCount);
  worldTriangleDrawn_.assign(worldTriangleBatch_.size(), 0);
  for (const std::size_t triangle : triangles) {
    const auto entry = entryFor(triangle);
    if (entry >= entryCount) continue;
    cursors[entry] += 3u;
    if (triangle < worldTriangleDrawn_.size()) worldTriangleDrawn_[triangle] = 1;
  }
  UINT needed = 0;
  for (std::size_t entry = 0; entry < entryCount; ++entry) {
    auto& batch = worldDrawBatches_[entry];
    batch.firstIndex = needed;
    batch.indexCount = cursors[entry];
    cursors[entry] = needed;
    needed += batch.indexCount;
  }
  if (needed == 0) {
    worldVisClipApplied_ = false;
    worldVisClipReason_ = "the pvs list was empty after regrouping, so the whole buffer is drawn";
    worldVisDrawnTriangles_ = worldVertexCount_ / 3u;
    return true;
  }
  if (needed > worldIndexCapacity_ || !worldIndexBuffer_) {
    D3D11_BUFFER_DESC description{};
    description.ByteWidth = needed * sizeof(std::uint32_t);
    description.Usage = D3D11_USAGE_DYNAMIC;
    description.BindFlags = D3D11_BIND_INDEX_BUFFER;
    description.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    Microsoft::WRL::ComPtr<ID3D11Buffer> buffer;
    if (FAILED(device_->CreateBuffer(&description, nullptr, buffer.GetAddressOf()))) {
      worldVisClipApplied_ = false;
      worldVisClipReason_ = "CreateBuffer refused the pvs index buffer";
      worldVisDrawnTriangles_ = worldVertexCount_ / 3u;
      return false;
    }
    worldIndexBuffer_ = std::move(buffer);
    worldIndexCapacity_ = needed;
  }
  if (!worldIndexBuffer_) { worldVisClipApplied_ = false; worldVisClipReason_ = "world index buffer unavailable"; worldVisDrawnTriangles_ = worldVertexCount_ / 3u; return false; }
  D3D11_MAPPED_SUBRESOURCE mapped{};
  if (FAILED(context_->Map(worldIndexBuffer_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)) || !mapped.pData) {
    worldVisClipApplied_ = false;
    worldVisClipReason_ = "Map refused the pvs index buffer";
    worldVisDrawnTriangles_ = worldVertexCount_ / 3u;
    return false;
  }
  auto* indices = static_cast<std::uint32_t*>(mapped.pData);
  for (const std::size_t triangle : triangles) {
    const auto entry = entryFor(triangle);
    if (entry >= entryCount) continue;
    const auto base = static_cast<std::uint32_t>(triangle * 3u);
    auto& cursor = cursors[entry];
    indices[cursor++] = base;
    indices[cursor++] = base + 1u;
    indices[cursor++] = base + 2u;
  }
  context_->Unmap(worldIndexBuffer_.Get(), 0);
  worldIndexCount_ = needed;
  worldVisClipApplied_ = true;
  worldVisDrawnTriangles_ = reading.outputTriangles;
  return true;
}

// N05: the colour the vertex buffer carries for one triangle, for the face-trace.
// Out-of-range is false rather than a zero, so "no such triangle" cannot read as
// "the vertex colour is black".
bool Renderer::worldTriangleColourAt(std::size_t triangle, float out[4]) const {
  if (triangle >= worldTriangleColour_.size()) return false;
  const auto& c = worldTriangleColour_[triangle];
  out[0] = c[0]; out[1] = c[1]; out[2] = c[2]; out[3] = c[3];
  return true;
}

int Renderer::worldTriangleDrawnAt(std::size_t triangle) const {
  if (triangle >= worldTriangleDrawn_.size()) return -1;
  return worldTriangleDrawn_[triangle] ? 1 : 0;
}

bool Renderer::worldTrianglePositionAt(std::size_t triangle, float out[9]) const {
  if (triangle >= worldTrianglePosition_.size()) return false;
  const auto& p = worldTrianglePosition_[triangle];
  for (int i = 0; i < 9; ++i) out[i] = p[i];
  return true;
}

// N05 step 3: the clip-space quads the vertex stage actually produced on the
// last captured frame. False when no capture has run, so a caller cannot read
// an unwritten buffer as "all four vertices landed at the origin".
bool Renderer::worldClipCaptureSample(float out[12]) const {
  if (!worldClipCaptureValid_) return false;
  for (int i = 0; i < 12; ++i) out[i] = worldClipCaptureVertex_[i];
  return true;
}

bool Renderer::worldClipCaptureDrawState(unsigned int outIndices[3], float outViewport[4],
                                         unsigned int& outConstantsHash) const {
  if (!worldClipCaptureValid_) return false;
  for (int i = 0; i < 3; ++i) outIndices[i] = worldClipCaptureIndex_[i];
  for (int i = 0; i < 4; ++i) outViewport[i] = worldClipCaptureViewport_[i];
  outConstantsHash = worldClipCaptureConstantsHash_;
  return true;
}

// ---- D-33b: the atlas budget, from the adapter and not from a constant ------
// Owner 2026-11-26 21:20 (MASTER-TASKLIST.md:250-263) asks the budget to follow
// the video memory the device actually has, the way the source engine reads the
// adapter's dedicated memory before it sizes anything (`shaderdevicebase.cpp:774`,
// `shaderdevicedx10.cpp:212`). The query is a COM round-trip and the answer cannot
// change while the process runs, so it is cached.
std::uint64_t Renderer::adapterVideoMemoryBytes() {
  if (adapterVideoMemoryQueried_) return adapterVideoMemoryBytes_;
  adapterVideoMemoryQueried_ = true;
  if (device_) {
    Microsoft::WRL::ComPtr<IDXGIDevice> dxgiDevice;
    if (SUCCEEDED(device_.As(&dxgiDevice)) && dxgiDevice) {
      Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
      if (SUCCEEDED(dxgiDevice->GetAdapter(adapter.GetAddressOf())) && adapter) {
        DXGI_ADAPTER_DESC description{};
        if (SUCCEEDED(adapter->GetDesc(&description))) {
          adapterVideoMemoryBytes_ = static_cast<std::uint64_t>(description.DedicatedVideoMemory);
        }
      }
    }
  }
  return adapterVideoMemoryBytes_;
}

std::uint64_t Renderer::atlasBudgetBytes() {
  constexpr std::uint64_t kMib = 1024ull * 1024ull;
  // The forced switch wins: it is the only way to price the plan below what the
  // adapter could give, which is how the 512 fallback is exercised on a machine
  // whose memory would otherwise cover the larger plan.
  if (atlasBudgetMib_ > 0) return static_cast<std::uint64_t>(atlasBudgetMib_) * kMib;
  if (settings_.preset == QualityPreset::LowMemory) return 32ull * kMib;
  // At or below the baseline extent the historical budget stands, byte for byte:
  // a 512 run must price, plan and trace exactly as it did before this existed.
  if (settings_.textureAtlasMax <= 512) return 384ull * kMib;
  const std::uint64_t vram = adapterVideoMemoryBytes();
  // No adapter answer (a lost device, an unusual driver): the constant, not
  // "unlimited" -- an unpriced plan fails at the texture instead of being priced.
  if (vram == 0) return 384ull * kMib;
  // Half the dedicated memory, floored at the historical 384 MiB so a small card
  // keeps the plan it can already hold, and capped at 1.5 GiB so a large card does
  // not turn the atlas into a swap file. 2/4/8 GiB give 1024/1536/1536 MiB.
  std::uint64_t budget = vram / 2u;
  if (budget < 384ull * kMib) budget = 384ull * kMib;
  if (budget > 1536ull * kMib) budget = 1536ull * kMib;
  return budget;
}

} // namespace tf2::native
