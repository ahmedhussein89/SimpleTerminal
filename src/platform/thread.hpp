#pragma once

#include <cstdint>
#include <expected>
#include <system_error>

namespace st {

// A native thread. Linux: pthread_t. Windows: HANDLE. Zero means "not started".
// entry_fn and entry_arg live here because the native entry point takes one pointer (this
// struct), which avoids a heap-allocated start record. Do not move or destroy a
// Thread between thread_start and thread_join.
struct Thread {
  std::uintptr_t handle = 0;
  void (*entry_fn)(void*) = nullptr;
  void* entry_arg = nullptr;
};

// Starts a thread running entry_fn(entry_arg). std::thread allocates, so this calls the
// native API (pthread_create / CreateThread). `out` and `entry_arg` must outlive the thread.
[[nodiscard]] std::expected<void, std::error_code> thread_start(Thread& out, void (*entry_fn)(void*), void* entry_arg) noexcept;

// Waits for the thread to finish and releases it. Call exactly once per started thread.
[[nodiscard]] std::expected<void, std::error_code> thread_join(Thread& thread) noexcept;

}    // namespace st
