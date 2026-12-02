// Smoke test for the platform layer and the renderer: opens a window, feeds sample text
// (colors, attributes, an ASCII table) through the core Terminal and draws its grid with
// the instanced renderer every frame. Exits when the window is closed, or after N frames
// if N is the first argument. Checked by eye; see the draw-call counter in the log.
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <utility>

#include "core/arena.hpp"
#include "core/terminal.hpp"
#include "platform/font.hpp"
#include "platform/gpu.hpp"
#include "platform/log.hpp"
#include "platform/memory.hpp"
#include "platform/window.hpp"
#include "renderer/gl_renderer.hpp"

namespace {

constexpr std::uint32_t kRows = 24;
constexpr std::uint32_t kCols = 80;
constexpr std::uint32_t kFontPixels = 16;
constexpr std::size_t kArenaBytes = std::size_t{32} << 20U;    // style table is about 1 MB, plus the grids
constexpr int kFrameWaitMs = 16;
constexpr std::size_t kMaxEvents = 16;
constexpr long kStatsEveryFrames = 60;
constexpr std::size_t kLineBytes = 128;

constexpr std::uint32_t kCubeFirst = 16;
constexpr std::uint32_t kCubeLast = 231;
constexpr std::uint32_t kCubeRow = 36;
constexpr std::uint32_t kGradientSteps = 64;
constexpr std::uint32_t kGradientScale = 4;    // 64 steps * 4 = 256 levels

constexpr std::string_view kIntro =
    "\x1b[2J\x1b[H"
    "\x1b[1mBold\x1b[0m \x1b[4munderline\x1b[0m \x1b[9mstrike\x1b[0m \x1b[7minverse\x1b[0m "
    "\x1b[8mhidden\x1b[0m \x1b[3mitalic\x1b[0m \x1b[2mfaint\x1b[0m\r\n"
    "simpleTerminal renderer smoke: one instanced draw call per frame\r\n"
    " !\"#$%&'()*+,-./0123456789:;<=>?@ABCDEFGHIJKLMNOPQRSTUVWXYZ[\\]^_\r\n"
    "`abcdefghijklmnopqrstuvwxyz{|}~\r\n"
    "Not ASCII shows '?': \xC3\xA9 \xC3\xBC \xE2\x94\x80 \x1b(0lqqk\x1b(B\r\n"
    "\x1b[30mblack \x1b[31mred \x1b[32mgreen \x1b[33myellow \x1b[34mblue \x1b[35mmagenta \x1b[36mcyan \x1b[37mwhite\x1b[0m\r\n"
    "\x1b[90mgrey \x1b[91mred \x1b[92mgreen \x1b[93myellow \x1b[94mblue \x1b[95mmagenta \x1b[96mcyan \x1b[97mwhite\x1b[0m\r\n"
    "\x1b[41m  \x1b[42m  \x1b[43m  \x1b[44m  \x1b[45m  \x1b[46m  \x1b[47m  \x1b[0m"
    "\x1b[31;47m red on white \x1b[0m\x1b[1;32;44m bold green on blue \x1b[0m\r\n";

struct Smoke {
  st::Arena arena;
  st::Terminal term;
  st::Parser parser;
  st::Font font;
  st::Window win;
  st::GpuContext gpu;    // after `win`: destroyed first
  st::Renderer renderer;
};

void feed(Smoke& smoke, std::string_view text) {
  st::terminal_feed(smoke.term, smoke.parser, std::as_bytes(std::span(text.data(), text.size())));
}

// Feeds `count` formatted cells, each "\x1b[48;<mode>m ", through a stack buffer.
void feed_cube_row(Smoke& smoke, std::uint32_t first, std::uint32_t count) {
  std::array<char, kLineBytes> line{};
  for(std::uint32_t i = 0; i < count; ++i) {
    const auto res = fmt::format_to_n(line.data(), line.size(), "\x1b[48;5;{}m ", first + i);
    feed(smoke, std::string_view(line.data(), res.size));
  }
  feed(smoke, "\x1b[0m\r\n");
}

void feed_gradient_row(Smoke& smoke) {
  std::array<char, kLineBytes> line{};
  for(std::uint32_t i = 0; i < kGradientSteps; ++i) {
    const std::uint32_t level = i * kGradientScale;
    const auto res = fmt::format_to_n(line.data(), line.size(), "\x1b[48;2;{};{};{}m ", level, 255 - level, 128);
    feed(smoke, std::string_view(line.data(), res.size));
  }
  feed(smoke, "\x1b[0m\r\n");
}

[[nodiscard]] bool smoke_init(Smoke& smoke) {
  const auto block = st::memory_reserve(kArenaBytes);
  if(!block) {
    ST_LOG_ERROR("memory_reserve: {}", block.error().message());
    return false;
  }
  st::arena_init(smoke.arena, *block);
  if(auto done = st::terminal_init(smoke.term, smoke.arena, kRows, kCols, 0); !done) {
    ST_LOG_ERROR("terminal_init: {}", done.error().message());
    return false;
  }
  if(auto done = st::font_open(smoke.font, {}, kFontPixels); !done) {
    ST_LOG_ERROR("font_open: {}", done.error().message());
    return false;
  }
  const st::FontMetrics& cell = smoke.font.metrics;
  const std::int32_t width = static_cast<std::int32_t>(kCols) * cell.cell_width;
  const std::int32_t height = static_cast<std::int32_t>(kRows) * cell.cell_height;
  ST_LOG_INFO("cell {}x{} px, window {}x{}", cell.cell_width, cell.cell_height, width, height);
  if(auto done = st::window_create(smoke.win, "simpleTerminal smoke", width, height); !done) {
    ST_LOG_ERROR("window_create: {}", done.error().message());
    return false;
  }
  if(auto done = st::gpu_create(smoke.gpu, smoke.win); !done) {
    ST_LOG_ERROR("gpu_create: {}", done.error().message());
    return false;
  }
  if(auto done = st::gpu_set_vsync(smoke.gpu, true); !done) {
    ST_LOG_WARN("gpu_set_vsync: {}", done.error().message());
  }
  if(auto done = st::renderer_init(smoke.renderer, smoke.font, smoke.arena, kRows * kCols); !done) {
    ST_LOG_ERROR("renderer_init: {}", done.error().message());
    return false;
  }
  if(auto done = st::renderer_resize(smoke.renderer, smoke.win.width, smoke.win.height, kRows, kCols); !done) {
    ST_LOG_ERROR("renderer_resize: {}", done.error().message());
    return false;
  }
  feed(smoke, kIntro);
  feed_cube_row(smoke, kCubeFirst, kCubeRow);
  feed_cube_row(smoke, kCubeFirst + kCubeRow, kCubeRow);
  feed_cube_row(smoke, kCubeLast - kCubeRow + 1, kCubeRow);
  feed_gradient_row(smoke);
  return true;
}

// Writes the frame counter on the last row: one dirty row per frame, and the cursor
// moves when the number gets longer.
void update_counter(Smoke& smoke, long frame) {
  std::array<char, kLineBytes> line{};
  const auto res = fmt::format_to_n(line.data(), line.size(), "\x1b[{};1H\x1b[2Kframe {}", kRows, frame);
  feed(smoke, std::string_view(line.data(), res.size));
}

// Returns false on a fatal error.
[[nodiscard]] bool handle_events(Smoke& smoke, bool& running) {
  std::array<st::Event, kMaxEvents> events{};
  const auto got = st::window_wait_events(smoke.win, events, kFrameWaitMs);
  if(!got) {
    ST_LOG_ERROR("window_wait_events: {}", got.error().message());
    return false;
  }
  for(const st::Event& event : std::span(events).first(*got)) {
    if(event.kind == st::EventKind::Close) {
      running = false;
    } else if(event.kind == st::EventKind::Resize) {
      ST_LOG_INFO("resize {}x{}", event.width, event.height);
      if(auto done = st::renderer_resize(smoke.renderer, smoke.win.width, smoke.win.height, kRows, kCols); !done) {
        ST_LOG_ERROR("renderer_resize: {}", done.error().message());
        return false;
      }
    }
  }
  return true;
}

[[nodiscard]] bool draw_frame(Smoke& smoke, long frame) {
  update_counter(smoke, frame);
  const st::RenderCursor cursor{
      .row = smoke.term.cursor_row, .col = smoke.term.cursor_col, .visible = smoke.term.modes.cursor_visible};
  if(auto done = st::renderer_snapshot(smoke.renderer, st::terminal_grid(smoke.term), smoke.term.styles, cursor); !done) {
    ST_LOG_ERROR("renderer_snapshot: {}", done.error().message());
    return false;
  }
  if(auto done = st::renderer_draw(smoke.renderer); !done) {
    ST_LOG_ERROR("renderer_draw: {}", done.error().message());
    return false;
  }
  const st::RendererStats& stats = smoke.renderer.stats;
  if(stats.draw_calls != 1) {
    ST_LOG_ERROR("frame {} made {} draw calls", frame, stats.draw_calls);
    return false;
  }
  if(frame < 2 || frame % kStatsEveryFrames == 0) {
    ST_LOG_INFO("frame {}: {} draw call, {} rows uploaded", frame, stats.draw_calls, stats.rows_uploaded);
  }
  if(auto done = st::gpu_present(smoke.gpu); !done) {
    ST_LOG_ERROR("gpu_present: {}", done.error().message());
    return false;
  }
  return true;
}

}    // namespace

int main(int argc, char** argv) {
  long max_frames = -1;
  const std::span<char* const> args(argv, static_cast<std::size_t>(argc));
  if(args.size() > 1) {
    const std::string_view arg(args.subspan(1).front());
    if(std::from_chars(arg.begin(), arg.end(), max_frames).ec != std::errc{}) {
      return 2;
    }
  }

  static Smoke smoke;    // static storage: the Terminal and Parser are larger than a stack frame should be
  int status = 0;
  if(smoke_init(smoke)) {
    long frames = 0;
    bool running = true;
    while(running && (max_frames < 0 || frames < max_frames)) {
      if(!handle_events(smoke, running) || !draw_frame(smoke, frames)) {
        status = 1;
        break;
      }
      ++frames;
    }
    const st::RendererStats& stats = smoke.renderer.stats;
    ST_LOG_INFO("exiting after {} frames, {} draw calls in total", frames, stats.total_draw_calls);
    if(std::cmp_not_equal(frames, stats.total_draw_calls)) {
      status = 1;
    }
  } else {
    status = 1;
  }
  st::renderer_close(smoke.renderer);
  return status;
}
