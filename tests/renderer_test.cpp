#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <system_error>

#include <catch2/catch_test_macros.hpp>

#include "core/arena.hpp"
#include "core/cell.hpp"
#include "core/grid.hpp"
#include "core/span_at.hpp"
#include "core/style.hpp"
#include "renderer/cell_instances.hpp"

namespace {

constexpr std::size_t kAlign = 64;
constexpr std::size_t kBlockSize = std::size_t{256} * 1024;
constexpr std::uint32_t kCapacity = 8;
constexpr std::size_t kRowLength = 4;
constexpr std::uint8_t kFull = 255;
constexpr std::uint32_t kRedBytes = 0xFF0000FFU;    // RGBA bytes ff 00 00 ff, read as little-endian
constexpr std::uint32_t kGreenBytes = 0xFF00FF00U;
constexpr std::uint32_t kBlueBytes = 0xFFFF0000U;

struct Fixture {
  st::StyleTable styles;

  Fixture() {
    alignas(kAlign) static std::array<std::byte, kBlockSize> storage;
    st::Arena arena;
    st::arena_init(arena, storage);
    REQUIRE(st::style_table_init(styles, arena, kCapacity).has_value());
  }
};

st::Color rgb(std::uint8_t red, std::uint8_t green, std::uint8_t blue) {
  return st::Color{.kind = st::ColorKind::Rgb, .r = red, .g = green, .b = blue};
}

st::Color indexed(std::uint8_t index) {
  return st::Color{.kind = st::ColorKind::Indexed, .r = index, .g = 0, .b = 0};
}

}    // namespace

TEST_CASE("glyph_slot maps printable ASCII and falls back to '?'", "[renderer]") {
  REQUIRE(st::glyph_slot(U' ') == 0);
  REQUIRE(st::glyph_slot(U'A') == U'A' - U' ');
  REQUIRE(st::glyph_slot(U'~') == st::kAtlasGlyphCount - 1);
  REQUIRE(st::glyph_slot(0) == 0);
  REQUIRE(st::glyph_slot(U'\n') == st::glyph_slot(U'?'));
  REQUIRE(st::glyph_slot(0x7F) == st::glyph_slot(U'?'));
  REQUIRE(st::glyph_slot(0x2500) == st::glyph_slot(U'?'));
  REQUIRE(st::glyph_slot(U'~') / st::kAtlasColumns < st::kAtlasRows);
}

TEST_CASE("resolve_color covers default, palette and true color", "[renderer]") {
  REQUIRE(st::resolve_color(st::Color{}, st::kDefaultForeground) == st::kDefaultForeground);
  REQUIRE(st::resolve_color(indexed(1), 0) == 0xFF0000CDU);    // xterm red 205,0,0
  REQUIRE(st::resolve_color(indexed(15), 0) == 0xFFFFFFFFU);
  REQUIRE(st::resolve_color(indexed(16), 0) == 0xFF000000U);     // cube origin
  REQUIRE(st::resolve_color(indexed(196), 0) == kRedBytes);      // cube 5,0,0
  REQUIRE(st::resolve_color(indexed(46), 0) == kGreenBytes);     // cube 0,5,0
  REQUIRE(st::resolve_color(indexed(21), 0) == kBlueBytes);      // cube 0,0,5
  REQUIRE(st::resolve_color(indexed(232), 0) == 0xFF080808U);    // first grey
  REQUIRE(st::resolve_color(indexed(255), 0) == 0xFFEEEEEEU);    // last grey
  REQUIRE(st::resolve_color(rgb(0x11, 0x22, 0x33), 0) == 0xFF332211U);
}

