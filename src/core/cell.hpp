#pragma once

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace st {

// One screen position, 8 bytes. Chosen because:
//   - char32_t holds any Unicode scalar (21 bits) with no packing tricks;
//   - a uint16_t style index addresses up to 65536 interned styles (style.hpp),
//     far more than a screen of distinct styles needs;
//   - a uint16_t flags word leaves room for wide-character and later bits;
//   - 8 bytes keeps a row of 200 cells in 25 cache lines and a 100k-line
//     scrollback at 80 columns near 61 MB; 12 or 16 bytes would add 50-100 %.
// Cell must stay trivial: it lives in arena storage that is never constructed.
// codepoint 0 means an empty cell (drawn as a space).
struct Cell {
  char32_t codepoint;
  std::uint16_t style;    // index into a StyleTable; 0 is the default style
  std::uint16_t flags;    // kCell* bits
};

inline constexpr std::uint16_t kCellWide = 1U << 0U;        // first half of a double-width character
inline constexpr std::uint16_t kCellWideTail = 1U << 1U;    // second half; codepoint is 0

inline constexpr std::size_t kCellBytes = 8;

static_assert(sizeof(Cell) == kCellBytes);
static_assert(alignof(Cell) == alignof(char32_t));
static_assert(std::is_trivial_v<Cell>);
static_assert(std::is_standard_layout_v<Cell>);

// Empty cell with the given style (used for erase, which keeps the background).
[[nodiscard]] constexpr Cell blank_cell(std::uint16_t style) noexcept {
  return Cell{.codepoint = 0, .style = style, .flags = 0};
}

}    // namespace st
