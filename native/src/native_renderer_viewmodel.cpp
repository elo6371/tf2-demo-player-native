// Viewmodel: mesh/material/bone uploads and the viewmodel pass itself.
//
// One translation unit of the renderer split: the bodies were moved verbatim out
// of native_renderer.cpp, so pass order, thresholds and trace text are unchanged.

#include "native_renderer.h"
#include "renderer_internal.h"
// CA-04 + N18 (task-25): the ViewModel FOV conversion and the one composite
// (near, far, FOV) the two draws into the shared depth buffer have to agree on.
#include "viewmodel_projection.h"

#include "entity_model.h"
#include "hud_font.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace tf2::native {


// Row-major 3x4 in the Source `matrix3x4_t` layout, applied the column-vector
// way: `v' = M * v`, with the translation in column 3. `multiply34(a, b)` is the
// ordinary product a*b, which under this convention applies b first. These are
// the *ViewModel pass's* matrices; the world `mvp` and the shader's `mul(local,
// mvp)` use the row-vector form, which is why the assembled matrix is transposed
// where it is handed over.
std::array<float, 12> multiply34(const std::array<float, 12>& a, const std::array<float, 12>& b) {
  std::array<float, 12> out{};
  for (int row = 0; row < 3; ++row) {
    for (int column = 0; column < 3; ++column) {
      out[row * 4 + column] = a[row * 4 + 0] * b[0 * 4 + column]
        + a[row * 4 + 1] * b[1 * 4 + column]
        + a[row * 4 + 2] * b[2 * 4 + column];
    }
    out[row * 4 + 3] = a[row * 4 + 0] * b[3] + a[row * 4 + 1] * b[7]
      + a[row * 4 + 2] * b[11] + a[row * 4 + 3];
  }
  return out;
}

std::array<float, 12> identity34() {
  std::array<float, 12> matrix{};
  matrix[0] = 1.0f;
  matrix[5] = 1.0f;
  matrix[10] = 1.0f;
  return matrix;
}

std::array<float, 12> translation34(float x, float y, float z) {
  std::array<float, 12> matrix = identity34();
  matrix[3] = x;
  matrix[7] = y;
  matrix[11] = z;
  return matrix;
}


// The shared body of both ViewModel mesh uploads. A ViewModel is one model per
// slot, so each slot gets its own immutable buffer rather than a keyed mesh map:
// there is no second model of the same kind to key against, and the map the
// entity path uses also resets the entity draw ranges, which this must not do.
//
// The measured bounds travel with the buffer because the pass derives its
// placement distance from them: a ViewModel is authored in Source units (tens
// of them across) and a fixed small offset would put it behind the near plane.
static bool uploadViewModelMeshInto(ID3D11Device* device,
    const std::vector<ModelDrawVertex>& vertices,
    Microsoft::WRL::ComPtr<ID3D11Buffer>& buffer, UINT& vertexCount,
    float center[3], float& radius) {
  vertexCount = 0;
  if (!device || vertices.size() < 3) return false;
  const auto limit = std::min<std::size_t>(vertices.size(), 60000u);
  const auto count = limit - (limit % 3);
  if (count < 3) return false;
  std::vector<EntityModelGpuVertex> local(count);
  // Measure the model while copying it. The pass uses these bounds to decide how
  // far in front of the eye to place it, so they are taken from the same vertices
  // that are uploaded rather than from a second read of the model.
  float minX = vertices[0].position[0], minY = vertices[0].position[1], minZ = vertices[0].position[2];
  float maxX = minX, maxY = minY, maxZ = minZ;
  for (std::size_t i = 0; i < count; ++i) {
    const auto& source = vertices[i];
    local[i] = EntityModelGpuVertex{
      source.position[0], source.position[1], source.position[2],
      source.normal[0], source.normal[1], source.normal[2],
      source.texcoord[0], source.texcoord[1],
      source.weights[0], source.weights[1], source.weights[2],
      source.boneIndices[0], source.boneIndices[1], source.boneIndices[2], source.boneCount};
    minX = std::min(minX, source.position[0]); maxX = std::max(maxX, source.position[0]);
    minY = std::min(minY, source.position[1]); maxY = std::max(maxY, source.position[1]);
    minZ = std::min(minZ, source.position[2]); maxZ = std::max(maxZ, source.position[2]);
  }
  center[0] = 0.5f * (minX + maxX);
  center[1] = 0.5f * (minY + maxY);
  center[2] = 0.5f * (minZ + maxZ);
  const float halfX = 0.5f * (maxX - minX);
  const float halfY = 0.5f * (maxY - minY);
  const float halfZ = 0.5f * (maxZ - minZ);
  radius = std::sqrt(halfX * halfX + halfY * halfY + halfZ * halfZ);
  D3D11_BUFFER_DESC description{};
  description.ByteWidth = static_cast<UINT>(count * sizeof(EntityModelGpuVertex));
  description.Usage = D3D11_USAGE_IMMUTABLE;
  description.BindFlags = D3D11_BIND_VERTEX_BUFFER;
  D3D11_SUBRESOURCE_DATA data{};
  data.pSysMem = local.data();
  Microsoft::WRL::ComPtr<ID3D11Buffer> created;
  if (FAILED(device->CreateBuffer(&description, &data, created.GetAddressOf()))) {
    return false;
  }
  buffer = std::move(created);
  vertexCount = static_cast<UINT>(count);
  return true;
}

bool Renderer::uploadViewModelMesh(const std::vector<ModelDrawVertex>& vertices,
    const std::vector<ViewModelDrawRange>& ranges, bool offhand) {
  FrameScopedTimer uploadScope(frameTimingEnabled_, frameTimingFreq_, frameTimingStats_.uploadViewModelMeshMs);
  auto& buffer = offhand ? viewModelOffhandVertexBuffer_ : viewModelVertexBuffer_;
  auto& count = offhand ? viewModelOffhandVertexCount_ : viewModelVertexCount_;
  auto& drawRanges = offhand ? viewModelOffhandDrawRanges_ : viewModelDrawRanges_;
  float offhandCenter[3]{};
  float offhandRadius = 0.0f;
  if (!uploadViewModelMeshInto(device_.Get(), vertices, buffer, count,
      offhand ? offhandCenter : viewModelMeshCenter_, offhand ? offhandRadius : viewModelMeshRadius_)) {
    count = 0;
    lastError_ = E_INVALIDARG;
    return false;
  }
  drawRanges.clear();
  for (const auto& range : ranges) {
    if (range.firstVertex >= count) continue;
    ViewModelDrawRange clamped = range;
    const auto available = static_cast<std::uint32_t>(count) - range.firstVertex;
    clamped.vertexCount = std::min(range.vertexCount, available);
    clamped.vertexCount -= clamped.vertexCount % 3u;
    if (clamped.vertexCount != 0) drawRanges.push_back(std::move(clamped));
  }
  return true;
}

bool Renderer::uploadViewModelWeaponMesh(const std::vector<ModelDrawVertex>& vertices,
    const std::vector<ViewModelDrawRange>& ranges) {
  FrameScopedTimer uploadScope(frameTimingEnabled_, frameTimingFreq_, frameTimingStats_.uploadViewModelMeshMs);
  if (!uploadViewModelMeshInto(device_.Get(), vertices, viewModelWeaponVertexBuffer_,
      viewModelWeaponVertexCount_, viewModelWeaponMeshCenter_, viewModelWeaponMeshRadius_)) {
    viewModelWeaponVertexCount_ = 0;
    viewModelWeaponDrawRanges_.clear();
    lastError_ = E_INVALIDARG;
    return false;
  }
  // Same clamping rule as the arms' upload: a range is accepted only inside the
  // buffer that was actually created, and a non-multiple-of-three count is
  // truncated rather than turned into a partial triangle. A range that clamps to
  // nothing is dropped, which is how "the MDL's second descriptor did not fit"
  // reaches the readings as a smaller range count instead of as a Draw that
  // reads past the buffer.
  viewModelWeaponDrawRanges_.clear();
  for (const auto& range : ranges) {
    if (range.firstVertex >= viewModelWeaponVertexCount_) continue;
    ViewModelDrawRange clamped = range;
    const auto available = viewModelWeaponVertexCount_ - range.firstVertex;
    clamped.vertexCount = std::min(range.vertexCount, available);
    clamped.vertexCount -= clamped.vertexCount % 3u;
    if (clamped.vertexCount != 0) viewModelWeaponDrawRanges_.push_back(std::move(clamped));
  }
  return true;
}

bool Renderer::uploadViewModelMaterialTexture(const std::string& key,
    const std::vector<std::uint8_t>& rgba, UINT width, UINT height) {
  FrameScopedTimer uploadScope(frameTimingEnabled_, frameTimingFreq_, frameTimingStats_.uploadViewModelTextureMs);
  if (!device_) { lastError_ = E_POINTER; return false; }
  if (key.empty() || rgba.empty() || width == 0 || height == 0) { lastError_ = E_INVALIDARG; return false; }
  // The whole point of the key. A second call for the same normalized path is a
  // reuse: the SRV that is already there is returned rather than rebuilt, and
  // `false` says so. Rebuilding here is the defect `texturesReused` exists to
  // detect, so this is the one place that must not "just work anyway".
  if (viewModelMaterialTextures_.find(key) != viewModelMaterialTextures_.end()) return false;
  const std::size_t expected = static_cast<std::size_t>(width) * height * 4u;
  if (rgba.size() < expected) { lastError_ = E_INVALIDARG; return false; }
  if (settings_.daModelLighting) {
    Texture2D texture;
    if (!texture.createMipped(device_.Get(), context_.Get(), rgba, width, height, nullptr,
          64ull * 1024ull * 1024ull, 2048)) {
      lastError_ = texture.failureHresult();
      return false;
    }
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view = texture.view();
    viewModelMaterialTextures_.emplace(key, std::move(view));
    ++viewModelTexturesUploaded_;
    return true;
  }
  D3D11_TEXTURE2D_DESC description{};
  description.Width = width;
  description.Height = height;
  description.MipLevels = 1;
  description.ArraySize = 1;
  description.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  description.SampleDesc.Count = 1;
  description.Usage = D3D11_USAGE_IMMUTABLE;
  description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  D3D11_SUBRESOURCE_DATA data{};
  data.pSysMem = rgba.data();
  data.SysMemPitch = width * 4u;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
  if (FAILED(device_->CreateTexture2D(&description, &data, texture.GetAddressOf()))) {
    lastError_ = E_FAIL;
    return false;
  }
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;
  if (FAILED(device_->CreateShaderResourceView(texture.Get(), nullptr, view.GetAddressOf()))) {
    lastError_ = E_FAIL;
    return false;
  }
  viewModelMaterialTextures_.emplace(key, std::move(view));
  ++viewModelTexturesUploaded_;
  return true;
}

void Renderer::clearViewModelMaterials() {
  viewModelMaterialTextures_.clear();
  // The upload counter is deliberately NOT reset. It is the reading that says how
  // many GPU textures this pass created over the whole run; a reset would let a
  // per-frame recreation read as a small number that keeps starting over.
}

