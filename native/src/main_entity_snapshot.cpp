#include "main_entity_snapshot.h"

#include "main_internal.h"

#include <cstring>

namespace tf2::native::main_internal {

std::vector<std::uint8_t> interpolateSceneEntities(EntitySnapshotReplay& snapshot,
    const DemoNetworkSummary& summary, const EntityInterpIndex& index,
    const EntityInterpLimits& limits, double playbackTick, std::int32_t serverTick) {
  const auto sample = mapPlaybackTickToServerTick(
      summary.packetServerTicks, summary.packetServerTickKnown, playbackTick);
  const double interpTick = sample.known ? sample.tick : static_cast<double>(serverTick);
  const auto& states = snapshot.states();
  std::vector<std::uint8_t> interpolatedPoseSlots(states.size());
  for (std::size_t slot = 0; slot < states.size(); ++slot) {
    if (states[slot].classId < 0) continue;
    const std::uint16_t entityIndex = static_cast<std::uint16_t>(slot);
    const std::vector<std::uint32_t>* seriesIds = nullptr;
    if (entityIndex < index.slotSeries.size()
        && !index.slotSeries[entityIndex].empty()) {
      seriesIds = &index.slotSeries[entityIndex];
    }
    EntityInterpBracket bracket;
    if (seriesIds == nullptr) {
      bracket.entityIndex = entityIndex;
      bracket.reason = "no-series";
    } else {
      bracket = entityInterpBracketAtSeries(summary.entityTransformSamples, index,
          entityIndex, *seriesIds, interpTick, limits);
    }
    if (limits.trace) traceFmt("%s", formatEntityInterpBracketTrace(bracket).c_str());
    if (!bracket.valid || (!bracket.hasOrigin && !bracket.hasAngles)) continue;
    if (bracket.source == nullptr || std::strcmp(bracket.source, "lerp") != 0) continue;
    const auto pose = evaluateSinglePointInterp(
        bracket.prev, bracket.curr, static_cast<float>(bracket.frac), true, false);
    snapshot.applyPose(slot, pose.origin, bracket.hasOrigin, pose.angles, bracket.hasAngles);
    interpolatedPoseSlots[slot] = (bracket.hasOrigin ? kInterpolatedOrigin : 0u)
      | (bracket.hasAngles ? kInterpolatedAngles : 0u);
  }
  return interpolatedPoseSlots;
}

}  // namespace tf2::native::main_internal
