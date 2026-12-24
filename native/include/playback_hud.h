#pragma once

#include "demo_header.h"

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace tf2::native {

// Values read from the viewed entity. Unknown stays false when that property
// is absent. This is a readout, not a drawn HUD panel.
struct PlaybackHudState {
  bool healthKnown = false;
  std::int32_t health = 0;
  bool teamKnown = false;
  std::int32_t team = 0;
  bool classKnown = false;
  std::int32_t playerClass = 0;
  bool clipKnown = false;
  std::int32_t clip = 0;
  bool reserveAmmoKnown = false;
  std::int32_t reserveAmmo = 0;
  bool uberKnown = false;
  bool uberActive = false;
  float uberCharge = 0.0f;
};

struct MedigunUberEntry {
  float charge = 0.0f;
  bool active = false;
  int medigunKind = 0;  // 0=Uber, 1=Kritzkrieg, 2=Quick-Fix, 3=Vaccinator
};

std::unordered_map<std::int32_t, MedigunUberEntry> buildMedigunUberMap(
    const std::vector<EntityState>& states,
    const std::vector<std::uint8_t>* medigunClassMask = nullptr);

PlaybackHudState readPlaybackHud(const std::vector<EntityState>& states, std::int32_t viewEntity);

struct PlaybackRoundClock {
  bool known = false;
  bool paused = false;
  double seconds = 0.0;
};

struct KothClocks {
  PlaybackRoundClock red;
  PlaybackRoundClock blu;
};

struct PayloadWatcherState {
  bool valid = false;
  int team = 3;  // 3 BLU, 2 RED
  float progress = 0.0f;
  int speedLevel = 0;
  int numCappers = 0;
  double recedeSeconds = 0.0;
};

PlaybackRoundClock readPlaybackRoundClock(const std::vector<EntityState>& states,
    const DemoNetworkSummary& summary, std::int32_t serverTick, double tickRate);

KothClocks readKothClocks(const std::vector<EntityState>& states,
    const DemoNetworkSummary& summary, std::int32_t serverTick, double tickRate);

std::vector<PayloadWatcherState> readPayloadWatchers(const std::vector<EntityState>& states,
    const DemoNetworkSummary& summary, std::int32_t serverTick, double tickRate);

} // namespace tf2::native
