cmake_minimum_required(VERSION 3.25)
project(simpleTerminal LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(WIN32)
  # windows.h defines min/max macros that break std::min/std::max.
  add_compile_definitions(NOMINMAX)
endif()

include(cmake/Warnings.cmake)
include(cmake/Dependencies.cmake)

enable_testing()

# Dependency direction: app -> renderer -> platform / core. core depends on nothing.
add_subdirectory(src/core)
add_subdirectory(src/platform)
add_subdirectory(src/renderer)
add_subdirectory(src/app)
add_subdirectory(tests)
add_subdirectory(bench)

option(ST_BUILD_FUZZ "Build the libFuzzer targets (preset linux-clang-fuzz)" OFF)
if(ST_BUILD_FUZZ)
  add_subdirectory(fuzz)
endif()
