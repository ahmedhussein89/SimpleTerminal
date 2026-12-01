#include "core/terminal.hpp"

#include <algorithm>
#include <array>
#include <cstdint>

#include "core/span_at.hpp"

namespace st {

// Handled sequences (everything else is ignored):
//   C0    BS HT LF VT FF CR SO SI (BEL and the rest are ignored)
//   ESC   7 8 c D E M H, ESC # 8, ESC ( ) * + A B 0 1 2 (charset designation)
//   CSI   @ A B C D E F G H I J K L M P S T X Z ` a b c d e f g h l m n r s u,
//         CSI ! p (DECSTR), CSI ? h / l / n
//   OSC   0 and 2 (title)
// Not supported: other charsets, single shifts, 8-bit C1, DECCOLM, left/right
// margins, mouse and focus modes, DA2, XTVERSION, wide characters.

namespace {

constexpr std::uint32_t kTabWidth = 8;
constexpr std::uint32_t kMaxRepeat = 65535;
constexpr std::size_t kReplyOneMax = 32;    // the longest reply we ever build
constexpr std::uint32_t kDecimalBase = 10;
constexpr std::size_t kDigitsMax = 10;    // digits of a uint32
constexpr std::uint32_t kColorMax = 255;
constexpr std::uint32_t kColorBrightBase = 8;
constexpr std::uint32_t kFgFirst = 30;
constexpr std::uint32_t kBgFirst = 40;
constexpr std::uint32_t kFgBrightFirst = 90;
constexpr std::uint32_t kBgBrightFirst = 100;
constexpr std::uint32_t kPaletteSize = 8;
constexpr std::size_t kExtIndexedLen = 2;     // 5;n
constexpr std::size_t kExtRgbLen = 4;         // 2;r;g;b
constexpr std::size_t kExtRgbSpaceLen = 5;    // 2:colourspace:r:g:b
constexpr unsigned char kUtf8ContMask = 0xC0;
constexpr unsigned char kUtf8ContBits = 0x80;
constexpr char kShiftOut = '\x0E';    // SO: GL shows G1
constexpr char kShiftIn = '\x0F';     // SI: GL shows G0

namespace erase {
inline constexpr std::uint32_t kToEnd = 0;
inline constexpr std::uint32_t kToStart = 1;
inline constexpr std::uint32_t kAll = 2;
inline constexpr std::uint32_t kScrollback = 3;
}    // namespace erase

namespace sgr {
inline constexpr std::uint32_t kReset = 0;
inline constexpr std::uint32_t kBold = 1;
inline constexpr std::uint32_t kFaint = 2;
inline constexpr std::uint32_t kItalic = 3;
inline constexpr std::uint32_t kUnderline = 4;
inline constexpr std::uint32_t kBlink = 5;
inline constexpr std::uint32_t kRapidBlink = 6;
inline constexpr std::uint32_t kInverse = 7;
inline constexpr std::uint32_t kInvisible = 8;
inline constexpr std::uint32_t kStrikethrough = 9;
inline constexpr std::uint32_t kDoubleUnderline = 21;
inline constexpr std::uint32_t kNormalIntensity = 22;
inline constexpr std::uint32_t kItalicOff = 23;
inline constexpr std::uint32_t kUnderlineOff = 24;
inline constexpr std::uint32_t kBlinkOff = 25;
inline constexpr std::uint32_t kInverseOff = 27;
inline constexpr std::uint32_t kInvisibleOff = 28;
inline constexpr std::uint32_t kStrikethroughOff = 29;
inline constexpr std::uint32_t kFgExtended = 38;
inline constexpr std::uint32_t kFgDefault = 39;
inline constexpr std::uint32_t kBgExtended = 48;
inline constexpr std::uint32_t kBgDefault = 49;
inline constexpr std::uint32_t kUnderlineColor = 58;
}    // namespace sgr

namespace dec {
inline constexpr std::uint32_t kAppCursorKeys = 1;
inline constexpr std::uint32_t kOrigin = 6;
inline constexpr std::uint32_t kAutoWrap = 7;
inline constexpr std::uint32_t kCursorVisible = 25;
inline constexpr std::uint32_t kAlt47 = 47;
inline constexpr std::uint32_t kAlt1047 = 1047;
inline constexpr std::uint32_t kSaveCursor1048 = 1048;
inline constexpr std::uint32_t kAlt1049 = 1049;
inline constexpr std::uint32_t kBracketedPaste = 2004;
}    // namespace dec

namespace ansi {
inline constexpr std::uint32_t kInsert = 4;
inline constexpr std::uint32_t kNewLine = 20;
}    // namespace ansi

namespace dsr {
inline constexpr std::uint32_t kStatus = 5;
inline constexpr std::uint32_t kCursorPosition = 6;
}    // namespace dsr

// ---- parameters ----

// Parameter `idx`, with 0 and "missing" both read as `def` (counts: default 1).
std::uint32_t param_or(const VtSequence& seq, std::size_t idx, std::uint32_t def) noexcept {
  if(idx >= seq.params.size()) {
    return def;
  }
  const std::uint32_t val = span_at(seq.params, idx);
  return val == 0 ? def : val;
}

// Parameter `idx` where 0 is a real value (modes of ED, EL, DSR ...).
std::uint32_t param_raw(const VtSequence& seq, std::size_t idx) noexcept {
  return idx < seq.params.size() ? span_at(seq.params, idx) : 0;
}

// ---- style ----

void apply_pen(Terminal& term) noexcept {
  term.style = style_intern(term.styles, term.pen).index;
  Style erase{};
  erase.bg = term.pen.bg;
  term.erase_style = style_intern(term.styles, erase).index;
}

Scrollback* active_scrollback(Terminal& term) noexcept {
  return term.alt_active ? nullptr : &term.scrollback;
}

// ---- cursor ----

void cursor_set(Terminal& term, std::uint32_t row, std::uint32_t col) noexcept {
  term.cursor_row = std::min(row, term.rows - 1);
  term.cursor_col = std::min(col, term.cols - 1);
  term.pending_wrap = false;
}

// Screen row for a 1-based CUP / VPA parameter. Origin mode makes it relative to the region.
std::uint32_t absolute_row(const Terminal& term, std::uint32_t row1) noexcept {
  const std::uint32_t off = row1 - 1;
  if(term.modes.origin) {
    return std::min(term.scroll_top + off, term.scroll_bottom - 1);
  }
  return std::min(off, term.rows - 1);
}

void cursor_home(Terminal& term) noexcept {
  cursor_set(term, absolute_row(term, 1), 0);
}

// Up and down stop at the region margin when the cursor starts inside the region.
void cursor_up(Terminal& term, std::uint32_t cnt) noexcept {
  const std::uint32_t limit = term.cursor_row >= term.scroll_top ? term.scroll_top : 0;
  cursor_set(term, term.cursor_row - std::min(cnt, term.cursor_row - limit), term.cursor_col);
}

void cursor_down(Terminal& term, std::uint32_t cnt) noexcept {
  const std::uint32_t limit = term.cursor_row < term.scroll_bottom ? term.scroll_bottom - 1 : term.rows - 1;
  cursor_set(term, std::min(term.cursor_row + cnt, limit), term.cursor_col);
}

void cursor_forward(Terminal& term, std::uint32_t cnt) noexcept {
  cursor_set(term, term.cursor_row, term.cursor_col + cnt);
}

void cursor_back(Terminal& term, std::uint32_t cnt) noexcept {
  cursor_set(term, term.cursor_row, term.cursor_col - std::min(cnt, term.cursor_col));
}

void save_cursor(Terminal& term) noexcept {
  term.saved.at(term.alt_active ? 1 : 0) = {.pen = term.pen,
                                            .charset = term.charset,
                                            .row = term.cursor_row,
                                            .col = term.cursor_col,
                                            .pending_wrap = term.pending_wrap,
                                            .origin = term.modes.origin};
}

void restore_cursor(Terminal& term) noexcept {
  const SavedCursor& slot = term.saved.at(term.alt_active ? 1 : 0);
  term.pen = slot.pen;
  apply_pen(term);
  term.charset = slot.charset;
  term.modes.origin = slot.origin;
  cursor_set(term, slot.row, slot.col);
  term.pending_wrap = slot.pending_wrap;
}

// ---- scrolling ----

void scroll_region_up(Terminal& term, std::uint32_t cnt) noexcept {
  grid_scroll_up(terminal_grid(term), active_scrollback(term), term.scroll_top, term.scroll_bottom, cnt, term.erase_style);
}

void scroll_region_down(Terminal& term, std::uint32_t cnt) noexcept {
  grid_scroll_down(terminal_grid(term), term.scroll_top, term.scroll_bottom, cnt, term.erase_style);
}

// IND: down one row; at the bottom margin the region scrolls.
void index_down(Terminal& term) noexcept {
  term.pending_wrap = false;
  if(term.cursor_row + 1 == term.scroll_bottom) {
    scroll_region_up(term, 1);
  } else if(term.cursor_row + 1 < term.rows) {
    ++term.cursor_row;
  }
}

// RI: up one row; at the top margin the region scrolls down.
void index_up(Terminal& term) noexcept {
  term.pending_wrap = false;
  if(term.cursor_row == term.scroll_top) {
    scroll_region_down(term, 1);
  } else if(term.cursor_row > 0) {
    --term.cursor_row;
  }
}

// ---- tabs ----

void tab_forward(Terminal& term, std::uint32_t cnt) noexcept {
  const std::uint32_t start = term.cursor_col;
  for(std::uint32_t step = 0; step < cnt && term.cursor_col + 1 < term.cols; ++step) {
    ++term.cursor_col;
    while(term.cursor_col + 1 < term.cols && span_at(term.tab_stops, term.cursor_col) == 0) {
      ++term.cursor_col;
    }
  }
  if(term.cursor_col != start) {
    term.pending_wrap = false;
  }
}

void tab_back(Terminal& term, std::uint32_t cnt) noexcept {
  term.pending_wrap = false;
  for(std::uint32_t step = 0; step < cnt && term.cursor_col > 0; ++step) {
    --term.cursor_col;
    while(term.cursor_col > 0 && span_at(term.tab_stops, term.cursor_col) == 0) {
      --term.cursor_col;
    }
  }
}

void default_tab_stops(Terminal& term) noexcept {
  for(std::uint32_t col = 0; col < term.cols; ++col) {
    span_at(term.tab_stops, col) = col % kTabWidth == 0 ? 1 : 0;
  }
}

void clear_tab_stop(Terminal& term, std::uint32_t mode) noexcept {
  constexpr std::uint32_t kAtCursor = 0;
  constexpr std::uint32_t kAll = 3;
  if(mode == kAtCursor) {
    span_at(term.tab_stops, term.cursor_col) = 0;
  } else if(mode == kAll) {
    std::ranges::fill(term.tab_stops, std::uint8_t{0});
  }
}

// ---- printing ----

// A pending wrap is taken before the next character is printed.
void wrap_if_pending(Terminal& term) noexcept {
  if(!term.pending_wrap) {
    return;
  }
  term.pending_wrap = false;
  if(term.modes.autowrap) {
    term.cursor_col = 0;
    index_down(term);
  }
}

// Writes `run` at the cursor. The caller guarantees it fits in the row.
void write_run(Terminal& term, std::span<const char> run) noexcept {
  Grid& grid = terminal_grid(term);
  const auto cnt = static_cast<std::uint32_t>(run.size());
  if(term.modes.insert) {
    grid_insert_chars(grid, term.cursor_row, term.cursor_col, cnt, term.erase_style);
  }
  const std::span<Cell> cells = grid_row(grid, term.cursor_row).subspan(term.cursor_col, run.size());
  const std::uint16_t style = term.style;
  std::ranges::transform(run, cells.begin(), [style](char chr) {
    return Cell{.codepoint = static_cast<char32_t>(static_cast<unsigned char>(chr)), .style = style, .flags = 0};
  });
  grid_mark_dirty(grid, term.cursor_row);
  term.cursor_col += cnt;
  if(term.cursor_col >= term.cols) {
    term.cursor_col = term.cols - 1;
    term.pending_wrap = term.modes.autowrap;
  }
}

// DEC special graphics for 0x5F-0x7E (xterm's Unicode mapping).
constexpr std::array<char32_t, 0x20> kDecGraphics = {
    U' ',      U'\u25C6', U'\u2592', U'\u2409', U'\u240C', U'\u240D', U'\u240A', U'\u00B0',    // _ ` a b c d e f
    U'\u00B1', U'\u2424', U'\u240B', U'\u2518', U'\u2510', U'\u250C', U'\u2514', U'\u253C',    // g h i j k l m n
    U'\u23BA', U'\u23BB', U'\u2500', U'\u23BC', U'\u23BD', U'\u251C', U'\u2524', U'\u2534',    // o p q r s t u v
    U'\u252C', U'\u2502', U'\u2264', U'\u2265', U'\u03C0', U'\u2260', U'\u00A3', U'\u00B7',    // w x y z { | } ~
};
constexpr char kDecGraphicsFirst = '_';
constexpr char kDecGraphicsLast = '~';

// The code point that printable ASCII `chr` shows in `set`.
char32_t charset_map(Charset set, char chr) noexcept {
  if(set == Charset::DecGraphics && chr >= kDecGraphicsFirst && chr <= kDecGraphicsLast) {
    return kDecGraphics.at(static_cast<std::size_t>(chr - kDecGraphicsFirst));
  }
  if(set == Charset::Uk && chr == '#') {
    return U'\u00A3';
  }
  return static_cast<char32_t>(static_cast<unsigned char>(chr));
}

Charset charset_active(const Terminal& term) noexcept {
  return term.charset.designated.at(term.charset.gl);
}

// Designation by `ESC <slot> <final>`; an unknown final leaves the slot as it was.
void designate_charset(Terminal& term, char slot, char final) noexcept {
  std::size_t index = 3;    // '+'
  if(slot == '(') {
    index = 0;
  } else if(slot == ')') {
    index = 1;
  } else if(slot == '*') {
    index = 2;
  }
  switch(final) {
  case 'B':
  case '1':    // alternate character ROM, standard characters: ASCII as in xterm
    term.charset.designated.at(index) = Charset::Ascii;
    break;
  case 'A':
    term.charset.designated.at(index) = Charset::Uk;
    break;
  case '0':
  case '2':    // alternate character ROM, special graphics: same glyphs as '0' in xterm
    term.charset.designated.at(index) = Charset::DecGraphics;
    break;
  default:
    break;
  }
}

// Every code point takes one cell (wide characters are Phase 5).
void put_codepoint(Terminal& term, char32_t point) noexcept {
  wrap_if_pending(term);
  Grid& grid = terminal_grid(term);
  if(term.modes.insert) {
    grid_insert_chars(grid, term.cursor_row, term.cursor_col, 1, term.erase_style);
  }
  grid_put(grid, term.cursor_row, term.cursor_col, point, term.style);
  if(term.cursor_col + 1 < term.cols) {
    ++term.cursor_col;
  } else {
    term.pending_wrap = term.modes.autowrap;
  }
}

void repeat_last(Terminal& term, std::uint32_t cnt) noexcept {
  if(term.last_char == 0) {
    return;
  }
  for(std::uint32_t step = 0; step < std::min(cnt, kMaxRepeat); ++step) {
    put_codepoint(term, term.last_char);
  }
}

// ---- erase and edit ----

void erase_display(Terminal& term, std::uint32_t mode) noexcept {
  Grid& grid = terminal_grid(term);
  const std::uint16_t style = term.erase_style;
  term.pending_wrap = false;
  switch(mode) {
  case erase::kToEnd:
    grid_erase_cells(grid, term.cursor_row, term.cursor_col, term.cols, style);
    grid_erase_rows(grid, term.cursor_row + 1, term.rows, style);
    break;
  case erase::kToStart:
    grid_erase_rows(grid, 0, term.cursor_row, style);
    grid_erase_cells(grid, term.cursor_row, 0, term.cursor_col + 1, style);
    break;
  case erase::kAll:
    grid_erase_rows(grid, 0, term.rows, style);
    break;
  case erase::kScrollback:
    scrollback_clear(term.scrollback);
    break;
  default:
    break;
  }
}

void erase_line(Terminal& term, std::uint32_t mode) noexcept {
  Grid& grid = terminal_grid(term);
  term.pending_wrap = false;
  switch(mode) {
  case erase::kToEnd:
    grid_erase_cells(grid, term.cursor_row, term.cursor_col, term.cols, term.erase_style);
    break;
  case erase::kToStart:
    grid_erase_cells(grid, term.cursor_row, 0, term.cursor_col + 1, term.erase_style);
    break;
  case erase::kAll:
    grid_erase_cells(grid, term.cursor_row, 0, term.cols, term.erase_style);
    break;
  default:
    break;
  }
}

void erase_chars(Terminal& term, std::uint32_t cnt) noexcept {
  term.pending_wrap = false;
  grid_erase_cells(terminal_grid(term), term.cursor_row, term.cursor_col, term.cursor_col + cnt, term.erase_style);
}

void insert_chars(Terminal& term, std::uint32_t cnt) noexcept {
  term.pending_wrap = false;
  grid_insert_chars(terminal_grid(term), term.cursor_row, term.cursor_col, cnt, term.erase_style);
}

void delete_chars(Terminal& term, std::uint32_t cnt) noexcept {
  term.pending_wrap = false;
  grid_delete_chars(terminal_grid(term), term.cursor_row, term.cursor_col, cnt, term.erase_style);
}

// IL and DL work only inside the region and move the cursor to column 0.
void insert_lines(Terminal& term, std::uint32_t cnt) noexcept {
  if(term.cursor_row < term.scroll_top || term.cursor_row >= term.scroll_bottom) {
    return;
  }
  grid_insert_lines(terminal_grid(term), term.cursor_row, term.scroll_bottom, cnt, term.erase_style);
  term.cursor_col = 0;
  term.pending_wrap = false;
}

void delete_lines(Terminal& term, std::uint32_t cnt) noexcept {
  if(term.cursor_row < term.scroll_top || term.cursor_row >= term.scroll_bottom) {
    return;
  }
  grid_delete_lines(terminal_grid(term), term.cursor_row, term.scroll_bottom, cnt, term.erase_style);
  term.cursor_col = 0;
  term.pending_wrap = false;
}

void set_margins(Terminal& term, const VtSequence& seq) noexcept {
  const std::uint32_t top = param_or(seq, 0, 1);
  const std::uint32_t bottom = std::min(param_or(seq, 1, term.rows), term.rows);
  if(top >= bottom) {
    return;
  }
  term.scroll_top = top - 1;
  term.scroll_bottom = bottom;
  cursor_home(term);
}

void screen_alignment(Terminal& term) noexcept {
  Grid& grid = terminal_grid(term);
  for(std::uint32_t row = 0; row < term.rows; ++row) {
    std::ranges::fill(grid_row(grid, row), Cell{.codepoint = U'E', .style = 0, .flags = 0});
  }
  grid.all_dirty = true;
  term.scroll_top = 0;
  term.scroll_bottom = term.rows;
  cursor_set(term, 0, 0);
}

// ---- resets ----

// DECSTR: modes, pen, margins and saved cursors; the screen and the cursor stay.
void soft_reset(Terminal& term) noexcept {
  term.modes = TerminalModes{};
  term.pen = Style{};
  apply_pen(term);
  term.scroll_top = 0;
  term.scroll_bottom = term.rows;
  term.saved = {};
  term.charset = CharsetState{};
  term.pending_wrap = false;
  term.last_char = 0;
}

// RIS: everything back to the state after terminal_init.
void hard_reset(Terminal& term) noexcept {
  soft_reset(term);
  term.alt_active = false;
  for(Grid* grid : {&term.main_grid, &term.alt_grid}) {
    grid_erase_rows(*grid, 0, term.rows, 0);
    grid->all_dirty = true;
  }
  scrollback_clear(term.scrollback);
  default_tab_stops(term);
  cursor_set(term, 0, 0);
}

// ---- modes ----

void alt_enter(Terminal& term, bool clear) noexcept {
  if(term.alt_active) {
    return;
  }
  term.alt_active = true;
  if(clear) {
    grid_erase_rows(term.alt_grid, 0, term.rows, 0);
  }
  term.alt_grid.all_dirty = true;
}

void alt_leave(Terminal& term, bool clear) noexcept {
  if(!term.alt_active) {
    return;
  }
  if(clear) {
    grid_erase_rows(term.alt_grid, 0, term.rows, 0);
  }
  term.alt_active = false;
  term.main_grid.all_dirty = true;
}

// 1049: save the cursor, switch to a cleared alternate screen; and the reverse.
void alt_1049(Terminal& term, bool enable) noexcept {
  if(enable && !term.alt_active) {
    save_cursor(term);
    alt_enter(term, true);
  } else if(!enable && term.alt_active) {
    alt_leave(term, false);
    restore_cursor(term);
  }
}

void set_dec_mode(Terminal& term, std::uint32_t mode, bool enable) noexcept {
  switch(mode) {
  case dec::kAppCursorKeys:
    term.modes.app_cursor_keys = enable;
    break;
  case dec::kOrigin:
    term.modes.origin = enable;
    cursor_home(term);
    break;
  case dec::kAutoWrap:
    term.modes.autowrap = enable;
    break;
  case dec::kCursorVisible:
    term.modes.cursor_visible = enable;
    break;
  case dec::kBracketedPaste:
    term.modes.bracketed_paste = enable;
    break;
  case dec::kAlt47:
    if(enable) {
      alt_enter(term, false);
    } else {
      alt_leave(term, false);
    }
    break;
  case dec::kAlt1047:
    if(enable) {
      alt_enter(term, true);
    } else {
      alt_leave(term, true);
    }
    break;
  case dec::kSaveCursor1048:
    if(enable) {
      save_cursor(term);
    } else {
      restore_cursor(term);
    }
    break;
  case dec::kAlt1049:
    alt_1049(term, enable);
    break;
  default:
    break;
  }
}

void set_ansi_mode(Terminal& term, std::uint32_t mode, bool enable) noexcept {
  switch(mode) {
  case ansi::kInsert:
    term.modes.insert = enable;
    break;
  case ansi::kNewLine:
    term.modes.newline = enable;
    break;
  default:
    break;
  }
}

// ---- replies ----

// A reply that does not fit whole is dropped (and counted), never cut.
bool reply_reserve(Terminal& term) noexcept {
  if(kReplyMax - term.reply_len < kReplyOneMax) {
    ++term.replies_dropped;
    return false;
  }
  return true;
}

void reply_text(Terminal& term, std::string_view text) noexcept {
  const std::size_t cnt = std::min(kReplyMax - term.reply_len, text.size());
  std::ranges::copy(text.substr(0, cnt), std::span<char>(term.reply).subspan(term.reply_len).begin());
  term.reply_len += static_cast<std::uint32_t>(cnt);
}

void reply_number(Terminal& term, std::uint32_t value) noexcept {
  std::array<char, kDigitsMax> digits{};
  std::size_t pos = digits.size();
  bool more = true;
  while(more) {
    --pos;
    digits.at(pos) = static_cast<char>('0' + (value % kDecimalBase));
    value /= kDecimalBase;
    more = value != 0;
  }
  reply_text(term, std::string_view(digits.data(), digits.size()).substr(pos));
}

void report_cursor(Terminal& term, bool dec_private) noexcept {
  if(!reply_reserve(term)) {
    return;
  }
  const std::uint32_t row0 = term.modes.origin ? term.cursor_row - term.scroll_top : term.cursor_row;
  reply_text(term, dec_private ? "\x1b[?" : "\x1b[");
  reply_number(term, row0 + 1);
  reply_text(term, ";");
  reply_number(term, term.cursor_col + 1);
  reply_text(term, "R");
}

void reply_fixed(Terminal& term, std::string_view text) noexcept {
  if(reply_reserve(term)) {
    reply_text(term, text);
  }
}

void device_status(Terminal& term, const VtSequence& seq) noexcept {
  switch(param_raw(seq, 0)) {
  case dsr::kStatus:
    reply_fixed(term, "\x1b[0n");
    break;
  case dsr::kCursorPosition:
    report_cursor(term, seq.marker == '?');
    break;
  default:
    break;
  }
}

// ---- SGR ----

[[nodiscard]] Color indexed_color(std::uint32_t index) noexcept {
  return Color{.kind = ColorKind::Indexed, .r = static_cast<std::uint8_t>(index), .g = 0, .b = 0};
}

[[nodiscard]] bool in_range(std::uint32_t value, std::uint32_t first) noexcept {
  return value >= first && value < first + kPaletteSize;
}

void set_attr(Style& pen, std::uint16_t flag, bool enable) noexcept {
  pen.attrs = enable ? static_cast<std::uint16_t>(pen.attrs | flag) : static_cast<std::uint16_t>(pen.attrs & ~flag);
}

void sgr_palette(Style& pen, std::uint32_t code) noexcept {
  if(in_range(code, kFgFirst)) {
    pen.fg = indexed_color(code - kFgFirst);
  } else if(in_range(code, kBgFirst)) {
    pen.bg = indexed_color(code - kBgFirst);
  } else if(in_range(code, kFgBrightFirst)) {
    pen.fg = indexed_color(code - kFgBrightFirst + kColorBrightBase);
  } else if(in_range(code, kBgBrightFirst)) {
    pen.bg = indexed_color(code - kBgBrightFirst + kColorBrightBase);
  }
}

// One SGR code that is not 38 / 48 / 58. `subs` are its ':' subparameters (4:3 ...).
void sgr_simple(Style& pen, std::uint32_t code, std::span<const std::uint16_t> subs) noexcept {
  switch(code) {
  case sgr::kReset:
    pen = Style{};
    break;
  case sgr::kBold:
    set_attr(pen, kAttrBold, true);
    break;
  case sgr::kFaint:
    set_attr(pen, kAttrFaint, true);
    break;
  case sgr::kItalic:
    set_attr(pen, kAttrItalic, true);
    break;
  case sgr::kUnderline:    // 4:0 is off, 4:1 .. 4:5 are all drawn as one underline
    set_attr(pen, kAttrUnderline, subs.empty() || subs.front() != 0);
    break;
  case sgr::kDoubleUnderline:
    set_attr(pen, kAttrUnderline, true);
    break;
  case sgr::kBlink:
  case sgr::kRapidBlink:
    set_attr(pen, kAttrBlink, true);
    break;
  case sgr::kInverse:
    set_attr(pen, kAttrInverse, true);
    break;
  case sgr::kInvisible:
    set_attr(pen, kAttrInvisible, true);
    break;
  case sgr::kStrikethrough:
    set_attr(pen, kAttrStrikethrough, true);
    break;
  case sgr::kNormalIntensity:
    set_attr(pen, kAttrBold, false);
    set_attr(pen, kAttrFaint, false);
    break;
  case sgr::kItalicOff:
    set_attr(pen, kAttrItalic, false);
    break;
  case sgr::kUnderlineOff:
    set_attr(pen, kAttrUnderline, false);
    break;
  case sgr::kBlinkOff:
    set_attr(pen, kAttrBlink, false);
    break;
  case sgr::kInverseOff:
    set_attr(pen, kAttrInverse, false);
    break;
  case sgr::kInvisibleOff:
    set_attr(pen, kAttrInvisible, false);
    break;
  case sgr::kStrikethroughOff:
    set_attr(pen, kAttrStrikethrough, false);
    break;
  case sgr::kFgDefault:
    pen.fg = Color{};
    break;
  case sgr::kBgDefault:
    pen.bg = Color{};
    break;
  case sgr::kFgExtended:
  case sgr::kBgExtended:
  case sgr::kUnderlineColor:
    break;    // handled by the caller
  default:
    sgr_palette(pen, code);
    break;
  }
}

struct ColorParse {
  std::size_t next = 0;    // index of the first parameter after the colour
  bool valid = false;
  Color color{};
};

[[nodiscard]] ColorParse color_indexed(std::size_t next, std::uint32_t index) noexcept {
  if(index > kColorMax) {
    return {.next = next, .valid = false, .color = {}};
  }
  return {.next = next, .valid = true, .color = indexed_color(index)};
}

[[nodiscard]] ColorParse color_rgb(std::size_t next, std::uint32_t red, std::uint32_t green, std::uint32_t blue) noexcept {
  if(red > kColorMax || green > kColorMax || blue > kColorMax) {
    return {.next = next, .valid = false, .color = {}};
  }
  return {.next = next,
          .valid = true,
          .color = Color{.kind = ColorKind::Rgb,
                         .r = static_cast<std::uint8_t>(red),
                         .g = static_cast<std::uint8_t>(green),
                         .b = static_cast<std::uint8_t>(blue)}};
}

// 38:5:n  38:2:r:g:b  38:2:cs:r:g:b  (all values after 38 are ':' subparameters).
[[nodiscard]] ColorParse color_from_subs(std::span<const std::uint16_t> subs, std::size_t next) noexcept {
  constexpr std::uint16_t kKindIndexed = 5;
  constexpr std::uint16_t kKindRgb = 2;
  if(subs.front() == kKindIndexed && subs.size() >= kExtIndexedLen) {
    return color_indexed(next, span_at(subs, 1));
  }
  if(subs.front() == kKindRgb && subs.size() >= kExtRgbLen) {
    const std::size_t off = subs.size() >= kExtRgbSpaceLen ? 2 : 1;    // skip the colour-space id
    return color_rgb(next, span_at(subs, off), span_at(subs, off + 1), span_at(subs, off + 2));
  }
  return {.next = next, .valid = false, .color = {}};
}

// 38;5;n  38;2;r;g;b  (values after 38 are separate parameters). `pos` is the index of 38.
[[nodiscard]] ColorParse color_from_params(std::span<const std::uint16_t> params, std::size_t pos) noexcept {
  constexpr std::uint16_t kKindIndexed = 5;
  constexpr std::uint16_t kKindRgb = 2;
  const std::span<const std::uint16_t> rest = params.subspan(pos + 1);
  if(rest.empty()) {
    return {.next = params.size(), .valid = false, .color = {}};
  }
  if(rest.front() == kKindIndexed) {
    if(rest.size() < kExtIndexedLen) {
      return {.next = params.size(), .valid = false, .color = {}};
    }
    return color_indexed(pos + 1 + kExtIndexedLen, span_at(rest, 1));
  }
  if(rest.front() == kKindRgb) {
    if(rest.size() < kExtRgbLen) {
      return {.next = params.size(), .valid = false, .color = {}};
    }
    return color_rgb(pos + 1 + kExtRgbLen, span_at(rest, 1), span_at(rest, 2), span_at(rest, 3));
  }
  return {.next = pos + 2, .valid = false, .color = {}};
}

void apply_sgr(Terminal& term, const VtSequence& seq) noexcept {
  const std::span<const std::uint16_t> params = seq.params;
  if(params.empty()) {
    term.pen = Style{};
  }
  std::size_t pos = 0;
  while(pos < params.size()) {
    const std::uint32_t code = span_at(params, pos);
    std::size_t end = pos + 1;    // end of this parameter's ':' subparameter run
    while(end < params.size() && vt_param_is_sub(seq, end)) {
      ++end;
    }
    if(code == sgr::kFgExtended || code == sgr::kBgExtended || code == sgr::kUnderlineColor) {
      const ColorParse res = end > pos + 1 ? color_from_subs(params.subspan(pos + 1, end - pos - 1), end) :
                                             color_from_params(params, pos);
      if(res.valid && code == sgr::kFgExtended) {
        term.pen.fg = res.color;
      } else if(res.valid && code == sgr::kBgExtended) {
        term.pen.bg = res.color;
      }    // the underline colour (58) is parsed and dropped: Style has no field for it
      pos = res.next;
    } else {
      sgr_simple(term.pen, code, params.subspan(pos + 1, end - pos - 1));
      pos = end;
    }
  }
  apply_pen(term);
}

// ---- CSI ----

void csi_modes(Terminal& term, const VtSequence& seq, bool enable) noexcept {
  for(const std::uint16_t mode : seq.params) {
    if(seq.marker == '?') {
      set_dec_mode(term, mode, enable);
    } else {
      set_ansi_mode(term, mode, enable);
    }
  }
}

void csi_cursor(Terminal& term, const VtSequence& seq) noexcept {
  const std::uint32_t cnt = param_or(seq, 0, 1);
  switch(seq.final) {
  case 'A':
    cursor_up(term, cnt);
    break;
  case 'B':
  case 'e':    // VPR
    cursor_down(term, cnt);
    break;
  case 'C':
  case 'a':    // HPR
    cursor_forward(term, cnt);
    break;
  case 'D':
    cursor_back(term, cnt);
    break;
  case 'E':
    cursor_down(term, cnt);
    term.cursor_col = 0;
    break;
  case 'F':
    cursor_up(term, cnt);
    term.cursor_col = 0;
    break;
  case 'G':
  case '`':    // HPA
    cursor_set(term, term.cursor_row, cnt - 1);
    break;
  case 'H':
  case 'f':    // HVP
    cursor_set(term, absolute_row(term, cnt), param_or(seq, 1, 1) - 1);
    break;
  case 'd':    // VPA
    cursor_set(term, absolute_row(term, cnt), term.cursor_col);
    break;
  case 'I':
    tab_forward(term, cnt);
    break;
  case 'Z':
    tab_back(term, cnt);
    break;
  default:
    break;
  }
}

void csi_edit(Terminal& term, const VtSequence& seq) noexcept {
  const std::uint32_t cnt = param_or(seq, 0, 1);
  switch(seq.final) {
  case '@':
    insert_chars(term, cnt);
    break;
  case 'P':
    delete_chars(term, cnt);
    break;
  case 'X':
    erase_chars(term, cnt);
    break;
  case 'L':
    insert_lines(term, cnt);
    break;
  case 'M':
    delete_lines(term, cnt);
    break;
  case 'J':
    erase_display(term, param_raw(seq, 0));
    break;
  case 'K':
    erase_line(term, param_raw(seq, 0));
    break;
  case 'S':    // more than one parameter is not SU
    if(seq.params.size() <= 1) {
      scroll_region_up(term, cnt);
    }
    break;
  case 'T':    // more than one parameter is mouse highlight tracking, not SD
    if(seq.params.size() <= 1) {
      scroll_region_down(term, cnt);
    }
    break;
  case 'b':
    repeat_last(term, cnt);
    break;
  default:
    break;
  }
}

// CSI with no marker and no intermediates.
void csi_plain(Terminal& term, const VtSequence& seq) noexcept {
  switch(seq.final) {
  case 'c':
    if(param_raw(seq, 0) == 0) {
      reply_fixed(term, "\x1b[?62;c");    // DA1: VT220-class, no extensions
    }
    break;
  case 'g':
    clear_tab_stop(term, param_raw(seq, 0));
    break;
  case 'h':
    csi_modes(term, seq, true);
    break;
  case 'l':
    csi_modes(term, seq, false);
    break;
  case 'm':
    apply_sgr(term, seq);
    break;
  case 'n':
    device_status(term, seq);
    break;
  case 'r':
    set_margins(term, seq);
    break;
  case 's':
    if(seq.params.empty()) {
      save_cursor(term);
    }
    break;
  case 'u':
    if(seq.params.empty()) {
      restore_cursor(term);
    }
    break;
  default:
    csi_cursor(term, seq);
    csi_edit(term, seq);
    break;
  }
}

void set_title(Terminal& term, std::span<const char> text) noexcept {
  std::size_t len = text.size();
  if(len > kTitleMax) {
    // Cut at a character boundary: back off while the first dropped byte is a continuation.
    len = kTitleMax;
    while(len > 0 && (static_cast<unsigned char>(span_at(text, len)) & kUtf8ContMask) == kUtf8ContBits) {
      --len;
    }
  }
  std::ranges::copy(text.first(len), term.title.begin());
  term.title_len = static_cast<std::uint32_t>(len);
}

}    // namespace

namespace {

// Grids, scrollback and tab stops for rows x cols, from the arena (after the style table).
[[nodiscard]] std::expected<void, std::error_code> alloc_screen(Terminal& term,
                                                                Arena& arena,
                                                                std::uint32_t rows,
                                                                std::uint32_t cols) noexcept {
  if(auto res = grid_init(term.main_grid, arena, rows, cols); !res) {
    return res;
  }
  if(auto res = grid_init(term.alt_grid, arena, rows, cols); !res) {
    return res;
  }
  if(auto res = scrollback_init(term.scrollback, arena, term.scrollback_lines, cols); !res) {
    return res;
  }
  const auto tabs = arena_alloc_array<std::uint8_t>(arena, cols);
  if(!tabs) {
    return std::unexpected(tabs.error());
  }
  term.tab_stops = *tabs;
  term.rows = rows;
  term.cols = cols;
  default_tab_stops(term);
  return {};
}

}    // namespace

std::expected<void, std::error_code> terminal_init(
    Terminal& term, Arena& arena, std::uint32_t rows, std::uint32_t cols, std::uint32_t scrollback_lines) noexcept {
  const std::size_t mark = arena_mark(arena);
  term = Terminal{};
  const auto fail = [&](std::error_code err) {
    arena_reset_to(arena, mark);
    term = Terminal{};
    return std::expected<void, std::error_code>(std::unexpected(err));
  };
  if(rows == 0 || cols == 0) {
    return fail(std::make_error_code(std::errc::invalid_argument));
  }
  if(auto res = style_table_init(term.styles, arena, kMaxStyles); !res) {
    return fail(res.error());
  }
  term.screen_mark = arena_mark(arena);
  term.scrollback_lines = scrollback_lines;
  term.scroll_bottom = rows;
  if(auto res = alloc_screen(term, arena, rows, cols); !res) {
    return fail(res.error());
  }
  return {};
}

std::expected<void, std::error_code> terminal_resize(Terminal& term, Arena& arena, std::uint32_t rows, std::uint32_t cols) noexcept {
  if(rows == 0 || cols == 0 || term.rows == 0) {
    return std::unexpected(std::make_error_code(std::errc::invalid_argument));
  }
  const std::uint32_t old_rows = term.rows;
  const std::uint32_t old_cols = term.cols;
  arena_reset_to(arena, term.screen_mark);
  std::expected<void, std::error_code> res = alloc_screen(term, arena, rows, cols);
  if(!res) {
    // The failed attempt may have left a grid behind: rewind, then the old size fits again.
    arena_reset_to(arena, term.screen_mark);
    if(auto again = alloc_screen(term, arena, old_rows, old_cols); !again) {
      term.rows = 0;    // unusable; terminal_resize refuses a terminal like this
      term.cols = 0;
      return res;
    }
  }
  term.pending_wrap = false;
  term.scroll_top = 0;
  term.scroll_bottom = term.rows;
  term.cursor_row = 0;
  term.cursor_col = 0;
  for(SavedCursor& saved : term.saved) {
    saved.row = std::min(saved.row, term.rows - 1);
    saved.col = std::min(saved.col, term.cols - 1);
    saved.pending_wrap = false;
  }
  return res;
}

Grid& terminal_grid(Terminal& term) noexcept {
  return term.alt_active ? term.alt_grid : term.main_grid;
}

const Grid& terminal_grid(const Terminal& term) noexcept {
  return term.alt_active ? term.alt_grid : term.main_grid;
}

std::span<const char> terminal_take_reply(Terminal& term) noexcept {
  const std::span<const char> out(term.reply.data(), term.reply_len);
  term.reply_len = 0;
  return out;
}

std::string_view terminal_title(const Terminal& term) noexcept {
  return {term.title.data(), term.title_len};
}

void vt_print_ascii(Terminal& term, std::span<const char> run) noexcept {
  if(run.empty()) {
    return;
  }
  if(const Charset set = charset_active(term); set != Charset::Ascii) {
    // Slow path: one translated code point per character.
    for(const char chr : run) {
      term.last_char = charset_map(set, chr);
      put_codepoint(term, term.last_char);
    }
    return;
  }
  term.last_char = static_cast<char32_t>(static_cast<unsigned char>(run.back()));
  while(!run.empty()) {
    wrap_if_pending(term);
    const std::size_t avail = term.cols - term.cursor_col;
    if(run.size() <= avail) {
      write_run(term, run);
      return;
    }
    if(term.modes.autowrap) {
      write_run(term, run.first(avail));    // fills the row and sets the pending wrap
      run = run.subspan(avail);
    } else {
      // Without autowrap everything past the margin lands on the last column; the last char stays.
      write_run(term, run.first(avail - 1));
      write_run(term, run.last(1));
      return;
    }
  }
}

void vt_print_char(Terminal& term, char32_t point) noexcept {
  term.last_char = point;
  put_codepoint(term, point);
}

void vt_execute(Terminal& term, char ctrl) noexcept {
  switch(ctrl) {
  case '\b':
    term.pending_wrap = false;
    if(term.cursor_col > 0) {
      --term.cursor_col;
    }
    break;
  case '\t':
    tab_forward(term, 1);
    break;
  case '\n':
  case '\v':
  case '\f':
    index_down(term);
    if(term.modes.newline) {
      term.cursor_col = 0;
    }
    break;
  case '\r':
    term.cursor_col = 0;
    term.pending_wrap = false;
    break;
  case kShiftOut:
    term.charset.gl = 1;
    break;
  case kShiftIn:
    term.charset.gl = 0;
    break;
  default:
    break;
  }
}

void vt_esc_dispatch(Terminal& term, char final, std::string_view intermediates) noexcept {
  if(intermediates == "#") {
    if(final == '8') {
      screen_alignment(term);
    }
    return;
  }
  if(intermediates.size() == 1 &&
     (intermediates.front() == '(' || intermediates.front() == ')' || intermediates.front() == '*' || intermediates.front() == '+')) {
    designate_charset(term, intermediates.front(), final);
    return;
  }
  if(!intermediates.empty()) {
    return;
  }
  switch(final) {
  case '7':
    save_cursor(term);
    break;
  case '8':
    restore_cursor(term);
    break;
  case 'c':
    hard_reset(term);
    break;
  case 'D':
    index_down(term);
    break;
  case 'E':
    term.cursor_col = 0;
    index_down(term);
    break;
  case 'M':
    index_up(term);
    break;
  case 'H':
    span_at(term.tab_stops, term.cursor_col) = 1;
    break;
  default:
    break;
  }
}

void vt_csi_dispatch(Terminal& term, const VtSequence& seq) noexcept {
  if(!seq.intermediates.empty()) {
    if(seq.intermediates == "!" && seq.final == 'p' && seq.marker == 0) {
      soft_reset(term);
    }
    return;
  }
  if(seq.marker == 0) {
    csi_plain(term, seq);
  } else if(seq.marker == '?') {
    if(seq.final == 'h' || seq.final == 'l') {
      csi_modes(term, seq, seq.final == 'h');
    } else if(seq.final == 'n') {
      device_status(term, seq);
    }
  }
}

void vt_osc_dispatch(Terminal& term, std::span<const char> payload, bool /*truncated*/) noexcept {
  // "0;title" and "2;title" set the title; everything else is ignored.
  if(payload.size() >= 2 && (payload.front() == '0' || payload.front() == '2') && span_at(payload, 1) == ';') {
    set_title(term, payload.subspan(2));
  }
}

void vt_dcs_hook(Terminal& /*term*/, const VtSequence& /*seq*/) noexcept {}

void vt_dcs_put(Terminal& /*term*/, std::span<const char> /*bytes*/) noexcept {}

void vt_dcs_unhook(Terminal& /*term*/) noexcept {}

}    // namespace st
