#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include <catch2/catch_test_macros.hpp>

#include "core/key_encode.hpp"

namespace {

// X11 keysym values, written out so the tests do not depend on the encoder's table.
constexpr std::uint32_t kBackSpace = 0xff08;
constexpr std::uint32_t kTab = 0xff09;
constexpr std::uint32_t kReturn = 0xff0d;
constexpr std::uint32_t kEscape = 0xff1b;
constexpr std::uint32_t kHome = 0xff50;
constexpr std::uint32_t kLeft = 0xff51;
constexpr std::uint32_t kUp = 0xff52;
constexpr std::uint32_t kRight = 0xff53;
constexpr std::uint32_t kDown = 0xff54;
constexpr std::uint32_t kPageUp = 0xff55;
constexpr std::uint32_t kPageDown = 0xff56;
constexpr std::uint32_t kEnd = 0xff57;
constexpr std::uint32_t kInsert = 0xff63;
constexpr std::uint32_t kF1 = 0xffbe;
constexpr std::uint32_t kF4 = 0xffc1;
constexpr std::uint32_t kF5 = 0xffc2;
constexpr std::uint32_t kF12 = 0xffc9;
constexpr std::uint32_t kDelete = 0xffff;
constexpr std::uint32_t kIsoLeftTab = 0xfe20;
constexpr std::uint32_t kShiftL = 0xffe1;

struct Mods {
  bool shift = false;
  bool ctrl = false;
  bool alt = false;
};

// Encodes one key and returns the bytes as a string.
std::string encode(std::uint32_t sym, std::string_view text = {}, Mods mods = {}, bool app_cursor = false) {
  std::array<char, st::kKeyBytesMax> buf{};
  const st::KeyInput key{.keysym = sym, .shift = mods.shift, .ctrl = mods.ctrl, .alt = mods.alt, .text = text};
  const std::size_t len = st::key_encode(key, app_cursor, buf);
  return {buf.data(), len};
}

}    // namespace

TEST_CASE("key_encode: typed text goes through as UTF-8", "[keys]") {
  REQUIRE(encode('a', "a") == "a");
  REQUIRE(encode('A', "A", {.shift = true}) == "A");
  REQUIRE(encode(0xe9, "\xc3\xa9") == "\xc3\xa9");
  REQUIRE(encode(0x20ac, "\xe2\x82\xac") == "\xe2\x82\xac");
  REQUIRE(encode(' ', " ") == " ");
}

TEST_CASE("key_encode: Enter, Backspace, Tab and Escape", "[keys]") {
  REQUIRE(encode(kReturn, "\r") == "\r");
  REQUIRE(encode(kBackSpace, "\b") == "\x7f");
  REQUIRE(encode(kBackSpace, "\b", {.ctrl = true}) == "\x08");
  REQUIRE(encode(kTab, "\t") == "\t");
  REQUIRE(encode(kTab, "\t", {.shift = true}) == "\x1b[Z");
  REQUIRE(encode(kIsoLeftTab) == "\x1b[Z");
  REQUIRE(encode(kEscape, "\x1b") == "\x1b");
}

TEST_CASE("key_encode: Ctrl plus a key gives a control byte", "[keys]") {
  REQUIRE(encode('c', "\x03", {.ctrl = true}) == "\x03");
  REQUIRE(encode('C', "\x03", {.shift = true, .ctrl = true}) == "\x03");
  REQUIRE(encode('a', "\x01", {.ctrl = true}) == "\x01");
  REQUIRE(encode('z', "\x1a", {.ctrl = true}) == "\x1a");
  REQUIRE(encode('d', {}, {.ctrl = true}) == "\x04");    // does not need the text
  REQUIRE(encode(' ', " ", {.ctrl = true}) == std::string(1, '\0'));
  REQUIRE(encode('[', "\x1b", {.ctrl = true}) == "\x1b");
  REQUIRE(encode('\\', "\x1c", {.ctrl = true}) == "\x1c");
  REQUIRE(encode('?', "?", {.ctrl = true}) == "\x7f");
  REQUIRE(encode('1', "1", {.ctrl = true}) == "1");    // no control byte: types the text
}

