# Optional clang-tidy run during the build (cmake --preset linux-clang-tidy).
# Applied per first-party target via st_set_warnings(), so FetchContent deps
# (fmt, Catch2) are never analysed.
option(ST_ENABLE_CLANG_TIDY "Run clang-tidy on first-party targets" OFF)

if(ST_ENABLE_CLANG_TIDY)
  find_program(ST_CLANG_TIDY NAMES clang-tidy-22 clang-tidy)
  if(NOT ST_CLANG_TIDY)
    message(FATAL_ERROR "ST_ENABLE_CLANG_TIDY is ON but clang-tidy was not found")
  endif()
  message(STATUS "clang-tidy enabled: ${ST_CLANG_TIDY}")
endif()

function(st_enable_clang_tidy target)
  if(ST_ENABLE_CLANG_TIDY)
    set_target_properties(
      ${target}
      PROPERTIES CXX_CLANG_TIDY
                 "${ST_CLANG_TIDY};--config-file=${PROJECT_SOURCE_DIR}/.clang-tidy;--warnings-as-errors=*")
  endif()
endfunction()
