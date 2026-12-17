#pragma once

// T7.1 (2026-12-15): TF2 VPK killfeed icon index (scripts/mod_textures.txt)
// and runtime RGBA atlas builder from materials/hud/d_images*.vtf and
// materials/hud/dneg_images*.vtf.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace tf2::native {

class AssetStoreChain;

struct ModTextureEntry {
  std::string key;
  std::string dfile;
  std::string dnegfile;
  int x = 0;
  int y = 0;
  int w = 0;
  int h = 0;
};

struct ModTextureIndex {
  std::vector<ModTextureEntry> entries;
  std::unordered_map<std::string, std::size_t> byKey;
  std::size_t skippedEntries = 0;

  const ModTextureEntry* find(std::string_view key) const;
  bool empty() const { return entries.empty(); }
};

// Parses Valve KeyValues scripts/mod_textures.txt and collects TextureData
// entries that carry valid dfile, dnegfile, x, y, width, and height fields.
bool parseModTextures(std::string_view text, ModTextureIndex& out, std::string* error = nullptr);

// Converts a mod_textures.txt dfile/dnegfile value (e.g. "HUD/d_images_v2")
// into a normalized VPK path (e.g. "materials/hud/d_images_v2.vtf").
std::string normalizeModTextureVtfPath(std::string_view fileField);

// Resolves a kill event's icon key (without "d_" prefix) following TF2
// CHudDeathNotice priority, falling back to "skull".
std::string resolveKillIconKey(std::string_view weapon,
                                 std::string_view weaponLogClassname,
                                 int customKill,
                                 const ModTextureIndex& index);

struct KillIconAtlasSlot {
  std::string key;
  bool highlighted = false;
  float uv[4] = {0.0f, 0.0f, 1.0f, 1.0f};
  int srcW = 0;
  int srcH = 0;
};

struct KillIconAtlas {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::vector<std::uint8_t> rgba;
  std::unordered_map<std::string, KillIconAtlasSlot> slots;
  std::size_t decodedVtfCount = 0;

  const KillIconAtlasSlot* findSlot(std::string_view key, bool highlighted) const;
  bool empty() const { return width == 0 || height == 0 || rgba.empty(); }
};

// Builds a single RGBA atlas containing both regular (dnegfile) and
// highlighted (dfile) variants for all requested keys (plus "skull" fallback).
bool buildKillIconAtlas(const ModTextureIndex& index,
                        const std::vector<std::string>& keys,
                        const AssetStoreChain& chain,
                        KillIconAtlas& out,
                        std::string* error = nullptr);

}  // namespace tf2::native
