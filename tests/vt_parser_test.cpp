#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include <catch2/catch_test_macros.hpp>

#include "core/vt_parser.hpp"

// Golden event logs. The recording Sink writes every event as text into a fixed
// buffer. Adjacent print_ascii / print_char calls merge into one T[...] group and
// adjacent dcs_put calls into one d[...] group, so a log does not depend on how
// the stream was split across parser_feed calls.
//
//   T[text{U+00E9}]          printed text (non-ASCII as {U+XXXX})
//   X0A                      execute (C0 byte in hex)
//   E{i=<inter> f=<final>}   esc_dispatch
//   C{m=<marker> i=<inter> p=<params> f=<final>}   csi_dispatch; params use ';' and
//                            ':' for subparameters, a missing value shows as 0
//   O{<payload>}             osc_dispatch, followed by '!' if truncated
//   D{...}  d[bytes]  U      dcs_hook, dcs_put group, dcs_unhook
//
// A final byte of '\' (the ST of ESC \) is written as ST.

namespace {

constexpr std::size_t kLogSize = 16384;
constexpr std::size_t kOscOverflow = 1000;    // bytes past kVtOscMax in the truncation test
constexpr std::size_t kTinySize = 64;
constexpr std::uint32_t kDecimal = 10;
constexpr std::uint32_t kHex = 16;
constexpr std::string_view kDigits = "0123456789ABCDEF";

// A fixed text buffer: the log and the generated inputs both use it.
struct Text {
  std::array<char, kLogSize> buf{};
  std::size_t len = 0;
  bool overflow = false;
};

void append(Text& text, std::string_view add) {
  for(const char chr : add) {
    if(text.len >= text.buf.size()) {
      text.overflow = true;
      return;
    }
    text.buf.at(text.len) = chr;
    ++text.len;
  }
}

void append_repeat(Text& text, std::string_view add, std::size_t times) {
  for(std::size_t i = 0; i < times; ++i) {
    append(text, add);
  }
}

[[nodiscard]] std::string_view view(const Text& text) {
  return {text.buf.data(), text.len};
}

void append_num(Text& text, std::uint32_t value, std::uint32_t base, std::size_t min_digits) {
  std::array<char, kTinySize> digits{};
  std::size_t count = 0;
  std::uint32_t rest = value;
  while(rest != 0 || count < min_digits) {
    digits.at(count) = kDigits.at(rest % base);
    ++count;
    rest /= base;
  }
  while(count > 0) {
    --count;
    append(text, std::string_view(&digits.at(count), 1));
  }
}

struct Rec {
  Text log;
  char open = 0;    // 'T' or 'd' while a group is open
  int ascii_calls = 0;
  std::size_t last_param_count = 0;
};

void reset(Rec& rec) {
  rec.log.len = 0;
  rec.log.overflow = false;
  rec.open = 0;
  rec.ascii_calls = 0;
  rec.last_param_count = 0;
}

void close_group(Rec& rec) {
  if(rec.open != 0) {
    append(rec.log, "]");
    rec.open = 0;
  }
}

void open_group(Rec& rec, char kind) {
  if(rec.open != kind) {
    close_group(rec);
    append(rec.log, std::string_view(&kind, 1));
    append(rec.log, "[");
    rec.open = kind;
  }
}

[[nodiscard]] std::string_view finish(Rec& rec) {
  close_group(rec);
  return view(rec.log);
}

void append_final(Rec& rec, char final) {
  if(final == '\\') {
    append(rec.log, "ST");
  } else {
    append(rec.log, std::string_view(&final, 1));
  }
}

void append_seq(Rec& rec, const st::VtSequence& seq) {
  append(rec.log, "{m=");
  if(seq.marker != 0) {
    append(rec.log, std::string_view(&seq.marker, 1));
  }
  append(rec.log, " i=");
  append(rec.log, seq.intermediates);
  append(rec.log, " p=");
  for(std::size_t i = 0; i < seq.params.size(); ++i) {
    if(i > 0) {
      append(rec.log, st::vt_param_is_sub(seq, i) ? ":" : ";");
    }
    append_num(rec.log, seq.params.subspan(i).front(), kDecimal, 1);
  }
  append(rec.log, " f=");
  append_final(rec, seq.final);
  append(rec.log, "}");
}

// The Sink hooks, found by ADL.

void vt_print_ascii(Rec& rec, std::span<const char> run) {
  ++rec.ascii_calls;
  open_group(rec, 'T');
  append(rec.log, std::string_view(run.data(), run.size()));
}

void vt_print_char(Rec& rec, char32_t point) {
  open_group(rec, 'T');
  append(rec.log, "{U+");
  append_num(rec.log, static_cast<std::uint32_t>(point), kHex, 4);
  append(rec.log, "}");
}

void vt_execute(Rec& rec, char chr) {
  close_group(rec);
  append(rec.log, "X");
  append_num(rec.log, static_cast<std::uint8_t>(chr), kHex, 2);
}

void vt_esc_dispatch(Rec& rec, char final, std::string_view inter) {
  close_group(rec);
  append(rec.log, "E{i=");
  append(rec.log, inter);
  append(rec.log, " f=");
  append_final(rec, final);
  append(rec.log, "}");
}

void vt_csi_dispatch(Rec& rec, const st::VtSequence& seq) {
  close_group(rec);
  rec.last_param_count = seq.params.size();
  append(rec.log, "C");
  append_seq(rec, seq);
}

void vt_osc_dispatch(Rec& rec, std::span<const char> payload, bool truncated) {
  close_group(rec);
  append(rec.log, "O{");
  append(rec.log, std::string_view(payload.data(), payload.size()));
  append(rec.log, truncated ? "}!" : "}");
}

void vt_dcs_hook(Rec& rec, const st::VtSequence& seq) {
  close_group(rec);
  append(rec.log, "D");
  append_seq(rec, seq);
}

void vt_dcs_put(Rec& rec, std::span<const char> bytes) {
  open_group(rec, 'd');
  append(rec.log, std::string_view(bytes.data(), bytes.size()));
}

void vt_dcs_unhook(Rec& rec) {
  close_group(rec);
  append(rec.log, "U");
}

static_assert(st::VtSink<Rec>);

// ---- helpers shared by the tests ----

[[nodiscard]] st::Parser& fresh_parser() {
  static st::Parser parser;
  parser = st::Parser{};
  return parser;
}

[[nodiscard]] Rec& primary() {
  static Rec rec;
  return rec;
}

[[nodiscard]] Rec& secondary() {
  static Rec rec;
  return rec;
}

[[nodiscard]] Text& input() {
  static Text text;
  text.len = 0;
  text.overflow = false;
  return text;
}

void feed(st::Parser& parser, Rec& rec, std::string_view chunk) {
  st::parser_feed(parser, std::as_bytes(std::span(chunk.data(), chunk.size())), rec);
}

// Parses `chunk` in one call and returns the log (valid until the next call with `rec`).
[[nodiscard]] std::string_view record(Rec& rec, std::string_view chunk) {
  reset(rec);
  feed(fresh_parser(), rec, chunk);
  REQUIRE(!rec.log.overflow);
  return finish(rec);
}

void expect(std::string_view chunk, std::string_view expected) {
  CHECK(record(primary(), chunk) == expected);
}

}    // namespace

