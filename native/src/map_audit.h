#pragma once

#include "bsp_map.h"
#include "map_basemap.h"
#include "minimap.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace tf2::native::main_internal {

bool buildBspAutoBasemapRaster(const BspMap& map,
                               const std::vector<MinimapFloorTriangle>* floorTris,
                               BasemapBounds& outBounds,
                               int& outWidth,
                               int& outHeight,
                               std::vector<std::uint8_t>& outRgba);

int runAuditMapsDirectory(const std::filesystem::path& mapsDir,
                          const std::filesystem::path& explicitTfRoot);

}  // namespace tf2::native::main_internal
