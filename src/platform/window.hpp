#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>
#include <system_error>

namespace st {

// Same header on every OS; implemented in linux/window_xcb.cpp (X11 via xcb) and
// win32/window_win32.cpp. Window calls must come from the thread that created the window.

inline constexpr std::uintptr_t kWindowInvalidHandle = ~std::uintptr_t{0};

enum class EventKind : std::uint8_t {
  Expose,    // part of the window needs a redraw
  Resize,    // client area is now `width` x `height` pixels
  Close,     // the user asked to close the window (close button, WM_DELETE_WINDOW)
  Key,       // a key was pressed (or auto-repeated): `keysym`, `mods`, `text`
};

// Modifier bits of Event::mods.
inline constexpr std::uint8_t kKeyModShift = 1;
inline constexpr std::uint8_t kKeyModCtrl = 2;
inline constexpr std::uint8_t kKeyModAlt = 4;

inline constexpr std::size_t kKeyTextMax = 16;

struct Event {
  EventKind kind = EventKind::Expose;
  std::int32_t width = 0;     // Resize
  std::int32_t height = 0;    // Resize
  // Key. `keysym` is an X11 keysym value (what the key means under the current layout, with
  // Shift and locks applied); `text` is the UTF-8 it types (Ctrl+C gives "\x03"), `text_len`
  // bytes of it, empty for keys that type nothing. Key releases are not reported.
  std::uint32_t keysym = 0;
  std::uint8_t mods = 0;
  std::uint8_t text_len = 0;
  std::array<char, kKeyTextMax> text{};
};

inline constexpr std::size_t kWindowHandleCount = 8;

[[nodiscard]] constexpr std::array<std::uintptr_t, kWindowHandleCount> window_no_handles() noexcept {
  std::array<std::uintptr_t, kWindowHandleCount> none{};
  none.fill(kWindowInvalidHandle);
  return none;
}

// Owns the window and its connection to the window system. The GPU backend of the same
// OS reads `handles` (see gpu.hpp). Linux: handles[0] = xcb_connection_t*,
// handles[1] = xcb_window_t, handles[2] = screen number, handles[3] = WM_DELETE_WINDOW atom,
// handles[4..6] = xkb_context*, xkb_keymap*, xkb_state* (keyboard; invalid when the X server
// has no XKB extension, then no Key events are reported), handles[7] = wake-up eventfd.
// `width` and `height` track the current client size in pixels.
struct Window {
  std::array<std::uintptr_t, kWindowHandleCount> handles = window_no_handles();
  std::int32_t width = 0;
  std::int32_t height = 0;

  Window() = default;
  ~Window();
  Window(const Window&) = delete;
  Window& operator=(const Window&) = delete;
  Window(Window&&) = delete;
  Window& operator=(Window&&) = delete;
};

// Opens a window of `width` x `height` pixels (both > 0) and maps it. Closes `out`
// first if it is already open. A failed connection is std::errc::connection_refused.
[[nodiscard]] std::expected<void, std::error_code> window_create(Window& out,
                                                                 std::string_view title,
                                                                 std::int32_t width,
                                                                 std::int32_t height);

// Fills `out` with pending events and returns how many. timeout_ms == 0 does not block;
// timeout_ms < 0 waits forever. Returns 0 on timeout, when interrupted by a signal, or when
// window_wake was called (the wake is consumed; it is only noticed when the call is about to
// block, so a wake sent while events are returned stays pending for the next call).
// Exposes are merged: a burst gives one Expose. A lost connection is
// std::errc::connection_reset. `out` must not be empty.
[[nodiscard]] std::expected<std::size_t, std::error_code> window_wait_events(Window& win, std::span<Event> out, int timeout_ms);

// Makes a window_wait_events that is blocked (or the next one that would block) return 0. The
// one window call that may come from any thread, while the window is open. The Win32 backend
// (Phase 4) must provide it with the same signature.
[[nodiscard]] std::expected<void, std::error_code> window_wake(Window& win) noexcept;

// The descriptor that becomes readable when window events may be waiting (to poll it next
// to other descriptors), or -1 if the window is closed. After it wakes, call
// window_wait_events with timeout_ms == 0 until it returns fewer events than `out` holds.
// Linux only for now: Win32 has no such descriptor and will need another way to wait.
[[nodiscard]] int window_event_fd(const Window& win) noexcept;

// Destroys the window and closes the connection. Safe to call twice. The destructor calls it.
void window_close(Window& win) noexcept;

}    // namespace st