TEST_CASE("table is built at compile time", "[vt]") {
  using st::VtAction;
  using st::VtState;
  constexpr auto entry_at = [](VtState state, std::uint8_t byte) {
    return st::kVtTable.at(static_cast<std::size_t>(state)).at(byte);
  };
  static_assert(entry_at(VtState::Ground, 'A').action == VtAction::Print);
  static_assert(entry_at(VtState::Ground, st::kByteEsc).next == VtState::Escape);
  static_assert(entry_at(VtState::Escape, '[').next == VtState::CsiEntry);
  static_assert(entry_at(VtState::CsiParam, 'm').action == VtAction::CsiDispatch);
  static_assert(entry_at(VtState::OscString, st::kByteBel).next == VtState::Ground);
  SUCCEED();
}

TEST_CASE("plain text is one print run", "[vt]") {
  expect("hello world", "T[hello world]");
  CHECK(primary().ascii_calls == 1);
  expect("", "");
}

TEST_CASE("the ASCII run stops at controls and escapes", "[vt]") {
  expect("ab\x1b[Hcd", "T[ab]C{m= i= p= f=H}T[cd]");
  CHECK(primary().ascii_calls == 2);
  expect("abc\r\ndef", "T[abc]X0DX0AT[def]");
  CHECK(primary().ascii_calls == 2);
}