TEST_CASE("fill_row_instances builds one instance per cell", "[renderer]") {
  Fixture fixture;
  st::Style red_on_blue{};
  red_on_blue.fg = rgb(kFull, 0, 0);
  red_on_blue.bg = rgb(0, 0, kFull);
  red_on_blue.attrs = st::kAttrUnderline | st::kAttrStrikethrough;
  const st::StyleRef styled = st::style_intern(fixture.styles, red_on_blue);

  const std::array<st::Cell, kRowLength> row{st::Cell{.codepoint = U'h', .style = 0, .flags = 0},
                                             st::Cell{.codepoint = U'i', .style = styled.index, .flags = 0},
                                             st::Cell{.codepoint = 0, .style = styled.index, .flags = 0},
                                             st::Cell{.codepoint = 0x4E2D, .style = 0, .flags = st::kCellWide}};
  std::array<st::CellInstance, kRowLength> out{};
  st::fill_row_instances(out, row, fixture.styles, st::kNoCursorColumn);

  REQUIRE(out.at(0).glyph == st::glyph_slot(U'h'));
  REQUIRE(out.at(0).fg == st::kDefaultForeground);
  REQUIRE(out.at(0).bg == st::kDefaultBackground);
  REQUIRE(out.at(0).flags == 0);
  REQUIRE(out.at(1).glyph == st::glyph_slot(U'i'));
  REQUIRE(out.at(1).fg == kRedBytes);
  REQUIRE(out.at(1).bg == kBlueBytes);
  REQUIRE(out.at(1).flags == (st::kInstanceUnderline | st::kInstanceStrike));
  REQUIRE(out.at(2).glyph == 0);
  REQUIRE(out.at(2).bg == kBlueBytes);
  REQUIRE(out.at(3).glyph == st::glyph_slot(U'?'));
}

TEST_CASE("fill_row_instances handles inverse, invisible, wide tail and the cursor", "[renderer]") {
  Fixture fixture;
  st::Style inverse{};
  inverse.fg = rgb(kFull, 0, 0);
  inverse.bg = rgb(0, 0, kFull);
  inverse.attrs = st::kAttrInverse;
  st::Style hidden = inverse;
  hidden.attrs = st::kAttrInvisible;
  const std::uint16_t inverse_index = st::style_intern(fixture.styles, inverse).index;
  const std::uint16_t hidden_index = st::style_intern(fixture.styles, hidden).index;

  const std::array<st::Cell, kRowLength> row{st::Cell{.codepoint = U'a', .style = inverse_index, .flags = 0},
                                             st::Cell{.codepoint = U'b', .style = hidden_index, .flags = 0},
                                             st::Cell{.codepoint = 0, .style = 0, .flags = st::kCellWideTail},
                                             st::Cell{.codepoint = U'd', .style = 0, .flags = 0}};
  std::array<st::CellInstance, kRowLength> out{};
  st::fill_row_instances(out, row, fixture.styles, kRowLength - 1);

  REQUIRE(out.at(0).fg == kBlueBytes);    // inverse swaps
  REQUIRE(out.at(0).bg == kRedBytes);
  REQUIRE(out.at(1).fg == out.at(1).bg);    // invisible: text in the background color
  REQUIRE(out.at(1).glyph == 0);
  REQUIRE(out.at(2).glyph == 0);
  REQUIRE(out.at(3).fg == st::kDefaultBackground);    // the cursor cell is inverted
  REQUIRE(out.at(3).bg == st::kDefaultForeground);
  REQUIRE(out.at(3).glyph == st::glyph_slot(U'd'));

  // Cursor on an inverse cell turns it back.
  st::fill_row_instances(out, row, fixture.styles, 0);
  REQUIRE(out.at(0).fg == kRedBytes);
  REQUIRE(out.at(0).bg == kBlueBytes);
}

