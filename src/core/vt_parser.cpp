#include "core/vt_parser.hpp"

#include <algorithm>

namespace st {

namespace {

constexpr std::uint32_t kParamMax = 0xFFFF;
constexpr std::uint32_t kDecimalBase = 10;

// UTF-8 lead bytes and the payload bits they carry.
constexpr std::uint8_t kLead2First = 0xC2;    // 0xC0 and 0xC1 would be overlong
constexpr std::uint8_t kLead2Last = 0xDF;
constexpr std::uint8_t kLead3First = 0xE0;
constexpr std::uint8_t kLead3Last = 0xEF;
constexpr std::uint8_t kLead3Surrogate = 0xED;    // ED A0..BF would encode U+D800..DFFF
constexpr std::uint8_t kLead4First = 0xF0;
constexpr std::uint8_t kLead4Last = 0xF4;    // 0xF5.. would be above U+10FFFF
constexpr std::uint8_t kPayload2 = 0x1F;
constexpr std::uint8_t kPayload3 = 0x0F;
constexpr std::uint8_t kPayload4 = 0x07;
constexpr std::uint8_t kPayloadCont = 0x3F;
constexpr unsigned kContBits = 6;

// Narrowed second-byte ranges that reject overlongs, surrogates and > U+10FFFF.
constexpr std::uint8_t kSecondAfterE0 = 0xA0;
constexpr std::uint8_t kSecondAfterEd = 0x9F;    // upper bound
constexpr std::uint8_t kSecondAfterF0 = 0x90;
constexpr std::uint8_t kSecondAfterF4 = 0x8F;    // upper bound

// Appends the pending value to params[].
void push_param(Parser& parser) noexcept {
  if(parser.param_count >= kVtMaxParams) {
    parser.ignore = true;
    return;
  }
  parser.params.at(parser.param_count) = static_cast<std::uint16_t>(parser.cur);
  if(parser.next_is_sub) {
    parser.sub_mask |= 1U << parser.param_count;
  }
  ++parser.param_count;
}

}    // namespace

Utf8Result vt_utf8_feed(Parser& parser, std::uint8_t byte) noexcept {
  if(parser.utf8_need != 0) {
    if(byte < parser.utf8_lo || byte > parser.utf8_hi) {
      parser.utf8_need = 0;
      return Utf8Result::InvalidReprocess;
    }
    parser.utf8_cp = (parser.utf8_cp << kContBits) | (byte & kPayloadCont);
    parser.utf8_lo = kContLow;
    parser.utf8_hi = kContHigh;
    --parser.utf8_need;
    return parser.utf8_need == 0 ? Utf8Result::Complete : Utf8Result::Pending;
  }

  // Lead byte. [low, high] is the allowed range of the second byte.
  std::uint8_t need = 0;
  std::uint8_t low = kContLow;
  std::uint8_t high = kContHigh;
  if(byte >= kLead2First && byte <= kLead2Last) {
    need = 1;
    parser.utf8_cp = byte & kPayload2;
  } else if(byte >= kLead3First && byte <= kLead3Last) {
    need = 2;
    parser.utf8_cp = byte & kPayload3;
    if(byte == kLead3First) {
      low = kSecondAfterE0;
    } else if(byte == kLead3Surrogate) {
      high = kSecondAfterEd;
    }
  } else if(byte >= kLead4First && byte <= kLead4Last) {
    need = 3;
    parser.utf8_cp = byte & kPayload4;
    if(byte == kLead4First) {
      low = kSecondAfterF0;
    } else if(byte == kLead4Last) {
      high = kSecondAfterF4;
    }
  } else {
    return Utf8Result::Invalid;    // stray continuation, C0/C1 overlong lead, F5-FF
  }
  parser.utf8_need = need;
  parser.utf8_lo = low;
  parser.utf8_hi = high;
  return Utf8Result::Pending;
}

void vt_clear(Parser& parser) noexcept {
  parser.marker = 0;
  parser.inter_count = 0;
  parser.ignore = false;
  parser.has_param = false;
  parser.next_is_sub = false;
  parser.cur = 0;
  parser.param_count = 0;
  parser.sub_mask = 0;
}

void vt_collect(Parser& parser, char chr) noexcept {
  if(chr >= '0') {    // '<' '=' '>' '?' private marker
    parser.marker = chr;
  } else if(parser.inter_count < kVtMaxIntermediates) {
    parser.inter.at(parser.inter_count) = chr;
    ++parser.inter_count;
  } else {
    parser.ignore = true;
  }
}

void vt_param(Parser& parser, char chr) noexcept {
  parser.has_param = true;
  if(chr >= '0' && chr <= '9') {
    parser.cur = std::min((parser.cur * kDecimalBase) + static_cast<std::uint32_t>(chr - '0'), kParamMax);
    return;
  }
  // ';' or ':' ends the current value.
  push_param(parser);
  parser.next_is_sub = chr == ':';
  parser.cur = 0;
}

void vt_finish_params(Parser& parser) noexcept {
  if(parser.has_param) {
    push_param(parser);
    parser.has_param = false;
  }
}

void vt_osc_put(Parser& parser, char chr) noexcept {
  if(parser.osc_len < kVtOscMax) {
    parser.osc.at(parser.osc_len) = chr;
    ++parser.osc_len;
  } else {
    parser.osc_truncated = true;
  }
}

}    // namespace st
