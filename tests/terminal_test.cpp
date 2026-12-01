#include <array>
#include <cstddef>
#include <cstdint>
#include <source_location>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#include <catch2/catch_test_macros.hpp>

#include "core/grid_dump.hpp"
#include "core/terminal.hpp"

// Strings use "\033" (octal ESC) because "\x1b7" would be read as one hex escape.

namespace {

using std::string_literals::operator""s;

constexpr std::size_t kBlockBytes = 4U << 20U;    // the style table alone needs about 1 MB
constexpr std::size_t kDumpBytes = 1U << 16U;
constexpr std::uint32_t kRows = 5;
constexpr std::uint32_t kCols = 10;
constexpr std::uint32_t kScrollbackLines = 100;
constexpr std::uint32_t kLastCol = 9;
constexpr std::uint32_t kLastRow = 4;

// Expected cursor positions, colours and counts are literal on purpose: a named constant
// for each would hide what a test checks. Ends at the end of the file.
// NOLINTBEGIN(readability-magic-numbers,cppcoreguidelines-avoid-magic-numbers)

using Pos = std::pair<std::uint32_t, std::uint32_t>;

template <typename Lhs, typename Rhs>
void expect_eq(const Lhs& lhs, const Rhs& rhs, std::source_location loc = std::source_location::current()) {
  INFO("called from line " << loc.line());
  if constexpr(std::is_integral_v<Lhs> && std::is_integral_v<Rhs>) {
    REQUIRE(static_cast<std::int64_t>(lhs) == static_cast<std::int64_t>(rhs));    // avoids sign-compare warnings
  } else {
    REQUIRE(lhs == rhs);
  }
}

void expect(bool cond, std::source_location loc = std::source_location::current()) {
  INFO("called from line " << loc.line());
  REQUIRE(cond);
}

void expect_not(bool cond, std::source_location loc = std::source_location::current()) {
  INFO("called from line " << loc.line());
  REQUIRE_FALSE(cond);
}

struct Rig {
  st::Arena arena{};
  st::Terminal term{};
  st::Parser parser{};
};

// Static storage so two rigs can exist at once and nothing big sits on the stack.
std::span<std::byte> block(std::size_t slot) {
  static std::array<std::array<std::byte, kBlockBytes>, 2> blocks;
  return blocks.at(slot);
}

void init_rig(Rig& rig, std::uint32_t rows = kRows, std::uint32_t cols = kCols, std::size_t slot = 0) {
  st::arena_init(rig.arena, block(slot));
  expect(st::terminal_init(rig.term, rig.arena, rows, cols, kScrollbackLines).has_value());
}

void feed(Rig& rig, std::string_view text) {
  st::terminal_feed(rig.term, rig.parser, std::as_bytes(std::span<const char>(text.data(), text.size())));
}

std::string dump(const Rig& rig) {
  static std::array<char, kDumpBytes> buf;
  const std::size_t len = st::grid_dump_text(st::terminal_grid(rig.term), buf);
  return {buf.data(), len};
}

Pos cursor(const Rig& rig) {
  return {rig.term.cursor_row, rig.term.cursor_col};
}

std::string reply(Rig& rig) {
  const std::span<const char> out = st::terminal_take_reply(rig.term);
  return {out.data(), out.size()};
}

const st::Cell& cell_at(const Rig& rig, std::uint32_t row, std::uint32_t col) {
  return st::grid_row(st::terminal_grid(rig.term), row).subspan(col, 1).front();
}

st::Style style_at(const Rig& rig, std::uint32_t row, std::uint32_t col) {
  return st::style_get(rig.term.styles, cell_at(rig, row, col).style);
}

st::Color indexed(std::uint8_t idx) {
  return {.kind = st::ColorKind::Indexed, .r = idx, .g = 0, .b = 0};
}

st::Color rgb(std::uint8_t red, std::uint8_t green, std::uint8_t blue) {
  return {.kind = st::ColorKind::Rgb, .r = red, .g = green, .b = blue};
}

bool color_is(const st::Color& lhs, const st::Color& rhs) {
  return lhs.kind == rhs.kind && lhs.r == rhs.r && lhs.g == rhs.g && lhs.b == rhs.b;
}

// Fills the screen with `letter` (the cursor ends after the last cell, with a pending
// wrap). If `row` is not 0, the cursor then moves to 1-based (row, col).
void fill_screen(Rig& rig, char letter, std::uint32_t row, std::uint32_t col) {
  const std::string line(rig.term.cols, letter);
  feed(rig, "\033[H"s);
  for(std::uint32_t idx = 0; idx < rig.term.rows; ++idx) {
    feed(rig, line);
  }
  if(row != 0) {
    feed(rig, "\033["s + std::to_string(row) + ";" + std::to_string(col) + "H");
  }
}

// Whole-state equality for the split-feed test.
bool same_state(const Rig& lhs, const Rig& rhs) {
  if(dump(lhs) != dump(rhs) || cursor(lhs) != cursor(rhs) || lhs.term.pending_wrap != rhs.term.pending_wrap ||
     lhs.term.alt_active != rhs.term.alt_active || lhs.term.scrollback.count != rhs.term.scrollback.count ||
     lhs.term.reply_len != rhs.term.reply_len || lhs.term.scroll_top != rhs.term.scroll_top ||
     lhs.term.scroll_bottom != rhs.term.scroll_bottom || lhs.term.style != rhs.term.style) {
    return false;
  }
  for(std::uint32_t row = 0; row < lhs.term.rows; ++row) {
    for(std::uint32_t col = 0; col < lhs.term.cols; ++col) {
      const st::Cell& cell_l = cell_at(lhs, row, col);
      const st::Cell& cell_r = cell_at(rhs, row, col);
      if(cell_l.codepoint != cell_r.codepoint || !st::style_equal(style_at(lhs, row, col), style_at(rhs, row, col))) {
        return false;
      }
    }
  }
  return true;
}

}    // namespace

TEST_CASE("terminal_init validates and rolls back", "[terminal]") {
  Rig rig;
  st::arena_init(rig.arena, block(0));
  expect_eq(st::terminal_init(rig.term, rig.arena, 0, kCols, 0).error(), std::errc::invalid_argument);
  expect_eq(st::terminal_init(rig.term, rig.arena, kRows, 0, 0).error(), std::errc::invalid_argument);
  expect_eq(rig.arena.used, 0);

  Rig small;
  st::arena_init(small.arena, block(1).first(4096));
  expect_eq(st::terminal_init(small.term, small.arena, kRows, kCols, 0).error(), std::errc::not_enough_memory);
  expect_eq(small.arena.used, 0);

  expect(st::terminal_init(rig.term, rig.arena, kRows, kCols, 0).has_value());
  expect_eq(rig.term.rows, kRows);
  expect_eq(rig.term.scroll_bottom, kRows);
  expect(rig.term.modes.autowrap);
  expect(rig.term.modes.cursor_visible);
  expect_eq(dump(rig), "\n\n\n\n");
}

TEST_CASE("print: ASCII, UTF-8 and one cell per code point", "[terminal][print]") {
  Rig rig;
  init_rig(rig);
  feed(rig, "abc");
  expect_eq(dump(rig), "abc\n\n\n\n");
  expect_eq(cursor(rig), Pos{0, 3});

  feed(rig, "\r\n\xc3\xa9\xe6\x97\xa5\xf0\x9f\x98\x80\xff!");
  expect_eq(dump(rig), "abc\n\xc3\xa9\xe6\x97\xa5\xf0\x9f\x98\x80\xef\xbf\xbd!\n\n\n");
  expect_eq(cursor(rig), Pos{1, 5});
  expect_eq(cell_at(rig, 1, 1).codepoint, U'日');
}

