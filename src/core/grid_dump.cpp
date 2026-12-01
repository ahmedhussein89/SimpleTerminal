#include "core/grid_dump.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <string_view>

namespace st {

namespace {

constexpr char32_t kTwoByteMax = 0x7FF;
constexpr char32_t kThreeByteMax = 0xFFFF;
constexpr char32_t kAsciiMax = 0x7F;
constexpr std::uint32_t kContBits = 6;
constexpr char32_t kContMask = 0x3F;
constexpr char32_t kContMark = 0x80;
constexpr char32_t kLead2 = 0xC0;
constexpr char32_t kLead3 = 0xE0;
constexpr char32_t kLead4 = 0xF0;
constexpr std::size_t kMaxUtf8 = 4;

struct Utf8Bytes {
  std::array<char, kMaxUtf8> bytes{};
  std::size_t size = 0;
};

char utf8_byte(char32_t value) noexcept {
  return static_cast<char>(static_cast<unsigned char>(value));
}

Utf8Bytes utf8_encode(char32_t point) noexcept {
  Utf8Bytes res;
  if(point <= kAsciiMax) {
    res.bytes = {utf8_byte(point)};
    res.size = 1;
  } else if(point <= kTwoByteMax) {
    res.bytes = {utf8_byte(kLead2 | (point >> kContBits)), utf8_byte(kContMark | (point & kContMask))};
    res.size = 2;
  } else if(point <= kThreeByteMax) {
    res.bytes = {utf8_byte(kLead3 | (point >> (2 * kContBits))),
                 utf8_byte(kContMark | ((point >> kContBits) & kContMask)),
                 utf8_byte(kContMark | (point & kContMask))};
    res.size = 3;
  } else {
    res.bytes = {utf8_byte(kLead4 | (point >> (3 * kContBits))),
                 utf8_byte(kContMark | ((point >> (2 * kContBits)) & kContMask)),
                 utf8_byte(kContMark | ((point >> kContBits) & kContMask)),
                 utf8_byte(kContMark | (point & kContMask))};
    res.size = 4;
  }
  return res;
}

bool is_blank(const Cell& cell) noexcept {
  return cell.codepoint == 0 || cell.codepoint == U' ';
}

// Appends text to `out` at `len`; returns false when it does not fit.
bool append(std::span<char> out, std::size_t& len, std::string_view text) noexcept {
  if(out.size() - len < text.size()) {
    return false;
  }
  std::ranges::copy(text, out.subspan(len).begin());
  len += text.size();
  return true;
}

}    // namespace

std::size_t grid_dump_text(const Grid& grid, std::span<char> out) noexcept {
  std::size_t len = 0;
  for(std::uint32_t row = 0; row < grid.rows; ++row) {
    if(row != 0 && !append(out, len, "\n")) {
      return len;
    }
    const std::span<const Cell> cells = grid_row(grid, row);
    const auto last = std::ranges::find_if_not(cells.rbegin(), cells.rend(), is_blank);
    const auto used = static_cast<std::size_t>(cells.rend() - last);
    for(const Cell& cell : cells.first(used)) {
      const Utf8Bytes enc = is_blank(cell) ? utf8_encode(U' ') : utf8_encode(cell.codepoint);
      if(!append(out, len, std::string_view(enc.bytes.data(), enc.size))) {
        return len;
      }
    }
  }
  return len;
}

}    // namespace st
