#include "demo_playback_cache.h"

#include "entity_snapshot_replay.h"
#include "wearable_instance.h"
#include <Windows.h>
#include <bcrypt.h>
#include <compressapi.h>
#pragma comment(lib, "Cabinet.lib")

#include <algorithm>
#include <array>
#include <atomic>
#include <thread>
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

constexpr std::uint32_t kVersion = 0x39435044;  // DPC9 (+ PlayerAnimEventSample.weaponEntity)
constexpr std::uint32_t kContainerMagic = 0x39435044;  // DPC9
constexpr std::size_t kChunkBytes = 1024u * 1024u;
constexpr std::uint64_t kMaxDecompressedBytes = 1024ull * 1024ull * 1024ull;
constexpr std::uint64_t kCacheMaxTotalBytes = 512ull * 1024ull * 1024ull;
constexpr std::uint64_t kCacheTargetBytes = 400ull * 1024ull * 1024ull;
constexpr std::size_t kMaxElements = 16u * 1024u * 1024u;
using Digest = std::array<std::uint8_t, 32>;

// Parse slot byte boundaries [start, end) of a writeStatesToWriter checkpoint blob.
// Matches demo_header_entity.cpp writeArchiveState / writeArchiveProperty layout bit-for-bit.
struct ArchiveBlobCursor {
  const std::uint8_t* ptr = nullptr;
  std::size_t rem = 0;
  bool skip(std::size_t n) {
    if (n > rem) return false;
    ptr += n; rem -= n; return true;
  }
  template<class T> bool read(T& out) {
    if (sizeof(T) > rem) return false;
    std::memcpy(&out, ptr, sizeof(T));
    ptr += sizeof(T); rem -= sizeof(T); return true;
  }
};

bool skipArchivePropBlob(ArchiveBlobCursor& c, unsigned depth = 0) {
  std::uint8_t type = 0, fields = 0;
  std::int32_t tick = 0;
  if (depth > 16u || !c.read(type) || !c.read(tick) || !c.read(fields) || (fields & 0xC0u) != 0u) return false;
  if ((fields & 1u) && !c.skip(8)) return false;   // ArchiveInt (int64)
  if ((fields & 2u) && !c.skip(4)) return false;   // ArchiveX
  if ((fields & 4u) && !c.skip(4)) return false;   // ArchiveY
  if ((fields & 8u) && !c.skip(4)) return false;   // ArchiveZ
  if (fields & 16u) {
    std::uint32_t len = 0;
    if (!c.read(len) || !c.skip(len)) return false;
  }
  if (fields & 32u) {
    std::uint32_t cnt = 0;
    if (!c.read(cnt) || cnt > 65536u) return false;
    for (std::uint32_t i = 0; i < cnt; ++i) {
      if (!skipArchivePropBlob(c, depth + 1u)) return false;
    }
  }
  return true;
}

bool parseCheckpointSlotSpans(const std::uint8_t* data, std::size_t length,
    std::array<std::pair<std::uint32_t, std::uint32_t>, 2048>& spansOut) {
  ArchiveBlobCursor c{data, length};
  std::uint32_t slots = 0;
  if (!c.read(slots) || slots != 2048u) return false;
  for (std::size_t slot = 0; slot < 2048u; ++slot) {
    const auto begin = static_cast<std::uint32_t>(c.ptr - data);
    std::int32_t classId = 0;
    std::uint32_t propCount = 0;
    if (!c.read(classId) || !c.read(propCount) || propCount > 65536u) return false;
    for (std::uint32_t pi = 0; pi < propCount; ++pi) {
      std::uint32_t keyLen = 0;
      if (!c.read(keyLen) || !c.skip(keyLen) || !skipArchivePropBlob(c, 0u)) return false;
    }
    const auto end = static_cast<std::uint32_t>(c.ptr - data);
    spansOut[slot] = {begin, end};
  }
  return c.rem == 0u;
}

bool validateDeltasBlob(const std::uint8_t* data, std::size_t length) {
  ArchiveBlobCursor c{data, length};
  while (true) {
    std::int32_t tick = 0;
    if (!c.read(tick)) return false;
    if (tick == -1) return c.rem == 0u;
    std::uint16_t entIdx = 0;
    std::uint8_t flags = 0;
    if (!c.read(entIdx) || !c.read(flags) || (flags & 0xF8u) != 0u) return false;
    if (flags & 3u) continue;
    if (flags & 4u) {
      std::int32_t classId = 0;
      std::uint32_t propCount = 0;
      if (!c.read(classId) || !c.read(propCount) || propCount > 65536u) return false;
      for (std::uint32_t pi = 0; pi < propCount; ++pi) {
        std::uint32_t keyLen = 0;
        if (!c.read(keyLen) || !c.skip(keyLen) || !skipArchivePropBlob(c, 0u)) return false;
      }
      continue;
    }
    std::int32_t classId = 0;
    std::uint32_t changes = 0;
    if (!c.read(classId) || !c.read(changes) || changes > 65536u) return false;
    for (std::uint32_t ci = 0; ci < changes; ++ci) {
      std::uint32_t propIdx = 0;
      if (!c.read(propIdx) || !skipArchivePropBlob(c, 0u)) return false;
    }
  }
}