TEST_CASE("print: autowrap with pending wrap", "[terminal][print]") {
  Rig rig;
  init_rig(rig);
  SECTION("the wrap happens on the next character") {
    feed(rig, "0123456789");
    expect_eq(cursor(rig), Pos{0, kLastCol});
    expect(rig.term.pending_wrap);
    feed(rig, "A");
    expect_eq(dump(rig), "0123456789\nA\n\n\n");
    expect_eq(cursor(rig), Pos{1, 1});
    expect_not(rig.term.pending_wrap);
  }
  SECTION("CR, cursor moves and erases clear the pending wrap") {
    feed(rig, "0123456789\r");
    expect_not(rig.term.pending_wrap);
    feed(rig, "A");
    expect_eq(dump(rig), "A123456789\n\n\n\n");
    feed(rig, "\033[1;10H");
    feed(rig, "xy");
    expect_eq(dump(rig), "A12345678x\ny\n\n\n");
  }
  SECTION("a long run wraps over several rows") {
    feed(rig, "aaaaaaaaaabbbbbbbbbbcc");
    expect_eq(dump(rig), "aaaaaaaaaa\nbbbbbbbbbb\ncc\n\n");
    expect_eq(cursor(rig), Pos{2, 2});
  }
  SECTION("autowrap off keeps the last column") {
    feed(rig, "\033[?7l0123456789XYZ");
    expect_eq(dump(rig), "012345678Z\n\n\n\n");
    expect_eq(cursor(rig), Pos{0, kLastCol});
    expect_not(rig.term.pending_wrap);
    feed(rig, "\033[?7h");
    expect(rig.term.modes.autowrap);
  }
  SECTION("wrapping on the last row scrolls") {
    fill_screen(rig, 'x', 0, 0);
    expect(rig.term.pending_wrap);
    feed(rig, "y");
    expect_eq(dump(rig), "xxxxxxxxxx\nxxxxxxxxxx\nxxxxxxxxxx\nxxxxxxxxxx\ny");
    expect_eq(rig.term.scrollback.count, 1);
  }
  SECTION("a wide code point is one cell for now") {
    feed(rig, "\xe6\x97\xa5");
    expect_eq(cursor(rig), Pos{0, 1});
  }
}

TEST_CASE("print: dirty rows", "[terminal][print]") {
  Rig rig;
  init_rig(rig);
  st::grid_clear_dirty(rig.term.main_grid);
  feed(rig, "\033[3;1Hz");
  expect(st::grid_row_dirty(rig.term.main_grid, 2));
  expect_not(st::grid_row_dirty(rig.term.main_grid, 1));
  expect_not(st::grid_row_dirty(rig.term.main_grid, 3));
}

TEST_CASE("C0 controls", "[terminal][c0]") {
  Rig rig;
  init_rig(rig);
  SECTION("BS stops at column 0 and moves back from a pending wrap") {
    feed(rig, "ab\b");
    expect_eq(cursor(rig), Pos{0, 1});
    feed(rig, "\b\b\b");
    expect_eq(cursor(rig), Pos{0, 0});
    feed(rig, "0123456789\b");
    expect_eq(cursor(rig), Pos{0, kLastCol - 1});
    expect_not(rig.term.pending_wrap);
  }
  SECTION("LF keeps the column, VT and FF are LF") {
    feed(rig, "ab\n");
    expect_eq(cursor(rig), Pos{1, 2});
    feed(rig, "\v\f");
    expect_eq(cursor(rig), Pos{3, 2});
  }
  SECTION("LNM makes LF a newline") {
    feed(rig, "\033[20hab\n");
    expect_eq(cursor(rig), Pos{1, 0});
    feed(rig, "\033[20l");
    expect_not(rig.term.modes.newline);
  }
  SECTION("BEL, SO, SI and NUL do nothing") {
    feed(rig, "a\a\x0e\x0f"s + std::string(1, '\0') + "b");
    expect_eq(dump(rig), "ab\n\n\n\n");
  }
  SECTION("IND, NEL and RI") {
    feed(rig, "ab\033D");
    expect_eq(cursor(rig), Pos{1, 2});
    feed(rig, "\033E");
    expect_eq(cursor(rig), Pos{2, 0});
    feed(rig, "\033M\033M");
    expect_eq(cursor(rig), Pos{0, 0});
    feed(rig, "\033Mx");    // at the top of the screen RI scrolls down
    expect_eq(dump(rig), "x\nab\n\n\n");
  }
}

TEST_CASE("LF scrolls into the scrollback", "[terminal][scroll]") {
  Rig rig;
  init_rig(rig);
  feed(rig, "1\r\n2\r\n3\r\n4\r\n5");
  expect_eq(rig.term.scrollback.count, 0);
  feed(rig, "\r\n6");
  expect_eq(dump(rig), "2\n3\n4\n5\n6");
  expect_eq(rig.term.scrollback.count, 1);
  expect_eq(st::scrollback_row(rig.term.scrollback, 0).front().codepoint, U'1');
  expect_eq(cursor(rig), Pos{kLastRow, 1});

  feed(rig, "\n7\n8");
  expect_eq(rig.term.scrollback.count, 3);
  expect_eq(st::scrollback_row(rig.term.scrollback, 0).front().codepoint, U'3');
  expect_eq(st::scrollback_row(rig.term.scrollback, 2).front().codepoint, U'1');
}

TEST_CASE("scroll region, IL, DL, SU, SD", "[terminal][scroll]") {
  Rig rig;
  init_rig(rig);
  feed(rig, "\033[1;1HA\033[2;1HB\033[3;1HC\033[4;1HD\033[5;1HE");
  expect_eq(dump(rig), "A\nB\nC\nD\nE");

  feed(rig, "\033[2;4r");
  expect_eq(rig.term.scroll_top, 1);
  expect_eq(rig.term.scroll_bottom, 4);
  expect_eq(cursor(rig), Pos{0, 0});

  SECTION("LF at the bottom margin scrolls only the region") {
    feed(rig, "\033[4;1H\n");
    expect_eq(dump(rig), "A\nC\nD\n\nE");
    expect_eq(cursor(rig), Pos{3, 0});
    expect_eq(rig.term.scrollback.count, 0);
  }
  SECTION("LF below the region does not scroll") {
    feed(rig, "\033[5;1H\n\n");
    expect_eq(dump(rig), "A\nB\nC\nD\nE");
    expect_eq(cursor(rig), Pos{kLastRow, 0});
  }
  SECTION("RI at the top margin scrolls down") {
    feed(rig, "\033[2;1H\033M");
    expect_eq(dump(rig), "A\n\nB\nC\nE");
  }
  SECTION("IL and DL") {
    feed(rig, "\033[2;3H\033[L");
    expect_eq(dump(rig), "A\n\nB\nC\nE");
    expect_eq(cursor(rig), Pos{1, 0});
    feed(rig, "\033[M");
    expect_eq(dump(rig), "A\nB\nC\n\nE");
    feed(rig, "\033[2M");
    expect_eq(dump(rig), "A\n\n\n\nE");
  }
  SECTION("IL and DL outside the region do nothing") {
    feed(rig, "\033[1;3H\033[L\033[5;3H\033[M");
    expect_eq(dump(rig), "A\nB\nC\nD\nE");
    expect_eq(cursor(rig), Pos{kLastRow, 2});
  }
  SECTION("SU and SD") {
    feed(rig, "\033[S");
    expect_eq(dump(rig), "A\nC\nD\n\nE");
    feed(rig, "\033[2T");
    expect_eq(dump(rig), "A\n\n\nC\nE");
  }
  SECTION("a region starting at row 0 feeds the scrollback") {
    feed(rig, "\033[1;3r\033[3;1H\n");
    expect_eq(dump(rig), "B\nC\n\nD\nE");
    expect_eq(rig.term.scrollback.count, 1);
    expect_eq(st::scrollback_row(rig.term.scrollback, 0).front().codepoint, U'A');
  }
  SECTION("DECSTBM") {
    feed(rig, "\033[3;3r");    // top >= bottom: ignored
    expect_eq(rig.term.scroll_top, 1);
    feed(rig, "\033[5;1H\033[r");    // no parameters: the whole screen, cursor home
    expect_eq(rig.term.scroll_top, 0);
    expect_eq(rig.term.scroll_bottom, kRows);
    expect_eq(cursor(rig), Pos{0, 0});
    feed(rig, "\033[2;99r");    // bottom is clamped
    expect_eq(rig.term.scroll_top, 1);
    expect_eq(rig.term.scroll_bottom, kRows);
  }
}

