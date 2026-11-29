# Development tools (not shipped with the application).
#
# symbolc regenerates share/symbols (the symbol library: one .vkd per symbol
# plus index.json) through the Document API rather than hand-written SQL, so the
# shipped library is reproducible from source.
add_executable(symbolc symbols-gen.cpp)
target_link_libraries(symbolc PRIVATE vikicore)
