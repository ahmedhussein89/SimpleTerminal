#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <span>
#include <string_view>
#include <thread>

#include <catch2/catch_test_macros.hpp>

#include "platform/pty.hpp"
#include "platform/thread.hpp"

namespace {

constexpr int kStepMs = 100;
constexpr std::size_t kOutputBytes = 4096;
constexpr std::size_t kScratchBytes = 16;
constexpr auto kDeadline = std::chrono::seconds(10);
constexpr auto kSettle = std::chrono::milliseconds(100);
constexpr auto kPollNap = std::chrono::milliseconds(1);
constexpr auto kPrompt = std::chrono::seconds(1);
constexpr int kShortWaitMs = 20;

struct Output {
  std::array<char, kOutputBytes> data{};
  std::size_t size = 0;
  bool eof = false;

  [[nodiscard]] std::string_view view() const {
    return {data.data(), size};
  }
};

// Reads until end of file or the deadline; never blocks longer than kStepMs per wait.
void read_until_eof(st::Pty& pty, Output& out) {
  const auto start = std::chrono::steady_clock::now();
  while(!out.eof && std::chrono::steady_clock::now() - start < kDeadline) {
    const auto ready = st::pty_wait_readable(pty, kStepMs);
    REQUIRE(ready.has_value());
    if(!*ready) {
      continue;
    }
    auto space = std::as_writable_bytes(std::span(out.data)).subspan(out.size);
    const auto count = st::pty_read(pty, space);
    REQUIRE(count.has_value());
    if(*count == 0) {
      out.eof = true;
    }
    out.size += *count;
  }
}

// What an IO thread does: wait on the pty until asked to stop.
struct WaitJob {
  st::Pty* pty = nullptr;
  std::atomic<bool> stop{false};
  std::atomic<bool> done{false};
};

void wait_until_stopped(void* arg) {
  auto& job = *static_cast<WaitJob*>(arg);
  while(!job.stop.load()) {
    if(!st::pty_wait_readable(*job.pty, -1).has_value()) {
      break;
    }
  }
  job.done.store(true);
}

}    // namespace

TEST_CASE("pty runs a command and reports output and exit code 0", "[pty]") {
  const std::array<std::string_view, 2> args{"-c", "printf hello"};
  st::Pty pty;
  REQUIRE(st::pty_spawn(pty, {.shell = "/bin/sh", .args = args}).has_value());

  Output out;
  read_until_eof(pty, out);
  REQUIRE(out.eof);
  CHECK(out.view().contains("hello"));

  const auto code = st::pty_wait_child(pty, 5000);
  REQUIRE(code.has_value());
  CHECK(*code == 0);
}

TEST_CASE("pty reports a nonzero exit code", "[pty]") {
  const std::array<std::string_view, 2> args{"-c", "exit 3"};
  st::Pty pty;
  REQUIRE(st::pty_spawn(pty, {.shell = "/bin/sh", .args = args}).has_value());

  const auto code = st::pty_wait_child(pty, 5000);
  REQUIRE(code.has_value());
  CHECK(*code == 3);
}

TEST_CASE("pty reports exit code 127 for a missing command", "[pty]") {
  st::Pty pty;
  REQUIRE(st::pty_spawn(pty, {.shell = "/nonexistent/simple-terminal-no-such-command", .args = {}}).has_value());

  Output out;
  read_until_eof(pty, out);
  CHECK(out.eof);

  const auto code = st::pty_wait_child(pty, 5000);
  REQUIRE(code.has_value());
  CHECK(*code == 127);

  const auto again = st::pty_wait_child(pty, 0);
  REQUIRE_FALSE(again.has_value());
  CHECK(again.error() == std::errc::no_child_process);
}

TEST_CASE("pty child sees the initial size and TERM", "[pty]") {
  const std::array<std::string_view, 2> args{"-c", "stty size; printf 'TERM=%s' \"$TERM\""};
  st::Pty pty;
  REQUIRE(st::pty_spawn(pty, {.shell = "/bin/sh", .args = args, .cols = 132, .rows = 43}).has_value());

  Output out;
  read_until_eof(pty, out);
  REQUIRE(out.eof);
  CHECK(out.view().contains("43 132"));
  CHECK(out.view().contains("TERM=xterm-256color"));
}

TEST_CASE("pty_resize reaches the child", "[pty]") {
  // The child waits for a line, so the resize is guaranteed to happen before `stty size`.
  const std::array<std::string_view, 2> args{"-c", "read line; stty size"};
  st::Pty pty;
  REQUIRE(st::pty_spawn(pty, {.shell = "/bin/sh", .args = args}).has_value());

  REQUIRE(st::pty_resize(pty, 100, 30).has_value());
  const std::array<std::byte, 1> newline{std::byte{'\n'}};
  const auto written = st::pty_write(pty, newline);
  REQUIRE(written.has_value());
  CHECK(*written == 1);

  Output out;
  read_until_eof(pty, out);
  REQUIRE(out.eof);
  CHECK(out.view().contains("30 100"));
}