TEST_CASE("erase", "[terminal][erase]") {
  Rig rig;
  init_rig(rig);
  fill_screen(rig, 'A', 3, 5);
  expect_eq(cursor(rig), Pos{2, 4});
  const std::string full = "AAAAAAAAAA";

  SECTION("ED 0 and the default") {
    feed(rig, "\033[J");
    expect_eq(dump(rig), full + "\n" + full + "\nAAAA\n\n");
  }
  SECTION("ED 1 includes the cursor cell") {
    feed(rig, "\033[1J");
    expect_eq(dump(rig), "\n\n     AAAAA\n" + full + "\n" + full);
  }
  SECTION("ED 2") {
    feed(rig, "\033[2J");
    expect_eq(dump(rig), "\n\n\n\n");
    expect_eq(cursor(rig), Pos{2, 4});
  }
  SECTION("ED 3 clears the scrollback only") {
    feed(rig, "\r\n\r\n\r\n\r\n\r\n");
    expect(rig.term.scrollback.count > 0);
    feed(rig, "\033[3J");
    expect_eq(rig.term.scrollback.count, 0);
  }
  SECTION("EL 0, 1, 2") {
    feed(rig, "\033[K");
    expect_eq(dump(rig), full + "\n" + full + "\nAAAA\n" + full + "\n" + full);
    feed(rig, "\033[1K");
    expect_eq(dump(rig), full + "\n" + full + "\n\n" + full + "\n" + full);
    feed(rig, "\033[2K");
    expect_eq(dump(rig), full + "\n" + full + "\n\n" + full + "\n" + full);
  }
  SECTION("EL 1 keeps the cells to the right") {
    feed(rig, "\033[1K");
    expect_eq(dump(rig), full + "\n" + full + "\n     AAAAA\n" + full + "\n" + full);
  }
  SECTION("ECH, ICH and DCH") {
    feed(rig, "\033[3X");
    expect_eq(dump(rig), full + "\n" + full + "\nAAAA   AAA\n" + full + "\n" + full);
    feed(rig, "\033[2@");
    expect_eq(dump(rig), full + "\n" + full + "\nAAAA     A\n" + full + "\n" + full);
  }
  SECTION("ICH and DCH on a full row") {
    feed(rig, "\033[2@");
    expect_eq(dump(rig), full + "\n" + full + "\nAAAA  AAAA\n" + full + "\n" + full);
    feed(rig, "\033[4P");
    expect_eq(dump(rig), full + "\n" + full + "\nAAAAAA\n" + full + "\n" + full);
  }
  SECTION("erase uses only the background colour") {
    feed(rig, "\033[1;31;44m\033[2J");
    const st::Style style = style_at(rig, 0, 0);
    expect(color_is(style.bg, indexed(4)));
    expect(color_is(style.fg, st::Color{}));
    expect_eq(style.attrs, 0);
    feed(rig, "\033[0m\033[1;1H\033[K");
    expect_eq(style_at(rig, 0, 0).bg.kind, st::ColorKind::Default);
  }
}

TEST_CASE("cursor movement and clamping", "[terminal][cursor]") {
  Rig rig;
  init_rig(rig);
  SECTION("absolute moves") {
    feed(rig, "\033[3;4H");
    expect_eq(cursor(rig), Pos{2, 3});
    feed(rig, "\033[H");
    expect_eq(cursor(rig), Pos{0, 0});
    feed(rig, "\033[0;0H");
    expect_eq(cursor(rig), Pos{0, 0});
    feed(rig, "\033[100;100H");
    expect_eq(cursor(rig), Pos{kLastRow, kLastCol});
    feed(rig, "\033[2;5f");
    expect_eq(cursor(rig), Pos{1, 4});
    feed(rig, "\033[3d");
    expect_eq(cursor(rig), Pos{2, 4});
    feed(rig, "\033[7G");
    expect_eq(cursor(rig), Pos{2, 6});
    feed(rig, "\033[2`");
    expect_eq(cursor(rig), Pos{2, 1});
    feed(rig, "\033[99d\033[99G");
    expect_eq(cursor(rig), Pos{kLastRow, kLastCol});
  }
  SECTION("relative moves clamp at the screen edge") {
    feed(rig, "\033[3;4H\033[A");
    expect_eq(cursor(rig), Pos{1, 3});
    feed(rig, "\033[99A");
    expect_eq(cursor(rig), Pos{0, 3});
    feed(rig, "\033[99B");
    expect_eq(cursor(rig), Pos{kLastRow, 3});
    feed(rig, "\033[2C");
    expect_eq(cursor(rig), Pos{kLastRow, 5});
    feed(rig, "\033[99C");
    expect_eq(cursor(rig), Pos{kLastRow, kLastCol});
    feed(rig, "\033[4D");
    expect_eq(cursor(rig), Pos{kLastRow, 5});
    feed(rig, "\033[99D");
    expect_eq(cursor(rig), Pos{kLastRow, 0});
    feed(rig, "\033[3;4H\033[0C");    // 0 means 1
    expect_eq(cursor(rig), Pos{2, 4});
  }
  SECTION("CNL, CPL, VPR, HPR") {
    feed(rig, "\033[3;4H\033[1E");
    expect_eq(cursor(rig), Pos{3, 0});
    feed(rig, "\033[3F");
    expect_eq(cursor(rig), Pos{0, 0});
    feed(rig, "\033[2e\033[3a");
    expect_eq(cursor(rig), Pos{2, 3});
  }
  SECTION("CUU and CUD stop at the region margins") {
    feed(rig, "\033[2;4r\033[3;1H\033[99A");
    expect_eq(cursor(rig), Pos{1, 0});
    feed(rig, "\033[99B");
    expect_eq(cursor(rig), Pos{3, 0});
    feed(rig, "\033[1;1H\033[99B");    // above the region: still stops at the bottom margin
    expect_eq(cursor(rig), Pos{3, 0});
    feed(rig, "\033[5;1H\033[99A");    // below the region: stops at the top margin
    expect_eq(cursor(rig), Pos{1, 0});
    feed(rig, "\033[1;1H\033[99A");    // above the region going up: the screen edge
    expect_eq(cursor(rig), Pos{0, 0});
    feed(rig, "\033[5;1H\033[99B");    // below the region going down: the screen edge
    expect_eq(cursor(rig), Pos{kLastRow, 0});
  }
  SECTION("origin mode") {
    feed(rig, "\033[2;4r\033[?6h");
    expect(rig.term.modes.origin);
    expect_eq(cursor(rig), Pos{1, 0});
    feed(rig, "\033[1;1H");
    expect_eq(cursor(rig), Pos{1, 0});
    feed(rig, "\033[9;3H");
    expect_eq(cursor(rig), Pos{3, 2});
    feed(rig, "\033[2d");
    expect_eq(cursor(rig), Pos{2, 2});
    feed(rig, "\033[6n");
    expect_eq(reply(rig), "\033[2;3R");
    feed(rig, "\033[?6l");
    expect_not(rig.term.modes.origin);
    expect_eq(cursor(rig), Pos{0, 0});
  }
}