std::uint8_t canonicalArchivePropFields(std::uint8_t type) {
  switch (type) {
    case 0u: return 1u;
    case 1u: return 2u;
    case 2u: return 14u;
    case 3u: return 6u;
    case 4u: return 16u;
    case 5u: return 32u;
    default: return 0xFFu;
  }
}

template<class T>
void appendRaw(std::vector<std::uint8_t>& out, const T& val) {
  const auto* ptr = reinterpret_cast<const std::uint8_t*>(&val);
  out.insert(out.end(), ptr, ptr + sizeof(T));
}

class CompressedChunkWriter {
public:
  static constexpr std::size_t kBatchChunks = 8u;
  CompressedChunkWriter(std::ofstream& output, std::uint32_t profile) : out_(output) {
    buf_.reserve(kChunkBytes);
    const std::uint32_t magic = kContainerMagic;
    const std::uint64_t zeroSize = 0;
    out_.write(reinterpret_cast<const char*>(&magic), sizeof(magic));
    out_.write(reinterpret_cast<const char*>(&profile), sizeof(profile));
    out_.write(reinterpret_cast<const char*>(&zeroSize), sizeof(zeroSize));
    ok_ = static_cast<bool>(out_);
  }
  bool write(const void* data, std::size_t length) {
    if (!ok_) return false;
    const auto* p = static_cast<const std::uint8_t*>(data);
    while (length > 0) {
      const std::size_t space = kChunkBytes - buf_.size();
      const std::size_t take = (std::min)(space, length);
      buf_.insert(buf_.end(), p, p + take);
      p += take;
      length -= take;
      totalRaw_ += take;
      if (buf_.size() == kChunkBytes) {
        pending_.push_back(std::move(buf_));
        buf_.clear();
        buf_.reserve(kChunkBytes);
        if (pending_.size() >= kBatchChunks && !flushBatch()) return false;
      }
    }
    return true;
  }
  std::uint64_t totalRaw() const { return totalRaw_; }
  bool finish() {
    if (!ok_) return false;
    if (!buf_.empty()) {
      pending_.push_back(std::move(buf_));
      buf_.clear();
    }
    if (!pending_.empty() && !flushBatch()) return false;
    out_.seekp(8, std::ios::beg);
    out_.write(reinterpret_cast<const char*>(&totalRaw_), sizeof(totalRaw_));
    out_.seekp(0, std::ios::end);
    ok_ = static_cast<bool>(out_);
    return ok_;
  }
private:
  bool flushBatch() {
    const std::size_t n = pending_.size();
    if (n == 0) return true;
    std::vector<std::vector<std::uint8_t>> comp(n);
    std::vector<std::uint32_t> compLens(n, 0);
    auto compressOne = [&](std::size_t i) {
      COMPRESSOR_HANDLE h = nullptr;
      if (!CreateCompressor(COMPRESS_ALGORITHM_XPRESS_HUFF, nullptr, &h) || !h) return;
      SIZE_T outSize = 0;
      const auto& raw = pending_[i];
      if (!Compress(h, raw.data(), raw.size(), nullptr, 0, &outSize)
          && GetLastError() == ERROR_INSUFFICIENT_BUFFER && outSize > 0) {
        comp[i].resize(outSize);
        SIZE_T written = 0;
        if (Compress(h, raw.data(), raw.size(), comp[i].data(), comp[i].size(), &written)
            && written > 0 && written < raw.size()) {
          compLens[i] = static_cast<std::uint32_t>(written);
        }
      }
      CloseCompressor(h);
    };
    if (n == 1) {
      compressOne(0);
    } else {
      std::vector<std::thread> workers;
      workers.reserve(n);
      for (std::size_t i = 0; i < n; ++i) workers.emplace_back(compressOne, i);
      for (auto& w : workers) w.join();
    }
    for (std::size_t i = 0; i < n; ++i) {
      const auto rawLen = static_cast<std::uint32_t>(pending_[i].size());
      const auto compLen = compLens[i];
      out_.write(reinterpret_cast<const char*>(&rawLen), sizeof(rawLen));
      out_.write(reinterpret_cast<const char*>(&compLen), sizeof(compLen));
      if (compLen > 0) {
        out_.write(reinterpret_cast<const char*>(comp[i].data()), compLen);
      } else {
        out_.write(reinterpret_cast<const char*>(pending_[i].data()), rawLen);
      }
    }
    pending_.clear();
    ok_ = static_cast<bool>(out_);
    return ok_;
  }
  std::ofstream& out_;
  std::vector<std::uint8_t> buf_;
  std::vector<std::vector<std::uint8_t>> pending_;
  std::uint64_t totalRaw_ = 0;
  bool ok_ = false;
};
}  // namespace