TEST_CASE("DEL is ignored in ground", "[vt]") {
  expect(
      "a\x7f"
      "b",
      "T[ab]");
}

TEST_CASE("CSI cursor moves mixed with text", "[vt]") {
  expect("ab\x1b[2;5Hcd\r\n", "T[ab]C{m= i= p=2;5 f=H}T[cd]X0DX0A");
  expect("\x1b[H", "C{m= i= p= f=H}");
  expect("\x1b[;5H", "C{m= i= p=0;5 f=H}");
  expect("\x1b[5;H", "C{m= i= p=5;0 f=H}");
  expect("\x1b[?25h", "C{m=? i= p=25 f=h}");
  expect("\x1b[?1$p", "C{m=? i=$ p=1 f=p}");
  expect("\x1b[>c", "C{m=> i= p= f=c}");
}

TEST_CASE("SGR color forms", "[vt]") {
  expect("\x1b[0;1;31m", "C{m= i= p=0;1;31 f=m}");
  expect("\x1b[38;5;196m", "C{m= i= p=38;5;196 f=m}");
  expect("\x1b[38;2;10;20;30m", "C{m= i= p=38;2;10;20;30 f=m}");
  expect("\x1b[38:2::10:20:30m", "C{m= i= p=38:2:0:10:20:30 f=m}");
  expect("\x1b[38:5:9m", "C{m= i= p=38:5:9 f=m}");
  expect("\x1b[4:3m", "C{m= i= p=4:3 f=m}");
  expect("\x1b[1;38:5:9;4m", "C{m= i= p=1;38:5:9;4 f=m}");
}

TEST_CASE("UTF-8 multibyte", "[vt]") {
  expect("h\xC3\xA9llo \xE2\x82\xAC \xF0\x9F\x98\x80", "T[h{U+00E9}llo {U+20AC} {U+1F600}]");
  expect("\xC2\x80\xDF\xBF\xE0\xA0\x80\xEF\xBF\xBF\xF0\x90\x80\x80\xF4\x8F\xBF\xBF",
         "T[{U+0080}{U+07FF}{U+0800}{U+FFFF}{U+10000}{U+10FFFF}]");
}

TEST_CASE("invalid UTF-8 becomes U+FFFD", "[vt]") {
  expect("\xFF", "T[{U+FFFD}]");
  expect("\x80", "T[{U+FFFD}]");
  expect("a\xC3(b", "T[a{U+FFFD}(b]");
  expect("\xC0\xAF", "T[{U+FFFD}{U+FFFD}]");                            // overlong
  expect("\xE0\x80\xAF", "T[{U+FFFD}{U+FFFD}{U+FFFD}]");                // overlong
  expect("\xED\xA0\x80", "T[{U+FFFD}{U+FFFD}{U+FFFD}]");                // surrogate
  expect("\xF4\x90\x80\x80", "T[{U+FFFD}{U+FFFD}{U+FFFD}{U+FFFD}]");    // above U+10FFFF
  expect(
      "\xE2\x82"
      "A",
      "T[{U+FFFD}A]");    // truncated, then ASCII
  expect("\xE2\x82\x1B[H", "T[{U+FFFD}]C{m= i= p= f=H}");
  expect("\xE2\x82\r", "T[{U+FFFD}]X0D");
}

TEST_CASE("incomplete UTF-8 persists across feed calls", "[vt]") {
  Rec& rec = primary();
  st::Parser& parser = fresh_parser();
  reset(rec);
  feed(parser, rec, "\xE2");
  feed(parser, rec, "\x82");
  CHECK(finish(rec).empty());
  feed(parser, rec, "\xAC");
  CHECK(finish(rec) == "T[{U+20AC}]");
}

