#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <system_error>
#include <type_traits>

#include "core/arena.hpp"

namespace st {

// A color is a default, a palette index (stored in `r`) or true color.
// Keep default colors canonical (r = g = b = 0): styles compare field by field.
enum class ColorKind : std::uint8_t { Default, Indexed, Rgb };

struct Color {
  ColorKind kind;
  std::uint8_t r;
  std::uint8_t g;
  std::uint8_t b;
};

inline constexpr std::uint16_t kAttrBold = 1U << 0U;
inline constexpr std::uint16_t kAttrFaint = 1U << 1U;
inline constexpr std::uint16_t kAttrItalic = 1U << 2U;
inline constexpr std::uint16_t kAttrUnderline = 1U << 3U;
inline constexpr std::uint16_t kAttrBlink = 1U << 4U;
inline constexpr std::uint16_t kAttrInverse = 1U << 5U;
inline constexpr std::uint16_t kAttrInvisible = 1U << 6U;
inline constexpr std::uint16_t kAttrStrikethrough = 1U << 7U;

// What a cell looks like besides its codepoint. A value-initialised Style{}
// (all zero) is the default style, which always has index 0.
struct Style {
  Color fg;
  Color bg;
  std::uint16_t attrs;    // kAttr* bits
};

inline constexpr std::size_t kStyleBytes = 10;

static_assert(sizeof(Style) == kStyleBytes);
static_assert(std::is_trivial_v<Style>);

[[nodiscard]] bool style_equal(const Style& lhs, const Style& rhs) noexcept;

inline constexpr std::uint32_t kMaxStyles = 65536;    // indices must fit in a uint16_t

// Interned styles: each distinct Style is stored once and cells hold its index.
// Fixed capacity, no removal (indices stay valid until the arena is reset).
// `slots` is an open-addressing hash set of indices, 0 = empty slot (index 0 is
// the default style and is never stored in it), kept at most half full.
struct StyleTable {
  std::span<Style> styles;
  std::span<std::uint16_t> slots;
  std::uint32_t count = 0;             // used entries, always >= 1 (the default style)
  std::uint32_t overflow_count = 0;    // style_intern calls that found the table full
};

// Result of style_intern. When the table is full and the style is new, `index`
// is 0 (the default style) and `overflow` is true; the caller may log it.
struct StyleRef {
  std::uint16_t index;
  bool overflow;
};

// Errors: invalid_argument (capacity is 0 or above kMaxStyles), not_enough_memory.
// On failure the arena is left as it was.
[[nodiscard]] std::expected<void, std::error_code> style_table_init(StyleTable& table, Arena& arena, std::uint32_t capacity) noexcept;

[[nodiscard]] StyleRef style_intern(StyleTable& table, const Style& style) noexcept;

// Style for an index; an index that is not in use gives the default style.
[[nodiscard]] const Style& style_get(const StyleTable& table, std::uint16_t index) noexcept;

}    // namespace st