void pruneDemoCacheDirectory(const std::filesystem::path& dir, const std::filesystem::path& keepPath) {
  std::error_code ec;
  struct Entry {
    std::filesystem::path path;
    std::uint64_t size = 0;
    std::filesystem::file_time_type mtime{};
  };
  std::vector<Entry> entries;
  std::uint64_t total = 0;
  const std::wstring keepName = keepPath.filename().wstring();
  const std::wstring keepSha = keepName.size() >= 64 ? keepName.substr(0, 64) : keepName;
  std::filesystem::directory_iterator it(dir, ec);
  const std::filesystem::directory_iterator end;
  for (; !ec && it != end; it.increment(ec)) {
    std::error_code entryEc;
    if (!it->is_regular_file(entryEc) || entryEc) continue;
    const std::wstring ext = it->path().extension().wstring();
    if (ext == L".playback") {
      std::error_code rmEc;
      std::filesystem::remove(it->path(), rmEc);
      continue;
    }
    if (ext != L".analysis") continue;
    const auto sz = it->file_size(entryEc);
    if (entryEc) continue;
    const auto mt = it->last_write_time(entryEc);
    if (entryEc) continue;
    total += sz;
    const std::wstring itName = it->path().filename().wstring();
    if (it->path() == keepPath || (!keepSha.empty() && itName.rfind(keepSha, 0) == 0)) continue;
    entries.push_back({it->path(), sz, mt});
  }
  if (total <= kCacheMaxTotalBytes) return;
  std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
    return a.mtime < b.mtime;
  });
  for (const auto& e : entries) {
    if (total <= kCacheTargetBytes) break;
    std::error_code rmEc;
    if (std::filesystem::remove(e.path, rmEc) && !rmEc) {
      total = total >= e.size ? total - e.size : 0;
    }
  }
}

namespace {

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

struct ChunkDesc {
  std::size_t inOffset = 0;
  std::size_t outOffset = 0;
  std::uint32_t rawLen = 0;
  std::uint32_t compLen = 0;
};

// Sliding 8-chunk parallel decompressor so loading a large playback cache keeps
// peak memory at ~8 MB instead of pre-allocating up to 1 GB contiguously.
class ChunkStreamReader {
public:
  static constexpr std::size_t kBatchChunks = 8u;
  ChunkStreamReader(std::shared_ptr<const void> mapped, const std::uint8_t* src,
      std::vector<ChunkDesc> chunks, std::uint64_t totalRaw)
      : owner_(std::move(mapped)), src_(src), chunks_(std::move(chunks)), totalRaw_(totalRaw) {}

  std::size_t remaining() const {
    return totalRaw_ >= consumed_ ? static_cast<std::size_t>(totalRaw_ - consumed_) : 0u;
  }

  bool readInto(void* dst, std::size_t length) {
    if (length == 0u) return true;
    if (length > remaining()) return false;
    auto* out = static_cast<std::uint8_t*>(dst);
    while (length > 0u) {
      if (!ensureCurrentChunk()) return false;
      const auto& cur = batchBufs_[curInBatch_];
      const std::size_t avail = cur.size() - curOffset_;
      const std::size_t copyN = (std::min)(avail, length);
      std::memcpy(out, cur.data() + curOffset_, copyN);
      out += copyN;
      length -= copyN;
      curOffset_ += copyN;
      consumed_ += copyN;
      if (curOffset_ == cur.size()) {
        ++curInBatch_;
        curOffset_ = 0u;
      }
    }
    return true;
  }

private:
  bool ensureCurrentChunk() {
    if (curInBatch_ < batchCount_) return true;
    if (nextChunkIdx_ >= chunks_.size()) return false;
    const std::size_t count = (std::min)(kBatchChunks, chunks_.size() - nextChunkIdx_);
    batchBufs_.resize(count);
    const unsigned hw = std::thread::hardware_concurrency();
    const std::size_t workerCount = (std::max)(std::size_t{1},
        (std::min)(count, static_cast<std::size_t>(hw > 0 ? (std::min)(hw, 8u) : 4u)));
    std::atomic<std::size_t> localNext{0};
    std::atomic<bool> ok{true};
    const std::size_t baseIdx = nextChunkIdx_;
    auto workerFn = [&]() {
      DECOMPRESSOR_HANDLE h = nullptr;
      if (!CreateDecompressor(COMPRESS_ALGORITHM_XPRESS_HUFF, nullptr, &h) || !h) {
        ok.store(false, std::memory_order_relaxed);
        return;
      }
      while (ok.load(std::memory_order_relaxed)) {
        const std::size_t local = localNext.fetch_add(1, std::memory_order_relaxed);
        if (local >= count) break;
        const auto& c = chunks_[baseIdx + local];
        auto& dst = batchBufs_[local];
        dst.resize(c.rawLen);
        if (c.compLen == 0u) {
          std::memcpy(dst.data(), src_ + c.inOffset, c.rawLen);
        } else {
          SIZE_T written = 0;
          if (!Decompress(h, src_ + c.inOffset, c.compLen, dst.data(), c.rawLen, &written)
              || written != c.rawLen) {
            ok.store(false, std::memory_order_relaxed);
            break;
          }
        }
      }
      CloseDecompressor(h);
    };
    if (workerCount == 1u) {
      workerFn();
    } else {
      std::vector<std::thread> workers;
      workers.reserve(workerCount);
      for (std::size_t i = 0; i < workerCount; ++i) workers.emplace_back(workerFn);
      for (auto& w : workers) w.join();
    }
    if (!ok.load(std::memory_order_relaxed)) return false;
    nextChunkIdx_ += count;
    batchCount_ = count;
    curInBatch_ = 0u;
    curOffset_ = 0u;
    return true;
  }

