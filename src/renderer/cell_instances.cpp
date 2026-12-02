#include "renderer/cell_instances.hpp"

#include <algorithm>
#include <array>
#include <utility>

#include "core/span_at.hpp"

namespace st {

namespace {

constexpr std::uint32_t kAlphaOpaque = 0xFF000000U;
constexpr std::uint32_t kByteMask = 0xFFU;
constexpr unsigned kGreenShift = 8;
constexpr unsigned kBlueShift = 16;

constexpr std::size_t kPaletteSize = 256;
constexpr std::size_t kAnsiColors = 16;
constexpr std::size_t kCubeStart = 16;
constexpr std::size_t kCubeSide = 6;
constexpr std::size_t kGreyStart = 232;
constexpr std::uint32_t kGreyBase = 8;
constexpr std::uint32_t kGreyStep = 10;

[[nodiscard]] constexpr std::uint32_t pack_rgb(std::uint32_t red, std::uint32_t green, std::uint32_t blue) noexcept {
  return kAlphaOpaque | (blue << kBlueShift) | (green << kGreenShift) | red;
}

// 0x00RRGGBB (as written in a color picker) to the byte order of CellInstance.
[[nodiscard]] constexpr std::uint32_t from_hex(std::uint32_t rgb) noexcept {
  return pack_rgb((rgb >> kBlueShift) & kByteMask, (rgb >> kGreenShift) & kByteMask, rgb & kByteMask);
}

// xterm's 16 base colors, the 6x6x6 color cube (levels 0, 95, 135, 175, 215, 255) and
// the 24 greys.
[[nodiscard]] constexpr std::array<std::uint32_t, kPaletteSize> make_palette() noexcept {
  constexpr std::array<std::uint32_t, kAnsiColors> ansi{0x000000U,
                                                        0xCD0000U,
                                                        0x00CD00U,
                                                        0xCDCD00U,
                                                        0x0000EEU,
                                                        0xCD00CDU,
                                                        0x00CDCDU,
                                                        0xE5E5E5U,
                                                        0x7F7F7FU,
                                                        0xFF0000U,
                                                        0x00FF00U,
                                                        0xFFFF00U,
                                                        0x5C5CFFU,
                                                        0xFF00FFU,
                                                        0x00FFFFU,
                                                        0xFFFFFFU};
  constexpr std::array<std::uint32_t, kCubeSide> levels{0, 95, 135, 175, 215, 255};
  std::array<std::uint32_t, kPaletteSize> palette{};
  for(std::size_t i = 0; i < kAnsiColors; ++i) {
    palette.at(i) = from_hex(ansi.at(i));
  }
  for(std::size_t i = 0; i < kGreyStart - kCubeStart; ++i) {
    palette.at(kCubeStart + i) = pack_rgb(
        levels.at(i / (kCubeSide * kCubeSide)), levels.at((i / kCubeSide) % kCubeSide), levels.at(i % kCubeSide));
  }
  for(std::size_t i = kGreyStart; i < kPaletteSize; ++i) {
    const auto grey = kGreyBase + (kGreyStep * static_cast<std::uint32_t>(i - kGreyStart));
    palette.at(i) = pack_rgb(grey, grey, grey);
  }
  return palette;
}

constexpr std::array<std::uint32_t, kPaletteSize> kPalette = make_palette();

}    // namespace

std::uint16_t glyph_slot(char32_t codepoint) noexcept {
  if(codepoint == 0) {
    return 0;
  }
  if(codepoint < kAtlasFirstCodepoint || codepoint > kAtlasLastCodepoint) {
    return static_cast<std::uint16_t>(U'?' - kAtlasFirstCodepoint);
  }
  return static_cast<std::uint16_t>(codepoint - kAtlasFirstCodepoint);
}

std::uint32_t resolve_color(const Color& color, std::uint32_t default_color) noexcept {
  switch(color.kind) {
  case ColorKind::Default:
    return default_color;
  case ColorKind::Indexed:
    return kPalette.at(color.r);
  case ColorKind::Rgb:
    return pack_rgb(color.r, color.g, color.b);
  }
  return default_color;
}

void fill_row_instances(std::span<CellInstance> out,
                        std::span<const Cell> row,
                        const StyleTable& styles,
                        std::uint32_t cursor_column) noexcept {
  const std::size_t count = std::min(out.size(), row.size());
  for(std::size_t col = 0; col < count; ++col) {
    const Cell& cell = span_at(row, col);
    const Style& style = style_get(styles, cell.style);
    std::uint32_t fore = resolve_color(style.fg, kDefaultForeground);
    std::uint32_t back = resolve_color(style.bg, kDefaultBackground);
    if(((style.attrs & kAttrInverse) != 0) != (col == cursor_column)) {
      std::swap(fore, back);
    }
    const bool hidden = (style.attrs & kAttrInvisible) != 0;
    std::uint16_t flags = 0;
    if((style.attrs & kAttrUnderline) != 0) {
      flags |= kInstanceUnderline;
    }
    if((style.attrs & kAttrStrikethrough) != 0) {
      flags |= kInstanceStrike;
    }
    span_at(out, col) = CellInstance{
        .fg = hidden ? back : fore,
        .bg = back,
        .glyph = (hidden || (cell.flags & kCellWideTail) != 0) ? std::uint16_t{0} : glyph_slot(cell.codepoint),
        .flags = flags};
  }
}

std::expected<void, std::error_code> snapshot_init(RenderSnapshot& snap, Arena& arena, std::uint32_t max_cells) {
  if(max_cells == 0) {
    return std::unexpected(std::make_error_code(std::errc::invalid_argument));
  }
  const std::size_t mark = arena_mark(arena);
  const auto instances = arena_alloc_array<CellInstance>(arena, max_cells);
  const auto pending = arena_alloc_array<std::uint8_t>(arena, max_cells);    // rows <= cells
  if(!instances || !pending) {
    arena_reset_to(arena, mark);
    return std::unexpected(std::make_error_code(std::errc::not_enough_memory));
  }
  snap = RenderSnapshot{};
  snap.instances = *instances;
  snap.row_pending = *pending;
  return {};
}

std::expected<void, std::error_code> snapshot_resize(RenderSnapshot& snap, std::uint32_t rows, std::uint32_t cols) {
  if(rows == 0 || cols == 0) {
    return std::unexpected(std::make_error_code(std::errc::invalid_argument));
  }
  if(static_cast<std::size_t>(rows) * cols > snap.instances.size()) {
    return std::unexpected(std::make_error_code(std::errc::not_enough_memory));
  }
  snap.rows = rows;
  snap.cols = cols;
  snap.upload_all = true;
  std::ranges::fill(snap.row_pending, std::uint8_t{0});
  return {};
}

std::expected<void, std::error_code> snapshot_take(RenderSnapshot& snap,
                                                   Grid& grid,
                                                   const StyleTable& styles,
                                                   const RenderCursor& cursor) {
  if(snap.rows == 0 || grid.rows != snap.rows || grid.cols != snap.cols) {
    return std::unexpected(std::make_error_code(std::errc::invalid_argument));
  }
  const bool cursor_now = cursor.visible && cursor.row < snap.rows && cursor.col < snap.cols;
  const bool cursor_changed = cursor_now != snap.cursor_drawn ||
      (cursor_now && (cursor.row != snap.cursor_row || cursor.col != snap.cursor_col));

  for(std::uint32_t row = 0; row < snap.rows; ++row) {
    const bool is_new_cursor_row = cursor_now && row == cursor.row;
    const bool is_old_cursor_row = snap.cursor_drawn && row == snap.cursor_row;
    const bool rebuild = snap.upload_all || grid_row_dirty(grid, row) ||
        (cursor_changed && (is_new_cursor_row || is_old_cursor_row));
    if(rebuild) {
      const std::size_t begin = static_cast<std::size_t>(row) * snap.cols;
      fill_row_instances(
          snap.instances.subspan(begin, snap.cols), grid_row(grid, row), styles, is_new_cursor_row ? cursor.col : kNoCursorColumn);
      span_at(snap.row_pending, row) = 1;
    }
  }
  grid_clear_dirty(grid);
  snap.upload_all = false;
  snap.cursor_drawn = cursor_now;
  snap.cursor_row = cursor.row;
  snap.cursor_col = cursor.col;
  return {};
}

}    // namespace st
