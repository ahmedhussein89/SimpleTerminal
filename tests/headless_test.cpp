#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "app/headless_run.hpp"
#include "platform/memory.hpp"

// These tests run real child processes (sh, bash, printf, ls, sleep) in a pty. Every
// run has a timeout, so nothing can hang.

namespace {

namespace fs = std::filesystem;

constexpr std::uint16_t kCols = 40;
constexpr std::uint16_t kRows = 4;
constexpr int kTimeoutMs = 10000;
constexpr std::size_t kDumpBytes = 1U << 16U;
constexpr std::size_t kRecordBytes = 1U << 16U;

struct Block {
  std::span<std::byte> bytes;

  Block(std::uint16_t cols, std::uint16_t rows, std::uint32_t scrollback) {
    const auto size = st::headless_arena_bytes(cols, rows, scrollback);
    REQUIRE(size.has_value());
    const auto block = st::memory_reserve(*size);
    REQUIRE(block.has_value());
    bytes = *block;
  }
  ~Block() {
    st::memory_release(bytes);
  }
  Block(const Block&) = delete;
  Block& operator=(const Block&) = delete;
  Block(Block&&) = delete;
  Block& operator=(Block&&) = delete;
};

struct Outcome {
  st::HeadlessResult res;
  std::string dump;
  std::string record;
};

// Dumps are rows joined by '\n'; the tests compare with the blank rows at the end removed.
std::string trim_blank_tail(std::string text) {
  while(!text.empty() && text.back() == '\n') {
    text.pop_back();
  }
  return text;
}

Outcome run(std::vector<std::string_view> argv,
            int timeout_ms = kTimeoutMs,
            std::string_view input = {},
            std::uint16_t cols = kCols,
            std::uint16_t rows = kRows) {
  const Block block(cols, rows, 0);
  std::vector<char> dump(kDumpBytes);
  std::vector<char> record(kRecordBytes);
  st::HeadlessConfig cfg;
  cfg.argv = argv;
  cfg.cols = cols;
  cfg.rows = rows;
  cfg.timeout_ms = timeout_ms;
  cfg.input = std::as_bytes(std::span(input));
  cfg.record = std::as_writable_bytes(std::span(record));
  const auto res = st::headless_run(cfg, block.bytes, dump);
  REQUIRE(res.has_value());
  Outcome out;
  out.res = *res;
  out.dump.assign(dump.data(), res->dump_len);
  out.dump = trim_blank_tail(out.dump);
  out.record.assign(record.data(), res->record_len);
  return out;
}

}    // namespace

TEST_CASE("headless runs a command and dumps the grid", "[headless]") {
  const auto out = run({"printf", "hello\\r\\nworld"});
  CHECK(out.dump == "hello\nworld");
  CHECK(out.res.exit_code == 0);
  CHECK_FALSE(out.res.timed_out);
  CHECK(out.res.cursor_row == 1);
  CHECK(out.res.cursor_col == 5);
  CHECK(out.record == "hello\r\r\nworld");    // the pty turns \n into \r\n
}

TEST_CASE("headless reports the exit code of the command", "[headless]") {
  const auto out = run({"sh", "-c", "printf x; exit 7"});
  CHECK(out.dump == "x");
  CHECK(out.res.exit_code == 7);
}

