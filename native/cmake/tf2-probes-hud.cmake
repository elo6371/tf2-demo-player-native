# ---------------------------------------------------------------------------
# T75 (2026-10-28): split out of native/CMakeLists.txt (HEAD db3316e).
#
# the custom HUD import contract.
#
# The text below is the ORIGINAL lines 762-770 of native/CMakeLists.txt, moved
# verbatim: no target name, source list, link line, compile definition, compile
# option, install rule or cache variable was edited, added or re-ordered.  The
# include() order in ../CMakeLists.txt is the original statement order, so
# target creation order -- which is the NMAKE build order, and therefore which
# targets a failed link truncates -- is unchanged as well.
#
# Targets defined here: hud_probe
# T75-BODY-START
# ---------------------------------------------------------------------------
# T51: the HUD import contract. Pure: it links only hud_import.cpp, so a green
# run is a statement about path safety, the KeyValue subset, the coordinate
# grammar and the rectangle arithmetic, and cannot be helped by any installed
# content or any GPU. The product links the same source file, so the probe and
# the product cannot disagree about what a document means.
add_executable(hud_probe tools/hud_probe.cpp )
target_link_libraries(hud_probe PRIVATE tf2_core ${TF2_DEMO_HEADER_LIBS})
target_include_directories(hud_probe PRIVATE include)
target_compile_definitions(hud_probe PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
set_target_properties(hud_probe PROPERTIES WIN32_EXECUTABLE OFF)

# ---------------------------------------------------------------------------
# D2D step 2 (owner 2026-12-03): the startup shell's pure contract and its
# one-frame smoke. Appended after every existing target so no build order moves.
# The probe links src/ui_d2d.cpp through tf2_core, so layout/palette/mode gating
# are the product's implementation rather than a probe copy.
# ---------------------------------------------------------------------------
add_executable(d2d_shell_probe tools/d2d_shell_probe.cpp src/map_overview.cpp src/map_basemap.cpp src/wic_image.cpp)
target_link_libraries(d2d_shell_probe PRIVATE tf2_core d3d11 dxgi d2d1 dwrite ole32 windowscodecs)
target_include_directories(d2d_shell_probe PRIVATE include src)
# The probe's Chinese literals need /utf-8 (the product and tf2_core already
# compile with it); UNICODE selects the W entry points the probe calls.
target_compile_definitions(d2d_shell_probe PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
target_compile_options(d2d_shell_probe PRIVATE /utf-8)
set_target_properties(d2d_shell_probe PROPERTIES WIN32_EXECUTABLE OFF)

add_executable(mod_textures_probe tools/mod_textures_probe.cpp)
target_link_libraries(mod_textures_probe PRIVATE tf2_core ${TF2_DEMO_HEADER_LIBS})
target_include_directories(mod_textures_probe PRIVATE include)
target_compile_definitions(mod_textures_probe PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
set_target_properties(mod_textures_probe PROPERTIES WIN32_EXECUTABLE OFF)
