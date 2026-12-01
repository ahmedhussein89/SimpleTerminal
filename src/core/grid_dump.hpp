#pragma once

#include <cstddef>
#include <span>

#include "core/grid.hpp"

namespace st {

// Writes the grid as UTF-8 text: one line per screen row joined by '\n' (no
// trailing '\n'), empty cells as spaces, trailing blanks of each row trimmed.
// Styles are not dumped. Stops when `out` is full; returns the bytes written.
// Used by the headless tool and the golden tests.
[[nodiscard]] std::size_t grid_dump_text(const Grid& grid, std::span<char> out) noexcept;

}    // namespace st
