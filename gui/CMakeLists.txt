# The window and its panels live in a STATIC LIBRARY so a test can BUILD one:
# a GUI feature that can only be proven by moving a mouse is not proven at all
# (tests/gui posts real QDragEnter/QDrop events to this window). `vikicad`
# itself is main.cpp plus that library — one definition of the window.
add_library(vikicad_gui STATIC
    MainWindow.cpp
    FileDialog.cpp
    PreferencesDialog.cpp
    Theme.cpp
    canvas/CanvasWidget.cpp
    panels/CommandBar.cpp
    panels/LayerPanel.cpp
    panels/BoardSetupPanel.cpp
    panels/RuleInspectorPanel.cpp
    panels/NetPanel.cpp
    panels/DrcPanel.cpp
    panels/LibraryPanel.cpp
    panels/PasserellePanel.cpp
    panels/PropertiesPanel.cpp
    panels/AssemblyPanel.cpp
    panels/TimelinePanel.cpp
    panels/ToolPanels.cpp
    ipc/RpcServer.cpp
    occview/OcctViewWidget.cpp
)

target_include_directories(vikicad_gui PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(vikicad_gui PUBLIC vikicore Qt6::Widgets Qt6::Network viki_warnings
    TKV3d TKService TKOpenGl)
set_target_properties(vikicad_gui PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_executable(vikicad main.cpp)
target_link_libraries(vikicad PRIVATE vikicad_gui)