TEST_CASE("key_encode: Alt puts an ESC before the key", "[keys]") {
  REQUIRE(encode('x', "x", {.alt = true}) == "\033x");
  REQUIRE(encode('c', "\x03", {.ctrl = true, .alt = true}) == "\x1b\x03");
  REQUIRE(encode(kReturn, "\r", {.alt = true}) == "\x1b\r");
  REQUIRE(encode(kBackSpace, "\b", {.alt = true}) == "\x1b\x7f");
}

TEST_CASE("key_encode: arrows, Home and End follow DECCKM", "[keys]") {
  REQUIRE(encode(kUp) == "\x1b[A");
  REQUIRE(encode(kDown) == "\x1b[B");
  REQUIRE(encode(kRight) == "\x1b[C");
  REQUIRE(encode(kLeft) == "\x1b[D");
  REQUIRE(encode(kHome) == "\x1b[H");
  REQUIRE(encode(kEnd) == "\x1b[F");
  REQUIRE(encode(kUp, {}, {}, true) == "\x1bOA");
  REQUIRE(encode(kLeft, {}, {}, true) == "\x1bOD");
  REQUIRE(encode(kHome, {}, {}, true) == "\x1bOH");
  REQUIRE(encode(kEnd, {}, {}, true) == "\x1bOF");
}

TEST_CASE("key_encode: modifiers use the CSI 1 ; m form, also in application mode", "[keys]") {
  REQUIRE(encode(kUp, {}, {.shift = true}) == "\x1b[1;2A");
  REQUIRE(encode(kRight, {}, {.alt = true}) == "\x1b[1;3C");
  REQUIRE(encode(kLeft, {}, {.ctrl = true}) == "\x1b[1;5D");
  REQUIRE(encode(kDown, {}, {.shift = true, .ctrl = true, .alt = true}) == "\x1b[1;8B");
  REQUIRE(encode(kLeft, {}, {.ctrl = true}, true) == "\x1b[1;5D");
  REQUIRE(encode(kEnd, {}, {.shift = true}) == "\x1b[1;2F");
}

TEST_CASE("key_encode: Insert, Delete, PageUp and PageDown", "[keys]") {
  REQUIRE(encode(kInsert) == "\x1b[2~");
  REQUIRE(encode(kDelete, "\x7f") == "\x1b[3~");
  REQUIRE(encode(kPageUp) == "\x1b[5~");
  REQUIRE(encode(kPageDown) == "\x1b[6~");
  REQUIRE(encode(kDelete, {}, {.ctrl = true}) == "\x1b[3;5~");
  REQUIRE(encode(kPageUp, {}, {.shift = true}, true) == "\x1b[5;2~");
}

TEST_CASE("key_encode: function keys", "[keys]") {
  REQUIRE(encode(kF1) == "\x1bOP");
  REQUIRE(encode(kF1 + 1) == "\x1bOQ");
  REQUIRE(encode(kF1 + 2) == "\x1bOR");
  REQUIRE(encode(kF4) == "\x1bOS");
  REQUIRE(encode(kF5) == "\x1b[15~");
  REQUIRE(encode(kF5 + 1) == "\x1b[17~");
  REQUIRE(encode(kF5 + 2) == "\x1b[18~");
  REQUIRE(encode(kF5 + 3) == "\x1b[19~");
  REQUIRE(encode(kF5 + 4) == "\x1b[20~");
  REQUIRE(encode(kF5 + 5) == "\x1b[21~");
  REQUIRE(encode(kF5 + 6) == "\x1b[23~");
  REQUIRE(encode(kF12) == "\x1b[24~");
  REQUIRE(encode(kF1, {}, {.shift = true}) == "\x1b[1;2P");
  REQUIRE(encode(kF12, {}, {.ctrl = true}) == "\x1b[24;5~");
  REQUIRE(encode(kF12 + 1).empty());    // F13 is not mapped
}

TEST_CASE("key_encode: keys that type nothing give no bytes", "[keys]") {
  REQUIRE(encode(kShiftL).empty());
  REQUIRE(encode(0).empty());
  REQUIRE(encode(0xffe3, {}, {.ctrl = true}).empty());    // Control_L alone
}

TEST_CASE("key_encode: a buffer that is too small writes nothing", "[keys]") {
  std::array<char, st::kKeyBytesMax - 1> small{};
  const st::KeyInput key{.keysym = 'a', .text = "a"};
  REQUIRE(st::key_encode(key, false, small) == 0);
  REQUIRE(st::key_encode(key, false, std::span<char>{}) == 0);
}
