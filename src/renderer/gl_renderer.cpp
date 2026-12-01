#include "renderer/gl_renderer.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <string_view>

#include "core/span_at.hpp"
#include "platform/log.hpp"

namespace st {

namespace {

// ---- Shaders ----
//
// One quad per cell: a 4-vertex triangle strip, instanced. The cell position comes from
// gl_InstanceID, so an instance holds only colors, the glyph slot and flags. The fragment
// shader reads the glyph coverage with texelFetch (exact pixels, no filtering) and mixes
// the cell's background and foreground colors with it.

constexpr std::string_view kVertexSource = R"glsl(#version 330 core
uniform vec2 u_viewport;
uniform ivec2 u_cell;
uniform int u_cols;
layout(location = 0) in vec4 a_fg;
layout(location = 1) in vec4 a_bg;
layout(location = 2) in uvec2 a_glyph_flags;
flat out vec4 v_fg;
flat out vec4 v_bg;
flat out ivec2 v_atlas;
flat out uint v_flags;
out vec2 v_pixel;
void main() {
  vec2 corner = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1));
  ivec2 cell = ivec2(gl_InstanceID % u_cols, gl_InstanceID / u_cols);
  v_pixel = corner * vec2(u_cell);
  vec2 position = vec2(cell * u_cell) + v_pixel;
  gl_Position = vec4(position.x / u_viewport.x * 2.0 - 1.0, 1.0 - position.y / u_viewport.y * 2.0, 0.0, 1.0);
  v_fg = a_fg;
  v_bg = a_bg;
  uint glyph = a_glyph_flags.x;
  v_atlas = ivec2(int(glyph & 15u), int(glyph >> 4u)) * u_cell;
  v_flags = a_glyph_flags.y;
}
)glsl";

constexpr std::string_view kFragmentSource = R"glsl(#version 330 core
uniform sampler2D u_atlas;
uniform ivec2 u_cell;
uniform ivec3 u_decoration;
flat in vec4 v_fg;
flat in vec4 v_bg;
flat in ivec2 v_atlas;
flat in uint v_flags;
in vec2 v_pixel;
out vec4 o_color;
void main() {
  ivec2 pixel = min(ivec2(v_pixel), u_cell - 1);
  float coverage = texelFetch(u_atlas, v_atlas + pixel, 0).r;
  vec4 color = mix(v_bg, v_fg, coverage);
  bool underline = (v_flags & 1u) != 0u && pixel.y >= u_decoration.x && pixel.y < u_decoration.x + u_decoration.z;
  bool strike = (v_flags & 2u) != 0u && pixel.y >= u_decoration.y && pixel.y < u_decoration.y + u_decoration.z;
  o_color = (underline || strike) ? v_fg : color;
}
)glsl";

constexpr std::int32_t kMaxAtlasSize = 1024;    // every GL 3.3 driver supports at least this
constexpr std::size_t kInfoLogBytes = 512;
constexpr std::int32_t kStripVertices = 4;
constexpr std::int32_t kUnderlineDivisor = 16;    // line thickness is cell height / 16, at least 1
constexpr std::int32_t kStrikeDivisor = 4;        // strikethrough sits this fraction of the cell above the baseline
constexpr std::size_t kScratchFactor = 4;         // scratch bitmap: 4x the cell in each direction
constexpr float kChannelMax = 255.0F;
constexpr unsigned kByteBits = 8;
constexpr std::uint32_t kByteMask = 0xFFU;

constexpr GLuint kAttrForeground = 0;
constexpr GLuint kAttrBackground = 1;
constexpr GLuint kAttrGlyphFlags = 2;

#ifdef NDEBUG
constexpr bool kCheckGlErrors = false;
#else
constexpr bool kCheckGlErrors = true;
#endif

[[nodiscard]] std::unexpected<std::error_code> fail(std::errc code) {
  return std::unexpected(std::make_error_code(code));
}

[[nodiscard]] std::size_t to_size(std::int32_t value) noexcept {
  return static_cast<std::size_t>(value);
}

// glVertexAttribPointer takes a buffer offset disguised as a pointer.
[[nodiscard]] const void* buffer_offset(std::size_t bytes) noexcept {
  return reinterpret_cast<const void*>(bytes);    // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast,performance-no-int-to-ptr)
}

