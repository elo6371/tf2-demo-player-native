#include "map_audit.h"

#include "asset_lookup.h"
#include "asset_root.h"
#include "main_internal.h"
#include "map_basemap.h"
#include "map_catalog.h"
#include "model_loader.h"
#include "vmt_material.h"
#include "vpk_archive.h"
#include "world_material.h"

#include <Windows.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace tf2::native::main_internal {
namespace {

bool readBspBytes(const std::filesystem::path& path, std::vector<std::uint8_t>& out) {
  out.clear();
  std::ifstream input(path, std::ios::binary | std::ios::ate);
  if (!input.is_open()) return false;
  const std::streamoff size = input.tellg();
  if (size <= 0) return false;
  out.resize(static_cast<std::size_t>(size));
  input.seekg(0, std::ios::beg);
  return input.read(reinterpret_cast<char*>(out.data()), size).good();
}

bool containsIgnoreCase(std::string_view hay, std::string_view needle) {
  if (needle.empty() || hay.size() < needle.size()) return false;
  for (std::size_t i = 0; i + needle.size() <= hay.size(); ++i) {
    bool eq = true;
    for (std::size_t j = 0; j < needle.size(); ++j) {
      if (std::tolower(static_cast<unsigned char>(hay[i + j]))
          != std::tolower(static_cast<unsigned char>(needle[j]))) {
        eq = false;
        break;
      }
    }
    if (eq) return true;
  }
  return false;
}

std::vector<MinimapFloorTriangle> extractAuditFloorTriangles(const BspMap& map) {
  std::vector<MinimapFloorTriangle> tris;
  tris.reserve(map.triangles.size() / 4u + 1u);
  for (const auto& t : map.triangles) {
    if (containsIgnoreCase(t.material, "tools/")) continue;
    if (containsIgnoreCase(t.material, "toolsskybox")) continue;
    const float abx = t.b.x - t.a.x, aby = t.b.y - t.a.y, abz = t.b.z - t.a.z;
    const float acx = t.c.x - t.a.x, acy = t.c.y - t.a.y, acz = t.c.z - t.a.z;
    const float nx = aby * acz - abz * acy;
    const float ny = abz * acx - abx * acz;
    const float nz = abx * acy - aby * acx;
    const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
    if (!(len > 1.0e-3f) || (nz / len) < 0.45f) continue;
    MinimapFloorTriangle row;
    row.ax = t.a.x; row.ay = t.a.y; row.az = t.a.z;
    row.bx = t.b.x; row.by = t.b.y; row.bz = t.b.z;
    row.cx = t.c.x; row.cy = t.c.y; row.cz = t.c.z;
    row.face = t.faceIndex;
    tris.push_back(row);
  }
  return tris;
}

void rasterizeTriangleTopDown(std::vector<std::uint8_t>& rgba, int width, int height,
                              const BasemapBounds& bounds,
                              float ax, float ay, float bx, float by, float cx, float cy,
                              std::uint8_t r, std::uint8_t g, std::uint8_t b) {
  const double worldW = bounds.width();
  const double worldH = bounds.height();
  if (!(worldW > 0.0) || !(worldH > 0.0)) return;
  const auto toPxX = [&](float wx) {
    return static_cast<float>((static_cast<double>(wx) - bounds.minX) / worldW * (width - 1));
  };
  const auto toPxY = [&](float wy) {
    return static_cast<float>((bounds.maxY - static_cast<double>(wy)) / worldH * (height - 1));
  };
  const float x0 = toPxX(ax), y0 = toPxY(ay);
  const float x1 = toPxX(bx), y1 = toPxY(by);
  const float x2 = toPxX(cx), y2 = toPxY(cy);
  const int minX = std::max(0, static_cast<int>(std::floor(std::min({x0, x1, x2}))));
  const int maxX = std::min(width - 1, static_cast<int>(std::ceil(std::max({x0, x1, x2}))));
  const int minY = std::max(0, static_cast<int>(std::floor(std::min({y0, y1, y2}))));
  const int maxY = std::min(height - 1, static_cast<int>(std::ceil(std::max({y0, y1, y2}))));
  const float area = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
  if (std::fabs(area) < 1.0e-3f) return;
  const float inv = 1.0f / area;
  for (int py = minY; py <= maxY; ++py) {
    const float sy = static_cast<float>(py) + 0.5f;
    for (int px = minX; px <= maxX; ++px) {
      const float sx = static_cast<float>(px) + 0.5f;
      const float w0 = ((x1 - sx) * (y2 - sy) - (y1 - sy) * (x2 - sx)) * inv;
      const float w1 = ((x2 - sx) * (y0 - sy) - (y2 - sy) * (x0 - sx)) * inv;
      const float w2 = 1.0f - w0 - w1;
      if (w0 < -0.01f || w1 < -0.01f || w2 < -0.01f) continue;
      const std::size_t off = (static_cast<std::size_t>(py) * static_cast<std::size_t>(width)
        + static_cast<std::size_t>(px)) * 4u;
      rgba[off + 0] = r;
      rgba[off + 1] = g;
      rgba[off + 2] = b;
      rgba[off + 3] = 255u;
    }
  }
}

void ensureStdoutAttached() {
  if (GetFileType(GetStdHandle(STD_OUTPUT_HANDLE)) == FILE_TYPE_UNKNOWN) {
    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
      std::FILE* fp = nullptr;
      freopen_s(&fp, "CONOUT$", "w", stdout);
      freopen_s(&fp, "CONOUT$", "w", stderr);
    }
  }
}

}  // namespace

