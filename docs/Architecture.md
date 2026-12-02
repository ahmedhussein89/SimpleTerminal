# simpleTerminal Architecture

simpleTerminal is a GPU-accelerated terminal emulator, in the same family as
Alacritty, Kitty and Ghostty. This document describes how it is built and why.

Goals, in order:

1. **Simple design.** Few layers, few threads, few dependencies.
2. **Top performance.** High throughput and low input latency.
3. **Modern C++.** C++23, plain headers, CMake.
4. **Linux and Windows.** A thin platform layer calls native OS APIs directly.
   We do not use a third-party windowing library such as SDL or GLFW.

For the order in which this gets built, see [Roadmap.md](Roadmap.md).

---

## 1. Layers

The code has four layers. Dependencies flow **downward only**. A lower layer
never includes a header from a higher layer.

```
+-----------------------------------------------------------+
|  app/        main loop, wiring, config                    |
+-----------------------------------------------------------+
        |                     |
        v                     v
+--------------------+   +----------------------------------+
|  renderer/         |   |  platform/                       |
|  glyph atlas,      |-->|  Pty, Window, FontRasterizer,    |
|  instanced quads   |   |  GpuContext, Thread, memory, log |
|                    |   |  (one file per OS)               |
+--------------------+   +----------------------------------+
        |
        v
+-----------------------------------------------------------+
|  core/       VT parser, cell grid, scrollback, damage,    |
|              arena; pure C++23, zero OS calls             |
+-----------------------------------------------------------+
```

`app/` uses all three layers below it. `renderer/` reads the grid from `core/`
and draws through the `GpuContext` and `FontRasterizer` from `platform/`.
`core/` depends on nothing but the C++ standard library.

### 1.1 `core/` — the terminal model

`core/` is pure C++23. It makes **zero OS calls**, so it can be unit-tested
headless (with no window, no GPU and no shell).

- **VT parser.** A "VT parser" reads the byte stream a program writes
  (text plus escape sequences such as "move cursor" or "set color").
  We use the DEC/ANSI state machine designed by Paul Williams. This is the
  same design used by Alacritty's `vte` crate. It is a small table-driven
  state machine with well-known states (ground, escape, CSI, OSC, DCS, ...).
  `vt_parser.hpp`: `Parser` is plain data; `parser_feed(Parser&, span<const
  byte>, Sink&)` is a free function template that calls free functions on the
  Sink through ADL (`vt_print_ascii`, `vt_print_char`, `vt_execute`,
  `vt_esc_dispatch`, `vt_csi_dispatch`, `vt_osc_dispatch`, `vt_dcs_hook` /
  `vt_dcs_put` / `vt_dcs_unhook`), checked by the `VtSink` concept. No virtual,
  no function pointers. The transition table is `constexpr`. The terminal is
  always in UTF-8 mode: bytes 0x80-0x9F are UTF-8 data, never 8-bit C1
  controls. The header comment of `vt_parser.hpp` lists every behaviour rule.
- **ASCII fast path.** Most output is plain printable ASCII. In the ground
  state, the parser scans ahead for a run of printable bytes and writes the
  whole run into the grid in one step. A SIMD version (one CPU instruction
  working on many bytes at once) is optional and comes later.
- **Cell grid.** A 2D array of cells for the visible screen (`grid.hpp`).
  Rows live in fixed physical slots and a `row_map` maps screen row to slot.
  Scrolling a region (also a partial one) rotates only the `row_map` entries
  of that region and blanks the freed rows; cell data is never moved. See
  section 3 for the API.
- **Scrollback as a ring buffer of rows** (`scrollback.hpp`). A ring buffer is
  a fixed-size array with a moving start index. Scrolling moves the index; it
  **never memmoves** row data. Rows are pushed when they scroll off the top of
  the screen and read back by age (0 = newest).
- **Compact cells, 8 bytes each** (`cell.hpp`): `char32_t codepoint`,
  `uint16_t style` index and `uint16_t flags`. Full styles (foreground,
  background, attributes) are **interned** in a `StyleTable` (`style.hpp`):
  each distinct style is stored once and cells hold its 16-bit index. Index 0
  is the default style. When the table is full, new styles fall back to
  index 0 and the call reports `overflow`.
- **Per-row dirty flags.** When a row changes, its dirty flag is set (a
  full-screen scroll sets one `all_dirty` flag instead). The renderer uses
  these flags for **damage tracking** (knowing which parts of the screen
  changed since the last frame) and clears them with `grid_clear_dirty`.
- **Arena (bump allocator).** Carves the grid and scrollback out of one
  memory block that it is given. It makes no OS calls itself (see section 3).
- **Terminal (handlers).** `terminal.hpp` holds `struct Terminal`: the main
  and alternate `Grid`, the scrollback, the style table, tab stops, cursor
  (row, col, deferred `pending_wrap`), the current SGR style (`pen`, its
  interned index, and an `erase_style` that keeps only the background),
  scroll region, saved cursors (one per screen), mode flags, a fixed reply
  buffer and a title buffer. `Terminal` is itself the parser's `VtSink`: the
  `vt_*` hooks take `Terminal&`, so `parser_feed(parser, bytes, term)` (or
  `terminal_feed`) drives it. `terminal_init(term, arena, rows, cols,
  scrollback_lines)` allocates everything from the arena. Semantics follow
  xterm (deferred autowrap, BCE erase, region-aware CUU/CUD, IL/DL only
  inside the region, origin mode). The alternate screen (modes 47, 1047,
  1049) is a second grid of the same size with no scrollback; 1049 also
  saves and restores the cursor. Every code point is one cell wide until
  Phase 5. Replies for the program (DA1, DSR 5 and 6, DECXCPR) are appended
  to the reply buffer; the app calls `terminal_take_reply` after each feed
  and writes the bytes to the pty (a reply that does not fit is dropped and
  counted). OSC 0 and 2 store a truncated title; other OSCs and DCS are
  ignored. Charsets: `ESC ( ) * +` designate G0-G3 (ASCII, UK, DEC special
  graphics; finals `B A 0`, plus `1`/`2` as ASCII/graphics), SO/SI shift GL
  between G1 and G0, and printable ASCII is translated when the print hook runs
  (box-drawing code points for DEC graphics), so cells and the renderer only
  ever see Unicode. The ASCII run fast path is unchanged when GL is ASCII; DEC
  graphics and UK take a per-character slow path. DECSC/DECRC save and restore
  the designations and the shift with the cursor; DECSTR and RIS reset them. No
  single or locking shifts for G2/G3 yet. `grid_dump_text` (`grid_dump.hpp`) writes
  a grid as UTF-8 text for the headless tool and the golden tests.
  `terminal_resize(term, arena, rows, cols)` re-creates the two grids, the scrollback
  and the tab stops: it rewinds the arena to `Terminal::screen_mark` (taken right after the
  style table) and allocates again, so the terminal must be the last thing taken from the arena.
  Content is lost until reflow (Phase 5): both screens are blank and all dirty, the cursor is
  at the top left, the region is the whole screen; modes, pen, charsets and the active screen
  stay. If the new size does not fit, the old size is allocated again and the call reports the
  error.
