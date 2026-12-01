#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <string_view>

#include "core/vt_parser.hpp"

// Feeds the input to the parser whole and split in two at an input-derived offset,
// and aborts if the two runs differ. Every event is folded into a streaming hash, one
// byte at a time, so the hash does not depend on how a print_ascii or dcs_put run was
// cut by the split. The split-invariant part is therefore the whole event sequence
// with printed ASCII and DCS data flattened to bytes; only call counts may differ.

namespace {

constexpr std::uint64_t kHashSeed = 0xCBF29CE484222325ULL;
constexpr std::uint64_t kHashPrime = 0x100000001B3ULL;

enum class Tag : std::uint8_t { Ascii = 1, Char, Execute, Esc, Csi, Osc, DcsHook, DcsPut, DcsUnhook };

// Counting sink: a hash of all events. Every span and view argument is read, so an
// out-of-bounds span trips ASan.
struct HashSink {
  std::uint64_t hash = kHashSeed;
};

void mix(HashSink& sink, std::uint64_t value) {
  sink.hash = (sink.hash ^ value) * kHashPrime;
}

void mix_tag(HashSink& sink, Tag tag) {
  mix(sink, static_cast<std::uint64_t>(tag));
}

void mix_text(HashSink& sink, std::span<const char> text) {
  for(const char chr : text) {
    mix(sink, static_cast<std::uint8_t>(chr));
  }
}

void mix_sequence(HashSink& sink, const st::VtSequence& seq) {
  mix(sink, static_cast<std::uint8_t>(seq.final));
  mix(sink, static_cast<std::uint8_t>(seq.marker));
  mix(sink, seq.intermediates.size());
  mix_text(sink, std::span<const char>(seq.intermediates.data(), seq.intermediates.size()));
  mix(sink, seq.params.size());
  for(const std::uint16_t value : seq.params) {
    mix(sink, value);
  }
  mix(sink, seq.sub_mask);
}

void vt_print_ascii(HashSink& sink, std::span<const char> run) {
  for(const char chr : run) {    // one event per byte: independent of run splits
    mix_tag(sink, Tag::Ascii);
    mix(sink, static_cast<std::uint8_t>(chr));
  }
}

void vt_print_char(HashSink& sink, char32_t point) {
  mix_tag(sink, Tag::Char);
  mix(sink, static_cast<std::uint32_t>(point));
}

void vt_execute(HashSink& sink, char chr) {
  mix_tag(sink, Tag::Execute);
  mix(sink, static_cast<std::uint8_t>(chr));
}

void vt_esc_dispatch(HashSink& sink, char final, std::string_view intermediates) {
  mix_tag(sink, Tag::Esc);
  mix(sink, static_cast<std::uint8_t>(final));
  mix_text(sink, std::span<const char>(intermediates.data(), intermediates.size()));
}

void vt_csi_dispatch(HashSink& sink, const st::VtSequence& seq) {
  mix_tag(sink, Tag::Csi);
  mix_sequence(sink, seq);
}

void vt_osc_dispatch(HashSink& sink, std::span<const char> payload, bool truncated) {
  mix_tag(sink, Tag::Osc);
  mix(sink, truncated ? 1U : 0U);
  mix(sink, payload.size());
  mix_text(sink, payload);
}

void vt_dcs_hook(HashSink& sink, const st::VtSequence& seq) {
  mix_tag(sink, Tag::DcsHook);
  mix_sequence(sink, seq);
}

void vt_dcs_put(HashSink& sink, std::span<const char> bytes) {
  for(const char chr : bytes) {    // flattened, like print_ascii
    mix_tag(sink, Tag::DcsPut);
    mix(sink, static_cast<std::uint8_t>(chr));
  }
}

void vt_dcs_unhook(HashSink& sink) {
  mix_tag(sink, Tag::DcsUnhook);
}

static_assert(st::VtSink<HashSink>);

st::Parser g_parser;    // about 4.3 KB: static storage, reset per input

}    // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size);

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  // The first input byte picks the split point; the rest is the stream.
  if(size == 0) {
    return 0;
  }
  const std::size_t split_seed = data[0];
  const std::span<const std::byte> stream(reinterpret_cast<const std::byte*>(data) + 1, size - 1);    // NOLINT
  const std::size_t split = stream.empty() ? 0 : split_seed % (stream.size() + 1);

  HashSink whole;
  g_parser = st::Parser{};
  st::parser_feed(g_parser, stream, whole);

  HashSink halves;
  g_parser = st::Parser{};
  st::parser_feed(g_parser, stream.first(split), halves);
  st::parser_feed(g_parser, stream.subspan(split), halves);

  if(whole.hash != halves.hash) {
    std::abort();
  }
  return 0;
}
