#include <array>
#include <cstring>

#include <fontconfig/fontconfig.h>
#include <ft2build.h>
#include FT_FREETYPE_H

#include "platform/font.hpp"

namespace st {

namespace {

constexpr std::size_t kLibraryIndex = 0;
constexpr std::size_t kFaceIndex = 1;
constexpr std::size_t kConfigIndex = 2;

constexpr std::size_t kFamilyBytes = 256;
constexpr std::size_t kPathBytes = 4096;
constexpr std::string_view kDefaultFamily = "monospace";
constexpr char32_t kMeasureCodepoint = U'M';
constexpr FT_Pos kSubpixelsPerPixel = 64;    // FreeType 26.6 fixed point

[[nodiscard]] std::unexpected<std::error_code> fail(std::errc code) {
  return std::unexpected(std::make_error_code(code));
}

[[nodiscard]] FT_Library library_of(const Font& font) {
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast, performance-no-int-to-ptr)
  return reinterpret_cast<FT_Library>(font.handles.at(kLibraryIndex));
}

[[nodiscard]] FT_Face face_of(const Font& font) {
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast, performance-no-int-to-ptr)
  return reinterpret_cast<FT_Face>(font.handles.at(kFaceIndex));
}

[[nodiscard]] FcConfig* config_of(const Font& font) {
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast, performance-no-int-to-ptr)
  return reinterpret_cast<FcConfig*>(font.handles.at(kConfigIndex));
}

// Rounds a 26.6 fixed-point value to whole pixels / rounds it up.
[[nodiscard]] std::int32_t round_pixels(FT_Pos value) {
  return static_cast<std::int32_t>((value + (kSubpixelsPerPixel / 2)) / kSubpixelsPerPixel);
}

[[nodiscard]] std::int32_t ceil_pixels(FT_Pos value) {
  return static_cast<std::int32_t>((value + kSubpixelsPerPixel - 1) / kSubpixelsPerPixel);
}

// Asks fontconfig for the file and face index that best match `family` at `pixel_size`.
// `path` receives the NUL-terminated file name.
[[nodiscard]] std::expected<int, std::error_code> match_font(const Font& font,
                                                             const std::array<char, kFamilyBytes>& family,
                                                             std::uint32_t pixel_size,
                                                             std::span<char> path) {
  FcPattern* pattern = FcPatternCreate();
  if(pattern == nullptr) {
    return fail(std::errc::not_enough_memory);
  }
  // fontconfig copies the strings, so the stack buffer need not outlive the pattern.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
  FcPatternAddString(pattern, FC_FAMILY, reinterpret_cast<const FcChar8*>(family.data()));
  FcPatternAddInteger(pattern, FC_SPACING, FC_MONO);
  FcPatternAddDouble(pattern, FC_PIXEL_SIZE, static_cast<double>(pixel_size));
  FcConfigSubstitute(config_of(font), pattern, FcMatchPattern);
  FcDefaultSubstitute(pattern);

  FcResult result = FcResultNoMatch;
  FcPattern* match = FcFontMatch(config_of(font), pattern, &result);
  FcPatternDestroy(pattern);
  if(match == nullptr) {
    return fail(std::errc::no_such_file_or_directory);
  }

  FcChar8* file = nullptr;
  int index = 0;
  const bool have_file = FcPatternGetString(match, FC_FILE, 0, &file) == FcResultMatch && file != nullptr;
  if(have_file) {
    // A missing index just means face 0.
    if(FcPatternGetInteger(match, FC_INDEX, 0, &index) != FcResultMatch) {
      index = 0;
    }
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    const std::string_view name(reinterpret_cast<const char*>(file));
    if(name.size() >= path.size()) {
      FcPatternDestroy(match);
      return fail(std::errc::filename_too_long);
    }
    std::memcpy(path.data(), file, name.size() + 1);    // includes the NUL
  }
  FcPatternDestroy(match);
  if(!have_file) {
    return fail(std::errc::no_such_file_or_directory);
  }
  return index;
}

// Fills font.metrics from the opened, sized face.
[[nodiscard]] std::expected<void, std::error_code> measure(Font& font) {
  FT_Face face = face_of(font);
  if(FT_Load_Char(face, static_cast<FT_ULong>(kMeasureCodepoint), FT_LOAD_DEFAULT) != 0) {
    return fail(std::errc::io_error);
  }
  const FT_Size_Metrics& size = face->size->metrics;
  font.metrics.cell_width = round_pixels(face->glyph->advance.x);
  font.metrics.baseline = ceil_pixels(size.ascender);
  font.metrics.cell_height = font.metrics.baseline + ceil_pixels(-size.descender);
  if(font.metrics.cell_width <= 0 || font.metrics.cell_height <= 0) {
    return fail(std::errc::io_error);
  }
  return {};
}

}    // namespace

