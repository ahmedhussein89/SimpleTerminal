// simpleTerminal for Linux: a window with the shell in it. Two threads (Architecture.md 4, 4.1).
// The IO thread waits for the pty, reads and parses its output and wakes the main thread. The main
// thread waits for window events (and that wake), handles keys, resize and close, and draws one
// frame if anything changed. The render thread comes later.
//
// Usage: simpleTerminal [-e command [args...]]    (no arguments: run $SHELL)
#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <mutex>
#include <span>
#include <string_view>
#include <system_error>

#include "core/arena.hpp"
#include "core/key_encode.hpp"
#include "core/terminal.hpp"
#include "platform/font.hpp"
#include "platform/gpu.hpp"
#include "platform/log.hpp"
#include "platform/memory.hpp"
#include "platform/pty.hpp"
#include "platform/thread.hpp"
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
  std::span<std::byte> read_buf;    // IO thread only
  Outbound keys;                    // main thread: key sequences from handle_key
  Outbound replies;                 // IO thread: terminal replies (DA, DSR) taken after each feed
  // Grid lock: term (its Grid, StyleTable, scrollback) and its arena part. Pty write lock: pty_write
  // and the `partial` flags. The grid lock is never held during a pty write, GL or window call.
  std::mutex grid_lock;
  std::mutex pty_write_lock;
  st::Thread io_thread;
  std::atomic<bool> stop_io{false};         // main -> IO: leave the loop (after pty_wake)
  std::atomic<bool> frame_dirty{false};     // IO -> main: output was parsed
  std::atomic<bool> child_exited{false};    // IO -> main: end of file on the pty
  std::atomic<bool> io_failed{false};       // IO -> main: fatal error
  bool needs_draw = true;                   // main thread only
  bool running = true;                      // main thread only
  bool child_closed = false;                // main thread only: the child ended the loop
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
// The caller holds the pty write lock.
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

// Writes `mine` (the calling thread's own buffer) without mixing it with `other`: a buffer whose
// sequence is only partly written finishes before the other one starts, so a reply never lands in
// the middle of a key sequence. `partial` is only read and written under the pty write lock.
void flush_own(App& app, Outbound& mine, const Outbound& other) {
  if(mine.len == 0) {
    return;
  }
  const std::scoped_lock lock(app.pty_write_lock);
  if(!other.partial) {
    flush_outbound(app.pty, mine);
  }
}

// The one grid-lock read of handle_key (DECCKM is written by the IO thread while it parses).
[[nodiscard]] bool read_app_cursor_keys(App& app) {
  const std::scoped_lock lock(app.grid_lock);
  return app.term.modes.app_cursor_keys;
}

void handle_key(App& app, const st::Event& event) {
  const st::KeyInput key{.keysym = event.keysym,
                         .shift = (event.mods & st::kKeyModShift) != 0,
                         .ctrl = (event.mods & st::kKeyModCtrl) != 0,
                         .alt = (event.mods & st::kKeyModAlt) != 0,
                         .text = std::string_view(event.text.data(), event.text_len)};
  std::array<char, st::kKeyBytesMax> bytes{};
  const std::size_t len = st::key_encode(key, read_app_cursor_keys(app), bytes);
  queue_outbound(app.keys, std::as_bytes(std::span(bytes).first(len)));
}

