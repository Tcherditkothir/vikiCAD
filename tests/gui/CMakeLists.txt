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

# The window runs on the offscreen QPA: a GUI proof must not need a screen
# (the binaries also set it themselves, so a direct run behaves the same).
set_tests_properties(vikicad-gui-tests vikicad-gui-tabs-tests PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
