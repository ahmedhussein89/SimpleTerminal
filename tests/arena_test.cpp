#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <system_error>

#include <catch2/catch_test_macros.hpp>

#include "core/arena.hpp"

namespace {

constexpr std::size_t kBlockSize = 1024;
constexpr std::size_t kCacheLine = 64;
constexpr std::size_t kMax = std::numeric_limits<std::size_t>::max();

struct Wide {
  std::uint64_t first;
  std::uint64_t second;
};

struct alignas(kCacheLine) Aligned64 {
  std::array<std::byte, kCacheLine> data;
};

std::span<std::byte> block() {
  alignas(kCacheLine) static std::array<std::byte, kBlockSize> storage;
  return storage;
}

st::Arena make_arena() {
  st::Arena arena;
  st::arena_init(arena, block());
  return arena;
}

std::uintptr_t addr(const void* ptr) {
  return std::bit_cast<std::uintptr_t>(ptr);
}

// Byte distance of `ptr` from the start of block().
std::uintptr_t offset(const void* ptr) {
  return addr(ptr) - addr(block().data());
}

bool aligned(const void* ptr, std::size_t align) {
  return addr(ptr) % align == 0;
}

}    // namespace

TEST_CASE("arena_alloc hands out aligned, non-overlapping slices", "[arena]") {
  auto arena = make_arena();
  const auto first = st::arena_alloc(arena, 1, 1);
  const auto second = st::arena_alloc(arena, 8, 8);
  const auto third = st::arena_alloc(arena, 3, kCacheLine);
  REQUIRE(first);
  REQUIRE(second);
  REQUIRE(third);
  CHECK(offset(*first) == 0);
  CHECK(aligned(*second, 8));
  CHECK(aligned(*third, kCacheLine));
  CHECK(offset(*second) >= offset(*first) + 1);
  CHECK(offset(*third) >= offset(*second) + 8);
  CHECK(arena.used == kCacheLine + 3);
}

TEST_CASE("arena aligns the address even when the base is misaligned", "[arena]") {
  constexpr std::size_t kSkew = 1;
  constexpr std::size_t kAlign = 16;
  st::Arena arena;
  st::arena_init(arena, block().subspan(kSkew, kBlockSize / 2));
  const auto ptr = st::arena_alloc(arena, 4, kAlign);
  REQUIRE(ptr);
  CHECK(aligned(*ptr, kAlign));
}

TEST_CASE("arena_alloc_array is typed and aligned", "[arena]") {
  constexpr std::size_t kCount = 4;
  auto arena = make_arena();
  REQUIRE(st::arena_alloc(arena, 1, 1));
  const auto wide = st::arena_alloc_array<Wide>(arena, kCount);
  REQUIRE(wide);
  CHECK(wide->size() == kCount);
  CHECK(aligned(wide->data(), alignof(Wide)));
  wide->back().second = kCount;
  CHECK(wide->back().second == kCount);
  const auto line = st::arena_alloc_array<Aligned64>(arena, 2);
  REQUIRE(line);
  CHECK(aligned(line->data(), kCacheLine));
}

TEST_CASE("arena reports exhaustion and keeps working", "[arena]") {
  constexpr std::size_t kAlmostFull = kBlockSize - 24;
  auto arena = make_arena();
  REQUIRE(st::arena_alloc(arena, kAlmostFull, 1));
  const auto full = st::arena_alloc(arena, 25, 1);
  REQUIRE_FALSE(full);
  CHECK(full.error() == std::errc::not_enough_memory);
  CHECK(arena.used == kAlmostFull);    // a failed request changes nothing
  CHECK(st::arena_alloc(arena, 24, 1));
  CHECK_FALSE(st::arena_alloc(arena, 1, 1));
}

TEST_CASE("arena counts alignment padding as used space", "[arena]") {
  auto arena = make_arena();
  REQUIRE(st::arena_alloc(arena, kBlockSize - 1, 1));
  const auto ptr = st::arena_alloc(arena, 1, kCacheLine);    // padding would run past the end
  REQUIRE_FALSE(ptr);
  CHECK(ptr.error() == std::errc::not_enough_memory);
}

TEST_CASE("arena rejects bad alignment", "[arena]") {
  auto arena = make_arena();
  const auto zero = st::arena_alloc(arena, 4, 0);
  const auto three = st::arena_alloc(arena, 4, 3);
  REQUIRE_FALSE(zero);
  REQUIRE_FALSE(three);
  CHECK(zero.error() == std::errc::invalid_argument);
  CHECK(three.error() == std::errc::invalid_argument);
}

TEST_CASE("arena is overflow-safe", "[arena]") {
  auto arena = make_arena();
  const auto huge = st::arena_alloc(arena, kMax, 1);
  REQUIRE_FALSE(huge);
  CHECK(huge.error() == std::errc::not_enough_memory);
  REQUIRE_FALSE(st::arena_alloc(arena, kMax - 3, kCacheLine));

  const auto wrap = st::arena_alloc_array<Wide>(arena, (kMax / sizeof(Wide)) + 1);
  REQUIRE_FALSE(wrap);
  CHECK(wrap.error() == std::errc::value_too_large);
  const auto wrap_small = st::arena_alloc_array<std::uint32_t>(arena, kMax);
  REQUIRE_FALSE(wrap_small);
  CHECK(wrap_small.error() == std::errc::value_too_large);
  CHECK(arena.used == 0);
}

TEST_CASE("arena mark, reset_to and reset", "[arena]") {
  constexpr std::size_t kFirst = 100;
  constexpr std::size_t kSecond = 200;
  constexpr std::size_t kPastEnd = 500;
  auto arena = make_arena();
  REQUIRE(st::arena_alloc(arena, kFirst, 1));
  const auto mark = st::arena_mark(arena);
  REQUIRE(st::arena_alloc(arena, kSecond, 1));
  st::arena_reset_to(arena, mark);
  CHECK(arena.used == kFirst);
  st::arena_reset_to(arena, kPastEnd);    // a mark past `used` is ignored
  CHECK(arena.used == kFirst);
  const auto again = st::arena_alloc(arena, 8, 1);
  REQUIRE(again);
  CHECK(offset(*again) == kFirst);
  st::arena_reset(arena);
  CHECK(arena.used == 0);
  CHECK(st::arena_alloc(arena, kBlockSize, 1));
}

TEST_CASE("empty arena fails every non-zero request", "[arena]") {
  st::Arena arena;
  st::arena_init(arena, {});
  CHECK_FALSE(st::arena_alloc(arena, 1, 1));
  CHECK(st::arena_alloc(arena, 0, 1));
}
