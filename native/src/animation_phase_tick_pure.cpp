#include "animation_phase_tick_pure.h"

#include <algorithm>
#include <cmath>

namespace tf2::native {

const char* tickPhaseStanceName(TickPhaseStance stance) {
  switch (stance) {
    case TickPhaseStance::Run: return "run";
    case TickPhaseStance::CrouchWalk: return "crouch_walk";
    case TickPhaseStance::Swim: return "swim";
    case TickPhaseStance::Stand: return "stand";
    case TickPhaseStance::Crouch: return "crouch";
    case TickPhaseStance::Air: return "air";
    case TickPhaseStance::Jump: return "jump";
  }
  return "unknown";
}
const char* tickPhaseDriveName(TickPhaseStance stance) {
  return tickPhaseStanceName(stance);
}

float tickPhaseRunSpeedForClass(std::uint8_t tfClass) {
  // [DA] view.rs:4943-4952.
  switch (tfClass) {
    case 1: return 400.0f;
    case 3: return 240.0f;
    case 4: return 280.0f;
    case 5: case 8: return 320.0f;
    case 6: return 230.0f;
    default: return 300.0f;
  }
}

float wrapPhase01(double value) {
  if (!std::isfinite(value)) return 0.0f;
  double r = std::fmod(value, 1.0);
  if (r < 0.0) r += 1.0;
  float f = static_cast<float>(r);
  if (!(f >= 0.0f) || f >= 1.0f) f = 0.0f;
  return f;
}

double tickPhaseTime(TickPhaseStance stance, double travelled, double seconds,
                     double airSeconds, float runSpeed, int slot) {
  double time = 0.0;
  switch (stance) {
    case TickPhaseStance::Run:
    case TickPhaseStance::CrouchWalk:
    case TickPhaseStance::Swim: {
      if (!std::isfinite(runSpeed) || runSpeed <= 0.0f) return 0.0;
      // [DA] view.rs:1821-1823 divisors: Run /speed, CrouchWalk /(speed/3),
      // Swim /(speed*0.8). CrouchWalk's divisor is SMALLER, so its time is
      // LARGER (walked*3/speed), not walked/(speed*3).
      double divisor = static_cast<double>(runSpeed);
      if (stance == TickPhaseStance::CrouchWalk) divisor /= 3.0;
      if (stance == TickPhaseStance::Swim) divisor *= 0.8;
      time = travelled / divisor;
      break;
    }
    case TickPhaseStance::Stand:
    case TickPhaseStance::Crouch:
    case TickPhaseStance::Air:
      time = seconds;
      break;
    case TickPhaseStance::Jump:
      time = airSeconds;
      break;
  }
  if (!std::isfinite(time)) return 0.0;
  if (stance != TickPhaseStance::Jump) {
    // [DA] view.rs:1827 -- everyone except jumps steps in time by slot.
    time += static_cast<double>(slot) * kTickPhaseSlotDesyncSeconds;
  }
  return time;
}

TickPhaseResult tickPhaseAt(const TickPhaseInput& in) {
  TickPhaseResult out;
  if (in.tick < in.firstTick
      || !std::isfinite(in.travelled) || !std::isfinite(in.secondsSinceFirst)
      || !std::isfinite(in.airSeconds)
      || !std::isfinite(in.clipLengthSeconds) || in.clipLengthSeconds <= 0.0f
      || !std::isfinite(in.runSpeed) || in.runSpeed <= 0.0f) {
    return out; // valid = false; caller keeps its previous reading
  }
  const double time = tickPhaseTime(in.stance, in.travelled,
                                    in.secondsSinceFirst, in.airSeconds,
                                    in.runSpeed, in.slot);
  if (!std::isfinite(time)) return out;
  const double cycles = time / static_cast<double>(in.clipLengthSeconds);
  out.cycle = in.looping
    ? wrapPhase01(cycles)
    : static_cast<float>(std::min(1.0, std::max(0.0, cycles)));
  out.time = static_cast<float>(time);
  out.rate = 1.0f / in.clipLengthSeconds;
  // Unsigned forward phase distance for the last clip length. The sign of a
  // real advance is supplied by the glue (stance speed > threshold); keeping
  // it unsigned makes the value a pure function of the input too.
  out.deltaCycle = static_cast<float>(
      std::fabs(cycles) - std::fmod(std::fabs(cycles), 1.0));
  if (!(out.deltaCycle >= 0.0f)) out.deltaCycle = 0.0f;
  out.stance = in.stance;
  out.valid = true;
  return out;
}

} // namespace tf2::native
