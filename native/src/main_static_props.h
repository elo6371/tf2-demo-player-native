#pragma once

#include <cstddef>
#include <vector>

namespace tf2::native {
struct BspMap;

namespace main_internal {

struct VisibleStaticProp {
  std::size_t index = 0;
  float distanceSquared = 0.0f;
};

class StaticPropVisibility {
public:
  explicit StaticPropVisibility(const BspMap& map) : map_(map) {}
  const std::vector<VisibleStaticProp>& rank(int cluster, const float eye[3]);

private:
  const BspMap& map_;
  int lastCluster_ = -2;
  std::vector<VisibleStaticProp> visible_;
};

}  // namespace main_internal
}  // namespace tf2::native