  std::shared_ptr<const void> owner_;
  const std::uint8_t* src_ = nullptr;
  std::vector<ChunkDesc> chunks_;
  std::uint64_t totalRaw_ = 0u;
  std::uint64_t consumed_ = 0u;
  std::vector<std::vector<std::uint8_t>> batchBufs_;
  std::size_t nextChunkIdx_ = 0u;
  std::size_t batchCount_ = 0u;
  std::size_t curInBatch_ = 0u;
  std::size_t curOffset_ = 0u;
};

template<bool Reading>
class CacheArchive {
  template<class T> static constexpr bool scalar =
    std::is_arithmetic_v<T> || std::is_enum_v<T>;

public:
  explicit CacheArchive(CompressedChunkWriter& output) : out_(&output) {}
  explicit CacheArchive(ChunkStreamReader& stream)
      : stream_(&stream), allocationLimit_(std::clamp<std::size_t>(
          stream.remaining() * 4ull, 1024ull * 1024ull * 1024ull, 8ull * 1024ull * 1024ull * 1024ull)) {}

  template<class... T> bool operator()(T&... values) { return (field(values) && ...); }
  std::size_t remaining() const { return stream_ ? stream_->remaining() : 0u; }

private:
  CompressedChunkWriter* out_ = nullptr;
  ChunkStreamReader* stream_ = nullptr;
  std::size_t allocationLimit_ = 0;
  std::size_t allocation_ = 0;
  unsigned depth_ = 0;
  std::unordered_map<const EntityState*, std::uint32_t> writtenStates_;
  std::vector<std::shared_ptr<const EntityState>> readStates_;
  std::unordered_map<const ArchivedEntityStates*, std::uint32_t> writtenArchives_;
  std::vector<std::shared_ptr<const ArchivedEntityStates>> readArchives_;
  std::array<std::vector<std::uint8_t>, 2048> prevCheckpointSlots_;
  bool hasPrevCheckpoint_ = false;
  std::unordered_map<std::string, std::uint32_t> writtenStrings_;
  std::vector<std::string> readStrings_;
  std::int32_t lastEventTick_ = 0;
  std::uint32_t lastEventPacket_ = 0;
  std::int32_t currentEventTick_ = -1;
  std::int32_t lastTransformTick_ = 0;

public:
  std::uint64_t rawBytesWritten() const { return out_ ? out_->totalRaw() : 0ull; }
  std::int32_t& lastEventTick() { return lastEventTick_; }
  std::uint32_t& lastEventPacket() { return lastEventPacket_; }
  std::int32_t& currentEventTick() { return currentEventTick_; }
  std::int32_t& lastTransformTick() { return lastTransformTick_; }

  bool writeVarUint(std::uint32_t v) {
    std::uint8_t buf[5];
    std::size_t n = 0;
    while (v >= 0x80u) {
      buf[n++] = static_cast<std::uint8_t>((v & 0x7Fu) | 0x80u);
      v >>= 7;
    }
    buf[n++] = static_cast<std::uint8_t>(v);
    return bytes(buf, n);
  }
  bool readVarUint(std::uint32_t& out) {
    out = 0;
    for (unsigned shift = 0; shift < 35; shift += 7) {
      std::uint8_t b = 0;
      if (!field(b)) return false;
      out |= static_cast<std::uint32_t>(b & 0x7Fu) << shift;
      if ((b & 0x80u) == 0u) return true;
    }
    return false;
  }
  bool writeVarSint(std::int32_t v) {
    const auto u = (static_cast<std::uint32_t>(v) << 1) ^ static_cast<std::uint32_t>(v >> 31);
    return writeVarUint(u);
  }
  bool readVarSint(std::int32_t& out) {
    std::uint32_t u = 0;
    if (!readVarUint(u)) return false;
    out = static_cast<std::int32_t>((u >> 1) ^ (~(u & 1u) + 1u));
    return true;
  }
  bool writeInternedString(const std::string& str) {
    const auto [it, inserted] = writtenStrings_.try_emplace(str, static_cast<std::uint32_t>(writtenStrings_.size() + 1u));
    if (!writeVarUint(inserted ? 0u : it->second)) return false;
    return !inserted || field(str);
  }
  bool readInternedString(std::string& out) {
    std::uint32_t id = 0;
    if (!readVarUint(id)) return false;
    if (id == 0u) {
      if (!field(out)) return false;
      if (readStrings_.size() >= kMaxElements) return false;
      readStrings_.push_back(out);
      return true;
    }
    if (id > readStrings_.size()) { std::fprintf(stderr, "DIAG: bad str id=%u size=%zu\n", id, readStrings_.size()); return false; }
    out = readStrings_[id - 1u];
    return true;
  }
private:

