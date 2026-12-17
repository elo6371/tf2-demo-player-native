#include "mod_textures.h"

#include "asset_lookup.h"
#include "vtf_texture.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstring>

namespace tf2::native {
namespace {

std::string toLowerAscii(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  for (unsigned char ch : input) {
    out.push_back(static_cast<char>(std::tolower(ch)));
  }
  return out;
}

bool equalsIgnoreCase(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (std::tolower(static_cast<unsigned char>(a[i])) !=
        std::tolower(static_cast<unsigned char>(b[i]))) {
      return false;
    }
  }
  return true;
}

bool startsWithIgnoreCase(std::string_view text, std::string_view prefix) {
  if (text.size() < prefix.size()) return false;
  return equalsIgnoreCase(text.substr(0, prefix.size()), prefix);
}

bool parseIntStrict(std::string_view text, int& value) {
  if (text.empty()) return false;
  const char* begin = text.data();
  const char* end = text.data() + text.size();
  while (begin < end && std::isspace(static_cast<unsigned char>(*begin))) ++begin;
  while (end > begin && std::isspace(static_cast<unsigned char>(*(end - 1)))) --end;
  if (begin == end) return false;
  int parsed = 0;
  const auto res = std::from_chars(begin, end, parsed);
  if (res.ec != std::errc{} || res.ptr != end) return false;
  value = parsed;
  return true;
}

struct KvToken {
  enum class Kind { String, OpenBrace, CloseBrace };
  Kind kind = Kind::String;
  std::string text;
};

bool tokenizeKeyValues(std::string_view text, std::vector<KvToken>& tokens, std::string* error) {
  std::size_t i = 0;
  if (text.size() >= 3 &&
      static_cast<unsigned char>(text[0]) == 0xEF &&
      static_cast<unsigned char>(text[1]) == 0xBB &&
      static_cast<unsigned char>(text[2]) == 0xBF) {
    i = 3;
  }
  const std::size_t n = text.size();
  while (i < n) {
    const char ch = text[i];
    if (std::isspace(static_cast<unsigned char>(ch))) {
      ++i;
      continue;
    }
    if (ch == '/' && i + 1 < n && text[i + 1] == '/') {
      i += 2;
      while (i < n && text[i] != '\n' && text[i] != '\r') ++i;
      continue;
    }
    if (ch == '{') {
      tokens.push_back(KvToken{KvToken::Kind::OpenBrace, {}});
      ++i;
      continue;
    }
    if (ch == '}') {
      tokens.push_back(KvToken{KvToken::Kind::CloseBrace, {}});
      ++i;
      continue;
    }
    if (ch == '"') {
      ++i;
      std::string val;
      bool closed = false;
      while (i < n) {
        const char c = text[i++];
        if (c == '"') {
          closed = true;
          break;
        }
        if (c == '\\' && i < n) {
          const char next = text[i++];
          if (next == 'n') val.push_back('\n');
          else if (next == 't') val.push_back('\t');
          else val.push_back(next);
        } else {
          val.push_back(c);
        }
      }
      if (!closed) {
        if (error) *error = "unterminated quoted string in mod_textures.txt";
        return false;
      }
      tokens.push_back(KvToken{KvToken::Kind::String, std::move(val)});
      continue;
    }
    std::string val;
    while (i < n) {
      const char c = text[i];
      if (std::isspace(static_cast<unsigned char>(c)) || c == '{' || c == '}' || c == '"') break;
      if (c == '/' && i + 1 < n && text[i + 1] == '/') break;
      val.push_back(c);
      ++i;
    }
    if (!val.empty()) {
      tokens.push_back(KvToken{KvToken::Kind::String, std::move(val)});
    }
  }
  return true;
}

bool skipKvBlock(const std::vector<KvToken>& tokens, std::size_t& pos) {
  if (pos >= tokens.size() || tokens[pos].kind != KvToken::Kind::OpenBrace) return false;
  int depth = 0;
  while (pos < tokens.size()) {
    if (tokens[pos].kind == KvToken::Kind::OpenBrace) {
      ++depth;
    } else if (tokens[pos].kind == KvToken::Kind::CloseBrace) {
      --depth;
      if (depth == 0) {
        ++pos;
        return true;
      }
    }
    ++pos;
  }
  return false;
}

bool parseTextureDataBlock(const std::vector<KvToken>& tokens, std::size_t& pos, ModTextureIndex& out) {
  if (pos >= tokens.size() || tokens[pos].kind != KvToken::Kind::OpenBrace) return false;
  ++pos;
  while (pos < tokens.size()) {
    if (tokens[pos].kind == KvToken::Kind::CloseBrace) {
      ++pos;
      return true;
    }
    if (tokens[pos].kind != KvToken::Kind::String) {
      ++pos;
      continue;
    }
    const std::string entryKey = tokens[pos].text;
    ++pos;
    if (pos >= tokens.size()) break;
    if (tokens[pos].kind == KvToken::Kind::String) {
      ++pos;
      continue;
    }
    if (tokens[pos].kind != KvToken::Kind::OpenBrace) continue;
    ++pos;
    ModTextureEntry entry;
    entry.key = entryKey;
    bool hasX = false;
    bool hasY = false;
    bool hasW = false;
    bool hasH = false;
    while (pos < tokens.size()) {
      if (tokens[pos].kind == KvToken::Kind::CloseBrace) {
        ++pos;
        break;
      }
      if (tokens[pos].kind != KvToken::Kind::String) {
        if (tokens[pos].kind == KvToken::Kind::OpenBrace) {
          if (!skipKvBlock(tokens, pos)) return false;
        } else {
          ++pos;
        }
        continue;
      }
      const std::string field = tokens[pos].text;
      ++pos;
      if (pos >= tokens.size()) break;
      if (tokens[pos].kind == KvToken::Kind::OpenBrace) {
        if (!skipKvBlock(tokens, pos)) return false;
        continue;
      }
      if (tokens[pos].kind != KvToken::Kind::String) continue;
      const std::string value = tokens[pos].text;
      ++pos;
      if (equalsIgnoreCase(field, "dfile")) {
        entry.dfile = value;
      } else if (equalsIgnoreCase(field, "dnegfile")) {
        entry.dnegfile = value;
      } else if (equalsIgnoreCase(field, "x")) {
        hasX = parseIntStrict(value, entry.x);
      } else if (equalsIgnoreCase(field, "y")) {
        hasY = parseIntStrict(value, entry.y);
      } else if (equalsIgnoreCase(field, "width")) {
        hasW = parseIntStrict(value, entry.w);
      } else if (equalsIgnoreCase(field, "height")) {
        hasH = parseIntStrict(value, entry.h);
      }
    }
    if (!entry.dfile.empty() && !entry.dnegfile.empty() &&
        hasX && hasY && hasW && hasH &&
        entry.x >= 0 && entry.y >= 0 && entry.w > 0 && entry.h > 0) {
      const std::string lowerKey = toLowerAscii(entry.key);
      const auto existing = out.byKey.find(lowerKey);
      if (existing != out.byKey.end()) {
        out.entries[existing->second] = std::move(entry);
      } else {
        out.byKey.emplace(lowerKey, out.entries.size());
        out.entries.push_back(std::move(entry));
      }
    } else {
      ++out.skippedEntries;
    }
  }
  return false;
}

std::string slotMapKey(std::string_view key, bool highlighted) {
  std::string k;
  k.reserve(key.size() + 2);
  k.push_back(highlighted ? '1' : '0');
  k.push_back(':');
  k.append(toLowerAscii(key));
  return k;
}

std::uint32_t nextPow2(std::uint32_t v) {
  if (v <= 1) return 1;
  --v;
  v |= v >> 1;
  v |= v >> 2;
  v |= v >> 4;
  v |= v >> 8;
  v |= v >> 16;
  return v + 1;
}

}  // namespace

