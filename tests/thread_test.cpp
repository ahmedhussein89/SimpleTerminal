#include <atomic>

#include <catch2/catch_test_macros.hpp>

#include "platform/thread.hpp"

namespace {

void set_flag(void* arg) {
  static_cast<std::atomic<int>*>(arg)->store(42);
}

}    // namespace

TEST_CASE("thread_start runs the function and thread_join waits for it", "[thread]") {
  std::atomic<int> flag{0};
  st::Thread t;
  REQUIRE(st::thread_start(t, set_flag, &flag).has_value());
  REQUIRE(st::thread_join(t).has_value());
  REQUIRE(flag.load() == 42);
}
