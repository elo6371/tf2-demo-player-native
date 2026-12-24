#include "demo_header.h"

#include "animation_phase_for_tick.h"
#include "demo_tick_audit.h"
#include "entity_dormant.h"
#include "entity_model.h"
#include "entity_snapshot_replay.h"
// task-40: the slot-lifetime capture is defined here, and the two sites below are
// the only two that advance the per-slot counter. Including it keeps the capture
// type out of demo_header.h, which only forward declares it.
#include "wearable_instance.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fstream>
#include <limits>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <mutex>
#include <thread>
#include <Windows.h>
#include <queue>
#include <chrono>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

#include "demo_header_internal.h"

namespace tf2::native {

struct ArchiveArenaHolder;

namespace {
std::atomic<bool> g_entityArchiveWriteFailed{false};
}  // namespace

bool entityHistoryArchiveWriteFailed() {
  return g_entityArchiveWriteFailed.load(std::memory_order_relaxed);
}

void resetEntityHistoryArchiveWriteFailed() {
  g_entityArchiveWriteFailed.store(false, std::memory_order_relaxed);
}

struct ArchivedEntityStates {
  HANDLE file = INVALID_HANDLE_VALUE;
  std::shared_ptr<ArchiveArenaHolder> arena;
  std::uint64_t offset = 0;
  DWORD size = 0;
  std::shared_ptr<const void> cachedBytes;

  ~ArchivedEntityStates() {
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
  }
};

struct ArchivedEntityStateCache {
  std::mutex mutex;
  std::weak_ptr<const ArchivedEntityStates> file;
  std::vector<EntityState> states;
  std::shared_ptr<ArchiveArenaHolder> arena;
};

namespace {
struct ArchiveWriter;
}  // namespace
using ArchivedSlotBlobCache =
    std::vector<std::pair<std::shared_ptr<const EntityState>, std::vector<std::uint8_t>>>;

struct ArchiveArenaHolder {
  struct PendingChunk {
    std::shared_ptr<ArchivedEntityStates> target;
    std::unique_ptr<std::uint8_t[]> bytes;
    DWORD size = 0;
    std::function<bool(ArchiveWriter&, ArchivedSlotBlobCache&)> encode;
  };
  HANDLE file = INVALID_HANDLE_VALUE;
  std::uint64_t writeOffset = 0;
  DWORD allocGranularity = 65536u;
  std::mutex writeMutex;
  std::condition_variable cvWork;
  std::condition_variable cvIdle;
  std::condition_variable cvSpace;
  std::deque<PendingChunk> queue;
  std::thread worker;
  bool busy = false;
  bool stop = false;
  bool writeFailed = false;

  void startWorkerLocked();

  std::shared_ptr<ArchivedEntityStates> enqueueRaw(
      std::shared_ptr<ArchiveArenaHolder> self,
      std::unique_ptr<std::uint8_t[]> bytes, DWORD size) {
    auto target = std::make_shared<ArchivedEntityStates>();
    target->arena = std::move(self);
    target->size = size;
    if (size == 0) return target;
    std::unique_lock<std::mutex> lock(writeMutex);
    startWorkerLocked();
    // Apply backpressure so fast demo decode cannot pile up unbounded checkpoint blobs.
    cvSpace.wait(lock, [this]() { return queue.size() < 16u || stop; });
    if (stop) return target;
    queue.push_back({target, std::move(bytes), size, {}});
    cvWork.notify_one();
    return target;
  }

  void enqueueTask(std::shared_ptr<ArchivedEntityStates> target,
      std::function<bool(ArchiveWriter&, ArchivedSlotBlobCache&)> encode) {
    std::unique_lock<std::mutex> lock(writeMutex);
    startWorkerLocked();
    cvSpace.wait(lock, [this]() { return queue.size() < 16u || stop; });
    if (stop) return;
    queue.push_back({std::move(target), {}, 0, std::move(encode)});
    cvWork.notify_one();
  }

  bool flush() {
    std::unique_lock<std::mutex> lock(writeMutex);
    cvIdle.wait(lock, [this]() { return queue.empty() && !busy; });
    return !writeFailed;
  }

  ~ArchiveArenaHolder() {
    {
      std::lock_guard<std::mutex> lock(writeMutex);
      stop = true;
    }
    cvWork.notify_one();
    cvSpace.notify_all();
    if (worker.joinable()) worker.join();
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
  }
};

namespace {

struct EntityScanProfile {
  bool enabled = false;
  double preserveMs = 0.0;
  double enterMs = 0.0;
  double leaveDelMs = 0.0;
  double projVisMs = 0.0;
  double transformMs = 0.0;
  double appendHistMs = 0.0;
  double archiveDiskMs = 0.0;
  double checkpointPushMs = 0.0;
  double tailMs = 0.0;
};
thread_local EntityScanProfile g_entProf;

}  // namespace

void demoEntityResetScanProfile(bool enabled) {
  g_entProf = EntityScanProfile{};
  g_entProf.enabled = enabled;
}

void demoEntityPrintScanProfile() {
  if (!g_entProf.enabled) return;
  std::fprintf(stderr,
    "entity-scan-profile: preserve=%.1f enter=%.1f leaveDel=%.1f projVis=%.1f "
    "transform=%.1f appendHist=%.1f (ckptCopy=%.1f archiveDisk=%.1f) tail=%.1f\n",
    g_entProf.preserveMs, g_entProf.enterMs, g_entProf.leaveDelMs, g_entProf.projVisMs,
    g_entProf.transformMs, g_entProf.appendHistMs, g_entProf.checkpointPushMs,
    g_entProf.archiveDiskMs, g_entProf.tailMs);
}

namespace {

const std::string& entityPropertyKey(const SendPropSchema& prop, std::string& scratch) {
  if (prop.ownerTable.empty()) return prop.name;
  scratch.assign(prop.ownerTable);
  scratch.push_back('.');
  scratch.append(prop.name);
  return scratch;
}

void ensureEntityClassMasks(DemoNetworkSummary& summary) {
  const std::size_t n = summary.serverClassSchemas.size();
  if (summary.projectileTrackClassMask.size() != n) {
    summary.projectileTrackClassMask.assign(n, 0u);
    for (std::size_t i = 0; i < n; ++i) {
      const auto& schema = summary.serverClassSchemas[i];
      if (schema.id < n) {
        summary.projectileTrackClassMask[schema.id] = isProjectileTrackClass(schema.name) ? 1u : 0u;
      }
    }
  }
  if (summary.travelledClassMask.size() != 65536u) {
    summary.travelledClassMask.assign(65536u, 0u);
    for (std::size_t i = 0; i < n; ++i) {
      const auto& schema = summary.serverClassSchemas[i];
      if (schema.id < 65536u && isSkinnedEntityClass(schema.name)) {
        summary.travelledClassMask[schema.id] = 1u;
      }
    }
  }
  if (summary.viewModelClassMask.size() != n) {
    summary.viewModelClassMask.assign(n, 0u);
    summary.playerClassMask.assign(n, 0u);
    for (std::size_t i = 0; i < n; ++i) {
      const auto& name = summary.serverClassSchemas[i].name;
      if (name.find("ViewModel") != std::string::npos) summary.viewModelClassMask[i] = 1u;
      if (name == "CTFPlayer") summary.playerClassMask[i] = 1u;
    }
  }
}

void syncActiveSlotMasks(DemoNetworkSummary& summary, std::uint16_t slot, std::int32_t newClassId) {
  if (slot >= 2048u) return;
  ensureEntityClassMasks(summary);
  if (summary.activeProjectilePresent.size() < 2048u) {
    summary.activeProjectilePresent.assign(2048u, 0u);
    summary.activeSkinnedPresent.assign(2048u, 0u);
  }
  const bool wantProj = newClassId >= 0
    && static_cast<std::size_t>(newClassId) < summary.projectileTrackClassMask.size()
    && summary.projectileTrackClassMask[static_cast<std::size_t>(newClassId)] != 0u;
  const bool wantSkin = newClassId >= 0
    && static_cast<std::size_t>(newClassId) < summary.travelledClassMask.size()
    && summary.travelledClassMask[static_cast<std::size_t>(newClassId)] != 0u;
  if (wantProj && !summary.activeProjectilePresent[slot]) {
    summary.activeProjectilePresent[slot] = 1u;
    summary.activeProjectileSlots.push_back(slot);
  } else if (!wantProj && summary.activeProjectilePresent[slot]) {
    summary.activeProjectilePresent[slot] = 0u;
    auto& slots = summary.activeProjectileSlots;
    for (std::size_t i = 0; i < slots.size(); ++i) {
      if (slots[i] == slot) {
        slots[i] = slots.back();
        slots.pop_back();
        break;
      }
    }
  }
  if (wantSkin && !summary.activeSkinnedPresent[slot]) {
    summary.activeSkinnedPresent[slot] = 1u;
    summary.activeSkinnedSlots.push_back(slot);
  } else if (!wantSkin && summary.activeSkinnedPresent[slot]) {
    summary.activeSkinnedPresent[slot] = 0u;
    auto& slots = summary.activeSkinnedSlots;
    for (std::size_t i = 0; i < slots.size(); ++i) {
      if (slots[i] == slot) {
        slots[i] = slots.back();
        slots.pop_back();
        break;
      }
    }
  }
}

DemoNetworkSummary::EntitySlotPropCache* ensureSlotPropCache(DemoNetworkSummary* summary,
    std::int32_t entityIndex) {
  if (!summary || entityIndex < 0 || entityIndex >= 2048) return nullptr;
  if (summary->entitySlotPropCaches.size() < 2048u) {
    summary->entitySlotPropCaches.resize(2048u);
  }
  return &summary->entitySlotPropCaches[static_cast<std::size_t>(entityIndex)];
}

void invalidateSlotPropCache(DemoNetworkSummary& summary, std::int32_t entityIndex) {
  if (entityIndex < 0 || entityIndex >= 2048) return;
  if (static_cast<std::size_t>(entityIndex) < summary.entitySlotPropCaches.size()) {
    auto& cache = summary.entitySlotPropCaches[static_cast<std::size_t>(entityIndex)];
    cache.table = nullptr;
    cache.expectedSize = 0;
  }
  if (static_cast<std::size_t>(entityIndex) < summary.renderTrackAmbiguousSlot.size()) {
    summary.renderTrackAmbiguousSlot[static_cast<std::size_t>(entityIndex)] = 0u;
  }
}

void markCowSlotDirty(DemoNetworkSummary& summary, std::int32_t entityIndex) {
  if (entityIndex < 0 || entityIndex >= 2048) return;
  if (summary.entityCowDirty.size() < 2048u) {
    summary.entityCowStates.resize(2048u);
    summary.entityCowDirty.assign(2048u, 1u);
  }
  summary.entityCowDirty[static_cast<std::size_t>(entityIndex)] = 1u;
}

const DemoNetworkSummary::EntitySlotPropCache* readySlotCache(DemoNetworkSummary& summary,
    std::size_t slot, const SendTableSchema* table, const EntityState& state) {
  if (!table || !table->watchMaskReady || slot >= summary.entitySlotPropCaches.size()) return nullptr;
  auto& cache = summary.entitySlotPropCaches[slot];
  if (cache.table != table || cache.expectedSize != state.properties.size()) return nullptr;
  if (cache.seededFromBaseline) {
    if (cache.props.size() == table->flattenedProps.size()) {
      for (std::size_t idx = 0; idx < table->flattenedProps.size(); ++idx) {
        const auto& prop = table->flattenedProps[idx];
        if ((prop.watchMask & (kPropWatchRenderTrack | kPropWatchPlayerVis | kPropWatchPlayerStance
            | kPropWatchViewModelSeq | kPropWatchWeaponWorldModel | kPropWatchTeamClass)) == 0u) continue;
        if (cache.props[idx] != nullptr || prop.fullName.empty()) continue;
        const auto found = state.properties.find(prop.fullName);
        if (found != state.properties.end()) {
          cache.props[idx] = const_cast<EntityPropertyValue*>(&found->second);
        }
      }
    }
    cache.seededFromBaseline = false;
  }
  return &cache;
}

void recordPlayerTeamClassSample(DemoNetworkSummary& summary, std::int32_t tick,
    std::uint16_t slot, std::int32_t classId, const SendTableSchema* table) {
  ensureEntityClassMasks(summary);
  const bool isPlayer = classId >= 0
      && static_cast<std::size_t>(classId) < summary.playerClassMask.size()
      && summary.playerClassMask[static_cast<std::size_t>(classId)] != 0u;
  if (!isPlayer) {
    auto found = summary.playerTeamClassHistory.find(slot);
    if (found == summary.playerTeamClassHistory.end() || found->second.empty()) return;
    const auto& back = found->second.back();
    if (back.team == -1 && back.playerClass == -1) return;
    if (back.tick == tick) {
      found->second.back().team = -1;
      found->second.back().playerClass = -1;
    } else {
      found->second.push_back({tick, -1, -1});
    }
    return;
  }
  std::int32_t team = -1;
  std::int32_t playerClass = -1;
  const auto& state = summary.entityStates[slot];
  const auto* readyCache = readySlotCache(summary, slot, table, state);
  if (readyCache) {
    const auto readCached = [&](const char* name, std::int32_t& out) {
      const EntityPropertyValue* best = nullptr;
      const std::string* bestName = nullptr;
      for (const std::int16_t idx : table->teamClassPropIndices) {
        const auto uidx = static_cast<std::size_t>(idx);
        if (uidx >= table->flattenedProps.size() || uidx >= readyCache->props.size()) continue;
        const auto* val = readyCache->props[uidx];
        if (!val) continue;
        const auto& prop = table->flattenedProps[uidx];
        if (prop.name != name) continue;
        const auto& full = prop.fullName.empty() ? prop.name : prop.fullName;
        if (!best || val->lastWriteTick > best->lastWriteTick
            || (val->lastWriteTick == best->lastWriteTick && full < *bestName)) {
          best = val;
          bestName = &full;
        }
      }
      if (!best || best->type != SendPropType::Int) return false;
      out = static_cast<std::int32_t>(best->intValue);
      return true;
    };
    std::int32_t val = -1;
    if (readCached("m_iTeamNum", val) && val > 0) team = val;
    if (readCached("m_iClass", val) && val >= 1 && val <= 9) playerClass = val;
  } else {
    const auto* teamVal = findPropertyCandidate(state, "m_iTeamNum");
    if (teamVal && teamVal->type == SendPropType::Int && teamVal->intValue > 0) {
      team = static_cast<std::int32_t>(teamVal->intValue);
    }
    const auto* classVal = findPropertyCandidate(state, "m_iClass");
    if (classVal && classVal->type == SendPropType::Int
        && classVal->intValue >= 1 && classVal->intValue <= 9) {
      playerClass = static_cast<std::int32_t>(classVal->intValue);
    }
  }
  auto& rows = summary.playerTeamClassHistory[slot];
  if (!rows.empty()) {
    auto& back = rows.back();
    if (back.team == team && back.playerClass == playerClass) return;
    if (back.tick == tick) {
      back.team = team;
      back.playerClass = playerClass;
      return;
    }
  }
  rows.push_back({tick, team, playerClass});
}

}  // namespace

bool readEntityPropUpdates(MessageBits& bits, const SendTableSchema* table, EntityState& state, DemoNetworkSummary* summary,
    std::int32_t packetTick, std::int32_t entityIndex, const char* stage,
    std::vector<EntityPropChange>* changes,
    std::uint32_t* touchedMask,
    DemoNetworkSummary::EntitySlotPropCache* slotCache) {
  const bool isTempStage = summary != nullptr && std::strcmp(stage, "temp") == 0;
  auto recordTempFailure = [&](const char* name, const SendPropSchema* prop) {
    if (!isTempStage || summary->firstTempEntityFailureTick >= 0) return;
    summary->firstTempEntityFailureTick = packetTick;
    summary->firstTempEntityFailureClass = state.classId;
    summary->firstTempEntityFailureStage = stage;
    summary->firstTempEntityFailureName = name;
    if (prop) {
      summary->firstTempEntityFailureType = static_cast<std::int32_t>(prop->type);
      summary->firstTempEntityFailureFlags = prop->flags;
      summary->firstTempEntityFailureBits = prop->bitCount;
    }
  };
  std::int32_t lastProp = -1;
  if (!table) {
    if (summary) {
      ++summary->entityPropMissingTableFailures;
      recordTempFailure("<missing-table>", nullptr);
      if (summary->firstEntityPropFailureTick < 0) { summary->firstEntityPropFailureClass = state.classId; summary->firstEntityPropFailureTick = packetTick; summary->firstEntityPropFailureEntity = entityIndex; summary->firstEntityPropFailureStage = stage; }
    }
    return false;
  }
  ensureSendTableWatchMasks(*table);
  if (slotCache && (slotCache->table != table || slotCache->expectedSize != state.properties.size()
      || slotCache->props.size() != table->flattenedProps.size())) {
    slotCache->table = table;
    slotCache->expectedSize = state.properties.size();
    slotCache->props.assign(table->flattenedProps.size(), nullptr);
  }
  std::string keyScratch;
  while (bits.remaining() > 0) {
    std::uint32_t hasProp = 0;
    if (!bits.read1(hasProp)) return false;
    if (!hasProp) {
      if (slotCache) slotCache->expectedSize = state.properties.size();
      return true;
    }
    std::uint32_t diff = 0;
    if (!bits.readBitVar(diff)) return false;
    lastProp += static_cast<std::int32_t>(diff) + 1;
    if (lastProp < 0 || static_cast<std::size_t>(lastProp) >= table->flattenedProps.size()) {
      if (summary) {
        ++summary->entityPropIndexFailures;
        recordTempFailure("index", nullptr);
        if (summary->firstEntityPropFailureTick < 0) {
          summary->firstEntityPropFailureClass = state.classId; summary->firstEntityPropFailureIndex = lastProp; summary->firstEntityPropFailureTick = packetTick; summary->firstEntityPropFailureEntity = entityIndex; summary->firstEntityPropFailureStage = stage; summary->firstEntityPropFailureName = "index";
        }
      }
      if (slotCache) slotCache->table = nullptr;
      return false;
    }
    const auto propIdx = static_cast<std::size_t>(lastProp);
    const auto& prop = table->flattenedProps[propIdx];
    if (summary != nullptr && summary->analysisOnlyMode && (stage == nullptr || stage[0] != 't')) {
      constexpr std::uint32_t kAnalysisKeepMask = kPropWatchAuditCore | kPropWatchTeamClass | kPropWatchWeaponFire | kPropWatchAnalysisAux;
      if ((prop.watchMask & kAnalysisKeepMask) == 0u) {
        bool skippedOk = false;
        constexpr std::uint16_t kVarFloatFlags = 2u | 32u | 8192u | 16384u | 32768u;
        if (prop.type == SendPropType::Int && (prop.flags & 32u) == 0u) {
          skippedOk = bits.skip(prop.bitCount == 0 ? 32u : prop.bitCount);
        } else if (prop.type == SendPropType::Float && (prop.flags & kVarFloatFlags) == 0u) {
          const std::uint32_t w = ((prop.flags & 4u) != 0u || prop.bitCount == 0) ? 32u : prop.bitCount;
          skippedOk = bits.skip(w);
        } else if (prop.type == SendPropType::Vector && (prop.flags & (kVarFloatFlags | 128u)) == 0u) {
          const std::uint32_t w = ((prop.flags & 4u) != 0u || prop.bitCount == 0) ? 32u : prop.bitCount;
          skippedOk = bits.skip(w * 3u);
        } else if (prop.type == SendPropType::VectorXY && (prop.flags & kVarFloatFlags) == 0u) {
          const std::uint32_t w = ((prop.flags & 4u) != 0u || prop.bitCount == 0) ? 32u : prop.bitCount;
          skippedOk = bits.skip(w * 2u);
        } else {
          skippedOk = skipSendPropValue(bits, prop);
        }
        if (!skippedOk) {
          ++summary->entityPropValueFailures;
          if (slotCache) slotCache->table = nullptr;
          return false;
        }
        continue;
      }
    }
    EntityPropertyValue value;
    if (!readSendPropValue(bits, prop, value)) {
      if (summary) {
        ++summary->entityPropValueFailures;
        recordTempFailure(prop.name.c_str(), &prop);
        if (summary->firstEntityPropFailureTick < 0) {
          summary->firstEntityPropFailureClass = state.classId; summary->firstEntityPropFailureIndex = lastProp; summary->firstEntityPropFailureTick = packetTick; summary->firstEntityPropFailureEntity = entityIndex; summary->firstEntityPropFailureStage = stage; summary->firstEntityPropFailureName = prop.name; summary->firstEntityPropFailureType = static_cast<std::int32_t>(prop.type); summary->firstEntityPropFailureFlags = prop.flags; summary->firstEntityPropFailureBits = prop.bitCount;
        }
      }
      if (slotCache) slotCache->table = nullptr;
      return false;
    }
    // Stamp before the copy below, so the history record carries the same tick as
    // the state: a replayed value must not look fresher than it is. One stamp here
    // covers all four call sites (preserve / baseline / enter / temp) because they
    // all pass their packet tick into this function.
    value.lastWriteTick = packetTick;
    if (touchedMask) *touchedMask |= prop.watchMask;
    const bool scalarValue = value.type <= SendPropType::VectorXY;
    if (changes) {
      if (changes->capacity() == 0) changes->reserve(4u);
      if (scalarValue) {
        changes->emplace_back();
        auto& change = changes->back();
        change.propIndex = static_cast<std::uint32_t>(lastProp);
        change.value.type = value.type;
        change.value.intValue = value.intValue;
        change.value.x = value.x;
        change.value.y = value.y;
        change.value.z = value.z;
        change.value.lastWriteTick = packetTick;
      } else {
        EntityPropChange change;
        change.propIndex = static_cast<std::uint32_t>(lastProp);
        change.value = value;  // copy for the history record; the state takes the original
        changes->push_back(std::move(change));
      }
    }
    bool hasOldFireVal = false;
    SendPropType oldFireType = SendPropType::Int;
    std::int64_t oldFireInt = 0;
    const bool watchWeaponFire = summary != nullptr && entityIndex >= 0
        && (prop.watchMask & kPropWatchWeaponFire) != 0u
        && stage != nullptr && stage[0] == 'p'
        && summary->weaponFireEvents.size() < 262144u;
    EntityPropertyValue* storedValue = nullptr;
    if (slotCache && slotCache->props[propIdx] != nullptr) {
      storedValue = slotCache->props[propIdx];
      if (watchWeaponFire) {
        oldFireType = storedValue->type;
        oldFireInt = storedValue->intValue;
        hasOldFireVal = true;
      }
      if (scalarValue && storedValue->type <= SendPropType::VectorXY) {
        storedValue->type = value.type;
        storedValue->intValue = value.intValue;
        storedValue->x = value.x;
        storedValue->y = value.y;
        storedValue->z = value.z;
        storedValue->lastWriteTick = packetTick;
      } else {
        *storedValue = std::move(value);
      }
    } else {
      const auto& key = prop.fullName.empty() ? entityPropertyKey(prop, keyScratch) : prop.fullName;
      if (watchWeaponFire) {
        if (const auto existing = state.properties.find(key); existing != state.properties.end()) {
          oldFireType = existing->second.type;
          oldFireInt = existing->second.intValue;
          hasOldFireVal = true;
        }
      }
      const auto property = state.properties.insert_or_assign(key, std::move(value)).first;
      storedValue = &property->second;
      if (slotCache) slotCache->props[propIdx] = storedValue;
    }
    if (watchWeaponFire && hasOldFireVal && state.classId >= 0) {
      if (const std::string* weaponClassName = resolveServerClassName(*summary, state.classId)) {
        const bool isClip1 = prop.name == "m_iClip1" || (prop.name.size() > 9
            && prop.name.compare(prop.name.size() - 9, 9, ".m_iClip1") == 0);
        const bool clipFire = isClip1 && storedValue->type == SendPropType::Int
            && oldFireType == SendPropType::Int && oldFireInt > 0
            && storedValue->intValue >= 0 && storedValue->intValue < oldFireInt
            && (oldFireInt - storedValue->intValue) <= 2;
        if (clipFire) {
          const auto* ownerProp = findPropertySuffix(state.properties, "m_hOwnerEntity");
          if (!ownerProp || ownerProp->type != SendPropType::Int) {
            ownerProp = findPropertySuffix(state.properties, "m_hOwner");
          }
          if (ownerProp && ownerProp->type == SendPropType::Int) {
            const std::uint16_t ownerEnt = static_cast<std::uint16_t>(static_cast<std::uint32_t>(ownerProp->intValue) & 0x7ffu);
            if (ownerEnt > 0 && ownerEnt < 2048u) {
              std::int32_t itemDef = -1;
              if (const auto* defProp = findPropertySuffix(state.properties, "m_iItemDefinitionIndex");
                  defProp && defProp->type == SendPropType::Int) {
                itemDef = static_cast<std::int32_t>(defProp->intValue);
              }
              summary->weaponFireEvents.push_back({packetTick, 0, ownerEnt, 0, -1, itemDef,
                *weaponClassName, 1u});
            }
          }
        }
      }
    }
    // task-35: one hook per written property, so the audit sees the same delta
    // stream the renderer does. The capture filters on the property name; the
    // pointer test keeps the cost at one branch when no audit was requested.
    if (summary != nullptr && entityIndex >= 0 && summary->tickAuditCapture != nullptr
        && (prop.watchMask & summary->tickAuditCapture->neededPropWatchMask()) != 0u) {
      summary->tickAuditCapture->observeEntityProperty(*summary, packetTick, entityIndex,
          state.classId, prop.name.c_str(), *storedValue);
    }
  }
  if (slotCache) slotCache->table = nullptr;
  return false;
}
namespace {

constexpr std::size_t kMaxArchivedEntityBytes = 256u * 1024u * 1024u;
constexpr std::size_t kArchivePropertyHeaderBytes =
    sizeof(SendPropType) + sizeof(std::int32_t) + sizeof(std::uint8_t);

struct ArchiveWriter {
  std::unique_ptr<std::uint8_t[]> bytes;
  std::size_t size = 0;
  std::size_t capacity = 0;

