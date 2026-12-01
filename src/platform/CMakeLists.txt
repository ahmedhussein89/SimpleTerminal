if(WIN32)
  set(ST_PLATFORM_SOURCES win32/platform_win32.cpp)
else()
  set(ST_PLATFORM_SOURCES linux/platform_linux.cpp)
endif()

add_library(st_platform STATIC ${ST_PLATFORM_SOURCES})
target_include_directories(st_platform PUBLIC ${PROJECT_SOURCE_DIR}/src)
st_set_warnings(st_platform)
