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

}    // namespace st
