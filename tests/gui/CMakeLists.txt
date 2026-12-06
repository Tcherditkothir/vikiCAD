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

# The window runs on the offscreen QPA: a GUI proof must not need a screen
# (the binaries also set it themselves, so a direct run behaves the same).
set_tests_properties(vikicad-gui-tests vikicad-gui-tabs-tests
                     vikicad-gui-open-multi-tests vikicad-gui-sch-drag-tests
                     vikicad-gui-recent-tests
    PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
