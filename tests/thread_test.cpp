#include <atomic>

#include <catch2/catch_test_macros.hpp>

#include "platform/thread.hpp"

namespace {

constexpr int kMarker = 42;

void set_flag(void* arg) {
  static_cast<std::atomic<int>*>(arg)->store(kMarker);
}

}    // namespace

TEST_CASE("thread_start runs the function and thread_join waits for it", "[thread]") {
  std::atomic<int> flag{0};
  st::Thread thread;
  REQUIRE(st::thread_start(thread, set_flag, &flag).has_value());
  REQUIRE(st::thread_join(thread).has_value());
  REQUIRE(flag.load() == kMarker);
}