TEST_CASE("pty_write feeds the child and ctrl-D ends it", "[pty]") {
  st::Pty pty;
  REQUIRE(st::pty_spawn(pty, {.shell = "cat", .args = {}}).has_value());

  const std::array<std::byte, 8> input{std::byte{'a'},
                                       std::byte{'b'},
                                       std::byte{'c'},
                                       std::byte{'\n'},
                                       std::byte{0x04},
                                       std::byte{0x04},
                                       std::byte{0x04},
                                       std::byte{0x04}};
  REQUIRE(st::pty_write(pty, input).has_value());

  Output out;
  read_until_eof(pty, out);
  REQUIRE(out.eof);
  CHECK(out.view().contains("abc"));

  const auto code = st::pty_wait_child(pty, 5000);
  REQUIRE(code.has_value());
  CHECK(*code == 0);
}

TEST_CASE("pty_read and pty_wait_readable do not block on a quiet child", "[pty]") {
  const std::array<std::string_view, 2> args{"-c", "sleep 30"};
  st::Pty pty;
  REQUIRE(st::pty_spawn(pty, {.shell = "/bin/sh", .args = args}).has_value());

  const auto ready = st::pty_wait_readable(pty, kShortWaitMs);
  REQUIRE(ready.has_value());
  CHECK_FALSE(*ready);

  std::array<std::byte, kScratchBytes> buf{};
  const auto count = st::pty_read(pty, buf);
  REQUIRE_FALSE(count.has_value());
  CHECK(count.error() == std::errc::resource_unavailable_try_again);

  const auto timed_out = st::pty_wait_child(pty, 20);
  REQUIRE_FALSE(timed_out.has_value());
  CHECK(timed_out.error() == std::errc::timed_out);
}

TEST_CASE("pty_close kills and reaps a running child", "[pty]") {
  const std::array<std::string_view, 2> args{"-c", "sleep 30"};
  st::Pty pty;
  REQUIRE(st::pty_spawn(pty, {.shell = "/bin/sh", .args = args}).has_value());
  const int pid = pty.child_pid;
  REQUIRE(pid > 0);

  st::pty_close(pty);
  CHECK(pty.child_pid == -1);
  // Reaped: the pid no longer exists, so signal 0 fails with ESRCH.
  CHECK(kill(pid, 0) == -1);
  CHECK(errno == ESRCH);
}

TEST_CASE("pty_wake stops a thread blocked in pty_wait_readable", "[pty]") {
  const std::array<std::string_view, 2> args{"-c", "sleep 30"};
  st::Pty pty;
  REQUIRE(st::pty_spawn(pty, {.shell = "/bin/sh", .args = args}).has_value());

  WaitJob job;
  job.pty = &pty;
  st::Thread thread;
  REQUIRE(st::thread_start(thread, wait_until_stopped, &job).has_value());
  std::this_thread::sleep_for(kSettle);
  CHECK_FALSE(job.done.load());    // really blocked: the child prints nothing

  job.stop.store(true);
  REQUIRE(st::pty_wake(pty).has_value());
  const auto start = std::chrono::steady_clock::now();
  while(!job.done.load() && std::chrono::steady_clock::now() - start < kDeadline) {
    std::this_thread::sleep_for(kPollNap);
  }
  const bool prompt = job.done.load() && std::chrono::steady_clock::now() - start < kPrompt;
  // If the wake is broken the thread is still blocked: stop it for good so the join cannot hang.
  job.stop.store(true);
  [[maybe_unused]] const auto again = st::pty_wake(pty);
  REQUIRE(st::thread_join(thread).has_value());
  CHECK(prompt);
}

TEST_CASE("pty_wake before the wait makes it return false once", "[pty]") {
  const std::array<std::string_view, 2> args{"-c", "sleep 30"};
  st::Pty pty;
  REQUIRE(st::pty_spawn(pty, {.shell = "/bin/sh", .args = args}).has_value());

  REQUIRE(st::pty_wake(pty).has_value());
  const auto woken = st::pty_wait_readable(pty, -1);
  REQUIRE(woken.has_value());
  CHECK_FALSE(*woken);
  const auto idle = st::pty_wait_readable(pty, 20);    // the wake was consumed
  REQUIRE(idle.has_value());
  CHECK_FALSE(*idle);
}
