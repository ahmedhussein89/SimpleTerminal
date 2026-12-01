if(WIN32)
  # The real app needs the ConPTY backend and the Win32 window (Phase 4).
  add_executable(simpleTerminal main_stub.cpp)
else()
  add_executable(simpleTerminal main.cpp)
endif()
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

if(NOT WIN32)
  # Opens a window and draws a sample terminal screen with the renderer; checked by eye.
  add_executable(st_window_smoke window_smoke.cpp)
  target_link_libraries(st_window_smoke PRIVATE st_renderer)
  st_set_warnings(st_window_smoke)
endif()
