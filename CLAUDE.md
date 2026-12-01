# simpleTerminal

## Project

simpleTerminal is a GPU-accelerated terminal emulator, in the same family as
Alacritty, Kitty and Ghostty. Goals, in order: simplest design, top
performance, C++23, Linux and Windows, with a thin native platform layer (no
SDL, GLFW or Qt). `docs/Architecture.md` (design) and `docs/Roadmap.md`
(phases and tasks) are the source of truth. If this file disagrees with them,
the docs win. **Before starting work, check `docs/Roadmap.md` for the current
phase** (the first phase with unchecked boxes) and stay inside it.

## Layout

```
src/core/              parser, grid, scrollback, styles, arena (no OS calls)
src/platform/*.hpp     free-function headers: pty, window, font, gpu, thread, memory, log
src/platform/linux/    pty_linux.cpp, window_xcb.cpp, font_freetype.cpp, gl_glx.cpp ...
src/platform/win32/    pty_win32.cpp, window_win32.cpp, font_dwrite.cpp, gl_wgl.cpp ...
src/renderer/          glyph atlas, shaders, instanced draw
src/app/               main.cpp, main loop, config
tests/                 headless Catch2 unit tests for core/
bench/                 Catch2 micro-benchmarks; results.md
third_party/           bundled conpty.dll + OpenConsole.exe (fmt/Catch2 are fetched by CMake)
cmake/                 Warnings.cmake, ClangTidy.cmake, Dependencies.cmake
scripts/               check-format.sh, check-banned.sh (also run by CI)
docs/                  Architecture.md, Roadmap.md
```

## Hard rules (do not break)

- `core/` makes zero OS calls and includes no platform headers. It must build
  and pass its tests headless (no window, no GPU, no shell).
- Dependencies flow downward only: `app/` -> `renderer/` -> `platform/` and
  `core/`. `core/` depends on nothing but the C++ standard library. A lower
  layer never includes a header from a higher layer.
- Pick the OS in CMake with `if(WIN32)`. No `#ifdef _WIN32` in `core/` or
  `renderer/`. Public platform headers are identical on every OS.
- OS headers (`<windows.h>`, `<xcb/xcb.h>`) never leak out of the `.cpp`. No
  pimpl. Platform state lives in plain structs owned by the caller (stack or
  static storage). Headers store native handles as OS-neutral types (`int`,
  `void*`, `std::uintptr_t`, fixed `std::array`s); the `.cpp` casts them back.
- **No heap: never call `new`, `malloc`, `calloc`, `realloc`, or `free` in
  `src/`.** Do not use allocating types such as `std::string`, `std::vector`,
  `std::function`, `std::unique_ptr`, `std::shared_ptr`, `std::make_unique`,
  or `std::map`. Use `std::string_view` and `std::span` for views.
- **No allocation after startup.** At startup, reserve one arena from the OS
  (`mmap` / `VirtualAlloc`; pages are committed only when touched) and carve
  it with a simple bump allocator; that is the one allowed OS reservation.
  Grid, scrollback and other runtime-sized storage come from it; small,
  naturally-fixed things stay `std::array`. Large buffers go in the arena or
  static storage, never on the stack (default stack: 1 MB Windows, 8 MB
  Linux). Why: NASA/JPL Power of Ten rule 3 (no dynamic allocation after
  initialization); it also handles window resize and configurable scrollback.
- Exception: allocation inside or demanded by an OS/system library API, only
  where the API requires it (`SetClipboardData` needs `GlobalAlloc` memory;
  FreeType, fontconfig, xcb, DirectWrite, GL drivers allocate internally).
- No `std::thread` / `std::jthread` (they allocate on construction). Use the
  platform thread API (`pthread_create` / `CreateThread` behind free
  functions). `std::mutex`, `std::atomic`, `std::condition_variable` are fine.
- **No OOP:** no inheritance, no `virtual`, no methods. Plain `struct`s hold
  data; free functions act on them. Allowed: destructors and deleted copy/move
  on small resource structs (fd, `HANDLE`, GL object) so cleanup is automatic
  (RAII). Nothing else as members. No `class` types. `enum class` is allowed
  (preferred over plain enums). Write templates as `template<typename T>`.
- Return errors as `std::expected<T, std::error_code>`. No exceptions across
  layer boundaries. Pass buffers as `std::span`.
- C++23 with plain headers. No modules, no `import std`. Use `std::expected`,
  `std::span`, and {fmt} (`std::print`/`std::format` may allocate, depending
  on the standard library). Check compiler support before a new feature.
- {fmt}: only `fmt::format_to_n` / `fmt::format_to` into fixed buffers (stack
  `std::array<char, N>` or arena); `FMT_COMPILE` encouraged. Banned:
  `fmt::format`, `fmt::memory_buffer`, `fmt::to_string` (they allocate).
