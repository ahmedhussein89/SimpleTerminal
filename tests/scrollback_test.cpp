#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <system_error>

#include <catch2/catch_test_macros.hpp>

#include "core/arena.hpp"
#include "core/cell.hpp"
#include "core/scrollback.hpp"
#include "core/span_at.hpp"

namespace {

constexpr std::size_t kAlign = 64;
constexpr std::size_t kBlockSize = std::size_t{16} * 1024;
constexpr std::uint32_t kCols = 4;
constexpr std::uint32_t kCapacity = 3;

std::span<std::byte> block() {
  alignas(kAlign) static std::array<std::byte, kBlockSize> storage;
  return storage;
}

st::Arena make_arena() {
  st::Arena arena;
  st::arena_init(arena, block());
  return arena;
}

// A row whose cells all carry `tag` as codepoint.
std::array<st::Cell, kCols> make_row(char32_t tag) {
  std::array<st::Cell, kCols> row{};
  for(st::Cell& cell : row) {
    cell = st::Cell{.codepoint = tag, .style = 0, .flags = 0};
  }
  return row;
}

// True if rows 0..count-1 are tag, tag-1, ... (newest first), full width.
bool newest_first(const st::Scrollback& ring, char32_t tag) {
  for(std::uint32_t age = 0; age < ring.count; ++age) {
    const std::span<const st::Cell> row = st::scrollback_row(ring, age);
    if(row.size() != kCols) {
      return false;
    }
    for(const st::Cell& cell : row) {
      if(cell.codepoint != tag - age) {
        return false;
      }
    }
  }
  return true;
}

}    // namespace

TEST_CASE("scrollback starts empty", "[scrollback]") {
  st::Arena arena = make_arena();
  st::Scrollback ring;
  REQUIRE(st::scrollback_init(ring, arena, kCapacity, kCols));
  REQUIRE(ring.count == 0);
  REQUIRE(st::scrollback_row(ring, 0).empty());
}

TEST_CASE("scrollback returns rows newest first", "[scrollback]") {
  st::Arena arena = make_arena();
  st::Scrollback ring;
  REQUIRE(st::scrollback_init(ring, arena, kCapacity, kCols));

  st::scrollback_push(ring, make_row(U'a'));
  st::scrollback_push(ring, make_row(U'b'));
  REQUIRE(ring.count == 2);
  REQUIRE(st::scrollback_row(ring, 0).size() == kCols);
  REQUIRE(st::span_at(st::scrollback_row(ring, 0), 0).codepoint == U'b');
  REQUIRE(st::span_at(st::scrollback_row(ring, 1), kCols - 1).codepoint == U'a');
  REQUIRE(st::scrollback_row(ring, 2).empty());
}

TEST_CASE("scrollback evicts the oldest row and wraps around", "[scrollback]") {
  st::Arena arena = make_arena();
  st::Scrollback ring;
  REQUIRE(st::scrollback_init(ring, arena, kCapacity, kCols));

  // Push several times the capacity so start wraps more than once.
  constexpr char32_t kRows = 10;
  for(char32_t tag = 1; tag <= kRows; ++tag) {
    st::scrollback_push(ring, make_row(tag));
    const std::uint32_t expect_count = tag < kCapacity ? static_cast<std::uint32_t>(tag) : kCapacity;
    REQUIRE(ring.count == expect_count);
    // After every push, rows 0..count-1 are the last `count` pushed, newest first.
    REQUIRE(newest_first(ring, tag));
    REQUIRE(st::scrollback_row(ring, ring.count).empty());
  }
}

TEST_CASE("scrollback pads short rows and cuts long rows", "[scrollback]") {
  st::Arena arena = make_arena();
  st::Scrollback ring;
  REQUIRE(st::scrollback_init(ring, arena, kCapacity, kCols));

  // Fill the slot with junk first so padding is really written.
  for(std::uint32_t i = 0; i < kCapacity; ++i) {
    st::scrollback_push(ring, make_row(U'x'));
  }
  const std::array<st::Cell, 2> shorter{
      st::Cell{.codepoint = U'p', .style = 1, .flags = 0}, st::Cell{.codepoint = U'q', .style = 1, .flags = 0}};
  st::scrollback_push(ring, shorter);
  const std::span<const st::Cell> row = st::scrollback_row(ring, 0);
  REQUIRE(st::span_at(row, 0).codepoint == U'p');
  REQUIRE(st::span_at(row, 1).codepoint == U'q');
  REQUIRE(st::span_at(row, 2).codepoint == 0);
  REQUIRE(st::span_at(row, 3).codepoint == 0);

  const std::array<st::Cell, kCols + 2> longer{};
  st::scrollback_push(ring, longer);
  REQUIRE(st::scrollback_row(ring, 0).size() == kCols);
}

TEST_CASE("scrollback_clear forgets all rows", "[scrollback]") {
  st::Arena arena = make_arena();
  st::Scrollback ring;
  REQUIRE(st::scrollback_init(ring, arena, kCapacity, kCols));
  st::scrollback_push(ring, make_row(U'a'));
  st::scrollback_clear(ring);
  REQUIRE(ring.count == 0);
  REQUIRE(st::scrollback_row(ring, 0).empty());
  st::scrollback_push(ring, make_row(U'b'));
  REQUIRE(st::span_at(st::scrollback_row(ring, 0), 0).codepoint == U'b');
}

TEST_CASE("scrollback with capacity 0 ignores pushes", "[scrollback]") {
  st::Arena arena = make_arena();
  st::Scrollback ring;
  REQUIRE(st::scrollback_init(ring, arena, 0, kCols));
  st::scrollback_push(ring, make_row(U'a'));
  REQUIRE(ring.count == 0);
  REQUIRE(st::scrollback_row(ring, 0).empty());
}

TEST_CASE("scrollback_init reports bad size and arena exhaustion", "[scrollback]") {
  st::Arena arena = make_arena();
  st::Scrollback ring;

  auto no_cols = st::scrollback_init(ring, arena, kCapacity, 0);
  REQUIRE_FALSE(no_cols);
  REQUIRE(no_cols.error() == std::errc::invalid_argument);

  constexpr std::uint32_t kHugeLines = 1U << 20U;
  auto huge = st::scrollback_init(ring, arena, kHugeLines, kCols);
  REQUIRE_FALSE(huge);
  REQUIRE(huge.error() == std::errc::not_enough_memory);
  REQUIRE(arena.used == 0);
}
