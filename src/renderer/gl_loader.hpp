#pragma once

#include <GL/glcorearb.h>

namespace st {

// The handful of OpenGL 3.3 core functions the renderer calls, loaded by name through
// gpu_proc_address (platform/gpu.hpp). Plain function pointers, no loader library.
struct GlFunctions {
  PFNGLCREATESHADERPROC create_shader = nullptr;
  PFNGLSHADERSOURCEPROC shader_source = nullptr;
  PFNGLCOMPILESHADERPROC compile_shader = nullptr;
  PFNGLGETSHADERIVPROC get_shaderiv = nullptr;
  PFNGLGETSHADERINFOLOGPROC get_shader_info_log = nullptr;
  PFNGLDELETESHADERPROC delete_shader = nullptr;
  PFNGLCREATEPROGRAMPROC create_program = nullptr;
  PFNGLATTACHSHADERPROC attach_shader = nullptr;
  PFNGLLINKPROGRAMPROC link_program = nullptr;
  PFNGLGETPROGRAMIVPROC get_programiv = nullptr;
  PFNGLGETPROGRAMINFOLOGPROC get_program_info_log = nullptr;
  PFNGLDELETEPROGRAMPROC delete_program = nullptr;
  PFNGLUSEPROGRAMPROC use_program = nullptr;
  PFNGLGETUNIFORMLOCATIONPROC get_uniform_location = nullptr;
  PFNGLUNIFORM1IPROC uniform1i = nullptr;
  PFNGLUNIFORM2FPROC uniform2f = nullptr;
  PFNGLUNIFORM2IPROC uniform2i = nullptr;
  PFNGLUNIFORM3IPROC uniform3i = nullptr;
  PFNGLGENVERTEXARRAYSPROC gen_vertex_arrays = nullptr;
  PFNGLBINDVERTEXARRAYPROC bind_vertex_array = nullptr;
  PFNGLDELETEVERTEXARRAYSPROC delete_vertex_arrays = nullptr;
  PFNGLGENBUFFERSPROC gen_buffers = nullptr;
  PFNGLBINDBUFFERPROC bind_buffer = nullptr;
  PFNGLBUFFERDATAPROC buffer_data = nullptr;
  PFNGLBUFFERSUBDATAPROC buffer_sub_data = nullptr;
  PFNGLDELETEBUFFERSPROC delete_buffers = nullptr;
  PFNGLENABLEVERTEXATTRIBARRAYPROC enable_vertex_attrib_array = nullptr;
  PFNGLVERTEXATTRIBPOINTERPROC vertex_attrib_pointer = nullptr;
  PFNGLVERTEXATTRIBIPOINTERPROC vertex_attrib_ipointer = nullptr;
  PFNGLVERTEXATTRIBDIVISORPROC vertex_attrib_divisor = nullptr;
  PFNGLGENTEXTURESPROC gen_textures = nullptr;
  PFNGLBINDTEXTUREPROC bind_texture = nullptr;
  PFNGLACTIVETEXTUREPROC active_texture = nullptr;
  PFNGLTEXIMAGE2DPROC tex_image_2d = nullptr;
  PFNGLTEXPARAMETERIPROC tex_parameteri = nullptr;
  PFNGLDELETETEXTURESPROC delete_textures = nullptr;
  PFNGLPIXELSTOREIPROC pixel_storei = nullptr;
  PFNGLDRAWARRAYSINSTANCEDPROC draw_arrays_instanced = nullptr;
  PFNGLVIEWPORTPROC viewport = nullptr;
  PFNGLCLEARCOLORPROC clear_color = nullptr;
  PFNGLCLEARPROC clear = nullptr;
  PFNGLGETERRORPROC get_error = nullptr;
};

// Looks up every function; a GL context must be current. Returns false (and logs the
// first missing name) if any entry point is missing.
[[nodiscard]] bool gl_load(GlFunctions& funcs);

}    // namespace st
