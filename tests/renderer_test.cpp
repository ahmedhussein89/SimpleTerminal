#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include <catch2/catch_test_macros.hpp>

#include "core/arena.hpp"
#include "core/cell.hpp"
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
