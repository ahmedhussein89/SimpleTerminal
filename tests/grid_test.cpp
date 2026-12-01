#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <system_error>

#include <catch2/catch_test_macros.hpp>

#include "core/arena.hpp"
#include "core/cell.hpp"
#include "core/grid.hpp"
#include "core/scrollback.hpp"
#include "core/span_at.hpp"

namespace {

constexpr std::size_t kAlign = 64;
constexpr std::size_t kBlockSize = std::size_t{64} * 1024;
constexpr std::uint32_t kRows = 5;
constexpr std::uint32_t kCols = 6;
constexpr std::uint16_t kStyleRed = 7;
constexpr std::uint32_t kOverCols = 10;    // past the right edge
constexpr std::uint32_t kOverRows = 7;     // past the bottom edge

std::span<std::byte> block() {
  alignas(kAlign) static std::array<std::byte, kBlockSize> storage;
  return storage;
}

st::Arena make_arena() {
  st::Arena arena;
  st::arena_init(arena, block());
  return arena;
}

// Row r gets the letter 'A' + r in every cell; cell flags are 0, style 0.
void fill_letters(st::Grid& grid) {
  for(std::uint32_t row = 0; row < grid.rows; ++row) {
    for(std::uint32_t col = 0; col < grid.cols; ++col) {
      st::grid_put(grid, row, col, static_cast<char32_t>(U'A' + row), 0);
    }
  }
}

// One char per row: the first cell's letter, '.' for an empty cell.
std::string first_column(const st::Grid& grid) {
  std::string out;
  for(std::uint32_t row = 0; row < grid.rows; ++row) {
    const char32_t code = st::span_at(st::grid_row(grid, row), 0).codepoint;
    out += code == 0 ? '.' : static_cast<char>(code);
  }
  return out;
}

std::string row_text(const st::Grid& grid, std::uint32_t row) {
  std::string out;
  for(const st::Cell& cell : st::grid_row(grid, row)) {
    out += cell.codepoint == 0 ? '.' : static_cast<char>(cell.codepoint);
  }
  return out;
}

void put_text(st::Grid& grid, std::uint32_t row, std::string_view text) {
  for(std::uint32_t col = 0; col < text.size(); ++col) {
    st::grid_put(grid, row, col, static_cast<char32_t>(text.at(col)), 0);
  }
}

bool all_blank(const st::Grid& grid) {
  for(std::uint32_t row = 0; row < grid.rows; ++row) {
    const std::span<const st::Cell> cells = st::grid_row(grid, row);
    if(cells.size() != grid.cols) {
      return false;
    }
    for(const st::Cell& cell : cells) {
      if(cell.codepoint != 0 || cell.style != 0 || cell.flags != 0) {
        return false;
      }
    }
  }
  return true;
}

std::string dirty_flags(const st::Grid& grid) {
  std::string out;
  for(std::uint32_t row = 0; row < grid.rows; ++row) {
    out += st::grid_row_dirty(grid, row) ? 'D' : '-';
  }
  return out;
}

struct Fixture {
  st::Arena arena = make_arena();
  st::Grid grid;
  Fixture() {
    REQUIRE(st::grid_init(grid, arena, kRows, kCols));
    fill_letters(grid);
    st::grid_clear_dirty(grid);
  }
};

}    // namespace

TEST_CASE("grid_init makes a blank, fully dirty grid", "[grid]") {
  st::Arena arena = make_arena();
  st::Grid grid;
  REQUIRE(st::grid_init(grid, arena, kRows, kCols));
  REQUIRE(grid.rows == kRows);
  REQUIRE(grid.cols == kCols);
  REQUIRE(grid.all_dirty);
  REQUIRE(all_blank(grid));
  REQUIRE(st::grid_row(grid, kRows).empty());
}

TEST_CASE("grid_init reports bad size and arena exhaustion", "[grid]") {
  st::Arena arena = make_arena();
  st::Grid grid;

  auto no_rows = st::grid_init(grid, arena, 0, kCols);
  REQUIRE_FALSE(no_rows);
  REQUIRE(no_rows.error() == std::errc::invalid_argument);
  auto no_cols = st::grid_init(grid, arena, kRows, 0);
  REQUIRE_FALSE(no_cols);
  REQUIRE(no_cols.error() == std::errc::invalid_argument);

  constexpr std::uint32_t kHuge = 1U << 16U;
  auto huge = st::grid_init(grid, arena, kHuge, kHuge);
  REQUIRE_FALSE(huge);
  REQUIRE(huge.error() == std::errc::not_enough_memory);
  REQUIRE(arena.used == 0);

  // Cells fit, but the row map and dirty flags do not: the arena is rolled back.
  const std::size_t cell_bytes = sizeof(st::Cell) * kRows * kCols;
  st::Arena small;
  st::arena_init(small, block().first(cell_bytes));
  auto partial = st::grid_init(grid, small, kRows, kCols);
  REQUIRE_FALSE(partial);
  REQUIRE(partial.error() == std::errc::not_enough_memory);
  REQUIRE(small.used == 0);
}

