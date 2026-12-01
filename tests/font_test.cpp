#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <system_error>

#include <catch2/catch_test_macros.hpp>

#include "platform/font.hpp"

namespace {

constexpr std::uint32_t kPixelSize = 16;
constexpr std::size_t kBitmapBytes = 64UL * 64UL;
constexpr std::int32_t kSentinel = 99;

using Bitmap = std::array<std::uint8_t, kBitmapBytes>;

// Opens the default monospace font; false when this machine has no usable font.
bool open_default(st::Font& font) {
  return st::font_open(font, {}, kPixelSize).has_value();
}

// True when any byte of the glyph's width x height bitmap is non-zero.
bool has_ink(const Bitmap& bitmap, const st::GlyphMetrics& glyph) {
  const auto used = static_cast<std::size_t>(glyph.width) * static_cast<std::size_t>(glyph.height);
  const std::span<const std::uint8_t> ink = std::span(bitmap).first(used);
  return std::ranges::any_of(ink, [](std::uint8_t value) { return value != 0; });
}

}    // namespace

TEST_CASE("font_open rejects a zero pixel size", "[font]") {
  st::Font font;
  const auto opened = st::font_open(font, "monospace", 0);
  REQUIRE_FALSE(opened.has_value());
  REQUIRE(opened.error() == std::errc::invalid_argument);
}

TEST_CASE("font_open rejects an over-long family name", "[font]") {
  st::Font font;
  const std::array<char, 1024> name{};
  const auto opened = st::font_open(font, std::string_view(name.data(), name.size()), kPixelSize);
  REQUIRE_FALSE(opened.has_value());
  REQUIRE(opened.error() == std::errc::invalid_argument);
}

// The cases below need some font installed; a bare container may have none.
TEST_CASE("font cell metrics are sane", "[font]") {
  st::Font font;
  if(!open_default(font)) {
    SKIP("no usable font on this machine");
  }
  REQUIRE(font.metrics.cell_width > 0);
  REQUIRE(font.metrics.cell_height >= font.metrics.cell_width);
  REQUIRE(font.metrics.baseline > 0);
  REQUIRE(font.metrics.baseline < font.metrics.cell_height);
}

TEST_CASE("a letter rasterizes with coverage", "[font]") {
  st::Font font;
  if(!open_default(font)) {
    SKIP("no usable font on this machine");
  }
  Bitmap bitmap{};
  st::GlyphMetrics glyph;
  REQUIRE(st::font_rasterize(font, U'A', bitmap, glyph).has_value());
  REQUIRE(glyph.width > 0);
  REQUIRE(glyph.height > 0);
  REQUIRE(glyph.bearing_y > 0);
  REQUIRE(glyph.advance > 0);
  REQUIRE(has_ink(bitmap, glyph));
}

TEST_CASE("space is blank and writes nothing", "[font]") {
  st::Font font;
  if(!open_default(font)) {
    SKIP("no usable font on this machine");
  }
  Bitmap bitmap{};
  st::GlyphMetrics glyph;
  glyph.width = kSentinel;
  REQUIRE(st::font_rasterize(font, U' ', bitmap, glyph).has_value());
  REQUIRE(glyph.width == 0);
  REQUIRE(glyph.height == 0);
  REQUIRE(glyph.advance > 0);
}

TEST_CASE("a too small bitmap buffer is rejected", "[font]") {
  st::Font font;
  if(!open_default(font)) {
    SKIP("no usable font on this machine");
  }
  std::array<std::uint8_t, 1> bitmap{};
  st::GlyphMetrics glyph;
  const auto done = st::font_rasterize(font, U'A', bitmap, glyph);
  REQUIRE_FALSE(done.has_value());
  REQUIRE(done.error() == std::errc::no_buffer_space);
}

TEST_CASE("reopening and closing a font twice are safe", "[font]") {
  st::Font font;
  if(!open_default(font)) {
    SKIP("no usable font on this machine");
  }
  REQUIRE(st::font_open(font, "monospace", kPixelSize).has_value());
  st::font_close(font);
  st::font_close(font);
  Bitmap bitmap{};
  st::GlyphMetrics glyph;
  REQUIRE_FALSE(st::font_rasterize(font, U'A', bitmap, glyph).has_value());
}
