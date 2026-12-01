#include <span>

#include <windows.h>

#include "platform/log.hpp"

namespace st {

void log_write(std::string_view line) noexcept {
  const HANDLE err = GetStdHandle(STD_ERROR_HANDLE);
  std::span<const char> rest(line);
  while(!rest.empty()) {
    DWORD written = 0;
    if(!WriteFile(err, rest.data(), static_cast<DWORD>(rest.size()), &written, nullptr) || written == 0) {
      return;    // nowhere to report a failed log write
    }
    rest = rest.subspan(written);
  }
}

}    // namespace st
