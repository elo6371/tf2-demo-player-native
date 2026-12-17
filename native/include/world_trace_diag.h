#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "bsp_map.h"
#include "native_renderer.h"
#include "world_material.h"

namespace tf2::native::world_trace {

struct WorldTraceContext {
  const Renderer& renderer;
  const BspMap& displayMap;
  const std::vector<WorldTexture>& worldTextures;
  const std::vector<std::size_t>& worldVisKeptIndices;
  const std::vector<std::pair<int, int>>& worldFaceTracePoints;
  const std::vector<std::pair<int, int>>& worldHoleTracePoints;
  bool worldFaceTraceRequested = false;
  bool worldClipCaptureRequested = false;
  void (*traceFmt)(const char*, ...) = nullptr;
};

// ---- T21/T26: the map -> screen projection, written once ----------------
// `uploadWorldGeometry` publishes the transform and `worldShaderConstants` is
// the matrix the draw used, so this is the product's own camera and not a
// second one. T21 walks point -> triangle for the material chain; T26 walks
// point -> triangle for the empty pixel. Two copies of these twenty lines
// would be two things that can disagree with the frame they explain.
struct WorldTraceProjection {
  bool valid = false;
  float m[16] = {};
  int width = 0;
  int height = 0;
  float scale = 1.0f;
  float centerX = 0.0f;
  float centerY = 0.0f;
  float minZ = 0.0f;
  float spanZ = 1.0f;
};
inline WorldTraceProjection buildWorldTraceProjection(const Renderer& renderer) {
  WorldTraceProjection out;
  const auto constants = renderer.worldShaderConstants();
  if (!constants.valid) return out;
  out.valid = true;
  for (int i = 0; i < 16; ++i) out.m[i] = constants.mvp[i];
  out.width = constants.width;
  out.height = constants.height;
  out.scale = renderer.worldHorizontalScale();
  out.centerX = renderer.worldCenterX();
  out.centerY = renderer.worldCenterY();
  out.minZ = renderer.worldMinZ();
  out.spanZ = renderer.worldSpanZ();
  return out;
}
// The same transform uploadWorldGeometry applied (T2 publishes it for exactly
// this reason), then the shader's row-vector multiply. `depth` is the
// post-divide z the depth buffer holds; `invW` is 1/w for the
// perspective-correct interpolation of the attributes.
inline bool projectMapPoint(const WorldTraceProjection& p, const BspVertex& point,
                                float& sx, float& sy, float& depth, float& invW) {
  const float x = (point.x - p.centerX) * p.scale;
  const float y = (point.y - p.centerY) * p.scale;
  const float z = (point.z - p.minZ) * p.scale + 0.1f;
  const float* m = p.m;
  const float cx = x * m[0] + y * m[4] + z * m[8] + m[12];
  const float cy = x * m[1] + y * m[5] + z * m[9] + m[13];
  const float cz = x * m[2] + y * m[6] + z * m[10] + m[14];
  const float cw = x * m[3] + y * m[7] + z * m[11] + m[15];
  if (!(cw > 1.0e-5f) || !std::isfinite(cw)) return false;
  sx = (cx / cw * 0.5f + 0.5f) * static_cast<float>(p.width);
  sy = (0.5f - cy / cw * 0.5f) * static_cast<float>(p.height);
  depth = cz / cw;
  invW = 1.0f / cw;
  return std::isfinite(sx) && std::isfinite(sy) && std::isfinite(depth);
}
// ---- T21: the per-face material chain -----------------------------------
// Front-facing as the capture's own rasteriser judges it: the triangle's winding
// normal points toward the eye. The screen-space area sign is not a substitute
// here. The on-screen path culls with `area > 0` under D3D's default
// FrontCounterClockwise = FALSE, but every captured frame goes through a mirrored
// projection (native_renderer_frame.cpp:636-640) with the rasteriser's
// FrontCounterClockwise flipped to compensate (native_renderer.cpp:756), so the
// same sign means the opposite thing in a capture. Measured on pr600 at (323,157):
// the cull-on frame is empty, yet the old `area > 0` test selected tri 25231 --
// face 7850, winding normal +Y, eye at y = 32.7 on the -Y side, depth 0.9963 --
// and rejected the nearer front face 7856 (tri 25245, normal -Y, depth 0.9962).
// An eye-side test is invariant under that mirror, which is why both traces use it.
inline bool windingFacesViewer(const BspTriangle& triangle, const float eye[3]) {
  const float ux = triangle.b.x - triangle.a.x;
  const float uy = triangle.b.y - triangle.a.y;
  const float uz = triangle.b.z - triangle.a.z;
  const float vx = triangle.c.x - triangle.a.x;
  const float vy = triangle.c.y - triangle.a.y;
  const float vz = triangle.c.z - triangle.a.z;
  const float nx = uy * vz - uz * vy;
  const float ny = uz * vx - ux * vz;
  const float nz = ux * vy - uy * vx;
  const float mx = (triangle.a.x + triangle.b.x + triangle.c.x) * (1.0f / 3.0f) - eye[0];
  const float my = (triangle.a.y + triangle.b.y + triangle.c.y) * (1.0f / 3.0f) - eye[1];
  const float mz = (triangle.a.z + triangle.b.z + triangle.c.z) * (1.0f / 3.0f) - eye[2];
  // The rasterizer's drawn front face is the one whose emitted normal points
  // TOWARD the eye: n . (eye - centroid) > 0, i.e. n . (centroid - eye) < 0
  // because m below is centroid - eye. The previous `> 0` kept back faces and
  // rejected every drawn front face: on the step-29 include pose all 28
  // face-trace points read tri=none while the GPU drew the material
  // (2026-12-01, sign error introduced with ff79365b). Diagnostics only; the
  // GPU cull is a separate rasterizer state and was never affected.
  return nx * mx + ny * my + nz * mz < 0.0f;
}
// A material-fetch count says how many materials got a tile. It cannot say
// whether the tile that covers a wall is the wall's own texture, whether the
// uv that reaches it is the face's own uv, or whether the pixel on screen is
// the texel the shader sampled. This trace answers those three questions at
// a fixed set of screen points by walking the chain in the other direction:
// point -> front-most drawn triangle -> material -> VMT/VTF store -> tile
// rectangle -> the texel the shader would fetch -> the shaded value the
// pixel shader should output. The capture in --world-albedo mode is the
// other half: it writes that albedo to the frame, so the prediction and the
// pixel can be compared. Nothing here is aggregated: a line names one point
// and one face, and the gate fails on the point it can name.
template <typename MaterialChainMap>
inline void traceWorldFaces(const WorldTraceContext& ctx, const MaterialChainMap& worldMaterialChain) {
  const auto& worldFaceTracePoints = ctx.worldFaceTracePoints;
  const auto& renderer = ctx.renderer;
  const auto& displayMap = ctx.displayMap;
  const auto& worldTextures = ctx.worldTextures;
  const auto& worldVisKeptIndices = ctx.worldVisKeptIndices;
  const bool worldFaceTraceRequested = ctx.worldFaceTraceRequested;
  const auto traceFmt = ctx.traceFmt;
  auto worldTraceProjection = [&]() { return buildWorldTraceProjection(renderer); };
  if (!worldFaceTraceRequested) return;
  if (displayMap.lightmapAtlasLinearFloat) {
    traceFmt("gpu: world face-trace status=unavailable reason=rgba16f-atlas");
    return;
  }
  const auto drawState = renderer.worldMaterialSampleState();
  // The eye these pixels belong to. Without it the cull test below falls back to
  // the screen sign, which a capture mirrors.
  float traceEye[3] = {0.0f, 0.0f, 0.0f};
  const bool haveTraceEye = renderer.cameraEyeMapWorld(traceEye[0], traceEye[1], traceEye[2]);
  if (haveTraceEye) {
    traceFmt("camera: capture eye=%.3f,%.3f,%.3f", traceEye[0], traceEye[1], traceEye[2]);
  } else {
    traceFmt("camera: capture eye unavailable reason=camera-not-ready");
  }
  const auto& tileTable = renderer.worldTileTable();
  std::unordered_map<std::string, const tf2::native::WorldTileReading*> tileByMaterial;
  tileByMaterial.reserve(tileTable.size());
  for (const auto& row : tileTable) tileByMaterial.emplace(row.material, &row);
  std::unordered_map<std::string, const tf2::native::WorldTexture*> textureByMaterial;
  textureByMaterial.reserve(worldTextures.size());
  for (const auto& texture : worldTextures) textureByMaterial.emplace(texture.material, &texture);

  // The sample points are fixed so two runs, two trees and two builds can be
  // compared: a grid across the frame, plus one point inside each of the four
  // regions visual-baseline-check.sh pins. They are screen pixels, top-left
  // origin, and they are the same pixels frame-region-stats.py reads.
  static constexpr int kPoints[][2] = {
    {90, 70}, {300, 70}, {510, 70}, {720, 70}, {930, 70}, {1140, 70},
    {90, 230}, {300, 230}, {510, 230}, {720, 230}, {930, 230}, {1140, 230},
    {90, 390}, {300, 390}, {510, 390}, {720, 390}, {930, 390}, {1140, 390},
    {90, 550}, {300, 550}, {510, 550}, {720, 550}, {930, 550}, {1140, 550},
    {200, 120}, {200, 620}, {1180, 200}, {630, 30}
  };
  const auto projection = worldTraceProjection();
  if (!projection.valid) {
    traceFmt("gpu: world face-trace status=unavailable reason=no-world-constants");
    return;
  }
  // The shading half of the chain is predicted from the constants the draw
  // used, not re-derived from the scene.
  const auto constants = renderer.worldShaderConstants();
  const int frameWidth = projection.width;
  const int frameHeight = projection.height;
  // The shared projector, bound to this frame's matrix.
  const auto project = [&](const tf2::native::BspVertex& point, float& sx, float& sy, float& depth,
                           float& invW) {
    return projectMapPoint(projection, point, sx, sy, depth, invW);
  };
  // Bilinear, with the texel-centre convention worldTileCoord writes:
  // texcoord t addresses texel centres at integer t, so texel i contributes
  // to [i-1, i+1]. Repeat is the material's own `wrap`.
  const auto sampleBilinear = [](const std::vector<std::uint8_t>& rgba, int width, int height,
                                 float u, float v, unsigned char out[3]) {
    if (rgba.empty() || width <= 0 || height <= 0) return false;
    const auto wrapIndex = [](int value, int size) {
      const int wrapped = value % size;
      return wrapped < 0 ? wrapped + size : wrapped;
    };
    const int x0 = static_cast<int>(std::floor(u));
    const int y0 = static_cast<int>(std::floor(v));
    const float fx = u - static_cast<float>(x0);
    const float fy = v - static_cast<float>(y0);
    float sum[3] = {0.0f, 0.0f, 0.0f};
    for (int dy = 0; dy < 2; ++dy) {
      for (int dx = 0; dx < 2; ++dx) {
        const int x = wrapIndex(x0 + dx, width);
        const int y = wrapIndex(y0 + dy, height);
        const float weight = (dx ? fx : 1.0f - fx) * (dy ? fy : 1.0f - fy);
        const std::size_t at = (static_cast<std::size_t>(y) * static_cast<std::size_t>(width)
          + static_cast<std::size_t>(x)) * 4u;
        if (at + 2u >= rgba.size()) return false;
        for (int c = 0; c < 3; ++c) sum[c] += weight * static_cast<float>(rgba[at + static_cast<std::size_t>(c)]);
      }
    }
    for (int c = 0; c < 3; ++c) {
      out[c] = static_cast<unsigned char>(std::clamp(std::lround(sum[c]), 0l, 255l));
    }
    return true;
  };
  // E5/F1-5: the same filter with the alpha channel kept. `texel=` has always
  // meant RGB; adding A to that string would break every consumer that parses
  // three components, so the alpha is a separate `texelA=` field.
  const auto sampleBilinearRgba = [](const std::vector<std::uint8_t>& rgba, int width, int height,
                                     float u, float v, unsigned char out[4]) {
    if (rgba.empty() || width <= 0 || height <= 0) return false;
    const auto wrapIndex = [](int value, int size) {
      const int wrapped = value % size;
      return wrapped < 0 ? wrapped + size : wrapped;
    };
    const int x0 = static_cast<int>(std::floor(u));
    const int y0 = static_cast<int>(std::floor(v));
    const float fx = u - static_cast<float>(x0);
    const float fy = v - static_cast<float>(y0);
    float sum[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    for (int dy = 0; dy < 2; ++dy) {
      for (int dx = 0; dx < 2; ++dx) {
        const int x = wrapIndex(x0 + dx, width);
        const int y = wrapIndex(y0 + dy, height);
        const float weight = (dx ? fx : 1.0f - fx) * (dy ? fy : 1.0f - fy);
        const std::size_t at = (static_cast<std::size_t>(y) * static_cast<std::size_t>(width)
          + static_cast<std::size_t>(x)) * 4u;
        if (at + 3u >= rgba.size()) return false;
        for (int c = 0; c < 4; ++c) sum[c] += weight * static_cast<float>(rgba[at + static_cast<std::size_t>(c)]);
      }
    }
    for (int c = 0; c < 4; ++c) {
      out[c] = static_cast<unsigned char>(std::clamp(std::lround(sum[c]), 0l, 255l));
    }
    return true;
  };
  const auto shadeFor = [](const std::string& material) {
    const std::uint32_t hash = static_cast<std::uint32_t>(std::hash<std::string>{}(material));
    return 0.78f + static_cast<float>(hash % 23) / 100.0f;
  };
  const bool clipApplied = drawState.worldVisClipApplied
    && !worldVisKeptIndices.empty();
  std::size_t hits = 0, tiledHits = 0, untiledHits = 0, blendHits = 0, oversizedHits = 0;
  std::size_t beyondCapHits = 0, depthMatched = 0, discriminatingHits = 0;
  std::vector<std::pair<int, int>> tracePoints;
  if (worldFaceTracePoints.empty()) {
    tracePoints.reserve(sizeof(kPoints) / sizeof(kPoints[0]));
    for (const auto& point : kPoints) tracePoints.emplace_back(point[0], point[1]);
  } else {
    tracePoints = worldFaceTracePoints;
  }
  for (const auto& point : tracePoints) {
    const int px = point.first;
    const int py = point.second;
    if (px < 0 || py < 0 || px >= frameWidth || py >= frameHeight) continue;
    const float fx = static_cast<float>(px) + 0.5f;
    const float fy = static_cast<float>(py) + 0.5f;
    int bestTriangle = -1;
    float bestDepth = 2.0f;
    float bestBary[3] = {0.0f, 0.0f, 0.0f};
    float bestInvW[3] = {1.0f, 1.0f, 1.0f};
    float bestScreen[6] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    const auto consider = [&](std::size_t ordinal) {
      if (ordinal >= displayMap.triangles.size()) return;
      const auto& triangle = displayMap.triangles[ordinal];
      if (triangle.water) return;
      float ax, ay, az, aw, bx, by, bz, bw, cx, cy, cz, cw;
      if (!project(triangle.a, ax, ay, az, aw) || !project(triangle.b, bx, by, bz, bw)
          || !project(triangle.c, cx, cy, cz, cw)) return;
      // A back face is not rasterised when the pass culls, so it cannot be the
      // pixel's owner -- but "back" has to be asked in world space: see
      // windingFacesViewer above, the capture's projection is mirrored.
      const float area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
      const bool windFaces = haveTraceEye ? windingFacesViewer(triangle, traceEye) : (area > 0.0f);
      if (drawState.worldCullBackfaces && !windFaces) return;
      if (std::fabs(area) < 1.0e-6f) return;
      const float w0 = ((by - cy) * (fx - cx) + (cx - bx) * (fy - cy)) / area;
      const float w1 = ((cy - ay) * (fx - cx) + (ax - cx) * (fy - cy)) / area;
      const float w2 = 1.0f - w0 - w1;
      if (w0 < -1.0e-4f || w1 < -1.0e-4f || w2 < -1.0e-4f) return;
      const float depth = w0 * az + w1 * bz + w2 * cz;
      if (!(depth >= 0.0f) || depth >= bestDepth) return;
      bestDepth = depth;
      bestTriangle = static_cast<int>(ordinal);
      bestBary[0] = w0; bestBary[1] = w1; bestBary[2] = w2;
      bestInvW[0] = aw; bestInvW[1] = bw; bestInvW[2] = cw;
      // N05: the projected corners of the winning triangle. The id frame says
      // which face covers the pixel; these say where the oracle THINKS the
      // triangle is, which is the only way to tell a fill-rule case from a
      // projection that disagrees with the rasterizer.
      bestScreen[0] = ax; bestScreen[1] = ay;
      bestScreen[2] = bx; bestScreen[3] = by;
      bestScreen[4] = cx; bestScreen[5] = cy;
    };
    if (clipApplied) {
      for (const std::size_t ordinal : worldVisKeptIndices) consider(ordinal);
    } else {
      for (std::size_t ordinal = 0; ordinal < displayMap.triangles.size(); ++ordinal) consider(ordinal);
    }
    if (bestTriangle < 0) {
      traceFmt("gpu: world face-trace point=%d,%d tri=none reason=no-drawn-triangle",
        px, py);
      continue;
    }
    // N05: a self-contained line, printed where the values are still in scope.
    // The first attempt appended these to the big face-trace format string and
    // the arguments shifted, so the readings were other fields' numbers -- an
    // instrument bug that looked exactly like a product bug.
    traceFmt("gpu: world tri-proj point=%d,%d tri=%d w=%.5f,%.5f,%.5f screen=%.2f,%.2f;%.2f,%.2f;%.2f,%.2f",
      px, py, bestTriangle, 1.0f / bestInvW[0], 1.0f / bestInvW[1], 1.0f / bestInvW[2],
      bestScreen[0], bestScreen[1], bestScreen[2], bestScreen[3], bestScreen[4], bestScreen[5]);
  // The matrix, one row per line, so a shifted argument cannot hide inside it.
  for (int row = 0; row < 4; ++row) {
    traceFmt("gpu: world mvp row=%d % .6f % .6f % .6f % .6f", row,
      projection.m[row * 4 + 0], projection.m[row * 4 + 1],
      projection.m[row * 4 + 2], projection.m[row * 4 + 3]);
  }
    const auto& triangle = displayMap.triangles[static_cast<std::size_t>(bestTriangle)];
    // Does the frame's own depth agree that this face owns the pixel? A model,
    // the water pass or a nearer triangle would answer no. Unmeasured (-1)
    // is not a match either, so a run without a depth readback cannot pass
    // the pixel comparison by accident.
    const float frameDepth = renderer.capturedDepthAt(px, py);
    // The ViewModel pass CLEARS the depth buffer to 1.0 and then draws the
    // weapon, so after it a pixel the weapon touched is < 1.0 and a pixel it
    // did not is exactly the cleared value. Comparing the final depth with
    // the world depth would be meaningless -- the weapon lives in its own
    // space and its depth at this pixel was 0.9822 over a world depth of
    // 0.5657 -- so the test is "still cleared".
    const float finalDepth = renderer.capturedFinalDepthAt(px, py);
    const bool depthMatch = frameDepth >= 0.0f && std::fabs(frameDepth - bestDepth) <= 2.0e-5f
      && finalDepth >= 0.999f;
    const auto chainIt = worldMaterialChain.find(triangle.material);
    if (chainIt == worldMaterialChain.end()) {
      traceFmt("gpu: world face-trace point=%d,%d tri=%d material=%s reason=no-chain-record",
        px, py, bestTriangle, triangle.material.c_str());
      continue;
    }
    const auto& chain = chainIt->second;
    const auto tileIt = tileByMaterial.find(triangle.material);
    const tf2::native::WorldTileReading* tile = tileIt == tileByMaterial.end() ? nullptr : tileIt->second;
    const bool tiled = tile != nullptr && tile->batch >= 0;
    // Perspective-correct weights: b_i/w_i over the sum. This is what the
    // rasterizer does, and it is what makes a CPU prediction comparable to a
    // pixel on a triangle that recedes from the camera.
    float bary[3] = {bestBary[0] * bestInvW[0], bestBary[1] * bestInvW[1], bestBary[2] * bestInvW[2]};
    const float barySum = bary[0] + bary[1] + bary[2];
    if (std::fabs(barySum) > 1.0e-20f) {
      for (float& value : bary) value /= barySum;
    }
    // NOT the raw texcoord: the renderer maps each VERTEX's texcoord into the
    // atlas before the rasterizer interpolates, so a triangle that spans a
    // wrap seam interpolates across the tile the way the GPU does -- which is
    // not the way the unwrapped texcoord would. Interpolating the mapped uv
    // and inverting the map below reproduces the shader's input exactly.
    const auto mapTileCoord = [](float texcoord, int sourceSize, int tileOrigin,
                                 int tileExtent, int atlasSize) {
      const float size = static_cast<float>(sourceSize > 0 ? sourceSize : 1);
      const float wrapped = texcoord - std::floor(texcoord / size) * size;
      return (static_cast<float>(tileOrigin)
        + wrapped * static_cast<float>(tileExtent) / size + 0.5f)
        / static_cast<float>(atlasSize > 0 ? atlasSize : 1);
    };
    const float lu = bary[0] * triangle.alu + bary[1] * triangle.blu + bary[2] * triangle.clu;
    const float lv = bary[0] * triangle.alv + bary[1] * triangle.blv + bary[2] * triangle.clv;
    const float blendWeight = bary[0] * triangle.aAlpha + bary[1] * triangle.bAlpha + bary[2] * triangle.cAlpha;
    bool insideTile = false;
    std::string uvText = "-";
    std::string texelText = "-";
    std::string texelAlphaText = "-";
    bool alphaCut = false;
    std::string blendText = "-";
    std::string albedoText = "-";
    std::string albedoTileText = "-";
    std::string expectedText = "-";
    int albedo[3] = {0, 0, 0};
    const auto textureIt = textureByMaterial.find(triangle.material);
    const bool haveTexture = textureIt != textureByMaterial.end();
    if (tiled) {
      ++tiledHits;
      const int sourceWidth = tile->sourceWidth > 0 ? tile->sourceWidth : tile->width;
      const int sourceHeight = tile->sourceHeight > 0 ? tile->sourceHeight : tile->height;
      if (sourceWidth > tile->width || sourceHeight > tile->height) ++oversizedHits;
      // The uv the renderer writes for this vertex, recomputed from the
      // published rectangle and the published source size. `tile->x/y` is the
      // tile's first pixel inside its border.
      const int atlasWidth = tile->atlasWidth > 0 ? tile->atlasWidth : 1;
      const int atlasHeight = tile->atlasHeight > 0 ? tile->atlasHeight : 1;
      const float su = bary[0] * mapTileCoord(triangle.au, sourceWidth, tile->x, tile->width, atlasWidth)
        + bary[1] * mapTileCoord(triangle.bu, sourceWidth, tile->x, tile->width, atlasWidth)
        + bary[2] * mapTileCoord(triangle.cu, sourceWidth, tile->x, tile->width, atlasWidth);
      const float sv = bary[0] * mapTileCoord(triangle.av, sourceHeight, tile->y, tile->height, atlasHeight)
        + bary[1] * mapTileCoord(triangle.bv, sourceHeight, tile->y, tile->height, atlasHeight)
        + bary[2] * mapTileCoord(triangle.cv, sourceHeight, tile->y, tile->height, atlasHeight);
      const float insideU = su * static_cast<float>(tile->atlasWidth) - 0.5f;
      const float insideV = sv * static_cast<float>(tile->atlasHeight) - 0.5f;
      insideTile = insideU >= static_cast<float>(tile->x) - 0.5f
        && insideU <= static_cast<float>(tile->x + tile->width) - 0.5f
        && insideV >= static_cast<float>(tile->y) - 0.5f
        && insideV <= static_cast<float>(tile->y + tile->height) - 0.5f;
      char uvBuffer[96];
      std::snprintf(uvBuffer, sizeof(uvBuffer), "%.5f,%.5f", su, sv);
      uvText = uvBuffer;
      // The tile-local texel coordinate the atlas uv addresses. It is the
      // same number for all three layers: the second layer and the mask were
      // resampled onto this tile's grid before upload.
      // The sample coordinate in TILE texels, which is what the GPU's linear
      // filter sees. It is NOT the source texel coordinate: a texture larger
      // than 512 was box-downscaled into the tile before upload, so sampling
      // the full-resolution source at the same spot picks a different texel
      // -- measured, that difference alone was up to 40 LSB on a 1024-source
      // floor. The tile buffer is the texture the shader samples, so the
      // prediction samples it too.
      const float tileU = su * static_cast<float>(atlasWidth) - 0.5f - static_cast<float>(tile->x);
      const float tileV = sv * static_cast<float>(atlasHeight) - 0.5f - static_cast<float>(tile->y);
      // T21: the albedo the material path writes, as a function of one
      // tile-local texcoord. It has to be a function of the coordinate and
      // nothing else, because the fix under test moves the coordinate and
      // keeps everything else -- so the rival prediction has to walk the
      // second layer and the modulate mask too. Predicting the rival from the
      // first layer alone made a blend material disagree with the frame for a
      // reason that had nothing to do with the uv (measured: one point, delta
      // 113, at a face whose blend weight is 1.0).
      const auto predictAlbedo = [&](float localU, float localV, int out[3],
                                     std::string* blendOut) {
        unsigned char base[3];
        if (!haveTexture) return false;
        if (!sampleBilinear(textureIt->second->rgba, tile->width, tile->height,
              localU, localV, base)) return false;
        out[0] = base[0]; out[1] = base[1]; out[2] = base[2];
        if (!chain.blend) {
          if (blendOut) *blendOut = "none";
          return true;
        }
        const auto& texture = *textureIt->second;
        // The second layer was resampled onto this tile's grid before upload,
        // so the same tile-local texcoord addresses it. Where the byte count
        // does not match the tile the layer was refused at upload, and the
        // trace says so instead of sampling garbage.
        if (texture.blendRgba.empty()) {
          if (blendOut) *blendOut = "declared-no-layer";
          return true;
        }
        if (texture.blendRgba.size() != static_cast<std::size_t>(tile->width) * tile->height * 4u) {
          if (blendOut) *blendOut = "declared-grid-differs";
          return true;
        }
        unsigned char second[3];
        if (!sampleBilinear(texture.blendRgba, tile->width, tile->height,
              localU, localV, second)) return true;
        float weight = std::clamp(blendWeight < 0.0f ? 0.0f : blendWeight, 0.0f, 1.0f);
        // `$blendmodulatetexture` reshapes the weight: lower = sat(g-r),
        // upper = sat(g+r), weight = smoothstep(lower, upper, weight).
        // Skipping it is a real difference on this map -- T12 measured
        // 10 declared and 10 resolved modulate layers -- so the mirror
        // applies it whenever the mask arrived on this tile's grid.
        if (texture.blendModulateRgba.size()
            == static_cast<std::size_t>(tile->width) * tile->height * 4u) {
          unsigned char mask[3];
          if (sampleBilinear(texture.blendModulateRgba, tile->width, tile->height,
                localU, localV, mask)) {
            const float lower = std::clamp((static_cast<float>(mask[1]) - static_cast<float>(mask[0])) / 255.0f, 0.0f, 1.0f);
            const float upper = std::clamp((static_cast<float>(mask[1]) + static_cast<float>(mask[0])) / 255.0f, 0.0f, 1.0f);
            const float span = std::max(upper - lower, 1.0e-5f);
            const float t = std::clamp((weight - lower) / span, 0.0f, 1.0f);
            weight = t * t * (3.0f - 2.0f * t);
          }
        }
        for (int c = 0; c < 3; ++c) {
          out[c] = static_cast<int>(std::lround(
            static_cast<float>(out[c]) * (1.0f - weight) + static_cast<float>(second[c]) * weight));
        }
        if (blendOut) {
          char blendBuffer[64];
          std::snprintf(blendBuffer, sizeof(blendBuffer), "%.3f texel=%u,%u,%u", weight,
            second[0], second[1], second[2]);
          *blendOut = blendBuffer;
        }
        return true;
      };
      unsigned char texel[4] = {0u, 0u, 0u, 0u};
      if (haveTexture && sampleBilinearRgba(textureIt->second->rgba, tile->width, tile->height,
            tileU, tileV, texel)) {
        // (the tile buffer is the downscaled texture, so this is the texel
        // the shader's linear sampler reads at the interpolated uv)
        char texelBuffer[48];
        std::snprintf(texelBuffer, sizeof(texelBuffer), "%u,%u,%u", texel[0], texel[1], texel[2]);
        texelText = texelBuffer;
        texelAlphaText = std::to_string(static_cast<unsigned>(texel[3]));
      }
      // The product shader's cutout rule, in its own words
      // (native_renderer_shaders.cpp:393, :613):
      // `if ((featureMask & 16u) != 0u && sampledTexel.a < 0.5) discard;`.
      // Bit 16 is this tile's `$alphatest` and 0.5 is the threshold the shader
      // uses, so a texel below 128 is a pixel the shader throws away and the
      // frame keeps whatever is behind it -- sky, on cp_process_f12's truss.
      // Such a pixel is not geometry the cull pass dropped, and saying so is
      // this field's whole job: mask 07's brush order was blamed for 313 pr600
      // pixels that are cutouts of METALTRUSS001 (texelA = 0 at every one).
      alphaCut = tile != nullptr && tile->alphaTest && texel[3] < 128u;
      if (chain.blend && haveTexture) ++blendHits;
      predictAlbedo(tileU, tileV, albedo, &blendText);
      // T21: the rival hypothesis, predicted from the same tile buffer and
      // the same barycentrics so that nothing but the uv normaliser differs.
      // Before this task the renderer normalised the texcoord by the TILE
      // size, not the source size, so a 1024 texture box-downscaled into a
      // 512 tile repeated twice across the face it belongs to. Both
      // predictions are emitted because "the new uv is right" is only shown
      // when the same pixel REJECTS the old one: run against a build that
      // still carries the old uv, `albedoTile` must match the frame and
      // `albedo` must not, and the reverse on a build with the fix. A point
      // where the two predictions agree cannot discriminate, so it is
      // counted separately and never claimed as evidence.
      if (haveTexture && (sourceWidth != tile->width || sourceHeight != tile->height)) {
        const float oldU = bary[0] * mapTileCoord(triangle.au, tile->width, tile->x, tile->width, atlasWidth)
          + bary[1] * mapTileCoord(triangle.bu, tile->width, tile->x, tile->width, atlasWidth)
          + bary[2] * mapTileCoord(triangle.cu, tile->width, tile->x, tile->width, atlasWidth);
        const float oldV = bary[0] * mapTileCoord(triangle.av, tile->height, tile->y, tile->height, atlasHeight)
          + bary[1] * mapTileCoord(triangle.bv, tile->height, tile->y, tile->height, atlasHeight)
          + bary[2] * mapTileCoord(triangle.cv, tile->height, tile->y, tile->height, atlasHeight);
        int rival[3] = {0, 0, 0};
        if (predictAlbedo(oldU * static_cast<float>(atlasWidth) - 0.5f - static_cast<float>(tile->x),
              oldV * static_cast<float>(atlasHeight) - 0.5f - static_cast<float>(tile->y),
              rival, nullptr)) {
          char oldBuffer[48];
          std::snprintf(oldBuffer, sizeof(oldBuffer), "%d,%d,%d", rival[0], rival[1], rival[2]);
          albedoTileText = oldBuffer;
        }
      }
    } else {
      ++untiledHits;
      const float shade = shadeFor(triangle.material);
      const int value = static_cast<int>(std::lround(std::clamp(shade, 0.0f, 1.0f) * 255.0f));
      albedo[0] = albedo[1] = albedo[2] = value;
    }
    if (chain.beyondOldCap) ++beyondCapHits;
    if (depthMatch) ++depthMatched;
    if (albedoTileText != "-" && albedoTileText != albedoText) ++discriminatingHits;
    // The pixel shader's output, computed from the constants it was given:
    // albedo, then the sRGB-encoded lightmap sample, then the diffuse term.
    float light[3] = {1.0f, 1.0f, 1.0f};
    if (constants.lightmapEnabled && triangle.lightmapped && lu >= 0.0f) {
      // T21: bilinear, not nearest. The shader asks its sampler for
      // `lightmapTexture.Sample(sampler0, lightUv)`, and the sampler is a
      // WRAP/linear sampler, so it blends the four texels around
      // lightUv*size - 0.5. Mirroring that with one floor()'d texel looked
      // close enough on a smooth floor and then missed by 8% on a wall whose
      // lightmap has a shadow edge across it -- one point at 1140,230, delta
      // 7 against a tolerance of 6, which is exactly the shape of a
      // "lighting is wrong" finding that is really a mirror defect.
      unsigned char lightTexel[3];
      if (sampleBilinear(displayMap.lightmapAtlas, displayMap.lightmapAtlasWidth,
            displayMap.lightmapAtlasHeight,
            lu * static_cast<float>(displayMap.lightmapAtlasWidth) - 0.5f,
            lv * static_cast<float>(displayMap.lightmapAtlasHeight) - 0.5f, lightTexel)) {
        for (int c = 0; c < 3; ++c) {
          float linear = static_cast<float>(lightTexel[c]) / 255.0f;
          // CA-03: mirror the shader decode before the same display encode.
          if (displayMap.lightmapGammaEncoded) {
            linear = std::pow(std::max(linear, 0.0f), 2.2f) * 2.0f;
          }
          light[c] = std::pow(std::max(linear, 0.0f), 1.0f / 2.2f);
        }
      }
    }
    // The renderer gives all three vertices the triangle's own geometric
    // normal, so the interpolated normal is that normal; reproduced here the
    // same way rather than read from a vertex field that does not exist.
    const float abx = triangle.b.x - triangle.a.x, aby = triangle.b.y - triangle.a.y, abz = triangle.b.z - triangle.a.z;
    const float acx = triangle.c.x - triangle.a.x, acy = triangle.c.y - triangle.a.y, acz = triangle.c.z - triangle.a.z;
    float normal[3] = {aby * acz - abz * acy, abz * acx - abx * acz, abx * acy - aby * acx};
    const float normalLength = std::sqrt(normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2]);
    if (normalLength > 1.0e-8f) {
      for (float& value : normal) value /= normalLength;
    } else {
      normal[0] = 0.0f; normal[1] = 0.0f; normal[2] = 1.0f;
    }
    float lighting = 1.0f;
    if (constants.lightMode > 0.5f) {
      float direction[3] = {constants.lightDirection[0], constants.lightDirection[1], constants.lightDirection[2]};
      const float directionLength = std::sqrt(direction[0] * direction[0] + direction[1] * direction[1] + direction[2] * direction[2]);
      if (directionLength > 1.0e-8f) for (float& value : direction) value /= directionLength;
      const float diffuse = std::clamp(normal[0] * direction[0] + normal[1] * direction[1] + normal[2] * direction[2], 0.0f, 1.0f);
      lighting = 1.0f * (1.0f - constants.lightMode) + (0.62f + 0.38f * diffuse) * constants.lightMode;
    }
    int expected[3];
    for (int c = 0; c < 3; ++c) {
      float value = static_cast<float>(albedo[c]) / 255.0f;
      if (constants.selfIllum > 0.0f) {
        value += value * constants.selfIllumTint[c] * std::clamp(constants.selfIllum, 0.0f, 1.0f);
      }
      value *= light[c] * lighting;
      expected[c] = static_cast<int>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f));
    }
    char albedoBuffer[48];
    std::snprintf(albedoBuffer, sizeof(albedoBuffer), "%d,%d,%d", albedo[0], albedo[1], albedo[2]);
    albedoText = albedoBuffer;
    char expectedBuffer[48];
    std::snprintf(expectedBuffer, sizeof(expectedBuffer), "%d,%d,%d", expected[0], expected[1], expected[2]);
    expectedText = expectedBuffer;
    ++hits;
    // N05: the colour the vertex buffer actually carries for this triangle.
    // `albedo` above is computed from the material chain on the CPU; the pixel
    // shader multiplies by COLOR0, so "the frame is black where the CPU says
    // 84,83,81" is only answerable with this number in the same line.
    // N05: the box-space positions the buffer holds for this ordinal. The
    // oracle projects displayMap's vertices; if the two orders differ, the
    // comparison is between different triangles and every reading below is
    // meaningless -- so print both and let the numbers say it.
    float bufferPosition[9] = {0.0f};
    const bool haveBufferPosition = renderer.worldTrianglePositionAt(static_cast<std::size_t>(bestTriangle), bufferPosition);
    float vertexColour[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    const bool haveVertexColour = renderer.worldTriangleColourAt(static_cast<std::size_t>(bestTriangle), vertexColour);
    char vertexColourBuffer[64];
    std::snprintf(vertexColourBuffer, sizeof(vertexColourBuffer), "%d,%d,%d,%d",
      static_cast<int>(std::lround(vertexColour[0] * 255.0f)),
      static_cast<int>(std::lround(vertexColour[1] * 255.0f)),
      static_cast<int>(std::lround(vertexColour[2] * 255.0f)),
      static_cast<int>(std::lround(vertexColour[3] * 255.0f)));
    traceFmt("gpu: world face-trace point=%d,%d tri=%d material=%s vmt=%s vmtStore=%s vtf=%s"
      " vtfStore=%s src=%dx%d tile=%d/%d size=%dx%d rect=%d,%d atlas=%dx%d uv=%s uvInside=%d texel=%s texelA=%s"
      " blend=%s luv=%.4f,%.4f light=%d,%d,%d albedo=%s albedoTile=%s expected=%s reason=%s"
      " beyondOldCap=%d oldOrder=%zu depth=%.4f frameDepth=%.4f finalDepth=%.4f depthMatch=%d frameRaw=%08x"
      " vertexColour=%s vertexColourKnown=%d"
      " triScreen=%.2f,%.2f;%.2f,%.2f;%.2f,%.2f"
      " bufPos=%.3f,%.3f,%.3f bufferPosKnown=%d"
      " mapA=%.3f,%.3f,%.3f box=%.6f,%.3f,%.3f,%.3f,%.3f drawn=%d"
      " bufAll=%.4f,%.4f,%.4f;%.4f,%.4f,%.4f;%.4f,%.4f,%.4f"
      " mapAll=%.3f,%.3f,%.3f;%.3f,%.3f,%.3f;%.3f,%.3f,%.3f alphaCut=%d",
      px, py, bestTriangle, triangle.material.c_str(),
      chain.vmtPath.empty() ? "-" : chain.vmtPath.c_str(), chain.vmtStore.c_str(),
      chain.vtfPath.empty() ? "-" : chain.vtfPath.c_str(), chain.vtfStore.c_str(),
      chain.sourceWidth, chain.sourceHeight,
      tiled ? tile->batch : -1, tiled ? tile->tile : -1,
      tiled ? tile->width : 0, tiled ? tile->height : 0,
      tiled ? tile->x : 0, tiled ? tile->y : 0,
      tiled ? tile->atlasWidth : 0, tiled ? tile->atlasHeight : 0,
      uvText.c_str(), insideTile ? 1 : 0, texelText.c_str(), texelAlphaText.c_str(), blendText.c_str(), lu, lv,
      static_cast<int>(std::lround(light[0] * 255.0f)),
      static_cast<int>(std::lround(light[1] * 255.0f)),
      static_cast<int>(std::lround(light[2] * 255.0f)),
      albedoText.c_str(), albedoTileText.c_str(), expectedText.c_str(),
      tiled ? "tiled" : (tile != nullptr ? tile->reason.c_str() : chain.reason.c_str()),
      chain.beyondOldCap ? 1 : 0, chain.oldOrderAccepted, bestDepth, frameDepth, finalDepth,
      depthMatch ? 1 : 0, renderer.capturedDepthRawAt(px, py),
      vertexColourBuffer, haveVertexColour ? 1 : 0,
      bestScreen[0], bestScreen[1], bestScreen[2], bestScreen[3], bestScreen[4], bestScreen[5],
      bufferPosition[0], bufferPosition[1], bufferPosition[2], haveBufferPosition ? 1 : 0,
      triangle.a.x, triangle.a.y, triangle.a.z,
      projection.scale, projection.centerX, projection.centerY, projection.minZ, projection.spanZ,
      renderer.worldTriangleDrawnAt(static_cast<std::size_t>(bestTriangle)),
      bufferPosition[0], bufferPosition[1], bufferPosition[2],
      bufferPosition[3], bufferPosition[4], bufferPosition[5],
      bufferPosition[6], bufferPosition[7], bufferPosition[8],
      triangle.a.x, triangle.a.y, triangle.a.z,
      triangle.b.x, triangle.b.y, triangle.b.z,
      triangle.c.x, triangle.c.y, triangle.c.z, alphaCut ? 1 : 0);
  }
  // Named refusals, weighted by the pvs-visible triangles they cost. The
  // aggregate material-fetch line says `vmtMissing=3`; this says how much of
  // THIS frame's geometry those three materials were.
  std::unordered_map<std::string, std::size_t> visibleByMaterial;
  for (const std::size_t ordinal : worldVisKeptIndices) {
    if (ordinal < displayMap.triangles.size()) ++visibleByMaterial[displayMap.triangles[ordinal].material];
  }
  std::unordered_map<std::string, std::pair<std::size_t, std::size_t>> refusalTotals;
  for (const auto& entry : worldMaterialChain) {
    if (entry.second.reason == "tiled") continue;
    auto& total = refusalTotals[entry.second.reason];
    ++total.first;
    total.second += visibleByMaterial[entry.first];
  }
  for (const auto& entry : refusalTotals) {
    traceFmt("gpu: world visible-refusal reason=%s materials=%zu visibleTriangles=%zu",
      entry.first.c_str(), entry.second.first, entry.second.second);
  }
  // T59: name the refused materials, ranked by the pvs-visible triangles they cost.
  // The aggregate line above answers how many; this answers which and how much, which
  // is the only form a defect ranking can be built from -- an unnamed count cannot be
  // pointed at a pixel, and a material is only a defect if the frame can show it.
  std::vector<std::pair<std::size_t, std::string>> refusedRanked;
  for (const auto& entry : worldMaterialChain) {
    if (entry.second.reason == "tiled") continue;
    refusedRanked.emplace_back(visibleByMaterial[entry.first], entry.first);
  }
  std::sort(refusedRanked.begin(), refusedRanked.end(),
    [](const std::pair<std::size_t, std::string>& a, const std::pair<std::size_t, std::string>& b) {
      if (a.first != b.first) return a.first > b.first;
      return a.second < b.second;
    });
  for (const auto& row : refusedRanked) {
    const auto& record = worldMaterialChain.at(row.second);
    traceFmt("gpu: world refused material=%s visible=%zu reason=%s vmt=%s vmtStore=%s"
      " vtf=%s vtfStore=%s src=%dx%d",
      row.second.c_str(), row.first, record.reason.c_str(),
      record.vmtPath.empty() ? "-" : record.vmtPath.c_str(), record.vmtStore.c_str(),
      record.vtfPath.empty() ? "-" : record.vtfPath.c_str(), record.vtfStore.c_str(),
      record.sourceWidth, record.sourceHeight);
  }
  // T59: one line per declared wrapper, naming the outcome it actually got. The
  // aggregate counters say how many wrappers were declared and how many includes
  // were read; neither says what became of a given wrapper, and a wrapper that
  // resolves its include but is then refused for another reason is invisible in
  // both. This is the ledger the gate closes against patchDeclared.
  for (const auto& entry : worldMaterialChain) {
    if (!entry.second.patchDeclared) continue;
    traceFmt("gpu: world patch material=%s outcome=%s tiled=%d visible=%zu",
      entry.first.c_str(), entry.second.reason.c_str(),
      entry.second.reason == "tiled" ? 1 : 0, visibleByMaterial[entry.first]);
  }
  traceFmt("gpu: world face-trace-summary points=%d hits=%zu tiled=%zu untiled=%zu blend=%zu"
    " oversized=%zu beyondOldCap=%zu depthMatched=%zu discriminating=%zu clipApplied=%d"
    " frame=%dx%d depthBuffer=%dx%d",
    static_cast<int>(sizeof(kPoints) / sizeof(kPoints[0])), hits, tiledHits, untiledHits, blendHits,
    oversizedHits, beyondCapHits, depthMatched, discriminatingHits, clipApplied ? 1 : 0, frameWidth, frameHeight,
    renderer.capturedDepthWidth(), renderer.capturedDepthHeight());
}
// ---- T26: the empty-pixel trace -----------------------------------------
// A missing pixel has to be attributed before any geometry rule is changed,
// and a colour cannot do it: the sky box fills every pixel no world triangle
// covers, so "the frame shows sky" is true whether the map intended sky or
// has a hole. This trace answers the question with the map's own data, at the
// product's own camera: for a named screen point it reports
//
//   drawn  the front-most world triangle the shipped switches would draw,
//   any    the front-most world triangle with the cull and the pvs off,
//   sky    the front-most BSP sky-brush triangle (the `--world-geometry sky`
//          buffer), which is the map's statement of intent for that pixel.
//
// The rasterizer's own test is reused rather than a ray cast in another space:
// project the three vertices with the frame's matrix, take the screen
// barycentrics, keep the nearest. `frameDepth` is the depth the capture
// actually holds, so a point the oracle calls empty and the buffer calls
// occupied is a reading that contradicts itself and is printed as such.
// ---- N05 step 3: the clip-space capture and its known-answer control ----
//
// Two numbers per vertex: what the GPU vertex stage produced (streamed out of
// the draw that actually ran) and what the CPU predicts from the same mvp and
// the same box-space vertex. Agreement is the control that makes the channel
// usable; disagreement is the reading that says the difference already exists
// before the rasteriser sees anything, which is what the isolation frames
// could not distinguish from a clipping or state defect.
//
// The CPU arm multiplies the vertex BUFFER value, not a map point: the world
// VS does `mul(float4(input.position, 1.0), mvp)` on the thing the buffer
// holds, and `worldTrianglePositionAt` reports exactly that thing.
// The frame number is a parameter, not a capture: `renderedFrames` is
// declared further down the loop than this lambda, so a capture would name it
// before it exists. Passing it in keeps the reading tied to the frame that
// drew the sample rather than to whatever counter exists at call time.
inline void traceWorldClipCapture(const WorldTraceContext& ctx, std::uint64_t frameNumber) {
  const auto& renderer = ctx.renderer;
  const bool worldClipCaptureRequested = ctx.worldClipCaptureRequested;
  const auto traceFmt = ctx.traceFmt;
  auto worldTraceProjection = [&]() { return buildWorldTraceProjection(renderer); };
  if (!worldClipCaptureRequested) return;
  const int clipStatus = renderer.worldClipCaptureStatus();
  if (clipStatus == 0) {
    traceFmt("gpu: world clip-capture status=not-attempted reason=no-isolated-indexed-draw");
    return;
  }
  if (clipStatus < 0) {
    const char* why = renderer.worldClipCaptureFailure();
    traceFmt("gpu: world clip-capture status=unavailable reason=%s",
      (why && *why) ? why : "the channel reported failure without a reason");
    return;
  }
  const auto clipProjection = worldTraceProjection();
  if (!clipProjection.valid) {
    traceFmt("gpu: world clip-capture status=unavailable reason=no-world-constants");
    return;
  }
  float clipSample[12] = {};
  if (!renderer.worldClipCaptureSample(clipSample)) {
    traceFmt("gpu: world clip-capture status=unavailable reason=no-sample");
    return;
  }
  unsigned int clipIndices[3] = {};
  float clipViewport[4] = {};
  unsigned int clipHash = 0u;
  if (!renderer.worldClipCaptureDrawState(clipIndices, clipViewport, clipHash)) {
    traceFmt("gpu: world clip-capture status=unavailable reason=no-draw-state");
    return;
  }
  const long clipTriangle = renderer.worldIsolatedTriangle();
  float clipBuffer[9] = {};
  const bool clipHasBuffer = clipTriangle >= 0
    && renderer.worldTrianglePositionAt(static_cast<std::size_t>(clipTriangle), clipBuffer);
  // The frame, the index triple, the viewport and the constant hash travel
  // with the values: a clip number with no frame attached cannot be compared
  // to anything, which is the same rule the capture gate applies to bitmaps.
  traceFmt("gpu: world clip-capture status=ok tri=%ld indices=%u,%u,%u"
    " viewport=%.1f,%.1f,%.1f,%.1f constants=0x%08x frame=%llu",
    clipTriangle, clipIndices[0], clipIndices[1], clipIndices[2],
    clipViewport[0], clipViewport[1], clipViewport[2], clipViewport[3],
    clipHash, static_cast<unsigned long long>(frameNumber));
  if (!clipHasBuffer) {
    traceFmt("gpu: world clip-capture control=unavailable reason=no-vertex-buffer-position");
    return;
  }
  int clipMatched = 0;
  int clipCompared = 0;
  float clipWorstRelative = 0.0f;
  for (int v = 0; v < 3; ++v) {
    const float bx = clipBuffer[v * 3 + 0];
    const float by = clipBuffer[v * 3 + 1];
    const float bz = clipBuffer[v * 3 + 2];
    const float* m = clipProjection.m;
    const float cpx = bx * m[0] + by * m[4] + bz * m[8] + m[12];
    const float cpy = bx * m[1] + by * m[5] + bz * m[9] + m[13];
    const float cpz = bx * m[2] + by * m[6] + bz * m[10] + m[14];
    const float cpw = bx * m[3] + by * m[7] + bz * m[11] + m[15];
    const float gx = clipSample[v * 4 + 0];
    const float gy = clipSample[v * 4 + 1];
    const float gz = clipSample[v * 4 + 2];
    const float gw = clipSample[v * 4 + 3];
    // Relative error against the magnitude actually being compared. w is the
    // divisor for the perspective divide, so an error in it moves a screen
    // point by more than the same error in x; the tile below prints all four
    // so a small-but-load-bearing w difference is visible rather than averaged
    // away.
    const auto clipRel = [](float a, float b) {
      const float scale = std::max(std::fabs(a), std::fabs(b));
      if (!(scale > 1.0e-9f)) return 0.0f;
      return std::fabs(a - b) / scale;
    };
    const float relX = clipRel(cpx, gx);
    const float relY = clipRel(cpy, gy);
    const float relZ = clipRel(cpz, gz);
    const float relW = clipRel(cpw, gw);
    const float worst = std::max(std::max(relX, relY), std::max(relZ, relW));
    clipWorstRelative = std::max(clipWorstRelative, worst);
    ++clipCompared;
    const bool vertexAgrees = std::isfinite(gw) && std::isfinite(cpw) && worst < 1.0e-5f;
    if (vertexAgrees) ++clipMatched;
    traceFmt("gpu: world clip-capture vertex=%d box=%.6f,%.6f,%.6f"
      " gpu=%.6f,%.6f,%.6f,%.6f cpu=%.6f,%.6f,%.6f,%.6f"
      " relX=%.3e relY=%.3e relZ=%.3e relW=%.3e agree=%d",
      v, bx, by, bz, gx, gy, gz, gw, cpx, cpy, cpz, cpw,
      relX, relY, relZ, relW, vertexAgrees ? 1 : 0);
    // Inside the clip volume, per this frame's own w: -w <= x,y <= w and
    // 0 <= z <= w. Reported separately from the CPU agreement because the two
    // answer different questions -- "does the CPU know where this vertex is"
    // and "will the rasteriser keep it".
    const bool insideClip = std::isfinite(gw) && gw > 0.0f
      && gx >= -gw && gx <= gw && gy >= -gw && gy <= gw && gz >= 0.0f && gz <= gw;
    const float screenX = (gx / gw * 0.5f + 0.5f) * static_cast<float>(clipProjection.width);
    const float screenY = (0.5f - gy / gw * 0.5f) * static_cast<float>(clipProjection.height);
    traceFmt("gpu: world clip-capture screen vertex=%d x=%.3f y=%.3f depth=%.6f inside=%d",
      v, screenX, screenY, gz / gw, insideClip ? 1 : 0);
  }
  traceFmt("gpu: world clip-capture control compared=%d matched=%d worstRelative=%.3e"
    " threshold=1.0e-05 verdict=%s",
    clipCompared, clipMatched, clipWorstRelative,
    (clipCompared == 3 && clipMatched == 3) ? "agree" : "disagree");
}