[[nodiscard]] float channel(std::uint32_t rgba, unsigned index) noexcept {
  return static_cast<float>((rgba >> (index * kByteBits)) & kByteMask) / kChannelMax;
}

[[nodiscard]] std::expected<std::uint32_t, std::error_code> compile_shader(const GlFunctions& api,
                                                                           GLenum type,
                                                                           std::string_view source) {
  const GLuint shader = api.create_shader(type);
  if(shader == 0) {
    return fail(std::errc::io_error);
  }
  const GLchar* text = source.data();
  const auto length = static_cast<GLint>(source.size());
  api.shader_source(shader, 1, &text, &length);
  api.compile_shader(shader);
  GLint status = 0;
  api.get_shaderiv(shader, GL_COMPILE_STATUS, &status);
  if(status == 0) {
    std::array<GLchar, kInfoLogBytes> log{};
    GLsizei written = 0;
    api.get_shader_info_log(shader, static_cast<GLsizei>(log.size()), &written, log.data());
    ST_LOG_ERROR("shader compile failed: {}", std::string_view(log.data(), static_cast<std::size_t>(written)));
    api.delete_shader(shader);
    return fail(std::errc::io_error);
  }
  return shader;
}

[[nodiscard]] std::expected<void, std::error_code> build_program(Renderer& rend) {
  const GlFunctions& api = rend.gl;
  const auto vertex = compile_shader(api, GL_VERTEX_SHADER, kVertexSource);
  if(!vertex) {
    return std::unexpected(vertex.error());
  }
  const auto fragment = compile_shader(api, GL_FRAGMENT_SHADER, kFragmentSource);
  if(!fragment) {
    api.delete_shader(*vertex);
    return std::unexpected(fragment.error());
  }
  rend.program = api.create_program();
  api.attach_shader(rend.program, *vertex);
  api.attach_shader(rend.program, *fragment);
  api.link_program(rend.program);
  api.delete_shader(*vertex);
  api.delete_shader(*fragment);
  GLint status = 0;
  api.get_programiv(rend.program, GL_LINK_STATUS, &status);
  if(status == 0) {
    std::array<GLchar, kInfoLogBytes> log{};
    GLsizei written = 0;
    api.get_program_info_log(rend.program, static_cast<GLsizei>(log.size()), &written, log.data());
    ST_LOG_ERROR("shader link failed: {}", std::string_view(log.data(), static_cast<std::size_t>(written)));
    return fail(std::errc::io_error);
  }
  return {};
}

// Copies one rasterized glyph into its atlas slot at the place it has in the cell, so the
// shader needs no per-glyph offsets. Pixels outside the cell are cut off.
void blit_glyph(std::span<std::uint8_t> atlas,
                std::size_t atlas_width,
                std::int32_t slot_x,
                std::int32_t slot_y,
                const FontMetrics& cell,
                const GlyphMetrics& glyph,
                std::span<const std::uint8_t> bitmap) {
  for(std::int32_t gy = 0; gy < glyph.height; ++gy) {
    const std::int32_t dst_y = cell.baseline - glyph.bearing_y + gy;
    if(dst_y < 0 || dst_y >= cell.cell_height) {
      continue;
    }
    for(std::int32_t gx = 0; gx < glyph.width; ++gx) {
      const std::int32_t dst_x = glyph.bearing_x + gx;
      if(dst_x < 0 || dst_x >= cell.cell_width) {
        continue;
      }
      const std::size_t dst = (to_size(slot_y + dst_y) * atlas_width) + to_size(slot_x + dst_x);
      const std::size_t src = (to_size(gy) * to_size(glyph.width)) + to_size(gx);
      span_at(atlas, dst) = span_at(bitmap, src);
    }
  }
}

