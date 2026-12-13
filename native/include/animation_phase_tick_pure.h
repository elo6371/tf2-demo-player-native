#pragma once

// ============================================================================
// D84-3 / X1 -- TICK-PURE ANIMATION PHASE (v2, addresses C review B-1..B-4).
//
// WHY THIS FILE EXISTS
//   The old accumulator (animation_clock.cpp advanceAnimationClock, :90-149)
//   folds rate*dt into a mutable state.cycle on EVERY DRAW. dt is measured
//   from the previous DRAW tick, so two runs that drew different intermediate
//   ticks before landing on the same capture tick ended with different cycles
//   -- the D-84 two-state defect (owner ruling 2026-11-28 00:10, item D84-3).
//   A phase that is a PURE FUNCTION OF THE TICK has no such history.
//
// [DA] REFERENCE SEMANTICS (no invented rates):
//   [DA] recording.rs:1585-1600  travelled accumulated by TICK, respawn /
//        teleport filtered by MAX_STRIDE=300 (recording.rs:50).
//   [DA] recording.rs:486-488    seconds_between(from,to) = (to-from) * interval.
//   [DA] view.rs:1810            first_tick() is the recording's global first tick.
//   [DA] view.rs:1818,4943-4952  run_speed(class) = 1:400, 3:240, 4:280,
//        5|8:320, 6:230, _:300. view.rs:27 FULL_RUN_SPEED=240 is ONLY a stride
//        clipper (view.rs:1800) -- it is NOT a time base. (C B-1)
//   [DA] view.rs:1808-1827       stance time bases:
//        Run       walked / run_speed(class)
//        CrouchWalk walked / (speed/3)
//        Swim      walked / (speed*0.8)
//        Stand / Crouch / Air    seconds_between(first_tick, tick)
//        JumpStart / JumpFloat   air_seconds
//        + slot * 0.37 desync (0 for jumps).
//   [DA] skeleton.rs:1491-1497   main clip = argmax grid_weights;
//        cycle = (input.time / clip.seconds()).rem_euclid(1.0) if looping,
//        else clamp(0,1).
//
// PURITY CONTRACT (C B-3 -- inputs are part of the contract)
//   tickPhaseTime() and tickPhaseAt() read ONLY their arguments. No static
//   mutable state, no wall clock, no memory of prior calls. The GLUE must
//   supply travelled from a TICK-INDEXED table built once at demo load
//   (NOT queryEntitySnapshotAtOrBeforeTick, which is stale by design:
//   demo_header.h:1351-1357, 8 checkpoints x 128 = ~4576 tick staleness),
//   seconds from a pure tick difference, firstTick from the global first_tick,
//   runSpeed from the entity's CLASS run_speed table, and clipLengthSeconds
//   from the weight-winning locomotion clip. Breaching any one of these
//   re-introduces draw-history dependence -- see C-D84-3-X1-REVIEW.md Q1.
//   Build with /fp:precise: bit-identical output requires a fixed FP contract.
// ============================================================================

#include <cstdint>

namespace tf2::native {

// [DA] view.rs:1819-1825. Eight stances collapse to four time bases; JumpStart
// and JumpFloat share "air seconds", Stand/Crouch/Air share "wall seconds".
enum class TickPhaseStance : std::uint8_t {
  Run = 0,
  CrouchWalk,
  Swim,
  Stand,
  Crouch,
  Air,
  Jump,
};

const char* tickPhaseStanceName(TickPhaseStance stance);
const char* tickPhaseDriveName(TickPhaseStance stance); // legacy alias

// [DA] view.rs:4943-4952 run_speed(class). Unknown class -> 300.
float tickPhaseRunSpeedForClass(std::uint8_t tfClass);
// [DA] view.rs:27 FULL_RUN_SPEED -- stride clipper only, NOT a time base.
constexpr float kTickPhaseFullRunSpeed = 240.0f;
constexpr float kTickPhaseSlotDesyncSeconds = 0.37f; // [DA] view.rs:1827

// rem_euclid(1.0) -> [0,1). Non-finite maps to 0. [DA] skeleton.rs:1495-1496.
float wrapPhase01(double value);

// Pure time base. [DA] view.rs:1812-1827.
//   Run/CrouchWalk/Swim use travelled / (runSpeed * stanceFactor);
//   Stand/Crouch/Air use seconds; Jump uses airSeconds;
//   non-jump adds slot * 0.37.
double tickPhaseTime(TickPhaseStance stance, double travelled, double seconds,
                     double airSeconds, float runSpeed, int slot);

struct TickPhaseInput {
  std::int32_t tick = 0;
  std::int32_t firstTick = 0;              // [DA] global first_tick()
  TickPhaseStance stance = TickPhaseStance::Stand;
  double travelled = 0.0;                  // tick-indexed, respawn filtered
  double secondsSinceFirst = 0.0;          // (tick-firstTick) * interval
  double airSeconds = 0.0;                 // jump air time
  float clipLengthSeconds = 0.0f;          // winning clip seconds (0 => invalid)
  float runSpeed = 0.0f;                   // tickPhaseRunSpeedForClass(class)
  int slot = 0;                            // [DA] slot * 0.37 desync
  bool looping = true;
};

struct TickPhaseResult {
  bool valid = false;
  float cycle = 0.0f;                      // [0,1)
  float time = 0.0f;                       // seconds into clip (with desync)
  float deltaCycle = 0.0f;                 // unsigned forward phase distance;
                                           // caller derives sign from stance.
  float rate = 0.0f;                       // 1/clipLengthSeconds
  TickPhaseStance stance = TickPhaseStance::Stand;
};

TickPhaseResult tickPhaseAt(const TickPhaseInput& input);

} // namespace tf2::native
