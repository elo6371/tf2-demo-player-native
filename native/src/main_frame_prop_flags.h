#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>

namespace tf2::native::main_internal {

constexpr std::uint8_t kPropPathFlagAnimatedDoor   = 1u << 0;
constexpr std::uint8_t kPropPathFlagHeavySentry    = 1u << 1;
constexpr std::uint8_t kPropPathFlagResupplyLocker = 1u << 2;

inline std::uint8_t lookupPropPathFlags(const std::string& path) {
  if (path.empty() || path.size() > 512u) return 0u;
  static std::unordered_map<std::string, std::uint8_t> s_cache;
  if (const auto it = s_cache.find(path); it != s_cache.end()) {
    return it->second;
  }
  std::uint8_t flags = 0u;
  if (path.find("door_slide") != std::string::npos
      || path.find("main_entrance_door") != std::string::npos
      || path.find("lastmanhole") != std::string::npos
      || path.find("_dynamic.mdl") != std::string::npos) {
    flags |= kPropPathFlagAnimatedDoor;
  }
  if (path.find("_heavy.mdl") != std::string::npos) {
    flags |= kPropPathFlagHeavySentry;
  }
  if (path == "models/props_gameplay/resupply_locker.mdl") {
    flags |= kPropPathFlagResupplyLocker;
  }
  if (s_cache.size() < 4096u) {
    s_cache.emplace(path, flags);
  }
  return flags;
}

} // namespace tf2::native::main_internal
