// simpleTerminal for Linux: a window with the shell in it. One thread: poll() waits for the
// X connection and the pty, then the loop handles window events (keys, resize, close),
// reads and parses the pty output, and draws one frame if anything changed.
//
// Usage: simpleTerminal [-e command [args...]]    (no arguments: run $SHELL)
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <system_error>

#include <poll.h>

#include "core/arena.hpp"
#include "core/key_encode.hpp"
#include "core/terminal.hpp"
#include "platform/font.hpp"
#include "platform/gpu.hpp"
#include "platform/log.hpp"
#include "platform/memory.hpp"
#include "platform/pty.hpp"
#include "platform/window.hpp"
#include "renderer/gl_renderer.hpp"

namespace {

constexpr std::uint32_t kStartRows = 24;
constexpr std::uint32_t kStartCols = 80;
constexpr std::uint32_t kMaxRows = 256;    // the arena and the renderer are sized for this
constexpr std::uint32_t kMaxCols = 512;
constexpr std::uint32_t kScrollbackLines = 0;    // no scrollback UI before Phase 5
constexpr std::uint32_t kFontPixels = 16;
constexpr std::size_t kArenaBytes = std::size_t{32} << 20U;    // style table about 1 MB, two grids, atlas, instances
constexpr std::size_t kReadBytes = std::size_t{64} << 10U;     // one pty read
constexpr int kReadsPerWake = 16;                              // then draw, so keys and frames are not starved
constexpr std::size_t kMaxEvents = 16;
constexpr std::size_t kOutboundBytes = 4096;    // keys (or replies) waiting for a full pty
constexpr int kRetryWriteMs = 5;
constexpr int kReapMs = 1000;    // time to reap a child that closed the pty
constexpr std::size_t kMaxChildArgs = 31;
constexpr int kUsageStatus = 2;

// Bytes waiting for the pty. Keys and terminal replies each have their own, so that two
// threads never share one (Architecture.md 4.1).
struct Outbound {
  std::array<std::byte, kOutboundBytes> bytes{};
  std::size_t len = 0;
  bool partial = false;    // the pty took only part of the queued bytes: the rest must go first
};

struct App {
  st::Arena arena;
  st::Terminal term;
  st::Parser parser;
  st::Font font;
  st::Window win;
  st::GpuContext gpu;    // after `win`: destroyed first
  st::Renderer renderer;
  st::Pty pty;
  std::span<std::byte> read_buf;
  Outbound keys;       // main thread: key sequences from handle_key
  Outbound replies;    // IO thread: terminal replies (DA, DSR) taken after each feed
  bool needs_draw = true;
  bool running = true;
  bool child_closed = false;    // end of file on the pty
};

// A grid size that fits `pixels` of window, at least one cell, at most `limit`.
[[nodiscard]] std::uint32_t cells_that_fit(std::int32_t pixels, std::int32_t cell, std::uint32_t limit) {
  const std::int32_t count = cell > 0 ? pixels / cell : 0;
  return std::clamp(static_cast<std::uint32_t>(std::max(count, 1)), std::uint32_t{1}, limit);
}

// Queues bytes for the child. A key or reply that does not fit is dropped.
void queue_outbound(Outbound& out, std::span<const std::byte> bytes) {
  if(bytes.size() > out.bytes.size() - out.len) {
    ST_LOG_WARN("output to the child is full, dropping {} bytes", bytes.size());
    return;
  }
  std::ranges::copy(bytes, std::span(out.bytes).subspan(out.len).begin());
  out.len += bytes.size();
}

// Writes what the pty takes now; the rest stays queued. Any error but "full" means the
// child is gone: the end of file ends the loop, so the bytes are dropped.
// Under the pty write mutex once there are two writer threads (Architecture.md 4.1).
void flush_outbound(st::Pty& pty, Outbound& out) {
  std::size_t done = 0;
  while(done < out.len) {
    const auto written = st::pty_write(pty, std::span<const std::byte>(out.bytes).subspan(done, out.len - done));
    if(!written) {
      if(written.error() != std::errc::resource_unavailable_try_again) {
        done = out.len;
      }
      break;
    }
    done += *written;
  }
  if(done != 0) {    // move the unsent rest to the front (it starts after the front: no overlap problem)
    std::ranges::copy(std::span(out.bytes).subspan(done, out.len - done), out.bytes.begin());
  }
  out.len -= done;
  out.partial = out.len != 0 && (done != 0 || out.partial);
}

// Writes keys and replies without mixing them: a buffer whose sequence is only partly written
// finishes before the other one starts. A reply never lands in the middle of a key sequence.
void flush_all(App& app) {
  Outbound& first = app.replies.partial ? app.replies : app.keys;
  Outbound& second = app.replies.partial ? app.keys : app.replies;
  flush_outbound(app.pty, first);
  if(first.len == 0) {
    flush_outbound(app.pty, second);
  }
}

void handle_key(App& app, const st::Event& event) {
  const st::KeyInput key{.keysym = event.keysym,
                         .shift = (event.mods & st::kKeyModShift) != 0,
                         .ctrl = (event.mods & st::kKeyModCtrl) != 0,
                         .alt = (event.mods & st::kKeyModAlt) != 0,
                         .text = std::string_view(event.text.data(), event.text_len)};
  std::array<char, st::kKeyBytesMax> bytes{};
  const std::size_t len = st::key_encode(key, app.term.modes.app_cursor_keys, bytes);
  queue_outbound(app.keys, std::as_bytes(std::span(bytes).first(len)));
}

// The window has a new size: re-create the screen to fit it and tell the renderer and the child.
// Main thread only, with the grid lock held once there is an IO thread: terminal_resize rewinds
// the arena and must not overlap a parse or a snapshot. The render thread will call
// renderer_resize itself (it owns the GL context). Returns false on a fatal error.
[[nodiscard]] bool apply_resize(App& app) {
  const st::FontMetrics& cell = app.font.metrics;
  const std::uint32_t rows = cells_that_fit(app.win.height, cell.cell_height, kMaxRows);
  const std::uint32_t cols = cells_that_fit(app.win.width, cell.cell_width, kMaxCols);
  if(rows != app.term.rows || cols != app.term.cols) {
    if(auto done = st::terminal_resize(app.term, app.arena, rows, cols); !done) {
      ST_LOG_ERROR("terminal_resize {}x{}: {}", cols, rows, done.error().message());
      return false;
    }
    if(auto done = st::pty_resize(app.pty, static_cast<std::uint16_t>(cols), static_cast<std::uint16_t>(rows)); !done) {
      ST_LOG_WARN("pty_resize {}x{}: {}", cols, rows, done.error().message());
    }
  }
  if(auto done = st::renderer_resize(app.renderer, app.win.width, app.win.height, rows, cols); !done) {
    ST_LOG_ERROR("renderer_resize: {}", done.error().message());
    return false;
  }
  app.needs_draw = true;
  return true;
}

// Handles every pending window event. Returns false on a fatal error.
[[nodiscard]] bool handle_window(App& app) {
  std::array<st::Event, kMaxEvents> events{};
  bool resized = false;
  std::size_t got = events.size();
  while(got == events.size()) {
    const auto polled = st::window_wait_events(app.win, events, 0);
    if(!polled) {
      ST_LOG_ERROR("window_wait_events: {}", polled.error().message());
      return false;
    }
    got = *polled;
    for(const st::Event& event : std::span(events).first(got)) {
      switch(event.kind) {
      case st::EventKind::Close:
        app.running = false;
        break;
      case st::EventKind::Expose:
        app.needs_draw = true;
        break;
      case st::EventKind::Resize:
        resized = true;    // one resize for a whole burst
        break;
      case st::EventKind::Key:
        handle_key(app, event);
        break;
      }
    }
  }
  return !resized || apply_resize(app);
}

// Reads and parses what the child wrote. The end of the output stops the loop.
// Returns false on a fatal error.
[[nodiscard]] bool read_pty(App& app) {
  for(int reads = 0; reads < kReadsPerWake; ++reads) {
    const auto count = st::pty_read(app.pty, app.read_buf);
    if(!count) {
      if(count.error() == std::errc::resource_unavailable_try_again) {
        return true;
      }
      ST_LOG_ERROR("pty_read: {}", count.error().message());
      return false;
    }
    if(*count == 0) {
      app.running = false;
      app.child_closed = true;
      return true;
    }
    // Grid lock held for the feed and for copying the reply out of the terminal (the span points
    // into lock-protected state); only the pty write, in flush_all, happens after the release.
    st::terminal_feed(app.term, app.parser, std::span<const std::byte>(app.read_buf).first(*count));
    queue_outbound(app.replies, std::as_bytes(st::terminal_take_reply(app.term)));
    app.needs_draw = true;
  }
  return true;
}

[[nodiscard]] bool draw_frame(App& app) {
  const st::RenderCursor cursor{.row = app.term.cursor_row, .col = app.term.cursor_col, .visible = app.term.modes.cursor_visible};
  if(auto done = st::renderer_snapshot(app.renderer, st::terminal_grid(app.term), app.term.styles, cursor); !done) {
    ST_LOG_ERROR("renderer_snapshot: {}", done.error().message());
    return false;
  }
  if(auto done = st::renderer_draw(app.renderer); !done) {
    ST_LOG_ERROR("renderer_draw: {}", done.error().message());
    return false;
  }
  if(auto done = st::gpu_present(app.gpu); !done) {
    ST_LOG_ERROR("gpu_present: {}", done.error().message());
    return false;
  }
  app.needs_draw = false;
  return true;
}

// Reserves the arena and creates the font, window, GPU context, renderer, terminal and pty,
// in this order: the terminal must be the last thing taken from the arena (terminal_resize).
[[nodiscard]] bool app_init(App& app, const st::PtyConfig& child) {
  const auto block = st::memory_reserve(kArenaBytes);
  if(!block) {
    ST_LOG_ERROR("memory_reserve: {}", block.error().message());
    return false;
  }
  st::arena_init(app.arena, *block);
  const auto read_buf = st::arena_alloc_array<std::byte>(app.arena, kReadBytes);
  if(!read_buf) {
    ST_LOG_ERROR("arena: {}", read_buf.error().message());
    return false;
  }
  app.read_buf = *read_buf;

  if(auto done = st::font_open(app.font, {}, kFontPixels); !done) {
    ST_LOG_ERROR("font_open: {}", done.error().message());
    return false;
  }
  const st::FontMetrics& cell = app.font.metrics;
  const std::int32_t width = static_cast<std::int32_t>(kStartCols) * cell.cell_width;
  const std::int32_t height = static_cast<std::int32_t>(kStartRows) * cell.cell_height;
  if(auto done = st::window_create(app.win, "simpleTerminal", width, height); !done) {
    ST_LOG_ERROR("window_create: {}", done.error().message());
    return false;
  }
  if(auto done = st::gpu_create(app.gpu, app.win); !done) {
    ST_LOG_ERROR("gpu_create: {}", done.error().message());
    return false;
  }
  if(auto done = st::gpu_set_vsync(app.gpu, true); !done) {
    ST_LOG_WARN("gpu_set_vsync: {}", done.error().message());
  }
  if(auto done = st::renderer_init(app.renderer, app.font, app.arena, kMaxRows * kMaxCols); !done) {
    ST_LOG_ERROR("renderer_init: {}", done.error().message());
    return false;
  }
  if(auto done = st::terminal_init(app.term, app.arena, kStartRows, kStartCols, kScrollbackLines); !done) {
    ST_LOG_ERROR("terminal_init: {}", done.error().message());
    return false;
  }
  if(auto done = st::renderer_resize(app.renderer, app.win.width, app.win.height, kStartRows, kStartCols); !done) {
    ST_LOG_ERROR("renderer_resize: {}", done.error().message());
    return false;
  }
  st::PtyConfig config = child;
  config.cols = static_cast<std::uint16_t>(kStartCols);
  config.rows = static_cast<std::uint16_t>(kStartRows);
  if(auto done = st::pty_spawn(app.pty, config); !done) {
    ST_LOG_ERROR("pty_spawn: {}", done.error().message());
    return false;
  }
  ST_LOG_INFO(
      "cell {}x{} px, window {}x{} px, {}x{} cells", cell.cell_width, cell.cell_height, width, height, kStartCols, kStartRows);
  // The window manager may have given another size already.
  return apply_resize(app);
}

// Runs until the window is closed or the child ends. Returns false on a fatal error.
[[nodiscard]] bool run(App& app) {
  while(app.running) {
    flush_all(app);
    // Drain window events before sleeping: xcb may already hold some that it read while
    // drawing (the swap), and poll() on the socket would not wake for them.
    if(!handle_window(app)) {
      return false;
    }
    if(app.needs_draw) {
      if(!draw_frame(app)) {
        return false;
      }
      continue;    // the draw may have queued events: drain again before sleeping
    }
    std::array<pollfd, 2> fds{};
    fds.at(0) = {.fd = st::window_event_fd(app.win), .events = POLLIN, .revents = 0};
    fds.at(1) = {.fd = st::pty_event_fd(app.pty), .events = POLLIN, .revents = 0};
    // Wake up again soon to retry when the pty did not take everything.
    const int timeout_ms = (app.keys.len != 0 || app.replies.len != 0) ? kRetryWriteMs : -1;
    if(poll(fds.data(), fds.size(), timeout_ms) < 0) {
      if(errno == EINTR) {
        continue;
      }
      ST_LOG_ERROR("poll: {}", std::error_code(errno, std::generic_category()).message());
      return false;
    }
    if((fds.at(1).revents & (POLLIN | POLLHUP | POLLERR)) != 0 && !read_pty(app)) {
      return false;
    }
  }
  return true;
}

}    // namespace

int main(int argc, char** argv) {
  const std::span<char* const> args(argv, static_cast<std::size_t>(argc));
  std::array<std::string_view, kMaxChildArgs> child_args{};
  st::PtyConfig child;
  if(args.size() > 1) {
    if(std::string_view(args.subspan(1).front()) != "-e" || args.size() < 3 || args.size() - 3 > kMaxChildArgs) {
      ST_LOG_ERROR("usage: simpleTerminal [-e command [args...]]");
      return kUsageStatus;
    }
    child.shell = args.subspan(2).front();
    for(std::size_t idx = 3; idx < args.size(); ++idx) {
      child_args.at(idx - 3) = args.subspan(idx).front();
    }
    child.args = std::span<const std::string_view>(child_args).first(args.size() - 3);
  }

  static App app;    // static storage: the Terminal and Parser are larger than a stack frame should be
  int status = 0;
  if(!app_init(app, child) || !run(app)) {
    status = 1;
  } else if(app.child_closed) {
    const auto code = st::pty_wait_child(app.pty, kReapMs);
    status = code ? *code : 0;
  }    // else the user closed the window: pty_close below ends the child
  st::renderer_close(app.renderer);
  st::pty_close(app.pty);
  return status;
}
