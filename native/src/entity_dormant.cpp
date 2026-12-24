#include "entity_dormant.h"

#include "entity_model.h"

#include <cstring>

namespace tf2::native {

namespace {

constexpr std::size_t kEntityDormantSlots = 2048u;

}  // namespace

void markEntityDormantResident(DemoNetworkSummary& summary, std::int32_t entityIndex) {
  // CA-01: the write path is opt-in. Disabled scans never allocate the bitmap or
  // touch counters/slots, which is what keeps them identical to 054fb628 even if
  // a caller skips the gate at the call site.
  if (!summary.entityDormantEnabled) return;
  if (entityIndex < 0 || static_cast<std::size_t>(entityIndex) >= kEntityDormantSlots) return;
  if (summary.entityDormant.size() < kEntityDormantSlots) {
    summary.entityDormant.assign(kEntityDormantSlots, 0u);
  }
  const std::size_t slot = static_cast<std::size_t>(entityIndex);
  if (summary.entityDormant[slot] != 0u) {
    summary.entityDormant[slot] = 0u;
    ++summary.entityDormantReturns;
  }
}

void markEntityDormantDeparted(DemoNetworkSummary& summary, std::int32_t entityIndex) {
  if (!summary.entityDormantEnabled) return;
  if (entityIndex < 0 || static_cast<std::size_t>(entityIndex) >= kEntityDormantSlots) return;
  if (summary.entityDormant.size() < kEntityDormantSlots) {
    summary.entityDormant.assign(kEntityDormantSlots, 0u);
  }
  const std::size_t slot = static_cast<std::size_t>(entityIndex);
  if (summary.entityDormant[slot] == 0u) {
    summary.entityDormant[slot] = 1u;
    ++summary.entityDormantDepartures;
  }
}

void clearEntityDormantSlot(DemoNetworkSummary& summary, std::int32_t entityIndex) {
  if (!summary.entityDormantEnabled) return;
  if (entityIndex < 0 || static_cast<std::size_t>(entityIndex) >= kEntityDormantSlots) return;
  const std::size_t slot = static_cast<std::size_t>(entityIndex);
  if (slot < summary.entityDormant.size()) {
    summary.entityDormant[slot] = 0u;
  }
}

void setEntityDormantEnabled(DemoNetworkSummary& summary, bool enabled) {
  summary.entityDormantEnabled = enabled;
}

EntityDormantStats summarizeEntityDormant(const DemoNetworkSummary& summary) {
  EntityDormantStats stats;
  stats.packetLeaves = summary.packetEntityLeaveCount;
  stats.departures = summary.entityDormantDepartures;
  stats.returns = summary.entityDormantReturns;
  for (const std::uint8_t bit : summary.entityDormant) {
    if (bit != 0u) ++stats.activeDormant;
  }
  stats.wiringSuspect = stats.packetLeaves > 0u && stats.departures == 0u;
  return stats;
}

bool entityDormantShouldDraw(const std::vector<std::uint8_t>& dormantByIndex,
                             std::size_t entityIndex) {
  if (entityIndex >= dormantByIndex.size()) return true;
  return dormantByIndex[entityIndex] == 0u;
}

EntityDormantSnapshot captureEntityDormantSnapshot(const DemoNetworkSummary& summary,
                                                   std::int32_t tick) {
  EntityDormantSnapshot snapshot;
  snapshot.tick = tick;
  if (summary.entityDormant.size() >= kEntityDormantSlots) {
    snapshot.dormantByIndex = summary.entityDormant;
  }
  return snapshot;
}

bool entityDormantAtTick(const std::vector<EntityDormantSnapshot>& snapshots,
                         std::size_t entityIndex, std::int32_t tick) {
  if (snapshots.empty()) return false;
  std::size_t low = 0u;
  std::size_t high = snapshots.size();
  while (low < high) {
    const std::size_t middle = low + (high - low) / 2u;
    if (snapshots[middle].tick <= tick) {
      low = middle + 1u;
    } else {
      high = middle;
    }
  }
  if (low == 0u) return false;
  const EntityDormantSnapshot& snapshot = snapshots[low - 1u];
  if (entityIndex >= snapshot.dormantByIndex.size()) return false;
  return snapshot.dormantByIndex[entityIndex] != 0u;
}

EntityDormantPlacement resolveEntityDormantStatePlacement(
    const std::vector<EntityState>& states, std::size_t entityIndex) {
  EntityDormantPlacement placement;
  if (entityIndex >= states.size() || entityIndex > 0xffffu) return placement;
  const EntityState& state = states[entityIndex];
  if (state.classId < 0) return placement;
  placement.entityIndex = static_cast<std::uint16_t>(entityIndex);
  const ModelInstanceTransform transform = EntityModelResolver::extractTransform(state);
  placement.hasOrigin = transform.hasOrigin;
  placement.hasAngles = transform.hasAngles;
  if (placement.hasOrigin) std::memcpy(placement.origin, transform.origin, sizeof(placement.origin));
  if (placement.hasAngles) std::memcpy(placement.angles, transform.angles, sizeof(placement.angles));
  placement.valid = placement.hasOrigin || placement.hasAngles;
  return placement;
}

void recordEntityPvsEnter(DemoNetworkSummary& summary, std::int32_t tick,
                          std::int32_t entityIndex, std::uint32_t generation) {
  if (!summary.entityDormantEnabled) return;
  if (entityIndex < 0 || static_cast<std::size_t>(entityIndex) >= kEntityDormantSlots) return;
  if (summary.entityPvsSpans.size() < kEntityDormantSlots) {
    summary.entityPvsSpans.resize(kEntityDormantSlots);
  }
  summary.entityPvsSpansBuilt = true;
  auto& spans = summary.entityPvsSpans[static_cast<std::size_t>(entityIndex)];
  if (!spans.empty()) {
    auto& last = spans.back();
    if (last.leaveTick == 0x7fffffff) {
      if (last.generation == generation) return;
      last.leaveTick = tick > last.enterTick ? tick : last.enterTick;
    } else if (tick < last.leaveTick) {
      return;
    }
  }
  if (spans.size() >= 65536u) return;
  spans.push_back({tick, 0x7fffffff, generation});
}

void recordEntityPvsLeave(DemoNetworkSummary& summary, std::int32_t tick,
                          std::int32_t entityIndex) {
  if (!summary.entityDormantEnabled) return;
  if (entityIndex < 0 || static_cast<std::size_t>(entityIndex) >= summary.entityPvsSpans.size()) return;
  auto& spans = summary.entityPvsSpans[static_cast<std::size_t>(entityIndex)];
  if (spans.empty()) return;
  auto& last = spans.back();
  if (last.leaveTick == 0x7fffffff) {
    last.leaveTick = tick >= last.enterTick ? tick : last.enterTick;
  }
}

bool isEntityInPvsAtTick(const DemoNetworkSummary& summary,
                         std::size_t entityIndex,
                         std::int32_t tick) {
  if (!summary.entityPvsSpansBuilt || tick < 0) return true;
  if (entityIndex >= summary.entityPvsSpans.size()) return true;
  const auto& spans = summary.entityPvsSpans[entityIndex];
  if (spans.empty()) return true;
  std::size_t lo = 0;
  std::size_t hi = spans.size();
  while (lo < hi) {
    const std::size_t mid = lo + (hi - lo) / 2u;
    if (spans[mid].enterTick <= tick) {
      lo = mid + 1u;
    } else {
      hi = mid;
    }
  }
  if (lo == 0u) return false;
  const auto& span = spans[lo - 1u];
  return tick >= span.enterTick && tick < span.leaveTick;
}

bool isStaticMapObjectClass(const std::string& className) {
  if (className.empty()) return false;
  if (className == "CDynamicProp" || className.rfind("CDynamicPropAlias_", 0) == 0
      || className == "CPhysicsProp" || className == "CPhysicsPropMultiplayer"
      || className == "CBasePropDoor" || className == "CPropVehicleDriveable"
      || className == "CFuncBrush" || className == "CFuncDoor" || className == "CBaseDoor"
      || className == "CFuncTrackTrain" || className == "CFuncRotating"
      || className == "CFuncIllusionary" || className == "CFuncReflectiveGlass"
      || className == "CFuncConveyor" || className == "CFuncSimpleLadder"
      || className == "CObjectCartDispenser" || className == "CTeamTrainWatcher") {
    return true;
  }
  return false;
}

bool isEntityCulledOutOfPvs(const DemoRecordingClassification& recording,
                            const DemoNetworkSummary& summary,
                            std::size_t entityIndex,
                            std::int32_t serverTick,
                            const std::vector<std::uint8_t>* dormantByIndex,
                            const std::vector<EntityState>* states) {
  // T6.1: Only POV recordings have client-side PVS culling semantics; STV/Replay
  // recordings carry the full server view.
  if (recording.kind != DemoRecordingKind::Pov) return false;
  // T5.3 Recorder invariant: on a POV demo, the recording player stays inPvs
  // while alive even if client-side prediction or unusual delta timing occurs.
  if (recording.recorderEntityIndex > 0
      && static_cast<std::size_t>(recording.recorderEntityIndex) == entityIndex) {
    bool alive = true;
    if (states && entityIndex < states->size() && (*states)[entityIndex].classId >= 0) {
      const auto& props = (*states)[entityIndex].properties;
      auto it = props.find("m_lifeState");
      if (it == props.end()) {
        for (const auto& [key, val] : props) {
          if (key.size() > 11 && key[key.size() - 12] == '.'
              && key.compare(key.size() - 11, 11, "m_lifeState") == 0) {
            if (val.type == SendPropType::Int) { alive = val.intValue == 0; break; }
          }
        }
      } else if (it->second.type == SendPropType::Int) {
        alive = it->second.intValue == 0;
      }
    }
    if (alive) return false;
  }
  // T6.11: In POV recordings, static map objects (props, doors, func_brush, pickups)
  // leave the recorder's PVS when the recorder turns away; keep them rendered at
  // their last-known pose rather than disappearing in free-cam/replay views.
  if (states && entityIndex < states->size() && (*states)[entityIndex].classId >= 0) {
    static thread_local const ServerClassSchema* s_lastData = nullptr;
    static thread_local std::size_t s_lastCount = 0;
    static thread_local std::vector<std::uint8_t> s_staticMask;
    const auto* curData = summary.serverClassSchemas.empty() ? nullptr : summary.serverClassSchemas.data();
    const std::size_t curCount = summary.serverClassSchemas.size();
    if (curData != s_lastData || curCount != s_lastCount) {
      s_lastData = curData;
      s_lastCount = curCount;
      std::size_t maxId = 0;
      for (const auto& schema : summary.serverClassSchemas) {
        if (static_cast<std::size_t>(schema.id) + 1u > maxId) maxId = static_cast<std::size_t>(schema.id) + 1u;
      }
      s_staticMask.assign(maxId, 0u);
      for (const auto& schema : summary.serverClassSchemas) {
        if (isStaticMapObjectClass(schema.name)) s_staticMask[schema.id] = 1u;
      }
    }
    const std::int32_t cid = (*states)[entityIndex].classId;
    if (static_cast<std::size_t>(cid) < s_staticMask.size() && s_staticMask[cid] != 0u) return false;
  }
  const bool dormantFlag = dormantByIndex && !entityDormantShouldDraw(*dormantByIndex, entityIndex);
  if (dormantFlag) return true;
  if (summary.entityPvsSpansBuilt && serverTick >= 0) {
    if (entityIndex < summary.entityPvsSpans.size() && summary.entityPvsSpans[entityIndex].empty()
        && states && entityIndex < states->size() && (*states)[entityIndex].classId >= 0) {
      return false;
    }
    if (!isEntityInPvsAtTick(summary, entityIndex, serverTick)) return true;
  }
  return false;
}

}  // namespace tf2::native
