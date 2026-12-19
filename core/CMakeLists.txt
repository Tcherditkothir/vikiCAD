find_package(SQLite3 REQUIRED)
find_package(PkgConfig REQUIRED)
# zlib: an .IntLib keeps its PCB libraries as one prefix byte + a zlib stream
# (io/altium/PcbLibIo.cpp), so the footprint reader inflates them itself.
find_package(ZLIB REQUIRED)
# WebPAnimEncoder for the animation module's .webp loops (libwebp-dev).
pkg_check_modules(WebPMux REQUIRED IMPORTED_TARGET libwebpmux libwebp)

add_library(vikicore STATIC
    Version.cpp
    geom/Vec2d.cpp
    geom/Xform2d.cpp
    geom/GeomUtil.cpp
    geom/Intersect.cpp
    geom/Regions.cpp
    geom/GearGeometry.cpp
    doc/Entity.cpp
    doc/Entities.cpp
    doc/EntityFactory.cpp
    doc/Document.cpp
    doc/NewDocument.cpp
    doc/GerberRole.cpp
    doc/EntitiesEx.cpp
    doc/RectProfile.cpp
    doc/Annotations.cpp
    doc/Block.cpp
    doc/ArrayEntity.cpp
    doc/StickyNote.cpp
    doc/ParamTable.cpp
    doc/SheetInfo.cpp
    render/HitTest.cpp
    render/StandardViews.cpp
    render/DrawingProjection.cpp
    snap/SnapEngine.cpp
    cmd/Input.cpp
    cmd/CommandProcessor.cpp
    cmd/Commands2D.cpp
    cmd/CommandsArrange.cpp
    cmd/CommandsCrossSelect.cpp
    cmd/CommandsDraw2.cpp
    cmd/CommandsLayer.cpp
    cmd/CommandsModify.cpp
    cmd/CommandsClipboard.cpp
    cmd/CommandsEdit.cpp
    cmd/CommandsAnnotate.cpp
    cmd/CommandsBlock.cpp
    cmd/CommandsArrayNote.cpp
    cmd/CommandsLayout.cpp
    cmd/Commands3D.cpp
    cmd/Commands3DFinish.cpp
    cmd/CommandsMeasure.cpp
    cmd/CommandsCam.cpp
    cmd/CommandsGear.cpp
    cmd/CommandsAssembly.cpp
    cmd/CommandsPattern3D.cpp
    cmd/CommandsParam.cpp
    cmd/CommandsSketch.cpp
    cmd/CommandsInspect.cpp
    cmd/CommandsDescribe.cpp
    cmd/CommandsSch.cpp
    cmd/CommandsHierarchy.cpp
    cmd/CommandsSchGateways.cpp
    cmd/CommandsPcb.cpp
    cmd/CommandsPcbDrag.cpp
    cmd/CommandsPcbPoly.cpp
    cmd/CommandsPcbInspect.cpp
    cmd/CommandsPcbRatsnest.cpp
    cmd/CommandsPcbActiveRoute.cpp
    cmd/CommandsPcbExport.cpp
    cmd/Keymap.cpp
    cmd/CommandsKeys.cpp
    cmd/CommandsConstraints.cpp
    cmd/CommandsPcbRules.cpp
    cmd/CommandsPcbEco.cpp
    cmd/CommandsPcbPadStack.cpp
    cmd/CommandsFootprint.cpp
    cmd/CommandsPcb3d.cpp
    sch/Geometry.cpp
    sch/Netlist.cpp
    sch/Drag.cpp
    sch/Hierarchy.cpp
    sch/NetlistExport.cpp
    sch/SchPlot.cpp
    sch/TitleBlock.cpp
    sch/SymbolLib.cpp
    sch/Wiring.cpp
    sch/Annotate.cpp
    sch/Props.cpp
    cmd/CommandsWiring.cpp
    cmd/CommandsSymbol.cpp
    cmd/CommandsSymbolGateways.cpp
    cmd/CommandsImportLib.cpp
    cmd/CommandsSchProps.cpp
    pcb/Connectivity.cpp
    pcb/Ratsnest.cpp
    pcb/ActiveRoute.cpp
    pcb/NetClass.cpp
    pcb/DesignRules.cpp
    pcb/RuleSets.cpp
    pcb/ClearanceMatrix.cpp
    pcb/Constraints.cpp
    pcb/RuleEdit.cpp
    pcb/EffectiveRules.cpp
    pcb/CrossSelect.cpp
    pcb/Inspect.cpp
    pcb/NetIndex.cpp
    pcb/Drc.cpp
    pcb/Eco.cpp
    pcb/LayerTable.cpp
    pcb/PadStack.cpp
    pcb/Route.cpp
    pcb/Drag.cpp
    pcb/Polygon.cpp
    pcb/Gloss.cpp
    pcb/FootprintLib.cpp
    pcb/Footprint3d.cpp
    pcb/Placement3d.cpp
    pcb/Board3d.cpp
    pcb/Copper3d.cpp
    pcb/Footcheck.cpp
    query/Query.cpp
    query/Mask.cpp
    cmd/CommandsQuery.cpp
    cmd/CommandsFeatEdit.cpp
    cmd/CommandsSubShapeOps.cpp
    edit/Arrange.cpp
    edit/EditOps.cpp
    edit/MinDist.cpp
    io/NativeStore.cpp
    io/ClipboardIo.cpp
    io/FileOpen.cpp
    io/DwgNativeReader.cpp
    io/DwgRoute.cpp
    io/QueryJson.cpp
    io/RecentFiles.cpp
    io/DialogDirs.cpp
    io/LibraryIndex.cpp
    io/PdfPlotter.cpp
    script/ScriptRunner.cpp
    solid/OcctOps.cpp
    solid/SolidEntity.cpp
    solid/SolidOps.cpp
    solid/SolidMetrics.cpp
    solid/FeatureTree.cpp
    solid/FeatureParams.cpp
    solid/SubShape.cpp
    anim/Chain.cpp
    anim/AnimClip.cpp
    anim/ForwardKinematics.cpp
    anim/Avatar.cpp
    anim/GlbExporter.cpp
    io/OcctMessages.cpp
    io/StepIo.cpp
    io/StlIo.cpp
    io/ObjIo.cpp
    io/GerberIo.cpp
    io/EagleImporter.cpp
    io/SchDocIo.cpp
    io/KicadSchIo.cpp
    io/SexpRead.cpp
    io/PcbDocIo.cpp
    io/PcbDocPadStack.cpp
    io/PcbDocWriter.cpp
    io/ZipArchive.cpp
    io/ComponentArchive.cpp
    io/ComponentLibrary.cpp
    io/altium/Cfb.cpp
    io/altium/CfbWriter.cpp
    io/altium/Board6Io.cpp
    io/altium/PcbLibIo.cpp
    io/altium/PcbLibBlock.cpp
    io/altium/PcbLibWriter.cpp
    io/SymbolBridge.cpp
    io/altium/SchLibIo.cpp
    io/kicad/KicadSymIo.cpp
    io/kicad/KicadModIo.cpp
    io/kicad/KicadModBlock.cpp
    io/kicad/KicadModWriter.cpp
    io/GerberWriter.cpp
    io/ExcellonIo.cpp
    io/ExcellonWriter.cpp
    io/GerberKit.cpp
    io/GerberKitWriter.cpp
    io/WebpAnimWriter.cpp
)

