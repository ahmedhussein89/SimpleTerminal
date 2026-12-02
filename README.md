# simpleTerminal

A GPU-accelerated terminal emulator in C++23, in the same family as Alacritty,
Kitty and Ghostty. Goals, in order: simplest design, top performance, Linux and
Windows, thin native platform layer (no SDL, GLFW or Qt).

Status: early development. The Linux app runs; the Windows port is not done
yet. See [docs/Roadmap.md](docs/Roadmap.md) for phases and
[docs/Architecture.md](docs/Architecture.md) for the design.

## Build (Linux)

### Requirements

Toolchain:

| Tool | Notes |
|------|-------|
| Clang with C++23 support | CI uses LLVM 22. The presets default to `clang++`. |
| CMake >= 3.25 | |
| Ninja | The presets use the Ninja generator. |
| pkg-config | CMake uses it to find the libraries below. |
| git + network access | CMake fetches {fmt} and Catch2 at configure time. |

Libraries (development packages):

| Library | Used for | Debian/Ubuntu package |
|---------|----------|-----------------------|
| xcb | X11 window and events | `libxcb1-dev` |
| xcb-xkb | XKB extension for xcb | `libxcb-xkb-dev` |
| xkbcommon | keymaps | `libxkbcommon-dev` |
| xkbcommon-x11 | keymaps from the X server | `libxkbcommon-x11-dev` |
| EGL | OpenGL context | `libegl-dev` |
| OpenGL | OpenGL 3.3 core rendering | `libgl-dev` |
| FreeType | glyph rasterizing | `libfreetype-dev` |
| fontconfig | finding font files | `libfontconfig-dev` |

Install on Debian/Ubuntu (24.04 or newer):

```sh
sudo apt install clang cmake ninja-build pkg-config git \
    libxcb1-dev libxcb-xkb-dev libxkbcommon-dev libxkbcommon-x11-dev \
    libegl-dev libgl-dev libfreetype-dev libfontconfig-dev
```

Other distros: install the equivalent packages (Fedora: `libxcb-devel
xcb-util-devel libxkbcommon-devel libxkbcommon-x11-devel mesa-libEGL-devel
mesa-libGL-devel freetype-devel fontconfig-devel`; Arch: `libxcb libxkbcommon
libxkbcommon-x11 mesa freetype2 fontconfig`).

Fetched by CMake (pinned tags, nothing to install): {fmt} 12.2.1, Catch2
v3.16.1 (tests and benchmarks only).

Optional: `clang-format` (format check), `clang-tidy` (the `linux-clang-tidy`
preset).

At run time you need an X11 server (or XWayland), a GPU driver with OpenGL 3.3
core, and at least one font fontconfig can find.

### Build, test, run

```sh
cmake --preset linux-clang-debug
cmake --build --preset linux-clang-debug
ctest --preset linux-clang-debug

build/linux-clang-debug/src/app/simpleTerminal
```

If your default `clang++` is a versioned binary, pass it explicitly:
`cmake --preset linux-clang-debug -DCMAKE_CXX_COMPILER=clang++-22`.

### Presets

| Preset | Purpose |
|--------|---------|
| `linux-clang-debug` | Debug build |
| `linux-clang-release` | Optimized build |
| `linux-clang-asan` | Tests under ASan + UBSan |
| `linux-clang-tidy` | Debug build with clang-tidy (findings fail the build) |
| `linux-clang-fuzz` | libFuzzer build of the VT parser (`scripts/run-fuzz.sh [seconds]`) |

Each preset has a matching build and test preset of the same name. Output goes
to `build/<preset>/`.

### Other tools

```sh
build/linux-clang-debug/bench/st_bench              # micro-benchmarks
build/linux-clang-debug/src/app/st_headless -- cmd  # run cmd in a pty, print the grid as text
scripts/check-format.sh                             # clang-format check
scripts/check-banned.sh                             # banned identifiers in src/
```

## Windows

Builds with clang-cl (`windows-clang-cl-debug`, `windows-clang-cl-release`).
Only the `core/` library and tests work so far; the app is a stub until
Phase 4 of the roadmap.

## Project rules

See [CLAUDE.md](CLAUDE.md) for the code rules (no heap, no OOP, layering).
