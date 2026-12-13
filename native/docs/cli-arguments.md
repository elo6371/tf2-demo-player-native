# Command-line arguments: unrecognised flags are counted, and `--strict-args` refuses them

The player parses its own command line in `native/src/main.cpp` (the loop that
starts after the settings-file pre-scan and ends before `persistent.render.normalize()`).
Two rules describe what happens to an argument the loop does not recognise:

- **Default: ignore, but say so.** The argument is collected, and one line is
  written to the trace (only if `TF2_NATIVE_TRACE` names a file):
  `args: unrecognized=<count> first=<name> all=<name,name,...>`, capped at 16
  names with `,...+N more` marking the cap. The run continues exactly as it did
  before this line existed — no flag's default behaviour changed.
- **`--strict-args`: refuse.** If anything was unrecognised, the player prints
  `TF2 Demo Player: unrecognized argument(s) refused by --strict-args: <names>`
  to stderr and exits **2** before the window is shown and before any asset,
  demo or GPU device is touched. With a clean command line the switch changes
  nothing (the normal run continues and exits 0).

Exit code 2 is the strictness refusal. It is distinct from 13 (the player
*understood* a value and refused it, e.g. `--playback-speed 0`), from 15
(unreadable camera script), 16 (capture failed), 17 (a launch without
`--tf-root` found no TF2 `tf` directory and showed the missing-root window) and
10/11/12 (window/device init failures). A gate that sees 2 knows the command
line was wrong, not the tree. An explicit `--tf-root`, even an invalid one,
never takes the exit-17 path: it keeps the pre-existing "requested root, report
it missing" behaviour.

Why the default stays "ignore": `verify-all.sh` drives older scripts that carry
spellings this loop never learned, and turning a silently-ignored flag into a
hard failure by default would break them without proving anything about the
build. `build-identity-check.sh` (section 1c/5) covers both halves and fails on
an *empty* reading, so "the argument was counted" is proven, not assumed.

## A11: `--foot-orientation on|off`

Draws a player body at its **feet** yaw instead of the eye yaw and feeds the
eye-feet offset to the `body_yaw` / `body_pitch` pose parameters, as Source's
`CMultiPlayerAnimState::ComputePoseParam_AimYaw` does
(`multiplayer_animstate.cpp:1715-1722`), with the 45-degree standing clamp and
720 deg/s convergence from `:1681-1710`. It only changes a pose the pose grid
is sampling, so pair it with `--animation-blend posegrid`; without that sampler
the flag has no picture to move. Default `off` keeps every existing frame pin
byte-identical. `--aim-layer-heading view|velocity` still selects the aim
layer's WEIGHT; the pose angles no longer depend on it (B-1).

## A8: `--move-blend source|legacy`

Selects how the pose grid's movement axes are fed. `source` reproduces
`CMultiPlayerAnimState::ComputePoseParam_MoveYaw`
(`multiplayer_animstate.cpp:1516-1599`): the heading is pushed onto the edge of
the `[-1,1]` box (`:1548-1554`) and scaled by `speed / ground speed`
(`:1562-1566`), and an interior 2x2 lookup uses Source's 3-way barycentric
triangle (`public/bone_setup.cpp:1847-1922`) instead of four-corner bilinear.
`legacy` (the default) keeps the historic circular parameters and the bilinear
corners, so every existing pin is byte-identical. Only meaningful with
`--animation-blend posegrid`; the 8-way leg type and the `robot2` keyvalue are
read by the pure helpers (`animation_move_blend.h`) and are not selected by this
switch.