TEST_CASE("tab stops", "[terminal][tabs]") {
  Rig rig;
  init_rig(rig, kRows, 20);
  SECTION("default stops every 8 columns") {
    feed(rig, "\t");
    expect_eq(cursor(rig), Pos{0, 8});
    feed(rig, "\t");
    expect_eq(cursor(rig), Pos{0, 16});
    feed(rig, "\t\t");
    expect_eq(cursor(rig), Pos{0, 19});
  }
  SECTION("HTS and TBC") {
    feed(rig, "\033[1;4H\033H\r\t");
    expect_eq(cursor(rig), Pos{0, 3});
    feed(rig, "\033[0g\r\t");    // clears the stop under the cursor (column 3)
    expect_eq(cursor(rig), Pos{0, 8});
    feed(rig, "\033[3g\r\t");
    expect_eq(cursor(rig), Pos{0, 19});
  }
  SECTION("CHT and CBT") {
    feed(rig, "\033[2I");
    expect_eq(cursor(rig), Pos{0, 16});
    feed(rig, "\033[Z");
    expect_eq(cursor(rig), Pos{0, 8});
    feed(rig, "\033[1;18H\033[2Z");
    expect_eq(cursor(rig), Pos{0, 8});
    feed(rig, "\033[9Z");
    expect_eq(cursor(rig), Pos{0, 0});
  }
  SECTION("a tab at the last column keeps the pending wrap") {
    feed(rig, "\033[1;20H");
    feed(rig, "x\t");
    expect(rig.term.pending_wrap);
  }
}

TEST_CASE("SGR", "[terminal][sgr]") {
  Rig rig;
  init_rig(rig);
  SECTION("attributes and their off codes") {
    feed(rig, "\033[1mA\033[2mB\033[3mC\033[4mD\033[5mE\033[7mF\033[8mG\033[9mH");
    expect_eq(style_at(rig, 0, 0).attrs, st::kAttrBold);
    expect_eq(style_at(rig, 0, 1).attrs, (st::kAttrBold | st::kAttrFaint));
    expect_eq(style_at(rig, 0, 2).attrs, (st::kAttrBold | st::kAttrFaint | st::kAttrItalic));
    expect((style_at(rig, 0, 7).attrs & st::kAttrStrikethrough) != 0);
    expect((style_at(rig, 0, 6).attrs & st::kAttrInvisible) != 0);
    expect((style_at(rig, 0, 5).attrs & st::kAttrInverse) != 0);
    expect((style_at(rig, 0, 4).attrs & st::kAttrBlink) != 0);
    expect((style_at(rig, 0, 3).attrs & st::kAttrUnderline) != 0);
    feed(rig, "\r\033[22;23;24;25;27;28;29mx");
    expect_eq(style_at(rig, 0, 0).attrs, 0);
    expect_eq(cell_at(rig, 0, 0).style, 0);
  }
  SECTION("reset forms") {
    feed(rig, "\033[1;31mA\033[0mB\033[1mC\033[mD\033[1m\033[0;4mE");
    expect_eq(style_at(rig, 0, 0).attrs, st::kAttrBold);
    expect_eq(cell_at(rig, 0, 1).style, 0);
    expect_eq(cell_at(rig, 0, 3).style, 0);
    expect_eq(style_at(rig, 0, 4).attrs, st::kAttrUnderline);
  }
  SECTION("16 colours") {
    feed(rig, "\033[31mA\033[44mB\033[91mC\033[107mD\033[39mE\033[49mF");
    expect(color_is(style_at(rig, 0, 0).fg, indexed(1)));
    expect(color_is(style_at(rig, 0, 1).bg, indexed(4)));
    expect(color_is(style_at(rig, 0, 2).fg, indexed(9)));
    expect(color_is(style_at(rig, 0, 3).bg, indexed(15)));
    expect(color_is(style_at(rig, 0, 4).fg, st::Color{}));
    expect(color_is(style_at(rig, 0, 4).bg, indexed(15)));
    expect(color_is(style_at(rig, 0, 5).bg, st::Color{}));
  }
  SECTION("256 colours and true colour with semicolons") {
    feed(rig, "\033[38;5;200mA\033[48;5;7mB\033[38;2;1;2;3mC\033[48;2;250;251;252mD");
    expect(color_is(style_at(rig, 0, 0).fg, indexed(200)));
    expect(color_is(style_at(rig, 0, 1).bg, indexed(7)));
    expect(color_is(style_at(rig, 0, 1).fg, indexed(200)));
    expect(color_is(style_at(rig, 0, 2).fg, rgb(1, 2, 3)));
    expect(color_is(style_at(rig, 0, 3).bg, rgb(250, 251, 252)));
  }
  SECTION("colon forms") {
    feed(rig, "\033[38:5:99mA\033[48:5:100mB\033[38:2:10:20:30mC\033[38:2::40:50:60mD\033[48:2:7:8:9mE");
    expect(color_is(style_at(rig, 0, 0).fg, indexed(99)));
    expect(color_is(style_at(rig, 0, 1).bg, indexed(100)));
    expect(color_is(style_at(rig, 0, 2).fg, rgb(10, 20, 30)));
    expect(color_is(style_at(rig, 0, 3).fg, rgb(40, 50, 60)));
    expect(color_is(style_at(rig, 0, 4).bg, rgb(7, 8, 9)));
  }
  SECTION("parameters after a colour still apply") {
    feed(rig, "\033[38;5;1;1;48;2;1;2;3;4mA");
    const st::Style style = style_at(rig, 0, 0);
    expect(color_is(style.fg, indexed(1)));
    expect(color_is(style.bg, rgb(1, 2, 3)));
    expect_eq(style.attrs, (st::kAttrBold | st::kAttrUnderline));
  }
  SECTION("underline subparameters") {
    feed(rig, "\033[4:3mA\033[4:0mB\033[4:2;1mC");
    expect_eq(style_at(rig, 0, 0).attrs, st::kAttrUnderline);
    expect_eq(style_at(rig, 0, 1).attrs, 0);
    expect_eq(style_at(rig, 0, 2).attrs, (st::kAttrUnderline | st::kAttrBold));
  }
  SECTION("underline colour is accepted and ignored") {
    feed(rig, "\033[58;5;3mA\033[58:2::1:2:3mB\033[59mC\033[4mD");
    expect_eq(cell_at(rig, 0, 0).style, 0);
    expect_eq(cell_at(rig, 0, 1).style, 0);
    expect_eq(cell_at(rig, 0, 2).style, 0);
    expect_eq(style_at(rig, 0, 3).attrs, st::kAttrUnderline);
  }
  SECTION("bad input is ignored") {
    feed(rig, "\033[999mA\033[38;5mB\033[38;2;1;2mC\033[38;9mD\033[38;5;999mE\033[53;1mF");
    expect_eq(cell_at(rig, 0, 0).style, 0);
    expect_eq(cell_at(rig, 0, 1).style, 0);
    expect_eq(cell_at(rig, 0, 2).style, 0);
    expect_eq(cell_at(rig, 0, 3).style, 0);
    expect_eq(cell_at(rig, 0, 4).style, 0);
    expect_eq(style_at(rig, 0, 5).attrs, st::kAttrBold);
  }
  SECTION("equal styles share one index") {
    feed(rig, "\033[1;31mA\033[0m \033[31;1mB");
    expect_eq(cell_at(rig, 0, 0).style, cell_at(rig, 0, 2).style);
    expect(cell_at(rig, 0, 0).style != 0);
  }
  SECTION("style table overflow is counted, not fatal") {
    constexpr std::uint32_t kMany = 70000;
    for(std::uint32_t idx = 0; idx < kMany; ++idx) {
      feed(rig,
           "\033[38;2;" + std::to_string(idx & 255U) + ";" + std::to_string((idx >> 8U) & 255U) + ";" +
               std::to_string(idx >> 16U) + "m");
    }
    expect(rig.term.styles.overflow_count > 0);
    feed(rig, "x");
    expect_eq(dump(rig), "x\n\n\n\n");
  }
}

