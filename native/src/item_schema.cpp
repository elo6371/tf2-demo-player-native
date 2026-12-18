#include "item_schema.h"

#include <algorithm>
#include <charconv>
#include <cctype>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>
#include <string_view>
#include <unordered_set>

namespace tf2::native {
namespace {

struct Node {
  std::string key;
  std::string value;
  std::vector<Node> children;
};

class Parser {
public:
  explicit Parser(std::string text) : text_(std::move(text)) {}

  bool parse(Node& root, std::string& error) {
    root = {};
    skipSpaceAndComments();
    while (pos_ < text_.size()) {
      Node node;
      if (!parseNode(node, error)) return false;
      root.children.push_back(std::move(node));
      skipSpaceAndComments();
    }
    return true;
  }

private:
  bool token(std::string& out, std::string& error) {
    skipSpaceAndComments();
    if (pos_ >= text_.size()) { error = "unexpected end of KeyValues"; return false; }
    if (text_[pos_] == '"') {
      ++pos_;
      out.clear();
      while (pos_ < text_.size()) {
        const char c = text_[pos_++];
        if (c == '"') return true;
        if (c == '\\' && pos_ < text_.size()) {
          const char escaped = text_[pos_++];
          out.push_back(escaped == 'n' ? '\n' : escaped);
        } else out.push_back(c);
      }
      error = "unterminated quoted token";
      return false;
    }
    const auto begin = pos_;
    while (pos_ < text_.size() && text_[pos_] != '{' && text_[pos_] != '}'
           && text_[pos_] != ' ' && text_[pos_] != '\t' && text_[pos_] != '\r'
           && text_[pos_] != '\n') ++pos_;
    if (begin == pos_) { error = "empty KeyValues token"; return false; }
    out.assign(text_, begin, pos_ - begin);
    return true;
  }

  void skipSpaceAndComments() {
    for (;;) {
      while (pos_ < text_.size() && (text_[pos_] == ' ' || text_[pos_] == '\t'
             || text_[pos_] == '\r' || text_[pos_] == '\n')) ++pos_;
      if (pos_ + 1 < text_.size() && text_[pos_] == '/' && text_[pos_ + 1] == '/') {
        pos_ += 2;
        while (pos_ < text_.size() && text_[pos_] != '\n') ++pos_;
        continue;
      }
      return;
    }
  }

  bool parseNode(Node& node, std::string& error) {
    if (!token(node.key, error)) return false;
    skipSpaceAndComments();
    if (pos_ < text_.size() && text_[pos_] == '{') {
      ++pos_;
      for (;;) {
        skipSpaceAndComments();
        if (pos_ >= text_.size()) { error = "unterminated KeyValues block"; return false; }
        if (text_[pos_] == '}') { ++pos_; return true; }
        Node child;
        if (!parseNode(child, error)) return false;
        node.children.push_back(std::move(child));
      }
    }
    return token(node.value, error);
  }