inline void traceWorldHoles(const WorldTraceContext& ctx) {
  const auto& renderer = ctx.renderer;
  const auto& displayMap = ctx.displayMap;
  const auto& worldVisKeptIndices = ctx.worldVisKeptIndices;
  const auto& worldHoleTracePoints = ctx.worldHoleTracePoints;
  const auto traceFmt = ctx.traceFmt;
  auto worldTraceProjection = [&]() { return buildWorldTraceProjection(renderer); };
  if (worldHoleTracePoints.empty()) return;
  if (displayMap.lightmapAtlasLinearFloat) {
    traceFmt("gpu: world hole-trace status=unavailable reason=rgba16f-atlas");
    return;
  }
  const auto projection = worldTraceProjection();
  if (!projection.valid) {
    traceFmt("gpu: world hole-trace status=unavailable reason=no-world-constants");
    return;
  }
  // T105: the pose this traced frame was captured at. A facing audit needs
  // the eye that belongs to the pixels; inferring it afterwards is how W-1's
  // "measurement artifact" verdict nearly became a bug report.
  float traceEye[3] = {0.0f, 0.0f, 0.0f};
  const bool haveTraceEye = renderer.cameraEyeMapWorld(traceEye[0], traceEye[1], traceEye[2]);
  if (haveTraceEye) {
    traceFmt("camera: capture eye=%.3f,%.3f,%.3f", traceEye[0], traceEye[1], traceEye[2]);
  }
  const auto drawState = renderer.worldMaterialSampleState();
  const bool cullEnabled = drawState.worldCullBackfaces;
  const bool clipApplied = drawState.worldVisClipApplied && !worldVisKeptIndices.empty();
  std::vector<std::uint8_t> kept;
  if (clipApplied) {
    kept.assign(displayMap.triangles.size(), 0);
    for (const std::size_t ordinal : worldVisKeptIndices) {
      if (ordinal < kept.size()) kept[ordinal] = 1;
    }
  }
  // ---- the lightmap reading the frame shader would make -----------------
  // Same atlas, same uv convention, same WRAP/linear bilinear as the world
  // face trace uses at main.cpp:9301-9319, and the same texel-centre
  // convention (uv * size - 0.5 addresses texel centres at integers). The
  // atlas uploaded at main.cpp:7294 is this vector with these dimensions, so
  // a byte read here is the byte the sampler saw.
  const auto lightConstants = renderer.worldShaderConstants();
  const auto sampleLightmapBilinear = [](const std::vector<std::uint8_t>& rgba, int width, int height,
                                         float u, float v, unsigned char out[3]) {
    if (rgba.empty() || width <= 0 || height <= 0) return false;
    const auto wrapIndex = [](int value, int size) {
      const int wrapped = value % size;
      return wrapped < 0 ? wrapped + size : wrapped;
    };
    const int x0 = static_cast<int>(std::floor(u));
    const int y0 = static_cast<int>(std::floor(v));
    const float fx = u - static_cast<float>(x0);
    const float fy = v - static_cast<float>(y0);
    float sum[3] = {0.0f, 0.0f, 0.0f};
    for (int dy = 0; dy < 2; ++dy) {
      for (int dx = 0; dx < 2; ++dx) {
        const int x = wrapIndex(x0 + dx, width);
        const int y = wrapIndex(y0 + dy, height);
        const float weight = (dx ? fx : 1.0f - fx) * (dy ? fy : 1.0f - fy);
        const std::size_t at = (static_cast<std::size_t>(y) * static_cast<std::size_t>(width)
          + static_cast<std::size_t>(x)) * 4u;
        if (at + 2u >= rgba.size()) return false;
        for (int c = 0; c < 3; ++c) sum[c] += weight * static_cast<float>(rgba[at + static_cast<std::size_t>(c)]);
      }
    }
    for (int c = 0; c < 3; ++c) {
      out[c] = static_cast<unsigned char>(std::clamp(std::lround(sum[c]), 0l, 255l));
    }
    return true;
  };
  std::size_t drawnHits = 0, anyHits = 0, skyHits = 0, missingWithSky = 0, missingWithoutSky = 0;
  for (const auto& point : worldHoleTracePoints) {
    const int px = point.first, py = point.second;
    if (px < 0 || py < 0 || px >= projection.width || py >= projection.height) continue;
    const float fx = static_cast<float>(px) + 0.5f;
    const float fy = static_cast<float>(py) + 0.5f;
    int drawnOrdinal = -1, anyOrdinal = -1, skyOrdinal = -1;
    float drawnDepth = 2.0f, anyDepth = 2.0f, skyDepth = 2.0f;
    // The barycentrics that covered this pixel. `covers` writes them and the
    // drawn select copies them, so the lightmap probe below asks the same
    // triangle with the same weights the rasterizer's own test used.
    float w0Hit = 0.0f, w1Hit = 0.0f, w2Hit = 0.0f;
    float drawnW0 = 0.0f, drawnW1 = 0.0f, drawnW2 = 0.0f;
    // The screen-space coverage test, shared by both lists: same projection,
    // same barycentrics, same depth.
    const auto covers = [&](const tf2::native::BspTriangle& triangle, float& depth, float& area) {
      float ax, ay, az, aw, bx, by, bz, bw, cx, cy, cz, cw;
      if (!projectMapPoint(projection, triangle.a, ax, ay, az, aw)
          || !projectMapPoint(projection, triangle.b, bx, by, bz, bw)
          || !projectMapPoint(projection, triangle.c, cx, cy, cz, cw)) return false;
      area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
      if (std::fabs(area) < 1.0e-6f) return false;
      const float w0 = ((by - cy) * (fx - cx) + (cx - bx) * (fy - cy)) / area;
      const float w1 = ((cy - ay) * (fx - cx) + (ax - cx) * (fy - cy)) / area;
      const float w2 = 1.0f - w0 - w1;
      if (w0 < -1.0e-4f || w1 < -1.0e-4f || w2 < -1.0e-4f) return false;
      depth = w0 * az + w1 * bz + w2 * cz;
      w0Hit = w0;
      w1Hit = w1;
      w2Hit = w2;
      return depth >= 0.0f;
    };
    for (std::size_t ordinal = 0; ordinal < displayMap.triangles.size(); ++ordinal) {
      const auto& triangle = displayMap.triangles[ordinal];
      if (triangle.water) continue;
      float depth = 0.0f, area = 0.0f;
      if (!covers(triangle, depth, area)) continue;
      if (depth < anyDepth) { anyDepth = depth; anyOrdinal = static_cast<int>(ordinal); }
      // Same mirrored capture as the face trace: see windingFacesViewer.
      const bool faces = haveTraceEye ? windingFacesViewer(triangle, traceEye) : (area > 0.0f);
      const bool visible = !clipApplied || kept[ordinal] != 0;
      if ((!cullEnabled || faces) && visible && depth < drawnDepth) {
        drawnDepth = depth;
        drawnOrdinal = static_cast<int>(ordinal);
        drawnW0 = w0Hit;
        drawnW1 = w1Hit;
        drawnW2 = w2Hit;
      }
    }
    for (std::size_t ordinal = 0; ordinal < displayMap.skyTriangles.size(); ++ordinal) {
      float depth = 0.0f, area = 0.0f;
      if (!covers(displayMap.skyTriangles[ordinal], depth, area)) continue;
      if (depth < skyDepth) { skyDepth = depth; skyOrdinal = static_cast<int>(ordinal); }
    }
    const auto describe = [&](int ordinal, bool sky, float depth, char* buffer, std::size_t size) {
      if (ordinal < 0) {
        std::snprintf(buffer, size, "-");
        return;
      }
      const auto& triangle = sky ? displayMap.skyTriangles[static_cast<std::size_t>(ordinal)]
                                 : displayMap.triangles[static_cast<std::size_t>(ordinal)];
      // D-21 Step A: report whether the traced face is a displacement face, so
      // the adjacent-face list can separate displaced terrain from brush seams.
      std::snprintf(buffer, size, "face=%d material=%s tri=%d depth=%.4f disp=%d",
        triangle.faceIndex, triangle.material.empty() ? "-" : triangle.material.c_str(), ordinal, depth,
        triangle.displacement ? 1 : 0);
    };
    char drawnText[256], anyText[256], skyText[256];
    describe(drawnOrdinal, false, drawnDepth, drawnText, sizeof(drawnText));
    describe(anyOrdinal, false, anyDepth, anyText, sizeof(anyText));
    // ---- the lightmap half of the same pixel -----------------------------
    // The frame shader multiplies the drawn triangle's albedo by one atlas
    // texel: pow(max(lightmapTexture.Sample(sampler0, lightUv).rgb, 0.0),
    // 1/2.2) (native_renderer_shaders.cpp:290-307). A wall that renders black
    // can be the atlas holding black at the uv the face names, or the uv
    // addressing another patch -- same pixel, same colour, two different
    // fixes, and the frame cannot tell them apart. These five fields can: the
    // uv the vertex attributes interpolate to, the texel that uv addresses,
    // the bytes found there, the multiplier they produce, and which of the
    // shader's two branches ran for this pixel.
    char lightLuv[40] = "-", lightTexel[32] = "-", lightRgb[24] = "-";
    float lightFactor = -1.0f;
    const char* lightBranch = "no-triangle";
    if (drawnOrdinal >= 0) {
      const auto& litTriangle = displayMap.triangles[static_cast<std::size_t>(drawnOrdinal)];
      const float lu = drawnW0 * litTriangle.alu + drawnW1 * litTriangle.blu + drawnW2 * litTriangle.clu;
      const float lv = drawnW0 * litTriangle.alv + drawnW1 * litTriangle.blv + drawnW2 * litTriangle.clv;
      std::snprintf(lightLuv, sizeof(lightLuv), "%.5f,%.5f", lu, lv);
      if (!lightConstants.lightmapEnabled) {
        // lightmapFeatures.w == 0: the shader keeps lightColour = lightmapFactor.
        lightBranch = "unlit";
        lightFactor = std::max(lightConstants.lightmapFactor, 0.0f);
      } else if (!litTriangle.lightmapped || lu < 0.0f) {
        // lightUv.x < 0: the face carries no lightmap uv (BspTriangle leaves
        // them at -1), so the shader takes the plain-factor branch.
        lightBranch = "factor";
        lightFactor = std::max(lightConstants.lightmapFactor, 0.0f);
      } else if (displayMap.lightmapAtlas.empty() || displayMap.lightmapAtlasWidth <= 0
                 || displayMap.lightmapAtlasHeight <= 0) {
        lightBranch = "no-atlas";
      } else {
        const float texelX = lu * static_cast<float>(displayMap.lightmapAtlasWidth) - 0.5f;
        const float texelY = lv * static_cast<float>(displayMap.lightmapAtlasHeight) - 0.5f;
        std::snprintf(lightTexel, sizeof(lightTexel), "%.2f,%.2f", texelX, texelY);
        unsigned char texel[3] = {0, 0, 0};
        if (!sampleLightmapBilinear(displayMap.lightmapAtlas, displayMap.lightmapAtlasWidth,
              displayMap.lightmapAtlasHeight, texelX, texelY, texel)) {
          lightBranch = "no-atlas";
        } else {
          std::snprintf(lightRgb, sizeof(lightRgb), "%u,%u,%u",
            static_cast<unsigned>(texel[0]), static_cast<unsigned>(texel[1]),
            static_cast<unsigned>(texel[2]));
          float encoded = 0.0f;
          for (int channel = 0; channel < 3; ++channel) {
            float linear = static_cast<float>(texel[channel]) / 255.0f;
            // CA-03: mirror the shader decode before the display encode.
            if (displayMap.lightmapGammaEncoded) {
              linear = std::pow(std::max(linear, 0.0f), 2.2f) * 2.0f;
            }
            encoded += std::pow(std::max(linear, 0.0f), 1.0f / 2.2f);
          }
          lightFactor = encoded / 3.0f;
          // The 3x3 neighbourhood is the cheapest question that separates
          // "this patch is black" from "this uv is not in the patch": a face
          // the packer never wrote has zeroes around it too, while a uv that
          // landed in padding between patches has a lit texel within two.
          // (A face whose entire patch is dark reads texture-zero either
          // way -- that is what the tone histograms already count; this
          // field is for the point the frame names.)
          unsigned brightest = 0;
          unsigned char neighbour[3] = {0, 0, 0};
          for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
              if (!sampleLightmapBilinear(displayMap.lightmapAtlas, displayMap.lightmapAtlasWidth,
                    displayMap.lightmapAtlasHeight, texelX + static_cast<float>(dx),
                    texelY + static_cast<float>(dy), neighbour)) {
                continue;
              }
              for (int channel = 0; channel < 3; ++channel) {
                brightest = std::max(brightest, static_cast<unsigned>(neighbour[channel]));
              }
            }
          }
          const bool black = texel[0] == 0 && texel[1] == 0 && texel[2] == 0;
          lightBranch = black ? (brightest == 0 ? "texture-zero" : "texture-zero-nbr") : "texture";
        }
      }
    }
    describe(skyOrdinal, true, skyDepth, skyText, sizeof(skyText));
    const float frameDepth = renderer.capturedDepthAt(px, py);
    traceFmt("gpu: world hole-trace point=%d,%d drawn=%s any=%s sky=%s frameDepth=%.4f"
      " lightluv=%s lighttexel=%s lightrgb=%s lightfactor=%.4f lightbranch=%s",
      px, py, drawnText, anyText, skyText, frameDepth,
      lightLuv, lightTexel, lightRgb, lightFactor, lightBranch);
    if (drawnOrdinal >= 0) ++drawnHits;
    if (anyOrdinal >= 0) ++anyHits;
    if (skyOrdinal >= 0) ++skyHits;
    if (drawnOrdinal < 0) {
      if (skyOrdinal >= 0) ++missingWithSky; else ++missingWithoutSky;
    }
  }
  traceFmt("gpu: world hole-trace-summary points=%zu drawnHits=%zu anyHits=%zu skyHits=%zu"
    " emptyWithSky=%zu emptyWithoutSky=%zu cull=%d clipApplied=%d",
    worldHoleTracePoints.size(), drawnHits, anyHits, skyHits, missingWithSky, missingWithoutSky,
    cullEnabled ? 1 : 0, clipApplied ? 1 : 0);
}

}  // namespace tf2::native::world_trace