  std::uint8_t* append(std::size_t count) {
    if (count > kMaxArchivedEntityBytes - size) return nullptr;
    const auto needed = size + count;
    if (needed > capacity) {
      const auto grown = std::min(kMaxArchivedEntityBytes, capacity + capacity / 2u);
      capacity = std::max({needed, grown, std::size_t{512u * 1024u}});
      std::unique_ptr<std::uint8_t[]> next(new std::uint8_t[capacity]);
      if (size != 0) std::memcpy(next.get(), bytes.get(), size);
      bytes = std::move(next);
    }
    auto* result = bytes.get() + size;
    size = needed;
    return result;
  }

  bool write(const void* data, std::size_t count) {
    if (count == 0) return true;
    auto* target = append(count);
    if (!target) return false;
    std::memcpy(target, data, count);
    return true;
  }
};

struct ArchiveReader {
  const std::uint8_t* next;
  std::size_t remaining;

  bool read(void* data, std::size_t size) {
    if (size > remaining) return false;
    // Guard mapped archive reads against EXCEPTION_IN_PAGE_ERROR on truncated/corrupt files.
    const auto copySeh = [](void* dst, const void* src, std::size_t n) -> bool {
      __try {
        std::memcpy(dst, src, n);
        return true;
      } __except (GetExceptionCode() == EXCEPTION_IN_PAGE_ERROR
              || GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION
          ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return false;
      }
    };
    if (!copySeh(data, next, size)) return false;
    next += size;
    remaining -= size;
    return true;
  }
};

bool writeArchiveString(ArchiveWriter& writer, const std::string& text) {
  if (text.size() > kMaxArchivedEntityBytes) return false;
  const auto length = static_cast<std::uint32_t>(text.size());
  auto* target = writer.append(sizeof(length) + length);
  if (!target) return false;
  std::memcpy(target, &length, sizeof(length));
  std::memcpy(target + sizeof(length), text.data(), length);
  return true;
}

bool readArchiveString(ArchiveReader& reader, std::string& text) {
  std::uint32_t length = 0;
  if (!reader.read(&length, sizeof(length)) || length > reader.remaining) return false;
  text.assign(reinterpret_cast<const char*>(reader.next), length);
  reader.next += length;
  reader.remaining -= length;
  return true;
}

enum ArchivePropertyField : std::uint8_t {
  ArchiveInt = 1u << 0,
  ArchiveX = 1u << 1,
  ArchiveY = 1u << 2,
  ArchiveZ = 1u << 3,
  ArchiveString = 1u << 4,
  ArchiveArray = 1u << 5
};

bool writeArchiveProperty(ArchiveWriter& writer, const EntityPropertyValue& value) {
  const auto& arrayElems = value.arrayElements();
  const auto& strVal = value.stringValue();
  if (arrayElems.size() > kMaxArchivedEntityBytes) return false;
  // These archives are temporary files owned by this replay session. Store
  // only populated fields, keeping the bit patterns of negative zero and NaNs.
  const std::uint8_t fields = (value.intValue != 0 ? ArchiveInt : 0)
    | (value.x != 0.0f || std::signbit(value.x) ? ArchiveX : 0)
    | (value.y != 0.0f || std::signbit(value.y) ? ArchiveY : 0)
    | (value.z != 0.0f || std::signbit(value.z) ? ArchiveZ : 0)
    | (!strVal.empty() ? ArchiveString : 0)
    | (!arrayElems.empty() ? ArchiveArray : 0);
  std::uint8_t headerBuf[sizeof(value.type) + sizeof(value.lastWriteTick) + sizeof(fields)
      + sizeof(value.intValue) + sizeof(value.x) + sizeof(value.y) + sizeof(value.z)];
  std::size_t off = 0;
  std::memcpy(headerBuf + off, &value.type, sizeof(value.type));
  off += sizeof(value.type);
  std::memcpy(headerBuf + off, &value.lastWriteTick, sizeof(value.lastWriteTick));
  off += sizeof(value.lastWriteTick);
  std::memcpy(headerBuf + off, &fields, sizeof(fields));
  off += sizeof(fields);
  if (fields & ArchiveInt) {
    std::memcpy(headerBuf + off, &value.intValue, sizeof(value.intValue));
    off += sizeof(value.intValue);
  }
  if (fields & ArchiveX) {
    std::memcpy(headerBuf + off, &value.x, sizeof(value.x));
    off += sizeof(value.x);
  }
  if (fields & ArchiveY) {
    std::memcpy(headerBuf + off, &value.y, sizeof(value.y));
    off += sizeof(value.y);
  }
  if (fields & ArchiveZ) {
    std::memcpy(headerBuf + off, &value.z, sizeof(value.z));
    off += sizeof(value.z);
  }
  if (!writer.write(headerBuf, off)) return false;
  if ((fields & ArchiveString) && !writeArchiveString(writer, strVal)) return false;
  if (fields & ArchiveArray) {
    const auto elements = static_cast<std::uint32_t>(arrayElems.size());
    if (!writer.write(&elements, sizeof(elements))) return false;
    for (const auto& element : arrayElems) {
      if (!writeArchiveProperty(writer, element)) return false;
    }
  }
  return true;
}

bool readArchiveProperty(ArchiveReader& reader, EntityPropertyValue& value, unsigned depth = 0) {
  std::uint8_t fields = 0;
  const auto get = [&reader](auto& field) { return reader.read(&field, sizeof(field)); };
  if (depth > 16 || !get(value.type) || !get(value.lastWriteTick) || !get(fields)
      || (fields & 0xc0u) != 0
      || ((fields & ArchiveInt) && !get(value.intValue))
      || ((fields & ArchiveX) && !get(value.x))
      || ((fields & ArchiveY) && !get(value.y))
      || ((fields & ArchiveZ) && !get(value.z))
      || ((fields & ArchiveString) && !readArchiveString(reader, value.mutableStringValue()))) return false;
  if (!(fields & ArchiveArray)) return true;

  std::uint32_t elements = 0;
  if (!get(elements) || elements > reader.remaining / kArchivePropertyHeaderBytes) return false;
  auto& arrayElems = value.mutableArrayElements();
  arrayElems.resize(elements);
  for (auto& element : arrayElems) {
    if (!readArchiveProperty(reader, element, depth + 1)) return false;
  }
  return true;
}

bool writeArchiveState(ArchiveWriter& writer, const EntityState& state) {
  const auto properties = static_cast<std::uint32_t>(state.properties.size());
  if (!writer.write(&state.classId, sizeof(state.classId))
      || !writer.write(&properties, sizeof(properties))) return false;
  for (const auto& property : state.properties) {
    if (!writeArchiveString(writer, property.first)
        || !writeArchiveProperty(writer, property.second)) return false;
  }
  return true;
}

bool readArchiveState(ArchiveReader& reader, EntityState& state) {
  std::uint32_t properties = 0;
  if (!reader.read(&state.classId, sizeof(state.classId))
      || !reader.read(&properties, sizeof(properties))
      || properties > reader.remaining / (kArchivePropertyHeaderBytes + sizeof(std::uint32_t))) return false;
  state.properties.reserve(properties);
  for (std::uint32_t index = 0; index < properties; ++index) {
    std::string key;
    EntityPropertyValue value;
    if (!readArchiveString(reader, key) || !readArchiveProperty(reader, value)) return false;
    if (!state.properties.emplace(std::move(key), std::move(value)).second) return false;
  }
  return true;
}

bool skipArchiveString(ArchiveReader& reader) {
  std::uint32_t length = 0;
  if (!reader.read(&length, sizeof(length)) || length > reader.remaining) return false;
  reader.next += length;
  reader.remaining -= length;
  return true;
}

bool skipArchiveProperty(ArchiveReader& reader, unsigned depth = 0) {
  SendPropType type{};
  std::int32_t lastTick = 0;
  std::uint8_t fields = 0;
  if (depth > 16 || !reader.read(&type, sizeof(type)) || !reader.read(&lastTick, sizeof(lastTick))
      || !reader.read(&fields, sizeof(fields)) || (fields & 0xc0u) != 0) return false;
  std::size_t scalarSkip = 0;
  if (fields & ArchiveInt) scalarSkip += sizeof(std::int64_t);
  if (fields & ArchiveX) scalarSkip += sizeof(float);
  if (fields & ArchiveY) scalarSkip += sizeof(float);
  if (fields & ArchiveZ) scalarSkip += sizeof(float);
  if (scalarSkip > reader.remaining) return false;
  reader.next += scalarSkip;
  reader.remaining -= scalarSkip;
  if ((fields & ArchiveString) && !skipArchiveString(reader)) return false;
  if (!(fields & ArchiveArray)) return true;
  std::uint32_t elements = 0;
  if (!reader.read(&elements, sizeof(elements))
      || elements > reader.remaining / kArchivePropertyHeaderBytes) return false;
  for (std::uint32_t i = 0; i < elements; ++i) {
    if (!skipArchiveProperty(reader, depth + 1)) return false;
  }
  return true;
}

bool skipArchiveState(ArchiveReader& reader) {
  std::int32_t classId = 0;
  std::uint32_t properties = 0;
  if (!reader.read(&classId, sizeof(classId))
      || !reader.read(&properties, sizeof(properties))
      || properties > reader.remaining / (kArchivePropertyHeaderBytes + sizeof(std::uint32_t))) return false;
  for (std::uint32_t index = 0; index < properties; ++index) {
    if (!skipArchiveString(reader) || !skipArchiveProperty(reader)) return false;
  }
  return true;
}

bool skipArchivedDelta(ArchiveReader& reader, std::uint8_t flags) {
  const bool removed = (flags & 1u) != 0;
  const bool dormant = (flags & 2u) != 0;
  const bool fullState = (flags & 4u) != 0;
  if (removed || dormant) return true;
  if (fullState) return skipArchiveState(reader);
  std::int32_t classId = -1;
  std::uint32_t changes = 0;
  if (!reader.read(&classId, sizeof(classId)) || !reader.read(&changes, sizeof(changes))
      || changes > reader.remaining / (sizeof(std::uint32_t) + kArchivePropertyHeaderBytes)) return false;
  for (std::uint32_t i = 0; i < changes; ++i) {
    std::uint32_t propIndex = 0;
    if (!reader.read(&propIndex, sizeof(propIndex)) || !skipArchiveProperty(reader)) return false;
  }
  return true;
}

bool createTempArchiveFilePath(wchar_t (&outPath)[MAX_PATH]) {
  outPath[0] = L'\0';
  wchar_t defaultDir[MAX_PATH]{};
  const DWORD defaultLen = GetTempPathW(MAX_PATH, defaultDir);
  ULARGE_INTEGER defaultFree{};
  const bool hasDefault = (defaultLen > 0 && defaultLen < MAX_PATH);
  if (hasDefault) {
    if (!GetDiskFreeSpaceExW(defaultDir, &defaultFree, nullptr, nullptr)) {
      defaultFree.QuadPart = 0;
    }
  }
  constexpr ULONGLONG kPreferredFreeBytes = 8ull * 1024ull * 1024ull * 1024ull;
  constexpr ULONGLONG kMinFallbackFreeBytes = 2ull * 1024ull * 1024ull * 1024ull;
  if (hasDefault && defaultFree.QuadPart >= kPreferredFreeBytes) {
    if (GetTempFileNameW(defaultDir, L"tfc", 0, outPath) != 0) return true;
  }
  // Low-disk fallback: pick the fixed local drive with the most available space.
  const DWORD driveMask = GetLogicalDrives();
  wchar_t bestDrive = L'\0';
  ULONGLONG bestFree = defaultFree.QuadPart;
  for (int i = 0; i < 26; ++i) {
    if ((driveMask & (1u << i)) == 0u) continue;
    wchar_t root[4] = {static_cast<wchar_t>(L'A' + i), L':', L'\\', L'\0'};
    if (GetDriveTypeW(root) != DRIVE_FIXED) continue;
    ULARGE_INTEGER freeBytes{};
    if (!GetDiskFreeSpaceExW(root, &freeBytes, nullptr, nullptr)) continue;
    if (freeBytes.QuadPart >= kMinFallbackFreeBytes && freeBytes.QuadPart > bestFree) {
      bestFree = freeBytes.QuadPart;
      bestDrive = static_cast<wchar_t>(L'A' + i);
    }
  }
  if (bestDrive != L'\0') {
    wchar_t fallbackDir[MAX_PATH]{};
    fallbackDir[0] = bestDrive;
    fallbackDir[1] = L':';
    fallbackDir[2] = L'\\';
    wcscpy_s(fallbackDir + 3, MAX_PATH - 3, L"TF2DemoPlayer_tmp\\");
    if (CreateDirectoryW(fallbackDir, nullptr) || GetLastError() == ERROR_ALREADY_EXISTS) {
      if (GetTempFileNameW(fallbackDir, L"tfc", 0, outPath) != 0) return true;
    }
  }
  if (hasDefault) {
    return GetTempFileNameW(defaultDir, L"tfc", 0, outPath) != 0;
  }
  return false;
}

std::shared_ptr<ArchiveArenaHolder> ensureArchiveArena(ArchivedEntityStateCache* cache) {
  if (!cache) return {};
  std::lock_guard<std::mutex> lock(cache->mutex);
  if (!cache->arena) {
    wchar_t path[MAX_PATH]{};
    if (!createTempArchiveFilePath(path)) return {};
    auto holder = std::make_shared<ArchiveArenaHolder>();
    SYSTEM_INFO sysInfo{};
    GetSystemInfo(&sysInfo);
    holder->allocGranularity = sysInfo.dwAllocationGranularity ? sysInfo.dwAllocationGranularity : 65536u;
    holder->file = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (holder->file == INVALID_HANDLE_VALUE) {
      DeleteFileW(path);
      return {};
    }
    cache->arena = std::move(holder);
  }
  return cache->arena;
}

std::shared_ptr<const ArchivedEntityStates> writeArchiveFile(ArchiveWriter& writer,
    ArchivedEntityStateCache* cache = nullptr) {
  if (auto arena = ensureArchiveArena(cache)) {
    return arena->enqueueRaw(arena, std::move(writer.bytes), static_cast<DWORD>(writer.size));
  }
  wchar_t path[MAX_PATH]{};
  if (!createTempArchiveFilePath(path)) return {};

  auto archive = std::make_shared<ArchivedEntityStates>();
  archive->file = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
      FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
  if (archive->file == INVALID_HANDLE_VALUE) {
    DeleteFileW(path);
    return {};
  }
  archive->size = static_cast<DWORD>(writer.size);
  DWORD written = 0;
  if (!WriteFile(archive->file, writer.bytes.get(), archive->size, &written, nullptr)
      || written != archive->size) return {};
  return archive;
}

bool writeStatesToWriter(ArchiveWriter& writer,
    const std::vector<std::shared_ptr<const EntityState>>& sharedStates,
    const std::vector<EntityState>& states,
    ArchivedSlotBlobCache* slotBlobCache) {
  const auto slots = static_cast<std::uint32_t>(
      sharedStates.empty() ? states.size() : sharedStates.size());
  if (!writer.write(&slots, sizeof(slots))) return false;
  if (slotBlobCache && slotBlobCache->size() < slots) slotBlobCache->resize(slots);
  const EntityState absent;
  for (std::size_t slot = 0; slot < slots; ++slot) {
    if (!sharedStates.empty() && slotBlobCache) {
      const auto& sharedPtr = sharedStates[slot];
      auto& cached = (*slotBlobCache)[slot];
      if (cached.first == sharedPtr && !cached.second.empty()) {
        if (!writer.write(cached.second.data(), cached.second.size())) return false;
        continue;
      }
      const std::size_t startOffset = writer.size;
      const auto& state = sharedPtr ? *sharedPtr : absent;
      if (!writeArchiveState(writer, state)) return false;
      cached.first = sharedPtr;
      cached.second.assign(writer.bytes.get() + startOffset, writer.bytes.get() + writer.size);
      continue;
    }
    const auto& state = sharedStates.empty() ? states[slot]
        : sharedStates[slot] ? *sharedStates[slot] : absent;
    if (!writeArchiveState(writer, state)) return false;
  }
  return true;
}

std::shared_ptr<const ArchivedEntityStates> writeArchivedStates(EntityHistoryCheckpoint& checkpoint,
    ArchivedSlotBlobCache* slotBlobCache = nullptr, ArchivedEntityStateCache* cache = nullptr) {
  if (auto arena = ensureArchiveArena(cache)) {
    auto target = std::make_shared<ArchivedEntityStates>();
    target->arena = std::move(arena);
    auto sharedStates = std::move(checkpoint.sharedStates);
    auto states = std::move(checkpoint.states);
    target->arena->enqueueTask(target,
      [sharedStates = std::move(sharedStates), states = std::move(states)](
          ArchiveWriter& writer, ArchivedSlotBlobCache& cacheRef) {
        return writeStatesToWriter(writer, sharedStates, states, &cacheRef);
      });
    return target;
  }
  ArchiveWriter writer;
  if (!writeStatesToWriter(writer, checkpoint.sharedStates, checkpoint.states, slotBlobCache)) return {};
  return writeArchiveFile(writer, cache);
}

void copyCheckpointStates(const EntityHistoryCheckpoint& checkpoint, std::vector<EntityState>& states) {
  if (checkpoint.sharedStates.empty()) {
    states = checkpoint.states;
    return;
  }
  states.clear();
  states.resize(checkpoint.sharedStates.size());
  for (std::size_t slot = 0; slot < states.size(); ++slot) {
    if (checkpoint.sharedStates[slot]) states[slot] = *checkpoint.sharedStates[slot];
  }
}

void releaseCheckpointStates(EntityHistoryCheckpoint& checkpoint) {
  std::vector<EntityState>{}.swap(checkpoint.states);
  std::vector<std::shared_ptr<const EntityState>>{}.swap(checkpoint.sharedStates);
}

void unmapArchive(const void* address) { if (address) UnmapViewOfFile(address); }
std::shared_ptr<const void> mapArchive(const ArchivedEntityStates& archive) {
  if (archive.cachedBytes) return archive.cachedBytes;
  if (archive.arena) {
    if (!archive.arena->flush()) return {};
    if (archive.size == 0) {
      static const std::uint8_t kEmptyByte = 0;
      return std::shared_ptr<const void>(&kEmptyByte, [](const void*) {});
    }
    const HANDLE mapping = CreateFileMappingW(archive.arena->file, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (!mapping) return {};
    const std::uint64_t gran = archive.arena->allocGranularity;
    const std::uint64_t alignedOffset = (archive.offset / gran) * gran;
    const std::size_t delta = static_cast<std::size_t>(archive.offset - alignedOffset);
    const std::size_t mapBytes = delta + static_cast<std::size_t>(archive.size);
    const DWORD high = static_cast<DWORD>(alignedOffset >> 32);
    const DWORD low = static_cast<DWORD>(alignedOffset & 0xffffffffull);
    const void* baseView = MapViewOfFile(mapping, FILE_MAP_READ, high, low, mapBytes);
    CloseHandle(mapping);
    if (!baseView) return {};
    auto owner = std::shared_ptr<const void>(baseView, unmapArchive);
    return std::shared_ptr<const void>(owner, static_cast<const std::uint8_t*>(baseView) + delta);
  }
  const HANDLE mapping = CreateFileMappingW(archive.file, nullptr, PAGE_READONLY, 0, 0, nullptr);
  const void* view = mapping ? MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, archive.size) : nullptr;
  if (mapping) CloseHandle(mapping);
  return view ? std::shared_ptr<const void>(view, unmapArchive) : nullptr;
}

bool readArchivedStates(const ArchivedEntityStates& archive, std::vector<EntityState>& states) {
  const auto mapped = mapArchive(archive);
  if (!mapped) return false;
  ArchiveReader reader{static_cast<const std::uint8_t*>(mapped.get()), archive.size};
  std::uint32_t slots = 0;
  if (!reader.read(&slots, sizeof(slots)) || slots > 2048u) return false;

  std::vector<EntityState> decoded(slots);
  for (auto& state : decoded) {
    if (!readArchiveState(reader, state)) return false;
  }
  if (reader.remaining != 0) return false;
  states.swap(decoded);
  return true;
}

// The caller holds cache.mutex while loading and copying the cached state.
bool loadCachedStates(ArchivedEntityStateCache& cache,
                      const std::shared_ptr<const ArchivedEntityStates>& diskStates) {
  if (cache.file.lock() == diskStates) return true;
  if (!readArchivedStates(*diskStates, cache.states)) return false;
  cache.file = diskStates;
  return true;
}

// One gap between two retained checkpoints, ordered so that a max-heap yields
// the widest tick gap first. Ties break on the left index, so the retained set is
// a pure function of the input and two runs cannot disagree.
struct HistoryGap {
  std::int32_t width = 0;
  std::size_t left = 0;
  std::size_t right = 0;
};
struct HistoryGapWider {
  bool operator()(const HistoryGap& left, const HistoryGap& right) const {
    if (left.width != right.width) return left.width < right.width;
    return left.left > right.left;
  }
};

void thinHistoryArchive(std::vector<EntityHistoryCheckpoint>& archive, std::size_t maxCount) {
  if (archive.size() <= maxCount || maxCount < 2) return;
  // Keep the two endpoints and spend every remaining slot splitting whichever gap
  // is currently the widest *in ticks*. That is the quantity a caller feels: a
  // query for a tick outside the live window is answered with the newest retained
  // checkpoint at or before it, so the worst answer quality over the whole demo is
  // the largest tick gap between two neighbours that survived.
  //
  // The previous rule divided the *index* range evenly
  // (`index = (last * slot) / (maxCount - 1)`). It only ever runs in the state
  // where maxCount is just above the archive size, because it runs on every flush;
  // there floor() maps the earliest slots onto their own index, so the head of the
  // archive is pinned verbatim while everything after it is decimated again and
  // again. Measured on bagel: 19 checkpoints frozen inside 56148..57829 (1681
  // ticks), then a 54392-tick hole up to 112221, then the recent tail. The hole is
  // not caused by uneven entity activity -- it reproduces on a supply that emits
  // one checkpoint every 128 ticks with no variation at all.
  const std::size_t last = archive.size() - 1;
  std::vector<char> kept(archive.size(), 0);
  kept[0] = 1;
  kept[last] = 1;
  std::size_t used = 2;
  std::priority_queue<HistoryGap, std::vector<HistoryGap>, HistoryGapWider> gaps;
  gaps.push(HistoryGap{archive[last].tick - archive[0].tick, 0, last});
  while (used < maxCount && !gaps.empty()) {
    const HistoryGap gap = gaps.top();
    gaps.pop();
    if (gap.right <= gap.left + 1) continue;  // no candidate left inside it
    // Nearest candidate to the tick midpoint. `archive` is tick-ordered, so this
    // is a binary search rather than a scan.
    const std::int64_t midpoint =
        (static_cast<std::int64_t>(archive[gap.left].tick) + archive[gap.right].tick) / 2;
    const auto lower = std::lower_bound(
        archive.begin() + static_cast<std::ptrdiff_t>(gap.left + 1),
        archive.begin() + static_cast<std::ptrdiff_t>(gap.right), midpoint,
        [](const EntityHistoryCheckpoint& item, std::int64_t value) { return item.tick < value; });
    std::size_t pick = static_cast<std::size_t>(lower - archive.begin());
    if (pick > gap.left + 1) {
      const std::size_t before = pick - 1;
      const std::int64_t distanceBefore = midpoint - archive[before].tick;
      const std::int64_t distanceAt = pick < gap.right
          ? archive[pick].tick - midpoint : std::numeric_limits<std::int64_t>::max();
      if (distanceBefore <= distanceAt) pick = before;
    }
    if (pick <= gap.left) pick = gap.left + 1;
    if (pick >= gap.right) pick = gap.right - 1;
    kept[pick] = 1;
    ++used;
    gaps.push(HistoryGap{archive[pick].tick - archive[gap.left].tick, gap.left, pick});
    gaps.push(HistoryGap{archive[gap.right].tick - archive[pick].tick, pick, gap.right});
  }
  std::vector<EntityHistoryCheckpoint> reduced;
  reduced.reserve(used);
  for (std::size_t index = 0; index < archive.size(); ++index) {
    if (kept[index]) reduced.push_back(std::move(archive[index]));
  }
  archive = std::move(reduced);
}

bool writeDeltasToWriter(ArchiveWriter& writer,
    const std::vector<EntityHistoryPacket>& packets,
    const std::vector<EntityHistoryEvent>& events,
    std::uint32_t frontOrdinal) {
  for (const auto& packet : packets) {
    if (packet.packetOrdinal == frontOrdinal || packet.eventCount == 0) continue;
    for (std::size_t i = packet.firstEvent; i < packet.firstEvent + packet.eventCount; ++i) {
      const auto& event = events[i];
      const std::uint8_t flags = (event.removed ? 1u : 0u) | (event.dormant ? 2u : 0u)
          | (event.fullState ? 4u : 0u);
      if (!writer.write(&packet.tick, sizeof(packet.tick))
          || !writer.write(&event.entityIndex, sizeof(event.entityIndex))
          || !writer.write(&flags, sizeof(flags))) return false;
      if (event.removed || event.dormant) continue;
      if (event.fullState) {
        static const EntityState kEmptyArchiveState{};
        const EntityState* stPtr = event.resolvedState();
        if (!writeArchiveState(writer, stPtr ? *stPtr : kEmptyArchiveState)) return false;
        continue;
      }
      const auto changes = static_cast<std::uint32_t>(event.changes.size());
      if (!writer.write(&event.classId, sizeof(event.classId))
          || !writer.write(&changes, sizeof(changes))) return false;
      for (const auto& change : event.changes) {
        if (!writer.write(&change.propIndex, sizeof(change.propIndex))
            || !writeArchiveProperty(writer, change.value)) return false;
      }
    }
  }
  // An empty stream still needs a file to distinguish it from a failed write.
  const std::int32_t endTick = -1;
  return writer.write(&endTick, sizeof(endTick));
}

std::shared_ptr<const ArchivedEntityStates> writeArchivedDeltas(DemoNetworkSummary& summary,
    ArchivedEntityStateCache* cache = nullptr) {
  const std::uint32_t frontOrdinal = summary.entityHistoryCheckpoints.front().packetOrdinal;
  if (auto arena = ensureArchiveArena(cache)) {
    auto target = std::make_shared<ArchivedEntityStates>();
    target->arena = std::move(arena);
    auto packets = std::move(summary.entityHistoryPackets);
    auto events = std::move(summary.entityHistoryEvents);
    target->arena->enqueueTask(target,
      [packets = std::move(packets), events = std::move(events), frontOrdinal](
          ArchiveWriter& writer, ArchivedSlotBlobCache&) {
        return writeDeltasToWriter(writer, packets, events, frontOrdinal);
      });
    return target;
  }
  ArchiveWriter writer;
  if (!writeDeltasToWriter(writer, summary.entityHistoryPackets, summary.entityHistoryEvents, frontOrdinal)) return {};
  return writeArchiveFile(writer, cache);
}

} // namespace

void ArchiveArenaHolder::startWorkerLocked() {
  if (worker.joinable()) return;
  worker = std::thread([this]() {
    ArchiveWriter scratchWriter;
    ArchivedSlotBlobCache slotBlobCache;
    std::unique_lock<std::mutex> lock(writeMutex);
    for (;;) {
      cvWork.wait(lock, [this]() { return stop || !queue.empty(); });
      if (queue.empty() && stop) break;
      PendingChunk chunk = std::move(queue.front());
      queue.pop_front();
      busy = true;
      lock.unlock();
      bool ok = true;
      const std::uint8_t* ptr = nullptr;
      DWORD writeSize = 0;
      if (chunk.encode) {
        scratchWriter.size = 0;
        ok = chunk.encode(scratchWriter, slotBlobCache);
        if (ok) {
          writeSize = static_cast<DWORD>(scratchWriter.size);
          ptr = scratchWriter.bytes.get();
          chunk.target->size = writeSize;
          chunk.target->offset = writeOffset;
          writeOffset += writeSize;
        }
      } else {
        writeSize = chunk.size;
        ptr = chunk.bytes.get();
        if (chunk.target) {
          chunk.target->size = writeSize;
          chunk.target->offset = writeOffset;
        }
        writeOffset += writeSize;
      }
      if (ok && writeSize > 0) {
        DWORD written = 0;
        ok = WriteFile(file, ptr, writeSize, &written, nullptr) && written == writeSize;
      }
      lock.lock();
      if (!ok) {
        if (!writeFailed) {
          std::fprintf(stderr, "entity-archive: write failed (disk full or I/O error); replay may report gaps\n");
          std::fflush(stderr);
        }
        writeFailed = true;
        g_entityArchiveWriteFailed.store(true, std::memory_order_relaxed);
      }
      busy = false;
      cvSpace.notify_one();
      if (queue.empty()) cvIdle.notify_all();
    }
  });
}

namespace {

bool readArchivedDelta(ArchiveReader& reader, EntityHistoryEvent& event) {
  std::uint8_t flags = 0;
  if (!reader.read(&event.entityIndex, sizeof(event.entityIndex))
      || event.entityIndex >= 2048u || !reader.read(&flags, sizeof(flags))) return false;
  event.removed = (flags & 1u) != 0;
  event.dormant = (flags & 2u) != 0;
  event.fullState = (flags & 4u) != 0;
  if (!event.removed && !event.dormant) {
    if (event.fullState) {
      if (!readArchiveState(reader, event.state.emplace())) return false;
    } else {
      std::uint32_t changes = 0;
      if (!reader.read(&event.classId, sizeof(event.classId))
          || !reader.read(&changes, sizeof(changes))
          || changes > reader.remaining / (sizeof(std::uint32_t) + kArchivePropertyHeaderBytes)) return false;
      event.changes.resize(changes);
      for (auto& change : event.changes) {
        if (!reader.read(&change.propIndex, sizeof(change.propIndex))
            || !readArchiveProperty(reader, change.value)) return false;
      }
    }
  }
  return true;
}

void retainArchivedHistory(DemoNetworkSummary& summary, std::int32_t endTick) {
  if (!summary.entityHistoryLimits.archiveOnDisk || !summary.entityHistoryLimits.retainArchivedDeltas || summary.entityHistoryCheckpoints.empty()) return;
  auto& base = summary.entityHistoryCheckpoints.front();
  if (endTick < base.tick) return;
  if (!summary.archivedEntityStateCache) {
    summary.archivedEntityStateCache = std::make_shared<ArchivedEntityStateCache>();
  }
  const auto deltas = writeArchivedDeltas(summary, summary.archivedEntityStateCache.get());
  if (deltas && !base.diskStates) base.diskStates = writeArchivedStates(base, &summary.lastArchivedSlotBlobs, summary.archivedEntityStateCache.get());
  if (!deltas || !base.diskStates) {
    ++summary.entityArchiveDiskFallbacks;
    return;
  }
  releaseCheckpointStates(base);
  if (!summary.archivedEntityStateCache) {
    summary.archivedEntityStateCache = std::make_shared<ArchivedEntityStateCache>();
  }
  ++summary.entityArchiveDiskWrites;
  summary.archivedEntityHistory.push_back({base, endTick, deltas});
}

std::string_view renderPropertyName(std::string_view name) {
  const auto dot = name.find_last_of('.');
  return dot == std::string_view::npos ? name : name.substr(dot + 1);
}

void captureRenderTrackRows(DemoNetworkSummary& summary, std::int32_t tick,
    bool reset, const std::vector<EntityHistoryEvent>& events) {
  if (!summary.captureRenderTrack || tick < 0 || summary.renderTrackLimitTick >= 0
      || !summary.renderTrackOrdered) return;
  if (tick < summary.renderTrackLastTick) {
    summary.renderTrackOrdered = false;
    return;
  }
  summary.renderTrackLastTick = tick;
  if (summary.renderTrackHasSlot.size() < 2048u) {
    summary.renderTrackHasSlot.assign(2048u, 0u);
    summary.renderTrackPtrs.assign(2048u, nullptr);
    summary.renderTrackAmbiguousSlot.assign(2048u, 0u);
  }
  constexpr std::size_t maxRows = (32u * 1024u * 1024u) / sizeof(RenderTrackSample);
  const auto append = [&](std::uint16_t slot, const RenderTrackSample& sample) {
    if (summary.renderTrackLimitTick >= 0) return;
    const bool has = slot < summary.renderTrackHasSlot.size() && summary.renderTrackHasSlot[slot] != 0u;
    if (sample.classId < 0 && !has) return;
    std::vector<RenderTrackSample>* rowsPtr = slot < summary.renderTrackPtrs.size()
        ? summary.renderTrackPtrs[slot] : nullptr;
    if (!rowsPtr) {
      rowsPtr = &summary.renderTrack[slot];
      if (slot < summary.renderTrackPtrs.size()) summary.renderTrackPtrs[slot] = rowsPtr;
    }
    auto& rows = *rowsPtr;
    if (slot < summary.renderTrackHasSlot.size()) summary.renderTrackHasSlot[slot] = 1u;
    if (!rows.empty()) {
      auto& previous = rows.back();
      if (previous.tick == tick) {
        previous = sample;
        return;
      }
      if (previous.classId == sample.classId && previous.modelIndex == sample.modelIndex
          && previous.sequence == sample.sequence && previous.effects == sample.effects
          && previous.hasCycle == sample.hasCycle && previous.hasPlaybackRate == sample.hasPlaybackRate
          && std::memcmp(&previous.cycle, &sample.cycle, sizeof(float)) == 0
          && std::memcmp(&previous.playbackRate, &sample.playbackRate, sizeof(float)) == 0) return;
    }
    if (summary.renderTrackRows == maxRows) {
      summary.renderTrackLimitTick = tick;
      return;
    }
    rows.push_back(sample);
    ++summary.renderTrackRows;
  };
  const auto captureSlot = [&](std::uint16_t slot) {
    RenderTrackSample sample{tick};
    if (slot < summary.entityStates.size()) {
      const auto& state = summary.entityStates[slot];
      const EntityPropertyValue* model = nullptr;
      const EntityPropertyValue* sequence = nullptr;
      const EntityPropertyValue* cycle = nullptr;
      const EntityPropertyValue* rate = nullptr;
      const EntityPropertyValue* effects = nullptr;
      bool ambiguous = false;
      const auto* table = state.classId >= 0
          ? tableForClass(summary, static_cast<std::uint32_t>(state.classId)) : nullptr;
      const auto* slotCache = readySlotCache(summary, slot, table, state);
      if (slotCache) {
        if (table->renderAmbiguous) {
          ambiguous = true;
        } else {
          const auto getPtr = [&](std::int16_t idx) -> const EntityPropertyValue* {
            return idx >= 0 && static_cast<std::size_t>(idx) < slotCache->props.size()
                ? slotCache->props[static_cast<std::size_t>(idx)] : nullptr;
          };
          model = getPtr(table->renderModelProp);
          sequence = getPtr(table->renderSeqProp);
          cycle = getPtr(table->renderCycleProp);
          rate = getPtr(table->renderRateProp);
          effects = getPtr(table->renderEffectsProp);
        }
      } else {
        for (const auto& property : state.properties) {
          const auto name = renderPropertyName(property.first);
          auto** field = name == "m_nModelIndex" ? &model
            : name == "m_nSequence" ? &sequence : name == "m_flCycle" ? &cycle
            : name == "m_flPlaybackRate" ? &rate : name == "m_fEffects" ? &effects : nullptr;
          if (!field) continue;
          if (*field) { ambiguous = true; break; }
          *field = &property.second;
        }
      }
      if (ambiguous && slot < summary.renderTrackAmbiguousSlot.size()) {
        summary.renderTrackAmbiguousSlot[slot] = 1u;
      }
      if (!ambiguous && state.classId >= 0 && model && model->type == SendPropType::Int
          && model->intValue > 0 && model->intValue <= 0xffff
          && (!sequence || (sequence->type == SendPropType::Int
                    && sequence->intValue >= INT32_MIN && sequence->intValue <= INT32_MAX))
          && (!cycle || cycle->type == SendPropType::Float)
          && (!rate || rate->type == SendPropType::Float)
          && (!effects || (effects->type == SendPropType::Int
                    && effects->intValue >= 0 && effects->intValue <= UINT32_MAX))) {
        sample.classId = state.classId;
        sample.modelIndex = static_cast<std::int32_t>(model->intValue);
        if (sequence) sample.sequence = static_cast<std::int32_t>(sequence->intValue);
        if (cycle) { sample.hasCycle = true; sample.cycle = cycle->x; }
        if (rate) { sample.hasPlaybackRate = true; sample.playbackRate = rate->x; }
        if (effects) sample.effects = static_cast<std::uint32_t>(effects->intValue);
      }
    }
    append(slot, sample);
  };

  if (reset) {
    for (const auto& entry : summary.renderTrack) {
      if (entry.first >= summary.entityStates.size()) append(entry.first, RenderTrackSample{tick});
    }
    for (std::uint16_t slot = 0; slot < summary.entityStates.size() && slot < 2048; ++slot) {
      captureSlot(slot);
    }
    return;
  }
  std::array<bool, 2048> sampled{};
  for (const auto& event : events) {
    const auto slot = event.entityIndex;
    if (slot >= sampled.size() || sampled[slot]) continue;
    if (event.dormant || event.removed) {
      summary.renderTrackAmbiguousSlot[slot] = 0u;
      append(slot, RenderTrackSample{tick});
      continue;
    }
    if (!event.fullState) {
      if (summary.renderTrackAmbiguousSlot[slot] && !summary.renderTrackHasSlot[slot]) continue;
      if (event.propWatchMask == 0u && event.classId >= 0) {
        const auto* table = tableForClass(summary, static_cast<std::uint32_t>(event.classId));
        if (table && table->watchMaskReady) continue;
        if (table && summary.renderTrackHasSlot[slot] &&
            std::none_of(event.changes.begin(), event.changes.end(), [&](const EntityPropChange& change) {
              if (change.propIndex >= table->flattenedProps.size()) return true;
              const auto name = renderPropertyName(table->flattenedProps[change.propIndex].name);
              return name == "m_nModelIndex" || name == "m_nSequence" || name == "m_flCycle"
                || name == "m_flPlaybackRate" || name == "m_fEffects";
            })) continue;
      } else if ((event.propWatchMask & kPropWatchRenderTrack) == 0u) {
        continue;
      }
    } else {
      summary.renderTrackAmbiguousSlot[slot] = 0u;
    }
    sampled[slot] = true;
    captureSlot(slot);
  }
}

void appendEntityHistory(DemoNetworkSummary& summary, std::int32_t tick, bool isDelta,
                         std::int32_t deltaFrom, std::vector<EntityHistoryEvent>&& events) {
  // T-28: every packet that reaches the decoder moves the stream's high-water mark,
  // including the ones this function is about to refuse (a delta during a gap is
  // still a tick the demo contains). The query path needs it to tell "past the end
  // of the recording" from "inside it but between retained snapshots".
  if (tick > summary.entityHistoryLastTick) summary.entityHistoryLastTick = tick;
  // Capture living CTFPlayer m_iHealth drops across every decoded packet BEFORE any
  // maxEvents flush/eviction so SourceTV damage numbers cover the entire match.
  if (!events.empty()) {
    if (summary.playerHealthClassId == -2 && !summary.serverClassSchemas.empty()) {
      summary.playerHealthClassId = -1;
      for (const auto& schema : summary.serverClassSchemas) {
        if (schema.name == "CTFPlayer") {
          summary.playerHealthClassId = static_cast<std::int32_t>(schema.id);
          break;
        }
      }
      if (summary.playerHealthClassId >= 0
          && static_cast<std::size_t>(summary.playerHealthClassId) < summary.sendTableIndexByClass.size()) {
        const std::size_t stIdx = summary.sendTableIndexByClass[static_cast<std::size_t>(summary.playerHealthClassId)];
        if (stIdx < summary.sendTableSchemas.size()) {
          const auto& fp = summary.sendTableSchemas[stIdx].flattenedProps;
          for (std::size_t pi = 0; pi < fp.size(); ++pi) {
            if (fp[pi].name == "m_iHealth") summary.playerHealthHpPropIdx = static_cast<std::int32_t>(pi);
            else if (fp[pi].name == "m_lifeState") summary.playerHealthLsPropIdx = static_cast<std::int32_t>(pi);
          }
        }
      }
    }
    if (summary.playerHealthClassId >= 0) {
      auto readDropInt = [](const EntityPropertyValue& v, std::int32_t& out) -> bool {
        if (v.type == SendPropType::Int) { out = static_cast<std::int32_t>(v.intValue); return true; }
        if (v.type == SendPropType::Float) { out = static_cast<std::int32_t>(v.x); return true; }
        return false;
      };
      for (const auto& ev : events) {
        if (ev.entityIndex == 0u || ev.entityIndex >= summary.playerHealthTracks.size()) continue;
        if (ev.removed || ev.dormant) { summary.playerHealthTracks[ev.entityIndex] = {}; continue; }
        const auto* fullSt = ev.fullState ? ev.resolvedState() : nullptr;
        const std::int32_t evClass = ev.fullState
          ? (fullSt && fullSt->classId >= 0 ? fullSt->classId : ev.classId)
          : ev.classId;
        if (evClass != summary.playerHealthClassId) continue;
        std::int32_t hp = 0; bool hasHp = false;
        std::int32_t ls = 0; bool hasLs = false;
        if (ev.fullState) {
          if (fullSt) {
            const auto& props = fullSt->properties;
            auto itHp = props.find("m_iHealth");
            if (itHp != props.end()) hasHp = readDropInt(itHp->second, hp);
            auto itLs = props.find("m_lifeState");
            if (itLs != props.end()) hasLs = readDropInt(itLs->second, ls);
          }
        } else {
          for (const auto& ch : ev.changes) {
            const std::int32_t pidx = static_cast<std::int32_t>(ch.propIndex);
            if (summary.playerHealthHpPropIdx >= 0 && pidx == summary.playerHealthHpPropIdx) hasHp = readDropInt(ch.value, hp);
            else if (summary.playerHealthLsPropIdx >= 0 && pidx == summary.playerHealthLsPropIdx) hasLs = readDropInt(ch.value, ls);
          }
        }
        if (!hasHp && !hasLs) continue;
        auto& tr = summary.playerHealthTracks[ev.entityIndex];
        const std::int32_t prevHp = tr.health;
        const std::int32_t prevLs = tr.lifeState;
        const std::int32_t curLs = hasLs ? ls : prevLs;
        if (hasLs) tr.lifeState = ls;
        else if (hasHp && hp > 0 && prevHp <= 0) tr.lifeState = 0;
        if (hasHp) tr.health = hp;
        if (!hasHp || prevHp <= 0 || prevLs > 0) continue;
        const std::int32_t clampedNew = hp < 0 ? 0 : hp;
        const std::int32_t drop = prevHp - clampedNew;
        if (drop > 0 && drop <= 450) {
          if (!(drop <= 2 && curLs <= 0 && clampedNew > 0)) {
            if (summary.playerHealthDrops.size() < 262144u) {
              summary.playerHealthDrops.push_back({ev.tick, ev.entityIndex, drop});
            }
          }
        } else if (drop < 0 && curLs <= 0) {
          const std::int32_t gain = -drop;
          // Sudden single-tick HP jumps (>= 4 HP) skip 1-3 HP medigun beam ticks while
          // capturing medkit pickups and Crusader's Crossbow teammate hits.
          if (gain >= 4 && gain <= 450 && summary.playerHealthGains.size() < 262144u) {
            summary.playerHealthGains.push_back({ev.tick, ev.entityIndex, gain});
          }
        }
      }
    }
  }
  const std::size_t maxEvents = std::max<std::size_t>(1, summary.entityHistoryLimits.maxEvents);
  const std::size_t maxCheckpoints = std::max<std::size_t>(1, summary.entityHistoryLimits.maxCheckpoints);
  const std::size_t stride = std::max<std::size_t>(1, summary.entityHistoryLimits.checkpointStride);
  const std::size_t archiveMax = std::max<std::size_t>(2, summary.entityHistoryLimits.archiveMax);
  bool recoveredFromGap = false;
  if (summary.entityHistoryHasGap) {
    // PARSE-2: source keeps summary.entityStates live across incomplete packets,
    // so the next complete packet (even when delta-encoded) re-establishes a
    // live history checkpoint instead of dropping all subsequent packets.
    summary.entityHistoryHasGap = false;
    recoveredFromGap = true;
  }
  std::uint32_t packetOrdinal = static_cast<std::uint32_t>(summary.entityHistoryPackets.size());
  if (summary.entityHistoryEvents.size() + events.size() > maxEvents ||
      (packetOrdinal > 0 && packetOrdinal % stride == 0 &&
       summary.entityHistoryCheckpoints.size() >= maxCheckpoints)) {
    // The live entity table already contains the state after this packet. Keep
    // the checkpoints we are about to drop so a tick anywhere in the demo can
    // resolve to the newest retained snapshot. The open window still replays
    // its own events exactly. Ticks between archived snapshots are Checkpoint,
    // not a second full event log.
    ++summary.entityHistoryDroppedPackets;
    ++summary.entityHistoryFlushes;
    retainArchivedHistory(summary, tick - 1);
    summary.entityHistoryArchive.insert(summary.entityHistoryArchive.end(),
        std::make_move_iterator(summary.entityHistoryCheckpoints.begin()),
        std::make_move_iterator(summary.entityHistoryCheckpoints.end()));
    thinHistoryArchive(summary.entityHistoryArchive, archiveMax);
    if (summary.entityHistoryLimits.archiveOnDisk) {
      if (!summary.archivedEntityStateCache) {
        summary.archivedEntityStateCache = std::make_shared<ArchivedEntityStateCache>();
      }
      for (auto& checkpoint : summary.entityHistoryArchive) {
        if (checkpoint.diskStates || (checkpoint.states.empty() && checkpoint.sharedStates.empty())) continue;
        const auto t0 = g_entProf.enabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        checkpoint.diskStates = writeArchivedStates(checkpoint, &summary.lastArchivedSlotBlobs, summary.archivedEntityStateCache.get());
        if (g_entProf.enabled) {
          g_entProf.archiveDiskMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        }
        if (checkpoint.diskStates) {
          releaseCheckpointStates(checkpoint);
          ++summary.entityArchiveDiskWrites;
        } else {
          ++summary.entityArchiveDiskFallbacks;
        }
      }
    }
    for (auto& ev : summary.entityHistoryEvents) {
      if (ev.changes.capacity() > 0 && ev.changes.capacity() <= 64u
          && summary.entityPropChangePool.size() < 16384u) {
        ev.changes.clear();
        summary.entityPropChangePool.push_back(std::move(ev.changes));
      }
    }
    summary.entityHistoryEvents.clear();
    summary.entityHistoryPackets.clear();
    summary.entityHistoryCheckpoints.clear();
    packetOrdinal = 0;
    // The checkpoint for this packet is pushed by the rule below, which fires on
    // packetOrdinal == 0. Pushing one here as well put two checkpoints on the same
    // tick (bagel: every duplicate pair in the archive tick list, e.g. 56489
    // 56489 and 124508 124508), spending half the archive budget on a copy of a
    // tick that was already represented.
  }
  const std::size_t firstEvent = summary.entityHistoryEvents.size();
  for (auto& event : events) event.packetOrdinal = packetOrdinal;
  if (isDelta && !recoveredFromGap) {
    const auto base = std::lower_bound(
        summary.entityHistoryPackets.begin(), summary.entityHistoryPackets.end(),
        deltaFrom,
        [](const EntityHistoryPacket& packet, std::int32_t tick) {
          return packet.tick < tick;
        });
    if (base == summary.entityHistoryPackets.end() || base->tick != deltaFrom) {
      ++summary.entityHistoryDeltaBaseMisses;
    }
  }
  captureRenderTrackRows(summary, tick, !isDelta, events);
  summary.entityHistoryEvents.insert(summary.entityHistoryEvents.end(),
                                     std::make_move_iterator(events.begin()),
                                     std::make_move_iterator(events.end()));
  summary.entityHistoryPackets.push_back({tick, deltaFrom, packetOrdinal, firstEvent,
                                           events.size(), isDelta});
  if (summary.entityHistoryCheckpoints.empty() ||
      packetOrdinal % stride == 0) {
    const auto t0 = g_entProf.enabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    EntityHistoryCheckpoint checkpoint{tick, packetOrdinal, summary.entityClassByIndex,
        {}, summary.entityDormant, {}, {}};
    if (true) { // Safe universal COW sharedStates (only dirty slots copied, 100% slotBlobCache + cache compat)
      const std::size_t slotCount = std::min<std::size_t>(summary.entityStates.size(), 2048u);
      if (summary.entityCowDirty.size() < 2048u) {
        summary.entityCowStates.resize(2048u);
        summary.entityCowDirty.assign(2048u, 1u);
      }
      for (std::size_t slot = 0; slot < slotCount; ++slot) {
        if (!summary.entityCowDirty[slot]) continue;
        summary.entityCowDirty[slot] = 0u;
        const auto& state = summary.entityStates[slot];
        if (state.classId >= 0 || !state.properties.empty()) {
          summary.entityCowStates[slot] = std::make_shared<const EntityState>(state);
        } else {
          summary.entityCowStates[slot].reset();
        }
      }
      checkpoint.sharedStates = summary.entityCowStates;
      checkpoint.sharedStates.resize(slotCount);
    } else {
      checkpoint.states = summary.entityStates;
    }
    summary.entityHistoryCheckpoints.push_back(std::move(checkpoint));
    if (g_entProf.enabled) {
      g_entProf.checkpointPushMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    }
  }
}
std::uint32_t readProjectileInt(const EntityState& state, const char* name) {
  const auto* value = findPropertyCandidate(state, name);
  return value && value->type == SendPropType::Int && value->intValue >= 0
      && value->intValue <= UINT32_MAX ? static_cast<std::uint32_t>(value->intValue) : 0u;
}

void appendProjectileModel(DemoNetworkSummary& summary, std::uint16_t slot,
    ProjectileModelSample sample) {
  if (summary.projectileModelLimitTick >= 0) return;
  const auto found = summary.projectileModels.find(slot);
  if (found == summary.projectileModels.end() && sample.modelIndex == 0) return;
  auto& rows = summary.projectileModels[slot];
  if (!rows.empty()) {
    const auto& last = rows.back();
    if (sample.tick < last.tick) return;
    if (last.modelIndex > 0 && sample.modelIndex > 0 && last.classId == sample.classId) {
      sample.spawnTick = last.spawnTick;
    }
    if (sample.modelIndex == last.modelIndex && sample.skin == last.skin
        && sample.body == last.body && sample.classId == last.classId
        && sample.spawnTick == last.spawnTick && sample.hideSeconds == last.hideSeconds
        && sample.matrix == last.matrix) return;
    if (sample.tick == last.tick) {
      rows.back() = sample;
      return;
    }
  }
  constexpr std::size_t maxRows = 131072;
  if (summary.projectileModelRows >= maxRows) {
    summary.projectileModelLimitTick = sample.tick;
    return;
  }
  rows.push_back(sample);
  ++summary.projectileModelRows;
}

float projectileClientHideSeconds(const std::string& className) {
  if (className == "CTFProjectile_Rocket"
      || className == "CTFProjectile_SentryRocket"
      || className == "CTFProjectile_EnergyBall") {
    return 0.2f;
  }
  return 0.1f;
}

void captureProjectileModels(DemoNetworkSummary& summary, std::int32_t tick,
    const std::vector<EntityHistoryEvent>& events, bool reset) {
  if (!summary.captureProjectileModels || tick < 0 || summary.projectileModelLimitTick >= 0) return;
  if (summary.projectileModelsHasSlot.size() < 2048u) {
    summary.projectileModelsHasSlot.assign(2048u, 0u);
  }
  if (reset) {
    for (auto& entry : summary.projectileModels) {
      appendProjectileModel(summary, entry.first, ProjectileModelSample{tick});
    }
  }
  ensureEntityClassMasks(summary);
  for (const auto& event : events) {
    const auto slot = event.entityIndex;
    if (slot >= 2048u) continue;
    const bool tracked = summary.projectileModelsHasSlot[slot] != 0u;
    if (!event.removed && !event.dormant && slot < summary.entityStates.size()) {
      const auto classIndex = static_cast<std::size_t>(summary.entityStates[slot].classId);
      const bool isProj = classIndex < summary.projectileTrackClassMask.size()
          && summary.projectileTrackClassMask[classIndex] != 0u;
      if (!isProj && !tracked) continue;
      if (isProj && !reset && !event.fullState && tracked
          && (event.propWatchMask & (kPropWatchRenderTrack | kPropWatchTransform)) == 0u) {
        continue;
      }
    } else if (!tracked) {
      continue;
    }
    ProjectileModelSample sample{tick};
    if (!event.removed && !event.dormant && slot < summary.entityStates.size()) {
      const auto& state = summary.entityStates[slot];
      const auto classIndex = static_cast<std::size_t>(state.classId);
      if (classIndex < summary.projectileTrackClassMask.size()
          && summary.projectileTrackClassMask[classIndex]
          && (readProjectileInt(state, "m_fEffects") & 0x20u) == 0) {
        const auto modelIndex = readProjectileInt(state, "m_nModelIndex");
        std::string reason;
        if (modelIndex > 0 && modelIndex <= UINT16_MAX
            && resolveEntityWorldMatrix(summary.entityStates, slot, sample.matrix, reason)) {
          const auto& projClassName = summary.serverClassSchemas[classIndex].name;
          if (projClassName == "CTFProjectile_SentryRocket"
              || projClassName == "CTFProjectile_Rocket") {
            const auto* velProp = findPropertyCandidate(state, "m_vInitialVelocity");
            if (!velProp || velProp->type != SendPropType::Vector) {
              velProp = findPropertyCandidate(state, "m_vecVelocity");
            }
            if (velProp && velProp->type == SendPropType::Vector
                && std::isfinite(velProp->x) && std::isfinite(velProp->y) && std::isfinite(velProp->z)) {
              const float speed = std::sqrt(velProp->x * velProp->x + velProp->y * velProp->y + velProp->z * velProp->z);
              if (speed >= 8.0f) {
                constexpr float kRadToDeg = 57.295779513f;
                const float yaw = std::atan2(velProp->y, velProp->x) * kRadToDeg;
                const float pitch = std::atan2(-velProp->z, std::hypot(velProp->x, velProp->y)) * kRadToDeg;
                const float originZero[3] = {0.0f, 0.0f, 0.0f};
                const float velAngles[3] = {pitch, yaw, 0.0f};
                EntityModelWorldMap unitWorld{};
                unitWorld.horizontalScale = 1.0f;
                unitWorld.zScale = 1.0f;
                EntityModelInstanceRows velRows{};
                if (buildEntityModelInstanceRows(originZero, velAngles, true, unitWorld, velRows, true)) {
                  for (int r = 0; r < 3; ++r) {
                    sample.matrix[r * 4 + 0] = velRows.positionRows[r * 4 + 0];
                    sample.matrix[r * 4 + 1] = velRows.positionRows[r * 4 + 1];
                    sample.matrix[r * 4 + 2] = velRows.positionRows[r * 4 + 2];
                  }
                }
              }
            }
          }
          sample.spawnTick = tick;
          sample.classId = state.classId;
          sample.modelIndex = static_cast<std::uint16_t>(modelIndex);
          sample.skin = readProjectileInt(state, "m_nSkin");
          sample.body = readProjectileInt(state, "m_nBody");
          sample.hideSeconds = projectileClientHideSeconds(
            summary.serverClassSchemas[classIndex].name);
          summary.projectileModelIndices.insert(sample.modelIndex);
        }
      }
    }
    if (sample.modelIndex == 0) sample.matrix = {};
    summary.projectileModelsHasSlot[slot] = 1u;
    appendProjectileModel(summary, slot, sample);
  }
}

void captureViewModelSequenceChanges(DemoNetworkSummary& summary, std::int32_t tick,
    const std::vector<EntityHistoryEvent>& events, bool reset) {
  if (!summary.captureViewModelSequences || tick < 0 || summary.viewModelSequenceLimitTick >= 0) return;
  if (summary.viewModelSeqHasSlot.size() < 2048u) {
    summary.viewModelSeqHasSlot.assign(2048u, 0u);
  }
  ensureEntityClassMasks(summary);
  const auto append = [&](std::uint16_t slot, const ViewModelSequenceSample& sample) {
    if (slot < summary.viewModelSeqHasSlot.size()) summary.viewModelSeqHasSlot[slot] = 1u;
    auto& rows = summary.viewModelSequences[slot];
    if (!rows.empty()) {
      const auto& previous = rows.back();
      if (tick < previous.tick) return;
      if (tick == previous.tick) { rows.back() = sample; return; }
      if (sample.owner == previous.owner && sample.weapon == previous.weapon
          && sample.model == previous.model && sample.sequence == previous.sequence
          && sample.weaponModel == previous.weaponModel && sample.weaponClass == previous.weaponClass
          && sample.viewModelIndex == previous.viewModelIndex && sample.hidden == previous.hidden
          && sample.startTick == previous.startTick && sample.hasCycle == previous.hasCycle
          && sample.cycle == previous.cycle && sample.hasPlaybackRate == previous.hasPlaybackRate
          && sample.playbackRate == previous.playbackRate) return;
    }
    constexpr std::size_t maxRows = 524288;
    if (summary.viewModelSequenceRows >= maxRows) {
      summary.viewModelSequenceLimitTick = tick;
      return;
    }
    rows.push_back(sample);
    ++summary.viewModelSequenceRows;
  };
  if (reset) {
    for (const auto& entry : summary.viewModelSequences) {
      append(entry.first, ViewModelSequenceSample{tick});
    }
  }
  bool anyWeaponWorldModelChanged = false;
  for (const auto& event : events) {
    if (event.removed || event.dormant || event.fullState
        || (event.propWatchMask & kPropWatchWeaponWorldModel) != 0u) {
      anyWeaponWorldModelChanged = true;
      break;
    }
  }
  for (const auto& event : events) {
    if (summary.viewModelSequenceLimitTick >= 0) break;
    const auto slot = event.entityIndex;
    const bool tracked = slot < summary.viewModelSeqHasSlot.size() && summary.viewModelSeqHasSlot[slot] != 0u;
    if (!event.removed && !event.dormant && slot < summary.entityStates.size()) {
      const auto classIndex = static_cast<std::size_t>(summary.entityStates[slot].classId);
      const bool isViewModel = classIndex < summary.viewModelClassMask.size()
          && summary.viewModelClassMask[classIndex] != 0u;
      if (!isViewModel && !tracked) continue;
      if (isViewModel && !reset && !event.fullState && tracked
          && (event.propWatchMask & kPropWatchViewModelSeq) == 0u && !anyWeaponWorldModelChanged) {
        continue;
      }
    } else if (!tracked) {
      continue;
    }
    ViewModelSequenceSample sample{tick};
    if (!event.removed && !event.dormant && slot < summary.entityStates.size()) {
      const auto& state = summary.entityStates[slot];
      const auto classIndex = static_cast<std::size_t>(state.classId);
      if (classIndex < summary.viewModelClassMask.size()
          && summary.viewModelClassMask[classIndex]) {
        const auto* table = tableForClass(summary, static_cast<std::uint32_t>(state.classId));
        const auto* slotCache = readySlotCache(summary, slot, table, state);
        const bool useFastVm = slotCache != nullptr;
        const auto readCachedVm = [&](std::size_t targetSlot, const SendTableSchema* targetTable,
            const char* name) -> const EntityPropertyValue* {
          const auto* targetCache = readySlotCache(
              summary, targetSlot, targetTable, summary.entityStates[targetSlot]);
          if (!targetCache) {
            return findPropertyCandidate(summary.entityStates[targetSlot], name);
          }
          const EntityPropertyValue* best = nullptr;
          const std::string* bestName = nullptr;
          for (const std::int16_t idx : targetTable->vmPropIndices) {
            const auto uidx = static_cast<std::size_t>(idx);
            if (uidx >= targetTable->flattenedProps.size() || uidx >= targetCache->props.size()) continue;
            const auto* val = targetCache->props[uidx];
            if (!val) continue;
            const auto& prop = targetTable->flattenedProps[uidx];
            if (prop.name != name) continue;
            const auto& full = prop.fullName.empty() ? prop.name : prop.fullName;
            if (!best || val->lastWriteTick > best->lastWriteTick
                || (val->lastWriteTick == best->lastWriteTick && full < *bestName)) {
              best = val;
              bestName = &full;
            }
          }
          return best;
        };
        const auto read = [&](const char* name) {
          return useFastVm ? readCachedVm(slot, table, name)
                           : findPropertyCandidate(state, name);
        };
        const auto readU32 = [&](const char* name) -> std::uint32_t {
          const auto* v = read(name);
          return v && v->type == SendPropType::Int && v->intValue >= 0
              && v->intValue <= UINT32_MAX ? static_cast<std::uint32_t>(v->intValue) : 0u;
        };
        const auto* sequence = read("m_nSequence");
        if (sequence && sequence->type == SendPropType::Int) {
          sample.sequence = static_cast<std::int32_t>(sequence->intValue);
          const auto* parity = read("m_nAnimationParity");
          const auto* newParity = read("m_nNewSequenceParity");
          const auto* weaponProp = read("m_hWeapon");
          const auto* modelProp = read("m_nModelIndex");
          sample.startTick = std::max({
            sequence->lastWriteTick,
            parity ? parity->lastWriteTick : -1,
            newParity ? newParity->lastWriteTick : -1,
            weaponProp ? weaponProp->lastWriteTick : -1,
            modelProp ? modelProp->lastWriteTick : -1
          });
          sample.owner = readU32("m_hOwner");
          sample.weapon = weaponProp && weaponProp->type == SendPropType::Int
              && weaponProp->intValue >= 0 && weaponProp->intValue <= UINT32_MAX
              ? static_cast<std::uint32_t>(weaponProp->intValue) : 0u;
          sample.model = modelProp && modelProp->type == SendPropType::Int
              && modelProp->intValue >= 0 && modelProp->intValue <= UINT32_MAX
              ? static_cast<std::uint32_t>(modelProp->intValue) : 0u;
          sample.viewModelIndex = static_cast<std::uint8_t>(readU32("m_nViewModelIndex"));
          constexpr std::uint32_t kNoDraw = 0x20u;  // EF_NODRAW
          sample.hidden = (readU32("m_fEffects") & kNoDraw) != 0;
          const auto weaponSlot = static_cast<std::size_t>(sample.weapon & 0x7ffu);
          if (sample.weapon != 0 && weaponSlot != 0x7ffu && weaponSlot < summary.entityStates.size()) {
            const auto& weaponState = summary.entityStates[weaponSlot];
            sample.weaponClass = weaponState.classId;
            if (sample.weaponClass >= 0) {
              const auto* wTable = tableForClass(summary, static_cast<std::uint32_t>(sample.weaponClass));
              const auto* wVal = readCachedVm(weaponSlot, wTable, "m_iWorldModelIndex");
              sample.weaponModel = wVal && wVal->type == SendPropType::Int
                  && wVal->intValue >= 0 && wVal->intValue <= UINT32_MAX
                  ? static_cast<std::uint32_t>(wVal->intValue) : 0u;
            }
          }
          const auto* rate = read("m_flPlaybackRate");
          if (rate && rate->type == SendPropType::Float) {
            sample.hasPlaybackRate = true;
            sample.playbackRate = rate->x;
          }
          const auto* cycle = read("m_flCycle");
          if (cycle && cycle->type == SendPropType::Float) {
            sample.hasCycle = true;
            sample.cycle = cycle->x;
          }
        }
      }
    }
    if (tracked || sample.sequence >= 0) append(slot, sample);
  }
}

void capturePlayerStance(DemoNetworkSummary& summary, std::int32_t tick,
    const std::vector<EntityHistoryEvent>& events, bool reset) {
  if (!summary.capturePlayerStance || tick < 0 || summary.playerStanceLimitTick >= 0) return;
  const auto append = [&](std::vector<PlayerStanceSample>& rows, PlayerStanceSample sample) {
    if (!rows.empty()) {
      const auto& last = rows.back();
      if (tick < last.tick) return;
      if (tick == last.tick) {
        rows.back() = sample;
        return;
      }
      if (last.lifetime == sample.lifetime && last.known == sample.known
          && last.crouched == sample.crouched && last.eyeOffsetZ == sample.eyeOffsetZ) return;
    }
    constexpr std::size_t maxRows = 131072;
    if (summary.playerStanceRows >= maxRows) {
      summary.playerStanceLimitTick = tick;
      return;
    }
    rows.push_back(sample);
    ++summary.playerStanceRows;
  };
  if (reset) {
    for (auto& entry : summary.playerStance) append(entry.second, {tick});
  }
  ensureEntityClassMasks(summary);
  for (const auto& event : events) {
    if (summary.playerStanceLimitTick >= 0) return;
    const auto slot = event.entityIndex;
    if (slot >= summary.entityStates.size()) continue;
    const auto& state = summary.entityStates[slot];
    const auto classIndex = static_cast<std::size_t>(state.classId);
    const bool player = classIndex < summary.playerClassMask.size()
      && summary.playerClassMask[classIndex] != 0u;
    auto found = summary.playerStance.find(slot);
    if (event.removed || event.dormant || !player) {
      if (found != summary.playerStance.end()) append(found->second, {tick});
      continue;
    }
    if (!event.fullState && !reset) {
      if (event.propWatchMask == 0u) {
        const auto* table = tableForClass(summary, static_cast<std::uint32_t>(state.classId));
        if (table && table->watchMaskReady) continue;
        if (found != summary.playerStance.end() && table && std::none_of(event.changes.begin(), event.changes.end(),
            [&](const EntityPropChange& change) {
              if (change.propIndex >= table->flattenedProps.size()) return true;
              const auto& name = table->flattenedProps[change.propIndex].name;
              return name == "m_fFlags" || name == "m_bDucked" || name == "m_bDucking"
                  || name == "m_flDucktime" || name == "m_vecViewOffset[2]";
            })) continue;
      } else if ((event.propWatchMask & kPropWatchPlayerStance) == 0u) {
        continue;
      }
    }
    auto& rows = summary.playerStance[slot];
    const EntityPropertyValue* eyeOffset = nullptr;
    EntityPackedFields fields;
    const auto* table = tableForClass(summary, static_cast<std::uint32_t>(state.classId));
    const auto* slotCache = readySlotCache(summary, slot, table, state);
    if (slotCache) {
      const EntityPropertyValue* bestEye = nullptr;
      const std::string* bestEyeName = nullptr;
      for (const std::int16_t idx : table->stancePropIndices) {
        const auto uidx = static_cast<std::size_t>(idx);
        if (uidx >= table->flattenedProps.size() || uidx >= slotCache->props.size()) continue;
        const auto* val = slotCache->props[uidx];
        if (!val) continue;
        const auto& prop = table->flattenedProps[uidx];
        const auto asI32 = val->type == SendPropType::Float
            ? static_cast<std::int32_t>(val->x) : static_cast<std::int32_t>(val->intValue);
        if (prop.name == "m_fFlags") {
          fields.hasFlags = true;
          fields.flags = asI32;
        } else if (prop.name == "m_bDucked") {
          fields.hasDucked = true;
          fields.ducked = asI32 != 0;
        } else if (prop.name == "m_bDucking") {
          fields.hasDucking = true;
          fields.ducking = asI32 != 0;
        } else if (prop.name == "m_flDucktime") {
          fields.hasDucktime = true;
          fields.ducktime = val->type == SendPropType::Float ? val->x : static_cast<float>(val->intValue);
        } else if (prop.name == "m_vecViewOffset[2]") {
          const auto& full = prop.fullName.empty() ? prop.name : prop.fullName;
          if (!bestEye || val->lastWriteTick > bestEye->lastWriteTick
              || (val->lastWriteTick == bestEye->lastWriteTick && full < *bestEyeName)) {
            bestEye = val;
            bestEyeName = &full;
          }
        }
      }
      eyeOffset = bestEye;
    } else {
      fields = EntityFieldCache::pack(state, &eyeOffset);
    }
    const bool known = fields.hasFlags || fields.hasDucked || fields.hasDucking || fields.hasDucktime;
    const bool crouched = (fields.hasFlags && (fields.flags & 0x2) != 0)
      || (fields.hasDucked && fields.ducked) || (fields.hasDucking && fields.ducking)
      || (fields.hasDucktime && fields.ducktime > 0.0f);
    const std::int32_t lifetime = rows.empty() || rows.back().lifetime < 0
      || event.fullState || reset ? tick : rows.back().lifetime;
    float height = 0.0f;
    std::int32_t heightTick = -1;
    if (eyeOffset) {
      const float z = eyeOffset->type == SendPropType::Int
        ? static_cast<float>(eyeOffset->intValue) : eyeOffset->x;
      if (std::isfinite(z) && z > 0.0f && z <= 300.0f) {
        height = z;
        heightTick = eyeOffset->lastWriteTick;
      }
    }
    append(rows, {tick, lifetime, known, crouched, height, heightTick});
  }
}

void capturePlayerVisibility(DemoNetworkSummary& summary, std::int32_t tick,
    const std::vector<EntityHistoryEvent>& events, bool reset) {
  if (!summary.capturePlayerVisibility || tick < 0 || summary.playerVisibilityLimitTick >= 0) return;
  const auto append = [&](std::uint16_t slot, PlayerVisibility visibility, bool zoomed = false) {
    if (summary.playerVisibilityLimitTick >= 0) return;
    auto& rows = summary.playerVisibility[slot];
    if (!rows.empty()) {
      if (tick < rows.back().tick) return;
      if (visibility == rows.back().visibility && zoomed == rows.back().zoomed) return;
      if (tick == rows.back().tick) {
        rows.back() = {tick, visibility, zoomed};
        return;
      }
    }
    constexpr std::size_t maxRows = 524288;
    if (summary.playerVisibilityRows >= maxRows) {
      summary.playerVisibilityLimitTick = tick;
      return;
    }
    rows.push_back({tick, visibility, zoomed});
    ++summary.playerVisibilityRows;
  };
  if (reset) {
    for (const auto& entry : summary.playerVisibility) append(entry.first, PlayerVisibility::Hidden);
  }
  ensureEntityClassMasks(summary);
  for (const auto& event : events) {
    const auto slot = event.entityIndex;
    if (event.dormant || slot >= summary.entityStates.size()) continue;
    const auto& state = summary.entityStates[slot];
    const auto classIndex = static_cast<std::size_t>(state.classId);
    const bool isPlayer = !event.removed && classIndex < summary.playerClassMask.size()
        && summary.playerClassMask[classIndex] != 0u;
    if (!isPlayer) {
      if (summary.playerVisibility.count(slot)) append(slot, PlayerVisibility::Hidden);
      continue;
    }
    if (!reset && !event.fullState) {
      if (event.propWatchMask == 0u) {
        const auto* table = tableForClass(summary, static_cast<std::uint32_t>(state.classId));
        if (table && table->watchMaskReady) continue;
        if (summary.playerVisibility.count(slot) && table && std::none_of(event.changes.begin(), event.changes.end(),
            [&](const EntityPropChange& change) {
              if (change.propIndex >= table->flattenedProps.size()) return true;
              const auto& name = table->flattenedProps[change.propIndex].name;
              return name == "m_lifeState" || name == "m_iHealth" || name == "m_nPlayerCond"
                  || name == "_condition_bits";
            })) continue;
      } else if ((event.propWatchMask & kPropWatchPlayerVis) == 0u) {
        continue;
      }
    }
    const auto* table = tableForClass(summary, static_cast<std::uint32_t>(state.classId));
    const auto* slotCache = readySlotCache(summary, slot, table, state);
    const bool useFastVis = table && !table->visAmbiguous && slotCache != nullptr;
    const auto readFastInt = [&](std::int16_t propIdx, std::int64_t& result) {
      if (propIdx < 0 || static_cast<std::size_t>(propIdx) >= slotCache->props.size()) return false;
      const auto* value = slotCache->props[static_cast<std::size_t>(propIdx)];
      if (!value || value->type != SendPropType::Int) return false;
      result = value->intValue;
      return true;
    };
    const auto read = [&state](const char* name, std::int64_t& result) {
      const auto* value = findPropertyCandidate(state, name);
      if (!value || value->type != SendPropType::Int) return false;
      result = value->intValue;
      return true;
    };
    std::int64_t life = 0;
    std::int64_t health = 0;
    const bool hasLife = useFastVis ? readFastInt(table->visLifeStateProp, life) : read("m_lifeState", life);
    const bool hasHealth = useFastVis ? readFastInt(table->visHealthProp, health) : read("m_iHealth", health);
    std::int64_t conditions = 0;
    std::int64_t conditionList = 0;
    const bool hasConditions = useFastVis ? readFastInt(table->visCondProp, conditions) : read("m_nPlayerCond", conditions);
    const bool hasConditionList = useFastVis ? readFastInt(table->visCondBitsProp, conditionList) : read("_condition_bits", conditionList);
    if (hasLife || hasHealth || hasConditions || hasConditionList) {
      const bool hidden = (hasLife && life != 0) || (hasHealth && health <= 0);
      const auto visibility = hidden ? PlayerVisibility::Hidden
        : (hasLife || hasHealth ? PlayerVisibility::Alive : PlayerVisibility::Unknown);
      constexpr std::int64_t kZoomed = 1 << 1;  // TF_COND_ZOOMED
      append(slot, visibility, !hidden && ((conditions | conditionList) & kZoomed) != 0);
    }
  }
}
} // namespace

const RenderTrackSample* queryRenderTrack(const DemoNetworkSummary& summary,
    std::uint16_t slot, std::int32_t tick, std::int32_t classId) {
  if (classId < 0 || tick < 0 || !summary.renderTrackOrdered || tick > summary.renderTrackLastTick
      || (summary.renderTrackLimitTick >= 0 && tick >= summary.renderTrackLimitTick)) return nullptr;
  const auto found = summary.renderTrack.find(slot);
  if (found == summary.renderTrack.end()) return nullptr;
  const auto& rows = found->second;
  const auto after = std::upper_bound(rows.begin(), rows.end(), tick,
      [](std::int32_t target, const RenderTrackSample& row) { return target < row.tick; });
  if (after == rows.begin()) return nullptr;
  const auto& row = *std::prev(after);
  return row.classId == classId ? &row : nullptr;
}

const PlayerStanceSample* queryPlayerStance(const DemoNetworkSummary& summary,
    std::uint16_t slot, std::int32_t snapshotTick, std::int32_t sceneTick) {
  if (snapshotTick < 0 || sceneTick < snapshotTick
      || (summary.entityHistoryLastTick >= 0 && sceneTick > summary.entityHistoryLastTick)
      || (summary.playerStanceLimitTick >= 0 && sceneTick >= summary.playerStanceLimitTick)) return nullptr;
  const auto found = summary.playerStance.find(slot);
  if (found == summary.playerStance.end()) return nullptr;
  const auto& rows = found->second;
  const auto after = std::upper_bound(rows.begin(), rows.end(), sceneTick,
      [](std::int32_t tick, const PlayerStanceSample& row) { return tick < row.tick; });
  if (after == rows.begin()) return nullptr;
  const auto& row = *std::prev(after);
  return row.lifetime >= 0 && row.lifetime <= snapshotTick ? &row : nullptr;
}

bool readPacketEntities(MessageBits& bits, DemoNetworkSummary& summary, std::int32_t packetTick) {
  // N12-C: this packet carries svc_PacketEntities, so the live table may be
  // half-updated until it finishes. Recorded at entry rather than at the
  // successful return so the stamp can tell "this packet carried none at all"
  // (the live table still describes this tick) from "one that did not finish"
  // (it does not, and reading it would describe a half-applied update).
  summary.cameraCaptureSeen = true;
  std::uint32_t maxEntries = 0, isDelta = 0, deltaFrom = 0, baseline = 0, updatedEntries = 0, payloadBits = 0, updateBaseline = 0;
  if (!bits.read(11, maxEntries) || !bits.read(1, isDelta)) return false;
  if (isDelta && !bits.read(32, deltaFrom)) return false;
  if (!bits.read(1, baseline) || !bits.read(11, updatedEntries) || !bits.read(20, payloadBits) || !bits.read(1, updateBaseline)) return false;
  if (updatedEntries > maxEntries || maxEntries > 2048u) return false;
  if (summary.firstPacketEntitiesTick < 0) { summary.firstPacketEntitiesTick = packetTick; summary.firstPacketEntitiesMaxEntries = static_cast<std::int32_t>(maxEntries); summary.firstPacketEntitiesUpdatedEntries = static_cast<std::int32_t>(updatedEntries); summary.firstPacketEntitiesPayloadBits = static_cast<std::int32_t>(payloadBits); summary.firstPacketEntitiesDelta = static_cast<std::int32_t>(isDelta); }
  if (payloadBits > bits.remaining()) return false;
  const std::size_t payloadEnd = bits.remaining() - payloadBits;
  bits.setMinimumRemaining(payloadEnd);
  // D-29: the two per-entity baseline slots are indexed by entity slot, like the
  // live table and like Source's m_pEntityBaselines[2][MAX_EDICTS]
  // ([S] engine/baseclientstate.cpp:1633-1641). Allocate them on first use so a
  // fixture can call this function on a default-constructed summary.
  if (summary.entityBaselineSlots[0].size() < 2048u) {
    summary.entityBaselineSlots[0].resize(2048u);
  }
  if (summary.entityBaselineSlots[1].size() < 2048u) {
    summary.entityBaselineSlots[1].resize(2048u);
  }
  if (updateBaseline != 0) ++summary.entityBaselineUpdatePackets;
  const bool deltaBaseUnavailable = isDelta != 0 &&
      (summary.entityHistoryHasGap ||
       summary.entityHistoryPackets.empty() ||
       [&summary, deltaFrom] {
         const auto base = std::lower_bound(
             summary.entityHistoryPackets.begin(), summary.entityHistoryPackets.end(),
             static_cast<std::int32_t>(deltaFrom),
             [](const EntityHistoryPacket& packet, std::int32_t tick) {
               return packet.tick < tick;
             });
         return base == summary.entityHistoryPackets.end()
             || base->tick != static_cast<std::int32_t>(deltaFrom);
       }());
  if (isDelta) {
    ++summary.packetEntityDeltaCount;
    if (summary.firstPacketEntitiesDeltaTick < 0) {
      summary.firstPacketEntitiesDeltaTick = packetTick;
      summary.firstPacketEntitiesDeltaFrom = static_cast<std::int32_t>(deltaFrom);
    }
    if (deltaBaseUnavailable) {
      ++summary.packetEntityDeltaBaseUnavailableCount;
      if (summary.firstPacketEntitiesUnavailableTick < 0) {
        summary.firstPacketEntitiesUnavailableTick = packetTick;
        summary.firstPacketEntitiesUnavailableFrom = static_cast<std::int32_t>(deltaFrom);
      }
    }
  }
  std::int32_t lastEntity = -1;
  bool entityUpdatesComplete = true;
  std::vector<EntityHistoryEvent> historyEvents;
  historyEvents.reserve(64u);
  // D-29: entities that took the EnterPVS path in this packet, with the state the
  // alternate baseline slot must receive. Only these are merged into that slot;
  // every other entry is the pure copy of the used slot (see the update block
  // after the decode).
  std::vector<std::pair<std::uint16_t, std::shared_ptr<const EntityState>>> baselineEnterStates;
  const bool profEnt = g_entProf.enabled;
  const auto elapsedMs = [](const std::chrono::steady_clock::time_point& t0) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  };
  for (std::uint32_t i = 0; i < updatedEntries; ++i) {
    const auto updStart = profEnt ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    const std::size_t updateBitOffset = bits.offsetBits();
    std::uint32_t diff = 0, updateType = 0;
    if (!bits.readBitVar(diff) || !bits.read(2, updateType)) { ++summary.packetEntityDecodeFailures; ++summary.entityUpdateHeaderFailures; entityUpdatesComplete = false; break; }
    lastEntity += static_cast<std::int32_t>(diff) + 1;
    ++summary.packetEntityHeaderUpdates;
    if (updateType == 0) {
      if (summary.firstPacketEntitiesPreserveTick < 0) {
        summary.firstPacketEntitiesPreserveTick = packetTick;
        summary.firstPacketEntitiesFirstUpdateBit = static_cast<std::int64_t>(updateBitOffset);
        summary.firstPacketEntitiesFirstDiff = static_cast<std::int32_t>(diff);
      }
      ++summary.packetEntityPreserveCount;
      if (lastEntity < 0 || lastEntity >= 2048 || static_cast<std::size_t>(lastEntity) >= summary.entityClassByIndex.size() || summary.entityClassByIndex[static_cast<std::size_t>(lastEntity)] < 0) { ++summary.entityUnknownStateFailures; if (summary.firstEntityUnknownStateTick < 0) { summary.firstEntityUnknownStateTick = packetTick; summary.firstEntityUnknownStateEntity = lastEntity; summary.firstEntityUnknownStateUpdate = static_cast<std::int32_t>(updateType); summary.firstEntityUnknownStateMaxEntries = static_cast<std::int32_t>(maxEntries); summary.firstEntityUnknownStateUpdatedEntries = static_cast<std::int32_t>(updatedEntries); summary.firstEntityUnknownStatePayloadBits = static_cast<std::int32_t>(payloadBits); summary.firstEntityUnknownStateDiff = static_cast<std::int32_t>(diff); } entityUpdatesComplete = false; break; }
      const auto classId = static_cast<std::uint32_t>(summary.entityClassByIndex[static_cast<std::size_t>(lastEntity)]);
      const auto* table = tableForClass(summary, classId);
      // std::swap instead of copy-and-move-back. EntityState owns an
      // unordered_map with hundreds of entries, and this runs once per updated
      // entity -- 1.4M times for koth_bagel_rc13. The previous form made two
      // full copies of that map per update.
      auto& liveState = summary.entityStates[static_cast<std::size_t>(lastEntity)];
      std::uint32_t eventWatchMask = 0u;
      auto* slotCache = ensureSlotPropCache(&summary, lastEntity);
      if (summary.analysisOnlyMode) {
        if (!readEntityPropUpdates(bits, table, liveState, &summary, packetTick, lastEntity, "preserve",
              nullptr, &eventWatchMask, slotCache)) {
          invalidateSlotPropCache(summary, lastEntity);
          ++summary.packetEntityDecodeFailures; entityUpdatesComplete = false; break;
        }
        if ((eventWatchMask & kPropWatchTeamClass) != 0u && lastEntity >= 0 && lastEntity < 2048) {
          recordPlayerTeamClassSample(summary, packetTick, static_cast<std::uint16_t>(lastEntity),
              static_cast<std::int32_t>(classId), table);
        }
      } else {
        std::vector<EntityPropChange> changes;
        if (!summary.entityPropChangePool.empty()) {
          changes = std::move(summary.entityPropChangePool.back());
          summary.entityPropChangePool.pop_back();
          changes.clear();
        }
        if (!readEntityPropUpdates(bits, table, liveState, &summary, packetTick, lastEntity, "preserve",
              &changes, &eventWatchMask, slotCache)) {
          invalidateSlotPropCache(summary, lastEntity);
          ++summary.packetEntityDecodeFailures; entityUpdatesComplete = false; break;
        }
        markCowSlotDirty(summary, lastEntity);
        if ((eventWatchMask & kPropWatchTeamClass) != 0u && lastEntity >= 0 && lastEntity < 2048) {
          recordPlayerTeamClassSample(summary, packetTick, static_cast<std::uint16_t>(lastEntity),
              static_cast<std::int32_t>(classId), table);
        }
        historyEvents.push_back({packetTick, 0, static_cast<std::uint16_t>(lastEntity),
                                 summary.entityClassByIndex[static_cast<std::size_t>(lastEntity)], false,
                                 false, {}, std::move(changes), false, eventWatchMask});
      }
      // CA-01: dormancy bookkeeping is off unless the scan opted in (see
      // DemoNetworkSummary::entityDormantEnabled); disabled keeps 054fb628.
      if (summary.entityDormantEnabled) {
        markEntityDormantResident(summary, lastEntity);
        const std::uint32_t gen = static_cast<std::size_t>(lastEntity) < summary.projectileTrackSlotGeneration.size()
            ? summary.projectileTrackSlotGeneration[static_cast<std::size_t>(lastEntity)]
            : 0u;
        recordEntityPvsEnter(summary, packetTick, lastEntity, gen);
      }
      markEntityTransformResident(summary, lastEntity);
      if (profEnt) g_entProf.preserveMs += elapsedMs(updStart);
    } else if (updateType == 1) {
      ++summary.packetEntityLeaveCount;
      // Leave means the entity left the PVS, not that it was destroyed. Keep
      // its class and last state so a later Preserve/Enter can resolve it.
      // Source notifies SHOULDTRANSMIT_END -> SetDormant(true)
      // (engine/cl_ents_parse.cpp:530-535, baseclientstate.cpp:243-275).
      // CA-01: the Leave record is the one place the dormancy patch adds a
      // history event. Disabled scans skip both the event and the bitmap write so
      // their history stays byte-identical to 054fb628; the leave counter above
      // is base bookkeeping and still runs.
      if (summary.entityDormantEnabled) {
        markEntityDormantDeparted(summary, lastEntity);
        recordEntityPvsLeave(summary, packetTick, lastEntity);
        markCowSlotDirty(summary, lastEntity);
        if (lastEntity >= 0 && lastEntity < 2048) {
          const std::int32_t leaveClassId =
              static_cast<std::size_t>(lastEntity) < summary.entityClassByIndex.size()
                  ? summary.entityClassByIndex[static_cast<std::size_t>(lastEntity)]
                  : -1;
          historyEvents.push_back({packetTick, 0, static_cast<std::uint16_t>(lastEntity),
                                   leaveClassId, false, false, {}, {}, true});
        }
      }
      if (!summary.entityDormantEnabled && summary.captureProjectileModels
          && lastEntity >= 0 && lastEntity < 2048) {
        const auto slot = static_cast<std::uint16_t>(lastEntity);
        if (summary.projectileModels.count(slot)) {
          historyEvents.push_back({packetTick, 0, slot, -1, false, false, {}, {}, true});
        }
      }
      markEntityTransformDeparted(summary, lastEntity);
      if (summary.tickAuditCapture) summary.tickAuditCapture->resetMotionEntity(lastEntity);
      if (profEnt) g_entProf.leaveDelMs += elapsedMs(updStart);
    } else if (updateType == 3) {
      ++summary.packetEntityDeleteCount;
      if (summary.entityDormantEnabled) {
        clearEntityDormantSlot(summary, lastEntity);
        recordEntityPvsLeave(summary, packetTick, lastEntity);
      }
      clearEntityTransformSlot(summary, lastEntity);
      if (summary.tickAuditCapture) summary.tickAuditCapture->resetMotionEntity(lastEntity);
      if (lastEntity >= 0 && static_cast<std::size_t>(lastEntity) < summary.entityClassByIndex.size() && summary.entityClassByIndex[static_cast<std::size_t>(lastEntity)] >= 0) { summary.entityClassByIndex[static_cast<std::size_t>(lastEntity)] = -1; if (static_cast<std::size_t>(lastEntity) < summary.entitySerialByIndex.size()) summary.entitySerialByIndex[static_cast<std::size_t>(lastEntity)] = 0xffffu; if (static_cast<std::size_t>(lastEntity) < summary.entityStates.size()) summary.entityStates[static_cast<std::size_t>(lastEntity)] = {}; if (summary.activeEntityCount > 0) --summary.activeEntityCount; syncActiveSlotMasks(summary, static_cast<std::uint16_t>(lastEntity), -1); invalidateSlotPropCache(summary, lastEntity); markCowSlotDirty(summary, lastEntity); recordPlayerTeamClassSample(summary, packetTick, static_cast<std::uint16_t>(lastEntity), -1, nullptr); }
      // T53: the lifetime in this slot has ended. Advancing here as well as on
      // Enter means a slot that is deleted and later re-enters is separated even
      // if the server reuses the index without a fresh Enter being observable.
      if (lastEntity >= 0 && lastEntity < 2048) {
        if (summary.projectileTrackSlotGeneration.size() < 2048u) {
          summary.projectileTrackSlotGeneration.resize(2048u, 0u);
        }
        ++summary.projectileTrackSlotGeneration[static_cast<std::size_t>(lastEntity)];
        // task-40: the counter above is the value at the END of the scan. Feeding
        // the same advance to the capture is what lets a tick inside the
        // recording be answered with the generation that was live then.
        recordWearableSlotGeneration(summary.wearableSlotCapture, packetTick,
                                     static_cast<std::uint32_t>(lastEntity),
                                     summary.projectileTrackSlotGeneration[static_cast<std::size_t>(lastEntity)]);
      }
      if (lastEntity >= 0 && lastEntity < 2048) historyEvents.push_back({packetTick, 0, static_cast<std::uint16_t>(lastEntity), -1, true, false, {}, {}});
      if (profEnt) g_entProf.leaveDelMs += elapsedMs(updStart);
    } else if (updateType == 2) {
      if (summary.firstPacketEntitiesEnterTick < 0) {
        summary.firstPacketEntitiesEnterTick = packetTick;
        summary.firstPacketEntitiesFirstUpdateBit = static_cast<std::int64_t>(updateBitOffset);
        summary.firstPacketEntitiesFirstDiff = static_cast<std::int32_t>(diff);
      }
      ++summary.packetEntityEnterCount;
      const std::uint32_t serverClassCount = effectiveServerClassCount(summary);
      std::uint32_t classBits = 1; while (classBits < 31u && (1u << classBits) <= std::max<std::uint32_t>(1u, serverClassCount)) ++classBits;
      std::uint32_t classId = 0, serial = 0;
      if (!bits.read(classBits, classId) || !bits.read(10, serial)) { ++summary.packetEntityDecodeFailures; entityUpdatesComplete = false; break; }
      if (lastEntity < 0 || lastEntity >= 2048 || classId >= summary.serverClassSchemas.size()) { ++summary.packetEntityDecodeFailures; entityUpdatesComplete = false; break; }
      if (summary.tickAuditCapture) summary.tickAuditCapture->resetMotionEntity(lastEntity);
      if (summary.entityClassByIndex.size() < 2048u) summary.entityClassByIndex.resize(2048u, -1);
      if (summary.entitySerialByIndex.size() < 2048u) summary.entitySerialByIndex.resize(2048u, 0xffffu);
      if (summary.entityStates.size() < 2048u) summary.entityStates.resize(2048u);
      {
        const auto slotIdx = static_cast<std::size_t>(lastEntity);
        const std::int32_t prevClass = summary.entityClassByIndex[slotIdx];
        const std::uint16_t prevSerial = summary.entitySerialByIndex[slotIdx];
        const bool slotReused = prevClass >= 0
          && (prevClass != static_cast<std::int32_t>(classId)
            || (prevSerial != 0xffffu && prevSerial != static_cast<std::uint16_t>(serial)));
        if (slotReused) {
          summary.entityStates[slotIdx] = {};
          clearEntityTransformSlot(summary, lastEntity);
          if (summary.entityDormantEnabled) clearEntityDormantSlot(summary, lastEntity);
          invalidateSlotPropCache(summary, lastEntity);
          markCowSlotDirty(summary, lastEntity);
        }
      }
      EntityState candidate;
      candidate.classId = static_cast<std::int32_t>(classId);
      const auto* table = tableForClass(summary, classId);
      auto* slotCache = ensureSlotPropCache(&summary, lastEntity);
      if (slotCache) {
        slotCache->table = table;
        slotCache->expectedSize = 0;
        slotCache->seededFromBaseline = false;
        slotCache->props.assign(table ? table->flattenedProps.size() : 0u, nullptr);
      }
      // D-29: the header's 1-bit baseline index names which per-entity slot this
      // packet's EnterPVS deltas are based on ([S] common/netmessages.cpp:1657
      // writes it, :1687 reads it; engine/cl_ents_parse.cpp:354,658-659).
      const std::size_t baselineSlotIndex = static_cast<std::size_t>(baseline & 1u);
      const auto& baselineSlot = summary.entityBaselineSlots[baselineSlotIndex];
      const std::size_t baselineSlotEntity = static_cast<std::size_t>(lastEntity);
      const bool baselineSlotMatch = isDelta != 0 &&
          baselineSlotEntity < baselineSlot.size() &&
          baselineSlot[baselineSlotEntity] != nullptr &&
          baselineSlot[baselineSlotEntity]->classId == static_cast<std::int32_t>(classId);
      if (isDelta != 0) {
        if (baselineSlotMatch) ++summary.entityBaselineEnterAvailable;
        else ++summary.entityBaselineEnterMisses;
      }
      // A delta Enter is encoded against the matching per-entity baseline.
      const bool seededFromBaselineSlot = baselineSlotMatch;
      if (seededFromBaselineSlot) {
        candidate = *baselineSlot[baselineSlotEntity];
        if (slotCache) slotCache->seededFromBaseline = true;
      }
      if (summary.entityHistoryHasGap && isDelta != 0) {
        if (seededFromBaselineSlot) ++summary.entityBaselineEnterFallbacks;
        else ++summary.entityBaselineEnterFallbackMisses;
      }
      if (!seededFromBaselineSlot) {
        candidate.properties.reserve(128u);
        const auto baselineEntry = summary.instanceBaselines.find(static_cast<std::uint16_t>(classId));
        if (summary.firstInstanceBaselineClassId < 0) {
          summary.firstInstanceBaselineClassId = static_cast<std::int32_t>(classId);
        }
        if (summary.firstInstanceBaselineLookupClassId < 0) {
          summary.firstInstanceBaselineLookupClassId = static_cast<std::int32_t>(classId);
          summary.firstInstanceBaselineLookupHasTable = table != nullptr;
          summary.firstInstanceBaselineLookupHasEntry = baselineEntry != summary.instanceBaselines.end();
        }
        if (table && baselineEntry != summary.instanceBaselines.end()) {
          const auto& rawBytes = baselineEntry->second;
          if (summary.decodedBaselineCache.size() <= classId) {
            summary.decodedBaselineCache.resize(static_cast<std::size_t>(classId) + 1u);
          }
          auto& cached = summary.decodedBaselineCache[static_cast<std::size_t>(classId)];
          if (cached.valid && cached.generation == summary.instanceBaselineEntryCount
              && cached.table == table && cached.rawPtr == rawBytes.data()
              && cached.rawSize == rawBytes.size() && cached.ok) {
            candidate.properties = cached.templateState.properties;
            for (auto& kv : candidate.properties) {
              kv.second.lastWriteTick = packetTick;
            }
            if (summary.tickAuditCapture != nullptr) {
              const std::uint32_t neededMask = summary.tickAuditCapture->neededPropWatchMask();
              std::string cacheKeyScratch;
              for (const auto& item : cached.changes) {
                if (item.propIndex >= table->flattenedProps.size()) continue;
                const auto& prop = table->flattenedProps[item.propIndex];
                if ((prop.watchMask & neededMask) == 0u) continue;
                const auto& key = prop.fullName.empty() ? entityPropertyKey(prop, cacheKeyScratch) : prop.fullName;
                const auto found = candidate.properties.find(key);
                if (found != candidate.properties.end()) {
                  summary.tickAuditCapture->observeEntityProperty(summary, packetTick, lastEntity,
                      candidate.classId, prop.name.c_str(), found->second);
                }
              }
            }
            if (slotCache) {
              slotCache->seededFromBaseline = true;
              slotCache->expectedSize = candidate.properties.size();
            }
            ++summary.instanceBaselineAppliedCount;
            if (summary.firstInstanceBaselineLookupClassId == static_cast<std::int32_t>(classId)) {
              summary.firstInstanceBaselineLookupApplied = true;
            }
          } else {
            MessageBits baselineBits(rawBytes);
            std::vector<EntityPropChange> decodedChanges;
            decodedChanges.reserve(128u);
            const bool baselineOk = readEntityPropUpdates(
                baselineBits, table, candidate, &summary, packetTick, lastEntity, "baseline",
                &decodedChanges, nullptr, slotCache);
            cached.generation = summary.instanceBaselineEntryCount;
            cached.table = table;
            cached.rawPtr = rawBytes.data();
            cached.rawSize = rawBytes.size();
            cached.valid = true;
            cached.ok = baselineOk;
            cached.changes = baselineOk ? std::move(decodedChanges) : std::vector<EntityPropChange>{};
            if (baselineOk) {
              cached.templateState.classId = candidate.classId;
              cached.templateState.properties = candidate.properties;
            } else {
              cached.templateState = {};
            }
            if (baselineOk) {
              ++summary.instanceBaselineAppliedCount;
              if (summary.firstInstanceBaselineLookupClassId == static_cast<std::int32_t>(classId)) {
                summary.firstInstanceBaselineLookupApplied = true;
              }
            } else {
              ++summary.instanceBaselineApplyFailures;
            }
          }
        } else {
          ++summary.instanceBaselineLookupMisses;
        }
      }
      if (!readEntityPropUpdates(bits, table, candidate, &summary, packetTick, lastEntity, "enter",
            nullptr, nullptr, slotCache)) {
        invalidateSlotPropCache(summary, lastEntity);
        ++summary.packetEntityDecodeFailures;
        entityUpdatesComplete = false;
        break;
      }
      if (const std::string* enterClassPtr = resolveServerClassName(summary, static_cast<std::int32_t>(classId));
          enterClassPtr != nullptr && summary.weaponFireEvents.size() < 262144u) {
        const std::string& enterClass = *enterClassPtr;
        const bool isProj = (enterClass.rfind("CTFProjectile_", 0) == 0
            && enterClass != "CTFProjectile_SentryRocket")
            || enterClass == "CTFGrenadePipebombProjectile";
        if (isProj) {
          std::uint16_t ownerEnt = 0;
          std::int32_t itemDef = -1;
          const auto* launcherProp = findPropertySuffix(candidate.properties, "m_hLauncher");
          if (!launcherProp || launcherProp->type != SendPropType::Int) {
            launcherProp = findPropertySuffix(candidate.properties, "m_hOriginalLauncher");
          }
          if (launcherProp && launcherProp->type == SendPropType::Int) {
            const std::uint32_t wEnt = static_cast<std::uint32_t>(launcherProp->intValue) & 0x7ffu;
            if (wEnt > 0 && wEnt < summary.entityStates.size()) {
              const auto& wState = summary.entityStates[wEnt];
              if (const auto* defProp = findPropertySuffix(wState.properties, "m_iItemDefinitionIndex");
                  defProp && defProp->type == SendPropType::Int) {
                itemDef = static_cast<std::int32_t>(defProp->intValue);
              }
              const auto* woProp = findPropertySuffix(wState.properties, "m_hOwnerEntity");
              if (!woProp || woProp->type != SendPropType::Int) {
                woProp = findPropertySuffix(wState.properties, "m_hOwner");
              }
              if (woProp && woProp->type == SendPropType::Int) {
                ownerEnt = static_cast<std::uint16_t>(static_cast<std::uint32_t>(woProp->intValue) & 0x7ffu);
              }
            }
          }
          if (ownerEnt == 0 || ownerEnt == 0x7ffu) {
            const auto* ownerProp = findPropertySuffix(candidate.properties, "m_hOwnerEntity");
            if (!ownerProp || ownerProp->type != SendPropType::Int) ownerProp = findPropertySuffix(candidate.properties, "m_hThrower");
            if (ownerProp && ownerProp->type == SendPropType::Int) {
              ownerEnt = static_cast<std::uint16_t>(static_cast<std::uint32_t>(ownerProp->intValue) & 0x7ffu);
            }
          }
          if (ownerEnt > 0 && ownerEnt < 2048u) {
            std::string fireClass = enterClass;
            std::int32_t fireWeaponId = -1;
            if (enterClass == "CTFGrenadePipebombProjectile") {
              std::int64_t pipeType = 0;
              if (const auto* typeProp = findPropertySuffix(candidate.properties, "m_iType");
                  typeProp && typeProp->type == SendPropType::Int) {
                pipeType = typeProp->intValue;
              }
              if (pipeType == 1 || pipeType == 2) {
                fireClass = "CTFProjectile_Pipebomb";
                fireWeaponId = 24;
              } else {
                fireClass = "CTFProjectile_Pipe";
                fireWeaponId = 23;
              }
            }
            summary.weaponFireEvents.push_back({packetTick, packetTick, ownerEnt,
              static_cast<std::uint16_t>(lastEntity), fireWeaponId, itemDef, std::move(fireClass), 3});
            summary.activeProjectileFireIndex[static_cast<std::uint16_t>(lastEntity)] =
              summary.weaponFireEvents.size() - 1u;
          }
        }
      }
      auto& classSlot = summary.entityClassByIndex[static_cast<std::size_t>(lastEntity)];
      if (classSlot < 0) ++summary.activeEntityCount;
      classSlot = static_cast<std::int32_t>(classId);
      summary.entitySerialByIndex[static_cast<std::size_t>(lastEntity)] = static_cast<std::uint16_t>(serial);
      if (summary.entityDormantEnabled) markEntityDormantResident(summary, lastEntity);
      markEntityTransformResident(summary, lastEntity);
      // T53: an Enter begins a new entity lifetime in this slot, so the slot's
      // generation advances. Without this the retention would glue every
      // projectile that ever occupied the slot into one series. See the note on
      // ProjectileTrackSample::generation.
      if (static_cast<std::size_t>(lastEntity) < 2048) {
        if (summary.projectileTrackSlotGeneration.size() < 2048u) {
          summary.projectileTrackSlotGeneration.resize(2048u, 0u);
        }
        ++summary.projectileTrackSlotGeneration[static_cast<std::size_t>(lastEntity)];
        ++summary.projectileTrackSeriesStarted;
        // task-40: same reason as the Delete hook above -- one entry per advance.
        recordWearableSlotGeneration(summary.wearableSlotCapture, packetTick,
                                     static_cast<std::uint32_t>(lastEntity),
                                     summary.projectileTrackSlotGeneration[static_cast<std::size_t>(lastEntity)]);
        if (summary.entityDormantEnabled) {
          recordEntityPvsEnter(summary, packetTick, lastEntity,
              summary.projectileTrackSlotGeneration[static_cast<std::size_t>(lastEntity)]);
        }
      }
      summary.maxActiveEntityCount = std::max(summary.maxActiveEntityCount, summary.activeEntityCount);
      summary.entityStates[static_cast<std::size_t>(lastEntity)] = std::move(candidate);
      syncActiveSlotMasks(summary, static_cast<std::uint16_t>(lastEntity), static_cast<std::int32_t>(classId));
      recordPlayerTeamClassSample(summary, packetTick, static_cast<std::uint16_t>(lastEntity),
          static_cast<std::int32_t>(classId), table);
      if (summary.analysisOnlyMode) {
        if (updateBaseline != 0 && lastEntity >= 0 && lastEntity < 2048) {
          auto sharedEnter = std::make_shared<const EntityState>(summary.entityStates[static_cast<std::size_t>(lastEntity)]);
          baselineEnterStates.emplace_back(static_cast<std::uint16_t>(lastEntity), std::move(sharedEnter));
        }
      } else if (summary.entityHistoryLimits.archiveOnDisk) {
        if (summary.entityCowDirty.size() < 2048u) {
          summary.entityCowStates.resize(2048u);
          summary.entityCowDirty.assign(2048u, 1u);
        }
        auto sharedEnter = std::make_shared<const EntityState>(
            summary.entityStates[static_cast<std::size_t>(lastEntity)]);
        summary.entityCowStates[static_cast<std::size_t>(lastEntity)] = sharedEnter;
        summary.entityCowDirty[static_cast<std::size_t>(lastEntity)] = 0u;
        if (updateBaseline != 0 && lastEntity >= 0 && lastEntity < 2048) {
          baselineEnterStates.emplace_back(static_cast<std::uint16_t>(lastEntity), sharedEnter);
        }
        historyEvents.push_back({packetTick, 0, static_cast<std::uint16_t>(lastEntity),
                                 static_cast<std::int32_t>(classId), false, true,
                                 {}, {}, false, 0u, std::move(sharedEnter)});
      } else {
        markCowSlotDirty(summary, lastEntity);
        // Store the Enter state in the alternate baseline slot.
        if (updateBaseline != 0 && lastEntity >= 0 && lastEntity < 2048) {
          auto sharedEnter = std::make_shared<const EntityState>(
              summary.entityStates[static_cast<std::size_t>(lastEntity)]);
          baselineEnterStates.emplace_back(static_cast<std::uint16_t>(lastEntity), sharedEnter);
          historyEvents.push_back({packetTick, 0, static_cast<std::uint16_t>(lastEntity),
                                   static_cast<std::int32_t>(classId), false, true,
                                   {}, {}, false, 0u, std::move(sharedEnter)});
        } else {
          historyEvents.push_back({packetTick, 0, static_cast<std::uint16_t>(lastEntity),
                                   static_cast<std::int32_t>(classId), false, true,
                                   summary.entityStates[static_cast<std::size_t>(lastEntity)], {}});
        }
      }
      if (profEnt) g_entProf.enterMs += elapsedMs(updStart);
    } else { ++summary.packetEntityDecodeFailures; ++summary.entityUpdateHeaderFailures; entityUpdatesComplete = false; break; }
    if (bits.remaining() <= payloadEnd) break;
  }
  if (entityUpdatesComplete && isDelta) {
    while (bits.remaining() > payloadEnd) {
      std::uint32_t hasRemoved = 0;
      if (!bits.read(1, hasRemoved)) { ++summary.packetEntityDecodeFailures; entityUpdatesComplete = false; break; }
      if (!hasRemoved) break;
      std::uint32_t removedEntity = 0;
      if (!bits.read(11, removedEntity)) { ++summary.packetEntityDecodeFailures; entityUpdatesComplete = false; break; }
      if (removedEntity < summary.entityClassByIndex.size() && summary.entityClassByIndex[removedEntity] >= 0) {
        summary.entityClassByIndex[removedEntity] = -1;
        if (removedEntity < summary.entitySerialByIndex.size()) summary.entitySerialByIndex[removedEntity] = 0xffffu;
        if (removedEntity < summary.entityStates.size()) summary.entityStates[removedEntity] = {};
        if (removedEntity < 2048u) {
          syncActiveSlotMasks(summary, static_cast<std::uint16_t>(removedEntity), -1);
          invalidateSlotPropCache(summary, static_cast<std::int32_t>(removedEntity));
          markCowSlotDirty(summary, static_cast<std::int32_t>(removedEntity));
          recordPlayerTeamClassSample(summary, packetTick, static_cast<std::uint16_t>(removedEntity), -1, nullptr);
        }
        clearEntityTransformSlot(summary, static_cast<std::int32_t>(removedEntity));
        if (summary.tickAuditCapture) summary.tickAuditCapture->resetMotionEntity(removedEntity);
        if (const auto projIt = summary.activeProjectileFireIndex.find(static_cast<std::uint16_t>(removedEntity));
            projIt != summary.activeProjectileFireIndex.end()) {
          if (projIt->second < summary.weaponFireEvents.size()) {
            summary.weaponFireEvents[projIt->second].endTick = packetTick;
          }
          summary.activeProjectileFireIndex.erase(projIt);
        }
        if (summary.entityDormantEnabled) {
          clearEntityDormantSlot(summary, static_cast<std::int32_t>(removedEntity));
          recordEntityPvsLeave(summary, packetTick, static_cast<std::int32_t>(removedEntity));
        }
        if (summary.activeEntityCount > 0) --summary.activeEntityCount;
        if (!summary.analysisOnlyMode && removedEntity < 2048) historyEvents.push_back({packetTick, 0, static_cast<std::uint16_t>(removedEntity), -1, true, false, {}, {}});
      }
    }
  }
  if (bits.remaining() > payloadEnd) { ++summary.packetEntityDecodeFailures; if (!bits.skip(bits.remaining() - payloadEnd)) return false; }
  bits.setMinimumRemaining(0);
  ++summary.packetEntitiesCount;
  summary.packetEntityUpdates += updatedEntries;
  summary.packetEntityPayloadBits += payloadBits;
  if (bits.remaining() < payloadEnd) return false;
  if (bits.remaining() > payloadEnd) return false;
  if (maxEntries > 2048) return false;
  if (!entityUpdatesComplete) {
    if (summary.captureRenderTrack && summary.renderTrackLimitTick < 0) {
      summary.renderTrackLimitTick = packetTick;
    }
    captureProjectileModels(summary, packetTick, {}, true);
    captureViewModelSequenceChanges(summary, packetTick, {}, true);
    retainArchivedHistory(summary, packetTick - 1);
    for (auto& ev : summary.entityHistoryEvents) {
      if (ev.changes.capacity() > 0 && ev.changes.capacity() <= 64u
          && summary.entityPropChangePool.size() < 16384u) {
        ev.changes.clear();
        summary.entityPropChangePool.push_back(std::move(ev.changes));
      }
    }
    summary.entityHistoryEvents.clear();
    summary.entityHistoryPackets.clear();
    summary.entityHistoryCheckpoints.clear();
    if (!summary.entityHistoryHasGap) ++summary.entityHistoryGapEvents;
    summary.entityHistoryHasGap = true;
    summary.entityHistoryGapTick = packetTick;
    if (updateBaseline != 0) ++summary.entityBaselineSkippedIncomplete;
    // Source keeps the live entity directory across packet decode failures and
    // delta gaps. Clearing it turns the next Preserve updates into a cascade
    // of false unknown-state failures; history remains unavailable until a
    // complete packet re-establishes a checkpoint.
    return true;
  }
  if (updateBaseline != 0) {
    // D-29: store this packet's full state as the alternate baseline slot.
    // [S] engine/cl_ents_parse.cpp:645 copies baseline `m_nBaseline` into
    // the other slot on the message, then :389 merges each Enter entity's
    // post-decode state into that slot. [DA] state.rs:288-317 does the same:
    // copy_from the used slot, then set() an Enter entity to its merged props.
    // Only a completely decoded packet qualifies; a half-applied packet would
    // store a state the wire never described.
    const std::size_t sourceSlot = static_cast<std::size_t>(baseline & 1u);
    const std::size_t targetSlot = sourceSlot ^ 1u;
    summary.entityBaselineSlots[targetSlot] = summary.entityBaselineSlots[sourceSlot];
    for (auto& entered : baselineEnterStates) {
      const std::size_t slot = static_cast<std::size_t>(entered.first);
      if (slot < summary.entityBaselineSlots[targetSlot].size()) {
        summary.entityBaselineSlots[targetSlot][slot] = std::move(entered.second);
      }
    }
    summary.entityBaselineSlotTick[targetSlot] = packetTick;
    ++summary.entityBaselineSlotCopies;
    summary.entityBaselineEnterWrites += baselineEnterStates.size();
  }
  if (summary.analysisOnlyMode) return true;
  const auto tPost = profEnt ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
  captureProjectileModels(summary, packetTick, historyEvents, isDelta == 0);
  capturePlayerVisibility(summary, packetTick, historyEvents, isDelta == 0);
  capturePlayerStance(summary, packetTick, historyEvents, isDelta == 0);
  captureViewModelSequenceChanges(summary, packetTick, historyEvents, isDelta == 0);
  const auto tTrans = profEnt ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
  if (profEnt) g_entProf.projVisMs += std::chrono::duration<double, std::milli>(tTrans - tPost).count();
  if (summary.entityTransformLimits.interactiveClasses) {
    appendEntityTransformSamples(summary, packetTick, isDelta ? &historyEvents : nullptr);
  }
  const auto tHist = profEnt ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
  if (profEnt) g_entProf.transformMs += std::chrono::duration<double, std::milli>(tHist - tTrans).count();
  appendEntityHistory(summary, packetTick, isDelta != 0, static_cast<std::int32_t>(deltaFrom), std::move(historyEvents));
  const auto tTail = profEnt ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
  if (profEnt) g_entProf.appendHistMs += std::chrono::duration<double, std::milli>(tTail - tHist).count();
  // T53: additive per-tick projectile retention. Placed after the existing
  // history append and after the incomplete-packet early return above, so it runs
  // on exactly the packets that decoded completely -- the same condition
  // entityHistory uses. It touches no existing field.
  appendProjectileTrackSamples(summary, packetTick);
  // N12-C: same placement, same condition -- one camera row per completely
  // decoded packet, after the incomplete-packet early return above.
  captureCameraTickSample(summary, packetTick);
  // CA-02a: retention runs after the camera sample so both see the same packet, and
  // only on packets that decoded completely (this function returns false earlier
  // otherwise).
  if (!summary.entityTransformLimits.interactiveClasses) appendEntityTransformSamples(summary, packetTick);
  // D84-3/X1: same placement, same condition -- one travelled-distance sample per
  // completely decoded packet, after the transform row so both see the same packet state.
  appendTravelledSamples(summary, packetTick);
  if (profEnt) g_entProf.tailMs += elapsedMs(tTail);
  return true;
}