// ---------------------------------------------------------------------------
// T2 (2026-10-14): the ViewModel's advanced materials
// ---------------------------------------------------------------------------
// Three effects, three separate texture slots, and one rule that the whole
// section exists to enforce: a normal map is never uploaded as the albedo. The
// albedo cache is keyed by the slot's own normalized vtf path and the normal map
// has its own single texture, so the two cannot collide by construction rather
// than by a check somebody has to remember.

bool Renderer::uploadViewModelBumpTexture(const std::vector<std::uint8_t>& rgba, UINT width, UINT height) {
  FrameScopedTimer uploadScope(frameTimingEnabled_, frameTimingFreq_, frameTimingStats_.uploadViewModelTextureMs);
  viewModelBumpTexture_.Reset();
  viewModelBumpView_.Reset();
  viewModelBumpBound_ = false;
  // Empty is the material's own "no normal map": the pass draws plain lighting
  // and the reading says so. It is not a failure.
  if (rgba.empty() || width == 0 || height == 0) return true;
  const std::size_t expected = static_cast<std::size_t>(width) * height * 4u;
  if (rgba.size() < expected) { lastError_ = E_INVALIDARG; return false; }
  D3D11_TEXTURE2D_DESC description{};
  description.Width = width;
  description.Height = height;
  description.MipLevels = 1;
  description.ArraySize = 1;
  description.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  description.SampleDesc.Count = 1;
  description.Usage = D3D11_USAGE_IMMUTABLE;
  description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  D3D11_SUBRESOURCE_DATA data{};
  data.pSysMem = rgba.data();
  data.SysMemPitch = width * 4u;
  if (FAILED(device_->CreateTexture2D(&description, &data, viewModelBumpTexture_.GetAddressOf()))) {
    lastError_ = E_FAIL;
    return false;
  }
  if (FAILED(device_->CreateShaderResourceView(viewModelBumpTexture_.Get(), nullptr,
      viewModelBumpView_.GetAddressOf()))) {
    viewModelBumpTexture_.Reset();
    lastError_ = E_FAIL;
    return false;
  }
  viewModelBumpBound_ = true;
  // Cumulative and never reset: the reading that catches a pass which rebuilds
  // its normal map every frame. A per-frame reset would make that look constant.
  ++viewModelBumpTexturesUploaded_;
  return true;
}

// task-37/LT-3: the diffuse warp LUT at t13. Same shape as the bump upload
// above and the same lifetime (IMMUTABLE, one mip, created once), because the
// two are read side by side by the same three pixel shaders and a reader who
// understood one should not have to learn a second set of rules for the other.
//
// Two differences, both stated where they happen: an empty upload REPLACES the
// resident LUT with nothing (a material that names no $lightwarptexture must
// not keep the previous material's ramp), and the dimensions are kept so the
// capture line can print what was actually uploaded.
bool Renderer::uploadModelLightwarpLut(const std::vector<std::uint8_t>& rgba, UINT width, UINT height) {
  FrameScopedTimer uploadScope(frameTimingEnabled_, frameTimingFreq_, frameTimingStats_.uploadViewModelTextureMs);
  modelLightwarpLutTexture_.Reset();
  modelLightwarpLutView_.Reset();
  modelLightwarpLutWidth_ = 0;
  modelLightwarpLutHeight_ = 0;
  if (rgba.empty() || width == 0 || height == 0) return true;
  const std::size_t expected = static_cast<std::size_t>(width) * height * 4u;
  if (rgba.size() < expected) { lastError_ = E_INVALIDARG; return false; }
  D3D11_TEXTURE2D_DESC description{};
  description.Width = width;
  description.Height = height;
  description.MipLevels = 1;
  description.ArraySize = 1;
  description.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  description.SampleDesc.Count = 1;
  description.Usage = D3D11_USAGE_IMMUTABLE;
  description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  D3D11_SUBRESOURCE_DATA data{};
  data.pSysMem = rgba.data();
  data.SysMemPitch = width * 4u;
  if (FAILED(device_->CreateTexture2D(&description, &data, modelLightwarpLutTexture_.GetAddressOf()))) {
    lastError_ = E_FAIL;
    return false;
  }
  if (FAILED(device_->CreateShaderResourceView(modelLightwarpLutTexture_.Get(), nullptr,
      modelLightwarpLutView_.GetAddressOf()))) {
    modelLightwarpLutTexture_.Reset();
    lastError_ = E_FAIL;
    return false;
  }
  modelLightwarpLutWidth_ = width;
  modelLightwarpLutHeight_ = height;
  ++modelLightwarpLutUploads_;
  return true;
}

bool Renderer::uploadViewModelSelfillumMask(const std::vector<std::uint8_t>& rgba, UINT width, UINT height) {
  FrameScopedTimer uploadScope(frameTimingEnabled_, frameTimingFreq_, frameTimingStats_.uploadViewModelTextureMs);
  viewModelSelfillumMaskTexture_.Reset();
  viewModelSelfillumMaskView_.Reset();
  viewModelSelfillumMaskBound_ = false;
  if (rgba.empty() || width == 0 || height == 0) return true;
  const std::size_t expected = static_cast<std::size_t>(width) * height * 4u;
  if (rgba.size() < expected) { lastError_ = E_INVALIDARG; return false; }
  D3D11_TEXTURE2D_DESC description{};
  description.Width = width;
  description.Height = height;
  description.MipLevels = 1;
  description.ArraySize = 1;
  description.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  description.SampleDesc.Count = 1;
  description.Usage = D3D11_USAGE_IMMUTABLE;
  description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  D3D11_SUBRESOURCE_DATA data{};
  data.pSysMem = rgba.data();
  data.SysMemPitch = width * 4u;
  if (FAILED(device_->CreateTexture2D(&description, &data,
      viewModelSelfillumMaskTexture_.GetAddressOf()))) {
    lastError_ = E_FAIL;
    return false;
  }
  if (FAILED(device_->CreateShaderResourceView(viewModelSelfillumMaskTexture_.Get(), nullptr,
      viewModelSelfillumMaskView_.GetAddressOf()))) {
    viewModelSelfillumMaskTexture_.Reset();
    lastError_ = E_FAIL;
    return false;
  }
  viewModelSelfillumMaskBound_ = true;
  return true;
}

void Renderer::setViewModelMaterialEffects(const ViewModelMaterialEffects& effects) {
  viewModelMaterialEffects_ = effects;
  viewModelMaterialEffectsSet_ = true;
}

ViewModelMaterialSampleState Renderer::viewModelMaterialSampleState() const {
  // Assembled from the stored effects plus the per-frame range counters the draw
  // itself incremented. The counters are what makes `applied` a fact about a
  // frame rather than about a declaration: a material can declare Phong and be
  // drawn by a range whose texture never resolved, and that is a different row.
  ViewModelMaterialSampleState sample{};
  const auto& fx = viewModelMaterialEffects_;

  // ---- Phong ----
  sample.phongDeclared = fx.phong.declared;
  sample.phongParsed = fx.phong.parsed;
  sample.phongUploaded = fx.phong.parsed && fx.shaderReady;
  sample.phongApplied = viewModelPhongAppliedRanges_ > 0;
  sample.phongAppliedRanges = viewModelPhongAppliedRanges_;
  sample.phongFallback = fx.phong.declared
    && (!fx.phong.parsed || viewModelPhongAppliedRanges_ == 0);
  sample.phongExponent = fx.phong.exponent;
  sample.phongBoost = fx.phong.boost;
  sample.phongFresnelMin = fx.phong.fresnel[0];
  sample.phongFresnelMax = fx.phong.fresnel[1];
  for (int i = 0; i < 3; ++i) sample.phongTint[i] = fx.phong.tint[i];
  if (!fx.phong.declared) {
    sample.phongState = ViewModelEffectState::Unavailable;
  } else if (!fx.phong.parsed) {
    sample.phongState = ViewModelEffectState::Declared;
  } else if (viewModelPhongAppliedRanges_ > 0) {
    sample.phongState = ViewModelEffectState::Active;
  } else {
    sample.phongState = ViewModelEffectState::Fallback;
  }
  sample.phongReason = !fx.shaderReady
    ? std::string("the viewmodel pixel shader is not ready")
    : (fx.phong.reason.empty() ? std::string("no phong was read") : fx.phong.reason);

  // ---- Bump ----
  sample.bumpDeclared = fx.bump.declared;
  sample.bumpParsed = fx.bump.parsed;
  sample.bumpTexturePath = fx.bump.boundPath;
  sample.bumpTextureResolved = fx.bump.parsed && !fx.bump.boundPath.empty();
  sample.bumpTextureUploaded = viewModelBumpBound_;
  // A bind served out of the existing texture rather than a fresh upload. Read
  // together with bumpTexturesUploaded staying at 1 over many frames, this is
  // the per-frame-recreation reading.
  sample.bumpTextureReused = viewModelBumpBound_
    && viewModelBumpTexturesUploaded_ > 0 && viewModelBumpAppliedRanges_ > 0;
  sample.bumpUploaded = viewModelBumpBound_;
  sample.bumpApplied = viewModelBumpAppliedRanges_ > 0;
  sample.bumpAppliedRanges = viewModelBumpAppliedRanges_;
  sample.bumpFallback = fx.bump.declared
    && (!fx.bump.parsed || !viewModelBumpBound_ || viewModelBumpAppliedRanges_ == 0);
  if (!fx.bump.declared) {
    sample.bumpState = ViewModelEffectState::Unavailable;
  } else if (!fx.bump.parsed) {
    sample.bumpState = ViewModelEffectState::Declared;
  } else if (viewModelBumpAppliedRanges_ > 0) {
    sample.bumpState = ViewModelEffectState::Active;
  } else {
    sample.bumpState = ViewModelEffectState::Fallback;
  }
  sample.bumpReason = !fx.shaderReady
    ? std::string("the viewmodel pixel shader is not ready")
    : (fx.bump.reason.empty() ? std::string("no normal map was read") : fx.bump.reason);

  // ---- Selfillum ----
  sample.selfillumDeclared = fx.selfillum.declared;
  sample.selfillumParsed = fx.selfillum.parsed;
  sample.selfillumMaskDeclared = fx.selfillum.maskDeclared;
  sample.selfillumMaskBound = viewModelSelfillumMaskBound_;
  for (int i = 0; i < 3; ++i) {
    sample.selfillumTint[i] = fx.selfillum.tint[i];
  }
  sample.selfillumUploaded = fx.selfillum.parsed
    && (viewModelSelfillumMaskBound_ || fx.selfillum.maskFromAlpha);
  sample.selfillumApplied = viewModelSelfillumAppliedRanges_ > 0;
  sample.selfillumAppliedRanges = viewModelSelfillumAppliedRanges_;
  sample.selfillumFallback = fx.selfillum.declared
    && (!fx.selfillum.parsed || viewModelSelfillumAppliedRanges_ == 0);
  if (!fx.selfillum.declared) {
    sample.selfillumState = ViewModelEffectState::Unavailable;
  } else if (!fx.selfillum.parsed) {
    sample.selfillumState = ViewModelEffectState::Declared;
  } else if (viewModelSelfillumAppliedRanges_ > 0) {
    sample.selfillumState = ViewModelEffectState::Active;
  } else {
    sample.selfillumState = ViewModelEffectState::Fallback;
  }
  sample.selfillumReason = !fx.shaderReady
    ? std::string("the viewmodel pixel shader is not ready")
    : (fx.selfillum.reason.empty() ? std::string("no selfillum was read")
                                   : fx.selfillum.reason);

  sample.texturesUploaded = static_cast<std::uint32_t>(viewModelTexturesUploaded_);
  sample.texturesReused = static_cast<std::uint32_t>(viewModelTexturesReused_);
  return sample;
}

