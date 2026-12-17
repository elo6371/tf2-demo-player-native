#pragma once

#include <array>
#include <cstddef>
#include <future>
#include <optional>
#include <string>
#include <vector>

#include "native_renderer.h"
#include "animation_binding.h"
#include "viewmodel.h"
#include "viewmodel_switch.h"

namespace tf2::native::main_internal {

bool viewModelBoneRestModelMatrix(const ModelBone& bone, std::array<float, 12>& out);

ViewModelDrawState buildViewModelDrawState(const ViewModelRequest& request, bool leftHand,
    bool attachToBone, bool preferMatchingGrip);

std::vector<ViewModelDrawRange> viewModelDrawRangesFor(const ViewModelRequest& request,
    bool flatColor, std::int32_t slotOverride, std::uint32_t body = 0);

// T6.2: resolve the first-person skin family for a draw. `vmEntity` carries the
// CTFViewModel's own m_nSkin, `weaponEntity` the mounted weapon's (either may be
// null), and `ownerTeam` is the observed player's team (3 = BLU). A non-zero
// in-range m_nSkin on either entity wins; otherwise the team picks the family
// (BLU = 1, everyone else = 0); the answer is then clamped to the family count
// the model actually declares, so a single-family generic model never asks for
// a family it does not have. Called once per frame at the draw state and read
// by every pass that draws a viewmodel (arms, weapon body, offhand).
std::uint32_t resolveViewModelSkin(const EntityState* vmEntity,
    const EntityState* weaponEntity, std::uint32_t ownerTeam,
    std::uint32_t skinFamilyCount);

// The resolved skin and whether it came from a recorded m_nSkin rather than the
// team rule, for the trace line that reports the draw.
struct ViewModelSkinResolution {
  std::uint32_t skinFamily = 0;
  bool explicitSkin = false;
};
ViewModelSkinResolution resolveViewModelSkinDetailed(const EntityState* vmEntity,
    const EntityState* weaponEntity, std::uint32_t ownerTeam,
    std::uint32_t skinFamilyCount);

class ObservedViewModelCache {
 public:
  enum class Slot : std::size_t { Arms, Weapon };

  std::optional<ViewModelRequest> request(Slot slot, const AssetRoot& assets,
      const std::string& path, ViewModelHand hand, float fov,
      bool interactive);
  bool collectReady();
  void prewarm(const AssetRoot& assets, const DemoNetworkSummary& summary,
      const std::vector<EntityState>& states, std::int32_t tick,
      ViewModelHand hand, float fov, bool withWeapon);

 private:
  struct Pending {
    std::string path;
    ViewModelHand hand = ViewModelHand::Right;
    float fov = 0.0f;
    std::future<ViewModelRequest> work;
    std::optional<ViewModelRequest> ready;
  };

  struct Entry {
    ViewModelRequest request;
    std::size_t bytes = 0;
  };

  bool start(Pending& job, const AssetRoot& assets,
      const std::string& path, ViewModelHand hand, float fov);
  void remember(const ViewModelRequest& request);

  std::array<Pending, 2> pending_;
  Pending prewarm_;
  std::vector<std::string> prewarmPaths_;
  std::size_t nextPrewarm_ = 0;
  std::int32_t lastPrewarmTick_ = -1;
  std::vector<Entry> entries_;
  std::size_t bytes_ = 0;
};

ViewModelMaterialDecodeSummary uploadViewModelMaterials(Renderer& renderer,
    ViewModelMaterialTable& materials, bool flatColor, bool reuseTextures);


struct ViewModelMaterialReadings {
  const ViewModelMaterialTable* table = nullptr;
  const ViewModelRequest* request = nullptr;
  std::string decodeFailure;
  std::size_t decodedSlots = 0;
  bool flatColorForced = false;
  std::int32_t slotOverride = -1;
  std::int32_t missingSlotInjected = -1;
  bool materialPassRan = false;
};

struct ViewModelWeaponBodyCache {
  std::string requestedPath;
  bool loading = false;
  ViewModelRequest request;
  ViewModelDrawState baseState;
  int lastWeaponEntity = -1;
  std::vector<ViewModelDrawRange> ranges;
};

struct WeaponSwitchRuntime {
  WeaponSwitchState state;
  const AnimationBinding* lastBinding = nullptr;
  std::string lastArmsPath;
  std::int32_t lastObservedModelIndex = -1;
  std::string lastObservedModelPath;
  std::uint32_t lastViewEntity = 0;
  bool hasLastViewEntity = false;
  WeaponSwitchPhase lastPhase = WeaponSwitchPhase::None;
  std::int32_t lastLoggedTick = -1;
  std::size_t traceLines = 0;
};

struct ViewModelMeshLoaderConfig {
  bool flatColor = false;
  bool interactivePlayback = false;
  std::int32_t materialSlotOverride = -1;
  std::int32_t materialMissingSlot = -1;
  bool selfillumForce = false;
  bool phongGiven = false;
  bool phongRequested = true;
  bool bumpGiven = false;
  bool bumpRequested = true;
  bool selfillumGiven = false;
  bool selfillumRequested = true;
  bool lightingPresetCleanMatte = false;
  bool weaponFlatColor = false;
  std::int32_t weaponMaterialSlotOverride = -1;
};

struct ViewModelMeshPerfAccum {
  bool active = false;
  double* baseDecodeMs = nullptr;
  double* bumpDecodeMs = nullptr;
  double* texUploadMs = nullptr;
};

struct ViewModelEffectsReadingState {
  Renderer::ViewModelMaterialEffects& effectsReadings;
  std::int32_t& effectsSlot;
  bool& effectsMaterialParsed;
  std::string& lightwarpVmtValue;
  std::string& lightwarpVtfPath;
  std::string& lightwarpState;
};

bool ensureViewModelMesh(Renderer& renderer, const AssetRoot& assets,
    const std::string& path, ViewModelRequest& request, std::uint32_t body,
    const ViewModelMeshLoaderConfig& cfg,
    std::string& meshBufferPath, std::uint32_t& meshBufferBody,
    ViewModelMaterialReadings& materialReadings,
    ViewModelEffectsReadingState effectsState,
    ViewModelMeshPerfAccum perf);

bool ensureViewModelWeaponMesh(Renderer& renderer, const std::string& path,
    ViewModelRequest& request, const std::vector<ModelDrawVertex>& vertices,
    const ViewModelMeshLoaderConfig& cfg,
    ViewModelWeaponBodyCache& weaponBody, std::string& weaponMeshBufferPath,
    std::string& lastRuntimeFailure, std::string& lastUnboundReason,
    ViewModelMeshPerfAccum perf, bool& uploaded);

}  // namespace tf2::native::main_internal
