// Entity models: bind-pose upload, bone matrices, meshes, textures and per-frame instances.
//
// One translation unit of the renderer split: the bodies were moved verbatim out
// of native_renderer.cpp, so pass order, thresholds and trace text are unchanged.

#include "native_renderer.h"
#include "renderer_internal.h"
#include "world_material.h"

#include "entity_id_color.h"
#include "entity_model.h"
#include "hud_font.h"
#include "leaf_ambient_table.h"
// task-37/LT-4 / r_lightaverage: the fixed timestep is one demo tick. kTickRate
// is the same 66 Hz tick quantum the capture/playback clock divides by
// (main.cpp:14646-14647); using it keeps the smoothing deterministic and off the
// wall clock.
#include "spectate_target.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace tf2::native {

namespace {
// LAYER B: the resident mesh table's bound, and the one number this task did
// NOT raise. It is a cache bound, not a draw bound: capacity 96 means "at most
// 96 models resident at once", which is why the policy at the bound is
// eviction-and-refusal rather than "grow the constant". The ledger that
// publishes it is "budget: meshTable" in main.cpp.
constexpr std::size_t kEntityModelMeshCapacity = 224;
}  // namespace

std::size_t Renderer::entityModelMeshCapacity() const { return kEntityModelMeshCapacity; }

bool Renderer::uploadBindPoseModel(const std::vector<ModelDrawVertex>& vertices) {
  modelVertexBuffer_.Reset(); modelVertexCount_ = 0; modelGpuStatus_ = ModelGpuStatus::NotLoaded;
  if (vertices.empty() || vertices.size() > (std::numeric_limits<UINT>::max)()) { lastError_ = E_INVALIDARG; return false; }
  std::vector<ModelGpuVertex> gpu;
  gpu.reserve(vertices.size());
  std::array<float, 3> minimum = vertices.front().position, maximum = vertices.front().position;
  for (const auto& v : vertices) for (std::size_t axis = 0; axis < 3; ++axis) {
    minimum[axis] = (std::min)(minimum[axis], v.position[axis]);
    maximum[axis] = (std::max)(maximum[axis], v.position[axis]);
  }
  const float extent = (std::max)({maximum[0] - minimum[0], maximum[1] - minimum[1], maximum[2] - minimum[2], 1e-4f});
  const float scale = 1.2f / extent;
  const std::array<float, 3> center = {(minimum[0] + maximum[0]) * 0.5f, (minimum[1] + maximum[1]) * 0.5f, (minimum[2] + maximum[2]) * 0.5f};
  for (const auto& v : vertices) {
    ModelGpuVertex output{};
    output.x = (v.position[0]-center[0])*scale; output.y = (v.position[1]-center[1])*scale;
    output.z = (v.position[2]-center[2])*scale; output.r = 0.72f; output.g = 0.72f;
    output.b = 0.76f; output.a = 1.0f; output.u = v.texcoord[0]; output.v = v.texcoord[1];
    output.nx = v.normal[0]; output.ny = v.normal[1]; output.nz = v.normal[2];
    output.weights[0] = v.weights[0]; output.weights[1] = v.weights[1]; output.weights[2] = v.weights[2];
    output.boneIndices[0] = v.boneIndices[0]; output.boneIndices[1] = v.boneIndices[1];
    output.boneIndices[2] = v.boneIndices[2]; output.boneCount = v.boneCount;
    gpu.push_back(output);
  }
  D3D11_BUFFER_DESC desc{}; desc.ByteWidth = static_cast<UINT>(gpu.size() * sizeof(ModelGpuVertex)); desc.Usage = D3D11_USAGE_DEFAULT; desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
  D3D11_SUBRESOURCE_DATA initial{}; initial.pSysMem = gpu.data();
  if (FAILED(device_->CreateBuffer(&desc, &initial, modelVertexBuffer_.GetAddressOf()))) { lastError_ = E_FAIL; return false; }
  modelVertexCount_ = static_cast<UINT>(gpu.size());
  modelGpuStatus_ = ModelGpuStatus::BindPoseOnly;
  return true;
}

bool Renderer::uploadBoneMatrices(const std::vector<std::array<float, 16>>& boneMatrices, bool enableSkinning) {
  if (!device_ || !context_ || !modelSkinningConstants_) { lastError_ = E_FAIL; return false; }
  constexpr std::size_t maxBones = 128;
  if (boneMatrices.empty() || boneMatrices.size() > maxBones) { lastError_ = E_INVALIDARG; return false; }
  for (const auto& matrix : boneMatrices) {
    for (const float element : matrix) {
      if (!std::isfinite(element)) { lastError_ = E_INVALIDARG; return false; }
    }
  }
  const std::size_t boneCount = boneMatrices.size();
  struct SkinningConstants {
    float bones[128][16];
    std::uint32_t boneCount;
    std::uint32_t skinEnabled;
    std::uint32_t padding[2];
  };
  SkinningConstants constants{};
  for (std::size_t i = 0; i < boneCount; ++i) {
    for (std::size_t j = 0; j < 16; ++j) {
      constants.bones[i][j] = boneMatrices[i][j];
    }
  }
  constants.boneCount = static_cast<std::uint32_t>(boneCount);
  constants.skinEnabled = enableSkinning ? 1u : 0u;
  constants.padding[0] = 0u;
  constants.padding[1] = 0u;
  context_->UpdateSubresource(modelSkinningConstants_.Get(), 0, nullptr, &constants, 0, 0);
  modelGpuStatus_ = enableSkinning ? ModelGpuStatus::SkinningReady : ModelGpuStatus::BindPoseOnly;
  return true;
}

bool Renderer::createTarget(UINT width, UINT height) {
  if (!swapChain_) return false;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> backBuffer;
  if (FAILED(swapChain_->GetBuffer(0, IID_PPV_ARGS(backBuffer.GetAddressOf())))) return false;
  D3D11_TEXTURE2D_DESC depthDescription{};
  depthDescription.Width = width;
  depthDescription.Height = height;
  depthDescription.MipLevels = 1;
  depthDescription.ArraySize = 1;
  depthDescription.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
  depthDescription.SampleDesc.Count = 1;
  depthDescription.Usage = D3D11_USAGE_DEFAULT;
  depthDescription.BindFlags = D3D11_BIND_DEPTH_STENCIL;
  UINT desiredSamples = 1;
  if (settings_.antiAliasingQuality >= 8) desiredSamples = 8;
  else if (settings_.antiAliasingQuality >= 4) desiredSamples = 4;
  else if (settings_.antiAliasingQuality >= 2) desiredSamples = 2;
  if (desiredSamples > 1) {
    D3D11_TEXTURE2D_DESC sceneDescription{};
    backBuffer->GetDesc(&sceneDescription);
    UINT selectedSamples = 1;
    for (const UINT candidate : {8u, 4u, 2u}) {
      if (candidate > desiredSamples) continue;
      UINT colourQuality = 0, depthQuality = 0;
      if (SUCCEEDED(device_->CheckMultisampleQualityLevels(sceneDescription.Format, candidate, &colourQuality))
          && SUCCEEDED(device_->CheckMultisampleQualityLevels(depthDescription.Format, candidate, &depthQuality))
          && colourQuality > 0 && depthQuality > 0) {
        selectedSamples = candidate;
        break;
      }
    }
    if (selectedSamples > 1) {
      sceneDescription.SampleDesc = {selectedSamples, 0};
      sceneDescription.MiscFlags = 0;
      sceneDescription.BindFlags = D3D11_BIND_RENDER_TARGET;
      if (FAILED(device_->CreateTexture2D(&sceneDescription, nullptr, multisampleScene_.GetAddressOf()))
          || FAILED(device_->CreateRenderTargetView(multisampleScene_.Get(), nullptr, target_.GetAddressOf()))
          || FAILED(device_->CreateRenderTargetView(backBuffer.Get(), nullptr, resolvedTarget_.GetAddressOf()))) {
        releaseTarget();
        return false;
      }
      resolveDestination_ = backBuffer;
      resolveFormat_ = sceneDescription.Format;
      depthDescription.SampleDesc = sceneDescription.SampleDesc;
    }
  }
  if (!target_ && FAILED(device_->CreateRenderTargetView(backBuffer.Get(), nullptr, target_.GetAddressOf()))) return false;
  if (FAILED(device_->CreateTexture2D(&depthDescription, nullptr, depthTexture_.GetAddressOf()))) return false;
  if (FAILED(device_->CreateDepthStencilView(depthTexture_.Get(), nullptr, depthStencilView_.GetAddressOf()))) return false;
  if (depthDescription.SampleDesc.Count == 1) {
    D3D11_TEXTURE2D_DESC copyDesc = depthDescription;
    copyDesc.Format = DXGI_FORMAT_R24G8_TYPELESS;
    copyDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (SUCCEEDED(device_->CreateTexture2D(&copyDesc, nullptr, depthCopyTexture_.GetAddressOf()))) {
      D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
      srvDesc.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
      srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
      srvDesc.Texture2D.MipLevels = 1;
      device_->CreateShaderResourceView(depthCopyTexture_.Get(), &srvDesc, depthCopySrv_.GetAddressOf());
    }
  }
  width_ = width;
  height_ = height;
  lastError_ = S_OK;
  return true;
}

void Renderer::releaseTarget() {
  depthCopySrv_.Reset();
  depthCopyTexture_.Reset();
  depthStencilView_.Reset();
  depthTexture_.Reset();
  target_.Reset();
  resolvedTarget_.Reset();
  multisampleScene_.Reset();
  resolveDestination_.Reset();
  resolveFormat_ = DXGI_FORMAT_UNKNOWN;
}

void Renderer::setEntityMarkers(const std::vector<EntityMarker>& markers) {
  entityMarkerVertexCount_ = 0;
  if (!device_ || !worldBoundsValid_ || markers.empty()) return;
  constexpr std::size_t maxMarkers = 256;
  static thread_local std::vector<WorldVertex> vertices;
  vertices.clear();
  if (vertices.capacity() < std::min(markers.size(), maxMarkers) * 6u) {
    vertices.reserve(std::min(markers.size(), maxMarkers) * 6u);
  }
  const auto normalize = [this](float x, float y, float z) {
    return DirectX::XMFLOAT3((x - worldCenterX_) * worldHorizontalScale_,
      (y - worldCenterY_) * worldHorizontalScale_,
      (z - worldMinZ_) * worldHorizontalScale_ + 0.1f);
  };
  for (std::size_t i = 0; i < markers.size() && i < maxMarkers; ++i) {
    const auto& marker = markers[i];
    if (!std::isfinite(marker.position[0]) || !std::isfinite(marker.position[1]) || !std::isfinite(marker.position[2])) continue;
    const auto center = normalize(marker.position[0], marker.position[1], marker.position[2]);
    constexpr float extent = 12.0f;
    const auto x = normalize(marker.position[0] + extent, marker.position[1], marker.position[2]);
    const auto y = normalize(marker.position[0], marker.position[1] + extent, marker.position[2]);
    const auto z = normalize(marker.position[0], marker.position[1], marker.position[2] + extent);
    const auto vertex = [&](const DirectX::XMFLOAT3& p) {
      return WorldVertex{p.x, p.y, p.z, marker.color[0], marker.color[1], marker.color[2], marker.color[3], 0.0f, 0.0f, 0.0f, 1.0f, 0.0f};
    };
    vertices.push_back(vertex(center)); vertices.push_back(vertex(x));
    vertices.push_back(vertex(center)); vertices.push_back(vertex(y));
    vertices.push_back(vertex(center)); vertices.push_back(vertex(z));
  }
  if (vertices.empty()) return;
  if (!entityMarkerVertexBuffer_ || entityMarkerVertexCapacity_ < vertices.size()) {
    D3D11_BUFFER_DESC description{};
    const std::size_t grown = std::max<std::size_t>({vertices.size(), std::size_t{64}, entityMarkerVertexCapacity_ + entityMarkerVertexCapacity_ / 2});
    description.ByteWidth = static_cast<UINT>(grown * sizeof(WorldVertex));
    description.Usage = D3D11_USAGE_DYNAMIC;
    description.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    description.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    Microsoft::WRL::ComPtr<ID3D11Buffer> replacement;
    if (FAILED(device_->CreateBuffer(&description, nullptr, replacement.GetAddressOf()))) return;
    entityMarkerVertexBuffer_ = std::move(replacement);
    entityMarkerVertexCapacity_ = grown;
  }
  D3D11_MAPPED_SUBRESOURCE mapped{};
  if (!entityMarkerVertexBuffer_ || FAILED(context_->Map(entityMarkerVertexBuffer_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)) || !mapped.pData) return;
  std::memcpy(mapped.pData, vertices.data(), vertices.size() * sizeof(WorldVertex));
  context_->Unmap(entityMarkerVertexBuffer_.Get(), 0);
  entityMarkerVertexCount_ = static_cast<UINT>(vertices.size());
}

