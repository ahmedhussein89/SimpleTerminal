#pragma once

// VT parser: Paul Williams' DEC/ANSI state machine (https://vt100.net/emu/dec_ansi_parser),
// table-driven, plus UTF-8 decoding in the ground state and an ASCII run fast path.
//
// Interface. `Parser` is plain data. `parser_feed` is a free function template that
// pushes events into a `Sink` by calling the free functions below through ADL. The
// Sink type provides them in its own namespace (no virtual, no std::function).
// Every hook is called synchronously from inside parser_feed; spans and views are
// valid only during the call.
//
//   vt_print_ascii(sink, std::span<const char> run)   run of printable ASCII 0x20-0x7E
//   vt_print_char(sink, char32_t cp)                  one decoded non-ASCII code point
//                                                     (U+FFFD for invalid UTF-8)
//   vt_execute(sink, char c0)                         C0 control (0x00-0x1F)
//   vt_esc_dispatch(sink, char final, string_view intermediates)
//   vt_csi_dispatch(sink, const VtSequence&)
//   vt_osc_dispatch(sink, std::span<const char> payload, bool truncated)
//   vt_dcs_hook(sink, const VtSequence&)
//   vt_dcs_put(sink, std::span<const char> bytes)
//   vt_dcs_unhook(sink)
//
// Behaviour the Sink can rely on:
//  - Printable text arrives as print_ascii runs and print_char calls. A run that
//    crosses a feed() boundary is delivered as two print_ascii calls; everything
//    else is independent of how the byte stream is split across calls.
//  - 8-bit C1 controls (0x80-0x9F) are NOT recognised: the terminal is always in
//    UTF-8 mode, so every byte >= 0x80 is UTF-8 data. Use the 7-bit forms (ESC [,
//    ESC ], ESC P, ESC \ ...). Outside the ground state a byte >= 0x80 is ignored,
//    except inside OSC (kept in the payload) and DCS passthrough (passed to put).
//  - Invalid UTF-8 yields one U+FFFD per maximal invalid prefix (WHATWG rules:
//    overlongs, surrogates and > U+10FFFF are rejected). A sequence cut short by
//    another byte emits U+FFFD, then that byte is processed normally.
//  - C0 controls execute in ground, escape and CSI states without leaving them (as
//    in the Williams chart). In OSC and DCS they are ignored or passed through.
//    BEL ends an OSC (xterm); ESC ends OSC, DCS and SOS/PM/APC (ESC \ is ST and
//    reaches the Sink as esc_dispatch('\\', "")); a Sink ignores that one.
//  - CAN (0x18) and SUB (0x1A) abort the current sequence, call vt_execute and go
//    to ground. An aborted OSC is not dispatched; an aborted DCS is unhooked.
//  - DEL (0x7F) is ignored everywhere except in the OSC payload.
//  - Parameters: at most kVtMaxParams values, each clamped to 65535; a missing
//    value is 0. ':' starts a subparameter (bit i of sub_mask is set if value i
//    follows a ':'), so SGR 38:2::r:g:b gives values 38 2 0 r g b, sub_mask 0b111110.
//    More than kVtMaxParams values, more than kVtMaxIntermediates intermediates,
//    or a malformed sequence: the whole sequence is ignored (nothing dispatched).
//  - OSC payload is the raw text after "ESC ]" (for example "0;title"), at most
//    kVtOscMax bytes; the rest is dropped and `truncated` is true.
//  - SOS, PM and APC strings are swallowed without events.
//
// A Parser is about 4.3 KB. Keep it in static or arena storage, not in a hot stack frame.

#include <algorithm>
#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <span>
#include <string_view>

