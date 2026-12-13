#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace tf2::native {
class VtfTexture;

namespace main_internal {

bool downscaleWorldTile(const std::vector<std::uint8_t>& source, std::uint32_t width,
    std::uint32_t height, std::uint32_t limit, std::vector<std::uint8_t>& out,
    std::uint32_t& outWidth, std::uint32_t& outHeight);

void traceWorldTileFill(const std::string& materialName, const std::string& vmtPath,
    const std::string& vtfPath, const std::string& vtfStore, const VtfTexture& texture,
    const std::vector<std::uint8_t>& bytes, const std::vector<std::uint8_t>& decoded,
    const std::vector<std::uint8_t>& tile, std::uint32_t tileWidth,
    std::uint32_t tileHeight, std::uint32_t tileExtent);

}  // namespace main_internal
}  // namespace tf2::native
