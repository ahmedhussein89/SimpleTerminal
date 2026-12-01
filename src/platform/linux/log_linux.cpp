#include <cerrno>
#include <span>

#include <unistd.h>

#include "platform/log.hpp"

namespace st {

void log_write(std::string_view line) noexcept {
  std::span<const char> rest(line);
  while(!rest.empty()) {
    const ssize_t written = write(STDERR_FILENO, rest.data(), rest.size());
    if(written < 0) {
      if(errno == EINTR) {
        continue;
      }
      return;    // nowhere to report a failed log write
    }
    rest = rest.subspan(static_cast<std::size_t>(written));
  }
}

}    // namespace st
