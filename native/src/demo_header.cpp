#include "demo_header.h"

#include "demo_tick_audit.h"
#include "entity_transform_track.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <queue>
#include <chrono>
#include <unordered_map>
#include <unordered_set>

#include "demo_header_internal.h"
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

namespace tf2::native {

// Defined in demo_header_net.cpp (F0-a). The decoders report rejection through
// their existing bool and DemoNetworkSummary carries no field for a name, so the
// bound that fired is recorded instead. It is sticky for one whole scan -- reset
// at scan start, never per message -- because the body that trips a budget can be
// decoded several packets after the one that carried it: clearing per stream left
// the probe reading an empty string. The probe asserts the exact text.
void setParserBudgetRejectReason(const char* reason);
const char* parserBudgetRejectReason();

namespace {

// F0-a (QA1B-03): a data entry tick is a raw int32 with no relationship to
// header.ticks, and the playback row it names becomes a real allocation of
// three vectors (int32 + two uint8, six bytes a row). This is a ROW COUNT, not a
// maximum index: 2^21 rows is 17 hours at 66 tick and 4.5 hours at 128, past the
// longest local demo (~2 hours). An index equal to the cap would need cap + 1
// rows, so the refusal is index >= cap and the probe pins that exact boundary.
constexpr std::int64_t kMaxPlaybackRows = 1ll << 21;

struct ScanBreakdown {
  bool enabled = false;
  double ioMs = 0.0;
  double streamMs = 0.0;
  double gameEventMs = 0.0;
  double packetEntMs = 0.0;
  double tempEntMs = 0.0;
  double otherMsgMs = 0.0;
  double auditEndMs = 0.0;
  double postMs = 0.0;
};

thread_local ScanBreakdown g_scanBreakdown;

bool scanProfileEnvEnabled() {
  char* val = nullptr;
  std::size_t len = 0;
  if (_dupenv_s(&val, &len, "TF2_SCAN_PROFILE") == 0 && val != nullptr) {
    const bool on = val[0] != '\0' && val[0] != '0';
    std::free(val);
    return on;
  }
  return false;
}

} // namespace

bool decodeLzss(const std::vector<std::uint8_t>& input, std::size_t offset, std::size_t length,
    std::size_t expectedSize, std::vector<std::uint8_t>& output) {
  if (offset > input.size() || length > input.size() - offset || length < 4u) return false;
  const std::size_t end = offset + length;
  const std::uint32_t targetSize = static_cast<std::uint32_t>(input[offset]) |
    (static_cast<std::uint32_t>(input[offset + 1u]) << 8u) |
    (static_cast<std::uint32_t>(input[offset + 2u]) << 16u) |
    (static_cast<std::uint32_t>(input[offset + 3u]) << 24u);
  if (targetSize != expectedSize || targetSize > 128u * 1024u * 1024u) return false;
  std::size_t cursor = offset + 4u;
  output.clear();
  output.reserve(targetSize);
  while (cursor < end && output.size() < targetSize) {
    const std::uint8_t commands = input[cursor++];
    std::uint8_t commandBits = commands;
    for (int bit = 0; bit < 8 && output.size() < targetSize; ++bit, commandBits >>= 1u) {
      if ((commandBits & 1u) == 0u) {
        if (cursor >= end) return false;
        output.push_back(input[cursor++]);
        continue;
      }
      if (cursor + 2u > end) return false;
      const std::size_t position = (static_cast<std::size_t>(input[cursor]) << 4u) | (input[cursor + 1u] >> 4u);
      const std::size_t count = (input[cursor + 1u] & 0x0fu) + 1u;
      cursor += 2u;
      if (count == 1u || position + 1u > output.size() || output.size() + count > targetSize) return false;
      const std::size_t start = output.size() - position - 1u;
      for (std::size_t i = 0; i < count; ++i) output.push_back(output[start + i]);
    }
  }
  return output.size() == targetSize;
}

bool decodeSnappyRaw(const std::vector<std::uint8_t>& input, std::size_t offset, std::size_t length,
    std::size_t expectedSize, std::vector<std::uint8_t>& output) {
  if (offset > input.size() || length > input.size() - offset) return false;
  std::size_t cursor = offset;
  const std::size_t end = offset + length;
  std::uint32_t decodedSize = 0;
  std::uint32_t shift = 0;
  while (cursor < end && shift < 32u) {
    const std::uint8_t byte = input[cursor++];
    decodedSize |= static_cast<std::uint32_t>(byte & 0x7fu) << shift;
    if ((byte & 0x80u) == 0) break;
    shift += 7u;
  }
  if (decodedSize != expectedSize || decodedSize > 128u * 1024u * 1024u) return false;
  output.clear();
  output.reserve(decodedSize);
  while (cursor < end && output.size() < decodedSize) {
    const std::uint8_t tag = input[cursor++];
    const std::uint32_t kind = tag & 3u;
    if (kind == 0u) {
      const std::uint32_t lengthCode = tag >> 2u;
      std::uint32_t literalLength = lengthCode + 1u;
      if (lengthCode >= 60u) {
        const std::uint32_t extraBytes = lengthCode - 59u;
        if (extraBytes > 4u || cursor + extraBytes > end) return false;
        literalLength = 0;
        for (std::uint32_t i = 0; i < extraBytes; ++i) literalLength |= static_cast<std::uint32_t>(input[cursor++]) << (8u * i);
        ++literalLength;
      }
      if (literalLength > end - cursor || output.size() + literalLength > decodedSize) return false;
      output.insert(output.end(), input.begin() + static_cast<std::ptrdiff_t>(cursor), input.begin() + static_cast<std::ptrdiff_t>(cursor + literalLength));
      cursor += literalLength;
      continue;
    }
    std::uint32_t copyLength = 0, distance = 0;
    if (kind == 1u) {
      copyLength = ((tag >> 2u) & 7u) + 4u;
      if (cursor >= end) return false;
      distance = ((static_cast<std::uint32_t>(tag) & 0xe0u) << 3u) | input[cursor++];
    } else if (kind == 2u) {
      copyLength = (tag >> 2u) + 1u;
      if (cursor + 2u > end) return false;
      distance = static_cast<std::uint32_t>(input[cursor]) | (static_cast<std::uint32_t>(input[cursor + 1u]) << 8u);
      cursor += 2u;
    } else {
      copyLength = (tag >> 2u) + 1u;
      if (cursor + 4u > end) return false;
      distance = static_cast<std::uint32_t>(input[cursor]) |
        (static_cast<std::uint32_t>(input[cursor + 1u]) << 8u) |
        (static_cast<std::uint32_t>(input[cursor + 2u]) << 16u) |
        (static_cast<std::uint32_t>(input[cursor + 3u]) << 24u);
      cursor += 4u;
    }
    if (distance == 0u || distance > output.size() || output.size() + copyLength > decodedSize) return false;
    for (std::uint32_t i = 0; i < copyLength; ++i) output.push_back(output[output.size() - distance]);
  }
  return output.size() == decodedSize && cursor == end;
}
namespace {

} // namespace

bool decodeDemoMessageStreamSpan(const std::uint8_t* payloadData,
                                 std::size_t payloadBytes,
                                 std::size_t payloadBits,
                                 std::int32_t entryTick,
                                 std::int32_t initialNetworkTick,
                                 DemoNetworkSummary& summary,
                                 DemoMessageStreamResult& result,
                                 std::uint32_t packetOrdinal) {
  result = {};
  const auto firstSound = summary.decodedSoundEvents.size();
  const std::size_t byteLen = payloadBits < payloadBytes * 8u ? (payloadBits + 7u) / 8u : payloadBytes;
  MessageBits bits(payloadData, byteLen);
  std::int32_t networkTick = initialNetworkTick >= 0 ? initialNetworkTick : entryTick;
  bool sawNetTick = false;
  const bool prof = g_scanBreakdown.enabled;
  const auto usBetween = [](const std::chrono::steady_clock::time_point& a,
                            const std::chrono::steady_clock::time_point& b) {
    return std::chrono::duration<double, std::milli>(b - a).count();
  };
  while (bits.remaining() > 6) {
    const std::size_t messageBit = bits.offsetBits();
    std::uint32_t type = 0;
    if (!bits.read(6, type)) { result.packetValid = false; break; }
    if (type < DemoNetworkSummary::kMessageTypeHistogramSize) ++summary.messageTypeCounts[type];
    if (type == 0) { result.decodedAny = true; ++result.messagesDecoded; continue; }
    const auto msgStart = prof ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    if (type == 3) { std::uint32_t tick = 0, frameTime = 0, deviation = 0; if (!bits.read(32, tick) || !bits.read(16, frameTime) || !bits.read(16, deviation)) result.packetValid = false; else { networkTick = tick <= 0x7fffffffu ? static_cast<std::int32_t>(tick) : -1; summary.lastNetworkTick = networkTick; summary.lastNetworkTickRaw = tick; summary.lastNetworkTickRawValid = true; sawNetTick = true; ++summary.netTickCount; result.decodedAny = true; } }
    else if (type == 4) { if (!readStringCommand(bits, summary)) result.packetValid = false; else { result.decodedAny = true; } }
    else if (type == 5) { if (!readSetConVar(bits, summary)) result.packetValid = false; else { result.decodedAny = true; } }
    else if (type == 6) { if (!readSignonState(bits, summary)) result.packetValid = false; else { result.decodedAny = true; } }
    else if (type == 7) { std::string printText; if (!bits.readString(printText)) result.packetValid = false; else { ++summary.printCount; result.decodedAny = true; } }
    else if (type == 8) { if (!readServerInfo(bits, summary)) result.packetValid = false; else { ++summary.serverInfoCount; result.decodedAny = true; } }
    else if (type == 9) { if (!readSendTable(bits, summary)) result.packetValid = false; else { result.decodedAny = true; } }
    else if (type == 10) { if (!readClassInfo(bits, summary)) result.packetValid = false; else { result.decodedAny = true; } }
    else if (type == 12) { if (!readCreateStringTable(bits, summary, networkTick)) result.packetValid = false; else { result.decodedAny = true; } }
    else if (type == 13) { if (!readUpdateStringTable(bits, summary, networkTick)) result.packetValid = false; else { result.decodedAny = true; } }
    else if (type == 14) { if (!readVoiceInit(bits, summary)) result.packetValid = false; else { result.decodedAny = true; } }
    else if (type == 15) { if (!readVoiceData(bits, summary)) result.packetValid = false; else { result.decodedAny = true; } }
    else if (type == 18) { if (!readSetView(bits, summary)) result.packetValid = false; else { result.decodedAny = true; result.lastSetViewMessageBit = static_cast<std::int64_t>(messageBit); } }  // N12-C: where svc_SetView sat inside this packet
    else if (type == 17) { if (!readSounds(bits, summary, entryTick)) result.packetValid = false; else { result.decodedAny = true; } }
    else if (type == 19) { if (!readFixAngle(bits, summary, networkTick)) result.packetValid = false; else { result.decodedAny = true; } }
    else if (type == 23) { if (!readUserMessage(bits, summary)) result.packetValid = false; else { result.decodedAny = true; } }
    else if (type == 24) { if (!readEntityMessage(bits, summary)) result.packetValid = false; else { result.decodedAny = true; } }
    else if (type == 25) { if (!readGameEvent(bits, summary, entryTick, packetOrdinal, static_cast<std::uint32_t>(messageBit))) result.packetValid = false; else { result.decodedAny = true; } }
    else if (type == 26) { if (summary.firstPacketEntitiesMessageBit < 0) summary.firstPacketEntitiesMessageBit = static_cast<std::int64_t>(messageBit); result.lastPacketEntitiesMessageBit = static_cast<std::int64_t>(messageBit); if (!readPacketEntities(bits, summary, networkTick)) result.packetValid = false; else { result.decodedAny = true; } }  // N12-C: the last svc_PacketEntities position, for the SetView ordering count
    else if (type == 27) { if (!readTempEntities(bits, summary, networkTick)) result.packetValid = false; else { result.decodedAny = true; } }
    else if (type == 28) { if (!readPrefetch(bits, summary)) result.packetValid = false; else { result.decodedAny = true; } }
    else if (type == 30) { if (!readGameEventList(bits, summary)) result.packetValid = false; else { result.decodedAny = true; } }
    else if (type == 31) { if (!readGetCvarValue(bits, summary)) result.packetValid = false; else { result.decodedAny = true; } }
    // Types the local Rust reference implements. Before these existed the loop
    // fell through to the unknown-type arm and abandoned the packet, which also
    // discarded the svc_PacketEntities sharing that packet and silently froze
    // the entity->class map from then on.
    else if (type == 2) { if (!readFileMessage(bits, summary)) result.packetValid = false; else { result.decodedAny = true; } }
    else if (type == 11) { if (!readSetPause(bits, summary)) result.packetValid = false; else { result.decodedAny = true; } }
    else if (type == 21) { if (!readBspDecal(bits, summary)) result.packetValid = false; else { result.decodedAny = true; } }
    else if (type == 29) { if (!readMenu(bits, summary)) result.packetValid = false; else { result.decodedAny = true; } }
    else if (type == 32) { if (!readCmdKeyValues(bits, summary)) result.packetValid = false; else { result.decodedAny = true; } }
    else { ++summary.unknownMessagePackets; if (summary.unknownMessageTypes.size() < 16) summary.unknownMessageTypes.push_back(type); result.hitUnknownType = true; result.unknownType = type; result.packetValid = false; break; }
    if (prof) {
      const double elapsed = usBetween(msgStart, std::chrono::steady_clock::now());
      if (type == 25) g_scanBreakdown.gameEventMs += elapsed;
      else if (type == 26) g_scanBreakdown.packetEntMs += elapsed;
      else if (type == 27) g_scanBreakdown.tempEntMs += elapsed;
      else g_scanBreakdown.otherMsgMs += elapsed;
    }
    if (!result.packetValid) break;
    ++result.messagesDecoded;
  }
  // Sounds can precede entity updates in the same packet. Resolve the emitter
  // after decoding both messages so the fallback uses the current position.
  if (result.packetValid) {
    for (auto index = firstSound; index < summary.decodedSoundEvents.size(); ++index) {
      auto& sound = summary.decodedSoundEvents[index];
      if (sound.hasWireOrigin || sound.ambient || sound.entityIndex <= 0) continue;
      const auto slot = static_cast<std::size_t>(sound.entityIndex);
      if (slot >= summary.entityStates.size()
          || (slot < summary.entityDormant.size() && summary.entityDormant[slot] != 0)
          || summary.entityStates[slot].classId < 0) continue;
      float origin[3];
      if (readEntityTransformOrigin(summary.entityStates[slot], origin)) {
        std::copy_n(origin, 3, sound.origin);
      }
    }
  }
  result.bitsConsumed = bits.offsetBits();
  // T63-F1: publish the server tick this packet ends on. A packet with no
  // svc_NetTick of its own keeps the tick carried in from earlier packets; if
  // there is none, the tick is unknown and stays -1 rather than borrowing the
  // entry tick (which is what made an entry tick look like a server tick).
  result.finalNetworkTickKnown = sawNetTick || initialNetworkTick >= 0;
  result.finalNetworkTick = result.finalNetworkTickKnown ? networkTick : -1;
  result.sawNetTick = sawNetTick;
  result.lastNetworkTick = networkTick;
  return true;
}

namespace {

void resetSummaryForScan(DemoNetworkSummary& summary) {
  const int networkProtocol = summary.networkProtocol;
  const ProjectileTrackLimits projectileTrackLimits = summary.projectileTrackLimits;
  const bool captureProjectileModels = summary.captureProjectileModels;
  const bool capturePlayerVisibility = summary.capturePlayerVisibility;
  const bool captureRenderTrack = summary.captureRenderTrack;
  const bool capturePlayerStance = summary.capturePlayerStance;
  const bool captureViewModelSequences = summary.captureViewModelSequences;
  const CameraTrackLimits cameraTrackLimits = summary.cameraTrackLimits;
  const EntityTransformLimits entityTransformLimits = summary.entityTransformLimits;
  const EntityHistoryLimits entityHistoryLimits = summary.entityHistoryLimits;
  const TravelledTrackLimits travelledTrackLimits = summary.travelledTrackLimits;
  const bool entityDormantEnabled = summary.entityDormantEnabled;
  const bool entityDormantSuppressed = summary.entityDormantSuppressed;
  const bool analysisOnlyMode = summary.analysisOnlyMode;
  DemoTickAuditCapture* const tickAuditCapture = summary.tickAuditCapture;
  WearableSlotCapture* const wearableSlotCapture = summary.wearableSlotCapture;
  summary = {};
  setParserBudgetRejectReason(nullptr);
  summary.projectileTrackLimits = projectileTrackLimits;
  summary.captureProjectileModels = captureProjectileModels;
  summary.capturePlayerVisibility = capturePlayerVisibility;
  summary.captureRenderTrack = captureRenderTrack;
  summary.capturePlayerStance = capturePlayerStance;
  summary.captureViewModelSequences = captureViewModelSequences;
  summary.cameraTrackLimits = cameraTrackLimits;
  summary.entityTransformLimits = entityTransformLimits;
  summary.entityHistoryLimits = entityHistoryLimits;
  summary.travelledTrackLimits = travelledTrackLimits;
  summary.entityDormantEnabled = entityDormantEnabled;
  summary.entityDormantSuppressed = entityDormantSuppressed;
  summary.analysisOnlyMode = analysisOnlyMode;
  summary.tickAuditCapture = tickAuditCapture;
  summary.wearableSlotCapture = wearableSlotCapture;
  summary.networkProtocol = networkProtocol;
  summary.entityClassByIndex.assign(2048u, -1);
  summary.entityStates.assign(2048u, EntityState{});
}
}  // namespace

bool decodeDemoMessageStream(const std::vector<std::uint8_t>& payload,
                             std::size_t payloadBits,
                             std::int32_t entryTick,
                             std::int32_t initialNetworkTick,
                             DemoNetworkSummary& summary,
                             DemoMessageStreamResult& result,
                             std::uint32_t packetOrdinal) {
  return decodeDemoMessageStreamSpan(payload.data(), payload.size(), payloadBits,
                                     entryTick, initialNetworkTick, summary, result, packetOrdinal);
}

namespace {
struct MappedDemoView {
  HANDLE file = INVALID_HANDLE_VALUE;
  HANDLE mapping = nullptr;
  const std::uint8_t* data = nullptr;
  std::uint64_t size = 0;