bool buildBspAutoBasemapRaster(const BspMap& map,
                               const std::vector<MinimapFloorTriangle>* floorTris,
                               BasemapBounds& outBounds,
                               int& outWidth,
                               int& outHeight,
                               std::vector<std::uint8_t>& outRgba) {
  outBounds = BasemapBounds{};
  std::vector<MinimapFloorTriangle> localFloor;
  const std::vector<MinimapFloorTriangle>* tris = floorTris;
  if (!tris || tris->empty()) {
    localFloor = extractAuditFloorTriangles(map);
    tris = &localFloor;
  }

  if (tris && !tris->empty()) {
    const MinimapDerivedBounds derived = minimapBoundsFromFloor(*tris);
    if (derived.valid) {
      outBounds.minX = derived.minX;
      outBounds.minY = derived.minY;
      outBounds.maxX = derived.maxX;
      outBounds.maxY = derived.maxY;
      outBounds.valid = true;
    }
  }
  if (!outBounds.valid && map.worldBoundsValid) {
    const double spanX = static_cast<double>(map.worldBoundsMax[0]) - map.worldBoundsMin[0];
    const double spanY = static_cast<double>(map.worldBoundsMax[1]) - map.worldBoundsMin[1];
    const double padX = std::max(128.0, spanX * 0.04);
    const double padY = std::max(128.0, spanY * 0.04);
    outBounds.minX = static_cast<double>(map.worldBoundsMin[0]) - padX;
    outBounds.maxX = static_cast<double>(map.worldBoundsMax[0]) + padX;
    outBounds.minY = static_cast<double>(map.worldBoundsMin[1]) - padY;
    outBounds.maxY = static_cast<double>(map.worldBoundsMax[1]) + padY;
    outBounds.valid = outBounds.maxX > outBounds.minX && outBounds.maxY > outBounds.minY;
  }
  if (!outBounds.valid) return false;

  const double worldW = outBounds.width();
  const double worldH = outBounds.height();
  if (!(worldW > 0.0) || !(worldH > 0.0)) return false;

  constexpr int kMaxDim = 512;
  constexpr int kMinDim = 64;
  if (worldW >= worldH) {
    outWidth = kMaxDim;
    outHeight = std::clamp(
      static_cast<int>(std::lround(static_cast<double>(kMaxDim) * (worldH / worldW))),
      kMinDim, kMaxDim);
  } else {
    outHeight = kMaxDim;
    outWidth = std::clamp(
      static_cast<int>(std::lround(static_cast<double>(kMaxDim) * (worldW / worldH))),
      kMinDim, kMaxDim);
  }
  outRgba.assign(
    static_cast<std::size_t>(outWidth) * static_cast<std::size_t>(outHeight) * 4u, 0u);
  for (std::size_t i = 0; i < outRgba.size(); i += 4u) {
    outRgba[i + 0] = 18u;
    outRgba[i + 1] = 21u;
    outRgba[i + 2] = 28u;
    outRgba[i + 3] = 255u;
  }

  // Faint tactical grid lines every 64 pixels.
  for (int y = 0; y < outHeight; ++y) {
    for (int x = 0; x < outWidth; ++x) {
      if ((x % 64 == 0) || (y % 64 == 0)) {
        const std::size_t off = (static_cast<std::size_t>(y) * static_cast<std::size_t>(outWidth)
          + static_cast<std::size_t>(x)) * 4u;
        outRgba[off + 0] = 26u;
        outRgba[off + 1] = 31u;
        outRgba[off + 2] = 40u;
      }
    }
  }

  if (tris && !tris->empty()) {
    float minZ = (*tris)[0].az, maxZ = (*tris)[0].az;
    for (const auto& t : *tris) {
      minZ = std::min({minZ, t.az, t.bz, t.cz});
      maxZ = std::max({maxZ, t.az, t.bz, t.cz});
    }
    const float spanZ = std::max(1.0f, maxZ - minZ);
    // Draw lower floors before upper floors so elevated walkways layer on top.
    std::vector<const MinimapFloorTriangle*> sorted;
    sorted.reserve(tris->size());
    for (const auto& t : *tris) sorted.push_back(&t);
    std::sort(sorted.begin(), sorted.end(), [](const MinimapFloorTriangle* lhs,
                                               const MinimapFloorTriangle* rhs) {
      return (lhs->az + lhs->bz + lhs->cz) < (rhs->az + rhs->bz + rhs->cz);
    });
    for (const auto* t : sorted) {
      const float zAvg = (t->az + t->bz + t->cz) / 3.0f;
      const float normZ = std::clamp((zAvg - minZ) / spanZ, 0.0f, 1.0f);
      const std::uint8_t cr = static_cast<std::uint8_t>(48 + normZ * 42);
      const std::uint8_t cg = static_cast<std::uint8_t>(55 + normZ * 46);
      const std::uint8_t cb = static_cast<std::uint8_t>(68 + normZ * 50);
      rasterizeTriangleTopDown(outRgba, outWidth, outHeight, outBounds,
        t->ax, t->ay, t->bx, t->by, t->cx, t->cy, cr, cg, cb);
    }
  } else {
    // Draw a subtle inset playable bounding box when floor triangles are absent.
    const int insetX = std::min(24, outWidth / 4);
    const int insetY = std::min(24, outHeight / 4);
    for (int y = insetY; y < outHeight - insetY; ++y) {
      for (int x = insetX; x < outWidth - insetX; ++x) {
        const std::size_t off = (static_cast<std::size_t>(y) * static_cast<std::size_t>(outWidth)
          + static_cast<std::size_t>(x)) * 4u;
        outRgba[off + 0] = 38u;
        outRgba[off + 1] = 44u;
        outRgba[off + 2] = 56u;
      }
    }
  }
  return true;
}

