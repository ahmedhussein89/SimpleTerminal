#pragma once

#include <cstddef>
#include <expected>
#include <span>
#include <system_error>

namespace st {

// Reserves one block from the OS. Called once at startup; the arena carves it.
// Linux: mmap with MAP_NORESERVE, so pages cost RAM only when first touched.
// Windows: VirtualAlloc. The block is zero-filled and page-aligned.
// Fails with std::errc::invalid_argument for 0 bytes.
[[nodiscard]] std::expected<std::span<std::byte>, std::error_code> memory_reserve(std::size_t bytes) noexcept;

// Gives a block from memory_reserve() back to the OS.
void memory_release(std::span<std::byte> block) noexcept;

}    // namespace st
