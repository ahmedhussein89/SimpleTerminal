#include "core/scrollback.hpp"

#include <algorithm>

namespace st {

std::expected<void, std::error_code> scrollback_init(Scrollback& ring,
                                                     Arena& arena,
                                                     std::uint32_t capacity,
                                                     std::uint32_t cols) noexcept {
  if(cols == 0) {
    return std::unexpected(std::make_error_code(std::errc::invalid_argument));
  }
  const auto cells = arena_alloc_array<Cell>(arena, static_cast<std::size_t>(capacity) * cols);
  if(!cells) {
    return std::unexpected(cells.error());
  }
  ring.cells = *cells;
  ring.cols = cols;
  ring.capacity = capacity;
  ring.start = 0;
  ring.count = 0;
  return {};
}

void scrollback_push(Scrollback& ring, std::span<const Cell> row) noexcept {
  if(ring.capacity == 0) {
    return;
  }
  std::uint32_t slot = 0;
  if(ring.count < ring.capacity) {
    slot = (ring.start + ring.count) % ring.capacity;
    ++ring.count;
  } else {
    slot = ring.start;
    ring.start = (ring.start + 1) % ring.capacity;
  }
  const std::span<Cell> dst = ring.cells.subspan(static_cast<std::size_t>(slot) * ring.cols, ring.cols);
  const std::size_t keep = std::min<std::size_t>(row.size(), ring.cols);
  std::ranges::copy(row.first(keep), dst.begin());
  std::ranges::fill(dst.subspan(keep), blank_cell(0));
}

std::span<const Cell> scrollback_row(const Scrollback& ring, std::uint32_t age) noexcept {
  if(age >= ring.count) {
    return {};
  }
  // Newest is at start + count - 1; the sum is below 2 * capacity.
  const std::size_t slot = (static_cast<std::size_t>(ring.start) + ring.count - 1 - age) % ring.capacity;
  return ring.cells.subspan(slot * ring.cols, ring.cols);
}

void scrollback_clear(Scrollback& ring) noexcept {
  ring.start = 0;
  ring.count = 0;
}

}    // namespace st