int runAuditMapsDirectory(const std::filesystem::path& mapsDir,
                          const std::filesystem::path& explicitTfRoot) {
  ensureStdoutAttached();
  std::error_code ec;
  if (mapsDir.empty() || !std::filesystem::is_directory(mapsDir, ec) || ec) {
    std::fprintf(stderr, "map-audit: directory does not exist: %s\n", mapsDir.string().c_str());
    return 2;
  }

  std::vector<std::filesystem::path> bspFiles;
  for (const auto& entry : std::filesystem::directory_iterator(
      mapsDir, std::filesystem::directory_options::skip_permission_denied, ec)) {
    if (ec) break;
    std::error_code fileEc;
    if (!entry.is_regular_file(fileEc) || fileEc) continue;
    auto ext = entry.path().extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
      [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (ext == ".bsp") bspFiles.push_back(entry.path());
  }
  std::sort(bspFiles.begin(), bspFiles.end());

  AssetRoot assets;
  if (!explicitTfRoot.empty()) {
    assets = AssetRoot::fromPath(explicitTfRoot);
  } else {
    std::vector<std::filesystem::path> tfCandidates;
    tfCandidates.push_back(mapsDir.parent_path());
    tfCandidates.push_back(mapsDir.parent_path().parent_path());
    auto discovered = autoTfRootCandidates({}, {});
    tfCandidates.insert(tfCandidates.end(), discovered.begin(), discovered.end());
    assets = AssetRoot::findInstalled(tfCandidates);
  }
  AssetStoreChain baseChain(assets.valid() ? assets.tfDirectory : std::filesystem::path{});
  std::size_t refusedArchives = 0;
  if (assets.valid()) {
    (void)mountReplayArchives(assets, baseChain, refusedArchives);
  }

  std::size_t passCount = 0;
  std::size_t failCount = 0;
  std::size_t staticPropOkCount = 0;
  std::size_t boundsOkCount = 0;

  for (const auto& bspPath : bspFiles) {
    const std::string stem = bspPath.stem().string();
    auto bytes = std::make_shared<std::vector<std::uint8_t>>();
    if (!readBspBytes(bspPath, *bytes)) {
      ++failCount;
      std::printf("map-audit: map=%s parse=0 reason=read-failed status=FAIL\n", stem.c_str());
      continue;
    }

    auto pakIndex = BspPakfileIndex::build(*bytes);
    AssetStoreChain chain = baseChain;
    if (pakIndex && pakIndex->valid()) {
      chain.setPakfileReader([bytes, pakIndex](const std::string& assetPath,
          std::vector<std::uint8_t>& outBytes, std::string& outReason) {
        return pakIndex->readEntry(*bytes, assetPath, outBytes, &outReason);
      });
    }

    BspMap map;
    const bool parsed = BspParser::parse(*bytes, map, 400000u, 4096,
      false, false, {}, true, false, false, false);

    std::size_t matTotal = 0;
    std::size_t matHit = 0;
    std::size_t propsTotal = 0;
    std::size_t propsMissing = 0;
    if (parsed) {
      std::unordered_set<std::string> seenMats;
      for (const auto& tri : map.triangles) {
        if (tri.material.empty() || !seenMats.insert(tri.material).second) continue;
        ++matTotal;
        const auto vmtPath = VmtParser::resourcePath(tri.material, ".vmt");
        if (chain.lookup(vmtPath).found()) ++matHit;
      }

      std::unordered_set<std::string> seenProps;
      for (const auto& prop : map.staticProps) {
        const auto norm = normalizeModelPath(prop.modelPath);
        if (norm.empty() || !seenProps.insert(norm).second) continue;
        ++propsTotal;
        if (!chain.lookup(norm).found()) ++propsMissing;
      }
    }

    BasemapBounds bounds;
    int bw = 0, bh = 0;
    std::vector<std::uint8_t> rgba;
    const std::vector<MinimapFloorTriangle> floorTris = parsed
      ? extractAuditFloorTriangles(map) : std::vector<MinimapFloorTriangle>{};
    const BasemapView pkgView = basemapLoad(stem, nullptr);
    std::string basemapRule = pkgView.ready ? pkgView.resolveRule : "none";
    bool boundsValid = pkgView.ready && pkgView.bounds.valid;
    if (!boundsValid && parsed && buildBspAutoBasemapRaster(map, &floorTris, bounds, bw, bh, rgba)) {
      boundsValid = bounds.valid;
      basemapRule = "bsp-auto-basemap";
    }

    const bool staticPropOk = parsed && (map.staticPropsAvailable || map.staticProps.empty());
    if (staticPropOk) ++staticPropOkCount;
    if (boundsValid) ++boundsOkCount;
    const bool ok = parsed && boundsValid;
    if (ok) ++passCount;
    else ++failCount;

    std::printf(
      "map-audit: map=%s parse=%d staticProps=%zu(%s) propModels=%zu propMissing=%zu"
      " pakValid=%d matHit=%zu/%zu bounds=%d basemap=%s status=%s%s%s\n",
      stem.c_str(), parsed ? 1 : 0, map.staticProps.size(),
      map.staticPropsReason.empty() ? "-" : map.staticPropsReason.c_str(),
      propsTotal, propsMissing, (pakIndex && pakIndex->valid()) ? 1 : 0,
      matHit, matTotal, boundsValid ? 1 : 0, basemapRule.c_str(),
      ok ? "PASS" : "FAIL",
      parsed ? "" : " error=", parsed ? "" : map.error.c_str());
    std::fflush(stdout);
  }

  std::printf(
    "map-audit-summary: total=%zu pass=%zu fail=%zu staticPropOk=%zu boundsOk=%zu dir=%s\n",
    bspFiles.size(), passCount, failCount, staticPropOkCount, boundsOkCount,
    mapsDir.string().c_str());
  std::fflush(stdout);
  return failCount == 0 ? 0 : 1;
}

}  // namespace tf2::native::main_internal
