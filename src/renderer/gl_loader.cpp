#include "renderer/gl_loader.hpp"

#include "platform/gpu.hpp"
#include "platform/log.hpp"

namespace st {

namespace {

// Loads one function into `out`; counts the failures and logs each missing name.
template <typename Fn>
void load(Fn& out, const char* name, int& missing) {
  out = reinterpret_cast<Fn>(gpu_proc_address(name));    // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
  if(out == nullptr) {
    ST_LOG_ERROR("missing GL entry point {}", name);
    ++missing;
  }
}

}    // namespace

bool gl_load(GlFunctions& funcs) {
  int missing = 0;
  load(funcs.create_shader, "glCreateShader", missing);
  load(funcs.shader_source, "glShaderSource", missing);
  load(funcs.compile_shader, "glCompileShader", missing);
  load(funcs.get_shaderiv, "glGetShaderiv", missing);
  load(funcs.get_shader_info_log, "glGetShaderInfoLog", missing);
  load(funcs.delete_shader, "glDeleteShader", missing);
  load(funcs.create_program, "glCreateProgram", missing);
  load(funcs.attach_shader, "glAttachShader", missing);
  load(funcs.link_program, "glLinkProgram", missing);
  load(funcs.get_programiv, "glGetProgramiv", missing);
  load(funcs.get_program_info_log, "glGetProgramInfoLog", missing);
  load(funcs.delete_program, "glDeleteProgram", missing);
  load(funcs.use_program, "glUseProgram", missing);
  load(funcs.get_uniform_location, "glGetUniformLocation", missing);
  load(funcs.uniform1i, "glUniform1i", missing);
  load(funcs.uniform2f, "glUniform2f", missing);
  load(funcs.uniform2i, "glUniform2i", missing);
  load(funcs.uniform3i, "glUniform3i", missing);
  load(funcs.gen_vertex_arrays, "glGenVertexArrays", missing);
  load(funcs.bind_vertex_array, "glBindVertexArray", missing);
  load(funcs.delete_vertex_arrays, "glDeleteVertexArrays", missing);
  load(funcs.gen_buffers, "glGenBuffers", missing);
  load(funcs.bind_buffer, "glBindBuffer", missing);
  load(funcs.buffer_data, "glBufferData", missing);
  load(funcs.buffer_sub_data, "glBufferSubData", missing);
  load(funcs.delete_buffers, "glDeleteBuffers", missing);
  load(funcs.enable_vertex_attrib_array, "glEnableVertexAttribArray", missing);
  load(funcs.vertex_attrib_pointer, "glVertexAttribPointer", missing);
  load(funcs.vertex_attrib_ipointer, "glVertexAttribIPointer", missing);
  load(funcs.vertex_attrib_divisor, "glVertexAttribDivisor", missing);
  load(funcs.gen_textures, "glGenTextures", missing);
  load(funcs.bind_texture, "glBindTexture", missing);
  load(funcs.active_texture, "glActiveTexture", missing);
  load(funcs.tex_image_2d, "glTexImage2D", missing);
  load(funcs.tex_parameteri, "glTexParameteri", missing);
  load(funcs.delete_textures, "glDeleteTextures", missing);
  load(funcs.pixel_storei, "glPixelStorei", missing);
  load(funcs.draw_arrays_instanced, "glDrawArraysInstanced", missing);
  load(funcs.viewport, "glViewport", missing);
  load(funcs.clear_color, "glClearColor", missing);
  load(funcs.clear, "glClear", missing);
  load(funcs.get_error, "glGetError", missing);
  return missing == 0;
}

}    // namespace st
