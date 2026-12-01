#include "app/headless_run.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <limits>

#include "core/arena.hpp"
#include "core/cell.hpp"
#include "core/grid_dump.hpp"
#include "core/terminal.hpp"
#include "platform/pty.hpp"

namespace st {

namespace {

constexpr std::size_t kBaseBytes = std::size_t{4} << 20U;          // style table is about 1 MB, plus slack
constexpr std::size_t kReadBufBytes = std::size_t{64} << 10U;      // one pty read
constexpr std::size_t kGridSlackBytes = std::size_t{64} << 10U;    // row maps, dirty flags, tab stops
constexpr std::size_t kGridCount = 2;                              // main and alternate screen
constexpr int kRetryWriteMs = 5;                                   // wait between retries of a full pty
constexpr int kReapMinMs = 1000;                                   // time to reap a child that closed the pty

// Terminal state, parser and read buffer of one run. About 5 KB; the big parts are in the arena.
struct Session {
  Arena arena{};
  Terminal term{};
  Parser parser{};
  std::span<std::byte> read_buf;
};

// Bytes waiting to be written to the child: the configured input, then terminal replies.
struct Outbound {
  std::span<const std::byte> input;
  std::array<std::byte, kReplyMax> reply{};
  std::size_t reply_len = 0;
};

[[nodiscard]] std::expected<void, std::error_code> session_init(Session& sess,
                                                                const HeadlessConfig& config,
                                                                std::span<std::byte> block) noexcept {
  arena_init(sess.arena, block);
  if(auto res = terminal_init(sess.term, sess.arena, config.rows, config.cols, config.scrollback_lines); !res) {
    return std::unexpected(res.error());
  }
  return {};
}

[[nodiscard]] std::expected<void, std::error_code> session_alloc_read_buf(Session& sess) noexcept {
  const auto buf = arena_alloc_array<std::byte>(sess.arena, kReadBufBytes);
  if(!buf) {
    return std::unexpected(buf.error());
  }
  sess.read_buf = *buf;
  return {};
}

HeadlessResult session_finish(Session& sess, std::span<char> dump_out) noexcept {
  HeadlessResult res;
  res.dump_len = grid_dump_text(terminal_grid(sess.term), dump_out);
  res.cursor_row = sess.term.cursor_row;
  res.cursor_col = sess.term.cursor_col;
  return res;
}

[[nodiscard]] bool is_again(const std::error_code& err) noexcept {
  return err == std::errc::resource_unavailable_try_again;
}

// Writes as much of `pending` as the pty takes. A full pty keeps the rest for later;
// any other error (the child is gone) drops it.
void flush_bytes(Pty& pty, std::span<const std::byte>& pending) noexcept {
  while(!pending.empty()) {
    const auto written = pty_write(pty, pending);
    if(!written) {
      if(!is_again(written.error())) {
        pending = {};
      }
      return;
    }
    pending = pending.subspan(*written);
  }
}

[[nodiscard]] bool outbound_pending(const Outbound& out) noexcept {
  return !out.input.empty() || out.reply_len != 0;
}

void outbound_flush(Pty& pty, Outbound& out) noexcept {
  flush_bytes(pty, out.input);
  if(!out.input.empty() || out.reply_len == 0) {
    return;
  }
  std::span<const std::byte> rest = std::span(out.reply).first(out.reply_len);
  flush_bytes(pty, rest);
  std::ranges::copy(rest, out.reply.begin());
  out.reply_len = rest.size();
}

// Queues the terminal's reply; returns false (reply lost) if it does not fit.
[[nodiscard]] bool outbound_queue_reply(Outbound& out, std::span<const char> reply) noexcept {
  if(reply.empty()) {
    return true;
  }
  if(reply.size() > out.reply.size() - out.reply_len) {
    return false;
  }
  const auto bytes = std::as_bytes(reply);
  std::ranges::copy(bytes, std::span(out.reply).subspan(out.reply_len).begin());
  out.reply_len += bytes.size();
  return true;
}

void record_bytes(const HeadlessConfig& config, HeadlessResult& res, std::span<const std::byte> bytes) noexcept {
  if(config.record.empty()) {
    return;    // not recording
  }
  const std::size_t room = config.record.size() - res.record_len;
  const std::size_t take = std::min(room, bytes.size());
  std::ranges::copy(bytes.first(take), config.record.subspan(res.record_len).begin());
  res.record_len += take;
  res.record_truncated = res.record_truncated || take < bytes.size();
}

using Clock = std::chrono::steady_clock;

[[nodiscard]] int remaining_ms(Clock::time_point deadline) noexcept {
  const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
  return static_cast<int>(std::clamp<std::int64_t>(left, 0, std::numeric_limits<int>::max()));
}

// Reads output until end of file or the deadline. Sets `res.timed_out` on a timeout.
[[nodiscard]] std::expected<void, std::error_code> pump(
    Session& sess, Pty& pty, const HeadlessConfig& config, Clock::time_point deadline, HeadlessResult& res) {
  Outbound out;
  out.input = config.input;
  while(true) {
    outbound_flush(pty, out);
    const int left = remaining_ms(deadline);
    if(left == 0) {
      res.timed_out = true;
      return {};
    }
    const auto ready = pty_wait_readable(pty, outbound_pending(out) ? std::min(left, kRetryWriteMs) : left);
    if(!ready) {
      return std::unexpected(ready.error());
    }
    if(!*ready) {
      continue;
    }
    const auto count = pty_read(pty, sess.read_buf);
    if(!count) {
      if(is_again(count.error())) {
        continue;
      }
      return std::unexpected(count.error());
    }
    if(*count == 0) {
      return {};    // end of file
    }
    const std::span<const std::byte> bytes = std::span<const std::byte>(sess.read_buf).first(*count);
    record_bytes(config, res, bytes);
    terminal_feed(sess.term, sess.parser, bytes);
    if(!outbound_queue_reply(out, terminal_take_reply(sess.term))) {
      ++res.replies_dropped;
    }
  }
}

}    // namespace

std::expected<std::size_t, std::error_code> headless_arena_bytes(std::uint16_t cols,
                                                                 std::uint16_t rows,
                                                                 std::uint32_t scrollback_lines) noexcept {
  // Fits in 64 bits: cols < 2^16, rows < 2^16, scrollback_lines < 2^32, cell size 8.
  const std::uint64_t cells = ((kGridCount * std::uint64_t{rows}) + scrollback_lines) * cols;
  const std::uint64_t total = std::uint64_t{kBaseBytes} + kReadBufBytes + kGridSlackBytes + (cells * sizeof(Cell));
  if(total > std::numeric_limits<std::size_t>::max()) {
    return std::unexpected(std::make_error_code(std::errc::value_too_large));
  }
  return static_cast<std::size_t>(total);
}

std::expected<HeadlessResult, std::error_code> headless_run(const HeadlessConfig& config,
                                                            std::span<std::byte> arena_block,
                                                            std::span<char> dump_out) {
  if(config.timeout_ms < 0) {
    return std::unexpected(std::make_error_code(std::errc::invalid_argument));
  }
  const Clock::time_point deadline = Clock::now() + std::chrono::milliseconds(config.timeout_ms);

  Session sess;
  if(auto res = session_init(sess, config, arena_block); !res) {
    return std::unexpected(res.error());
  }
  if(auto res = session_alloc_read_buf(sess); !res) {
    return std::unexpected(res.error());
  }

  PtyConfig pty_cfg;
  pty_cfg.cols = config.cols;
  pty_cfg.rows = config.rows;
  if(!config.argv.empty()) {
    pty_cfg.shell = config.argv.front();
    pty_cfg.args = config.argv.subspan(1);
  }
  Pty pty;
  if(auto res = pty_spawn(pty, pty_cfg); !res) {
    return std::unexpected(res.error());
  }

  HeadlessResult res;
  if(auto pumped = pump(sess, pty, config, deadline, res); !pumped) {
    return std::unexpected(pumped.error());
  }
  if(!res.timed_out) {
    const auto code = pty_wait_child(pty, std::max(remaining_ms(deadline), kReapMinMs));
    if(code) {
      res.exit_code = *code;
    } else if(code.error() == std::errc::timed_out) {
      res.timed_out = true;
    } else {
      return std::unexpected(code.error());
    }
  }
  pty_close(pty);    // kills the child if it is still running (timeout)

  const HeadlessResult dumped = session_finish(sess, dump_out);
  res.dump_len = dumped.dump_len;
  res.cursor_row = dumped.cursor_row;
  res.cursor_col = dumped.cursor_col;
  return res;
}

std::expected<HeadlessResult, std::error_code> headless_replay(const HeadlessConfig& config,
                                                               std::span<const std::byte> bytes,
                                                               std::span<std::byte> arena_block,
                                                               std::span<char> dump_out) {
  Session sess;
  if(auto res = session_init(sess, config, arena_block); !res) {
    return std::unexpected(res.error());
  }
  terminal_feed(sess.term, sess.parser, bytes);
  return session_finish(sess, dump_out);
}

}    // namespace st
