#include <pthread.h>

#include "platform/thread.hpp"

namespace st {

namespace {

void* entry(void* ptr) {
  const auto* const thread = static_cast<const Thread*>(ptr);
  thread->entry_fn(thread->entry_arg);
  return nullptr;
}

}    // namespace

std::expected<void, std::error_code> thread_start(Thread& out, void (*entry_fn)(void*), void* entry_arg) noexcept {
  static_assert(sizeof(pthread_t) <= sizeof(std::uintptr_t));
  out.entry_fn = entry_fn;
  out.entry_arg = entry_arg;
  pthread_t native{};
  const int err = pthread_create(&native, nullptr, entry, &out);
  if(err != 0) {
    return std::unexpected(std::error_code(err, std::generic_category()));
  }
  out.handle = static_cast<std::uintptr_t>(native);
  return {};
}

std::expected<void, std::error_code> thread_join(Thread& thread) noexcept {
  const int err = pthread_join(static_cast<pthread_t>(thread.handle), nullptr);
  if(err != 0) {
    return std::unexpected(std::error_code(err, std::generic_category()));
  }
  thread.handle = 0;
  return {};
}

}    // namespace st