  explicit MappedDemoView(const std::filesystem::path& p) {
    file = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                       nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    LARGE_INTEGER li{};
    if (!GetFileSizeEx(file, &li) || li.QuadPart <= 0) return;
    size = static_cast<std::uint64_t>(li.QuadPart);
    mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (!mapping) return;
    void* view = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
    if (view) data = static_cast<const std::uint8_t*>(view);
  }
  ~MappedDemoView() {
    if (data) UnmapViewOfFile(data);
    if (mapping) CloseHandle(mapping);
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
  }
  bool valid() const { return data != nullptr && size > 0; }
};

bool scanDemoEntryRange(const std::filesystem::path& path, const DemoIndex& index,
    DemoNetworkSummary& summary, std::size_t startEntry, std::uint32_t maxDataPackets,
    ProgressiveScanCursor& cursor, const std::function<bool(unsigned)>& progress) {
  if (index.entries.empty()) return false;
  MappedDemoView mapped(path);
  std::vector<char> fileIoBuffer;
  std::ifstream file;
  if (!mapped.valid()) {
    fileIoBuffer.resize(512u * 1024u);
    file.rdbuf()->pubsetbuf(fileIoBuffer.data(), static_cast<std::streamsize>(fileIoBuffer.size()));
    file.open(path, std::ios::binary);
    if (!file) return false;
  }
  std::uint64_t fileCursor = 0;
  const auto seekTo = [&](std::uint64_t offset) -> bool {
    if (fileCursor == offset) return true;
    if (offset > fileCursor && offset - fileCursor <= 16u) {
      const auto skip = static_cast<std::streamsize>(offset - fileCursor);
      file.ignore(skip);
      if (file.gcount() != skip) return false;
    } else {
      file.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
    }
    if (!file) return false;
    fileCursor = offset;
    return true;
  };
  const auto mapEntrySpan = [&](const DemoIndexEntry& target, std::size_t maxBytes, const std::uint8_t*& ptr, std::size_t& sz) -> bool {
    ptr = nullptr;
    sz = 0;
    if (!mapped.valid() || target.payloadSize == 0 || target.payloadSize > maxBytes
        || target.payloadOffset > mapped.size || target.payloadSize > mapped.size - target.payloadOffset) return false;
    ptr = mapped.data + target.payloadOffset;
    sz = target.payloadSize;
    return true;
  };
  const auto readEntrySeq = [&](const DemoIndexEntry& target, std::vector<std::uint8_t>& out, std::size_t maxBytes) -> bool {
    out.clear();
    if (target.payloadSize == 0 || target.payloadSize > maxBytes
        || target.payloadOffset > std::numeric_limits<std::size_t>::max() - target.payloadSize
        || target.payloadSize > static_cast<std::size_t>(std::numeric_limits<std::streamsize>::max())) return false;
    if (!seekTo(target.payloadOffset)) return false;
    out.resize(target.payloadSize);
    if (!readExact(file, out.data(), out.size())) {
      out.clear();
      fileCursor = std::numeric_limits<std::uint64_t>::max();
      return false;
    }
    fileCursor += target.payloadSize;
    return true;
  };
  std::vector<std::uint8_t> payload;
  const bool prof = g_scanBreakdown.enabled;
  unsigned lastProgress = startEntry == 0 ? 0u
    : static_cast<unsigned>(100.0 * static_cast<double>(startEntry) / static_cast<double>(index.entries.size()));
  std::size_t entryIndex = startEntry;
  for (; entryIndex < index.entries.size(); ++entryIndex) {
    if (progress && entryIndex % 256u == 0u) {
      const auto percent = static_cast<unsigned>(100.0 * static_cast<double>(entryIndex)
        / static_cast<double>(index.entries.size()));
      if (percent > lastProgress) {
        lastProgress = percent;
        if (!progress(percent)) return false;
      }
    }
    const DemoIndexEntry& entry = index.entries[entryIndex];
    if (entry.command == 6) {
      const std::uint8_t* dtPtr = nullptr;
      std::size_t dtSz = 0;
      if (mapEntrySpan(entry, 128u * 1024u * 1024u, dtPtr, dtSz)) {
        MessageBits dataTableBits(dtPtr, dtSz);
        if (!readDataTableBody(dataTableBits, summary)) ++summary.malformedPackets;
      } else {
        std::vector<std::uint8_t> dataTablePayload;
        if (!readEntrySeq(entry, dataTablePayload, 128u * 1024u * 1024u)) {
          ++summary.malformedPackets;
        } else {
          MessageBits dataTableBits(dataTablePayload);
          if (!readDataTableBody(dataTableBits, summary)) ++summary.malformedPackets;
        }
      }
      continue;
    }
    if (entry.command == 8) {
      std::vector<std::uint8_t> stringTablesPayload;
      const std::uint8_t* stPtr = nullptr;
      std::size_t stSz = 0;
      if (mapEntrySpan(entry, 128u * 1024u * 1024u, stPtr, stSz)) {
        stringTablesPayload.assign(stPtr, stPtr + stSz);
        if (!readDemoStringTablesPayload(stringTablesPayload, summary, entry.tick)) ++summary.malformedPackets;
      } else if (!readEntrySeq(entry, stringTablesPayload, 128u * 1024u * 1024u)
          || !readDemoStringTablesPayload(stringTablesPayload, summary, entry.tick)) {
        ++summary.malformedPackets;
      }
      continue;
    }
    if (entry.command != 1 && entry.command != 2) continue;
    if (entry.command == 1 && summary.firstSignonEntryTick < 0) summary.firstSignonEntryTick = entry.tick;
    if (entry.command == 2) {
      if (summary.firstDataEntryTick < 0) summary.firstDataEntryTick = entry.tick;
      summary.lastDataEntryTick = entry.tick;
      ++cursor.dataPacketsScanned;
    }
    const auto ioStart = prof ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    if (entry.payloadOffset >= 88) {
      const std::uint64_t headerStart = entry.payloadOffset - 88u;
      const std::uint8_t* hdrPtr = nullptr;
      std::uint8_t headerBlock[88] = {};
      if (mapped.valid() && headerStart + 88u <= mapped.size) {
        hdrPtr = mapped.data + headerStart;
      } else if (!mapped.valid()) {
        if (seekTo(headerStart) && readExact(file, headerBlock, sizeof(headerBlock))) {
          fileCursor += sizeof(headerBlock);
          hdrPtr = headerBlock;
        } else {
          fileCursor = std::numeric_limits<std::uint64_t>::max();
        }
      }
      if (hdrPtr) {
        DemoViewSample sample;
        if (parseDemoCmdInfo(hdrPtr, 76u, sample)) {
          sample.tick = entry.tick;
          sample.fromSignon = entry.command == 1;
          if (sample.fromSignon) ++summary.signonViewSamples;
          if (summary.viewSamples.size() >= kMaxViewSamples) {
            ++summary.viewSamplesDropped;
          } else {
            summary.viewSamples.push_back(sample);
          }
        }
      }
    }
    const std::uint8_t* pktPtr = nullptr;
    std::size_t pktSz = 0;
    if (mapped.valid()) {
      if (!mapEntrySpan(entry, 128u * 1024u * 1024u, pktPtr, pktSz)) { ++summary.malformedPackets; continue; }
    } else {
      if (payload.capacity() > 1024u * 1024u) std::vector<std::uint8_t>{}.swap(payload);
      if (!readEntrySeq(entry, payload, 128u * 1024u * 1024u)) { ++summary.malformedPackets; continue; }
      pktPtr = payload.data();
      pktSz = payload.size();
    }
    if (prof) {
      g_scanBreakdown.ioMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - ioStart).count();
    }
    resetCameraCaptureForPacket(summary);
    if (summary.tickAuditCapture != nullptr) {
      summary.tickAuditCapture->beginPacket(entry.tick, entry.command, summary.lastNetworkTick);
    }
    const auto streamStart = prof ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    DemoMessageStreamResult stream;
    const bool streamOk = decodeDemoMessageStreamSpan(pktPtr, pktSz, pktSz * 8u, entry.tick,
                                                      summary.lastNetworkTick, summary, stream,
                                                      static_cast<std::uint32_t>(entryIndex));
    ++summary.packetsScanned;
    const auto auditStart = prof ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    if (prof) {
      g_scanBreakdown.streamMs += std::chrono::duration<double, std::milli>(auditStart - streamStart).count();
    }
    if (summary.tickAuditCapture != nullptr) {
      summary.tickAuditCapture->endPacket(summary, stream.finalNetworkTick, stream.sawNetTick);
    }
    if (prof) {
      g_scanBreakdown.auditEndMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - auditStart).count();
    }
    if (!streamOk || !stream.packetValid || !stream.decodedAny) ++summary.malformedPackets;
    if (entry.command == 2) {
      const bool tickKnown = streamOk && stream.finalNetworkTickKnown;
      const std::int64_t playbackIndex =
          static_cast<std::int64_t>(entry.tick) - static_cast<std::int64_t>(summary.firstDataEntryTick);
      if (playbackIndex >= kMaxPlaybackRows) {
        if (parserBudgetRejectReason() == nullptr) setParserBudgetRejectReason("playback-row-cap");
        ++summary.malformedPackets;
      } else if (playbackIndex >= 0) {
        const std::size_t row = static_cast<std::size_t>(playbackIndex);
        if (row >= summary.packetServerTicks.size()) {
          summary.packetServerTicks.resize(row + 1, -1);
          summary.packetServerTickKnown.resize(row + 1, 0u);
          summary.packetServerTickOwn.resize(row + 1, 0u);
        }
        summary.packetServerTickOwn[row] = 1u;
        ++summary.dataPacketCount;
        if (tickKnown) {
          summary.packetServerTicks[row] = stream.finalNetworkTick;
          summary.packetServerTickKnown[row] = 1u;
          ++summary.serverTickKnownCount;
          if (summary.firstDataNetTick < 0) summary.firstDataNetTick = stream.finalNetworkTick;
        }
        stampCameraTickRow(summary, stream, row, tickKnown);
      }
      if (stream.sawNetTick) ++summary.packetsWithOwnNetTick;
      if (summary.firstDataPacketOwnNetTick < 0) {
        summary.firstDataPacketOwnNetTick = stream.sawNetTick ? 1 : 0;
      }
      if (maxDataPackets > 0 && summary.packetEntitiesCount > 0 && cursor.dataPacketsScanned >= maxDataPackets) {
        cursor.nextEntryIndex = entryIndex + 1u;
        cursor.phase1EndEntryIndex = entryIndex + 1u;
        cursor.phase1Complete = true;
        cursor.fullComplete = (cursor.nextEntryIndex >= index.entries.size());
        return true;
      }
    }
  }
  cursor.nextEntryIndex = entryIndex;
  cursor.fullComplete = true;
  if (!cursor.phase1Complete) {
    cursor.phase1EndEntryIndex = entryIndex;
    cursor.phase1Complete = true;
  }
  return summary.packetsScanned > 0;
}

}  // namespace

