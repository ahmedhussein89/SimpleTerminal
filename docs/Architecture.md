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
  counted). OSC 0 and 2 store a truncated title; other OSCs, DCS and
  charset designation are ignored. `grid_dump_text` (`grid_dump.hpp`) writes
  a grid as UTF-8 text for the headless tool and the golden tests.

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
| GPU context | OpenGL 3.3 core via GLX or EGL | OpenGL 3.3 core via WGL |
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

- **Glyph atlas.** One texture that holds every glyph we have drawn so far.
  Each glyph is rasterized (turned into pixels) **once**, then reused.
- **Instanced quads.** Each cell is one quad (rectangle). Per-cell data
  (atlas position, colors) goes in an instance buffer. The GPU draws all
  cells from one template quad.
- **One draw call per frame** for the cell grid.
- **Only dirty rows are re-uploaded** to the instance buffer.
- **Partial present / damage rects** where the platform supports them, so
  the compositor only updates the changed screen region.

### 1.4 `app/` — wiring

Owns the main loop. Reserves the arena, then creates the window, pty,
rasterizer, GPU context and renderer, and connects them. Loads config.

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
void pty_close(Pty& pty) noexcept;   // close, kill (SIGKILL) and reap if needed; safe to call twice
// pty_linux.cpp / pty_win32.cpp
```

`pty_read` never blocks; the IO thread loops on `pty_wait_readable` and then
`pty_read` until it reports "try again". The Windows ConPTY backend is not
implemented yet; how it fits this non-blocking contract is still open.

### 2.2 Window (sketch)

```cpp
// src/platform/window.hpp
enum class EventKind { Key, Text, MouseButton, MouseMove, Scroll,
                       Resize, Focus, Close };

struct Event {
  EventKind kind;
  uint32_t  key = 0, mods = 0;   // Key, MouseButton
  char32_t  text = 0;            // Text (already translated by the OS)
  int32_t   x = 0, y = 0;        // mouse position or new size in pixels
};

struct Window { std::uintptr_t handles[4]; };  // xcb_connection_t*, xcb_window_t / HWND; cast in the .cpp

std::expected<void, std::error_code> window_create(Window& out, std::string_view title,
                                                   int width, int height);
// Blocks until at least one event; fills `out`, returns how many.
std::expected<size_t, std::error_code> window_wait_events(Window& w, std::span<Event> out);
void window_wake(Window& w);                    // unblock window_wait_events from another thread
std::expected<void, std::error_code> window_set_clipboard(Window& w, std::string_view utf8);
// Copies clipboard text into `out`; returns the number of bytes written.
std::expected<size_t, std::error_code> window_clipboard(Window& w, std::span<char> out);
void* window_native_handle(const Window& w);    // xcb_window_t / HWND, for the GPU context
// window_xcb.cpp / window_win32.cpp
```

On Windows, `window_set_clipboard` must hand `SetClipboardData` memory from
`GlobalAlloc`. This is an OS-required allocation (see section 3).

### 2.3 FontRasterizer (sketch)

```cpp
// src/platform/font.hpp
struct FontConfig { std::string_view family; float size_pt; float dpi; };
struct FontMetrics { int cell_width, cell_height, baseline; };

struct GlyphBitmap {
  int width, height, bearing_x, bearing_y;
  std::span<std::byte> pixels;                 // view into the caller's buffer; 8-bit alpha (or RGBA for color emoji)
};

struct FontRasterizer { std::uintptr_t handles[4]; };  // FT_Library, FT_Face / IDWriteFactory, ...

std::expected<void, std::error_code> font_open(FontRasterizer& out, const FontConfig& cfg);
FontMetrics font_metrics(const FontRasterizer& f);
// Writes pixels into `buf`; the returned bitmap points into it.
std::expected<GlyphBitmap, std::error_code> font_rasterize(FontRasterizer& f, char32_t cp,
                                                           uint8_t style, std::span<std::byte> buf);
// font_freetype.cpp / font_dwrite.cpp
```

### 2.4 GpuContext (sketch)

```cpp
// src/platform/gpu.hpp
struct Rect { int x, y, w, h; };

struct GpuContext { std::uintptr_t handles[4]; };  // GLXContext / EGLContext / HGLRC, HDC

// Creates an OpenGL 3.3 core context bound to the window.
std::expected<void, std::error_code> gpu_create(GpuContext& out, void* native_window);
void gpu_make_current(GpuContext& g);
void gpu_set_vsync(GpuContext& g, bool on);
// Presents the frame. Uses partial present when `damage` is non-empty
// and the platform supports it; otherwise a full swap.
std::expected<void, std::error_code> gpu_present(GpuContext& g, std::span<const Rect> damage);
// gl_glx.cpp / gl_egl.cpp / gl_wgl.cpp
```

### 2.5 Thread (sketch)

`std::thread` and `std::jthread` allocate on construction, so `src/` does not
use them. A small wrapper calls the native API instead.

```cpp
// src/platform/thread.hpp
struct Thread { std::uintptr_t handle; };  // pthread_t / HANDLE

std::expected<void, std::error_code> thread_start(Thread& out, void (*fn)(void*), void* arg);
std::expected<void, std::error_code> thread_join(Thread& t);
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

On Linux the IO thread can use `epoll` to wait on the pty and a wake-up fd
(for shutdown). On Windows it does a blocking `ReadFile` on the ConPTY
output pipe.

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
│   │   ├── linux/         # pty_linux.cpp, window_xcb.cpp, font_freetype.cpp, gl_glx.cpp ...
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
| xkbcommon | Keymaps |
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
