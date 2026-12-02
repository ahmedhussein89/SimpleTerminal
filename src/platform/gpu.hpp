#pragma once

#include <array>
#include <cstdint>
#include <expected>
#include <system_error>

#include "platform/window.hpp"

namespace st {

// Same header on every OS; implemented in linux/gl_egl.cpp (EGL, OpenGL 3.3 core) and
// win32/gl_wgl.cpp. Linux uses EGL, not GLX: GLX needs Xlib, and we only link xcb.

inline constexpr std::uintptr_t kGpuInvalidHandle = ~std::uintptr_t{0};

// Owns an OpenGL 3.3 core context and its window surface. Linux: handles[0] = EGLDisplay,
// handles[1] = EGLSurface, handles[2] = EGLContext. Debug builds (no NDEBUG) create a
// debug context and log every GL debug message.
struct GpuContext {
  std::array<std::uintptr_t, 4> handles{kGpuInvalidHandle, kGpuInvalidHandle, kGpuInvalidHandle, kGpuInvalidHandle};

  GpuContext() = default;
  ~GpuContext();
  GpuContext(const GpuContext&) = delete;
  GpuContext& operator=(const GpuContext&) = delete;
  GpuContext(GpuContext&&) = delete;
  GpuContext& operator=(GpuContext&&) = delete;
};

// Creates a context bound to `win` and makes it current on the calling thread. `win` must
// stay open until `gpu_close`. Closes `out` first if it is already open. No usable
// OpenGL 3.3 core context is std::errc::not_supported.
[[nodiscard]] std::expected<void, std::error_code> gpu_create(GpuContext& out, const Window& win);

// Makes the context current on the calling thread.
[[nodiscard]] std::expected<void, std::error_code> gpu_make_current(GpuContext& gpu);

// Detaches the context from the calling thread so another thread can gpu_make_current it.
[[nodiscard]] std::expected<void, std::error_code> gpu_release_current(GpuContext& gpu);

// Swap interval 1 when `enabled`, else 0 (the driver may ignore it).
[[nodiscard]] std::expected<void, std::error_code> gpu_set_vsync(GpuContext& gpu, bool enabled);

// Swaps the buffers of the window surface (full swap; no damage rectangles yet).
[[nodiscard]] std::expected<void, std::error_code> gpu_present(GpuContext& gpu);

// Address of the OpenGL function `name` (NUL-terminated), or nullptr. A context must be current.
[[nodiscard]] void* gpu_proc_address(const char* name) noexcept;

// Destroys the surface and context. Safe to call twice. The destructor calls it.
void gpu_close(GpuContext& gpu) noexcept;

}    // namespace st