TEST_CASE("grid re-init after arena_reset_to gives a new size", "[grid]") {
  st::Arena arena = make_arena();
  const std::size_t mark = st::arena_mark(arena);
  st::Grid grid;
  REQUIRE(st::grid_init(grid, arena, kRows, kCols));
  const std::size_t used_first = arena.used;
  st::arena_reset_to(arena, mark);
  REQUIRE(st::grid_init(grid, arena, kRows * 2, kCols * 2));
  REQUIRE(grid.rows == kRows * 2);
  REQUIRE(arena.used > used_first);
  REQUIRE(st::grid_row(grid, (kRows * 2) - 1).size() == kCols * 2);
}

TEST_CASE("grid_put writes a cell with style and flags", "[grid]") {
  Fixture fix;
  st::grid_put(fix.grid, 2, 3, U'z', kStyleRed, st::kCellWide);
  const st::Cell cell = st::span_at(st::grid_row(fix.grid, 2), 3);
  REQUIRE(cell.codepoint == U'z');
  REQUIRE(cell.style == kStyleRed);
  REQUIRE(cell.flags == st::kCellWide);
  REQUIRE(dirty_flags(fix.grid) == "--D--");

  // Out of range is ignored.
  st::grid_clear_dirty(fix.grid);
  st::grid_put(fix.grid, kRows, 0, U'q', 0);
  st::grid_put(fix.grid, 0, kCols, U'q', 0);
  REQUIRE(dirty_flags(fix.grid) == "-----");
  REQUIRE(row_text(fix.grid, 0) == "AAAAAA");
}

TEST_CASE("grid_erase_cells blanks a range with the given style", "[grid]") {
  Fixture fix;
  st::grid_erase_cells(fix.grid, 1, 2, 4, kStyleRed);
  REQUIRE(row_text(fix.grid, 1) == "BB..BB");
  REQUIRE(st::span_at(st::grid_row(fix.grid, 1), 2).style == kStyleRed);
  REQUIRE(st::span_at(st::grid_row(fix.grid, 1), 1).style == 0);
  REQUIRE(dirty_flags(fix.grid) == "-D---");

  // End is clamped, empty and out-of-range ranges do nothing.
  st::grid_clear_dirty(fix.grid);
  st::grid_erase_cells(fix.grid, 2, 4, kCols + kOverCols, 0);
  REQUIRE(row_text(fix.grid, 2) == "CCCC..");
  st::grid_clear_dirty(fix.grid);
  st::grid_erase_cells(fix.grid, 3, 3, 3, 0);
  st::grid_erase_cells(fix.grid, kRows, 0, kCols, 0);
  REQUIRE(dirty_flags(fix.grid) == "-----");
  REQUIRE(row_text(fix.grid, 3) == "DDDDDD");
}

TEST_CASE("grid_erase_rows blanks whole rows", "[grid]") {
  Fixture fix;
  st::grid_erase_rows(fix.grid, 1, 3, 0);
  REQUIRE(first_column(fix.grid) == "A..DE");
  REQUIRE(dirty_flags(fix.grid) == "-DD--");

  st::grid_erase_rows(fix.grid, 0, kRows + kOverRows, 0);
  REQUIRE(first_column(fix.grid) == ".....");
}

TEST_CASE("grid_scroll_up over the full screen feeds the scrollback", "[grid]") {
  Fixture fix;
  st::Scrollback ring;
  REQUIRE(st::scrollback_init(ring, fix.arena, 10, kCols));

  st::grid_scroll_up(fix.grid, &ring, 0, kRows, 2, 0);
  REQUIRE(first_column(fix.grid) == "CDE..");
  REQUIRE(ring.count == 2);
  REQUIRE(st::span_at(st::scrollback_row(ring, 0), 0).codepoint == U'B');
  REQUIRE(st::span_at(st::scrollback_row(ring, 1), 0).codepoint == U'A');
  REQUIRE(fix.grid.all_dirty);

  // Cell contents of a moved row stay intact.
  REQUIRE(row_text(fix.grid, 0) == "CCCCCC");
  REQUIRE(row_text(fix.grid, kRows - 1) == "......");
}

