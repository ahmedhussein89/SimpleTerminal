#pragma once

// The terminal model: screen state plus the VT handlers.
//
// `Terminal` is plain data and is itself the `VtSink` of the parser: the free
// functions `vt_*` below take a `Terminal&`, so `parser_feed(parser, bytes, term)`
// drives it directly. All storage (two grids, scrollback, style table, tab stops)
// comes from the arena in terminal_init; nothing is allocated afterwards and the
// handlers make no OS calls and never log.
//
// Semantics follow xterm. Coordinates stored here are 0-based screen positions.
//  - Autowrap is deferred: printing in the last column sets `pending_wrap`; the
//    wrap (CR + index) happens when the next character is printed. Every cursor
//    movement, erase and edit clears the flag.
//  - Scroll region [scroll_top, scroll_bottom) is half-open. Only the main screen
//    feeds the scrollback; the alternate screen has none.
//  - Erased and scrolled-in cells take the current background colour only
//    (`erase_style`), as in xterm's BCE.
//  - Charsets: ESC ( ) * + designate G0-G3 (ASCII, UK, DEC special graphics); SO/SI
//    shift GL between G1 and G0. Only printable ASCII is translated (to Unicode box
//    drawing for DEC graphics); DECSC/DECRC save and restore the designations and the
//    shift. No single shifts (ESC N / O), no locking shifts G2/G3 (ESC n / o).
//  - Wide characters are Phase 5: every code point is one cell wide for now.
//  - Anything not listed in terminal.cpp is ignored without effect.
//
// Replies the terminal must send to the program (DA1, DSR) are appended to a
// fixed buffer; the app writes terminal_take_reply() to the pty after each feed.

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>
#include <system_error>

#include "core/arena.hpp"
#include "core/cell.hpp"
#include "core/grid.hpp"
#include "core/scrollback.hpp"
#include "core/style.hpp"
#include "core/vt_parser.hpp"

namespace st {

inline constexpr std::size_t kReplyMax = 256;
inline constexpr std::size_t kTitleMax = 256;

// Flags set by CSI h / l (ANSI and DEC private modes).
struct TerminalModes {
  bool autowrap = true;            // DECAWM, ?7
  bool origin = false;             // DECOM, ?6: cursor rows are relative to the scroll region
  bool cursor_visible = true;      // DECTCEM, ?25
  bool app_cursor_keys = false;    // DECCKM, ?1 (stored; the input layer reads it)
  bool bracketed_paste = false;    // ?2004 (stored; the input layer reads it)
  bool insert = false;             // IRM, 4: printing shifts the rest of the line right
  bool newline = false;            // LNM, 20: LF also does CR
};

// Character sets that can be designated to G0-G3 (ESC ( ) * + final).
enum class Charset : std::uint8_t {
  Ascii,          // 'B' (the default)
  Uk,             // 'A': '#' is the pound sign
  DecGraphics,    // '0': DEC special graphics, 0x5F-0x7E print as Unicode line drawing
};

// G0-G3 and the one that GL (printable ASCII) currently shows: SO selects G1, SI G0.
struct CharsetState {
  std::array<Charset, 4> designated{};
  std::uint8_t gl = 0;
};

// What DECSC saves (one slot per screen, as in xterm).
struct SavedCursor {
  Style pen;
  CharsetState charset;
  std::uint32_t row = 0;
  std::uint32_t col = 0;
  bool pending_wrap = false;
  bool origin = false;
};

struct Terminal {
  StyleTable styles;
  Scrollback scrollback;
  Grid main_grid;
  Grid alt_grid;                        // same size as main_grid, no scrollback
  std::span<std::uint8_t> tab_stops;    // per column, 1 = stop
  std::uint32_t rows = 0;
  std::uint32_t cols = 0;
  bool alt_active = false;