TEST_CASE("ESC inside CSI aborts and restarts", "[vt]") {
  expect("\x1b[1;2\x1b[3H", "C{m= i= p=3 f=H}");
  expect("\x1b[1;2\x1bMx", "E{i= f=M}T[x]");
  expect("\x1b\x1b[H", "C{m= i= p= f=H}");
}

TEST_CASE("CAN and SUB cancel", "[vt]") {
  expect("\x1b[12\x18X", "X18T[X]");
  expect(
      "\x1b[12\x1a"
      "X",
      "X1AT[X]");
  expect(
      "\x1b]0;title\x18"
      "after",
      "X18T[after]");
  expect("\x1bPqxy\x18z", "D{m= i= p= f=q}d[xy]UX18T[z]");
}

TEST_CASE("C0 inside CSI executes without aborting", "[vt]") {
  expect("\x1b[1\n;2\rH", "X0AX0DC{m= i= p=1;2 f=H}");
  expect("\x1b[\x07m", "X07C{m= i= p= f=m}");
}

TEST_CASE("OSC terminated by BEL and by ST", "[vt]") {
  expect("\x1b]0;hello\x07x", "O{0;hello}T[x]");
  expect("\x1b]2;win\x1b\\x", "O{2;win}E{i= f=ST}T[x]");
  expect("\x1b]0;h\xC3\xA9\x07", "O{0;h\xC3\xA9}");
  expect("\x1b]0;a\nb\x07", "O{0;ab}");    // C0 other than BEL is ignored
  expect("\x1b]\x07", "O{}");
}

TEST_CASE("OSC payload is truncated at kVtOscMax", "[vt]") {
  Text& buf = input();
  append(buf, "\x1b]");
  append_repeat(buf, "a", st::kVtOscMax + kOscOverflow);
  append(buf, "\x07z");
  const std::string_view log = record(primary(), view(buf));
  constexpr std::string_view kTail = "}!T[z]";
  REQUIRE(log.size() == 2 + st::kVtOscMax + kTail.size());
  CHECK(log.substr(0, 2) == "O{");
  CHECK(log.substr(log.size() - kTail.size()) == kTail);
}

TEST_CASE("OSC payload of exactly kVtOscMax is not truncated", "[vt]") {
  Text& buf = input();
  append(buf, "\x1b]");
  append_repeat(buf, "b", st::kVtOscMax);
  append(buf, "\x07");
  const std::string_view log = record(primary(), view(buf));
  REQUIRE(log.size() == 2 + st::kVtOscMax + 1);
  CHECK(log.back() == '}');
}

TEST_CASE("DCS hook, passthrough and unhook", "[vt]") {
  expect("\x1bP1;2$qabc\x1b\\", "D{m= i=$ p=1;2 f=q}d[abc]UE{i= f=ST}");
  expect(
      "\x1bP"
      "q\x1b\\",
      "D{m= i= p= f=q}UE{i= f=ST}");
  expect("\x1bP>1pab\ncd\x1b\\x", "D{m=> i= p=1 f=p}d[ab\ncd]UE{i= f=ST}T[x]");
}

TEST_CASE("DCS with too many parameters is ignored", "[vt]") {
  Text& buf = input();
  append(buf, "\x1bP");
  append_repeat(buf, "1;", st::kVtMaxParams + 1);
  append(buf, "qx\x1b\\y");
  CHECK(record(primary(), view(buf)) == "E{i= f=ST}T[y]");
}

TEST_CASE("SOS PM APC strings are swallowed", "[vt]") {
  expect("\x1b_xyz\x1b\\a", "E{i= f=ST}T[a]");
  expect("\x1bXabc\x1b\\", "E{i= f=ST}");
  expect("\x1b^pm\x07still\x1b\\", "E{i= f=ST}");
}

TEST_CASE("ESC dispatch with intermediates", "[vt]") {
  expect("\x1b(B", "E{i=( f=B}");
  expect("\x1b M", "E{i=  f=M}");
  expect(
      "\x1b"
      "7\x1b"
      "8",
      "E{i= f=7}E{i= f=8}");
  expect("\x1b\nM", "X0AE{i= f=M}");    // C0 executes inside escape without aborting it
}

