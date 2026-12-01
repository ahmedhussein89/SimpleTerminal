add_executable(simpleTerminal main.cpp)
target_link_libraries(simpleTerminal PRIVATE st_renderer fmt::fmt)
st_set_warnings(simpleTerminal)

if(NOT WIN32)
  # Headless driver: pty + parser + grid dump. Linux only until the ConPTY backend exists.
  add_library(st_headless_lib STATIC headless_run.cpp)
  target_link_libraries(st_headless_lib PUBLIC st_core st_platform)
  st_set_warnings(st_headless_lib)

  add_executable(st_headless headless_main.cpp)
  target_link_libraries(st_headless PRIVATE st_headless_lib)
  st_set_warnings(st_headless)
endif()
