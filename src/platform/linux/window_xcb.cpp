#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <string_view>

#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>
#include <xcb/xcb.h>
#include <xkbcommon/xkbcommon-x11.h>
#include <xkbcommon/xkbcommon.h>

#include "platform/log.hpp"
#include "platform/window.hpp"

namespace st {

namespace {

constexpr std::size_t kConnectionIndex = 0;
constexpr std::size_t kWindowIndex = 1;
constexpr std::size_t kScreenIndex = 2;
constexpr std::size_t kDeleteAtomIndex = 3;
constexpr std::size_t kXkbContextIndex = 4;
constexpr std::size_t kXkbKeymapIndex = 5;
constexpr std::size_t kXkbStateIndex = 6;
constexpr std::size_t kWakeIndex = 7;

// Bits of xcb_key_press_event_t::state.
constexpr std::uint32_t kStateShift = 1U << 0U;
constexpr std::uint32_t kStateControl = 1U << 2U;
constexpr std::uint32_t kStateAlt = 1U << 3U;    // Mod1
constexpr std::uint32_t kStateModsMask = 0xffU;
constexpr std::uint32_t kStateGroupShift = 13;
constexpr std::uint32_t kStateGroupMask = 3;

constexpr std::uint32_t kFormat8 = 8;
constexpr std::uint32_t kFormat32 = 32;
constexpr std::uint8_t kEventTypeMask = 0x7f;    // bit 7 marks events sent by SendEvent

[[nodiscard]] xcb_connection_t* connection_of(const Window& win) {
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast, performance-no-int-to-ptr)
  return reinterpret_cast<xcb_connection_t*>(win.handles.at(kConnectionIndex));
}

template <typename T>
[[nodiscard]] T* xkb_object(const Window& win, std::size_t index) {
  const std::uintptr_t handle = win.handles.at(index);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast, performance-no-int-to-ptr)
  return handle == kWindowInvalidHandle ? nullptr : reinterpret_cast<T*>(handle);
}

[[nodiscard]] xcb_window_t window_id_of(const Window& win) {
  return static_cast<xcb_window_t>(win.handles.at(kWindowIndex));
}

// xcb hands out malloc'd replies and events that the caller must free(). This is
// allocation demanded by a system library API (CLAUDE.md exception), not our own.
void release(void* xcb_owned) noexcept {
  // NOLINTNEXTLINE(cppcoreguidelines-owning-memory, cppcoreguidelines-no-malloc)
  std::free(xcb_owned);    // st-allow-banned: xcb requires free() on its replies
}

[[nodiscard]] xcb_atom_t intern_atom(xcb_connection_t* conn, std::string_view name) {
  const xcb_intern_atom_cookie_t cookie = xcb_intern_atom(conn, 0, static_cast<std::uint16_t>(name.size()), name.data());
  xcb_intern_atom_reply_t* reply = xcb_intern_atom_reply(conn, cookie, nullptr);
  if(reply == nullptr) {
    return XCB_ATOM_NONE;
  }
  const xcb_atom_t atom = reply->atom;
  release(reply);
  return atom;
}

void set_text_property(xcb_connection_t* conn, xcb_window_t win, xcb_atom_t property, xcb_atom_t type, std::string_view text) {
  xcb_change_property(
      conn, XCB_PROP_MODE_REPLACE, win, property, type, kFormat8, static_cast<std::uint32_t>(text.size()), text.data());
}

[[nodiscard]] std::error_code connection_error() {
  return std::make_error_code(std::errc::connection_reset);
}

