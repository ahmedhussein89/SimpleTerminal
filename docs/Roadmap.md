# simpleTerminal Roadmap

This file lists the work in phases, in order. Each phase has a goal, a task
list, clear exit criteria, and its main risks. For the design itself, see
[Architecture.md](Architecture.md).

Rules for this roadmap:

- No time estimates.
- No made-up performance targets. Targets are set in Phase 3, from our own
  baseline measurements against existing terminals on the same machine.
- A phase is done only when every "Done when" item is true and checked in CI
  or in the results file.

---

## Phase 0: Repo & tooling

**Goal:** A clean, strict build and test setup on Linux and Windows.

- [x] CMake project with C++23 and no modules.
- [x] CMake presets: `linux-clang-debug`, `linux-clang-release`,
      `windows-clang-cl-debug`, `windows-clang-cl-release`.
- [x] Warnings as errors on both compilers (`-Wall -Wextra -Werror`, `/W4 /WX`).
- [x] Linux sanitizer preset with ASan and UBSan.
- [x] Add Catch2 for `tests/` and `bench/` only (never linked into the app);
      wire the tests into CTest.
- [x] {fmt} and Catch2 are fetched by CMake (`cmake/Dependencies.cmake`, pinned
      tags), not vendored.
- [x] `src/core/`, `src/platform/{linux,win32}/`, `src/renderer/`,
      `src/app/`, `tests/` and `bench/` folders, each with a target.
- [x] `.clang-format` file and a CI check that fails on bad formatting.
- [x] CI check (grep or clang-tidy) that fails on banned identifiers in
      `src/`: `new `, `malloc`, `std::vector`, `std::string` (not
      `std::string_view`), `std::thread`, `std::jthread`, `virtual`, `class `
      (not `enum class`), `fmt::format(`.
- [x] CI for Linux (clang) and Windows (clang-cl): build, test, format check,
      banned-identifier check. (The format check runs on the Linux job only.)

**Done when:**

- A fresh clone builds with one preset command on Linux and on Windows.
- CI runs on every push and is green on both OSes.
- A deliberate warning, a failing test, a formatting error, or a banned
  identifier in `src/` each makes CI fail.
- The sanitizer preset builds and runs the tests on Linux.

**Main risks:**

- clang-cl and clang differ in flags and warnings. Keep per-compiler flags in
  one place.
- Windows CI runners can be slow. Keep the CI job small.

---

## Phase 1: Headless core on Linux

**Goal:** Run a real shell and get a correct cell grid, with no window.

- [x] `src/core/` VT parser: Paul Williams DEC/ANSI state machine.
- [x] ASCII fast path in the parser for plain printable bytes.
- [x] Arena: `memory_reserve` on Linux (`mmap`, once at startup) and a bump
      allocator in `src/core/`. Grid and scrollback storage come from it.
- [x] Cell grid with 8–16 byte cells.
- [x] Scrollback ring buffer.
- [x] Dirty-row tracking in the grid.
- [x] Basic handlers: print, CR/LF, cursor moves, erase, scroll regions, SGR.
- [x] Linux `Pty`: `posix_openpt`/`forkpty`, `ioctl(TIOCSWINSZ)`, `epoll`.
- [x] Errors returned as `std::expected`.
- [x] Tiny logger in `src/platform/`: `fmt::format_to_n` into a stack buffer,
      then `write(2)`. Compile-time log level; disabled levels compile to
      nothing. No logging in the parser hot path.
- [x] Headless tool: runs a shell or command, feeds output to the parser,
      dumps the grid as text. (`st_headless`, Linux only.)
- [x] Recorded byte streams (for example `ls --color`, `vim`, `htop`) with
      expected grid dumps as golden tests. (`tests/golden/`, `scripts/record-golden.sh`;
      ls, vim, less, nano, htop and synthetic streams are done; htop is recorded with a
      fixed `htoprc` with no meters, because a normal htop screen is not reproducible.)
- [x] Run `vttest` through the headless tool and compare screens. (Menu tests 1, 2, 3, 4, 6, 8
      run through a pty driver and compared with tmux. Known gaps, all unimplemented
      features and not parser bugs: DECCOLM (`CSI ? 3 h/l`, the 132-column screens), charset
      designation and SO/SI (test 3, and the line-drawing rows in test 2 screen 14; done in the
      Phase 2 charset task), DECDWL/DECDHL
      (test 4), secondary and tertiary DA and DECREQTPARM (test 6). Keyboard and VT52 not run.
      vttest was run by hand through a pty driver; it is not reproducible and not checked in
      CI yet.)
- [ ] Add a reproducible vttest check (script or results file).
- [x] Parser fuzz target (libFuzzer) with ASan/UBSan. (`fuzz/`, `scripts/run-fuzz.sh`; the CI `fuzz` job passes.)

**Done when:**

