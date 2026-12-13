#pragma once

#include <array>
#include <cstddef>
#include <vector>

namespace tf2::native {
struct BspMap;
class Renderer;

namespace main_internal {

void updateWorldVisibility(Renderer& renderer, const BspMap& map,
    bool enabled, bool split, float (&eye)[3], std::array<int, 2>& appliedClusters,
    std::vector<std::size_t>& keptTriangles);

}  // namespace main_internal
}  // namespace tf2::native
