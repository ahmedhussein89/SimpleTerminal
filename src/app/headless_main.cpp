// st_headless: runs a command in a pty (or replays a recording), feeds the output to the
// terminal model and prints the screen as text.
//
//   st_headless [--cols N] [--rows N] [--scrollback N] [--timeout-ms N] [--record FILE]
//               [--replay FILE] [--cursor] [--input STRING] [--] [cmd args...]
//
// --input understands \n \r \t \e and \\ . --cursor adds a last line "cursor: row,col"
// (0-based). Exit code: 0 ok, 1 usage or tool error, 3 the command timed out (the grid
// is still printed). The child's exit code is reported on stderr.

#include <array>
#include <cerrno>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <memory>
#include <span>
#include <string_view>
#include <system_error>
#include <utility>

#include <fcntl.h>
#include <unistd.h>

#include "app/headless_run.hpp"
#include "core/span_at.hpp"
#include "platform/log.hpp"
#include "platform/memory.hpp"

namespace {

constexpr int kExitOk = 0;
constexpr int kExitError = 1;
constexpr int kExitTimeout = 3;

constexpr std::size_t kMaxArgv = 32;    // program + 31 args (pty limit)
constexpr std::size_t kInputBytes = 4096;
constexpr std::size_t kRecordBytes = std::size_t{16} << 20U;    // largest recording or replay file
constexpr std::size_t kDumpBytes = std::size_t{8} << 20U;       // fits kMaxDim x kMaxDim cells
constexpr std::uint32_t kMaxDim = 1000;                         // cols and rows
constexpr std::uint32_t kMaxScrollback = 1U << 20U;
constexpr std::size_t kMaxArenaBytes = std::size_t{2} << 30U;
constexpr std::size_t kCursorLineBytes = 64;
constexpr mode_t kFileMode = 0644;

struct Options {
  std::uint32_t cols = st::kHeadlessDefaultCols;
  std::uint32_t rows = st::kHeadlessDefaultRows;
  std::uint32_t scrollback = 0;
  int timeout_ms = st::kHeadlessDefaultTimeoutMs;
  const char* record_path = nullptr;    // from argv, NUL-terminated
  const char* replay_path = nullptr;
  bool cursor = false;
  std::size_t input_len = 0;
  std::array<std::byte, kInputBytes> input{};
  std::array<std::string_view, kMaxArgv> argv{};
  std::size_t argc = 0;
};

// Large buffers live in static storage (zero pages cost nothing until touched).
struct Buffers {
  std::array<std::byte, kRecordBytes> record{};
  std::array<char, kDumpBytes> dump{};
};

Buffers& buffers() {
  static Buffers bufs;
  return bufs;
}

constexpr std::string_view kUsage =
    "usage: st_headless [--cols N] [--rows N] [--scrollback N] [--timeout-ms N] [--record FILE]\n"
    "                   [--replay FILE] [--cursor] [--input STRING] [--] [cmd args...]\n";

void fail(std::string_view what, std::string_view detail) {
  st::log_message(st::LogLevel::Error, "st_headless: {} {}", what, detail);
}

[[nodiscard]] bool parse_number(std::string_view text, std::uint32_t max, std::uint32_t& out) {
  std::uint32_t value = 0;
  const char* const last = std::to_address(text.end());
  const auto res = std::from_chars(std::to_address(text.begin()), last, value);
  if(res.ec != std::errc{} || res.ptr != last || value > max) {
    return false;
  }
  out = value;
  return true;
}

constexpr std::array<std::pair<char, char>, 5> kEscapes{{{'n', '\n'}, {'r', '\r'}, {'t', '\t'}, {'e', '\033'}, {'\\', '\\'}}};

// The byte for the escape "\<name>", or 0 if there is no such escape.
[[nodiscard]] char unescape(char name) {
  for(const auto& [key, value] : kEscapes) {
    if(key == name) {
      return value;
    }
  }
  return 0;
}

// Copies `text` to the input buffer, turning \n \r \t \e \\ into the control byte.
[[nodiscard]] bool parse_input(std::string_view text, Options& opts) {
  std::size_t len = 0;
  while(!text.empty()) {
    char chr = text.front();
    text.remove_prefix(1);
    if(chr == '\\' && !text.empty() && unescape(text.front()) != 0) {
      chr = unescape(text.front());
      text.remove_prefix(1);
    }
    if(len == opts.input.size()) {
      return false;
    }
    st::span_at(std::span<std::byte>(opts.input), len) = static_cast<std::byte>(chr);
    ++len;
  }
  opts.input_len = len;
  return true;
}

// Command-line cursor: args[idx] is the current argument.
struct ArgCursor {
  std::span<char*> args;
  std::size_t idx = 1;
};

[[nodiscard]] bool next_value(ArgCursor& cur, std::string_view flag, const char*& value) {
  if(cur.idx + 1 >= cur.args.size()) {
    fail("missing value for", flag);
    return false;
  }
  ++cur.idx;
  value = st::span_at(cur.args, cur.idx);
  return true;
}

[[nodiscard]] bool next_number(ArgCursor& cur, std::string_view flag, std::uint32_t max, std::uint32_t& out) {
  const char* value = nullptr;
  if(!next_value(cur, flag, value)) {
    return false;
  }
  if(!parse_number(value, max, out)) {
    fail("bad number for", flag);
    return false;
  }
  return true;
}

[[nodiscard]] bool parse_size(ArgCursor& cur, std::string_view flag, std::uint32_t& out) {
  if(!next_number(cur, flag, kMaxDim, out) || out == 0) {
    fail("size must be 1..1000:", flag);
    return false;
  }
  return true;
}

// Handles one "--flag [value]". Returns false (after printing why) on a bad flag.
[[nodiscard]] bool parse_flag(ArgCursor& cur, std::string_view flag, Options& opts) {
  const char* value = nullptr;
  if(flag == "--cursor") {
    opts.cursor = true;
    return true;
  }
  if(flag == "--cols") {
    return parse_size(cur, flag, opts.cols);
  }
  if(flag == "--rows") {
    return parse_size(cur, flag, opts.rows);
  }
  if(flag == "--scrollback") {
    return next_number(cur, flag, kMaxScrollback, opts.scrollback);
  }
  if(flag == "--timeout-ms") {
    std::uint32_t millis = 0;
    if(!next_number(cur, flag, static_cast<std::uint32_t>(std::numeric_limits<int>::max()), millis)) {
      return false;
    }
    opts.timeout_ms = static_cast<int>(millis);
    return true;
  }
  if(flag == "--record" || flag == "--replay" || flag == "--input") {
    if(!next_value(cur, flag, value)) {
      return false;
    }
    if(flag == "--record") {
      opts.record_path = value;
    } else if(flag == "--replay") {
      opts.replay_path = value;
    } else if(!parse_input(value, opts)) {
      fail("input too long for", flag);
      return false;
    }
    return true;
  }
  fail("unknown option", flag);
  return false;
}

// Returns false (after printing why) on a bad command line.
[[nodiscard]] bool parse_args(std::span<char*> args, Options& opts) {
  ArgCursor cur{.args = args};
  for(; cur.idx < args.size(); ++cur.idx) {
    const std::string_view arg = st::span_at(args, cur.idx);
    if(arg == "--") {
      ++cur.idx;
      break;
    }
    if(!arg.starts_with("--")) {
      break;    // the command starts here
    }
    if(!parse_flag(cur, arg, opts)) {
      return false;
    }
  }
  for(; cur.idx < args.size(); ++cur.idx) {
    if(opts.argc == opts.argv.size()) {
      fail("too many arguments for the command", "");
      return false;
    }
    st::span_at(std::span<std::string_view>(opts.argv), opts.argc) = st::span_at(args, cur.idx);
    ++opts.argc;
  }
  return true;
}

// ---- file IO (POSIX) ----

struct Fd {
  int fd = -1;