  std::size_t screen_mark = 0;           // arena position after the style table; terminal_resize rewinds to it
  std::uint32_t scrollback_lines = 0;    // as given to terminal_init; kept across a resize

  std::uint32_t cursor_row = 0;
  std::uint32_t cursor_col = 0;
  bool pending_wrap = false;
  std::uint32_t scroll_top = 0;       // first row of the scroll region
  std::uint32_t scroll_bottom = 0;    // one past the last row of the scroll region

  Style pen{};                      // current SGR state
  std::uint16_t style = 0;          // style_intern(pen), written to printed cells
  std::uint16_t erase_style = 0;    // pen's background only, used to blank cells
  char32_t last_char = 0;           // for REP; 0 = none yet

  CharsetState charset;    // G0-G3 and the GL shift

  std::array<SavedCursor, 2> saved{};    // [0] main screen, [1] alternate screen
  TerminalModes modes;

  std::array<char, kReplyMax> reply{};
  std::uint32_t reply_len = 0;
  std::uint32_t replies_dropped = 0;    // replies that did not fit

  std::array<char, kTitleMax> title{};    // OSC 0 / 2, UTF-8, truncated
  std::uint32_t title_len = 0;
};

// Allocates the grids (rows x cols), the scrollback (`scrollback_lines` rows of
// `cols`, may be 0), the style table and the tab stops (every 8 columns) from the
// arena. Errors: invalid_argument (rows or cols is 0), not_enough_memory; the
// arena is left as it was.
[[nodiscard]] std::expected<void, std::error_code> terminal_init(
    Terminal& term, Arena& arena, std::uint32_t rows, std::uint32_t cols, std::uint32_t scrollback_lines) noexcept;

// Gives the terminal a new size. The grids, scrollback and tab stops are re-created from
// the arena (content is lost until reflow exists, Phase 5): both screens are blank and
// all dirty, the cursor is at the top left, the scroll region is the whole screen and the
// saved cursors are clamped. Modes, pen, charsets, title and which screen is active stay.
// Nothing may have been allocated from `arena` after terminal_init (the arena is rewound
// to the end of the style table). Errors: invalid_argument (rows or cols is 0),
// not_enough_memory; the terminal then keeps its old size, but its content is lost.
[[nodiscard]] std::expected<void, std::error_code> terminal_resize(Terminal& term,
                                                                   Arena& arena,
                                                                   std::uint32_t rows,
                                                                   std::uint32_t cols) noexcept;

// The grid that is on screen now (main or alternate).
[[nodiscard]] Grid& terminal_grid(Terminal& term) noexcept;
[[nodiscard]] const Grid& terminal_grid(const Terminal& term) noexcept;

// Bytes the program is waiting for. The view stays valid until the next feed;
// calling this empties the buffer.
[[nodiscard]] std::span<const char> terminal_take_reply(Terminal& term) noexcept;

[[nodiscard]] std::string_view terminal_title(const Terminal& term) noexcept;

// ---- VtSink hooks (see vt_parser.hpp) ----

void vt_print_ascii(Terminal& term, std::span<const char> run) noexcept;
void vt_print_char(Terminal& term, char32_t point) noexcept;
void vt_execute(Terminal& term, char ctrl) noexcept;
void vt_esc_dispatch(Terminal& term, char final, std::string_view intermediates) noexcept;
void vt_csi_dispatch(Terminal& term, const VtSequence& seq) noexcept;
void vt_osc_dispatch(Terminal& term, std::span<const char> payload, bool truncated) noexcept;
void vt_dcs_hook(Terminal& term, const VtSequence& seq) noexcept;
void vt_dcs_put(Terminal& term, std::span<const char> bytes) noexcept;
void vt_dcs_unhook(Terminal& term) noexcept;

static_assert(VtSink<Terminal>);

inline void terminal_feed(Terminal& term, Parser& parser, std::span<const std::byte> bytes) {
  parser_feed(parser, bytes, term);
}

}    // namespace st
