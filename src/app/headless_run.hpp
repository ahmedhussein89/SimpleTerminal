#pragma once

// Headless driver: runs a command in a pty, feeds its output to the VT parser and
// dumps the resulting grid as text (or replays a recorded byte stream without a
// pty). Used by the st_headless tool and by the golden tests. No OS calls here;
// the pty goes through platform/pty.hpp. Nothing is allocated: the caller passes
// the arena block (see headless_arena_bytes) and the output buffers.

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>
#include <system_error>

namespace st {

inline constexpr std::uint16_t kHeadlessDefaultCols = 80;
inline constexpr std::uint16_t kHeadlessDefaultRows = 24;
inline constexpr int kHeadlessDefaultTimeoutMs = 10000;

struct HeadlessConfig {
  // Program and its arguments; argv[0] is looked up in PATH when it has no '/'.
  // Empty means the user's shell. Ignored by headless_replay.
  std::span<const std::string_view> argv;
  std::uint16_t cols = kHeadlessDefaultCols;
  std::uint16_t rows = kHeadlessDefaultRows;
  std::uint32_t scrollback_lines = 0;
  int timeout_ms = kHeadlessDefaultTimeoutMs;    // total wall time for headless_run, >= 0
  // Written to the child right after it starts (as if typed). Ignored by headless_replay.
  std::span<const std::byte> input;
  // Optional: receives a copy of the raw child output (a recording). Bytes that do
  // not fit are dropped and `record_truncated` is set. Ignored by headless_replay.
  std::span<std::byte> record;
};

struct HeadlessResult {
  std::size_t dump_len = 0;        // bytes written to `dump_out`; if it equals dump_out.size() the dump may be cut
  std::size_t record_len = 0;      // bytes written to `HeadlessConfig::record`
  std::uint32_t cursor_row = 0;    // 0-based
  std::uint32_t cursor_col = 0;    // 0-based
  int exit_code = -1;              // child exit code (128 + signal); -1 if never reaped
  bool timed_out = false;          // the child was killed because `timeout_ms` ran out
  bool record_truncated = false;
  std::uint32_t replies_dropped = 0;    // headless_run only: terminal replies lost (queue full)
};

// Bytes the arena block must have for a screen of this size (style table, grids,
// scrollback, read buffer). Fails with value_too_large on overflow.
[[nodiscard]] std::expected<std::size_t, std::error_code> headless_arena_bytes(std::uint16_t cols,
                                                                               std::uint16_t rows,
                                                                               std::uint32_t scrollback_lines) noexcept;

// Spawns the command, feeds its output to the terminal until the pty reaches end of
// file or `timeout_ms` passes, writes terminal replies (DA, DSR) back to the child,
// reaps the child and dumps the grid. Errors: invalid_argument (zero size),
// not_enough_memory (arena block too small), invalid_argument (negative timeout), or the pty error. A timeout is not an
// error: see `timed_out`.
[[nodiscard]] std::expected<HeadlessResult, std::error_code> headless_run(const HeadlessConfig& config,
                                                                          std::span<std::byte> arena_block,
                                                                          std::span<char> dump_out);

// Feeds `bytes` to a fresh terminal (cols, rows, scrollback_lines from `config`) and
// dumps the grid. Deterministic: no pty, no clock. Replies are discarded.
[[nodiscard]] std::expected<HeadlessResult, std::error_code> headless_replay(const HeadlessConfig& config,
                                                                             std::span<const std::byte> bytes,
                                                                             std::span<std::byte> arena_block,
                                                                             std::span<char> dump_out);

}    // namespace st
