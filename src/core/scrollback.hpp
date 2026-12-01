#pragma once

#include <cstdint>
#include <expected>
#include <span>
#include <system_error>

#include "core/arena.hpp"
#include "core/cell.hpp"

namespace st {

// Ring buffer of rows that scrolled off the top of the screen.
// `capacity` rows of `cols` cells sit in one arena block. `start` is the slot
// of the oldest row; pushing into a full ring overwrites the oldest row and
// moves `start` forward. No row data is ever moved.
// The block is not touched at init, so a large capacity costs no RAM until
// rows are actually pushed.
struct Scrollback {
  std::span<Cell> cells;
  std::uint32_t cols = 0;
  std::uint32_t capacity = 0;    // rows
  std::uint32_t start = 0;       // slot of the oldest row
  std::uint32_t count = 0;       // rows stored, <= capacity
};

// `capacity` may be 0 (no scrollback; pushes are ignored). Fixed width `cols`.
// Errors: invalid_argument (cols is 0), not_enough_memory.
// On failure the arena is left as it was.
[[nodiscard]] std::expected<void, std::error_code> scrollback_init(Scrollback& ring,
                                                                   Arena& arena,
                                                                   std::uint32_t capacity,
                                                                   std::uint32_t cols) noexcept;

// Copies `row` in as the newest row. A shorter row is padded with blank cells,
// a longer one is cut to `cols`. Evicts the oldest row when full.
void scrollback_push(Scrollback& ring, std::span<const Cell> row) noexcept;

// Row `age` counted back from the newest (0 = newest). Empty span if age >= count.
[[nodiscard]] std::span<const Cell> scrollback_row(const Scrollback& ring, std::uint32_t age) noexcept;

void scrollback_clear(Scrollback& ring) noexcept;

}    // namespace st
