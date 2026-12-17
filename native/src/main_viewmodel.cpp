#include "main_viewmodel.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <exception>
#include <system_error>
#include <utility>

#include "entity_model.h"
#include "main_internal.h"
#include "viewmodel_material.h"
#include "vmt_material.h"
#include "vtf_texture.h"

namespace tf2::native::main_internal {

// The inverse bind maps model space to the bone; transpose its rotation to
// recover the rest transform used by weapon attachments.
bool viewModelBoneRestModelMatrix(const tf2::native::ModelBone& bone,
    std::array<float, 12>& out) {
  if (!bone.poseToBoneValid) return false;
  const auto& m = bone.poseToBone;
  out = {
    m[0], m[4], m[8],
    -(m[0] * m[3] + m[4] * m[7] + m[8] * m[11]),
    m[1], m[5], m[9],
    -(m[1] * m[3] + m[5] * m[7] + m[9] * m[11]),
    m[2], m[6], m[10],
    -(m[2] * m[3] + m[6] * m[7] + m[10] * m[11]),
  };
  for (const float value : out) {
    if (!std::isfinite(value)) return false;
  }
  return true;
}

ViewModelDrawState buildViewModelDrawState(const tf2::native::ViewModelRequest& request,
    bool leftHand, bool attachToBone, bool preferMatchingGrip) {
  tf2::native::ViewModelDrawState state;
  state.fov = request.fov;
  state.leftHand = leftHand;
  state.handTransform = request.handTransform;
  // N18 P2: the placement choice travels with the state. The body pass runs
  // after the state it was built from and reads its own copy, so the command
  // line is asked exactly once, here, and never again at draw time.
  state.weaponAttachBone = attachToBone;
  state.weaponPreferMatchingGrip = preferMatchingGrip;
  state.attachmentValid = request.alignmentIndex >= 0
    && static_cast<std::size_t>(request.alignmentIndex) < request.attachments.size();
  if (state.attachmentValid) {
    const auto& attachment = request.attachments[static_cast<std::size_t>(request.alignmentIndex)];
    state.attachmentName = attachment.name;
    state.attachmentTransform = {
      attachment.axisX[0], attachment.axisY[0], attachment.axisZ[0], attachment.origin[0],
      attachment.axisX[1], attachment.axisY[1], attachment.axisZ[1], attachment.origin[1],
      attachment.axisX[2], attachment.axisY[2], attachment.axisZ[2], attachment.origin[2],
    };
  }
  // N18 P2: the arms' grip frame, in ARMS model space, and the hand frame the
  // upstream `GRIP_DISTANCE` check measures against. The name comes from the
  // same preference table the attachment alignment uses, so the bone and the
  // attachment name the same grip; a model with neither leaves the state
  // invalid and the pass keeps the attachment placement.
  if ((attachToBone || preferMatchingGrip)) {
    const auto hand = leftHand
      ? tf2::native::ViewModelHand::Left : tf2::native::ViewModelHand::Right;
    for (const auto& name : tf2::native::defaultViewModelAlignmentPreferences(hand)) {
      for (const auto& bone : request.bones) {
        if (bone.name != name) continue;
        if (viewModelBoneRestModelMatrix(bone, state.gripBoneWorld)) {
          state.gripBoneValid = true;
          state.gripBoneName = name;
          state.gripBoneInverseBind = bone.poseToBone;
        }
        break;
      }
      if (state.gripBoneValid) break;
    }
    const std::string handBoneName = leftHand ? "bip_hand_L" : "bip_hand_R";
    for (const auto& bone : request.bones) {
      if (bone.name != handBoneName) continue;
      state.gripHandValid = viewModelBoneRestModelMatrix(bone, state.gripHandWorld);
      break;
    }
  }
  return state;
}

std::vector<ViewModelDrawRange> viewModelDrawRangesFor(const tf2::native::ViewModelRequest& request,
    bool flatColor, std::int32_t slotOverride, std::uint32_t body) {
  std::vector<tf2::native::ViewModelDrawRange> ranges;
  if (!request.resources.meshReady || request.mesh.vertices.size() < 3) return ranges;
  // T6.2: resolve one binding per skin family the model declares, not just the
  // two the pass used to hard-code. Family 0 is the model's own material slot
  // (the RED reading every reader before the table saw); family k>0 goes
  // through the model's own family table, exactly the same way the draw used to
  // reach the BLU shadow at family 1. A family the table does not cover (or a
  // force-flat / slot-override run, which is a material experiment and not a
  // skin experiment) gets no binding and the draw falls back to the flat
  // colour, which is what an unresolvable slot has always done.
  const auto resolveVariant = [&](std::int32_t slot) {
    ViewModelSkinVariant variant;
    if (!flatColor && slot >= 0
        && static_cast<std::size_t>(slot) < request.materials.slots.size()) {
      const auto& materialSlot = request.materials.slots[static_cast<std::size_t>(slot)];
      if (materialSlot.pixelsDecoded && !materialSlot.vtfPath.empty()) {
        variant.slot = slot;
        variant.materialKey = materialSlot.vtfPath;
        variant.translucent = materialSlot.translucent;
        variant.alphaTest = materialSlot.alphaTest;
      }
    }
    return variant;
  };
  for (const auto& source : request.mesh.ranges) {
    if (source.bodyPart < request.bodyParts.size()) {
      const auto& bodyPart = request.bodyParts[source.bodyPart];
      if (bodyPart.modelCount > 0 && bodyPart.base > 0) {
        const std::uint32_t activeSubmodel =
          (body / static_cast<std::uint32_t>(bodyPart.base))
          % static_cast<std::uint32_t>(bodyPart.modelCount);
        if (source.model != activeSubmodel) continue;
      }
    }
    tf2::native::ViewModelDrawRange range;
    range.firstVertex = source.firstVertex;
    range.vertexCount = source.vertexCount;
    range.variants[0] = resolveVariant(slotOverride >= 0 ? slotOverride : source.materialSlot);
    const std::size_t familyCount = std::min<std::size_t>(
      request.skinFamilies.skinFamilyCount, kViewModelSkinFamilyVariants);
    for (std::size_t family = 1; family < familyCount; ++family) {
      if (slotOverride >= 0) continue;
      range.variants[family] =
        resolveVariant(request.skinFamilies.textureSlotFor(
          static_cast<std::uint32_t>(family), source.materialSlot));
    }
    range.slot = range.variants[0].slot;
    range.materialKey = range.variants[0].materialKey;
    range.translucent = range.variants[0].translucent;
    range.alphaTest = range.variants[0].alphaTest;
    range.bluSlot = range.variants[1].slot;
    range.bluMaterialKey = range.variants[1].materialKey;
    range.bluTranslucent = range.variants[1].translucent;
    range.bluAlphaTest = range.variants[1].alphaTest;
    ranges.push_back(std::move(range));
  }
  return ranges;
}

namespace {

// The recorded m_nSkin on one entity, or false when the entity carries none or
// carries the default 0. `findPropertyCandidate` is the same ranking rule the
// rest of the entity reads use (a Float slot holding an integer count is read
// as one), so this cannot disagree with the world-entity skin read at
// main.cpp:19916.
bool recordedSkin(const tf2::native::EntityState* entity, std::int64_t& value) {
  if (entity == nullptr) return false;
  const auto* property = tf2::native::findPropertyCandidate(*entity, "m_nSkin");
  if (property == nullptr) return false;
  value = property->type == tf2::native::SendPropType::Float
    ? static_cast<std::int64_t>(property->x) : property->intValue;
  return true;
}

}  // namespace

ViewModelSkinResolution resolveViewModelSkinDetailed(const tf2::native::EntityState* vmEntity,
    const tf2::native::EntityState* weaponEntity, std::uint32_t ownerTeam,
    std::uint32_t skinFamilyCount) {
  ViewModelSkinResolution resolution;
  // T6.2: the task's rule, in order. A recorded, non-zero, in-range m_nSkin on
  // the viewmodel or its weapon is an explicit skin request and beats the team
  // colour; otherwise the owner's team decides (BLU = 1, RED and unknown = 0);
  // the answer is clamped to what the model declares, because a generic weapon
  // with a single family must not be asked for family 1.
  const std::int64_t families = skinFamilyCount > 0 ? static_cast<std::int64_t>(skinFamilyCount) : 1;
  for (const tf2::native::EntityState* entity : {vmEntity, weaponEntity}) {
    std::int64_t skin = 0;
    if (recordedSkin(entity, skin) && skin > 0 && skin < families) {
      resolution.skinFamily = static_cast<std::uint32_t>(skin);
      resolution.explicitSkin = true;
      return resolution;
    }
  }
  const std::uint32_t teamFamily = ownerTeam == 3u ? 1u : 0u;
  resolution.skinFamily = std::min(teamFamily, static_cast<std::uint32_t>(families - 1));
  return resolution;
}

std::uint32_t resolveViewModelSkin(const tf2::native::EntityState* vmEntity,
    const tf2::native::EntityState* weaponEntity, std::uint32_t ownerTeam,
    std::uint32_t skinFamilyCount) {
  return resolveViewModelSkinDetailed(vmEntity, weaponEntity, ownerTeam, skinFamilyCount)
    .skinFamily;
}

bool ObservedViewModelCache::start(Pending& job, const AssetRoot& assets,
    const std::string& path, ViewModelHand hand, float fov) {
  job.path = path;
  job.hand = hand;
  job.fov = fov;
  try {
    // The renderer stays on the playback thread. Each job reads and parses
    // from its own AssetRoot copy with shared archive indexes.
    job.work = std::async(std::launch::async, [assets, path, hand, fov] {
      return buildViewModelCompanionRequest(assets, path, hand, fov);
    });
    traceFmt("viewmodel: async queued path=%s", path.c_str());
    return true;
  } catch (const std::system_error& error) {
    traceFmt("viewmodel: async unavailable path=%s reason=%s", path.c_str(), error.what());
    return false;
  }
}

bool ObservedViewModelCache::collectReady() {
  const auto collect = [](Pending& job) {
    if (!job.work.valid()
        || job.work.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
    try {
      job.ready = job.work.get();
    } catch (const std::exception& error) {
      job.ready.emplace();
      job.ready->reason = error.what();
    }
    traceFmt("viewmodel: async ready path=%s", job.path.c_str());
    return true;
  };
  bool completed = false;
  for (auto& job : pending_) {
    if (collect(job)) completed = true;
  }
  if (collect(prewarm_)) {
    auto& request = *prewarm_.ready;
    traceFmt("viewmodel: prewarm ready path=%s meshReady=%d",
      prewarm_.path.c_str(), request.resources.meshReady ? 1 : 0);
    remember(request);
    prewarm_.ready.reset();
    completed = true;
  }
  return completed;
}

std::optional<ViewModelRequest> ObservedViewModelCache::request(Slot kind, const AssetRoot& assets,
    const std::string& path, ViewModelHand hand, float fov, bool interactive) {
  if (path.empty()) return ViewModelRequest{};
  if (!interactive) return buildViewModelCompanionRequest(assets, path, hand, fov);

  for (auto entry = entries_.begin(); entry != entries_.end(); ++entry) {
    if (entry->request.path != path || entry->request.hand != hand || entry->request.fov != fov) continue;
    std::rotate(entry, entry + 1, entries_.end());
    traceFmt("viewmodel: request-cache hit path=%s", path.c_str());
    return entries_.back().request;
  }

  auto& job = pending_[static_cast<std::size_t>(kind)];
  if (job.work.valid() || (prewarm_.work.valid() && prewarm_.path == path
      && prewarm_.hand == hand && prewarm_.fov == fov)) return std::nullopt;
  ViewModelRequest loaded;
  if (job.ready && job.path == path && job.hand == hand && job.fov == fov) {
    loaded = std::move(*job.ready);
    job.ready.reset();
  } else {
    job.ready.reset();
    if (start(job, assets, path, hand, fov)) return std::nullopt;
    loaded = buildViewModelCompanionRequest(assets, path, hand, fov);
  }
  remember(loaded);
  return loaded;
}

void ObservedViewModelCache::remember(const ViewModelRequest& request) {
  if (!request.resources.meshReady) return;
  std::size_t bytes = request.mesh.vertices.size() * sizeof(ModelDrawVertex)
    + request.mesh.indices.size() * sizeof(std::uint32_t);
  for (const auto& material : request.materials.slots) bytes += material.vtfBytesData.size();
  constexpr std::size_t budget = 96u * 1024u * 1024u;
  if (bytes > budget) return;
  while (!entries_.empty() && (entries_.size() >= 36 || bytes_ + bytes > budget)) {
    bytes_ -= entries_.front().bytes;
    entries_.erase(entries_.begin());
  }
  entries_.push_back({request, bytes});
  bytes_ += bytes;
}

void ObservedViewModelCache::prewarm(const AssetRoot& assets, const DemoNetworkSummary& summary,
    const std::vector<EntityState>& states, std::int32_t tick,
    ViewModelHand hand, float fov, bool withWeapon) {
  if (states.empty() || prewarm_.work.valid()
      || std::any_of(pending_.begin(), pending_.end(), [](const Pending& job) {
           return job.work.valid();
         })) return;
  if (prewarmPaths_.empty()) {
    if (tick == lastPrewarmTick_) return;
    lastPrewarmTick_ = tick;
    constexpr std::size_t maxPaths = 24;
    const auto add = [&](const std::string& path) {
      if (!path.empty() && prewarmPaths_.size() < maxPaths
          && std::find(prewarmPaths_.begin(), prewarmPaths_.end(), path) == prewarmPaths_.end()) {
        prewarmPaths_.push_back(path);
      }
    };
    for (const auto& user : summary.userInfos) {
      if (prewarmPaths_.size() >= maxPaths) break;
      if (user.isHltv || user.isReplay || user.entityIndex == 0 || user.entityIndex >= states.size()) continue;
      const auto view = findViewModelAnimationInput(states, summary.serverClassSchemas,
        true, user.entityIndex, summary.modelPrecache);
      if (!view.input.entityPresent) continue;
      add(view.input.entityModelPath);
      if (!withWeapon) continue;
      const auto weapon = findViewModelWeaponBodyInput(states, summary.serverClassSchemas,
        view.input.entityIndex, view.input.entityModelPath, summary.modelPrecache);
      if (weapon.refusal == ViewModelWeaponBodyRefusal::None) add(weapon.worldModelPath);
    }
    if (!prewarmPaths_.empty()) traceFmt("viewmodel: prewarm candidates=%zu", prewarmPaths_.size());
  }

  while (nextPrewarm_ < prewarmPaths_.size()) {
    const auto& path = prewarmPaths_[nextPrewarm_++];
    if (std::any_of(entries_.begin(), entries_.end(), [&](const Entry& entry) {
          return entry.request.path == path && entry.request.hand == hand && entry.request.fov == fov;
        })) continue;
    if (start(prewarm_, assets, path, hand, fov)) {
      traceFmt("viewmodel: prewarm queued path=%s", path.c_str());
    }
    return;
  }
}

ViewModelMaterialDecodeSummary uploadViewModelMaterials(Renderer& renderer,
    ViewModelMaterialTable& materials, bool flatColor, bool reuseTextures) {
  // Keep more detail in close-up weapons than the low-memory world model pass.
  const std::uint32_t maxExtent = renderer.settings().preset == QualityPreset::LowMemory ? 512u : 0u;
  std::size_t uploadedBytes = 0;
  unsigned maxUploadedExtent = 0;
  const auto uploader = [&](const std::string& key, std::uint32_t width, std::uint32_t height,
      const std::vector<std::uint8_t>& rgba) {
    if (!renderer.uploadViewModelMaterialTexture(key, rgba, width, height)) return false;
    uploadedBytes += rgba.size();
    maxUploadedExtent = (std::max)(maxUploadedExtent, (std::max)(width, height));
    return true;
  };
  std::size_t reused = 0;
  std::function<bool(const std::string&)> hasTexture;
  if (reuseTextures) {
    hasTexture = [&](const std::string& key) {
      if (!renderer.hasViewModelMaterialTexture(key)) return false;
      ++reused;
      return true;
    };
  }
  const auto summary = decodeViewModelMaterialSlots(materials, flatColor ? -1 : -2,
    uploader, maxExtent, hasTexture);
  if (summary.decoded > 0) {
    traceFmt("viewmodel: material-memory mipTarget=%u decodedBytes=%zu uploadedBytes=%zu maxUploadedExtent=%u reused=%zu",
      maxExtent, summary.decodedBytes, uploadedBytes, maxUploadedExtent, reused);
  }
  return summary;
}


bool ensureViewModelMesh(Renderer& renderer, const AssetRoot& assets,
    const std::string& path, ViewModelRequest& request, std::uint32_t body,
    const ViewModelMeshLoaderConfig& cfg,
    std::string& meshBufferPath, std::uint32_t& meshBufferBody,
    ViewModelMaterialReadings& materialReadings,
    ViewModelEffectsReadingState effectsState,
    ViewModelMeshPerfAccum perf) {
  if (!path.empty() && meshBufferPath == path && meshBufferBody == body) return true;
  std::int32_t missingSlotApplied = -1;
  if (cfg.materialMissingSlot >= 0
      && static_cast<std::size_t>(cfg.materialMissingSlot) < request.materials.slots.size()) {
    auto& injected = request.materials.slots[static_cast<std::size_t>(cfg.materialMissingSlot)];
    injected.status = ViewModelMaterialStatus::MissingMaterial;
    injected.reason = "injected by --viewmodel-material-missing-slot";
    injected.pixelsDecoded = false;
    injected.vtfPath.clear();
    injected.baseTexture.clear();
    injected.alpha = false;
    injected.translucent = false;
    injected.alphaTest = false;
    injected.bump = false;
    injected.phong = false;
    injected.selfIllum = false;
    missingSlotApplied = cfg.materialMissingSlot;
  }
  const auto summary = uploadViewModelMaterials(renderer, request.materials, cfg.flatColor, cfg.interactivePlayback);
  if (perf.active) {
    if (perf.baseDecodeMs) *perf.baseDecodeMs += summary.decodeMs;
    if (perf.texUploadMs) *perf.texUploadMs += summary.uploadMs;
  }
  const std::int32_t uploadSlot = cfg.flatColor ? -1 : -2;
  applyViewModelMaterialResult(request);
  materialReadings.table = &request.materials;
  materialReadings.request = &request;
  materialReadings.decodeFailure = summary.firstFailure;
  materialReadings.decodedSlots = summary.decoded;
  materialReadings.flatColorForced = cfg.flatColor;
  materialReadings.slotOverride = cfg.materialSlotOverride;
  materialReadings.missingSlotInjected = missingSlotApplied;
  materialReadings.materialPassRan = true;
  traceFmt("gpu: viewmodel materials path=%s slots=%zu resolved=%zu decoded=%zu decodeFailed=%zu uploadSlot=%d uploads=%zu cache=%zu drawnSlot=%d source=%s meshTable=%d meshStride=%zu meshStrideExercised=%d meshCount=%zu descriptorsValidated=%zu strideSource=%s reason=%s",
    request.path.empty() ? "-" : request.path.c_str(),
    request.materials.materialSlots(), request.materials.materialResolved(),
    summary.decoded, summary.decodeFailed, uploadSlot, summary.uploaded,
    renderer.viewModelMaterialCacheSize(), request.materials.drawnSlot,
    request.materials.drawnSlotSource.empty() ? "-" : request.materials.drawnSlotSource.c_str(),
    request.materials.meshTableAvailable ? 1 : 0, request.materials.meshStride,
    request.materials.meshStrideExercised ? 1 : 0, request.materials.meshCount,
    request.materials.descriptorsValidated,
    request.materials.modelStrideSource.empty() ? "-" : request.materials.modelStrideSource.c_str(),
    summary.firstFailure.empty()
      ? (request.materials.drawnSlotReason.empty() ? "-" : request.materials.drawnSlotReason.c_str())
      : summary.firstFailure.c_str());
  const auto ranges = viewModelDrawRangesFor(request, cfg.flatColor,
    cfg.materialSlotOverride, body);
  {
    Renderer::ViewModelMaterialEffects effects;
    effects.shaderReady = true;
    const std::int32_t effectSlot = ranges.empty() ? -1 : ranges.front().slot;
    const bool effectSlotValid = effectSlot >= 0
      && static_cast<std::size_t>(effectSlot) < request.materials.slots.size()
      && request.materials.slots[static_cast<std::size_t>(effectSlot)].pixelsDecoded;
    VmtMaterial effectMaterial;
    bool effectMaterialParsed = false;
    if (effectSlotValid) {
      const auto& slot = request.materials.slots[static_cast<std::size_t>(effectSlot)];
      const auto read = readViewModelResource(assets, slot.vmtPath);
      if (!read.bytes.empty()) {
        effectMaterialParsed = VmtParser::parse(
          std::string(read.bytes.begin(), read.bytes.end()), effectMaterial);
      }
    }
    if (effectMaterialParsed) {
      effects.phong = readViewModelPhong(effectMaterial);
      effects.bump = readViewModelBump(effectMaterial);
      effects.selfillum = readViewModelSelfillum(effectMaterial);
    }
    if (cfg.selfillumForce && effectSlotValid) {
      effects.selfillum.declared = true;
      effects.selfillum.parsed = true;
      effects.selfillum.maskFromAlpha = true;
      effects.selfillum.tint[0] = 0.35f;
      effects.selfillum.tint[1] = 0.45f;
      effects.selfillum.tint[2] = 0.95f;
      effects.selfillum.reason += "; forced on by --viewmodel-selfillum-force"
        " (the albedo alpha masks)";
    }
    if (cfg.phongGiven && !cfg.phongRequested) {
      effects.phong.parsed = false;
      effects.phong.reason += "; forced off by --viewmodel-phong off";
    }
    if (cfg.bumpGiven && !cfg.bumpRequested) {
      effects.bump.parsed = false;
      effects.bump.reason += "; forced off by --viewmodel-bump off";
    }
    if (cfg.lightingPresetCleanMatte) {
      effects.phong.parsed = false;
      effects.phong.reason += "; forced off by --lighting-preset clean-matte";
    }
    if (cfg.selfillumGiven && !cfg.selfillumRequested) {
      effects.selfillum.parsed = false;
      effects.selfillum.reason += "; forced off by --viewmodel-selfillum off";
    }
    if (effects.bump.parsed && !effects.bump.boundPath.empty() && !cfg.flatColor) {
      const double bumpDecStartMs = perf.active ? traceNowMs() : 0.0;
      const std::string bumpVtfPath =
        VmtParser::resourcePath(effects.bump.boundPath, ".vtf");
      const auto bumpRead = readViewModelResource(assets, bumpVtfPath);
      VtfTexture bumpTexture;
      std::vector<std::uint8_t> bumpRgba;
      const bool bumpDecoded = !bumpRead.bytes.empty() && bumpTexture.parse(bumpRead.bytes)
        && !(bumpRgba = bumpTexture.decodeRgba(bumpRead.bytes)).empty();
      if (perf.active && perf.bumpDecodeMs) {
        *perf.bumpDecodeMs += traceNowMs() - bumpDecStartMs;
      }
      if (bumpDecoded) {
        const double bumpUpStartMs = perf.active ? traceNowMs() : 0.0;
        renderer.uploadViewModelBumpTexture(bumpRgba,
          bumpTexture.header().width, bumpTexture.header().height);
        if (perf.active && perf.texUploadMs) {
          *perf.texUploadMs += traceNowMs() - bumpUpStartMs;
        }
        effects.bump.uploaded = true;
      } else {
        effects.bump.fallback = true;
        effects.bump.reason += "; the normal map did not decode";
      }
    }
    if (effects.selfillum.parsed && effects.selfillum.maskDeclared && !cfg.flatColor) {
      const double maskDecStartMs = perf.active ? traceNowMs() : 0.0;
      const std::string maskVtfPath =
        VmtParser::resourcePath(effects.selfillum.maskPath, ".vtf");
      const auto maskRead = readViewModelResource(assets, maskVtfPath);
      VtfTexture maskTexture;
      std::vector<std::uint8_t> maskRgba;
      const bool maskDecoded = !maskRead.bytes.empty() && maskTexture.parse(maskRead.bytes)
        && !(maskRgba = maskTexture.decodeRgba(maskRead.bytes)).empty();
      if (perf.active && perf.bumpDecodeMs) {
        *perf.bumpDecodeMs += traceNowMs() - maskDecStartMs;
      }
      if (maskDecoded) {
        const double maskUpStartMs = perf.active ? traceNowMs() : 0.0;
        renderer.uploadViewModelSelfillumMask(maskRgba,
          maskTexture.header().width, maskTexture.header().height);
        if (perf.active && perf.texUploadMs) {
          *perf.texUploadMs += traceNowMs() - maskUpStartMs;
        }
        effects.selfillum.uploaded = true;
      } else {
        effects.selfillum.maskDeclared = false;
        effects.selfillum.maskFromAlpha = true;
        effects.selfillum.reason += "; the mask did not decode so the albedo alpha masks";
      }
    }
    renderer.setViewModelMaterialEffects(effects);
    effectsState.effectsReadings = effects;
    effectsState.effectsSlot = effectSlot;
    effectsState.effectsMaterialParsed = effectMaterialParsed;
    if (!effectMaterialParsed || effectMaterial.lightwarpTexture.empty()) {
      effectsState.lightwarpVmtValue = effectMaterialParsed ? effectMaterial.lightwarpTexture : std::string();
      effectsState.lightwarpVtfPath = "default";
      effectsState.lightwarpState = "Absent";
      renderer.setModelLightwarpSource("default", "Absent");
    } else {
      effectsState.lightwarpVmtValue = effectMaterial.lightwarpTexture;
      const std::string lutVtfPath =
        VmtParser::resourcePath(effectMaterial.lightwarpTexture, ".vtf");
      const auto lutRead = readViewModelResource(assets, lutVtfPath);
      VtfTexture lutTexture;
      std::vector<std::uint8_t> lutRgba;
      if (!lutRead.bytes.empty() && lutTexture.parse(lutRead.bytes)
          && !(lutRgba = lutTexture.decodeRgba(lutRead.bytes)).empty()
          && renderer.uploadModelLightwarpLut(lutRgba,
               lutTexture.header().width, lutTexture.header().height)) {
        effectsState.lightwarpVtfPath = lutVtfPath;
        effectsState.lightwarpState = "Parsed";
        renderer.setModelLightwarpSource(lutVtfPath, "Parsed");
      } else {
        effectsState.lightwarpVtfPath = lutVtfPath;
        effectsState.lightwarpState = "Unavailable";
        renderer.setModelLightwarpSource(lutVtfPath, "Unavailable");
      }
    }
  }
  const bool uploaded = renderer.uploadViewModelMesh(request.mesh.vertices, ranges);
  meshBufferPath = uploaded ? path : std::string();
  meshBufferBody = uploaded ? body : 0u;
  std::string rangeSlots;
  std::string rangeVertices;
  std::string rangeTextured;
  for (std::size_t index = 0; index < ranges.size(); ++index) {
    if (index != 0) {
      rangeSlots += ",";
      rangeVertices += ",";
      rangeTextured += ",";
    }
    rangeSlots += std::to_string(ranges[index].slot);
    rangeVertices += std::to_string(ranges[index].vertexCount);
    rangeTextured += ranges[index].materialKey.empty() ? "0" : "1";
  }
  traceFmt("gpu: viewmodel ranges path=%s ranges=%zu firstRange=(slot %d, %u vertices, textured=%d translucent=%d alphatest=%d) uploaded=%d rangeSlots=%s rangeVertices=%s rangeTextured=%s",
    request.path.empty() ? "-" : request.path.c_str(), ranges.size(),
    ranges.empty() ? -1 : ranges.front().slot,
    ranges.empty() ? 0u : ranges.front().vertexCount,
    (!ranges.empty() && !ranges.front().materialKey.empty()) ? 1 : 0,
    (!ranges.empty() && ranges.front().translucent) ? 1 : 0,
    (!ranges.empty() && ranges.front().alphaTest) ? 1 : 0,
    uploaded ? 1 : 0,
    rangeSlots.empty() ? "-" : rangeSlots.c_str(),
    rangeVertices.empty() ? "-" : rangeVertices.c_str(),
    rangeTextured.empty() ? "-" : rangeTextured.c_str());
  return uploaded;
}

bool ensureViewModelWeaponMesh(Renderer& renderer, const std::string& path,
    ViewModelRequest& request, const std::vector<ModelDrawVertex>& vertices,
    const ViewModelMeshLoaderConfig& cfg,
    ViewModelWeaponBodyCache& weaponBody, std::string& weaponMeshBufferPath,
    std::string& lastRuntimeFailure, std::string& lastUnboundReason,
    ViewModelMeshPerfAccum perf, bool& uploaded) {
  uploaded = false;
  if (!path.empty() && weaponMeshBufferPath == path) return true;
  const auto summary = uploadViewModelMaterials(renderer, request.materials, cfg.weaponFlatColor, cfg.interactivePlayback);
  if (perf.active) {
    if (perf.baseDecodeMs) *perf.baseDecodeMs += summary.decodeMs;
    if (perf.texUploadMs) *perf.texUploadMs += summary.uploadMs;
  }
  applyViewModelMaterialResult(request);
  lastRuntimeFailure = summary.firstFailure;
  weaponBody.ranges = viewModelDrawRangesFor(request, cfg.weaponFlatColor,
    cfg.weaponMaterialSlotOverride);
  lastUnboundReason.clear();
  if (!cfg.weaponFlatColor) {
    for (const auto& source : request.mesh.ranges) {
      const auto slot = cfg.weaponMaterialSlotOverride >= 0
        ? cfg.weaponMaterialSlotOverride : source.materialSlot;
      const bool textured = slot >= 0
        && static_cast<std::size_t>(slot) < request.materials.slots.size()
        && request.materials.slots[static_cast<std::size_t>(slot)].pixelsDecoded
        && !request.materials.slots[static_cast<std::size_t>(slot)].vtfPath.empty();
      if (textured) continue;
      if (slot >= 0 && static_cast<std::size_t>(slot) < request.materials.slots.size()) {
        const auto& material = request.materials.slots[static_cast<std::size_t>(slot)];
        lastUnboundReason = "slot " + std::to_string(slot) + ": "
          + (material.reason.empty() ? std::string("no reason recorded") : material.reason);
      } else {
        lastUnboundReason =
          "the range names no material slot the model declares";
      }
      break;
    }
  }
  uploaded = renderer.uploadViewModelWeaponMesh(vertices, weaponBody.ranges);
  weaponMeshBufferPath = uploaded ? path : std::string();
  return uploaded;
}

}  // namespace tf2::native::main_internal
