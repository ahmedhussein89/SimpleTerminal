#include "core/grid.hpp"

#include <algorithm>
#include <numeric>

#include "core/span_at.hpp"

namespace st {

namespace {

void blank_row(Grid& grid, std::uint32_t row, std::uint16_t style) noexcept {
  std::ranges::fill(grid_row(grid, row), blank_cell(style));
  span_at(grid.dirty, row) = 1;
}

// A scroll or erase of the whole screen is one flag instead of `rows` writes.
void mark_rows_dirty(Grid& grid, std::uint32_t top, std::uint32_t bottom) noexcept {
  if(top == 0 && bottom == grid.rows) {
    grid.all_dirty = true;
    return;
  }
  std::ranges::fill(grid.dirty.subspan(top, bottom - top), std::uint8_t{1});
}

// True when [top, bottom) is a valid non-empty region and n > 0; clamps n.
bool region_ok(const Grid& grid, std::uint32_t top, std::uint32_t bottom, std::uint32_t& n) noexcept {
  if(top >= bottom || bottom > grid.rows || n == 0) {
    return false;
  }
  n = std::min(n, bottom - top);
  return true;
}

}    // namespace

std::expected<void, std::error_code> grid_init(Grid& grid, Arena& arena, std::uint32_t rows, std::uint32_t cols) noexcept {
  if(rows == 0 || cols == 0) {
    return std::unexpected(std::make_error_code(std::errc::invalid_argument));
  }
  const std::size_t mark = arena_mark(arena);
  const auto cells = arena_alloc_array<Cell>(arena, static_cast<std::size_t>(rows) * cols);
  if(!cells) {
    arena_reset_to(arena, mark);
    return std::unexpected(cells.error());
  }
  const auto row_map = arena_alloc_array<std::uint32_t>(arena, rows);
  if(!row_map) {
    arena_reset_to(arena, mark);
    return std::unexpected(row_map.error());
  }
  const auto dirty = arena_alloc_array<std::uint8_t>(arena, rows);
  if(!dirty) {
    arena_reset_to(arena, mark);
    return std::unexpected(dirty.error());
  }
  std::ranges::fill(*cells, blank_cell(0));
  std::iota(row_map->begin(), row_map->end(), std::uint32_t{0});
  std::ranges::fill(*dirty, std::uint8_t{0});
  grid.cells = *cells;
  grid.row_map = *row_map;
  grid.dirty = *dirty;
  grid.rows = rows;
  grid.cols = cols;
  grid.all_dirty = true;
  return {};
}

std::span<Cell> grid_row(Grid& grid, std::uint32_t row) noexcept {
  if(row >= grid.rows) {
    return {};
  }
  return grid.cells.subspan(static_cast<std::size_t>(span_at(grid.row_map, row)) * grid.cols, grid.cols);
}

std::span<const Cell> grid_row(const Grid& grid, std::uint32_t row) noexcept {
  if(row >= grid.rows) {
    return {};
  }
  return grid.cells.subspan(static_cast<std::size_t>(span_at(grid.row_map, row)) * grid.cols, grid.cols);
}

void grid_put(Grid& grid, std::uint32_t row, std::uint32_t col, char32_t codepoint, std::uint16_t style, std::uint16_t flags) noexcept {
  if(row >= grid.rows || col >= grid.cols) {
    return;
  }
  span_at(grid_row(grid, row), col) = Cell{.codepoint = codepoint, .style = style, .flags = flags};
  span_at(grid.dirty, row) = 1;
}

void grid_mark_dirty(Grid& grid, std::uint32_t row) noexcept {
  if(row < grid.rows) {
    span_at(grid.dirty, row) = 1;
  }
}

void grid_erase_cells(Grid& grid, std::uint32_t row, std::uint32_t col_begin, std::uint32_t col_end, std::uint16_t style) noexcept {
  col_end = std::min(col_end, grid.cols);
  if(row >= grid.rows || col_begin >= col_end) {
    return;
  }
  std::ranges::fill(grid_row(grid, row).subspan(col_begin, col_end - col_begin), blank_cell(style));
  span_at(grid.dirty, row) = 1;
}

void grid_erase_rows(Grid& grid, std::uint32_t row_begin, std::uint32_t row_end, std::uint16_t style) noexcept {
  row_end = std::min(row_end, grid.rows);
  for(std::uint32_t row = row_begin; row < row_end; ++row) {
    blank_row(grid, row, style);
  }
}

void grid_scroll_up(
    Grid& grid, Scrollback* scrollback, std::uint32_t top, std::uint32_t bottom, std::uint32_t n, std::uint16_t style) noexcept {
  if(!region_ok(grid, top, bottom, n)) {
    return;
  }
  if(scrollback != nullptr && top == 0) {
    for(std::uint32_t row = 0; row < n; ++row) {
      scrollback_push(*scrollback, grid_row(grid, row));
    }
  }
  const std::span<std::uint32_t> map = grid.row_map.subspan(top, bottom - top);
  std::ranges::rotate(map, map.begin() + n);
  for(std::uint32_t row = bottom - n; row < bottom; ++row) {
    blank_row(grid, row, style);
  }
  mark_rows_dirty(grid, top, bottom);
}

void grid_scroll_down(Grid& grid, std::uint32_t top, std::uint32_t bottom, std::uint32_t n, std::uint16_t style) noexcept {
  if(!region_ok(grid, top, bottom, n)) {
    return;
  }
  const std::span<std::uint32_t> map = grid.row_map.subspan(top, bottom - top);
  std::ranges::rotate(map, map.end() - n);
  for(std::uint32_t row = top; row < top + n; ++row) {
    blank_row(grid, row, style);
  }
  mark_rows_dirty(grid, top, bottom);
}

void grid_insert_lines(Grid& grid, std::uint32_t row, std::uint32_t bottom, std::uint32_t n, std::uint16_t style) noexcept {
  grid_scroll_down(grid, row, bottom, n, style);
}

void grid_delete_lines(Grid& grid, std::uint32_t row, std::uint32_t bottom, std::uint32_t n, std::uint16_t style) noexcept {
  grid_scroll_up(grid, nullptr, row, bottom, n, style);
}

void grid_insert_chars(Grid& grid, std::uint32_t row, std::uint32_t col, std::uint32_t n, std::uint16_t style) noexcept {
  if(row >= grid.rows || col >= grid.cols || n == 0) {
    return;
  }
  n = std::min(n, grid.cols - col);
  const std::span<Cell> tail = grid_row(grid, row).subspan(col);
  std::ranges::copy_backward(tail.first(tail.size() - n), tail.end());
  std::ranges::fill(tail.first(n), blank_cell(style));
  span_at(grid.dirty, row) = 1;
}

void grid_delete_chars(Grid& grid, std::uint32_t row, std::uint32_t col, std::uint32_t n, std::uint16_t style) noexcept {
  if(row >= grid.rows || col >= grid.cols || n == 0) {
    return;
  }
  n = std::min(n, grid.cols - col);
  const std::span<Cell> tail = grid_row(grid, row).subspan(col);
  std::ranges::copy(tail.subspan(n), tail.begin());
  std::ranges::fill(tail.last(n), blank_cell(style));
  span_at(grid.dirty, row) = 1;
}

bool grid_row_dirty(const Grid& grid, std::uint32_t row) noexcept {
  return row < grid.rows && (grid.all_dirty || span_at(grid.dirty, row) != 0);
}

std::size_t grid_dirty_rows(const Grid& grid, std::span<std::uint32_t> out) noexcept {
  std::size_t written = 0;
  for(std::uint32_t row = 0; row < grid.rows && written < out.size(); ++row) {
    if(grid_row_dirty(grid, row)) {
      span_at(out, written) = row;
      ++written;
    }
  }
  return written;
}

void grid_clear_dirty(Grid& grid) noexcept {
  std::ranges::fill(grid.dirty, std::uint8_t{0});
  grid.all_dirty = false;
}

}    // namespace st
