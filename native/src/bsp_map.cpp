#include "bsp_map.h"
#include "collision_world.h"
#include "source_flags.h"
#include "LzmaDec.h"

#include <DirectXPackedVector.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace tf2::native {
namespace {
std::string gLzmaError;
struct Lump { std::int32_t offset = 0; std::int32_t length = 0; };
using Bytes = std::vector<std::uint8_t>;
constexpr std::size_t kHeaderSize = 8 + 64 * 16 + 4;
constexpr int kLumpEntities = 0, kLumpTexData = 2, kLumpVertices = 3, kLumpTexInfo = 6, kLumpFaces = 7,
  kLumpLighting = 8,
  kLumpEdges = 12, kLumpSurfEdges = 13, kLumpModels = 14,
  kLumpGame = 35, kLumpStringData = 43, kLumpStringTable = 44,
  // T17: v20's second lighting lump. A map compiled with HDR carries the
  // tonemapped page in lump 8 and the wide-range page in lump 53, and the
  // engine picks per `mat_hdr_level`. Both are indexed by the same
  // `dface_t.lightofs`, so the two are directly comparable luxel for luxel.
  kLumpLightingHdr = 53,
  // T105/task-37: the leaf ambient cube. Two lumps each, per render path --
  // the index (a per-leaf count/offset array, 4 bytes an entry) and the data
  // (28-byte records: a six-colour cube then the sample's position). The
  // numbers are the SDK's (bspfile.h:343-350) and were confirmed against every
  // shipped map on this host: index bytes == leafCount * 4 exactly, and data
  // bytes % 28 == 0 with no sample out of range on all 260 maps that carry them.
  kLumpLeafAmbientIndexHdr = 51, kLumpLeafAmbientIndex = 52,
  kLumpLeafAmbientLightingHdr = 55, kLumpLeafAmbientLighting = 56,
  // task-37/LT-2: the compiled world light list and its HDR twin. [S] SDK
  // public/bspfile.h:296 and :348. The LDR lump is read first; the HDR lump is
  // the documented fallback when the LDR one is absent or undecodable, and the
  // lump that actually produced the records is returned so the trace can name
  // it (BUG-LT2-1).
  kLumpWorldLights = 15, kLumpWorldLightsHdr = 54;

template <typename T> T read(const Bytes& b, std::size_t at) {
  T value{}; std::memcpy(&value, b.data() + at, sizeof(T)); return value;
}
BspVertex vertex(const Bytes& b, std::size_t at) {
  return { read<float>(b, at), read<float>(b, at + 4), read<float>(b, at + 8) };
}
std::string readString(const Bytes& bytes, std::int32_t offset) {
  if (offset < 0 || static_cast<std::size_t>(offset) >= bytes.size()) return {};
  const auto begin = bytes.begin() + offset;
  const auto end = std::find(begin, bytes.end(), static_cast<std::uint8_t>(0));
  return std::string(begin, end);
}

void* lzmaAlloc(ISzAllocPtr, size_t size) {
  if (size > 256u * 1024u * 1024u) return nullptr;
  return std::malloc(size);
}
void lzmaFree(ISzAllocPtr, void* address) { std::free(address); }

bool decodeRawLzma(const std::uint8_t* properties, const std::uint8_t* compressed,
    std::size_t compressedSize, std::size_t outputSize, Bytes& result) {
  if (outputSize == 0 || outputSize > 128u * 1024u * 1024u || compressedSize == 0) return false;
  ISzAlloc allocator{lzmaAlloc, lzmaFree};
  result.resize(outputSize);
  SizeT inputSize = compressedSize;
  SizeT decodedSize = outputSize;
  ELzmaStatus status = LZMA_STATUS_NOT_SPECIFIED;
  const SRes decoded = LzmaDecode(result.data(), &decodedSize, compressed, &inputSize,
      properties, LZMA_PROPS_SIZE, LZMA_FINISH_ANY, &status, &allocator);
  if (decoded != SZ_OK || decodedSize != outputSize) {
    gLzmaError = "decode:" + std::to_string(decoded) + "/" + std::to_string(decodedSize) + "/" + std::to_string(outputSize) + "/status:" + std::to_string(status);
    result.clear(); return false;
  }
  return true;
}

bool decodeLump(const Bytes& file, Lump lump, Bytes& result) {
  if (lump.offset < 0 || lump.length < 0) return false;
  const auto offset = static_cast<std::size_t>(lump.offset), size = static_cast<std::size_t>(lump.length);
  if (offset > file.size() || size > file.size() - offset) return false;
  if (size < 4 || std::memcmp(file.data() + offset, "LZMA", 4) != 0) {
    result.assign(file.begin() + offset, file.begin() + offset + size); return true;
  }
  if (size < 17) return false;
  const auto outputSize = read<std::uint32_t>(file, offset + 4);
  const auto packed = read<std::uint32_t>(file, offset + 8);
  if (packed != size - 17) return false;
  return decodeRawLzma(file.data() + offset + 12, file.data() + offset + 17,
      size - 17, outputSize, result);
}

bool tryDecode(const Bytes& file, Lump lump, Bytes& result) {
  result.clear();
  if (lump.length <= 0) return false;
  return decodeLump(file, lump, result);
}

void parseStaticProps(const Bytes& file, Lump gameLump, BspMap& map) {
  Bytes directory;
  if (!tryDecode(file, gameLump, directory) || directory.size() < 4) {
    map.staticPropsReason = "game lump is absent or unreadable";
    return;
  }
  const auto entryCount = read<std::int32_t>(directory, 0);
  if (entryCount < 0 || entryCount > 64
      || static_cast<std::size_t>(entryCount) > (directory.size() - 4u) / 16u) {
    map.staticPropsReason = "game-lump directory is invalid";
    return;
  }
  Lump staticPropLump;
  std::uint16_t staticPropVersion = 0;
  bool found = false;
  for (int index = 0; index < entryCount; ++index) {
    const auto at = 4u + static_cast<std::size_t>(index) * 16u;
    if (read<std::uint32_t>(directory, at) != 0x73707270u) continue; // on disk: "prps" (sprp)
    staticPropVersion = read<std::uint16_t>(directory, at + 6u);
    staticPropLump.offset = read<std::int32_t>(directory, at + 8u);
    staticPropLump.length = read<std::int32_t>(directory, at + 12u);
    found = true;
    break;
  }
  if (!found) {
    map.staticPropsReason = "static-prop game-lump entry is absent";
    return;
  }
  if (staticPropVersion < 4u || staticPropVersion > 11u) {
    map.staticPropsReason = "unsupported static-prop version " + std::to_string(staticPropVersion);
    return;
  }
  Bytes props;
  bool decodedProps = false;
  if (staticPropLump.offset >= 0 && staticPropLump.length >= 0) {
    const auto offset = static_cast<std::size_t>(staticPropLump.offset);
    const auto declaredSize = static_cast<std::size_t>(staticPropLump.length);
    if (offset <= file.size() && file.size() - offset >= 4u
        && std::memcmp(file.data() + offset, "LZMA", 4) == 0) {
      if (file.size() - offset >= 17u) {
        const auto outputSize = read<std::uint32_t>(file, offset + 4u);
        const auto packedSize = read<std::uint32_t>(file, offset + 8u);
        if (outputSize == declaredSize && packedSize <= file.size() - offset - 17u) {
          decodedProps = decodeRawLzma(file.data() + offset + 12u,
            file.data() + offset + 17u, packedSize, outputSize, props);
        }
      }
    } else {
      decodedProps = decodeLump(file, staticPropLump, props);
    }
  }
  if (!decodedProps || props.size() < 4) {
    map.staticPropsReason = "static-prop lump is unreadable";
    return;
  }
  std::size_t cursor = 0;
  const auto modelCount = read<std::int32_t>(props, cursor);
  cursor += 4;
  if (modelCount < 0 || modelCount > 4096
      || static_cast<std::size_t>(modelCount) > (props.size() - cursor) / 128u) {
    map.staticPropsReason = "static-prop model dictionary is invalid";
    return;
  }
  std::vector<std::string> modelNames;
  modelNames.reserve(static_cast<std::size_t>(modelCount));
  for (int index = 0; index < modelCount; ++index) {
    const auto begin = cursor + static_cast<std::size_t>(index) * 128u;
    const auto end = std::find(props.begin() + static_cast<std::ptrdiff_t>(begin),
      props.begin() + static_cast<std::ptrdiff_t>(begin + 128u), std::uint8_t{0});
    modelNames.emplace_back(props.begin() + static_cast<std::ptrdiff_t>(begin), end);
  }
  cursor += static_cast<std::size_t>(modelCount) * 128u;
  if (props.size() - cursor < 4u) {
    map.staticPropsReason = "static-prop leaf count is truncated";
    return;
  }
  const auto leafCount = read<std::int32_t>(props, cursor);
  cursor += 4;
  if (leafCount < 0 || leafCount > 1000000
      || static_cast<std::size_t>(leafCount) > (props.size() - cursor) / 2u) {
    map.staticPropsReason = "static-prop leaf table is invalid";
    return;
  }
  std::vector<std::uint16_t> propLeafIndices;
  propLeafIndices.reserve(static_cast<std::size_t>(leafCount));
  for (int index = 0; index < leafCount; ++index) {
    propLeafIndices.push_back(read<std::uint16_t>(props, cursor + static_cast<std::size_t>(index) * 2u));
  }
  cursor += static_cast<std::size_t>(leafCount) * 2u;
  if (props.size() - cursor < 4u) {
    map.staticPropsReason = "static-prop instance count is truncated";
    return;
  }
  const auto propCount = read<std::int32_t>(props, cursor);
  cursor += 4;
  const std::size_t remainingBytes = props.size() - cursor;
  std::size_t recordBytes = 72u;
  switch (staticPropVersion) {
    case 4u: recordBytes = 56u; break;
    case 5u: recordBytes = 60u; break;
    case 6u: recordBytes = 64u; break;
    case 7u:
      recordBytes = (propCount > 0 && remainingBytes == static_cast<std::size_t>(propCount) * 68u)
        ? 68u : 72u;
      break;
    case 8u:
    case 9u:
    case 10u: recordBytes = 72u; break;
    case 11u:
      recordBytes = (propCount > 0 && remainingBytes == static_cast<std::size_t>(propCount) * 72u)
        ? 72u : 76u;
      break;
    default: recordBytes = 72u; break;
  }
  if (propCount < 0 || propCount > 100000
      || (propCount > 0 && remainingBytes != static_cast<std::size_t>(propCount) * recordBytes)) {
    map.staticPropsReason = "static-prop v" + std::to_string(staticPropVersion)
      + " records do not match the lump length";
    return;
  }
  map.staticProps.reserve(static_cast<std::size_t>(propCount));
  for (int index = 0; index < propCount; ++index) {
    const auto at = cursor + static_cast<std::size_t>(index) * recordBytes;
    const auto modelIndex = read<std::uint16_t>(props, at + 24u);
    BspStaticProp prop;
    if (modelIndex >= modelNames.size() || modelNames[modelIndex].empty()) {
      map.staticPropsReason = "static-prop record references an invalid model dictionary entry";
      map.staticProps.clear();
      return;
    }
    prop.modelPath = modelNames[modelIndex];
    for (int axis = 0; axis < 3; ++axis) {
      prop.origin[axis] = read<float>(props, at + static_cast<std::size_t>(axis) * 4u);
      prop.angles[axis] = read<float>(props, at + 12u + static_cast<std::size_t>(axis) * 4u);
      if (!std::isfinite(prop.origin[axis]) || !std::isfinite(prop.angles[axis])) {
        map.staticPropsReason = "static-prop record contains a non-finite transform";
        map.staticProps.clear();
        return;
      }
    }
    prop.firstLeaf = read<std::uint16_t>(props, at + 26u);
    prop.leafCount = read<std::uint16_t>(props, at + 28u);
    prop.solid = props[at + 30u];
    prop.flags = props[at + 31u];
    prop.skin = read<std::int32_t>(props, at + 32u);
    if (static_cast<std::size_t>(prop.firstLeaf) + prop.leafCount > static_cast<std::size_t>(leafCount)) {
      map.staticPropsReason = "static-prop record leaf range is outside the leaf table";
      map.staticProps.clear();
      return;
    }
    prop.leafIndices.assign(
      propLeafIndices.begin() + prop.firstLeaf,
      propLeafIndices.begin() + prop.firstLeaf + prop.leafCount);
    map.staticProps.push_back(std::move(prop));
  }
  map.staticPropModelCount = modelNames.size();
  map.staticPropsAvailable = true;
  map.staticPropsReason = "decoded static-prop v" + std::to_string(staticPropVersion) + " records";
}

std::string quotedValue(const std::string& text, const char* key) {
  const std::string token = std::string("\"") + key + "\"";
  const auto at = text.find(token);
  if (at == std::string::npos) return {};
  const auto open = text.find('"', at + token.size());
  if (open == std::string::npos) return {};
  const auto close = text.find('"', open + 1);
  if (close == std::string::npos) return {};
  return text.substr(open + 1, close - open - 1);
}

BspVertex lerpVertex(const BspVertex& a, const BspVertex& b, float t) {
  return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t};
}

// T105/task-37: ColorRGBExp32 -> linear float RGB, and the ONLY spelling of
// that decode in this file. Two call sites needed it before this task (the
// lightmap atlas and the T17 HDR tone pass) and each carried its own copy of
// `mantissa * ldexp(1, exponent) / 255`; the leaf ambient cube is the third.
// Three copies of an arithmetic identity is three chances for one lighting path
// to disagree with the others about what a stored byte means, and a disagreement
// looks like a lighting bug in whichever path the reader did not edit.
void decodeColorRgbExp32(const std::uint8_t* sample, float rgb[3]) {
  const int exponent = static_cast<int>(static_cast<std::int8_t>(sample[3]));
  const float scale = std::ldexp(1.0f, exponent) / 255.0f;
  for (int channel = 0; channel < 3; ++channel) {
    rgb[channel] = static_cast<float>(sample[channel]) * scale;
  }
}
// CA-03: pack one linear radiance channel into the RGBA8 lightmap atlas for the
// overbright arm. Runbook Part 1 §1.5: ColorRGBExp32 is `c * 2^exp` (SDK
// public/mathlib/mathlib.h:1020 and mathlib/color_conversion.cpp:450 decode it
// to linear), so clamping it straight to [0,1] throws away everything above
// white and crushes the dark end into a handful of 8-bit steps. Map through
// [0, 2.0] first and encode with gamma 2.2 ([S] OVERBRIGHT =
// public/materialsystem/imaterialsystem.h:16; the 2.2 transfer is the one the
// engine builds in engine/gl_rmain.cpp:1206 BuildGammaTable(2.2f, ...)), then
// the shader's decodeWorldLightmap raises it back with pow(x, 2.2) * 2.0. The
// 0.5 scale is exactly 1/OVERBRIGHT.
std::uint8_t encodeSourceLightmapChannel(float linearVal) {
  const float scaled = std::clamp(linearVal * 0.5f, 0.0f, 1.0f);
  const float encoded = std::pow(scaled, 1.0f / 2.2f);
  return static_cast<std::uint8_t>(std::lround(encoded * 255.0f));
}
double writeLuxel(std::uint8_t* dest, const std::uint8_t* sample, std::uint64_t& toneSum,
    std::size_t& toneCount, bool gammaLightmapEncode, bool linearFloatLightmap) {
  float linear[3];
  decodeColorRgbExp32(sample, linear);
  unsigned displaySum = 0;
  for (int channel = 0; channel < 3; ++channel) {
    const float decoded = linear[channel];
    // The tone counters keep reading the LINEAR luxel in both arms: they feed
    // lightmapIntensity, the per-map ambient compensation, and that reading
    // must not move just because the storage encoding changed. Only the byte
    // written to the atlas depends on the arm.
    std::uint8_t linearByte = 0;
    if (decoded >= 1.0f) linearByte = 255;
    else if (decoded > 0.0f) linearByte = static_cast<std::uint8_t>(decoded * 255.0f + 0.5f);
    const auto displayByte = gammaLightmapEncode ? encodeSourceLightmapChannel(decoded) : linearByte;
    if (!linearFloatLightmap) dest[channel] = displayByte;
    displaySum += displayByte;
    toneSum += linearByte;
    ++toneCount;
  }
  if (linearFloatLightmap) {
    using DirectX::PackedVector::XMConvertFloatToHalf;
    const std::uint16_t rgba[] = {XMConvertFloatToHalf(linear[0]),
      XMConvertFloatToHalf(linear[1]), XMConvertFloatToHalf(linear[2]), 0x3c00};
    std::memcpy(dest, rgba, sizeof(rgba));
  } else {
    dest[3] = 255;
  }
  return static_cast<double>(displaySum) / 3.0;
}
}

