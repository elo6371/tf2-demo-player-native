#include "map_catalog.h"

#include <Windows.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <unordered_set>

namespace tf2::native {

namespace {

std::string asciiLowerNormalize(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (unsigned char ch : text) {
    if (ch == '\\') out.push_back('/');
    else out.push_back(static_cast<char>(std::tolower(ch)));
  }
  return out;
}

std::string stripPathAndExt(std::string_view raw) {
  std::string norm = asciiLowerNormalize(raw);
  const auto slash = norm.find_last_of('/');
  if (slash != std::string::npos) norm.erase(0, slash + 1u);
  if (norm.size() > 4u && norm.compare(norm.size() - 4u, 4u, ".bsp") == 0) {
    norm.erase(norm.size() - 4u);
  }
  return norm;
}

bool parseStageToken(std::string_view token, int& stageRank, int& major, int& minor) {
  if (token.empty()) return false;
  stageRank = 0;
  major = 0;
  minor = 0;

  std::size_t pos = 0;
  if (token.rfind("final", 0) == 0) {
    stageRank = 4;
    pos = 5;
  } else if (token.rfind("rc", 0) == 0 && token.size() >= 3) {
    // Handles rc5, rc17a3, rc2ta, rcx
    if (!std::isdigit(static_cast<unsigned char>(token[2])) && token.substr(2) != "x") return false;
    stageRank = 3;
    pos = 2;
  } else if ((token[0] == 'f' || token[0] == 'b' || token[0] == 'a'
              || token[0] == 'u' || token[0] == 'r' || token[0] == 'v')
             && token.size() >= 2
             && std::isdigit(static_cast<unsigned char>(token[1]))) {
    if (token[0] == 'f') stageRank = 4;
    else if (token[0] == 'b') stageRank = 2;
    else stageRank = 1;
    pos = 1;
  } else if (token[0] == 'v' && token.size() == 1) {
    return false;
  } else {
    return false;
  }

  while (pos < token.size() && std::isdigit(static_cast<unsigned char>(token[pos]))) {
    major = std::min(9999, major * 10 + (token[pos] - '0'));
    ++pos;
  }
  if (pos < token.size() && stageRank == 3 && token.substr(pos) == "x" && major == 0) {
    major = 1;
    ++pos;
  }
  // Sub-version encoding (e.g. a, c, ta, a3, -alt2, _fix)
  int sub = 0;
  for (; pos < token.size(); ++pos) {
    const unsigned char c = static_cast<unsigned char>(token[pos]);
    if (c == '-' || c == '_') continue;
    if (std::isdigit(c)) {
      sub = std::min(999999, sub * 10 + (c - '0'));
    } else if (std::isalpha(c)) {
      sub = std::min(999999, sub * 27 + (std::tolower(c) - 'a' + 1));
    }
  }
  minor = sub;
  return true;
}

bool readFileBytes(const std::filesystem::path& path, std::vector<std::uint8_t>& out,
                   std::string& reason) {
  out.clear();
  std::ifstream input(path, std::ios::binary | std::ios::ate);
  if (!input.is_open()) {
    reason = "cannot open bsp file";
    return false;
  }
  const std::streamoff size = input.tellg();
  if (size <= 0) {
    reason = "bsp file is empty or unreadable";
    return false;
  }
  out.resize(static_cast<std::size_t>(size));
  input.seekg(0, std::ios::beg);
  if (!input.read(reinterpret_cast<char*>(out.data()), size)) {
    out.clear();
    reason = "failed while reading bsp bytes";
    return false;
  }
  return true;
}

long long versionDistanceScore(const ParsedMapVersion& req, const ParsedMapVersion& cand,
                               bool exactBaseMatch, int storePriority) {
  // Lower score is better.
  // Same baseName beats canonical family alias; same stage beats different stage;
  // closest major/minor wins.
  long long score = 0;
  if (!exactBaseMatch) score += 1000000000LL;
  const long long stageDiff = std::abs(req.stageRank - cand.stageRank);
  score += stageDiff * 10000000LL;
  const long long majorDiff = std::abs(req.major - cand.major);
  score += majorDiff * 10000LL;
  const long long minorDiff = std::abs(req.minor - cand.minor);
  score += std::min(minorDiff, 9000LL);
  score += static_cast<long long>(storePriority) * 10LL;
  return score;
}

}  // namespace

std::string canonicalizeMapFamily(std::string_view baseName) {
  const std::string lower = asciiLowerNormalize(baseName);
  struct Alias {
    const char* from;
    const char* to;
  };
  static constexpr Alias kAliases[] = {
    {"cp_prolands", "cp_badlands"},
    {"cp_granary_pro", "cp_granary"},
    {"pl_badwater_pro", "pl_badwater"},
    {"koth_product", "koth_viaduct"},
  };
  for (const auto& alias : kAliases) {
    if (lower == alias.from) return alias.to;
  }
  return lower;
}

ParsedMapVersion parseMapVersion(std::string_view mapName) {
  ParsedMapVersion out;
  out.rawName = stripPathAndExt(mapName);
  out.baseName = out.rawName;
  if (out.rawName.empty()) return out;

  // Locate optional version suffix separated by '_'.
  // Never strip prefix gamemode tokens like "cp_" or "koth_".
  const auto firstSep = out.rawName.find('_');
  if (firstSep != std::string::npos) {
    const auto lastSep = out.rawName.rfind('_');
    if (lastSep > firstSep && lastSep + 1u < out.rawName.size()) {
      const std::string_view tail(out.rawName.data() + lastSep + 1u,
                                    out.rawName.size() - (lastSep + 1u));
      int stage = 0, major = 0, minor = 0;
      if (parseStageToken(tail, stage, major, minor)) {
        out.baseName = out.rawName.substr(0, lastSep);
        out.stageRank = stage;
        out.major = major;
        out.minor = minor;
        out.suffix = std::string(tail);
        out.hasVersion = true;
      }
    }
  }
  out.canonicalFamily = canonicalizeMapFamily(out.baseName);
  return out;
}

std::filesystem::path MapCatalog::workshop440Directory(const std::filesystem::path& tfDirectory) {
  if (tfDirectory.empty()) return {};
  std::error_code ec;
  std::filesystem::path cur = std::filesystem::weakly_canonical(tfDirectory, ec);
  if (ec) cur = tfDirectory.lexically_normal();
  for (int up = 0; up < 5 && !cur.empty(); ++up) {
    const auto candidate = cur / L"steamapps" / L"workshop" / L"content" / L"440";
    if (std::filesystem::is_directory(candidate, ec) && !ec) return candidate;
    if (cur.filename() == L"steamapps") {
      const auto direct = cur / L"workshop" / L"content" / L"440";
      if (std::filesystem::is_directory(direct, ec) && !ec) return direct;
    }
    const auto parent = cur.parent_path();
    if (parent == cur) break;
    cur = parent;
  }
  return {};
}

void MapCatalog::clear() {
  entries_.clear();
}

void MapCatalog::build(const std::filesystem::path& tfDirectory,
                       const std::vector<std::shared_ptr<const VpkArchive>>& archives,
                       const std::vector<std::filesystem::path>& extraDirectories) {
  entries_.clear();
  std::unordered_set<std::string> dedupeKeys;

  const auto addEntry = [&](const std::string& rawName, const std::string& store, int priority,
                            const std::filesystem::path& filePath, const std::string& relPath,
                            bool packed) {
    const std::string stem = stripPathAndExt(rawName);
    if (stem.empty()) return;
    const std::string dedupeKey = store + "|" + stem + "|" + (packed ? relPath : filePath.generic_string());
    if (!dedupeKeys.insert(dedupeKey).second) return;
    MapCatalogEntry entry;
    entry.name = stem;
    entry.store = store;
    entry.storePriority = priority;
    entry.filePath = filePath;
    entry.relativePath = asciiLowerNormalize(relPath);
    entry.packed = packed;
    entry.parsed = parseMapVersion(stem);
    entries_.push_back(std::move(entry));
  };

  const auto scanBspDir = [&](const std::filesystem::path& dir, const std::string& store,
                              int priority, const std::string& relPrefix) {
    std::error_code ec;
    if (dir.empty() || !std::filesystem::is_directory(dir, ec) || ec) return;
    std::vector<std::filesystem::path> found;
    for (const auto& item : std::filesystem::directory_iterator(dir, std::filesystem::directory_options::skip_permission_denied, ec)) {
      if (ec) break;
      std::error_code fileEc;
      if (!item.is_regular_file(fileEc) || fileEc) continue;
      const auto ext = asciiLowerNormalize(item.path().extension().string());
      if (ext != ".bsp") continue;
      found.push_back(item.path());
    }
    std::sort(found.begin(), found.end());
    for (const auto& p : found) {
      const std::string fname = p.filename().string();
      addEntry(p.stem().string(), store, priority, p, relPrefix + fname, false);
    }
  };

  if (!tfDirectory.empty()) {
    // 1. tf/maps
    scanBspDir(tfDirectory / L"maps", "maps", 1, "maps/");
    // 2. tf/download/maps
    scanBspDir(tfDirectory / L"download" / L"maps", "download-maps", 2, "download/maps/");
    // 3. tf/custom/*/maps
    {
      std::error_code ec;
      const auto customDir = tfDirectory / L"custom";
      if (std::filesystem::is_directory(customDir, ec) && !ec) {
        std::vector<std::filesystem::path> subDirs;
        for (const auto& sub : std::filesystem::directory_iterator(customDir, std::filesystem::directory_options::skip_permission_denied, ec)) {
          if (ec) break;
          std::error_code dirEc;
          if (sub.is_directory(dirEc) && !dirEc) subDirs.push_back(sub.path());
        }
        std::sort(subDirs.begin(), subDirs.end());
        for (const auto& sub : subDirs) {
          scanBspDir(sub / L"maps", "custom-maps", 3,
                     "custom/" + sub.filename().string() + "/maps/");
        }
      }
    }
    // 4. Steam Workshop 440
    const auto workshopDir = workshop440Directory(tfDirectory);
    if (!workshopDir.empty()) {
      std::error_code ec;
      std::vector<std::filesystem::path> itemDirs;
      for (const auto& sub : std::filesystem::directory_iterator(workshopDir, std::filesystem::directory_options::skip_permission_denied, ec)) {
        if (ec) break;
        std::error_code dirEc;
        if (sub.is_directory(dirEc) && !dirEc) itemDirs.push_back(sub.path());
      }
      std::sort(itemDirs.begin(), itemDirs.end());
      for (const auto& itemDir : itemDirs) {
        scanBspDir(itemDir, "workshop", 4, "");
        scanBspDir(itemDir / L"maps", "workshop", 4, "maps/");
      }
    }
  }

  for (const auto& dir : extraDirectories) {
    scanBspDir(dir, "extra", 5, "");
  }

  wchar_t* extraEnv = nullptr;
  std::size_t extraLen = 0;
  if (_wdupenv_s(&extraEnv, &extraLen, L"TF2_EXTRA_MAP_DIRS") == 0 && extraEnv != nullptr) {
    std::wstring envStr(extraEnv);
    std::free(extraEnv);
    std::size_t start = 0;
    while (start <= envStr.size()) {
      const auto sep = envStr.find(L';', start);
      const std::wstring token = sep == std::wstring::npos
        ? envStr.substr(start) : envStr.substr(start, sep - start);
      if (!token.empty()) scanBspDir(std::filesystem::path(token), "extra", 5, "");
      if (sep == std::wstring::npos) break;
      start = sep + 1u;
    }
  }

  // 5. Official VPK maps/*.bsp
  for (const auto& archive : archives) {
    if (!archive || archive->entryCount() == 0) continue;
    for (const auto& entryName : archive->list("maps/", ".bsp")) {
      const std::string lower = asciiLowerNormalize(entryName);
      if (lower.rfind("maps/", 0) != 0 || lower.size() <= 9u) continue;
      if (lower.compare(lower.size() - 4u, 4u, ".bsp") != 0) continue;
      addEntry(lower, "vpk", 6, {}, lower, true);
    }
  }
}

MapCatalogMatch MapCatalog::resolve(std::string_view requestedMapName) const {
  MapCatalogMatch match;
  match.requestedName = stripPathAndExt(requestedMapName);
  if (match.requestedName.empty()) {
    match.reason = "empty map name";
    return match;
  }

  // 1. Exact stem match, highest store priority wins.
  const MapCatalogEntry* bestExact = nullptr;
  for (const auto& entry : entries_) {
    if (entry.name != match.requestedName) continue;
    if (!bestExact || entry.storePriority < bestExact->storePriority) {
      bestExact = &entry;
    }
  }
  if (bestExact != nullptr) {
    match.found = true;
    match.usedFallbackVersion = false;
    match.usedFamilyAlias = false;
    match.resolvedName = bestExact->name;
    match.entry = *bestExact;
    match.reason = "exact";
    return match;
  }

  // 2. Nearest-version fallback within same baseName first, then canonicalFamily.
  const ParsedMapVersion req = parseMapVersion(match.requestedName);
  const MapCatalogEntry* bestFallback = nullptr;
  long long bestScore = (std::numeric_limits<long long>::max)();
  bool bestExactBase = false;
  for (const auto& entry : entries_) {
    const bool exactBase = !req.baseName.empty() && entry.parsed.baseName == req.baseName;
    const bool familyMatch = !req.canonicalFamily.empty()
      && entry.parsed.canonicalFamily == req.canonicalFamily;
    if (!exactBase && !familyMatch) continue;
    const long long score = versionDistanceScore(req, entry.parsed, exactBase, entry.storePriority);
    if (!bestFallback || score < bestScore) {
      bestFallback = &entry;
      bestScore = score;
      bestExactBase = exactBase;
    }
  }

  if (bestFallback != nullptr) {
    match.found = true;
    match.usedFallbackVersion = true;
    match.usedFamilyAlias = !bestExactBase;
    match.resolvedName = bestFallback->name;
    match.entry = *bestFallback;
    match.reason = bestExactBase ? "nearby-version" : "family-alias";
    return match;
  }

  match.reason = "not found in maps, download/maps, custom, workshop or vpk";
  return match;
}

bool MapCatalog::readMapBytes(const MapCatalogMatch& match,
                              const std::vector<std::shared_ptr<const VpkArchive>>& archives,
                              std::vector<std::uint8_t>& outBytes,
                              std::string& outReason) {
  outBytes.clear();
  if (!match.found) {
    outReason = match.reason.empty() ? "map not found" : match.reason;
    return false;
  }
  if (match.entry.packed) {
    for (const auto& archive : archives) {
      if (!archive || !archive->contains(match.entry.relativePath)) continue;
      outBytes = archive->read(match.entry.relativePath);
      if (!outBytes.empty()) {
        outReason = "found";
        return true;
      }
    }
    outReason = "vpk map entry could not be read";
    return false;
  }
  if (!readFileBytes(match.entry.filePath, outBytes, outReason)) return false;
  outReason = "found";
  return true;
}

}  // namespace tf2::native
