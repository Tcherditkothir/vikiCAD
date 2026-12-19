find_package(Catch2 3 REQUIRED)
find_package(PkgConfig REQUIRED)
# test_solid_component hot-patches a saved .vkd (SQLite rows) directly.
find_package(SQLite3 REQUIRED)
# Independent decoder for the animated-WebP round-trip tests.
pkg_check_modules(WebPDemux REQUIRED IMPORTED_TARGET libwebpdemux)

add_executable(vikicad-tests
    test_version.cpp
    test_vec2d.cpp
    test_geom_util.cpp
    test_regions.cpp
    test_occt_smoke.cpp
    test_document.cpp
    test_new_doc_kinds.cpp
    test_transaction_scope.cpp
    test_commands.cpp
    test_store.cpp
    test_file_open.cpp
    test_solid_component.cpp
    test_entities2.cpp
    test_gear.cpp
    test_m2_commands.cpp
    test_cmd_ergonomics.cpp
    test_setcolor.cpp
    test_rect_profile.cpp
    test_snap.cpp
    test_hittest.cpp
    test_editops.cpp
    test_annotations.cpp
    test_m5.cpp
    test_m7_solids.cpp
    test_workplane_planes.cpp
    test_solidops_guards.cpp
    test_split_combine.cpp
    test_interference.cpp
    test_section.cpp
    test_pattern3d.cpp
    test_move3d_points.cpp
    test_sweep_loft.cpp
    test_silent_cancel.cpp
    test_symbols.cpp
    test_footprint.cpp
    test_wiring.cpp
    test_sch_align.cpp
    test_sch_drag.cpp
    test_sch_props.cpp
    test_sch_gateways.cpp
    test_stl_export.cpp
    test_stl_import.cpp
    test_step_color.cpp
    test_obj_export.cpp
    test_clipboard.cpp
    test_params.cpp
    test_sketch.cpp
    test_solid_ux1.cpp
    test_feature_tree.cpp
    test_feature_params.cpp
    test_standard_views.cpp
    test_drawing_view.cpp
    test_inspect.cpp
    test_describe.cpp
    test_featedit.cpp
    test_subshape_ops.cpp
    test_solid_metrics.cpp
    test_edgeops_mate_draft.cpp
    test_gerber.cpp
    test_gerber_export.cpp
    test_excellon.cpp
    test_excellon_export.cpp
    test_gerberkit.cpp
    test_cam_inspect.cpp
    test_cam_export.cpp
    test_layer_stack.cpp
    test_mindist.cpp
    test_eagle_import.cpp
    test_schdoc.cpp
    test_netlist.cpp
    test_sch_hierarchy.cpp
    test_pcbdoc.cpp
    test_pcbdoc_write.cpp
    test_pcblib.cpp
    test_kicadmod.cpp
    test_footprint3d.cpp
    test_footcheck.cpp
    test_importlib.cpp
    test_pcb3d.cpp
    test_schlib.cpp
    test_pcb_netlist.cpp
    test_pcb_netindex.cpp
    test_pcb_design.cpp
    test_query.cpp
    test_pcb_rulesets.cpp
    test_pcb_clearance.cpp
    test_pcb_constraints.cpp
    test_pcb_rules_ui.cpp
    test_crossselect.cpp
    test_pcb_gloss.cpp
    test_pcb_gloss_live.cpp
    test_pcb_inspect.cpp
    test_pcb_ratsnest.cpp
    test_pcb_route.cpp
    test_pcb_cross.cpp
    test_pcb_pushshove.cpp
    test_pcb_activeroute.cpp
    test_pcb_drag.cpp
    test_pcb_polygon.cpp
    test_pcb_eco.cpp
    test_pcb_padstack.cpp
    test_undo_gesture.cpp
    test_undo_count.cpp
    test_open_not_undoable.cpp
    test_keymap.cpp
    test_iges_import.cpp
    test_anim_chain.cpp
    test_anim_clip.cpp
    test_anim_fk.cpp
    test_anim_avatar.cpp
    test_webp_writer.cpp
    test_offscreen_render.cpp
    test_recent_files.cpp
    test_dialog_dirs.cpp
    test_library_index.cpp
)

# Committed golden files (synthetic Gerber fixtures, ...) and the DWG corpus
# bench's frozen manifest (tests/dwg/corpus.json, DWG-C5).
target_compile_definitions(vikicad-tests PRIVATE
    VIKICAD_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/golden"
    VIKICAD_DWG_CORPUS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/dwg")

# test_version.cpp compares the binary's version identity to the project VERSION
# declared in the top-level CMakeLists.txt (drift is then impossible), and runs
# the real CLI to check that --version answers it.
target_compile_definitions(vikicad-tests PRIVATE
    VIKICAD_CMAKE_LISTS="${CMAKE_SOURCE_DIR}/CMakeLists.txt")
if(TARGET vikicad-cli)
    target_compile_definitions(vikicad-tests PRIVATE
        VIKICAD_CLI_BIN="$<TARGET_FILE:vikicad-cli>")
    add_dependencies(vikicad-tests vikicad-cli)
endif()

if(VIKICAD_HAS_DXF)
    target_sources(vikicad-tests PRIVATE test_dxf_import.cpp test_dxf_roundtrip.cpp
                   test_dwg_export.cpp test_dwg_native.cpp test_dwg_corpus.cpp)
endif()

# GLB round-trip through the INDEPENDENT vendored reader (cgltf); the
# exporter itself builds without it.
if(VIKICAD_HAS_CGLTF)
    target_sources(vikicad-tests PRIVATE test_anim_glb.cpp)
    target_link_libraries(vikicad-tests PRIVATE cgltf)
endif()

target_link_libraries(vikicad-tests PRIVATE vikicore vikioffscreen
    Catch2::Catch2WithMain viki_warnings PkgConfig::WebPDemux)
# test_solid_component patches a saved .vkd's SQLite rows directly (the same
# hot-patch the PSY1014 build script performed), so it links SQLite itself.
target_link_libraries(vikicad-tests PRIVATE SQLite::SQLite3)

include(Catch)
catch_discover_tests(vikicad-tests)

# --- GUI tests --------------------------------------------------------------
# A real MainWindow (gui/ builds it as the `vikicad_gui` static library) driven
# by posted Qt events and the same local-socket verbs an agent uses. Only when
# the GUI was built at all, and only when Qt6Test is installed: a missing test
# module must not break the build of the product.
if(TARGET vikicad_gui)
    find_package(Qt6 QUIET COMPONENTS Test)
    if(TARGET Qt6::Test)
        add_subdirectory(gui)
    else()
        message(WARNING "Qt6Test not found — the GUI tests (vikicad-gui-tests) are skipped")
    endif()
endif()
