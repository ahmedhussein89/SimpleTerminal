#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <span>
#include <system_error>
#include <type_traits>

namespace st {

// Bump allocator over a caller-provided block. Nothing is freed one by one;
// use a mark and arena_reset_to() to give back a whole tail at once.
// Memory is not zeroed (it is only zero when fresh from the OS).
// Errors: std::errc::invalid_argument (alignment is not a power of two),
// std::errc::value_too_large (size arithmetic overflows),
// std::errc::not_enough_memory (the arena is full).
struct Arena {
  std::byte* base = nullptr;
  std::size_t size = 0;
  std::size_t used = 0;
};

void arena_init(Arena& arena, std::span<std::byte> block) noexcept;

[[nodiscard]] std::expected<void*, std::error_code> arena_alloc(Arena& arena, std::size_t bytes, std::size_t align) noexcept;

// Position to give back to arena_reset_to().
[[nodiscard]] std::size_t arena_mark(const Arena& arena) noexcept;
// Frees everything allocated after `mark` (ignored if `mark` is past `used`).
void arena_reset_to(Arena& arena, std::size_t mark) noexcept;
void arena_reset(Arena& arena) noexcept;

// Uninitialised array of `count` objects, aligned for T. T must be trivial,
// because the arena neither constructs nor destroys objects.
template <typename T>
[[nodiscard]] std::expected<std::span<T>, std::error_code> arena_alloc_array(Arena& arena, std::size_t count) noexcept {
  static_assert(std::is_trivially_default_constructible_v<T>);
  static_assert(std::is_trivially_destructible_v<T>);
  if(count > std::numeric_limits<std::size_t>::max() / sizeof(T)) {
    return std::unexpected(std::make_error_code(std::errc::value_too_large));
  }
  const auto mem = arena_alloc(arena, count * sizeof(T), alignof(T));
  if(!mem) {
    return std::unexpected(mem.error());
  }
  return std::span<T>(static_cast<T*>(*mem), count);
}

}    // namespace st
