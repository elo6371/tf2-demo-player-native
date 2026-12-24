#include "player_bodygroups.h"

#include "item_schema.h"
#include "model_loader.h"

#include <algorithm>
#include <cstring>
#include <limits>

namespace tf2::native {

std::uint32_t computePlayerBody(const std::vector<ModelBodyPart>& parts, const ItemSchema& schema,
    int team, const std::vector<int>& wearables, int activeWeapon,
    std::uint32_t baseBody, const std::vector<int>* allWeapons) {
  std::uint32_t body = baseBody;
  const auto apply = [&](int item, bool allowHandsHide) {
    if (item < 0) return;
    for (const auto& rule : schema.playerBodygroups(item, team, 0)) {
      if (rule.value < 0) continue;
      if (!allowHandsHide && _stricmp(rule.name.c_str(), "hands") == 0) continue;
      const char* lookupName = (_stricmp(rule.name.c_str(), "whole_head") == 0)
        ? "head" : rule.name.c_str();
      const auto part = std::find_if(parts.begin(), parts.end(), [&](const ModelBodyPart& candidate) {
        return _stricmp(candidate.name.c_str(), lookupName) == 0;
      });
      if (part == parts.end() || part->base <= 0 || part->modelCount <= 1) continue;
      const auto base = static_cast<std::uint32_t>(part->base);
      const auto models = static_cast<std::uint32_t>(part->modelCount);
      const auto desired = static_cast<std::uint32_t>(rule.value);
      if (desired >= models) continue;
      const auto current = (body / base) % models;
      if (desired == 0 && current == 0) continue;
      const auto next = static_cast<std::uint64_t>(body)
        - static_cast<std::uint64_t>(current) * base
        + static_cast<std::uint64_t>(desired) * base;
      if (next <= (std::numeric_limits<std::uint32_t>::max)()) body = static_cast<std::uint32_t>(next);
    }
  };
  for (int item : wearables) apply(item, true);
  if (allWeapons != nullptr) {
    for (int w : *allWeapons) apply(w, false);
  }
  if (activeWeapon >= 0) apply(activeWeapon, true);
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
