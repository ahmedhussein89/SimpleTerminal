#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <system_error>

#include "core/arena.hpp"
#include "core/cell.hpp"
#include "core/scrollback.hpp"

namespace st {

// The visible screen: `rows` x `cols` cells.
//
// Scrolling design: row data lives in fixed "physical" slots and never moves.
// `row_map` maps a screen row (logical) to its physical slot. Scrolling a region
// rotates only the row_map entries of that region (a few 4-byte integers), then
// blanks the rows that were freed. A partial region touches only its own rows;
// the cost does not depend on the number of columns. The price is one extra
// load per row access, which is paid once per row, not per cell.
//
// Dirty flags are per screen row (logical), so the renderer sees what changed at
// each screen position. `all_dirty` is a fast flag for full-screen changes.
//
// Row and column arguments are 0-based. Rows are half-open ranges [top, bottom).
// Out-of-range positions are ignored (no-op) and `n == 0` is a no-op. Callers
// (the VT handlers) translate 1-based, defaulted and clamped parameters.
struct Grid {
  std::span<Cell> cells;               // rows * cols, in physical slot order
  std::span<std::uint32_t> row_map;    // screen row -> physical slot
  std::span<std::uint8_t> dirty;       // per screen row, 1 = changed
  std::uint32_t rows = 0;
  std::uint32_t cols = 0;
  bool all_dirty = false;    // every row counts as dirty
};

// Fills the grid with blank cells (default style) and marks it all dirty.
// Errors: invalid_argument (rows or cols is 0),
// not_enough_memory. On failure the arena is left as it was.
//
// Resize: the grid, and the scrollback that matches its width, are re-created.
// Take `arena_mark` before the first grid_init, then on resize call
// `arena_reset_to(arena, mark)` and grid_init / scrollback_init again. Content is
// not carried over (reflow is Phase 5). The style table must be allocated
// before the mark so it survives.
[[nodiscard]] std::expected<void, std::error_code> grid_init(Grid& grid, Arena& arena, std::uint32_t rows, std::uint32_t cols) noexcept;

// Cells of a screen row; empty span if `row` is out of range.
[[nodiscard]] std::span<Cell> grid_row(Grid& grid, std::uint32_t row) noexcept;
[[nodiscard]] std::span<const Cell> grid_row(const Grid& grid, std::uint32_t row) noexcept;

// Writes one cell and marks the row dirty. `style` is a StyleTable index.
void grid_put(
    Grid& grid, std::uint32_t row, std::uint32_t col, char32_t codepoint, std::uint16_t style, std::uint16_t flags = 0) noexcept;

// For code that writes through grid_row() directly (for example the ASCII run
// fast path): call this afterwards.
void grid_mark_dirty(Grid& grid, std::uint32_t row) noexcept;

// Blanks columns [col_begin, col_end) of a row with `style` (the current
// background). Clamped to the row. Erase line / to cursor / from cursor are
// calls of this.
void grid_erase_cells(Grid& grid, std::uint32_t row, std::uint32_t col_begin, std::uint32_t col_end, std::uint16_t style) noexcept;

// Blanks whole rows [row_begin, row_end). Erase screen / above / below are
// calls of this plus grid_erase_cells for the cursor row.
void grid_erase_rows(Grid& grid, std::uint32_t row_begin, std::uint32_t row_end, std::uint16_t style) noexcept;

// Scrolls rows [top, bottom) up by n: the top n rows leave, n blank rows (with
// `style`) appear at the bottom. If `scrollback` is not null and top == 0, the rows that
// leave are first pushed to the scrollback (pass null for the alternate screen).
// A region that starts below row 0 never feeds the scrollback.
void grid_scroll_up(
    Grid& grid, Scrollback* scrollback, std::uint32_t top, std::uint32_t bottom, std::uint32_t n, std::uint16_t style) noexcept;

// Scrolls rows [top, bottom) down by n: n blank rows appear at the top and the
// bottom n rows leave. Never touches the scrollback.
void grid_scroll_down(Grid& grid, std::uint32_t top, std::uint32_t bottom, std::uint32_t n, std::uint16_t style) noexcept;

// IL / DL: insert or delete n lines at `row`, within [row, bottom) where
// `bottom` is the region's bottom margin. The caller checks the cursor is inside the region.
void grid_insert_lines(Grid& grid, std::uint32_t row, std::uint32_t bottom, std::uint32_t n, std::uint16_t style) noexcept;
void grid_delete_lines(Grid& grid, std::uint32_t row, std::uint32_t bottom, std::uint32_t n, std::uint16_t style) noexcept;

// ICH / DCH: shift the cells from `col` to the end of the row right (left) by n,
// blanking the n cells that open up. Shifted-out cells are lost.
void grid_insert_chars(Grid& grid, std::uint32_t row, std::uint32_t col, std::uint32_t n, std::uint16_t style) noexcept;
void grid_delete_chars(Grid& grid, std::uint32_t row, std::uint32_t col, std::uint32_t n, std::uint16_t style) noexcept;

// Dirty tracking. The renderer reads the flags, then calls grid_clear_dirty.
[[nodiscard]] bool grid_row_dirty(const Grid& grid, std::uint32_t row) noexcept;
// Writes the indices of dirty rows, ascending, into `out` (stops when `out` is
// full; size it to grid.rows). Returns how many were written.
[[nodiscard]] std::size_t grid_dirty_rows(const Grid& grid, std::span<std::uint32_t> out) noexcept;
void grid_clear_dirty(Grid& grid) noexcept;

}    // namespace st
