#pragma once

#include <cstdint>
#include <expected>
#include <span>
#include <system_error>

#include "core/arena.hpp"
#include "core/grid.hpp"
#include "core/style.hpp"
#include "platform/font.hpp"
#include "renderer/cell_instances.hpp"
#include "renderer/gl_loader.hpp"

namespace st {

// Draws a Grid with OpenGL 3.3 core: a glyph atlas texture plus one instanced quad per
// cell. Backgrounds and glyphs are drawn by the same shader, so a frame is one
// glDrawArraysInstanced call. Linux only for now (needs <GL/glcorearb.h>); a Windows
// build must bundle that header. All functions need the GL context to be current.

// Where the cursor is. It is drawn as an inverted cell.
struct RenderCursor {
  std::uint32_t row = 0;
  std::uint32_t col = 0;
  bool visible = true;
};

// Counters of the last renderer_draw, for the debug log and the smoke test.
struct RendererStats {
  std::uint32_t draw_calls = 0;       // glDrawArraysInstanced calls in the last frame
  std::uint32_t rows_uploaded = 0;    // rows sent to the GPU in the last frame
  std::uint64_t frames = 0;
  std::uint64_t total_draw_calls = 0;
};

// GL object names are plain integers; renderer_close deletes them.
struct Renderer {
  GlFunctions gl;
  std::uint32_t program = 0;
  std::uint32_t vao = 0;
  std::uint32_t instance_buffer = 0;
  std::uint32_t atlas_texture = 0;
  std::int32_t loc_viewport = -1;
  std::int32_t loc_cols = -1;
  FontMetrics metrics;
  std::span<CellInstance> instances;    // arena: CPU copy of the instance buffer, capacity in cells
  std::uint32_t rows = 0;
  std::uint32_t cols = 0;
  std::int32_t width = 0;    // window size in pixels
  std::int32_t height = 0;
  bool upload_all = true;       // the next frame sends every row
  bool cursor_drawn = false;    // the previous frame drew a cursor at (cursor_row, cursor_col)
  std::uint32_t cursor_row = 0;
  std::uint32_t cursor_col = 0;
  RendererStats stats;
};

// Loads the GL functions, builds the shader program, rasterizes printable ASCII with `font`
// into the atlas texture and allocates room for `max_cells` instances from `arena`. Call
// renderer_resize before the first draw. Errors: not_supported (missing GL function, or an
// atlas larger than 1024 pixels), io_error (shader failed to build), invalid_argument
// (`max_cells` is 0), not_enough_memory. On failure the arena is left as it was.
[[nodiscard]] std::expected<void, std::error_code> renderer_init(Renderer& renderer,
                                                                 const Font& font,
                                                                 Arena& arena,
                                                                 std::uint32_t max_cells);

// Sets the window size in pixels and the grid size in cells; the next frame sends every
// row. Errors: invalid_argument (a size is 0 or negative), not_enough_memory (more cells
// than `max_cells`).
[[nodiscard]] std::expected<void, std::error_code> renderer_resize(
    Renderer& renderer, std::int32_t width, std::int32_t height, std::uint32_t rows, std::uint32_t cols);

// Clears the window and draws `grid` (its size must match renderer_resize) in one draw
// call. Rows that are dirty in the grid, plus the rows of the old and new cursor, are
// rebuilt and uploaded; every other row stays on the GPU. Clears the grid's dirty flags,
// which is why `grid` is not const. With the debug build it also checks glGetError
// (errc::io_error). The caller presents with gpu_present.
// TODO: with the Phase 3 render thread, the dirty rows must be copied under the grid lock.
[[nodiscard]] std::expected<void, std::error_code> renderer_draw(Renderer& renderer,
                                                                 Grid& grid,
                                                                 const StyleTable& styles,
                                                                 const RenderCursor& cursor);

// Deletes the GL objects. Safe to call twice and on a partly initialized renderer.
void renderer_close(Renderer& renderer) noexcept;

}    // namespace st
