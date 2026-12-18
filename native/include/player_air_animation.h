#pragma once

#include "animation_sequence_match.h"

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>

namespace tf2::native {

struct PlayerAirSequences {
  int takeoff = -1;
  int airborne = -1;
  int landing = -1;
};

template<class LabelAt, class FrameCountAt>
PlayerAirSequences choosePlayerAirSequences(std::size_t count, std::string family,
    const LabelAt& labelAt, const FrameCountAt& frameCountAt) {
  using sequence_label_detail::asciiLowerCopy;
  std::transform(family.begin(), family.end(), family.begin(), asciiLowerCopy);
  const auto select = [&](std::initializer_list<std::string_view> poses) {
    int best = -1;
    int bestScore = -1;
    int preference = static_cast<int>(poses.size());
    for (const auto pose : poses) {
      const std::string prefix = std::string(pose) + "_";
      for (std::size_t i = 0; i < count; ++i) {
        std::string label(labelAt(i));
        std::transform(label.begin(), label.end(), label.begin(), asciiLowerCopy);
        if (label.compare(0, prefix.size(), prefix) != 0 || frameCountAt(i) < 2) continue;
        const int familyScore = label == prefix + family ? 2 : label == prefix + "primary" ? 1 : 0;
        const int score = familyScore * static_cast<int>(poses.size()) + preference;
        if (score > bestScore) {
          best = static_cast<int>(i);
          bestScore = score;
        }
      }
      --preference;
    }
    return best;
  };
  PlayerAirSequences result;
  result.takeoff = select({"jump_start", "jumpstart", "a_jumpstart"});
  result.airborne = select({"jump_float", "jumpfloat", "a_jumpfloat", "airwalk"});
  result.landing = select({"jump_land", "jumpland"});
  return result;
}

enum class PlayerAirPhase { Unknown, Ground, Takeoff, Airborne, Landing };

struct PlayerAirAnimation {
  PlayerAirPhase phase = PlayerAirPhase::Unknown;
  std::int32_t observedTick = -1;
  std::int32_t phaseTick = -1;

  PlayerAirPhase update(std::int32_t tick, bool known, bool grounded, bool reset, float tickRate) {
    if (!known) {
      *this = {};
      return phase;
    }
    if (reset || observedTick < 0 || tick < observedTick
        || static_cast<float>(tick - observedTick) > tickRate * 0.25f) {
      phase = grounded ? PlayerAirPhase::Ground : PlayerAirPhase::Airborne;
      phaseTick = tick;
    } else if (tick > observedTick) {
      const float elapsed = static_cast<float>(tick - phaseTick);
      if (grounded) {
        if (phase == PlayerAirPhase::Takeoff || phase == PlayerAirPhase::Airborne) {
          phase = PlayerAirPhase::Landing;
          phaseTick = tick;
        } else if (phase == PlayerAirPhase::Landing && elapsed >= tickRate * 0.25f) {
          phase = PlayerAirPhase::Ground;
        }
      } else if (phase == PlayerAirPhase::Ground || phase == PlayerAirPhase::Landing) {
        phase = PlayerAirPhase::Takeoff;
        phaseTick = tick;
      } else if (phase == PlayerAirPhase::Takeoff && elapsed >= tickRate * 0.2f) {
        phase = PlayerAirPhase::Airborne;
        phaseTick = tick;
      }
    }
    observedTick = tick;
    return phase;
  }
};

}  // namespace tf2::native
