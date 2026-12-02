#include <array>
#include <atomic>
#include <chrono>
#include <thread>

#include <catch2/catch_test_macros.hpp>

#include "platform/thread.hpp"
#include "platform/window.hpp"

namespace {

constexpr std::int32_t kWinSize = 64;
constexpr std::size_t kEventBatch = 8;
constexpr int kBlockMs = 2000;    // longest the thread blocks, so a broken wake cannot hang the join
constexpr auto kPollNap = std::chrono::milliseconds(5);
constexpr auto kPrompt = std::chrono::milliseconds(kBlockMs / 2);

struct WaitJob {
  st::Window* win = nullptr;
  std::atomic<bool> done{false};
  std::atomic<std::int64_t> elapsed_ms{0};
};

void wait_until_woken(void* arg) {
  auto& job = *static_cast<WaitJob*>(arg);
  const auto start = std::chrono::steady_clock::now();
  std::array<st::Event, kEventBatch> events{};
  while(true) {
    const auto got = st::window_wait_events(*job.win, events, kBlockMs);
    if(!got.has_value() || *got == 0) {    // error, timeout or woken
      break;
    }
  }
  const auto took = std::chrono::steady_clock::now() - start;
  job.elapsed_ms.store(std::chrono::duration_cast<std::chrono::milliseconds>(took).count());
  job.done.store(true);
}

}    // namespace

TEST_CASE("window_wake unblocks window_wait_events in another thread", "[window]") {
  st::Window win;
  const auto created = st::window_create(win, "wake test", kWinSize, kWinSize);
  if(!created.has_value() && created.error() == std::errc::connection_refused) {
    SKIP("no X server on this machine");
  }
  REQUIRE(created.has_value());
  WaitJob job;
  job.win = &win;
  st::Thread thread;
  REQUIRE(st::thread_start(thread, wait_until_woken, &job).has_value());
  // Initial Expose/Resize events may come first; keep waking until the thread is done.
  while(!job.done.load()) {
    REQUIRE(st::window_wake(win).has_value());
    std::this_thread::sleep_for(kPollNap);
  }
  REQUIRE(st::thread_join(thread).has_value());
  CHECK(std::chrono::milliseconds(job.elapsed_ms.load()) < kPrompt);
}
