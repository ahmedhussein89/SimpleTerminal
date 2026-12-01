#include "core/style.hpp"

#include <algorithm>
#include <bit>

#include "core/span_at.hpp"

namespace st {

namespace {

constexpr std::uint64_t kAttrMix = 0xff51afd7ed558ccdULL;
constexpr std::uint64_t kHashMul = 0x9E3779B97F4A7C15ULL;
constexpr unsigned kHashShift = 32;
constexpr unsigned kRedShift = 16;
constexpr unsigned kGreenShift = 8;
constexpr unsigned kKindShift = 24;

bool color_equal(const Color& lhs, const Color& rhs) noexcept {
  return lhs.kind == rhs.kind && lhs.r == rhs.r && lhs.g == rhs.g && lhs.b == rhs.b;
}

std::uint32_t color_pack(const Color& color) noexcept {
  return (static_cast<std::uint32_t>(color.kind) << kKindShift) | (static_cast<std::uint32_t>(color.r) << kRedShift) |
      (static_cast<std::uint32_t>(color.g) << kGreenShift) | static_cast<std::uint32_t>(color.b);
}

std::size_t style_hash(const Style& style) noexcept {
  std::uint64_t key = color_pack(style.fg) | (static_cast<std::uint64_t>(color_pack(style.bg)) << kHashShift);
  key ^= static_cast<std::uint64_t>(style.attrs) * kAttrMix;
  key *= kHashMul;
  return static_cast<std::size_t>(key >> kHashShift);
}

}    // namespace

bool style_equal(const Style& lhs, const Style& rhs) noexcept {
  return lhs.attrs == rhs.attrs && color_equal(lhs.fg, rhs.fg) && color_equal(lhs.bg, rhs.bg);
}

std::expected<void, std::error_code> style_table_init(StyleTable& table, Arena& arena, std::uint32_t capacity) noexcept {
  if(capacity == 0 || capacity > kMaxStyles) {
    return std::unexpected(std::make_error_code(std::errc::invalid_argument));
  }
  const std::size_t mark = arena_mark(arena);
  const auto styles = arena_alloc_array<Style>(arena, capacity);
  if(!styles) {
    return std::unexpected(styles.error());
  }
  const auto slots = arena_alloc_array<std::uint16_t>(arena, std::bit_ceil(static_cast<std::size_t>(capacity) * 2));
  if(!slots) {
    arena_reset_to(arena, mark);
    return std::unexpected(slots.error());
  }
  std::ranges::fill(*slots, std::uint16_t{0});
  span_at(*styles, 0) = Style{};
  table.styles = *styles;
  table.slots = *slots;
  table.count = 1;
  table.overflow_count = 0;
  return {};
}

StyleRef style_intern(StyleTable& table, const Style& style) noexcept {
  if(style_equal(style, span_at(table.styles, 0))) {
    return StyleRef{.index = 0, .overflow = false};
  }
  const std::size_t mask = table.slots.size() - 1;
  std::size_t pos = style_hash(style) & mask;
  // The table is at most half full, so an empty slot always ends the probe.
  while(span_at(table.slots, pos) != 0) {
    const std::uint16_t found = span_at(table.slots, pos);
    if(style_equal(span_at(table.styles, found), style)) {
      return StyleRef{.index = found, .overflow = false};
    }
    pos = (pos + 1) & mask;
  }
  if(table.count >= table.styles.size()) {
    ++table.overflow_count;
    return StyleRef{.index = 0, .overflow = true};
  }
  const auto index = static_cast<std::uint16_t>(table.count);
  span_at(table.styles, index) = style;
  span_at(table.slots, pos) = index;
  ++table.count;
  return StyleRef{.index = index, .overflow = false};
}

const Style& style_get(const StyleTable& table, std::uint16_t index) noexcept {
  return span_at(table.styles, index < table.count ? index : 0);
}

}    // namespace st