Font::~Font() {
  font_close(*this);
}

void font_close(Font& font) noexcept {
  if(font.handles.at(kFaceIndex) != kFontInvalidHandle) {
    FT_Done_Face(face_of(font));
  }
  if(font.handles.at(kLibraryIndex) != kFontInvalidHandle) {
    FT_Done_FreeType(library_of(font));
  }
  if(font.handles.at(kConfigIndex) != kFontInvalidHandle) {
    FcConfigDestroy(config_of(font));
  }
  font.handles.fill(kFontInvalidHandle);
  font.metrics = FontMetrics{};
}

std::expected<void, std::error_code> font_open(Font& out, std::string_view family, std::uint32_t pixel_size) {
  font_close(out);
  if(pixel_size == 0) {
    return fail(std::errc::invalid_argument);
  }
  if(family.empty()) {
    family = kDefaultFamily;
  }
  std::array<char, kFamilyBytes> family_z{};
  if(family.size() >= family_z.size()) {
    return fail(std::errc::invalid_argument);
  }
  std::memcpy(family_z.data(), family.data(), family.size());

  const FcConfig* config = FcInitLoadConfigAndFonts();
  if(config == nullptr) {
    return fail(std::errc::no_such_file_or_directory);
  }
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
  out.handles.at(kConfigIndex) = reinterpret_cast<std::uintptr_t>(config);

  std::array<char, kPathBytes> path{};
  const std::expected<int, std::error_code> face_index = match_font(out, family_z, pixel_size, path);
  if(!face_index) {
    font_close(out);
    return std::unexpected(face_index.error());
  }

  FT_Library library = nullptr;
  if(FT_Init_FreeType(&library) != 0) {
    font_close(out);
    return fail(std::errc::io_error);
  }
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
  out.handles.at(kLibraryIndex) = reinterpret_cast<std::uintptr_t>(library);

  FT_Face face = nullptr;
  if(FT_New_Face(library, path.data(), *face_index, &face) != 0) {
    font_close(out);
    return fail(std::errc::io_error);
  }
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
  out.handles.at(kFaceIndex) = reinterpret_cast<std::uintptr_t>(face);

  if(FT_Set_Pixel_Sizes(face, 0, pixel_size) != 0) {
    font_close(out);
    return fail(std::errc::io_error);
  }
  if(const std::expected<void, std::error_code> measured = measure(out); !measured) {
    font_close(out);
    return measured;
  }
  return {};
}

std::expected<void, std::error_code> font_rasterize(const Font& font,
                                                    char32_t codepoint,
                                                    std::span<std::uint8_t> out_bitmap,
                                                    GlyphMetrics& metrics) {
  FT_Face face = face_of(font);
  if(face == nullptr || font.handles.at(kFaceIndex) == kFontInvalidHandle) {
    return fail(std::errc::bad_file_descriptor);
  }
  if(FT_Load_Char(face, static_cast<FT_ULong>(codepoint), FT_LOAD_RENDER) != 0) {
    return fail(std::errc::io_error);
  }
  FT_GlyphSlot slot = face->glyph;
  const FT_Bitmap& bitmap = slot->bitmap;
  if(bitmap.width != 0 && bitmap.rows != 0 && bitmap.pixel_mode != FT_PIXEL_MODE_GRAY) {
    return fail(std::errc::not_supported);
  }

  const std::size_t width = bitmap.width;
  const std::size_t rows = bitmap.rows;
  if(out_bitmap.size() < width * rows) {
    return fail(std::errc::no_buffer_space);
  }
  if(width != 0 && rows != 0) {
    if(bitmap.pitch < 0) {
      return fail(std::errc::io_error);
    }
    const auto pitch = static_cast<std::size_t>(bitmap.pitch);
    if(pitch < width) {
      return fail(std::errc::io_error);
    }
    const std::span<const std::uint8_t> source(bitmap.buffer, pitch * rows);
    for(std::size_t row = 0; row < rows; ++row) {
      std::memcpy(out_bitmap.subspan(row * width, width).data(), source.subspan(row * pitch, width).data(), width);
    }
  }

  metrics.width = static_cast<std::int32_t>(width);
  metrics.height = static_cast<std::int32_t>(rows);
  metrics.bearing_x = slot->bitmap_left;
  metrics.bearing_y = slot->bitmap_top;
  metrics.advance = round_pixels(slot->advance.x);
  return {};
}

}    // namespace st
