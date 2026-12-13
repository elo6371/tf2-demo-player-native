# ---------------------------------------------------------------------------
# R1-b (2026-11-29): the collision-world parity probe.
#
# Split out of native/CMakeLists.txt rather than inlined, following the
# T75 convention (see tf2-probes-world.cmake): the include() order in
# ../CMakeLists.txt is the statement order, and that order is the NMAKE build
# order, so a separate module keeps that order visible.
#
# Targets defined here: collision_world_probe
#
# This target is deliberately NOT in TF2_WX_DEFAULT_TARGETS and NOT in
# build-target.sh's default list: its gate needs two Steam maps, an external
# [DA] binary and python, so it belongs to the segmented tier, not the fast one.
# Adding it DOES move verify-all.sh's exe_count pin; that line is changed in the
# same patch, together with the camera module's hltv_camera_probe.
# ---------------------------------------------------------------------------
add_executable(collision_world_probe tools/collision_world_probe.cpp)
target_link_libraries(collision_world_probe PRIVATE tf2_core ${TF2_DEMO_HEADER_LIBS})
target_include_directories(collision_world_probe PRIVATE include third_party/lzma)
set_target_properties(collision_world_probe PROPERTIES WIN32_EXECUTABLE OFF)
