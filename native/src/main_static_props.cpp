#include "main_static_props.h"

#include "bsp_map.h"

#include <algorithm>

namespace tf2::native::main_internal {

const std::vector<VisibleStaticProp>& StaticPropVisibility::rank(int cluster, const float eye[3]) {
  if (cluster < 0) cluster = -1;
  if (cluster != lastCluster_) {
    lastCluster_ = cluster;
    visible_.clear();
    visible_.reserve(map_.staticProps.size());
    const bool clip = cluster >= 0 && map_.visMode == BspVisMode::ClusterPvs;
    std::vector<std::uint8_t> visibility;
    if (clip) BspParser::readClusterVisibility(map_, cluster, visibility);
    for (std::size_t index = 0; index < map_.staticProps.size(); ++index) {
      const auto& prop = map_.staticProps[index];
      bool hasCluster = false;
      bool kept = !clip;
      if (clip) {
        for (const auto leaf : prop.leafIndices) {
          if (leaf >= map_.leaves.size() || map_.leaves[leaf].cluster < 0) continue;
          hasCluster = true;
          const auto target = static_cast<std::size_t>(map_.leaves[leaf].cluster);
          if (target < visibility.size() && visibility[target]) {
            kept = true;
            break;
          }
        }
      }
      if (kept || !hasCluster) visible_.push_back({index, 0.0f});
    }
  }
  for (auto& candidate : visible_) {
    const auto& origin = map_.staticProps[candidate.index].origin;
    const float dx = origin[0] - eye[0];
    const float dy = origin[1] - eye[1];
    const float dz = origin[2] - eye[2];
    candidate.distanceSquared = dx * dx + dy * dy + dz * dz;
  }
  std::stable_sort(visible_.begin(), visible_.end(),
    [](const VisibleStaticProp& left, const VisibleStaticProp& right) {
      if (left.distanceSquared != right.distanceSquared) return left.distanceSquared < right.distanceSquared;
      return left.index < right.index;
    });
  return visible_;
}

}  // namespace tf2::native::main_internal