namespace st {

inline constexpr std::size_t kVtMaxParams = 32;
inline constexpr std::size_t kVtMaxIntermediates = 2;
inline constexpr std::size_t kVtOscMax = 4096;
inline constexpr char32_t kReplacementChar = 0xFFFD;

// Byte values the state machine cares about.
inline constexpr std::uint8_t kByteBel = 0x07;
inline constexpr std::uint8_t kByteCan = 0x18;
inline constexpr std::uint8_t kByteSub = 0x1A;
inline constexpr std::uint8_t kByteEsc = 0x1B;
inline constexpr std::uint8_t kByteUnitSep = 0x1F;    // last C0 control
inline constexpr std::uint8_t kByteDel = 0x7F;
inline constexpr std::uint8_t kByteHighFirst = 0x80;    // first byte that is not ASCII
inline constexpr std::uint8_t kByteMax = 0xFF;
inline constexpr std::size_t kByteValues = 256;
inline constexpr std::uint8_t kPrintCount = 0x5F;    // printable ASCII: ' ' (0x20) .. '~' (0x7E)

// UTF-8 decoding constants (see vt_utf8_feed).
inline constexpr std::uint8_t kContLow = 0x80;    // continuation bytes are 0x80..0xBF
inline constexpr std::uint8_t kContHigh = 0xBF;

enum class VtState : std::uint8_t {
  Ground,
  Escape,
  EscapeIntermediate,
  CsiEntry,
  CsiParam,
  CsiIntermediate,
  CsiIgnore,
  DcsEntry,
  DcsParam,
  DcsIntermediate,
  DcsPassthrough,
  DcsIgnore,
  OscString,
  SosPmApcString,
};
inline constexpr std::size_t kVtStateCount = 14;

enum class VtAction : std::uint8_t {
  Ignore,
  Print,
  Execute,
  Collect,
  Param,
  EscDispatch,
  CsiDispatch,
  Put,
  OscPut,
};

struct Parser {
  VtState state = VtState::Ground;

  // UTF-8 decoder (ground state only). utf8_need is the number of continuation bytes
  // still expected; the next one must lie in [utf8_lo, utf8_hi].
  std::uint8_t utf8_need = 0;
  std::uint8_t utf8_lo = kContLow;
  std::uint8_t utf8_hi = kContHigh;
  char32_t utf8_cp = 0;

  // Current CSI / DCS / ESC sequence.
  char marker = 0;    // '<' '=' '>' '?' or 0
  std::uint8_t inter_count = 0;
  std::array<char, kVtMaxIntermediates> inter{};
  bool ignore = false;         // the sequence is malformed or too long: dispatch nothing
  bool has_param = false;      // a digit, ';' or ':' was seen, so a value is pending
  bool next_is_sub = false;    // the pending value follows a ':'
  std::uint32_t cur = 0;
  std::uint8_t param_count = 0;
  std::uint32_t sub_mask = 0;
  std::array<std::uint16_t, kVtMaxParams> params{};

