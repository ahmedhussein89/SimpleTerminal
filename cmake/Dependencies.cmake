include(FetchContent)

# SYSTEM: headers of fetched deps are system headers (no warnings from them).
# EXCLUDE_FROM_ALL: build only the dep targets we link.
FetchContent_Declare(
  fmt
  GIT_REPOSITORY https://github.com/fmtlib/fmt.git
  GIT_TAG 12.2.1
  GIT_SHALLOW ON
  SYSTEM
  EXCLUDE_FROM_ALL)

FetchContent_Declare(
  Catch2
  GIT_REPOSITORY https://github.com/catchorg/Catch2.git
  GIT_TAG v3.16.1
  GIT_SHALLOW ON
  SYSTEM
  EXCLUDE_FROM_ALL)

set(FMT_INSTALL OFF CACHE BOOL "" FORCE)
set(FMT_TEST OFF CACHE BOOL "" FORCE)
set(FMT_DOC OFF CACHE BOOL "" FORCE)
set(FMT_MODULE OFF CACHE BOOL "" FORCE)
set(FMT_OS OFF CACHE BOOL "" FORCE)
set(CATCH_INSTALL_DOCS OFF CACHE BOOL "" FORCE)
set(CATCH_INSTALL_EXTRAS OFF CACHE BOOL "" FORCE)
set(CATCH_ENABLE_WERROR OFF CACHE BOOL "" FORCE)

FetchContent_MakeAvailable(fmt Catch2)

# catch_discover_tests() lives in Catch2's extras.
list(APPEND CMAKE_MODULE_PATH ${catch2_SOURCE_DIR}/extras)
