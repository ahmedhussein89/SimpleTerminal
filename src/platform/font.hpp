#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>
#include <system_error>

namespace st {

// Same header on every OS; implemented in linux/font_freetype.cpp (FreeType + fontconfig)
// and win32/font_dwrite.cpp. One font face at one pixel size; no fallback yet.

inline constexpr std::uintptr_t kFontInvalidHandle = ~std::uintptr_t{0};

// Size of one terminal cell in pixels. `baseline` is the distance from the top of the
// cell to the baseline, so a glyph is drawn at y = baseline - GlyphMetrics::bearing_y.
struct FontMetrics {
  std::int32_t cell_width = 0;
  std::int32_t cell_height = 0;
  std::int32_t baseline = 0;
};

// Placement of one rasterized glyph. The bitmap is `width` x `height` bytes, row by row
// with no padding; `bearing_x` / `bearing_y` are the offsets of its left edge from the pen
// position and of its top edge above the baseline. `advance` is the pen step in pixels.
struct GlyphMetrics {
  std::int32_t width = 0;
  std::int32_t height = 0;
  std::int32_t bearing_x = 0;
  std::int32_t bearing_y = 0;
  std::int32_t advance = 0;
};

// Owns one font face and the libraries behind it. Linux: handles[0] = FT_Library,
// handles[1] = FT_Face, handles[2] = FcConfig*.
struct Font {
  std::array<std::uintptr_t, 4> handles{kFontInvalidHandle, kFontInvalidHandle, kFontInvalidHandle, kFontInvalidHandle};
  FontMetrics metrics{};

  Font() = default;
  ~Font();
  Font(const Font&) = delete;
  Font& operator=(const Font&) = delete;
  Font(Font&&) = delete;
  Font& operator=(Font&&) = delete;
};

// Opens the best match for `family` (empty means "monospace") at `pixel_size` pixels per
// em (> 0) and fills `out.metrics`. Closes `out` first if it is already open. Errors:
// std::errc::invalid_argument (bad size or a family name that is too long),
// std::errc::no_such_file_or_directory (no font found), std::errc::io_error (the font
// could not be loaded or sized).
[[nodiscard]] std::expected<void, std::error_code> font_open(Font& out, std::string_view family, std::uint32_t pixel_size);

// Rasterizes `codepoint` into `out_bitmap` as 8-bit coverage (0 = empty, 255 = full) and
// fills `metrics`. Needs width * height bytes; less is std::errc::no_buffer_space. Blank
// glyphs such as space give width = height = 0 and write nothing. A codepoint the font
// lacks renders its "missing glyph" box. A font that only has color bitmaps is
// std::errc::not_supported. Not thread-safe per Font.
[[nodiscard]] std::expected<void, std::error_code> font_rasterize(const Font& font,
                                                                  char32_t codepoint,
                                                                  std::span<std::uint8_t> out_bitmap,
                                                                  GlyphMetrics& metrics);

// Releases the face and libraries. Safe to call twice. The destructor calls it.
void font_close(Font& font) noexcept;

}    // namespace st