std::string Renderer::evictableEntityModelMeshKey(EntityMeshPriority incoming, bool cosmeticPool) const {
  // Which resident to give up, or empty when every eligible one outranks the
  // newcomer or was touched on the most recent instance update. The order is a
  // policy, not a preference:
  //   1. never a mesh that outranks the newcomer (`rank < incoming`);
  //   2. never a mesh the most recent instance update actually drew;
  //   3. among the rest: lowest priority first, then least recently drawn, then
  //      the key itself, so the choice is deterministic across two processes.
  //
  // T85 P0 outline triage + task-12: the floor is `incoming` (not a fixed
  // WorldProp bar), so a held weapon can spend a stale unheld precache weapon
  // instead of returning E_OUTOFMEMORY, while cosmetics live in their own
  // bounded pool (`cosmeticPool`) and never crowd players/held-weapons.
  std::string bestKey;
  int bestRank = -1;
  std::uint64_t bestTouch = 0;
  for (const auto& entry : entityModelMeshes_) {
    const auto& mesh = entry.second;
    if (mesh.pinned || mesh.mapStaticProp || mesh.cosmetic != cosmeticPool) continue;
    const int rank = static_cast<int>(mesh.priority);
    if (rank < static_cast<int>(incoming)) continue;
    // entityModelMeshFrame_ == 0 means no instance update has run yet (the
    // one-time upload pass), so nothing is live and everything is evictable.
    if (entityModelMeshFrame_ != 0 && mesh.lastTouchedFrame >= entityModelMeshFrame_) continue;
    const bool better = bestKey.empty()
      || rank > bestRank
      || (rank == bestRank && mesh.lastTouchedFrame < bestTouch)
      || (rank == bestRank && mesh.lastTouchedFrame == bestTouch && entry.first < bestKey);
    if (better) { bestKey = entry.first; bestRank = rank; bestTouch = mesh.lastTouchedFrame; }
  }
  return bestKey;
}

bool Renderer::uploadEntityModelMesh(const std::string& cacheKey, const std::vector<ModelDrawVertex>& vertices,
    const std::vector<ModelMeshMaterialRun>& runs, EntityMeshPriority priority, bool mapStaticProp,
    bool cosmetic) {
  FrameScopedTimer uploadScope(frameTimingEnabled_, frameTimingFreq_, frameTimingStats_.uploadEntityMeshMs);
  if (!device_ || cacheKey.empty() || vertices.size() < 3) { lastError_ = E_INVALIDARG; return false; }
  // A previous call's cache refusal is not this call's reading; clear it so a
  // successful upload never leaves a stale reason behind.
  lastRefusal_ = S_OK;
  // T85 P0: THE TABLE IS A BUDGETED CACHE, NOT A WALL.
  //
  // 96 is kept (2026-10-22 added it for the world pass's 64 models plus the
  // outline's nine class models, which share this table). What changed is what
  // happens at the bound: until now a full table refused an unknown key with
  // E_OUTOFMEMORY and never tried again, and the three held-weapon world models
  // this task exists for (c_flamethrower, c_sapper_xmas, c_shogun_warhorn) were
  // refused exactly there while 96 slots were held by models that outrank
  // nobody: first-person rigs, gibs and world props. A refusal with no policy is
  // the worst failure shape available here -- the draw list submits the key, the
  // counter counts it, and the frame is empty.
  //
  // So a full table now makes room: the least useful resident is evicted for a
  // more important newcomer (evictableEntityModelMeshKey), and only a newcomer that
  // outranks nothing resident is refused -- with a counter and a reason. Both
  // outcomes are published in "budget: meshTable" (main.cpp).
  if (mapStaticProp) cosmetic = false;
  const auto existing = entityModelMeshes_.find(cacheKey);
  const bool wasResident = existing != entityModelMeshes_.end();
  if (wasResident && existing->second.mapStaticProp != mapStaticProp) {
    lastError_ = E_INVALIDARG;
    return false;
  }
  if (!wasResident && mapStaticProp && mapStaticPropMeshCount() >= mapStaticPropMeshCapacityLimit) {
    lastRefusal_ = E_OUTOFMEMORY;
    return false;
  }
  // T57 measured this line cutting every one of the nine player models at 12000
  // vertices (603..20724 LOD0 indices lost per class). The cap was a budget for
  // some model that was never named, applied to a list whose length the model
  // itself already determined. There is no cap now: the buffer is exactly the
  // de-indexed LOD0 list. If a cap is ever re-introduced the vertices it drops
  // are COUNTED here, so the loss is a published reading instead of a silent cut.
  const auto count = vertices.size() - (vertices.size() % 3);
  if (count < 3) { lastError_ = E_INVALIDARG; return false; }
  if (count != vertices.size()) ++entityModelMeshTruncatedCount_;
  std::vector<EntityModelGpuVertex> local(count);
  for (std::size_t i = 0; i < count; ++i) {
    const auto& source = vertices[i];
    local[i] = EntityModelGpuVertex{
      source.position[0], source.position[1], source.position[2],
      source.normal[0], source.normal[1], source.normal[2],
      source.texcoord[0], source.texcoord[1],
      source.weights[0], source.weights[1], source.weights[2],
      source.boneIndices[0], source.boneIndices[1], source.boneIndices[2], source.boneCount};
  }
  // EntityModelGpuVertex carries the position as three scalars (x, y, z), not an
  // array: the first attempt indexed a member called position and did not compile.
  float boundsMin[3] = {local[0].x, local[0].y, local[0].z};
  float boundsMax[3] = {boundsMin[0], boundsMin[1], boundsMin[2]};
  for (const auto& vertex : local) {
    const float position[3] = {vertex.x, vertex.y, vertex.z};
    for (int axis = 0; axis < 3; ++axis) {
      boundsMin[axis] = std::min(boundsMin[axis], position[axis]);
      boundsMax[axis] = std::max(boundsMax[axis], position[axis]);
    }
  }
  // Validate the material runs against the buffer they describe BEFORE anything
  // is created. A run that runs past the end would draw another model's vertices,
  // and a gap would leave a hole in the mesh; both are silent on screen.
  std::vector<ModelMeshMaterialRun> validatedRuns;
  if (runs.empty()) {
    validatedRuns.push_back(ModelMeshMaterialRun{0u, static_cast<std::uint32_t>(count), 0u});
  } else {
    std::uint32_t expected = 0;
    for (const auto& run : runs) {
      if (run.vertexCount == 0 || run.vertexStart != expected
          || static_cast<std::size_t>(run.vertexStart) + run.vertexCount > count) {
        lastError_ = E_INVALIDARG;
        return false;
      }
      expected += run.vertexCount;
      validatedRuns.push_back(run);
    }
    if (expected != count) { lastError_ = E_INVALIDARG; return false; }
  }
  // N17 item 1: the slab's own numbers. Skipping range 97 removes it, which names
  // the run that draws it (models/player/scout.mdl, material slot 0, window
  // [0, 8490)) but says nothing about why those triangles look like a plank. Two
  // candidates can be told apart here, from the CPU copy the buffer was built from:
  // long triangles (a vertex dragged by its pose -- bind pose showed the shape
  // changes with the pose) and texture coordinates spanning the atlas (one triangle
  // smearing a whole sheet across the picture). Measured per material run;
  // TF2_NATIVE_UV_DUMP holds a substring of the cache key to report, so a normal
  // run prints nothing and cannot change a frame.
  static const char* const slabInspectEnv = std::getenv("TF2_NATIVE_UV_DUMP");
  if (slabInspectEnv != nullptr && !cacheKey.empty() && cacheKey.find(slabInspectEnv) != std::string::npos) {
    for (const auto& run : validatedRuns) {
      const auto squaredDistance = [](const EntityModelGpuVertex& p, const EntityModelGpuVertex& q) {
        const double dx = static_cast<double>(p.x) - q.x;
        const double dy = static_cast<double>(p.y) - q.y;
        const double dz = static_cast<double>(p.z) - q.z;
        return dx * dx + dy * dy + dz * dz;
      };
      double maxEdge = 0.0;
      double maxUvArea = 0.0;
      double farU = 0.0;
      double farV = 0.0;
      double worstU[6] = {0.0, 0.0, 0.0, 0.0, 0.0, 0.0};
      std::size_t triangles = 0;
      std::size_t longEdges = 0;
      std::size_t wideUv = 0;
      std::size_t nonFinite = 0;
      for (std::uint32_t t = 0; t + 2 < run.vertexCount; t += 3) {
        const auto& a = local[run.vertexStart + t];
        const auto& b = local[run.vertexStart + t + 1];
        const auto& c = local[run.vertexStart + t + 2];
        ++triangles;
        if (!std::isfinite(a.u) || !std::isfinite(a.v) || !std::isfinite(b.u) || !std::isfinite(b.v)
            || !std::isfinite(c.u) || !std::isfinite(c.v)) ++nonFinite;
        for (const auto* p : {&a, &b, &c}) {
          farU = std::max(farU, std::fabs(static_cast<double>(p->u)));
          farV = std::max(farV, std::fabs(static_cast<double>(p->v)));
        }
        const double edge = std::sqrt(std::max({squaredDistance(a, b), squaredDistance(b, c), squaredDistance(c, a)}));
        if (std::isfinite(edge)) {
          maxEdge = std::max(maxEdge, edge);
          if (edge > 8.0) ++longEdges;
        }
        const double uvArea = 0.5 * std::fabs((static_cast<double>(b.u) - a.u) * (static_cast<double>(c.v) - a.v)
          - (static_cast<double>(c.u) - a.u) * (static_cast<double>(b.v) - a.v));
        if (std::isfinite(uvArea)) {
          if (uvArea > maxUvArea) {
            maxUvArea = uvArea;
            worstU[0] = a.u; worstU[1] = a.v; worstU[2] = b.u; worstU[3] = b.v; worstU[4] = c.u; worstU[5] = c.v;
          }
          if (uvArea > 0.02) ++wideUv;
        }
      }
      std::printf("uv: key=%s slot=%u verts=%u tris=%zu maxEdge=%.2f longEdges=%zu maxUvArea=%.4f wideUv=%zu nanUv=%zu maxU=%.2f maxV=%.2f worstUv=(%.3f,%.3f)(%.3f,%.3f)(%.3f,%.3f)\n",
        cacheKey.c_str(), run.materialSlot, run.vertexCount, triangles, maxEdge, longEdges,
        maxUvArea, wideUv, nonFinite, farU, farV,
        worstU[0], worstU[1], worstU[2], worstU[3], worstU[4], worstU[5]);
    }
  }
  Microsoft::WRL::ComPtr<ID3D11Buffer> indexBuffer;
  if (mapStaticProp && settings_.preset == QualityPreset::LowMemory) {
    // The key covers every shader input, so normal/UV seams and bone data
    // stay distinct. Views point into local until the lookup has been freed.
    static_assert(sizeof(EntityModelGpuVertex) == 11 * sizeof(float) + 4);
    std::vector<EntityModelGpuVertex> verticesByIndex;
    std::vector<std::uint32_t> indices;
    indices.reserve(count);
    {
      std::unordered_map<std::string_view, std::uint32_t> indexByVertex;
      for (const auto& vertex : local) {
        const std::string_view key(reinterpret_cast<const char*>(&vertex), sizeof(vertex));
        const auto [entry, added] = indexByVertex.try_emplace(
            key, static_cast<std::uint32_t>(verticesByIndex.size()));
        if (added) verticesByIndex.push_back(vertex);
        indices.push_back(entry->second);
      }
    }
    const auto indexBytes = indices.size() * sizeof(indices.front());
    const auto compactBytes = verticesByIndex.size() * sizeof(EntityModelGpuVertex) + indexBytes;
    if (compactBytes < count * sizeof(EntityModelGpuVertex)) {
      D3D11_BUFFER_DESC indexDescription{};
      indexDescription.ByteWidth = static_cast<UINT>(indexBytes);
      indexDescription.Usage = D3D11_USAGE_IMMUTABLE;
      indexDescription.BindFlags = D3D11_BIND_INDEX_BUFFER;
      D3D11_SUBRESOURCE_DATA indexData{};
      indexData.pSysMem = indices.data();
      if (SUCCEEDED(device_->CreateBuffer(&indexDescription, &indexData, indexBuffer.GetAddressOf()))) {
        local.swap(verticesByIndex);
        static const bool traceMemory = std::getenv("TF2_NATIVE_MEMORY_TRACE") != nullptr;
        if (traceMemory) {
          std::printf("static-mesh: originalVertices=%zu uniqueVertices=%zu originalBytes=%zu indexedBytes=%zu\n",
            count, local.size(), count * sizeof(EntityModelGpuVertex), compactBytes);
        }
      }
    }
  }
  D3D11_BUFFER_DESC description{};
  description.ByteWidth = static_cast<UINT>(local.size() * sizeof(EntityModelGpuVertex));
  description.Usage = D3D11_USAGE_IMMUTABLE;
  description.BindFlags = D3D11_BIND_VERTEX_BUFFER;
  D3D11_SUBRESOURCE_DATA data{};
  data.pSysMem = local.data();
  Microsoft::WRL::ComPtr<ID3D11Buffer> buffer;
  // Review minor 2: the real HRESULT, not a generic E_FAIL -- the trace's
  // lastError is the only evidence a refusal is D3D memory pressure rather than
  // a policy decision, and it must stay the code D3D actually returned.
  const HRESULT createResult = device_->CreateBuffer(&description, &data, buffer.GetAddressOf());
  if (FAILED(createResult)) {
    lastError_ = createResult;
    return false;
  }
  EntityModelMesh mesh;
  mesh.vertexBuffer = std::move(buffer);
  mesh.indexBuffer = std::move(indexBuffer);
  mesh.cpuPositions.reserve(local.size() * 3);
  for (const auto& vertex : local) {
    mesh.cpuPositions.push_back(vertex.x);
    mesh.cpuPositions.push_back(vertex.y);
    mesh.cpuPositions.push_back(vertex.z);
  }
  mesh.vertexCount = static_cast<UINT>(count);
  mesh.runs = std::move(validatedRuns);
  for (int axis = 0; axis < 3; ++axis) {
    mesh.boundsMin[axis] = boundsMin[axis];
    mesh.boundsMax[axis] = boundsMax[axis];
  }
  // T85 P0 review B5: the newcomer's buffer exists before any victim is chosen.
  // Choosing first would let a build failure above (invalid runs, CreateBuffer)
  // spend a resident and still fail, turning a D3D error into a hole in the
  // frame. Here a failed build leaves the table exactly as it was.
  EntityMeshPriority residentPriority = priority;
  bool residentCosmetic = cosmetic;
  const auto evictOne = [&](const std::string& victimKey) {
    entityModelMeshes_.erase(victimKey);
    // The evicted mesh owned the vertex buffer the draw ranges point at, so BOTH
    // range sets are cleared in the SAME step: a range holding a released buffer
    // is a use-after-free, not a short frame. Entity ranges are rebuilt by the
    // next setEntityModelInstances; overlay ranges by the next overlay submit.
    // (A pinned overlay mesh can never be the victim; this clear is the belt to
    // that brace, not the braces.)
    entityModelDrawRanges_.clear();
    overlayDrawRanges_.clear();
    entityModelTexturedRangeCount_ = 0;
    entityModelTexturedInstanceCount_ = 0;
    // B4: the caller owns the path->key tables; hand it the victim so it can
    // unpublish and re-supply instead of leaving a dead key behind.
    entityModelMeshEvictedKeys_.push_back(victimKey);
    ++entityModelMeshEvictions_;
  };
  if (wasResident) {
    // Re-uploading a key drops the textures already attached to it, so this is a
    // reading and not a no-op: a bounded cache that rotates the attach's keys
    // would unpaint guns. The attach's own rule is "once per key"; the counter
    // proves it is still true after eviction exists.
    ++entityModelMeshReuploads_;
    // Never demote an existing key: the world pass and the attach can both ask
    // for the same model with different labels, and the higher label must win.
    if (static_cast<int>(existing->second.priority) < static_cast<int>(priority)) {
      residentPriority = existing->second.priority;
    }
    if (!existing->second.cosmetic) {
      residentCosmetic = false;
    } else if (!cosmetic && !mapStaticProp && entityModelMeshCount() >= kEntityModelMeshCapacity) {
      const std::string victimKey = evictableEntityModelMeshKey(residentPriority, false);
      if (victimKey.empty()) {
        lastRefusal_ = E_OUTOFMEMORY;
        ++entityModelMeshCapacityRefusals_;
        return false;
      }
      evictOne(victimKey);
    }
  } else if (!mapStaticProp && cosmetic && cosmeticMeshCount() >= cosmeticMeshCapacityLimit) {
    const std::string victimKey = evictableEntityModelMeshKey(residentPriority, true);
    if (victimKey.empty()) {
      lastRefusal_ = E_OUTOFMEMORY;
      return false;
    }
    entityModelMeshes_.erase(victimKey);
    entityModelDrawRanges_.clear();
    overlayDrawRanges_.clear();
    entityModelTexturedRangeCount_ = 0;
    entityModelTexturedInstanceCount_ = 0;
    entityModelMeshEvictedKeys_.push_back(victimKey);
  } else if (!mapStaticProp && !cosmetic && entityModelMeshCount() >= kEntityModelMeshCapacity) {
    const std::string victimKey = evictableEntityModelMeshKey(priority, false);
    if (victimKey.empty()) {
      // Every resident outranks this newcomer or was drawn by the last instance
      // update. Refuse, with the reason on the record.
      lastRefusal_ = E_OUTOFMEMORY;
      ++entityModelMeshCapacityRefusals_;
      return false;
    }
    evictOne(victimKey);
  }
  EntityModelMesh& resident = entityModelMeshes_[cacheKey];
  resident = std::move(mesh);
  resident.priority = residentPriority;
  resident.pinned = residentPriority == EntityMeshPriority::Overlay;
  resident.mapStaticProp = mapStaticProp;
  resident.cosmetic = residentCosmetic;
  resident.lastTouchedFrame = entityModelMeshFrame_;
  entityModelDrawRanges_.clear();
  entityModelVertexCount_ = 0;
  entityModelInstanceCount_ = 0;
  entityModelInstanceSlotCount_ = 0;
  entityModelTexturedRangeCount_ = 0;
  entityModelTexturedInstanceCount_ = 0;
  return true;
}

