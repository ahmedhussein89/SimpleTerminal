#pragma once

// Keyboard input to the bytes a program reads from the pty: a pure function, so it is
// tested without a window. xterm conventions: Enter = CR, Backspace = DEL, Ctrl+letter =
// control byte, Alt = ESC prefix, cursor and function keys as CSI / SS3 sequences with
// the modifier parameter 1 + shift + 2 * alt + 4 * ctrl.

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace st {

// Most bytes key_encode writes: ESC plus 16 bytes of text is the longest case.
inline constexpr std::size_t kKeyBytesMax = 32;

// Keysyms are X11 / xkbcommon values (0xff0d = Return, 0xff52 = Up, ...). A platform
// that has no keysyms (Win32) translates its virtual keys to the same numbers.
struct KeyInput {
  std::uint32_t keysym = 0;
  bool shift = false;
  bool ctrl = false;
  bool alt = false;
  std::string_view text;    // what the key types as UTF-8 under the current layout; may be empty
};

// Writes the bytes for one key press into `out` (needs kKeyBytesMax bytes; less gives 0)
// and returns how many. 0 means the key sends nothing (a bare modifier, for example).
// `app_cursor` is DECCKM (Terminal::modes.app_cursor_keys): arrows, Home and End then
// use SS3 (ESC O x) instead of CSI (ESC [ x) when no modifier is held.
[[nodiscard]] std::size_t key_encode(const KeyInput& key, bool app_cursor, std::span<char> out) noexcept;

}    // namespace st
