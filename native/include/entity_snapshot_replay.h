#pragma once

#include "entity_model.h"

#include <array>
#include <future>

namespace tf2::native {

// Called after scanning is complete. The live window keeps its event deltas
// and exact query semantics, with only its base snapshots stored on disk.
std::size_t spillLiveEntityCheckpoints(DemoNetworkSummary& summary);
std::shared_ptr<const void> mapPlaybackCacheFile(const std::filesystem::path& path,
    std::size_t& length);
std::shared_ptr<const void> mapEntityArchiveBytes(const ArchivedEntityStates& archive,
    std::uint32_t& length);
std::shared_ptr<const ArchivedEntityStates> restoreEntityArchive(
    std::shared_ptr<const void> bytes, std::uint32_t length);
void initializeRestoredEntityArchives(DemoNetworkSummary& summary);
struct ArchivedBuildingQuery {
  std::int32_t tick = -1;
  std::uint16_t entityIndex = 0;
  std::array<float, 12> world{};
  bool resolved = false;
  bool fallbackNeeded = false;
};
void resolveArchivedBuildingWorldMatrices(const DemoNetworkSummary& summary,
    std::vector<ArchivedBuildingQuery>& queries);
bool resolveArchivedBuildingWorldMatrix(const DemoNetworkSummary& summary,
    std::int32_t tick, std::uint16_t entityIndex, std::array<float, 12>& outWorld,
    bool* fallbackNeeded = nullptr);

struct EntityReplayChanges {
  std::array<std::uint8_t, 2048> slots{};
  bool incremental = false;
  EntityFieldCache* prefetchedFields = nullptr;
};

// Owns the playback view of a snapshot and temporary edits made for a frame.
class EntitySnapshotReplay {
public:
  EntitySnapshotReplay() = default;
  EntitySnapshotReplay(const EntitySnapshotReplay&) = delete;
  EntitySnapshotReplay& operator=(const EntitySnapshotReplay&) = delete;

  EntitySnapshotQueryStatus read(const DemoNetworkSummary& summary, std::int32_t tick,
      std::int32_t* resolvedTick = nullptr, std::vector<std::uint8_t>* dormantByIndex = nullptr,
      EntityReplayChanges* changes = nullptr);
  bool prefetchNextArchive(const DemoNetworkSummary& summary, std::int32_t tick);
  bool usedPrefetchedArchive() const { return usedPrefetchedArchive_; }
  void clear();
  void applyPose(std::size_t slot, const float origin[3], bool hasOrigin,
      const float angles[3], bool hasAngles);
  const std::vector<EntityState>& states() const { return states_; }

private:
  std::vector<EntityState> states_;
  std::weak_ptr<const ArchivedEntityStates> prefetchedArchive_;
  struct PrefetchedWindow {
    std::vector<EntityState> states;
    EntityFieldCache fields;
    std::vector<EntityHistoryEvent> events;
    std::shared_ptr<const void> deltas;
  };
  std::future<PrefetchedWindow> prefetchedStates_;
  bool usedPrefetchedArchive_ = false;
  std::weak_ptr<const ArchivedEntityStates> archive_;
  std::vector<EntityPoseEdit> poseEdits_;
  std::weak_ptr<const ArchivedEntityStates> deltaArchive_;
  std::shared_ptr<const void> deltaMapping_;
  std::vector<std::uint8_t> dormant_;
  std::vector<EntityHistoryEvent> decodedEvents_;
  std::size_t decodedEventIndex_ = 0;
  std::size_t deltaOffset_ = 0;
  std::int32_t deltaTick_ = -1;
  std::int32_t liveBaseCheckpointTick_ = -1;
  std::size_t livePacketIndex_ = 0;
  std::int32_t liveTick_ = -1;
  bool liveValid_ = false;
  struct SlotPropPtrCache {
    std::int32_t classId = -1;
    std::vector<EntityPropertyValue*> ptrs;
  };
  std::array<SlotPropPtrCache, 2048> slotPropPtrs_{};
  void clearSlotPropPtrs() {
    for (auto& slot : slotPropPtrs_) {
      slot.classId = -1;
      slot.ptrs.clear();
    }
  }
};

}  // namespace tf2::native