TEST_CASE("headless prints ls --color with colours stripped into plain text", "[headless]") {
  const fs::path dir = fs::temp_directory_path() /
      ("st_headless_ls_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  REQUIRE(fs::create_directory(dir));
  std::ofstream(dir / "a.txt").put('x');
  std::ofstream(dir / "b.txt").put('x');
  std::ofstream(dir / "run.sh").put('x');
  fs::permissions(dir / "run.sh", fs::perms::owner_exec, fs::perm_options::add);
  REQUIRE(fs::create_directory(dir / "sub"));

  const std::string script = "cd '" + dir.string() + "' && LC_ALL=C LS_COLORS='di=01;34:ex=01;32:fi=0' ls --color=always";
  const auto out = run({"bash", "-c", script});
  fs::remove_all(dir);

  CHECK(out.dump == "a.txt  b.txt  run.sh  sub");
  CHECK(out.res.exit_code == 0);
  // The colour escapes really were in the stream and the parser consumed them.
  CHECK(out.record.contains("\033[01;34msub"));
  CHECK(out.record.contains("\033[01;32mrun.sh"));
  CHECK(out.res.cursor_row == 1);
  CHECK(out.res.cursor_col == 0);
}

TEST_CASE("headless follows cursor moves", "[headless]") {
  const auto out = run({"printf", "\\033[3;5HX"});
  CHECK(out.dump == "\n\n    X");
  CHECK(out.res.cursor_row == 2);
  CHECK(out.res.cursor_col == 5);
}

TEST_CASE("headless sends terminal replies back to the child", "[headless]") {
  // The child asks for the cursor position (DSR); the reply is ESC [ row ; col R.
  const std::string script = R"(stty -icanon -echo; printf 'ab\033[6n'; read -r -t 5 -d R reply; printf 'got:%s' "${reply#??}")";
  const auto out = run({"bash", "-c", script});
  CHECK(out.dump == "abgot:1;3");
  CHECK(out.res.exit_code == 0);
  CHECK(out.res.replies_dropped == 0);
}

TEST_CASE("headless writes the configured input to the child", "[headless]") {
  // The tty echoes the typed line, then the child prints what it read.
  const auto out = run({"sh", "-c", "read line; printf 'got:%s' \"$line\""}, kTimeoutMs, "typed\n");
  CHECK(out.dump == "typed\ngot:typed");
}

TEST_CASE("headless times out and kills the command", "[headless]") {
  const auto start = std::chrono::steady_clock::now();
  const auto out = run({"sleep", "5"}, 200);
  const auto elapsed = std::chrono::steady_clock::now() - start;
  CHECK(out.res.timed_out);
  CHECK(out.res.exit_code == -1);
  CHECK(elapsed < std::chrono::seconds(3));
}

TEST_CASE("headless keeps the output seen before a timeout", "[headless]") {
  const auto out = run({"sh", "-c", "printf partial; sleep 5"}, 500);
  CHECK(out.res.timed_out);
  CHECK(out.dump == "partial");
}

TEST_CASE("headless rejects a negative timeout and a zero size", "[headless]") {
  const Block block(kCols, kRows, 0);
  std::vector<char> dump(kDumpBytes);
  st::HeadlessConfig cfg;
  cfg.timeout_ms = -1;
  const auto res = st::headless_run(cfg, block.bytes, dump);
  REQUIRE_FALSE(res.has_value());
  CHECK(res.error() == std::errc::invalid_argument);

  cfg.timeout_ms = kTimeoutMs;
  cfg.rows = 0;
  const auto none = st::headless_run(cfg, block.bytes, dump);
  REQUIRE_FALSE(none.has_value());
  CHECK(none.error() == std::errc::invalid_argument);
}

TEST_CASE("headless_replay dumps a recorded byte stream", "[headless]") {
  const Block block(kCols, kRows, 0);
  std::vector<char> dump(kDumpBytes);
  st::HeadlessConfig cfg;
  cfg.cols = kCols;
  cfg.rows = kRows;
  const std::string stream = "\033[1mbold\033[0m plain\r\n\033[2;10Hx\033[6n";
  const auto res = st::headless_replay(cfg, std::as_bytes(std::span(stream)), block.bytes, dump);
  REQUIRE(res.has_value());
  CHECK(trim_blank_tail(std::string(dump.data(), res->dump_len)) == "bold plain\n         x");
  CHECK(res->cursor_row == 1);
  CHECK(res->cursor_col == 10);
  CHECK(res->exit_code == -1);
}

TEST_CASE("headless does not flag truncation when no recording is requested", "[headless]") {
  const Block block(kCols, kRows, 0);
  std::vector<char> dump(kDumpBytes);
  st::HeadlessConfig cfg;
  const std::array<std::string_view, 2> argv{"printf", "x"};
  cfg.argv = argv;
  cfg.cols = kCols;
  cfg.rows = kRows;
  const auto res = st::headless_run(cfg, block.bytes, dump);
  REQUIRE(res.has_value());
  CHECK_FALSE(res->record_truncated);
  CHECK(res->record_len == 0);
}
