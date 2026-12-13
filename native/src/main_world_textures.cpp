#include "main_world_textures.h"

#include "main_internal.h"
#include "vtf_texture.h"
#include "world_material.h"

#include <algorithm>

namespace tf2::native::main_internal {

bool downscaleWorldTile(const std::vector<std::uint8_t>& source, std::uint32_t width,
    std::uint32_t height, std::uint32_t limit, std::vector<std::uint8_t>& out,
    std::uint32_t& outWidth, std::uint32_t& outHeight) {
  outWidth = width;
  outHeight = height;
  if (width > limit || height > limit) {
    const float scale = static_cast<float>(limit) / static_cast<float>(std::max(width, height));
    outWidth = std::max(1u, static_cast<std::uint32_t>(static_cast<float>(width) * scale));
    outHeight = std::max(1u, static_cast<std::uint32_t>(static_cast<float>(height) * scale));
  }
  return resampleRgba(source, width, height, outWidth, outHeight, out);
}

namespace {

// T105 B: the VTF format's own numbering, named. The number alone leaves a reader
// holding the format table in their head to tell "a DXT1 tile came out noisy"
// from "the decoder read the bytes at the wrong stride"; the name is the
// reading. The list is Source's VTF format enumeration, not this decoder's
// private opinion, so the number in the trace and the name beside it are one
// fact.
const char* vtfFormatLabel(std::uint32_t format) {
  switch (format) {
    case 0u: return "RGBA8888";
    case 1u: return "ABGR8888";
    case 2u: return "RGB888";
    case 3u: return "BGR888";
    case 4u: return "RGB565";
    case 5u: return "I8";
    case 6u: return "IA88";
    case 7u: return "P8";
    case 8u: return "A8";
    case 9u: return "RGB888_BLUESCREEN";
    case 10u: return "BGR888_BLUESCREEN";
    case 11u: return "ARGB8888";
    case 12u: return "BGRA8888";
    case 13u: return "DXT1";
    case 14u: return "DXT3";
    case 15u: return "DXT5";
    case 16u: return "BGRX8888";
    case 17u: return "BGR565";
    case 18u: return "BGRX5551";
    case 19u: return "BGRA4444";
    case 20u: return "DXT1_ONEBITALPHA";
    case 21u: return "BGRA5551";
    case 22u: return "UV88";
    case 23u: return "UVWQ8888";
    case 24u: return "RGBA16161616F";
    case 25u: return "RGBA16161616";
    case 26u: return "UVLX8888";
    default: return "unknown";
  }
}

// T105 B: FNV-1a over bytes. Used only to compare two byte buffers this process
// produced, so the hash needs to be cheap and deterministic, not cryptographic.
std::uint32_t tileFillChecksum(const std::vector<std::uint8_t>& bytes) {
  std::uint32_t hash = 2166136261u;
  for (const std::uint8_t value : bytes) {
    hash ^= value;
    hash *= 16777619u;
  }
  return hash;
}

// T105 B: how much of a buffer is near-white and how much is near-black. A glass
// tile that looks like white noise on a dark base has a shape in these two
// numbers -- and if the SOURCE decode already carries them, the noise is in the
// asset rather than in the fill.
void tileFillExtremes(const std::vector<std::uint8_t>& rgba, std::size_t& bright, std::size_t& dark) {
  bright = 0;
  dark = 0;
  for (std::size_t at = 0; at + 3 < rgba.size(); at += 4) {
    const std::uint32_t luma = (static_cast<std::uint32_t>(rgba[at]) * 77u
      + static_cast<std::uint32_t>(rgba[at + 1]) * 150u
      + static_cast<std::uint32_t>(rgba[at + 2]) * 29u) >> 8;
    if (luma >= 200u) ++bright;
    else if (luma < 24u) ++dark;
  }
}

}  // namespace

// T105 B: the tile-fill reading, one line per fetched material.
//
// The aggregate material-fetch ledger says how many materials got a tile; it
// cannot say which mip, which format, or whether the tile holds the pixels the
// decoder returned. This does, and it answers the question a noisy material
// raises without a third-party decoder: the same VTF bytes are decoded AGAIN by
// the product's own decoder and the same downscale is run again, so
// `agreeDecode`/`agreeTile` compare the fill against a fresh run of the code
// under test, not against a second implementation that could disagree for its
// own reasons. `decodedBright`/`decodedDark` are measured on the SOURCE decode:
// when they are non-zero the speckle is in the asset, and no fill change can
// remove it.
void traceWorldTileFill(const std::string& materialName, const std::string& vmtPath,
    const std::string& vtfPath, const std::string& vtfStore,
    const tf2::native::VtfTexture& texture, const std::vector<std::uint8_t>& bytes,
    const std::vector<std::uint8_t>& decoded, const std::vector<std::uint8_t>& tile,
    std::uint32_t tileWidth, std::uint32_t tileHeight, std::uint32_t tileExtent) {
  const tf2::native::VtfHeader& header = texture.header();
  const std::vector<std::uint8_t> redecode = texture.decodeRgba(bytes);
  std::vector<std::uint8_t> retile;
  UINT retileWidth = header.width;
  UINT retileHeight = header.height;
  const bool retileOk = !redecode.empty()
    && downscaleWorldTile(redecode, header.width, header.height, tileExtent, retile, retileWidth, retileHeight);
  std::size_t decodedBright = 0;
  std::size_t decodedDark = 0;
  std::size_t tileBright = 0;
  std::size_t tileDark = 0;
  tileFillExtremes(decoded, decodedBright, decodedDark);
  tileFillExtremes(tile, tileBright, tileDark);
  const std::uint32_t decodedChecksum = tileFillChecksum(decoded);
  const std::uint32_t redecodeChecksum = tileFillChecksum(redecode);
  const std::uint32_t tileChecksum = tileFillChecksum(tile);
  const std::uint32_t retileChecksum = retileOk ? tileFillChecksum(retile) : 0u;
  // T105 B (lead's mip follow-up): name the mip. decodeRgba always decodes the TOP
  // mip of the chain, so decodeMip=0 answers "which mip produced these pixels"; the
  // tile is that decode box-downscaled to the configured extent, so mipEquiv names
  // the mip LEVEL the tile now corresponds to (0 = the tile is mip 0; 2 = the fill
  // threw away two halvings before the sampler ever saw it). Glass at
  // $transform scale 4 4 rotate 45 has high uv density, so a tile that starts life
  // mip-equivalent-2 is a plausible source of speckle even with correct bytes: the
  // tile kept a coarser level than the sampling density asked for. downscale=WxH is
  // the integer ratio src/tile that produced that level, or 1x1 when no downscale
  // ran. -- prints 0 remainders as exact ratios; a non-power-of-two ratio prints
  // mipEquiv=-1 because it is not a mip level, it is a resample.
  const UINT tileRatioWidth = tileWidth > 0u ? (header.width + tileWidth / 2u) / tileWidth : 1u;
  const UINT tileRatioHeight = tileHeight > 0u ? (header.height + tileHeight / 2u) / tileHeight : 1u;
  int tileMipEquivalent = -1;
  if (tileRatioWidth >= 1u && tileRatioWidth == tileRatioHeight) {
    UINT power = tileRatioWidth;
    int level = 0;
    bool exact = true;
    while (power > 1u) {
      if ((power & 1u) != 0u) { exact = false; break; }
      power >>= 1u;
      ++level;
    }
    if (exact) tileMipEquivalent = level;
  }
  traceFmt("gpu: world tile-fill material=%s vmt=%s vtf=%s store=%s format=%u(%s) mips=%u"
    " decodeMip=0 mipEquiv=%d downscale=%ux%u src=%dx%d"
    " decodedBytes=%zu decodedChecksum=%08x redecodeChecksum=%08x"
    " redecodedBytes=%zu tile=%ux%u tileBytes=%zu tileChecksum=%08x retileChecksum=%08x"
    " agreeDecode=%d agreeTile=%d decodedBright=%zu decodedDark=%zu"
    " tileBright=%zu tileDark=%zu",
    materialName.c_str(), vmtPath.empty() ? "-" : vmtPath.c_str(),
    vtfPath.empty() ? "-" : vtfPath.c_str(), vtfStore.empty() ? "-" : vtfStore.c_str(),
    header.format, vtfFormatLabel(header.format), static_cast<unsigned>(header.mipCount),
    tileMipEquivalent, static_cast<unsigned>(tileRatioWidth), static_cast<unsigned>(tileRatioHeight),
    static_cast<int>(header.width), static_cast<int>(header.height), decoded.size(),
    decodedChecksum, redecodeChecksum, redecode.size(),
    static_cast<unsigned>(tileWidth), static_cast<unsigned>(tileHeight), tile.size(),
    tileChecksum, retileChecksum,
    redecode.size() == decoded.size() && redecodeChecksum == decodedChecksum ? 1 : 0,
    retileOk && retile.size() == tile.size() && retileChecksum == tileChecksum ? 1 : 0,
    decodedBright, decodedDark, tileBright, tileDark);
}

}  // namespace tf2::native::main_internal
