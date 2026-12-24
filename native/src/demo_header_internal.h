#pragma once

#include "demo_header.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace tf2::native {

// T63-F1: one cap for every view-sample stream (cmdinfo, signon, fixangle).
// 65536 was below what a SourceTV demo can carry (bagel: 73121 fix-angle
// samples), so samples were dropped silently and the surviving sequence looked
// ordered. Shared with the t66-camera branch: keep this line identical there.

inline constexpr std::size_t kMaxViewSamples = 1048576u;

class MessageBits {
public:
  explicit MessageBits(const std::vector<std::uint8_t>& bytes) : data_(bytes.data()), size_(bytes.size()), limitBits_(bytes.size() * 8), effectiveLimit_(bytes.size() * 8) {}
  MessageBits(const std::uint8_t* data, std::size_t size) : data_(data), size_(size), limitBits_(size * 8), effectiveLimit_(size * 8) {}
  std::size_t offsetBits() const { return offset_; }
  std::size_t remaining() const { return limitBits_ - offset_; }
  void setMinimumRemaining(std::size_t minimum) {
    minimumRemaining_ = std::min(minimum, limitBits_ - offset_);
    effectiveLimit_ = limitBits_ - minimumRemaining_;
  }
  // A reader over the next `count` bits of this one. Reads past that boundary
  // fail instead of walking into the next message: an svc_GameEvent body is
  // bounded by its own 11-bit length, and a malformed length must not be able
  // to eat the following message's 6-bit type.
  MessageBits limited(std::size_t count) const {
    MessageBits view(*this);
    view.limitBits_ = offset_ + std::min(count, remaining());
    view.minimumRemaining_ = 0;
    view.effectiveLimit_ = view.limitBits_;
    return view;
  }
  inline bool read1(std::uint32_t& value) {
    if (offset_ >= effectiveLimit_) return false;
    value = (static_cast<std::uint32_t>(data_[offset_ >> 3]) >> (offset_ & 7u)) & 1u;
    ++offset_;
    return true;
  }
  bool read(std::uint32_t count, std::uint32_t& value) {
    if (count > 32u || count > effectiveLimit_ - offset_) return false;
    value = 0;
    if (count == 0) return true;

    const auto first = offset_ >> 3;
    const auto shift = static_cast<unsigned>(offset_ & 7u);
    std::uint64_t word = 0;
    if (first + sizeof(word) <= size_) {
      std::memcpy(&word, data_ + first, sizeof(word));
    } else {
      const auto byteCount = (shift + count + 7u) / 8u;
      word = data_[first];
      for (unsigned i = 1; i < byteCount; ++i) {
        word |= static_cast<std::uint64_t>(data_[first + i]) << (i * 8u);
      }
    }
    const auto mask = count == 32 ? 0xffffffffull : ((std::uint64_t{1} << count) - 1);
    value = static_cast<std::uint32_t>((word >> shift) & mask);
    offset_ += count;
    return true;
  }
  bool readBitsToBytes(std::size_t bitCount, std::vector<std::uint8_t>& out) {
    if (bitCount > remaining() || remaining() - bitCount < minimumRemaining_) return false;
    const std::size_t outBytes = (bitCount + 7u) / 8u;
    out.assign(outBytes, 0);
    if (bitCount == 0) return true;
    const auto bitOffset = offset_ & 7u;
    if (bitOffset == 0) {
      const std::size_t firstByte = offset_ >> 3;
      const std::size_t wholeBytes = bitCount >> 3;
      if (wholeBytes > 0) {
        std::memcpy(out.data(), data_ + firstByte, wholeBytes);
      }
      const std::size_t tailBits = bitCount & 7u;
      if (tailBits != 0) {
        const std::uint8_t mask = static_cast<std::uint8_t>((1u << tailBits) - 1u);
        out[wholeBytes] = data_[firstByte + wholeBytes] & mask;
      }
      offset_ += bitCount;
      return true;
    }
    std::size_t bytePos = 0;
    std::size_t bitsLeft = bitCount;
    while (bitsLeft >= 32u) {
      std::uint32_t chunk = 0;
      if (!read(32u, chunk)) return false;
      std::memcpy(out.data() + bytePos, &chunk, 4u);
      bytePos += 4u;
      bitsLeft -= 32u;
    }
    while (bitsLeft >= 8u) {
      std::uint32_t chunk = 0;
      if (!read(8u, chunk)) return false;
      out[bytePos++] = static_cast<std::uint8_t>(chunk);
      bitsLeft -= 8u;
    }
    if (bitsLeft > 0) {
      std::uint32_t tail = 0;
      if (!read(static_cast<std::uint32_t>(bitsLeft), tail)) return false;
      out[bytePos] = static_cast<std::uint8_t>(tail);
    }
    return true;
  }
  bool readString(std::string& value, std::size_t maxLength = 1024) {
    value.clear();
    if ((offset_ & 7u) == 0 && minimumRemaining_ == 0) {
      const std::size_t firstByte = offset_ >> 3;
      const std::size_t limitBytes = limitBits_ >> 3;
      if (firstByte < limitBytes) {
        const std::size_t scanLimit = (std::min)(maxLength, limitBytes - firstByte);
        const char* start = reinterpret_cast<const char*>(data_ + firstByte);
        if (const void* nul = std::memchr(start, '\0', scanLimit)) {
          const std::size_t len = static_cast<const char*>(nul) - start;
          value.assign(start, len);
          offset_ += (len + 1u) * 8u;
          return true;
        }
        return false;
      }
    }
    for (std::size_t i = 0; i < maxLength; ++i) { std::uint32_t byte = 0; if (!read(8, byte)) return false; if (byte == 0) return true; value.push_back(static_cast<char>(byte)); }
    return false;
  }
  bool skip(std::size_t count) { if (count > effectiveLimit_ - offset_) return false; offset_ += count; return true; }
  void alignToByte() { offset_ = (offset_ + 7u) & ~std::size_t(7u); }
  bool readVarInt(std::uint32_t& value) {
    value = 0; for (std::uint32_t shift = 0; shift < 32; shift += 7) { std::uint32_t byte = 0; if (!read(8, byte)) return false; value |= (byte & 0x7fu) << shift; if ((byte & 0x80u) == 0) return true; } return false;
  }
  bool readBitVar(std::uint32_t& value) {
    const std::size_t first = offset_ >> 3;
    if (first + sizeof(std::uint64_t) <= size_ && offset_ + 2u <= effectiveLimit_) {
      std::uint64_t word = 0;
      std::memcpy(&word, data_ + first, sizeof(word));
      word >>= (offset_ & 7u);
      const std::uint32_t kind = static_cast<std::uint32_t>(word & 3u);
      static constexpr std::uint32_t kWidths[4] = {4u, 8u, 12u, 32u};
      static constexpr std::uint64_t kMasks[4] = {0xfull, 0xffull, 0xfffull, 0xffffffffull};
      const std::uint32_t totalBits = 2u + kWidths[kind];
      if (totalBits > effectiveLimit_ - offset_) return false;
      value = static_cast<std::uint32_t>((word >> 2u) & kMasks[kind]);
      offset_ += totalBits;
      return true;
    }
    std::uint32_t kind = 0; if (!read(2, kind)) return false;
    const std::uint32_t width = kind == 0 ? 4u : (kind == 1 ? 8u : (kind == 2 ? 12u : 32u));
    return read(width, value);
  }
  bool readStringLimit(std::string& value, std::size_t limit) {
    value.clear();
    bool terminated = false;
    for (std::size_t i = 0; i < limit; ++i) { std::uint32_t byte = 0; if (!read(8, byte)) return false; if (!terminated && byte == 0) terminated = true; else if (!terminated) value.push_back(static_cast<char>(byte)); }
    return true;
  }
private:
  const std::uint8_t* data_ = nullptr;
  std::size_t size_ = 0; std::size_t offset_ = 0; std::size_t limitBits_ = 0; std::size_t minimumRemaining_ = 0; std::size_t effectiveLimit_ = 0;
};

