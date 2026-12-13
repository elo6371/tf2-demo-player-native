// world_hole_classify_probe -- D-21 Step 28 Step A: name the faces the BSP
// parser drops, by reason and brush class, without drawing a pixel.
//
// WHY IT EXISTS
// -------------
// `docs/reports/D-21-STEP28-REOPEN-RULING-2026-12-01.md` reopens Step 28 as a
// read-only diagnostic and asks one question: of the 341 `unexplained` pixels in
// the replacement recording, how many sit behind a face the parser deliberately
// dropped (a moving brush entity, a NODRAW face, a HINT/SKIP splitter face), how
// many are occluded by a static prop, and how many are a genuine hole in the BSP?
// The parser already counts those drops (`brushFacesSkipped`,
// `facesSkippedNoDraw`) but a count cannot say WHICH face, and a pixel cannot be
// joined to a face without an id. This probe calls the parser with
// `collectSkippedForAudit = true` -- the default-off Step A switch -- and dumps
// the face id, model, class, reason and flags of every dropped face.
//
// WHAT IT DOES NOT DO
// -------------------
// It does not project, rasterize or read a capture. A face dump is half of the
// join; the other half is a face-id image at the hole-check camera, which the
// current `--world-face-id` view does not emit for dropped faces because the
// world pass never draws them. `tools/world-hole-classify-join.py` states that
// gap explicitly and joins what can be joined (the hole account's `seamFaces`
// ids). The probe therefore answers "which faces were dropped" and never claims
// a pixel.
//
// Usage:
//   world_hole_classify_probe --tf-root <tf> --map <maps/name.bsp> [--out rows.csv]
//   world_hole_classify_probe --tf-root <tf> --demo <demo.dem>    [--out rows.csv]
//   world_hole_classify_probe --map <absolute.bsp>               [--out rows.csv]
// Exit: 0 = parsed and dumped, 1 = input/parse failure, 2 = bad arguments.
//
// [S] classification rules (also stated at the write sites in bsp_map.cpp):
//   skipped-brush  game/client/c_baseentity.cpp:1963 draws a brush model with
//                  GetAbsOrigin()/GetAbsAngles(); :1427 makes EF_NODRAW the
//                  visibility test. A moving model's compile-time pose is not
//                  the demo's pose, so the static buffer refuses it.
//   nodraw         public/bspflags.h:87 `SURF_NODRAW 0x0080`; VBSP strips
//                  non-displacement NODRAW faces (utils/vbsp/writebsp.cpp:434-441)
//                  and the engine asserts they are absent (engine/modelloader.cpp:1965-1966).
//   hint-skip      public/bspflags.h:89 `SURF_HINT 0x0100`, :91 `SURF_SKIP 0x0200`;
//                  both are also stamped with NODRAW (utils/vbsp/textures.cpp:99/:105),
//                  which is why the label is a refinement of the existing test.
//   contents       NOT populated. bsp_map.cpp reads no brush lump (LUMP_BRUSHES 18 /
//                  LUMP_BRUSHSIDES 19), so it has no face->brush attribution and this
//                  tree has no [S] rule to invent one. Marked UNVERIFIED, stays 0.

#include "asset_root.h"
#include "bsp_map.h"
#include "demo_header.h"
#include "map_lookup.h"
#include "vpk_archive.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace {

using tf2::native::AssetRoot;
using tf2::native::BspMap;
using tf2::native::BspParser;
using tf2::native::BspSkippedTriangle;

std::filesystem::path pathFromArgv(const char* text) {
  if (text == nullptr || *text == '\0') return {};
  try {
    return std::filesystem::u8path(text);
  } catch (...) {
  }
  return std::filesystem::path(text);
}