TEST_CASE("grid_scroll_up blanks the new rows with the given style", "[grid]") {
  Fixture fix;
  st::grid_scroll_up(fix.grid, nullptr, 0, kRows, 1, kStyleRed);
  REQUIRE(first_column(fix.grid) == "BCDE.");
  for(const st::Cell& cell : st::grid_row(fix.grid, kRows - 1)) {
    REQUIRE(cell.style == kStyleRed);
    REQUIRE(cell.codepoint == 0);
  }
}

TEST_CASE("grid_scroll_up with n above the region height clears the region", "[grid]") {
  Fixture fix;
  st::Scrollback ring;
  REQUIRE(st::scrollback_init(ring, fix.arena, 10, kCols));
  st::grid_scroll_up(fix.grid, &ring, 0, kRows, kRows + kOverRows, 0);
  REQUIRE(first_column(fix.grid) == ".....");
  REQUIRE(ring.count == kRows);
  REQUIRE(st::span_at(st::scrollback_row(ring, 0), 0).codepoint == U'E');
  REQUIRE(st::span_at(st::scrollback_row(ring, kRows - 1), 0).codepoint == U'A');
}

TEST_CASE("grid_scroll_up with a margin only moves rows in the region", "[grid]") {
  Fixture fix;
  st::Scrollback ring;
  REQUIRE(st::scrollback_init(ring, fix.arena, 10, kCols));

  // Region starting below row 0: rows 1..3 scroll, no scrollback.
  st::grid_scroll_up(fix.grid, &ring, 1, 4, 1, 0);
  REQUIRE(first_column(fix.grid) == "ACD.E");
  REQUIRE(ring.count == 0);
  REQUIRE(dirty_flags(fix.grid) == "-DDD-");
  REQUIRE_FALSE(fix.grid.all_dirty);
}

TEST_CASE("grid_scroll_up with a region at the top pushes to the scrollback", "[grid]") {
  Fixture fix;
  st::Scrollback ring;
  REQUIRE(st::scrollback_init(ring, fix.arena, 10, kCols));

  st::grid_scroll_up(fix.grid, &ring, 0, 3, 1, 0);
  REQUIRE(first_column(fix.grid) == "BC.DE");
  REQUIRE(ring.count == 1);
  REQUIRE(st::span_at(st::scrollback_row(ring, 0), 0).codepoint == U'A');
  REQUIRE(dirty_flags(fix.grid) == "DDD--");
}

TEST_CASE("grid_scroll_down shifts the region and blanks the top", "[grid]") {
  Fixture fix;
  st::grid_scroll_down(fix.grid, 1, 4, 2, 0);
  REQUIRE(first_column(fix.grid) == "A..BE");
  REQUIRE(dirty_flags(fix.grid) == "-DDD-");

  Fixture full;
  st::grid_scroll_down(full.grid, 0, kRows, 1, 0);
  REQUIRE(first_column(full.grid) == ".ABCD");
  REQUIRE(full.grid.all_dirty);
}

TEST_CASE("grid scroll ignores bad regions and n == 0", "[grid]") {
  Fixture fix;
  st::grid_scroll_up(fix.grid, nullptr, 3, 3, 1, 0);
  st::grid_scroll_up(fix.grid, nullptr, 4, 2, 1, 0);
  st::grid_scroll_up(fix.grid, nullptr, 0, kRows + 1, 1, 0);
  st::grid_scroll_up(fix.grid, nullptr, 0, kRows, 0, 0);
  st::grid_scroll_down(fix.grid, 0, kRows, 0, 0);
  REQUIRE(first_column(fix.grid) == "ABCDE");
  REQUIRE(dirty_flags(fix.grid) == "-----");
}

TEST_CASE("repeated scrolls keep row contents correct", "[grid]") {
  Fixture fix;
  st::Scrollback ring;
  REQUIRE(st::scrollback_init(ring, fix.arena, 3, kCols));

  // Scroll many times with new text at the bottom, wrapping the row map and ring.
  constexpr std::uint32_t kLines = 12;
  for(std::uint32_t i = 0; i < kLines; ++i) {
    st::grid_scroll_up(fix.grid, &ring, 0, kRows, 1, 0);
    st::grid_put(fix.grid, kRows - 1, 0, static_cast<char32_t>(U'a' + i), 0);
  }
  REQUIRE(first_column(fix.grid) == "hijkl");
  REQUIRE(ring.count == 3);
  REQUIRE(st::span_at(st::scrollback_row(ring, 0), 0).codepoint == U'g');
  REQUIRE(st::span_at(st::scrollback_row(ring, 2), 0).codepoint == U'e');
}

