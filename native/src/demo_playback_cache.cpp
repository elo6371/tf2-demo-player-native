#include "demo_playback_cache.h"

#include "entity_snapshot_replay.h"
#include "wearable_instance.h"
#include <Windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <type_traits>

namespace tf2_build_identity {
extern const char kSourceContent[];
}

namespace tf2::native {
namespace {

constexpr std::uint32_t kVersion = 0x33435044;  // DPC3
constexpr std::size_t kMaxElements = 16u * 1024u * 1024u;
using Digest = std::array<std::uint8_t, 32>;

bool hashBytes(const void* bytes, std::size_t length, Digest& digest) {
  if (length > (std::numeric_limits<ULONG>::max)()) return false;
  BCRYPT_ALG_HANDLE algo = nullptr;
  if (BCryptOpenAlgorithmProvider(&algo, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return false;
  const auto status = BCryptHash(algo, nullptr, 0,
    const_cast<PUCHAR>(static_cast<const UCHAR*>(bytes)), static_cast<ULONG>(length),
    digest.data(), static_cast<ULONG>(digest.size()));
  BCryptCloseAlgorithmProvider(algo, 0);
  return status == 0;
}

template<class Archive, class Value>
bool fields(Archive& archive, Value& v) {
  using Type = std::remove_cv_t<Value>;
#include "demo_playback_cache_fields.inc"
}

template<bool Reading>
class CacheArchive {
  template<class T> static constexpr bool scalar =
    std::is_arithmetic_v<T> || std::is_enum_v<T>;

public:
  explicit CacheArchive(std::ofstream& output) : out_(&output) {}
  CacheArchive(std::shared_ptr<const void> mapped, std::size_t length)
      : owner_(std::move(mapped)), cursor_(static_cast<const std::uint8_t*>(owner_.get())),
        remaining_(length), allocationLimit_(std::clamp<std::size_t>(
          length * 4ull, 1024ull * 1024ull * 1024ull, 8ull * 1024ull * 1024ull * 1024ull)) {}

  template<class... T> bool operator()(T&... values) { return (field(values) && ...); }
  std::size_t remaining() const { return remaining_; }

private:
  std::ofstream* out_ = nullptr;
  std::shared_ptr<const void> owner_;
  const std::uint8_t* cursor_ = nullptr;
  std::size_t remaining_ = 0;
  std::size_t allocationLimit_ = 0;
  std::size_t allocation_ = 0;
  unsigned depth_ = 0;
  std::unordered_map<const EntityState*, std::uint32_t> writtenStates_;
  std::vector<std::shared_ptr<const EntityState>> readStates_;

  bool take(std::size_t length, const std::uint8_t*& data) {
    if (length > remaining_) return false;
    data = cursor_;
    cursor_ += length;
    remaining_ -= length;
    return true;
  }

  bool charge(std::size_t count, std::size_t element) {
    // The in-memory maps and strings have per-entry overhead absent from the file.
    if (count > kMaxElements || count > remaining_ || count > (allocationLimit_ - allocation_) / element) {
      std::fprintf(stderr, "playback-cache: allocation rejected count=%zu element=%zu used=%zu remaining=%zu\n",
        count, element, allocation_, remaining_);
      return false;
    }
    allocation_ += count * element;
    return true;
  }

  template<class T> bool bytes(T* data, std::size_t length) {
    if (length == 0) return true;
    if constexpr (Reading) {
      const std::uint8_t* source = nullptr;
      if (!take(length, source)) return false;
      std::memcpy(data, source, length);
      return true;
    } else {
      return static_cast<bool>(out_->write(reinterpret_cast<const char*>(data),
        static_cast<std::streamsize>(length)));
    }
  }

  template<class T> bool field(T& value) {
    using Type = std::remove_cv_t<T>;
    if constexpr (std::is_same_v<Type, bool>) {
      std::uint8_t byte = value ? 1 : 0;
      if (!field(byte) || byte > 1) return false;
      if constexpr (Reading) value = byte != 0;
      return true;
    } else if constexpr (scalar<Type>) {
      return bytes(&value, sizeof(value));
    } else {
      if (depth_ >= 32) return false;
      ++depth_;
      const bool ok = fields(*this, value);
      --depth_;
      return ok;
    }
  }

  template<class T, std::size_t N> bool field(T (&value)[N]) {
    if constexpr (scalar<std::remove_cv_t<T>> && !std::is_same_v<std::remove_cv_t<T>, bool>) {
      return bytes(value, sizeof(value));
    } else {
      for (auto& item : value) if (!field(item)) return false;
      return true;
    }
  }
  template<class T, std::size_t N> bool field(std::array<T, N>& value) {
    for (auto& item : value) if (!field(item)) return false;
    return true;
  }
  template<class T, std::size_t N> bool field(const std::array<T, N>& value) {
    for (const auto& item : value) if (!field(item)) return false;
    return true;
  }
  template<class A, class B> bool field(std::pair<A, B>& value) {
    return (*this)(value.first, value.second);
  }
  template<class A, class B> bool field(const std::pair<A, B>& value) {
    return (*this)(value.first, value.second);
  }

  bool field(std::string& value) {
    std::uint32_t count = 0;
    if (!field(count) || !charge(count, 1)) return false;
    value.resize(count);
    return bytes(value.data(), count);
  }
  bool field(const std::string& value) {
    return value.size() <= kMaxElements && field(static_cast<std::uint32_t>(value.size()))
      && bytes(value.data(), value.size());
  }
  bool field(const std::uint32_t&& value) { return bytes(&value, sizeof(value)); }

  template<class T> bool field(std::vector<T>& value) {
    std::uint32_t count = 0;
    if (!field(count) || !charge(count, sizeof(T))) return false;
    if constexpr (scalar<T> && !std::is_same_v<T, bool>) {
      if (count > remaining_ / sizeof(T)) return false;
      value.resize(count);
      return bytes(value.data(), count * sizeof(T));
    } else {
      value.resize(count);
      for (auto& item : value) if (!field(item)) return false;
      return true;
    }
  }
  template<class T> bool field(const std::vector<T>& value) {
    if (value.size() > kMaxElements || !field(static_cast<std::uint32_t>(value.size()))) return false;
    if constexpr (scalar<T> && !std::is_same_v<T, bool>) {
      return bytes(value.data(), value.size() * sizeof(T));
    } else {
      for (const auto& item : value) if (!field(item)) return false;
      return true;
    }
  }

  template<class Map> bool readMap(Map& value) {
    std::uint32_t count = 0;
    if (!field(count) || !charge(count, sizeof(typename Map::value_type) + 32)) return false;
    for (std::uint32_t i = 0; i < count; ++i) {
      typename Map::key_type key{};
      typename Map::mapped_type item{};
      if (!(*this)(key, item) || !value.emplace(std::move(key), std::move(item)).second) return false;
    }
    return true;
  }
  template<class Map> bool writeMap(const Map& value) {
    if (value.size() > kMaxElements || !field(static_cast<std::uint32_t>(value.size()))) return false;
    for (const auto& [key, item] : value) if (!(*this)(key, item)) return false;
    return true;
  }
  template<class K, class V, class... P> bool field(std::map<K, V, P...>& value) {
    return readMap(value);
  }
  template<class K, class V, class... P> bool field(const std::map<K, V, P...>& value) {
    return writeMap(value);
  }
  template<class K, class V, class... P> bool field(std::unordered_map<K, V, P...>& value) {
    return readMap(value);
  }
  template<class K, class V, class... P> bool field(const std::unordered_map<K, V, P...>& value) {
    return writeMap(value);
  }
  template<class K, class... P> bool field(std::unordered_set<K, P...>& value) {
    std::uint32_t count = 0;
    if (!field(count) || !charge(count, sizeof(K) + 32)) return false;
    for (std::uint32_t i = 0; i < count; ++i) {
      K key{};
      if (!field(key) || !value.emplace(std::move(key)).second) return false;
    }
    return true;
  }
  template<class K, class... P> bool field(const std::unordered_set<K, P...>& value) {
    if (value.size() > kMaxElements || !field(static_cast<std::uint32_t>(value.size()))) return false;
    for (const auto& key : value) if (!field(key)) return false;
    return true;
  }

  bool field(std::shared_ptr<const EntityState>& value) {
    std::uint32_t id = 0;
    if (!field(id)) return false;
    if (id == 0) return true;
    if (id > readStates_.size() + 1) return false;
    if (id == readStates_.size() + 1) {
      if (readStates_.size() == kMaxElements || !charge(1, sizeof(EntityState) + sizeof(value) + 32)) return false;
      auto state = std::make_shared<EntityState>();
      if (!field(*state)) return false;
      readStates_.push_back(std::move(state));
    }
    value = readStates_[id - 1];
    return true;
  }
  bool field(const std::shared_ptr<const EntityState>& value) {
    if (!value) return field(std::uint32_t{0});
    const auto [entry, inserted] = writtenStates_.try_emplace(value.get(),
      static_cast<std::uint32_t>(writtenStates_.size() + 1));
    return entry->second <= kMaxElements && field(entry->second) && (!inserted || field(*value));
  }
  bool field(std::shared_ptr<const ArchivedEntityStates>& value) {
    std::uint32_t length = 0;
    if (!field(length)) return false;
    if (length == 0) return true;
    const std::uint8_t* data = nullptr;
    if (!take(length, data)) return false;
    value = restoreEntityArchive(std::shared_ptr<const void>(owner_, data), length);
    return static_cast<bool>(value);
  }
  bool field(const std::shared_ptr<const ArchivedEntityStates>& value) {
    if (!value) return field(std::uint32_t{0});
    std::uint32_t length = 0;
    const auto data = mapEntityArchiveBytes(*value, length);
    return data && field(length)
      && bytes(static_cast<const std::uint8_t*>(data.get()), length);
  }
};

}  // namespace

bool loadDemoPlaybackCache(const std::filesystem::path& path, std::uint32_t profile,
    DemoNetworkSummary& summary, WearableSlotCapture& wearables) {
  std::size_t length = 0;
  auto mapped = mapPlaybackCacheFile(path, length);
  Digest digest{};
  if (!mapped || length <= digest.size()) return false;
  length -= digest.size();
  if (!hashBytes(mapped.get(), length, digest)
      || std::memcmp(static_cast<const std::uint8_t*>(mapped.get()) + length,
        digest.data(), digest.size()) != 0) return false;

  CacheArchive<true> archive(std::move(mapped), length);
  std::uint32_t version = 0;
  std::uint32_t cachedProfile = 0;
  std::string source;
  if (!archive(version, cachedProfile, source) || version != kVersion || cachedProfile != profile
      || source != tf2_build_identity::kSourceContent) return false;
  DemoNetworkSummary parsed;
  WearableSlotCapture slots;
  if (!archive(parsed, slots.entries) || archive.remaining() != 0 || parsed.packetsScanned == 0
      || parsed.packetServerTickKnown.size() != parsed.packetServerTicks.size()) {
    std::fprintf(stderr, "playback-cache: invalid playback data at byte %zu of %zu\n",
      length - archive.remaining(), length);
    return false;
  }
  initializeRestoredEntityArchives(parsed);
  summary = std::move(parsed);
  wearables = std::move(slots);
  return true;
}

bool saveDemoPlaybackCache(const std::filesystem::path& path, std::uint32_t profile,
    const DemoNetworkSummary& summary, const WearableSlotCapture& wearables) {
  std::error_code error;
  std::filesystem::create_directories(path.parent_path(), error);
  if (error) return false;
  wchar_t temp[MAX_PATH]{};
  if (!GetTempFileNameW(path.parent_path().c_str(), L"tfp", 0, temp)) return false;
  const std::filesystem::path temporary(temp);
  const auto write = [&] {
    std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
    CacheArchive<false> archive(output);
    const auto& optionBits = profile;
    const std::string source(tf2_build_identity::kSourceContent);
    if (!output || !archive(kVersion, optionBits, source, summary, wearables.entries)) return false;
    output.close();
    if (!output) return false;
    Digest digest{};
    {
      std::size_t length = 0;
      const auto mapped = mapPlaybackCacheFile(temporary, length);
      if (!mapped || !hashBytes(mapped.get(), length, digest)) return false;
    }
    std::ofstream trailer(temporary, std::ios::binary | std::ios::app);
    trailer.write(reinterpret_cast<const char*>(digest.data()), digest.size());
    trailer.close();
    return static_cast<bool>(trailer);
  };
  if (write() && MoveFileExW(temp, path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    return true;
  }
  DeleteFileW(temp);
  return false;
}

}  // namespace tf2::native
