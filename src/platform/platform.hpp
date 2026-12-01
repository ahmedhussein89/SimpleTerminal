#pragma once

#include <string_view>

namespace st {

// Implemented once per OS in linux/ or win32/; CMake compiles only one.
[[nodiscard]] std::string_view platform_name() noexcept;

}    // namespace st
