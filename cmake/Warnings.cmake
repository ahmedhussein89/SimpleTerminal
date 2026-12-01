# Per-compiler warning flags live here and nowhere else.
# Applied per target (never globally) so third-party code is not built with -Werror.
include(${CMAKE_CURRENT_LIST_DIR}/ClangTidy.cmake)

function(st_set_warnings target)
  if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    # clang-cl
    target_compile_options(${target} PRIVATE /W4 /WX)
  else()
    # clang
    target_compile_options(
      ${target}
      PRIVATE -Wall
              -Wextra
              -Werror
              -Wshadow
              -Wconversion
              -Wsign-conversion
              -Wold-style-cast
              -Wnull-dereference
              -Wdouble-promotion
              -Wformat=2
              -Wimplicit-fallthrough)
  endif()
  st_enable_clang_tidy(${target})
endfunction()