namespace {

bool tickUsesLiveHistory(const DemoNetworkSummary& summary, std::int32_t tick) {
  return !summary.entityHistoryCheckpoints.empty()
      && tick >= summary.entityHistoryCheckpoints.front().tick;
}

const EntityHistoryCheckpoint* findArchiveAt(const DemoNetworkSummary& summary, std::int32_t tick) {
  const auto& checkpoints = summary.entityHistoryArchive;
  const auto it = std::upper_bound(checkpoints.begin(), checkpoints.end(), tick,
      [](std::int32_t value, const EntityHistoryCheckpoint& item) { return value < item.tick; });
  return it == checkpoints.begin() ? nullptr : &*std::prev(it);
}

const ArchivedEntityHistory* findExactArchiveAt(const DemoNetworkSummary& summary, std::int32_t tick) {
  const auto& windows = summary.archivedEntityHistory;
  const auto it = std::upper_bound(windows.begin(), windows.end(), tick,
      [](std::int32_t value, const ArchivedEntityHistory& item) { return value < item.base.tick; });
  if (it == windows.begin() || std::prev(it)->lastTick < tick) return nullptr;
  return &*std::prev(it);
}

bool applyHistoryEvent(const DemoNetworkSummary& summary, const EntityHistoryEvent& event,
    std::vector<EntityState>& states, std::vector<std::uint8_t>* dormantByIndex,
    std::string& keyScratch) {
  if (event.entityIndex >= states.size()) states.resize(2048u);
  auto& target = states[event.entityIndex];
  if (dormantByIndex && event.entityIndex < dormantByIndex->size()) {
    (*dormantByIndex)[event.entityIndex] = event.dormant && !event.removed ? 1u : 0u;
  }
  if (event.removed) {
    target = EntityState{};
  } else if (event.dormant) {
    return true;
  } else if (event.fullState) {
    if (const EntityState* stPtr = event.resolvedState()) {
      target = *stPtr;
    } else {
      target = EntityState{};
    }
  } else {
    const auto* table = event.classId >= 0
        ? tableForClass(summary, static_cast<std::uint32_t>(event.classId)) : nullptr;
    for (const auto& change : event.changes) {
      if (!table || change.propIndex >= table->flattenedProps.size()) return false;
      const auto& prop = table->flattenedProps[change.propIndex];
      const auto& key = prop.fullName.empty() ? entityPropertyKey(prop, keyScratch) : prop.fullName;
      target.properties.insert_or_assign(key, change.value);
    }
  }
  return true;
}

}  // namespace

