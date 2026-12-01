#include <windows.h>

#include "platform/memory.hpp"

namespace st {

std::expected<std::span<std::byte>, std::error_code> memory_reserve(std::size_t bytes) noexcept {
  if(bytes == 0) {
    return std::unexpected(std::make_error_code(std::errc::invalid_argument));
  }
  void* const mapped = VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
  if(mapped == nullptr) {
    return std::unexpected(std::error_code(static_cast<int>(GetLastError()), std::system_category()));
  }
  return std::span<std::byte>(static_cast<std::byte*>(mapped), bytes);
}

void memory_release(std::span<std::byte> block) noexcept {
  if(!block.empty()) {
    VirtualFree(block.data(), 0, MEM_RELEASE);
  }
}

}    // namespace st