bool Renderer::uploadEntityModelTexture(const std::string& cacheKey, std::uint32_t materialSlot,
    std::uint32_t skinFamily, const std::vector<std::uint8_t>& rgba, UINT width, UINT height,
    std::uint32_t materialFlags, const std::vector<std::uint8_t>& secondRgba,
    UINT secondWidth, UINT secondHeight, const VmtMaterialProxy& proxy,
    Texture2D* sharedBase, Texture2D* sharedSecond,
    const VtfCompressedImage* compressedBase,
    const VtfCompressedImage* compressedSecond) {
  FrameScopedTimer uploadScope(frameTimingEnabled_, frameTimingFreq_, frameTimingStats_.uploadEntityTextureMs);
  const bool reuseBase = sharedBase && sharedBase->view();
  const bool reuseSecond = sharedSecond && sharedSecond->view();
  const bool hasCompressedBase = compressedBase && !compressedBase->empty();
  const bool hasCompressedSecond = compressedSecond && !compressedSecond->empty();
  if (!device_ || cacheKey.empty()
      || (!reuseBase && !hasCompressedBase && (rgba.empty() || width == 0 || height == 0))) {
    lastError_ = E_INVALIDARG;
    return false;
  }
  const auto mesh = entityModelMeshes_.find(cacheKey);
  if (mesh == entityModelMeshes_.end()) { lastError_ = E_INVALIDARG; return false; }
  const auto createTexture = [&](Texture2D& texture, const std::vector<std::uint8_t>& pixels,
      UINT width, UINT height, const VtfCompressedImage* compressed, std::string& error) {
    if (compressed && !compressed->empty()) {
      const auto format = static_cast<DXGI_FORMAT>(compressed->dxgiFormat);
      if (texture.createCompressedMipped(device_.Get(), compressed->data, compressed->mips,
            compressed->width, compressed->height, format, &error, 64ull * 1024ull * 1024ull)) {
        return true;
      }
      if (pixels.empty() || width == 0 || height == 0) return false;
    }
    if (settings_.daModelLighting) {
      return texture.createMipped(device_.Get(), context_.Get(), pixels, width, height, &error,
        64ull * 1024ull * 1024ull, 2048);
    }
    constexpr UINT lowMemoryTextureExtent = 128;
    const UINT longestSide = (std::max)(width, height);
    if (settings_.preset != QualityPreset::LowMemory || longestSide <= lowMemoryTextureExtent) {
      return texture.create(device_.Get(), pixels, width, height, &error);
    }
    const auto scaledExtent = [longestSide](UINT extent) {
      return (std::max)(1u, static_cast<UINT>(
          static_cast<std::uint64_t>(extent) * lowMemoryTextureExtent / longestSide));
    };
    const UINT scaledWidth = scaledExtent(width);
    const UINT scaledHeight = scaledExtent(height);
    std::vector<std::uint8_t> scaled;
    if (!resampleRgba(pixels, width, height, scaledWidth, scaledHeight, scaled)) {
      error = "low-memory model texture resize failed";
      return false;
    }
    return texture.create(device_.Get(), scaled, scaledWidth, scaledHeight, &error);
  };
  Texture2D texture;
  std::string error;
  if (reuseBase) {
    texture = *sharedBase;
  } else if (!createTexture(texture, rgba, width, height, compressedBase, error)) {
    if (!error.empty()) OutputDebugStringA(("Entity model texture upload failed: " + error + "\n").c_str());
    lastError_ = E_INVALIDARG;
    return false;
  }
  const auto key = EntityModelMesh::textureKey(materialSlot, skinFamily);
  Texture2D secondTexture;
  if (reuseSecond || hasCompressedSecond || !secondRgba.empty()) {
    if (reuseSecond) {
      secondTexture = *sharedSecond;
    } else if (!createTexture(secondTexture, secondRgba, secondWidth, secondHeight, compressedSecond, error)) {
      lastError_ = E_INVALIDARG;
      return false;
    }
    materialFlags |= 128u;
  } else {
    materialFlags &= ~128u;
  }
  const bool existed = mesh->second.textures.find(key) != mesh->second.textures.end();
  if (sharedBase) *sharedBase = texture;
  if (sharedSecond && secondTexture.view()) *sharedSecond = secondTexture;
  mesh->second.textures[key] = std::move(texture);
  mesh->second.materialFlags[key] = materialFlags;
  mesh->second.materialProxies[key] = proxy;
  if (secondTexture.view()) mesh->second.secondTextures[key] = std::move(secondTexture);
  else mesh->second.secondTextures.erase(key);
  if (!existed) ++entityModelTextureCount_;
  return true;
}

