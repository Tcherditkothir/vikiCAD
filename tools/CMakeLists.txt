# Development tools (not shipped with the application).
#
# symbolc regenerates share/symbols (the symbol library: one .vkd per symbol
# plus index.json) through the Document API rather than hand-written SQL, so the
# shipped library is reproducible from source.
add_executable(symbolc symbols-gen.cpp)
target_link_libraries(symbolc PRIVATE vikicore)

# footprintc regenerates share/footprints — the board twin of symbolc. Same
# rule: the library is built through the Document API, the pads through
# pcb::padGeometry, and the index is read back from the files it just wrote.
add_executable(footprintc footprints-gen.cpp)
target_link_libraries(footprintc PRIVATE vikicore)