TEST_CASE("save and restore cursor", "[terminal][cursor]") {
  Rig rig;
  init_rig(rig);
  SECTION("ESC 7 and ESC 8") {
    feed(rig, "\033[3;4H\033[1;31m\0337\033[H\033[0m\0338x");
    expect_eq(cursor(rig), Pos{2, 4});
    expect_eq(style_at(rig, 2, 3).attrs, st::kAttrBold);
    expect(color_is(style_at(rig, 2, 3).fg, indexed(1)));
  }
  SECTION("CSI s and CSI u") {
    feed(rig, "\033[2;3H\033[1m\033[s\033[H\033[0m\033[ux");
    expect_eq(cursor(rig), Pos{1, 3});
    expect_eq(style_at(rig, 1, 2).attrs, st::kAttrBold);
  }
  SECTION("restore without a save goes home with the default style") {
    feed(rig, "\033[3;4H\033[1m\0338x");
    expect_eq(cursor(rig), Pos{0, 1});
    expect_eq(cell_at(rig, 0, 0).style, 0);
  }
  SECTION("origin mode and the pending wrap are saved") {
    feed(rig, "\033[2;4r\033[?6h0123456789\0337\033[?6l\033[H\0338");
    expect(rig.term.modes.origin);
    expect_eq(cursor(rig), Pos{1, kLastCol});
    expect(rig.term.pending_wrap);
  }
  SECTION("the bottom-right corner round-trips") {
    feed(rig, "\033[5;10H\0337");
    feed(rig, "\0338");
    expect_eq(cursor(rig), Pos{kLastRow, kLastCol});
  }
}

TEST_CASE("insert mode and REP", "[terminal][print]") {
  Rig rig;
  init_rig(rig);
  feed(rig, "abcdef\033[1;3H\033[4hXY");
  expect_eq(dump(rig), "abXYcdef\n\n\n\n");
  feed(rig, "\033[4l\033[1;1HZ");
  expect_eq(dump(rig), "ZbXYcdef\n\n\n\n");
  feed(rig, "\033[2;1Hq\033[3b");
  expect_eq(dump(rig), "ZbXYcdef\nqqqq\n\n\n");
  feed(rig, "\033[3;1H\033[2b");    // REP repeats the last printed character wherever the cursor is
  expect_eq(dump(rig), "ZbXYcdef\nqqqq\nqq\n\n");
  feed(rig, "\xc3\xa9\033[2b");
  expect_eq(dump(rig), "ZbXYcdef\nqqqq\nqq\xc3\xa9\xc3\xa9\xc3\xa9\n\n");
}

TEST_CASE("DECALN and resets", "[terminal][reset]") {
  Rig rig;
  init_rig(rig);
  SECTION("DECALN fills with E and resets the margins") {
    feed(rig, "\033[2;4r\033#8");
    expect_eq(dump(rig), "EEEEEEEEEE\nEEEEEEEEEE\nEEEEEEEEEE\nEEEEEEEEEE\nEEEEEEEEEE");
    expect_eq(rig.term.scroll_top, 0);
    expect_eq(rig.term.scroll_bottom, kRows);
    expect_eq(cursor(rig), Pos{0, 0});
  }
  SECTION("RIS") {
    feed(rig, "1\r\n2\r\n3\r\n4\r\n5\r\n6\033[2;4r\033[?7l\033[?25l\033[1;31m\033[?1049h\033[?2004h\033]0;t\007");
    feed(rig, "\033[3g\033[5n");
    feed(rig, "\033c");
    expect_eq(dump(rig), "\n\n\n\n");
    expect_eq(cursor(rig), Pos{0, 0});
    expect_eq(rig.term.scrollback.count, 0);
    expect_eq(rig.term.scroll_bottom, kRows);
    expect(rig.term.modes.autowrap);
    expect(rig.term.modes.cursor_visible);
    expect_not(rig.term.modes.bracketed_paste);
    expect_not(rig.term.alt_active);
    expect_eq(rig.term.style, 0);
    feed(rig, "\t");
    expect_eq(cursor(rig), Pos{0, 8});
    expect_eq(reply(rig), "\033[0n");    // a reply already queued survives
  }
  SECTION("DECSTR keeps the screen and the cursor") {
    feed(rig, "abc\033[2;4r\033[?7l\033[1m\033[!p");
    expect_eq(dump(rig), "abc\n\n\n\n");
    expect_eq(cursor(rig), Pos{0, 0});    // DECSTBM homed it; DECSTR does not move it
    expect_eq(rig.term.scroll_bottom, kRows);
    expect(rig.term.modes.autowrap);
    expect_eq(rig.term.style, 0);
  }
}

TEST_CASE("modes stored as flags", "[terminal][modes]") {
  Rig rig;
  init_rig(rig);
  expect_not(rig.term.modes.app_cursor_keys);
  feed(rig, "\033[?1h\033[?2004h\033[?25l");
  expect(rig.term.modes.app_cursor_keys);
  expect(rig.term.modes.bracketed_paste);
  expect_not(rig.term.modes.cursor_visible);
  feed(rig, "\033[?1;2004;25l\033[?25h");
  expect_not(rig.term.modes.app_cursor_keys);
  expect_not(rig.term.modes.bracketed_paste);
  expect(rig.term.modes.cursor_visible);
  feed(rig, "\033[?9999h\033[99h\033[>1h");    // unknown modes are ignored
  expect_eq(dump(rig), "\n\n\n\n");
}