// T105/task-37 Half B: arm the per-instance trace for exactly one frame.
//
// The caller arms this on the same iteration that requests the capture, so the
// lines describe the frame that gets written rather than whichever frame
// happened to be drawn first. Two counters travel with the frame so "the gate
// admitted nothing" cannot be mistaken for "the gate admitted twelve and the
// cap swallowed them": printed counts the instances that reached the report,
// skipped counts the ones the entity filter or the 16-line cap turned away.
void Renderer::armModelLightingTrace(std::int64_t tick,
  const std::unordered_set<std::uint16_t>& entities) {
  modelLightingTraceTick_ = tick;
  modelLightingTraceEntities_ = entities;
  modelLightingTraceLines_.clear();
  leafAmbientTracePrinted_ = 0;
  leafAmbientTraceSkipped_ = 0;
  leafAmbientTraceTick_ = tick;
}

void Renderer::setEntityModelInstances(const std::vector<EntityModelDrawInstance>& instances) {
  FrameScopedTimer uploadScope(frameTimingEnabled_, frameTimingFreq_, frameTimingStats_.uploadEntityInstanceMs);
  entityModelVertexCount_ = 0;
  entityModelInstanceCount_ = 0;
  mapStaticPropInstanceCount_ = 0;
  mapStaticPropInstanceRejected_ = 0;
  // D-21 Step 28: per-update, like every other counter here. The prop-id pass is
  // the only writer; every other view leaves both at 0.
  worldPropIdInstanceCount_ = 0;
  worldPropIdInstanceOverflow_ = 0;
  entityModelInstanceSlotCount_ = 0;
  entityModelSkinnedInstanceCount_ = 0;
  entityModelTexturedRangeCount_ = 0;
  entityModelTexturedInstanceCount_ = 0;
  entityModelUntexturedRangeCount_ = 0;
  entityModelFirstUntexturedRange_.clear();
  entityModelDrawRanges_.clear();
  // T105/task-37 Half B: the leaf account is per instance update, like every
  // other counter above. Not zeroing them here would make the capture line
  // report every frame's instances added together, which is not a frame reading.
  leafAmbientWithCube_ = 0;
  leafAmbientNoCubeInLeaf_ = 0;
  leafAmbientOutsideLeaf_ = 0;
  leafAmbientNoLump_ = 0;
  leafAmbientNotAsked_ = 0;
  leafAmbientWithCubeEmpty_ = 0;
  leafAmbientSlotCount_ = 0;
  modelWorldLightCount_ = 0;
  // The identity is also reset here, and `checked` is decided by the ARM, not
  // by whether the walk below got far enough to sum: an early return (no
  // device, no instances) must read as a true 0 == 0 identity for an armed
  // update, and as "n/a" -- not as a verified zero -- for an unarmed one.
  leafAmbientRequests_ = 0;
  leafAmbientIdentityChecked_ = leafAmbientEffective();
  leafAmbientIdentityOk_ = true;
  // The trace account is per update for the same reason: "the gate admitted no
  // instance" and "the gate admitted 12" must not be the same printed number.
  leafAmbientTracePrinted_ = 0;
  leafAmbientTraceSkipped_ = 0;
  if (!device_ || !context_ || !worldBoundsValid_ || instances.empty() || entityModelMeshes_.empty()) return;
  if (!std::isfinite(worldCenterX_) || !std::isfinite(worldCenterY_) || !std::isfinite(worldMinZ_)
      || !std::isfinite(worldSpanZ_) || !std::isfinite(worldHorizontalScale_)
      || worldSpanZ_ <= 0.0f || worldHorizontalScale_ <= 0.0f) return;
  EntityModelWorldMap world;
  world.centerX = worldCenterX_;
  world.centerY = worldCenterY_;
  world.minZ = worldMinZ_;
  world.horizontalScale = worldHorizontalScale_;
  world.zScale = worldHorizontalScale_;
  constexpr std::size_t maxInstances = entityModelInstanceCapacityLimit;
  // A bucket is one (model, skin family) pair: the same model worn by a red and a
  // blue player shares the vertex buffer but not the paint, so it needs one range
  // per material run per family. Keying only by cacheKey -- as this did before T60
  // -- made the two teams one draw and one texture.
  struct Bucket {
    const EntityModelMesh* mesh = nullptr;
    const std::string* meshCacheKey = nullptr;
    std::uint32_t skinFamily = 0;
    std::uint32_t body = 0;
    bool cloaked = false;
    bool skybox = false;
    std::string key;
    std::vector<EntityModelInstanceGpu> items;
  };
  struct BucketKey {
    const EntityModelMesh* mesh = nullptr;
    std::uint32_t skinFamily = 0;
    std::uint32_t body = 0;
    bool cloaked = false;
    bool skybox = false;
    bool operator==(const BucketKey& other) const {
      return mesh == other.mesh && skinFamily == other.skinFamily && body == other.body
        && cloaked == other.cloaked && skybox == other.skybox;
    }
  };
  struct BucketKeyHash {
    std::size_t operator()(const BucketKey& key) const {
      std::size_t value = std::hash<const EntityModelMesh*>{}(key.mesh);
      value ^= static_cast<std::size_t>(key.skinFamily) + 0x9e3779b9u + (value << 6) + (value >> 2);
      value ^= static_cast<std::size_t>(key.body) + 0x9e3779b9u + (value << 6) + (value >> 2);
      return value ^ static_cast<std::size_t>(key.cloaked) ^ (static_cast<std::size_t>(key.skybox) << 1);
    }
  };
  static thread_local std::vector<Bucket> buckets;
  static thread_local std::unordered_map<BucketKey, std::size_t, BucketKeyHash> bucketOf;
  std::size_t activeBuckets = 0;
  bucketOf.clear();
  if (buckets.capacity() < 128) buckets.reserve(128);
  if (bucketOf.bucket_count() < 256) bucketOf.reserve(256);
  static const bool rangeListDumpArmed = std::getenv("TF2_NATIVE_RANGE_LIST") != nullptr;
  const bool needRangeKey = rangeListDumpArmed || rangeDepthSkipIndex_ >= 0;
  // T105/task-37 Half B: the frame's de-duplicated leaf cube table. Distinct
  // cubes only -- a row of props in one room resolves to one leaf and must cost
  // one slot, not one slot per prop. Filled while the instances are walked and
  // uploaded once, below, so the shader indexes cubes rather than instances.
  auto& leafCubes = entityScratchLeafCubes_;
  leafCubes.clear();
  LeafAmbientDedupe leafDedupe;
  modelWorldLights_.clear();
  std::size_t accepted = 0;
  std::size_t staticAccepted = 0;
  // T85 P0: one frame counter and four refusal counters. Until this change every
  // rejection in the loop below was a bare `continue`: a key with no mesh, a
  // buffer that could not be drawn, a non-finite matrix and an instance past the
  // 96-instance draw capacity all produced the same invisible short frame. A
  // bounded budget is allowed to refuse -- it is not allowed to be silent.
  ++entityModelMeshFrame_;
  entityModelInstanceRejectedMissingMesh_ = 0;
  entityModelInstanceRejectedDeferredNotResident_ = 0;
  entityModelInstanceRejectedBadMesh_ = 0;
  entityModelInstanceRejectedNonFinite_ = 0;
  entityModelInstanceRejectedBudget_ = 0;
  // G-2: only rows uploaded THIS update may vouch for an entity.
  entityModelUploadedRowsHash_.clear();
  // D-21 Step 28: the prop-id image must contain props and nothing else. View 9
  // (entity-id) paints every instance the caller submits with that instance's
  // own colour; this pass narrows the set to mapStaticProp first and then writes
  // its own one-byte id, so a player body cannot be decoded as a prop (and no
  // colour in this frame is ever a coincidence of a player's palette).
  const bool propIdPass = worldPropIdPass_;
  for (std::size_t i = 0; i < instances.size(); ++i) {
    const auto& instance = instances[i];
    if (propIdPass && !instance.mapStaticProp) continue;
    const auto reject = [&](std::size_t& entityCounter) {
      if (instance.mapStaticProp) ++mapStaticPropInstanceRejected_;
      else ++entityCounter;
    };
    if (instance.cacheKey.empty()) { reject(entityModelInstanceRejectedBadMesh_); continue; }
    const auto mesh = entityModelMeshes_.find(instance.cacheKey);
    if (mesh == entityModelMeshes_.end()) {
      // Two different facts, counted apart (lead review, point 2): a model the
      // 64-slot prepare budget deferred is a bounded, published decision, while a
      // key the caller believes in with nothing behind it is the m8 defect. One
      // counter for both made the defect indistinguishable from the budget.
      if (instance.budgetDeferred) { reject(entityModelInstanceRejectedDeferredNotResident_); }
      else { reject(entityModelInstanceRejectedMissingMesh_); }
      continue;
    }
    if (mesh->second.mapStaticProp != instance.mapStaticProp
        || !mesh->second.vertexBuffer || mesh->second.vertexCount < 3
        || (mesh->second.vertexCount % 3) != 0) { reject(entityModelInstanceRejectedBadMesh_); continue; }
    // T108/A1b: which frame do the rows have to carry? A skin matrix is
    // boneModel (Z-up model space) * poseToBone (Y-up bind mesh space), so a
    // skinned vertex already arrives in Z-up model space and the rows must be
    // the pure placement frame. The Y-up -> Z-up permutation belongs to the
    // bind-pose path, where the vertex really is the raw Y-up VVD position;
    // applying it on top of a skin matrix rotates the whole body a second time
    // (T62 compensated for that by locking the root bone at its bind rotation).
    // This is the same predicate the skin upload below uses, computed here
    // because the rows are built first.
    const bool skinned = instance.skinningEnabled
      && instance.boneCount > 0
      && static_cast<std::size_t>(instance.boneOffset) + instance.boneCount <= entityBoneMatrixCount_;
    EntityModelInstanceRows rows;
    // G-2: the permutation decision comes from the shared predicate, never from
    // a literal here, so the pose trace (which calls the same function with the
    // same inputs) cannot measure a frame this branch did not draw.
    if (!buildEntityModelInstanceRows(instance.origin, instance.angles, instance.hasAngles,
          world, rows, entityDrawSkipsPermutation(instance.sourceModelSpace, skinned))) {
      reject(entityModelInstanceRejectedNonFinite_);
      continue;
    }
    // An instance placed by a local matrix rides on another model's bone: the
    // rows just built carry the PARENT's frame to world, so the local goes
    // inside the composition -- C = P * L in this file's row-major "v' = M v"
    // convention. On the outside it would swing the held model around the
    // parent's origin instead of around the hand.
    if (instance.hasLocalMatrix) {
      float local[12];
      bool finite = true;
      for (int k = 0; k < 12; ++k) {
        local[k] = instance.localPositionRows[k];
        if (!std::isfinite(local[k])) finite = false;
      }
      // One non-finite row would poison every vertex of the instance, and a
      // silently vanished weapon is the failure mode this whole path exists to
      // remove; refuse the instance instead and let the caller count it.
      if (!finite) { reject(entityModelInstanceRejectedNonFinite_); continue; }
      EntityModelInstanceRows composed;
      for (int row = 0; row < 3; ++row) {
        for (int column = 0; column < 3; ++column) {
          float sum = 0.0f;
          for (int k = 0; k < 3; ++k) sum += rows.positionRows[row * 4 + k] * local[k * 4 + column];
          composed.positionRows[row * 4 + column] = sum;
          float normal = 0.0f;
          for (int k = 0; k < 3; ++k) normal += rows.normalRows[row * 3 + k] * local[k * 4 + column];
          composed.normalRows[row * 3 + column] = normal;
        }
        float translation = rows.positionRows[row * 4 + 3];
        for (int k = 0; k < 3; ++k) translation += rows.positionRows[row * 4 + k] * local[k * 4 + 3];
        composed.positionRows[row * 4 + 3] = translation;
      }
      rows = composed;
    }
    // The draw capacity is layer D's twin in this file: at most maxInstances
    // entity instances reach one update. Past it the instance is REFUSED and
    // counted; it is not silently skipped.
    if ((instance.mapStaticProp && staticAccepted >= mapStaticPropInstanceCapacityLimit)
        || (!instance.mapStaticProp && accepted - staticAccepted >= maxInstances)) {
      reject(entityModelInstanceRejectedBudget_);
      continue;
    }
    // A mesh this update actually asked for is not evictable this frame. The
    // eviction policy reads this stamp (evictForEntityModelMesh).
    mesh->second.lastTouchedFrame = entityModelMeshFrame_;
    // N17 item 3: the bodygroup selector applies to any instance that carries
    // one, not only to a BSP static prop -- a player body has m_nBody too. Zero
    // is the neutral value: a model with no bodygroup table has bodyCount == 0,
    // so every run still draws.
    const std::uint32_t selectedBody = instance.body;
    const bool cloaked = !propIdPass && instance.cloakOpacity < 1.0f;
    const BucketKey bucketKey{&mesh->second, instance.skinFamily, selectedBody, cloaked, instance.skybox};
    const auto inserted = bucketOf.emplace(bucketKey, activeBuckets);
    if (inserted.second) {
      if (activeBuckets >= buckets.size()) buckets.emplace_back();
      Bucket& created = buckets[activeBuckets++];
      created.mesh = &mesh->second;
      created.meshCacheKey = &mesh->first;
      created.skinFamily = instance.skinFamily;
      created.body = selectedBody;
      created.cloaked = cloaked;
      created.skybox = instance.skybox;
      created.items.clear();
      if (needRangeKey) {
        created.key = instance.cacheKey + "#" + std::to_string(instance.skinFamily)
          + "#body=" + std::to_string(selectedBody);
      } else {
        created.key.clear();
      }
    }
    EntityModelInstanceGpu gpu{};
    for (int row = 0; row < 3; ++row) {
      for (int column = 0; column < 4; ++column) gpu.position[row][column] = rows.positionRows[row * 4 + column];
      for (int column = 0; column < 3; ++column) gpu.normal[row][column] = rows.normalRows[row * 3 + column];
    }
    // G-2: the rows above are the instance's GPU record; remember their hash so
    // the trace's rowsHash can be checked against what was actually drawn.
    if (instance.entityIndex >= 0) {
      entityModelUploadedRowsHash_[instance.entityIndex] =
        hashEntityModelInstanceRows(rows);
    }
    // T105/task-37 Half B: this instance's baked ambient cube -> one slot in the
    // frame table. The slot rides in gpu.normal[0][3], the .w of the first normal
    // row, because that lane is dead: the entity vertex shader reads the row as
    // input.nrow0.xyz only (native_renderer_shaders.cpp:1059) and nothing else
    // samples it. It is the only free lane in the instance record -- padding[0]
    // and padding[1] are both live (boneCount here, material flags below) and the
    // struct is 128 bytes under static_assert, so the feature cannot grow it.
    //
    // A caller that had no cube gets the sentinel, NOT slot 0 and NOT a zero
    // cube: slot 0 is a real cube somebody else's leaf owns, and a zero cube
    // reads as "in the dark" when the truth is "no bake here". Which of the
    // absences it was is counted separately below.
    float ambientSlotValue = kLeafAmbientNoSlot;
    int ambientSlotIndex = -1;
    std::size_t instModelWorldLightBase = modelWorldLights_.size();
    std::size_t instModelWorldLightCount = 0;
    float instLeafCubeColor[kLeafAmbientFaces][3]{};
    if (instance.hasLeafCube) {
      std::memcpy(instLeafCubeColor, instance.leafCubeColor, sizeof(instLeafCubeColor));
    }
    if (settings_.daModelLighting && settings_.modelWorldLights && worldLights_.bspModelWorldLights) {
      const float scale = std::isfinite(worldHorizontalScale_) && worldHorizontalScale_ > 0.0f
        ? worldHorizontalScale_ : 1.0f;
      if (!staticModelLightCacheWorldValid_
          || staticModelLightCacheWorld_[0] != worldCenterX_
          || staticModelLightCacheWorld_[1] != worldCenterY_
          || staticModelLightCacheWorld_[2] != worldMinZ_
          || staticModelLightCacheWorld_[3] != scale) {
        staticModelLightCache_.clear();
        staticModelLightCacheWorld_[0] = worldCenterX_;
        staticModelLightCacheWorld_[1] = worldCenterY_;
        staticModelLightCacheWorld_[2] = worldMinZ_;
        staticModelLightCacheWorld_[3] = scale;
        staticModelLightCacheWorldValid_ = true;
      }
      const float point[3] = {instance.leafCubePoint[0], instance.leafCubePoint[1], instance.leafCubePoint[2]};
      StaticModelLightCacheKey cacheKey{};
      bool cacheHit = false;
      if (instance.mapStaticProp) {
        std::memcpy(&cacheKey.xBits, &point[0], sizeof(std::uint32_t));
        std::memcpy(&cacheKey.yBits, &point[1], sizeof(std::uint32_t));
        std::memcpy(&cacheKey.zBits, &point[2], sizeof(std::uint32_t));
        cacheKey.hasLeafCube = instance.hasLeafCube;
        const auto cachedIt = staticModelLightCache_.find(cacheKey);
        if (cachedIt != staticModelLightCache_.end()) {
          const auto& entry = cachedIt->second;
          instModelWorldLightBase = modelWorldLights_.size();
          instModelWorldLightCount = entry.lightCount;
          for (std::size_t slot = 0; slot < entry.lightCount; ++slot) {
            modelWorldLights_.push_back(entry.lights[slot]);
          }
          if (instance.hasLeafCube) {
            for (int face = 0; face < kLeafAmbientFaces; ++face) {
              for (int channel = 0; channel < 3; ++channel) {
                instLeafCubeColor[face][channel] += entry.extraCubeColor[face][channel];
              }
            }
          }
          cacheHit = true;
        }
      }
      if (!cacheHit) {
        std::size_t selectedCount = 0;
        auto& candidates = entityScratchLightCandidates_;
        candidates.clear();
        if (candidates.capacity() < worldLights_.modelLights.size()) {
          candidates.reserve(worldLights_.modelLights.size());
        }
        for (std::size_t index = 0; index < worldLights_.modelLights.size(); ++index) {
          const auto& light = worldLights_.modelLights[index];
          if (light.bspType < 0 || light.bspType == 3 || light.bspType == 5) continue;
          const float dx = light.position[0] - point[0];
          const float dy = light.position[1] - point[1];
          const float dz = light.position[2] - point[2];
          const float distSq = dx * dx + dy * dy + dz * dz;
          if (light.bspRadiusCutoff > 0.0f && distSq > light.bspRadiusCutoff * light.bspRadiusCutoff) continue;
          const float distance = std::sqrt(distSq);
          float falloff = bspWorldLightFalloff(light.bspType, distance, light.bspRadiusCutoff, light.bspAttenuation);
          if ((light.bspType == 0 || light.bspType == 2) && distance > 1e-6f) {
            const float directionLength = std::sqrt(light.direction[0] * light.direction[0]
              + light.direction[1] * light.direction[1] + light.direction[2] * light.direction[2]);
            if (directionLength > 1e-6f) {
              const float cosine = -(dx * light.direction[0] + dy * light.direction[1]
                + dz * light.direction[2]) / (distance * directionLength);
              if (light.bspType == 0) falloff *= std::max(cosine, 0.0f);
              else if (cosine <= light.coneCosOuter) falloff = 0.0f;
              else if (cosine < light.coneCosInner && light.coneCosInner > light.coneCosOuter) {
                const float t = (cosine - light.coneCosOuter)
                  / std::max(light.coneCosInner - light.coneCosOuter, 1e-5f);
                falloff *= std::pow(std::clamp(t, 0.0f, 1.0f), std::max(light.exponent, 1.0f));
              }
            }
          }
          const float peak = std::max({light.bspIntensity[0], light.bspIntensity[1], light.bspIntensity[2]});
          if (!(falloff > 0.0f) || peak * falloff < 0.0002f) continue;
          const float illum = falloff * (light.bspIntensity[0] * 0.299f
            + light.bspIntensity[1] * 0.587f + light.bspIntensity[2] * 0.114f);
          candidates.emplace_back(illum, index);
        }
        std::stable_sort(candidates.begin(), candidates.end(), [](const auto& a, const auto& b) {
          return a.first > b.first;
        });
        selectedCount = std::min(std::size_t{4}, candidates.size());
        StaticModelLightCacheEntry entry{};
        entry.lightCount = selectedCount;
        instModelWorldLightCount = selectedCount;
        for (std::size_t slot = 0; slot < selectedCount; ++slot) {
          const auto& light = worldLights_.modelLights[candidates[slot].second];
          float direction[3] = {0.0f, 0.0f, -1.0f};
          const float directionLength = std::sqrt(light.direction[0] * light.direction[0]
            + light.direction[1] * light.direction[1] + light.direction[2] * light.direction[2]);
          if (directionLength > 1e-6f) for (int axis = 0; axis < 3; ++axis) direction[axis] = light.direction[axis] / directionLength;
          float rgb[3] = {light.bspIntensity[0], light.bspIntensity[1], light.bspIntensity[2]};
          if (!(rgb[0] > 0.0f || rgb[1] > 0.0f || rgb[2] > 0.0f))
            for (int channel = 0; channel < 3; ++channel) rgb[channel] = light.color[channel] * light.intensity;
          const float bx = (light.position[0] - worldCenterX_) * scale;
          const float by = (light.position[1] - worldCenterY_) * scale;
          const float bz = (light.position[2] - worldMinZ_) * scale + 0.1f;
          entry.lights[slot] = {
            DirectX::XMFLOAT4(bx, by, bz, static_cast<float>(light.bspType)),
            DirectX::XMFLOAT4(direction[0], direction[1], direction[2], light.bspRadiusCutoff),
            DirectX::XMFLOAT4(rgb[0], rgb[1], rgb[2], light.coneCosInner),
            DirectX::XMFLOAT4(light.bspAttenuation[0], light.bspAttenuation[1], light.bspAttenuation[2], light.coneCosOuter),
            DirectX::XMFLOAT4(std::max(light.exponent, 1.0f), 1.0f / scale, 0.0f, 0.0f)};
          modelWorldLights_.push_back(entry.lights[slot]);
        }
        instModelWorldLightBase = modelWorldLights_.size() - selectedCount;
        if (instance.hasLeafCube) {
          float faceAccum[6][3]{};
          for (std::size_t candidateIndex = selectedCount; candidateIndex < candidates.size(); ++candidateIndex) {
            const auto& light = worldLights_.modelLights[candidates[candidateIndex].second];
            const float dx = light.position[0] - point[0], dy = light.position[1] - point[1], dz = light.position[2] - point[2];
            const float distance = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (!(distance > 0.0f)) continue;
            const float falloff = bspWorldLightFalloff(light.bspType, distance, light.bspRadiusCutoff, light.bspAttenuation);
            const float invDist = 1.0f / distance;
            const float components[3] = {dx * invDist, dy * invDist, dz * invDist};
            for (int face = 0; face < kLeafAmbientFaces; ++face) {
              const float cosine = std::max(0.0f, components[face / 2] * (face % 2 ? -1.0f : 1.0f));
              const float weight = falloff * cosine * cosine;
              if (!(weight > 0.0f)) continue;
              for (int channel = 0; channel < 3; ++channel) faceAccum[face][channel] += light.bspIntensity[channel] * weight;
            }
          }
          for (int face = 0; face < kLeafAmbientFaces; ++face) {
            for (int channel = 0; channel < 3; ++channel) {
              const float delta = faceAccum[face][channel] / 255.0f;
              entry.extraCubeColor[face][channel] = delta;
              instLeafCubeColor[face][channel] += delta;
            }
          }
        }
        if (instance.mapStaticProp && staticModelLightCache_.size() < 8192u) {
          staticModelLightCache_.emplace(cacheKey, entry);
        }
      }
    }
    if (leafAmbientEffective()) {
      if (instance.hasLeafCube) {
        LeafAmbientCubeFace face;
        for (int direction = 0; direction < kLeafAmbientFaces; ++direction) {
          for (int channel = 0; channel < 3; ++channel) {
            const float scale = settings_.daModelLighting ? 255.0f : kLeafAmbientScale;
            face.rgb[direction][channel] = instLeafCubeColor[direction][channel] * scale;
          }
        }
        ambientSlotIndex = static_cast<int>(leafAmbientSlotFor(leafCubes, face, &leafDedupe));
        ambientSlotValue = static_cast<float>(ambientSlotIndex);
        ++leafAmbientWithCube_;
        // The empty-but-present cube: counted as a HIT above (it is one)
        // and additionally here, so a frame can report how many of its
        // cube-bearing instances are the black-bake case instead of
        // leaving that to a map census. Half A's 42.65% is the OTHER case
        // -- a leaf that stores no sample at all; conflating the two would
        // make the feature look like a no-op on the leaves it does cover.
        bool cubeIsEmpty = true;
        for (int direction = 0; direction < kLeafAmbientFaces && cubeIsEmpty; ++direction) {
          for (int channel = 0; channel < 3; ++channel) {
            if (face.rgb[direction][channel] != 0.0f) { cubeIsEmpty = false; break; }
          }
        }
        if (cubeIsEmpty) ++leafAmbientWithCubeEmpty_;
      } else {
        switch (instance.leafCubeAbsence) {
          case EntityLeafCubeAbsence::OutsideLeaf: ++leafAmbientOutsideLeaf_; break;
          case EntityLeafCubeAbsence::LeafWithoutCube: ++leafAmbientNoCubeInLeaf_; break;
          case EntityLeafCubeAbsence::MapWithoutLump: ++leafAmbientNoLump_; break;
          case EntityLeafCubeAbsence::NotAsked: default: ++leafAmbientNotAsked_; break;
        }
      }
    }
    // Bit 16 carries DA's sun visibility. The low 16 bits still select the
    // same cube, with 0xffff denoting a sunlit instance using the fallback cube.
    if (settings_.daModelLighting && instance.daSunVisible) {
      ambientSlotValue = 65536.0f + (ambientSlotIndex < 0 ? 65535.0f : ambientSlotValue);
    }
    gpu.normal[0][3] = ambientSlotValue;
    gpu.normal[1][3] = static_cast<float>(instModelWorldLightBase);
    gpu.normal[2][3] = static_cast<float>(instModelWorldLightCount);
    // T105: the read-only half of the world-space normal claim. These are the
    // exact rows that reach the GPU above, printed for the instances that are
    // actually drawn, so "the entity vertex shader rotates a model normal by
    // this matrix, therefore its pixel shader sees a world normal" is checkable
    // against numbers instead of being taken from the shader source. The
    // falsifier is the second instance of the same model at a different angle:
    // model-space normals would be identical for both, and these rows are not.
    // Deduped on the printed text and capped, because this runs on every
    // playback frame long before the capture frame, and a trace that repeats
    // thousands of identical lines documents nothing. Off by default, so an
    // ordinary run prints nothing.
    // T105/task-37 Half B: the gate. Before this, the block below ran on EVERY
    // playback frame and deduped on the printed text; the 16-line cap then filled
    // during the first frames of the demo, which is why every earlier leaf trace
    // is world props and never a capture-frame player. The gate is the capture
    // frame itself (armed by the caller) narrowed to the player bodies that frame
    // actually draws, so the lines describe the picture the operator is looking
    // at instead of the first props the engine happened to submit.
    const bool traceArmed = settings_.modelLightingTrace && modelLightingTraceTick_ >= 0;
    const bool traceWanted = traceArmed
      && (modelLightingTraceEntities_.empty()
          || (instance.entityIndex >= 0
              && modelLightingTraceEntities_.count(
                   static_cast<std::uint16_t>(instance.entityIndex)) != 0));
    if (traceWanted) {
      char line[512];
      std::snprintf(line, sizeof(line),
        "lighting-normal: index=%d key=%s origin=(%.3f,%.3f,%.3f) rows=(%.4f,%.4f,%.4f)(%.4f,%.4f,%.4f)(%.4f,%.4f,%.4f)",
        instance.entityIndex,
        instance.cacheKey.empty() ? "(unknown)" : instance.cacheKey.c_str(),
        instance.origin[0], instance.origin[1], instance.origin[2],
        rows.normalRows[0], rows.normalRows[1], rows.normalRows[2],
        rows.normalRows[3], rows.normalRows[4], rows.normalRows[5],
        rows.normalRows[6], rows.normalRows[7], rows.normalRows[8]);
      if (modelLightingTraceLines_.size() < 16
          && modelLightingTraceLines_.insert(std::string(line)).second) {
        std::printf("%s", line);
        std::printf("\n");
        // T105/task-37 Half B: the same instance's baked ambient cube, printed
        // from the SAME trace site as the rows above so the cube and the rows
        // that carry it are never in doubt about which instance they describe.
        //   leaf   the BSP leaf the caller resolved, -1 when it resolved none
        //   slot   the table row the pixel shader will index; -1 is the
        //          sentinel that falls back to the global cube
        //   absent why there is no cube, when there is none (four answers,
        //          counted apart -- see EntityLeafCubeAbsence)
        //   cube   the six faces AS THE MAP SHIPPED THEM, linear and unscaled,
        //          in (+X,-X,+Y,-Y,+Z,-Z), so the scale constant can be
        //          checked against real data rather than taken on trust
        char leafLine[1024];
        std::snprintf(leafLine, sizeof(leafLine),
          "lighting-leaf: index=%d key=%s origin=(%.3f,%.3f,%.3f) point=(%.3f,%.3f,%.3f)"
          " leaf=%d slot=%d absent=%s"
          " cube=(%.6f,%.6f,%.6f)(%.6f,%.6f,%.6f)(%.6f,%.6f,%.6f)"
          "(%.6f,%.6f,%.6f)(%.6f,%.6f,%.6f)(%.6f,%.6f,%.6f)",
          instance.entityIndex,
          instance.cacheKey.empty() ? "(unknown)" : instance.cacheKey.c_str(),
          instance.origin[0], instance.origin[1], instance.origin[2],
          instance.leafCubePoint[0], instance.leafCubePoint[1], instance.leafCubePoint[2],
          instance.leafCubeIndex, ambientSlotIndex,
          leafCubeAbsenceName(instance.leafCubeAbsence),
          instLeafCubeColor[0][0], instLeafCubeColor[0][1], instLeafCubeColor[0][2],
          instLeafCubeColor[1][0], instLeafCubeColor[1][1], instLeafCubeColor[1][2],
          instLeafCubeColor[2][0], instLeafCubeColor[2][1], instLeafCubeColor[2][2],
          instLeafCubeColor[3][0], instLeafCubeColor[3][1], instLeafCubeColor[3][2],
          instLeafCubeColor[4][0], instLeafCubeColor[4][1], instLeafCubeColor[4][2],
          instLeafCubeColor[5][0], instLeafCubeColor[5][1], instLeafCubeColor[5][2]);
        std::printf("%s", leafLine);
        std::printf("\n");
        ++leafAmbientTracePrinted_;
      } else {
        ++leafAmbientTraceSkipped_;
      }
    } else if (traceArmed) {
      ++leafAmbientTraceSkipped_;
    }
    gpu.color[0] = instance.color[0];
    gpu.color[1] = instance.color[1];
    gpu.color[2] = instance.color[2];
    gpu.color[3] = cloaked ? instance.cloakOpacity : instance.color[3];
    if (propIdPass) {
      // The entity-id arm of the pixel shader returns `colour.rgb` unchanged
      // (native_renderer_shaders.cpp:437-439), so the id is this instance's
      // vertex colour. encodeEntityId writes {id/255, 0, 0, 1}: a prop pixel is
      // exactly (id, 0, 0) in the shader's order, which is what lets the join
      // tell an id from the flat world colour without a background constant.
      float idColour[4] = {0.0f, 0.0f, 0.0f, 1.0f};
      const int propId = static_cast<int>(worldPropIdInstanceCount_) + 1;
      if (encodeEntityId(propId, idColour)) {
        gpu.color[0] = idColour[0];
        gpu.color[1] = idColour[1];
        gpu.color[2] = idColour[2];
        gpu.color[3] = idColour[3];
        ++worldPropIdInstanceCount_;
      } else {
        // Past the one-byte ceiling. Black is "no id", and the overflow counter
        // is the reading that says pixels were left out; clamping would give two
        // props the same id and the join would decode one as the other.
        gpu.color[0] = gpu.color[1] = gpu.color[2] = 0.0f;
        gpu.color[3] = 1.0f;
        ++worldPropIdInstanceOverflow_;
      }
    }
    // `skinned` (computed before the rows) is true only when the caller supplied
    // matrices for this instance and its boneOffset lies inside the uploaded
    // buffer. An instance that fails either is drawn unskinned rather than
    // reading another entity's bones -- a wrong pose is worse than a static one,
    // and it is silent.
    if (skinned) {
      gpu.boneOffset = instance.boneOffset;
      gpu.skinEnabled = 1u;
      gpu.padding[0] = instance.boneCount;
      ++entityModelSkinnedInstanceCount_;
    }
    gpu.padding[1] = (instance.effectKind & 0xFu) << 24u;
    buckets[inserted.first->second].items.push_back(gpu);
    ++accepted;
    if (instance.mapStaticProp) ++staticAccepted;
  }
  if (accepted == 0 || activeBuckets == 0) return;
  static thread_local std::vector<EntityModelInstanceGpu> packed;
  packed.clear();
  if (packed.capacity() < accepted) packed.reserve(accepted);
  if (entityModelDrawRanges_.capacity() < activeBuckets) entityModelDrawRanges_.reserve(activeBuckets);
  UINT uniqueVertices = 0;
  for (std::size_t bucketIndex = 0; bucketIndex < activeBuckets; ++bucketIndex) {
    const auto& bucket = buckets[bucketIndex];
    if (bucket.items.empty() || bucket.mesh == nullptr || bucket.mesh->vertexCount < 3) continue;
    bool instanceCountedAsTextured = false;
    for (const auto& run : bucket.mesh->runs) {
      if (run.vertexCount < 3) continue;
      // N17 item 3: every bucket that has a bodygroup selection filters its runs,
      // not just a static prop. Runs built without body metadata (bodyCount == 0)
      // are unaffected, so this cannot remove geometry from a model that has no
      // selector.
      if (!run.selectedForBody(bucket.body)) continue;
      EntityModelDrawRange range;
      range.vertexBuffer = bucket.mesh->vertexBuffer.Get();
      range.indexBuffer = bucket.mesh->indexBuffer.Get();
      range.vertexStart = run.vertexStart;
      range.vertexCount = run.vertexCount;
      if (needRangeKey) range.cacheKey = bucket.key;
      range.body = bucket.body;
      range.instanceStart = static_cast<UINT>(packed.size());
      range.instanceCount = static_cast<UINT>(bucket.items.size());
      auto texture = bucket.mesh->textures.find(
        EntityModelMesh::textureKey(run.materialSlot, bucket.skinFamily));
      if (texture == bucket.mesh->textures.end() && bucket.skinFamily != 0u) {
        texture = bucket.mesh->textures.find(EntityModelMesh::textureKey(run.materialSlot, 0u));
      }
      range.textureView = texture == bucket.mesh->textures.end() ? nullptr : texture->second.view();
      if (!range.textureView) {
        // N17 item 4: the draw loop skips a range without a material. Count it and
        // keep the first example so the reason is on the record; a silent skip is
        // what made 313 ranges read as 312 with no owner.
        ++entityModelUntexturedRangeCount_;
        if (entityModelFirstUntexturedRange_.empty()) {
          const std::string bucketLabel = !bucket.key.empty() ? bucket.key
            : ((bucket.meshCacheKey ? *bucket.meshCacheKey : std::string())
              + "#" + std::to_string(bucket.skinFamily)
              + "#body=" + std::to_string(bucket.body));
          entityModelFirstUntexturedRange_ = bucketLabel + "#slot=" + std::to_string(run.materialSlot)
            + "#verts=" + std::to_string(run.vertexCount)
            + (bucket.mesh->mapStaticProp ? "#prop" : "#entity");
        }
      }
      auto flags = bucket.mesh->materialFlags.find(
        EntityModelMesh::textureKey(run.materialSlot, bucket.skinFamily));
      if (flags == bucket.mesh->materialFlags.end() && bucket.skinFamily != 0u) {
        flags = bucket.mesh->materialFlags.find(EntityModelMesh::textureKey(run.materialSlot, 0u));
      }
      const auto materialFlags = flags == bucket.mesh->materialFlags.end() ? 0u : flags->second;
      range.noCull = (materialFlags & 256u) != 0u;
      range.materialFlags = materialFlags;
      range.materialSlot = run.materialSlot;
      range.cloaked = bucket.cloaked;
      range.skybox = bucket.skybox;
      range.translucent = range.cloaked || (materialFlags & (8u | 64u | 1024u)) != 0u;
      auto second = bucket.mesh->secondTextures.find(
        EntityModelMesh::textureKey(run.materialSlot, bucket.skinFamily));
      if (second == bucket.mesh->secondTextures.end() && bucket.skinFamily != 0u) {
        second = bucket.mesh->secondTextures.find(EntityModelMesh::textureKey(run.materialSlot, 0u));
      }
      range.secondTextureView = second == bucket.mesh->secondTextures.end() ? nullptr : second->second.view();
      auto proxy = bucket.mesh->materialProxies.find(
        EntityModelMesh::textureKey(run.materialSlot, bucket.skinFamily));
      if (proxy == bucket.mesh->materialProxies.end() && bucket.skinFamily != 0u) {
        proxy = bucket.mesh->materialProxies.find(EntityModelMesh::textureKey(run.materialSlot, 0u));
      }
      if (proxy != bucket.mesh->materialProxies.end()) range.proxy = proxy->second;
      if (range.proxy.textureScroll && std::isfinite(entityModelTimeSeconds_)) {
        constexpr double kPi = 3.14159265358979323846;
        const double angle = static_cast<double>(range.proxy.textureScrollAngle) * kPi / 180.0;
        const double distance = entityModelTimeSeconds_ * range.proxy.textureScrollRate;
        const auto wrap = [](double value) {
          value -= std::floor(value);
          return static_cast<float>(value);
        };
        range.proxyScrollU = wrap(distance * std::cos(angle));
        range.proxyScrollV = wrap(distance * std::sin(angle));
      }
      if (range.proxy.sineColor && std::isfinite(entityModelTimeSeconds_)
          && range.proxy.sinePeriod > 0.0f) {
        constexpr double kTau = 6.28318530717958647692;
        const double phase = entityModelTimeSeconds_ * kTau / range.proxy.sinePeriod;
        range.proxyColor = range.proxy.sineMin + (range.proxy.sineMax - range.proxy.sineMin)
          * static_cast<float>((std::sin(phase) + 1.0) * 0.5);
      }
      packed.insert(packed.end(), bucket.items.begin(), bucket.items.end());
      for (std::size_t item = range.instanceStart; item < packed.size(); ++item) {
        packed[item].padding[1] = (packed[item].padding[1] & 0xFF000000u) | (materialFlags & 0xFFFFu);
      }
      entityModelDrawRanges_.push_back(range);
      if (range.textureView) {
        ++entityModelTexturedRangeCount_;
        // An instance covered by any of its model's textured runs is a textured
        // instance; counting it per run would report more instances than exist.
        if (!instanceCountedAsTextured) {
          if (!bucket.mesh->mapStaticProp) entityModelTexturedInstanceCount_ += range.instanceCount;
          instanceCountedAsTextured = true;
        }
      }
    }
    uniqueVertices += bucket.mesh->vertexCount;
  }
  if (packed.empty()) {
    entityModelDrawRanges_.clear();
    entityModelTexturedRangeCount_ = 0;
    entityModelTexturedInstanceCount_ = 0;
    return;
  }
  if (!modelWorldLights_.empty()) {
    const std::size_t count = modelWorldLights_.size();
    if (!modelWorldLightBuffer_ || modelWorldLightCapacity_ < count) {
      D3D11_BUFFER_DESC description{};
      const auto capacity = std::max<std::size_t>({count, std::size_t{32}, modelWorldLightCapacity_ + modelWorldLightCapacity_ / 2});
      description.ByteWidth = static_cast<UINT>(capacity * sizeof(ModelWorldLightData));
      description.Usage = D3D11_USAGE_DYNAMIC;
      description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      description.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
      description.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
      description.StructureByteStride = sizeof(ModelWorldLightData);
      Microsoft::WRL::ComPtr<ID3D11Buffer> replacement;
      if (SUCCEEDED(device_->CreateBuffer(&description, nullptr, replacement.GetAddressOf()))) {
        D3D11_SHADER_RESOURCE_VIEW_DESC view{};
        view.Format = DXGI_FORMAT_UNKNOWN;
        view.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        view.Buffer.NumElements = static_cast<UINT>(capacity);
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> replacementView;
        if (SUCCEEDED(device_->CreateShaderResourceView(replacement.Get(), &view, replacementView.GetAddressOf()))) {
          modelWorldLightBuffer_ = std::move(replacement);
          modelWorldLightView_ = std::move(replacementView);
          modelWorldLightCapacity_ = capacity;
        }
      }
    }
    if (modelWorldLightBuffer_ && modelWorldLightCapacity_ >= count) {
      D3D11_MAPPED_SUBRESOURCE lightMap{};
      if (modelWorldLightBuffer_ && SUCCEEDED(context_->Map(modelWorldLightBuffer_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &lightMap)) && lightMap.pData) {
        std::memcpy(lightMap.pData, modelWorldLights_.data(), count * sizeof(ModelWorldLightData));
        context_->Unmap(modelWorldLightBuffer_.Get(), 0);
        modelWorldLightCount_ = count;
      }
    }
  }
  if (modelWorldLightCount_ == 0) {
    for (auto& item : packed) item.normal[2][3] = 0.0f;
  }
  if (!entityModelInstanceBuffer_ || entityModelInstanceCapacity_ < packed.size()) {
    D3D11_BUFFER_DESC description{};
    const auto capacity = std::max<std::size_t>({packed.size(), std::size_t{96}, entityModelInstanceCapacity_ + entityModelInstanceCapacity_ / 2});
    description.ByteWidth = static_cast<UINT>(capacity * sizeof(EntityModelInstanceGpu));
    description.Usage = D3D11_USAGE_DYNAMIC;
    description.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    description.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    Microsoft::WRL::ComPtr<ID3D11Buffer> replacement;
    if (FAILED(device_->CreateBuffer(&description, nullptr, replacement.GetAddressOf()))) {
      entityModelDrawRanges_.clear();
      entityModelTexturedRangeCount_ = 0;
      entityModelTexturedInstanceCount_ = 0;
      entityModelUntexturedRangeCount_ = 0;
      entityModelFirstUntexturedRange_.clear();
      return;
    }
    entityModelInstanceBuffer_ = std::move(replacement);
    entityModelInstanceCapacity_ = capacity;
  }
  if (!entityModelInstanceBuffer_) { entityModelDrawRanges_.clear(); entityModelTexturedRangeCount_ = 0; entityModelTexturedInstanceCount_ = 0; return; }
  D3D11_MAPPED_SUBRESOURCE mapped{};
  if (FAILED(context_->Map(entityModelInstanceBuffer_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)) || !mapped.pData) {
    entityModelDrawRanges_.clear();
    entityModelTexturedRangeCount_ = 0;
    entityModelTexturedInstanceCount_ = 0;
    return;
  }
  std::memcpy(mapped.pData, packed.data(), packed.size() * sizeof(EntityModelInstanceGpu));
  context_->Unmap(entityModelInstanceBuffer_.Get(), 0);
  entityModelVertexCount_ = uniqueVertices;
  // Two readings, not one. "accepted" is how many entities were drawn;
  // packed.size() is how many instance rows the ranges carry, i.e. the same
  // entities counted once per material run. The textured-instance numerator is
  // per instance (a bucket is counted once), so its denominator has to be
  // accepted; using the slot sum here made N/N unreachable for every model with
  // more than one run -- 91/201 on 2026-10-28 -- and the gate read that as a
  // paint defect when the paint was mostly there.
  entityModelInstanceCount_ = accepted - staticAccepted;
  mapStaticPropInstanceCount_ = staticAccepted;
  // T105/task-37 Half B: the counter identity, asserted where both sides are
  // final. Every instance `accepted` above passed through the leaf block of
  // this same loop exactly once, so the five buckets must sum to it. This is
  // not a tolerance: a bucket that lost an instance would draw one model with
  // the global cube instead of its leaf, which reads as a slightly darker
  // patch and names no leaf. On a mismatch every term is printed on one line
  // and lastError_ is set, which the device-error policy turns into a
  // non-zero exit -- the assertion is not a comment.
  if (leafAmbientIdentityChecked_) {
    leafAmbientRequests_ = leafAmbientWithCube_ + leafAmbientNoCubeInLeaf_
      + leafAmbientOutsideLeaf_ + leafAmbientNoLump_ + leafAmbientNotAsked_;
    leafAmbientIdentityOk_ = leafAmbientRequests_ == accepted;
    if (!leafAmbientIdentityOk_) {
      std::fprintf(stderr,
        "[renderer-invariant] leaf-ambient counter-identity requests=%zu instances=%zu "
        "withCube=%zu noCubeInLeaf=%zu outsideLeaf=%zu noLump=%zu notAsked=%zu\n",
        leafAmbientRequests_, accepted, leafAmbientWithCube_, leafAmbientNoCubeInLeaf_,
        leafAmbientOutsideLeaf_, leafAmbientNoLump_, leafAmbientNotAsked_);
      lastError_ = E_UNEXPECTED;
    }
    // The black-cube count is a subset of withCube by construction; assert
    // it instead of leaving the reader to assume it. An all-zero cube that
    // ended in a miss bucket would be a silent change on exactly the leaves
    // whose bake is black.
    if (leafAmbientWithCubeEmpty_ > leafAmbientWithCube_) {
      std::fprintf(stderr,
        "[renderer-invariant] leaf-ambient empty-cube-subset withCubeEmpty=%zu withCube=%zu\n",
        leafAmbientWithCubeEmpty_, leafAmbientWithCube_);
      leafAmbientIdentityOk_ = false;
      lastError_ = E_UNEXPECTED;
    }
  }
  entityModelInstanceSlotCount_ = packed.size();
  // The cube table last, from the same walk that handed the instances their
  // slots: uploading it anywhere else would let the table and the slot indices
  // come from different updates, which is a wrong-colour frame with no symptom
  // until somebody compares two leaves.
  uploadLeafAmbientCubes(leafCubes);
}