std::vector<std::uint8_t> readFile(const std::filesystem::path& path) {
  std::vector<std::uint8_t> bytes;
  FILE* file = nullptr;
  if (_wfopen_s(&file, path.wstring().c_str(), L"rb") != 0 || file == nullptr) return bytes;
  std::fseek(file, 0, SEEK_END);
  const long size = std::ftell(file);
  std::fseek(file, 0, SEEK_SET);
  if (size > 0) {
    bytes.resize(static_cast<std::size_t>(size));
    if (std::fread(bytes.data(), 1, bytes.size(), file) != bytes.size()) bytes.clear();
  }
  std::fclose(file);
  return bytes;
}

std::vector<std::uint8_t> readAsset(const AssetRoot& root, const std::string& path) {
  const auto direct = pathFromArgv(path.c_str());
  if (direct.is_absolute()) {
    if (auto bytes = readFile(direct); !bytes.empty()) return bytes;
  }
  const auto& archives = root.archives();
  std::vector<std::filesystem::path> holders;
  archives.collectContaining(path, holders);
  for (const auto& archivePath : holders) {
    const auto* archive = archives.find(archivePath);
    if (archive == nullptr) continue;
    std::string error;
    auto bytes = archive->read(path, &error);
    if (!bytes.empty()) return bytes;
  }
  return readFile(root.resolve(path));
}

// The candidate order map_lookup.h prescribes, so --demo resolves the BSP the
// game would load instead of a lookalike in another store.
std::vector<std::uint8_t> readDemoMap(const AssetRoot& root,
    const std::string& mapName, std::string& chosen) {
  const auto plan = tf2::native::planMapLookup(mapName);
  if (!plan.nameUsable) {
    chosen = "unusable:" + plan.reason;
    return {};
  }
  const auto& archives = root.archives();
  for (const auto& candidate : plan.candidates) {
    if (!candidate.packed) {
      if (auto bytes = readFile(root.resolve(candidate.relativePath)); !bytes.empty()) {
        chosen = candidate.store + ":" + candidate.relativePath;
        return bytes;
      }
      continue;
    }
    std::vector<std::filesystem::path> holders;
    archives.collectContaining(candidate.relativePath, holders);
    for (const auto& archivePath : holders) {
      const auto* archive = archives.find(archivePath);
      if (archive == nullptr) continue;
      std::string error;
      auto bytes = archive->read(candidate.relativePath, &error);
      if (!bytes.empty()) {
        chosen = candidate.store + ":" + candidate.relativePath;
        return bytes;
      }
    }
  }
  chosen = "missing";
  return {};
}

std::string jsonField(const std::string& text) {
  std::string out;
  out.reserve(text.size() + 8);
  for (const char c : text) {
    switch (c) {
      case '\\': out += "\\\\"; break;
      case '"': out += "\\\""; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default: out += c; break;
    }
  }
  return out;
}

std::string csvField(const std::string& text) {
  bool needsQuotes = false;
  for (const char c : text) {
    if (c == ',' || c == '"' || c == '\n' || c == '\r') { needsQuotes = true; break; }
  }
  if (!needsQuotes) return text;
  std::string out = "\"";
  for (const char c : text) {
    if (c == '"') out += '"';
    out += c;
  }
  out += '"';
  return out;
}

struct Census {
  std::set<std::int32_t> faces;
  std::size_t triangles = 0;
  std::map<std::string, std::set<std::int32_t>> facesByClass;
  std::map<std::string, std::size_t> trianglesByClass;
};

void censusRow(Census& census, const BspSkippedTriangle& row) {
  ++census.triangles;
  census.faces.insert(row.faceIndex);
  const std::string className = row.className.empty() ? std::string("(unknown)") : row.className;
  census.facesByClass[className].insert(row.faceIndex);
  ++census.trianglesByClass[className];
}

std::FILE* openOut(const std::filesystem::path& path) {
  FILE* file = nullptr;
  if (_wfopen_s(&file, path.wstring().c_str(), L"wb") != 0) return nullptr;
  return file;
}

}  // namespace

