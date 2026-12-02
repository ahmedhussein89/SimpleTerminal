include(Catch)

add_executable(st_tests core_test.cpp arena_test.cpp)
target_sources(st_tests PRIVATE vt_parser_test.cpp)
target_sources(st_tests PRIVATE style_test.cpp scrollback_test.cpp grid_test.cpp)
target_sources(st_tests PRIVATE terminal_test.cpp key_encode_test.cpp)
target_link_libraries(st_tests PRIVATE st_core Catch2::Catch2WithMain)
st_set_warnings(st_tests)
catch_discover_tests(st_tests)

# Instance building of the renderer: pure CPU code, no GL context.
add_executable(st_renderer_tests renderer_test.cpp)
target_link_libraries(st_renderer_tests PRIVATE st_renderer Catch2::Catch2WithMain)
st_set_warnings(st_renderer_tests)
catch_discover_tests(st_renderer_tests)

add_executable(st_platform_tests memory_test.cpp log_off_test.cpp thread_test.cpp)
if(NOT WIN32)
  # Captures fd 2 through a pipe; POSIX only.
  target_sources(st_platform_tests PRIVATE log_test.cpp)
  # Spawns real child processes; the Windows ConPTY backend is not implemented yet.
  target_sources(st_platform_tests PRIVATE pty_test.cpp)
  # Opens a real X window; skips itself when there is no X server.
  target_sources(st_platform_tests PRIVATE window_test.cpp)
  # Opens a real X window and EGL context; skips itself when there is no X server.
  target_sources(st_platform_tests PRIVATE gpu_test.cpp)
  # FreeType + fontconfig; skips itself when the machine has no font.
  target_sources(st_platform_tests PRIVATE font_test.cpp)
endif()
target_link_libraries(st_platform_tests PRIVATE st_core st_platform Catch2::Catch2WithMain)
st_set_warnings(st_platform_tests)
catch_discover_tests(st_platform_tests)

if(NOT WIN32)
  # Runs real commands through the headless driver; POSIX only.
  add_executable(st_headless_tests headless_test.cpp)
  target_link_libraries(st_headless_tests PRIVATE st_headless_lib Catch2::Catch2WithMain)
  st_set_warnings(st_headless_tests)
  catch_discover_tests(st_headless_tests)

  # Golden byte streams (tests/golden/*.rec + *.txt) replayed without a pty. The data
  # directory is found through this definition, so any build directory works.
  add_executable(st_golden_tests golden_test.cpp)
  target_compile_definitions(st_golden_tests PRIVATE ST_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/golden")
  target_link_libraries(st_golden_tests PRIVATE st_headless_lib Catch2::Catch2WithMain)
  st_set_warnings(st_golden_tests)
  catch_discover_tests(st_golden_tests)
endif()
