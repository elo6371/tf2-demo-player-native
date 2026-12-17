#include "asset_lookup.h"
#include "asset_root.h"
#include "demo_match_timeline.h"
#include "mod_textures.h"
#include "vpk_archive.h"

#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace {

int g_passed = 0;
int g_failed = 0;

void check(bool cond, const char* label) {
  if (cond) {
    ++g_passed;
  } else {
    ++g_failed;
    std::fprintf(stderr, "FAIL: %s\n", label);
  }
}

void runUnitTests() {
  const char* sample = R"kv(
"sprites/640_hud"
{
  TextureFileRefs
  {
    "dfile" { "prefix" "d_" }
    "dnegfile" { "prefix" "dneg_" }
  }
  TextureData
  {
    "scattergun" { "dfile" "HUD/d_images" "dnegfile" "HUD/dneg_images" "x" "96" "y" "192" "width" "96" "height" "32" }
    "headshot" { "dfile" "HUD/d_images" "dnegfile" "HUD/dneg_images" "x" "0" "y" "128" "width" "64" "height" "32" }
    "backstab" { "dfile" "HUD/d_images" "dnegfile" "HUD/dneg_images" "x" "0" "y" "160" "width" "64" "height" "32" }
    "telefrag" { "dfile" "HUD/d_images" "dnegfile" "HUD/dneg_images" "x" "0" "y" "192" "width" "64" "height" "32" }
    "bleed_kill" { "dfile" "HUD/d_images_v2" "dnegfile" "HUD/dneg_images_v2" "x" "0" "y" "0" "width" "64" "height" "32" }
    "deflect_rocket" { "dfile" "HUD/d_images" "dnegfile" "HUD/dneg_images" "x" "64" "y" "0" "width" "96" "height" "32" }
    "skull" { "dfile" "HUD/d_images" "dnegfile" "HUD/dneg_images" "x" "96" "y" "288" "width" "96" "height" "32" }
    "font_only" { "file" "resource/tf.ttf" "x" "0" "y" "0" }
  }
}
)kv";

  tf2::native::ModTextureIndex index;
  std::string err;
  check(tf2::native::parseModTextures(sample, index, &err), "parse-mod-textures-sample");
  check(index.entries.size() == 7, "parse-skips-non-texturedata");
  check(index.skippedEntries == 1, "parse-counts-skipped");
  check(index.find("SCATTERGUN") != nullptr, "find-case-insensitive");
  check(tf2::native::normalizeModTextureVtfPath("HUD/d_images_v2") == "materials/hud/d_images_v2.vtf",
      "normalize-vtf-path");

  check(tf2::native::resolveKillIconKey("sniperrifle", "sniperrifle", 1, index) == "headshot",
      "resolve-headshot");
  check(tf2::native::resolveKillIconKey("knife", "knife", 2, index) == "backstab",
      "resolve-backstab");
  check(tf2::native::resolveKillIconKey("teleporter", "teleporter", 16, index) == "telefrag",
      "resolve-telefrag");
  check(tf2::native::resolveKillIconKey("tribal_kukri", "tribal_kukri", 34, index) == "bleed_kill",
      "resolve-bleed");
  check(tf2::native::resolveKillIconKey("deflect_rocket", "deflect_rocket", 0, index) == "deflect_rocket",
      "resolve-deflect");
  check(tf2::native::resolveKillIconKey("unknown_gun", "unknown_gun", 0, index) == "skull",
      "resolve-fallback-skull");

  tf2::native::DemoNetworkSummary summary;
  summary.userInfos.push_back(tf2::native::DemoUserInfoEntry{0, 1, 10, "Alice", "STEAM_0:1:1"});
  summary.userInfos.push_back(tf2::native::DemoUserInfoEntry{0, 2, 20, "Bob", "STEAM_0:1:2"});
  summary.userInfos.push_back(tf2::native::DemoUserInfoEntry{0, 3, 30, "Carol", "STEAM_0:1:3"});
  {
    tf2::native::DemoGameEvent ev;
    ev.tick = 100;
    ev.name = "player_death";
    ev.fields = {
        {"userid", "20"}, {"attacker", "10"}, {"assister", "30"},
        {"weapon", "sniperrifle"}, {"weapon_logclassname", "sniperrifle"},
        {"weaponid", "14"}, {"customkill", "1"}, {"damagebits", "1048576"},
        {"death_flags", "0"}, {"silent_kill", "0"}, {"victim_entindex", "2"},
    };
    summary.gameEvents.push_back(std::move(ev));
  }
  {
    tf2::native::DemoGameEvent ev;
    ev.tick = 120;
    ev.name = "player_death";
    ev.fields = {
        {"userid", "20"}, {"attacker", "10"}, {"assister", "65535"},
        {"weapon", "eternal_reward"}, {"weapon_logclassname", "eternal_reward"},
        {"customkill", "2"}, {"damagebits", "0"}, {"silent_kill", "1"}, {"victim_entindex", "2"},
    };
    summary.gameEvents.push_back(std::move(ev));
  }
  {
    tf2::native::DemoGameEvent ev;
    ev.tick = 140;
    ev.name = "object_destroyed";
    ev.fields = {
        {"userid", "20"}, {"attacker", "10"}, {"assister", "30"},
        {"weapon", "tf_projectile_rocket"}, {"weapon_logclassname", "tf_projectile_rocket"},
        {"objecttype", "2"}, {"was_building", "0"},
    };
    summary.gameEvents.push_back(std::move(ev));
  }
  const auto timeline = tf2::native::buildMatchTimeline(summary, nullptr);
  check(timeline.killCount == 2 && timeline.kills.size() == 2, "timeline-kill-count");
  check(timeline.kills[0].crit && timeline.kills[0].customKill == 1, "timeline-crit-headshot");
  check(timeline.kills[0].assisterKnown && timeline.kills[0].assisterName == "Carol",
      "timeline-assister-resolved");
  check(timeline.kills[1].silentKill, "timeline-silent-kill-flagged");
  check(timeline.objectKillCount == 1 && timeline.objectKills.size() == 1, "timeline-object-count");
  check(timeline.objectKills[0].isObject && timeline.objectKills[0].objectType == 2
      && timeline.objectKills[0].victimName == "Sentry (Bob)", "timeline-object-sentry");
}