// Rasterizes the atlas glyphs into a temporary arena block and uploads it as a GL_R8 texture.
[[nodiscard]] std::expected<void, std::error_code> build_atlas(Renderer& rend, const Font& font, Arena& arena) {
  const FontMetrics& cell = font.metrics;
  if(cell.cell_width <= 0 || cell.cell_height <= 0) {
    return fail(std::errc::invalid_argument);
  }
  const std::int32_t width = static_cast<std::int32_t>(kAtlasColumns) * cell.cell_width;
  const std::int32_t height = static_cast<std::int32_t>(kAtlasRows) * cell.cell_height;
  if(width > kMaxAtlasSize || height > kMaxAtlasSize) {
    return fail(std::errc::not_supported);
  }

  const std::size_t mark = arena_mark(arena);
  const auto pixels = arena_alloc_array<std::uint8_t>(arena, to_size(width) * to_size(height));
  const auto scratch = arena_alloc_array<std::uint8_t>(
      arena, kScratchFactor * to_size(cell.cell_width) * kScratchFactor * to_size(cell.cell_height));
  if(!pixels || !scratch) {
    arena_reset_to(arena, mark);
    return fail(std::errc::not_enough_memory);
  }
  std::ranges::fill(*pixels, std::uint8_t{0});

  for(std::uint32_t slot = 0; slot < kAtlasGlyphCount; ++slot) {
    GlyphMetrics glyph{};
    const char32_t codepoint = kAtlasFirstCodepoint + slot;
    if(auto done = font_rasterize(font, codepoint, *scratch, glyph); !done) {
      ST_LOG_WARN("glyph U+{:04x} not rasterized: {}", static_cast<std::uint32_t>(codepoint), done.error().message());
      continue;
    }
    const auto slot_x = static_cast<std::int32_t>(slot % kAtlasColumns) * cell.cell_width;
    const auto slot_y = static_cast<std::int32_t>(slot / kAtlasColumns) * cell.cell_height;
    blit_glyph(*pixels, to_size(width), slot_x, slot_y, cell, glyph, *scratch);
  }

  const GlFunctions& api = rend.gl;
  GLuint texture = 0;
  api.gen_textures(1, &texture);
  rend.atlas_texture = texture;
  api.bind_texture(GL_TEXTURE_2D, texture);
  api.pixel_storei(GL_UNPACK_ALIGNMENT, 1);
  api.tex_image_2d(GL_TEXTURE_2D, 0, static_cast<GLint>(GL_R8), width, height, 0, GL_RED, GL_UNSIGNED_BYTE, pixels->data());
  api.tex_parameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, static_cast<GLint>(GL_NEAREST));
  api.tex_parameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, static_cast<GLint>(GL_NEAREST));
  api.tex_parameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, static_cast<GLint>(GL_CLAMP_TO_EDGE));
  api.tex_parameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, static_cast<GLint>(GL_CLAMP_TO_EDGE));
  arena_reset_to(arena, mark);
  return {};
}

// VAO + instance buffer: per-instance attributes only, the quad comes from gl_VertexID.
void build_instance_buffer(Renderer& rend, std::size_t max_cells) {
  const GlFunctions& api = rend.gl;
  GLuint vao = 0;
  api.gen_vertex_arrays(1, &vao);
  rend.vao = vao;
  api.bind_vertex_array(vao);
  GLuint buffer = 0;
  api.gen_buffers(1, &buffer);
  rend.instance_buffer = buffer;
  api.bind_buffer(GL_ARRAY_BUFFER, buffer);
  api.buffer_data(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(max_cells * kCellInstanceBytes), nullptr, GL_DYNAMIC_DRAW);

  const auto stride = static_cast<GLsizei>(kCellInstanceBytes);
  api.enable_vertex_attrib_array(kAttrForeground);
  api.vertex_attrib_pointer(kAttrForeground, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride, buffer_offset(offsetof(CellInstance, fg)));
  api.enable_vertex_attrib_array(kAttrBackground);
  api.vertex_attrib_pointer(kAttrBackground, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride, buffer_offset(offsetof(CellInstance, bg)));
  api.enable_vertex_attrib_array(kAttrGlyphFlags);
  api.vertex_attrib_ipointer(kAttrGlyphFlags, 2, GL_UNSIGNED_SHORT, stride, buffer_offset(offsetof(CellInstance, glyph)));
  api.vertex_attrib_divisor(kAttrForeground, 1);
  api.vertex_attrib_divisor(kAttrBackground, 1);
  api.vertex_attrib_divisor(kAttrGlyphFlags, 1);
}

