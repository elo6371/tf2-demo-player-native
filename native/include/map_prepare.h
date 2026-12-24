#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <future>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "asset_lookup.h"
#include "asset_root.h"
#include "bsp_map.h"
#include "collision_world.h"
#include "map_catalog.h"
#include "material_slot_resolution.h"
#include "model_loader.h"
#include "vmt_material.h"
#include "vpk_archive.h"
#include "vtf_texture.h"

namespace tf2::native {

constexpr std::size_t kWorldTriangleCapacity = 400000;
struct PredecodedModelTexture {
  UINT width = 0;
  UINT height = 0;
  std::size_t sourcePixels = 0;
  std::size_t decodedPixels = 0;
  std::vector<std::uint8_t> rgba;
  tf2::native::VtfCompressedImage compressed;
  bool hasPixels() const { return !compressed.empty() || !rgba.empty(); }
};
struct PrebuiltStaticPropModel {
  tf2::native::ModelInspection inspection;
  bool meshOk = false;
  std::string meshError;
  bool runsOk = false;
  std::string runsError;
  std::vector<tf2::native::ModelMeshMaterialRun> runs;
};

template <typename WorkerFn>
inline void runParallelRange(std::size_t count, WorkerFn&& workerFn) {
  if (count == 0) return;
  const unsigned hw = std::thread::hardware_concurrency();
  const std::size_t workers = std::min<std::size_t>(
    count, std::clamp<std::size_t>(hw == 0 ? 4u : hw, 2u, 6u));
  if (workers <= 1) {
    workerFn(0, 0, count);
    return;
  }
  std::atomic<std::size_t> cursor{0};
  std::vector<std::future<void>> tasks;
  tasks.reserve(workers - 1);
  for (std::size_t w = 1; w < workers; ++w) {
    tasks.push_back(std::async(std::launch::async, [&, w]() {
      while (true) {
        const std::size_t idx = cursor.fetch_add(1, std::memory_order_relaxed);
        if (idx >= count) break;
        workerFn(w, idx, idx + 1);
      }
    }));
  }
  while (true) {
    const std::size_t idx = cursor.fetch_add(1, std::memory_order_relaxed);
    if (idx >= count) break;
    workerFn(0, idx, idx + 1);
  }
  for (auto& task : tasks) task.get();
}

struct PreparedPlaybackMap {
  tf2::native::AssetStoreChain chain;
  std::vector<std::shared_ptr<const tf2::native::VpkArchive>> archives;
  std::size_t refused = 0;
  std::filesystem::path path;
  std::string store = "none";
  bool missing = false;
  bool usedFallbackVersion = false;
  std::string requestedMapName;
  std::string resolvedMapName;
  std::string selected;
  std::string reason;
  std::shared_ptr<std::vector<std::uint8_t>> bytesHolder;
  std::shared_ptr<const tf2::native::BspPakfileIndex> pakfileIndex;
  tf2::native::BspMap map;
  std::unordered_map<std::string, tf2::native::AssetLookup> preloadedLookups;
  std::unordered_map<std::string, PrebuiltStaticPropModel> prebuiltStaticProps;
  std::unordered_map<std::string, PredecodedModelTexture> predecodedPropTextures;
  std::unordered_map<std::string, std::vector<std::uint8_t>> predecodedWorldVtfs;
  tf2::native::CollisionWorld collisionWorld;
  bool collisionReady = false;
  std::string collisionReason;
  bool predecodedLowMemory = false;
  double elapsedMs = 0.0;
};

struct MapPrepareConfig {
  bool worldKeepMapWinding = false;
  bool worldFlipDispWinding = false;
  std::vector<std::string> worldExtraStaticClasses;
  bool worldDynamicBrushRequested = false;
  bool worldHoleClassifyRequested = false;
  bool gamma = false;
  bool lowMemoryPreset = false;
  bool blendEnabledMap = true;
  bool lightingPresetDa = false;
};

template <typename MountArchivesFn, typename TraceNowMsFn>
inline PreparedPlaybackMap preparePlaybackMap(
    const MapPrepareConfig& cfg,
    AssetRoot root,
    const std::string& name,
    MountArchivesFn&& mountReplayArchives,
    TraceNowMsFn&& traceNowMs) {
  const bool worldKeepMapWinding = cfg.worldKeepMapWinding;
  const bool worldFlipDispWinding = cfg.worldFlipDispWinding;
  const auto& worldExtraStaticClasses = cfg.worldExtraStaticClasses;
  const bool worldDynamicBrushRequested = cfg.worldDynamicBrushRequested;
  const bool worldHoleClassifyRequested = cfg.worldHoleClassifyRequested;
  const bool gamma = cfg.gamma;
  const bool lowMemoryPreset = cfg.lowMemoryPreset;
  const bool blendEnabledMap = cfg.blendEnabledMap;
const auto start = traceNowMs();
PreparedPlaybackMap result;
result.predecodedLowMemory = lowMemoryPreset;
result.chain = tf2::native::AssetStoreChain(root.tfDirectory);
result.archives = mountReplayArchives(root, result.chain, result.refused);
result.path = std::filesystem::path(L"maps") / (name + ".bsp");
result.requestedMapName = name;
tf2::native::MapCatalog catalog;
catalog.build(root.tfDirectory, result.archives);
const auto match = catalog.resolve(name);
std::vector<std::uint8_t> loadedBytes;
if (match.found) {
  result.missing = false;
  result.usedFallbackVersion = match.usedFallbackVersion;
  result.resolvedMapName = match.resolvedName;
  result.store = match.entry.store;
  result.selected = match.entry.packed
    ? match.entry.relativePath
    : match.entry.filePath.string();
  result.path = match.entry.packed
    ? std::filesystem::path(match.entry.relativePath)
    : match.entry.filePath;
  if (tf2::native::MapCatalog::readMapBytes(match, result.archives, loadedBytes, result.reason)) {
    result.reason = match.usedFallbackVersion ? "fallback-version" : "found";
  } else {
    result.selected.clear();
  }
} else {
  const auto plan = tf2::native::planMapLookup(name);
  result.missing = plan.nameUsable;
  result.reason = !match.reason.empty() ? match.reason
    : (plan.nameUsable ? "not found in maps, download/maps, custom, workshop or a vpk" : plan.reason);
}
result.bytesHolder = std::make_shared<std::vector<std::uint8_t>>(std::move(loadedBytes));
if (!result.bytesHolder->empty()) {
  result.pakfileIndex = tf2::native::BspPakfileIndex::build(*result.bytesHolder);
  auto bytesPtr = result.bytesHolder;
  auto indexPtr = result.pakfileIndex;
  result.chain.setPakfileReader([bytesPtr, indexPtr](const std::string& assetPath,
      std::vector<std::uint8_t>& outBytes, std::string& outReason) {
    if (indexPtr && indexPtr->valid()) {
      return indexPtr->readEntry(*bytesPtr, assetPath, outBytes, &outReason);
    }
    return tf2::native::bspPakfileEntry(*bytesPtr, assetPath, outBytes, &outReason);
  });
}
tf2::native::BspParser::parse(*result.bytesHolder, result.map, kWorldTriangleCapacity, 4096,
  worldKeepMapWinding, worldFlipDispWinding, worldExtraStaticClasses,
  worldDynamicBrushRequested, gamma, worldHoleClassifyRequested, cfg.lightingPresetDa);
if (!result.bytesHolder->empty()) {
  result.collisionReady = tf2::native::loadCollisionWorldFromBspBytes(
    *result.bytesHolder, result.collisionWorld, result.collisionReason);
}

// Pre-warm world materials, BSP static prop meshes, and static-prop VTF
// decodes in parallel while demoStage1 is still scanning the packet stream.
if (root.valid() && !result.bytesHolder->empty()) {
  std::vector<std::string> worldMaterialNames;
  {
    std::unordered_set<std::string> seenMaterials;
    seenMaterials.reserve(256);
    for (const auto& tri : result.map.triangles) {
      if (!tri.material.empty() && seenMaterials.insert(tri.material).second) {
        worldMaterialNames.push_back(tri.material);
      }
    }
  }
  const unsigned hw = std::thread::hardware_concurrency();
  const std::size_t workerSlots = std::clamp<std::size_t>(hw == 0 ? 4u : hw, 2u, 6u);
  std::vector<std::unordered_map<std::string, tf2::native::AssetLookup>> localLookups(workerSlots);
  const auto workerLookup = [&](std::size_t workerId, const std::string& assetPath) -> const tf2::native::AssetLookup& {
    auto& map = localLookups[workerId];
    auto it = map.find(assetPath);
    if (it != map.end()) return it->second;
    return map.emplace(assetPath, result.chain.lookup(assetPath)).first->second;
  };
  runParallelRange(worldMaterialNames.size(), [&](std::size_t w, std::size_t begin, std::size_t end) {
    const tf2::native::VmtParser::IncludeReader readInclude = [&](const std::string& resourcePath) {
      return workerLookup(w, resourcePath).bytes;
    };
    for (std::size_t i = begin; i < end; ++i) {
      const auto vmtPath = tf2::native::VmtParser::resourcePath(worldMaterialNames[i], ".vmt");
      const auto& vmtLookup = workerLookup(w, vmtPath);
      if (vmtLookup.bytes.empty()) continue;
      tf2::native::VmtMaterial mat;
      if (!tf2::native::VmtParser::parse(
            std::string(vmtLookup.bytes.begin(), vmtLookup.bytes.end()), mat, readInclude)) {
        continue;
      }
      if (!mat.baseTexture.empty()) {
        (void)workerLookup(w, tf2::native::VmtParser::resourcePath(mat.baseTexture, ".vtf"));
      }
      if (blendEnabledMap && !mat.baseTexture2.empty() && mat.baseTexture2 != mat.baseTexture) {
        (void)workerLookup(w, tf2::native::VmtParser::resourcePath(mat.baseTexture2, ".vtf"));
      }
    }
  });

  std::vector<std::string> uniqueStaticPropPaths;
  {
    std::unordered_set<std::string> seenProps;
    seenProps.reserve(result.map.staticProps.size());
    for (const auto& prop : result.map.staticProps) {
      const auto normalized = tf2::native::normalizeModelPath(prop.modelPath);
      if (!normalized.empty() && seenProps.insert(normalized).second) {
        uniqueStaticPropPaths.push_back(normalized);
      }
    }
  }
  std::vector<PrebuiltStaticPropModel> builtProps(uniqueStaticPropPaths.size());
  std::vector<std::vector<std::string>> propVtfCandidates(uniqueStaticPropPaths.size());
  runParallelRange(uniqueStaticPropPaths.size(), [&](std::size_t w, std::size_t begin, std::size_t end) {
    const auto readAsset = [&](const std::string& assetPath) {
      return workerLookup(w, assetPath).bytes;
    };
    for (std::size_t i = begin; i < end; ++i) {
      auto& out = builtProps[i];
      const auto& propPath = uniqueStaticPropPaths[i];
      out.inspection = tf2::native::ModelLoader::inspectResources(propPath, readAsset);
      if (!out.inspection.renderableResourceSet || !out.inspection.metadata.valid) continue;
      out.meshOk = tf2::native::ModelLoader::buildBindPoseMeshLod0(
        out.inspection.metadata, out.meshError);
      if (!out.meshOk || out.inspection.metadata.bindPoseVertices.size() < 3) continue;
      out.runsOk = tf2::native::ModelLoader::buildMaterialRuns(
        out.inspection.metadata, out.runs, out.runsError, true);
      if (!out.runsOk) continue;
      if (out.inspection.metadata.skinFamilies.available) {
        std::set<std::uint32_t> slots;
        for (const auto& run : out.runs) slots.insert(run.materialSlot);
        const std::uint32_t families = std::max(1u, out.inspection.metadata.skinFamilies.skinFamilyCount);
        for (std::uint32_t fam = 0; fam < families; ++fam) {
          for (const auto slot : slots) {
            tf2::native::MaterialSlotResolution res;
            if (!tf2::native::resolveMaterialSlot(out.inspection.metadata.skinFamilies,
                  out.inspection.metadata.textureCandidates, fam, static_cast<std::int32_t>(slot),
                  readAsset, res)) {
              continue;
            }
            if (!res.vtfPath.empty()) {
              propVtfCandidates[i].push_back(res.vtfPath);
              (void)workerLookup(w, res.vtfPath);
            }
            if (!res.secondVtfPath.empty()) {
              propVtfCandidates[i].push_back(res.secondVtfPath);
              (void)workerLookup(w, res.secondVtfPath);
            }
          }
        }
      }
    }
  });

  std::vector<std::string> worldDecodeVtfs;
  {
    std::unordered_set<std::string> seenWorldVtfs;
    for (const auto& map : localLookups) {
      for (const auto& kv : map) {
        const auto sz = kv.first.size();
        const bool keepAsset = sz >= 4 && (kv.first.compare(sz - 4, 4, ".vmt") == 0
          || kv.first.compare(sz - 4, 4, ".vtf") == 0);
        if (keepAsset) result.preloadedLookups.emplace(kv.first, kv.second);
      }
    }
    // Only world textures fetched during worldMaterialNames loop (non-models/) get full RGBA pre-decode.
    for (const auto& kv : result.preloadedLookups) {
      const auto sz = kv.first.size();
      if (sz >= 4 && kv.first.compare(sz - 4, 4, ".vtf") == 0
          && kv.first.rfind("materials/models/", 0) != 0
          && !kv.second.bytes.empty()
          && seenWorldVtfs.insert(kv.first).second) {
        worldDecodeVtfs.push_back(kv.first);
      }
    }
  }
  if (!worldDecodeVtfs.empty()) {
    std::vector<std::vector<std::uint8_t>> decodedWorld(worldDecodeVtfs.size());
    runParallelRange(worldDecodeVtfs.size(), [&](std::size_t, std::size_t begin, std::size_t end) {
      for (std::size_t i = begin; i < end; ++i) {
        const auto found = result.preloadedLookups.find(worldDecodeVtfs[i]);
        if (found == result.preloadedLookups.end() || found->second.bytes.empty()) continue;
        tf2::native::VtfTexture tex;
        if (!tex.parse(found->second.bytes)) continue;
        decodedWorld[i] = tex.decodeRgba(found->second.bytes);
      }
    });
    result.predecodedWorldVtfs.reserve(worldDecodeVtfs.size());
    for (std::size_t i = 0; i < worldDecodeVtfs.size(); ++i) {
      if (!decodedWorld[i].empty()) {
        result.predecodedWorldVtfs.emplace(worldDecodeVtfs[i], std::move(decodedWorld[i]));
      }
    }
  }
  result.prebuiltStaticProps.reserve(uniqueStaticPropPaths.size());
  std::vector<std::string> uniqueDecodeVtfs;
  {
    std::unordered_set<std::string> seenVtfs;
    for (std::size_t i = 0; i < uniqueStaticPropPaths.size(); ++i) {
      result.prebuiltStaticProps.emplace(uniqueStaticPropPaths[i], std::move(builtProps[i]));
      for (const auto& vtfPath : propVtfCandidates[i]) {
        if (seenVtfs.insert(vtfPath).second) uniqueDecodeVtfs.push_back(vtfPath);
      }
    }
  }
  std::vector<PredecodedModelTexture> decodedProps(uniqueDecodeVtfs.size());
  runParallelRange(uniqueDecodeVtfs.size(), [&](std::size_t, std::size_t begin, std::size_t end) {
    for (std::size_t i = begin; i < end; ++i) {
      const auto found = result.preloadedLookups.find(uniqueDecodeVtfs[i]);
      if (found == result.preloadedLookups.end() || found->second.bytes.empty()) continue;
      const auto& bytes = found->second.bytes;
      tf2::native::VtfTexture texture;
      if (!texture.parse(bytes)) continue;
      const auto& header = texture.header();
      auto& dst = decodedProps[i];
      dst.width = header.width;
      dst.height = header.height;
      const std::uint32_t cap = lowMemoryPreset ? 128u : 0u;
      if (texture.extractCompressedMipsAtMost(bytes, cap, dst.compressed)) {
        dst.width = dst.compressed.width;
        dst.height = dst.compressed.height;
        if (lowMemoryPreset) {
          dst.sourcePixels = static_cast<std::size_t>(header.width) * header.height;
          dst.decodedPixels = static_cast<std::size_t>(dst.width) * dst.height;
        }
      } else if (lowMemoryPreset) {
        dst.rgba = texture.decodeRgbaAtMost(bytes, 128u, dst.width, dst.height);
        if (!dst.rgba.empty()) {
          dst.sourcePixels = static_cast<std::size_t>(header.width) * header.height;
          dst.decodedPixels = static_cast<std::size_t>(dst.width) * dst.height;
        }
      } else {
        dst.rgba = texture.decodeRgba(bytes);
      }
    }
  });
  result.predecodedPropTextures.reserve(uniqueDecodeVtfs.size());
  for (std::size_t i = 0; i < uniqueDecodeVtfs.size(); ++i) {
    if (decodedProps[i].hasPixels()) {
      result.predecodedPropTextures.emplace(uniqueDecodeVtfs[i], std::move(decodedProps[i]));
    }
  }
}
result.elapsedMs = traceNowMs() - start;
return result;
}

}  // namespace tf2::native
