#include <pthread.h>

#include "platform/thread.hpp"

namespace st {

namespace {

void* entry(void* p) {
  const Thread* const t = static_cast<const Thread*>(p);
  t->fn(t->arg);
  return nullptr;
}

}    // namespace

std::expected<void, std::error_code> thread_start(Thread& out, void (*fn)(void*), void* arg) noexcept {
  static_assert(sizeof(pthread_t) <= sizeof(std::uintptr_t));
  out.fn = fn;
  out.arg = arg;
  pthread_t id{};
  const int rc = pthread_create(&id, nullptr, entry, &out);
  if(rc != 0) {
    return std::unexpected(std::error_code(rc, std::generic_category()));
  }
  out.handle = static_cast<std::uintptr_t>(id);
  return {};
}

std::expected<void, std::error_code> thread_join(Thread& t) noexcept {
  const int rc = pthread_join(static_cast<pthread_t>(t.handle), nullptr);
  if(rc != 0) {
    return std::unexpected(std::error_code(rc, std::generic_category()));
  }
  t.handle = 0;
  return {};
}

}    // namespace st
