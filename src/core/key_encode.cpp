#include "core/key_encode.hpp"

#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <span>
#include <string_view>

#include "core/span_at.hpp"

namespace st {

namespace {

// X11 keysym values (X11/keysymdef.h); core/ does not include X headers.
namespace keysym {
inline constexpr std::uint32_t kBackSpace = 0xff08;
inline constexpr std::uint32_t kTab = 0xff09;
inline constexpr std::uint32_t kReturn = 0xff0d;
inline constexpr std::uint32_t kEscape = 0xff1b;
inline constexpr std::uint32_t kHome = 0xff50;
inline constexpr std::uint32_t kLeft = 0xff51;
inline constexpr std::uint32_t kUp = 0xff52;
inline constexpr std::uint32_t kRight = 0xff53;
inline constexpr std::uint32_t kDown = 0xff54;
inline constexpr std::uint32_t kPageUp = 0xff55;
inline constexpr std::uint32_t kPageDown = 0xff56;
inline constexpr std::uint32_t kEnd = 0xff57;
inline constexpr std::uint32_t kInsert = 0xff63;
inline constexpr std::uint32_t kKpEnter = 0xff8d;
inline constexpr std::uint32_t kKpHome = 0xff95;    // keypad navigation keys (NumLock off)
inline constexpr std::uint32_t kKpLeft = 0xff96;
inline constexpr std::uint32_t kKpUp = 0xff97;
inline constexpr std::uint32_t kKpRight = 0xff98;
inline constexpr std::uint32_t kKpDown = 0xff99;
inline constexpr std::uint32_t kKpPageUp = 0xff9a;
inline constexpr std::uint32_t kKpPageDown = 0xff9b;
inline constexpr std::uint32_t kKpEnd = 0xff9c;
inline constexpr std::uint32_t kKpInsert = 0xff9e;
inline constexpr std::uint32_t kKpDelete = 0xff9f;
inline constexpr std::uint32_t kF1 = 0xffbe;
inline constexpr std::uint32_t kF12 = 0xffc9;
inline constexpr std::uint32_t kDelete = 0xffff;
inline constexpr std::uint32_t kIsoLeftTab = 0xfe20;    // Shift+Tab
}    // namespace keysym

constexpr char kEsc = '\x1b';
constexpr char kDel = '\x7f';
constexpr char kBackspaceCtrl = '\x08';
constexpr std::uint32_t kCtrlMask = 0x1f;
constexpr std::uint32_t kAsciiMax = 0x7f;
constexpr std::uint32_t kModBase = 1;    // modifier parameter with no modifier held
constexpr std::uint32_t kModShift = 1;
constexpr std::uint32_t kModAlt = 2;
constexpr std::uint32_t kModCtrl = 4;
constexpr std::size_t kDigitsMax = 10;    // digits of a uint32
constexpr std::uint32_t kTildeInsert = 2;
constexpr std::uint32_t kTildeDelete = 3;
constexpr std::uint32_t kTildePageUp = 5;
constexpr std::uint32_t kTildePageDown = 6;

// Bytes of one key, built left to right. Bytes past the end of `out` are dropped (cannot
// happen: key_encode checks for kKeyBytesMax room and no key writes that much).
struct Writer {
  std::span<char> out;
  std::size_t used = 0;
};

void put(Writer& dst, char chr) noexcept {
  if(dst.used < dst.out.size()) {
    span_at(dst.out, dst.used) = chr;
    ++dst.used;
  }
}

void put(Writer& dst, std::string_view text) noexcept {
  for(const char chr : text) {
    put(dst, chr);
  }
}

void put_number(Writer& dst, std::uint32_t value) noexcept {
  std::array<char, kDigitsMax> digits{};
  const auto res = std::to_chars(digits.data(), std::next(digits.data(), digits.size()), value);
  put(dst, std::string_view(digits.data(), static_cast<std::size_t>(res.ptr - digits.data())));
}

// Modifier parameter of the xterm sequences: 1 + shift + 2 alt + 4 ctrl (1 = none).
[[nodiscard]] std::uint32_t mod_param(const KeyInput& key) noexcept {
  return kModBase + (key.shift ? kModShift : 0) + (key.alt ? kModAlt : 0) + (key.ctrl ? kModCtrl : 0);
}

// ESC [ 1 ; m final (modified), ESC O final (SS3) or ESC [ final.
void put_final_key(Writer& dst, char final, std::uint32_t mods, bool ss3) noexcept {
  put(dst, kEsc);
  if(mods != kModBase) {
    put(dst, "[1;");
    put_number(dst, mods);
  } else {
    put(dst, ss3 ? 'O' : '[');
  }
  put(dst, final);
}

// ESC [ number ~ or ESC [ number ; m ~
void put_tilde_key(Writer& dst, std::uint32_t number, std::uint32_t mods) noexcept {
  put(dst, kEsc);
  put(dst, '[');
  put_number(dst, number);
  if(mods != kModBase) {
    put(dst, ';');
    put_number(dst, mods);
  }
  put(dst, '~');
}

// Function keys F1-F12: F1-F4 are SS3 P-S, the rest are CSI n ~.
void put_function_key(Writer& dst, std::uint32_t index, std::uint32_t mods) noexcept {
  constexpr std::size_t kSs3Keys = 4;
  constexpr std::array<std::uint32_t, 8> kTildeNumbers{15, 17, 18, 19, 20, 21, 23, 24};
  if(index < kSs3Keys) {
    put_final_key(dst, static_cast<char>('P' + index), mods, true);
  } else {
    put_tilde_key(dst, kTildeNumbers.at(index - kSs3Keys), mods);
  }
}

// Control byte for Ctrl + keysym, or -1 if the key has none.
[[nodiscard]] int ctrl_byte(std::uint32_t sym) noexcept {
  if(sym >= 'a' && sym <= 'z') {
    return static_cast<int>(sym & kCtrlMask);
  }
  if(sym >= 'A' && sym <= 'Z') {
    return static_cast<int>(sym & kCtrlMask);
  }
  if(sym >= '[' && sym <= '_') {
    return static_cast<int>(sym & kCtrlMask);    // ESC, FS, GS, RS, US
  }
  if(sym == '@' || sym == ' ') {
    return 0;
  }
  if(sym == '?') {
    return kDel;
  }
  return -1;
}

// Keys that have a fixed sequence. Returns false for everything else (typed text).
[[nodiscard]] bool put_special_key(Writer& dst, const KeyInput& key, bool app_cursor) noexcept {
  const std::uint32_t mods = mod_param(key);
  switch(key.keysym) {
  case keysym::kUp:
  case keysym::kKpUp:
    put_final_key(dst, 'A', mods, app_cursor);
    return true;
  case keysym::kDown:
  case keysym::kKpDown:
    put_final_key(dst, 'B', mods, app_cursor);
    return true;
  case keysym::kRight:
  case keysym::kKpRight:
    put_final_key(dst, 'C', mods, app_cursor);
    return true;
  case keysym::kLeft:
  case keysym::kKpLeft:
    put_final_key(dst, 'D', mods, app_cursor);
    return true;
  case keysym::kHome:
  case keysym::kKpHome:
    put_final_key(dst, 'H', mods, app_cursor);
    return true;
  case keysym::kEnd:
  case keysym::kKpEnd:
    put_final_key(dst, 'F', mods, app_cursor);
    return true;
  case keysym::kInsert:
  case keysym::kKpInsert:
    put_tilde_key(dst, kTildeInsert, mods);
    return true;
  case keysym::kDelete:
  case keysym::kKpDelete:
    put_tilde_key(dst, kTildeDelete, mods);
    return true;
  case keysym::kPageUp:
  case keysym::kKpPageUp:
    put_tilde_key(dst, kTildePageUp, mods);
    return true;
  case keysym::kPageDown:
  case keysym::kKpPageDown:
    put_tilde_key(dst, kTildePageDown, mods);
    return true;
  case keysym::kIsoLeftTab:
    put(dst, "\x1b[Z");
    return true;
  default:
    break;
  }
  if(key.keysym >= keysym::kF1 && key.keysym <= keysym::kF12) {
    put_function_key(dst, key.keysym - keysym::kF1, mods);
    return true;
  }
  return false;
}

// Keys that send one byte (Alt adds an ESC before it). Returns false for other keys.
[[nodiscard]] bool put_single_byte_key(Writer& dst, const KeyInput& key) noexcept {
  char byte = 0;
  switch(key.keysym) {
  case keysym::kReturn:
  case keysym::kKpEnter:
    byte = '\r';
    break;
  case keysym::kBackSpace:
    byte = key.ctrl ? kBackspaceCtrl : kDel;
    break;
  case keysym::kEscape:
    byte = kEsc;
    break;
  case keysym::kTab:
    if(key.shift) {
      put(dst, "\x1b[Z");
      return true;
    }
    byte = '\t';
    break;
  default:
    return false;
  }
  if(key.alt) {
    put(dst, kEsc);
  }
  put(dst, byte);
  return true;
}

}    // namespace

std::size_t key_encode(const KeyInput& key, bool app_cursor, std::span<char> out) noexcept {
  if(out.size() < kKeyBytesMax) {
    return 0;
  }
  Writer dst{.out = out};
  if(put_special_key(dst, key, app_cursor) || put_single_byte_key(dst, key)) {
    return dst.used;
  }
  if(key.ctrl && key.keysym <= kAsciiMax) {
    if(const int byte = ctrl_byte(key.keysym); byte >= 0) {
      if(key.alt) {
        put(dst, kEsc);
      }
      put(dst, static_cast<char>(byte));
      return dst.used;
    }
  }
  if(!key.text.empty()) {
    if(key.alt) {
      put(dst, kEsc);
    }
    put(dst, key.text.substr(0, kKeyBytesMax - 1));
  }
  return dst.used;
}

}    // namespace st
