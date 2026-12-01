# libFuzzer target for the VT parser. Only built with -DST_BUILD_FUZZ=ON (preset
# linux-clang-fuzz); the preset adds the sanitizer and coverage flags to every target.
add_executable(st_vt_parser_fuzz vt_parser_fuzz.cpp)
target_link_libraries(st_vt_parser_fuzz PRIVATE st_core)
# The fuzzer runtime (provides main) is linked into this target only.
target_link_options(st_vt_parser_fuzz PRIVATE -fsanitize=fuzzer)
st_set_warnings(st_vt_parser_fuzz)
