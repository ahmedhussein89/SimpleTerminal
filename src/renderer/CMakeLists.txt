add_library(st_renderer STATIC renderer.cpp cell_instances.cpp)
target_link_libraries(st_renderer PUBLIC st_platform st_core)
if(NOT WIN32)
  # OpenGL renderer. Needs <GL/glcorearb.h>; the Windows build has to bundle it first.
  target_sources(st_renderer PRIVATE gl_loader.cpp gl_renderer.cpp)
endif()
st_set_warnings(st_renderer)
