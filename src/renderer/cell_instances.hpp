#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <type_traits>

#include "core/cell.hpp"
#include "core/style.hpp"

namespace st {

// What the GPU gets for one cell. No OpenGL here, so this part is tested headless.
//
// `fg` and `bg` are RGBA bytes (red in the lowest byte, alpha 255) that the vertex
// shader reads as normalized unsigned bytes; that needs a little-endian CPU.
// `glyph` is the glyph atlas slot (see kAtlas*); `flags` are kInstance* bits.
struct CellInstance {
  std::uint32_t fg;
  std::uint32_t bg;
  std::uint16_t glyph;
  std::uint16_t flags;
};

inline constexpr std::size_t kCellInstanceBytes = 12;
static_assert(sizeof(CellInstance) == kCellInstanceBytes);
static_assert(std::is_trivial_v<CellInstance>);
static_assert(std::endian::native == std::endian::little);

inline constexpr std::uint16_t kInstanceUnderline = 1U << 0U;
inline constexpr std::uint16_t kInstanceStrike = 1U << 1U;

// Glyph atlas: the printable ASCII range 0x20..0x7E, one fixed slot per glyph, laid out
// kAtlasColumns slots per row. A slot is one terminal cell in size. Slot 0 is the space.
inline constexpr char32_t kAtlasFirstCodepoint = 0x20;
inline constexpr char32_t kAtlasLastCodepoint = 0x7E;
inline constexpr std::uint32_t kAtlasGlyphCount = 95;
inline constexpr std::uint32_t kAtlasColumns = 16;
inline constexpr std::uint32_t kAtlasRows = (kAtlasGlyphCount + kAtlasColumns - 1) / kAtlasColumns;

// Passed as the cursor column when no cell is the cursor.
inline constexpr std::uint32_t kNoCursorColumn = std::numeric_limits<std::uint32_t>::max();

// Colors used for ColorKind::Default.
inline constexpr std::uint32_t kDefaultForeground = 0xFFD4D4D4U;
inline constexpr std::uint32_t kDefaultBackground = 0xFF1E1E1EU;

// Atlas slot of a code point. Anything outside printable ASCII shows '?' until the atlas
// grows beyond ASCII; code point 0 (an empty cell) and the tail of a wide character are
// the blank slot 0.
[[nodiscard]] std::uint16_t glyph_slot(char32_t codepoint) noexcept;

// RGBA bytes of a style color: the 256-color xterm palette for Indexed, as given for Rgb.
// A default color gives `default_color`.
[[nodiscard]] std::uint32_t resolve_color(const Color& color, std::uint32_t default_color) noexcept;

// Fills `out` (one entry per column) from one grid row. `out.size()` must equal
// `row.size()`. The cell at `cursor_column` (kNoCursorColumn = none) is drawn inverted.
// Handles inverse and invisible; underline and strikethrough become flags for the shader.
// Bold, faint, italic and blink are not drawn yet (one font face, no animation).
void fill_row_instances(std::span<CellInstance> out,
                        std::span<const Cell> row,
                        const StyleTable& styles,
                        std::uint32_t cursor_column) noexcept;

}    // namespace st