TEST_CASE("alternate screen", "[terminal][alt]") {
  Rig rig;
  init_rig(rig);
  feed(rig, "main\033[2;3Hxy");
  expect_eq(dump(rig), "main\n  xy\n\n\n");
  expect_eq(cursor(rig), Pos{1, 4});

  SECTION("1049 saves the cursor, clears the alt screen and restores everything") {
    feed(rig, "\033[?1049h");
    expect(rig.term.alt_active);
    expect_eq(dump(rig), "\n\n\n\n");
    expect_eq(cursor(rig), Pos{1, 4});
    feed(rig, "\033[4;2Halt");
    expect_eq(dump(rig), "\n\n\n alt\n");
    expect_eq(st::terminal_grid(std::as_const(rig.term)).rows, kRows);
    feed(rig, "\033[?1049l");
    expect_not(rig.term.alt_active);
    expect_eq(dump(rig), "main\n  xy\n\n\n");
    expect_eq(cursor(rig), Pos{1, 4});

    feed(rig, "\033[?1049h");    // alt is cleared again on the next entry
    expect_eq(dump(rig), "\n\n\n\n");
  }
  SECTION("the alt screen has no scrollback") {
    feed(rig, "\033[?1049h\r\n\r\n\r\n\r\n\r\n\r\n\r\n");
    expect_eq(rig.term.scrollback.count, 0);
    feed(rig, "\033[?1049l");
    feed(rig, "\r\n\r\n\r\n\r\n\r\n");
    expect(rig.term.scrollback.count > 0);
  }
  SECTION("47 keeps the alt content") {
    feed(rig, "\033[?47h");
    expect_eq(dump(rig), "\n\n\n\n");
    feed(rig, "\033[1;1HA\033[?47l");
    expect_eq(dump(rig), "main\n  xy\n\n\n");
    feed(rig, "\033[?47h");
    expect_eq(dump(rig), "A\n\n\n\n");
  }
  SECTION("1047 clears the alt screen") {
    feed(rig, "\033[?1047h\033[1;1HA\033[?1047l\033[?1047h");
    expect_eq(dump(rig), "\n\n\n\n");
  }
  SECTION("1048 saves and restores the cursor") {
    feed(rig, "\033[?1048h\033[H\033[?1048l");
    expect_eq(cursor(rig), Pos{1, 4});
  }
  SECTION("entering twice and leaving twice are harmless") {
    feed(rig, "\033[?1049h\033[?1049h\033[?1049l\033[?1049l");
    expect_eq(dump(rig), "main\n  xy\n\n\n");
    expect_eq(cursor(rig), Pos{1, 4});
  }
  SECTION("both screens are marked dirty on a switch") {
    st::grid_clear_dirty(rig.term.main_grid);
    st::grid_clear_dirty(rig.term.alt_grid);
    feed(rig, "\033[?1049h");
    expect(rig.term.alt_grid.all_dirty);
    feed(rig, "\033[?1049l");
    expect(rig.term.main_grid.all_dirty);
  }
}

TEST_CASE("replies", "[terminal][reply]") {
  Rig rig;
  init_rig(rig);
  SECTION("DA1") {
    feed(rig, "\033[c");
    expect_eq(reply(rig), "\033[?62;c");
    feed(rig, "\033[0c");
    expect_eq(reply(rig), "\033[?62;c");
    feed(rig, "\033[1c");    // not a DA1 request
    expect(reply(rig).empty());
    feed(rig, "\033[>c");    // DA2 is not supported
    expect(reply(rig).empty());
  }
  SECTION("DSR 5 and 6") {
    feed(rig, "\033[5n");
    expect_eq(reply(rig), "\033[0n");
    feed(rig, "\033[3;7H\033[6n");
    expect_eq(reply(rig), "\033[3;7R");
    feed(rig, "\033[?6n");
    expect_eq(reply(rig), "\033[?3;7R");
    feed(rig, "\033[1n");    // unknown status request
    expect(reply(rig).empty());
  }
  SECTION("replies queue up and take empties the buffer") {
    feed(rig, "\033[5n\033[c\033[5n");
    expect_eq(rig.term.reply_len, 4 + 7 + 4);
    expect_eq(reply(rig), "\033[0n\033[?62;c\033[0n");
    expect(reply(rig).empty());
  }
  SECTION("a full buffer drops whole replies") {
    for(int idx = 0; idx < 100; ++idx) {
      feed(rig, "\033[c");
    }
    expect(rig.term.reply_len <= st::kReplyMax);
    expect(rig.term.replies_dropped > 0);
    const std::string out = reply(rig);
    expect_eq(out.size() % 7, 0);
    feed(rig, "\033[c");
    expect_eq(reply(rig), "\033[?62;c");
  }
}

TEST_CASE("OSC title", "[terminal][osc]") {
  Rig rig;
  init_rig(rig);
  feed(rig, "\033]0;hello\007");
  expect_eq(st::terminal_title(rig.term), "hello");
  feed(rig, "\033]2;abc\033\\");
  expect_eq(st::terminal_title(rig.term), "abc");
  feed(rig, "\033]1;icon\007\033]52;c;AAAA\007\033]8;;http://x\007\033]0\007");
  expect_eq(st::terminal_title(rig.term), "abc");
  feed(rig, "\033]0;\007");
  expect(st::terminal_title(rig.term).empty());
  expect_eq(dump(rig), "\n\n\n\n");

  SECTION("a long title is cut at a character boundary") {
    feed(rig, "\033]0;" + std::string(300, 'a') + "\007");
    expect_eq(st::terminal_title(rig.term).size(), st::kTitleMax);
    std::string text = "a";
    for(int idx = 0; idx < 200; ++idx) {
      text += "\xc3\xa9";
    }
    feed(rig, "\033]2;" + text + "\007");
    expect_eq(st::terminal_title(rig.term).size(), st::kTitleMax - 1);
    expect_eq(st::terminal_title(rig.term), text.substr(0, st::kTitleMax - 1));
  }
}

TEST_CASE("ignored sequences leave the screen alone", "[terminal][ignore]") {
  Rig rig;
  init_rig(rig);
  feed(rig, "ab");
  feed(rig, "\033(0\033)B\033=\033>\033[?1000h\033[5 q\033P1$rabc\033\\\033_apc\033\\\033[>4;1m\033[?u\033[2t\033[1;2;3T");
  expect_eq(dump(rig), "ab\n\n\n\n");
  expect_eq(cursor(rig), Pos{0, 2});
}

TEST_CASE("the same stream in any chunking gives the same screen", "[terminal][split]") {
  const std::string stream =
      "\033[2J\033[H\033[1;31mred\033[0m plain \xc3\xa9\xe6\x97\xa5\033[38;2;1;2;3mtc\033[m\r\n"
      "0123456789012345678901234567890123456789\r\n"
      "\033[2;4r\033[4;1H\n\n\n\033[1;1H\033[L\033[M\033[2S\033[T\033[?6h\033[1;1Hz\033[?6l\033[r"
      "\033[?1049h\033[3;3Hin alt\033[5n\033[6n\033[c\033[?1049l"
      "\t\t\033[3g\033[Z\033H\033[2@\033[2P\033[3X\033[4b\033[?7lXXXXXXXXXXXX\033[?7h"
      "\0337\033[H\0338\033]0;title\007\033#8\033[1K\033[2K\033[0J\033[1J\r\n\r\n\r\n\r\n\r\n\r\n\033M\033E\033D";
  Rig whole;
  Rig split;
  init_rig(whole, kRows, kCols, 0);
  init_rig(split, kRows, kCols, 1);
  feed(whole, stream);
  for(const char chr : stream) {
    feed(split, std::string_view(&chr, 1));
  }
  expect(same_state(whole, split));
  const std::string expected_reply = reply(whole);
  expect_eq(expected_reply, reply(split));
  expect_not(expected_reply.empty());
  expect_eq(st::terminal_title(whole.term), st::terminal_title(split.term));
  expect(whole.term.scrollback.count > 0);

  // Other chunk sizes, with the pending wrap and UTF-8 straddling the boundaries.
  for(const std::size_t chunk : {2U, 3U, 7U, 64U}) {
    Rig other;
    init_rig(other, kRows, kCols, 1);
    for(std::size_t pos = 0; pos < stream.size(); pos += chunk) {
      feed(other, std::string_view(stream).substr(pos, chunk));
    }
    expect_eq(reply(other), expected_reply);
    expect(same_state(whole, other));
  }
}