  std::string text_;
  std::size_t pos_ = 0;
};

const Node* child(const Node& node, std::string_view name) {
  for (const auto& c : node.children) if (c.key == name) return &c;
  return nullptr;
}

std::string value(const Node* node, std::string_view name) {
  const auto* found = node ? child(*node, name) : nullptr;
  return found && found->children.empty() ? found->value : std::string{};
}

void collectValues(const Node* node, std::unordered_map<std::string, std::string>& output) {
  if (!node) return;
  for (const auto& c : node->children) if (c.children.empty()) output[c.key] = c.value;
}

void collectLeaves(const Node* node, const std::string& prefix,
                   std::unordered_map<std::string, std::string>& output) {
  if (!node) return;
  for (const auto& childNode : node->children) {
    const std::string key = prefix.empty() ? childNode.key : prefix + "." + childNode.key;
    if (childNode.children.empty()) output[key] = childNode.value;
    else collectLeaves(&childNode, key, output);
  }
}

PaintKitEntry readPaintKit(const Node& node, int id) {
  PaintKitEntry result;
  result.id = id;
  result.name = value(&node, "name");
  result.description = value(&node, "description_string");
  collectValues(&node, result.fields);
  return result;
}

bool parseIndex(std::string_view text, int& result) {
  const auto* begin = text.data();
  const auto* end = begin + text.size();
  auto parsed = std::from_chars(begin, end, result);
  return parsed.ec == std::errc{} && parsed.ptr == end;
}

constexpr std::array<std::string_view, 3> kBodygroupVisualSections{"visuals", "visuals_red", "visuals_blu"};

std::size_t bodygroupTeamSection(int team) {
  if (team == 2) return 1;
  if (team == 3) return 2;
  return 0;
}

std::string bodygroupKey(std::string name) {
  for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return name;
}

struct BodygroupSection {
  bool present = false;
  std::string base;
  std::map<std::string, int> rules;
};

struct BodygroupDeclarations {
  std::array<BodygroupSection, kBodygroupVisualSections.size()> sections;
  std::vector<std::pair<std::string, std::vector<std::string>>> styles;
};

void readBodygroupDeclarations(const Node& item, BodygroupDeclarations& output) {
  for (std::size_t i = 0; i < kBodygroupVisualSections.size(); ++i) {
    const Node* visuals = child(item, kBodygroupVisualSections[i]);
    if (!visuals && i == 2) visuals = child(item, "visuals_blue");
    if (!visuals) continue;
    auto& section = output.sections[i];
    section.present = true;
    if (const Node* base = child(*visuals, "use_visualsblock_as_base")) section.base = base->value;
    if (const Node* groups = child(*visuals, "player_bodygroups")) {
      for (const auto& group : groups->children) {
        int state = 0;
        if (group.children.empty() && parseIndex(group.value, state)) {
          section.rules[bodygroupKey(group.key)] = state;
        }
      }
    }
    if (i != 0) continue;
    if (const Node* styles = child(*visuals, "styles")) {
      for (const auto& style : styles->children) {
        auto found = std::find_if(output.styles.begin(), output.styles.end(),
          [&](const auto& previous) { return previous.first == style.key; });
        if (found == output.styles.end()) {
          output.styles.emplace_back(style.key, std::vector<std::string>{});
          found = std::prev(output.styles.end());
        }
        if (const Node* groups = child(style, "additional_hidden_bodygroups")) {
          for (const auto& group : groups->children) found->second.push_back(bodygroupKey(group.key));
        }
      }
    }
  }
}

void collectBodygroupDeclarations(const Node& item, const Node* prefabs,
    std::unordered_set<const Node*>& chain, BodygroupDeclarations& output) {
  if (!chain.insert(&item).second) return;
  if (prefabs) {
    std::vector<std::string> names;
    std::istringstream source(value(&item, "prefab"));
    for (std::string name; source >> name;) names.push_back(std::move(name));
    // Source layers complete prefab trees right to left, then the item itself.
    for (auto it = names.rbegin(); it != names.rend(); ++it) {
      if (const Node* parent = child(*prefabs, *it)) {
        collectBodygroupDeclarations(*parent, prefabs, chain, output);
      }
    }
  }
  readBodygroupDeclarations(item, output);
  chain.erase(&item);
}

} // namespace

std::unique_ptr<ItemSchema> ItemSchema::load(const std::filesystem::path& path,
                                             std::string& error) {
  std::ifstream input(path, std::ios::binary);
  if (!input) { error = "cannot open items_game.txt: " + path.string(); return nullptr; }
  std::ostringstream data;
  data << input.rdbuf();
  Node root;
  Parser parser(data.str());
  if (!parser.parse(root, error)) return nullptr;
  const Node* game = child(root, "items_game");
  const Node* items = game ? child(*game, "items") : nullptr;
  if (!items) { error = "items_game.txt has no top-level items block"; return nullptr; }

  auto schema = std::unique_ptr<ItemSchema>(new ItemSchema());
  schema->sourcePath_ = path;
  const Node* prefabs = game ? child(*game, "prefabs") : nullptr;
  if (prefabs) {
    for (const auto& prefab : prefabs->children) {
      ItemSchemaEntry entry;
      entry.key = prefab.key;
      entry.itemClass = value(&prefab, "item_class");
      entry.animationSlot = value(&prefab, "anim_slot");
      entry.itemSlot = value(&prefab, "item_slot");
      entry.modelPlayer = value(&prefab, "model_player");
      entry.modelWorld = value(&prefab, "model_world");
      entry.extraWearable = value(&prefab, "extra_wearable");
      entry.extraWearableVm = value(&prefab, "extra_wearable_vm");
      entry.prefab = value(&prefab, "prefab");
      entry.holidayRestriction = value(&prefab, "holiday_restriction");
      collectValues(child(prefab, "model_player_per_class"), entry.modelPlayerPerClass);
      collectLeaves(child(prefab, "visuals"), {}, entry.visuals);
      schema->prefabs_[prefab.key] = std::move(entry);
    }
  }
  if (const Node* paintKits = game ? child(*game, "paint_kits") : nullptr) {
    for (const auto& paintKit : paintKits->children) {
      int id = -1;
      if (parseIndex(paintKit.key, id)) schema->paintKits_[id] = readPaintKit(paintKit, id);
    }
  }
  for (const auto& item : items->children) {
    int id = -1;
    if (!parseIndex(item.key, id)) continue;
    BodygroupDeclarations declarations;
    std::unordered_set<const Node*> chain;
    collectBodygroupDeclarations(item, prefabs, chain, declarations);
    ItemBodygroups bodygroups;
    for (std::size_t i = 0; i < declarations.sections.size(); ++i) {
      auto& section = declarations.sections[i];
      const auto base = std::find(kBodygroupVisualSections.begin(),
        kBodygroupVisualSections.begin() + i, section.base);
      // Inherit generic visuals player_bodygroups into team blocks unless explicitly overridden.
      if (!section.present && i != 0) {
        section.rules = declarations.sections[0].rules;
      } else if (base != kBodygroupVisualSections.begin() + i) {
        const auto& inherited = declarations.sections[base - kBodygroupVisualSections.begin()].rules;
        section.rules.insert(inherited.begin(), inherited.end());
      } else if (i != 0 && !declarations.sections[0].rules.empty()) {
        section.rules.insert(declarations.sections[0].rules.begin(), declarations.sections[0].rules.end());
      }
      for (const auto& [name, state] : section.rules) bodygroups.teams[i].push_back({name, state});
    }
    bool hasStyleHides = false;
    for (auto& style : declarations.styles) {
      hasStyleHides |= !style.second.empty();
      bodygroups.styleHides.push_back(std::move(style.second));
    }
    if (hasStyleHides || std::any_of(bodygroups.teams.begin(), bodygroups.teams.end(),
        [](const auto& rules) { return !rules.empty(); })) {
      schema->playerBodygroups_[id] = std::move(bodygroups);
    }
    ItemSchemaEntry entry;
    entry.itemDefinitionIndex = id;
    entry.key = item.key;
    entry.itemName = value(&item, "item_name");
    entry.itemClass = value(&item, "item_class");
    entry.animationSlot = value(&item, "anim_slot");
    entry.itemSlot = value(&item, "item_slot");
    entry.modelPlayer = value(&item, "model_player");
    entry.modelWorld = value(&item, "model_world");
    entry.extraWearable = value(&item, "extra_wearable");
    entry.extraWearableVm = value(&item, "extra_wearable_vm");
    entry.prefab = value(&item, "prefab");
    entry.holidayRestriction = value(&item, "holiday_restriction");
    collectValues(child(item, "model_player_per_class"), entry.modelPlayerPerClass);
    collectLeaves(child(item, "visuals"), {}, entry.visuals);
    auto readSkin = [](const Node* block) -> int {
      if (!block) return -1;
      int s = -1;
      return parseIndex(value(block, "skin"), s) ? s : -1;
    };
    const int baseSkin = readSkin(child(item, "visuals"));
    entry.skinRed = readSkin(child(item, "visuals_red"));
    entry.skinBlu = readSkin(child(item, "visuals_blu"));
    if (entry.skinBlu < 0) entry.skinBlu = readSkin(child(item, "visuals_blue"));
    if (entry.skinRed < 0) entry.skinRed = baseSkin;
    if (entry.skinBlu < 0) entry.skinBlu = baseSkin;
    if (const Node* sa = child(item, "static_attrs")) {
      int av = 0;
      if (parseIndex(value(sa, "is australium item"), av) && av != 0) entry.isAustralium = true;
    }
    entry.hasExplicitModel = !entry.modelPlayer.empty() || !entry.modelWorld.empty()
      || !entry.modelPlayerPerClass.empty();
    schema->entries_[id] = std::move(entry);
  }
  if (schema->entries_.empty()) { error = "items block contains no numeric item definitions"; return nullptr; }
  return schema;
}

const ItemSchemaEntry* ItemSchema::find(int itemDefinitionIndex) const {
  const auto it = entries_.find(itemDefinitionIndex);
  return it == entries_.end() ? nullptr : &it->second;
}

ItemSchemaModelCandidates ItemSchema::modelCandidates(int itemDefinitionIndex) const {
  ItemSchemaModelCandidates result;
  result.itemDefinitionIndex = itemDefinitionIndex;
  const auto found = entries_.find(itemDefinitionIndex);
  if (found == entries_.end()) return result;
  ItemSchemaEntry merged = found->second;
  std::vector<std::string> queue;
  const auto append = [&](const std::string& value) {
    std::size_t start = 0;
    while (start < value.size()) {
      while (start < value.size() && std::isspace(static_cast<unsigned char>(value[start]))) ++start;
      const auto end = value.find_first_of(" \t\r\n", start);
      if (start < value.size()) queue.push_back(value.substr(start, end == std::string::npos ? end : end - start));
      if (end == std::string::npos) break;
      start = end;
    }
  };
  append(merged.prefab);
  for (std::size_t i = 0; i < queue.size() && i < 32; ++i) {
    const auto prefab = prefabs_.find(queue[i]);
    if (prefab == prefabs_.end()) continue;
    const auto& source = prefab->second;
    if (merged.itemClass.empty()) merged.itemClass = source.itemClass;
    if (merged.animationSlot.empty()) merged.animationSlot = source.animationSlot;
    if (merged.itemSlot.empty()) merged.itemSlot = source.itemSlot;
    if (merged.modelPlayer.empty()) merged.modelPlayer = source.modelPlayer;
    if (merged.modelWorld.empty()) merged.modelWorld = source.modelWorld;
    for (const auto& model : source.modelPlayerPerClass) merged.modelPlayerPerClass.emplace(model);
    append(source.prefab);
  }
  result.itemClass = std::move(merged.itemClass);
  result.animationSlot = merged.animationSlot.empty() || merged.animationSlot == "FORCE_NOT_USED"
    ? std::move(merged.itemSlot) : std::move(merged.animationSlot);
  result.modelPlayer = std::move(merged.modelPlayer);
  result.modelWorld = std::move(merged.modelWorld);
  result.modelPlayerPerClass = std::move(merged.modelPlayerPerClass);
  return result;
}

std::string ItemSchema::holidayRestriction(int itemDefinitionIndex) const {
  const auto found = entries_.find(itemDefinitionIndex);
  if (found == entries_.end()) return {};
  if (!found->second.holidayRestriction.empty()) return found->second.holidayRestriction;
  std::vector<std::string> queue;
  const auto append = [&](const std::string& val) {
    std::size_t start = 0;
    while (start < val.size()) {
      while (start < val.size() && std::isspace(static_cast<unsigned char>(val[start]))) ++start;
      const auto end = val.find_first_of(" \t\r\n", start);
      if (start < val.size()) queue.push_back(val.substr(start, end == std::string::npos ? end : end - start));
      if (end == std::string::npos) break;
      start = end;
    }
  };
  append(found->second.prefab);
  for (std::size_t i = 0; i < queue.size() && i < 32; ++i) {
    const auto prefab = prefabs_.find(queue[i]);
    if (prefab == prefabs_.end()) continue;
    if (!prefab->second.holidayRestriction.empty()) return prefab->second.holidayRestriction;
    append(prefab->second.prefab);
  }
  return {};
}

bool ItemSchema::isHalloweenRestricted(int itemDefinitionIndex) const {
  std::string h = holidayRestriction(itemDefinitionIndex);
  for (char& ch : h) {
    if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
  }
  return h.find("halloween") != std::string::npos || h.find("fullmoon") != std::string::npos;
}

std::vector<PlayerBodygroupRule> ItemSchema::playerBodygroups(int itemDefinitionIndex, int team, int style) const {
  const auto item = playerBodygroups_.find(itemDefinitionIndex);
  if (item == playerBodygroups_.end()) return {};
  auto rules = item->second.teams[bodygroupTeamSection(team)];
  if (style < 0 || static_cast<std::size_t>(style) >= item->second.styleHides.size()) return rules;
  for (const auto& name : item->second.styleHides[static_cast<std::size_t>(style)]) {
    const auto found = std::lower_bound(rules.begin(), rules.end(), name,
      [](const PlayerBodygroupRule& rule, const std::string& key) { return rule.name < key; });
    if (found == rules.end() || found->name != name) rules.insert(found, {name, 1});
    else found->value = 1;
  }
  return rules;
}

const PaintKitEntry* ItemSchema::findPaintKit(int paintKitId) const {
  const auto found = paintKits_.find(paintKitId);
  return found == paintKits_.end() ? nullptr : &found->second;
}

WeaponVisualExtras ItemSchema::weaponExtras(int itemDefinitionIndex, int team,
    bool festivized, bool australium) const {
  WeaponVisualExtras out;
  const auto found = entries_.find(itemDefinitionIndex);
  if (found == entries_.end()) {
    if (australium) {
      out.isAustralium = true;
      out.weaponSkinOverride = 8;
    }
    return out;
  }
  const auto& entry = found->second;
  out.isAustralium = australium || entry.isAustralium || itemDefinitionIndex == 1071;
  if (out.isAustralium) {
    out.weaponSkinOverride = itemDefinitionIndex == 1071 ? 1 : 8;
  }
  const int teamSkin = (team == 3) ? entry.skinBlu : entry.skinRed;
  std::string extraW = entry.extraWearable;
  std::string extraWVm = entry.extraWearableVm;
  std::string attached;
  std::string attachedFestive;
  auto extractFromVisuals = [&](const std::unordered_map<std::string, std::string>& vis) {
    if (attached.empty()) {
      if (const auto it = vis.find("attached_models.0.model"); it != vis.end()) attached = it->second;
    }
    if (attachedFestive.empty()) {
      if (const auto it = vis.find("attached_models_festive.0.model"); it != vis.end()) attachedFestive = it->second;
    }
  };
  extractFromVisuals(entry.visuals);
  std::vector<std::string> queue;
  const auto appendPrefabs = [&](const std::string& p) {
    std::size_t start = 0;
    while (start < p.size()) {
      while (start < p.size() && std::isspace(static_cast<unsigned char>(p[start]))) ++start;
      const auto end = p.find_first_of(" \t\r\n", start);
      if (start < p.size()) queue.push_back(p.substr(start, end == std::string::npos ? end : end - start));
      if (end == std::string::npos) break;
      start = end;
    }
  };
  appendPrefabs(entry.prefab);
  for (std::size_t i = 0; i < queue.size() && i < 32; ++i) {
    const auto pit = prefabs_.find(queue[i]);
    if (pit == prefabs_.end()) continue;
    if (extraW.empty()) extraW = pit->second.extraWearable;
    if (extraWVm.empty()) extraWVm = pit->second.extraWearableVm;
    extractFromVisuals(pit->second.visuals);
    appendPrefabs(pit->second.prefab);
  }
  if (!extraW.empty() || !extraWVm.empty()) {
    out.isBotkiller = extraW.find("mvm_loot") != std::string::npos
      || extraWVm.find("mvm_loot") != std::string::npos
      || extraW.find("fob_") != std::string::npos;
    out.attachedModel = !extraW.empty() ? extraW : extraWVm;
    out.attachedModelVm = !extraWVm.empty() ? extraWVm : extraW;
    if (teamSkin >= 0) out.attachedSkinOverride = teamSkin;
  } else if (!attached.empty()) {
    out.isFestive = true;
    out.attachedModel = attached;
    out.attachedModelVm = attached;
    if (teamSkin >= 0) out.attachedSkinOverride = teamSkin;
  } else if (festivized && !attachedFestive.empty()) {
    out.isFestive = true;
    out.attachedModel = attachedFestive;
    out.attachedModelVm = attachedFestive;
  }
  if (out.weaponSkinOverride < 0 && teamSkin >= 0 && !out.isBotkiller && out.attachedModel.empty()) {
    out.weaponSkinOverride = teamSkin;
  }
  return out;
}

AppearanceResolution ItemSchema::resolveAppearance(int itemDefinitionIndex, int paintKitId, int skin) const {
  AppearanceResolution result;
  result.itemDefinitionIndex = itemDefinitionIndex;
  result.paintKitId = paintKitId;
  result.skin = skin;
  if (itemDefinitionIndex >= 0) {
    const auto item = entries_.find(itemDefinitionIndex);
    result.itemStatus = item == entries_.end() ? AppearanceDataStatus::Missing : AppearanceDataStatus::Declared;
    if (item != entries_.end()) {
      result.visuals.reserve(item->second.visuals.size());
      for (const auto& visual : item->second.visuals)
        result.visuals.push_back({visual.first, visual.second, AppearanceDataStatus::Unknown});
    }
  }
  if (paintKitId >= 0) {
    result.paintKitStatus = paintKits_.find(paintKitId) == paintKits_.end()
      ? AppearanceDataStatus::Missing : AppearanceDataStatus::Declared;
  }
  return result;
}

} // namespace tf2::native
