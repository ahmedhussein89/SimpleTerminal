#include <windows.h>

#include "platform/thread.hpp"

namespace st {

namespace {

DWORD WINAPI entry(LPVOID p) {
  const Thread* const t = static_cast<const Thread*>(p);
  t->fn(t->arg);
  return 0;
}

}    // namespace

// Not compiled or tested yet (written on Linux).
std::expected<void, std::error_code> thread_start(Thread& out, void (*fn)(void*), void* arg) noexcept {
  out.fn = fn;
  out.arg = arg;
  const HANDLE h = CreateThread(nullptr, 0, entry, &out, 0, nullptr);
  if(h == nullptr) {
    return std::unexpected(std::error_code(static_cast<int>(GetLastError()), std::system_category()));
  }
  out.handle = reinterpret_cast<std::uintptr_t>(h);
  return {};
}

std::expected<void, std::error_code> thread_join(Thread& t) noexcept {
  const HANDLE h = reinterpret_cast<HANDLE>(t.handle);
  if(WaitForSingleObject(h, INFINITE) != WAIT_OBJECT_0) {
    return std::unexpected(std::error_code(static_cast<int>(GetLastError()), std::system_category()));
  }
  CloseHandle(h);
  t.handle = 0;
  return {};
}

}    // namespace st
