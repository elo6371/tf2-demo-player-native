#pragma once

#include <cstdint>
#include <vector>
#include <string>

namespace tf2::native {

class ItemSchema;
struct ModelBodyPart;

std::uint32_t computePlayerBody(const std::vector<ModelBodyPart>& parts, const ItemSchema& schema,
    int team, const std::vector<int>& wearables, int activeWeapon,
    std::uint32_t baseBody = 0u, const std::vector<int>* allWeapons = nullptr);
std::string selectedPlayerBodygroups(const std::vector<ModelBodyPart>& parts, std::uint32_t body);

}  // namespace tf2::native