// Fills a Key event from a key press, using the xkb state of the window. The modifier and
// group bits of the event itself are loaded into the state first, so a missed key release
// (focus lost while a modifier was held) cannot leave a modifier stuck.
[[nodiscard]] bool translate_key(const Window& win, const xcb_key_press_event_t& press, Event& out) {
  auto* state = xkb_object<xkb_state>(win, kXkbStateIndex);
  if(state == nullptr) {
    return false;
  }
  const std::uint32_t group = (static_cast<std::uint32_t>(press.state) >> kStateGroupShift) & kStateGroupMask;
  xkb_state_update_mask(state, press.state & kStateModsMask, 0, 0, 0, 0, group);

  const xkb_keycode_t code = press.detail;
  out = Event{.kind = EventKind::Key};
  out.keysym = xkb_state_key_get_one_sym(state, code);
  if((press.state & kStateShift) != 0) {
    out.mods |= kKeyModShift;
  }
  if((press.state & kStateControl) != 0) {
    out.mods |= kKeyModCtrl;
  }
  if((press.state & kStateAlt) != 0) {
    out.mods |= kKeyModAlt;
  }
  // The buffer holds the text and a NUL; a longer text is cut.
  std::array<char, kKeyTextMax + 1> text{};
  const int needed = xkb_state_key_get_utf8(state, code, text.data(), text.size());
  const std::size_t len = needed > 0 ? std::min(static_cast<std::size_t>(needed), kKeyTextMax) : 0;
  std::copy_n(text.begin(), len, out.text.begin());
  out.text_len = static_cast<std::uint8_t>(len);
  return out.keysym != XKB_KEY_NoSymbol || len != 0;
}

// Translates one xcb event. Returns true and fills `out` if it is one we report.
// `expose_pending` merges a burst of Expose events into one.
[[nodiscard]] bool translate(Window& win, const xcb_generic_event_t& raw, bool& expose_pending, Event& out) {
  switch(raw.response_type & kEventTypeMask) {
  case XCB_EXPOSE: {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    const auto& expose = reinterpret_cast<const xcb_expose_event_t&>(raw);
    if(expose.count != 0 || expose_pending) {
      return false;
    }
    expose_pending = true;
    out = Event{.kind = EventKind::Expose};
    return true;
  }
  case XCB_CONFIGURE_NOTIFY: {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    const auto& configure = reinterpret_cast<const xcb_configure_notify_event_t&>(raw);
    const std::int32_t width = configure.width;
    const std::int32_t height = configure.height;
    if(width == win.width && height == win.height) {
      return false;    // a move, not a resize
    }
    win.width = width;
    win.height = height;
    out = Event{.kind = EventKind::Resize, .width = width, .height = height};
    return true;
  }
  case XCB_KEY_PRESS:
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    return translate_key(win, reinterpret_cast<const xcb_key_press_event_t&>(raw), out);
  case XCB_CLIENT_MESSAGE: {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    const auto& message = reinterpret_cast<const xcb_client_message_event_t&>(raw);
    if(message.format != kFormat32 || message.data.data32[0] != win.handles.at(kDeleteAtomIndex)) {
      return false;
    }
    out = Event{.kind = EventKind::Close};
    return true;
  }
  default:
    return false;    // includes X errors (response_type 0)
  }
}

// Moves queued xcb events that we report into `out`; returns how many.
[[nodiscard]] std::size_t drain_events(Window& win, std::span<Event> out, bool& expose_pending) {
  xcb_connection_t* conn = connection_of(win);
  std::size_t count = 0;
  while(count < out.size()) {
    xcb_generic_event_t* raw = xcb_poll_for_event(conn);
    if(raw == nullptr) {
      break;
    }
    if(translate(win, *raw, expose_pending, out.subspan(count).front())) {
      ++count;
    }
    release(raw);
  }
  return count;
}

