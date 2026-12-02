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
  RenderSnapshot snap;       // what renderer_draw draws; filled by renderer_snapshot
  std::int32_t width = 0;    // window size in pixels
  std::int32_t height = 0;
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
// than `max_cells`). Call renderer_snapshot before the next renderer_draw: until then the
// GPU still holds the old contents, and drawing would show them.
[[nodiscard]] std::expected<void, std::error_code> renderer_resize(
    Renderer& renderer, std::int32_t width, std::int32_t height, std::uint32_t rows, std::uint32_t cols);

// Step 1 of a frame. Copies what the draw needs out of `grid` and `styles` into the
// renderer (`grid`'s size must match renderer_resize): the instances of the rows that are
// dirty, plus the rows of the old and new cursor. Clears the grid's dirty flags, which is why
// `grid` is not const. The caller holds the grid lock for this call and only for this call;
// the renderer has no lock of its own. Needs no GL context. Several snapshots before one
// draw are fine (the changes add up). Call it from the thread that calls renderer_draw.
[[nodiscard]] std::expected<void, std::error_code> renderer_snapshot(Renderer& renderer,
                                                                     Grid& grid,
                                                                     const StyleTable& styles,
                                                                     const RenderCursor& cursor);

// Step 2 of a frame. Clears the window, uploads the rows the snapshots marked (each
// contiguous run with one glBufferSubData) and draws in one draw call. Reads only the
// renderer's own snapshot, never the Grid, the StyleTable or the terminal, so it runs
// without the grid lock. With the debug build it also checks glGetError (errc::io_error).
// The caller presents with gpu_present.
[[nodiscard]] std::expected<void, std::error_code> renderer_draw(Renderer& renderer);

// Deletes the GL objects. Safe to call twice and on a partly initialized renderer.
void renderer_close(Renderer& renderer) noexcept;

}    // namespace st