std::shared_ptr<const void> mapPlaybackCacheFile(const std::filesystem::path& path,
    std::size_t& length) {
  length = 0;
  const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return {};
  LARGE_INTEGER size{};
  const HANDLE mapping = GetFileSizeEx(file, &size) && size.QuadPart > 0
    && static_cast<std::uint64_t>(size.QuadPart) <= SIZE_MAX
    ? CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr) : nullptr;
  CloseHandle(file);
  if (!mapping) return {};
  const void* view = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
  CloseHandle(mapping);
  if (!view) return {};
  length = static_cast<std::size_t>(size.QuadPart);
  return std::shared_ptr<const void>(view, unmapArchive);
}

std::shared_ptr<const void> mapEntityArchiveBytes(const ArchivedEntityStates& archive,
    std::uint32_t& length) {
  auto mapped = mapArchive(archive);
  length = mapped ? archive.size : 0u;
  return mapped;
}

std::shared_ptr<const ArchivedEntityStates> restoreEntityArchive(
    std::shared_ptr<const void> bytes, std::uint32_t length) {
  if (!bytes || length == 0 || length > kMaxArchivedEntityBytes) return {};
  auto archive = std::make_shared<ArchivedEntityStates>();
  archive->cachedBytes = std::move(bytes);
  archive->size = length;
  return archive;
}

