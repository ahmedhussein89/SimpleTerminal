if(WIN32)
  set(ST_PLATFORM_SOURCES win32/platform_win32.cpp win32/memory_win32.cpp win32/log_win32.cpp win32/pty_win32.cpp)
else()
  set(ST_PLATFORM_SOURCES linux/platform_linux.cpp linux/memory_linux.cpp linux/log_linux.cpp linux/pty_linux.cpp)
endif()

add_library(st_platform STATIC ${ST_PLATFORM_SOURCES})
target_include_directories(st_platform PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(st_platform PUBLIC fmt::fmt)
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
