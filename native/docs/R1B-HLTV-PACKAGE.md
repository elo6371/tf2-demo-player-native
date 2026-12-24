# R1-b HLTV camera math package

Status: landed as patches 0001 (sources), 0003 (`native/cmake/tf2-probes-camera.cmake`
plus the two includes) and 0008 (the D-48 supplementary target) against
`task/merge-all`. `native/src/hltv_camera.cpp` is in `tf2_core`; both probe binaries are
tree targets, so `cmake --build` builds them and the `exe_count` pin in `verify-all.sh`
moves 58 -> 60 -> 61 with them. `r1b-ray-parity-check.sh` step 1b/4 RUNS both probes and
pins their rc, their `SELFTEST=PASS n/n` line and a check-count floor — "it compiled" is
not among the criteria anywhere. W1 froze `native/src/main.cpp`, so this package still
adds no main.cpp hunk: the camera math is a leaf that nothing in the product calls yet.

## Files

| File | Role | Lines |
|---|---|---:|
| `native/include/hltv_camera.h` | Public state/input/output structs and formatting API | 153 |
| `native/src/hltv_camera.cpp` | Pure chase camera state machine and L14 trace formatters | 431 |
| `native/tools/hltv_camera_test.cpp` | Standalone unit test (no world, no renderer, no main.cpp) | 538 |
| `native/tools/hltv_camera_d48_test.cpp` | D-48 supplementary unit test, its own `main()` so its own target | 306 |

The hull sweep is injected through `HltvHullTraceFn`; the package has no collision-world
or renderer dependency. It can be linked into the product when the R1-b integration hook
lands, without changing main.cpp.

## Contract implemented

- Fixed chase distance 96, growth 32/s, hull half-extent 6, sweep step 1.
- `dt = dtTicks / tickRate`; dtTicks is `tick - anchorTick` for continuous playback.
- Applied distance `min(distTrace, lastBefore + 32*dt)`; no 16-unit floor.
- Target change resets `lastDistance` to 96 and emits `hltv-reset: reason=target-change`.
  "Target change" includes the FIRST selection (`state.targetIndex == -1 -> n`): the
  reference resets unconditionally, so this package does not gate the reset on a previous
  target existing. Target index <=0 skips with `no-target-selected`; startSolid and
  unavailable collision worlds are refused.
- TF2 view heights: standing 72, duck 45, dead 14 (dead wins).
- Pitch: alive 0, dead +15; roll always 0; forward is Source `(cp*cy, cp*sy, -sp)`.
- Dormant/missing pose is Hold and keeps the previous pose; hard refusals clear it.
- Formatters match the L14 R1-c / R1-e field names used by the HLTV trace.
  The chase success line ends with `vh=<view height>` (72 / 45 / 14), appended last so
  every existing substring and whole-line assertion on that line keeps matching.

## Test cases

Two probe binaries, each with its own `main()` and its own target:

| Target | Source | Static `ASSERT_` sites (gate floor) |
|---|---|---:|
| `hltv_camera_probe` | `native/tools/hltv_camera_test.cpp` | 176 |
| `hltv_camera_d48_probe` | `native/tools/hltv_camera_d48_test.cpp` | 70 |

The floors exist because a `SELFTEST=PASS 12/12` line is also what a file whose other 100
cases silently stopped running prints; `r1b-ray-parity-check.sh` step 1b/4 therefore
requires the reported check count to be at least the number of `ASSERT_` sites in the
source it just ran, and requires numerator == denominator.

`native/tools/hltv_camera_test.cpp` has seven groups:

1. constants and math helpers;
2. clean sky (96 sweep, no movement);
3. wall then recovery (clamped distance, 32/s growth);
4. target switch resets `m_flLastDistance` to 96, first selection included;
5. dead target pitch 15 and height 14;
6. zero dt freezes distance, invalid tick rate stays fail-closed;
7. auxiliary and fail-closed paths (no world, start-solid, target 0, Hold, Refused).

## Build and run

```bat
call vcvars64.bat
cl /nologo /std:c++17 /W4 /permissive- /utf-8 /EHsc /WX ^
  /I native\include native\src\hltv_camera.cpp native\tools\hltv_camera_test.cpp ^
  /Fe:hltv_camera_test.exe /Fo:<obj-dir>\
hltv_camera_test.exe
```

Actual result on 2026-11-27:

```
SELFTEST=PASS 1065/1065 passed
```

Evidence: `.scratch/a1d/r1b-product/hltv-test.out` (exit 0).