const ModTextureEntry* ModTextureIndex::find(std::string_view key) const {
  if (key.empty()) return nullptr;
  const auto it = byKey.find(toLowerAscii(key));
  if (it == byKey.end()) return nullptr;
  return &entries[it->second];
}

bool parseModTextures(std::string_view text, ModTextureIndex& out, std::string* error) {
  out = ModTextureIndex{};
  std::vector<KvToken> tokens;
  if (!tokenizeKeyValues(text, tokens, error)) return false;
  if (tokens.empty()) {
    if (error) *error = "empty mod_textures.txt";
    return false;
  }

  std::size_t pos = 0;
  while (pos < tokens.size()) {
    if (tokens[pos].kind != KvToken::Kind::String) {
      if (tokens[pos].kind == KvToken::Kind::OpenBrace) {
        if (!skipKvBlock(tokens, pos)) break;
      } else {
        ++pos;
      }
      continue;
    }
    const std::string key = tokens[pos].text;
    ++pos;
    if (pos >= tokens.size() || tokens[pos].kind != KvToken::Kind::OpenBrace) continue;
    if (equalsIgnoreCase(key, "TextureData")) {
      if (!parseTextureDataBlock(tokens, pos, out)) {
        if (error) *error = "unterminated TextureData block in mod_textures.txt";
        return false;
      }
    } else {
      ++pos;
      while (pos < tokens.size()) {
        if (tokens[pos].kind == KvToken::Kind::CloseBrace) {
          ++pos;
          break;
        }
        if (tokens[pos].kind != KvToken::Kind::String) {
          if (tokens[pos].kind == KvToken::Kind::OpenBrace) {
            if (!skipKvBlock(tokens, pos)) break;
          } else {
            ++pos;
          }
          continue;
        }
        const std::string subKey = tokens[pos].text;
        ++pos;
        if (pos >= tokens.size() || tokens[pos].kind != KvToken::Kind::OpenBrace) continue;
        if (equalsIgnoreCase(subKey, "TextureData")) {
          if (!parseTextureDataBlock(tokens, pos, out)) {
            if (error) *error = "unterminated TextureData block in mod_textures.txt";
            return false;
          }
        } else {
          if (!skipKvBlock(tokens, pos)) break;
        }
      }
    }
  }

  if (out.entries.empty()) {
    if (error) *error = "no valid TextureData entries found in mod_textures.txt";
    return false;
  }
  return true;
}

