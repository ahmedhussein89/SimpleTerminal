#include <atomic>

#include <catch2/catch_test_macros.hpp>

#include "platform/gpu.hpp"
#include "platform/thread.hpp"
#include "platform/window.hpp"

namespace {

constexpr std::int32_t kWinSize = 64;
constexpr unsigned kGlVersion = 0x1F02;    // GL_VERSION

using GetStringFn = const unsigned char* (*)(unsigned);

struct MakeCurrentJob {
  st::GpuContext* gpu = nullptr;
  std::atomic<bool> made_current{false};
  std::atomic<bool> got_version{false};
  std::atomic<bool> released{false};
};

void make_current_and_query(void* arg) {
  auto& job = *static_cast<MakeCurrentJob*>(arg);
  if(!st::gpu_make_current(*job.gpu).has_value()) {
    return;
  }
  job.made_current.store(true);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
  const auto get_string = reinterpret_cast<GetStringFn>(st::gpu_proc_address("glGetString"));
  job.got_version.store(get_string != nullptr && get_string(kGlVersion) != nullptr);
  job.released.store(st::gpu_release_current(*job.gpu).has_value());
}

// Runs the other thread, then takes the context back on this one.
bool handoff_works(st::GpuContext& gpu) {
  MakeCurrentJob job;
  job.gpu = &gpu;
  st::Thread thread;
  if(!st::thread_start(thread, make_current_and_query, &job).has_value() || !st::thread_join(thread).has_value()) {
    return false;
  }
  const bool taken_back = st::gpu_make_current(gpu).has_value();
  return job.made_current.load() && job.got_version.load() && job.released.load() && taken_back;
}

}    // namespace

TEST_CASE("gpu_release_current hands the context to another thread", "[gpu]") {
  st::Window win;
  const auto created = st::window_create(win, "gpu test", kWinSize, kWinSize);
  if(!created.has_value() && created.error() == std::errc::connection_refused) {
    SKIP("no X server on this machine");
  }
  REQUIRE(created.has_value());
  st::GpuContext gpu;
  REQUIRE(st::gpu_create(gpu, win).has_value());
  REQUIRE(st::gpu_release_current(gpu).has_value());

  CHECK(handoff_works(gpu));
}
