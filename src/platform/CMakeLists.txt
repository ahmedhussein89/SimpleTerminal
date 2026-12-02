if(WIN32)
  set(ST_PLATFORM_SOURCES win32/platform_win32.cpp win32/memory_win32.cpp win32/log_win32.cpp win32/pty_win32.cpp win32/thread_win32.cpp)
else()
  set(ST_PLATFORM_SOURCES linux/platform_linux.cpp linux/memory_linux.cpp linux/log_linux.cpp linux/pty_linux.cpp linux/thread_linux.cpp
                          linux/window_xcb.cpp linux/gl_egl.cpp linux/font_freetype.cpp)
endif()

add_library(st_platform STATIC ${ST_PLATFORM_SOURCES})
target_include_directories(st_platform PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(st_platform PUBLIC fmt::fmt)
if(NOT WIN32)
  find_package(Threads REQUIRED)
  target_link_libraries(st_platform PRIVATE Threads::Threads)
  # X11 through xcb (no Xlib) and OpenGL through EGL. Dev packages: libxcb1-dev libegl-dev libgl-dev.
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(ST_XCB REQUIRED IMPORTED_TARGET xcb)
  # Keyboard: xkbcommon with its X11 helper. Dev packages: libxkbcommon-dev libxkbcommon-x11-dev libxcb-xkb-dev.
  pkg_check_modules(ST_XKB REQUIRED IMPORTED_TARGET xkbcommon xkbcommon-x11 xcb-xkb)
  pkg_check_modules(ST_EGL REQUIRED IMPORTED_TARGET egl)
  pkg_check_modules(ST_GL REQUIRED IMPORTED_TARGET gl)
  # Fonts: FreeType rasterizes, fontconfig finds the file. Dev packages: libfreetype-dev libfontconfig-dev.
  pkg_check_modules(ST_FREETYPE REQUIRED IMPORTED_TARGET freetype2)
  pkg_check_modules(ST_FONTCONFIG REQUIRED IMPORTED_TARGET fontconfig)
  target_link_libraries(st_platform PRIVATE PkgConfig::ST_XCB PkgConfig::ST_XKB PkgConfig::ST_EGL PkgConfig::ST_GL
                                            PkgConfig::ST_FREETYPE PkgConfig::ST_FONTCONFIG)
endif()
st_set_warnings(st_platform)

# Compile-time log level: DEBUG, INFO, WARN, ERROR or OFF. Empty means DEBUG in
# Debug builds and INFO otherwise.
set(ST_LOG_LEVEL "" CACHE STRING "Log level: DEBUG, INFO, WARN, ERROR, OFF (empty = by build type)")
if(ST_LOG_LEVEL)
  target_compile_definitions(st_platform PUBLIC ST_LOG_LEVEL=ST_LOG_LEVEL_${ST_LOG_LEVEL})
else()
  target_compile_definitions(st_platform PUBLIC
                             ST_LOG_LEVEL=ST_LOG_LEVEL_$<IF:$<CONFIG:Debug>,DEBUG,INFO>)
endif()