// Internal, cross-translation-unit declarations for the demo_header split. Each one
// is defined in exactly one of the demo_header_*.cpp translation units.
bool namesIndicateSourceTv(const DemoHeader& header);
bool readExact(std::ifstream& file, void* destination, std::size_t size);
bool readEntryPayload(std::ifstream& file, const DemoIndexEntry& entry, std::vector<std::uint8_t>& payload, std::size_t maxBytes);
const EntityPropertyValue* findPropertySuffix(const std::unordered_map<std::string, EntityPropertyValue>& properties, const char* suffix);
bool readVoiceInit(MessageBits& bits, DemoNetworkSummary& summary);
bool readVoiceData(MessageBits& bits, DemoNetworkSummary& summary);
bool readDataTableBody(MessageBits& bits, DemoNetworkSummary& summary);
bool readSendTable(MessageBits& bits, DemoNetworkSummary& summary);
bool readEntityMessage(MessageBits& bits, DemoNetworkSummary& summary);
void demoEntityResetScanProfile(bool enabled);
void demoEntityPrintScanProfile();
bool readGetCvarValue(MessageBits& bits, DemoNetworkSummary& summary);
bool readFixAngle(MessageBits& bits, DemoNetworkSummary& summary, std::int32_t packetTick);
bool readStringCommand(MessageBits& bits, DemoNetworkSummary& summary);
bool readPrefetch(MessageBits& bits, DemoNetworkSummary& summary);
bool readFileMessage(MessageBits& bits, DemoNetworkSummary& summary);
bool readSetPause(MessageBits& bits, DemoNetworkSummary& summary);
bool readBspDecal(MessageBits& bits, DemoNetworkSummary& summary);
bool readMenu(MessageBits& bits, DemoNetworkSummary& summary);
bool readCmdKeyValues(MessageBits& bits, DemoNetworkSummary& summary);
bool readGameEvent(MessageBits& bits, DemoNetworkSummary& summary, std::int32_t entryTick, std::uint32_t packetOrdinal, std::uint32_t messageBit);
bool readUserMessage(MessageBits& bits, DemoNetworkSummary& summary);
bool readGameEventList(MessageBits& bits, DemoNetworkSummary& summary);
const SendTableSchema* tableForClass(const DemoNetworkSummary& summary, std::uint32_t classId);
inline const std::string* resolveServerClassName(const DemoNetworkSummary& summary, std::int32_t classId) {
  if (classId < 0) return nullptr;
  const std::size_t idx = static_cast<std::size_t>(classId);
  if (idx < summary.serverClassSchemas.size()
      && summary.serverClassSchemas[idx].id == static_cast<std::uint32_t>(classId)
      && !summary.serverClassSchemas[idx].name.empty()) {
    return &summary.serverClassSchemas[idx].name;
  }
  for (const auto& schema : summary.serverClassSchemas) {
    if (schema.id == static_cast<std::uint32_t>(classId) && !schema.name.empty()) {
      return &schema.name;
    }
  }
  if (idx < summary.serverClassNames.size() && !summary.serverClassNames[idx].empty()) {
    return &summary.serverClassNames[idx];
  }
  return nullptr;
}
void ensureSendTableWatchMasks(const SendTableSchema& table);
std::uint32_t effectiveServerClassCount(const DemoNetworkSummary& summary);
bool readSendPropValue(MessageBits& bits, const SendPropSchema& prop, EntityPropertyValue& value);
bool skipSendPropValue(MessageBits& bits, const SendPropSchema& prop);
bool readEntityPropUpdates(MessageBits& bits, const SendTableSchema* table, EntityState& state, DemoNetworkSummary* summary = nullptr, std::int32_t packetTick = -1,
    std::int32_t entityIndex = -1, const char* stage = "entity",
    std::vector<EntityPropChange>* changes = nullptr,
    std::uint32_t* touchedMask = nullptr,
    DemoNetworkSummary::EntitySlotPropCache* slotCache = nullptr);