TEST_CASE("snapshot_take copies dirty rows, owns the dirty flags and is independent of the grid afterwards", "[renderer]") {
  constexpr std::uint32_t kRows = 3;
  constexpr std::uint32_t kCols = 4;
  alignas(kAlign) static std::array<std::byte, kBlockSize> storage;
  st::Arena arena;
  st::arena_init(arena, storage);
  st::StyleTable styles;
  REQUIRE(st::style_table_init(styles, arena, kCapacity).has_value());
  st::Grid grid;
  REQUIRE(st::grid_init(grid, arena, kRows, kCols).has_value());
  st::RenderSnapshot snap;
  REQUIRE(st::snapshot_init(snap, arena, kRows * kCols).has_value());
  REQUIRE(st::snapshot_resize(snap, kRows, kCols).has_value());
  const st::RenderCursor hidden{.row = 0, .col = 0, .visible = false};

  // The first snapshot takes every row (resize forces it) and clears the grid's flags.
  st::grid_put(grid, 1, 2, U'A', 0);
  REQUIRE(st::snapshot_take(snap, grid, styles, hidden).has_value());
  REQUIRE_FALSE(st::grid_row_dirty(grid, 1));
  REQUIRE(st::span_at(snap.row_pending, 0) == 1);
  REQUIRE(st::span_at(snap.row_pending, 2) == 1);
  REQUIRE(st::span_at(snap.instances, (1 * kCols) + 2).glyph == st::glyph_slot(U'A'));
  std::ranges::fill(snap.row_pending, std::uint8_t{0});    // what a draw does after uploading

  // Only row 1 is dirty now; then the grid changes after the snapshot.
  st::grid_put(grid, 1, 2, U'B', 0);
  REQUIRE(st::snapshot_take(snap, grid, styles, hidden).has_value());
  st::grid_put(grid, 1, 2, U'C', 0);
  st::grid_put(grid, 2, 0, U'D', 0);
  REQUIRE(st::span_at(snap.row_pending, 0) == 0);
  REQUIRE(st::span_at(snap.row_pending, 1) == 1);
  REQUIRE(st::span_at(snap.row_pending, 2) == 0);
  REQUIRE(st::span_at(snap.instances, (1 * kCols) + 2).glyph == st::glyph_slot(U'B'));    // not 'C'
  REQUIRE(st::span_at(snap.instances, (2 * kCols) + 0).glyph == 0);                       // not 'D'

  // Two snapshots before one draw add up: row 2 joins row 1.
  REQUIRE(st::snapshot_take(snap, grid, styles, hidden).has_value());
  REQUIRE(st::span_at(snap.row_pending, 1) == 1);
  REQUIRE(st::span_at(snap.row_pending, 2) == 1);
  REQUIRE(st::span_at(snap.instances, (1 * kCols) + 2).glyph == st::glyph_slot(U'C'));
  REQUIRE(st::span_at(snap.instances, (2 * kCols) + 0).glyph == st::glyph_slot(U'D'));
}

TEST_CASE("snapshot_take rebuilds the old and new cursor rows and rejects a wrong grid size", "[renderer]") {
  constexpr std::uint32_t kRows = 3;
  constexpr std::uint32_t kCols = 4;
  alignas(kAlign) static std::array<std::byte, kBlockSize> storage;
  st::Arena arena;
  st::arena_init(arena, storage);
  st::StyleTable styles;
  REQUIRE(st::style_table_init(styles, arena, kCapacity).has_value());
  st::Grid grid;
  REQUIRE(st::grid_init(grid, arena, kRows, kCols).has_value());
  st::Grid other;
  REQUIRE(st::grid_init(other, arena, kRows + 1, kCols).has_value());
  st::RenderSnapshot snap;
  REQUIRE(st::snapshot_init(snap, arena, kRows * kCols).has_value());
  REQUIRE(st::snapshot_take(snap, grid, styles, st::RenderCursor{}).error() == std::errc::invalid_argument);    // not resized
  REQUIRE(st::snapshot_resize(snap, kRows, kCols).has_value());
  REQUIRE(st::snapshot_take(snap, other, styles, st::RenderCursor{}).error() == std::errc::invalid_argument);
  REQUIRE(st::grid_row_dirty(other, 0));    // untouched on error

  REQUIRE(st::snapshot_take(snap, grid, styles, st::RenderCursor{.row = 0, .col = 1, .visible = true}).has_value());
  REQUIRE(st::span_at(snap.instances, 1).bg == st::kDefaultForeground);    // cursor cell is inverted
  std::ranges::fill(snap.row_pending, std::uint8_t{0});

  REQUIRE(st::snapshot_take(snap, grid, styles, st::RenderCursor{.row = 2, .col = 3, .visible = true}).has_value());
  REQUIRE(st::span_at(snap.row_pending, 0) == 1);    // old cursor row
  REQUIRE(st::span_at(snap.row_pending, 1) == 0);
  REQUIRE(st::span_at(snap.row_pending, 2) == 1);    // new cursor row
  REQUIRE(st::span_at(snap.instances, 1).bg == st::kDefaultBackground);
  REQUIRE(st::span_at(snap.instances, (2 * kCols) + 3).bg == st::kDefaultForeground);
}

