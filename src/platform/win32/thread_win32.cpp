#include <windows.h>

#include "platform/thread.hpp"

namespace st {

namespace {

DWORD WINAPI entry(LPVOID ptr) {
  const auto* const thread = static_cast<const Thread*>(ptr);
  thread->entry_fn(thread->entry_arg);
  return 0;
}

}    // namespace

// Not compiled or tested yet (written on Linux).
std::expected<void, std::error_code> thread_start(Thread& out, void (*entry_fn)(void*), void* entry_arg) noexcept {
  out.entry_fn = entry_fn;
  out.entry_arg = entry_arg;
  const HANDLE native = CreateThread(nullptr, 0, entry, &out, 0, nullptr);
  if(native == nullptr) {
    return std::unexpected(std::error_code(static_cast<int>(GetLastError()), std::system_category()));
  }
  out.handle = reinterpret_cast<std::uintptr_t>(native);
  return {};
}

std::expected<void, std::error_code> thread_join(Thread& thread) noexcept {
  const HANDLE native = reinterpret_cast<HANDLE>(thread.handle);
  if(WaitForSingleObject(native, INFINITE) != WAIT_OBJECT_0) {
    return std::unexpected(std::error_code(static_cast<int>(GetLastError()), std::system_category()));
  }
  CloseHandle(native);
  thread.handle = 0;
  return {};
}

}    // namespace st