bool Renderer::uploadViewModelBones(const std::vector<std::array<float, 16>>& boneMatrices) {
  FrameScopedTimer uploadScope(frameTimingEnabled_, frameTimingFreq_, frameTimingStats_.uploadViewModelBoneMs);
  viewModelBoneUploadCount_ = 0;
  if (boneMatrices.empty() || !device_ || !context_) return false;
  // Same rule as the entity buffer: one non-finite matrix turns the weapon into
  // a smear and names no bone, so the upload is refused instead.
  for (const auto& matrix : boneMatrices) {
    for (const float element : matrix) {
      if (!std::isfinite(element)) { lastError_ = E_INVALIDARG; return false; }
    }
  }
  if (!viewModelBoneBuffer_ || viewModelBoneCapacity_ < boneMatrices.size()) {
    viewModelBoneView_.Reset();
    viewModelBoneBuffer_.Reset();
    D3D11_BUFFER_DESC description{};
    const auto capacity = std::max(boneMatrices.size(), std::size_t{128});
    // The shader reads this table as `StructuredBuffer<float4>` -- four elements
    // per bone -- so the structure stride is one float4, not one matrix. The
    // bytes are identical either way; only the stride tells the shader how to
    // find bone N, and a 64-byte stride with a 16-byte element type would make
    // every bone after the first one read the wrong 16 floats.
    description.ByteWidth = static_cast<UINT>(capacity * sizeof(std::array<float, 16>));
    description.Usage = D3D11_USAGE_DYNAMIC;
    description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    description.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    description.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    description.StructureByteStride = sizeof(float) * 4;
    if (FAILED(device_->CreateBuffer(&description, nullptr, viewModelBoneBuffer_.ReleaseAndGetAddressOf()))) {
      return false;
    }
    D3D11_SHADER_RESOURCE_VIEW_DESC view{};
    view.Format = DXGI_FORMAT_UNKNOWN;
    view.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    view.Buffer.FirstElement = 0;
    view.Buffer.NumElements = static_cast<UINT>(capacity * 4);
    if (FAILED(device_->CreateShaderResourceView(viewModelBoneBuffer_.Get(), &view,
        viewModelBoneView_.ReleaseAndGetAddressOf()))) {
      viewModelBoneBuffer_.Reset();
      return false;
    }
    viewModelBoneCapacity_ = capacity;
  }
  D3D11_MAPPED_SUBRESOURCE mapped{};
  if (!viewModelBoneBuffer_ || FAILED(context_->Map(viewModelBoneBuffer_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)) || !mapped.pData) return false;
  std::memcpy(mapped.pData, boneMatrices.data(), boneMatrices.size() * sizeof(std::array<float, 16>));
  context_->Unmap(viewModelBoneBuffer_.Get(), 0);
  viewModelBoneUploadCount_ = boneMatrices.size();
  return true;
}

std::string Renderer::viewModelAnimationInput() const {
  // The EFFECT, not the last request and not the last upload. This used to key on
  // viewModelBoneUploadCount_, which was a stable statement while the table was
  // uploaded exactly once at startup; T2.5 re-uploads it on every scene update,
  // and a frame that applies no pose would otherwise report the previous frame's
  // upload -- `animationInput=bones:45` next to `skinning=0`, an effect reading
  // claiming an effect that did not happen. viewModelEffectiveBoneCount_ is reset
  // at the top of every drawViewModel, so it answers "did the pass skin, just
  // now". When it did not, the caller's own contract reading explains why.
  if (viewModelEffectiveBoneCount_ > 0) {
    return "bones:" + std::to_string(viewModelBoneUploadCount_);
  }
  return viewModelState_.animationStatus.empty()
    ? std::string("missing") : viewModelState_.animationStatus;
}

void Renderer::setViewModelState(const ViewModelDrawState& state) {
  viewModelState_ = state;
  viewModelState_.fov = clampViewModelFov(state.fov);
}

