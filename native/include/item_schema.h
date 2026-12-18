#pragma once

#include <array>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace tf2::native {

struct ItemSchemaEntry {
  int itemDefinitionIndex = -1;
  std::string key;
  std::string itemName;
  std::string itemClass;
  std::string animationSlot;
  std::string itemSlot;
  std::string modelPlayer;
  std::string modelWorld;
  std::string extraWearable;
  std::string extraWearableVm;
  int skinRed = -1;
  int skinBlu = -1;
  bool isAustralium = false;
  std::unordered_map<std::string, std::string> modelPlayerPerClass;
  std::unordered_map<std::string, std::string> visuals;
  bool hasExplicitModel = false;
  std::string prefab;
  std::string holidayRestriction;
};

struct ItemSchemaModelCandidates {
  int itemDefinitionIndex = -1;
  std::string itemClass;
  std::string animationSlot;
  std::string modelPlayer;
  std::string modelWorld;
  std::unordered_map<std::string, std::string> modelPlayerPerClass;
};

struct PlayerBodygroupRule {
  std::string name;
  int value = 0;
};

struct PaintKitEntry {
  int id = -1;
  std::string name;
  std::string description;
  std::unordered_map<std::string, std::string> fields;
};

enum class AppearanceDataStatus { Unknown, Declared, Missing, Unavailable };

struct AppearanceVisualDeclaration {
  std::string key;
  std::string value;
  AppearanceDataStatus resourceStatus = AppearanceDataStatus::Unknown;
};

struct WeaponVisualExtras {
  std::string attachedModel;
  std::string attachedModelVm;
  int weaponSkinOverride = -1;
  int attachedSkinOverride = -1;
  bool isBotkiller = false;
  bool isFestive = false;
  bool isAustralium = false;
};

struct AppearanceResolution {
  int itemDefinitionIndex = -1;
  int paintKitId = -1;
  int skin = -1;
  AppearanceDataStatus itemStatus = AppearanceDataStatus::Unknown;
  AppearanceDataStatus paintKitStatus = AppearanceDataStatus::Unknown;
  AppearanceDataStatus manifestStatus = AppearanceDataStatus::Unavailable;
  AppearanceDataStatus replacementStatus = AppearanceDataStatus::Unavailable;
  std::vector<AppearanceVisualDeclaration> visuals;
};

class ItemSchema final {
public:
  ItemSchema() = default;
  ItemSchema(ItemSchema&&) noexcept = default;
  ItemSchema& operator=(ItemSchema&&) noexcept = default;
  ItemSchema(const ItemSchema&) = delete;
  ItemSchema& operator=(const ItemSchema&) = delete;

  static std::unique_ptr<ItemSchema> load(const std::filesystem::path& path,
                                          std::string& error);
  const ItemSchemaEntry* find(int itemDefinitionIndex) const;
  ItemSchemaModelCandidates modelCandidates(int itemDefinitionIndex) const;
  std::string holidayRestriction(int itemDefinitionIndex) const;
  bool isHalloweenRestricted(int itemDefinitionIndex) const;
  std::vector<PlayerBodygroupRule> playerBodygroups(int itemDefinitionIndex, int team, int style = 0) const;
  const PaintKitEntry* findPaintKit(int paintKitId) const;
  AppearanceResolution resolveAppearance(int itemDefinitionIndex, int paintKitId, int skin) const;
  WeaponVisualExtras weaponExtras(int itemDefinitionIndex, int team, bool festivized, bool australium) const;
  std::size_t paintKitCount() const { return paintKits_.size(); }
  std::size_t size() const { return entries_.size(); }
  const std::filesystem::path& sourcePath() const { return sourcePath_; }

private:
  struct ItemBodygroups {
    std::array<std::vector<PlayerBodygroupRule>, 3> teams;
    std::vector<std::vector<std::string>> styleHides;
  };

  std::filesystem::path sourcePath_;
  std::unordered_map<int, ItemSchemaEntry> entries_;
  std::unordered_map<int, ItemBodygroups> playerBodygroups_;
  std::unordered_map<std::string, ItemSchemaEntry> prefabs_;
  std::unordered_map<int, PaintKitEntry> paintKits_;
};

} // namespace tf2::native