// Uniforms that only change with the font; the program is left in use.
void set_cell_uniforms(Renderer& rend) {
  const GlFunctions& api = rend.gl;
  const FontMetrics& cell = rend.metrics;
  api.use_program(rend.program);
  api.uniform1i(api.get_uniform_location(rend.program, "u_atlas"), 0);
  api.uniform2i(api.get_uniform_location(rend.program, "u_cell"), cell.cell_width, cell.cell_height);
  const std::int32_t thickness = std::max(1, cell.cell_height / kUnderlineDivisor);
  const std::int32_t underline = std::min(cell.baseline + 2, cell.cell_height - thickness);
  const std::int32_t strike = std::max(0, cell.baseline - (cell.cell_height / kStrikeDivisor));
  api.uniform3i(api.get_uniform_location(rend.program, "u_decoration"), underline, strike, thickness);
  rend.loc_viewport = api.get_uniform_location(rend.program, "u_viewport");
  rend.loc_cols = api.get_uniform_location(rend.program, "u_cols");
}

[[nodiscard]] std::expected<void, std::error_code> check_gl_error(const Renderer& rend, const char* where) {
  if constexpr(kCheckGlErrors) {
    if(const GLenum error = rend.gl.get_error(); error != GL_NO_ERROR) {
      ST_LOG_ERROR("glGetError 0x{:x} after {}", static_cast<unsigned>(error), where);
      return fail(std::errc::io_error);
    }
  }
  return {};
}

[[nodiscard]] std::expected<void, std::error_code> init_gl(Renderer& rend, const Font& font, Arena& arena, std::uint32_t max_cells) {
  if(max_cells == 0) {
    return fail(std::errc::invalid_argument);
  }
  if(!gl_load(rend.gl)) {
    return fail(std::errc::not_supported);
  }
  rend.metrics = font.metrics;
  if(auto built = build_program(rend); !built) {
    return built;
  }
  set_cell_uniforms(rend);
  if(auto built = build_atlas(rend, font, arena); !built) {
    return built;
  }
  const auto instances = arena_alloc_array<CellInstance>(arena, max_cells);
  if(!instances) {
    return std::unexpected(instances.error());
  }
  rend.instances = *instances;
  build_instance_buffer(rend, max_cells);
  return check_gl_error(rend, "renderer_init");
}

// Sends rows [first, last) of the CPU instance copy to the GPU.
void upload_rows(const Renderer& rend, std::uint32_t first, std::uint32_t last) {
  const std::size_t begin = static_cast<std::size_t>(first) * rend.cols;
  const std::span<const CellInstance> part =
      std::span(rend.instances).subspan(begin, static_cast<std::size_t>(last - first) * rend.cols);
  rend.gl.buffer_sub_data(
      GL_ARRAY_BUFFER, static_cast<GLintptr>(begin * kCellInstanceBytes), static_cast<GLsizeiptr>(part.size_bytes()), part.data());
}

}    // namespace

std::expected<void, std::error_code> renderer_init(Renderer& renderer, const Font& font, Arena& arena, std::uint32_t max_cells) {
  renderer_close(renderer);
  const std::size_t arena_start = arena_mark(arena);
  auto built = init_gl(renderer, font, arena, max_cells);
  if(!built) {
    renderer_close(renderer);
    arena_reset_to(arena, arena_start);
    renderer.instances = {};
  }
  return built;
}

std::expected<void, std::error_code> renderer_resize(
    Renderer& renderer, std::int32_t width, std::int32_t height, std::uint32_t rows, std::uint32_t cols) {
  if(width <= 0 || height <= 0 || rows == 0 || cols == 0) {
    return fail(std::errc::invalid_argument);
  }
  if(static_cast<std::size_t>(rows) * cols > renderer.instances.size()) {
    return fail(std::errc::not_enough_memory);
  }
  renderer.width = width;
  renderer.height = height;
  renderer.rows = rows;
  renderer.cols = cols;
  renderer.upload_all = true;
  const GlFunctions& api = renderer.gl;
  api.use_program(renderer.program);
  api.uniform2f(renderer.loc_viewport, static_cast<float>(width), static_cast<float>(height));
  api.uniform1i(renderer.loc_cols, static_cast<std::int32_t>(cols));
  return {};
}

