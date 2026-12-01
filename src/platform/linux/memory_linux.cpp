#include <cerrno>

#include <sys/mman.h>

#include "platform/memory.hpp"

namespace st {

std::expected<std::span<std::byte>, std::error_code> memory_reserve(std::size_t bytes) noexcept {
  if(bytes == 0) {
    return std::unexpected(std::make_error_code(std::errc::invalid_argument));
  }
  void* const mapped = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
  if(mapped == MAP_FAILED) {
    return std::unexpected(std::error_code(errno, std::generic_category()));
  }
  return std::span<std::byte>(static_cast<std::byte*>(mapped), bytes);
}

void memory_release(std::span<std::byte> block) noexcept {
  if(!block.empty()) {
    munmap(block.data(), block.size());
  }
}

}    // namespace st
