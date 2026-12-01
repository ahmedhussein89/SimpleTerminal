add_executable(simpleTerminal main.cpp)
target_link_libraries(simpleTerminal PRIVATE st_renderer fmt::fmt)
st_set_warnings(simpleTerminal)
