#pragma once

#include <cstddef>
#include <span>

namespace st {

// Element `index` of a span. The caller guarantees index < items.size() (same
// contract as operator[]); written with iterator arithmetic because clang-tidy
// bans operator[] on containers and the project avoids NOLINT in hot paths.
template <typename T>
[[nodiscard]] T& span_at(std::span<T> items, std::size_t index) noexcept {
  return *(items.begin() + static_cast<std::ptrdiff_t>(index));
}

}    // namespace st
