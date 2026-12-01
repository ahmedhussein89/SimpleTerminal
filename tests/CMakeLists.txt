include(Catch)

add_executable(st_tests core_test.cpp)
target_link_libraries(st_tests PRIVATE st_core Catch2::Catch2WithMain)
st_set_warnings(st_tests)
catch_discover_tests(st_tests)
