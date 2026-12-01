#include "core/arena.hpp"

#include <algorithm>
#include <bit>

namespace st {

void arena_init(Arena& arena, std::span<std::byte> block) noexcept {
  arena.base = block.data();
  arena.size = block.size();
  arena.used = 0;
}

std::expected<void*, std::error_code> arena_alloc(Arena& arena, std::size_t bytes, std::size_t align) noexcept {
  if(!std::has_single_bit(align)) {
    return std::unexpected(std::make_error_code(std::errc::invalid_argument));
  }
  // Align the real address, not the offset, so any base alignment works.
  // Every step compares against the space left, so nothing can wrap.
  const auto addr = std::bit_cast<std::uintptr_t>(arena.base) + arena.used;
  const std::size_t pad = (~addr + 1) & (align - 1);
  const std::size_t left = arena.size - arena.used;
  if(pad > left || bytes > left - pad) {
    return std::unexpected(std::make_error_code(std::errc::not_enough_memory));
  }
  const std::span<std::byte> slice = std::span<std::byte>(arena.base, arena.size).subspan(arena.used + pad, bytes);
  arena.used += pad + bytes;
  return slice.data();
}

std::size_t arena_mark(const Arena& arena) noexcept {
  return arena.used;
}

void arena_reset_to(Arena& arena, std::size_t mark) noexcept {
  arena.used = std::min(arena.used, mark);
}

void arena_reset(Arena& arena) noexcept {
  arena.used = 0;
}

}    // namespace st
