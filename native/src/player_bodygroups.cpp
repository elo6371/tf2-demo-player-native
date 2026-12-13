#include "player_bodygroups.h"

#include "item_schema.h"
#include "model_loader.h"

#include <algorithm>
#include <cstring>
#include <limits>

namespace tf2::native {

std::uint32_t computePlayerBody(const std::vector<ModelBodyPart>& parts, const ItemSchema& schema,
    int team, const std::vector<int>& wearables, int activeWeapon) {
  std::uint32_t body = 0;
  const auto apply = [&](int item) {
    for (const auto& rule : schema.playerBodygroups(item, team)) {
      if (rule.value != 1) continue;
      const auto part = std::find_if(parts.begin(), parts.end(), [&](const ModelBodyPart& candidate) {
        return _stricmp(candidate.name.c_str(), rule.name.c_str()) == 0;
      });
      if (part == parts.end() || part->base <= 0 || part->modelCount <= 1) continue;
      const auto base = static_cast<std::uint32_t>(part->base);
      const auto models = static_cast<std::uint32_t>(part->modelCount);
      const auto current = (body / base) % models;
      const auto next = static_cast<std::uint64_t>(body) - static_cast<std::uint64_t>(current) * base + base;
      if (next <= (std::numeric_limits<std::uint32_t>::max)()) body = static_cast<std::uint32_t>(next);
    }
  };
  for (int item : wearables) apply(item);
  if (activeWeapon >= 0) apply(activeWeapon);
  return body;
}

std::string selectedPlayerBodygroups(const std::vector<ModelBodyPart>& parts, std::uint32_t body) {
  std::string names;
  for (const auto& part : parts) {
    if (part.base <= 0 || part.modelCount <= 1) continue;
    const auto selected = (body / static_cast<std::uint32_t>(part.base))
      % static_cast<std::uint32_t>(part.modelCount);
    if (selected != 1) continue;
    if (!names.empty()) names += ',';
    names += part.name;
  }
  return names.empty() ? "-" : names;
}

}  // namespace tf2::native