void initializeRestoredEntityArchives(DemoNetworkSummary& summary) {
  summary.archivedEntityStateCache = std::make_shared<ArchivedEntityStateCache>();
}

std::size_t spillLiveEntityCheckpoints(DemoNetworkSummary& summary) {
  if (!summary.entityHistoryLimits.archiveOnDisk || summary.entityHistoryCheckpoints.empty()) return 0;
  if (!summary.archivedEntityStateCache) {
    summary.archivedEntityStateCache = std::make_shared<ArchivedEntityStateCache>();
  }
  std::size_t spilled = 0;
  for (auto& checkpoint : summary.entityHistoryCheckpoints) {
    if (checkpoint.diskStates || (checkpoint.states.empty() && checkpoint.sharedStates.empty())) continue;
    checkpoint.diskStates = writeArchivedStates(checkpoint, &summary.lastArchivedSlotBlobs,
        summary.archivedEntityStateCache.get());
    if (checkpoint.diskStates) {
      releaseCheckpointStates(checkpoint);
      ++spilled;
    }
  }
  if (summary.archivedEntityStateCache && summary.archivedEntityStateCache->arena) {
    summary.archivedEntityStateCache->arena->flush();
  }
  std::vector<std::shared_ptr<const EntityState>>{}.swap(summary.entityCowStates);
  std::vector<std::uint8_t>{}.swap(summary.entityCowDirty);
  decltype(summary.lastArchivedSlotBlobs){}.swap(summary.lastArchivedSlotBlobs);
  decltype(summary.entitySlotPropCaches){}.swap(summary.entitySlotPropCaches);
  return spilled;
}