TEST_CASE("grid_insert_lines and grid_delete_lines work inside a region", "[grid]") {
  Fixture fix;
  st::grid_insert_lines(fix.grid, 1, 4, 1, 0);
  REQUIRE(first_column(fix.grid) == "A.BCE");

  st::grid_delete_lines(fix.grid, 1, 4, 2, 0);
  REQUIRE(first_column(fix.grid) == "AC..E");
}

TEST_CASE("grid_insert_chars shifts the tail right", "[grid]") {
  Fixture fix;
  put_text(fix.grid, 0, "abcdef");
  st::grid_clear_dirty(fix.grid);
  st::grid_insert_chars(fix.grid, 0, 2, 2, kStyleRed);
  REQUIRE(row_text(fix.grid, 0) == "ab..cd");
  REQUIRE(st::span_at(st::grid_row(fix.grid, 0), 2).style == kStyleRed);
  REQUIRE(dirty_flags(fix.grid) == "D----");

  // n larger than the tail blanks the tail; n == 0 and bad columns do nothing.
  st::grid_insert_chars(fix.grid, 0, 4, kCols, 0);
  REQUIRE(row_text(fix.grid, 0) == "ab....");
  st::grid_insert_chars(fix.grid, 1, 0, 0, 0);
  st::grid_insert_chars(fix.grid, 1, kCols, 1, 0);
  REQUIRE(row_text(fix.grid, 1) == "BBBBBB");
}

TEST_CASE("grid_delete_chars shifts the tail left", "[grid]") {
  Fixture fix;
  put_text(fix.grid, 0, "abcdef");
  st::grid_clear_dirty(fix.grid);
  st::grid_delete_chars(fix.grid, 0, 1, 2, kStyleRed);
  REQUIRE(row_text(fix.grid, 0) == "adef..");
  REQUIRE(st::span_at(st::grid_row(fix.grid, 0), kCols - 1).style == kStyleRed);
  REQUIRE(dirty_flags(fix.grid) == "D----");

  st::grid_delete_chars(fix.grid, 0, 2, kCols, 0);
  REQUIRE(row_text(fix.grid, 0) == "ad....");
  st::grid_delete_chars(fix.grid, kRows, 0, 1, 0);
  REQUIRE(row_text(fix.grid, 1) == "BBBBBB");
}

TEST_CASE("dirty rows are listed in order and cleared", "[grid]") {
  Fixture fix;
  REQUIRE_FALSE(fix.grid.all_dirty);
  std::array<std::uint32_t, kRows> out{};
  REQUIRE(st::grid_dirty_rows(fix.grid, out) == 0);

  st::grid_put(fix.grid, 3, 0, U'x', 0);
  st::grid_mark_dirty(fix.grid, 1);
  st::grid_mark_dirty(fix.grid, kRows + 3);    // ignored
  REQUIRE(st::grid_dirty_rows(fix.grid, out) == 2);
  REQUIRE(out.at(0) == 1);
  REQUIRE(out.at(1) == 3);

  // A short output span stops early.
  std::array<std::uint32_t, 1> one{};
  REQUIRE(st::grid_dirty_rows(fix.grid, one) == 1);
  REQUIRE(one.at(0) == 1);

  st::grid_clear_dirty(fix.grid);
  REQUIRE(st::grid_dirty_rows(fix.grid, out) == 0);
  REQUIRE(dirty_flags(fix.grid) == "-----");
}

TEST_CASE("all_dirty reports every row until cleared", "[grid]") {
  Fixture fix;
  fix.grid.all_dirty = true;
  std::array<std::uint32_t, kRows> out{};
  REQUIRE(st::grid_dirty_rows(fix.grid, out) == kRows);
  REQUIRE(out.at(kRows - 1) == kRows - 1);
  REQUIRE_FALSE(st::grid_row_dirty(fix.grid, kRows));
  st::grid_clear_dirty(fix.grid);
  REQUIRE_FALSE(fix.grid.all_dirty);
  REQUIRE(st::grid_dirty_rows(fix.grid, out) == 0);
}
