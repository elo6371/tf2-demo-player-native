#include "animation_phase_tick_pure.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

using namespace tf2::native;

static int g_checks = 0;
static int g_failed = 0;
static void check(const char* name, bool ok) {
  ++g_checks;
  if (!ok) { ++g_failed; std::printf("FAIL %s\n", name); }
}
static bool sameBits(float a, float b) {
  std::uint32_t ua = 0, ub = 0;
  std::memcpy(&ua, &a, sizeof ua);
  std::memcpy(&ub, &b, sizeof ub);
  return ua == ub;
}

int main() {
  // wrapPhase01 -- rem_euclid and [0,1).
  check("wrap_neg", sameBits(wrapPhase01(-0.25), 0.75f));
  check("wrap_over", sameBits(wrapPhase01(1.25), 0.25f));
  check("wrap_exact", sameBits(wrapPhase01(1.0), 0.0f));
  check("wrap_nan", sameBits(wrapPhase01(std::nan("")), 0.0f));

  // C B-1: class run_speed table, NOT the 240 stride clipper.
  check("speed_scout", tickPhaseRunSpeedForClass(1) == 400.0f);
  check("speed_soldier", tickPhaseRunSpeedForClass(3) == 240.0f);
  check("speed_demo", tickPhaseRunSpeedForClass(4) == 280.0f);
  check("speed_heavy", tickPhaseRunSpeedForClass(5) == 320.0f);
  check("speed_engineer", tickPhaseRunSpeedForClass(8) == 320.0f);
  check("speed_medic", tickPhaseRunSpeedForClass(6) == 230.0f);
  check("speed_unknown", tickPhaseRunSpeedForClass(99) == 300.0f);
  check("stride_clipper_only", kTickPhaseFullRunSpeed == 240.0f);

  // C B-2: eight stances / four time bases.
  check("run_time", std::fabs(tickPhaseTime(TickPhaseStance::Run, 480.0, 99.0,
          99.0, 240.0f, 0) - 2.0) < 1e-12);
  check("crouchwalk_time", std::fabs(tickPhaseTime(
          TickPhaseStance::CrouchWalk, 480.0, 99.0, 99.0, 240.0f, 0)
          - 6.0) < 1e-12); // walked/(speed/3) = walked*3/speed
  check("swim_time", std::fabs(tickPhaseTime(TickPhaseStance::Swim, 480.0,
          99.0, 99.0, 240.0f, 0) - 2.5) < 1e-12); // walked/(speed*0.8)
  check("stand_air_time", std::fabs(tickPhaseTime(TickPhaseStance::Air, 1e9,
          2.5, 99.0, 240.0f, 0) - 2.5) < 1e-12);
  check("jump_time", std::fabs(tickPhaseTime(TickPhaseStance::Jump, 1e9,
          99.0, 1.25, 240.0f, 0) - 1.25) < 1e-12);
  check("slot_desync", std::fabs(tickPhaseTime(TickPhaseStance::Stand, 0.0,
          2.5, 99.0, 240.0f, 2) - (2.5 + 2 * 0.37)) < 1e-6);
  check("jump_no_desync", std::fabs(tickPhaseTime(TickPhaseStance::Jump, 0.0,
          99.0, 1.25, 240.0f, 2) - 1.25) < 1e-6);
  check("bad_speed", tickPhaseTime(TickPhaseStance::Run, 480.0, 0.0, 0.0,
          0.0f, 0) == 0.0);

  TickPhaseInput base;
  base.tick = 64161;
  base.firstTick = 60000;
  base.stance = TickPhaseStance::Run;
  base.travelled = 3570.0;
  base.secondsSinceFirst = (64161 - 60000) / 66.6666667;
  base.airSeconds = 0.0;
  base.clipLengthSeconds = 0.72f;
  base.runSpeed = tickPhaseRunSpeedForClass(3);
  base.slot = 2;
  base.looping = true;
  const TickPhaseResult r0 = tickPhaseAt(base);
  check("valid", r0.valid);
  check("rate_set", std::fabs(r0.rate - 1.0f / 0.72f) < 1e-5f);
  check("delta_set", r0.deltaCycle >= 0.0f);

  // PURITY: 200 interleaved calls, base bit-identical (D-84 core property).
  bool pure = true;
  for (int i = 0; i < 200; ++i) {
    TickPhaseInput other = base;
    other.tick = 60000 + i;
    other.travelled = i * 3.0;
    other.secondsSinceFirst = i * 0.015;
    tickPhaseAt(other);
    const TickPhaseResult ri = tickPhaseAt(base);
    if (!sameBits(ri.cycle, r0.cycle) || !sameBits(ri.time, r0.time)
        || !sameBits(ri.deltaCycle, r0.deltaCycle)) { pure = false; break; }
  }
  check("pure_interleaved", pure);

  // SCRUB BACK (X1): T1, T2, T1 bit-identical.
  const TickPhaseResult a = tickPhaseAt(base);
  TickPhaseInput t2 = base;
  t2.tick = 64300;
  t2.travelled = 4200.0;
  tickPhaseAt(t2);
  const TickPhaseResult b = tickPhaseAt(base);
  check("scrub_back", sameBits(a.cycle, b.cycle) && sameBits(a.time, b.time));

  // cyclic vs clamped.
  TickPhaseInput lin = base;
  lin.stance = TickPhaseStance::Stand;
  lin.looping = false;
  lin.clipLengthSeconds = 10.0f;
  lin.secondsSinceFirst = 0.1;
  const TickPhaseResult l1 = tickPhaseAt(lin);
  lin.secondsSinceFirst = 0.2;
  const TickPhaseResult l2 = tickPhaseAt(lin);
  check("linear_time", l2.time > l1.time && l2.cycle > l1.cycle
        && l2.cycle <= 1.0f);

  // [DA] seconds_between equivalence.
  const double interval = 1.0 / 66.6666667;
  TickPhaseInput idle = base;
  idle.stance = TickPhaseStance::Stand;
  idle.secondsSinceFirst = (64161.0 - 60000.0) * interval;
  const TickPhaseResult ir = tickPhaseAt(idle);
  check("da_seconds", std::fabs(static_cast<double>(ir.time)
          - idle.secondsSinceFirst - base.slot * 0.37) < 1e-3);

  // invalid inputs rejected.
  TickPhaseInput bad = base; bad.clipLengthSeconds = 0.0f;
  check("invalid_clip", !tickPhaseAt(bad).valid);
  bad = base; bad.tick = 59999;
  check("invalid_tick", !tickPhaseAt(bad).valid);
  bad = base; bad.travelled = std::nan("");
  check("invalid_nan", !tickPhaseAt(bad).valid);
  bad = base; bad.runSpeed = 0.0f;
  check("invalid_speed", !tickPhaseAt(bad).valid);

  std::printf("SELFTEST=%s %d/%d passed\n",
              g_failed == 0 ? "PASS" : "FAIL",
              g_checks - g_failed, g_checks);
  return g_failed == 0 ? 0 : 1;
}