// Waits until the connection socket is readable. False on timeout, signal or wake-up (the
// wake-up is consumed).
[[nodiscard]] std::expected<bool, std::error_code> wait_readable(const Window& win, xcb_connection_t* conn, int wait_ms) {
  const int wake_fd = static_cast<int>(win.handles.at(kWakeIndex));
  std::array<pollfd, 2> fds{};
  fds.at(0) = {.fd = xcb_get_file_descriptor(conn), .events = POLLIN, .revents = 0};
  fds.at(1) = {.fd = wake_fd, .events = POLLIN, .revents = 0};
  const int ready = poll(fds.data(), fds.size(), wait_ms);
  if(ready <= 0) {
    return false;
  }
  if((fds.at(0).revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
    return std::unexpected(connection_error());
  }
  if(fds.at(0).revents == 0) {    // only the wake-up fd fired
    std::uint64_t counter = 0;
    [[maybe_unused]] const ssize_t got = read(wake_fd, &counter, sizeof(counter));
    return false;
  }
  return true;
}

// Loads the keyboard layout of the X server through the XKB extension into the xkb handles
// of `out`. Leaves them invalid (no Key events) if the server has no XKB.
void setup_keyboard(xcb_connection_t* conn, Window& out) {
  if(xkb_x11_setup_xkb_extension(conn, 1, 0, XKB_X11_SETUP_XKB_EXTENSION_NO_FLAGS, nullptr, nullptr, nullptr, nullptr) == 0) {
    ST_LOG_WARN("window: no XKB extension, keyboard input is off");
    return;
  }
  const std::int32_t device = xkb_x11_get_core_keyboard_device_id(conn);
  xkb_context* context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
  xkb_keymap* keymap = nullptr;
  const xkb_state* state = nullptr;
  if(device >= 0 && context != nullptr) {
    keymap = xkb_x11_keymap_new_from_device(context, conn, device, XKB_KEYMAP_COMPILE_NO_FLAGS);
  }
  if(keymap != nullptr) {
    state = xkb_state_new(keymap);
  }
  if(state == nullptr) {
    ST_LOG_WARN("window: cannot load the keyboard layout, keyboard input is off");
    xkb_keymap_unref(keymap);
    xkb_context_unref(context);
    return;
  }
  // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast)
  out.handles.at(kXkbContextIndex) = reinterpret_cast<std::uintptr_t>(context);
  out.handles.at(kXkbKeymapIndex) = reinterpret_cast<std::uintptr_t>(keymap);
  out.handles.at(kXkbStateIndex) = reinterpret_cast<std::uintptr_t>(state);
  // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
}

}    // namespace

Window::~Window() {
  window_close(*this);
}

std::expected<void, std::error_code> window_create(Window& out, std::string_view title, std::int32_t width, std::int32_t height) {
  window_close(out);
  if(width <= 0 || height <= 0 || width > UINT16_MAX || height > UINT16_MAX) {
    return std::unexpected(std::make_error_code(std::errc::invalid_argument));
  }

  int screen_number = 0;
  xcb_connection_t* conn = xcb_connect(nullptr, &screen_number);
  if(xcb_connection_has_error(conn) != 0) {
    xcb_disconnect(conn);
    return std::unexpected(std::make_error_code(std::errc::connection_refused));
  }

  xcb_screen_iterator_t screens = xcb_setup_roots_iterator(xcb_get_setup(conn));
  for(int index = 0; index < screen_number && screens.rem > 0; ++index) {
    xcb_screen_next(&screens);
  }
  if(screens.rem == 0) {
    xcb_disconnect(conn);
    return std::unexpected(std::make_error_code(std::errc::connection_refused));
  }
  const xcb_screen_t& screen = *screens.data;

  const xcb_window_t win_id = xcb_generate_id(conn);
  const std::uint32_t mask = XCB_CW_BACK_PIXEL | XCB_CW_EVENT_MASK;
  const std::array<std::uint32_t, 2> values{
      screen.black_pixel, XCB_EVENT_MASK_EXPOSURE | XCB_EVENT_MASK_STRUCTURE_NOTIFY | XCB_EVENT_MASK_KEY_PRESS};
  xcb_create_window(conn,
                    XCB_COPY_FROM_PARENT,
                    win_id,
                    screen.root,
                    0,
                    0,
                    static_cast<std::uint16_t>(width),
                    static_cast<std::uint16_t>(height),
                    0,
                    XCB_WINDOW_CLASS_INPUT_OUTPUT,
                    screen.root_visual,
                    mask,
                    values.data());

  set_text_property(conn, win_id, XCB_ATOM_WM_NAME, XCB_ATOM_STRING, title);
  const xcb_atom_t utf8_string = intern_atom(conn, "UTF8_STRING");
  const xcb_atom_t net_wm_name = intern_atom(conn, "_NET_WM_NAME");
  if(utf8_string != XCB_ATOM_NONE && net_wm_name != XCB_ATOM_NONE) {
    set_text_property(conn, win_id, net_wm_name, utf8_string, title);
  }

  // Ask the window manager to send a message instead of killing the connection on close.
  const xcb_atom_t protocols = intern_atom(conn, "WM_PROTOCOLS");
  const xcb_atom_t delete_window = intern_atom(conn, "WM_DELETE_WINDOW");
  if(protocols != XCB_ATOM_NONE && delete_window != XCB_ATOM_NONE) {
    xcb_change_property(conn, XCB_PROP_MODE_REPLACE, win_id, protocols, XCB_ATOM_ATOM, kFormat32, 1, &delete_window);
  }

  xcb_map_window(conn, win_id);
  if(xcb_flush(conn) <= 0 || xcb_connection_has_error(conn) != 0) {
    xcb_disconnect(conn);
    return std::unexpected(connection_error());
  }

  out.handles.at(kConnectionIndex) = reinterpret_cast<std::uintptr_t>(conn);    // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
  out.handles.at(kWindowIndex) = win_id;
  out.handles.at(kScreenIndex) = static_cast<std::uintptr_t>(screen_number);
  out.handles.at(kDeleteAtomIndex) = delete_window;
  const int wake = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  if(wake < 0) {
    const std::error_code err(errno, std::generic_category());
    window_close(out);
    return std::unexpected(err);
  }
  out.handles.at(kWakeIndex) = static_cast<std::uintptr_t>(wake);
  out.width = width;
  out.height = height;
  setup_keyboard(conn, out);
  return {};
}

