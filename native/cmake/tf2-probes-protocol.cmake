# ---------------------------------------------------------------------------
# T75 (2026-10-28): split out of native/CMakeLists.txt (HEAD db3316e).
#
# entity protocol census and the synthetic wire fixtures.
#
# The text below is the ORIGINAL lines 708-731 of native/CMakeLists.txt, moved
# verbatim: no target name, source list, link line, compile definition, compile
# option, install rule or cache variable was edited, added or re-ordered.  The
# include() order in ../CMakeLists.txt is the original statement order, so
# target creation order -- which is the NMAKE build order, and therefore which
# targets a failed link truncates -- is unchanged as well.
#
# Targets defined here: entity_protocol_probe entity_message_fixture_probe
# T75-BODY-START
# ---------------------------------------------------------------------------
# P0 entity protocol census probe. Deliberately compiled with the same strict
# flags as the product target (/W4 /permissive-) so a header change that would
# break the product cannot hide behind a lenient probe build.
add_executable(entity_protocol_probe
  tools/entity_protocol_probe.cpp)
target_include_directories(entity_protocol_probe PRIVATE include)
target_link_libraries(entity_protocol_probe PRIVATE tf2_core ${TF2_DEMO_HEADER_LIBS})
target_compile_definitions(entity_protocol_probe PRIVATE ${TF2_DEMO_HEADER_DEFINES})
set_target_properties(entity_protocol_probe PROPERTIES WIN32_EXECUTABLE OFF)

# Synthetic wire fixtures for the message decoders. Same sources and same
# strictness as the product target so a layout regression cannot hide here.
add_executable(entity_message_fixture_probe
  tools/entity_message_fixture_probe.cpp)
target_include_directories(entity_message_fixture_probe PRIVATE include)
target_link_libraries(entity_message_fixture_probe PRIVATE tf2_core ${TF2_DEMO_HEADER_LIBS})
target_compile_definitions(entity_message_fixture_probe PRIVATE ${TF2_DEMO_HEADER_DEFINES})
set_target_properties(entity_message_fixture_probe PROPERTIES WIN32_EXECUTABLE OFF)

# CA-01: PVS dormancy self-test probe (synthetic wire lifecycle + snapshot carry).
# Appended last to preserve NMAKE target build order.
add_executable(entity_dormant_probe
  tools/entity_dormant_probe.cpp)
target_include_directories(entity_dormant_probe PRIVATE include)
target_link_libraries(entity_dormant_probe PRIVATE tf2_core ${TF2_DEMO_HEADER_LIBS})
target_compile_definitions(entity_dormant_probe PRIVATE ${TF2_DEMO_HEADER_DEFINES})
set_target_properties(entity_dormant_probe PROPERTIES WIN32_EXECUTABLE OFF)

# CA-02b: interpolated entity transform view self-test probe (/W4 /permissive-).
# src/anim_trace.cpp is compiled here as well because the probe asserts the
# interp: line verbatim and that formatter now lives in the G-8 destination TU
# (MASTER-TASKLIST section 2.7). It is not part of the tf2 library list, so the
# symbol appears in exactly one object per target.
add_executable(entity_interp_view_probe
  tools/entity_interp_view_probe.cpp
  src/anim_trace.cpp)
target_include_directories(entity_interp_view_probe PRIVATE include)
target_link_libraries(entity_interp_view_probe PRIVATE tf2_core ${TF2_DEMO_HEADER_LIBS})
target_compile_definitions(entity_interp_view_probe PRIVATE ${TF2_DEMO_HEADER_DEFINES})
set_target_properties(entity_interp_view_probe PROPERTIES WIN32_EXECUTABLE OFF)

# CA-02c: single-point interpolation core self-test probe. Header-only core
# (include/entity_interp.h), so the target needs no library source of its own;
# linking tf2_core gives it the same /W4 warning level as every protocol probe.
# Note this probe does NOT itself receive /permissive-: that flag is set on
# tf2_core and on named targets, not inherited here.
# Appended last to preserve NMAKE target build order.
add_executable(entity_interp_probe
  tools/entity_interp_probe.cpp)
target_include_directories(entity_interp_probe PRIVATE include)
target_link_libraries(entity_interp_probe PRIVATE tf2_core ${TF2_DEMO_HEADER_LIBS})
target_compile_definitions(entity_interp_probe PRIVATE ${TF2_DEMO_HEADER_DEFINES})
set_target_properties(entity_interp_probe PROPERTIES WIN32_EXECUTABLE OFF)