  Fd() = default;
  explicit Fd(int value) : fd(value) {}
  ~Fd() {
    if(fd >= 0) {
      close(fd);
    }
  }
  Fd(const Fd&) = delete;
  Fd& operator=(const Fd&) = delete;
  Fd(Fd&&) = delete;
  Fd& operator=(Fd&&) = delete;
};

[[nodiscard]] bool write_all(int desc, std::span<const std::byte> data) {
  while(!data.empty()) {
    const ssize_t count = write(desc, data.data(), data.size());
    if(count < 0 && errno == EINTR) {
      continue;
    }
    if(count <= 0) {
      return false;
    }
    data = data.subspan(static_cast<std::size_t>(count));
  }
  return true;
}

[[nodiscard]] bool write_all(int desc, std::string_view text) {
  return write_all(desc, std::as_bytes(std::span(text)));
}

// Reads the whole file; fails when it does not fit `buf`.
[[nodiscard]] bool read_file(const char* path, std::span<std::byte> buf, std::size_t& size) {
  const Fd file(open(path, O_RDONLY | O_CLOEXEC));    // NOLINT(cppcoreguidelines-pro-type-vararg)
  if(file.fd < 0) {
    fail("cannot open", path);
    return false;
  }
  size = 0;
  while(size < buf.size()) {
    const ssize_t count = read(file.fd, buf.subspan(size).data(), buf.size() - size);
    if(count < 0 && errno == EINTR) {
      continue;
    }
    if(count < 0) {
      fail("read error:", path);
      return false;
    }
    if(count == 0) {
      return true;
    }
    size += static_cast<std::size_t>(count);
  }
  std::byte extra{};
  if(read(file.fd, &extra, 1) != 0) {
    fail("file too large:", path);
    return false;
  }
  return true;
}

[[nodiscard]] bool write_file(const char* path, std::span<const std::byte> data) {
  const Fd file(open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, kFileMode));    // NOLINT(cppcoreguidelines-pro-type-vararg)
  if(file.fd < 0 || !write_all(file.fd, data)) {
    fail("cannot write", path);
    return false;
  }
  return true;
}

