#include "item_schema.h"
#include "model_loader.h"
#include "player_bodygroups.h"

#include <vector>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <Windows.h>

int main() {
  namespace tf = tf2::native;
  wchar_t directory[MAX_PATH]{}, filename[MAX_PATH]{};
  const DWORD directoryLength = GetTempPathW(MAX_PATH, directory);
  if (!directoryLength || directoryLength >= MAX_PATH
      || !GetTempFileNameW(directory, L"tbg", 0, filename)) return 2;
  const std::filesystem::path path(filename);
  {
    std::ofstream output(path);
    output << R"kv("items_game"
    {
      "prefabs"
      {
        "base_hat" { "visuals" { "player_bodygroups" { "HAT" "1" "helmet" "1" } } }
      }
      "items"
      {
        "1" { "prefab" "base_hat"
          "visuals" { "player_bodygroups" { "headphones" "1" "missing" "1" } }
          "visuals_blue" { "player_bodygroups" { "hat" "0" "headphones" "1" } }
        }
        "2" { "visuals" { "player_bodygroups" { "hat" "0" "headphones" "0" } } }
        "3" { "visuals" { "player_bodygroups" { "dogtags" "1" } } }
        "4" { "visuals" { "styles" { "0" { "additional_hidden_bodygroups" { "dogtags" "1" } }
                                    "1" { "additional_hidden_bodygroups" { "hat" "1" } } } } }
      }
    })kv";
  }
  std::string error;
  auto schema = tf::ItemSchema::load(path, error);
  std::error_code ignored;
  std::filesystem::remove(path, ignored);
  if (!schema) {
    std::fprintf(stderr, "schema fixture: %s\n", error.c_str());
    return 2;
  }
  const std::vector<tf::ModelBodyPart> parts{
    {"hat", 2, 1, 0}, {"headphones", 2, 2, 0},
    {"helmet", 1, 4, 0}, {"dogtags", 2, 4, 0},
  };
  const std::vector<int> hat{1};
  const std::vector<int> style{4};
  const auto check = [](const char* label, std::uint32_t actual, std::uint32_t expected) {
    if (actual == expected) return true;
    std::fprintf(stderr, "%s: actual=%u expected=%u\n", label, actual, expected);
    return false;
  };
  bool ok = check("wearable + active weapon", tf::computePlayerBody(parts, *schema, 2, hat, 3), 7);
  ok &= check("team override", tf::computePlayerBody(parts, *schema, 3, hat, -1), 2);
  ok &= check("default style only", tf::computePlayerBody(parts, *schema, 2, style, -1), 4);
  ok &= check("zero rules", tf::computePlayerBody(parts, *schema, 2, {}, 2), 0);
  ok &= check("no items", tf::computePlayerBody(parts, *schema, 2, {}, -1), 0);
  if (ok) std::puts("player bodygroups: 5 assertions passed");
  return ok ? 0 : 1;
}