std::expected<std::size_t, std::error_code> window_wait_events(Window& win, std::span<Event> out, int timeout_ms) {
  if(out.empty() || win.handles.at(kConnectionIndex) == kWindowInvalidHandle) {
    return std::unexpected(std::make_error_code(std::errc::invalid_argument));
  }
  xcb_connection_t* conn = connection_of(win);
  using Clock = std::chrono::steady_clock;
  const Clock::time_point deadline = Clock::now() + std::chrono::milliseconds(timeout_ms < 0 ? 0 : timeout_ms);

  std::size_t count = 0;
  bool expose_pending = false;
  while(true) {
    xcb_flush(conn);
    count += drain_events(win, out.subspan(count), expose_pending);
    if(xcb_connection_has_error(conn) != 0) {
      return std::unexpected(connection_error());
    }
    if(count > 0 || timeout_ms == 0) {
      return count;
    }

    int wait_ms = -1;
    if(timeout_ms > 0) {
      const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
      if(left.count() <= 0) {
        return count;
      }
      wait_ms = static_cast<int>(left.count());
    }
    const auto readable = wait_readable(win, conn, wait_ms);
    if(!readable) {
      return std::unexpected(readable.error());
    }
    if(!*readable) {
      return count;
    }
  }
}

std::expected<void, std::error_code> window_wake(Window& win) noexcept {
  const std::uint64_t one = 1;
  if(write(static_cast<int>(win.handles.at(kWakeIndex)), &one, sizeof(one)) < 0) {
    return std::unexpected(std::error_code(errno, std::generic_category()));
  }
  return {};
}

int window_event_fd(const Window& win) noexcept {
  if(win.handles.at(kConnectionIndex) == kWindowInvalidHandle) {
    return -1;
  }
  return xcb_get_file_descriptor(connection_of(win));
}

void window_close(Window& win) noexcept {
  xkb_state_unref(xkb_object<xkb_state>(win, kXkbStateIndex));
  xkb_keymap_unref(xkb_object<xkb_keymap>(win, kXkbKeymapIndex));
  xkb_context_unref(xkb_object<xkb_context>(win, kXkbContextIndex));
  if(win.handles.at(kWakeIndex) != kWindowInvalidHandle) {
    close(static_cast<int>(win.handles.at(kWakeIndex)));
  }
  if(win.handles.at(kConnectionIndex) != kWindowInvalidHandle) {
    xcb_connection_t* conn = connection_of(win);
    xcb_destroy_window(conn, window_id_of(win));
    xcb_flush(conn);
    xcb_disconnect(conn);
  }
  win.handles = window_no_handles();
  win.width = 0;
  win.height = 0;
}

}    // namespace st