// The window has a new size: re-create the screen to fit it and tell the renderer and the child.
// Main thread only. terminal_resize and pty_resize run with the grid lock held: terminal_resize
// rewinds the arena and must not overlap a parse or a snapshot. renderer_resize makes GL calls, so
// it runs after the unlock (the render thread will call it itself). Returns false on a fatal error.
[[nodiscard]] bool apply_resize(App& app) {
  const st::FontMetrics& cell = app.font.metrics;
  const std::uint32_t rows = cells_that_fit(app.win.height, cell.cell_height, kMaxRows);
  const std::uint32_t cols = cells_that_fit(app.win.width, cell.cell_width, kMaxCols);
  if(rows != app.term.rows || cols != app.term.cols) {    // only this thread writes them: no lock to read
    const std::scoped_lock lock(app.grid_lock);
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

// Waits up to `timeout_ms` (-1: forever) for a window event or a window_wake, then handles every
// pending event. Returns false on a fatal error.
[[nodiscard]] bool handle_window(App& app, int timeout_ms) {
  std::array<st::Event, kMaxEvents> events{};
  bool resized = false;
  std::size_t got = events.size();
  while(got == events.size()) {
    const auto polled = st::window_wait_events(app.win, events, timeout_ms);
    timeout_ms = 0;    // the rest of a burst must not block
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

// IO thread: makes the main thread's window wait return so that it looks at the atomic flags.
void wake_main(App& app) {
  if(auto done = st::window_wake(app.win); !done) {
    ST_LOG_WARN("window_wake: {}", done.error().message());
  }
}

// IO thread: parses `count` bytes of `read_buf` and queues the terminal's replies. The grid lock
// is held for the feed and for copying the reply out of the terminal (the span points into
// lock-protected state); the pty write happens after the release.
void io_feed(App& app, std::size_t count) {
  {
    const std::scoped_lock lock(app.grid_lock);
    st::terminal_feed(app.term, app.parser, std::span<const std::byte>(app.read_buf).first(count));
    queue_outbound(app.replies, std::as_bytes(st::terminal_take_reply(app.term)));
  }
  flush_own(app, app.replies, app.keys);
}

// IO thread: reads and parses what the child wrote, at most kReadsPerWake reads, then wakes the main
// thread once (frames are coalesced). The end of the output sets child_exited, a read error io_failed.
void io_read(App& app) {
  bool fresh = false;
  for(int reads = 0; reads < kReadsPerWake && !app.stop_io.load(); ++reads) {
    const auto count = st::pty_read(app.pty, app.read_buf);
    if(!count) {
      if(count.error() != std::errc::resource_unavailable_try_again) {
        ST_LOG_ERROR("pty_read: {}", count.error().message());
        app.io_failed.store(true);
      }
      break;
    }
    if(*count == 0) {
      app.child_exited.store(true);
      break;
    }
    io_feed(app, *count);
    fresh = true;
  }
  if(fresh) {
    app.frame_dirty.store(true);
  }
  if(fresh || app.child_exited.load() || app.io_failed.load()) {
    wake_main(app);
  }
}

// IO thread entry. A wake or a timeout is not an error; the stop flag is checked after every
// return, because pending data beats a wake (pty.hpp).
void io_main(void* arg) {
  App& app = *static_cast<App*>(arg);
  while(!app.stop_io.load() && !app.child_exited.load() && !app.io_failed.load()) {
    // Wake up again soon to retry when the pty did not take every reply.
    const auto ready = st::pty_wait_readable(app.pty, app.replies.len != 0 ? kRetryWriteMs : -1);
    if(app.stop_io.load()) {
      break;
    }
    if(!ready) {
      ST_LOG_ERROR("pty_wait_readable: {}", ready.error().message());
      app.io_failed.store(true);
      wake_main(app);
      break;
    }
    if(*ready) {
      io_read(app);
    }
    flush_own(app, app.replies, app.keys);
  }
}

// Step 1 of a frame, under the grid lock. No GL call, no window call, no pty write in here.
[[nodiscard]] std::expected<void, std::error_code> snapshot_locked(App& app) {
  const std::scoped_lock lock(app.grid_lock);
  const st::RenderCursor cursor{.row = app.term.cursor_row, .col = app.term.cursor_col, .visible = app.term.modes.cursor_visible};
  return st::renderer_snapshot(app.renderer, st::terminal_grid(app.term), app.term.styles, cursor);
}

[[nodiscard]] bool draw_frame(App& app) {
  if(auto done = snapshot_locked(app); !done) {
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

// Main thread: runs until the window is closed or the child ends. Returns false on a fatal error.
[[nodiscard]] bool event_loop(App& app) {
  while(app.running) {
    if(app.frame_dirty.exchange(false)) {    // before the wait: a wake after this stays pending
      app.needs_draw = true;
    }
    if(app.needs_draw && !draw_frame(app)) {
      return false;
    }
    // Wake up again soon to retry when the pty did not take every key.
    if(!handle_window(app, app.keys.len != 0 ? kRetryWriteMs : -1)) {
      return false;
    }
    flush_own(app, app.keys, app.replies);
    if(app.io_failed.load()) {
      return false;
    }
    if(app.child_exited.load()) {
      app.running = false;
      app.child_closed = true;
    }
  }
  return true;
}

// Starts the IO thread, runs the main loop, then stops and joins the thread (also after an error).
[[nodiscard]] bool run(App& app) {
  if(auto done = st::thread_start(app.io_thread, io_main, &app); !done) {
    ST_LOG_ERROR("thread_start: {}", done.error().message());
    return false;
  }
  const bool clean = event_loop(app);
  app.stop_io.store(true);
  if(auto done = st::pty_wake(app.pty); !done) {
    ST_LOG_ERROR("pty_wake: {}", done.error().message());    // the join below may wait for the next pty event
  }
  if(auto done = st::thread_join(app.io_thread); !done) {
    ST_LOG_ERROR("thread_join: {}", done.error().message());
  }
  return clean;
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
