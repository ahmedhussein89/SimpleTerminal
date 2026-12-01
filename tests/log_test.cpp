#include <array>
#include <cstddef>
#include <string_view>

#include <catch2/catch_test_macros.hpp>
#include <unistd.h>

#include "platform/log.hpp"

namespace {

constexpr std::size_t kCaptureMax = 1024;
constexpr std::size_t kWide = 2000;

// Runs `body` with fd 2 pointed at a pipe and returns what was written.
template <typename Body>
std::string_view capture_stderr(std::array<char, kCaptureMax>& out, Body body) {
  std::array<int, 2> pipe_fds{};
  REQUIRE(pipe(pipe_fds.data()) == 0);
  const int saved = dup(STDERR_FILENO);
  REQUIRE(saved >= 0);
  REQUIRE(dup2(pipe_fds.back(), STDERR_FILENO) >= 0);
  body();
  REQUIRE(dup2(saved, STDERR_FILENO) >= 0);
  close(saved);
  close(pipe_fds.back());
  const ssize_t count = read(pipe_fds.front(), out.data(), out.size());
  close(pipe_fds.front());
  REQUIRE(count >= 0);
  return {out.data(), static_cast<std::size_t>(count)};
}

}    // namespace

TEST_CASE("logger writes one tagged line to stderr", "[platform][log]") {
  std::array<char, kCaptureMax> buf{};
  const auto text = capture_stderr(buf, [] { ST_LOG_INFO("hello {} {}", 42, "world"); });
  CHECK(text == "[I] hello 42 world\n");
}

TEST_CASE("logger cuts long lines and keeps the newline", "[platform][log]") {
  std::array<char, kCaptureMax> buf{};
  const auto text = capture_stderr(buf, [] { ST_LOG_ERROR("{:>{}}", "x", kWide); });
  REQUIRE(text.size() == st::kLogLineMax);
  CHECK(text.starts_with("[E] "));
  CHECK(text.back() == '\n');
}