std::expected<void, std::error_code> renderer_draw(Renderer& renderer,
                                                   Grid& grid,
                                                   const StyleTable& styles,
                                                   const RenderCursor& cursor) {
  if(renderer.rows == 0 || grid.rows != renderer.rows || grid.cols != renderer.cols) {
    return fail(std::errc::invalid_argument);
  }
  const GlFunctions& api = renderer.gl;
  const std::uint32_t rows = renderer.rows;
  const std::uint32_t cols = renderer.cols;

  // Which rows to rebuild: dirty rows, and the old and new cursor row if the cursor moved
  // or appeared or went away (cursor movement does not dirty a grid row).
  const bool cursor_now = cursor.visible && cursor.row < rows && cursor.col < cols;
  const bool cursor_changed = cursor_now != renderer.cursor_drawn ||
      (cursor_now && (cursor.row != renderer.cursor_row || cursor.col != renderer.cursor_col));

  api.bind_vertex_array(renderer.vao);
  api.bind_buffer(GL_ARRAY_BUFFER, renderer.instance_buffer);
  std::uint32_t uploaded = 0;
  std::uint32_t run_begin = rows;    // first row of the run being collected; `rows` = no run
  for(std::uint32_t row = 0; row < rows; ++row) {
    const bool is_new_cursor_row = cursor_now && row == cursor.row;
    const bool is_old_cursor_row = renderer.cursor_drawn && row == renderer.cursor_row;
    const bool rebuild = renderer.upload_all || grid_row_dirty(grid, row) ||
        (cursor_changed && (is_new_cursor_row || is_old_cursor_row));
    if(rebuild) {
      const std::size_t begin = static_cast<std::size_t>(row) * cols;
      fill_row_instances(std::span(renderer.instances).subspan(begin, cols),
                         grid_row(grid, row),
                         styles,
                         is_new_cursor_row ? cursor.col : kNoCursorColumn);
      run_begin = run_begin == rows ? row : run_begin;
    } else if(run_begin != rows) {
      upload_rows(renderer, run_begin, row);
      uploaded += row - run_begin;
      run_begin = rows;
    }
  }
  if(run_begin != rows) {
    upload_rows(renderer, run_begin, rows);
    uploaded += rows - run_begin;
  }
  grid_clear_dirty(grid);
  renderer.upload_all = false;
  renderer.cursor_drawn = cursor_now;
  renderer.cursor_row = cursor.row;
  renderer.cursor_col = cursor.col;

  api.viewport(0, 0, renderer.width, renderer.height);
  api.clear_color(channel(kDefaultBackground, 0), channel(kDefaultBackground, 1), channel(kDefaultBackground, 2), 1.0F);
  api.clear(GL_COLOR_BUFFER_BIT);
  api.use_program(renderer.program);
  api.active_texture(GL_TEXTURE0);
  api.bind_texture(GL_TEXTURE_2D, renderer.atlas_texture);
  api.draw_arrays_instanced(GL_TRIANGLE_STRIP, 0, kStripVertices, static_cast<GLsizei>(static_cast<std::size_t>(rows) * cols));

  renderer.stats.draw_calls = 1;
  renderer.stats.rows_uploaded = uploaded;
  renderer.stats.frames += 1;
  renderer.stats.total_draw_calls += 1;
  return check_gl_error(renderer, "renderer_draw");
}

void renderer_close(Renderer& renderer) noexcept {
  const GlFunctions& api = renderer.gl;
  if(api.delete_program == nullptr) {
    return;    // gl_load never ran or failed before any object was made
  }
  if(renderer.program != 0) {
    api.delete_program(renderer.program);
  }
  if(renderer.vao != 0) {
    const GLuint vao = renderer.vao;
    api.delete_vertex_arrays(1, &vao);
  }
  if(renderer.instance_buffer != 0) {
    const GLuint buffer = renderer.instance_buffer;
    api.delete_buffers(1, &buffer);
  }
  if(renderer.atlas_texture != 0) {
    const GLuint texture = renderer.atlas_texture;
    api.delete_textures(1, &texture);
  }
  renderer.program = 0;
  renderer.vao = 0;
  renderer.instance_buffer = 0;
  renderer.atlas_texture = 0;
}

}    // namespace st
