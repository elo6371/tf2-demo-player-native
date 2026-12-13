# ---------------------------------------------------------------------------
# T75 (2026-10-28): split out of native/CMakeLists.txt (HEAD db3316e).
#
# skinning contract and weapon animation.
#
# The text below is the ORIGINAL lines 560-593 of native/CMakeLists.txt, moved
# verbatim: no target name, source list, link line, compile definition, compile
# option, install rule or cache variable was edited, added or re-ordered.  The
# include() order in ../CMakeLists.txt is the original statement order, so
# target creation order -- which is the NMAKE build order, and therefore which
# targets a failed link truncates -- is unchanged as well.
#
# Targets defined here: skeleton_skin_probe weapon_animation_probe
# T75-BODY-START
# ---------------------------------------------------------------------------
# Proves the skinning contract (poseToBone is the inverse bind; skin is
# animWorld * poseToBone and identity at bind pose) against the game's own
# files, before the product wires any of it up.
add_executable(skeleton_skin_probe
  tools/skeleton_skin_probe.cpp)
target_include_directories(skeleton_skin_probe PRIVATE include third_party/lzma)
target_compile_definitions(skeleton_skin_probe PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(skeleton_skin_probe PRIVATE tf2_core ${TF2_DEMO_HEADER_LIBS})
target_compile_definitions(skeleton_skin_probe PRIVATE ${TF2_DEMO_HEADER_DEFINES})
set_target_properties(skeleton_skin_probe PROPERTIES WIN32_EXECUTABLE OFF)

# The half skeleton_skin_probe does not cover: an entity's own m_nSequence, read
# out of a real demo, turned into the matrices the product would upload. Links the
# demo reader as well as the animation decoder, because the sequence value comes
# from the wire, not from the model file.
add_executable(weapon_animation_probe
  tools/weapon_animation_probe.cpp)
target_include_directories(weapon_animation_probe PRIVATE include third_party/lzma)
target_compile_definitions(weapon_animation_probe PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(weapon_animation_probe PRIVATE tf2_core ${TF2_DEMO_HEADER_LIBS})
target_compile_definitions(weapon_animation_probe PRIVATE ${TF2_DEMO_HEADER_DEFINES})
set_target_properties(weapon_animation_probe PROPERTIES WIN32_EXECUTABLE OFF)
# D84-3/X1: tick-pure phase self-test (31 checks incl. purity/scrub-back).
add_executable(animation_phase_tick_pure_probe
  tools/animation_phase_tick_pure_selftest.cpp)
target_include_directories(animation_phase_tick_pure_probe PRIVATE include)
target_link_libraries(animation_phase_tick_pure_probe PRIVATE tf2_core ${TF2_DEMO_HEADER_LIBS})
target_compile_definitions(animation_phase_tick_pure_probe PRIVATE ${TF2_DEMO_HEADER_DEFINES})
set_target_properties(animation_phase_tick_pure_probe PROPERTIES WIN32_EXECUTABLE OFF)

# D-26/R5: three-path (forward / real seek / reverse) same-tick phase, for a
# player and a non-player skinned entity. The gate phase-seek-check.sh builds
# this target, and mutates animation_phase_for_tick.cpp to prove it can go red.
add_executable(phase_seek_probe
  tools/phase_seek_probe.cpp)
target_include_directories(phase_seek_probe PRIVATE include third_party/lzma)
target_compile_definitions(phase_seek_probe PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(phase_seek_probe PRIVATE tf2_core ${TF2_DEMO_HEADER_LIBS})
target_compile_definitions(phase_seek_probe PRIVATE ${TF2_DEMO_HEADER_DEFINES})
set_target_properties(phase_seek_probe PROPERTIES WIN32_EXECUTABLE OFF)

# A11: foot-orientation state machine + crouch/flinch pose-family precedence.
# Pure headers only, held to the product's warning bar so a mutation cannot hide
# behind a warning that only this target would have caught.
add_executable(animation_foot_yaw_probe
  tools/animation_foot_yaw_selftest.cpp)
target_include_directories(animation_foot_yaw_probe PRIVATE include)
target_compile_options(animation_foot_yaw_probe PRIVATE /W4 /permissive- /EHsc /utf-8)
target_compile_definitions(animation_foot_yaw_probe PRIVATE ${TF2_DEMO_HEADER_DEFINES})
set_target_properties(animation_foot_yaw_probe PROPERTIES WIN32_EXECUTABLE OFF)

# A12: TE-event driven gesture slots (event mapping, FLINCH regions, slot
# lifecycle, drops). Pure header plus the product's warning bar, so a mutation
# cannot hide behind a warning only this target would catch.
add_executable(animation_gesture_probe
  tools/animation_gesture_selftest.cpp)
target_include_directories(animation_gesture_probe PRIVATE include)
target_compile_options(animation_gesture_probe PRIVATE /W4 /permissive- /EHsc /utf-8)
target_compile_definitions(animation_gesture_probe PRIVATE ${TF2_DEMO_HEADER_DEFINES})
set_target_properties(animation_gesture_probe PROPERTIES WIN32_EXECUTABLE OFF)

# A8: Source's 9-way/8-way movement parameters and the 3-way triangle blend.
# The arithmetic lives in animation_move_blend.h; one check goes through the real
# poseGridCoordinates in tf2_core so the integration cannot drift from the rule.
add_executable(animation_move_blend_probe
  tools/animation_move_blend_selftest.cpp)
target_include_directories(animation_move_blend_probe PRIVATE include third_party/lzma)
target_compile_options(animation_move_blend_probe PRIVATE /W4 /permissive- /EHsc /utf-8)
target_link_libraries(animation_move_blend_probe PRIVATE tf2_core ${TF2_DEMO_HEADER_LIBS})
target_compile_definitions(animation_move_blend_probe PRIVATE ${TF2_DEMO_HEADER_DEFINES})
set_target_properties(animation_move_blend_probe PROPERTIES WIN32_EXECUTABLE OFF)