void finalizeDemoNetworkSummary(DemoNetworkSummary& summary) {
  const bool prof = g_scanBreakdown.enabled;
  const auto postStart = prof ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
  for (std::size_t i = 1; i < summary.packetServerTicks.size(); ++i) {
    if (summary.packetServerTickOwn[i] != 0) continue;
    if (summary.packetServerTickKnown[i - 1] != 0) {
      summary.packetServerTicks[i] = summary.packetServerTicks[i - 1];
      summary.packetServerTickKnown[i] = 1u;
      ++summary.serverTickHeldCount;
    }
  }
  std::int32_t previousRecordedTick = -1;
  for (std::size_t i = 0; i < summary.packetServerTicks.size(); ++i) {
    if (summary.packetServerTickOwn[i] == 0 || summary.packetServerTickKnown[i] == 0) continue;
    if (previousRecordedTick >= 0) {
      const std::int32_t delta = summary.packetServerTicks[i] - previousRecordedTick;
      if (delta > 1) ++summary.serverTickGaps;
      else if (delta <= 0) ++summary.serverTickStalls;
    }
    previousRecordedTick = summary.packetServerTicks[i];
  }
  for (std::size_t i = 1; i < summary.viewSamples.size(); ++i) {
    if (summary.viewSamples[i].tick <= summary.viewSamples[i - 1].tick) ++summary.viewSamplesOutOfOrder;
  }
  auto& viewSamples = summary.viewSamples;
  std::size_t dataCount = 0;
  for (const auto& sample : viewSamples) {
    if (sample.fromSignon) continue;
    if (sample.source == DemoViewSource::FixAngle) {
      summary.fixAngleSamples.push_back(sample);
    } else {
      viewSamples[dataCount++] = sample;
    }
  }
  viewSamples.resize(dataCount);
  std::stable_sort(viewSamples.begin(), viewSamples.end(),
      [](const DemoViewSample& a, const DemoViewSample& b) { return a.tick < b.tick; });
  std::size_t kept = 0;
  for (const auto& sample : viewSamples) {
    if (kept > 0 && viewSamples[kept - 1].tick == sample.tick) {
      ++summary.viewSamplesDuplicates;
      viewSamples[kept - 1] = sample;
    } else {
      viewSamples[kept++] = sample;
    }
  }
  viewSamples.resize(kept);
  summary.viewSamplesOrdered = true;
  summary.viewSamplesOutOfOrderAfterRepair = 0;
  for (std::size_t i = 1; i < summary.viewSamples.size(); ++i) {
    if (summary.viewSamples[i].tick <= summary.viewSamples[i - 1].tick) {
      summary.viewSamplesOrdered = false;
      ++summary.viewSamplesOutOfOrderAfterRepair;
    }
  }
  for (const auto& entity : summary.entityStates) {
    for (const auto& [name, value] : entity.properties) {
      if (name.find("m_vecOrigin") != std::string::npos) ++summary.entityOriginStateCount;
      if (name.find("m_iHealth") != std::string::npos) ++summary.entityHealthStateCount;
      if (name.find("m_iTeamNum") != std::string::npos) ++summary.entityTeamStateCount;
      if (name.find("m_iClass") != std::string::npos) ++summary.entityClassStateCount;
      if (name.find("m_hActiveWeapon") != std::string::npos) ++summary.entityWeaponStateCount;
      if (name.find("m_iObserver") != std::string::npos || name.find("m_hObserver") != std::string::npos) ++summary.entityObserverStateCount;
    }
  }
  for (auto& event : summary.decodedSoundEvents) {
    const auto it = summary.soundPrecache.find(event.soundIndex);
    if (it == summary.soundPrecache.end()) {
      ++summary.decodedSoundResourceMisses;
    } else {
      event.resourceName = it->second;
      ++summary.decodedSoundResourceMatches;
    }
  }
  if (prof) {
    g_scanBreakdown.postMs = std::chrono::duration<double, std::milli>(
      std::chrono::steady_clock::now() - postStart).count();
    std::fprintf(stderr,
      "scan-profile: packets=%zu flushes=%zu diskWrites=%zu io=%.1f stream=%.1f "
      "packetEnt=%.1f gameEvent=%.1f tempEnt=%.1f otherMsg=%.1f auditEnd=%.1f post=%.1f\n",
      summary.packetsScanned, summary.entityHistoryFlushes, summary.entityArchiveDiskWrites,
      g_scanBreakdown.ioMs, g_scanBreakdown.streamMs, g_scanBreakdown.packetEntMs,
      g_scanBreakdown.gameEventMs, g_scanBreakdown.tempEntMs, g_scanBreakdown.otherMsgMs,
      g_scanBreakdown.auditEndMs, g_scanBreakdown.postMs);
    demoEntityPrintScanProfile();
  }
}

