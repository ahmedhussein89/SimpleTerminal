#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <system_error>

#include <catch2/catch_test_macros.hpp>

#include "core/arena.hpp"
#include "core/cell.hpp"
#include "core/span_at.hpp"
#include "core/style.hpp"

namespace {

constexpr std::size_t kAlign = 64;
constexpr std::size_t kBlockSize = std::size_t{64} * 1024;
constexpr std::uint32_t kCapacity = 8;
constexpr std::uint8_t kRed = 200;
constexpr std::uint32_t kByteRange = 256;

std::span<std::byte> block() {
  alignas(kAlign) static std::array<std::byte, kBlockSize> storage;
  return storage;
}

st::Arena make_arena() {
  st::Arena arena;
  st::arena_init(arena, block());
  return arena;
}

st::Color make_color(st::ColorKind kind, std::uint8_t red, std::uint8_t green, std::uint8_t blue) {
  return st::Color{.kind = kind, .r = red, .g = green, .b = blue};
}

st::Style rgb_style(std::uint8_t red) {
  st::Style style{};
  style.fg = make_color(st::ColorKind::Rgb, red, 0, 0);
  return style;
}

// Fills the table with rgb_style(i) at index i; false if any got another index.
bool fill_table(st::StyleTable& table) {
  for(std::uint32_t i = 1; i < table.styles.size(); ++i) {
    const st::StyleRef ref = st::style_intern(table, rgb_style(static_cast<std::uint8_t>(i)));
    if(ref.overflow || ref.index != i) {
      return false;
    }
  }
  return true;
}

}    // namespace

TEST_CASE("Cell is a trivial 8 byte struct", "[style]") {
  STATIC_REQUIRE(sizeof(st::Cell) == 8);
  STATIC_REQUIRE(alignof(st::Cell) == 4);
  STATIC_REQUIRE(sizeof(st::Style) == 10);
  const st::Cell blank = st::blank_cell(3);
  REQUIRE(blank.codepoint == 0);
  REQUIRE(blank.style == 3);
  REQUIRE(blank.flags == 0);
}

TEST_CASE("style table starts with the default style at index 0", "[style]") {
  st::Arena arena = make_arena();
  st::StyleTable table;
  REQUIRE(st::style_table_init(table, arena, kCapacity));
  REQUIRE(table.count == 1);
  const st::StyleRef ref = st::style_intern(table, st::Style{});
  REQUIRE(ref.index == 0);
  REQUIRE_FALSE(ref.overflow);
  REQUIRE(table.count == 1);
  REQUIRE(st::style_equal(st::style_get(table, 0), st::Style{}));
}

TEST_CASE("style_intern deduplicates equal styles", "[style]") {
  st::Arena arena = make_arena();
  st::StyleTable table;
  REQUIRE(st::style_table_init(table, arena, kCapacity));

  const st::StyleRef first = st::style_intern(table, rgb_style(kRed));
  const st::StyleRef second = st::style_intern(table, rgb_style(kRed));
  REQUIRE(first.index != 0);
  REQUIRE(first.index == second.index);
  REQUIRE(table.count == 2);
  REQUIRE(st::style_get(table, first.index).fg.r == kRed);

  st::Style bold = rgb_style(kRed);
  bold.attrs = st::kAttrBold;
  const st::StyleRef third = st::style_intern(table, bold);
  REQUIRE(third.index != first.index);
  REQUIRE(table.count == 3);

  // Same bits in a different kind of color are a different style.
  st::Style indexed{};
  indexed.fg = make_color(st::ColorKind::Indexed, kRed, 0, 0);
  REQUIRE(st::style_intern(table, indexed).index != first.index);
}

TEST_CASE("style_intern falls back to the default style when full", "[style]") {
  st::Arena arena = make_arena();
  st::StyleTable table;
  REQUIRE(st::style_table_init(table, arena, kCapacity));
  REQUIRE(fill_table(table));
  REQUIRE(table.count == kCapacity);
  REQUIRE(table.overflow_count == 0);

  const st::StyleRef over = st::style_intern(table, rgb_style(kRed));
  REQUIRE(over.overflow);
  REQUIRE(over.index == 0);
  REQUIRE(table.count == kCapacity);
  REQUIRE(table.overflow_count == 1);
}

TEST_CASE("a full style table still resolves known styles", "[style]") {
  st::Arena arena = make_arena();
  st::StyleTable table;
  REQUIRE(st::style_table_init(table, arena, kCapacity));
  REQUIRE(fill_table(table));

  const st::StyleRef known = st::style_intern(table, rgb_style(2));
  REQUIRE_FALSE(known.overflow);
  REQUIRE(known.index == 2);
  REQUIRE(table.overflow_count == 0);

  // An index that is not in use gives the default style.
  REQUIRE(st::style_equal(st::style_get(table, 1000), st::Style{}));
}

TEST_CASE("style table fills to a large capacity with unique indices", "[style]") {
  constexpr std::uint32_t kMany = 1000;
  st::Arena arena = make_arena();
  st::StyleTable table;
  REQUIRE(st::style_table_init(table, arena, kMany));
  for(std::uint32_t i = 1; i < kMany; ++i) {
    st::Style style{};
    style.bg = make_color(
        st::ColorKind::Rgb, static_cast<std::uint8_t>(i % kByteRange), static_cast<std::uint8_t>(i / kByteRange), 1);
    const st::StyleRef ref = st::style_intern(table, style);
    REQUIRE(ref.index == i);
    REQUIRE(st::style_intern(table, style).index == i);
  }
  REQUIRE(table.count == kMany);
}

TEST_CASE("style_table_init rejects bad capacity and arena exhaustion", "[style]") {
  st::Arena arena = make_arena();
  st::StyleTable table;

  auto zero = st::style_table_init(table, arena, 0);
  REQUIRE_FALSE(zero);
  REQUIRE(zero.error() == std::errc::invalid_argument);

  auto huge = st::style_table_init(table, arena, st::kMaxStyles + 1);
  REQUIRE_FALSE(huge);
  REQUIRE(huge.error() == std::errc::invalid_argument);

  // Full-size table needs more than kBlockSize.
  auto too_big = st::style_table_init(table, arena, st::kMaxStyles);
  REQUIRE_FALSE(too_big);
  REQUIRE(too_big.error() == std::errc::not_enough_memory);
  REQUIRE(arena.used == 0);
}