TEST_CASE("random input never breaks the invariants", "[terminal][robust]") {
  constexpr std::string_view kAlphabet =
      "\033\033\033[[]?;:0123456789ABCDEFGHJKLMPSTXZabcdefghlmnprsu@`!#() \t\r\n\b\x7f\x18\x1a\xc3\xa9\xe2";
  constexpr std::size_t kBytes = 200000;
  constexpr std::uint32_t kLcgMul = 1664525;
  constexpr std::uint32_t kLcgAdd = 1013904223;
  constexpr std::uint32_t kLcgShift = 16;
  const std::array<std::pair<std::uint32_t, std::uint32_t>, 4> sizes{{{1, 1}, {2, 3}, {3, 1}, {kRows, kCols}}};
  for(const auto& [rows, cols] : sizes) {
    Rig rig;
    init_rig(rig, rows, cols);
    std::uint32_t seed = (rows * 31) + cols;
    std::string chunk;
    for(std::size_t idx = 0; idx < kBytes; ++idx) {
      seed = (seed * kLcgMul) + kLcgAdd;
      chunk.push_back(kAlphabet.at((seed >> kLcgShift) % kAlphabet.size()));
      if(chunk.size() == 64) {
        feed(rig, chunk);
        chunk.clear();
        expect(rig.term.cursor_row < rows);
        expect(rig.term.cursor_col < cols);
        expect(rig.term.scroll_top < rig.term.scroll_bottom);
        expect(rig.term.scroll_bottom <= rows);
        expect(rig.term.reply_len <= st::kReplyMax);
        expect(rig.term.title_len <= st::kTitleMax);
        (void)st::terminal_take_reply(rig.term);
      }
    }
  }
}

TEST_CASE("charsets: DEC special graphics maps to box drawing", "[terminal][charset]") {
  Rig rig;
  init_rig(rig, 3, 20);
  feed(rig, "\033(0lqwqk\r\nx x\r\nmqvqj\033(B lqk");
  expect_eq(dump(rig),
            "\xe2\x94\x8c\xe2\x94\x80\xe2\x94\xac\xe2\x94\x80\xe2\x94\x90\n"
            "\xe2\x94\x82 \xe2\x94\x82\n"
            "\xe2\x94\x94\xe2\x94\x80\xe2\x94\xb4\xe2\x94\x80\xe2\x94\x98 lqk");
  // Characters outside 0x5F-0x7E stay as they are while graphics is active.
  feed(rig, "\033[H\033(0A1\x7f~`_a");
  expect_eq(cell_at(rig, 0, 0).codepoint, U'A');
  expect_eq(cell_at(rig, 0, 1).codepoint, U'1');
  expect_eq(cell_at(rig, 0, 2).codepoint, U'·');
  expect_eq(cell_at(rig, 0, 3).codepoint, U'◆');
  expect_eq(cell_at(rig, 0, 4).codepoint, U' ');
  expect_eq(cell_at(rig, 0, 5).codepoint, U'▒');
}

TEST_CASE("charsets: SO and SI shift between G1 and G0", "[terminal][charset]") {
  Rig rig;
  init_rig(rig, 3, 20);
  feed(rig,
       "a\x0e"
       "q"
       "\x0f"
       "q\033)0\x0e"
       "x\x0f"
       "x");    // G1 is not graphics yet for the first q
  expect_eq(cell_at(rig, 0, 0).codepoint, U'a');
  expect_eq(cell_at(rig, 0, 1).codepoint, U'q');    // SO with G1 = ASCII
  expect_eq(cell_at(rig, 0, 2).codepoint, U'q');
  expect_eq(cell_at(rig, 0, 3).codepoint, U'│');
  expect_eq(cell_at(rig, 0, 4).codepoint, U'x');

  // G0 graphics, G1 ASCII: SO selects ASCII, SI goes back.
  feed(rig, "\033[2;1H\033(0\033)Bq\x0eq\x0fq");
  expect_eq(cell_at(rig, 1, 0).codepoint, U'─');
  expect_eq(cell_at(rig, 1, 1).codepoint, U'q');
  expect_eq(cell_at(rig, 1, 2).codepoint, U'─');
}

TEST_CASE("charsets: designating G2 and G3 does not change GL; unknown finals are ignored", "[terminal][charset]") {
  Rig rig;
  init_rig(rig, 3, 20);
  feed(rig, "\033*0\033+0q\033(Zq\033(Bq");
  expect_eq(cell_at(rig, 0, 0).codepoint, U'q');
  expect_eq(cell_at(rig, 0, 1).codepoint, U'q');
  expect_eq(cell_at(rig, 0, 2).codepoint, U'q');
  expect(rig.term.charset.designated.at(2) == st::Charset::DecGraphics);
  expect(rig.term.charset.designated.at(3) == st::Charset::DecGraphics);
  expect(rig.term.charset.designated.at(0) == st::Charset::Ascii);
}

TEST_CASE("charsets: alternate character ROM sets 1 and 2 act as ASCII and graphics", "[terminal][charset]") {
  Rig rig;
  init_rig(rig, 3, 20);
  feed(rig, "\033(2q\033(1q");
  expect_eq(cell_at(rig, 0, 0).codepoint, U'\u2500');
  expect_eq(cell_at(rig, 0, 1).codepoint, U'q');
}

TEST_CASE("charsets: UK maps # to the pound sign", "[terminal][charset]") {
  Rig rig;
  init_rig(rig, 3, 20);
  feed(rig, "\033(A#a\033(B#");
  expect_eq(cell_at(rig, 0, 0).codepoint, U'£');
  expect_eq(cell_at(rig, 0, 1).codepoint, U'a');
  expect_eq(cell_at(rig, 0, 2).codepoint, U'#');
}

TEST_CASE("charsets: DECSC and DECRC save and restore designations and the shift", "[terminal][charset]") {
  Rig rig;
  init_rig(rig, 3, 20);
  feed(rig, "\033(0\033)B\0337");    // saved: G0 graphics, GL = G0
  feed(rig, "\033(B\033)0\x0e");     // now G0 ASCII, G1 graphics, GL = G1
  feed(rig, "\033[1;1Hq");
  expect_eq(cell_at(rig, 0, 0).codepoint, U'─');
  feed(rig, "\0338q");
  expect(rig.term.charset.gl == 0);
  expect(rig.term.charset.designated.at(0) == st::Charset::DecGraphics);
  expect(rig.term.charset.designated.at(1) == st::Charset::Ascii);
  expect_eq(cell_at(rig, 0, 0).codepoint, U'─');

  // Save with the shift active, restore after SI.
  feed(rig, "\033[2;1H\033)0\x0e\0337\x0f\033(B\0338q");
  expect(rig.term.charset.gl == 1);
  expect_eq(cell_at(rig, 1, 0).codepoint, U'─');

  // DECRC with nothing saved gives ASCII.
  Rig fresh;
  init_rig(fresh, 3, 20, 1);
  feed(fresh, "\033(0\x0e\0338q");
  expect_eq(cell_at(fresh, 0, 0).codepoint, U'q');
}

