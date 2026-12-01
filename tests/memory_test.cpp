#include <cstddef>
#include <cstdint>
#include <system_error>

#include <catch2/catch_test_macros.hpp>

#include "core/arena.hpp"
#include "platform/memory.hpp"

namespace {

constexpr std::size_t kMiB = std::size_t{1} << 20;

}    // namespace

TEST_CASE("memory_reserve returns a writable block", "[platform][memory]") {
  constexpr std::size_t kSize = 64 * kMiB;
  const auto block = st::memory_reserve(kSize);
  REQUIRE(block);
  REQUIRE(block->size() == kSize);
  CHECK(block->front() == std::byte{0});    // fresh pages read as zero
  block->front() = std::byte{1};
  block->back() = std::byte{2};
  CHECK(block->front() == std::byte{1});
  CHECK(block->back() == std::byte{2});
  st::memory_release(*block);
}

TEST_CASE("memory_reserve feeds an arena", "[platform][memory]") {
  constexpr std::size_t kCount = 1000;
  constexpr std::uint32_t kValue = 42;
  const auto block = st::memory_reserve(kMiB);
  REQUIRE(block);
  st::Arena arena;
  st::arena_init(arena, *block);
  const auto cells = st::arena_alloc_array<std::uint32_t>(arena, kCount);
  REQUIRE(cells);
  cells->back() = kValue;
  CHECK(cells->back() == kValue);
  st::memory_release(*block);
}

TEST_CASE("memory_reserve rejects zero and absurd sizes", "[platform][memory]") {
  const auto zero = st::memory_reserve(0);
  REQUIRE_FALSE(zero);
  CHECK(zero.error() == std::errc::invalid_argument);
  CHECK_FALSE(st::memory_reserve(~std::size_t{0}));
}