TEST_CASE("snapshot_init and snapshot_resize check their sizes", "[renderer]") {
  constexpr std::uint32_t kRows = 3;
  constexpr std::uint32_t kCols = 4;
  constexpr std::uint32_t kTooManyCells = 1U << 30U;    // far more than the test arena holds
  alignas(kAlign) static std::array<std::byte, kBlockSize> storage;
  st::Arena arena;
  st::arena_init(arena, storage);
  st::StyleTable styles;
  REQUIRE(st::style_table_init(styles, arena, kCapacity).has_value());
  st::Grid grid;
  REQUIRE(st::grid_init(grid, arena, kRows, kCols).has_value());

  st::RenderSnapshot snap;
  REQUIRE(st::snapshot_init(snap, arena, 0).error() == std::errc::invalid_argument);
  const std::size_t mark = st::arena_mark(arena);
  REQUIRE(st::snapshot_init(snap, arena, kTooManyCells).error() == std::errc::not_enough_memory);
  REQUIRE(st::arena_mark(arena) == mark);    // arena left as it was

  REQUIRE(st::snapshot_init(snap, arena, kRows * kCols).has_value());
  REQUIRE(st::snapshot_resize(snap, 0, kCols).error() == std::errc::invalid_argument);
  REQUIRE(st::snapshot_resize(snap, kRows, 0).error() == std::errc::invalid_argument);
  REQUIRE(st::snapshot_resize(snap, kRows + 1, kCols).error() == std::errc::not_enough_memory);

  // A resize after a snapshot forces a full one again and drops stale pending marks.
  REQUIRE(st::snapshot_resize(snap, kRows, kCols).has_value());
  REQUIRE(st::snapshot_take(snap, grid, styles, st::RenderCursor{.row = 0, .col = 0, .visible = false}).has_value());
  REQUIRE_FALSE(snap.upload_all);
  REQUIRE(st::span_at(snap.row_pending, 0) == 1);
  REQUIRE(st::snapshot_resize(snap, kRows - 1, kCols).has_value());
  REQUIRE(snap.upload_all);
  REQUIRE(st::span_at(snap.row_pending, 0) == 0);
  REQUIRE(st::span_at(snap.row_pending, kRows - 1) == 0);
}

TEST_CASE("snapshot_take rebuilds the old cursor row when the cursor is hidden", "[renderer]") {
  constexpr std::uint32_t kRows = 3;
  constexpr std::uint32_t kCols = 4;
  constexpr std::uint32_t kCursorRow = 1;
  constexpr std::size_t kCursorCell = std::size_t{kCursorRow} * kCols;
  alignas(kAlign) static std::array<std::byte, kBlockSize> storage;
  st::Arena arena;
  st::arena_init(arena, storage);
  st::StyleTable styles;
  REQUIRE(st::style_table_init(styles, arena, kCapacity).has_value());
  st::Grid grid;
  REQUIRE(st::grid_init(grid, arena, kRows, kCols).has_value());
  st::RenderSnapshot snap;
  REQUIRE(st::snapshot_init(snap, arena, kRows * kCols).has_value());
  REQUIRE(st::snapshot_resize(snap, kRows, kCols).has_value());

  REQUIRE(st::snapshot_take(snap, grid, styles, st::RenderCursor{.row = kCursorRow, .col = 0, .visible = true}).has_value());
  REQUIRE(st::span_at(snap.instances, kCursorCell).bg == st::kDefaultForeground);
  std::ranges::fill(snap.row_pending, std::uint8_t{0});

  REQUIRE(st::snapshot_take(snap, grid, styles, st::RenderCursor{.row = kCursorRow, .col = 0, .visible = false}).has_value());
  REQUIRE(st::span_at(snap.row_pending, 0) == 0);
  REQUIRE(st::span_at(snap.row_pending, kCursorRow) == 1);
  REQUIRE(st::span_at(snap.row_pending, 2) == 0);
  REQUIRE(st::span_at(snap.instances, kCursorCell).bg == st::kDefaultBackground);
}
