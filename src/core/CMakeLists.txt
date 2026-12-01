add_library(st_core STATIC core.cpp)
# Include root is src/, so headers read #include "core/core.hpp".
target_include_directories(st_core PUBLIC ${PROJECT_SOURCE_DIR}/src)
st_set_warnings(st_core)