bool readPacketEntities(MessageBits& bits, DemoNetworkSummary& summary, std::int32_t packetTick);
bool readUpdateStringTable(MessageBits& bits, DemoNetworkSummary& summary, std::int32_t packetTick);
bool readSounds(MessageBits& bits, DemoNetworkSummary& summary, std::int32_t packetTick);
bool readTempEntities(MessageBits& bits, DemoNetworkSummary& summary, std::int32_t packetTick);
bool readSetConVar(MessageBits& bits, DemoNetworkSummary& summary);
bool readSetView(MessageBits& bits, DemoNetworkSummary& summary);
bool readClassInfo(MessageBits& bits, DemoNetworkSummary& summary);
bool readSignonState(MessageBits& bits, DemoNetworkSummary& summary);
bool readServerInfo(MessageBits& bits, DemoNetworkSummary& summary);
bool decodeLzss(const std::vector<std::uint8_t>& input, std::size_t offset, std::size_t length, std::size_t expectedSize, std::vector<std::uint8_t>& output);
bool decodeSnappyRaw(const std::vector<std::uint8_t>& input, std::size_t offset, std::size_t length, std::size_t expectedSize, std::vector<std::uint8_t>& output);
bool readDemoStringTablesPayload(const std::vector<std::uint8_t>& payload, DemoNetworkSummary& summary, std::int32_t packetTick);
bool readCreateStringTable(MessageBits& bits, DemoNetworkSummary& summary, std::int32_t packetTick);

} // namespace tf2::native
