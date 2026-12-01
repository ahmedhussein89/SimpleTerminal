add_library(st_renderer STATIC renderer.cpp)
target_link_libraries(st_renderer PUBLIC st_platform)
st_set_warnings(st_renderer)