int main(int argc, char** argv) {
  std::filesystem::path mapPath, demoPath, tfRoot, outPath;
  std::size_t triangleLimit = 200000;

  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--tf-root") == 0 && i + 1 < argc) tfRoot = pathFromArgv(argv[++i]);
    else if (std::strcmp(argv[i], "--map") == 0 && i + 1 < argc) mapPath = pathFromArgv(argv[++i]);
    else if (std::strcmp(argv[i], "--demo") == 0 && i + 1 < argc) demoPath = pathFromArgv(argv[++i]);
    else if (std::strcmp(argv[i], "--out") == 0 && i + 1 < argc) outPath = pathFromArgv(argv[++i]);
    else if (std::strcmp(argv[i], "--triangle-limit") == 0 && i + 1 < argc) {
      const long long parsed = std::atoll(argv[++i]);
      if (parsed > 0) triangleLimit = static_cast<std::size_t>(parsed);
    } else {
      std::fprintf(stderr,
        "usage: world_hole_classify_probe --tf-root <tf> (--map <maps/name.bsp> | --demo <demo.dem>)\n"
        "                                  [--out <rows.csv>] [--triangle-limit N]\n");
      return 2;
    }
  }
  if (mapPath.empty() == demoPath.empty()) {
    std::fprintf(stderr, "world_hole_classify_probe: pass exactly one of --map or --demo\n");
    return 2;
  }

  std::vector<std::uint8_t> bytes;
  std::string mapName;
  std::string source;
  if (!demoPath.empty()) {
    if (tfRoot.empty()) {
      std::printf("{\"reading\":\"worldHoleClassify\",\"status\":\"missing-input\","
                  "\"reason\":\"--demo needs --tf-root\"}\n");
      return 1;
    }
    tf2::native::DemoHeader header;
    if (!tf2::native::parseDemoHeaderFile(demoPath, header)) {
      std::printf("{\"reading\":\"worldHoleClassify\",\"status\":\"demo-header-failed\","
                  "\"detail\":\"%s\"}\n", jsonField(header.error).c_str());
      return 1;
    }
    const AssetRoot root = AssetRoot::fromPath(tfRoot);
    if (!root.valid()) {
      std::printf("{\"reading\":\"worldHoleClassify\",\"status\":\"invalid-tf-root\"}\n");
      return 1;
    }
    std::string chosen;
    bytes = readDemoMap(root, header.mapName, chosen);
    mapName = header.mapName;
    source = "demo:" + demoPath.filename().string();
    if (bytes.empty()) {
      std::printf("{\"reading\":\"worldHoleClassify\",\"status\":\"missing-map\","
                  "\"map\":\"%s\",\"lookup\":\"%s\"}\n",
                  jsonField(mapName).c_str(), jsonField(chosen).c_str());
      return 1;
    }
  } else {
    mapName = mapPath.string();
    source = "map";
    if (!tfRoot.empty()) {
      const AssetRoot root = AssetRoot::fromPath(tfRoot);
      if (!root.valid()) {
        std::printf("{\"reading\":\"worldHoleClassify\",\"status\":\"invalid-tf-root\"}\n");
        return 1;
      }
      bytes = readAsset(root, mapPath.string());
    } else {
      bytes = readFile(mapPath);
    }
    if (bytes.empty()) {
      std::printf("{\"reading\":\"worldHoleClassify\",\"status\":\"missing-map\","
                  "\"map\":\"%s\"}\n", jsonField(mapName).c_str());
      return 1;
    }
  }

  BspMap map;
  // The 9th parameter is the Step A audit switch; every other caller of
  // BspParser::parse leaves it at its default (false) and is unaffected.
  if (!BspParser::parse(bytes, map, triangleLimit, 4096, false, false, {}, false, true)) {
    std::printf("{\"reading\":\"worldHoleClassify\",\"status\":\"parse-failed\","
                "\"detail\":\"%s\"}\n", jsonField(map.error).c_str());
    return 1;
  }

  Census skippedBrush, nodraw, hintSkip;
  for (const auto& row : map.skippedAuditTriangles) {
    const std::string reason = row.reason == nullptr ? std::string() : std::string(row.reason);
    if (reason == "skipped-brush") censusRow(skippedBrush, row);
    else if (reason == "hint-skip") censusRow(hintSkip, row);
    else censusRow(nodraw, row);
  }

  const std::size_t rows = map.skippedAuditTriangles.size();
  std::printf("{\"reading\":\"worldHoleClassify\",\"status\":\"ok\","
              "\"source\":\"%s\",\"map\":\"%s\",\"rows\":%zu,"
              "\"skippedBrushFaces\":%zu,\"skippedBrushTriangles\":%zu,"
              "\"nodrawFaces\":%zu,\"nodrawTriangles\":%zu,"
              "\"hintSkipFaces\":%zu,\"hintSkipTriangles\":%zu,"
              "\"contentsPopulated\":false}\n",
              jsonField(source).c_str(), jsonField(mapName).c_str(), rows,
              skippedBrush.faces.size(), skippedBrush.triangles,
              nodraw.faces.size(), nodraw.triangles,
              hintSkip.faces.size(), hintSkip.triangles);

  // Per-class census, one machine-readable line each. `reason` is the parser's
  // own label; className is the entity class the record came from
  // ("(worldspawn)" for model 0, "(unnamed)" when the entity carried none).
  const auto emitClassRows = [](const char* reason, const Census& census) {
    for (const auto& entry : census.facesByClass) {
      const auto triangles = census.trianglesByClass.find(entry.first);
      std::printf("{\"reading\":\"worldHoleClassify.class\",\"reason\":\"%s\","
                  "\"className\":\"%s\",\"faces\":%zu,\"triangles\":%zu}\n",
                  reason, jsonField(entry.first).c_str(), entry.second.size(),
                  triangles == census.trianglesByClass.end() ? 0u : triangles->second);
    }
  };
  emitClassRows("skipped-brush", skippedBrush);
  emitClassRows("nodraw", nodraw);
  emitClassRows("hint-skip", hintSkip);

  // Rows are already in face order, but sort explicitly so the same BSP always
  // produces the same dump even if the parser's walk order changes later.
  std::vector<BspSkippedTriangle> sorted = map.skippedAuditTriangles;
  std::sort(sorted.begin(), sorted.end(), [](const BspSkippedTriangle& a, const BspSkippedTriangle& b) {
    if (a.faceIndex != b.faceIndex) return a.faceIndex < b.faceIndex;
    return std::strcmp(a.reason == nullptr ? "" : a.reason, b.reason == nullptr ? "" : b.reason) < 0;
  });

  std::FILE* out = stdout;
  if (!outPath.empty()) {
    out = openOut(outPath);
    if (out == nullptr) {
      std::printf("{\"reading\":\"worldHoleClassify\",\"status\":\"out-open-failed\","
                  "\"path\":\"%s\"}\n", jsonField(outPath.string()).c_str());
      return 1;
    }
  }
  std::fprintf(out, "faceIndex,modelIndex,reason,className,contents,surfaceFlags,"
                    "ax,ay,az,bx,by,bz,cx,cy,cz\n");
  for (const auto& row : sorted) {
    std::fprintf(out, "%d,%d,%s,%s,%d,0x%08x,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f\n",
                 row.faceIndex, row.modelIndex,
                 row.reason == nullptr ? "" : row.reason,
                 csvField(row.className).c_str(), row.contents,
                 static_cast<unsigned>(row.surfaceFlags),
                 row.a.x, row.a.y, row.a.z, row.b.x, row.b.y, row.b.z, row.c.x, row.c.y, row.c.z);
  }
  if (out != stdout) {
    std::fclose(out);
    std::printf("{\"reading\":\"worldHoleClassify.dump\",\"path\":\"%s\",\"rows\":%zu}\n",
                jsonField(outPath.string()).c_str(), sorted.size());
  }
  return 0;
}