- `src/core/` has no OS calls and builds without any platform code.
- The headless tool runs `bash -c "ls --color"` and prints the right grid.
- All recorded byte-stream golden tests pass.
- vttest screens 1–2 (cursor movement and screen features) match the
  expected output. (Done by hand only; see the reproducible vttest task.)
- The fuzzer runs in CI for a fixed time with no crashes or sanitizer reports.

**Main risks:**

- VT edge cases are many. Keep the parser table-driven and test from
  recordings, not guesses.
- Cell size choice affects memory and speed later. Measure before freezing it.

---

## Phase 2: First pixels

**Goal:** Show the grid in a real window on Linux and type into the shell.

- [x] Charset designation and SO/SI: `ESC ( ) * +` designate G0-G3 (at least
      ASCII `B` and DEC special graphics `0` line-drawing), SO/SI (0x0E/0x0F)
      shift, applied in the `src/core/` terminal and parser. Line-drawing
      glyphs (`q x l k m j` etc.) map to Unicode box drawing. Add Catch2 tests
      and a golden stream. Done when vttest menu 3 charset screens match
      tmux/xterm intent (including the save/restore-cursor screen) and the
      tests pass. (vttest 2.7 through a pty driver, replayed with `st_headless`: menu 3 item 8
      (VT100 character sets: ASCII, British, DEC graphics rows for SI/G0 and SO/G1) and item 9
      (SI/SO) are correct; the test 2 "SAVE/RESTORE CURSOR" screen is correct (DECRC restores
      G0). The golden stream `charsets` was cross-checked with tmux for layout and cursor (tmux
      prints the raw `lqk` for graphics cells). Single and locking shifts, ESC N/O/n/o, are
      intentionally not implemented.)
- [x] xcb X11 window: create, map, expose, close, resize events.
- [x] `GpuContext`: OpenGL 3.3 core via GLX or EGL. (EGL on xcb; GLX would need Xlib.
      Checked with `st_window_smoke` under WSLg only.)
- [x] `FontRasterizer`: FreeType + fontconfig, one monospace font.
- [x] `src/renderer/` glyph atlas (ASCII only for now). (Checked by eye with `st_window_smoke`
      under WSLg; the instance building has Catch2 tests.)