- Logging: tiny in-house logger in `src/platform/` (`fmt::format_to_n` into a
  stack buffer, then `write(2)` / `WriteFile`). A compile-time macro picks the
  level; disabled levels compile to nothing. Never log in the parser or render
  hot path. No spdlog (`shared_ptr`, maps, virtual sinks).
- Native APIs only:
  - Linux: `posix_openpt`/`forkpty`, `ioctl(TIOCSWINSZ)`, `epoll`; xcb
    (Wayland later); FreeType + fontconfig; OpenGL 3.3 core via GLX or EGL.
  - Windows: ConPTY; Win32 window/input/clipboard; DirectWrite; OpenGL 3.3
    core via WGL.
  - Allowed extra libraries: {fmt}, xkbcommon (keymaps), HarfBuzz (Phase 6
    only), Catch2 (tests and benchmarks only, never linked into the app).
  - **Ask before adding any other dependency.**
- Windows always goes through ConPTY; there is no supported bypass. Bundle
  `conpty.dll` + `OpenConsole.exe` in `third_party/`.

## Performance rules

- Threading (from Phase 3): the IO thread reads the pty and parses; the render
  thread wakes on vsync and draws from dirty rows only. Frames are coalesced.
- One draw call per frame for the cell grid; re-upload only dirty rows.
- Any change that claims a speedup must include before/after numbers from the
  Phase 3 benchmarks (vtebench, `cat` of a 1 GB file, typometer latency,
  memory with 100k scrollback lines, startup to first frame), run on the
  same machine. Record numbers, versions and hardware in `bench/results.md`.
- Never invent performance targets; they come from our own baselines.
- `core/` micro-benchmarks (Catch2 `BENCHMARK`, `bench/`) follow the same rule.

## Build & test

Compilers: Clang on Linux, clang-cl on Windows. CMake presets.

```
cmake --preset linux-clang-debug
cmake --build --preset linux-clang-debug
ctest --preset linux-clang-debug
# also: linux-clang-release, linux-clang-asan (ASan + UBSan),
#       linux-clang-tidy (debug build with clang-tidy; findings fail the build),
#       windows-clang-cl-debug, windows-clang-cl-release
build/linux-clang-debug/bench/st_bench    # micro-benchmarks, not in ctest
scripts/check-format.sh                   # clang-format --dry-run --Werror
scripts/check-banned.sh                   # banned identifiers in src/
build/linux-clang-debug/src/app/st_headless [--cols N] [--rows N] [--record F | --replay F] [--cursor] [--] cmd args...
                                          # runs cmd in a pty, prints the grid as text (Linux)
scripts/run-fuzz.sh [seconds]             # builds preset linux-clang-fuzz, fuzzes the VT parser (default 60)
scripts/record-golden.sh [name...]         # re-records tests/golden/*.rec; review the new dump, then update the .txt
```

{fmt} and Catch2 are fetched by CMake (`cmake/Dependencies.cmake`, pinned
tags), not vendored. Warning flags live only in `cmake/Warnings.cmake` and are
applied per target, so third-party code is not built with `-Werror`.

- Warnings are errors (clang: `-Wall -Wextra -Werror` plus `-Wshadow
  -Wconversion -Wsign-conversion -Wold-style-cast` and more, see
  `cmake/Warnings.cmake`; clang-cl: `/W4 /WX`). Fix warnings, don't silence
  them. clang-tidy (`.clang-tidy`) runs on first-party targets only; CI pins
  LLVM 22.
- Linux sanitizer preset runs the tests under ASan + UBSan; TSan for the
  threaded build (Phase 3).
- Testing is Catch2 only: `TEST_CASE` / `SECTION` / `REQUIRE` in `tests/`,
  `BENCHMARK` in `bench/`. Do not add another test or benchmark framework.
  Catch2 allocates internally, so the no-heap rule covers `src/` only.
- Format with clang-format (`.clang-format`); CI fails on bad formatting.
  CI also fails on banned identifiers in `src/` (see Roadmap Phase 0).
- Parser changes: run the libFuzzer target and the golden byte-stream tests;
  check vttest screens through the headless tool.

## Environment gotchas

- The developer works in WSL2. WSLg is RDP-based, so latency and frame
  numbers there are meaningless: benchmark on bare-metal Linux only. WSL2 is
  fine for building and running `core/` unit tests.
- Windows builds and tests run natively, never from WSL or cross-compiled.

## Working style

- Keep it simple: make the smallest change that solves the task. No
  speculative abstractions, no "for later" hooks.
- Don't add v1 non-goals from `docs/Roadmap.md`: tabs/splits, multiplexing,
  image protocols (kitty graphics, sixel), scripting, ligatures before Phase 6.
- When a design decision changes, update `docs/Architecture.md` in the same
  change. When a Roadmap task is done, tick its box in `docs/Roadmap.md`.
