#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>
#include <system_error>

namespace st {

// Same header on every OS; implemented in linux/pty_linux.cpp and win32/pty_win32.cpp.

inline constexpr std::uintptr_t kPtyInvalidHandle = ~std::uintptr_t{0};
inline constexpr std::uint16_t kPtyDefaultCols = 80;
inline constexpr std::uint16_t kPtyDefaultRows = 24;

struct PtyConfig {
  // Program to run. Empty means the user's shell ($SHELL, else /bin/sh).
  // A name without '/' is looked up in PATH.
  std::string_view shell;
  // Arguments after argv[0] (which is `shell`). At most 31 args; all strings
  // together must fit in 4 KiB.
  std::span<const std::string_view> args;
  std::uint16_t cols = kPtyDefaultCols;
  std::uint16_t rows = kPtyDefaultRows;
};

// Owns the pty and the child process. Linux: handles[0] = master fd,
// handles[1] = epoll fd, handles[2] = wake-up eventfd. The destructor kills and reaps a still-running child.
struct Pty {
  std::array<std::uintptr_t, 4> handles{kPtyInvalidHandle, kPtyInvalidHandle, kPtyInvalidHandle, kPtyInvalidHandle};
  int child_pid = -1;

  Pty() = default;
  ~Pty();
  Pty(const Pty&) = delete;
  Pty& operator=(const Pty&) = delete;
  Pty(Pty&&) = delete;
  Pty& operator=(Pty&&) = delete;
};

// Starts `cfg.shell` in a new pty with TERM=xterm-256color. A program that cannot be
// executed shows up as exit code 127 from pty_wait_child, not as an error here.
// Closes `out` first if it is already open.
[[nodiscard]] std::expected<void, std::error_code> pty_spawn(Pty& out, const PtyConfig& cfg);

// Non-blocking. Returns bytes read, or 0 at end of file (child closed the pty).
// No data yet is std::errc::resource_unavailable_try_again. `buf` must not be empty.
[[nodiscard]] std::expected<std::size_t, std::error_code> pty_read(Pty& pty, std::span<std::byte> buf);

// Non-blocking. Returns bytes written (may be partial); a full pty buffer is
// std::errc::resource_unavailable_try_again.
[[nodiscard]] std::expected<std::size_t, std::error_code> pty_write(Pty& pty, std::span<const std::byte> buf);

// The child sees the new size and gets SIGWINCH.
[[nodiscard]] std::expected<void, std::error_code> pty_resize(Pty& pty, std::uint16_t cols, std::uint16_t rows);

// Waits until pty_read would not block (data or end of file). timeout_ms < 0 waits
// forever. Returns false on timeout, when interrupted by a signal, or when pty_wake was
// called (the wake is consumed). If data and a wake arrive together it returns true and
// the wake stays pending, so the next wait returns false at once.
[[nodiscard]] std::expected<bool, std::error_code> pty_wait_readable(Pty& pty, int timeout_ms);

// Makes a pty_wait_readable that is blocked in another thread (or the next one) return false.
// Safe to call from any thread while the pty is open. To stop an IO thread: set an atomic
// flag, call pty_wake, and have the thread check the flag whenever the wait returns.
[[nodiscard]] std::expected<void, std::error_code> pty_wake(Pty& pty) noexcept;

// The descriptor that becomes readable when pty_read would not block (data or end of
// file), to poll it next to other descriptors; -1 if the pty is closed. Linux only for now:
// the ConPTY backend has no such descriptor (it reads on an IO thread).
[[nodiscard]] int pty_event_fd(const Pty& pty) noexcept;

// Waits for the child to exit and reaps it. Returns the exit code, or 128 + signal if it
// was killed by a signal. timeout_ms < 0 waits forever; on timeout returns
// std::errc::timed_out. After success the child is gone: a second call returns
// std::errc::no_child_process.
[[nodiscard]] std::expected<int, std::error_code> pty_wait_child(Pty& pty, int timeout_ms);

// Closes the pty and, if the child has not been reaped, kills it (SIGKILL) and reaps it.
// Safe to call twice. The destructor calls it.
void pty_close(Pty& pty) noexcept;

}    // namespace st
