#pragma once

#include <array>
#include <cstddef>
#include <future>
#include <optional>
#include <string>
#include <vector>

#include "native_renderer.h"
#include "viewmodel.h"

namespace tf2::native::main_internal {

bool viewModelBoneRestModelMatrix(const ModelBone& bone, std::array<float, 12>& out);

ViewModelDrawState buildViewModelDrawState(const ViewModelRequest& request, bool leftHand,
    bool attachToBone, bool preferMatchingGrip);

std::vector<ViewModelDrawRange> viewModelDrawRangesFor(const ViewModelRequest& request,
    bool flatColor, std::int32_t slotOverride);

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

}  // namespace tf2::native::main_internal