bool scanKnownDemoMessagesPhase1(const std::filesystem::path& path, const DemoIndex& index,
    DemoNetworkSummary& summary, ProgressiveScanCursor& cursor,
    std::uint32_t maxDataPackets, const std::function<bool(unsigned)>& progress) {
  if (summary.networkProtocol <= 0) return false;
  cursor = {};
  resetSummaryForScan(summary);
  g_scanBreakdown = ScanBreakdown{};
  g_scanBreakdown.enabled = scanProfileEnvEnabled();
  demoEntityResetScanProfile(g_scanBreakdown.enabled);
  return scanDemoEntryRange(path, index, summary, 0u, maxDataPackets, cursor, progress);
}

bool scanKnownDemoMessagesPhase2(const std::filesystem::path& path, const DemoIndex& index,
    DemoNetworkSummary& summary, ProgressiveScanCursor& cursor,
    const std::function<bool(unsigned)>& progress) {
  if (!cursor.fullComplete) {
    if (!scanDemoEntryRange(path, index, summary, cursor.nextEntryIndex, 0u, cursor, progress)) {
      return false;
    }
  }
  finalizeDemoNetworkSummary(summary);
  return summary.packetsScanned > 0 && (!progress || progress(100));
}

bool scanKnownDemoMessages(const std::filesystem::path& path, const DemoIndex& index,
    DemoNetworkSummary& summary, const std::function<bool(unsigned)>& progress) {
  if (summary.networkProtocol <= 0) return false;
  ProgressiveScanCursor cursor;
  resetSummaryForScan(summary);
  g_scanBreakdown = ScanBreakdown{};
  g_scanBreakdown.enabled = scanProfileEnvEnabled();
  demoEntityResetScanProfile(g_scanBreakdown.enabled);
  if (!scanDemoEntryRange(path, index, summary, 0u, 0u, cursor, progress)) return false;
  finalizeDemoNetworkSummary(summary);
  return summary.packetsScanned > 0 && (!progress || progress(100));
}

} // namespace tf2::native