bool Renderer::drawViewModel(std::uint32_t viewportWidth, std::uint32_t viewportHeight,
                             const DirectX::XMFLOAT4X4* gameplayFxWorldMvp) {
  viewModelMvp_.fill(0.0f);
  // Cleared before every early return, so a refusal this frame cannot leave the
  // previous frame's count behind and read as "it skinned".
  viewModelEffectiveBoneCount_ = 0;
  // Same rule for the framing numbers: a frame that did not draw must not report
  // the last frame's distance as if it had solved for one.
  viewModelFramePlanes_.fill(0.0f);
  viewModelProjection_.fill(0.0f);
  // The weapon body's readings are reset together with the arms': an early
  // return below is the whole pass being off, and the body must not keep the
  // previous frame's reason (or centre) as if this frame had produced it.
  viewModelWeaponCenterClip_.fill(0.0f);
  // Same rule for the two grip anchors. The residual's "not measured" value is
  // -1 rather than 0: a frame in which no body drew compared nothing, and 0.0
  // would read as "the anchors coincide".
  viewModelGripArmsWorld_.fill(0.0f);
  viewModelGripWeaponWorld_.fill(0.0f);
  viewModelGripResidual_ = -1.0f;
  // N18 P2: the arms' world matrix and the grip frames it carried belong to the
  // arms pass, and the weapon body pass after it reads them. A frame that never
  // reached the arms draw must not leave the previous frame's skeleton in place
  // for the body to ride, so they are cleared with the other readings -- and the
  // body's own placement readings with them.
  viewModelArmsWorld_.fill(0.0f);
  viewModelArmsWorldValid_ = false;
  viewModelArmGripBoneWorld_.fill(0.0f);
  viewModelArmGripBoneValid_ = false;
  // The name is what the trace prints beside `bone-missing`; it belongs to the
  // frame that carried the bone, so it goes with the validity flag. Left behind,
  // it would name a bone from an earlier arms pass on a frame that had none.
  viewModelGripBoneName_.clear();
  viewModelArmGripHandWorld_.fill(0.0f);
  viewModelArmGripHandValid_ = false;
  viewModelWeaponAttachSource_ = "none";
  viewModelWeaponAttachWorld_.fill(0.0f);
  viewModelWeaponAttachHandDistance_ = -1.0f;
  viewModelWeaponDrawReason_ = "the pass did not draw";
  if (!context_) { viewModelDrawReason_ = "the renderer has no device context"; return false; }
  if (!viewModelState_.enabled) {
    viewModelDrawReason_ = viewModelState_.reason.empty()
      ? std::string("no viewmodel was requested") : viewModelState_.reason;
    return false;
  }
  if (!viewModelVertexBuffer_ || viewModelVertexCount_ < 3) {
    viewModelDrawReason_ = "no viewmodel mesh is uploaded";
    return false;
  }
  if (!viewModelVertexShader_ || !viewModelPixelShader_ || !viewModelInputLayout_
      || !viewModelConstants_ || !viewModelDepthStencilState_) {
    viewModelDrawReason_ = "the viewmodel pipeline did not build";
    return false;
  }
  // Skinning is all-or-nothing. The plan refuses a partial guess, so when the
  // caller asked for skinning but the bone table cannot cover the skeleton, the
  // pass draws the bind pose and says so instead of skinning with a short table.
  std::uint32_t effectiveBoneCount = 0;
  std::string skinNote;
  if (viewModelState_.skinningEnabled && viewModelState_.boneCount > 0) {
    if (!viewModelBoneView_ || viewModelBoneUploadCount_ < viewModelState_.boneCount) {
      skinNote = "skinning was requested but the bone table covers "
        + std::to_string(viewModelBoneUploadCount_) + " of "
        + std::to_string(viewModelState_.boneCount) + " bones; drawing the bind pose";
    } else {
      effectiveBoneCount = viewModelState_.boneCount;
    }
  }
  viewModelEffectiveBoneCount_ = effectiveBoneCount;

  using namespace DirectX;
  // CONVENTION. Every 3x4 in this pass is the Source `matrix3x4_t` layout --
  // row-major, translation in column 3 -- and every one of them is applied the
  // column-vector way, `v' = M * v`. That is the layout `mstudioattachment_t::
  // local` itself uses, so the attachment matrix needs no reinterpretation.
  //
  // The chain the plan asks for is attachment local -> owning bone model space ->
  // ViewModel model space (A) -> hand (H) -> camera space (T). Column-vector
  // composition applies the rightmost factor first, so the product is T * H * A.
  //
  // The shader consumes `mul(local, mvp)`, which is the row-vector product, so
  // the assembled 3x4 is transposed on its way into the XMMATRIX below. Getting
  // this wrong is not a small error: the first version used the row-vector
  // formula for the centre, multiplied in the row-vector order and then dropped
  // the translation entirely by leaving the XMMATRIX's last row at (0,0,0,1).
  // The mesh centre landed at clip w = -467 -- behind the camera -- while the
  // pass reported `drawn=1`.
  const std::array<float, 12> attachment = viewModelState_.attachmentValid
    ? viewModelState_.attachmentTransform : identity34();
  const std::array<float, 12> hand = viewModelState_.handTransform;
  const std::array<float, 12> attachmentHand = multiply34(hand, attachment);
  // The model's own origin is not its centre, and T is applied last, so the
  // translation is solved for "the mesh centre lands where the weapon should sit"
  // rather than guessed at.
  const float cx = viewModelMeshCenter_[0];
  const float cy = viewModelMeshCenter_[1];
  const float cz = viewModelMeshCenter_[2];
  const float centerX = attachmentHand[0] * cx + attachmentHand[1] * cy + attachmentHand[2] * cz + attachmentHand[3];
  const float centerY = attachmentHand[4] * cx + attachmentHand[5] * cy + attachmentHand[6] * cz + attachmentHand[7];
  const float centerZ = attachmentHand[8] * cx + attachmentHand[9] * cy + attachmentHand[10] * cz + attachmentHand[11];
  // Distance and offsets are in the model's own units, taken from its own radius.
  // A fixed small offset would put a tens-of-units Source model behind the near
  // plane, which is how the first version drew and changed no pixels.
  const float radius = std::max(viewModelMeshRadius_, 1e-3f);
  const float distance = radius * 2.2f;
  // ---- CA-04 + N18 (task-25): the camera this composite is drawn through ----
  // Resolved once, here, because three consumers have to agree: the framing
  // solve below turns the angle into a placement on the pane, and the arms' and
  // the body's projections turn it into clip space. Solving the angle twice is
  // how the placement and the picture end up describing two different cameras.
  //
  // Both switches off -> `viewModelVerticalFov` is the state's own angle and
  // `projectionPlanes` holds the two expressions that were inline further down,
  // evaluated in the same order, so the off path is unchanged.
  //
  // CA-04: while `viewModelSourceFov` is on, `viewModelState_.fov` is a Source
  // horizontal angle at the 4:3 reference aspect ([S] clientmode_tf.cpp:622,
  // view.cpp:1127-1136) and gets converted to the vertical angle the projection
  // helper takes. N18: while `viewModelUnifiedProjection` is on, the planes
  // cover the body as well, so both Draws write comparable depth.
  const float viewModelVerticalFov = settings_.viewModelSourceFov
    ? resolveViewModelVerticalFov(settings_.viewModelSourceFovDegrees) : viewModelState_.fov;
  // The same three conditions the body's own gate below tests, in the same order
  // (enabled, buffer uploaded, three vertices). Predicting it more loosely would
  // widen the near plane for a body that then does not draw, which would change
  // the arms' depth mapping for nothing.
  const bool weaponBodyWillDraw = viewModelWeaponState_.enabled
    && viewModelWeaponVertexBuffer_.Get() != nullptr && viewModelWeaponVertexCount_ >= 3u;
  const bool matchingGrip = weaponBodyWillDraw && viewModelWeaponState_.weaponPreferMatchingGrip
    && viewModelState_.gripBoneValid && viewModelWeaponState_.gripBoneValid
    && viewModelState_.gripBoneName == viewModelWeaponState_.gripBoneName;
  const bool weaponBoneMerged = weaponBodyWillDraw && viewModelWeaponState_.skinningEnabled
    && viewModelWeaponState_.boneCount > 0
    && viewModelWeaponState_.skinBoneOffset <= viewModelBoneUploadCount_
    && viewModelWeaponState_.boneCount <= viewModelBoneUploadCount_ - viewModelWeaponState_.skinBoneOffset;
  const bool sourceCameraSpace = matchingGrip || weaponBoneMerged;
  const bool unifiedProjection = settings_.viewModelUnifiedProjection || sourceCameraSpace;
  const ViewModelProjectionPlanes projectionPlanes = resolveViewModelProjectionPlanes(
    viewModelVerticalFov, radius, distance, weaponBodyWillDraw,
    std::max(viewModelWeaponMeshRadius_, 1e-3f), unifiedProjection);
  // N18 framing. The mesh centre is placed at a chosen point ON THE PANE, not on
  // the eye's forward axis: a first-person weapon belongs in the lower right
  // corner, and that is a statement about the picture, not about the model. The
  // two numbers are NDC (x grows to the right, y grows up, both -1..1) and the
  // pane's own FOV and aspect solve them back into camera-space offsets, so a
  // window resize moves the composition with the pane instead of sliding the
  // weapon off it, and a bigger model does not need a different constant.
  //
  // Measured before this change (v_scattergun_scout, 1264x681, fov 90): the
  // offsets below were radius-scaled (0.30r right, 0.22r down) and put the
  // centre at ndc=(-0.072,-0.096) -- the middle of the frame. The distance stays
  // at 2.2r, which is the pass's own near-plane solve and is asserted by the
  // presentation gate; only the placement inside the picture moves here.
  constexpr float kViewModelFramingNdcX = 0.40f;   // + = right of the pane
  constexpr float kViewModelFramingNdcY = -0.62f;  // - = below the pane centre
  const std::uint32_t framingWidth = viewportWidth != 0u ? viewportWidth : width_;
  const std::uint32_t framingHeight = viewportHeight != 0u ? viewportHeight : height_;
  const float framingAspect = framingHeight == 0 ? 1.0f
    : static_cast<float>(framingWidth) / static_cast<float>(framingHeight);
  // CA-04: the SAME angle the projection below is built with, not the raw
  // setting -- a placement solved against a 54-degree tangent and drawn through a
  // 41.8-degree projection would slide the weapon off the pane corner it was
  // composed into.
  const float framingTanHalfFov = std::tan(XMConvertToRadians(viewModelVerticalFov) * 0.5f);
  // The projection below negates clip x when the horizontal flip correction is
  // on, so a camera-space offset towards the right of the pane renders on the
  // left; the sign is carried here so the composition is the same in both modes.
  const float framingScreenSign = horizontalFlipCorrectionEnabled() ? -1.0f : 1.0f;
  const float rightOffset = framingScreenSign * kViewModelFramingNdcX
    * framingTanHalfFov * framingAspect * distance;
  const float downOffset = kViewModelFramingNdcY * framingTanHalfFov * distance;
  const float targetX = frameEye_[0] + frameForward_[0] * distance
    + frameRight_[0] * rightOffset + frameUp_[0] * downOffset;
  const float targetY = frameEye_[1] + frameForward_[1] * distance
    + frameRight_[1] * rightOffset + frameUp_[1] * downOffset;
  const float targetZ = frameEye_[2] + frameForward_[2] * distance
    + frameRight_[2] * rightOffset + frameUp_[2] * downOffset;
  viewModelPlacementTarget_ = { targetX, targetY, targetZ };
  const auto placement = translation34(targetX - centerX, targetY - centerY, targetZ - centerZ);
  auto world = multiply34(placement, attachmentHand);
  if (sourceCameraSpace) {
    // Source viewmodel axes are forward, left, up. The LH view's right
    // column corresponds to Source's left before the projection flip.
    const float handSign = viewModelState_.leftHand ? -1.0f : 1.0f;
    const auto& view = frameView_.m;
    world = {
      view[0][2], handSign * view[0][0], view[0][1], frameEye_[0],
      view[1][2], handSign * view[1][0], view[1][1], frameEye_[1],
      view[2][2], handSign * view[2][0], view[2][1], frameEye_[2],
    };
    viewModelPlacementTarget_ = {
      world[0] * cx + world[1] * cy + world[2] * cz + world[3],
      world[4] * cx + world[5] * cy + world[6] * cz + world[7],
      world[8] * cx + world[9] * cy + world[10] * cz + world[11],
    };
  }
  // N18 P2: publish the arms' own world matrix and the grip frames this state
  // carried, for the weapon body pass that runs later in this same draw. The
  // framing placement is already folded into `world`, so the body inherits the
  // arms' framing instead of running a second solve that could disagree with it.
  viewModelArmsWorld_ = world;
  viewModelArmsWorldValid_ = true;
  viewModelArmGripBoneValid_ = viewModelState_.gripBoneValid;
  if (viewModelArmGripBoneValid_) {
    viewModelArmGripBoneWorld_ = viewModelState_.gripBoneWorld;
    viewModelGripBoneName_ = viewModelState_.gripBoneName;
  }
  viewModelArmGripHandValid_ = viewModelState_.gripHandValid;
  if (viewModelArmGripHandValid_) viewModelArmGripHandWorld_ = viewModelState_.gripHandWorld;
  // N18: the point the arms are actually held by. The attachment's origin (the
  // hand, for `weapon_bone`) goes through the hand transform and then through
  // the same placement the mesh centre went through. `placement` is a pure
  // translation, so the product's translation column is that translation plus
  // the attachment origin -- no rotation to fold in. This is the anchor the
  // weapon body's own anchor is measured against.
  viewModelGripArmsWorld_ = {
    attachmentHand[3] + placement[3],
    attachmentHand[7] + placement[7],
    attachmentHand[11] + placement[11] };

  // Transposed into the row-vector form the shader multiplies with: the basis
  // becomes the rows and the translation moves to the last row, which is where
  // `mul(float4, float4x4)` reads it.
  const XMMATRIX worldMatrix(
    world[0], world[4], world[8], 0.0f,
    world[1], world[5], world[9], 0.0f,
    world[2], world[6], world[10], 0.0f,
    world[3], world[7], world[11], 1.0f);
  const XMMATRIX view = XMLoadFloat4x4(&frameView_);
  // N18: the pane's aspect, solved above together with the framing so the two
  // cannot disagree about which pane they are placing for. A split frame draws
  // two panes on one surface; the window aspect would stretch the weapon into
  // the half it is not drawn in (and squash it in the half it is).
  const float aspect = framingAspect;

  // Its own projection -- or, with N18's unified switch on, the composite's:
  // one near, one far, one FOV for two Draws into one depth buffer. Off, these
  // are the two expressions that were here before (radius * 0.05, distance +
  // radius * 4) and the state's own angle.
  const float nearPlane = projectionPlanes.nearPlane;
  const float farPlane = projectionPlanes.farPlane;
  XMMATRIX projection = XMMatrixPerspectiveFovLH(
    XMConvertToRadians(projectionPlanes.verticalFov), aspect, nearPlane, farPlane);
  // Same horizontal flip as the world pass: the weapon is drawn in world space
  // through frameView_, so without this it would sit on the wrong side of a
  // corrected world.
  if (horizontalFlipCorrectionEnabled()) projection.r[0] = XMVectorNegate(projection.r[0]);
  const XMMATRIX mvp = worldMatrix * view * projection;
  viewModelFramePlanes_ = { nearPlane, farPlane, distance, radius };
  // {verticalFov, near, far, aspect} of this draw. The angle the matrices were
  // BUILT with, not the setting they were derived from: a capture that only read
  // the setting could not tell a conversion that ran from one that did not.
  viewModelProjection_ = { projectionPlanes.verticalFov, nearPlane, farPlane, aspect };

  // Where the *mesh centre* ends up, through the same matrix the shader is
  // handed. `drawn=1` alone cannot distinguish "on screen" from "issued a draw
  // the rasteriser discarded", which is the failure this pass already had once.
  // It has to be the mesh centre, not the placement point: the placement point is
  // already in world space, so running it through `worldMatrix` applies the
  // placement a second time and reports a position the weapon never occupies.
  {
    const XMVECTOR centre = XMVectorSet(cx, cy, cz, 1.0f);
    const XMVECTOR clip = XMVector4Transform(centre, mvp);
    viewModelCenterClip_ = { XMVectorGetX(clip), XMVectorGetY(clip), XMVectorGetZ(clip), XMVectorGetW(clip) };
    const XMVECTOR viewSpace = XMVector4Transform(centre, worldMatrix * view);
    viewModelCenterViewSpace_ = { XMVectorGetX(viewSpace), XMVectorGetY(viewSpace), XMVectorGetZ(viewSpace) };
  }

  ViewModelConstantsData constants{};
  XMStoreFloat4x4(&constants.mvp, mvp);
  constants.tint = XMFLOAT4(viewModelState_.tint[0], viewModelState_.tint[1],
    viewModelState_.tint[2], viewModelState_.tint[3] * viewModelState_.cloakOpacity);
  ID3D11BlendState* cloakBlend = viewModelState_.cloakOpacity < 1.0f
    ? viewModelAlphaBlendState_.Get() : nullptr;
  constants.skinInfo = XMFLOAT4(static_cast<float>(effectiveBoneCount), 0.0f, 0.0f, 0.0f);
  // ---- T2 (2026-10-14): the advanced-material constants --------------------
  // The same `view` the mvp was built from, so the shader's view-space normal
  // and the highlight derived from it belong to the camera that drew this frame
  // rather than to a second camera reconstructed in the shader.
  XMStoreFloat4x4(&constants.viewMatrix, view);
  const auto& effects = viewModelMaterialEffects_;
  // A branch runs only when the material parsed AND the shader compiled. The
  // shaderReady flag is the caller's answer to "did the pixel shader build",
  // which is the one fact this function cannot see: a shader that failed to
  // compile is a fallback for all three effects at once.
  const bool phongOn = effects.shaderReady && effects.phong.declared && effects.phong.parsed;
  const bool bumpOn = effects.shaderReady && effects.bump.declared && effects.bump.parsed
    && viewModelBumpBound_;
  const bool selfillumOn = effects.shaderReady && effects.selfillum.declared
    && effects.selfillum.parsed;
  constants.phongParams = XMFLOAT4(effects.phong.exponent, effects.phong.boost,
    effects.phong.fresnel[0], effects.phong.fresnel[1]);
  constants.phongTint = XMFLOAT4(effects.phong.tint[0], effects.phong.tint[1],
    effects.phong.tint[2], 1.0f);
  constants.phongFeatures = XMFLOAT4(phongOn ? 1.0f : 0.0f,
    effects.phong.tintDeclared ? 1.0f : 0.0f, 0.0f, 0.0f);
  constants.bumpFeatures = XMFLOAT4(bumpOn ? 1.0f : 0.0f,
    effects.bump.alphaEnvMapMask ? 1.0f : 0.0f, 0.0f, 0.0f);
  constants.selfillumFeatures = XMFLOAT4(selfillumOn ? 1.0f : 0.0f,
    effects.selfillum.maskFromAlpha ? 1.0f : 0.0f, 0.0f, 0.0f);
  constants.selfillumTint = XMFLOAT4(effects.selfillum.tint[0], effects.selfillum.tint[1],
    effects.selfillum.tint[2], 1.0f);
  // P4 (2026-11-22): the first-person uber / crit glow; 0 strength is identity.
  constants.effectOverlay = XMFLOAT4(viewModelState_.effectOverlay[0], viewModelState_.effectOverlay[1],
    viewModelState_.effectOverlay[2], viewModelState_.effectOverlay[3]);
  constants.effectOverlayParams = XMFLOAT4(viewModelState_.effectOverlayParams[0], viewModelState_.effectOverlayParams[1],
    viewModelState_.effectOverlayParams[2], viewModelState_.effectOverlayParams[3]);
  XMStoreFloat4x4(reinterpret_cast<XMFLOAT4X4*>(viewModelMvp_.data()), mvp);
  // The three per-range counters are reset here, at the top of the pass, so a
  // frame that draws nothing cannot inherit the previous frame's counts. The
  // texture-upload counter above is deliberately NOT reset: it is a whole-run
  // reading and a per-frame reset would hide a pass that rebuilds every frame.
  viewModelPhongAppliedRanges_ = 0;
  viewModelBumpAppliedRanges_ = 0;
  viewModelSelfillumAppliedRanges_ = 0;
  viewModelPhongFallbackRanges_ = 0;
  viewModelBumpFallbackRanges_ = 0;
  viewModelSelfillumFallbackRanges_ = 0;

  const auto weaponBoneOffset = viewModelWeaponState_.skinBoneOffset;
  const auto weaponBoneCount = viewModelWeaponState_.boneCount;
  bool weaponSkinned = false;
  XMMATRIX weaponMvp = XMMatrixIdentity();
  viewModelWeaponFramePlanes_.fill(0.0f);
  viewModelWeaponProjectionFov_ = 0.0f;
  if (weaponBodyWillDraw) {
    const float weaponRadius = std::max(viewModelWeaponMeshRadius_, 1e-3f);
    const std::array<float, 12> weaponAttachment = viewModelWeaponState_.attachmentValid
      ? viewModelWeaponState_.attachmentTransform : identity34();
    const std::array<float, 12> weaponAttachmentHand =
      multiply34(viewModelWeaponState_.handTransform, weaponAttachment);
    const float wcx = viewModelWeaponMeshCenter_[0];
    const float wcy = viewModelWeaponMeshCenter_[1];
    const float wcz = viewModelWeaponMeshCenter_[2];
    // The body's own anchor, through its own chain: an attachment origin when the
    // model carries one, its own origin otherwise. -- which is every shipped
    // weapon world model measured so far (`attachment=-` on c_sniperrifle and
    // c_pro_rifle): the origin is the only point those files define.
    const std::array<float, 3> weaponAnchorModel = viewModelWeaponState_.attachmentValid
      ? std::array<float, 3>{ weaponAttachment[3], weaponAttachment[7], weaponAttachment[11] }
      : std::array<float, 3>{ 0.0f, 0.0f, 0.0f };
    const float weaponAnchorHandX = weaponAttachmentHand[0] * weaponAnchorModel[0]
      + weaponAttachmentHand[1] * weaponAnchorModel[1]
      + weaponAttachmentHand[2] * weaponAnchorModel[2] + weaponAttachmentHand[3];
    const float weaponAnchorHandY = weaponAttachmentHand[4] * weaponAnchorModel[0]
      + weaponAttachmentHand[5] * weaponAnchorModel[1]
      + weaponAttachmentHand[6] * weaponAnchorModel[2] + weaponAttachmentHand[7];
    const float weaponAnchorHandZ = weaponAttachmentHand[8] * weaponAnchorModel[0]
      + weaponAttachmentHand[9] * weaponAnchorModel[1]
      + weaponAttachmentHand[10] * weaponAnchorModel[2] + weaponAttachmentHand[11];
    // The placement is now whatever puts that anchor where the arms' grip already
    // is, so the residual the gate reads is zero by construction and any non-zero
    // value is a real regression.
    const auto weaponPlacement = translation34(
      viewModelGripArmsWorld_[0] - weaponAnchorHandX,
      viewModelGripArmsWorld_[1] - weaponAnchorHandY,
      viewModelGripArmsWorld_[2] - weaponAnchorHandZ);
    std::array<float, 12> weaponWorld = multiply34(weaponPlacement, weaponAttachmentHand);
    // N18 P2: the A/B placement. In `bone` mode the body rides the arms' own
    // `weapon_bone` frame instead of the attachment anchor: the arms' world
    // matrix times that grip frame, the same rigid transform the third-person
    // attach path uses. The two branches differ by that one transform -- mesh,
    // material, sequence and skinning state above are shared -- so a same-tick
    // A/B pair isolates the placement.
    //
    // The frame is usable only when the arms pass ran and its state carried the
    // bone (a model with no `weapon_bone` carries none); otherwise the
    // attachment placement stays and the reading says `bone-missing`, rather
    // than letting a body drawn at the model origin pass for a bone-placed one.
    weaponSkinned = weaponBoneMerged && viewModelArmsWorldValid_;
    if (weaponSkinned && viewModelArmsWorldValid_) {
      // Merged weapon bones already place the mesh in arms model space (including
      // dual-hand weapons like Heavy boxing gloves / Holiday Punch / Fists of Steel
      // that bind to bip_hand_L / bip_hand_R rather than weapon_bone).
      weaponWorld = viewModelArmsWorld_;
      if (viewModelArmGripBoneValid_) {
        const auto gripWorld = multiply34(viewModelArmsWorld_, viewModelArmGripBoneWorld_);
        viewModelGripArmsWorld_ = {gripWorld[3], gripWorld[7], gripWorld[11]};
      }
      viewModelWeaponAttachSource_ = "bone-merge";
    } else if (matchingGrip && viewModelArmsWorldValid_ && viewModelArmGripBoneValid_) {
      const auto gripWorld = multiply34(viewModelArmsWorld_, viewModelArmGripBoneWorld_);
      weaponWorld = multiply34(gripWorld, viewModelWeaponState_.gripBoneInverseBind);
      viewModelGripArmsWorld_ = {gripWorld[3], gripWorld[7], gripWorld[11]};
      viewModelWeaponAttachSource_ = "bone-bind";
    } else if (viewModelWeaponState_.weaponAttachBone) {
      if (viewModelArmsWorldValid_ && viewModelArmGripBoneValid_) {
        weaponWorld = multiply34(viewModelArmsWorld_, viewModelArmGripBoneWorld_);
        viewModelWeaponAttachSource_ = "bone";
      } else {
        viewModelWeaponAttachSource_ = "bone-missing";
      }
    } else {
      viewModelWeaponAttachSource_ = "attachment";
    }
    // The two P2 readings, taken from whichever placement won. `gripToHand` is the
    // upstream `GRIP_DISTANCE` check on the frame closest to this body -- its
    // origin to the arms' hand. No hand frame leaves it at -1, which reads as
    // "not measured", not as "zero".
    viewModelWeaponAttachWorld_ = {
      weaponWorld[3], weaponWorld[7], weaponWorld[11] };
    // The same anchor through the finished placement: the measured grip. It is
    // read back rather than assumed, so a regression in the placement above shows
    // up here as a non-zero residual instead of hiding.
    viewModelGripWeaponWorld_ = {
      weaponWorld[0] * weaponAnchorModel[0] + weaponWorld[1] * weaponAnchorModel[1]
        + weaponWorld[2] * weaponAnchorModel[2] + weaponWorld[3],
      weaponWorld[4] * weaponAnchorModel[0] + weaponWorld[5] * weaponAnchorModel[1]
        + weaponWorld[6] * weaponAnchorModel[2] + weaponWorld[7],
      weaponWorld[8] * weaponAnchorModel[0] + weaponWorld[9] * weaponAnchorModel[1]
        + weaponWorld[10] * weaponAnchorModel[2] + weaponWorld[11] };
    if (matchingGrip) {
      const auto& bind = viewModelWeaponState_.gripBoneWorld;
      const auto weaponGrip = weaponSkinned
        ? multiply34(viewModelArmsWorld_, viewModelArmGripBoneWorld_)
        : multiply34(weaponWorld, bind);
      viewModelGripWeaponWorld_ = {weaponGrip[3], weaponGrip[7], weaponGrip[11]};
    }
    if (viewModelArmsWorldValid_ && viewModelArmGripHandValid_) {
      const auto handWorld = multiply34(viewModelArmsWorld_, viewModelArmGripHandWorld_);
      const float dx = viewModelGripWeaponWorld_[0] - handWorld[3];
      const float dy = viewModelGripWeaponWorld_[1] - handWorld[7];
      const float dz = viewModelGripWeaponWorld_[2] - handWorld[11];
      viewModelWeaponAttachHandDistance_ = std::sqrt(dx * dx + dy * dy + dz * dz);
    }
    {
      const float gripDx = viewModelGripArmsWorld_[0] - viewModelGripWeaponWorld_[0];
      const float gripDy = viewModelGripArmsWorld_[1] - viewModelGripWeaponWorld_[1];
      const float gripDz = viewModelGripArmsWorld_[2] - viewModelGripWeaponWorld_[2];
      viewModelGripResidual_ = std::sqrt(gripDx * gripDx + gripDy * gripDy + gripDz * gripDz);
    }
    const XMMATRIX weaponWorldMatrix(
      weaponWorld[0], weaponWorld[4], weaponWorld[8], 0.0f,
      weaponWorld[1], weaponWorld[5], weaponWorld[9], 0.0f,
      weaponWorld[2], weaponWorld[6], weaponWorld[10], 0.0f,
      weaponWorld[3], weaponWorld[7], weaponWorld[11], 1.0f);
    // N18 (task-25): with the unified switch on the body rides the arms'
    // projection -- the same near, the same far, the same FOV. The two Draws
    // write ONE depth buffer, and two (near, far) pairs map one world depth to
    // two different normalised depths, so the rasteriser then decides the
    // overlap by which matrix wrote last instead of by the geometry. Off, this
    // is the body's own solve, expression for expression as before.
    //
    // CA-04 applies to whichever angle is used: the setting is horizontal at 4:3
    // while `viewModelSourceFov` is on, and the unified path already carries the
    // arms' converted angle.
    const float weaponVerticalFov = unifiedProjection
      ? projectionPlanes.verticalFov
      : (settings_.viewModelSourceFov
          ? resolveViewModelVerticalFov(settings_.viewModelSourceFovDegrees)
          : viewModelWeaponState_.fov);
    const float weaponNear = unifiedProjection ? nearPlane
      : std::max(weaponRadius * 0.05f, 0.01f);
    const float weaponFar = unifiedProjection ? farPlane
      : distance + weaponRadius * 4.0f;
    XMMATRIX weaponProjection = XMMatrixPerspectiveFovLH(
      XMConvertToRadians(weaponVerticalFov), aspect, weaponNear, weaponFar);
    if (horizontalFlipCorrectionEnabled()) weaponProjection.r[0] = XMVectorNegate(weaponProjection.r[0]);
    weaponMvp = weaponWorldMatrix * view * weaponProjection;
    // {near, far, distance, radius} of the body's own draw. The N18 acceptance
    // is a comparison between this pair and the arms' pair, so both have to be
    // readings of the draw that happened rather than of the solve that intended
    // it.
    viewModelWeaponFramePlanes_ = { weaponNear, weaponFar, distance, weaponRadius };
    viewModelWeaponProjectionFov_ = weaponVerticalFov;
    {
      const XMVECTOR centre = XMVectorSet(wcx, wcy, wcz, 1.0f);
      const XMVECTOR clip = XMVector4Transform(centre, weaponMvp);
      viewModelWeaponCenterClip_ = { XMVectorGetX(clip), XMVectorGetY(clip),
        XMVectorGetZ(clip), XMVectorGetW(clip) };
    }
  }
  if (gameplayFxWorldMvp) {
    DirectX::XMFLOAT2 muzzleNdc{};
    const DirectX::XMFLOAT2* muzzle = nullptr;
    if (weaponBodyWillDraw && viewModelWeaponState_.healingBeamOwner > 0) {
      const auto& point = viewModelWeaponState_.healingMuzzle;
      const XMVECTOR clip = XMVector4Transform(XMVectorSet(point[0], point[1], point[2], 1.0f), weaponMvp);
      const float w = XMVectorGetW(clip);
      if (w > 0.0f) {
        muzzleNdc = {XMVectorGetX(clip) / w, XMVectorGetY(clip) / w};
        if (std::isfinite(muzzleNdc.x) && std::isfinite(muzzleNdc.y)) muzzle = &muzzleNdc;
      }
    }
    drawGameplayFxPass(*gameplayFxWorldMvp, muzzle);
  }

  // The pass's own depth policy. Depth is cleared first, so the weapon is drawn
  // over the map it is standing in rather than being clipped by it -- the world
  // depth state cannot express that, which is why this pass does not use it.
  if (depthStencilView_) {
    context_->ClearDepthStencilView(depthStencilView_.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
    // U4 step 2b: this is a depth clear too, and the budget trace counts every
    // one of them, not just the frame-start clear -- the ViewModel pass clears the
    // whole surface a second time, which is exactly the cost a PIP->four-window
    // budget has to be able to see before it can argue one.
    ++paneDepthClears_;
  }
  context_->OMSetDepthStencilState(viewModelDepthStencilState_.Get(), 0);
  context_->RSSetState(viewModelRasterizerState_.Get());
  const UINT stride = sizeof(EntityModelGpuVertex), offset = 0;
  auto* buffer = viewModelVertexBuffer_.Get();
  context_->IASetInputLayout(viewModelInputLayout_.Get());
  context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  context_->IASetVertexBuffers(0, 1, &buffer, &stride, &offset);
  context_->VSSetShader(viewModelVertexShader_.Get(), nullptr, 0);
  auto* constantsBuffer = viewModelConstants_.Get();
  context_->VSSetConstantBuffers(0, 1, &constantsBuffer);
  context_->PSSetShader(viewModelPixelShader_.Get(), nullptr, 0);
  context_->PSSetConstantBuffers(0, 1, &constantsBuffer);
  // T105: the model lighting block at PIXEL b1 -- free in this stage, which
  // bound nothing but b0 until now. The buffer is created once at renderer
  // init and is never null; what selects the off path is lightingParams.x,
  // which buildModelLightingConstants() writes as 0 unless the switch is on.
  // With x = 0 both arms below fall through and the weapon shades with the
  // hardcoded direction, byte for byte as before.
  ID3D11Buffer* lightingBuffer = modelLightingConstants_.Get();
  if (lightingBuffer && daViewModelMap_) {
    auto lighting = buildModelLightingConstants();
    float eye[3];
    if (cameraEyeMapWorld(eye[0], eye[1], eye[2])) {
      BspLeafAmbientCube cube;
      if (BspParser::leafAmbientAt(*daViewModelMap_, eye[0], eye[1], eye[2], cube)) {
        for (int face = 0; face < 6; ++face) {
          lighting.ambientCube[face].x = cube.color[face][0] * 255.0f;
          lighting.ambientCube[face].y = cube.color[face][1] * 255.0f;
          lighting.ambientCube[face].z = cube.color[face][2] * 255.0f;
        }
      }
      if (settings_.daModelLighting && settings_.modelWorldLights) {
        const int eyeCluster = BspParser::clusterAt(*daViewModelMap_, eye[0], eye[1], eye[2]);
        std::vector<std::uint8_t> visibleClusters;
        BspParser::readClusterVisibility(*daViewModelMap_, eyeCluster, visibleClusters);
        for (const auto& light : worldLights_.modelLights) {
          if (light.bspType == 3 || light.bspType == 5) continue;
          if (!visibleClusters.empty() && light.bspCluster >= 0) {
            const auto cluster = static_cast<std::size_t>(light.bspCluster);
            if (cluster >= visibleClusters.size() || !visibleClusters[cluster]) continue;
          }
          const auto delta = DirectX::XMVectorSet(light.position[0] - eye[0],
            light.position[1] - eye[1], light.position[2] - eye[2], 0.0f);
          const float lightDistance = DirectX::XMVectorGetX(DirectX::XMVector3Length(delta));
          if (lightDistance <= 1e-5f) continue;
          const auto toLight = DirectX::XMVectorScale(delta, 1.0f / lightDistance);
          float ratio = bspWorldLightFalloff(light.bspType, lightDistance, light.bspRadiusCutoff, light.bspAttenuation);
          if (light.bspType == 0 || light.bspType == 2) {
            const auto axis = DirectX::XMVector3Normalize(DirectX::XMVectorSet(
              light.direction[0], light.direction[1], light.direction[2], 0.0f));
            const float cosine = -DirectX::XMVectorGetX(DirectX::XMVector3Dot(toLight, axis));
            if (light.bspType == 0) ratio *= (std::max)(cosine, 0.0f);
            else if (cosine <= light.coneCosOuter) continue;
            else if (cosine < light.coneCosInner && light.coneCosInner > light.coneCosOuter) {
              ratio *= std::pow((cosine - light.coneCosOuter)
                / (light.coneCosInner - light.coneCosOuter), light.exponent);
            }
          }
          if (ratio * (std::max)({light.bspIntensity[0], light.bspIntensity[1], light.bspIntensity[2]}) < 0.0002f) continue;
          DirectX::XMFLOAT3 direction{};
          DirectX::XMStoreFloat3(&direction, toLight);
          const float directions[] = {direction.x, -direction.x, direction.y, -direction.y, direction.z, -direction.z};
          for (int face = 0; face < 6; ++face) {
            const float weight = ratio * (std::max)(0.0f, directions[face]);
            lighting.ambientCube[face].x += light.bspIntensity[0] * weight;
            lighting.ambientCube[face].y += light.bspIntensity[1] * weight;
            lighting.ambientCube[face].z += light.bspIntensity[2] * weight;
          }
        }
      }
      lighting.sunDirectionAndIntensity.w = BspParser::seesSun(*daViewModelMap_, eye) ? 1.0f : 0.0f;
    }
    context_->UpdateSubresource(lightingBuffer, 0, nullptr, &lighting, 0, 0);
  }
  context_->PSSetConstantBuffers(1, 1, &lightingBuffer);
  context_->PSSetSamplers(0, 1, sampler_.GetAddressOf());
  // t4 is always bound, even when it holds no bones: an unbound structured
  // buffer is read as garbage, not as zeros.
  auto* boneView = viewModelBoneView_.Get();
  context_->VSSetShaderResources(4, 1, &boneView);
  // t1 and t2 are bound unconditionally too, for the same reason t4 is: the
  // shader's branch is what decides whether they are sampled, and an unbound
  // sampler slot is read as garbage rather than as white. A null view here is
  // the honest "this material has no normal map", and `bumpFeatures.x` is the
  // flag that stops the branch from sampling it.
  {
    auto* bumpView = viewModelBumpView_.Get();
    auto* maskView = viewModelSelfillumMaskView_.Get();
    context_->PSSetShaderResources(1, 1, &bumpView);
    context_->PSSetShaderResources(2, 1, &maskView);
    // task-37/LT-3: t13, the diffuse warp LUT. Unconditional for the same
    // reason t1 and t2 are: lightingParams.z in the b1 block above is what
    // decides whether the shader samples it, and a slot left unbound would be
    // read as garbage on the frame z did say yes.
    auto* lightWarpView = modelLightwarpLutView_.Get();
    context_->PSSetShaderResources(13, 1, &lightWarpView);
    auto* lightWarpSampler = lightwarpClampSampler_.Get();
    context_->PSSetSamplers(3, 1, &lightWarpSampler);
  }

  // One draw per material range. A range with no cached texture for its slot is
  // the fallback: `material.x = 0` and the flat colour, which is why the
  // fallback can never be mistaken for a texture that happened to be white.
  // `viewModelDrawRanges_` empty (no range information was supplied) is the
  // whole-buffer draw this pass issued before the material chain existed, and it
  // is kept as that rather than turned into a one-range fallback: the two
  // produce the same picture, and saying so costs a branch.
  viewModelFallbackRanges_ = 0;
  viewModelBoundSlots_ = 0;
  viewModelBlendedRanges_ = 0;
  viewModelAlphaTestedRanges_ = 0;
  ID3D11ShaderResourceView* nullView = nullptr;
  if (viewModelDrawRanges_.empty()) {
    constants.material = XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f);
    context_->UpdateSubresource(viewModelConstants_.Get(), 0, nullptr, &constants, 0, 0);
    context_->PSSetShaderResources(0, 1, &nullView);
    context_->OMSetBlendState(cloakBlend, nullptr, 0xffffffffu);
    context_->Draw(viewModelVertexCount_, 0);
    viewModelFallbackRanges_ = 1;
  } else {
    std::vector<std::int32_t> boundSlots;
    for (const auto& range : viewModelDrawRanges_) {
      // T6.2: the family the caller resolved picks this range's binding. The
      // old two-way switch could only reach family 0 and the BLU shadow; the
      // variant table generalises it to whatever families the model declares,
      // with family 0 as the fallback when the selected family has no binding.
      const auto& variant = viewModelState_.skinFamily < kViewModelSkinFamilyVariants
        && !range.variants[viewModelState_.skinFamily].materialKey.empty()
        ? range.variants[viewModelState_.skinFamily]
        : range.variants[0];
      const auto& materialKey = variant.materialKey;
      const auto slot = variant.slot;
      const bool alphaTest = variant.alphaTest;
      const bool translucent = cloakBlend || variant.translucent;
      auto cached = materialKey.empty()
        ? viewModelMaterialTextures_.end()
        : viewModelMaterialTextures_.find(materialKey);
      const bool textured = cached != viewModelMaterialTextures_.end();
      constants.material = XMFLOAT4(textured ? 1.0f : 0.0f, alphaTest ? 1.0f : 0.0f, 0.0f, 0.0f);
      context_->UpdateSubresource(viewModelConstants_.Get(), 0, nullptr, &constants, 0, 0);
      if (textured) {
        auto* textureView = cached->second.Get();
        context_->PSSetShaderResources(0, 1, &textureView);
        // Alpha blending is the material's own `$translucent`, not a default.
        context_->OMSetBlendState(translucent ? viewModelAlphaBlendState_.Get() : nullptr,
          nullptr, 0xffffffffu);
        if (translucent) ++viewModelBlendedRanges_;
        if (alphaTest) ++viewModelAlphaTestedRanges_;
        // A bind served out of the cache. It counts only when a texture was
        // actually handed to the pass -- an unbound fallback range is not a
        // reuse of anything.
        ++viewModelTexturesReused_;
        if (std::find(boundSlots.begin(), boundSlots.end(), slot) == boundSlots.end()) {
          boundSlots.push_back(slot);
        }
        // T2 (2026-10-14): the per-range effect counts. Counted here, on the
        // range that is about to draw with a texture bound, so `applied` is a
        // fact about this frame's draw and not about the material's own
        // declaration. A material whose slot resolved but whose range was never
        // drawn increments nothing, which is the row the task's
        // "declared is not applied" rule exists for.
        if (phongOn) ++viewModelPhongAppliedRanges_;
        if (bumpOn) ++viewModelBumpAppliedRanges_;
        if (selfillumOn) ++viewModelSelfillumAppliedRanges_;
      } else {
        context_->PSSetShaderResources(0, 1, &nullView);
        context_->OMSetBlendState(cloakBlend, nullptr, 0xffffffffu);
        ++viewModelFallbackRanges_;
        // The flat-colour range: every advanced branch is off for it, and the
        // fallback counters are what say so rather than leaving a reader to
        // infer it from an applied count of zero.
        if (effects.phong.declared) ++viewModelPhongFallbackRanges_;
        if (effects.bump.declared) ++viewModelBumpFallbackRanges_;
        if (effects.selfillum.declared) ++viewModelSelfillumFallbackRanges_;
      }
      context_->Draw(range.vertexCount, range.firstVertex);
    }
    viewModelBoundSlots_ = boundSlots.size();
  }
  context_->PSSetShaderResources(0, 1, &nullView);
  ID3D11ShaderResourceView* noAux = nullptr;
  context_->PSSetShaderResources(1, 1, &noAux);
  context_->PSSetShaderResources(2, 1, &noAux);
  context_->OMSetBlendState(nullptr, nullptr, 0xffffffffu);

  ++viewModelDrawCount_;
  ++viewModelDrawCallCount_;
  ++viewModelArmDrawCallCount_;
  viewModelPassOrdinal_ = ++framePassOrdinal_;
  viewModelDrawReason_ = skinNote.empty() ? std::string("drawn") : skinNote;

  // ---- The weapon body: the second, independent draw request --------------
  // Same pass, same pipeline objects, same depth clear -- a second Draw with
  // its own mesh, its own measured bounds and its own transform state. The
  // depth is NOT cleared again here: the clear above is what keeps the
  // composite in front of the map, and a second clear would erase the arms the
  // first draw just wrote.
  //
  // The body is placed by the grip it shares with the arms, not by its own
  // centre. A first-person gun hangs FROM the hand: the arms' `weapon_bone`
  // attachment origin and the body's own origin are made the same world point,
  // which is what "held" means. Solving the body's mesh centre onto the arms'
  // framing target instead (the pre-N18 formula) left the two anchors apart --
  // measured at capture tick 3000 on pl_upward_f12: 50.58 units, with the arms
  // model authored feet-origin (its centre sits at y=52.05) and the body
  // authored inside its own mesh (centre (2.61,8.89) inside a 29.88 radius), so
  // the body floated beside the arm instead of hanging from it. Its own radius
  // still drives its own near and far planes, because those are about the
  // geometry actually being drawn.
  //
  // Reaching this point means the arms draw already happened (every early
  // return above is the whole pass being off -- a first-person composite that
  // cannot draw its arms does not draw a floating weapon either).
  // Reset before the branch, not inside the drawn branch: a body that is off or
  // whose mesh is missing must report zero ranges and zero bound slots rather
  // than the previous frame's, or the readings would describe a draw that did
  // not happen this frame.
  viewModelWeaponDrawnRanges_ = 0;
  viewModelWeaponTexturedRanges_ = 0;
  viewModelWeaponFallbackRanges_ = 0;
  viewModelWeaponBoundSlots_ = 0;
  viewModelWeaponMaterialKeys_.clear();
  if (!viewModelWeaponState_.enabled) {
    viewModelWeaponDrawReason_ = viewModelWeaponState_.reason.empty()
      ? std::string("no weapon body was requested") : viewModelWeaponState_.reason;
  } else if (!viewModelWeaponVertexBuffer_ || viewModelWeaponVertexCount_ < 3) {
    viewModelWeaponDrawReason_ = "no weapon body mesh is uploaded";
  } else {
    ViewModelConstantsData weaponConstants{};
    XMStoreFloat4x4(&weaponConstants.mvp, weaponMvp);
    weaponConstants.tint = XMFLOAT4(viewModelWeaponState_.tint[0], viewModelWeaponState_.tint[1],
      viewModelWeaponState_.tint[2], viewModelWeaponState_.tint[3] * viewModelWeaponState_.cloakOpacity);
    weaponConstants.skinInfo = weaponSkinned
      ? XMFLOAT4(static_cast<float>(weaponBoneCount), static_cast<float>(weaponBoneOffset), 0.0f, 0.0f)
      : XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f);
    // The weapon has its own albedo and intentionally does not inherit the
    // arms' advanced effects.
    XMStoreFloat4x4(&weaponConstants.viewMatrix, view);
    weaponConstants.phongFeatures = XMFLOAT4(0, 0, 0, 0);
    weaponConstants.bumpFeatures = XMFLOAT4(0, 0, 0, 0);
    weaponConstants.selfillumFeatures = XMFLOAT4(0, 0, 0, 0);
    // P4 (2026-11-22): the weapon body's own uber / crit glow (0 strength = identity).
    weaponConstants.effectOverlay = XMFLOAT4(viewModelWeaponState_.effectOverlay[0],
      viewModelWeaponState_.effectOverlay[1], viewModelWeaponState_.effectOverlay[2],
      viewModelWeaponState_.effectOverlay[3]);
    weaponConstants.effectOverlayParams = XMFLOAT4(viewModelWeaponState_.effectOverlayParams[0],
      viewModelWeaponState_.effectOverlayParams[1], viewModelWeaponState_.effectOverlayParams[2],
      viewModelWeaponState_.effectOverlayParams[3]);
    const auto weaponTexture = viewModelMaterialTextures_.find(viewModelWeaponState_.materialKey);
    const bool hasWeaponTexture = weaponTexture != viewModelMaterialTextures_.end();
    auto* weaponBuffer = viewModelWeaponVertexBuffer_.Get();
    context_->IASetVertexBuffers(0, 1, &weaponBuffer, &stride, &offset);
    if (viewModelWeaponDrawRanges_.empty()) {
      // No range information: the whole-buffer draw this pass issued before
      // T14, from the one material key on the state. Kept as that rather than
      // synthesised into a one-range table, because the picture is the same and
      // a caller that supplied no ranges cannot have wanted a range reading.
      weaponConstants.material = XMFLOAT4(hasWeaponTexture ? 1.0f : 0.0f,
        viewModelWeaponState_.materialAlphaTest ? 1.0f : 0.0f, 0, 0);
      context_->UpdateSubresource(viewModelConstants_.Get(), 0, nullptr, &weaponConstants, 0, 0);
      ID3D11ShaderResourceView* weaponAlbedo = hasWeaponTexture ? weaponTexture->second.Get() : nullptr;
      bindSlot0(weaponAlbedo, "weapon-single");
      if (isWorldAtlasView(lastSlot0View_)) ++weaponDrawsWithWorldAtlas_;
      context_->OMSetBlendState(cloakBlend || viewModelWeaponState_.materialTranslucent
        ? viewModelAlphaBlendState_.Get() : nullptr, nullptr, 0xffffffffu);
      context_->Draw(viewModelWeaponVertexCount_, 0);
      ++viewModelWeaponDrawnRanges_;
      if (hasWeaponTexture) {
        ++viewModelWeaponTexturedRanges_;
        viewModelWeaponBoundSlots_ = 1;
        viewModelWeaponMaterialKeys_ = weaponTexture->first;
      } else {
        ++viewModelWeaponFallbackRanges_;
      }
    } else {
      // One draw per range, each with its own material. This is the T14 fix:
      // the body's MDL names two slots for two meshes, and binding one texture
      // for the whole buffer paints the scope with the rifle's albedo.
      std::vector<std::int32_t> boundSlots;
      for (const auto& range : viewModelWeaponDrawRanges_) {
        // T6.2: the weapon body resolves its skin family the same way the arms
        // do, from the same state, so a BLU (or any other declared family)
        // weapon body is drawn with that family's own material slot instead of
        // the one-size flag the pass used to have.
        const auto& variant = viewModelWeaponState_.skinFamily < kViewModelSkinFamilyVariants
          && !range.variants[viewModelWeaponState_.skinFamily].materialKey.empty()
          ? range.variants[viewModelWeaponState_.skinFamily]
          : range.variants[0];
        const auto& materialKey = variant.materialKey;
        const auto slot = variant.slot;
        const bool alphaTest = variant.alphaTest;
        const bool translucent = cloakBlend || variant.translucent;
        auto cached = materialKey.empty()
          ? viewModelMaterialTextures_.end()
          : viewModelMaterialTextures_.find(materialKey);
        const bool textured = cached != viewModelMaterialTextures_.end();
        weaponConstants.material = XMFLOAT4(textured ? 1.0f : 0.0f,
          alphaTest ? 1.0f : 0.0f, 0.0f, 0.0f);
        context_->UpdateSubresource(viewModelConstants_.Get(), 0, nullptr, &weaponConstants, 0, 0);
        if (textured) {
          auto* textureView = cached->second.Get();
          bindSlot0(textureView, "weapon-range");
          // T19: the leak question, asked at the draw. A range drawn while a
          // world atlas is at t0 is the defect this counter exists for; the
          // gate wants it at 0 and the mutation binds the atlas here to prove
          // the number can move.
          if (isWorldAtlasView(lastSlot0View_)) ++weaponDrawsWithWorldAtlas_;
          context_->OMSetBlendState(translucent ? viewModelAlphaBlendState_.Get() : nullptr,
            nullptr, 0xffffffffu);
          ++viewModelWeaponTexturedRanges_;
          if (std::find(boundSlots.begin(), boundSlots.end(), slot) == boundSlots.end()) {
            boundSlots.push_back(slot);
          }
          if (!viewModelWeaponMaterialKeys_.empty()) viewModelWeaponMaterialKeys_ += ",";
          // The key of the SRV that was actually bound -- NOT materialKey.
          // These are the same string on a correct run, and the difference is the
          // whole point: a reading built from what the range ASKED for cannot
          // see a lookup that answered with something else. m3 in
          // weapon-material-check.sh binds the hands' atlas here while the
          // range's own key still reads correctly; only this line catches it.
          viewModelWeaponMaterialKeys_ += cached->first;
        } else {
          // The range's slot did not resolve, or --weapon flat colour emptied
          // its key. Flat colour is the control and this is the fallback; the
          // two reach the same state on purpose, so a fallback can never be
          // mistaken for a texture that happened to be white.
          bindSlot0(nullView, "weapon-range-fallback");
          context_->OMSetBlendState(cloakBlend, nullptr, 0xffffffffu);
          ++viewModelWeaponFallbackRanges_;
        }
        context_->Draw(range.vertexCount, range.firstVertex);
        ++viewModelWeaponDrawnRanges_;
      }
      viewModelWeaponBoundSlots_ = boundSlots.size();
    }
    bindSlot0(nullView, "weapon-clear");
    context_->OMSetBlendState(nullptr, nullptr, 0xffffffffu);
    ++viewModelWeaponDrawCallCount_;
    viewModelWeaponDrawReason_ = "drawn";
    if (viewModelAttachmentState_.enabled && viewModelAttachmentVertexBuffer_
        && viewModelAttachmentVertexCount_ >= 3) {
      const auto attachBoneOffset = viewModelAttachmentState_.skinBoneOffset;
      const auto attachBoneCount = viewModelAttachmentState_.boneCount;
      const bool attachSkinned = viewModelAttachmentState_.skinningEnabled
        && attachBoneCount > 0 && attachBoneOffset <= viewModelBoneUploadCount_
        && attachBoneCount <= viewModelBoneUploadCount_ - attachBoneOffset;
      ViewModelConstantsData attachConstants = weaponConstants;
      attachConstants.skinInfo = attachSkinned
        ? XMFLOAT4(static_cast<float>(attachBoneCount), static_cast<float>(attachBoneOffset), 0.0f, 0.0f)
        : weaponConstants.skinInfo;
      auto* attachBuffer = viewModelAttachmentVertexBuffer_.Get();
      context_->IASetVertexBuffers(0, 1, &attachBuffer, &stride, &offset);
      for (const auto& range : viewModelAttachmentDrawRanges_) {
        const auto& variant = viewModelAttachmentState_.skinFamily < kViewModelSkinFamilyVariants
          && !range.variants[viewModelAttachmentState_.skinFamily].materialKey.empty()
          ? range.variants[viewModelAttachmentState_.skinFamily]
          : range.variants[0];
        auto cached = variant.materialKey.empty()
          ? viewModelMaterialTextures_.end()
          : viewModelMaterialTextures_.find(variant.materialKey);
        const bool textured = cached != viewModelMaterialTextures_.end();
        attachConstants.material = XMFLOAT4(textured ? 1.0f : 0.0f,
          variant.alphaTest ? 1.0f : 0.0f, 0.0f, 0.0f);
        context_->UpdateSubresource(viewModelConstants_.Get(), 0, nullptr, &attachConstants, 0, 0);
        if (textured) {
          bindSlot0(cached->second.Get(), "weapon-attach-range");
          context_->OMSetBlendState(cloakBlend || variant.translucent
            ? viewModelAlphaBlendState_.Get() : nullptr, nullptr, 0xffffffffu);
        } else {
          bindSlot0(nullView, "weapon-attach-fallback");
          context_->OMSetBlendState(cloakBlend ? viewModelAlphaBlendState_.Get() : nullptr,
            nullptr, 0xffffffffu);
        }
        context_->Draw(range.vertexCount, range.firstVertex);
      }
      bindSlot0(nullView, "weapon-attach-clear");
      context_->OMSetBlendState(nullptr, nullptr, 0xffffffffu);
    }
  }
  if (viewModelOffhandVertexBuffer_ && viewModelOffhandVertexCount_ >= 3
      && viewModelOffhandBoneCount_ > 0 && viewModelOffhandBoneOffset_ <= viewModelBoneUploadCount_
      && viewModelOffhandBoneCount_ <= viewModelBoneUploadCount_ - viewModelOffhandBoneOffset_) {
    // Source viewmodels share the camera basis and the perspective of the weapon.
    const float handSign = viewModelState_.leftHand ? -1.0f : 1.0f;
    const auto& axes = frameView_.m;
    const XMMATRIX cameraWorld(
      axes[0][2], axes[1][2], axes[2][2], 0.0f,
      handSign * axes[0][0], handSign * axes[1][0], handSign * axes[2][0], 0.0f,
      axes[0][1], axes[1][1], axes[2][1], 0.0f,
      frameEye_[0], frameEye_[1], frameEye_[2], 1.0f);
    ViewModelConstantsData offhandConstants{};
    XMStoreFloat4x4(&offhandConstants.mvp, cameraWorld * view * projection);
    XMStoreFloat4x4(&offhandConstants.viewMatrix, view);
    offhandConstants.tint = constants.tint;
    offhandConstants.skinInfo = XMFLOAT4(static_cast<float>(viewModelOffhandBoneCount_),
      static_cast<float>(viewModelOffhandBoneOffset_), 0.0f, 0.0f);
    auto* offhandBuffer = viewModelOffhandVertexBuffer_.Get();
    context_->IASetVertexBuffers(0, 1, &offhandBuffer, &stride, &offset);
    for (const auto& range : viewModelOffhandDrawRanges_) {
      // T6.2: the offhand is part of the same viewmodel draw and answers to
      // the same resolved family as the arms and the weapon body. It used to
      // bind \`range.materialKey\` only, which left a BLU offhand on RED's
      // slot whenever the two families differ for it.
      const auto& variant = viewModelState_.skinFamily < kViewModelSkinFamilyVariants
        && !range.variants[viewModelState_.skinFamily].materialKey.empty()
        ? range.variants[viewModelState_.skinFamily]
        : range.variants[0];
      const auto cached = viewModelMaterialTextures_.find(variant.materialKey);
      const bool textured = cached != viewModelMaterialTextures_.end();
      auto* texture = textured ? cached->second.Get() : nullptr;
      offhandConstants.material = XMFLOAT4(textured ? 1.0f : 0.0f,
        variant.alphaTest ? 1.0f : 0.0f, 0.0f, 0.0f);
      context_->UpdateSubresource(viewModelConstants_.Get(), 0, nullptr, &offhandConstants, 0, 0);
      bindSlot0(texture, "offhand-range");
      context_->OMSetBlendState((cloakBlend || variant.translucent) ? viewModelAlphaBlendState_.Get() : nullptr,
        nullptr, 0xffffffffu);
      context_->Draw(range.vertexCount, range.firstVertex);
    }
    bindSlot0(nullptr, "offhand-clear");
    context_->OMSetBlendState(nullptr, nullptr, 0xffffffffu);
    if (!capturePath_.empty()) {
      std::printf("capture: viewmodel offhand vertices=%u ranges=%zu bones=%u\n",
        viewModelOffhandVertexCount_, viewModelOffhandDrawRanges_.size(), viewModelOffhandBoneCount_);
    }
  }
  // ---- CA-04 + N18 (task-25): the projection this pass actually used --------
  // Capture path only, like the world FOV line in native_renderer_frame.cpp: an
  // interactive run prints nothing new. Every field is a reading of the draw
  // that just happened. `vertical` is the angle the matrices were built with,
  // `rule` names how it was derived from `horizontal`, and the two near/far
  // pairs are what the two Draws wrote depth with. `nearEqual` is the N18
  // acceptance as one number: 1 only when the body drew AND the two near planes
  // are the same plane, which is the whole claim the unified switch makes.
  if (!capturePath_.empty()) {
    const float armsNear = viewModelFramePlanes_[0];
    const float armsFar = viewModelFramePlanes_[1];
    const float weaponNear = viewModelWeaponFramePlanes_[0];
    const float weaponFar = viewModelWeaponFramePlanes_[1];
    // The planes are zeroed at the top of the pass and only written where the
    // body drew, so a non-positive near is "no body this frame", not a 0.0 plane.
    const bool bodyDrew = weaponNear > 0.0f;
    const bool nearEqual = bodyDrew && std::fabs(armsNear - weaponNear) <= 1.0e-6f;
    const bool farEqual = bodyDrew && std::fabs(armsFar - weaponFar) <= 1.0e-6f;
    // Both sides are read from where the matrices were built, not from the two
    // settings: with the source switch on the settings are horizontal angles that
    // were each converted, and "the same setting" is not the claim being made.
    const bool fovMatch = bodyDrew
      && std::fabs(viewModelProjection_[0] - viewModelWeaponProjectionFov_) <= 1.0e-6f;
    std::printf("capture: vmfov source=%s horizontal=%.4f vertical=%.4f rule=%s"
      " unified=%d bodyDrew=%d armsNear=%.6f armsFar=%.6f weaponNear=%.6f weaponFar=%.6f"
      " nearEqual=%d farEqual=%d fovMatch=%d aspect=%.6f\n",
      settings_.viewModelSourceFov ? "settings.viewModelSourceFovDegrees" : "vertical",
      static_cast<double>(settings_.viewModelSourceFov ? settings_.viewModelSourceFovDegrees : viewModelState_.fov),
      static_cast<double>(viewModelProjection_[0]),
      settings_.viewModelSourceFov ? "sourceHorizontalFovToVertical" : "identity",
      unifiedProjection ? 1 : 0,
      bodyDrew ? 1 : 0,
      static_cast<double>(armsNear), static_cast<double>(armsFar),
      static_cast<double>(weaponNear), static_cast<double>(weaponFar),
      nearEqual ? 1 : 0, farEqual ? 1 : 0, fovMatch ? 1 : 0,
      static_cast<double>(viewModelProjection_[3]));
  }
  return true;
}

void Renderer::setViewModelWeaponState(const ViewModelDrawState& state) {
  viewModelWeaponState_ = state;
  viewModelWeaponState_.fov = clampViewModelFov(state.fov);
}

bool Renderer::uploadViewModelAttachmentMesh(const std::vector<ModelDrawVertex>& vertices,
    const std::vector<ViewModelDrawRange>& ranges) {
  if (!uploadViewModelMeshInto(device_.Get(), vertices, viewModelAttachmentVertexBuffer_,
      viewModelAttachmentVertexCount_, viewModelAttachmentMeshCenter_, viewModelAttachmentMeshRadius_)) {
    viewModelAttachmentDrawRanges_.clear();
    return false;
  }
  viewModelAttachmentDrawRanges_ = ranges;
  return true;
}

void Renderer::setViewModelAttachmentState(const ViewModelDrawState& state) {
  viewModelAttachmentState_ = state;
  viewModelAttachmentState_.fov = clampViewModelFov(state.fov);
}

} // namespace tf2::native