void runRealTf2Test(const std::filesystem::path& tfDir) {
  std::error_code ec;
  if (!std::filesystem::is_directory(tfDir, ec)) return;
  tf2::native::AssetStoreChain chain(tfDir);
  for (const char* name : {"tf2_misc_dir.vpk", "tf2_textures_dir.vpk"}) {
    const auto p = tfDir / name;
    auto arch = std::make_shared<tf2::native::VpkArchive>();
    std::string err;
    if (arch->open(p, &err)) {
      chain.addArchive(arch, p);
    }
  }
  const auto lookup = chain.lookup("scripts/mod_textures.txt");
  check(lookup.found() && !lookup.bytes.empty(), "real-vpk-mod-textures-found");
  if (!lookup.found()) return;
  tf2::native::ModTextureIndex index;
  std::string err;
  const std::string_view text(reinterpret_cast<const char*>(lookup.bytes.data()), lookup.bytes.size());
  check(tf2::native::parseModTextures(text, index, &err), "real-vpk-mod-textures-parse");
  check(index.entries.size() > 100, "real-vpk-mod-textures-entries-gt-100");
  check(index.find("skull") != nullptr && index.find("scattergun") != nullptr
      && index.find("headshot") != nullptr && index.find("backstab") != nullptr,
      "real-vpk-core-keys-present");
  tf2::native::KillIconAtlas atlas;
  const std::vector<std::string> keys = {
      "scattergun", "headshot", "backstab", "bleed_kill", "deflect_rocket", "obj_sentrygun", "skull"
  };
  check(tf2::native::buildKillIconAtlas(index, keys, chain, atlas, &err), "real-vpk-atlas-build");
  const auto* darkCardSlot = atlas.findSlot("scattergun", false);
  const auto* lightCardSlot = atlas.findSlot("scattergun", true);
  check(atlas.decodedVtfCount >= 4 && darkCardSlot != nullptr && lightCardSlot != nullptr,
      "real-vpk-atlas-both-variants");
  auto meanOpaqueLuma = [&](const tf2::native::KillIconAtlasSlot* slot) -> double {
    if (!slot) return -1.0;
    const std::uint32_t x0 = static_cast<std::uint32_t>(slot->uv[0] * atlas.width + 0.5f);
    const std::uint32_t y0 = static_cast<std::uint32_t>(slot->uv[1] * atlas.height + 0.5f);
    const std::uint32_t x1 = static_cast<std::uint32_t>(slot->uv[2] * atlas.width + 0.5f);
    const std::uint32_t y1 = static_cast<std::uint32_t>(slot->uv[3] * atlas.height + 0.5f);
    double sum = 0.0;
    std::size_t count = 0;
    for (std::uint32_t y = y0; y < y1 && y < atlas.height; ++y) {
      for (std::uint32_t x = x0; x < x1 && x < atlas.width; ++x) {
        const std::size_t idx = (static_cast<std::size_t>(y) * atlas.width + x) * 4u;
        if (atlas.rgba[idx + 3] >= 128) {
          sum += 0.299 * atlas.rgba[idx] + 0.587 * atlas.rgba[idx + 1] + 0.114 * atlas.rgba[idx + 2];
          ++count;
        }
      }
    }
    return count > 0 ? sum / static_cast<double>(count) : -1.0;
  };
  const double darkCardLuma = meanOpaqueLuma(darkCardSlot);
  const double lightCardLuma = meanOpaqueLuma(lightCardSlot);
  check(darkCardLuma >= 200.0, "real-vpk-dark-card-icon-is-bright");
  check(lightCardLuma >= 0.0 && lightCardLuma <= 80.0, "real-vpk-light-card-icon-is-dark");
  std::printf("real-tf2: entries=%zu atlas=%ux%u vtfs=%zu slots=%zu darkCardLuma=%.1f lightCardLuma=%.1f\n",
      index.entries.size(), atlas.width, atlas.height, atlas.decodedVtfCount, atlas.slots.size(),
      darkCardLuma, lightCardLuma);
}

}  // namespace

int main(int argc, char** argv) {
  runUnitTests();
  std::filesystem::path tfRoot = "D:/SteamLibrary/steamapps/common/Team Fortress 2/tf";
  for (int i = 1; i + 1 < argc; ++i) {
    if (std::string(argv[i]) == "--tf-root") tfRoot = argv[i + 1];
  }
  runRealTf2Test(tfRoot);
  std::printf("mod_textures_probe: passed=%d failed=%d\n", g_passed, g_failed);
  return g_failed == 0 ? 0 : 1;
}