- **Key encoding** (`key_encode.hpp`). `key_encode(KeyInput, app_cursor, span<char>)` is a
  pure function from a key press (X11 keysym, shift/ctrl/alt, the UTF-8 text the key types)
  to the bytes for the pty: text as typed, Enter = CR, Backspace = DEL (Ctrl+Backspace = BS),
  Tab, Shift+Tab = `CSI Z`, Ctrl+letter and `@ [ \ ] ^ _ ? space` as control bytes, Alt as an
  ESC prefix, arrows/Home/End as `CSI x` or `SS3 x` (DECCKM, `Terminal::modes.app_cursor_keys`),
  with a modifier as `CSI 1 ; m x`, Insert/Delete/PgUp/PgDn/F5-F12 as `CSI n ~`, F1-F4 as
  `SS3 P-S`. Keypad keys with NumLock off act as the matching navigation keys. Nothing else
  (no keypad application mode, no kitty keyboard protocol, no F13+).

### 1.2 `platform/` — thin OS layer

One header of free functions per module. One implementation file per OS.
CMake picks the file with `if(WIN32)`. There is **no `#ifdef` inside
`core/` or `renderer/`**, and the public platform headers are the same on
every OS.

| Module | Linux | Windows |
|---|---|---|
| Pty | `posix_openpt`/`grantpt`/`unlockpt`/`ptsname` (or `forkpty`); resize via `ioctl(TIOCSWINSZ)`; readiness via `epoll` | `CreatePseudoConsole`/`ResizePseudoConsole`/`ClosePseudoConsole` with pipes; blocking `ReadFile` on a dedicated IO thread |
| Window, input, clipboard | X11 via xcb first; Wayland (libwayland-client + xdg-shell) later | Win32 (`CreateWindowEx`, message loop) |
| Fonts / rasterization | FreeType + fontconfig; HarfBuzz later for ligatures and complex shaping | DirectWrite |
| GPU context | OpenGL 3.3 core via EGL (on xcb) | OpenGL 3.3 core via WGL |
| Threads | `pthread_create` | `CreateThread` |
| Memory (arena reservation) | `mmap` | `VirtualAlloc` |
| Log output | `write(2)` | `WriteFile` |

**Pty.** A pty ("pseudo-terminal") is a pair of endpoints. The shell talks
to one end as if it were a real terminal; we read and write the other end.

- On Linux, resizing calls `ioctl(TIOCSWINSZ)`. The kernel then sends
  `SIGWINCH` to the foreground process group, so the shell learns the new
  size by itself.
- On Windows, the pty is ConPTY (the Windows pseudo console). We ship our
  own `conpty.dll` and `OpenConsole.exe` side-by-side with our binary, as
  Windows Terminal and WezTerm do. The reason: the inbox (built-in) conhost
  lags behind upstream fixes.

**GPU context.** OpenGL 3.3 core runs on both OSes, so we keep one
renderer. A Direct3D 11 backend is added **only if** measurements later
show OpenGL on Windows is a bottleneck.

### 1.3 `renderer/` — drawing

- **Glyph atlas.** One `GL_R8` texture that holds every glyph we have drawn so far.
  Each glyph is rasterized (turned into pixels) **once**, then reused. For now the
  atlas is **printable ASCII only** (0x20..0x7E), built once at `renderer_init` with
  `font_rasterize`: 16 slots per row, each slot exactly one cell in size, and the
  glyph is blitted at its place inside the cell (so the shader needs no per-glyph
  offsets; pixels outside the cell are cut). Any other code point shows `?` until
  Phase 5/6 adds a dynamic atlas, fallback fonts and wide cells. Atlas pixels are
  built in a temporary arena block (given back after the upload).
- **Instanced quads.** Each cell is one quad (rectangle). Per-cell data goes in an
  instance buffer: 12 bytes (`CellInstance`: fg RGBA, bg RGBA, `uint16` atlas slot,
  `uint16` flags). The cell position comes from `gl_InstanceID` (column =
  `id % cols`, row = `id / cols`), the quad from `gl_VertexID` (a 4-vertex triangle
  strip), so there is no vertex buffer. Backgrounds and glyphs are drawn by the
  same shader: the fragment shader reads glyph coverage with `texelFetch` and mixes
  bg and fg. Underline and strikethrough are drawn in the shader from flags.
- **One draw call per frame** for the cell grid: a single `glDrawArraysInstanced`.
  `Renderer::stats` counts draw calls and uploaded rows of the last frame (the smoke
  app logs them). It counts our own calls; it is not an independent check (that
  needs RenderDoc).
