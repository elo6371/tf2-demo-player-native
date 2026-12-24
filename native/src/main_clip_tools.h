#pragma once

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace tf2::native::main_internal {

inline std::filesystem::path bookmarkSidecarPath(const std::filesystem::path& demoPath) {
  if (demoPath.empty()) return {};
  std::filesystem::path p = demoPath;
  p += ".bookmarks.txt";
  return p;
}

inline void saveTickBookmarksSidecar(const std::filesystem::path& demoPath,
                                     const std::vector<std::int32_t>& bookmarks) {
  const auto path = bookmarkSidecarPath(demoPath);
  if (path.empty()) return;
  std::error_code ec;
  if (bookmarks.empty()) {
    std::filesystem::remove(path, ec);
    return;
  }
  std::ofstream out(path, std::ios::out | std::ios::trunc);
  if (!out) return;
  for (const std::int32_t t : bookmarks) {
    out << t << '\n';
  }
}

inline void loadTickBookmarksSidecar(const std::filesystem::path& demoPath,
                                     std::vector<std::int32_t>& outBookmarks) {
  outBookmarks.clear();
  const auto path = bookmarkSidecarPath(demoPath);
  if (path.empty()) return;
  std::ifstream in(path);
  if (!in) return;
  std::int32_t tick = 0;
  while (in >> tick) {
    if (tick >= 0) outBookmarks.push_back(tick);
  }
  std::sort(outBookmarks.begin(), outBookmarks.end());
  outBookmarks.erase(std::unique(outBookmarks.begin(), outBookmarks.end()), outBookmarks.end());
}

inline std::wstring buildScreenshotOutputPath(const std::string& mapName, std::int32_t tick) {
  std::error_code ec;
  const std::filesystem::path dir = std::filesystem::current_path(ec) / "screenshots";
  std::filesystem::create_directories(dir, ec);
  std::string safeMap = mapName.empty() ? "tf2_demo" : mapName;
  for (char& ch : safeMap) {
    if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z')
          || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-')) {
      ch = '_';
    }
  }
  const std::filesystem::path out = dir / (safeMap + "_tick" + std::to_string(tick) + ".png");
  return out.wstring();
}

inline std::filesystem::path writeClipExportBatch(const std::filesystem::path& demoPath,
                                                  const std::string& mapName,
                                                  std::int32_t currentTick,
                                                  const std::vector<std::int32_t>& bookmarks) {
  std::error_code ec;
  const std::filesystem::path dir = std::filesystem::current_path(ec) / "clips";
  std::filesystem::create_directories(dir, ec);
  std::int32_t startTick = (std::max)(0, currentTick - 330);
  std::int32_t endTick = currentTick + 330;
  if (bookmarks.size() >= 2u) {
    for (std::size_t i = 0u; i + 1u < bookmarks.size(); ++i) {
      if (currentTick >= bookmarks[i] && currentTick <= bookmarks[i + 1u]) {
        startTick = bookmarks[i];
        endTick = bookmarks[i + 1u];
        break;
      }
    }
  }
  std::string safeMap = mapName.empty() ? "tf2_demo" : mapName;
  for (char& ch : safeMap) {
    if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z')
          || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-')) {
      ch = '_';
    }
  }
  const std::string stem = safeMap + "_t" + std::to_string(startTick) + "_t" + std::to_string(endTick);
  const std::filesystem::path batPath = dir / (stem + "_export.bat");
  std::ofstream out(batPath, std::ios::out | std::ios::trunc);
  if (!out) return {};
  const std::string seqDir = (dir / stem).string();
  const std::string mp4Path = (dir / (stem + ".mp4")).string();
  out << "@echo off" << '\n';
  out << "setlocal" << '\n';
  out << "mkdir \"" << seqDir << "\" 2>nul" << '\n';
  out << "tf2_demo_native.exe --demo \"" << demoPath.string() << "\" --start-tick "
      << startTick << " --capture-sequence \"" << seqDir
      << "\" --capture-end-tick " << endTick << '\n';
  out << "ffmpeg -y -framerate 60 -i \"" << seqDir << "\\frame_%06d.png\" -c:v libx264 -pix_fmt yuv420p -crf 18 \""
      << mp4Path << "\"" << '\n';
  out << "echo Exported " << mp4Path << '\n';
  return batPath;
}

} // namespace tf2::native::main_internal
