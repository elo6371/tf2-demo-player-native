#include "main_internal.h"

#include "asset_lookup.h"
#include "asset_root.h"
#include "vpk_archive.h"

namespace tf2::native::main_internal {

std::vector<std::shared_ptr<const VpkArchive>> mountReplayArchives(
    AssetRoot& assets, AssetStoreChain& chain, std::size_t& refusedCount) {
  std::vector<std::shared_ptr<const VpkArchive>> soundArchives;
  std::size_t reused = 0;
  const auto mount = [&](const std::filesystem::path& path,
      std::string* error) -> std::shared_ptr<const VpkArchive> {
    if (assets.vpkArchives) {
      if (auto existing = assets.vpkArchives->findShared(path)) {
        ++reused;
        return existing;
      }
    }
    auto archive = std::make_shared<VpkArchive>();
    if (!archive->open(path, error)) return {};
    return archive;
  };

  for (const auto* name : {L"pak01_dir.vpk", L"tf2_misc_dir.vpk", L"tf2_textures_dir.vpk",
      L"tf2_sound_misc_dir.vpk", L"tf2_sound_vo_english_dir.vpk"}) {
    const auto path = assets.tfDirectory / name;
    std::string error;
    if (auto archive = mount(path, &error)) {
      chain.addArchive(archive, path);
      soundArchives.push_back(std::move(archive));
      continue;
    }

    std::error_code presentError;
    if (!std::filesystem::is_regular_file(path, presentError) || presentError) continue;
    ++refusedCount;
    const std::string filename = path.filename().string();
    if (error.empty()) error = "open failed without a reason";
    const char* attribution = "open_failed";
    if (error == "unsupported VPK header") attribution = "unsupported";
    else if (error.rfind("truncated", 0) == 0) attribution = "truncated";
    else if (error == "cannot read VPK directory file") attribution = "unreadable";
    traceFmt("vpk: refused file=%s reason=%s", filename.c_str(), error.c_str());
    traceFmt("vpk: refused attribution=%s file=%s", attribution, filename.c_str());
  }
  traceFmt("vpk: archives opened=%zu refused=%zu", soundArchives.size(), refusedCount);
  const auto baseSoundPath = assets.tfDirectory.parent_path() / L"hl2" / L"hl2_sound_misc_dir.vpk";
  auto baseSound = mount(baseSoundPath, nullptr);
  traceFmt("audio: base archive mounted=%d name=hl2_sound_misc_dir.vpk", baseSound ? 1 : 0);
  if (baseSound) soundArchives.push_back(std::move(baseSound));
  assets.mountedArchives = soundArchives;
  traceFmt("vpk: mount reused=%zu opened=%zu", reused, soundArchives.size() - reused);
  return soundArchives;
}

}  // namespace tf2::native::main_internal