  bool readAppend(std::vector<std::uint8_t>& out, std::size_t length) {
    if (length == 0u) return true;
    if (!stream_ || length > stream_->remaining()) return false;
    const std::size_t prev = out.size();
    out.resize(prev + length);
    return stream_->readInto(out.data() + prev, length);
  }

  bool charge(std::size_t count, std::size_t element) {
    // The in-memory maps and strings have per-entry overhead absent from the file.
    const std::size_t rem = remaining();
    if (count > kMaxElements || count > rem || count > (allocationLimit_ - allocation_) / element) {
      std::fprintf(stderr, "playback-cache: allocation rejected count=%zu element=%zu used=%zu remaining=%zu\n",
        count, element, allocation_, rem);
      return false;
    }
    allocation_ += count * element;
    return true;
  }

  template<class T> bool bytes(T* data, std::size_t length) {
    if (length == 0) return true;
    if constexpr (Reading) {
      return stream_ && stream_->readInto(data, length);
    } else {
      return out_->write(data, length);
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
  bool field(const std::uint8_t&& value) { return bytes(&value, sizeof(value)); }

  template<class T> bool field(std::vector<T>& value) {
    std::uint32_t count = 0;
    if (!field(count) || !charge(count, sizeof(T))) return false;
    if constexpr (scalar<T> && !std::is_same_v<T, bool>) {
      if (count > remaining() / sizeof(T)) return false;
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
      if (!(*this)(key, item)) return false; if (!value.emplace(std::move(key), std::move(item)).second) return false;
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
    if (id > readStates_.size() + 1) { std::fprintf(stderr, "DIAG: bad state id=%u size=%zu\n", id, readStates_.size()); return false; }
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
  bool writeCompactArchiveProp(ArchiveBlobCursor& c, std::int32_t ctxTick, unsigned depth = 0) {
    std::uint8_t type = 0, fields = 0;
    std::int32_t tick = 0;
    if (depth > 16u || !c.read(type) || !c.read(tick) || !c.read(fields) || (fields & 0xC0u) != 0u) return false;
    std::int64_t iv = 0;
    if ((fields & 1u) && !c.read(iv)) return false;
    std::uint8_t tickMode = 2u;
    if (tick == -1) tickMode = 0u;
    else if (ctxTick != -1 && tick == ctxTick) tickMode = 1u;
    std::uint8_t intEnc = 0u;
    if (fields & 1u) {
      if (iv >= -128 && iv <= 127) intEnc = 1u;
      else if (iv >= (std::numeric_limits<std::int32_t>::min)() && iv <= (std::numeric_limits<std::int32_t>::max)()) intEnc = 2u;
    }
    const std::uint8_t canon = canonicalArchivePropFields(type);
    if (type <= 5u && fields == canon) {
      const auto b0 = static_cast<std::uint8_t>((type & 7u) | (tickMode << 3) | (intEnc << 5));
      if (!field(b0)) return false;
    } else if (type <= 5u && fields == 0u) {
      const auto b0 = static_cast<std::uint8_t>((type & 7u) | (tickMode << 3) | (3u << 5));
      if (!field(b0)) return false;
    } else {
      const auto b0 = static_cast<std::uint8_t>(0x80u | (type & 7u) | (tickMode << 3) | (intEnc << 5));
      if (!field(b0) || !field(fields)) return false;
    }
    if (tickMode == 2u && !writeVarSint(tick)) return false;
    if (fields & 1u) {
      if (intEnc == 1u) {
        const auto i8 = static_cast<std::int8_t>(iv);
        if (!field(i8)) return false;
      } else if (intEnc == 2u) {
        if (!writeVarSint(static_cast<std::int32_t>(iv))) return false;
      } else {
        if (!field(iv)) return false;
      }
    }
    const std::size_t fbytes = ((fields & 2u) ? 4u : 0u) + ((fields & 4u) ? 4u : 0u) + ((fields & 8u) ? 4u : 0u);
    if (fbytes > 0u) {
      if (fbytes > c.rem || !bytes(c.ptr, fbytes)) return false;
      c.ptr += fbytes; c.rem -= fbytes;
    }
    if (fields & 16u) {
      std::uint32_t slen = 0;
      if (!c.read(slen) || slen > c.rem) return false;
      if (!writeVarUint(slen) || !bytes(c.ptr, slen)) return false;
      c.ptr += slen; c.rem -= slen;
    }
    if (fields & 32u) {
      std::uint32_t cnt = 0;
      if (!c.read(cnt) || cnt > 65536u || !writeVarUint(cnt)) return false;
      for (std::uint32_t i = 0; i < cnt; ++i) {
        if (!writeCompactArchiveProp(c, ctxTick, depth + 1u)) return false;
      }
    }
    return true;
  }

  bool readCompactArchiveProp(std::vector<std::uint8_t>& out, std::int32_t ctxTick, unsigned depth = 0) {
    if (depth > 16u) return false;
    std::uint8_t b0 = 0;
    if (!field(b0)) return false;
    const std::uint8_t type = b0 & 7u;
    const std::uint8_t tickMode = (b0 >> 3) & 3u;
    const std::uint8_t intEnc = (b0 >> 5) & 3u;
    std::uint8_t fields = 0u;
    if (b0 & 0x80u) {
      if (!field(fields) || (fields & 0xC0u) != 0u) return false;
    } else if (intEnc == 3u) {
      fields = 0u;
    } else {
      fields = canonicalArchivePropFields(type);
      if (fields == 0xFFu) return false;
    }
    std::int32_t tick = -1;
    if (tickMode == 1u) tick = ctxTick;
    else if (tickMode == 2u) { if (!readVarSint(tick)) return false; }
    else if (tickMode != 0u) return false;
    appendRaw(out, type);
    appendRaw(out, tick);
    appendRaw(out, fields);
    if (fields & 1u) {
      std::int64_t iv = 0;
      if (intEnc == 1u) {
        std::int8_t i8 = 0;
        if (!field(i8)) return false;
        iv = i8;
      } else if (intEnc == 2u) {
        std::int32_t i32 = 0;
        if (!readVarSint(i32)) return false;
        iv = i32;
      } else if (intEnc == 0u) {
        if (!field(iv)) return false;
      } else {
        return false;
      }
      appendRaw(out, iv);
    }
    const std::size_t fbytes = ((fields & 2u) ? 4u : 0u) + ((fields & 4u) ? 4u : 0u) + ((fields & 8u) ? 4u : 0u);
    if (fbytes > 0u) {
      if (!readAppend(out, fbytes)) return false;
    }
    if (fields & 16u) {
      std::uint32_t slen = 0;
      if (!readVarUint(slen) || slen > remaining()) return false;
      appendRaw(out, slen);
      if (!readAppend(out, slen)) return false;
    }
    if (fields & 32u) {
      std::uint32_t cnt = 0;
      if (!readVarUint(cnt) || cnt > 65536u) return false;
      appendRaw(out, cnt);
      for (std::uint32_t i = 0; i < cnt; ++i) {
        if (!readCompactArchiveProp(out, ctxTick, depth + 1u)) return false;
      }
    }
    return true;
  }

  bool writeCompactArchiveState(ArchiveBlobCursor& c, std::int32_t ctxTick) {
    std::int32_t classId = 0;
    std::uint32_t propCount = 0;
    if (!c.read(classId) || !c.read(propCount) || propCount > 65536u) return false;
    if (!writeVarSint(classId) || !writeVarUint(propCount)) return false;
    for (std::uint32_t pi = 0; pi < propCount; ++pi) {
      std::uint32_t keyLen = 0;
      if (!c.read(keyLen) || keyLen > c.rem) return false;
      std::string key(reinterpret_cast<const char*>(c.ptr), keyLen);
      c.ptr += keyLen; c.rem -= keyLen;
      if (!writeInternedString(key) || !writeCompactArchiveProp(c, ctxTick, 0u)) return false;
    }
    return true;
  }

  bool readCompactArchiveState(std::vector<std::uint8_t>& out, std::int32_t ctxTick) {
    std::int32_t classId = 0;
    std::uint32_t propCount = 0;
    if (!readVarSint(classId) || !readVarUint(propCount) || propCount > 65536u) return false;
    appendRaw(out, classId);
    appendRaw(out, propCount);
    for (std::uint32_t pi = 0; pi < propCount; ++pi) {
      std::string key;
      if (!readInternedString(key)) return false;
      const auto keyLen = static_cast<std::uint32_t>(key.size());
      appendRaw(out, keyLen);
      out.insert(out.end(), reinterpret_cast<const std::uint8_t*>(key.data()),
          reinterpret_cast<const std::uint8_t*>(key.data()) + keyLen);
      if (!readCompactArchiveProp(out, ctxTick, 0u)) return false;
    }
    return true;
  }

  bool field(std::shared_ptr<const ArchivedEntityStates>& value) {
    std::uint8_t mode = 0;
    if (!field(mode)) return false;
    if (mode == 0u) return true;
    if (mode == 1u) {
      std::uint32_t id = 0;
      if (!readVarUint(id) || id == 0u || id > readArchives_.size()) {
        std::fprintf(stderr, "playback-cache: arch mode=1 bad id=%u size=%zu\n", id, readArchives_.size());
        return false;
      }
      value = readArchives_[id - 1u];
      return true;
    }
    if (mode == 2u) {
      std::uint32_t length = 0;
      if (!field(length) || length == 0u || length > remaining()) return false;
      auto owned = std::make_shared<std::vector<std::uint8_t>>(length);
      if (!stream_ || !stream_->readInto(owned->data(), length)) return false;
      value = restoreEntityArchive(std::shared_ptr<const void>(owned, owned->data()), length);
      if (!value) return false;
      readArchives_.push_back(value);
      return true;
    }
    if (mode == 3u) {
      std::array<std::uint8_t, 256> mask{};
      if (!bytes(mask.data(), mask.size())) return false;
      std::uint32_t totalBytes = 0;
      if (!readVarUint(totalBytes) || totalBytes < 4u || totalBytes > 64u * 1024u * 1024u) return false;
      auto owned = std::make_shared<std::vector<std::uint8_t>>();
      owned->reserve(totalBytes);
      const std::uint32_t slots = 2048u;
      appendRaw(*owned, slots);
      for (std::size_t slot = 0; slot < 2048u; ++slot) {
        const bool changed = (mask[slot >> 3] & (1u << (slot & 7u))) != 0u;
        if (changed) {
          prevCheckpointSlots_[slot].clear();
          if (!readCompactArchiveState(prevCheckpointSlots_[slot], -1)) {
            std::fprintf(stderr, "playback-cache: arch mode=3 slot=%zu failed\n", slot);
            return false;
          }
          const auto& cur = prevCheckpointSlots_[slot];
          owned->insert(owned->end(), cur.begin(), cur.end());
        } else {
          if (!hasPrevCheckpoint_) return false;
          const auto& prev = prevCheckpointSlots_[slot];
          owned->insert(owned->end(), prev.begin(), prev.end());
        }
      }
      hasPrevCheckpoint_ = true;
      if (owned->size() != totalBytes) {
        std::fprintf(stderr, "playback-cache: arch mode=3 size mismatch got=%zu want=%u\n", owned->size(), totalBytes);
        return false;
      }
      value = restoreEntityArchive(std::shared_ptr<const void>(owned, owned->data()), static_cast<std::uint32_t>(owned->size()));
      if (!value) return false;
      readArchives_.push_back(value);
      return true;
    }
    if (mode == 4u) {
      std::uint32_t totalBytes = 0;
      if (!readVarUint(totalBytes) || totalBytes < 4u || totalBytes > 64u * 1024u * 1024u) return false;
      auto owned = std::make_shared<std::vector<std::uint8_t>>();
      owned->reserve(totalBytes);
      std::int32_t prevTick = 0;
      while (true) {
        std::uint8_t hdr = 0;
        if (!field(hdr)) return false;
        if (hdr == 0xFFu) {
          const std::int32_t endTick = -1;
          appendRaw(*owned, endTick);
          break;
        }
        const std::uint8_t flags = hdr & 7u;
        std::int32_t tick = prevTick;
        if ((hdr & 8u) == 0u) {
          std::int32_t td = 0;
          if (!readVarSint(td)) return false;
          tick = prevTick + td;
          prevTick = tick;
        }
        std::uint32_t entIdx32 = 0;
        if (!readVarUint(entIdx32) || entIdx32 > 65535u) return false;
        const auto entIdx = static_cast<std::uint16_t>(entIdx32);
        appendRaw(*owned, tick);
        appendRaw(*owned, entIdx);
        appendRaw(*owned, flags);
        if (flags & 3u) continue;
        if (flags & 4u) {
          if (!readCompactArchiveState(*owned, tick)) return false;
          continue;
        }
        std::int32_t classId = 0;
        std::uint32_t changes = 0;
        if (!readVarSint(classId) || !readVarUint(changes) || changes > 65536u) return false;
        appendRaw(*owned, classId);
        appendRaw(*owned, changes);
        for (std::uint32_t ci = 0; ci < changes; ++ci) {
          std::uint32_t propIdx = 0;
          if (!readVarUint(propIdx)) return false;
          appendRaw(*owned, propIdx);
          if (!readCompactArchiveProp(*owned, tick, 0u)) return false;
        }
      }
      if (owned->size() != totalBytes) {
        std::fprintf(stderr, "playback-cache: arch mode=4 size mismatch got=%zu want=%u\n", owned->size(), totalBytes);
        return false;
      }
      value = restoreEntityArchive(std::shared_ptr<const void>(owned, owned->data()), static_cast<std::uint32_t>(owned->size()));
      if (!value) return false;
      readArchives_.push_back(value);
      return true;
    }
    std::fprintf(stderr, "playback-cache: arch bad mode=%u\n", static_cast<unsigned>(mode));
    return false;
  }
  bool field(const std::shared_ptr<const ArchivedEntityStates>& value) {
    if (!value) return field(std::uint8_t{0});
    const auto [it, inserted] = writtenArchives_.try_emplace(value.get(),
        static_cast<std::uint32_t>(writtenArchives_.size() + 1u));
    if (!inserted) {
      return field(std::uint8_t{1}) && writeVarUint(it->second);
    }
    std::uint32_t length = 0;
    const auto data = mapEntityArchiveBytes(*value, length);
    if (!data || length == 0u) return false;
    const auto* raw = static_cast<const std::uint8_t*>(data.get());
    std::array<std::pair<std::uint32_t, std::uint32_t>, 2048> spans{};
    if (parseCheckpointSlotSpans(raw, length, spans)) {
      std::array<std::uint8_t, 256> mask{};
      for (std::size_t slot = 0; slot < 2048u; ++slot) {
        const auto [b, e] = spans[slot];
        const std::size_t slen = e - b;
        const bool same = hasPrevCheckpoint_ && prevCheckpointSlots_[slot].size() == slen
            && (slen == 0u || std::memcmp(prevCheckpointSlots_[slot].data(), raw + b, slen) == 0);
        if (!same) mask[slot >> 3] |= static_cast<std::uint8_t>(1u << (slot & 7u));
      }
      if (!field(std::uint8_t{3}) || !bytes(mask.data(), mask.size()) || !writeVarUint(length)) return false;
      for (std::size_t slot = 0; slot < 2048u; ++slot) {
        if ((mask[slot >> 3] & (1u << (slot & 7u))) != 0u) {
          const auto [b, e] = spans[slot];
          ArchiveBlobCursor sc{raw + b, e - b};
          if (!writeCompactArchiveState(sc, -1) || sc.rem != 0u) return false;
          prevCheckpointSlots_[slot].assign(raw + b, raw + e);
        }
      }
      hasPrevCheckpoint_ = true;
      return true;
    }
    if (validateDeltasBlob(raw, length)) {
      if (!field(std::uint8_t{4}) || !writeVarUint(length)) return false;
      ArchiveBlobCursor c{raw, length};
      std::int32_t prevTick = 0;
      while (true) {
        std::int32_t tick = 0;
        if (!c.read(tick)) return false;
        if (tick == -1) return field(std::uint8_t{0xFFu}) && c.rem == 0u;
        std::uint16_t entIdx = 0;
        std::uint8_t flags = 0;
        if (!c.read(entIdx) || !c.read(flags)) return false;
        const bool sameTick = (tick == prevTick);
        const auto hdr = static_cast<std::uint8_t>((flags & 7u) | (sameTick ? 8u : 0u));
        if (!field(hdr)) return false;
        if (!sameTick) {
          if (!writeVarSint(tick - prevTick)) return false;
          prevTick = tick;
        }
        if (!writeVarUint(entIdx)) return false;
        if (flags & 3u) continue;
        if (flags & 4u) {
          if (!writeCompactArchiveState(c, tick)) return false;
          continue;
        }
        std::int32_t classId = 0;
        std::uint32_t changes = 0;
        if (!c.read(classId) || !c.read(changes)) return false;
        if (!writeVarSint(classId) || !writeVarUint(changes)) return false;
        for (std::uint32_t ci = 0; ci < changes; ++ci) {
          std::uint32_t propIdx = 0;
          if (!c.read(propIdx) || !writeVarUint(propIdx)) return false;
          if (!writeCompactArchiveProp(c, tick, 0u)) return false;
        }
      }
    }
    return field(std::uint8_t{2}) && field(length) && bytes(raw, length);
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

  if (length < 16) return false;
  const auto* src = static_cast<const std::uint8_t*>(mapped.get());
  std::uint32_t magic = 0;
  std::uint32_t hdrProfile = 0;
  std::uint64_t totalRaw = 0;
  std::memcpy(&magic, src, 4);
  std::memcpy(&hdrProfile, src + 4, 4);
  std::memcpy(&totalRaw, src + 8, 8);
  if (magic != kContainerMagic || hdrProfile != profile
      || totalRaw == 0 || totalRaw > kMaxDecompressedBytes) return false;
  std::vector<ChunkDesc> chunks;
  std::size_t inPos = 16;
  std::size_t outPos = 0;
  while (inPos < length) {
    if (inPos + 8 > length) return false;
    std::uint32_t rawLen = 0;
    std::uint32_t compLen = 0;
    std::memcpy(&rawLen, src + inPos, 4);
    std::memcpy(&compLen, src + inPos + 4, 4);
    inPos += 8;
    const std::size_t payloadLen = compLen > 0 ? compLen : rawLen;
    if (rawLen == 0 || outPos + rawLen > totalRaw || inPos + payloadLen > length) return false;
    chunks.push_back({inPos, outPos, rawLen, compLen});
    inPos += payloadLen;
    outPos += rawLen;
  }
  if (outPos != totalRaw) return false;
  const std::size_t rawTotalLen = static_cast<std::size_t>(totalRaw);
  ChunkStreamReader stream(std::move(mapped), src, std::move(chunks), totalRaw);
  CacheArchive<true> archive(stream);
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
      rawTotalLen - archive.remaining(), rawTotalLen);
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
    if (!output) return false;
    CompressedChunkWriter writer(output, profile);
    CacheArchive<false> archive(writer);
    const auto& optionBits = profile;
    const std::string source(tf2_build_identity::kSourceContent);
    if (!archive(kVersion, optionBits, source, summary, wearables.entries) || !writer.finish()) return false;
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
    pruneDemoCacheDirectory(path.parent_path(), path);
    return true;
  }
  DeleteFileW(temp);
  return false;
}

}  // namespace tf2::native