- [x] Instanced quads: one instance per cell, one draw call per frame. (The smoke app counts
      its draw calls, 1 per frame, and the debug context stays silent; a RenderDoc check is
      still open for the phase's "Done when".)
- [x] Keyboard input: map xcb key events to bytes and write to the PTY. (xkbcommon + the X11
      helper give keysym and UTF-8; `core/key_encode` turns them into bytes and has Catch2 tests.
      Checked with synthetic key events under Xvfb and WSLg, not typed by hand.)
- [x] Window resize sends new size to the PTY (`TIOCSWINSZ`). (`terminal_resize` in `core/`
      drops the screen content until Phase 5 reflow. Checked with `stty size` after resizing the
      window under Xvfb, by a synthetic resize.)
- [x] Simple `src/app/` main loop (single thread is fine here). (`simpleTerminal [-e cmd args...]`;
      `poll()` on the X connection and the pty.)

**Done when:**

- The terminal opens a shell, shows the prompt, and runs `ls`, `top`, and `vim`.
- Typed keys, Enter, Backspace, arrows, and Ctrl+C work.
- Resizing the window resizes the shell (checked with `stty size`).
- Each frame is one draw call (checked with a GL debug tool such as RenderDoc).
- No GL errors with the debug context on.

Not yet checked in CI or the results file: the RenderDoc one-draw-call check is
still open, EGL was only run under WSLg, and `ls`/`top`/`vim`/Ctrl+C were never
run by hand. Non-ASCII code points render as `?` in the app (`glyph_slot` in
`src/renderer/cell_instances.cpp`), so charset support is core-only until a
glyph atlas task lands (Phase 5).

**Main risks:**

- GLX vs EGL choice on different drivers. Support one first, keep the other
  behind the same `GpuContext` interface. EGL on xcb is unverified on
  bare-metal NVIDIA.
- Keyboard mapping on X11 is messy. Start with xkbcommon for keysyms.

---

## Phase 3: Performance core

**Goal:** Make it fast by design, and measure it against other terminals.

- [x] Native thread wrapper. Goal: no `std::thread`. Files:
      `src/platform/thread.hpp`, `src/platform/linux/thread_linux.cpp`
      (`pthread_create`), `src/platform/win32/thread_win32.cpp` (full `CreateThread`
      implementation, not yet compiled; the Windows CI job checks it). Done when: a unit test starts and joins a thread.
- [x] Wake and shutdown handles. Goal: threads can be woken and stopped. Files:
      pty wake/shutdown fd, `window_wake` (Architecture.md:338, 607). Done
      when: a blocked IO or render thread exits promptly on request. Linux done
      (`pty_wake`, `window_wake`, eventfds; tests in `pty_test.cpp`, `window_test.cpp`).
      Phase 4 must provide the same two functions on Windows (`window_wake` e.g. via
      `PostMessage`/event object; `pty_wake` e.g. `CancelIoEx` on the ConPTY read).
- [x] `gpu_release_current`. Goal: the render thread can own the GL context.
      Files: `src/platform/gpu.hpp`, `src/platform/linux/gl_egl.cpp`. Done
      when: the main thread releases the context and the render thread makes
      it current.
- [x] Split `renderer_draw` into snapshot-under-lock and upload-without-lock;
      decide who clears dirty flags (see the TODO in `gl_renderer.hpp:80`).
      Files: `src/renderer/`. Done when: the lock is held only for the copy and
      no torn rows are possible. Done: `renderer_snapshot(renderer, grid, styles,
      cursor)` copies dirty rows and clears the dirty flags (caller holds the lock);
      `renderer_draw(renderer)` uses only the snapshot. The app calls them back
      to back on the main thread, `renderer_snapshot` under the grid lock.
- [x] Decide who writes terminal replies (`App.outbound` shared buffer) and who
      calls `terminal_resize` (it rewinds the arena) under threading. Files:
      `src/app/`, `docs/Architecture.md`. Done when: the decision is written
      down and implemented. Done: the decision is documented (Architecture.md 4.1) and the
      buffer split is implemented (`App.keys`, `App.replies`, `flush_own`); the grid lock
      and pty write mutex are implemented by the IO-thread task.
- [x] IO thread: reads the PTY and parses as fast as data arrives. Remove the
      temporary `poll()` from `src/app/main.cpp`. Also adds the grid lock and the
      pty write mutex (Architecture.md 4.1), takes the grid lock around the
      `modes.app_cursor_keys` read in `handle_key`, and holds it for feed plus reply copy.
- [ ] Render thread: draws on vsync, only from dirty rows.
- [ ] Frame coalescing: many updates between two vsyncs make one frame.
- [ ] Damage tracking in the renderer: dirty-row upload is done
      (`renderer_draw`, `glBufferSubData`); only `gpu_present` damage
      rectangles remain.
- [ ] Safe handoff between IO and render threads (no torn rows).
- [x] `linux-clang-tsan` preset and a CI job. Files: `CMakePresets.json`,
      CI workflow. Done when: the tests run under TSan in CI.
- [ ] Scrollback-length and arena-size CLI flags so the 100k-line memory
      benchmark can run. Files: `src/app/`. Done when: the flags work. (The
      Phase 5 config file comes later.)
- [ ] Create `bench/results.md` and record the existing Catch2 parser
      benchmarks. Done when: numbers, versions, and hardware are in the file.
- [ ] Benchmark setup:
  - [ ] [vtebench](https://github.com/jwilm/vtebench). Its README says it is
        not a full comparison of terminals. Treat it as one signal only.
  - [ ] `cat` of a 1 GB file (wall time and frame drops).
  - [ ] Input latency with typometer.
  - [ ] Memory per 100k scrollback lines.
  - [ ] Startup time (launch to first frame).
- [ ] Run the same benchmarks on Alacritty, foot, Kitty, and Ghostty on the
      same machine.
- [ ] Record all numbers, versions, and hardware in `bench/results.md`.
- [ ] Set performance targets from these baseline numbers.

The benchmark tasks below need bare-metal Linux.

**Measurement rule:** measure on bare-metal Linux only. The developer uses
WSL2, and WSLg is RDP-based, so latency numbers there are meaningless.

**Done when:**

- The results file has baseline numbers for simpleTerminal and the four
  other terminals, with hardware and versions.
- Targets for each benchmark are written down, based on those numbers.
- No frame drops at 60 Hz and 144 Hz while `cat`-ing a 1 GB file.
- The UI stays responsive (keys echo) during the 1 GB `cat`.
- ThreadSanitizer run on the threaded build is clean.

**Main risks:**

- Thread handoff bugs (races, torn frames). Use TSan and keep the shared
  state small.
- Benchmarks can mislead. Run each several times and report the spread.

---

## Phase 4: Windows port

**Goal:** The same terminal running natively on Windows.

- [ ] Win32 `Pty` with ConPTY:
      [CreatePseudoConsole](https://learn.microsoft.com/en-us/windows/console/createpseudoconsole),
      `ResizePseudoConsole`, `ClosePseudoConsole`.
- [ ] Dedicated IO thread for ConPTY pipes, started with the thread wrapper
      (`CreateThread`).
- [ ] Windows arena reservation with `VirtualAlloc`, and the logger with
      `WriteFile`.
- [ ] Bundle `conpty.dll` and `OpenConsole.exe` with the app.
- [ ] Win32 window, input, and clipboard (copy and paste).
- [ ] `GpuContext` with WGL (OpenGL 3.3 core).
- [ ] `FontRasterizer` with DirectWrite.
- [ ] Renderer builds on Windows: bundle a GL header or add a `gl_loader`.
- [ ] Split headless replay from the Linux-only pty code so the golden tests
      build on Windows.
- [ ] Win32 event waiting (`window_event_fd` / `pty_event_fd` are Linux-only).
- [ ] Run the Phase 1 golden tests and the Phase 3 benchmarks on Windows.
- [ ] Build and test natively on Windows, not cross-compiled.

**Expectation:** Windows will be slower than Linux. ConPTY parses the VT
stream and re-emits it. There is no supported bypass. A passthrough mode was
discussed ([terminal#1985](https://github.com/microsoft/terminal/issues/1985))
but never shipped publicly.

**Done when:**

- `cmd.exe`, PowerShell, and WSL shells start and work.
- Resize works and the shell sees the new size.
- Phase 1 golden tests pass on Windows CI.
- Windows benchmark numbers are in the results file next to Linux ones.

**Main risks:**

- ConPTY changes or reorders output. Golden tests may need Windows-specific
  expectations.
- GL driver quality on some Windows GPUs (see Risks).

---

## Phase 5: Daily-driver features

**Goal:** Good enough to use every day.

- [ ] Scrollback UI: mouse wheel and keyboard scrolling.
- [ ] Mouse selection (char, word, line).
- [ ] Clipboard copy and paste (X11 only; Win32 is in Phase 4).
- [ ] Resize with reflow of wrapped lines.
- [ ] Dynamic glyph atlas and non-ASCII glyphs (Latin-1, box drawing, DEC
      graphics). Comes before wide characters.
- [ ] Wide characters: wcwidth / East Asian Width.
- [ ] 256-color and truecolor. (Implemented in core and renderer; truecolor
      gradient check not yet run.)
- [ ] Bracketed paste.
- [x] Alternate screen (modes 47/1047/1049; golden tests exist).
- [ ] Mouse reporting (DECSET 1000/1002/1006) and focus events.
- [ ] Cursor styles (block, bar, underline, blink).
- [ ] Basic config file (font, size, colors, scrollback length).

**Done when:**

- `vim`, `tmux`, `htop`, and `less` work with no visible glitches.
- Pasting multi-line text into a shell with bracketed paste does not run it.
- CJK text and emoji take two cells and line up.
- A truecolor test script shows smooth gradients.
- Reflow keeps wrapped lines intact after shrinking and growing the window.
- Benchmarks still meet the Phase 3 targets.

**Main risks:**

- Reflow and wide chars are bug magnets. Add golden tests for each fix.
- Features can slow the hot path. Re-run benchmarks on each change.

---

## Phase 6: Polish & extras

**Goal:** Wider platform support and nicer text, without losing speed.

- [ ] Wayland backend with xdg-shell.
- [ ] HarfBuzz for ligatures and complex shaping.
- [ ] Font fallback for missing glyphs.
- [ ] Hi-DPI and per-monitor scaling.
- [ ] SIMD fast path in the parser. Ghostty reports about 7.3x faster ASCII
      parsing with SIMD
      ([devlog 006](https://mitchellh.com/writing/ghostty-devlog-006)). This is
      a vendor claim from the author's own M3 Max test. Measure our own gain.
- [ ] Optional D3D11 backend, only if Windows GL measurements justify it.

**Done when:**

- The terminal runs on a Wayland session without XWayland.
- A ligature font (for example Fira Code) shows ligatures when enabled.
- Missing glyphs fall back to another font instead of showing boxes.
- Text is sharp at 100% and 200% scaling.
- SIMD parser gain is measured and recorded in the results file.
- A written decision on D3D11, based on Windows GL numbers.

**Main risks:**

- HarfBuzz shaping can hurt throughput. Keep a no-shaping fast path.
- Wayland differences between compositors.

---

## Non-goals for v1

- Tabs and splits.
- Multiplexing (use tmux).
- Image protocols (kitty graphics, sixel).
- Scripting.
- Ligatures before Phase 6.

---

## Risks

- **ConPTY limits on Windows.** ConPTY parses and re-emits VT. There is no
  supported bypass, so Windows will trail Linux. We bundle `conpty.dll` and
  `OpenConsole.exe` to get a known, recent version.
- **GL driver quality on Windows, mostly Intel.** OpenGL drivers there can be
  weak. Mitigation: an optional D3D11 backend later, only if measurements
  show the need.
- **No independent, current benchmark across terminals.** All comparisons
  must be run by us, on the same hardware, with versions recorded.
- **Scope creep vs the "simplest" goal.** Every new feature must fit a phase
  above or wait. If a feature makes the core much more complex, drop it from v1.
