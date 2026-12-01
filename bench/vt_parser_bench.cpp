#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include <catch2/benchmark/catch_benchmark.hpp>
#include <catch2/catch_test_macros.hpp>

#include "core/vt_parser.hpp"

// Baseline harness only: numbers from this are not targets and make no claims.

namespace {

struct CountSink {
  std::size_t printed = 0;
  std::size_t events = 0;
};

void vt_print_ascii(CountSink& sink, std::span<const char> run) {
  sink.printed += run.size();
}
void vt_print_char(CountSink& sink, char32_t /*point*/) {
  ++sink.printed;
}
void vt_execute(CountSink& sink, char /*chr*/) {
  ++sink.events;
}
void vt_esc_dispatch(CountSink& sink, char /*final*/, std::string_view /*inter*/) {
  ++sink.events;
}
void vt_csi_dispatch(CountSink& sink, const st::VtSequence& /*seq*/) {
  ++sink.events;
}
void vt_osc_dispatch(CountSink& sink, std::span<const char> /*payload*/, bool /*truncated*/) {
  ++sink.events;
}
void vt_dcs_hook(CountSink& sink, const st::VtSequence& /*seq*/) {
  ++sink.events;
}
void vt_dcs_put(CountSink& sink, std::span<const char> /*bytes*/) {
  ++sink.events;
}
void vt_dcs_unhook(CountSink& sink) {
  ++sink.events;
}

constexpr std::size_t kBufSize = 64UL * 1024;
using Buffer = std::array<char, kBufSize>;

// Static storage: large buffers do not go on the stack.
[[nodiscard]] Buffer& ascii_buffer() {
  static Buffer buf;
  return buf;
}

[[nodiscard]] Buffer& mixed_buffer() {
  static Buffer buf;
  return buf;
}

void fill_ascii(Buffer& buf) {
  constexpr std::size_t kCycle = '~' - ' ' + 1;
  for(std::size_t i = 0; i < buf.size(); ++i) {
    buf.at(i) = static_cast<char>(' ' + (i % kCycle));
  }
}

void fill_mixed(Buffer& buf) {
  constexpr std::string_view kUnit = "\x1b[38;2;10;20;30mhello world \xC3\xA9\x1b[0m line of text\r\n";
  std::size_t pos = 0;
  for(char& dst : buf) {
    dst = kUnit.at(pos);
    pos = (pos + 1) % kUnit.size();
  }
}

}    // namespace

TEST_CASE("vt parser baseline", "[bench][vt]") {
  static st::Parser parser;
  Buffer& ascii = ascii_buffer();
  Buffer& mixed = mixed_buffer();
  fill_ascii(ascii);
  fill_mixed(mixed);
  BENCHMARK("parse_64k_ascii") {
    CountSink sink;
    parser = st::Parser{};
    st::parser_feed(parser, std::as_bytes(std::span(ascii)), sink);
    return sink.printed;
  };
  BENCHMARK("parse_64k_mixed_sgr_utf8") {
    CountSink sink;
    parser = st::Parser{};
    st::parser_feed(parser, std::as_bytes(std::span(mixed)), sink);
    return sink.printed + sink.events;
  };
}