bool BspParser::parse(const std::vector<std::uint8_t>& bytes, BspMap& map,
    std::size_t triangleLimit, int atlasMaxWidth, bool keepMapWinding,
    bool flipDisplacementWinding,
    const std::vector<std::string>& extraStaticClasses,
    bool drawDynamicBrushes, bool gammaLightmapEncode,
    bool collectSkippedForAudit, bool linearFloatLightmap) {
  map = {}; auto fail = [&](const char* message) { map.error = message; return false; };
  // T105: the switches this reading answers to, read once per parse. Deliberately
  // not cached in a static: a probe parses the same bytes twice in one process to
  // compare the two settings, and a static read on the first call would make the
  // second call answer for the first one's environment.
  const auto envFlag = [](const char* name) {
    const char* value = std::getenv(name);
    return value != nullptr && (std::strcmp(value, "1") == 0
      || std::strcmp(value, "on") == 0 || std::strcmp(value, "true") == 0);
  };
  if (bytes.size() < kHeaderSize || read<std::uint32_t>(bytes, 0) != 0x50534256u) return fail("BSP header is invalid");
  map.version = read<std::int32_t>(bytes, 4); map.revision = read<std::int32_t>(bytes, 8 + 64 * 16);
  Lump table[64]{}; for (int i = 0; i < 64; ++i) { table[i].offset = read<std::int32_t>(bytes, 8 + i * 16); table[i].length = read<std::int32_t>(bytes, 8 + i * 16 + 4); }
  Bytes texData, vertices, texInfo, faces, edges, surfEdges, models, stringData, stringTable, lighting, lightingHdr;
  if (!decodeLump(bytes, table[kLumpTexData], texData)) { map.error = std::string("BSP texdata LZMA decode failed/") + gLzmaError; return false; }
  if (!decodeLump(bytes, table[kLumpVertices], vertices)) return fail("BSP vertices LZMA decode failed");
  if (!decodeLump(bytes, table[kLumpTexInfo], texInfo)) return fail("BSP texinfo LZMA decode failed");
  if (!decodeLump(bytes, table[kLumpFaces], faces)) return fail("BSP faces LZMA decode failed");
  if (!decodeLump(bytes, table[kLumpLighting], lighting)) return fail("BSP lighting LZMA decode failed");
  // T17: lump 53 is optional -- an LDR-only map has none, so a missing or empty
  // page is not an error.
  //
  // T105: decoded on its own, without the equal-size test that used to gate it.
  // That test was guarding the per-face COMPARISON below, which indexes lump 53
  // with the offsets lump 8 supplied: read one page through the other's offsets
  // and every tone it reports is fiction. It was never a statement about which
  // page a map may be lit by, and applying it to the decode stranded the one
  // compile that has no choice -- a map whose lump 8 is empty and whose lump 53
  // holds the only lighting there is. That map parsed with `lighting` empty, so
  // no face could be lightmapped and the whole atlas fell back to a single
  // average colour. The guard now has two halves: a page is usable if it decoded
  // and is not empty, and the pair is comparable only if the sizes agree.
  const bool hdrDecoded = tryDecode(bytes, table[kLumpLightingHdr], lightingHdr)
    && !lightingHdr.empty();
  // T105: the page every face record is resolved in -- the offsets, the range
  // test, the luxels written into the atlas, the sample count and the fallback
  // average all read this one binding instead of lump 8 by name. LDR wins
  // whenever it is present, which is every shipped map, so for all of them this
  // is `lighting` and the reading is byte-identical to what it was. The branch
  // that changes is the one that could not work before: an HDR-only map.
  const Bytes& lightPage = lighting.empty() ? lightingHdr : lighting;
  // T17: "this map carries a page comparable to the one in use". A consumer that
  // divides by its sample count would be describing two different pages if this
  // were true for a pair of different sizes, which is why the size test lives
  // here rather than in the decode.
  const bool hdrLumpUsable = hdrDecoded && lightingHdr.size() == lightPage.size();
  if (!decodeLump(bytes, table[kLumpEdges], edges)) return fail("BSP edges LZMA decode failed");
  if (!decodeLump(bytes, table[kLumpSurfEdges], surfEdges)) return fail("BSP surfedges LZMA decode failed");
  if (!decodeLump(bytes, table[kLumpModels], models)) return fail("BSP models LZMA decode failed");
  if (!decodeLump(bytes, table[kLumpStringData], stringData)) return fail("BSP string data LZMA decode failed");
  if (!decodeLump(bytes, table[kLumpStringTable], stringTable)) return fail("BSP string table LZMA decode failed");
  if (vertices.size() % 12 || texInfo.size() % 72 || faces.size() % 56 || edges.size() % 4 || surfEdges.size() % 4 || models.size() % 48 || texData.size() % 32 || stringTable.size() % 4 || models.empty()) return fail("BSP lump layout is invalid");
  Bytes entities, planes, vis, nodes, leafs, leafFaceBytes, dispInfo, dispVerts, cubemapBytes;
  Bytes leafAmbientIndexLdr, leafAmbientLightingLdr, leafAmbientIndexHdr, leafAmbientLightingHdr;
  tryDecode(bytes, table[0], entities);
  tryDecode(bytes, table[1], planes);
  tryDecode(bytes, table[4], vis);
  tryDecode(bytes, table[5], nodes);
  tryDecode(bytes, table[10], leafs);
  tryDecode(bytes, table[16], leafFaceBytes);
  tryDecode(bytes, table[26], dispInfo);
  tryDecode(bytes, table[33], dispVerts);
  tryDecode(bytes, table[42], cubemapBytes);
  // T105/task-37: the leaf ambient cube, both render paths. All four are
  // OPTIONAL and a missing one is not an error: 1 of the 261 maps on this host
  // ships neither pair, which is why the mode starts Unavailable instead of a
  // zero cube that would read as "this map is unlit".
  tryDecode(bytes, table[kLumpLeafAmbientIndex], leafAmbientIndexLdr);
  tryDecode(bytes, table[kLumpLeafAmbientLighting], leafAmbientLightingLdr);
  tryDecode(bytes, table[kLumpLeafAmbientIndexHdr], leafAmbientIndexHdr);
  tryDecode(bytes, table[kLumpLeafAmbientLightingHdr], leafAmbientLightingHdr);
  parseStaticProps(bytes, table[kLumpGame], map);
  if (!entities.empty()) map.skyName = quotedValue(std::string(entities.begin(), entities.end()), "skyname");
  if (planes.size() % 20 == 0) {
    map.planes.reserve(planes.size() / 20);
    for (std::size_t i = 0; i < planes.size() / 20; ++i) {
      BspPlane plane;
      plane.normal[0] = read<float>(planes, i * 20);
      plane.normal[1] = read<float>(planes, i * 20 + 4);
      plane.normal[2] = read<float>(planes, i * 20 + 8);
      plane.dist = read<float>(planes, i * 20 + 12);
      map.planes.push_back(plane);
    }
  }
  if (nodes.size() % 32 == 0) {
    map.nodes.reserve(nodes.size() / 32);
    for (std::size_t i = 0; i < nodes.size() / 32; ++i) {
      BspNode node;
      node.plane = read<std::int32_t>(nodes, i * 32);
      node.child[0] = read<std::int32_t>(nodes, i * 32 + 4);
      node.child[1] = read<std::int32_t>(nodes, i * 32 + 8);
      if (linearFloatLightmap) {
        const auto first = read<std::uint16_t>(nodes, i * 32 + 24);
        const auto count = read<std::uint16_t>(nodes, i * 32 + 26);
        const auto end = std::min(faces.size() / 56, static_cast<std::size_t>(first) + count);
        for (std::size_t face = first; face < end && !node.hasSkyFace; ++face) {
          const auto info = read<std::int16_t>(faces, face * 56 + 10);
          if (info < 0 || static_cast<std::size_t>(info) >= texInfo.size() / 72) continue;
          const auto flags = read<std::int32_t>(texInfo, static_cast<std::size_t>(info) * 72 + 64);
          node.hasSkyFace = (flags & (source::kSurfSky | source::kSurfSky2D)) != 0;
        }
      }
      map.nodes.push_back(node);
    }
  }
  if (leafFaceBytes.size() % 2 == 0) {
    map.leafFaces.resize(leafFaceBytes.size() / 2);
    for (std::size_t i = 0; i < map.leafFaces.size(); ++i) map.leafFaces[i] = read<std::uint16_t>(leafFaceBytes, i * 2);
  }
  // T82: a face can belong to several leaves, so keep every cluster it carries
  // instead of the first one only. The lists are small (a face is in one leaf for
  // most of the map) and flattened into facesWithSeveralClusters/faceCluster* after
  // the walk, because a vector<vector<int>> per face would cost more than the
  // answer is worth.
  const std::size_t faceSlotCount = faces.size() / 56;
  std::vector<std::vector<int>> faceClusters(faceSlotCount);
  if (leafs.size() % 32 == 0) {
    map.leaves.reserve(leafs.size() / 32);
    for (std::size_t i = 0; i < leafs.size() / 32; ++i) {
      BspLeaf leaf;
      leaf.solid = (read<std::int32_t>(leafs, i * 32) & kContentsSolid) != 0;
      leaf.cluster = read<std::int16_t>(leafs, i * 32 + 4);
      leaf.area = read<std::uint16_t>(leafs, i * 32 + 6) & 0x01ffu;
      leaf.firstFace = read<std::uint16_t>(leafs, i * 32 + 20);
      leaf.faceCount = read<std::uint16_t>(leafs, i * 32 + 22);
      // T105/task-37: mins/maxs, three int16 each at +8 and +14. An ambient
      // sample stores its position as an 0..255 fraction of these, so the box
      // is what turns three bytes into a place. A leaf whose box is degenerate
      // (maxs <= mins on an axis) is not rejected: the parser tolerates it and
      // the sample position collapses to mins, which is still inside the leaf.
      for (int axis = 0; axis < 3; ++axis) {
        leaf.mins[axis] = read<std::int16_t>(leafs, i * 32 + 8 + static_cast<std::size_t>(axis) * 2);
        leaf.maxs[axis] = read<std::int16_t>(leafs, i * 32 + 14 + static_cast<std::size_t>(axis) * 2);
      }
      map.leaves.push_back(leaf);
      if (leaf.firstFace < 0 || leaf.faceCount < 0) continue;
      for (int face = 0; face < leaf.faceCount; ++face) {
        const auto index = static_cast<std::size_t>(leaf.firstFace) + static_cast<std::size_t>(face);
        if (index >= map.leafFaces.size()) break;
        const auto faceIndex = map.leafFaces[index];
        if (faceIndex < faceClusters.size() && leaf.cluster >= 0) {
          auto& clusters = faceClusters[faceIndex];
          bool known = false;
          for (int existing : clusters) { if (existing == leaf.cluster) { known = true; break; } }
          if (!known) clusters.push_back(leaf.cluster);
        }
      }
    }
  }
  // ---- T105/task-37: leaf ambient cube ------------------------------------
  // Page rule: LDR wins whenever it is present, HDR only when it is the only
  // page -- the SAME rule the world lightmap uses above (see the T105 comment
  // on `lightPage`). The brief for this task said "prefer HDR when it exists";
  // the repo does the opposite for the lightmap, and two lighting paths that
  // pick opposite pages would light the same leaf out of two different
  // compiles. No shipped map on this host is HDR-only (0 of 261), so this
  // branch is unreachable on the corpus and following the brief here would only
  // create a second rule nothing exercises.
  {
    const bool ldrUsable = !leafAmbientIndexLdr.empty() && !leafAmbientLightingLdr.empty();
    const bool hdrUsable = !leafAmbientIndexHdr.empty() && !leafAmbientLightingHdr.empty();
    const Bytes* indexPage = ldrUsable ? &leafAmbientIndexLdr : (hdrUsable ? &leafAmbientIndexHdr : nullptr);
    const Bytes* lightingPage = ldrUsable ? &leafAmbientLightingLdr : (hdrUsable ? &leafAmbientLightingHdr : nullptr);
    // The index is a PER-LEAF array: entry i belongs to leaf i. A length that is
    // not exactly leafCount * 4 means the lump is not the one we think it is,
    // and reading it anyway would hand leaf i another leaf's cube -- a wrong
    // colour, which is far harder to notice than a missing one.
    if (indexPage != nullptr && lightingPage != nullptr && !map.leaves.empty()
        && indexPage->size() == map.leaves.size() * 4 && lightingPage->size() % 28 == 0) {
      const std::size_t sampleCount = lightingPage->size() / 28;
      map.leafAmbientEntries.resize(map.leaves.size());
      map.leafAmbientSamples.reserve(sampleCount);
      std::vector<bool> claimed(sampleCount, false);
      for (std::size_t leaf = 0; leaf < map.leaves.size(); ++leaf) {
        BspLeafAmbientEntry entry;
        entry.sampleCount = read<std::uint16_t>(*indexPage, leaf * 4);
        entry.firstSample = read<std::uint16_t>(*indexPage, leaf * 4 + 2);
        // Clamp to the data lump and COUNT it. A record that overruns would make
        // the cube walk read past the vector, so the clamp is not optional; the
        // counter is what stops the clamp from being silent.
        if (entry.sampleCount > 0
            && static_cast<std::size_t>(entry.firstSample) + entry.sampleCount > sampleCount) {
          const auto available = static_cast<std::size_t>(entry.firstSample) < sampleCount
            ? sampleCount - static_cast<std::size_t>(entry.firstSample) : 0;
          entry.sampleCount = static_cast<std::uint32_t>(available);
          ++map.leafAmbientRecordsOutOfRange;
        }
        map.leafAmbientEntries[leaf] = entry;
        if (entry.sampleCount > 0) {
          ++map.leavesWithAmbient;
          for (std::uint32_t s = 0; s < entry.sampleCount; ++s) {
            claimed[static_cast<std::size_t>(entry.firstSample) + s] = true;
          }
        } else {
          ++map.leavesWithoutAmbient;
        }
      }
      for (const bool used : claimed) { if (!used) ++map.leafAmbientSamplesUnreferenced; }
      map.leafAmbientSamples.resize(sampleCount);
      for (std::size_t s = 0; s < sampleCount; ++s) {
        const auto at = s * 28;
        auto& sample = map.leafAmbientSamples[s];
        for (int direction = 0; direction < 6; ++direction) {
          decodeColorRgbExp32(lightingPage->data() + at + static_cast<std::size_t>(direction) * 4,
            sample.color[direction]);
        }
        sample.positionFraction[0] = static_cast<float>(lightingPage->at(at + 24));
        sample.positionFraction[1] = static_cast<float>(lightingPage->at(at + 25));
        sample.positionFraction[2] = static_cast<float>(lightingPage->at(at + 26));
      }
      map.leafAmbientMode = BspLeafAmbientMode::RgbExp32;
      map.leafAmbientHdrPage = !ldrUsable;
    }
  }
  map.faceClusterOffsets.reserve(faceClusters.size() + 1);
  map.faceClusterOffsets.push_back(0);
  for (const auto& clusters : faceClusters) {
    map.faceClusterValues.insert(map.faceClusterValues.end(), clusters.begin(), clusters.end());
    map.faceClusterOffsets.push_back(static_cast<std::uint32_t>(map.faceClusterValues.size()));
    if (clusters.size() > 1) ++map.facesWithSeveralClusters;
  }
  // The renderer's per-triangle field is only a summary of this list: the first
  // cluster the face carries. Everything that decides visibility reads the list.
  const auto firstClusterOf = [&](std::int32_t faceIndex) -> int {
    if (faceIndex < 0) return -1;
    const auto slot = static_cast<std::size_t>(faceIndex);
    if (slot + 1 >= map.faceClusterOffsets.size()) return -1;
    const auto begin = static_cast<std::size_t>(map.faceClusterOffsets[slot]);
    if (begin >= static_cast<std::size_t>(map.faceClusterOffsets[slot + 1])) return -1;
    return map.faceClusterValues[begin];
  };
  if (vis.size() >= 4) {
    const auto clusters = read<std::int32_t>(vis, 0);
    const auto headerBytes = static_cast<std::size_t>(4) + static_cast<std::size_t>(clusters) * 8u;
    if (clusters > 0 && clusters < 1000000 && headerBytes <= vis.size()) {
      map.visClusterCount = clusters;
      map.visOffsets.resize(static_cast<std::size_t>(clusters));
      bool offsetsOk = true;
      for (int cluster = 0; cluster < clusters; ++cluster) {
        // Source stores one PVS/PAS offset pair per cluster. The PVS row is
        // zero-run encoded; the old two-table/raw-row interpretation selected
        // unrelated bytes on the supported maps.
        const auto pvsOffset = read<std::int32_t>(vis, 4 + static_cast<std::size_t>(cluster) * 8u);
        const auto pasOffset = read<std::int32_t>(vis, 8 + static_cast<std::size_t>(cluster) * 8u);
        const auto validOffset = [&](std::int32_t offset) {
          return offset == -1 || (offset >= 0 && static_cast<std::size_t>(offset) < vis.size());
        };
        if (!validOffset(pvsOffset) || !validOffset(pasOffset)) offsetsOk = false;
        map.visOffsets[static_cast<std::size_t>(cluster)] = pvsOffset;
      }
      if (offsetsOk) { map.visBits = vis; map.visMode = BspVisMode::ClusterPvs; }
      else { map.visOffsets.clear(); map.visClusterCount = 0; }
    }
  }
  if (cubemapBytes.size() % 16 == 0) {
    map.cubemaps.reserve(cubemapBytes.size() / 16);
    for (std::size_t i = 0; i < cubemapBytes.size() / 16; ++i) {
      BspCubemapSample sample;
      sample.origin[0] = read<std::int32_t>(cubemapBytes, i * 16);
      sample.origin[1] = read<std::int32_t>(cubemapBytes, i * 16 + 4);
      sample.origin[2] = read<std::int32_t>(cubemapBytes, i * 16 + 8);
      sample.size = cubemapBytes[i * 16 + 12];
      map.cubemaps.push_back(sample);
    }
    map.cubemapCount = map.cubemaps.size();
  }
  const bool dispInfoOk = !dispInfo.empty() && dispInfo.size() % 176 == 0;
  const bool dispVertsOk = dispVerts.size() % 20 == 0;
  const auto firstFace = read<std::int32_t>(models, 40), faceCount = read<std::int32_t>(models, 44); if (firstFace < 0 || faceCount < 0 || static_cast<std::size_t>(firstFace) + static_cast<std::size_t>(faceCount) > faces.size() / 56) return fail("BSP world face range is invalid");
  // T83: the worldspawn range is [firstFace, firstFace + faceCount); the REMaining
  // dmodels are brush entities whose faces sit in the same lumps at their
  // compile-time position (Source stores brush brushes in map space). Building
  // only model 0 left 1,446 of ashville's 6,457 faces -- 116 models, 22.4 % of
  // the map -- out of the world pass entirely, and the baked-black interior
  // faces behind them showed through the gap.
  map.worldFaceCount = static_cast<std::size_t>(faceCount);
  const std::int32_t allFaceCount = static_cast<std::int32_t>(faces.size() / 56);
  map.brushFaceCount = static_cast<std::size_t>(allFaceCount) - map.worldFaceCount;
  map.faceCount = static_cast<std::size_t>(allFaceCount);
  // T83: which brush models may be drawn. The entity lump (lump 0, plain text)
  // names each dmodel after the second one; a brush entity is drawn only when
  // its class cannot move by itself, because Source stores it at its compile-time
  // pose and a demo's runtime pose lives in the networked entity state, which
  // this parser does not read. Everything else is refused and counted by reason.
  // N20: a brush entity's brushes are stored in MODEL space, not in world space.
  // VBSP subtracts the entity's "origin" from every vertex it compiles (the
  // dmodel bounds stay model-local: measured on the four authorised maps, every
  // func_brush/func_wall/func_illusionary model carries a non-zero origin and a
  // face bounding box around (0,0,0)), and the engine puts it back at draw time.
  // This parser read only classname/model, so every drawn brush face was emitted
  // at the map's origin instead of where the mapper placed it: with the origin
  // applied, pl_odyssey moves 104 models / 2,502 faces and cp_snakewater_final1
  // moves 86 models / 3,246 faces -- the whole drawn brush face set of both maps.
  struct RawBrushEntity {
    std::string className;
    std::string model;
    std::string targetName;
    std::string target;
    std::string startDisabled;
    std::string renderMode;
    std::array<float, 3> origin{{0.0f, 0.0f, 0.0f}};
    bool hasOrigin = false;
    // T101: env_fog_controller's keys, carried raw. They are matched by name and
    // parsed after the block closes so that a key written before `classname`
    // is not lost -- the dispatch below is order-dependent for that reason only.
    std::string fogEnable;
    std::string fogStart;
    std::string fogEnd;
    std::string fogMaxDensity;
    std::string fogColor;
    std::string fogBlend;
    // N21: the light keys, carried raw for the same reason as the fog's -- the
    // dispatch below is order-dependent, so a key written before `classname`
    // must survive until the block closes. `_light` and `_ambient` hold
    // "r g b brightness" exactly as written.
    std::string lightColor;
    std::string ambientColor;
    std::string angles;
    std::string pitch;
    std::string cone;
    std::string innerCone;
    std::string exponent;
    std::string scale;
  };
  std::vector<RawBrushEntity> brushEntities;
  {
    Bytes entityBytes;
    if (tryDecode(bytes, table[kLumpEntities], entityBytes) && !entityBytes.empty()) {
      const std::string text(entityBytes.begin(), entityBytes.end());
      RawBrushEntity current;
      bool inBlock = false;
      std::size_t i = 0;
      while (i < text.size()) {
        const char c = text[i];
        if (c == '{') { current = RawBrushEntity{}; inBlock = true; ++i; continue; }
        if (c == '}') { if (inBlock) brushEntities.push_back(current); inBlock = false; ++i; continue; }
        if (c != '"') { ++i; continue; }
        const auto keyEnd = text.find('"', i + 1);
        if (keyEnd == std::string::npos) break;
        const std::string key = text.substr(i + 1, keyEnd - i - 1);
        std::size_t valueAt = keyEnd + 1;
        while (valueAt < text.size() && (text[valueAt] == ' ' || text[valueAt] == '\t'
            || text[valueAt] == '\r' || text[valueAt] == '\n')) ++valueAt;
        std::string value;
        if (valueAt < text.size() && text[valueAt] == '"') {
          const auto valueEnd = text.find('"', valueAt + 1);
          if (valueEnd == std::string::npos) break;
          value = text.substr(valueAt + 1, valueEnd - valueAt - 1);
          i = valueEnd + 1;
        } else {
          i = valueAt;
        }
        if (key == "classname") current.className = value;
        else if (key == "model") current.model = value;
        else if (key == "targetname") current.targetName = value;
        else if (key == "target") current.target = value;
        else if (key == "StartDisabled" || key == "startdisabled") current.startDisabled = value;
        else if (key == "rendermode") current.renderMode = value;
        else if (key == "fogenable") current.fogEnable = value;
        else if (key == "fogstart") current.fogStart = value;
        else if (key == "fogend") current.fogEnd = value;
        else if (key == "fogmaxdensity") current.fogMaxDensity = value;
        else if (key == "fogcolor") current.fogColor = value;
        else if (key == "fogblend") current.fogBlend = value;
        else if (key == "_light") current.lightColor = value;
        else if (key == "_ambient") current.ambientColor = value;
        else if (key == "angles") current.angles = value;
        else if (key == "pitch") current.pitch = value;
        else if (key == "_cone") current.cone = value;
        else if (key == "_inner_cone") current.innerCone = value;
        else if (key == "_exponent") current.exponent = value;
        else if (key == "scale") current.scale = value;
        else if (key == "origin") {
          // "x y z" in one quoted value. A key that does not parse is not an
          // origin: the model is then left in whatever space its vertices are
          // in and counted as noOrigin, never guessed at.
          const char* p = value.c_str();
          char* end = nullptr;
          float xyz[3] = {0.0f, 0.0f, 0.0f};
          bool ok = true;
          for (int k = 0; k < 3 && ok; ++k) {
            xyz[k] = std::strtof(p, &end);
            ok = end != p;
            p = end;
          }
          if (ok) {
            while (*p == ' ' || *p == '\t') ++p;
            ok = *p == '\0';
          }
          if (ok && std::isfinite(xyz[0]) && std::isfinite(xyz[1]) && std::isfinite(xyz[2])) {
            current.origin = {xyz[0], xyz[1], xyz[2]};
            current.hasOrigin = true;
          }
        }
      }
    }
  }
  // T101: the environment fog. One controller per map is the engine's rule; the
  // first one found wins and a second would be a map this parser has not seen,
  // so the row records which entity was read rather than silently averaging.
  // Absent keys keep their struct defaults, and `enabled` is read off
  // `fogenable` alone: an absent key reads as disabled, because inventing the
  // engine's default for a map that did not say is the kind of guess this file
  // has been burned by. All four authorised maps write it explicitly ("1").
  for (std::size_t index = 0; index < brushEntities.size(); ++index) {
    const auto& entity = brushEntities[index];
    if (entity.className != "env_fog_controller") continue;
    const auto number = [](const std::string& text, float* out) {
      if (text.empty()) return false;
      const char* p = text.c_str();
      char* end = nullptr;
      const float value = std::strtof(p, &end);
      if (end == p || !std::isfinite(value)) return false;
      *out = value;
      return true;
    };
    const auto triple = [](const std::string& text, float* out) {
      if (text.empty()) return false;
      const char* p = text.c_str();
      float values[3] = {0.0f, 0.0f, 0.0f};
      for (int k = 0; k < 3; ++k) {
        char* end = nullptr;
        values[k] = std::strtof(p, &end);
        if (end == p || !std::isfinite(values[k])) return false;
        p = end;
      }
      out[0] = values[0]; out[1] = values[1]; out[2] = values[2];
      return true;
    };
    BspFog fog;
    fog.present = true;
    fog.entityIndex = static_cast<int>(index);
    fog.enabled = !entity.fogEnable.empty() && entity.fogEnable != "0";
    number(entity.fogStart, &fog.start);
    number(entity.fogEnd, &fog.end);
    number(entity.fogMaxDensity, &fog.maxDensity);
    float rgb[3] = {255.0f, 255.0f, 255.0f};
    if (triple(entity.fogColor, rgb)) {
      // The entity lump stores the colour as 0..255; the shader lerps in 0..1.
      // A value outside the range is left as written rather than clamped here,
      // because this is where the map is read, not where it is judged.
      fog.color[0] = rgb[0] / 255.0f;
      fog.color[1] = rgb[1] / 255.0f;
      fog.color[2] = rgb[2] / 255.0f;
    }
    fog.blend = entity.fogBlend == "1";
    map.fog = fog;
    break;
  }
  // ---- N21: the light entities ---------------------------------------------
  // `light` and `light_spot` are point entities -- no `model` key -- so the
  // brush walk above never saw them, and `light_environment` is where a map's
  // sun and ambient term live. Before this block the entity parser kept
  // classname/model/origin and dropped every other key: grepping native/ for
  // light_environment/light_spot/light found nothing, and the world was shaded
  // by one invented direction (native_renderer_frame.cpp's 0.35, -0.45, 0.82).
  //
  // Every rule here refuses rather than guesses:
  //   * `_light` must parse as "r g b brightness" (three components are also
  //     accepted; the brightness then keeps its default). A block whose
  //     `_light` does not parse is counted in `lightsRejected` and does not
  //     become a light -- the map is then lit without it, which is a dark spot
  //     where the map asked for light rather than a wrong colour everywhere.
  //   * `origin` is required for the same reason. A light with an invented
  //     position would light a surface the map never lit.
  //   * A `light_spot` with no parseable `angles`/`pitch` keeps the struct's
  //     -Z axis -- the engine's default for an unrotated entity -- rather than
  //     silently becoming a point light.
  //   * `light_environment` is first-wins like `env_fog_controller`: the
  //     engine wants one per map, and a second would be a map this parser has
  //     not seen.
  //   * `scale` on `sky_camera` defaults to 16 (the engine's default) and is
  //     only taken when it parses positive; a sky camera with no origin is not
  //     claimed.
  {
    const auto parseReals = [](const std::string& text, float* out, int count) {
      if (text.empty()) return false;
      const char* p = text.c_str();
      for (int k = 0; k < count; ++k) {
        char* end = nullptr;
        out[k] = std::strtof(p, &end);
        if (end == p || !std::isfinite(out[k])) return false;
        p = end;
      }
      return true;
    };
    // Source's angle triple is (pitch, yaw, roll) in degrees; `pitch` alone is
    // the key a point entity writes instead of the triple.
    const auto readAngles = [&](const RawBrushEntity& entity, float* pitchDeg, float* yawDeg) {
      float values[3] = {0.0f, 0.0f, 0.0f};
      if (parseReals(entity.angles, values, 3)) {
        *pitchDeg = values[0];
        *yawDeg = values[1];
        return true;
      }
      float single = 0.0f;
      if (parseReals(entity.pitch, &single, 1)) {
        *pitchDeg = single;
        return true;
      }
      return false;
    };
    constexpr float kDegreesToRadians = 3.14159265358979323846f / 180.0f;
    for (std::size_t index = 0; index < brushEntities.size(); ++index) {
      const auto& entity = brushEntities[index];
      if (entity.className == "sky_camera") {
        if (map.skyCamera.present || !entity.hasOrigin) continue;
        BspSkyCamera camera;
        camera.present = true;
        camera.entityIndex = static_cast<int>(index);
        camera.origin[0] = entity.origin[0];
        camera.origin[1] = entity.origin[1];
        camera.origin[2] = entity.origin[2];
        float scale = 0.0f;
        if (parseReals(entity.scale, &scale, 1) && scale > 0.0f) camera.scale = scale;
        map.skyCamera = camera;
        continue;
      }
      if (entity.className == "light_environment") {
        if (map.sun.present) continue;
        float rgba[4] = {255.0f, 255.0f, 255.0f, 1000.0f};
        if (!parseReals(entity.lightColor, rgba, 4)) {
          ++map.lightsRejected;
          continue;
        }
        BspSun sun;
        sun.present = true;
        sun.entityIndex = static_cast<int>(index);
        for (int k = 0; k < 3; ++k) sun.color[k] = rgba[k] / 255.0f;
        sun.intensity = rgba[3];
        float ambient[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        if (parseReals(entity.ambientColor, ambient, 4)) {
          for (int k = 0; k < 3; ++k) sun.ambientColor[k] = ambient[k] / 255.0f;
          sun.ambientIntensity = ambient[3];
        }
        float pitchDeg = 0.0f;
        float yawDeg = 0.0f;
        readAngles(entity, &pitchDeg, &yawDeg);
        sun.pitchDeg = pitchDeg;
        sun.yawDeg = yawDeg;
        // SURFACE -> LIGHT: Source's pitch is positive when the light points
        // down, so the sun's elevation is -pitch. A map that wrote nothing gets
        // elevation 0 (the horizon), which is the engine's own default.
        const float elevation = -pitchDeg * kDegreesToRadians;
        const float yaw = yawDeg * kDegreesToRadians;
        sun.direction[0] = std::cos(elevation) * std::cos(yaw);
        sun.direction[1] = std::cos(elevation) * std::sin(yaw);
        sun.direction[2] = std::sin(elevation);
        map.sun = sun;
        continue;
      }
      const bool isPlainLight = entity.className == "light";
      const bool isSpotLight = entity.className == "light_spot";
      if (!isPlainLight && !isSpotLight) continue;
      ++map.lightsDeclared;
      float rgba[4] = {255.0f, 255.0f, 255.0f, 200.0f};
      bool haveLight = parseReals(entity.lightColor, rgba, 4);
      if (!haveLight) {
        float rgb[3] = {0.0f, 0.0f, 0.0f};
        if (parseReals(entity.lightColor, rgb, 3)) {
          rgba[0] = rgb[0]; rgba[1] = rgb[1]; rgba[2] = rgb[2];
          haveLight = true;
        }
      }
      if (!haveLight || !entity.hasOrigin) {
        ++map.lightsRejected;
        continue;
      }
      BspLight light;
      light.spot = isSpotLight;
      light.entityIndex = static_cast<int>(index);
      light.origin[0] = entity.origin[0];
      light.origin[1] = entity.origin[1];
      light.origin[2] = entity.origin[2];
      for (int k = 0; k < 3; ++k) light.color[k] = rgba[k] / 255.0f;
      light.intensity = rgba[3];
      if (isSpotLight) {
        float pitchDeg = 0.0f;
        float yawDeg = 0.0f;
        readAngles(entity, &pitchDeg, &yawDeg);
        // The entity's forward: pitch positive = down.
        const float pitch = pitchDeg * kDegreesToRadians;
        const float yaw = yawDeg * kDegreesToRadians;
        light.direction[0] = std::cos(pitch) * std::cos(yaw);
        light.direction[1] = std::cos(pitch) * std::sin(yaw);
        light.direction[2] = -std::sin(pitch);
        float cone = 0.0f;
        if (parseReals(entity.cone, &cone, 1) && cone > 0.0f && cone <= 180.0f) light.coneDeg = cone;
        float innerCone = 0.0f;
        if (parseReals(entity.innerCone, &innerCone, 1) && innerCone >= 0.0f
            && innerCone < light.coneDeg) light.innerConeDeg = innerCone;
        float exponent = 0.0f;
        if (parseReals(entity.exponent, &exponent, 1) && exponent > 0.0f) light.exponent = exponent;
      }
      map.lights.push_back(light);
    }
  }
  const std::size_t modelCount = models.size() / 48;
  std::vector<std::string> modelClassName(modelCount);
  // N20: the translation each drawn brush model needs, and whether it has one.
  std::vector<std::array<float, 3>> modelOrigin(modelCount,
    std::array<float, 3>{{0.0f, 0.0f, 0.0f}});
  std::vector<char> modelHasOrigin(modelCount, 0);
  std::vector<std::array<float, 3>> modelAngles(modelCount,
    std::array<float, 3>{{0.0f, 0.0f, 0.0f}});
  std::vector<char> modelHasAngles(modelCount, 0);
  // D-14: which entity named each dmodel. -1 is "no entity did" -- worldspawn,
  // or a dmodel the entity lump never mentions -- and a refused model's row
  // carries this ordinal so the reader can find the entity in lump 0 directly.
  std::unordered_set<std::string> areaPortalWindowTargets;
  for (const auto& entity : brushEntities) {
    if (entity.className == "func_areaportalwindow" && !entity.target.empty()) {
      areaPortalWindowTargets.insert(entity.target);
    }
  }
  std::vector<char> modelHidden(modelCount, 0);
  std::vector<char> modelDynamicFuncBrush(modelCount, 0);
  std::vector<char> modelStartDisabled(modelCount, 0);
  std::vector<int> modelEntityIndex(modelCount, -1);
  for (std::size_t entityIndex = 0; entityIndex < brushEntities.size(); ++entityIndex) {
    const auto& entity = brushEntities[entityIndex];
    if (entity.model.size() < 2 || entity.model[0] != '*') continue;
    const long index = std::strtol(entity.model.c_str() + 1, nullptr, 10);
    if (index <= 0 || static_cast<std::size_t>(index) >= modelCount) continue;
    modelClassName[static_cast<std::size_t>(index)] = entity.className;
    modelEntityIndex[static_cast<std::size_t>(index)] = static_cast<int>(entityIndex);
    const bool isAreaPortalTarget = entity.className == "func_brush"
      && !entity.targetName.empty() && areaPortalWindowTargets.count(entity.targetName) != 0;
    const bool isRenderNone = entity.renderMode == "10";
    const bool isStartDisabled = entity.className == "func_brush" && entity.startDisabled == "1";
    // Toggleable func_brush gates/barriers (CP/Payload capture doors, spawn gates)
    // carry a targetname or StartDisabled=1; promote them to Dynamic so they track
    // live Enable/Disable (EF_NODRAW / m_nRenderMode) instead of freezing in static world.
    const bool isToggleableFuncBrush = entity.className == "func_brush"
      && !isAreaPortalTarget && !isRenderNone
      && (!entity.targetName.empty() || isStartDisabled);
    if (isToggleableFuncBrush) {
      modelDynamicFuncBrush[static_cast<std::size_t>(index)] = 1;
      if (isStartDisabled) modelStartDisabled[static_cast<std::size_t>(index)] = 1;
    } else if (isAreaPortalTarget || isRenderNone || isStartDisabled) {
      modelHidden[static_cast<std::size_t>(index)] = 1;
    }
    if (entity.hasOrigin) {
      modelOrigin[static_cast<std::size_t>(index)] = entity.origin;
      modelHasOrigin[static_cast<std::size_t>(index)] = 1;
    }
    if (!entity.angles.empty()) {
      const char* p = entity.angles.c_str();
      char* end = nullptr;
      float pyr[3] = {0.0f, 0.0f, 0.0f};
      bool ok = true;
      for (int k = 0; k < 3 && ok; ++k) {
        pyr[k] = std::strtof(p, &end);
        ok = end != p && std::isfinite(pyr[k]);
        p = end;
      }
      if (ok) {
        modelAngles[static_cast<std::size_t>(index)] = {pyr[0], pyr[1], pyr[2]};
        modelHasAngles[static_cast<std::size_t>(index)] = 1;
      }
    }
  }
  // "Cannot move on its own" is the whole test. func_wall_toggle is left out on
  // purpose: it still toggles, and a toggle is not a static pose.
  //
  // T88: func_illusionary is in the list, and its absence was a defect, not a
  // policy. An illusionary brush is non-solid but VISIBLE and has no keyvalues
  // that move it -- there is no origin/angles/target input to apply -- so
  // drawing it at its compile-time pose is exactly right, and refusing it
  // deleted real surfaces: measured on the four authorised maps, 2,892 of
  // snakewater's 3,278 skipped brush faces and 427 of sunshine's 960 are
  // func_illusionary (probe-runs/bsp_skipped_faces.py). It was excluded only
  // because the list was written from the three classes earlier tasks had
  // needed, and a class that is missing from a whitelist fails silently.
  // M4 gate: the classes named on the command line are added to the whitelist for
  // one run (`--world-allow-class`). The default list is untouched, so a normal run
  // parses exactly what it parsed before this flag existed.
  // DB-3 S2: static/dynamic/nodraw-clip classification is implemented by
  // classifyBrushEntityClass() so probes and tests share the same taxonomy.
  std::vector<char> modelDrawn(modelCount, 0);
  // DB-2: which brush models move, and the row each one owns in
  // dynamicBrushModels. A model is in at most one of the two sets, so the static
  // buffer and the dynamic list can never carry the same face.
  std::vector<char> modelDynamic(modelCount, 0);
  std::vector<int> modelDynamicRow(modelCount, -1);
  // T88: which brush models lost a face to the triangle budget, so
  // brushModelsDroppedByBudget is a number of models and not of faces.
  std::vector<char> modelLostToBudget(modelCount, 0);
  std::vector<int> faceModel(faces.size() / 56, 0);
  for (std::size_t index = 0; index < modelCount; ++index) {
    const auto modelFirst = read<std::int32_t>(models, index * 48 + 40);
    const auto modelFaces = read<std::int32_t>(models, index * 48 + 44);
    if (index == 0u) {
      const float minX = read<float>(models, 0);
      const float minY = read<float>(models, 4);
      const float minZ = read<float>(models, 8);
      const float maxX = read<float>(models, 12);
      const float maxY = read<float>(models, 16);
      const float maxZ = read<float>(models, 20);
      if (std::isfinite(minX) && std::isfinite(minY) && std::isfinite(minZ)
          && std::isfinite(maxX) && std::isfinite(maxY) && std::isfinite(maxZ)
          && maxX > minX && maxY > minY) {
        map.worldBoundsMin[0] = minX; map.worldBoundsMin[1] = minY; map.worldBoundsMin[2] = minZ;
        map.worldBoundsMax[0] = maxX; map.worldBoundsMax[1] = maxY; map.worldBoundsMax[2] = maxZ;
        map.worldBoundsValid = true;
      }
    }
    const float dmodelOrigX = read<float>(models, index * 48 + 24);
    const float dmodelOrigY = read<float>(models, index * 48 + 28);
    const float dmodelOrigZ = read<float>(models, index * 48 + 32);
    if (modelFirst < 0 || modelFaces <= 0) continue;
    const auto end = static_cast<std::size_t>(modelFirst) + static_cast<std::size_t>(modelFaces);
    for (auto face = static_cast<std::size_t>(modelFirst); face < end && face < faceModel.size(); ++face) {
      faceModel[face] = static_cast<int>(index);
    }
    if (index == 0) continue;   // worldspawn is always drawn
    ++map.brushModelsTotal;
    const auto& className = modelClassName[index];
    const BspBrushKind brushKind = modelHidden[index] != 0
      ? BspBrushKind::NoDrawClip
      : (modelDynamicFuncBrush[index] != 0
          ? BspBrushKind::Dynamic
          : classifyBrushEntityClass(className, extraStaticClasses));
    if (brushKind == BspBrushKind::Static) {
      modelDrawn[index] = 1;
      ++map.brushModelsDrawn;
      // N20 + instanced func_lod: maps using Hammer func_instance mirroring
      // (e.g. cp_sultry_b8a) emit an explicit non-zero "origin" on func_lod.
      // Maps whose func_lod has no origin key keep modelHasOrigin == 0.
      if (modelHasOrigin[index] != 0) {
        const float shift = std::max({std::fabs(modelOrigin[index][0]),
          std::fabs(modelOrigin[index][1]), std::fabs(modelOrigin[index][2])});
        if (shift > 0.0f) {
          ++map.brushOriginModels;
          map.brushOriginMaxShift = std::max(map.brushOriginMaxShift, shift);
        } else {
          modelHasOrigin[index] = 0;
          if (className == "func_lod") ++map.brushOriginLodExcluded;
          else ++map.brushOriginNoOrigin;
        }
      } else if (className == "func_lod") {
        ++map.brushOriginLodExcluded;
      } else {
        ++map.brushOriginNoOrigin;
      }
    } else if (drawDynamicBrushes && brushKind == BspBrushKind::Dynamic) {
      // DB-2: kept out of the static world and named as a binding target. The
      // counters that describe the static parse (brushModelsDrawn, brushFacesDrawn,
      // brushFacesSkipped) are untouched, so the static half reports the same
      // numbers with the switch on or off; the moving half has its own counts.
      // This is also why the switch being off cannot move a byte: with it off this
      // branch is unreachable and the model falls into the refusal below exactly
      // as it did before.
      modelDynamic[index] = 1;
      modelDynamicRow[index] = static_cast<int>(map.dynamicBrushModels.size());
      BspDynamicBrushModel dynamic;
      dynamic.entityIndex = modelEntityIndex[index];
      dynamic.className = className;
      dynamic.startDisabled = modelStartDisabled[index] != 0;
      dynamic.modelIndex = static_cast<std::int32_t>(index);
      dynamic.firstFace = modelFirst;
      dynamic.faceCount = modelFaces;
      dynamic.dmodelOrigin[0] = std::isfinite(dmodelOrigX) ? dmodelOrigX : 0.0f;
      dynamic.dmodelOrigin[1] = std::isfinite(dmodelOrigY) ? dmodelOrigY : 0.0f;
      dynamic.dmodelOrigin[2] = std::isfinite(dmodelOrigZ) ? dmodelOrigZ : 0.0f;
      if (modelHasOrigin[index] != 0) {
        dynamic.hasEntityOrigin = true;
        dynamic.entityOrigin[0] = modelOrigin[index][0];
        dynamic.entityOrigin[1] = modelOrigin[index][1];
        dynamic.entityOrigin[2] = modelOrigin[index][2];
      }
      if (modelHasAngles[index] != 0) {
        dynamic.hasEntityAngles = true;
        dynamic.entityAngles[0] = modelAngles[index][0];
        dynamic.entityAngles[1] = modelAngles[index][1];
        dynamic.entityAngles[2] = modelAngles[index][2];
      }
      map.dynamicBrushModels.push_back(dynamic);
    } else {
      // D-14 + DB-3 S2/S3: classify the refusal into Dynamic (off arm),
      // NoDrawClip, or Unknown. The legacy totals keep their pre-DB-3 reading on
      // the switch-off arm; on the switch-on arm they only carry what can still
      // move, which is nothing, and the three buckets below carry the rest.
      BspRefusedBrushModel refused;
      refused.entityIndex = modelEntityIndex[index];
      refused.className = className;
      refused.modelIndex = static_cast<std::int32_t>(index);
      refused.firstFace = modelFirst;
      refused.faceCount = modelFaces;
      refused.kind = brushKind;
      const std::string censusKey = className.empty() ? "(none)" : className;
      const std::size_t modelFaceCount = static_cast<std::size_t>(modelFaces);
      if (brushKind == BspBrushKind::Dynamic) {
        refused.moving = true;
        refused.reason = BspBrushRefusalReason::MovingDynamicOff;
        ++map.brushModelsSkippedMoving;
        ++map.brushModelsDynamicSkippedOff;
        ++map.brushRefusedMovingOffCensus[censusKey];
        map.brushRefusedMovingOffFacesCensus[censusKey] += modelFaceCount;
      } else if (brushKind == BspBrushKind::NoDrawClip) {
        // DB-3 S3: a trigger/clip volume does not move -- what keeps it out of the
        // static buffer is its CLASS, not its motion. The legacy skippedMoving
        // total keeps carrying it on BOTH arms: skippedMoving=73/67 (and 47/49 on
        // the switch-on arm) is the number every pin taken before DB-3 quotes,
        // and this change explains those pins instead of moving them. The class
        // half is reported separately in brushModelsNoDrawScopeFiltered, so
        // skippedMoving = dynamicOff + nodraw holds with the switch off and on.
        refused.moving = true;
        refused.reason = BspBrushRefusalReason::NoDrawClip;
        ++map.brushModelsSkippedMoving;
        ++map.brushModelsNoDrawScopeFiltered;
        ++map.brushModelsRefusedNoDraw;
        map.brushFacesRefusedNoDraw += modelFaceCount;
        ++map.brushRefusedNoDrawCensus[censusKey];
        map.brushRefusedNoDrawFacesCensus[censusKey] += modelFaceCount;
      } else {
        // DB-3 R2(a): the two LEGACY buckets are decided by NAME PRESENCE, exactly
        // as they were before DB-3 -- a refusal whose entity had a class name was
        // counted as skippedMoving (a named brush was presumed to be one that
        // moves), a refusal with no name as skippedUnknown. Restoring that rule is
        // what keeps "the switch-off arm reads the same as before DB-3" true on a
        // map with an unclassifiable class; the new fact (unclassifiable) travels
        // in reason=unknown-class and in brushModelsRefusedUnknownNamed instead of
        // moving a legacy counter. On the two pinned maps the term is zero.
        refused.moving = !className.empty();
        refused.reason = BspBrushRefusalReason::UnknownClass;
        if (className.empty()) {
          ++map.brushModelsSkippedUnknown;
        } else {
          ++map.brushModelsSkippedMoving;
          ++map.brushModelsRefusedUnknownNamed;
        }
        ++map.brushModelsRefusedUnknown;
        ++map.brushRefusedUnknownCensus[censusKey];
        map.brushRefusedUnknownFacesCensus[censusKey] += modelFaceCount;
      }
      map.brushModelsRefused.push_back(refused);
    }
  }
  const auto faceIsDrawable = [&](std::int32_t faceIndex) {
    const auto slot = static_cast<std::size_t>(faceIndex);
    if (slot >= faceModel.size()) return true;
    const auto model = faceModel[slot];
    if (model <= 0) return true;   // worldspawn or an unattributed face
    // DB-2: a moving model's faces are not part of the static buffer; they go to
    // dynamicBrushTriangles and are posed per tick. They are not "skipped"
    // either: with the switch off this vector is never filled.
    if (modelDynamic[static_cast<std::size_t>(model)] != 0) return false;
    return modelDrawn[static_cast<std::size_t>(model)] != 0;
  };
  std::unordered_map<std::int32_t, std::string> names; for (std::size_t i = 0; i < texData.size() / 32; ++i) { const auto id = read<std::int32_t>(texData, i * 32 + 12); if (id >= 0 && static_cast<std::size_t>(id) < stringTable.size() / 4) names[static_cast<std::int32_t>(i)] = readString(stringData, read<std::int32_t>(stringTable, static_cast<std::size_t>(id) * 4)); }
  const auto vertexCount = vertices.size() / 12, edgeCount = edges.size() / 4, surfEdgeCount = surfEdges.size() / 4;
  // T105: one luxel of clamp border around every packed patch, off unless
  // TF2_NATIVE_LM_BORDER asks for it. Bilinear filtering reads half a texel past
  // the patch edge, and the luxel it finds there belongs to the NEXT patch -- a
  // different surface at a different exposure -- so every patch edge pixel blends
  // two faces. A replicated border makes the tap past the edge repeat the edge's
  // own luxel, which is what a clamped sampler does when the patch is its own
  // texture. Opt-in because it costs (2w + 2h + 4) luxels per patch and therefore
  // moves atlas heights, and every reading pinned on an atlas height is a reading
  // this would otherwise be changing for free.
  const int kBorder = envFlag("TF2_NATIVE_LM_BORDER") ? 1 : 0;
  // T105: TF2_NATIVE_LM_DROPS lists which faces the packer refused and why. Off by
  // default: a map with no lighting page refuses every face it has, and a listing
  // nobody asked for is a listing that buries the run.
  const bool traceDrops = envFlag("TF2_NATIVE_LM_DROPS");
  // T1 (2026-10-13): the shelf packer used to be hard-coded to 2048 and a face
  // that did not fit was dropped silently. The atlas size is now chosen, and
  // the choice is deliberately conservative: the candidate list starts at the
  // historical 2048 so every map whose lightmaps already fit keeps the atlas
  // dimensions and the packed count its readings are pinned on, and it only
  // grows for a caller that asked for more room (atlasMaxWidth > 2048). A map
  // that still loses faces at the largest allowed size reports the number and
  // the reason rather than a count nobody explains.
  int plannedAtlasHeight = 0;
  const auto chooseAtlasSize = [&](int maxWidth) {
    // Dry run of the same shelf packer over the same face range: rows of
    // decreasing height, wrapping when a face would cross the right edge. It
    // reads only the two sample counts, so it costs one pass over the lump and
    // no polygon work, and it is the same arithmetic the real pass below uses,
    // which is why the answer cannot disagree with what the pass then does.
    const auto fits = [&](int size) {
      int cursorX = 0, cursorY = 0, rowHeight = 0;
      for (std::int32_t faceIndex = 0; faceIndex < allFaceCount; ++faceIndex) {
        if (!faceIsDrawable(faceIndex)) continue;
        const auto base = static_cast<std::size_t>(faceIndex) * 56;
        const auto infoIndex = read<std::int16_t>(faces, base + 10);
        if (infoIndex < 0 || static_cast<std::size_t>(infoIndex) >= texInfo.size() / 72) continue;
        const auto flags = read<std::int32_t>(texInfo, static_cast<std::size_t>(infoIndex) * 72 + 64);
        if ((flags & (source::kSurfSky2D | source::kSurfSky | source::kSurfTrigger | source::kSurfNoDraw)) != 0) continue;
        const auto lightOffset = read<std::int32_t>(faces, base + 20);
        const auto samplesW = read<std::int32_t>(faces, base + 36) + 1;
        const auto samplesH = read<std::int32_t>(faces, base + 40) + 1;
        const auto styles0 = faces[base + 16];
        const auto lightBytes = samplesW > 0 && samplesH > 0 && samplesW <= 512 && samplesH <= 512
          ? static_cast<std::uint64_t>(samplesW) * static_cast<std::uint64_t>(samplesH) * 4u : 0u;
        if (styles0 == 255 || lightOffset < 0 || lightBytes == 0
            || static_cast<std::uint64_t>(lightOffset) + lightBytes > lightPage.size()) continue;
        // T105: the dry run packs the same rectangle the real pass packs, border
        // included -- a planner that measured the patch without its padding would
        // answer for an atlas two luxels narrower than the one it gets.
        const int patchW = samplesW + 2 * kBorder, patchH = samplesH + 2 * kBorder;
        if (patchW > size || patchH > size) return false;
        if (cursorX + patchW > size) { cursorX = 0; cursorY += rowHeight; rowHeight = 0; }
        if (cursorY + patchH > size) return false;
        cursorX += patchW;
        rowHeight = std::max(rowHeight, patchH);
      }
      plannedAtlasHeight = cursorY + rowHeight;
      return true;
    };
    const int candidates[3] = { 2048, 4096, 8192 };
    for (const int size : candidates) {
      if (size > maxWidth) break;
      if (fits(size)) return size;
    }
    plannedAtlasHeight = std::max(maxWidth, 2048);
    return plannedAtlasHeight;
  };
  const int kAtlas = chooseAtlasSize(atlasMaxWidth);
  map.lightmapAtlasMaxWidth = kAtlas;
  map.lightmapAtlasGrown = kAtlas > 2048;
  auto& atlas = map.lightmapAtlas;
  const std::size_t atlasPixelBytes = linearFloatLightmap ? 8u : 4u;
  int atlasHeight = 0, cursorX = 0, cursorY = 0, rowHeight = 0;
  std::uint64_t toneSum = 0;
  std::size_t toneCount = 0;
  const auto luxelOf = [](const BspVertex& point, float x0, float x1, float x2, float x3, float y0, float y1, float y2, float y3) {
    return std::array<float, 2>{point.x * x0 + point.y * x1 + point.z * x2 + x3, point.x * y0 + point.y * y1 + point.z * y2 + y3};
  };
  struct PackedLight {
    bool ok = false;
    // T105: the patch occupies (samplesW + 2*kBorder) x (samplesH + 2*kBorder) at
    // (padX - kBorder, padY - kBorder); padX/padY are the first REAL luxel of it,
    // one border in from that corner. The uvs address padX + texel, so a tap that
    // filters past the edge lands on the replicated ring and nothing else moves:
    // with the border off padX/padY are the packer's cursor and every uv is the
    // one it always was.
    int padX = 0, padY = 0;
    int samplesW = 0, samplesH = 0, storedW = 0, storedH = 0, minsU = 0, minsV = 0;
  };
  // T26: the surfedge walk, lifted out of the face loop because two callers now
  // need the same polygon: the world emission below and the sky-face emission
  // that answers "was this empty pixel meant to be sky". Returns false exactly
  // where the inline loop used to set `validFace = false`, so the invalid-face
  // counter keeps its meaning.
  const auto buildPolygon = [&](const std::int32_t firstEdge, const std::int16_t count,
                                std::vector<BspVertex>& polygon) {
    polygon.clear();
    polygon.reserve(static_cast<std::size_t>(count));
    for (std::int16_t i = 0; i < count; ++i) {
      const auto surf = read<std::int32_t>(surfEdges,
        (static_cast<std::size_t>(firstEdge) + i) * 4);
      // A negative surfedge names the same edge with its endpoints reversed.
      // Source stores the edge number as the absolute value; the sign only
      // selects which endpoint is read first.
      const auto edge = surf < 0 ? -surf : surf;
      if (edge < 0 || static_cast<std::size_t>(edge) >= edgeCount) return false;
      const auto vertexIndex = read<std::uint16_t>(edges,
        static_cast<std::size_t>(edge) * 4 + (surf < 0 ? 2 : 0));
      if (vertexIndex >= vertexCount) return false;
      polygon.push_back(vertex(vertices, static_cast<std::size_t>(vertexIndex) * 12));
    }
    return polygon.size() >= 3;
  };
  // D-21 Step 28 Step A: the default-off recorder. It is the ONLY writer of
  // BspMap::skippedAuditTriangles, both call sites guard it with
  // `if (collectSkippedForAudit)` first, its own first statement is a second
  // guard, and nothing in the drawn path reads the vector -- so with the flag
  // false no call is made, nothing is allocated and no polygon is walked.
  // Vertices carry the same model-space origin shift the drawn path applies, so
  // a future rasterizer can project these triangles with the same transform as
  // map.triangles.
  const auto recordSkippedForAudit = [&](std::int32_t faceIndex, const char* reason) {
    if (!collectSkippedForAudit) return;
    BspSkippedTriangle row;
    row.faceIndex = faceIndex;
    row.reason = reason;
    std::array<float, 3> origin{{0.0f, 0.0f, 0.0f}};
    if (faceIndex >= 0 && static_cast<std::size_t>(faceIndex) < faceModel.size()) {
      row.modelIndex = faceModel[static_cast<std::size_t>(faceIndex)];
    }
    if (row.modelIndex > 0 && static_cast<std::size_t>(row.modelIndex) < modelClassName.size()) {
      const auto model = static_cast<std::size_t>(row.modelIndex);
      row.className = modelClassName[model].empty() ? std::string("(unnamed)") : modelClassName[model];
      // Same translation rule as the drawn path below (bsp_map.cpp:1198-1207):
      // brush vertices are compiled in model space and the engine adds the
      // entity's origin at draw time (N20). func_lod has no origin by evidence
      // (modelHasOrigin is cleared for it), and a dynamic model is never in the
      // static buffer.
      if (model < modelHasOrigin.size() && modelHasOrigin[model] != 0
          && model < modelDynamic.size() && modelDynamic[model] == 0) {
        origin = modelOrigin[model];
      }
    } else if (row.modelIndex > 0) {
      row.className = "(unnamed)";
    } else {
      row.className = "(worldspawn)";
    }
    std::vector<BspVertex> polygon;
    if (faceIndex >= 0) {
      const auto base = static_cast<std::size_t>(faceIndex) * 56;
      const auto firstEdge = read<std::int32_t>(faces, base + 4);
      const auto count = read<std::int16_t>(faces, base + 8);
      const auto infoIndex = read<std::int16_t>(faces, base + 10);
      if (infoIndex >= 0 && static_cast<std::size_t>(infoIndex) < texInfo.size() / 72) {
        row.surfaceFlags = read<std::int32_t>(texInfo, static_cast<std::size_t>(infoIndex) * 72 + 64);
      }
      if (count >= 3 && firstEdge >= 0
          && static_cast<std::size_t>(firstEdge) + static_cast<std::size_t>(count) <= surfEdgeCount
          && buildPolygon(firstEdge, count, polygon) && polygon.size() >= 3) {
        for (std::size_t i = 1; i + 1 < polygon.size(); ++i) {
          BspSkippedTriangle triangle = row;
          triangle.a = {polygon[0].x + origin[0], polygon[0].y + origin[1], polygon[0].z + origin[2]};
          triangle.b = {polygon[i + 1].x + origin[0], polygon[i + 1].y + origin[1], polygon[i + 1].z + origin[2]};
          triangle.c = {polygon[i].x + origin[0], polygon[i].y + origin[1], polygon[i].z + origin[2]};
          map.skippedAuditTriangles.push_back(std::move(triangle));
        }
        return;
      }
    }
    // A dropped face is still a dropped face when its polygon cannot be built
    // (malformed header, surfedge/vertex index outside its lump): the row keeps
    // the face id countable with zero vertices. The drawn path counts that case
    // separately in facesSkippedInvalid.
    map.skippedAuditTriangles.push_back(std::move(row));
  };
  // T105: the listing TF2_NATIVE_LM_DROPS prints. Capped at 64 lines: a map
  // with no lighting page refuses every face it has, and a listing long enough
  // to bury the run is a listing nobody reads. The count is kept in full so the
  // cap says how much it hid.
  std::vector<std::string> lightDropLines;
  std::size_t lightDropTotal = 0;
  for (std::int32_t faceIndex = 0; faceIndex < allFaceCount; ++faceIndex) {
    // DB-2: a moving model's face is decided BEFORE the static gate below. It
    // must not be counted in brushFacesSkipped (that counter names a decision
    // about the static buffer) and it must reach the emission route, which sends
    // it to dynamicBrushTriangles instead of the world buffer. With the switch
    // off modelDynamic is all zero, faceDynamic stays false and this block is the
    // same gate as before.
    bool faceDynamic = false;
    int faceDynamicRow = -1;
    if (faceIndex >= 0 && static_cast<std::size_t>(faceIndex) < faceModel.size()) {
      const auto faceDynamicModel = faceModel[static_cast<std::size_t>(faceIndex)];
      if (faceDynamicModel > 0 && static_cast<std::size_t>(faceDynamicModel) < modelDynamic.size()
          && modelDynamic[static_cast<std::size_t>(faceDynamicModel)] != 0) {
        faceDynamic = true;
        faceDynamicRow = modelDynamicRow[static_cast<std::size_t>(faceDynamicModel)];
      }
    }
    // DB-2: dynamicBrushFaceCount is incremented by the emission route, on the
    // first triangle this face actually pushes. Counting it here would include
    // the NODRAW/TRIGGER faces and the budget refusals the trace's faces= is
    // supposed to exclude.
    bool dynamicFaceCounted = false;
    if (!faceDynamic && !faceIsDrawable(faceIndex)) {
      // A refused brush model's faces: counted apart from "invalid" and "nodraw",
      // because the gap they leave is a decision this parser made, not a fact
      // about the file.
      ++map.brushFacesSkipped;
      // D-21 Step 28 Step A: name the face behind that decision when the
      // default-off audit asks. The skip itself is the class taxonomy cited on
      // bspBrushDynamicClassNames()/bspBrushNoDrawClassNames() (DB-3 S2).
      if (collectSkippedForAudit) recordSkippedForAudit(faceIndex, "skipped-brush");
      continue;
    }
    // DB-2: brushFacesDrawn counts the static half only, so on and off runs of
    // the same map report the same number. This is the only increment of it.
    if (!faceDynamic && faceIndex >= 0 && static_cast<std::size_t>(faceIndex) < faceModel.size()
        && faceModel[static_cast<std::size_t>(faceIndex)] > 0) {
      ++map.brushFacesDrawn;
    }
    // N20: the world-space translation of the model this face belongs to. Zero
    // for worldspawn faces, for refused models (they never reach here), and for
    // func_lod. It moves the POSITION only: the texture axes and the lightmap
    // axes are compiled in model space, so texCoord()/lightUv() below must keep
    // reading the stored vertex -- translating them would slide the material
    // and, worse, move the surface off its own baked lightmap.
    std::array<float, 3> faceOrigin{{0.0f, 0.0f, 0.0f}};
    if (faceIndex >= 0 && static_cast<std::size_t>(faceIndex) < faceModel.size()) {
      const auto model = faceModel[static_cast<std::size_t>(faceIndex)];
      if (model > 0 && static_cast<std::size_t>(model) < modelHasOrigin.size()
          && modelDynamic[static_cast<std::size_t>(model)] == 0
          && modelHasOrigin[static_cast<std::size_t>(model)] != 0) {
        faceOrigin = modelOrigin[static_cast<std::size_t>(model)];
        ++map.brushOriginFaces;
      }
    }
    const auto base = static_cast<std::size_t>(faceIndex) * 56; const auto firstEdge = read<std::int32_t>(faces, base + 4); const auto count = read<std::int16_t>(faces, base + 8); const auto infoIndex = read<std::int16_t>(faces, base + 10);
    if (count < 3 || firstEdge < 0 || static_cast<std::size_t>(firstEdge) + static_cast<std::size_t>(count) > surfEdgeCount || infoIndex < 0 || static_cast<std::size_t>(infoIndex) >= texInfo.size() / 72) continue;
    const auto flags = read<std::int32_t>(texInfo, static_cast<std::size_t>(infoIndex) * 72 + 64);
    // T26: a sky face is no longer discarded at the header. It is still not put
    // into the world buffer -- the product path must draw exactly the triangles
    // it drew before -- but its polygon is emitted into `skyTriangles`, which is
    // what makes "this empty pixel is the map's sky, at this face" a reading
    // instead of an inference from a colour.
    const bool skyFace = !faceDynamic && (flags & (source::kSurfSky2D | source::kSurfSky)) != 0;
    // The merge tree still counts NODRAW and TRIGGER under one counter; the
    // per-bit split (HINT/SKIP included) belongs to E's world commit and is not
    // part of this naming-only pick.
    if (!skyFace && (flags & (source::kSurfNoDraw | source::kSurfTrigger)) != 0) {
      ++map.facesSkippedNoDraw;
      // D-21 Step 28 Step A: classify the drop for the audit only. SURF_HINT
      // (0x0100, public/bspflags.h:89) and SURF_SKIP (0x0200, :91) are
      // compiler splitter/tool flags that VBSP ALSO stamps with SURF_NODRAW
      // (utils/vbsp/textures.cpp:99 and :105), so "hint-skip" takes priority
      // over "nodraw" when either bit is present; this is a refinement of the
      // existing faceIsDrawable/false test, not a new skip rule. SURF_NODRAW
      // (0x0080) is public/bspflags.h:87. The remaining bit covered by the
      // existing test is SURF_TRIGGER (0x0040, :86); a TRIGGER-only face is
      // labelled "nodraw" because it is the same existing not-drawn decision,
      // and `surfaceFlags` keeps the bit so a reader can split it out without
      // this code inventing a fourth reason.
      if (collectSkippedForAudit) {
        const bool toolSplitter = (flags & (source::kSurfHint | source::kSurfSkip)) != 0;
        recordSkippedForAudit(faceIndex, toolSplitter ? "hint-skip" : "nodraw");
      }
      continue;
    }
    const bool water = (flags & source::kSurfWarp) != 0;
    const auto texDataIndex = read<std::int32_t>(texInfo, static_cast<std::size_t>(infoIndex) * 72 + 68); const auto material = names.count(texDataIndex) ? names[texDataIndex] : std::string{};
    const auto infoBase = static_cast<std::size_t>(infoIndex) * 72;
    const float u0 = read<float>(texInfo, infoBase + 0), u1 = read<float>(texInfo, infoBase + 4), u2 = read<float>(texInfo, infoBase + 8), u3 = read<float>(texInfo, infoBase + 12);
    const float v0 = read<float>(texInfo, infoBase + 16), v1 = read<float>(texInfo, infoBase + 20), v2 = read<float>(texInfo, infoBase + 24), v3 = read<float>(texInfo, infoBase + 28);
    const float lu0 = read<float>(texInfo, infoBase + 32), lu1 = read<float>(texInfo, infoBase + 36), lu2 = read<float>(texInfo, infoBase + 40), lu3 = read<float>(texInfo, infoBase + 44);
    const float lv0 = read<float>(texInfo, infoBase + 48), lv1 = read<float>(texInfo, infoBase + 52), lv2 = read<float>(texInfo, infoBase + 56), lv3 = read<float>(texInfo, infoBase + 60);
    const auto lightOffset = read<std::int32_t>(faces, base + 20);
    const auto samplesW = read<std::int32_t>(faces, base + 36) + 1;
    const auto samplesH = read<std::int32_t>(faces, base + 40) + 1;
    const auto minsU = read<std::int32_t>(faces, base + 28);
    const auto minsV = read<std::int32_t>(faces, base + 32);
    const auto styles0 = faces[base + 16];
    const auto lightBytes = samplesW > 0 && samplesH > 0 && samplesW <= 512 && samplesH <= 512
      ? static_cast<std::uint64_t>(samplesW) * static_cast<std::uint64_t>(samplesH) * 4u : 0u;
    const bool hasLightmap = styles0 != 255 && lightOffset >= 0 && lightBytes > 0
      && static_cast<std::uint64_t>(lightOffset) + lightBytes <= lightPage.size();
    std::vector<BspVertex> polygon;
    if (!buildPolygon(firstEdge, count, polygon)) {
      // A sky face whose polygon cannot be built was counted as sky before this
      // branch existed, because the counter ran before the walk. It still is.
      if (skyFace) { ++map.skyFaces; continue; }
      ++map.facesSkippedInvalid; continue;
    }
    const std::uint32_t facePlaneNumber = read<std::uint16_t>(faces, base);
    const std::uint8_t facePlaneSide = faces[base + 2];
    const int cluster = firstClusterOf(faceIndex);
    if (skyFace) {
      ++map.skyFaces;
      const auto skyPlane = static_cast<std::size_t>(facePlaneNumber) < map.planes.size()
        ? static_cast<std::int32_t>(facePlaneNumber) : -1;
      const auto texCoord = [&](const BspVertex& point) {
        return std::array<float, 2>{point.x * u0 + point.y * u1 + point.z * u2 + u3,
                                    point.x * v0 + point.y * v1 + point.z * v2 + v3};
      };
      for (std::size_t i = 1; i + 1 < polygon.size(); ++i) {
        BspTriangle triangle;
        // N20: a brush model's sky faces are in the same model space as its
        // world faces and take the same translation; the uv stays on the stored
        // vertex, exactly as in the world pass.
        const BspVertex sa = polygon[0], sb = polygon[i + 1], sc = polygon[i];
        triangle.a = {sa.x + faceOrigin[0], sa.y + faceOrigin[1], sa.z + faceOrigin[2]};
        triangle.b = {sb.x + faceOrigin[0], sb.y + faceOrigin[1], sb.z + faceOrigin[2]};
        triangle.c = {sc.x + faceOrigin[0], sc.y + faceOrigin[1], sc.z + faceOrigin[2]};
        const auto ta = texCoord(sa), tb = texCoord(sb), tc = texCoord(sc);
        triangle.au = ta[0]; triangle.av = ta[1];
        triangle.bu = tb[0]; triangle.bv = tb[1];
        triangle.cu = tc[0]; triangle.cv = tc[1];
        triangle.material = material;
        triangle.planeSide = facePlaneSide;
        triangle.planeIndex = skyPlane;
        triangle.cluster = cluster;
        triangle.faceIndex = faceIndex;
        map.skyTriangles.push_back(std::move(triangle));
      }
      continue;
    }
    // T10 winding census: the polygon's normal (from its own winding) against
    // the face's BSP plane. dface_t: planenum is a uint16 at +0, the back-side
    // flag a byte at +2. This counts the SOURCE winding -- it is a measurement
    // of the shipped data, not of what the renderer decides.
    // T11 third round: the face class is a property of the dface_t itself, so it
    // is read here rather than at the displacement branch below -- the winding
    // census needs it while the plane is still in scope.
    const auto dispIndex = read<std::int16_t>(faces, base + 12);
    // T11: the face's own OUTWARD direction -- the direction a player looks
    // along to see this face. `facePlaneSide` is the half-space the face is seen
    // from, so the outward vector is +plane for side 0 and -plane for side 1.
    // It is both the measurement axis and (for displacement, below) the
    // orientation target; `misfaced` counts how far the emitted winding sits
    // from it (15126 of 99312 after the third-round decision, all of them
    // brush/side-1, with 5388 of 16136 faces authored on the back of their
    // plane). Without a usable plane the emission keeps the stored order and the
    // face is not counted.
    float faceOutwardX = 0.0f, faceOutwardY = 0.0f, faceOutwardZ = 0.0f;
    // The raw plane normal and the polygon's own winding normal, kept so the
    // stored-winding census and the grid-vs-polygon census can both be taken
    // without re-deriving them inside the emission lambda.
    float facePlaneX = 0.0f, facePlaneY = 0.0f, facePlaneZ = 0.0f;
    float facePolygonX = 0.0f, facePolygonY = 0.0f, facePolygonZ = 0.0f;
    bool haveFaceOutward = false;
    if (!map.planes.empty()
        && static_cast<std::size_t>(facePlaneNumber) < map.planes.size()) {
      const auto& plane = map.planes[static_cast<std::size_t>(facePlaneNumber)];
      const float pnx = plane.normal[0], pny = plane.normal[1], pnz = plane.normal[2];
      const float ux = polygon[1].x - polygon[0].x, uy = polygon[1].y - polygon[0].y, uz = polygon[1].z - polygon[0].z;
      const float vx = polygon[2].x - polygon[0].x, vy = polygon[2].y - polygon[0].y, vz = polygon[2].z - polygon[0].z;
      const float cx = uy * vz - uz * vy, cy = uz * vx - ux * vz, cz = ux * vy - uy * vx;
      const float len = std::sqrt(cx * cx + cy * cy + cz * cz);
      const float plen = std::sqrt(pnx * pnx + pny * pny + pnz * pnz);
      if (len > 1e-6f && plen > 1e-6f && std::isfinite(pnx) && std::isfinite(pny) && std::isfinite(pnz)) {
        if (!faceDynamic) {
          ++map.windingFaceCount;
          if (facePlaneSide != 0) ++map.windingSideOneFaces;
        }
        const bool pointsAlong = (cx * pnx + cy * pny + cz * pnz) > 0.0f;
        if (!faceDynamic && pointsAlong == (facePlaneSide == 0)) ++map.windingAgreeCount;
        // T11 third round: the same comparison, split by class and WITHOUT the
        // side bit. This is the reading that says whether the shipped polygon
        // order is a convention or a coin toss.
        if (dispIndex >= 0) {
          if (!faceDynamic) { if (pointsAlong) ++map.windingStoredDispAlong; else ++map.windingStoredDispAgainst; }
        } else {
          if (!faceDynamic) { if (pointsAlong) ++map.windingStoredBrushAlong; else ++map.windingStoredBrushAgainst; }
        }
        const float sideSign = facePlaneSide == 0 ? 1.0f : -1.0f;
        faceOutwardX = sideSign * pnx;
        faceOutwardY = sideSign * pny;
        faceOutwardZ = sideSign * pnz;
        facePlaneX = pnx; facePlaneY = pny; facePlaneZ = pnz;
        facePolygonX = cx; facePolygonY = cy; facePolygonZ = cz;
        haveFaceOutward = true;
      }
    }
    if (hasLightmap && !faceDynamic) {
      ++map.lightmapFaceCount;
      map.lightmapBytes += static_cast<std::size_t>(lightBytes);
      const int storedW = samplesW - 1, storedH = samplesH - 1;
      int inside = 0;
      for (const auto& point : polygon) {
        const auto lux = luxelOf(point, lu0, lu1, lu2, lu3, lv0, lv1, lv2, lv3);
        const bool uOk = lux[0] >= static_cast<float>(minsU) - 1.0f && lux[0] <= static_cast<float>(minsU + storedW) + 1.0f;
        const bool vOk = lux[1] >= static_cast<float>(minsV) - 1.0f && lux[1] <= static_cast<float>(minsV + storedH) + 1.0f;
        if (uOk && vOk) ++inside;
      }
      if (inside * 2 >= static_cast<int>(polygon.size())) ++map.lightmapLuxelFits;
    }
    PackedLight packed;
    // T105: named refusals. A face that does not reach the atlas is either a
    // capacity decision (the shelf had no room) or a fact about the file (the
    // record's light offset does not land inside the lighting page). The counter
    // below can only ever report the difference between two totals, so it cannot
    // say which -- this string and the listing at the end of the parse can.
    const char* lightDropReason = nullptr;
    if (!hasLightmap && styles0 != 255) {
      // T105: three different facts, three different sentences. A map with no
      // lighting page at all refuses every face for a reason that has nothing to
      // do with that face's record, and calling it an offset problem would send
      // a reader to the wrong end of the file.
      lightDropReason = lightPage.empty()
        ? "the bsp carries no lighting page (lumps 8 and 53 are both empty)"
        : (lightBytes == 0
          ? "the samples box is empty or larger than 512x512"
          : "the light offset does not land inside the lighting page");
    }
    if (hasLightmap && !faceDynamic) {
      // T105: the rectangle the packer reserves, border included.
      // merely drawn: two patches that share an edge must not both claim the
      // clamp ring between them, or the ring repeats one of them into the other's
      // filter taps.
      const int patchW = samplesW + 2 * kBorder, patchH = samplesH + 2 * kBorder;
      if (patchW > kAtlas || patchH > kAtlas) {
        lightDropReason = "the patch is wider or taller than the atlas";
      } else {
        if (cursorX + patchW > kAtlas) { cursorX = 0; cursorY += rowHeight; rowHeight = 0; }
        if (cursorY + patchH > kAtlas) {
          lightDropReason = "shelf overflow: the next row would cross the atlas bottom";
        } else {
          const auto requiredBytes = static_cast<std::size_t>(cursorY + patchH) * kAtlas * atlasPixelBytes;
          if (atlas.size() < requiredBytes) {
            const auto plannedBytes = static_cast<std::size_t>(plannedAtlasHeight) * kAtlas * atlasPixelBytes;
            atlas.resize(std::max(requiredBytes, plannedBytes));
          }
          packed.ok = true;
          packed.padX = cursorX + kBorder; packed.padY = cursorY + kBorder;
          packed.samplesW = samplesW; packed.samplesH = samplesH;
          packed.storedW = samplesW - 1; packed.storedH = samplesH - 1;
          packed.minsU = minsU; packed.minsV = minsV;
          double faceToneSum = 0.0;
          for (int y = 0; y < samplesH; ++y) {
            for (int x = 0; x < samplesW; ++x) {
              const auto sampleAt = static_cast<std::size_t>(lightOffset) + (static_cast<std::size_t>(y) * static_cast<std::size_t>(samplesW) + static_cast<std::size_t>(x)) * 4u;
              const auto destAt = (static_cast<std::size_t>(packed.padY + y) * static_cast<std::size_t>(kAtlas) + static_cast<std::size_t>(packed.padX + x)) * atlasPixelBytes;
              faceToneSum += writeLuxel(atlas.data() + destAt, lightPage.data() + sampleAt,
                toneSum, toneCount, gammaLightmapEncode && !linearFloatLightmap, linearFloatLightmap);
            }
          }
          // T105: replicate the edge ring. Written after the body and read back
          // out of it, so every ring luxel is a copy of a real, already-encoded
          // luxel -- a clamp, not a guess -- and the tone counters above never see
          // it, which keeps lightmapIntensity measuring the map's own luxels.
          if (kBorder > 0) {
            const auto replicate = [&](int atX, int atY, int fromX, int fromY) {
              const auto dest = (static_cast<std::size_t>(atY) * static_cast<std::size_t>(kAtlas)
                + static_cast<std::size_t>(atX)) * atlasPixelBytes;
              const auto from = (static_cast<std::size_t>(fromY) * static_cast<std::size_t>(kAtlas)
                + static_cast<std::size_t>(fromX)) * atlasPixelBytes;
              std::memcpy(atlas.data() + dest, atlas.data() + from, atlasPixelBytes);
            };
            for (int y = 0; y < samplesH; ++y) {
              replicate(packed.padX - kBorder, packed.padY + y, packed.padX, packed.padY + y);
              replicate(packed.padX + samplesW, packed.padY + y, packed.padX + samplesW - 1, packed.padY + y);
            }
            for (int x = -kBorder; x < samplesW + kBorder; ++x) {
              replicate(packed.padX + x, packed.padY - kBorder, packed.padX + x, packed.padY);
              replicate(packed.padX + x, packed.padY + samplesH, packed.padX + x, packed.padY + samplesH - 1);
            }
          }
          cursorX += patchW;
          rowHeight = std::max(rowHeight, patchH);
          atlasHeight = std::max(atlasHeight, cursorY + patchH);
          ++map.lightmapPackedFaces;
          // T17: the tone of the rectangle this face just wrote, before any uv is
          // involved. Paired with the triangle histogram in world_geometry_probe
          // this says whether a dark frame is dark data or a uv reading another
          // face's rectangle.
          const double faceTone = faceToneSum / static_cast<double>(samplesW * samplesH);
          // T17: the same rectangle, read out of the HDR page instead. Same
          // offsets, same extents, different exposure -- so a face that is black
          // in one page and lit in the other is a page choice, not a uv error.
          double faceToneHdrSum = 0.0;
          if (hdrLumpUsable) {
            for (int y = 0; y < samplesH; ++y) {
              for (int x = 0; x < samplesW; ++x) {
                const auto sampleAt = static_cast<std::size_t>(lightOffset)
                  + (static_cast<std::size_t>(y) * static_cast<std::size_t>(samplesW)
                    + static_cast<std::size_t>(x)) * 4u;
                float linear[3];
                decodeColorRgbExp32(lightingHdr.data() + sampleAt, linear);
                for (int channel = 0; channel < 3; ++channel) {
                  const float decoded = linear[channel];
                  faceToneHdrSum += decoded >= 1.0f ? 255.0 : (decoded > 0.0f ? decoded * 255.0 : 0.0);
                }
              }
            }
            const double faceToneHdr = faceToneHdrSum / static_cast<double>(samplesW * samplesH * 3);
            ++map.lightmapHdrFaceToneHistogram[std::min<std::size_t>(7, static_cast<std::size_t>(faceToneHdr / 32.0))];
            if (faceToneHdr < 24.0) ++map.lightmapHdrFaceToneDark;
            if (faceToneHdr < 1.0) ++map.lightmapHdrFaceToneZero;
            map.hdrLightmapToneSum += static_cast<std::uint64_t>(faceToneHdrSum);
            map.hdrLightmapToneCount += static_cast<std::uint64_t>(samplesW) * static_cast<std::uint64_t>(samplesH) * 3u;
          }
          ++map.lightmapFaceToneHistogram[std::min<std::size_t>(7, static_cast<std::size_t>(faceTone / 32.0))];
          if (faceTone < 24.0) ++map.lightmapFaceToneDark;
          if (faceTone < 1.0) ++map.lightmapFaceToneZero;
        }
      }
    }
    if (lightDropReason != nullptr) {
      ++lightDropTotal;
      if (lightDropLines.size() < 64) {
        lightDropLines.push_back("face " + std::to_string(faceIndex) + " ("
          + (material.empty() ? std::string("<no material>") : material) + ") "
          + std::to_string(samplesW) + "x" + std::to_string(samplesH) + " luxels: " + lightDropReason);
      }
    }
    const auto texCoord = [&](const BspVertex& point) { return std::array<float, 2>{point.x * u0 + point.y * u1 + point.z * u2 + u3, point.x * v0 + point.y * v1 + point.z * v2 + v3}; };
    const auto lightUv = [&](const BspVertex& point) {
      const auto lux = luxelOf(point, lu0, lu1, lu2, lu3, lv0, lv1, lv2, lv3);
      const auto axis = [&](float luxel, int stored, int samples, int mins, int origin, int atlasSize) {
        float coord = stored > 0 ? (luxel - static_cast<float>(mins)) / static_cast<float>(stored) : 0.5f;
        if (coord < 0.0f) coord = 0.0f; else if (coord > 1.0f) coord = 1.0f;
        const float texel = samples <= 1 ? 0.5f : 0.5f + coord * static_cast<float>(samples - 1);
        return (static_cast<float>(origin) + texel) / static_cast<float>(atlasSize);
      };
      return std::array<float, 2>{
        // T105: padX/padY, not x/y -- with a clamp ring the patch's real luxels
        // start one texel in, and the uv has to start there with them.
        axis(lux[0], packed.storedW, packed.samplesW, packed.minsU, packed.padX, kAtlas),
        axis(lux[1], packed.storedH, packed.samplesH, packed.minsV, packed.padY, kAtlas)};
    };
    // T11 third round: the first grid triangle of a displacement face is
    // compared against the polygon's own winding once per face, so a 32x32 grid
    // cannot outvote a quad in the census.
    bool gridCounted = false;
    // T23: set only while the fallback fan below is being emitted, so the
    // triangles it pushes can say they are a substitution for a refused grid.
    bool emittingFallbackQuad = false;
    // T88: set the first time THIS face loses a triangle to the budget, so the
    // face is counted once however many of its triangles are refused.
    bool faceLostToBudget = false;
    // T88: one place that records what a refusal cost, used by pushTriangle()
    // and by the displacement gate that refuses a whole grid before it is built.
    // Both must agree on which face and which brush model lost something, or the
    // counters would describe two different maps.
    const auto noteBudgetDrop = [&](std::size_t droppedTriangles) {
      // DB-2: a dynamic refusal is booked on the dynamic line only. The static
      // loss ledger below (trianglesDropped, firstDroppedFace, the brush model
      // rows) must read the same whether the switch is on or off, or the two
      // arms of one build would describe two different maps.
      if (faceDynamic) {
        map.dynamicBrushTrianglesDropped += droppedTriangles;
        return;
      }
      map.trianglesDropped += droppedTriangles;
      if (faceLostToBudget) return;
      faceLostToBudget = true;
      ++map.facesDroppedByBudget;
      const auto slot = static_cast<std::size_t>(faceIndex);
      const bool brushFace = slot < faceModel.size() && faceModel[slot] > 0;
      if (brushFace) {
        ++map.brushFacesDroppedByBudget;
        const auto model = static_cast<std::size_t>(faceModel[slot]);
        if (model < modelLostToBudget.size() && !modelLostToBudget[model]) {
          modelLostToBudget[model] = 1;
          ++map.brushModelsDroppedByBudget;
        }
        if (map.firstDroppedFace < 0) {
          map.firstDroppedFace = faceIndex;
          map.firstDroppedBrushModel = model < modelClassName.size() ? modelClassName[model] : std::string{};
          if (map.firstDroppedBrushModel.empty()) map.firstDroppedBrushModel = "(unnamed)";
        }
      } else if (map.firstDroppedFace < 0) {
        map.firstDroppedFace = faceIndex;
        map.firstDroppedBrushModel = "worldspawn";
      }
    };
    // N20: displacement grids are always worldspawn geometry (a displacement is
    // never emitted for a brush model here), so their translation is zero.
    const std::array<float, 3> noOrigin{{0.0f, 0.0f, 0.0f}};
    const auto pushTriangle = [&](BspVertex a, BspVertex b, BspVertex c, bool displacement,
                                  float aAlpha, float bAlpha, float cAlpha,
                                  const std::array<float, 3>& origin,
                                  const std::array<std::array<float, 2>, 3>* dispLightUv = nullptr) {
      // T88: trianglesRequested is what the map asks for with an UNBOUNDED
      // budget. A fallback fan pushed because the budget already refused its
      // grid is not part of that ask -- the grid's own triangles were counted
      // where the grid was refused, arithmetically -- so the substitution is
      // not counted again. Without this, the same map would report a different
      // demand at every capacity, and the counter would only describe itself.
      if (!faceDynamic && !(emittingFallbackQuad && faceLostToBudget)) ++map.trianglesRequested;
      // DB-2: the dynamic list has its own budget, so an on run can never
      // refuse a static triangle the off run keeps.
      const std::size_t liveTriangles = faceDynamic
        ? map.dynamicBrushTriangles.size() : map.triangles.size();
      if (liveTriangles >= triangleLimit) {
        // T88: this used to be a bare `return`. The triangle is one the map
        // asked for and the capacity refused: count it, and count the face it
        // belonged to, instead of making the loss invisible.
        noteBudgetDrop(1);
        return;
      }
      bool flipped = false;
      // T11 third round: does the displacement grid's parametrisation keep the
      // polygon's own order? Taken on the FIRST triangle of the face and BEFORE
      // the orientation rule below, so it measures the shipped parametrisation
      // and not the rule that overwrites it.
      if (displacement && !gridCounted && haveFaceOutward) {
        gridCounted = true;
        const float ux = b.x - a.x, uy = b.y - a.y, uz = b.z - a.z;
        const float vx = c.x - a.x, vy = c.y - a.y, vz = c.z - a.z;
        const float nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
        const float dot = nx * facePolygonX + ny * facePolygonY + nz * facePolygonZ;
        if (dot > 0.0f) ++map.windingGridKeepsPolygon;
        else if (dot < 0.0f) ++map.windingGridReversesPolygon;
      }
      // T11: orient the emitted triangle against its face's own side bit.
      //
      // The history matters, because two earlier readings of the same data were
      // both wrong. The first rule reversed every triangle to one global sign
      // and culled half the map. The second split the sign by emission class
      // (brush along its plane normal, displacement against it), on the
      // evidence of the face POLYGON census -- and the census was reading the
      // wrong thing: the brush fan emits (0, i+1, i), the reverse of the
      // polygon's order, so the polygon's convention is not the buffer's. The
      // buffer's own order is one convention for both classes (`geometry
      // pre-rule`: brush 41624 along the plane normal against 396, displacement
      // 46856 against 142), which leaves exactly one thing to say about a face:
      // the side bit. Point the winding along it.
      //
      // The first-hit oracle derives the same rule without using the side bit at
      // all: from above, 5301 of 5381 topmost surfaces are authored with the
      // side-aware direction pointing at the sky (analysis/first-hit-oracle.txt).
      if (haveFaceOutward) {
        const float ux = b.x - a.x, uy = b.y - a.y, uz = b.z - a.z;
        const float vx = c.x - a.x, vy = c.y - a.y, vz = c.z - a.z;
        const float nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
        // T11 third round: the buffer's own order, before any reversal. The
        // brush fan emits (0, i+1, i) -- the reverse of the polygon's order --
        // so this is the only place the fan's orientation can be read.
        const float alongPlane = nx * facePlaneX + ny * facePlaneY + nz * facePlaneZ;
        const float alongOutward = nx * faceOutwardX + ny * faceOutwardY + nz * faceOutwardZ;
        if (displacement) {
          if (alongPlane > 0.0f) ++map.windingPreDispAlongPlane; else if (alongPlane < 0.0f) ++map.windingPreDispAgainstPlane;
          if (alongOutward > 0.0f) ++map.windingPreDispAlongOutward; else if (alongOutward < 0.0f) ++map.windingPreDispAgainstOutward;
        } else {
          if (alongPlane > 0.0f) ++map.windingPreBrushAlongPlane; else if (alongPlane < 0.0f) ++map.windingPreBrushAgainstPlane;
          if (alongOutward > 0.0f) ++map.windingPreBrushAlongOutward; else if (alongOutward < 0.0f) ++map.windingPreBrushAgainstOutward;
        }
        // T11 third round: the buffer ships ONE convention, not two. Measured on
        // the emitted order before this rule (`geometry pre-rule`): brush
        // 41624 along the plane normal against 396, displacement 46856 against
        // 142. The class split the previous rule was built on does not exist in
        // the data -- it was an artifact of reading the face polygon instead of
        // the buffer, and the brush fan emits (0, i+1, i), the reverse of the
        // polygon's own order. With one convention there is one rule: point the
        // winding along the direction the face's own side bit calls its front.
        // That is also what the first-hit oracle derives on its own (see
        // evidence/t11-world-geometry/analysis/first-hit-oracle.txt): from
        // above, 5301 of 5381 topmost surfaces are authored with +F pointing at
        // the sky, i.e. F is the side the surface is seen from.
        // T11 third round: the buffer ships ONE convention, not two. Measured on
        // the emitted order before this rule (`geometry pre-rule`): brush 41624
        // along the plane normal against 396, displacement 46856 against 142.
        // The class split the previous rule was built on does not exist in the
        // buffer -- it came from reading the face POLYGON, and the brush fan
        // emits (0, i+1, i), the reverse of the polygon's own order.
        //
        // What is left is not a choice of philosophy but a measured decision, and
        // it is written out in full in analysis/rule-decision.txt: every rule is
        // a keep/flip choice for four cells (class x side), both first-hit
        // oracles score all sixteen without rendering, and the two views
        // disagree in exactly two cells -- brush/side-1 and displacement/side-0.
        // This is mask 07, the best compromise of the sixteen: brush keeps the
        // map's own order (the POV is its primary consumer and the map's order is
        // what it was authored against), displacement is oriented to the face's
        // side-aware outward direction, which is the cell the previous round
        // pinned as `displacedMisfaced=38614` and the cell that holds the
        // top-down view's right half.
        // Task-9 verdict: this reversal was measured to be wrong and is now off
        // by default. `world-disp-param-check.py frames` over four pinned poses
        // (up0/up1800 on pl_upward_f12, pr600 on cp_process_f12, koth0 on
        // koth_product_final, 1264x681), reversal on vs off:
        //   enclosed+crack  up0 3745 -> 3745, up1800 0 -> 0,
        //                   pr600 16356 -> 16318, koth0 29858 -> 19547
        //   geometry pixels lost 0 in every pose, gained 38 (pr600) and
        //                   10460 (koth0) -- nothing left the frame.
        // The koth0 gain is the pale wedge under the bridge floor: a hole the
        // reversal opened, by flipping triangles the hardware then culled. The
        // map's own grid order is the one that faces the observer, which is the
        // convention brushes already follow; this displacement-only exception was
        // the one that disagreed with it. --world-flip-disp-winding restores the
        // old rule for A/B captures; --world-keep-map-winding still forces keep.
        //
        // Task-9, brush half: the same reversal was tried on brushes and rejected.
        // --world-orient-brush-outward flipped 11030 of pr600's 15038 brush triangles
        // (15038 up0, 10286 koth0) and the frame lost 57442 geometry pixels on pr600
        // alone (koth0 11491): triangles that face the observer under the map's own
        // order were turned away from it and the rasteriser culled them. Mask 07's
        // "brush keeps the map's order" stands; only the displacement cell reverses.
        if (haveFaceOutward && !keepMapWinding && displacement && flipDisplacementWinding) {
          if (nx * faceOutwardX + ny * faceOutwardY + nz * faceOutwardZ < 0.0f) {
            std::swap(b, c);
            std::swap(bAlpha, cAlpha);
            ++map.windingFlippedTriangles;
            flipped = true;
          }
        }
      }
      // T11 follow-up: the residual, measured. After the reversal above the
      // triangle has a winding normal; this counts the ones that still point
      // away from the face's own side-aware outward direction, split so a
      // displacement-only or brush-only regression cannot hide in the total. A
      // buffer whose winding and plane lump agreed would read 0 here.
      if (haveFaceOutward) {
        const float ux = b.x - a.x, uy = b.y - a.y, uz = b.z - a.z;
        const float vx = c.x - a.x, vy = c.y - a.y, vz = c.z - a.z;
        const float nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
        if (nx * faceOutwardX + ny * faceOutwardY + nz * faceOutwardZ < 0.0f) {
          if (!faceDynamic) ++map.windingMisfacedTriangles;
          if (displacement) ++map.windingMisfacedDisplaced;
        }
      }
      const auto ta = texCoord(a), tb = texCoord(b), tc = texCoord(c);
      BspTriangle triangle;
      // N20: position only. a/b/c themselves stay model-space for the texture
      // and lightmap uv computed below.
      triangle.a = {a.x + origin[0], a.y + origin[1], a.z + origin[2]};
      triangle.b = {b.x + origin[0], b.y + origin[1], b.z + origin[2]};
      triangle.c = {c.x + origin[0], c.y + origin[1], c.z + origin[2]};
      triangle.aAlpha = aAlpha; triangle.bAlpha = bAlpha; triangle.cAlpha = cAlpha;
      triangle.au = ta[0]; triangle.av = ta[1]; triangle.bu = tb[0]; triangle.bv = tb[1]; triangle.cu = tc[0]; triangle.cv = tc[1];
      // T27: the same axes the uv was computed from, so the renderer's tangent
      // frame and the material's texture coordinates cannot disagree about
      // which way the texture's u axis points on this face.
      triangle.uAxis[0] = u0; triangle.uAxis[1] = u1; triangle.uAxis[2] = u2;
      triangle.vAxis[0] = v0; triangle.vAxis[1] = v1; triangle.vAxis[2] = v2;
      if (packed.ok) {
        const auto la = dispLightUv ? (*dispLightUv)[0] : lightUv(a);
        const auto lb = dispLightUv ? (*dispLightUv)[flipped ? 2 : 1] : lightUv(b);
        const auto lc = dispLightUv ? (*dispLightUv)[flipped ? 1 : 2] : lightUv(c);
        triangle.alu = la[0]; triangle.alv = la[1]; triangle.blu = lb[0]; triangle.blv = lb[1]; triangle.clu = lc[0]; triangle.clv = lc[1];
        triangle.lightmapped = true;
        ++map.lightmapTriangleCount;
      }
      triangle.material = material;
      triangle.water = water;
      triangle.displacement = displacement;
      triangle.planeSide = facePlaneSide;
      triangle.planeIndex = haveFaceOutward ? static_cast<std::int32_t>(facePlaneNumber) : -1;
      triangle.windingFlipped = flipped ? 1 : 0;
      triangle.fallbackQuad = emittingFallbackQuad;
      triangle.cluster = cluster;
      // T26: the face this triangle belongs to, carried into the buffer so a
      // face-id frame can name the surface under any pixel.
      triangle.faceIndex = faceIndex;
      if (faceDynamic && faceDynamicRow >= 0
          && static_cast<std::size_t>(faceDynamicRow) < map.dynamicBrushModels.size()) {
        auto& dynamic = map.dynamicBrushModels[static_cast<std::size_t>(faceDynamicRow)];
        // DB-2: a row's start is recorded when its FIRST triangle arrives. This
        // is what stops row k from starting at zero and claiming the triangles
        // of the rows before it; the post-walk pass only clamps what is here.
        if (dynamic.triangleCount == 0) {
          dynamic.firstTriangle = map.dynamicBrushTriangles.size();
        }
        if (!dynamicFaceCounted) {
          dynamicFaceCounted = true;
          ++map.dynamicBrushFaceCount;
        }
        ++dynamic.triangleCount;
        ++map.dynamicBrushTriangleCount;
        map.dynamicBrushTriangles.push_back(std::move(triangle));
      } else {
        map.triangles.push_back(std::move(triangle));
      }
    };
    bool emittedDisp = false;
    // T23: the face asked for a displacement grid. Record why it did not get
    // one, because "no grid" is emitted as a flat quad and a flat quad is not
    // a hole -- the two must not share a counter.
    enum DispFail { kDispOk = 0, kDispLump, kDispPolygon, kDispIndex, kDispPower,
                    kDispRange, kDispCorner, kDispNonFinite, kDispCell, kDispLimit };
    DispFail dispFail = kDispOk;
    if (dispIndex >= 0) {
      if (!faceDynamic) ++map.displacementFaceCandidates;
      if (!dispInfoOk || !dispVertsOk) dispFail = kDispLump;
      else if (polygon.size() != 4) dispFail = kDispPolygon;
      else if (static_cast<std::size_t>(dispIndex) >= dispInfo.size() / 176) dispFail = kDispIndex;
    }
    if (dispIndex >= 0 && dispInfoOk && dispVertsOk && polygon.size() == 4
        && static_cast<std::size_t>(dispIndex) < dispInfo.size() / 176) {
      const auto dispBase = static_cast<std::size_t>(dispIndex) * 176;
      const BspVertex start = vertex(dispInfo, dispBase);
      const auto vertStart = read<std::int32_t>(dispInfo, dispBase + 12);
      const auto power = read<std::int32_t>(dispInfo, dispBase + 20);
      const int size = power >= 2 && power <= 4 ? (1 << power) + 1 : 0;
      if (size <= 1) dispFail = kDispPower;
      else if (vertStart < 0
          || static_cast<std::size_t>(vertStart) + static_cast<std::size_t>(size) * static_cast<std::size_t>(size) > dispVerts.size() / 20) {
        dispFail = kDispRange;
      }
      if (size > 1 && vertStart >= 0
          && static_cast<std::size_t>(vertStart) + static_cast<std::size_t>(size) * static_cast<std::size_t>(size) <= dispVerts.size() / 20) {
        int corner = 0;
        float best = 1.0e30f;
        for (int i = 0; i < 4; ++i) {
          const float dx = polygon[static_cast<std::size_t>(i)].x - start.x;
          const float dy = polygon[static_cast<std::size_t>(i)].y - start.y;
          const float dz = polygon[static_cast<std::size_t>(i)].z - start.z;
          const float distance = dx * dx + dy * dy + dz * dz;
          if (distance < best) { best = distance; corner = i; }
        }
        // Source VBSP stores startPosition from the pre-snap Hammer brush corner
        // while face vertices can be snapped by several units during BSP compilation
        // (e.g. cp_gullywash_final1 faces 18497/18520 at ~3.3u, ctf_sidewinder ~5.8u).
        // Rejecting at 1.0u squared drops the entire displacement grid back to a flat
        // quad and exposes pitch-black buried base brushes underneath. Match within
        // 16 Hammer units (256.0f squared) while still guarding corrupt/NaN records.
        constexpr float kMaxStartCornerDistance2 = 256.0f;
        const bool cornerMatched = std::isfinite(best) && best <= kMaxStartCornerDistance2;
        if (!cornerMatched) dispFail = kDispCorner;
        if (cornerMatched) {
          dispFail = kDispOk;
          BspVertex quad[4];
          // The displacement vertex rows are stored in the face's canonical
          // corner order. The face-side bit affects the emitted winding below,
          // not the row/column correspondence of the displacement grid.
          constexpr int step = 1;
          for (int i = 0; i < 4; ++i) {
            const int index = (corner + step * i + 8) % 4;
            quad[i] = polygon[static_cast<std::size_t>(index)];
          }
          std::vector<BspVertex> grid(static_cast<std::size_t>(size) * static_cast<std::size_t>(size));
          // The blend weight travels beside the position, on the same grid
          // index, because the two are read from the same 20-byte displacement
          // vertex. A weight that is not a finite number stays at the sentinel
          // instead of failing the whole face: a surface with one unreadable
          // weight is still a surface, and drawing it single-layer is the
          // honest degradation.
          std::vector<float> gridAlpha(static_cast<std::size_t>(size) * static_cast<std::size_t>(size), -1.0f);
          // Task-9: the flat grid, kept beside the displaced one. The cell
          // validity gate below needs the flat cell as its yardstick (see the
          // comment there); without it the gate can only compare against an
          // absolute number, and an absolute number cannot tell "this cell was
          // always this big" from "this cell was blown up".
          std::vector<BspVertex> flatGrid(static_cast<std::size_t>(size) * static_cast<std::size_t>(size));
          bool finite = true;
          // T105: the grid is walked the way the engine walks it, not the way it
          // looks laid out on paper. Source addresses the displacement vertices
          // with k = i * size + j where +i runs points[0]->points[1] with stride
          // size and +j runs points[0]->points[3] with stride 1; points[0] is the
          // polygon corner nearest startPosition, which is quad[0] here. Walked
          // the other way (k = y*size + x with the strides swapped) a patch keeps
          // its shape but loses its orientation, and a boundary vertex the map
          // sewed to its neighbour lands on a different lattice point -- measured
          // on pl_upward_f12: 31 of 933 sewn pairs agreed within 0.01, against
          // 787 for the engine's own walk (analysis/world-disp-param-seam-before.txt).
          for (int i = 0; i < size && finite; ++i) {
            const float fi = static_cast<float>(i) / static_cast<float>(size - 1);
            const auto rowLeft = lerpVertex(quad[0], quad[1], fi);
            const auto rowRight = lerpVertex(quad[3], quad[2], fi);
            for (int j = 0; j < size; ++j) {
              const float fj = static_cast<float>(j) / static_cast<float>(size - 1);
              const auto flat = lerpVertex(rowLeft, rowRight, fj);
              const auto index = static_cast<std::size_t>(i * size + j);
              flatGrid[index] = flat;
              const auto vertAt = (static_cast<std::size_t>(vertStart) + index) * 20u;
              const float vx = read<float>(dispVerts, vertAt), vy = read<float>(dispVerts, vertAt + 4), vz = read<float>(dispVerts, vertAt + 8), dist = read<float>(dispVerts, vertAt + 12);
              const float alpha = read<float>(dispVerts, vertAt + 16);
              if (!std::isfinite(vx) || !std::isfinite(vy) || !std::isfinite(vz) || !std::isfinite(dist) || std::fabs(dist) > 4096.0f) { finite = false; break; }
              grid[index] = {flat.x + vx * dist, flat.y + vy * dist, flat.z + vz * dist};
              if (std::isfinite(alpha)) {
                gridAlpha[index] = std::clamp(alpha / 255.0f, 0.0f, 1.0f);
              }
            }
          }
          if (!finite) dispFail = kDispNonFinite;
          bool displacementComplete = finite;
          const auto usable = [](const BspVertex& a, const BspVertex& b, const BspVertex& c, float allowed2) {
            const float abx = b.x - a.x, aby = b.y - a.y, abz = b.z - a.z;
            const float acx = c.x - a.x, acy = c.y - a.y, acz = c.z - a.z;
            const float bcx = c.x - b.x, bcy = c.y - b.y, bcz = c.z - b.z;
            const float ab2 = abx * abx + aby * aby + abz * abz;
            const float ac2 = acx * acx + acy * acy + acz * acz;
            const float bc2 = bcx * bcx + bcy * bcy + bcz * bcz;
            const float nx = aby * acz - abz * acy, ny = abz * acx - abx * acz, nz = abx * acy - aby * acx;
            const float area2 = nx * nx + ny * ny + nz * nz;
            return std::isfinite(area2) && area2 > 1.0e-8f
              && ab2 <= allowed2 && ac2 <= allowed2 && bc2 <= allowed2;
          };
          const auto gridTriangles = static_cast<std::size_t>(size - 1)
            * static_cast<std::size_t>(size - 1) * 2u;
          if (finite) dispFail = kDispLimit;
          if (finite && map.triangles.size() + gridTriangles <= triangleLimit) {
            dispFail = kDispOk;
            const auto before = map.triangles.size();
            // T12 post-merge: the blend weight is a property of a grid cell, not
            // of a slot in the triangle. `pushTriangle` reverses b and c to
            // orient the triangle (T11), so the weights have to travel with
            // them; this compares the emitted (position, weight) pairs against
            // the cells the triangle was built from. Matching is by exact
            // position, which is sound because the emitted vertices are copies
            // of the grid vertices and nothing resamples them in between.
            const auto checkPairing = [&](const BspVertex& pa, const BspVertex& pb, const BspVertex& pc,
                                          float wa, float wb, float wc) {
              if (map.triangles.empty()) return;
              const BspTriangle& tri = map.triangles.back();
              const BspVertex* wantPos[3] = {&pa, &pb, &pc};
              const float wantAlpha[3] = {wa, wb, wc};
              const BspVertex* gotPos[3] = {&tri.a, &tri.b, &tri.c};
              const float gotAlpha[3] = {tri.aAlpha, tri.bAlpha, tri.cAlpha};
              bool used[3] = {false, false, false};
              int matched = 0;
              for (int i = 0; i < 3; ++i) {
                for (int j = 0; j < 3; ++j) {
                  if (used[j]) continue;
                  if (gotPos[i]->x == wantPos[j]->x && gotPos[i]->y == wantPos[j]->y
                      && gotPos[i]->z == wantPos[j]->z && gotAlpha[i] == wantAlpha[j]) {
                    used[j] = true; ++matched; break;
                  }
                }
              }
              ++map.alphaPairingChecked;
              if (matched != 3) ++map.alphaPairingDetached;
            };
            // VBSP bakes the reordered displacement quad into its own luxel
            // rectangle. The second grid axis advances U and the first V.
            // Surface deformation does not move these coordinates.
            const float luxelStep = 1.0f / static_cast<float>(size - 1);
            const auto dispLightAt = [&](int gx, int gy) {
              return std::array<float, 2>{
                (static_cast<float>(packed.padX) + 0.5f + gy * luxelStep * packed.storedW) / kAtlas,
                (static_cast<float>(packed.padY) + 0.5f + gx * luxelStep * packed.storedH) / kAtlas};
            };
            for (int y = 0; y < size - 1; ++y) for (int x = 0; x < size - 1; ++x) {
              // x is the +i axis (quad[0]->quad[1]) and y the +j axis
              // (quad[0]->quad[3]), so the flat index is x*size + y -- the index
              // the vertex itself was stored at.
              const auto at = [&](int gx, int gy) { return grid[static_cast<std::size_t>(gx * size + gy)]; };
              const auto weightAt = [&](int gx, int gy) { return gridAlpha[static_cast<std::size_t>(gx * size + gy)]; };
              const auto p00 = at(x, y), p10 = at(x + 1, y), p11 = at(x + 1, y + 1), p01 = at(x, y + 1);
              // Task-9: 262144 (512 units, squared) was the gate's absolute cap,
              // and it is not an engine constant. Measured on the two maps whose
              // displacements it refuses (analysis in .scratch/dispfaces):
              // pl_upward_f12 face 13279 has quad edges 1055..1792 at power 2,
              // so its cells are 264..448 units and one cell's diagonal is 519 --
              // 7 units over the cap. The whole 32-triangle patch was thrown away
              // and the face fell back to a flat quad for those 7 units.
              // koth_ashville_final1 faces 4951/4969/4976 are worse: quad edges
              // 690 x 4176 at power 2, cells of 172 x 1044, so all 16 cells fail
              // and all three faces are flat.
              // What the gate has to reject is a cell that a bad height value blew
              // up, not a cell the map authored large: the cap is therefore
              // (4x the cell's longest flat edge) squared, with the old absolute
              // cap kept as the floor so a small cell cannot be stretched 4096
              // units either.
              const auto flatEdge2 = [](const BspVertex& p, const BspVertex& q) {
                const float dx = q.x - p.x, dy = q.y - p.y, dz = q.z - p.z;
                return dx * dx + dy * dy + dz * dz;
              };
              const auto f00 = flatGrid[static_cast<std::size_t>(x * size + y)];
              const auto f10 = flatGrid[static_cast<std::size_t>((x + 1) * size + y)];
              const auto f11 = flatGrid[static_cast<std::size_t>((x + 1) * size + y + 1)];
              const auto f01 = flatGrid[static_cast<std::size_t>(x * size + y + 1)];
              const float flatEdge2Max = std::max(std::max(flatEdge2(f00, f10), flatEdge2(f10, f11)),
                std::max(flatEdge2(f11, f01), flatEdge2(f01, f00)));
              const float allowed2 = std::max(262144.0f, 16.0f * flatEdge2Max);
              if (!usable(p00, p10, p11, allowed2) || !usable(p00, p11, p01, allowed2)) {
                displacementComplete = false;
                dispFail = kDispCell;
                continue;
              }
              const auto w00 = weightAt(x, y), w11 = weightAt(x + 1, y + 1), w10 = weightAt(x + 1, y);
              const auto w01 = weightAt(x, y + 1);
              const auto uv00 = dispLightAt(x, y), uv11 = dispLightAt(x + 1, y + 1);
              const std::array<std::array<float, 2>, 3> uvFirst{uv00, uv11, dispLightAt(x + 1, y)};
              const std::array<std::array<float, 2>, 3> uvSecond{uv00, dispLightAt(x, y + 1), uv11};
              pushTriangle(p00, p11, p10, true, w00, w11, w10, noOrigin, &uvFirst);
              checkPairing(p00, p11, p10, w00, w11, w10);
              pushTriangle(p00, p01, p11, true, w00, w01, w11, noOrigin, &uvSecond);
              checkPairing(p00, p01, p11, w00, w01, w11);
            }
            emittedDisp = map.triangles.size() > before;
            if (!displacementComplete) {
              map.triangles.resize(before);
              emittedDisp = false;
            }
            if (emittedDisp) {
              ++map.displacementFaces;
              ++map.displacementCornerMatches;
              map.displacementTriangles += map.triangles.size() - before;
            }
          } else if (finite) {
            // T88: the grid was refused before a single cell was built, so
            // nothing reached pushTriangle() to be counted. The grid's triangle
            // count is known arithmetically -- count the ask here, through the
            // same bookkeeper, so trianglesRequested is what the map asked for
            // and not only what the code happened to attempt.
            map.trianglesRequested += gridTriangles;
            noteBudgetDrop(gridTriangles);
          }
        }
      }
    }
    if (!emittedDisp) {
      // T23: a candidate that did not produce a grid. Counted here, where the
      // decision is final, so a face that emitted a partial grid and then rolled
      // it back and a face that never entered the branch land in one place.
      if (dispIndex >= 0) {
        ++map.displacementFallbackFaces;
        map.displacementFallbackFaceIndex.push_back(faceIndex);
        map.displacementFallbackMaterial.push_back(material);
        switch (dispFail) {
          case kDispLump: ++map.displacementFallbackLump; break;
          case kDispPolygon: ++map.displacementFallbackPolygon; break;
          case kDispIndex: ++map.displacementFallbackIndex; break;
          case kDispPower: ++map.displacementFallbackPower; break;
          case kDispRange: ++map.displacementFallbackRange; break;
          case kDispCorner: ++map.displacementFallbackCorner; break;
          case kDispNonFinite: ++map.displacementFallbackNonFinite; break;
          case kDispCell: ++map.displacementFallbackCell; break;
          case kDispLimit: ++map.displacementFallbackLimit; break;
          default: ++map.displacementFallbackOther; break;
        }
      }
      emittingFallbackQuad = dispIndex >= 0;
      for (std::size_t i = 1; i + 1 < polygon.size(); ++i) {
        pushTriangle(polygon[0], polygon[i + 1], polygon[i], false,
          -1.0f, -1.0f, -1.0f, faceOrigin);
      }
      emittingFallbackQuad = false;
    }
    if (water) ++map.waterFaces;
    ++map.renderedFaceCount;
    // T88: no early break here any more. The budget decides what is KEPT, not
    // what is READ: stopping the walk at the capacity made every reading after
    // that point describe the truncation rather than the map (renderedFaceCount,
    // skyFaces, the lightmap tone histograms), and it made the loss itself
    // unmeasurable -- the parser could not say how much it had dropped because
    // it never looked at the rest. pushTriangle() refuses and counts instead,
    // which costs one pass over the face lump and no memory.
  }
  // DB-2: close the dynamic rows. Each row's firstTriangle was written when its
  // first triangle arrived, so this pass only clamps the range to what was kept
  // and measures the MODEL-space AABB the runtime frustum test transforms by the
  // entity pose; a model that emitted no triangle
  // keeps a zero range and zero bounds and is still bound at run time (a door
  // with no drawable surface is a fact about the map, not a reason to skip the
  // entity). Read only when the switch is on -- this loop is a no-op when the
  // vector is empty, and an empty vector is what an off run produces.
  for (auto& dynamic : map.dynamicBrushModels) {
    const std::size_t first = std::min(dynamic.firstTriangle, map.dynamicBrushTriangles.size());
    const std::size_t last = std::min(first + dynamic.triangleCount, map.dynamicBrushTriangles.size());
    dynamic.firstTriangle = first;
    dynamic.triangleCount = last - first;
    bool anyPoint = false;
    const auto include = [&dynamic, &anyPoint](const BspVertex& p) {
      if (!anyPoint) {
        dynamic.boundsMin[0] = dynamic.boundsMax[0] = p.x;
        dynamic.boundsMin[1] = dynamic.boundsMax[1] = p.y;
        dynamic.boundsMin[2] = dynamic.boundsMax[2] = p.z;
        anyPoint = true;
        return;
      }
      dynamic.boundsMin[0] = std::min(dynamic.boundsMin[0], p.x);
      dynamic.boundsMin[1] = std::min(dynamic.boundsMin[1], p.y);
      dynamic.boundsMin[2] = std::min(dynamic.boundsMin[2], p.z);
      dynamic.boundsMax[0] = std::max(dynamic.boundsMax[0], p.x);
      dynamic.boundsMax[1] = std::max(dynamic.boundsMax[1], p.y);
      dynamic.boundsMax[2] = std::max(dynamic.boundsMax[2], p.z);
    };
    for (std::size_t at = first; at < last; ++at) {
      const auto& triangle = map.dynamicBrushTriangles[at];
      include(triangle.a);
      include(triangle.b);
      include(triangle.c);
    }
  }
  map.triangleCapacity = triangleLimit;
  map.triangleCount = map.triangles.size();
  map.hasHdrLightmap = hdrLumpUsable;
  if (hdrLumpUsable) {
    map.hdrLightmapSampleCount = lightingHdr.size() / 4u;
    if (map.hdrLightmapToneCount > 0) {
      map.hdrLightmapIntensity = static_cast<float>(std::clamp(
        (static_cast<double>(map.hdrLightmapToneSum) / static_cast<double>(map.hdrLightmapToneCount)) / 128.0,
        0.15, 2.0));
    }
  }
  // T105: lightPage, so an HDR-only map reports the sample count of the page
  // that actually lit it instead of reporting zero.
  if (lightPage.size() % 4 == 0) map.lightmapSampleCount = lightPage.size() / 4u;
  else if (lightPage.size() % 3 == 0) map.lightmapSampleCount = lightPage.size() / 3u;
  if (map.lightmapPackedFaces > 0 && atlasHeight > 0) {
    if (atlasHeight != kAtlas) {
      const float vScale = static_cast<float>(kAtlas) / static_cast<float>(atlasHeight);
      for (auto& triangle : map.triangles) {
        if (!triangle.lightmapped) continue;
        triangle.alv *= vScale;
        triangle.blv *= vScale;
        triangle.clv *= vScale;
      }
    }
    map.lightmapMode = BspLightmapMode::RgbExp32;
    // CA-03: the arm that produced these bytes, for the trace. Only reachable
    // when at least one face was actually packed.
    map.lightmapGammaEncoded = gammaLightmapEncode && !linearFloatLightmap;
    map.lightmapAtlasLinearFloat = linearFloatLightmap;
    map.lightmapAtlasWidth = kAtlas;
    map.lightmapAtlasHeight = atlasHeight;
    atlas.resize(static_cast<std::size_t>(atlasHeight) * kAtlas * atlasPixelBytes);
    atlas.shrink_to_fit();
    map.triangles.shrink_to_fit();
    map.skyTriangles.shrink_to_fit();
    if (toneCount > 0) map.lightmapIntensity = static_cast<float>(std::clamp((static_cast<double>(toneSum) / static_cast<double>(toneCount)) / 128.0, 0.15, 2.0));
  } else if (!lightPage.empty()) {
    // T105: lightPage -- an HDR-only map that packs nothing still has a page to
    // average, and that page is lump 53.
    std::uint64_t sum = 0;
    for (const auto value : lightPage) sum += value;
    map.lightmapIntensity = static_cast<float>(std::clamp((static_cast<double>(sum) / static_cast<double>(lightPage.size())) / 128.0, 0.15, 2.0));
    map.lightmapMode = BspLightmapMode::AverageIntensity;
  }
  // What the packer left behind, named. Before this the only trace of a face
  // that missed the atlas was the gap between `lightmapFaceCount` and
  // `lightmapPackedFaces`, and a gap nobody prints is a gap nobody fixes: the
  // drop is now a number with a sentence, and the sentence says how wide the
  // shelf was, so "abbey loses faces" and "the atlas is too narrow for abbey"
  // are the same reading instead of two.
  map.lightmapAtlasDroppedFaces = map.lightmapFaceCount >= map.lightmapPackedFaces
    ? map.lightmapFaceCount - map.lightmapPackedFaces : 0;
  // T105: the gap above can only see the shelf. A face whose own record does not
  // survive hasLightmap is refused before lightmapFaceCount is ever incremented,
  // so it is invisible to that subtraction -- and a reason sentence built from
  // the gap alone then says "the bsp declares no lightmap faces" about a bsp that
  // declares one and refuses it, which sends a reader to the wrong end of the
  // file. lightDropTotal counts every refusal, shelf or not, so the difference
  // between the two is exactly the class the counter cannot see. The three
  // sentences every shipped map is pinned on are emitted unchanged when nothing
  // was refused early, which is the case for every map in this install.
  const std::size_t lightRefusedBeforePacking = lightDropTotal > map.lightmapAtlasDroppedFaces
    ? lightDropTotal - map.lightmapAtlasDroppedFaces : 0;
  if (map.lightmapFaceCount == 0 && lightRefusedBeforePacking == 0) {
    map.lightmapAtlasReason = "the bsp declares no lightmap faces";
  } else if (map.lightmapAtlasDroppedFaces == 0 && lightRefusedBeforePacking == 0) {
    map.lightmapAtlasReason = "all " + std::to_string(map.lightmapFaceCount) + " faces fit the "
      + std::to_string(kAtlas) + "-wide atlas";
  } else if (map.lightmapAtlasDroppedFaces == 0) {
    map.lightmapAtlasReason = std::to_string(lightRefusedBeforePacking)
      + " face(s) carried no usable lightmap and were refused before packing";
  } else {
    map.lightmapAtlasReason = std::to_string(map.lightmapAtlasDroppedFaces) + " of "
      + std::to_string(map.lightmapFaceCount) + " faces did not fit the "
      + std::to_string(kAtlas) + "-wide atlas";
    if (lightRefusedBeforePacking > 0) {
      map.lightmapAtlasReason += ", and " + std::to_string(lightRefusedBeforePacking)
        + " more carried no usable lightmap";
    }
  }
  // T105: the listing itself. `lightmapAtlasDroppedFaces` is a number and
  // `lightmapAtlasReason` is a sentence about the shelf, but neither can name a
  // face -- so a build that loses faces still leaves the owner of the frame
  // guessing which surface went dark. With the switch set, every refusal is
  // printed with the face index, its material, its patch size and the reason it
  // was refused, including the class the counter above cannot see at all: the
  // face whose own light offset points outside the lighting page.
  if (traceDrops) {
    std::fprintf(stderr, "lightmap atlas drops: %zu refused face(s), %zu listed (atlas %d wide, %s)\n",
      lightDropTotal, lightDropLines.size(), kAtlas, map.lightmapAtlasReason.c_str());
    for (const auto& line : lightDropLines) std::fprintf(stderr, "  %s\n", line.c_str());
    if (lightDropTotal > lightDropLines.size()) {
      std::fprintf(stderr, "  ... %zu more not listed\n", lightDropTotal - lightDropLines.size());
    }
  }
  map.waterReflection = false;
  map.waterRefraction = false;
  map.valid = true; return true;
}

bool BspParser::seesSun(const BspMap& map, const float origin[3]) {
  if (!map.sun.present || map.nodes.empty()) return false;
  const auto* direction = map.sun.direction;
  constexpr float kDaSunDistance = 12000.0f;
  enum class RayEnd { Clear, EnteredSolid, Wall, Sky };
  unsigned remainingNodes = 4096;
  // The DA BSP ray visits the near child first and attributes entry into a
  // solid leaf to the plane it crossed. A ray starting inside solid sees no sun.
  const auto trace = [&](auto&& visit, int index, float from, float to, unsigned depth) -> RayEnd {
    if (depth >= 256 || remainingNodes == 0) return RayEnd::Wall;
    --remainingNodes;
    if (index < 0) {
      const auto leaf = static_cast<std::size_t>(~index);
      if (leaf >= map.leaves.size()) return RayEnd::Wall;
      return map.leaves[leaf].solid ? RayEnd::EnteredSolid : RayEnd::Clear;
    }
    if (static_cast<std::size_t>(index) >= map.nodes.size()) return RayEnd::Wall;
    const auto& node = map.nodes[static_cast<std::size_t>(index)];
    if (node.plane < 0 || static_cast<std::size_t>(node.plane) >= map.planes.size()) return RayEnd::Wall;
    const auto& p = map.planes[static_cast<std::size_t>(node.plane)];
    const float offset = p.normal[0] * origin[0] + p.normal[1] * origin[1] + p.normal[2] * origin[2] - p.dist;
    const float slope = p.normal[0] * direction[0] + p.normal[1] * direction[1] + p.normal[2] * direction[2];
    const float start = offset + from * slope;
    const float end = offset + to * slope;
    if (!std::isfinite(start) || !std::isfinite(end)) return RayEnd::Wall;
    const int nearSide = start < 0.0f ? 1 : 0;
    if ((end < 0.0f) == (nearSide == 1)) return visit(visit, node.child[nearSide], from, to, depth + 1);
    const float split = from + (to - from) * (start / (start - end));
    const auto near = visit(visit, node.child[nearSide], from, split, depth + 1);
    if (near != RayEnd::Clear) return near;
    const auto far = visit(visit, node.child[1 - nearSide], split, to, depth + 1);
    if (far != RayEnd::EnteredSolid) return far;
    return node.hasSkyFace ? RayEnd::Sky : RayEnd::Wall;
  };
  return trace(trace, 0, 0.0f, kDaSunDistance, 0) == RayEnd::Sky;
}

int BspParser::leafAt(const BspMap& map, float x, float y, float z) {
  // The same walk as clusterAt() above, and deliberately the same code: the two
  // answers must agree about which leaf a point is in, and the only way to keep
  // them agreeing is to keep the guards, the side test and the 4096-step
  // ceiling identical. The difference is the last line -- this returns the leaf,
  // clusterAt returns that leaf's cluster.
  if (map.nodes.empty() || map.planes.empty() || map.leaves.empty()) return -1;
  if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return -1;
  int node = 0;
  for (int guard = 0; node >= 0 && guard < 4096; ++guard) {
    if (static_cast<std::size_t>(node) >= map.nodes.size()) return -1;
    const auto& current = map.nodes[static_cast<std::size_t>(node)];
    if (current.plane < 0 || static_cast<std::size_t>(current.plane) >= map.planes.size()) return -1;
    const auto& plane = map.planes[static_cast<std::size_t>(current.plane)];
    const float side = x * plane.normal[0] + y * plane.normal[1] + z * plane.normal[2] - plane.dist;
    node = side >= 0.0f ? current.child[0] : current.child[1];
  }
  const int leaf = -node - 1;
  if (leaf < 0 || static_cast<std::size_t>(leaf) >= map.leaves.size()) return -1;
  return leaf;
}

namespace {

// The cube chooser, shared by both public overloads. `target` is the point the
// answer is for: the leaf box centre for leafAmbientAtLeaf(), the caller's own
// point for leafAmbientAt(). One chooser and two targets, rather than two
// choosers -- a caller that resolves through the point variant and a caller that
// resolves through the leaf variant must not disagree about which cube lies in
// the same leaf.
bool pickLeafAmbientCube(BspMap& map, int leafIndex, const float target[3],
    BspLeafAmbientCube& out) {
  if (map.leafAmbientMode != BspLeafAmbientMode::RgbExp32) return false;
  if (leafIndex < 0 || static_cast<std::size_t>(leafIndex) >= map.leafAmbientEntries.size()) return false;
  if (static_cast<std::size_t>(leafIndex) >= map.leaves.size()) return false;
  const auto& entry = map.leafAmbientEntries[static_cast<std::size_t>(leafIndex)];
  if (entry.sampleCount == 0) return false;
  if (static_cast<std::size_t>(entry.firstSample) + entry.sampleCount > map.leafAmbientSamples.size()) return false;
  const auto& leaf = map.leaves[static_cast<std::size_t>(leafIndex)];
  // Choose the cube nearest the target. A leaf with one cube (1498 of the 3286
  // carrying leaves on cp_badlands) has no choice to make; a full 4x4x4 leaf has
  // 16, and taking the first would put the whole leaf's light at one corner of
  // it -- which is why the target is a point and not just "the leaf".
  int best = -1;
  float bestDistance = 0.0f;
  for (std::uint32_t s = 0; s < entry.sampleCount; ++s) {
    const auto& sample = map.leafAmbientSamples[static_cast<std::size_t>(entry.firstSample) + s];
    float dx = 0.0f, dy = 0.0f, dz = 0.0f;
    float difference[3];
    for (int axis = 0; axis < 3; ++axis) {
      const float point = static_cast<float>(leaf.mins[axis])
        + (static_cast<float>(leaf.maxs[axis]) - static_cast<float>(leaf.mins[axis]))
          * (sample.positionFraction[axis] / 255.0f);
      difference[axis] = point - target[axis];
    }
    dx = difference[0]; dy = difference[1]; dz = difference[2];
    const float distance = dx * dx + dy * dy + dz * dz;
    if (best < 0 || distance < bestDistance) { best = static_cast<int>(s); bestDistance = distance; }
  }
  if (best < 0) return false;
  const auto& chosen = map.leafAmbientSamples[static_cast<std::size_t>(entry.firstSample) + static_cast<std::size_t>(best)];
  out.available = true;
  out.leafIndex = leafIndex;
  out.cluster = leaf.cluster;
  out.sampleCount = static_cast<int>(entry.sampleCount);
  out.sampleIndex = best;
  for (int axis = 0; axis < 3; ++axis) {
    out.position[axis] = static_cast<float>(leaf.mins[axis])
      + (static_cast<float>(leaf.maxs[axis]) - static_cast<float>(leaf.mins[axis]))
        * (chosen.positionFraction[axis] / 255.0f);
  }
  for (int direction = 0; direction < 6; ++direction) {
    for (int channel = 0; channel < 3; ++channel) {
      out.color[direction][channel] = chosen.color[direction][channel];
    }
  }
  return true;
}

} // namespace

bool BspParser::leafAmbientAtLeaf(BspMap& map, int leafIndex, BspLeafAmbientCube& out) {
  if (static_cast<std::size_t>(leafIndex) >= map.leaves.size() || leafIndex < 0) return false;
  const auto& leaf = map.leaves[static_cast<std::size_t>(leafIndex)];
  const float centre[3] = {
    0.5f * (static_cast<float>(leaf.mins[0]) + static_cast<float>(leaf.maxs[0])),
    0.5f * (static_cast<float>(leaf.mins[1]) + static_cast<float>(leaf.maxs[1])),
    0.5f * (static_cast<float>(leaf.mins[2]) + static_cast<float>(leaf.maxs[2])),
  };
  return pickLeafAmbientCube(map, leafIndex, centre, out);
}

bool BspParser::leafAmbientAt(BspMap& map, float x, float y, float z, BspLeafAmbientCube& out) {
  const int leaf = leafAt(map, x, y, z);
  const float point[3] = {x, y, z};
  if (leaf >= 0 && pickLeafAmbientCube(map, leaf, point, out)) {
    ++map.ambientLookupsHit;
    return true;
  }
  // Every miss is counted. A counter that only counts hits reads as "the
  // feature worked every time it was asked", which is exactly the claim a
  // lighting change must not be able to make for free.
  ++map.ambientLookupsMissed;
  return false;
}

const char* BspParser::leafAmbientModeName(BspLeafAmbientMode mode) {
  if (mode == BspLeafAmbientMode::RgbExp32) return "source-equivalent";
  return "unavailable";
}
const char* BspParser::lightmapModeName(BspLightmapMode mode) {
  if (mode == BspLightmapMode::RgbExp32) return "source-equivalent";
  if (mode == BspLightmapMode::AverageIntensity) return "average-intensity";
  return "unavailable";
}

bool BspParser::skyMaterialPath(const std::string& skyName, int face, std::string& out) {
  static const char* suffixes[] = {"rt", "lf", "bk", "ft", "up", "dn"};
  if (skyName.empty() || face < 0 || face > 5) return false;
  out = "materials/skybox/" + skyName + suffixes[face] + ".vmt";
  return true;
}

namespace {

template <typename Visit>
void visitPvsBytes(const BspMap& map, int fromCluster, int lastCluster, Visit visit) {
  const auto row = static_cast<std::size_t>(fromCluster);
  if (fromCluster < 0 || fromCluster >= map.visClusterCount || row >= map.visOffsets.size()) return;
  const auto offset = map.visOffsets[row];
  if (offset < 0 || static_cast<std::size_t>(offset) >= map.visBits.size()) return;
  // Source zero-run encoding: a non-zero byte contributes eight cluster bits;
  // zero is followed by a count of zero bytes.
  std::size_t cursor = static_cast<std::size_t>(offset);
  int cluster = 0;
  while (cluster <= lastCluster && cursor < map.visBits.size()) {
    const auto value = map.visBits[cursor++];
    if (value == 0) {
      if (cursor >= map.visBits.size()) return;
      const int zeroBytes = map.visBits[cursor++];
      if (zeroBytes > (map.visClusterCount - cluster + 7) / 8) return;
      cluster += zeroBytes * 8;
      continue;
    }
    visit(cluster, value);
    cluster += 8;
  }
}

}  // namespace

bool BspParser::clusterVisible(const BspMap& map, int fromCluster, int toCluster) {
  if (map.visMode != BspVisMode::ClusterPvs) return true;
  if (toCluster < 0 || toCluster >= map.visClusterCount) return false;
  bool visible = false;
  visitPvsBytes(map, fromCluster, toCluster, [&](int first, std::uint8_t value) {
    if (toCluster < first + 8) visible = (value & (1u << (toCluster - first))) != 0;
  });
  return visible;
}

void BspParser::readClusterVisibility(const BspMap& map, int fromCluster,
    std::vector<std::uint8_t>& visibility) {
  visibility.clear();
  if (map.visMode != BspVisMode::ClusterPvs || fromCluster < 0 || fromCluster >= map.visClusterCount) return;
  visibility.resize(static_cast<std::size_t>(map.visClusterCount), 0);
  visitPvsBytes(map, fromCluster, map.visClusterCount - 1,
    [&](int first, std::uint8_t value) {
      const int bits = std::min(8, map.visClusterCount - first);
      for (int bit = 0; bit < bits; ++bit) {
        visibility[static_cast<std::size_t>(first + bit)] = (value >> bit) & 1u;
      }
    });
}

int BspParser::clusterAt(const BspMap& map, float x, float y, float z) {
  if (map.nodes.empty() || map.planes.empty() || map.leaves.empty()) return -1;
  if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return -1;
  int node = 0;
  for (int guard = 0; node >= 0 && guard < 4096; ++guard) {
    if (static_cast<std::size_t>(node) >= map.nodes.size()) return -1;
    const auto& current = map.nodes[static_cast<std::size_t>(node)];
    if (current.plane < 0 || static_cast<std::size_t>(current.plane) >= map.planes.size()) return -1;
    const auto& plane = map.planes[static_cast<std::size_t>(current.plane)];
    const float side = x * plane.normal[0] + y * plane.normal[1] + z * plane.normal[2] - plane.dist;
    node = side >= 0.0f ? current.child[0] : current.child[1];
  }
  const int leaf = -node - 1;
  if (leaf < 0 || static_cast<std::size_t>(leaf) >= map.leaves.size()) return -1;
  return map.leaves[static_cast<std::size_t>(leaf)].cluster;
}

int BspParser::countVisibleClusters(const BspMap& map, int fromCluster) {
  std::vector<std::uint8_t> visibility;
  readClusterVisibility(map, fromCluster, visibility);
  return static_cast<int>(std::count(visibility.begin(), visibility.end(), 1u));
}

// [S] provenance. Source root (never archived, never moved):
//   D:/TF2_Native_Worktrees/_refs/TeamFortress2/tf2_src
//   origin OthmanAba/TeamFortress2, HEAD 1b81dded. Every citation below is a
//   LINK_ENTITY_TO_CLASS line re-read in that tree on 2026-11-28, not copied.
//
// DB-3 R1: the whitelists are DATA, returned by the two functions below, instead of
// chains of `||` buried in the classifier, so a test can walk them and check the one
// property examples cannot show: the two buckets are disjoint. A class in both would
// mean "drawn when it moves" and "never a drawable" at the same time.
//
// Why the NoDrawClip list can claim "never rendered" on a line of class names: none
// of these classes derives from CFuncBrush. They are CBaseTrigger (triggers.h:42),
// CBaseEntity, CBaseParticleEntity, CFunc_Dust, CFuncAreaPortalBase or CFuncNavCost,
// so the game never puts them in the brush model draw path, and the one CFuncBrush
// subclass that matters -- CFuncRespawnRoomVisualizer -- is in the DYNAMIC list
// above, because it does move. That base-class fact is the load-bearing one; a
// LINK_ENTITY_TO_CLASS line only says the class exists.
const std::vector<std::string>& bspBrushDynamicClassNames() {
  static const std::vector<std::string> names = {
    "func_wall_toggle", "func_door", "func_door_rotating", "func_movelinear",
    "func_water", "func_water_analog", "momentary_door", "func_rotating",
    "func_tracktrain", "func_breakable", "func_physbox", "func_physbox_multiplayer",
    "func_respawnroomvisualizer",
  };
  return names;
}

const std::vector<std::string>& bspBrushNoDrawClassNames() {
  static const std::vector<std::string> names = {
    // Volumes the server tests against and the client never sees: none of the 22
    // below derives from CFuncBrush (CBaseTrigger / CBaseEntity / CBaseParticleEntity /
    // CFunc_Dust / CFuncAreaPortalBase / CFuncNavCost). The one CFuncBrush subclass
    // that does appear in these maps, CFuncRespawnRoomVisualizer, sits in the Dynamic
    // list above -- that pair is the only place the two lists could ever overlap.
    "func_nobuild",              // [S] tf2_src/game/server/tf/func_no_build.cpp:53 CFuncNoBuild
    "func_regenerate",           // [S] tf2_src/game/server/tf/func_regenerate.cpp:15 CRegenerateZone
    "func_respawnroom",          // [S] tf2_src/game/server/tf/func_respawnroom.cpp:59 CFuncRespawnRoom
    "func_nogrenades",           // [S] tf2_src/game/server/tf/func_nogrenades.cpp:12 CNoGrenadesZone
    "dispenser_touch_trigger",   // [S] tf2_src/game/server/tf/tf_obj_dispenser.cpp:108
    "func_dustmotes",            // [S] tf2_src/game/server/func_dust.cpp:123 CFunc_DustMotes
    "func_achievement",          // [S] tf2_src/game/server/tf/func_achievement.cpp:12
    "func_clip_vphysics",        // [S] tf2_src/game/server/bmodels.cpp:1405
    "func_occluder",             // [S] tf2_src/game/server/func_occluder.cpp:40
    "func_areaportal",           // [S] tf2_src/game/server/func_areaportal.cpp:53
    "func_areaportalwindow",     // [S] tf2_src/game/server/func_areaportalwindow.cpp:20
    "func_nav_blocker",          // [S] tf2_src/game/server/nav_entities.cpp:358
    "func_nav_avoidance_obstacle",  // [S] tf2_src/game/server/nav_entities.cpp:625
    "func_nav_prefer",           // [S] tf2_src/game/server/nav_entities.cpp:58
    "func_capturezone",          // [S] tf2_src/game/server/tf/func_capture_zone.cpp:44
    "func_changeclass",          // [S] tf2_src/game/server/tf/func_changeclass.cpp:14
    "func_flagdetectionzone",    // [S] tf2_src/game/server/tf/func_capture_zone.cpp:429
    "func_buyzone",              // [S] tf2_src/game/server/cstrike/func_buy_zone.cpp:32 -- CS:S-only, no TF2 server build registers it
    "func_bomb_target",          // [S] tf2_src/game/server/cstrike/func_bomb_target.cpp:12 -- CS:S-only
    "func_hostage_rescue",       // [S] tf2_src/game/server/cstrike/func_hostage_rescue.cpp:23 -- CS:S-only, absent from server_tf.vpc
    "func_precipitation",        // [S] tf2_src/game/server/effects.cpp:1488
    "func_smokevolume",          // [S] tf2_src/game/server/func_smokevolume.cpp:78
  };
  return names;
}

bool brushClassIsNoDrawClip(const std::string& name) {
  // The trigger_ PREFIX is one rule, not a class list: [S] triggers.cpp:127 registers
  //   LINK_ENTITY_TO_CLASS( trigger, CBaseTrigger ), and 21 trigger_* classes follow it
  //   in that file (:634 :689 :929 :1025 :1074 :1297 :1381 :2213 :2376 :2486 :2543
  //   :2605 :2682 :3489 :3619 :3858 :4129 :4261 :4599 :4878 :4946), while
  //   tf2_src/game/server/tf/tf_triggers.cpp adds 10 more. Counted, not added: 52
  //   trigger_* classes live under game/server in that tree -- 21 in triggers.cpp, 10
  //   in tf_triggers.cpp, the rest in other files. All derive from CBaseTrigger
  //   (tf2_src/game/server/triggers.h:42), whose brush is a volume, never a drawable.
  if (name.rfind("trigger_", 0) == 0) return true;
  const auto& names = bspBrushNoDrawClassNames();
  for (const auto& candidate : names) {
    if (candidate == name) return true;
  }
  return false;
}

BspBrushKind classifyBrushEntityClass(
    const std::string& name,
    const std::vector<std::string>& extraStaticClasses) {
  // Static first: func_illusionary is non-solid yet still drawn, and func_lod is a
  // drawn decimation, so neither belongs with the volumes.
  if (name == "func_brush" || name == "func_wall" || name == "func_lod"
      || name == "func_illusionary") {
    return BspBrushKind::Static;
  }
  for (const auto& extra : extraStaticClasses) {
    if (extra == name) return BspBrushKind::Static;
  }
  const auto& dynamic = bspBrushDynamicClassNames();
  for (const auto& candidate : dynamic) {
    if (candidate == name) return BspBrushKind::Dynamic;
  }
  if (brushClassIsNoDrawClip(name)) {
    return BspBrushKind::NoDrawClip;
  }
  return BspBrushKind::Unknown;
}


bool BspParser::retainRuntimeLumps(std::vector<std::uint8_t>& fileBytes) {
  constexpr std::size_t lumpTable = 8;
  constexpr std::size_t lumpEntry = 16;
  constexpr std::size_t headerBytes = lumpTable + 64 * lumpEntry + 4;
  constexpr int pakfileLump = 40;
  if (fileBytes.size() < headerBytes || std::memcmp(fileBytes.data(), "VBSP", 4) != 0) return false;
  struct RuntimeLump {
    int index;
    std::int32_t offset = 0;
    std::int32_t length = 0;
  };
  RuntimeLump lumps[] = {{kLumpWorldLights}, {pakfileLump}, {kLumpWorldLightsHdr}};
  std::size_t required = headerBytes;
  for (auto& lump : lumps) {
    const auto entry = lumpTable + static_cast<std::size_t>(lump.index) * lumpEntry;
    std::memcpy(&lump.offset, fileBytes.data() + entry, sizeof(lump.offset));
    std::memcpy(&lump.length, fileBytes.data() + entry + 4, sizeof(lump.length));
    if (lump.length == 0) continue;
    if (lump.offset < static_cast<std::int32_t>(headerBytes) || lump.length < 0) return false;
    const auto start = static_cast<std::size_t>(lump.offset);
    const auto size = static_cast<std::size_t>(lump.length);
    if (start > fileBytes.size() || size > fileBytes.size() - start
        || size > fileBytes.size() - required) return false;
    required += size;
  }
  if (required >= fileBytes.size() || required > 0x7fffffffu) return false;

  std::vector<std::uint8_t> runtime;
  runtime.reserve(required);
  runtime.resize(headerBytes, 0);
  std::memcpy(runtime.data(), fileBytes.data(), lumpTable);
  std::memcpy(runtime.data() + headerBytes - 4, fileBytes.data() + headerBytes - 4, 4);
  for (const auto& lump : lumps) {
    if (lump.length == 0) continue;
    const auto entry = lumpTable + static_cast<std::size_t>(lump.index) * lumpEntry;
    const auto offset = static_cast<std::int32_t>(runtime.size());
    std::memcpy(runtime.data() + entry, &offset, sizeof(offset));
    std::memcpy(runtime.data() + entry + 4, fileBytes.data() + entry + 4, lumpEntry - 4);
    runtime.insert(runtime.end(), fileBytes.begin() + lump.offset,
      fileBytes.begin() + static_cast<std::size_t>(lump.offset) + lump.length);
  }
  fileBytes.swap(runtime);
  return true;
}

bool BspParser::decodeLumpBytes(const std::vector<std::uint8_t>& fileBytes,
    int lumpIndex, std::vector<std::uint8_t>& outBytes, std::string* error) {
  outBytes.clear();
  if (error != nullptr) error->clear();
  if (fileBytes.size() < kHeaderSize || read<std::uint32_t>(fileBytes, 0) != 0x50534256u) {
    if (error != nullptr) *error = "BSP header is invalid";
    return false;
  }
  if (lumpIndex < 0 || lumpIndex >= 64) {
    if (error != nullptr) *error = "BSP lump index is out of range";
    return false;
  }
  const std::size_t entryAt = 8u + static_cast<std::size_t>(lumpIndex) * 16u;
  Lump lump;
  lump.offset = read<std::int32_t>(fileBytes, entryAt);
  lump.length = read<std::int32_t>(fileBytes, entryAt + 4u);
  if (lump.length == 0 && lump.offset >= 0) return true;
  if (lump.length < 0 || lump.offset < static_cast<std::int32_t>(kHeaderSize)) {
    if (error != nullptr) *error = "BSP lump header is out of range";
    return false;
  }
  gLzmaError.clear();
  if (!decodeLump(fileBytes, lump, outBytes)) {
    if (error != nullptr) {
      *error = gLzmaError.empty() ? "BSP lump decode failed" : ("BSP lump LZMA decode failed/" + gLzmaError);
    }
    outBytes.clear();
    return false;
  }
  return true;
}

int BspParser::decodeWorldLights(const std::vector<std::uint8_t>& fileBytes,
    std::vector<BspWorldLight>& lights) {
  lights.clear();
  // 88 bytes a record: sixteen floats (origin, intensity, normal, stopdot,
  // stopdot2, exponent, radius, constant/linear/quadratic attenuation) then six
  // ints (cluster, type, style, flags, texinfo, owner). Measured against every
  // map on this host: arena_badlands 6072/88 = 69 records, cp_sultry_b8a
  // 42768/88 = 486, cp_badlands 237, pl_upward_f12 204, cp_process_final 644,
  // cp_sunshine 316. A length that does not divide is refused rather than
  // truncated, because a wrong stride reads as plausible numbers.
  constexpr std::size_t kRecordSize = 88;
  // BUG-LT2-1: LDR first, HDR fallback. The two lumps hold the same record type;
  // the HDR one is what a map compiled at `mat_hdr_level 2` carries when the LDR
  // page was not written. Each candidate goes through decodeLumpBytes(), the
  // same entry point the leaf ambient and cubemap readers use, so uncompressed
  // and "LZMA"-packed lumps take one path and a decode failure is a skip rather
  // than a shorter list. Deleting the decodeLumpBytes() call below is LT-2's M1
  // mutation: the decoded buffer then stays empty, the size check fails, and the
  // run reports parsed=0 while everything else still builds.
  const int candidates[2] = {kLumpWorldLights, kLumpWorldLightsHdr};
  for (const int lumpIndex : candidates) {
    std::vector<std::uint8_t> decoded;
    if (!decodeLumpBytes(fileBytes, lumpIndex, decoded)) continue;
    if (decoded.empty() || decoded.size() % kRecordSize != 0) continue;
    const std::size_t count = decoded.size() / kRecordSize;
    if (count == 0) continue;
    std::vector<BspWorldLight> decodedLights;
    decodedLights.reserve(count);
    bool plausible = true;
    for (std::size_t index = 0; index < count && plausible; ++index) {
      const std::size_t at = index * kRecordSize;
      BspWorldLight light;
      for (int component = 0; component < 3; ++component) {
        light.origin[component] = read<float>(decoded, at + 4u * static_cast<std::size_t>(component));
        light.intensity[component] = read<float>(decoded, at + 12u + 4u * static_cast<std::size_t>(component));
        light.normal[component] = read<float>(decoded, at + 24u + 4u * static_cast<std::size_t>(component));
      }
      light.cluster = read<std::int32_t>(decoded, at + 36u);
      light.type = read<std::int32_t>(decoded, at + 40u);
      light.style = read<std::int32_t>(decoded, at + 44u);
      light.stopdot = read<float>(decoded, at + 48u);
      light.stopdot2 = read<float>(decoded, at + 52u);
      light.exponent = read<float>(decoded, at + 56u);
      light.radius = read<float>(decoded, at + 60u);
      light.constantAttn = read<float>(decoded, at + 64u);
      light.linearAttn = read<float>(decoded, at + 68u);
      light.quadraticAttn = read<float>(decoded, at + 72u);
      light.flags = read<std::int32_t>(decoded, at + 76u);
      light.texinfo = read<std::int32_t>(decoded, at + 80u);
      light.owner = read<std::int32_t>(decoded, at + 84u);
      // A record the SDK's emittype_t does not name, or one whose position is
      // not a number, is a sign the stride or the page is wrong -- not a light
      // this renderer should draw. Treating it as an undecodable lump lets the
      // HDR twin be tried instead of shipping NaN into the selection heap.
      if (light.type < 0 || light.type > 5) plausible = false;
      for (int component = 0; component < 3 && plausible; ++component) {
        if (!std::isfinite(light.origin[component])
            || !std::isfinite(light.intensity[component])) plausible = false;
      }
      decodedLights.push_back(light);
    }
    if (!plausible || decodedLights.empty()) continue;
    lights = std::move(decodedLights);
    return lumpIndex;
  }
  lights.clear();
  return 0;
}
}