TEST_CASE("parameter values clamp and the count is limited", "[vt]") {
  expect("\x1b[99999999;70000;65535;65536H", "C{m= i= p=65535;65535;65535;65535 f=H}");

  Text& exact = input();
  append(exact, "\x1b[");
  append_repeat(exact, "1;", st::kVtMaxParams - 1);
  append(exact, "2m");
  static_cast<void>(record(primary(), view(exact)));
  CHECK(primary().last_param_count == st::kVtMaxParams);    // exactly the maximum is fine

  Text& over = input();
  append(over, "\x1b[");
  append_repeat(over, "1;", st::kVtMaxParams + 1);
  append(over, "mx");
  CHECK(record(primary(), view(over)) == "T[x]");    // more than the maximum: ignored
}

TEST_CASE("malformed sequences are ignored", "[vt]") {
  expect("\x1b[!!!px", "T[x]");    // too many intermediates
  expect("\x1b[1$2mx", "T[x]");    // parameter after intermediate
  expect("\x1b[1?hx", "T[x]");     // private marker after parameter
  expect("\x1b[1\x1b[2mx", "C{m= i= p=2 f=m}T[x]");
  expect("\x1b   Fx", "T[x]");    // too many ESC intermediates
}

TEST_CASE("8-bit C1 bytes are UTF-8 data, not controls", "[vt]") {
  expect(
      "\x9b"
      "1m",
      "T[{U+FFFD}1m]");                 // lone 0x9B is invalid UTF-8
  expect("\xC2\x9B", "T[{U+009B}]");    // U+009B is just a code point
  expect(
      "\x1b[\x9b"
      "1mx",
      "C{m= i= p=1 f=m}T[x]");    // outside ground and OSC/DCS, bytes >= 0x80 are ignored
}

TEST_CASE("the parser state persists across feed calls", "[vt]") {
  Rec& rec = primary();
  st::Parser& parser = fresh_parser();
  reset(rec);
  feed(parser, rec, "\x1b[3");
  feed(parser, rec, "8;5;");
  feed(parser, rec, "9");
  CHECK(finish(rec).empty());
  feed(parser, rec, "m");
  CHECK(finish(rec) == "C{m= i= p=38;5;9 f=m}");
}

TEST_CASE("any split of the stream gives the same events", "[vt]") {
  constexpr auto kSamples = std::to_array<std::string_view>({
      "plain text only",
      "ab\x1b[2;5Hcd\r\n\x1b[?25l\x1b[38:2::10:20:30;1m!",
      "h\xC3\xA9llo \xE2\x82\xAC \xF0\x9F\x98\x80 end",
      "bad \xE2\x82 \xFF \xC0\xAF \xED\xA0\x80 \xF4\x90\x80\x80 \xE2\x82\x1B[H",
      "\x1b]0;ti\xC3\xA9tle\x07x\x1b]2;win\x1b\\y",
      "\x1bP1;2$qdata\x1b\\z\x1bPqab\x18!",
      "\x1b[1;2\x1b[3H\x1b[12\x18X\x1b[1\n;2\rH\x1b_apc\x1b\\",
      "\x1b(B\x1b M\x1b[!!!p\x1b[99999999;1H\x1b]0;q\x18r",
  });
  static Text reference;
  Rec& split = secondary();
  for(const std::string_view sample : kSamples) {
    reference.len = 0;
    append(reference, record(primary(), sample));
    REQUIRE(!reference.overflow);
    const std::string_view expected = view(reference);

    for(std::size_t cut = 0; cut <= sample.size(); ++cut) {
      reset(split);
      st::Parser& parser = fresh_parser();
      feed(parser, split, sample.substr(0, cut));
      feed(parser, split, sample.substr(cut));
      REQUIRE(finish(split) == expected);
    }

    reset(split);
    st::Parser& parser = fresh_parser();
    for(std::size_t i = 0; i < sample.size(); ++i) {
      feed(parser, split, sample.substr(i, 1));
    }
    REQUIRE(finish(split) == expected);
  }
}