- **Only dirty rows are re-uploaded** to the instance buffer. The renderer keeps a
  CPU copy of the instance buffer in the arena (sized once for the largest grid at
  `renderer_init`). A frame has two steps. **`renderer_snapshot`** (the caller holds
  the grid lock) rebuilds the instances of the rows that are dirty in the `Grid` (plus
  the old and new cursor row when the cursor moved) into that CPU copy, marks them in
  a per-row `row_pending` array, and **clears the grid's dirty flags in the same locked
  section: the snapshot owns the clearing**. **`renderer_draw`** (no lock) reads only
  the renderer's own snapshot (`RenderSnapshot`: instances, pending rows, cursor state),
  never the `Grid`, `StyleTable` or terminal; it uploads each pending run with one
  `glBufferSubData`, clears the pending marks and draws. Pending marks accumulate, so
  several snapshots before one draw (frame coalescing) lose nothing. The renderer
  has no mutex; the app owns it. Snapshot and draw run on the same (render) thread, so
  the snapshot buffers need no lock of their own. Resize (`renderer_resize`) sets the
  pixel and cell size and forces a full snapshot.
- **Colors and attributes.** `ColorKind::Default` uses fixed default colors,
  `Indexed` the 256-color xterm palette, `Rgb` is used as given. Inverse and
  invisible are applied on the CPU. Not drawn yet: bold, faint, italic, blink (one
  font face, no animation).
- **Cursor.** Drawn as an inverted cell (`RenderCursor`, taken from the terminal's
  cursor and `cursor_visible`). No bar, underline or blink yet (Phase 5).
- **GL function loading.** `gl_loader.{hpp,cpp}`: a plain struct of function
  pointers (`GlFunctions`) filled by name through `gpu_proc_address`; no loader
  library. The types come from `<GL/glcorearb.h>`, which Linux has; a Windows build
  must bundle that header (`gl_loader.cpp` and `gl_renderer.cpp` are only built
  with `if(NOT WIN32)` for now).
- **Files.** `cell_instances.{hpp,cpp}` is pure CPU code (palette, glyph slot,
  `fill_row_instances`, `RenderSnapshot` with `snapshot_init/resize/take`) and is
  unit-tested headless (`tests/renderer_test.cpp`). `gl_renderer.{hpp,cpp}` has
  `Renderer` plus `renderer_init`, `renderer_resize`, `renderer_snapshot` (a thin
  wrapper over `snapshot_take`), `renderer_draw`, `renderer_close`. The GL parts are
  checked by eye with `st_window_smoke` and the debug context, not in ctest.
- **Partial present / damage rects** where the platform supports them, so
  the compositor only updates the changed screen region. Not done yet.

### 1.4 `app/` — wiring

Owns the main loop. Reserves the arena, then creates the window, pty,
rasterizer, GPU context and renderer, and connects them. Loads config.

**Interactive app (Linux only for now).** `src/app/main.cpp` (`simpleTerminal [-e cmd args...]`,
`$SHELL` by default; Windows builds a stub, `main_stub.cpp`, until Phase 4). Startup order:
reserve the arena, take the pty read buffer, open the font, window, GPU context and renderer
(sized for the largest grid, 256 x 512 cells), then `terminal_init` (last, so that
`terminal_resize` can rewind the arena), then spawn the child. Two threads (see section 4):
the main thread and the IO thread, started with `thread_start` just before the main loop.

*IO thread* (`io_main`): `pty_wait_readable` (no timeout; 5 ms while a reply waits for a full
pty), then the stop flag is checked after every return (pending data beats a wake). It reads
the pty into the app's read buffer (at most 16 reads of 64 KiB per wake), and after each read
takes the grid lock, feeds the parser, copies `terminal_take_reply` into `App.replies`, releases
the lock and writes the replies under the pty write lock. After the reads it sets the atomic
`frame_dirty` and calls `window_wake` once, so a flood wakes the main thread once per batch,
not once per read. End of file sets `child_exited`, a fatal error `io_failed`; both also wake
the main thread, and the thread leaves its loop.

