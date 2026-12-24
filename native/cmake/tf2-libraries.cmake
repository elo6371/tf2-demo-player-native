# ---------------------------------------------------------------------------
# T85-E2 (2026-11-13): the shared static library.
#
# Before this module existed the fifty-one translation units below had no
# owner: every target that needed one listed it in its own add_executable().
# One clean build at the seam commit (1485396) therefore compiled them 551
# times -- the same text, the same headers, the same flags, re-parsed for each
# of the 54 executables. On the previous build log (evidence/cmake-build.log:
# 52 sources compiled by two or more targets, 553 of its 633 compile actions)
# moving them here turns 634 (target, source) pairs into 132 compile actions:
# one per source plus the two per-target copies of the generated build stamp.
#
# This is code motion, not a behaviour change: it changes WHICH target compiles
# a file, not what the file says. The flags below are the product's existing set
# for these exact files (/W4 /permissive- /utf-8 /EHsc; UNICODE omitted because
# no member's headers resolve differently with it) -- the product already
# compiles every member under that set, so it is the only choice with a
# compile-existence proof. The binaries still change bytes: a translation unit
# compiled once cannot produce the same COFF objects as the same unit compiled
# forty times, so 'behaviour unchanged' is proven by gate readings and
# fixed-pose frames, never by an exe hash.
#
# Position: included AFTER tf2-version.cmake (its members are compiled with
# TF2_VERSION_DEFINES, defined there) and BEFORE every module whose targets
# link it.
#
# Deliberately not a member: generated/tf2_build_stamp.cpp. It carries the
# build identity of the executable that links it, so it stays per target.
# ---------------------------------------------------------------------------
add_library(tf2_core STATIC
  # T9/T90: the demo-header contract -- the one list of twelve sources.
  src/demo_header.cpp
  src/demo_header_core.cpp
  src/demo_batch_scan.cpp
  src/demo_header_net.cpp
  src/demo_header_entity.cpp
  src/demo_header_strtab.cpp
  src/demo_header_sound.cpp
  src/demo_header_events.cpp
  src/demo_header_track.cpp
  # N12-C: the camera tick track (capture, stamp, exact-tick query).
  src/demo_header_camera.cpp
  src/entity_transform_track.cpp
  # D84-3/X1: the travelled-distance sink for the tick-pure animation phase (8 B rows;
  # armed by --tick-phase-pure, default off).
  src/travelled_track.cpp
  # CA-02b: interpolated transform view over retained CA-02a rows.
  src/entity_interp_view.cpp
  # CA-01: PVS dormancy residency tracking and draw gate.
  src/entity_dormant.cpp
  # task-35: anomaly tick audit (file clock/sequence + player shot pacing).
  src/demo_tick_audit.cpp
  src/demo_motion_detect.cpp
  src/demo_match_timeline.cpp
  src/mod_textures.cpp
  src/timeline_hud.cpp
  src/ui_theme.cpp
  src/audio_timeline.cpp
  src/audio_resource.cpp
  src/vpk_archive.cpp
  third_party/lzma/LzmaDec.c

  # The shared domain implementations. Each one is here because two or more
  # targets compiled it separately; no consumer keeps a private copy.

  # Map and asset access.
  src/asset_root.cpp
  src/asset_lookup.cpp
  src/map_catalog.cpp
  src/bsp_map.cpp
  # R1-b (2026-11-29): the collision world the R1-b parity gate traces against.
  # Only collision_world_probe references its symbols, so the product link does
  # not pull this object in.
  src/collision_world.cpp
  # R1-c (2026-11-29): the HLTV / player chase camera maths, asserted by
  # hltv_camera_probe now and wired into the product by R1-d later. Nothing in
  # the product references it yet, so this object also stays out of the link.
  src/hltv_camera.cpp
  src/model_loader.cpp
  src/vtf_texture.cpp
  src/vmt_material.cpp
  src/item_schema.cpp
  src/player_bodygroups.cpp
  src/proto_wire.cpp
  # task-40: wearable attribution. Here rather than in the twelve-source demo-header
  # contract list because it is a consumer of that contract (snapshot query, slot
  # generation) and of item_schema, not part of it. Probe and product link tf2_core,
  # so this compiles exactly once for both.
  src/wearable_instance.cpp
  # task-41: the bone merge. Same reasoning as wearable_instance.cpp above: it is
  # a consumer of animation_binding's matrix vocabulary and of model_loader's bone
  # table, and putting it here means the product and the probe compile one copy of
  # the arithmetic that decides where a cosmetic sits.
  src/wearable_pose.cpp
  # P0 (2026-12-05): the grenade launcher's procedural drum. Here for the same
  # reason as wearable_pose.cpp: the curve and the bone-rotation insertion are
  # asserted by demo_open_probe --grenade-barrel-selftest and consumed by the
  # product's first-person pass, so there is one copy of each.
  src/grenade_barrel.cpp

  # Animation.
  src/animation_decoder.cpp
  src/pose_accumulate.cpp
  src/animation_binding.cpp
  src/animation_clock.cpp
  # D84-1: stable per-instance capture-frame digest helper (default off).
  src/instance_digest.cpp
  # D84-3/X1: tick-pure animation phase core (pure functions; armed by --tick-phase-pure).
  src/animation_phase_tick_pure.cpp
  # D-26/R5: same phase rule for EVERY skinned entity (player, prop, vehicle).
  # The tick-indexed track makes travelled(tick) a read-only function, so a
  # seek or a reverse scrub cannot change the answer.
  src/animation_phase_for_tick.cpp
  src/entity_model.cpp
  src/viewmodel.cpp
  src/viewmodel_material.cpp
  # CA-04 / CA-05 (2026-11-27): the first-person ViewModel maths -- the
  # 4:3-basis FOV conversion, the cl_bobcycle/cl_bobup bob and the
  # cl_wpn_sway_interp lag. Pure functions over plain structs: no D3D, no
  # file access, no wall clock (the caller passes demo time), so it can be
  # asserted without a device. Here rather than in a consumer for the same
  # reason as the animation members: the product's projection and the probe
  # that grades it must run ONE copy of the conversion, or the 54-degree
  # default becomes two numbers that disagree. Membership also puts it under
  # the /W4 /WX set this library already compiles with (N23, CMakeLists.txt).
  src/viewmodel_bob.cpp

  # World material and lighting.
  src/world_material.cpp
  src/world_material_features.cpp
  src/world_lighting.cpp
  src/world_tile_atlas.cpp
  src/effects_timeline.cpp
  # P4 (2026-11-22): gameplay effects reading + draw list (beam, flame, uber, crit).
  src/gameplay_effects.cpp

  # Audio playback (the import libraries are linked below).
  src/audio_player.cpp

  # Overlay, playback ledger and HUD import rules.
  src/entity_overlay.cpp
  src/projectile_track.cpp
  src/projectile_overlay.cpp
  src/spectate_target.cpp
  src/playback_hud.cpp
  src/playback_control.cpp
  src/map_lookup.cpp
  src/pcf_operators.cpp
  src/hud_import.cpp
  src/camera_director.cpp
  src/chase_camera.cpp
  src/camera_bookmarks.cpp

  # N27 (2026-11-24): the MP4 export sink. Here for the same reason as the
  # animation members: the product and the offline video_export tool must drive
  # ONE copy of the sink, otherwise the gate would be grading a second encoder.
  # Media Foundation import libraries therefore propagate from this library's
  # link line below, so every consumer gets them without repeating the list.
  src/demo_export.cpp

  # Settings, UI and installer surfaces.
  src/keybinds.cpp
  src/ini_section.cpp
  src/native_ui.cpp
  src/ui_strings.cpp
  # D2D step 2 (owner 2026-12-03): the Direct2D startup shell. Pure layout and
  # palette live in the same TU as the device half so the probe and the product
  # run one implementation of the arithmetic they both report.
  src/ui_d2d.cpp
  src/logstf_viewer.cpp
  src/review_workspace.cpp
  src/review_bookmarks.cpp
  src/install_manifest.cpp
  src/install_lifecycle.cpp
)

