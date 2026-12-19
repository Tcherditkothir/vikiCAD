# The GUI tests build the real MainWindow against the static library and drive
# it with posted Qt events + the local-socket verbs an agent uses. One
# executable per harness: each file owns a main() and its own private socket.
add_executable(vikicad-gui-tests test_drop.cpp)
target_link_libraries(vikicad-gui-tests PRIVATE vikicad_gui Qt6::Test)
add_test(NAME vikicad-gui-tests COMMAND vikicad-gui-tests)

# t_f8cdf536 — document tabs: two documents open, switch away and back (the
# selection AND the camera come back), close a modified one (refused over IPC).
add_executable(vikicad-gui-tabs-tests test_tabs.cpp)
target_link_libraries(vikicad-gui-tabs-tests PRIVATE vikicad_gui Qt6::Test)
add_test(NAME vikicad-gui-tabs-tests COMMAND vikicad-gui-tabs-tests)

# t_839cde4f — File > New Schematic / New PCB and its IPC twin: real menu
# actions triggered, typed tabs, chip/title/mode read back, Ctrl+N unchanged.
add_executable(vikicad-gui-new-kinds-tests test_new_kinds.cpp)
target_link_libraries(vikicad-gui-new-kinds-tests PRIVATE vikicad_gui Qt6::Test)
add_test(NAME vikicad-gui-new-kinds-tests COMMAND vikicad-gui-new-kinds-tests)

# t_bd5a0302 — File>Open with several files: routed by CONTENT (documents -> one
# tab each, a fab selection -> one kit), refusals are command-bar lines, and
# native file dialogs are off (coredump 3246119: KJob::kill under a modal raised
# from the file picker's event loop).
add_executable(vikicad-gui-open-multi-tests test_open_multi.cpp)
target_link_libraries(vikicad-gui-open-multi-tests PRIVATE vikicad_gui Qt6::Test)
add_test(NAME vikicad-gui-open-multi-tests COMMAND vikicad-gui-open-multi-tests)

# t_c6b2fa73 — schematic DRAG: press/move/release on a real sheet, one undo,
# `query ui` publishes the gesture, and a net conflict is refused by name.
add_executable(vikicad-gui-sch-drag-tests test_sch_drag.cpp)
target_link_libraries(vikicad-gui-sch-drag-tests PRIVATE vikicad_gui Qt6::Test)
add_test(NAME vikicad-gui-sch-drag-tests COMMAND vikicad-gui-sch-drag-tests)

# t_1e902acf — File > Open recent: the store survives a restart, a vanished
# file stays greyed "(introuvable)", and `query recent` publishes counters.
add_executable(vikicad-gui-recent-tests test_recent_files.cpp)
target_link_libraries(vikicad-gui-recent-tests PRIVATE vikicad_gui Qt6::Test)
add_test(NAME vikicad-gui-recent-tests COMMAND vikicad-gui-recent-tests)

# t_a27ebb22 — OUVRIR-FICHIER: the file dialog's start folder + readable places
# sidebar, `query ui.openDialog` state, and a real QFileDialog proof (no exec).
add_executable(vikicad-gui-open-dialog-tests test_open_dialog.cpp)
target_link_libraries(vikicad-gui-open-dialog-tests PRIVATE vikicad_gui Qt6::Test)
add_test(NAME vikicad-gui-open-dialog-tests COMMAND vikicad-gui-open-dialog-tests)

# t_9033f8ed — LIB-13: the native library browser, driven by the `library` IPC
# verb: the shipped 5+2 population, incremental filter, Place -> one command
# and one undo, and a footprint on a sheet refused by name.
add_executable(vikicad-gui-library-tests test_library.cpp)
target_link_libraries(vikicad-gui-library-tests PRIVATE vikicad_gui Qt6::Test)
add_test(NAME vikicad-gui-library-tests COMMAND vikicad-gui-library-tests)

# t_5a6651a6 — LIB-14: drag a row from the library panel onto the canvas:
# real posted QDragEnter/QDrop events, one command/one undo, the world point,
# the refusal outside the canvas, and the `drop library` IPC verb.
add_executable(vikicad-gui-library-drag-tests test_library_drag.cpp)
target_link_libraries(vikicad-gui-library-drag-tests PRIVATE vikicad_gui Qt6::Test)
add_test(NAME vikicad-gui-library-drag-tests COMMAND vikicad-gui-library-drag-tests)

# t_45cbcfde — PASSERELLE: the agent dock, proved with a fake backend (no
# network, no real gh, no hermes process) + the real MainWindow IPC verb.
add_executable(vikicad-gui-passerelle-tests test_passerelle.cpp)
target_link_libraries(vikicad-gui-passerelle-tests PRIVATE vikicad_gui Qt6::Test)
add_test(NAME vikicad-gui-passerelle-tests COMMAND vikicad-gui-passerelle-tests)

# The window runs on the offscreen QPA: a GUI proof must not need a screen
# (the binaries also set it themselves, so a direct run behaves the same).
set_tests_properties(vikicad-gui-tests vikicad-gui-tabs-tests
                     vikicad-gui-new-kinds-tests
                     vikicad-gui-open-multi-tests vikicad-gui-sch-drag-tests
                     vikicad-gui-recent-tests vikicad-gui-open-dialog-tests
                     vikicad-gui-library-tests
                     vikicad-gui-library-drag-tests
                     vikicad-gui-passerelle-tests
    PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
