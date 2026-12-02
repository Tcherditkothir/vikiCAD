# The GUI tests build the real MainWindow against the static library and drive
# it with posted Qt events + the local-socket verbs an agent uses.
add_executable(vikicad-gui-tests test_drop.cpp)
target_link_libraries(vikicad-gui-tests PRIVATE vikicad_gui Qt6::Test)
add_test(NAME vikicad-gui-tests COMMAND vikicad-gui-tests)
# The window runs on the offscreen QPA: a GUI proof must not need a screen
# (the binary also sets it itself, so a direct run behaves the same).
set_tests_properties(vikicad-gui-tests PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