std::string normalizeModTextureVtfPath(std::string_view fileField) {
  std::string path = toLowerAscii(fileField);
  for (char& ch : path) {
    if (ch == '\\') ch = '/';
  }
  while (!path.empty() && path.front() == '/') {
    path.erase(path.begin());
  }
  if (!startsWithIgnoreCase(path, "materials/")) {
    path.insert(0, "materials/");
  }
  if (path.size() < 4 || path.substr(path.size() - 4) != ".vtf") {
    path.append(".vtf");
  }
  return path;
}

std::string resolveKillIconKey(std::string_view weapon,
                                 std::string_view weaponLogClassname,
                                 int customKill,
                                 const ModTextureIndex& index) {
  const auto tryLookup = [&](std::string_view candidate) -> std::string {
    if (candidate.empty()) return {};
    if (const ModTextureEntry* found = index.find(candidate)) {
      return found->key;
    }
    if (startsWithIgnoreCase(candidate, "d_") && candidate.size() > 2) {
      if (const ModTextureEntry* found = index.find(candidate.substr(2))) {
        return found->key;
      }
    }
    return {};
  };

  if (customKill == 1 || customKill == 51) {
    const std::string candidates[] = {
        weapon.empty() ? std::string{} : std::string(weapon) + "_hs",
        weapon.empty() ? std::string{} : std::string(weapon) + "_headshot",
        weaponLogClassname.empty() ? std::string{} : std::string(weaponLogClassname) + "_hs",
        weaponLogClassname.empty() ? std::string{} : std::string(weaponLogClassname) + "_headshot",
        std::string("headshot"),
    };
    for (const auto& c : candidates) {
      if (auto hit = tryLookup(c); !hit.empty()) return hit;
    }
  } else if (customKill == 2) {
    if (!weapon.empty()) {
      if (auto hit = tryLookup(std::string(weapon) + "_backstab"); !hit.empty()) return hit;
    }
    if (!weaponLogClassname.empty()) {
      if (auto hit = tryLookup(std::string(weaponLogClassname) + "_backstab"); !hit.empty()) return hit;
    }
    if (auto hit = tryLookup("backstab"); !hit.empty()) return hit;
  } else if (customKill == 16) {
    if (auto hit = tryLookup("telefrag"); !hit.empty()) return hit;
  } else if (customKill == 34) {
    if (auto hit = tryLookup("bleed_kill"); !hit.empty()) return hit;
  } else if (customKill == 3) {
    if (auto hit = tryLookup(weapon); !hit.empty()) return hit;
    if (auto hit = tryLookup(weaponLogClassname); !hit.empty()) return hit;
    if (auto hit = tryLookup("flamethrower"); !hit.empty()) return hit;
    if (auto hit = tryLookup("firedeath"); !hit.empty()) return hit;
  }

  if (startsWithIgnoreCase(weapon, "deflect_")) {
    if (auto hit = tryLookup(weapon); !hit.empty()) return hit;
  }
  if (startsWithIgnoreCase(weaponLogClassname, "deflect_")) {
    if (auto hit = tryLookup(weaponLogClassname); !hit.empty()) return hit;
  }

  if (auto hit = tryLookup(weapon); !hit.empty()) return hit;
  if (auto hit = tryLookup(weaponLogClassname); !hit.empty()) return hit;

  if (auto hit = tryLookup("skull"); !hit.empty()) return hit;
  return "skull";
}