void Renderer::setEntityBoneMatrices(const std::vector<std::array<float, 16>>& boneMatrices) {
  FrameScopedTimer uploadScope(frameTimingEnabled_, frameTimingFreq_, frameTimingStats_.uploadEntityBoneMs);
  entityBoneMatrixCount_ = 0;
  if (boneMatrices.empty()) return;
  if (!device_ || !context_) return;
  // Every matrix has to be finite before it reaches the GPU: one NaN in the
  // buffer turns a whole instance into a black smear and gives no clue which
  // entity it came from. Rejecting the upload is the loud failure.
  for (const auto& matrix : boneMatrices) {
    for (const float element : matrix) {
      if (!std::isfinite(element)) { lastError_ = E_INVALIDARG; return; }
    }
  }
  if (!entityBoneBuffer_ || entityBoneCapacity_ < boneMatrices.size()) {
    D3D11_BUFFER_DESC description{};
    const auto capacity = std::max(boneMatrices.size(), std::size_t{256});
    description.ByteWidth = static_cast<UINT>(capacity * sizeof(std::array<float, 16>));
    description.Usage = D3D11_USAGE_DYNAMIC;
    description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    description.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    description.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    // One float4 per element, four elements per bone matrix -- strides the
    // `StructuredBuffer<float4>` declaration in the entity and overlay shaders.
    description.StructureByteStride = sizeof(float) * 4;
    Microsoft::WRL::ComPtr<ID3D11Buffer> replacementBuffer;
    const HRESULT boneBufferResult = resourceFaultHit("entity.bone.createbuffer")
      ? static_cast<HRESULT>(E_OUTOFMEMORY)
      : device_->CreateBuffer(&description, nullptr, replacementBuffer.GetAddressOf());
    if (FAILED(boneBufferResult)) {
      ++resourceRefusals_;
      std::fprintf(stderr,
        "[renderer-resource] refuse surface=entity.bone.createbuffer kind=create hresult=0x%08lX bones=%zu\n",
        static_cast<unsigned long>(boneBufferResult), boneMatrices.size());
      std::fflush(stderr);
      return;
    }
    D3D11_SHADER_RESOURCE_VIEW_DESC view{};
    view.Format = DXGI_FORMAT_UNKNOWN;
    view.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    view.Buffer.FirstElement = 0;
    // T62: the entity shader reads this table as `StructuredBuffer<float4>`,
    // four elements per bone, so the structure stride has to be one float4 and
    // the view has to span four elements per matrix. The buffer was created with
    // a 64-byte stride and a matrix-count view while the shader indexed it as
    // float4: every bone read 64 bytes away from the one it asked for, which
    // sampled other bones' matrices and turned every skinned player into a
    // spiked tent. The viewmodel upload (native_renderer_viewmodel.cpp, T18)
    // already had this right; the entity upload did not.
    view.Buffer.NumElements = static_cast<UINT>(capacity * 4);
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> replacementView;
    const HRESULT boneViewResult = resourceFaultHit("entity.bone.createsrv")
      ? static_cast<HRESULT>(E_OUTOFMEMORY)
      : device_->CreateShaderResourceView(replacementBuffer.Get(), &view,
        replacementView.GetAddressOf());
    if (FAILED(boneViewResult)) {
      ++resourceRefusals_;
      std::fprintf(stderr,
        "[renderer-resource] refuse surface=entity.bone.createsrv kind=create hresult=0x%08lX bones=%zu\n",
        static_cast<unsigned long>(boneViewResult), boneMatrices.size());
      std::fflush(stderr);
      return;
    }
    entityBoneBuffer_ = std::move(replacementBuffer);
    entityBoneView_ = std::move(replacementView);
    entityBoneCapacity_ = capacity;
  }
  if (!entityBoneBuffer_) return;
  D3D11_MAPPED_SUBRESOURCE mapped{};
  const HRESULT boneMapResult = resourceFaultHit("entity.bone.map")
    ? static_cast<HRESULT>(E_OUTOFMEMORY)
    : context_->Map(entityBoneBuffer_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
  if (FAILED(boneMapResult) || !mapped.pData) {
    ++resourceMapRefusals_;
    std::fprintf(stderr,
      "[renderer-resource] refuse surface=entity.bone.map kind=map hresult=0x%08lX\n",
      static_cast<unsigned long>(boneMapResult));
    std::fflush(stderr);
    return;
  }
  std::memcpy(mapped.pData, boneMatrices.data(), boneMatrices.size() * sizeof(std::array<float, 16>));
  context_->Unmap(entityBoneBuffer_.Get(), 0);
  entityBoneMatrixCount_ = boneMatrices.size();
}

void Renderer::uploadLeafAmbientCubes(const std::vector<LeafAmbientCubeFace>& distinct) {
  leafAmbientSlotCount_ = 0;
  ambientSmoothCubes_.clear();
  if (!ambientSmoothEffective()) {
    // OFF and boost-only runs carry no temporal state: a later (re)arm starts
    // from the raw cube and an OFF run touches nothing the pinned frames see.
    ambientSmoothPrev_.clear();
    ambientSmoothPrevValid_.clear();
  }
  if (distinct.empty()) {
    // An empty leaf table leaves nothing to smooth from; drop the history so a
    // cube that reappears later starts at its raw value.
    ambientSmoothPrev_.clear();
    ambientSmoothPrevValid_.clear();
    return;
  }
  if (!device_ || !context_) return;
  // Same two guarantees the bone table above makes, for the same reasons: a NaN
  // face would turn a whole model black and name no culprit, and the buffer is
  // re-created only when the population outgrows it rather than every frame.
  for (const auto& cube : distinct) {
    for (const auto& face : cube.rgb) {
      for (const float channel : face) {
        if (!std::isfinite(channel)) { lastError_ = E_INVALIDARG; return; }
      }
    }
  }
  // task-37/LT-4 / r_lightaverage: the temporal smoothing half of the arm (bit0).
  // It runs here, before the upload, because a stateless pixel shader cannot hold
  // the previous table; the rows written into `uploaded` are exactly the rows the
  // GPU samples, which is what lets the capture trace describe the shader input.
  // Slot indices key the history, per the owner ruling.
  std::vector<LeafAmbientCubeFace> smoothed;
  const std::vector<LeafAmbientCubeFace>* upload = &distinct;
  if (ambientSmoothEffective()) {
    const std::size_t count = distinct.size();
    if (ambientSmoothPrev_.size() != count) ambientSmoothPrev_.resize(count);
    if (ambientSmoothPrevValid_.size() != count) ambientSmoothPrevValid_.resize(count, 0);
    // Fixed timestep, never the wall clock: one demo tick at the same 66 Hz
    // quantum the capture/playback clock divides by.
    const float timestepSeconds = 1.0f / static_cast<float>(SpectateDirector::kTickRate);
    const float alpha = 1.0f - std::exp(-timestepSeconds / kLightAverageTauSeconds);
    smoothed.resize(count);
    for (std::size_t slot = 0; slot < count; ++slot) {
      smoothed[slot] = distinct[slot];  // rgb smooths; the padding lane is copied
      if (ambientSmoothPrevValid_[slot] != 0) {
        const LeafAmbientCubeFace& previous = ambientSmoothPrev_[slot];
        for (int face = 0; face < kLeafAmbientFaces; ++face) {
          for (int channel = 0; channel < 3; ++channel) {
            const float raw = smoothed[slot].rgb[face][channel];
            const float prior = previous.rgb[face][channel];
            smoothed[slot].rgb[face][channel] = prior + (raw - prior) * alpha;
          }
        }
      }
      // Store the SMOOTHED (pre-boost) cube: boost is stateless and applied by
      // the shader, so folding it into the history would compound it.
      ambientSmoothPrev_[slot] = smoothed[slot];
      ambientSmoothPrevValid_[slot] = 1;
    }
    upload = &smoothed;
  }
  const std::size_t cubeCount = upload->size();
  // One cube occupies kLeafAmbientFaces float4 rows on the GPU and one
  // LeafAmbientCubeFace on the CPU. leaf37f was precisely those two disagreeing
  // -- six float3s on the CPU copied as six float4s into the buffer -- so they
  // are reconciled once here, by a static_assert, and every length below
  // (ByteWidth, the view's NumElements, the memcpy) is derived from it rather
  // than spelling a float count out a second and third time.
  constexpr std::size_t kCubeBytes =
    static_cast<std::size_t>(kLeafAmbientFaces) * sizeof(float) * 4;
  static_assert(sizeof(LeafAmbientCubeFace) == kCubeBytes,
    "LeafAmbientCubeFace must be six float4 rows: the shader indexes six float4 rows per slot");
  if (!leafAmbientCubeBuffer_ || leafAmbientCubeCapacity_ < cubeCount) {
    D3D11_BUFFER_DESC description{};
    const auto capacity = std::max(cubeCount, std::size_t{16});
    description.ByteWidth = static_cast<UINT>(capacity * kCubeBytes);
    description.Usage = D3D11_USAGE_DYNAMIC;
    description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    description.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    description.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    // One float4 per element, six elements per cube -- the shape the world pixel
    // shader's `StructuredBuffer<float4> leafAmbientCubeFaces` indexes. The T62
    // bug was exactly this pair disagreeing (stride one float4, view sized per
    // matrix), and leaf37f was the same pair disagreeing between the CPU struct
    // and this buffer. ByteWidth and the memcpy below are now both written from
    // kCubeBytes, and NumElements is the same row count expressed in float4
    // elements -- one cube is kLeafAmbientFaces rows, and kCubeBytes is exactly
    // kLeafAmbientFaces * sizeof(float) * 4 by the static_assert above.
    description.StructureByteStride = sizeof(float) * 4;
    Microsoft::WRL::ComPtr<ID3D11Buffer> replacementBuffer;
    const HRESULT cubeBufferResult = resourceFaultHit("entity.leafcube.createbuffer")
      ? static_cast<HRESULT>(E_OUTOFMEMORY)
      : device_->CreateBuffer(&description, nullptr, replacementBuffer.GetAddressOf());
    if (FAILED(cubeBufferResult)) {
      ++resourceRefusals_;
      std::fprintf(stderr,
        "[renderer-resource] refuse surface=entity.leafcube.createbuffer kind=create hresult=0x%08lX slots=%zu\n",
        static_cast<unsigned long>(cubeBufferResult), cubeCount);
      std::fflush(stderr);
      return;
    }
    D3D11_SHADER_RESOURCE_VIEW_DESC view{};
    view.Format = DXGI_FORMAT_UNKNOWN;
    view.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    view.Buffer.FirstElement = 0;
    view.Buffer.NumElements = static_cast<UINT>(capacity * kLeafAmbientFaces);
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> replacementView;
    const HRESULT cubeViewResult = resourceFaultHit("entity.leafcube.createsrv")
      ? static_cast<HRESULT>(E_OUTOFMEMORY)
      : device_->CreateShaderResourceView(replacementBuffer.Get(), &view,
        replacementView.GetAddressOf());
    if (FAILED(cubeViewResult)) {
      ++resourceRefusals_;
      std::fprintf(stderr,
        "[renderer-resource] refuse surface=entity.leafcube.createsrv kind=create hresult=0x%08lX slots=%zu\n",
        static_cast<unsigned long>(cubeViewResult), cubeCount);
      std::fflush(stderr);
      return;
    }
    leafAmbientCubeBuffer_ = std::move(replacementBuffer);
    leafAmbientCubeView_ = std::move(replacementView);
    leafAmbientCubeCapacity_ = capacity;
  }
  if (!leafAmbientCubeBuffer_) return;
  D3D11_MAPPED_SUBRESOURCE mapped{};
  const HRESULT cubeMapResult = resourceFaultHit("entity.leafcube.map")
    ? static_cast<HRESULT>(E_OUTOFMEMORY)
    : context_->Map(leafAmbientCubeBuffer_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
  if (FAILED(cubeMapResult) || !mapped.pData) {
    ++resourceMapRefusals_;
    std::fprintf(stderr,
      "[renderer-resource] refuse surface=entity.leafcube.map kind=map hresult=0x%08lX\n",
      static_cast<unsigned long>(cubeMapResult));
    std::fflush(stderr);
    return;
  }
  // capacity >= cubeCount, so this is never longer than the ByteWidth the
  // buffer was created with; it is also exactly sizeof(LeafAmbientCubeFace) per
  // cube, which is the invariant leaf37f broke. `upload` is the raw table when
  // bit0 is off (byte-identical to the pre-LT-4 upload) and the temporally
  // smoothed table when bit0 is on.
  const std::size_t copyBytes = cubeCount * kCubeBytes;
  std::memcpy(mapped.pData, upload->data(), copyBytes);
  context_->Unmap(leafAmbientCubeBuffer_.Get(), 0);
  leafAmbientSlotCount_ = cubeCount;
  // task-37/LT-4: keep the rows this update uploaded, because the smoothing and
  // boost readings are statements about exactly this table (pre-boost; the
  // shader applies the stateless lift). Cleared at the top of the function
  // covers the empty/early-return paths and every mask=0 run.
  if (ambientCubeArmMask() != 0) {
    ambientSmoothCubes_ = *upload;
  }
}

} // namespace tf2::native
