add_library(st_core STATIC core.cpp arena.cpp)
target_sources(st_core PRIVATE vt_parser.cpp)
target_sources(st_core PRIVATE style.cpp scrollback.cpp grid.cpp)
target_sources(st_core PRIVATE terminal.cpp grid_dump.cpp key_encode.cpp)
# Include root is src/, so headers read #include "core/core.hpp".
target_include_directories(st_core PUBLIC ${PROJECT_SOURCE_DIR}/src)
st_set_warnings(st_core)
