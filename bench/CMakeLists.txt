# Built, but not registered with CTest. Run the binary directly.
add_executable(st_bench core_bench.cpp)
target_sources(st_bench PRIVATE vt_parser_bench.cpp)
target_link_libraries(st_bench PRIVATE st_core Catch2::Catch2WithMain)
st_set_warnings(st_bench)
