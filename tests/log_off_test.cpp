// Built with the level forced to OFF, whatever CMake chose for the build.
#undef ST_LOG_LEVEL
#define ST_LOG_LEVEL ST_LOG_LEVEL_OFF

#include <catch2/catch_test_macros.hpp>

#include "platform/log.hpp"

namespace {

int& evaluations() {
  static int count = 0;
  return count;
}

[[maybe_unused]] int touch() {
  return ++evaluations();
}

}    // namespace

TEST_CASE("disabled log levels compile to nothing", "[platform][log]") {
  ST_LOG_DEBUG("{}", touch());
  ST_LOG_INFO("{}", touch());
  ST_LOG_WARN("{}", touch());
  ST_LOG_ERROR("{}", touch());
  CHECK(evaluations() == 0);    // arguments were never evaluated
  static_assert(ST_LOG_LEVEL == ST_LOG_LEVEL_OFF);
}
