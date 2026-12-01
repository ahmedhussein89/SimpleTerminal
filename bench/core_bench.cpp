#include <catch2/benchmark/catch_benchmark.hpp>
#include <catch2/catch_test_macros.hpp>

#include "core/core.hpp"

TEST_CASE("core placeholder benchmark", "[bench]") {
  BENCHMARK("core_placeholder") {
    return st::core_placeholder();
  };
}