# The members are compiled once, so what they need to compile has to be here
# rather than in whichever consumer happens to link them.
target_include_directories(tf2_core PUBLIC include third_party/lzma)

# NOMINMAX: audio_resource.cpp calls std::min on values from <windows.h> and
# fails with C2589 without it. The version defines: install_lifecycle.cpp
# bakes TF2_PACKAGE_VERSION into the installer lifecycle it reports.
target_compile_definitions(tf2_core PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN ${TF2_VERSION_DEFINES})

# The product's warning and standard set, so each member is compiled exactly as
# the product compiled it before this module existed.
target_compile_options(tf2_core PRIVATE /W4 /permissive- /utf-8 /EHsc)

# audio_resource.cpp calls into winmm/msacm32; demo_export.cpp calls into Media
# Foundation (mfplat: MFStartup/MFCreateMediaType, mfreadwrite: the sink writer
# and the tool's source reader, mfuuid: the format/subtype GUIDs, ole32: the COM
# entry points the WRL smart pointers go through). PUBLIC because a static
# library does not carry its own import libraries: every consumer links them too,
# and repeating the list per target is how the copies drift apart.
target_link_libraries(tf2_core PUBLIC winmm msacm32 mfplat mfreadwrite mfuuid ole32 d2d1 dwrite)
