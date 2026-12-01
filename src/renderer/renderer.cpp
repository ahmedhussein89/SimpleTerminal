#include "renderer/renderer.hpp"

#include "platform/platform.hpp"

namespace st {

std::string_view renderer_target() noexcept {
  return platform_name();
}

}    // namespace st