bool EntitySnapshotReplay::prefetchNextArchive(const DemoNetworkSummary& summary, std::int32_t tick) {
  constexpr std::int32_t leadTicks = 96;
  const auto* current = findExactArchiveAt(summary, tick);
  if (!current || current->lastTick - tick > leadTicks) return false;
  const auto* next = current + 1;
  if (next == summary.archivedEntityHistory.data() + summary.archivedEntityHistory.size()
      || !next->base.diskStates || !next->deltas || next->base.tick - tick > leadTicks + 1
      || prefetchedArchive_.lock() == next->base.diskStates) return false;
  if (prefetchedStates_.valid()) {
    if (prefetchedStates_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
    prefetchedStates_ = {};
  }
  const auto archive = next->base.diskStates;
  try {
    prefetchedStates_ = std::async(std::launch::async, [archive, deltas = next->deltas] {
      PrefetchedWindow window;
      window.deltas = mapArchive(*deltas);
      if (window.deltas && readArchivedStates(*archive, window.states)) {
        window.fields.build(window.states);
        // Bound the extra decoded storage so dense teamfight windows prefetch off-thread
        // instead of falling back to synchronous ArchiveReader work on the render thread.
        constexpr std::size_t kMaxPrefetchBytes = 32u * 1024u * 1024u;
        if (deltas->size <= kMaxPrefetchBytes) {
          ArchiveReader reader{static_cast<const std::uint8_t*>(window.deltas.get()), deltas->size};
          while (window.events.size() < 262144u) {
            EntityHistoryEvent event;
            if (!reader.read(&event.tick, sizeof(event.tick))) break;
            if (event.tick == -1 && reader.remaining == 0) return window;
            if (event.tick < 0 || !readArchivedDelta(reader, event)) break;
            window.events.push_back(std::move(event));
          }
          window.events.clear();
        }
      }
      return window;
    });
  } catch (const std::system_error&) {
    return false;
  }
  prefetchedArchive_ = archive;
  return true;
}

EntitySnapshotQueryStatus EntitySnapshotReplay::read(
    const DemoNetworkSummary& summary, std::int32_t tick,
    std::int32_t* resolvedTick, std::vector<std::uint8_t>* dormantByIndex,
    EntityReplayChanges* changes) {
  usedPrefetchedArchive_ = false;
  if (changes) changes->incremental = false;
  if (prefetchedArchive_.expired() && prefetchedStates_.valid()
      && prefetchedStates_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
    prefetchedStates_ = {};
  }
  const auto restorePose = [&] {
    for (auto it = poseEdits_.rbegin(); it != poseEdits_.rend(); ++it) {
      it->slot->intValue = it->intValue;
      it->slot->x = it->x;
      it->slot->y = it->y;
      it->slot->z = it->z;
    }
    poseEdits_.clear();
  };
  if (const auto* retained = findExactArchiveAt(summary, tick)) {
    const bool sameWindow = deltaMapping_ && deltaArchive_.lock() == retained->deltas;
    const bool reuseWindow = sameWindow && tick >= deltaTick_;
    if (!reuseWindow) {
      clearSlotPropPtrs();
      poseEdits_.clear();
      deltaOffset_ = 0;
      decodedEventIndex_ = 0;
      if (!sameWindow) decodedEvents_.clear();
      dormant_ = retained->base.dormantByIndex;
      dormant_.resize(2048u, 0u);
      if (prefetchedArchive_.lock() == retained->base.diskStates && prefetchedStates_.valid()
          && prefetchedStates_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        try {
          auto decoded = prefetchedStates_.get();
          if (decoded.deltas && !decoded.states.empty()) {
            states_.swap(decoded.states);
            deltaMapping_ = std::move(decoded.deltas);
            decodedEvents_ = std::move(decoded.events);
            usedPrefetchedArchive_ = true;
            if (changes && changes->prefetchedFields) {
              *changes->prefetchedFields = std::move(decoded.fields);
            }
          }
        } catch (const std::exception&) {
          // The synchronous read below is still authoritative after a failed prefetch.
        }
      }
      if (!sameWindow && !usedPrefetchedArchive_) deltaMapping_ = mapArchive(*retained->deltas);
      if (!deltaMapping_ || (!usedPrefetchedArchive_ && !readArchivedStates(*retained->base.diskStates, states_))) {
        clear();
        if (dormantByIndex) dormantByIndex->clear();
        return EntitySnapshotQueryStatus::Gap;
      }
      archive_ = retained->base.diskStates;
      deltaArchive_ = retained->deltas;
    } else {
      restorePose();
    }
    const bool trackChanges = changes
      && (reuseWindow || (usedPrefetchedArchive_ && changes->prefetchedFields));
    if (trackChanges) changes->slots.fill(0);
    std::string keyScratch;
    const auto apply = [&](const EntityHistoryEvent& event) {
      if (event.removed || event.fullState || event.dormant || event.entityIndex >= slotPropPtrs_.size()) {
        if (event.entityIndex < slotPropPtrs_.size() && (event.removed || event.fullState)) {
          slotPropPtrs_[event.entityIndex].classId = -1;
          slotPropPtrs_[event.entityIndex].ptrs.clear();
        }
        if (!applyHistoryEvent(summary, event, states_, &dormant_, keyScratch)) return false;
        if (trackChanges) changes->slots[event.entityIndex] = 1;
        return true;
      }
      if (event.entityIndex >= states_.size()) states_.resize(2048u);
      auto& target = states_[event.entityIndex];
      if (event.entityIndex < dormant_.size()) dormant_[event.entityIndex] = 0u;
      const auto* table = event.classId >= 0
        ? tableForClass(summary, static_cast<std::uint32_t>(event.classId)) : nullptr;
      auto& cache = slotPropPtrs_[event.entityIndex];
      if (cache.classId != event.classId) {
        cache.classId = event.classId;
        cache.ptrs.clear();
      }
      if (table && cache.ptrs.size() < table->flattenedProps.size()) {
        cache.ptrs.resize(table->flattenedProps.size(), nullptr);
      }
      for (const auto& change : event.changes) {
        if (!table || change.propIndex >= table->flattenedProps.size()) return false;
        EntityPropertyValue* ptr = cache.ptrs[change.propIndex];
        if (ptr != nullptr) {
          *ptr = change.value;
        } else {
          const auto& prop = table->flattenedProps[change.propIndex];
          const auto& key = prop.fullName.empty() ? entityPropertyKey(prop, keyScratch) : prop.fullName;
          auto [it, inserted] = target.properties.insert_or_assign(key, change.value);
          (void)inserted;
          cache.ptrs[change.propIndex] = &it->second;
        }
      }
      if (trackChanges) changes->slots[event.entityIndex] = 1;
      return true;
    };
    const auto fail = [&] {
      clear();
      if (dormantByIndex) dormantByIndex->clear();
      return EntitySnapshotQueryStatus::Gap;
    };
    while (decodedEventIndex_ < decodedEvents_.size()
           && decodedEvents_[decodedEventIndex_].tick <= tick) {
      if (!apply(decodedEvents_[decodedEventIndex_++])) return fail();
    }
    if (decodedEvents_.empty()) {
      ArchiveReader reader{static_cast<const std::uint8_t*>(deltaMapping_.get()) + deltaOffset_,
      retained->deltas->size - deltaOffset_};
      for (;;) {
        EntityHistoryEvent event;
        if (!reader.read(&event.tick, sizeof(event.tick))
            || (event.tick == -1 && reader.remaining != 0)) return fail();
        if (event.tick == -1 || event.tick > tick) break;
        if (!readArchivedDelta(reader, event) || !apply(event)) return fail();
        deltaOffset_ = retained->deltas->size - reader.remaining;
      }
    }
    deltaTick_ = tick;
    if (changes) changes->incremental = trackChanges;
    if (resolvedTick) *resolvedTick = tick;
    if (dormantByIndex && (dormantByIndex->size() != dormant_.size() || std::memcmp(dormantByIndex->data(), dormant_.data(), dormant_.size()) != 0)) *dormantByIndex = dormant_;
    return EntitySnapshotQueryStatus::Available;
  }
  if (deltaMapping_) {
    archive_.reset();
    deltaArchive_.reset();
    deltaMapping_.reset();
    decodedEvents_.clear();
    poseEdits_.clear();
  }
  const auto* checkpoint = !summary.entityHistoryHasGap && !tickUsesLiveHistory(summary, tick)
    ? findArchiveAt(summary, tick) : nullptr;
  if (!checkpoint || !checkpoint->diskStates) {
    archive_.reset();
    // Incremental O(1) stepping for live-history tail so large POV seeks into
    // the live tail do not deep-copy the checkpoint and replay every packet on
    // every single frame.
    if (!summary.entityHistoryHasGap && !summary.entityHistoryCheckpoints.empty()
        && tick >= summary.entityHistoryCheckpoints.front().tick) {
      const auto cpIt = std::upper_bound(
          summary.entityHistoryCheckpoints.begin(), summary.entityHistoryCheckpoints.end(), tick,
          [](std::int32_t value, const EntityHistoryCheckpoint& item) { return value < item.tick; });
      if (cpIt != summary.entityHistoryCheckpoints.begin()) {
        const auto& base = *std::prev(cpIt);
        const bool canStepLive = liveValid_
          && liveBaseCheckpointTick_ == base.tick
          && tick >= liveTick_
          && livePacketIndex_ <= summary.entityHistoryPackets.size();
        if (changes != nullptr) {
          changes->slots.fill(0);
          changes->incremental = canStepLive;
        }
        if (canStepLive) {
          restorePose();
        } else {
          poseEdits_.clear();
          states_.clear();
          if (base.diskStates) {
            auto& cache = *summary.archivedEntityStateCache;
            const std::lock_guard<std::mutex> lock(cache.mutex);
            if (!loadCachedStates(cache, base.diskStates)) {
              liveValid_ = false;
              if (dormantByIndex) dormantByIndex->clear();
              return EntitySnapshotQueryStatus::Gap;
            }
            states_ = cache.states;
          } else {
            copyCheckpointStates(base, states_);
          }
          dormant_ = base.dormantByIndex;
          if (dormant_.size() < 2048u) dormant_.resize(2048u, 0u);
          livePacketIndex_ = 0;
          while (livePacketIndex_ < summary.entityHistoryPackets.size()
              && summary.entityHistoryPackets[livePacketIndex_].packetOrdinal <= base.packetOrdinal) {
            ++livePacketIndex_;
          }
          liveBaseCheckpointTick_ = base.tick;
          liveTick_ = base.tick;
          liveValid_ = true;
        }
        std::string keyScratch;
        bool gapHit = false;
        while (livePacketIndex_ < summary.entityHistoryPackets.size()
            && summary.entityHistoryPackets[livePacketIndex_].tick <= tick) {
          const auto& packet = summary.entityHistoryPackets[livePacketIndex_];
          if (packet.packetOrdinal <= base.packetOrdinal) {
            ++livePacketIndex_;
            continue;
          }
          const std::size_t end = packet.firstEvent + packet.eventCount;
          if (end > summary.entityHistoryEvents.size()) {
            gapHit = true;
            break;
          }
          for (std::size_t i = packet.firstEvent; i < end; ++i) {
            const auto& event = summary.entityHistoryEvents[i];
            if (!applyHistoryEvent(summary, event, states_, &dormant_, keyScratch)) {
              gapHit = true;
              break;
            }
            if (canStepLive && changes != nullptr && event.entityIndex < changes->slots.size()) {
              changes->slots[event.entityIndex] = 1;
            }
          }
          if (gapHit) break;
          ++livePacketIndex_;
        }
        if (gapHit) {
          liveValid_ = false;
          if (dormantByIndex) dormantByIndex->clear();
          return EntitySnapshotQueryStatus::Gap;
        }
        liveTick_ = tick;
        const bool pastLastRecordedTick =
          summary.entityHistoryLastTick >= 0 && tick > summary.entityHistoryLastTick;
        if (resolvedTick) *resolvedTick = pastLastRecordedTick ? summary.entityHistoryLastTick : tick;
        if (dormantByIndex && (dormantByIndex->size() != dormant_.size() || std::memcmp(dormantByIndex->data(), dormant_.data(), dormant_.size()) != 0)) *dormantByIndex = dormant_;
        return pastLastRecordedTick ? EntitySnapshotQueryStatus::Checkpoint
                                    : EntitySnapshotQueryStatus::Available;
      }
    }
    liveValid_ = false;
    poseEdits_.clear();
    return queryEntitySnapshotAtOrBeforeTick(summary, tick, states_, resolvedTick, dormantByIndex);
  }
  liveValid_ = false;

  if (archive_.lock() == checkpoint->diskStates) {
    restorePose();
  } else {
    poseEdits_.clear();
    states_.clear();
    archive_.reset();
    bool reused = false;
    if (summary.archivedEntityStateCache) {
      auto& cache = *summary.archivedEntityStateCache;
      const std::lock_guard<std::mutex> lock(cache.mutex);
      if (cache.file.lock() == checkpoint->diskStates) {
        states_.swap(cache.states);
        reused = true;
      }
      // The playback snapshot now owns its decode. Release any copy left
      // behind by a stateless lookup during import.
      std::vector<EntityState>{}.swap(cache.states);
      cache.file.reset();
    }
    if (!reused && !readArchivedStates(*checkpoint->diskStates, states_)) {
      if (dormantByIndex) dormantByIndex->clear();
      return EntitySnapshotQueryStatus::Gap;
    }
    archive_ = checkpoint->diskStates;
  }
  poseEdits_.clear();
  if (resolvedTick) *resolvedTick = checkpoint->tick;
  if (dormantByIndex) *dormantByIndex = checkpoint->dormantByIndex;
  return EntitySnapshotQueryStatus::Checkpoint;
}

void EntitySnapshotReplay::clear() {
  clearSlotPropPtrs();
  prefetchedArchive_.reset();
  if (prefetchedStates_.valid()
      && prefetchedStates_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
    prefetchedStates_ = {};
  }
  usedPrefetchedArchive_ = false;
  poseEdits_.clear();
  archive_.reset();
  deltaArchive_.reset();
  deltaMapping_.reset();
  dormant_.clear();
  decodedEvents_.clear();
  decodedEventIndex_ = 0;
  deltaOffset_ = 0;
  deltaTick_ = -1;
  liveBaseCheckpointTick_ = -1;
  livePacketIndex_ = 0;
  liveTick_ = -1;
  liveValid_ = false;
  states_.clear();
}

void EntitySnapshotReplay::applyPose(std::size_t slot, const float origin[3], bool hasOrigin,
    const float angles[3], bool hasAngles) {
  applyInterpolatedPose(states_[slot], origin, hasOrigin, angles, hasAngles,
      (archive_.expired() && !liveValid_) ? nullptr : &poseEdits_);
}

namespace {
bool isDestructibleBuildingClass(const DemoNetworkSummary& summary, std::int32_t classIdRaw) {
  if (classIdRaw < 0) return false;
  const auto classId = static_cast<std::size_t>(classIdRaw);
  if (classId >= summary.serverClassSchemas.size()) return false;
  const auto& type = summary.serverClassSchemas[classId].name;
  return type == "CObjectSentrygun" || type == "CObjectDispenser"
      || type == "CObjectTeleporter" || type == "CObjectSapper";
}
}  // namespace

void resolveArchivedBuildingWorldMatrices(const DemoNetworkSummary& summary,
    std::vector<ArchivedBuildingQuery>& queries) {
  if (queries.empty()) return;
  if (summary.archivedEntityStateCache && summary.archivedEntityStateCache->arena) {
    if (!summary.archivedEntityStateCache->arena->flush()) {
      for (auto& q : queries) { q.resolved = false; q.fallbackNeeded = true; }
      return;
    }
  }
  struct ArchiveBatch {
    const ArchivedEntityHistory* retained = nullptr;
    std::vector<std::size_t> indices;
  };
  std::unordered_map<const ArchivedEntityHistory*, std::size_t> batchByRetained;
  std::vector<ArchiveBatch> batches;
  batchByRetained.reserve(queries.size());
  for (std::size_t i = 0; i < queries.size(); ++i) {
    queries[i].resolved = false;
    queries[i].fallbackNeeded = false;
    const ArchivedEntityHistory* retained = findExactArchiveAt(summary, queries[i].tick);
    if (!retained || !retained->base.diskStates || !retained->deltas
        || queries[i].entityIndex >= 2048u) {
      queries[i].fallbackNeeded = true;
      continue;
    }
    auto [it, inserted] = batchByRetained.emplace(retained, batches.size());
    if (inserted) batches.push_back({retained, {}});
    batches[it->second].indices.push_back(i);
  }
  auto processBatch = [&](ArchiveBatch& batch) {
    const auto* retained = batch.retained;
    auto& indices = batch.indices;
    std::sort(indices.begin(), indices.end(), [&](std::size_t a, std::size_t b) {
      return queries[a].tick < queries[b].tick;
    });
    const auto baseMap = mapArchive(*retained->base.diskStates);
    const auto deltaMap = mapArchive(*retained->deltas);
    if (!baseMap || !deltaMap) {
      for (std::size_t idx : indices) queries[idx].fallbackNeeded = true;
      return;
    }
    ArchiveReader baseReader{static_cast<const std::uint8_t*>(baseMap.get()), retained->base.diskStates->size};
    std::uint32_t slotCount = 0;
    if (!baseReader.read(&slotCount, sizeof(slotCount)) || slotCount > 2048u) {
      for (std::size_t idx : indices) queries[idx].fallbackNeeded = true;
      return;
    }
    std::array<std::uint8_t, 2048> wanted{};
    std::uint16_t maxWanted = 0;
    for (std::size_t idx : indices) {
      const auto slot = queries[idx].entityIndex;
      wanted[slot] = 1u;
      if (slot > maxWanted) maxWanted = slot;
    }
    std::vector<EntityState> states(slotCount);
    bool baseOk = true;
    for (std::uint32_t slot = 0; slot < slotCount && slot <= maxWanted; ++slot) {
      if (wanted[slot]) {
        if (!readArchiveState(baseReader, states[slot])) { baseOk = false; break; }
      } else {
        if (!skipArchiveState(baseReader)) { baseOk = false; break; }
      }
    }
    if (!baseOk) {
      for (std::size_t idx : indices) queries[idx].fallbackNeeded = true;
      return;
    }

    const auto evaluateQuery = [&](ArchivedBuildingQuery& q) {
      const auto slot = q.entityIndex;
      if (slot >= states.size() || !isDestructibleBuildingClass(summary, states[slot].classId)) return;
      const auto* moveParent = findPropertyCandidate(states[slot], "m_hMoveParent");
      if (moveParent && moveParent->type == SendPropType::Int) {
        const auto raw = static_cast<std::uint32_t>(moveParent->intValue);
        const auto parentSlot = static_cast<std::uint16_t>(raw & 0x7ffu);
        if (raw != 0xffffffffu && parentSlot != 0x7ffu && parentSlot != slot && !wanted[parentSlot]) {
          q.resolved = resolveArchivedBuildingWorldMatrix(summary, q.tick, q.entityIndex, q.world, &q.fallbackNeeded);
          return;
        }
      }
      std::string reason;
      q.resolved = resolveEntityWorldMatrix(states, slot, q.world, reason);
    };

    const std::int32_t maxTick = queries[indices.back()].tick;
    ArchiveReader deltaReader{static_cast<const std::uint8_t*>(deltaMap.get()), retained->deltas->size};
    std::string keyScratch;
    std::size_t cursor = 0;
    bool deltaOk = true;
    while (deltaReader.remaining > 0 && cursor < indices.size()) {
      std::int32_t deltaTick = -1;
      if (!deltaReader.read(&deltaTick, sizeof(deltaTick))) { deltaOk = false; break; }
      while (cursor < indices.size() && (deltaTick < 0 || deltaTick > queries[indices[cursor]].tick)) {
        evaluateQuery(queries[indices[cursor++]]);
      }
      if (cursor >= indices.size() || deltaTick < 0 || deltaTick > maxTick) break;
      std::uint16_t idx = 0;
      std::uint8_t flags = 0;
      if (!deltaReader.read(&idx, sizeof(idx)) || idx >= 2048u
          || !deltaReader.read(&flags, sizeof(flags))) { deltaOk = false; break; }
      if (wanted[idx]) {
        EntityHistoryEvent ev;
        ev.entityIndex = idx;
        ev.removed = (flags & 1u) != 0;
        ev.dormant = (flags & 2u) != 0;
        ev.fullState = (flags & 4u) != 0;
        if (!ev.removed && !ev.dormant) {
          if (ev.fullState) {
            if (!readArchiveState(deltaReader, ev.state.emplace())) { deltaOk = false; break; }
          } else {
            std::uint32_t changes = 0;
            if (!deltaReader.read(&ev.classId, sizeof(ev.classId))
                || !deltaReader.read(&changes, sizeof(changes))
                || changes > deltaReader.remaining / (sizeof(std::uint32_t) + kArchivePropertyHeaderBytes)) {
              deltaOk = false; break;
            }
            ev.changes.resize(changes);
            for (auto& c : ev.changes) {
              if (!deltaReader.read(&c.propIndex, sizeof(c.propIndex))
                  || !readArchiveProperty(deltaReader, c.value)) { deltaOk = false; break; }
            }
            if (!deltaOk) break;
          }
        }
        if (!applyHistoryEvent(summary, ev, states, nullptr, keyScratch)) { deltaOk = false; break; }
      } else {
        if (!skipArchivedDelta(deltaReader, flags)) { deltaOk = false; break; }
      }
    }
    if (!deltaOk) {
      for (std::size_t i = cursor; i < indices.size(); ++i) queries[indices[i]].fallbackNeeded = true;
    } else {
      while (cursor < indices.size()) evaluateQuery(queries[indices[cursor++]]);
    }
  };
  const unsigned hw = std::thread::hardware_concurrency();
  const std::size_t workers = std::min<std::size_t>(
      batches.size(), std::clamp<std::size_t>(hw == 0 ? 4u : hw, 2u, 6u));
  if (workers <= 1) {
    for (auto& batch : batches) processBatch(batch);
    return;
  }
  std::atomic<std::size_t> cursor{0};
  auto runWork = [&]() {
    while (true) {
      const std::size_t idx = cursor.fetch_add(1, std::memory_order_relaxed);
      if (idx >= batches.size()) break;
      processBatch(batches[idx]);
    }
  };
  std::vector<std::future<void>> tasks;
  tasks.reserve(workers - 1);
  for (std::size_t w = 1; w < workers; ++w) tasks.push_back(std::async(std::launch::async, runWork));
  runWork();
  for (auto& task : tasks) task.get();
}

bool resolveArchivedBuildingWorldMatrix(const DemoNetworkSummary& summary,
    std::int32_t tick, std::uint16_t entityIndex, std::array<float, 12>& outWorld,
    bool* fallbackNeeded) {
  if (fallbackNeeded) *fallbackNeeded = false;
  const ArchivedEntityHistory* retained = findExactArchiveAt(summary, tick);
  if (!retained || !retained->base.diskStates || !retained->deltas) {
    if (fallbackNeeded) *fallbackNeeded = true;
    return false;
  }
  const auto loadSparseSlots = [&](const std::vector<std::uint16_t>& wanted,
      std::vector<EntityState>& states) -> bool {
    const auto baseMap = mapArchive(*retained->base.diskStates);
    const auto deltaMap = mapArchive(*retained->deltas);
    if (!baseMap || !deltaMap) return false;
    ArchiveReader baseReader{static_cast<const std::uint8_t*>(baseMap.get()), retained->base.diskStates->size};
    std::uint32_t slotCount = 0;
    if (!baseReader.read(&slotCount, sizeof(slotCount)) || slotCount > 2048u) return false;
    states.assign(slotCount, EntityState{});
    const auto isWanted = [&](std::uint16_t slot) {
      return std::find(wanted.begin(), wanted.end(), slot) != wanted.end();
    };
    const std::uint16_t maxWanted = wanted.empty() ? 0u : *std::max_element(wanted.begin(), wanted.end());
    for (std::uint32_t slot = 0; slot < slotCount && slot <= maxWanted; ++slot) {
      if (isWanted(static_cast<std::uint16_t>(slot))) {
        if (!readArchiveState(baseReader, states[slot])) return false;
      } else {
        if (!skipArchiveState(baseReader)) return false;
      }
    }
    ArchiveReader deltaReader{static_cast<const std::uint8_t*>(deltaMap.get()), retained->deltas->size};
    std::string keyScratch;
    while (deltaReader.remaining > 0) {
      std::int32_t deltaTick = -1;
      if (!deltaReader.read(&deltaTick, sizeof(deltaTick))) return false;
      if (deltaTick < 0 || deltaTick > tick) break;
      std::uint16_t idx = 0;
      std::uint8_t flags = 0;
      if (!deltaReader.read(&idx, sizeof(idx)) || idx >= 2048u
          || !deltaReader.read(&flags, sizeof(flags))) return false;
      if (isWanted(idx)) {
        EntityHistoryEvent ev;
        ev.entityIndex = idx;
        ev.removed = (flags & 1u) != 0;
        ev.dormant = (flags & 2u) != 0;
        ev.fullState = (flags & 4u) != 0;
        if (!ev.removed && !ev.dormant) {
          if (ev.fullState) {
            if (!readArchiveState(deltaReader, ev.state.emplace())) return false;
          } else {
            std::uint32_t changes = 0;
            if (!deltaReader.read(&ev.classId, sizeof(ev.classId))
                || !deltaReader.read(&changes, sizeof(changes))
                || changes > deltaReader.remaining / (sizeof(std::uint32_t) + kArchivePropertyHeaderBytes)) return false;
            ev.changes.resize(changes);
            for (auto& c : ev.changes) {
              if (!deltaReader.read(&c.propIndex, sizeof(c.propIndex))
                  || !readArchiveProperty(deltaReader, c.value)) return false;
            }
          }
        }
        if (!applyHistoryEvent(summary, ev, states, nullptr, keyScratch)) return false;
      } else {
        if (!skipArchivedDelta(deltaReader, flags)) return false;
      }
    }
    return true;
  };
  std::vector<EntityState> sparseStates;
  if (!loadSparseSlots({entityIndex}, sparseStates)) {
    if (fallbackNeeded) *fallbackNeeded = true;
    return false;
  }
  if (entityIndex >= sparseStates.size() || sparseStates[entityIndex].classId < 0) return false;
  const auto classId = static_cast<std::size_t>(sparseStates[entityIndex].classId);
  if (classId >= summary.serverClassSchemas.size()) return false;
  const auto& type = summary.serverClassSchemas[classId].name;
  if (type != "CObjectSentrygun" && type != "CObjectDispenser"
      && type != "CObjectTeleporter" && type != "CObjectSapper") return false;
  const auto* moveParent = findPropertyCandidate(sparseStates[entityIndex], "m_hMoveParent");
  if (moveParent && moveParent->type == SendPropType::Int) {
    const auto raw = static_cast<std::uint32_t>(moveParent->intValue);
    const auto parentSlot = static_cast<std::uint16_t>(raw & 0x7ffu);
    if (raw != 0xffffffffu && parentSlot != 0x7ffu && parentSlot != entityIndex) {
      if (!loadSparseSlots({entityIndex, parentSlot}, sparseStates)) {
        if (fallbackNeeded) *fallbackNeeded = true;
        return false;
      }
    }
  }
  std::string reason;
  return resolveEntityWorldMatrix(sparseStates, entityIndex, outWorld, reason);
}

EntitySnapshotQueryStatus queryEntitySnapshotAtOrBeforeTick(
    const DemoNetworkSummary& summary, std::int32_t tick, std::vector<EntityState>& states,
    std::int32_t* resolvedTick, std::vector<std::uint8_t>* dormantByIndex) {
  return queryEntitySnapshotAtOrBeforeTick(
      summary, tick, states, resolvedTick, dormantByIndex, -1, nullptr);
}

EntitySnapshotQueryStatus queryEntitySnapshotAtOrBeforeTick(
    const DemoNetworkSummary& summary, std::int32_t tick, std::vector<EntityState>& states,
    std::int32_t* resolvedTick, std::vector<std::uint8_t>* dormantByIndex,
    std::int32_t previousCheckpointTick, const std::vector<std::size_t>* editedSlots) {
  if (dormantByIndex) dormantByIndex->clear();
  if (findExactArchiveAt(summary, tick)) {
    EntitySnapshotReplay replay;
    const auto status = replay.read(summary, tick, resolvedTick, dormantByIndex);
    states = replay.states();
    return status;
  }
  if (summary.entityHistoryHasGap) {
    // D-29 fallback, in place of the unconditional Gap this used to return.
    // The history-based reference is unusable, so answer from the protocol's
    // per-entity dual-slot baseline instead: the newest slot written at or
    // before the requested tick. This is the same state Source's client keeps
    // as its delta reference across a flush ([S] engine/cl_ents_parse.cpp:354,
    // engine/baseclientstate.cpp:1633-1697; [DA] demo/parser/state.rs:44,
    // :174-198 get_baseline, :288-317 update).
    // The answer is a Checkpoint by construction: the slot carries the state at
    // the tick it was written, which is why `resolvedTick` reports that tick and
    // not the requested one. It is baseline memory, not a live directory --
    // Source only rewrites a slot entry on a later Enter or copy, so an entity
    // deleted after the slot was written can still be present here.
    std::int32_t slot = -1;
    for (std::int32_t candidate = 0; candidate < 2; ++candidate) {
      const std::int32_t slotTick = summary.entityBaselineSlotTick[candidate];
      if (slotTick < 0 || slotTick > tick) continue;
      if (slot < 0 || slotTick > summary.entityBaselineSlotTick[slot]) slot = candidate;
    }
    if (slot >= 0) {
      const auto& slotStates = summary.entityBaselineSlots[slot];
      states.assign(std::max<std::size_t>(2048u, slotStates.size()), EntityState{});
      for (std::size_t entityIndex = 0; entityIndex < slotStates.size(); ++entityIndex) {
        if (slotStates[entityIndex]) states[entityIndex] = *slotStates[entityIndex];
      }
      if (resolvedTick) *resolvedTick = summary.entityBaselineSlotTick[slot];
      // The slots do not carry PVS residency, so an all-resident bitmap is the
      // honest reading here: "this snapshot does not know about dormancy".
      if (dormantByIndex) {
        if (summary.entityPvsSpansBuilt) {
          dormantByIndex->assign(states.size(), 0u);
          for (std::size_t s = 0; s < states.size(); ++s) {
            if (!isEntityInPvsAtTick(summary, s, summary.entityBaselineSlotTick[slot])) {
              (*dormantByIndex)[s] = 1u;
            }
          }
        } else {
          dormantByIndex->assign(states.size(), 0u);
        }
      }
      return EntitySnapshotQueryStatus::Checkpoint;
    }
    return EntitySnapshotQueryStatus::Gap;
  }
  if (!tickUsesLiveHistory(summary, tick)) {
    if (summary.entityHistoryArchive.empty() && summary.entityHistoryCheckpoints.empty()) {
      return EntitySnapshotQueryStatus::NoHistory;
    }
    if (const auto* archived = findArchiveAt(summary, tick)) {
      const auto& fallback = *archived;
      // A Checkpoint answer is stale by construction: it is the newest archived
      // snapshot at or before the query tick, not the query tick itself. The
      // caller gets the tick it actually came from so the staleness is a reading
      // rather than an inference from the archive's tick list.
      if (fallback.diskStates) {
        auto& cache = *summary.archivedEntityStateCache;
        const std::lock_guard<std::mutex> lock(cache.mutex);
        if (!loadCachedStates(cache, fallback.diskStates)) {
          states.clear();
          return EntitySnapshotQueryStatus::Gap;
        }
        if (editedSlots && previousCheckpointTick == fallback.tick && states.size() == cache.states.size()
            && std::all_of(editedSlots->begin(), editedSlots->end(),
                [&](std::size_t slot) { return slot < states.size(); })) {
          for (const std::size_t slot : *editedSlots) states[slot] = cache.states[slot];
        } else {
          states = cache.states;
        }
      } else {
        copyCheckpointStates(fallback, states);
      }
      if (resolvedTick) *resolvedTick = fallback.tick;
      if (dormantByIndex) *dormantByIndex = fallback.dormantByIndex;
      return EntitySnapshotQueryStatus::Checkpoint;
    }
    return summary.entityHistoryGapEvents > 0
        ? EntitySnapshotQueryStatus::Gap
        : EntitySnapshotQueryStatus::TickBeforeHistory;
  }
  const auto checkpoint = std::upper_bound(
      summary.entityHistoryCheckpoints.begin(), summary.entityHistoryCheckpoints.end(), tick,
      [](std::int32_t value, const EntityHistoryCheckpoint& item) { return value < item.tick; });
  if (checkpoint == summary.entityHistoryCheckpoints.begin()) return EntitySnapshotQueryStatus::TickBeforeHistory;
  const auto& base = *std::prev(checkpoint);
  if (base.diskStates) {
    auto& cache = *summary.archivedEntityStateCache;
    const std::lock_guard<std::mutex> lock(cache.mutex);
    if (!loadCachedStates(cache, base.diskStates)) {
      states.clear();
      return EntitySnapshotQueryStatus::Gap;
    }
    states = cache.states;
  } else {
    copyCheckpointStates(base, states);
  }
  // Replayed through `tick` exactly -- unless `tick` is past the last packet the
  // demo records. There is no packet left to apply, so the newest state available
  // IS the stream's high-water mark and that is what the answer must name.
  const bool pastLastRecordedTick =
      summary.entityHistoryLastTick >= 0 && tick > summary.entityHistoryLastTick;
  if (resolvedTick) *resolvedTick = pastLastRecordedTick ? summary.entityHistoryLastTick : tick;
  if (dormantByIndex) {
    *dormantByIndex = base.dormantByIndex;
    if (dormantByIndex->size() < 2048u) dormantByIndex->resize(2048u, 0u);
  }
  std::string keyScratch;
  for (const auto& packet : summary.entityHistoryPackets) {
    if (packet.packetOrdinal <= base.packetOrdinal || packet.tick > tick) continue;
    // History events contain the complete post-update state for every changed
    // entity. The live decoder applies deltas in stream order, so replaying a
    // retained window does not require retaining the packet named by
    // deltaFrom (that reference may intentionally point outside the bounded
    // history window).
    const std::size_t end = packet.firstEvent + packet.eventCount;
    if (end > summary.entityHistoryEvents.size()) {
      if (dormantByIndex) dormantByIndex->clear();
      return EntitySnapshotQueryStatus::Gap;
    }
    for (std::size_t i = packet.firstEvent; i < end; ++i) {
      const auto& event = summary.entityHistoryEvents[i];
      if (!applyHistoryEvent(summary, event, states, dormantByIndex, keyScratch)) {
        if (dormantByIndex) dormantByIndex->clear();
        return EntitySnapshotQueryStatus::Gap;
      }
    }
  }
  // T-28: "nothing left to apply" is not "exact at the requested tick". Returning
  // Available here was the past-the-end lie: the state above is the state at
  // entityHistoryLastTick, yet the caller was told resolved == requested, so a
  // snapshot 15-42 s stale reported offsetAge 0 and every freshness check passed.
  // Checkpoint carries the tick the state really came from, which turns staleness
  // into a reading instead of an assumption.
  return pastLastRecordedTick ? EntitySnapshotQueryStatus::Checkpoint
                              : EntitySnapshotQueryStatus::Available;
}

bool findEntitySnapshotAtOrBeforeTick(const DemoNetworkSummary& summary, std::int32_t tick,
                                      std::vector<EntityState>& states) {
  const auto status = queryEntitySnapshotAtOrBeforeTick(summary, tick, states);
  return status == EntitySnapshotQueryStatus::Available || status == EntitySnapshotQueryStatus::Checkpoint;
}

void appendEntityHistoryPacket(DemoNetworkSummary& summary, std::int32_t tick, bool isDelta,
                               std::int32_t deltaFrom, std::vector<EntityHistoryEvent> events) {
  if (summary.entityCowDirty.size() < 2048u) {
    summary.entityCowStates.resize(2048u);
    summary.entityCowDirty.assign(2048u, 1u);
  } else {
    for (const auto& ev : events) {
      if (!ev.dormant && ev.entityIndex < summary.entityCowDirty.size()) {
        summary.entityCowDirty[ev.entityIndex] = 1u;
      }
    }
  }
  appendEntityHistory(summary, tick, isDelta, deltaFrom, std::move(events));
}

void forEachEntityHistoryEventInRange(
    const DemoNetworkSummary& summary,
    std::uint16_t maxEntityIndex,
    const std::function<void(const EntityHistoryEvent&)>& callback) {
  if (!callback || maxEntityIndex == 0u) return;
  if (!summary.archivedEntityHistory.empty()) {
    // Seed initial slot state from the earliest archived base checkpoint so the
    // first HP drop after match start has a baseline.
    const auto& firstBase = summary.archivedEntityHistory.front().base;
    if (firstBase.diskStates) {
      const auto baseMap = mapArchive(*firstBase.diskStates);
      if (baseMap) {
        ArchiveReader baseReader{static_cast<const std::uint8_t*>(baseMap.get()),
                                 firstBase.diskStates->size};
        std::uint32_t slotCount = 0;
        if (baseReader.read(&slotCount, sizeof(slotCount)) && slotCount <= 2048u) {
          for (std::uint32_t slot = 0; slot < slotCount && slot <= maxEntityIndex; ++slot) {
            EntityState st;
            if (!readArchiveState(baseReader, st)) break;
            if (slot == 0u || st.classId < 0) continue;
            EntityHistoryEvent ev;
            ev.tick = firstBase.tick;
            ev.entityIndex = static_cast<std::uint16_t>(slot);
            ev.classId = st.classId;
            ev.fullState = true;
            ev.state.emplace(std::move(st));
            callback(ev);
          }
        }
      }
    }
    for (const auto& window : summary.archivedEntityHistory) {
      if (!window.deltas) continue;
      const auto deltaMap = mapArchive(*window.deltas);
      if (!deltaMap) continue;
      ArchiveReader reader{static_cast<const std::uint8_t*>(deltaMap.get()), window.deltas->size};
      while (reader.remaining > 0) {
        std::int32_t deltaTick = -1;
        if (!reader.read(&deltaTick, sizeof(deltaTick))) break;
        if (deltaTick == -1 && reader.remaining == 0) break;
        if (deltaTick < 0) break;
        std::uint16_t idx = 0;
        std::uint8_t flags = 0;
        if (!reader.read(&idx, sizeof(idx)) || idx >= 2048u
            || !reader.read(&flags, sizeof(flags))) break;
        if (idx == 0u || idx > maxEntityIndex) {
          if (!skipArchivedDelta(reader, flags)) break;
          continue;
        }
        EntityHistoryEvent ev;
        ev.tick = deltaTick;
        ev.entityIndex = idx;
        ev.removed = (flags & 1u) != 0;
        ev.dormant = (flags & 2u) != 0;
        ev.fullState = (flags & 4u) != 0;
        if (!ev.removed && !ev.dormant) {
          if (ev.fullState) {
            if (!readArchiveState(reader, ev.state.emplace())) break;
            ev.classId = ev.state->classId;
          } else {
            std::uint32_t changes = 0;
            if (!reader.read(&ev.classId, sizeof(ev.classId))
                || !reader.read(&changes, sizeof(changes))
                || changes > reader.remaining / (sizeof(std::uint32_t) + kArchivePropertyHeaderBytes)) break;
            ev.changes.resize(changes);
            bool ok = true;
            for (auto& ch : ev.changes) {
              if (!reader.read(&ch.propIndex, sizeof(ch.propIndex))
                  || !readArchiveProperty(reader, ch.value)) { ok = false; break; }
            }
            if (!ok) break;
          }
        }
        callback(ev);
      }
    }
  } else if (!summary.entityHistoryCheckpoints.empty()) {
    // When nothing was spilled to archivedEntityHistory, seed from the earliest
    // live checkpoint so players alive before the first delta have a baseline.
    const auto& firstBase = summary.entityHistoryCheckpoints.front();
    const std::size_t maxSlots = std::max(firstBase.states.size(), firstBase.sharedStates.size());
    for (std::size_t slot = 1u; slot < maxSlots && slot <= maxEntityIndex; ++slot) {
      std::shared_ptr<const EntityState> shared =
        slot < firstBase.sharedStates.size() ? firstBase.sharedStates[slot] : nullptr;
      const EntityState* st = shared ? shared.get()
        : (slot < firstBase.states.size() ? &firstBase.states[slot] : nullptr);
      if (!st || st->classId < 0) continue;
      EntityHistoryEvent ev;
      ev.tick = firstBase.tick;
      ev.entityIndex = static_cast<std::uint16_t>(slot);
      ev.classId = st->classId;
      ev.fullState = true;
      ev.sharedState = shared ? std::move(shared) : nullptr;
      if (!ev.sharedState) ev.state.emplace(*st);
      callback(ev);
    }
  }
  for (const auto& ev : summary.entityHistoryEvents) {
    if (ev.entityIndex == 0u || ev.entityIndex > maxEntityIndex) continue;
    callback(ev);
  }
}

} // namespace tf2::native
