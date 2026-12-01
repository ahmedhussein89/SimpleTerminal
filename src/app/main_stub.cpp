#include <array>
#include <cstddef>
#include <cstdio>

#include <fmt/base.h>

#include "renderer/renderer.hpp"

constexpr std::size_t kLineBufSize = 128;

int main() {
  std::array<char, kLineBufSize> buf{};
  const auto target = st::renderer_target();
  const auto res = fmt::format_to_n(buf.data(), buf.size() - 1, "simpleTerminal ({})\n", target);
  const auto len = res.size < buf.size() - 1 ? res.size : buf.size() - 1;
  std::fwrite(buf.data(), 1, len, stdout);
  return 0;
}