void print_result(const Options& opts, const st::HeadlessResult& res) {
  const Buffers& bufs = buffers();
  const std::string_view dump(bufs.dump.data(), res.dump_len);
  bool sent = write_all(STDOUT_FILENO, dump) && write_all(STDOUT_FILENO, "\n");
  if(opts.cursor) {
    std::array<char, kCursorLineBytes> line{};
    const auto out = fmt::format_to_n(line.data(), line.size(), "cursor: {},{}\n", res.cursor_row, res.cursor_col);
    sent = sent && write_all(STDOUT_FILENO, std::string_view(line.data(), out.size));
  }
  if(!sent) {
    fail("cannot write the grid to stdout", "");
  }
}

int run(const Options& opts) {
  const auto bytes = st::headless_arena_bytes(
      static_cast<std::uint16_t>(opts.cols), static_cast<std::uint16_t>(opts.rows), opts.scrollback);
  if(!bytes || *bytes > kMaxArenaBytes) {
    fail("screen and scrollback too large", "");
    return kExitError;
  }
  const auto block = st::memory_reserve(*bytes);
  if(!block) {
    fail("cannot reserve memory:", block.error().message());
    return kExitError;
  }

  Buffers& bufs = buffers();
  st::HeadlessConfig cfg;
  cfg.argv = std::span<const std::string_view>(opts.argv).first(opts.argc);
  cfg.cols = static_cast<std::uint16_t>(opts.cols);
  cfg.rows = static_cast<std::uint16_t>(opts.rows);
  cfg.scrollback_lines = opts.scrollback;
  cfg.timeout_ms = opts.timeout_ms;
  cfg.input = std::span<const std::byte>(opts.input).first(opts.input_len);
  if(opts.record_path != nullptr) {
    cfg.record = bufs.record;
  }

  std::expected<st::HeadlessResult, std::error_code> res;
  if(opts.replay_path != nullptr) {
    std::size_t size = 0;
    if(!read_file(opts.replay_path, bufs.record, size)) {
      st::memory_release(*block);
      return kExitError;
    }
    res = st::headless_replay(cfg, std::span<const std::byte>(bufs.record).first(size), *block, bufs.dump);
  } else {
    res = st::headless_run(cfg, *block, bufs.dump);
  }
  st::memory_release(*block);

  if(!res) {
    fail("run failed:", res.error().message());
    return kExitError;
  }
  print_result(opts, *res);
  if(opts.replay_path != nullptr) {
    return kExitOk;
  }

  int code = kExitOk;
  if(res->timed_out) {
    st::log_message(st::LogLevel::Warn, "st_headless: timed out after {} ms", opts.timeout_ms);
    code = kExitTimeout;
  } else {
    st::log_message(st::LogLevel::Info, "st_headless: child exit code {}", res->exit_code);
  }
  if(res->record_truncated) {
    fail("recording truncated", "");
    code = kExitError;
  }
  if(opts.record_path != nullptr && !write_file(opts.record_path, std::span<const std::byte>(bufs.record).first(res->record_len))) {
    code = kExitError;
  }
  return code;
}

}    // namespace

int main(int argc, char** argv) {
  Options opts;
  if(!parse_args(std::span<char*>(argv, static_cast<std::size_t>(argc)), opts)) {
    static_cast<void>(write_all(STDERR_FILENO, kUsage));
    return kExitError;
  }
  return run(opts);
}
