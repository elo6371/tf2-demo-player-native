# R1-b / R-3 `collision_world` Package Manifest

Status: source-ready in `D:/TF2_Native_Worktrees/t108-anim`; standalone MSVC build/self-test verified 2026-11-27 (see `native/docs/R1B-PRODUCT-VERIFICATION-20261127.md`). CMake/product-target integration is still pending; product builds/runs remain F/C under hostlock per D-43.

---

## 1. File Inventory & Line Counts

| File | Role | Lines | Status |
|---|---|---:|---|
| `native/include/collision_world.h` | Public `CollisionWorld`, `CollisionRay`, `CollisionTraceResult`, and lump/BSP/hull-trace API | 168 | Untracked new file |
| `native/src/collision_world.cpp` | BSP lump parser, `IsBoxBrush`/`ExtractBoxBrush`, `CM_BoxTrace` / `CM_RecursiveHullCheckImpl` / `CM_ClipBoxToBrush` / `CM_UnsweptBoxTrace` | 948 | Untracked new file |
| `native/tools/collision_world_probe.cpp` | `--self-test` (lump validation, trace core, bevel mutation, synthetic LZMA) + BSP ray-sweep parity/mutation CLI | 831 | Untracked new file |
| `native/include/bsp_map.h` | Adds `BspParser::decodeLumpBytes(...)` static declaration (lines 575-578) | 581 (+4) | Modified |
| `native/src/bsp_map.cpp` | Adds `BspParser::decodeLumpBytes(...)` implementation reusing `decodeLump` / `LzmaDecode` (lines 2110-2141) | 2141 (+32) | Modified |

---

## 2. Authoritative `[S]` & `[DA]` Citations

Root `[S]` = `D:/TF2_Native_Worktrees/_refs/TeamFortress2/tf2_src`; `[DA]` = `C:/Users/Administrator/Desktop/TF2-Demo-Analyser-build-4/Demo Analysis/source`.

### Required R-3 / R1-b Citations (Verified)
- **`[S] engine/cmodel.cpp:1247-1262`** (`CM_ClipBoxToBrush`): non-point box sweeps (`!IS_POINT`) expand each plane distance symmetrically by `DotProductAbs(planeNormal, m_extents)` (`dist = plane->dist + dist`, `:1247-1254`) and retain bevel planes; point traces (`IS_POINT`) skip bevel planes (`if (side->bBevel) continue;`, `:1255-1262`). Implemented in `collision_world.cpp:273-282`; mutation flag `CollisionRay::ignoreBevelPlanes` toggles box-trace bevel inclusion ONLY for mutation testing.
- **`[S] engine/cmodel_bsp.cpp:806`** (`CollisionBSPData_LoadBrushSides`): `pSide->plane = &pBSPData->map_planes[pInputSide->planenum];` — `dbrushside_t::planenum` is a direct `unsigned short` index into the planes lump (no high-bit flip encoding). Implemented in `collision_world.cpp:607-609` and covered in `collision_world_probe.cpp:352-365` (`planenum = 32769`).
- **`[S] public/bspfile.h:877-884`** (`dbrushside_t`): 8-byte on-disk record (`uint16 planenum`, `int16 texinfo`, `int16 dispinfo`, `int16 bevel`). Enforced by `static_assert(sizeof(CollisionBrushSide) == 8)` in `collision_world.h:78-88` and `sideBytes % 8 != 0` validation in `collision_world.cpp:560-564,603-613`.
- **`[S] public/bspflags.h:106`** (`MASK_SOLID`): `CONTENTS_SOLID | CONTENTS_MOVEABLE | CONTENTS_WINDOW | CONTENTS_MONSTER | CONTENTS_GRATE` (`0x0200400B`); `CONTENTS_PLAYERCLIP` (`0x10000`, `:58`) and `CONTENTS_AUX` (`0x4`, `:28`) are excluded. Defined as `kMaskSolidCamera` in `collision_world.h:12-23`.