TEST_CASE("charsets: soft and hard reset restore ASCII", "[terminal][charset]") {
  Rig rig;
  init_rig(rig, 3, 20);
  feed(rig, "\033(0\033)0\x0e\033[!pq");
  expect_eq(cell_at(rig, 0, 0).codepoint, U'q');
  feed(rig, "\033(0\033)0\x0e\033cq");
  expect_eq(cell_at(rig, 0, 0).codepoint, U'q');
}

TEST_CASE("charsets: REP repeats the translated character", "[terminal][charset]") {
  Rig rig;
  init_rig(rig, 3, 20);
  feed(rig, "\033(0q\033[3b");
  expect_eq(dump(rig), "\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\n\n");
}

TEST_CASE("charsets: non-ASCII input is not translated and graphics wraps like text", "[terminal][charset]") {
  Rig rig;
  init_rig(rig, 3, 4);
  feed(rig, "\033(0q\xc3\xa9qqqq");
  expect_eq(cell_at(rig, 0, 1).codepoint, U'é');
  expect_eq(cell_at(rig, 1, 0).codepoint, U'─');
  expect_eq(cursor(rig), Pos{1, 2});
}

TEST_CASE("terminal_resize re-creates both screens and resets the cursor and region", "[terminal][resize]") {
  Rig rig;
  init_rig(rig, 5, 10);
  feed(rig, "\033[1;31mhello\033[2;4r\033[3;3H");
  const std::uint16_t style_before = rig.term.style;
  rig.term.main_grid.all_dirty = false;

  expect(st::terminal_resize(rig.term, rig.arena, 8, 20).has_value());
  expect_eq(rig.term.rows, 8);
  expect_eq(rig.term.cols, 20);
  expect_eq(rig.term.main_grid.rows, 8);
  expect_eq(rig.term.alt_grid.cols, 20);
  expect_eq(rig.term.scrollback.cols, 20);
  expect_eq(rig.term.scrollback.capacity, kScrollbackLines);
  expect_eq(rig.term.tab_stops.size(), 20);
  expect_eq(cursor(rig), Pos{0, 0});
  expect_eq(rig.term.scroll_top, 0);
  expect_eq(rig.term.scroll_bottom, 8);
  expect(rig.term.main_grid.all_dirty);
  expect_eq(dump(rig), std::string(7, '\n'));    // blank rows
  expect_eq(rig.term.tab_stops.subspan(8).front(), 1);
  expect_eq(rig.term.tab_stops.subspan(9).front(), 0);
  expect_eq(rig.term.style, style_before);    // the pen survives and its style index is still valid

  feed(rig, "ab\033[8;20Hz\033[1;1H\033[2K");    // last cell of the new size is usable
  expect_eq(cell_at(rig, 7, 19).codepoint, U'z');
  expect_eq(style_at(rig, 7, 19).fg.r, 1);
}

TEST_CASE("terminal_resize shrinks, keeps modes and the active screen", "[terminal][resize]") {
  Rig rig;
  init_rig(rig, 6, 12);
  feed(rig, "\033[?1h\033[?1049h\0337\033[6;12H");
  expect(rig.term.alt_active);
  expect(st::terminal_resize(rig.term, rig.arena, 3, 4).has_value());
  expect(rig.term.alt_active);
  expect(rig.term.modes.app_cursor_keys);
  expect_eq(rig.term.alt_grid.rows, 3);
  expect_eq(st::terminal_grid(rig.term).cols, 4);
  expect(rig.term.saved.at(1).row <= 2);
  expect(rig.term.saved.at(1).col <= 3);
  feed(rig, "\033[999;999Hx\033[999B");    // stays inside the new grid
  expect_eq(cursor(rig), Pos{2, 3});
}

TEST_CASE("terminal_resize rejects bad sizes and keeps the old size when memory runs out", "[terminal][resize]") {
  Rig rig;
  st::arena_init(rig.arena, block(0).first(std::size_t{2} << 20U));    // style table plus a small screen
  expect(st::terminal_init(rig.term, rig.arena, 5, 10, 0).has_value());
  expect_eq(st::terminal_resize(rig.term, rig.arena, 0, 10).error(), std::errc::invalid_argument);
  expect_eq(st::terminal_resize(rig.term, rig.arena, 5, 0).error(), std::errc::invalid_argument);
  const std::size_t used = rig.arena.used;

  expect_eq(st::terminal_resize(rig.term, rig.arena, 1000, 1000).error(), std::errc::not_enough_memory);
  expect_eq(rig.term.rows, 5);
  expect_eq(rig.term.cols, 10);
  expect_eq(rig.arena.used, used);
  feed(rig, "ok");
  expect_eq(dump(rig), "ok\n\n\n\n");
}

namespace {

// A terminal of 5x10 whose arena has room for the style table plus `extra` bytes.
void init_tight_rig(Rig& rig, std::size_t extra, std::uint32_t scrollback_lines) {
  st::arena_init(rig.arena, block(0));
  expect(st::terminal_init(rig.term, rig.arena, 5, 10, scrollback_lines).has_value());
  const std::size_t room = rig.term.screen_mark + extra;
  st::arena_init(rig.arena, block(0).first(room));
  expect(st::terminal_init(rig.term, rig.arena, 5, 10, scrollback_lines).has_value());
}

void expect_old_size_works(Rig& rig, std::size_t used_before) {
  expect_eq(rig.term.rows, 5);
  expect_eq(rig.term.cols, 10);
  expect_eq(rig.term.main_grid.cols, 10);
  expect_eq(rig.term.alt_grid.rows, 5);
  expect_eq(rig.arena.used, used_before);    // nothing of the failed attempt is left behind
  feed(rig, "ok");
  expect_eq(cell_at(rig, 0, 1).codepoint, U'k');
  expect(st::terminal_resize(rig.term, rig.arena, 6, 12).has_value());    // and it can still resize
  expect_eq(rig.term.cols, 12);
}

}    // namespace

TEST_CASE("terminal_resize failing after the main grid fits restores the old size", "[terminal][resize]") {
  Rig rig;
  init_tight_rig(rig, 120'000, 0);    // a 100x100 grid is 80 KB: the main grid fits, the alternate one does not
  const std::size_t used = rig.arena.used;
  expect_eq(st::terminal_resize(rig.term, rig.arena, 100, 100).error(), std::errc::not_enough_memory);
  expect_old_size_works(rig, used);
}

TEST_CASE("terminal_resize failing at the scrollback restores the old size", "[terminal][resize]") {
  Rig rig;
  init_tight_rig(rig, 150'000, 1000);    // old scrollback 80 KB fits; at 50 columns it is 400 KB
  const std::size_t used = rig.arena.used;
  expect_eq(st::terminal_resize(rig.term, rig.arena, 5, 50).error(), std::errc::not_enough_memory);
  expect_old_size_works(rig, used);
}

TEST_CASE("grid_dump_text", "[terminal][dump]") {
  Rig rig;
  init_rig(rig, 3, 6);
  feed(rig, "a  b  \r\n\033[2C\xc3\xa9\xf0\x9f\x98\x80");
  expect_eq(dump(rig), "a  b\n  \xc3\xa9\xf0\x9f\x98\x80\n");

  std::array<char, 8> small{};
  const std::size_t len = st::grid_dump_text(st::terminal_grid(rig.term), small);
  expect_eq(std::string_view(small.data(), len), "a  b\n  ");    // the 2-byte "\xc3\xa9" does not fit whole
  expect_eq(st::grid_dump_text(st::terminal_grid(rig.term), std::span<char>{}), 0);
}

// NOLINTEND(readability-magic-numbers,cppcoreguidelines-avoid-magic-numbers)
