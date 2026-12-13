#include "main_world_visibility.h"

#include "bsp_map.h"
#include "main_internal.h"
#include "native_renderer.h"
#include "world_material.h"

namespace tf2::native::main_internal {

void updateWorldVisibility(Renderer& renderer, const BspMap& map,
    bool enabled, bool split, float (&eye)[3], std::array<int, 2>& appliedClusters,
    std::vector<std::size_t>& keptTriangles) {
  renderer.setWorldVisClipEnabled(enabled);
  if (!enabled) return;

  float x = eye[0], y = eye[1], z = eye[2];
  if (renderer.cameraEyeMapWorld(x, y, z)) {
    eye[0] = x;
    eye[1] = y;
    eye[2] = z;
  }
  std::array<int, 2> clusters{BspParser::clusterAt(map, x, y, z), -2};
  if (split) {
    float secondaryEye[3]{};
    clusters[1] = renderer.secondaryPaneEyeMapWorld(secondaryEye)
      ? BspParser::clusterAt(map, secondaryEye[0], secondaryEye[1], secondaryEye[2]) : -1;
  }
  if (clusters == appliedClusters) return;

  WorldVisClipRequest request;
  request.enabled = true;
  request.cameraCluster = clusters[0];
  if (split) request.secondaryCameraCluster = clusters[1];
  // A valid PVS leaf can still erase the buildings during camera handover.
  // Snakewater cluster 1677 retains 32 of 34,517 clustered triangles.
  request.minimumKeptRatio = 0.05f;
  const auto reading = clipWorldTrianglesByVis(map, map.triangles, request, nullptr, &keptTriangles);
  if (renderer.setWorldVisDrawList(reading, keptTriangles)) {
    appliedClusters = clusters;
    if (split) {
      traceFmt("gpu: split world vis primary=%d secondary=%d triangles=%zu state=%s",
        clusters[0], clusters[1], reading.outputTriangles, worldVisClipStateName(reading.state));
    }
  }
}

}  // namespace tf2::native::main_internal