### Supporting `[S]` / `[DA]` Citations (Verified)
- **`[S] public/coordsize.h:35`** & **`[S] engine/cmodel.cpp:1293,1305`** (`[DA] util/bsp/trace.rs:354`): `DIST_EPSILON = 0.03125f` (`1/32` HU), `kCollisionDistEpsilon` (`collision_world.h:25-26`).
- **`[S] public/bspfile.h:24-25,486-497,825-850,886-892`**: VBSP version range (`19..21`), `dnode_t` (32 bytes), `dleaf_t` v1 (32 bytes: `contents @0`, `firstleafbrush @24`, `numleafbrushes @26`), `dbrush_t` (12 bytes).
- **`[S] engine/cmodel_bsp.cpp:678-723`** (`IsBoxBrush` / `ExtractBoxBrush`): 6-sided axial brush extraction into `CollisionBoxBrush`.
- **`[S] engine/cmodel.cpp:872-1032`** (`IntersectRayWithBoxBrush`) & **`:1377-1392`** (`IsTraceBoxIntersectingBoxBrush`).
- **`[S] engine/cmodel.cpp:1211-1375`** (`CM_ClipBoxToBrush`), **`:1471-1562`** (`CM_TraceToLeaf`), **`:1724-1750`** (`CM_ComputeTraceEndpoints`), **`:1925-2029`** (`CM_RecursiveHullCheckImpl`), **`:2066-2097`** (`CM_UnsweptBoxTrace`), **`:2186-2243`** (`CM_BoxTrace`).
- **`[S] engine/cmodel_private.h:78-82`**: per-trace brush deduplication stamps (`Visit`).
- **D-50 scope**: world brushes only (`hullScope=world`); displacements (`dispinfo`), entities, doors, and static props are out of v0.1 scope.

---

## 3. Exact CMake Edits Needed Upon Integration

Apply to the integration branch (`t117-merge`, after W1 / G0 scheduling):

### A. `native/cmake/tf2-libraries.cmake`
Add `src/collision_world.cpp` to `tf2_core` right after `src/bsp_map.cpp` under `# Map and asset access.` (same location in both `t108-anim:58` and `t117-merge:58`):

```cmake
  # Map and asset access.
  src/asset_root.cpp
  src/asset_lookup.cpp
  src/bsp_map.cpp
  src/collision_world.cpp
  src/model_loader.cpp
```

Note: `tf2_core` already includes `include` and `third_party/lzma`, links `LzmaDec.c`, and compiles under `/W4 /permissive- /utf-8 /EHsc /WX` (`native/CMakeLists.txt:97,131`).

### B. `native/cmake/tf2-probes-world.cmake`
1. Append `collision_world_probe` to the header target comment on line 13:
   `# Targets defined here: world_material_probe world_geometry_probe material_coverage_probe lighting_semantics_probe world_feature_probe terrain_blend_probe leaf_ambient_probe collision_world_probe`
2. Append at the end of `native/cmake/tf2-probes-world.cmake` (after `leaf_ambient_probe`, line 69):

```cmake
# R1-b / R-3: world-brush BSP collision builder and +/-6 MASK_SOLID hull sweep
# self-test + 1000-ray parity / bevel-mutation probe.
add_executable(collision_world_probe tools/collision_world_probe.cpp)
target_link_libraries(collision_world_probe PRIVATE tf2_core ${TF2_DEMO_HEADER_LIBS})
target_include_directories(collision_world_probe PRIVATE include third_party/lzma)
set_target_properties(collision_world_probe PROPERTIES WIN32_EXECUTABLE OFF)
```

---

## 4. `bsp_map.h/.cpp` Rebase Compatibility Note (DB-2 in W1)

`native/include/bsp_map.h` (+4 lines) and `native/src/bsp_map.cpp` (+32 lines) add only `BspParser::decodeLumpBytes(...)`:
- `bsp_map.h:575-578` appends the static declaration at the end of `class BspParser` (after `leafAmbientModeName`).
- `bsp_map.cpp:2110-2141` appends the definition at the end of `namespace tf2::native` (after `BspParser::countVisibleClusters`).

Verified against `DB-2-dynamic-brush.patch`: DB-2 modifies `BspDynamicBrushModel`, `BspMap` fields, and `BspParser::parse(...)` declaration (`bsp_map.h` ~lines 165-555) and implementation inside `BspParser::parse(...)` (`bsp_map.cpp` ~lines 276-1950). There is **zero hunk overlap** in either file, so the `decodeLumpBytes` diff rebases cleanly after W1 lands DB-2.

---

## 5. Verification Plan for F / C After Integration (Under Hostlock)

All builds and runs below are executed by Group F under `hostlock.sh` and reviewed by Group C.

1. **Clean Build**:
   - Build `collision_world_probe` and `tf2_demo_native` via CMake/NMake; require `rc=0` and zero new `/W4` warnings (`tf2_core` compiles `collision_world.cpp` with `/W4 /WX`).

2. **Unit & LZMA Self-Test**:
   - Run `collision_world_probe.exe --self-test`.
   - Expected: `SELFTEST=PASS` (all lump validation checks, `planenum=32769`, `MASK_SOLID` bits, box/general/slope/start-inside/dedup traces, synthetic LZMA `LUMP_BRUSHES` decode through `BspParser::decodeLumpBytes`, fail-closed malformed VBSP codes, and synthetic bevel mutation T7/R-3).

