#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <span>
#include <system_error>
#include <type_traits>

#include "core/arena.hpp"
#include "core/cell.hpp"
#include "core/grid.hpp"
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

// Where the cursor is. It is drawn as an inverted cell.
struct RenderCursor {
  std::uint32_t row = 0;
  std::uint32_t col = 0;
  bool visible = true;
};

// The frame as the renderer needs it, copied out of the Grid so that drawing never reads the
// Grid, the StyleTable or the terminal. No OpenGL here, so it is tested headless.
// `instances` is the CPU copy of the GPU instance buffer; `row_pending` marks the rows that
// changed since the last upload (set by snapshot_take, cleared by the draw after it uploads
// them). Marks accumulate, so two snapshots before one draw lose nothing.
struct RenderSnapshot {
  std::span<CellInstance> instances;      // arena: capacity in cells
  std::span<std::uint8_t> row_pending;    // arena: one flag per row, capacity = cell capacity
  std::uint32_t rows = 0;
  std::uint32_t cols = 0;
  bool upload_all = true;       // the next snapshot marks every row
  bool cursor_drawn = false;    // the previous snapshot drew a cursor at (cursor_row, cursor_col)
  std::uint32_t cursor_row = 0;
  std::uint32_t cursor_col = 0;
};

// Allocates room for `max_cells` cells from `arena`. Errors: invalid_argument (`max_cells` is
// 0), not_enough_memory (the arena is left as it was).
[[nodiscard]] std::expected<void, std::error_code> snapshot_init(RenderSnapshot& snap, Arena& arena, std::uint32_t max_cells);

// Sets the grid size and forces a full snapshot. Errors: invalid_argument (a size is 0),
// not_enough_memory (more cells than `max_cells`).
[[nodiscard]] std::expected<void, std::error_code> snapshot_resize(RenderSnapshot& snap, std::uint32_t rows, std::uint32_t cols);

// Rebuilds the instances of every row that is dirty in `grid`, plus the old and new cursor
// row when the cursor moved or appeared or went away, and marks them pending. Then clears
// the grid's dirty flags: the snapshot owns that, so it happens in the same section as the
// copy. The caller holds the grid lock for the whole call; this code takes no lock.
// Error: invalid_argument (grid size differs from snapshot_resize; nothing is touched).
[[nodiscard]] std::expected<void, std::error_code> snapshot_take(RenderSnapshot& snap,
                                                                 Grid& grid,
                                                                 const StyleTable& styles,
                                                                 const RenderCursor& cursor);

}    // namespace st
