#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "app/headless_run.hpp"
#include "core/arena.hpp"
#include "core/grid_dump.hpp"
#include "core/terminal.hpp"
#include "platform/memory.hpp"

// Golden tests: each tests/golden/<name>.rec is a raw byte stream (output of a real
// program, recorded by scripts/record-golden.sh, or a hand-written one) and
// <name>.txt is the grid it must produce: the rows as `st_headless --cursor` prints
// them, then the line "cursor: row,col". The .txt files were checked by hand and
// against tmux (scripts/crosscheck-golden.sh), not just copied from our own output.
// Re-recording: see the header of scripts/record-golden.sh.
//
// The dump holds text and the cursor only, not colours or attributes: the SGR, erase
// colour and similar streams check that the parser consumes the sequences and keeps
// the text and cursor right, not the styles.
//
// htop_view is recorded with a fixed htoprc (no meters, Command column only, one process):
// that is the only way to get a reproducible htop screen.
//
// Streams whose expected output differs from tmux (or cannot be compared with it);
// every other stream was found equal to tmux's screen by scripts/crosscheck-golden.sh:
//   utf8             tmux shows one U+FFFD for the surrogate bytes ED A0 80; we show
//                    three, one per invalid byte (Unicode "maximal subpart" practice).
//   tabs_custom      tmux has no CHT (CSI n I) and captures tab moves as tab characters.
//                    HT, HTS, TBC and CBT were checked against tmux by reading its
//                    cursor_x after each step; CHT n is n times HT by ECMA-48. tmux also
//                    reports the cursor column of a pending wrap as 40, we say 39.
//   cursor_save_alt  xterm keeps one DECSC slot per screen and 1049 saves into the main
//                    one (as core/terminal.hpp says); tmux has a single DECSC slot.
//                    Ambiguous between terminals: this locks in our xterm-style choice.
//   charsets         tmux's capture-pane prints the raw characters of DEC graphics cells
//                    (`lqk` where we show box drawing). The layout and the cursor are equal;
//                    the translation was checked against the xterm table by hand.

#ifndef ST_GOLDEN_DIR
#  error "ST_GOLDEN_DIR must point at tests/golden (set in tests/CMakeLists.txt)"
#endif

namespace {

namespace fs = std::filesystem;

struct Stream {
  std::string_view name;
  std::uint16_t cols;
  std::uint16_t rows;
};

// One line per stream, `{.name = "name", .cols = 80, .rows = 24},`; scripts/crosscheck-golden.sh reads
// these lines, so keep the format.
constexpr auto kStreams = std::to_array<Stream>({
    {.name = "ls_color", .cols = 80, .rows = 12},
    {.name = "ls_long", .cols = 80, .rows = 12},
    {.name = "vim_edit_alt", .cols = 60, .rows = 16},
    {.name = "vim_edit_quit", .cols = 60, .rows = 16},
    {.name = "less_end", .cols = 50, .rows = 10},
    {.name = "less_search_alt", .cols = 50, .rows = 10},
    {.name = "nano_view", .cols = 70, .rows = 14},
    {.name = "htop_view", .cols = 60, .rows = 12},
    {.name = "sgr_matrix", .cols = 60, .rows = 12},
    {.name = "scroll_region", .cols = 40, .rows = 12},
    {.name = "tabs_wrap", .cols = 40, .rows = 14},
    {.name = "tabs_custom", .cols = 40, .rows = 6},
    {.name = "utf8", .cols = 40, .rows = 6},
    {.name = "alt_screen", .cols = 40, .rows = 8},
    {.name = "alt_open", .cols = 40, .rows = 8},
    {.name = "decaln", .cols = 20, .rows = 10},
    {.name = "cursor_save_restore", .cols = 30, .rows = 14},
    {.name = "cursor_save_alt", .cols = 30, .rows = 8},
    {.name = "erase_modes", .cols = 20, .rows = 10},
    {.name = "charsets", .cols = 40, .rows = 10},
});

constexpr std::size_t kDumpBytes = std::size_t{1} << 16U;
constexpr std::size_t kChunkSmall = 1;
constexpr std::size_t kChunkOdd = 7;
constexpr std::size_t kMaxStreamBytes = std::size_t{64} << 10U;    // the recording script's limit

struct Block {
  std::span<std::byte> bytes;