3. **1000-Ray Parity (`cp_snakewater_final1.bsp` & `cp_sunshine.bsp`)**:
   - Fixed ray corpus: `D:/TF2_Native_Worktrees/t117-merge/.scratch/a1d/r1b/rays-hull.txt` (1000 rays, seed `0x5EED1234`, sha256 `7fa14840fbe0a52a85ceeafa0d3fb6a71098947581d693708d8c590e6d2a8590`; do not regenerate).
   - Maps:
     - `D:/SteamLibrary/steamapps/common/Team Fortress 2/tf/maps/cp_snakewater_final1.bsp` (uncompressed lumps)
     - `D:/SteamLibrary/steamapps/common/Team Fortress 2/tf/maps/cp_sunshine.bsp` (LZMA-packed lumps decoded natively by `loadCollisionWorldFromBspBytes` -> `BspParser::decodeLumpBytes`)
     - Optional cross-check against `bsp_decompress.py` copy of `cp_sunshine.bsp` (`sha256 f0434c231ed881c6f969611bea1c5e93ae203d54914034511baadaa49b22a4c8`) for `[DA]` `bsp_hull_dump.exe` parity (since `[DA]` offline harness rejects LZMA lumps).
   - Run probe on both maps:
     - `collision_world_probe.exe <map.bsp> --rays rays-hull.txt --half-extent 6 --mask 0x0200400B > probe-<map>.txt`
   - Run product-side trace (`tf2_demo_native` / integrated `traceCollisionWorldHull` test hook on the same 1000 rays, `--half-extent 6 --mask 0x0200400B` -> `product-<map>.txt`).
   - Compare **product vs probe** per-ray (`ray=i`, `fraction`, `normal`, `startsolid`, `allsolid`): must be **value-for-value identical** across all 1000 rays on both `cp_snakewater_final1` and `cp_sunshine` (and compressed `cp_sunshine.bsp` vs decompressed `cp_sunshine` must also be byte-identical).
   - Compare against `[DA]` `bsp_hull_dump.exe` via `.scratch/a1d/r1b/r1b_parity.py` + `parity_split.py` using the R1-b two-tier gate:
     - Tier 1 (`startsolid=0`): `|dfraction| <= 1e-3`, normal angle `<= 1e-3` rad, zero hit/miss or `startsolid`/`allsolid` mismatch.
     - Tier 2 (`startsolid=1`): `startsolid` and `allsolid` flags match row-for-row.

4. **Bevel Mutation Test (Must Go Red)**:
   - Synthetic check: already asserted inside `collision_world_probe.exe --self-test` (`ignoreBevelPlanes=true` flips T7 box hit into `allSolid=1, fraction=0.0`).
   - Real-map check on both `cp_snakewater_final1.bsp` and `cp_sunshine.bsp`:
     - `collision_world_probe.exe <map.bsp> --rays rays-hull.txt --half-extent 6 --mask 0x0200400B --ignore-bevels > mutated-<map>.txt`
     - Compare `mutated-<map>.txt` against baseline `probe-<map>.txt` with `r1b_parity.py`: must report **`verdict=FAIL`** (non-zero `over_tol` / `startsolid_mismatch` / `class_mismatch`).

5. **Default-Off Regression Pins**:
   - Capture standard frames `64161` and `26866` with chase/HLTV switches off: BMP outputs must remain **byte-identical** to the W1-merged pin.

---

## 6. Standalone verification already performed (2026-11-27, no hostlock)

The sources were compiled with MSVC 14.44.35207 under `/W4 /permissive- /utf-8 /EHsc /WX`
against the existing `native/build-nmake/tf2_core.lib`; no CMake file or `main.cpp` was changed.

- `collision_world_probe.exe --self-test` -> `SELFTEST=PASS 104/104 passed` (exit 0).
- Product-side harness vs probe, 1000 rays each: snakewater 1000/1000 exact, sunshine
  1000/1000 exact, max_df=0, mismatch=0. Compressed vs decompressed sunshine also
  1000/1000 exact.
- DA: sunshine strict PASS (max_df 6.0e-8); snakewater tier-1 (startsolid=0) 905/905
  strict, tier-2 (startsolid=1) 95/95 flags exact; the 5 strict over-tolerance rows are
  all startsolid=1 and remain the documented R1-b residual.
- Bevel-off: snakewater 1000-ray mutation goes red (15 over_tol, exit 1); sunshine's fixed
  1000-ray corpus happens to hit no bevel-sensitive face, so a dedicated single bevel
  control ray is included and goes red (1/1, exit 1). See the verification report for the
  exact trace lines and the corpus caveat.
- HLTV unit tests are a separate package: `native/docs/R1B-HLTV-PACKAGE.md`,
  `SELFTEST=PASS 1065/1065 passed`.