*Main thread* (`event_loop`): each turn collects `frame_dirty`, draws and presents one frame if
anything changed (`snapshot_locked` takes the grid lock only for `renderer_snapshot`; the draw
and present run without it), then `window_wait_events` (no timeout; 5 ms while keys wait for a
full pty; it returns on X events and on the IO thread's `window_wake`), handles all window
events (Close, Expose, Key, Resize) and flushes the key buffer. A burst of Resize events is
applied once: cells = window pixels / cell size (at least 1, at most the limits above);
`terminal_resize` and `pty_resize` run with the grid lock held, `renderer_resize` after the
unlock (it makes GL calls). Keys go through `key_encode` (the `modes.app_cursor_keys` read takes
the grid lock) into the key buffer that is flushed to the pty under the pty write lock; key bytes
and replies each have their own `Outbound` buffer, see 4.1. The loop ends on Close
(the child is killed by `pty_close`), on `child_exited` (the app returns the child's exit code) or
on `io_failed`. Shutdown: set `stop_io`, `pty_wake`, `thread_join`, then close the renderer and
the pty. No scrollback yet (0 lines; the UI is Phase 5). The render thread is the next step: for
now the main thread calls `renderer_snapshot` and `renderer_draw` itself.

**Headless driver (Linux only for now).** `src/app/headless_run.{hpp,cpp}`
(library `st_headless_lib`) is the main loop without a window: `headless_run`
spawns a command in a pty, feeds its output to the parser, writes terminal
replies (DA, DSR) back to the child, reaps it and dumps the grid as text.
`headless_replay` feeds a recorded byte buffer to a fresh terminal with no pty
(deterministic, for golden tests). Both take the arena block and the dump buffer
from the caller. `st_headless` (`headless_main.cpp`) is the command-line wrapper
(`--record` saves the raw output, `--replay` reads it back).

**Golden tests.** `tests/golden/<name>.rec` is a raw byte stream (output of a
real program or a hand-written one) and `<name>.txt` the grid it must give: the
`st_headless --cursor` dump. `tests/golden_test.cpp` lists the streams (name,
cols, rows), replays each with `headless_replay` and again in 1-byte and 7-byte
chunks, and compares exactly. The dump has text and cursor only, no styles. The
expected `.txt` files are reviewed by hand and cross-checked against tmux
(`scripts/crosscheck-golden.sh`, manual); they are never regenerated blindly.
`scripts/record-golden.sh` re-records the `.rec` files from the real programs.

---

## 2. Platform interfaces

All interfaces follow the same rules:

- **Plain structs and free functions.** No classes, no methods, no pimpl.
  Each module has a state struct that the caller owns (on the stack or in
  static storage), and free functions that take it by reference.
- **Native handles as OS-neutral types.** The struct stores handles as
  `int`, `void*`, `std::uintptr_t` or fixed `std::array`s. The `.cpp` casts
  them back to the real OS types (`HANDLE`, `HPCON`, `xcb_connection_t*`,
  ...). So OS headers (`<windows.h>`, `<xcb/xcb.h>`) never leak out of the
  `.cpp`, and the header is the same on every OS.
- **RAII is allowed on small resource structs.** A struct that owns an fd,
  a `HANDLE` or a GL object may have a destructor and deleted copy/move, so
  cleanup is automatic. Nothing else goes in as a member.
- Errors are returned as `std::expected<T, std::error_code>`. No exceptions
  cross the platform boundary.
- Buffers are passed as `std::span`. Output that the OS hands back (clipboard
  text, glyph pixels) is copied into a caller-provided buffer.

### 2.1 Pty

```cpp
// src/platform/pty.hpp  (same on every OS)
struct PtyConfig {
  std::string_view shell;                  // empty = $SHELL, else /bin/sh; no '/' = look up in PATH
  std::span<const std::string_view> args;  // after argv[0]; at most 31 args, all strings within 4 KiB
  uint16_t cols = 80, rows = 24;
};

// Owns the pty and the child. Linux: handles[0] = master fd, handles[1] = epoll fd.
// Destructor (and pty_close) kills and reaps a still-running child. Not copyable or movable.
struct Pty { std::array<std::uintptr_t, 4> handles; int child_pid = -1; };  // fds / HANDLEs / HPCON; cast in the .cpp

// TERM=xterm-256color. A program that cannot be executed is exit code 127 from
// pty_wait_child, not an error here. Closes `out` first if it is open.
std::expected<void, std::error_code> pty_spawn(Pty& out, const PtyConfig& cfg);
// Non-blocking: bytes read, 0 at end of file, errc::resource_unavailable_try_again if no data yet.
std::expected<size_t, std::error_code> pty_read(Pty& pty, std::span<std::byte> buf);
// Non-blocking: bytes written (may be partial); full buffer = resource_unavailable_try_again.
std::expected<size_t, std::error_code> pty_write(Pty& pty, std::span<const std::byte> buf);
std::expected<void, std::error_code> pty_resize(Pty& pty, uint16_t cols, uint16_t rows);
// Waits until pty_read would not block (data or EOF); timeout_ms < 0 = forever.
// false on timeout or when interrupted by a signal. This is where the IO thread sleeps (epoll).
std::expected<bool, std::error_code> pty_wait_readable(Pty& pty, int timeout_ms);
// Waits for the child and reaps it: exit code, or 128 + signal. errc::timed_out on timeout;
// a second call after success gives errc::no_child_process.
std::expected<int, std::error_code> pty_wait_child(Pty& pty, int timeout_ms);
int pty_event_fd(const Pty& pty) noexcept;   // fd that is readable when pty_read would not block, -1 if closed; for poll()
void pty_close(Pty& pty) noexcept;   // close, kill (SIGKILL) and reap if needed; safe to call twice
// pty_linux.cpp / pty_win32.cpp
```

`pty_read` never blocks; the IO thread loops on `pty_wait_readable` and then
`pty_read` until it reports "try again". The Windows ConPTY backend is not
implemented yet; how it fits this non-blocking contract is still open.

### 2.2 Window

```cpp
// src/platform/window.hpp (implemented: linux/window_xcb.cpp; Win32 later)
enum class EventKind : uint8_t { Expose, Resize, Close, Key };  // mouse, Focus come later

struct Event {
  EventKind kind; int32_t width, height;           // Resize
  uint32_t keysym; uint8_t mods;                   // Key: X11 keysym, kKeyModShift/Ctrl/Alt bits
  uint8_t text_len; std::array<char, 16> text;     // Key: UTF-8 the key types (Ctrl+C gives "\x03")
};

// Linux: handles = { xcb_connection_t*, xcb_window_t, screen number, WM_DELETE_WINDOW atom,
// xkb_context*, xkb_keymap*, xkb_state* }.
// width/height track the client size. Destructor calls window_close.
struct Window { std::array<std::uintptr_t, 8> handles; int32_t width, height; };

std::expected<void, std::error_code> window_create(Window& out, std::string_view title,
                                                   int32_t width, int32_t height);
// timeout_ms: 0 = poll, < 0 = wait forever. Returns how many events were written.
// Bursts of Expose are merged into one. Must be called from the creating thread.
std::expected<size_t, std::error_code> window_wait_events(Window& w, std::span<Event> out,
                                                          int timeout_ms);
int window_event_fd(const Window& w) noexcept;   // fd that is readable when events may wait, -1 if closed; for poll()
void window_close(Window& w) noexcept;
// Callable from any thread: makes a blocked (or the next) window_wait_events return 0.
// Linux: an eventfd polled next to the xcb socket. Win32 (Phase 4) must offer the same call.
std::expected<void, std::error_code> window_wake(Window& w) noexcept;
// Still to come: clipboard, mouse events.
```

**Keyboard.** Only key presses are reported (auto-repeat arrives as more presses). The
window loads the layout of the X server through the XKB extension (`xkbcommon-x11`:
`xkb_x11_keymap_new_from_device`). For each press, `window_xcb.cpp` loads the modifier and
group bits of the event into the `xkb_state` (`xkb_state_update_mask`) and then reads the
keysym and UTF-8 text from it, so no key-release tracking is needed and a modifier cannot get
stuck when the focus is lost. The `mods` bits come from the same event bits (Shift, Control,
Mod1 = Alt). A layout change after startup is not noticed (no XKB notify events yet). If the
server has no XKB extension, the window still works but reports no Key events. The
single-threaded Phase 2 app polled `window_event_fd` and `pty_event_fd` together; the threaded
app does not: the main thread waits in `window_wait_events` (woken by `window_wake`) and the IO
thread in `pty_wait_readable`. The two descriptor functions are Linux-only and no longer used by
the app (Win32 has no such descriptor).
xcb hands out `malloc`ed events and replies that the caller must `free`. That is
allocation demanded by a system library API (section 3), so `window_xcb.cpp` calls
`std::free` on exactly those pointers and nowhere else.

On Windows, `window_set_clipboard` must hand `SetClipboardData` memory from
`GlobalAlloc`. This is an OS-required allocation (see section 3).

### 2.3 FontRasterizer

```cpp
// src/platform/font.hpp (implemented: linux/font_freetype.cpp; DirectWrite later)
// Linux: handles = { FT_Library, FT_Face, FcConfig* }. Destructor calls font_close.
struct FontMetrics { int32_t cell_width, cell_height, baseline; };  // baseline: cell top -> baseline
struct GlyphMetrics { int32_t width, height, bearing_x, bearing_y, advance; };
struct Font { std::array<std::uintptr_t, 4> handles; FontMetrics metrics; };

// Best fontconfig match for `family` (empty = "monospace") at `pixel_size` px per em.
std::expected<void, std::error_code> font_open(Font& out, std::string_view family, uint32_t pixel_size);
// 8-bit coverage, tightly packed width*height bytes, into the caller's buffer.
// Blank glyphs (space) give width = height = 0. Color-bitmap fonts: errc::not_supported.
std::expected<void, std::error_code> font_rasterize(const Font& f, char32_t cp,
                                                    std::span<uint8_t> out_bitmap, GlyphMetrics& m);
void font_close(Font& f) noexcept;
```

The size is given in pixels, not points: the caller converts from point size and DPI. The
cell is `advance('M')` wide and `ceil(ascender) + ceil(-descender)` high. Style variants
(bold, italic) and fallback fonts are not part of this first cut; `font_rasterize` takes
no style argument yet. FreeType and fontconfig allocate internally (section 3).

### 2.4 GpuContext

```cpp
// src/platform/gpu.hpp (implemented: linux/gl_egl.cpp; WGL later)
// Linux: handles = { EGLDisplay, EGLSurface, EGLContext }. Destructor calls gpu_close.
struct GpuContext { std::array<std::uintptr_t, 4> handles; };

// Creates an OpenGL 3.3 core context bound to the window and makes it current.
// Debug builds (no NDEBUG) ask for a debug context and log every GL debug message.
std::expected<void, std::error_code> gpu_create(GpuContext& out, const Window& win);
std::expected<void, std::error_code> gpu_make_current(GpuContext& g);
std::expected<void, std::error_code> gpu_release_current(GpuContext& g);  // detach from this thread
std::expected<void, std::error_code> gpu_set_vsync(GpuContext& g, bool enabled);
std::expected<void, std::error_code> gpu_present(GpuContext& g);  // full swap; damage rects later
void* gpu_proc_address(const char* name) noexcept;                // GL function loader
void gpu_close(GpuContext& g) noexcept;
```

The Linux backend is **EGL on the xcb platform** (`EGL_PLATFORM_XCB_EXT`), not GLX. GLX
needs an Xlib `Display`, and the window layer uses xcb only; EGL accepts the xcb
connection directly and needs no extra library beyond the GL stack. `gpu_create` reads
the `Window::handles` layout of the same OS. Destroy the `GpuContext` before the `Window`.

### 2.5 Thread (sketch)

`std::thread` and `std::jthread` allocate on construction, so `src/` does not
use them. A small wrapper calls the native API instead.

```cpp
// src/platform/thread.hpp
struct Thread {
  std::uintptr_t handle = 0;  // pthread_t / HANDLE
  void (*entry_fn)(void*) = nullptr;  // kept here so no heap start record is needed
  void* entry_arg = nullptr;
};

std::expected<void, std::error_code> thread_start(Thread& out, void (*entry_fn)(void*), void* entry_arg);
std::expected<void, std::error_code> thread_join(Thread& thread);
// thread_linux.cpp (pthread_create) / thread_win32.cpp (CreateThread)
```

`std::mutex`, `std::atomic` and `std::condition_variable` are fine to use.

### 2.6 Memory reservation (sketch)

```cpp
// src/platform/memory.hpp
// Called once at startup. mmap on Linux, VirtualAlloc on Windows.
std::expected<std::span<std::byte>, std::error_code> memory_reserve(size_t bytes) noexcept;
void memory_release(std::span<std::byte> block) noexcept;
```

### 2.7 Log

A tiny in-house logger. We do **not** use spdlog: it uses `shared_ptr`,
maps and virtual (inheritance-based) sinks, which break the no-heap and
no-OOP rules.

- A log call formats with `fmt::format_to_n` into a stack buffer, then
  writes the bytes with `write(2)` on Linux or `WriteFile` on Windows.
- The log level is chosen by a compile-time macro. Disabled levels compile
  to nothing.
- Never log in the parser or render hot path.
- The logger lives in `src/platform/` because it does I/O. `core/` does not
  log, so it stays standard-library only.

```cpp
// src/platform/log.hpp
void log_write(std::string_view line) noexcept;  // write(2) / WriteFile
// ST_LOG_DEBUG / _INFO / _WARN / _ERROR("fmt {}", args...) -> log_message(level, fmt, args...)
```

CMake sets `ST_LOG_LEVEL` (cache var `ST_LOG_LEVEL`: DEBUG, INFO, WARN, ERROR,
OFF; empty means DEBUG in Debug builds, INFO otherwise). A disabled level
expands to `((void)0)`, so its arguments are not evaluated. A line is cut at
512 bytes. The `ST_LOG_*` macros are allowed in `.clang-tidy`
(`cppcoreguidelines-macro-usage.AllowedRegexp`).

These sketches show shape and style. Exact members will change as code is
written.

---

## 3. Memory

**Rule: no allocation after startup.** Our own code never calls `new`,
`malloc`, `calloc`, `realloc` or `free`, and never uses allocating types
(`std::string`, `std::vector`, `std::function`, `std::unique_ptr`,
`std::shared_ptr`, `std::make_unique`, `std::map`). Views use
`std::string_view` and `std::span`. This matches the well-known "no dynamic
allocation after initialization" rule (NASA/JPL Power of Ten, rule 3).

**One arena, reserved at startup.**

- At startup, `app/` calls `memory_reserve` once. It reserves one memory
  block from the OS: `mmap` on Linux, `VirtualAlloc` on Windows. Physical
  pages are committed only when they are first touched, so unused space
  costs no RAM. This is the one allowed OS reservation.
- A simple **bump allocator** in `core/` carves that block. Each request
  takes the next aligned slice; nothing is freed one by one.
- The grid, scrollback and other runtime-sized storage come from the arena.
  Because untouched pages cost nothing, the arena can be sized for the
  largest grid and scrollback we allow. This handles window resize and a
  configurable scrollback length without allocating later.

```cpp
// src/core/arena.hpp
struct Arena { std::byte* base; size_t size; size_t used; };
void arena_init(Arena& a, std::span<std::byte> block) noexcept;
std::expected<void*, std::error_code> arena_alloc(Arena& a, size_t bytes, size_t align) noexcept;
template<typename T>   // trivial T only; fails with value_too_large if count * sizeof(T) overflows
std::expected<std::span<T>, std::error_code> arena_alloc_array(Arena& a, size_t count) noexcept;
size_t arena_mark(const Arena& a) noexcept;
void arena_reset_to(Arena& a, size_t mark) noexcept;   // give back everything after `mark`
void arena_reset(Arena& a) noexcept;
```

**Grid, scrollback and styles (`src/core/{cell,style,scrollback,grid}.hpp`).**
All storage is allocated from the arena at init; nothing is allocated later.
Init functions return `std::expected<void, std::error_code>`: `invalid_argument`
for a zero size, `not_enough_memory` when the arena is full (the arena is left
as it was).

```cpp
struct Cell { char32_t codepoint; uint16_t style; uint16_t flags; };   // 8 bytes, trivial
Cell blank_cell(uint16_t style);

struct StyleTable;  struct StyleRef { uint16_t index; bool overflow; };
expected<void, error_code> style_table_init(StyleTable&, Arena&, uint32_t capacity /* 1..65536 */);
StyleRef style_intern(StyleTable&, const Style&);   // dedup; full table -> {0, overflow=true}
const Style& style_get(const StyleTable&, uint16_t index);

struct Scrollback;  // capacity rows of fixed `cols`; capacity 0 = off; block is not touched at init
expected<void, error_code> scrollback_init(Scrollback&, Arena&, uint32_t capacity, uint32_t cols);
void scrollback_push(Scrollback&, span<const Cell> row);     // evicts the oldest when full
span<const Cell> scrollback_row(const Scrollback&, uint32_t age);   // 0 = newest; empty if age >= count

struct Grid;
expected<void, error_code> grid_init(Grid&, Arena&, uint32_t rows, uint32_t cols);
span<Cell> grid_row(Grid&, uint32_t row);
void grid_put(Grid&, row, col, char32_t cp, uint16_t style, uint16_t flags = 0);
void grid_erase_cells(Grid&, row, col_begin, col_end, style);   // [begin, end)
void grid_erase_rows(Grid&, row_begin, row_end, style);
void grid_scroll_up(Grid&, Scrollback*, top, bottom, n, style);  // region [top, bottom); feeds scrollback if top == 0
void grid_scroll_down(Grid&, top, bottom, n, style);
void grid_insert_lines / grid_delete_lines(Grid&, row, bottom, n, style);
void grid_insert_chars / grid_delete_chars(Grid&, row, col, n, style);
bool grid_row_dirty(const Grid&, row);  size_t grid_dirty_rows(const Grid&, span<uint32_t> out);
void grid_mark_dirty(Grid&, row);       void grid_clear_dirty(Grid&);
```

Out-of-range positions and `n == 0` are no-ops; callers (the VT handlers) clamp.
**Resize** re-creates the grid: take `arena_mark` before `grid_init`, then
`arena_reset_to(mark)` and init again with the new size. Content and
scrollback are not carried over until reflow is built (Roadmap Phase 5). Put
the style table before the mark so its indices stay valid.

**Where other storage goes.**

- Small, naturally-fixed things keep compile-time sizes (`std::array`).
- Large buffers go in the arena or in static storage, **never on the
  stack**. The default stack is 1 MB on Windows and 8 MB on Linux.

**Exception: OS-required allocation.** Allocation done inside, or demanded
by, an OS or system library API is allowed, only where the API requires it.
Examples: Windows `SetClipboardData` needs memory from `GlobalAlloc`;
FreeType, fontconfig, xcb, DirectWrite and GL drivers allocate internally.

Catch2 allocates internally, so the no-heap rule covers `src/` only, not
`tests/` or `bench/`.

---

## 4. Threading model

This is the key performance idea. There are three threads:

| Thread | Job |
|---|---|
| **Main** | Window and input events. Writes keystrokes to the pty. |
| **IO** | Reads the pty and parses bytes into the grid **as fast as they arrive**. |
| **Render** | Wakes on vsync, snapshots **only dirty rows**, draws. |

The IO and render threads are native threads started with `thread_start`
(`pthread_create` on Linux, `CreateThread` on Windows; see section 2.5).
`std::thread` is not used.

```
           keyboard / mouse / resize
                     |
                     v
   +-----------------------------+  pty_write()  +------------------+
   |  Main thread                |-------------->|                  |
   |  window_wait_events         |  pty_resize() |   Pty            |
   +-----------------------------+-------------->|  (shell process) |
                                                 |                  |
   +-----------------------------+  pty_read()   |                  |
   |  IO thread                  |<--------------|                  |
   |  VT parser -> grid          |               +------------------+
   |  set row dirty flags        |
   +--------------+--------------+
                  |  grid guarded by mutex
                  |  (or double-buffer)
                  v
   +-----------------------------+
   |  Render thread              |
   |  wait for vsync             |
   |  lock, copy dirty rows,     |
   |  clear flags, unlock        |
   |  upload, 1 draw call,       |
   |  gpu_present(damage)        |
   +-----------------------------+
```

How it works:

- The IO thread never waits for the renderer. It parses every byte.
- The grid is shared. Access is guarded by a `std::mutex`, or by a
  double-buffer (two copies; the renderer reads one while the parser writes
  the other). We start with a mutex because it is simpler, and switch only
  if measurements show contention.
- The render thread holds the lock only long enough to copy dirty rows.
- **Frames are coalesced.** If the shell prints faster than the screen
  refreshes, the renderer only draws the latest state. A `cat` of a huge
  file skips all intermediate frames, so throughput is limited by parsing,
  not by drawing.
- Input and window events stay on the main thread, because both Win32 and
  X11 expect window calls from the thread that created the window.

On Linux the IO thread waits with `epoll` on the pty and a wake-up eventfd
(`pty_wait_readable` returns false after `pty_wake`; shutdown = set an atomic flag, `pty_wake`, join). On Windows it does a blocking `ReadFile` on the ConPTY
output pipe.

### 4.1 Who holds the lock, who writes the pty, who resizes

Decided for Phase 3. The IO thread is implemented in `src/app/main.cpp` and follows these
rules; the render thread must keep them too.

- **Grid lock.** One `std::mutex`, created and owned by the app (not by `core/` or the
  renderer). It protects the `Terminal`, `Grid`, `StyleTable` and scrollback. The IO
  thread holds it while it feeds bytes to the parser; the render thread holds it only
  inside `renderer_snapshot`. `renderer_draw`, GL calls and `gpu_present` never run under
  it. Lock order: no other lock is taken while the grid lock is held (the pty write lock
  included), so there is nothing to deadlock on.
- **Replies.** Core appends replies (DA, DSR, DECXCPR) to its fixed reply buffer while the
  grid lock is held. `terminal_take_reply` returns a span into that lock-protected state,
  so the IO thread feeds, takes **and copies** it into its own app-owned `Outbound` buffer
  (`App.replies`) in the same lock hold. Only after releasing the lock does it write that
  buffer to the pty. Key bytes never share a buffer with replies: the main thread encodes
  keys into `App.keys` and writes them itself. Reading `modes.app_cursor_keys` for
  `key_encode` takes the grid lock for that one read.
- **Pty writes.** Both the IO and the main thread call `pty_write`. A small pty write
  mutex (taken after the grid lock is released, never while holding it) is held around each
  write. A reply and a key sequence never interleave: a whole sequence that the pty takes in
  one `pty_write` is atomic under the mutex. If the pty is full (`EAGAIN`) and a write is
  partial, the buffer is marked `partial` and its rest must be written before the other
  buffer writes anything (`flush_own` in `main.cpp`: each thread flushes only its own buffer, and
  reads the other buffer's `partial` flag only under the pty write mutex). The guarantee therefore holds per complete
  sequence. A buffer holding several queued sequences is treated as one unit, which is
  conservative.
- **Resize.** `terminal_resize` (rewinds the arena, reallocates grids; scrollback is lost
  today) and `pty_resize` are called by the main thread, which handles the window resize
  event, with the grid lock held, so never during a parse or a snapshot. The main thread
  also publishes the new pixel size (under the grid lock, or an atomic), because
  `renderer_resize` takes pixel width and height as well as rows and columns, and a
  pixel-only change leaves rows and columns equal. The render thread owns the GL context
  and calls `renderer_resize` itself; the main thread never makes GL calls. The size check
  and `renderer_snapshot` happen in the **same lock hold**: the render thread compares the
  published pixel size and rows/cols with the renderer's; if they differ (a mismatch;
  `renderer_snapshot` also returns `invalid_argument` on a cell-size mismatch) it drops
  the lock, calls `renderer_resize` (GL, outside the lock), takes the lock again and retries
  the check and snapshot. A mismatch is the retry signal, so `terminal_resize` can never slip
  in between the check and the snapshot.

---

## 5. Directory layout

```
simpleTerminal/
├── CMakeLists.txt
├── CMakePresets.json
├── cmake/                 # Warnings.cmake (all per-compiler flags), ClangTidy.cmake (opt-in tidy), Dependencies.cmake (fmt, Catch2 via FetchContent)
├── scripts/               # check-format.sh, check-banned.sh (run by CI)
├── src/
│   ├── core/              # parser, grid, scrollback, styles, arena (no OS calls)
│   ├── platform/
│   │   ├── *.hpp          # free-function headers: pty, window, font, gpu, thread, memory, log
│   │   ├── linux/         # pty_linux.cpp, window_xcb.cpp, font_freetype.cpp, gl_egl.cpp ...
│   │   └── win32/         # pty_win32.cpp, window_win32.cpp, font_dwrite.cpp, gl_wgl.cpp ...
│   ├── renderer/          # glyph atlas, shaders, instanced draw
│   └── app/               # main.cpp, main loop, config
├── tests/                 # headless Catch2 unit tests for core/
├── bench/                 # Catch2 micro-benchmarks; results.md
├── third_party/           # bundled conpty.dll + OpenConsole.exe (fmt/Catch2 come from FetchContent)
└── docs/                  # Architecture.md, Roadmap.md
```

CMake adds `src/platform/linux/*` or `src/platform/win32/*` with
`if(WIN32)`. Only one set is ever compiled.

---

## 6. C++23, code rules and dependencies

### 6.1 C++23 and toolchain

**We use:** `std::expected` (errors as values), `std::span` (non-owning
views of buffers), `std::byteswap`, and other C++23 library features as
compiler support allows. For formatted output we use {fmt}, not
`std::print` or `std::format`: those may allocate, depending on the
standard library (see 6.3).

**We do not use C++ modules** (`import std`). Compiler support is uneven:
as of 2026 MSVC still has parts of C++23 under preview, and the status of
`import std` in GCC and Clang is unconfirmed. We use plain headers and CMake.
Check the [cppreference compiler support table](https://en.cppreference.com/w/cpp/compiler_support.html)
before adopting a new feature.

**Compiler:** we recommend **Clang on both OSes** (clang-cl on Windows).
One compiler front end means fewer differences in warnings, bugs and
supported features.

### 6.2 Code rules

- **No OOP:** no inheritance, no `virtual`, no methods. Plain `struct`s hold
  data; free functions act on them. Allowed: destructors and deleted
  copy/move on small resource structs (fd, `HANDLE`, GL object) so cleanup
  is automatic (RAII). Nothing else as members.
- **No `class` types.** `enum class` is allowed (preferred over plain
  enums). Write templates as `template<typename T>`.
- **No heap after startup.** See section 3.
- **No `std::thread` / `std::jthread`.** See section 2.5.
- Errors are `std::expected<T, std::error_code>`. No exceptions across layer
  boundaries.

CI fails on banned identifiers in `src/` (see Roadmap Phase 0).

### 6.3 Dependencies

Native OS APIs (section 1.2), plus these libraries only. Ask before adding
any other dependency.

| Library | Use |
|---|---|
| {fmt} | Formatting into fixed buffers (rules below) |
| xkbcommon | Keymaps (Linux: `xkbcommon` + `xkbcommon-x11` + `xcb-xkb`, in the window layer only) |
| HarfBuzz | Ligatures and complex shaping (Phase 6 only) |
| Catch2 | Unit tests (`tests/`) and micro-benchmarks (`bench/`) only; never linked into the app |

**{fmt} rules.**

- Only `fmt::format_to_n` / `fmt::format_to` into fixed buffers: a stack
  `std::array<char, N>` or the arena. `FMT_COMPILE` is encouraged for format
  strings.
- Banned: `fmt::format` (returns `std::string`), `fmt::memory_buffer`
  (spills to the heap), `fmt::to_string`.
- Why {fmt}: formatting is not on the parser or render hot path, so it was
  not chosen for raw speed. It was chosen because it behaves the same on
  Clang and MSVC and can write into fixed buffers.
- `core/` depends only on the C++ standard library, so it does not use
  {fmt}.

---

## 7. Performance measurement

There is **no independent, current benchmark** that compares Alacritty,
Kitty, Ghostty, WezTerm and foot. So we measure ourselves, on our own
hardware, against those terminals.

| Metric | How |
|---|---|
| Throughput | [vtebench](https://github.com/jwilm/vtebench), plus `cat` of a 1 GB file |
| Input latency | typometer (measures key press to pixel on screen) |
| Memory | Resident memory with 100k lines of scrollback |
| Startup time | Process start to first frame shown |

Micro-benchmarks for `core/` use Catch2's `BENCHMARK` in `bench/`. All
numbers, versions and hardware go in `bench/results.md`.

Notes:

- vtebench's own README warns that it is not a full comparison of
  terminals. We treat it as one signal among several.
- Ghostty reports about **7.3x faster ASCII parsing with SIMD**. This is the
  author's own measurement on an Apple M3 Max — a vendor claim, not an
  independent result. It is the reason SIMD is on our list for later.
- Every optimization (SIMD, double-buffer, D3D11) must be justified by a
  measurement before and after.

---

## 8. Limits and risks

**Windows: ConPTY cannot be bypassed.** There is no supported way to run
console apps such as cmd or PowerShell without ConPTY. ConPTY parses the
app's output and re-emits it as VT sequences. This adds latency and can
cause artifacts on resize. A "passthrough mode" was discussed
([microsoft/terminal #1985](https://github.com/microsoft/terminal/issues/1985),
[#1173](https://github.com/microsoft/terminal/issues/1173)) but was never
shipped as a public feature. In 2023 a maintainer called it basically
useless, at about 50 MB/s versus about 300 MB/s raw. Its status after 2023
is unconfirmed. So "no emulation in between" is impossible on Windows, and
**Windows will likely be slower than Linux.**

**`ReleasePseudoConsole` availability.** This call exists only on
Windows 11 24H2+ / Server 2025, or with a bundled `conpty.dll`. This comes
from a third-party source and must be verified before we rely on it.

**Bundled ConPTY.** Shipping our own `conpty.dll` + `OpenConsole.exe` gives
us upstream fixes, but we must track and update them ourselves.

**Measuring under WSL2.** The developer works in WSL2. WSLg (the WSL GUI
support) is based on RDP (remote desktop), so any latency measured there is
meaningless. Rules:

- Measure Linux on **bare metal**.
- Build and measure Windows **natively**, not through WSL.
- WSL2 is fine for building and running `core/` unit tests.

**Scope risks.** Wayland, HarfBuzz shaping and a D3D11 backend are
deferred. Each one adds code to the platform layer; we add them only when
needed.

---

## 9. References

- ConPTY API: https://learn.microsoft.com/en-us/windows/console/createpseudoconsole
- Introducing ConPTY: https://devblogs.microsoft.com/commandline/windows-command-line-introducing-the-windows-pseudo-console-conpty/
- ConPTY passthrough discussion: https://github.com/microsoft/terminal/issues/1985
- ConPTY passthrough discussion: https://github.com/microsoft/terminal/issues/1173
- Windows Terminal Preview 1.21: https://devblogs.microsoft.com/commandline/windows-terminal-preview-1-21-release/
- `posix_openpt(3)`: https://man7.org/linux/man-pages/man3/posix_openpt.3.html
- `forkpty(3)`: https://man7.org/linux/man-pages/man3/forkpty.3.html
- `tty_ioctl(4)` (`TIOCSWINSZ`): https://man7.org/linux/man-pages/man4/tty_ioctl.4.html
- DirectWrite: https://learn.microsoft.com/en-us/windows/win32/directwrite/direct-write-portal
- Announcing Alacritty: https://jwilm.io/blog/announcing-alacritty/
- Ghostty devlog 006 (SIMD parsing): https://mitchellh.com/writing/ghostty-devlog-006
- libghostty: https://mitchellh.com/writing/libghostty-is-coming
- vtebench: https://github.com/jwilm/vtebench
- C++ compiler support: https://en.cppreference.com/w/cpp/compiler_support.html