const KillIconAtlasSlot* KillIconAtlas::findSlot(std::string_view key, bool highlighted) const {
  const auto it = slots.find(slotMapKey(key, highlighted));
  if (it != slots.end()) return &it->second;
  const auto fallback = slots.find(slotMapKey("skull", highlighted));
  if (fallback != slots.end()) return &fallback->second;
  return nullptr;
}

bool buildKillIconAtlas(const ModTextureIndex& index,
                        const std::vector<std::string>& keys,
                        const AssetStoreChain& chain,
                        KillIconAtlas& out,
                        std::string* error) {
  out = KillIconAtlas{};
  if (index.empty()) {
    if (error) *error = "mod_textures index is empty";
    return false;
  }

  struct DecodedVtf {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::vector<std::uint8_t> rgba;
  };
  std::unordered_map<std::string, DecodedVtf> vtfCache;

  const auto loadVtf = [&](const std::string& vtfPath) -> const DecodedVtf* {
    const auto existing = vtfCache.find(vtfPath);
    if (existing != vtfCache.end()) {
      return existing->second.rgba.empty() ? nullptr : &existing->second;
    }
    DecodedVtf decoded;
    const AssetLookup lookup = chain.lookup(vtfPath);
    if (lookup.found() && !lookup.bytes.empty()) {
      VtfTexture vtf;
      std::string vtfErr;
      if (vtf.parse(lookup.bytes, &vtfErr)) {
        decoded.rgba = vtf.decodeRgba(lookup.bytes, &vtfErr);
        if (!decoded.rgba.empty()) {
          decoded.width = vtf.header().width;
          decoded.height = vtf.header().height;
          ++out.decodedVtfCount;
        }
      }
    }
    const auto inserted = vtfCache.emplace(vtfPath, std::move(decoded)).first;
    return inserted->second.rgba.empty() ? nullptr : &inserted->second;
  };

  struct PendingIcon {
    std::string key;
    bool highlighted = false;
    const ModTextureEntry* entry = nullptr;
    const DecodedVtf* vtf = nullptr;
  };

  std::vector<std::string> uniqueKeys;
  uniqueKeys.reserve(keys.size() + 1);
  const auto addUnique = [&](std::string_view k) {
    if (k.empty()) return;
    const std::string lower = toLowerAscii(k);
    for (const auto& existing : uniqueKeys) {
      if (toLowerAscii(existing) == lower) return;
    }
    uniqueKeys.emplace_back(k);
  };
  addUnique("skull");
  for (const auto& k : keys) addUnique(k);

  std::vector<PendingIcon> pending;
  pending.reserve(uniqueKeys.size() * 2);
  for (const auto& k : uniqueKeys) {
    const ModTextureEntry* entry = index.find(k);
    if (!entry) continue;
    for (bool highlighted : {false, true}) {
      // TF2 mod_textures: dfile (d_images) is light silhouette for dark cards;
      // dnegfile (dneg_images) is dark negative silhouette for light highlighted cards.
      const std::string vtfPath = normalizeModTextureVtfPath(highlighted ? entry->dnegfile : entry->dfile);
      const DecodedVtf* vtf = loadVtf(vtfPath);
      if (!vtf) continue;
      if (static_cast<std::uint32_t>(entry->x + entry->w) > vtf->width ||
          static_cast<std::uint32_t>(entry->y + entry->h) > vtf->height) {
        continue;
      }
      pending.push_back(PendingIcon{entry->key, highlighted, entry, vtf});
    }
  }

  if (pending.empty()) {
    if (error) *error = "no killfeed icon VTFs could be decoded";
    return false;
  }

  constexpr std::uint32_t kAtlasWidth = 1024;
  constexpr std::uint32_t kPad = 2;
  std::uint32_t curX = kPad;
  std::uint32_t curY = kPad;
  std::uint32_t shelfH = 0;

  struct PlacedIcon {
    PendingIcon icon;
    std::uint32_t dstX = 0;
    std::uint32_t dstY = 0;
  };
  std::vector<PlacedIcon> placed;
  placed.reserve(pending.size());

  for (const auto& item : pending) {
    const std::uint32_t iw = static_cast<std::uint32_t>(item.entry->w);
    const std::uint32_t ih = static_cast<std::uint32_t>(item.entry->h);
    if (iw + kPad * 2 > kAtlasWidth) continue;
    if (curX + iw + kPad > kAtlasWidth) {
      curX = kPad;
      curY += shelfH + kPad;
      shelfH = 0;
    }
    placed.push_back(PlacedIcon{item, curX, curY});
    curX += iw + kPad;
    shelfH = (std::max)(shelfH, ih);
  }

  const std::uint32_t requiredH = curY + shelfH + kPad;
  const std::uint32_t atlasH = (std::max)(64u, nextPow2(requiredH));
  out.width = kAtlasWidth;
  out.height = atlasH;
  out.rgba.assign(static_cast<std::size_t>(out.width) * out.height * 4u, 0u);

  const float invW = 1.0f / static_cast<float>(out.width);
  const float invH = 1.0f / static_cast<float>(out.height);
  for (const auto& p : placed) {
    const ModTextureEntry* e = p.icon.entry;
    const DecodedVtf* vtf = p.icon.vtf;
    for (int row = 0; row < e->h; ++row) {
      const std::size_t srcRow = (static_cast<std::size_t>(e->y + row) * vtf->width +
                                  static_cast<std::size_t>(e->x)) * 4u;
      const std::size_t dstRow = (static_cast<std::size_t>(p.dstY + row) * out.width +
                                  static_cast<std::size_t>(p.dstX)) * 4u;
      for (int col = 0; col < e->w; ++col) {
        const std::size_t si = srcRow + static_cast<std::size_t>(col) * 4u;
        const std::size_t di = dstRow + static_cast<std::size_t>(col) * 4u;
        const std::uint8_t a = vtf->rgba[si + 3];
        for (int ch = 0; ch < 3; ++ch) {
          const int c = static_cast<int>(vtf->rgba[si + ch]);
          if (p.icon.highlighted) {
            // Crisp dark charcoal silhouette on cream highlighted card (#EBE2CA).
            out.rgba[di + ch] = static_cast<std::uint8_t>((c * 45) / 100);
          } else {
            // Crisp bright off-white silhouette on dark card (#282420).
            out.rgba[di + ch] = static_cast<std::uint8_t>((std::min)(255, c + ((255 - c) * 65) / 100));
          }
        }
        out.rgba[di + 3] = a;
      }
    }
    KillIconAtlasSlot slot;
    slot.key = e->key;
    slot.highlighted = p.icon.highlighted;
    slot.srcW = e->w;
    slot.srcH = e->h;
    slot.uv[0] = static_cast<float>(p.dstX) * invW;
    slot.uv[1] = static_cast<float>(p.dstY) * invH;
    slot.uv[2] = static_cast<float>(p.dstX + e->w) * invW;
    slot.uv[3] = static_cast<float>(p.dstY + e->h) * invH;
    out.slots.emplace(slotMapKey(e->key, p.icon.highlighted), std::move(slot));
  }
  return !out.slots.empty();
}

}  // namespace tf2::native
