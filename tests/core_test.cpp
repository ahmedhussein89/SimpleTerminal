#include <catch2/catch_test_macros.hpp>

#include "core/core.hpp"

TEST_CASE("core placeholder links and runs", "[core]") {
  REQUIRE(st::core_placeholder() == 1);
}
