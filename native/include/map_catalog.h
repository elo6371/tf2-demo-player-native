#pragma once

#include "vpk_archive.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace tf2::native {

// Parsed TF2 competitive/community map version breakdown (dribble.tf style).
// Stage ranks: final/f (4) > rc (3) > b (2) > a/u/r/v (1) > bare/unversioned (0).
struct ParsedMapVersion {
  std::string rawName;          // normalized lowercase stem without directory or .bsp
  std::string baseName;         // stripped family stem before version token, e.g. cp_prolands
  std::string canonicalFamily;  // canonical family alias, e.g. cp_badlands
  int stageRank = 0;            // 4=final/f, 3=rc, 2=b, 1=a/u/r/v, 0=none
  int major = 0;
  int minor = 0;
  std::string suffix;           // full parsed version suffix, e.g. "rc17a3", "f12", "b6c-alt2"
  bool hasVersion = false;
};

ParsedMapVersion parseMapVersion(std::string_view mapName);
std::string canonicalizeMapFamily(std::string_view baseName);

struct MapCatalogEntry {
  std::string name;               // normalized lowercase stem
  std::string store;              // "maps" | "download-maps" | "custom-maps" | "workshop" | "vpk" | "extra"
  int storePriority = 0;          // 1..6 (lower is higher priority)
  std::filesystem::path filePath; // loose filesystem .bsp path (empty when packed == true)
  std::string relativePath;       // e.g. "maps/cp_process_f12.bsp" for VPK entries
  bool packed = false;
  ParsedMapVersion parsed;
};

struct MapCatalogMatch {
  bool found = false;
  bool usedFallbackVersion = false;
  bool usedFamilyAlias = false;
  std::string requestedName;
  std::string resolvedName;
  MapCatalogEntry entry;
  std::string reason;
};

class MapCatalog {
public:
  void clear();
  void build(const std::filesystem::path& tfDirectory,
             const std::vector<std::shared_ptr<const VpkArchive>>& archives = {},
             const std::vector<std::filesystem::path>& extraDirectories = {});

  std::size_t size() const { return entries_.size(); }
  const std::vector<MapCatalogEntry>& entries() const { return entries_; }

  MapCatalogMatch resolve(std::string_view requestedMapName) const;

  static bool readMapBytes(const MapCatalogMatch& match,
                           const std::vector<std::shared_ptr<const VpkArchive>>& archives,
                           std::vector<std::uint8_t>& outBytes,
                           std::string& outReason);

  // Derive <steamRoot>/steamapps/workshop/content/440 from tfDirectory when present.
  static std::filesystem::path workshop440Directory(const std::filesystem::path& tfDirectory);

private:
  std::vector<MapCatalogEntry> entries_;
};

}  // namespace tf2::native