if(VIKICAD_HAS_DXF)
    target_sources(vikicore PRIVATE io/DxfImporter.cpp io/DxfExporter.cpp
                   io/DwgExporter.cpp)
endif()

target_include_directories(vikicore PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
# Generated version identity (VersionInfo.h): project version + short commit SHA,
# configured by the top-level CMakeLists.txt. Never a hand-typed constant.
target_include_directories(vikicore PUBLIC ${CMAKE_BINARY_DIR}/generated/vikicad)

# The symbol library shipped with the repository (share/symbols: .vkd files plus
# index.json). Compiled in so a build-tree binary finds it without an install
# step; $VIKICAD_SYMBOLS overrides the search list at run time.
target_compile_definitions(vikicore PRIVATE
    VIKICAD_SYMBOL_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../share/symbols")
# The FOOTPRINT library (share/footprints, LIB-1), on exactly the same rule:
# compiled in for a build-tree run, $VIKICAD_FOOTPRINTS overrides at run time.
target_compile_definitions(vikicore PRIVATE
    VIKICAD_FOOTPRINT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../share/footprints")

# Qt6::Gui is for font metrics / QPainterPath only — QtWidgets is forbidden here.
target_link_libraries(vikicore
    PUBLIC
        Qt6::Core
        Qt6::Gui
    PUBLIC
        # OCCT modeling toolkits — public because SolidEntity.h exposes
        # TopoDS_Shape to consumers (visualization stays out of core).
        TKernel TKMath TKG2d TKG3d TKGeomBase TKGeomAlgo
        TKBRep TKTopAlgo TKPrim TKBO TKBool TKFillet TKOffset
        TKDESTEP TKDEIGES TKXSBase TKShHealing
        TKMesh TKDESTL
    PRIVATE
        viki_warnings
        SQLite::SQLite3
        ZLIB::ZLIB
        PkgConfig::WebPMux
)
target_include_directories(vikicore SYSTEM PUBLIC ${OpenCASCADE_INCLUDE_DIR})

if(VIKICAD_HAS_DXF)
    target_link_libraries(vikicore PRIVATE dxfrw)
    target_compile_definitions(vikicore PUBLIC VIKICAD_HAS_DXF=1)
endif()