  Block(std::uint16_t cols, std::uint16_t rows) {
    const auto size = st::headless_arena_bytes(cols, rows, 0);
    REQUIRE(size.has_value());
    const auto block = st::memory_reserve(*size);
    REQUIRE(block.has_value());
    bytes = *block;
  }
  ~Block() {
    st::memory_release(bytes);
  }
  Block(const Block&) = delete;
  Block& operator=(const Block&) = delete;
  Block(Block&&) = delete;
  Block& operator=(Block&&) = delete;
};

std::string read_file(const fs::path& path) {
  std::ifstream file(path, std::ios::binary);
  REQUIRE(file.is_open());
  return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

fs::path golden_path(std::string_view name, std::string_view extension) {
  return fs::path(ST_GOLDEN_DIR) / (std::string(name) + std::string(extension));
}

// The dump as the golden .txt stores it: the rows, a newline, "cursor: row,col", a newline.
std::string with_cursor(std::string_view dump, std::uint32_t row, std::uint32_t col) {
  std::string text(dump);
  text += "\ncursor: " + std::to_string(row) + "," + std::to_string(col) + "\n";
  return text;
}

std::vector<std::string_view> split_lines(std::string_view text) {
  std::vector<std::string_view> lines;
  while(!text.empty()) {
    const std::size_t end = text.find('\n');
    lines.push_back(text.substr(0, end));
    text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
  }
  return lines;
}

// Empty when equal; otherwise names the first line (1-based) that differs and shows both.
std::string describe_difference(std::string_view expected, std::string_view actual) {
  if(expected == actual) {
    return {};
  }
  const auto want = split_lines(expected);
  const auto got = split_lines(actual);
  const std::size_t common = std::min(want.size(), got.size());
  for(std::size_t line = 0; line < common; ++line) {
    if(want.at(line) != got.at(line)) {
      return "first difference at line " + std::to_string(line + 1) + "\n  expected: [" + std::string(want.at(line)) +
          "]\n  actual:   [" + std::string(got.at(line)) + "]";
    }
  }
  return "same first " + std::to_string(common) + " lines, but expected has " + std::to_string(want.size()) +
      " lines and actual has " + std::to_string(got.size());
}

// Whole stream in one headless_replay call.
std::string replay_whole(const Stream& stream, std::string_view bytes) {
  const Block block(stream.cols, stream.rows);
  std::vector<char> dump(kDumpBytes);
  st::HeadlessConfig cfg;
  cfg.cols = stream.cols;
  cfg.rows = stream.rows;
  const auto res = st::headless_replay(cfg, std::as_bytes(std::span(bytes)), block.bytes, dump);
  REQUIRE(res.has_value());
  REQUIRE(res->dump_len < dump.size());
  return with_cursor(std::string_view(dump.data(), res->dump_len), res->cursor_row, res->cursor_col);
}

// The same, but the terminal is fed `chunk` bytes at a time.
std::string replay_chunked(const Stream& stream, std::string_view bytes, std::size_t chunk) {
  const Block block(stream.cols, stream.rows);
  st::Arena arena;
  st::arena_init(arena, block.bytes);
  st::Terminal term;
  REQUIRE(st::terminal_init(term, arena, stream.rows, stream.cols, 0).has_value());
  st::Parser parser;
  const std::span<const std::byte> all = std::as_bytes(std::span(bytes));
  for(std::size_t pos = 0; pos < all.size(); pos += chunk) {
    st::terminal_feed(term, parser, all.subspan(pos, std::min(chunk, all.size() - pos)));
  }
  std::vector<char> dump(kDumpBytes);
  const std::size_t len = st::grid_dump_text(st::terminal_grid(term), dump);
  REQUIRE(len < dump.size());
  return with_cursor(std::string_view(dump.data(), len), term.cursor_row, term.cursor_col);
}

}    // namespace

TEST_CASE("golden streams replay to the expected grid", "[golden]") {
  for(const Stream& stream : kStreams) {
    DYNAMIC_SECTION(stream.name) {
      const std::string bytes = read_file(golden_path(stream.name, ".rec"));
      const std::string expected = read_file(golden_path(stream.name, ".txt"));
      REQUIRE(!bytes.empty());
      CHECK(bytes.size() <= kMaxStreamBytes);
      const std::string diff = describe_difference(expected, replay_whole(stream, bytes));
      INFO(diff);
      CHECK(diff.empty());
    }
  }
}

TEST_CASE("golden streams give the same grid when fed in small chunks", "[golden]") {
  for(const Stream& stream : kStreams) {
    DYNAMIC_SECTION(stream.name) {
      const std::string bytes = read_file(golden_path(stream.name, ".rec"));
      const std::string expected = read_file(golden_path(stream.name, ".txt"));
      for(const std::size_t chunk : {kChunkSmall, kChunkOdd}) {
        const std::string diff = describe_difference(expected, replay_chunked(stream, bytes, chunk));
        INFO("chunk size " << chunk << "\n" << diff);
        CHECK(diff.empty());
      }
    }
  }
}

TEST_CASE("every file in tests/golden belongs to a listed stream", "[golden]") {
  for(const auto& entry : fs::directory_iterator(ST_GOLDEN_DIR)) {
    const std::string stem = entry.path().stem().string();
    const std::string ext = entry.path().extension().string();
    INFO(entry.path().string());
    CHECK((ext == ".rec" || ext == ".txt"));
    CHECK(std::ranges::any_of(kStreams, [&](const Stream& stream) { return stream.name == stem; }));
  }
}
