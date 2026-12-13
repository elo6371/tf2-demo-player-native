# ---------------------------------------------------------------------------
# T75 (2026-10-28): split out of native/CMakeLists.txt (HEAD db3316e).
#
# world material / geometry / coverage / lighting / feature / terrain blend.
#
# The text below is the ORIGINAL lines 261-309 of native/CMakeLists.txt, moved
# verbatim: no target name, source list, link line, compile definition, compile
# option, install rule or cache variable was edited, added or re-ordered.  The
# include() order in ../CMakeLists.txt is the original statement order, so
# target creation order -- which is the NMAKE build order, and therefore which
# targets a failed link truncates -- is unchanged as well.
#
# Targets defined here: world_material_probe world_geometry_probe material_coverage_probe lighting_semantics_probe world_feature_probe terrain_blend_probe leaf_ambient_probe
# T75-BODY-START
# ---------------------------------------------------------------------------
# The world material and lighting capability layer. Shared with the product
# (the renderer publishes its readings from it) rather than inlined into
# native_renderer.cpp for the same reason viewmodel_material.cpp is shared: a
# gate that asserts the two agree is only non-circular if there is one
# implementation to agree with.
add_executable(world_material_probe tools/world_material_probe.cpp )
target_link_libraries(world_material_probe PRIVATE tf2_core ${TF2_DEMO_HEADER_LIBS})
add_executable(world_geometry_probe tools/world_geometry_probe.cpp )
target_link_libraries(world_geometry_probe PRIVATE tf2_core ${TF2_DEMO_HEADER_LIBS})
target_include_directories(world_geometry_probe PRIVATE include third_party/lzma)
set_target_properties(world_geometry_probe PROPERTIES WIN32_EXECUTABLE OFF)
target_include_directories(world_material_probe PRIVATE include third_party/lzma)
set_target_properties(world_material_probe PROPERTIES WIN32_EXECUTABLE OFF)

# T12: the terrain blend resources and the per-vertex weight. Links the same
# parser, VMT reader and VPK reader the product uses, plus world_material.cpp
# for `bspPakfileEntry` -- the third store the lookup policy has to reach.
# T19: the material-coverage probe. It drives world_tile_atlas and
# world_material_features -- the two modules the product uses -- over a synthetic
# material set and over a real map, so the gate can assert the plan and the
# feature classification without a GPU.
add_executable(material_coverage_probe tools/material_coverage_probe.cpp)
target_link_libraries(material_coverage_probe PRIVATE tf2_core ${TF2_DEMO_HEADER_LIBS})
target_include_directories(material_coverage_probe PRIVATE include third_party/lzma)
set_target_properties(material_coverage_probe PROPERTIES WIN32_EXECUTABLE OFF)

# T24: the six lighting/shader controls. The probe links the same ledger the
# product's trace reads, so its rows and the product's rows cannot disagree
# about what "declared", "requested" and "effective" mean.
add_executable(lighting_semantics_probe tools/lighting_semantics_probe.cpp)
target_link_libraries(lighting_semantics_probe PRIVATE tf2_core ${TF2_DEMO_HEADER_LIBS})
target_include_directories(lighting_semantics_probe PRIVATE include third_party/lzma)
set_target_properties(lighting_semantics_probe PROPERTIES WIN32_EXECUTABLE OFF)

# T27: the per-material feature path (normal layers, detail layer). Links
# world_tile_atlas.cpp for `worldFeatureTileRect`, so the probe and the renderer
# scale a tile rectangle with one function.
add_executable(world_feature_probe tools/world_feature_probe.cpp)
target_link_libraries(world_feature_probe PRIVATE tf2_core ${TF2_DEMO_HEADER_LIBS})
target_include_directories(world_feature_probe PRIVATE include third_party/lzma)
set_target_properties(world_feature_probe PROPERTIES WIN32_EXECUTABLE OFF)

add_executable(terrain_blend_probe tools/terrain_blend_probe.cpp )
target_link_libraries(terrain_blend_probe PRIVATE tf2_core ${TF2_DEMO_HEADER_LIBS})
target_include_directories(terrain_blend_probe PRIVATE include third_party/lzma)
set_target_properties(terrain_blend_probe PROPERTIES WIN32_EXECUTABLE OFF)
# T105/task-37: the leaf ambient cube. Reads lump 52/51 (per-leaf index) and 56/55
# (28-byte samples) through BspParser, and asks the same three questions of a
# fixture, a map, a map corpus and a demo tick. No GPU: whether a cube brightens
# a pixel is a capture's question, not this probe's.
add_executable(leaf_ambient_probe tools/leaf_ambient_probe.cpp)
target_link_libraries(leaf_ambient_probe PRIVATE tf2_core ${TF2_DEMO_HEADER_LIBS})
target_include_directories(leaf_ambient_probe PRIVATE include third_party/lzma)
set_target_properties(leaf_ambient_probe PROPERTIES WIN32_EXECUTABLE OFF)

# D-21 Step 28 Step A (2026-12-01, E/map-materials): the default-off face-drop
# audit probe. Calls BspParser::parse with collectSkippedForAudit = true and
# dumps every face/triangle the parser drops (skipped-brush / nodraw /
# hint-skip) with face id, model, entity classname and SURF_* flags. It is a
# probe target, not a product CLI switch: main.cpp gains no flag (D-21 ruling
# §执行方式). The join with the hole-account's unexplained pixels is
# tools/world-hole-classify-join.py.
add_executable(world_hole_classify_probe tools/world_hole_classify_probe.cpp)
target_link_libraries(world_hole_classify_probe PRIVATE tf2_core ${TF2_DEMO_HEADER_LIBS})
target_include_directories(world_hole_classify_probe PRIVATE include third_party/lzma)
set_target_properties(world_hole_classify_probe PROPERTIES WIN32_EXECUTABLE OFF)