  // OSC payload.
  std::uint16_t osc_len = 0;
  bool osc_truncated = false;
  std::array<char, kVtOscMax> osc{};
};

// CSI dispatch and DCS hook. For DCS, `final` is the byte that selects the string.
struct VtSequence {
  char final = 0;
  char marker = 0;
  std::string_view intermediates;
  std::span<const std::uint16_t> params;
  std::uint32_t sub_mask = 0;
};

[[nodiscard]] constexpr bool vt_param_is_sub(const VtSequence& seq, std::size_t index) noexcept {
  return ((seq.sub_mask >> index) & 1U) != 0;
}

template <typename Type>
concept VtSink = requires(
    Type& sink, std::span<const char> text, char chr, std::string_view view, const VtSequence& seq, char32_t point, bool flag) {
  vt_print_ascii(sink, text);
  vt_print_char(sink, point);
  vt_execute(sink, chr);
  vt_esc_dispatch(sink, chr, view);
  vt_csi_dispatch(sink, seq);
  vt_osc_dispatch(sink, text, flag);
  vt_dcs_hook(sink, seq);
  vt_dcs_put(sink, text);
  vt_dcs_unhook(sink);
};

// ---- transition table (built at compile time) ----

struct VtEntry {
  VtAction action = VtAction::Ignore;
  VtState next = VtState::Ground;
};
using VtTable = std::array<std::array<VtEntry, kByteValues>, kVtStateCount>;

namespace vt_detail {

constexpr VtTable make_table() noexcept {
  using enum VtAction;
  using enum VtState;
  VtTable table{};
  for(std::size_t idx = 0; idx < kVtStateCount; ++idx) {
    for(auto& entry : table.at(idx)) {
      entry = {.action = Ignore, .next = static_cast<VtState>(idx)};
    }
  }
  // Sets bytes [first, last] of `state`. Staying in `state` is written as next == state.
  const auto set = [&table](VtState state, unsigned first, unsigned last, VtAction action, VtState next) {
    for(unsigned byte = first; byte <= last; ++byte) {
      table.at(static_cast<std::size_t>(state)).at(byte) = {.action = action, .next = next};
    }
  };
  // The C0 controls; CAN, SUB and ESC are overridden at the end.
  const auto controls = [&set](VtState state, VtAction action) { set(state, 0, kByteUnitSep, action, state); };

  controls(Ground, Execute);
  set(Ground, ' ', '~', Print, Ground);

  controls(Escape, Execute);
  set(Escape, ' ', '/', Collect, EscapeIntermediate);
  set(Escape, '0', '~', EscDispatch, Ground);
  set(Escape, 'P', 'P', Ignore, DcsEntry);
  set(Escape, 'X', 'X', Ignore, SosPmApcString);
  set(Escape, '[', '[', Ignore, CsiEntry);
  set(Escape, ']', ']', Ignore, OscString);
  set(Escape, '^', '_', Ignore, SosPmApcString);    // ^ is PM, _ is APC

  controls(EscapeIntermediate, Execute);
  set(EscapeIntermediate, ' ', '/', Collect, EscapeIntermediate);
  set(EscapeIntermediate, '0', '~', EscDispatch, Ground);

  controls(CsiEntry, Execute);
  set(CsiEntry, ' ', '/', Collect, CsiIntermediate);
  set(CsiEntry, '0', ';', Param, CsiParam);      // digits, ':' and ';'
  set(CsiEntry, '<', '?', Collect, CsiParam);    // private marker
  set(CsiEntry, '@', '~', CsiDispatch, Ground);

  controls(CsiParam, Execute);
  set(CsiParam, ' ', '/', Collect, CsiIntermediate);
  set(CsiParam, '0', ';', Param, CsiParam);
  set(CsiParam, '<', '?', Ignore, CsiIgnore);
  set(CsiParam, '@', '~', CsiDispatch, Ground);

  controls(CsiIntermediate, Execute);
  set(CsiIntermediate, ' ', '/', Collect, CsiIntermediate);
  set(CsiIntermediate, '0', '?', Ignore, CsiIgnore);
  set(CsiIntermediate, '@', '~', CsiDispatch, Ground);

  controls(CsiIgnore, Execute);
  set(CsiIgnore, '@', '~', Ignore, Ground);

  set(DcsEntry, ' ', '/', Collect, DcsIntermediate);
  set(DcsEntry, '0', ';', Param, DcsParam);
  set(DcsEntry, '<', '?', Collect, DcsParam);
  set(DcsEntry, '@', '~', Ignore, DcsPassthrough);

  set(DcsParam, ' ', '/', Collect, DcsIntermediate);
  set(DcsParam, '0', ';', Param, DcsParam);
  set(DcsParam, '<', '?', Ignore, DcsIgnore);
  set(DcsParam, '@', '~', Ignore, DcsPassthrough);

  set(DcsIntermediate, ' ', '/', Collect, DcsIntermediate);
  set(DcsIntermediate, '0', '?', Ignore, DcsIgnore);
  set(DcsIntermediate, '@', '~', Ignore, DcsPassthrough);

  set(DcsPassthrough, 0, '~', Put, DcsPassthrough);
  set(DcsPassthrough, kByteHighFirst, kByteMax, Put, DcsPassthrough);

  set(OscString, ' ', kByteDel, OscPut, OscString);
  set(OscString, kByteHighFirst, kByteMax, OscPut, OscString);
  set(OscString, kByteBel, kByteBel, Ignore, Ground);    // BEL ends the string (xterm)

  // "Anywhere" transitions override everything above.
  for(std::size_t idx = 0; idx < kVtStateCount; ++idx) {
    const auto state = static_cast<VtState>(idx);
    set(state, kByteCan, kByteCan, Execute, Ground);
    set(state, kByteSub, kByteSub, Execute, Ground);
    set(state, kByteEsc, kByteEsc, Ignore, Escape);
  }
  return table;
}

}    // namespace vt_detail

inline constexpr VtTable kVtTable = vt_detail::make_table();

// ---- helpers that do not depend on the Sink (vt_parser.cpp) ----

enum class Utf8Result : std::uint8_t {
  Pending,            // byte consumed, more continuation bytes needed
  Complete,           // byte consumed, code point is in utf8_cp
  Invalid,            // byte consumed, emit U+FFFD
  InvalidReprocess    // byte NOT consumed (it broke a sequence): emit U+FFFD, then feed it again
};

[[nodiscard]] Utf8Result vt_utf8_feed(Parser& parser, std::uint8_t byte) noexcept;
void vt_clear(Parser& parser) noexcept;
void vt_collect(Parser& parser, char chr) noexcept;
void vt_param(Parser& parser, char chr) noexcept;
void vt_finish_params(Parser& parser) noexcept;
void vt_osc_put(Parser& parser, char chr) noexcept;

[[nodiscard]] inline VtSequence vt_sequence(const Parser& parser, char final) noexcept {
  return {.final = final,
          .marker = parser.marker,
          .intermediates = std::string_view(parser.inter.data(), parser.inter_count),
          .params = std::span<const std::uint16_t>(parser.params.data(), parser.param_count),
          .sub_mask = parser.sub_mask};
}

// ---- the state machine ----

namespace vt_detail {

[[nodiscard]] constexpr bool is_ascii_print(char chr) noexcept {
  return static_cast<std::uint8_t>(static_cast<std::uint8_t>(chr) - ' ') < kPrintCount;
}

// Leaving a state: close OSC strings and DCS hooks.
template <VtSink Sink>
void run_exit(Parser& parser, std::uint8_t byte, Sink& sink) {
  if(parser.state == VtState::OscString) {
    if(byte != kByteCan && byte != kByteSub) {    // CAN and SUB cancel the string
      vt_osc_dispatch(sink, std::span<const char>(parser.osc.data(), parser.osc_len), parser.osc_truncated);
    }
  } else if(parser.state == VtState::DcsPassthrough) {
    vt_dcs_unhook(sink);
  }
}

// The transition action. `rest` starts at the byte being processed.
template <VtSink Sink>
void run_action(Parser& parser, VtAction action, std::span<const char> rest, Sink& sink) {
  const char chr = rest.front();
  switch(action) {
  case VtAction::Ignore:
    break;
  case VtAction::Print:
    vt_print_ascii(sink, rest.first(1));
    break;
  case VtAction::Execute:
    vt_execute(sink, chr);
    break;
  case VtAction::Collect:
    vt_collect(parser, chr);
    break;
  case VtAction::Param:
    vt_param(parser, chr);
    break;
  case VtAction::EscDispatch:
    if(!parser.ignore) {
      vt_esc_dispatch(sink, chr, std::string_view(parser.inter.data(), parser.inter_count));
    }
    break;
  case VtAction::CsiDispatch:
    if(!parser.ignore) {
      vt_finish_params(parser);
    }
    if(!parser.ignore) {
      vt_csi_dispatch(sink, vt_sequence(parser, chr));
    }
    break;
  case VtAction::Put:
    vt_dcs_put(sink, rest.first(1));
    break;
  case VtAction::OscPut:
    vt_osc_put(parser, chr);
    break;
  }
}

// Entering a state. Returns the state to enter: a DCS whose header was malformed is
// swallowed (DcsIgnore) instead of hooked.
template <VtSink Sink>
[[nodiscard]] VtState run_entry(Parser& parser, VtState next, char final, Sink& sink) {
  switch(next) {
  case VtState::Escape:
  case VtState::CsiEntry:
  case VtState::DcsEntry:
    vt_clear(parser);
    break;
  case VtState::OscString:
    parser.osc_len = 0;
    parser.osc_truncated = false;
    break;
  case VtState::DcsPassthrough:
    vt_finish_params(parser);
    if(parser.ignore) {
      return VtState::DcsIgnore;
    }
    vt_dcs_hook(sink, vt_sequence(parser, final));
    break;
  default:
    break;
  }
  return next;
}

// Runs one byte through the table: exit action, transition action, entry action.
template <VtSink Sink>
void step(Parser& parser, std::span<const char> rest, Sink& sink) {
  const char chr = rest.front();
  const auto byte = static_cast<std::uint8_t>(chr);
  const VtEntry entry = kVtTable.at(static_cast<std::size_t>(parser.state)).at(byte);
  const bool change = entry.next != parser.state || byte == kByteEsc;
  if(change) {
    run_exit(parser, byte, sink);
  }
  run_action(parser, entry.action, rest, sink);
  VtState next = entry.next;
  if(change) {
    next = run_entry(parser, next, chr, sink);
  }
  parser.state = next;
}

// One byte in the ground state that is not part of an ASCII run (>= 0x80, or a
// continuation byte while a UTF-8 sequence is pending). Returns false if the byte
// broke a pending sequence and must be processed again.
template <VtSink Sink>
[[nodiscard]] bool ground_utf8(Parser& parser, std::uint8_t byte, Sink& sink) {
  switch(vt_utf8_feed(parser, byte)) {
  case Utf8Result::Pending:
    return true;
  case Utf8Result::Complete:
    vt_print_char(sink, parser.utf8_cp);
    return true;
  case Utf8Result::Invalid:
    vt_print_char(sink, kReplacementChar);
    return true;
  case Utf8Result::InvalidReprocess:
    vt_print_char(sink, kReplacementChar);
    return false;
  }
  return true;
}

}    // namespace vt_detail

// Feeds a chunk of the byte stream. The chunk may end anywhere, even inside a UTF-8
// sequence or an escape sequence: the state is kept in `parser` for the next call.
template <VtSink Sink>
void parser_feed(Parser& parser, std::span<const std::byte> bytes, Sink& sink) {
  // char may alias any object, so reading the bytes as char is well defined.
  const std::span<const char> text(
      reinterpret_cast<const char*>(bytes.data()), bytes.size());    // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
  std::size_t pos = 0;
  while(pos < text.size()) {
    const std::span<const char> rest = text.subspan(pos);
    if(parser.state == VtState::Ground) {
      if(parser.utf8_need == 0) {
        // ASCII fast path: one print call for the whole run.
        const auto run_end = std::ranges::find_if_not(rest, vt_detail::is_ascii_print);
        const auto run_len = static_cast<std::size_t>(std::distance(rest.begin(), run_end));
        if(run_len > 0) {
          vt_print_ascii(sink, rest.first(run_len));
          pos += run_len;
          continue;
        }
      }
      const auto byte = static_cast<std::uint8_t>(rest.front());
      if(parser.utf8_need != 0 || byte >= kByteHighFirst) {
        if(vt_detail::ground_utf8(parser, byte, sink)) {
          ++pos;
        }
        continue;
      }
    }
    vt_detail::step(parser, rest, sink);
    ++pos;
  }
}

}    // namespace st
