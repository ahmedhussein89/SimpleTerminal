#include <array>
#include <string_view>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/glcorearb.h>
#include <xcb/xcb.h>

#include "platform/gpu.hpp"
#include "platform/log.hpp"

namespace st {

namespace {

constexpr std::size_t kDisplayIndex = 0;
constexpr std::size_t kSurfaceIndex = 1;
constexpr std::size_t kContextIndex = 2;

// Window::handles on Linux (see window.hpp).
constexpr std::size_t kWinConnectionIndex = 0;
constexpr std::size_t kWinWindowIndex = 1;
constexpr std::size_t kWinScreenIndex = 2;

constexpr EGLint kGlMajor = 3;
constexpr EGLint kGlMinor = 3;
constexpr EGLint kColorBits = 8;

#ifdef NDEBUG
constexpr bool kDebugContext = false;
#else
constexpr bool kDebugContext = true;
#endif

// The handle words hold EGL pointers (EGLDisplay, EGLSurface, EGLContext).
// NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast, performance-no-int-to-ptr)
template <typename T>
[[nodiscard]] T handle_to(std::uintptr_t word) {
  return reinterpret_cast<T>(word);
}

template <typename T>
[[nodiscard]] std::uintptr_t to_handle(T ptr) {
  return reinterpret_cast<std::uintptr_t>(ptr);
}
// NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast, performance-no-int-to-ptr)

[[nodiscard]] std::unexpected<std::error_code> fail(std::string_view what, std::errc code) {
  ST_LOG_ERROR("EGL: {} failed (eglGetError 0x{:x})", what, static_cast<unsigned>(eglGetError()));
  return std::unexpected(std::make_error_code(code));
}

[[nodiscard]] EGLDisplay display_of(const GpuContext& gpu) {
  return handle_to<EGLDisplay>(gpu.handles.at(kDisplayIndex));
}

void APIENTRY on_gl_debug_message(
    GLenum /*source*/, GLenum type, GLuint msg_id, GLenum severity, GLsizei length, const GLchar* message, const void* /*user*/) {
  if(severity == GL_DEBUG_SEVERITY_NOTIFICATION) {
    return;
  }
  const std::string_view text = length < 0 ? std::string_view(message) :
                                             std::string_view(message, static_cast<std::size_t>(length));
  if(type == GL_DEBUG_TYPE_ERROR) {
    ST_LOG_ERROR("GL error {}: {}", msg_id, text);
  } else {
    ST_LOG_WARN("GL message {}: {}", msg_id, text);
  }
}

// Turns on synchronous GL debug output routed to the logger. Needs a current debug context;
// silently does nothing if the driver lacks glDebugMessageCallback.
[[maybe_unused]] void install_gl_debug_output() {
  // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast)
  const auto enable = reinterpret_cast<PFNGLENABLEPROC>(gpu_proc_address("glEnable"));
  const auto callback = reinterpret_cast<PFNGLDEBUGMESSAGECALLBACKPROC>(gpu_proc_address("glDebugMessageCallback"));
  // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
  if(enable == nullptr || callback == nullptr) {
    ST_LOG_WARN("GL debug output is not available");
    return;
  }
  enable(GL_DEBUG_OUTPUT);
  enable(GL_DEBUG_OUTPUT_SYNCHRONOUS);
  callback(on_gl_debug_message, nullptr);
}

}    // namespace

GpuContext::~GpuContext() {
  gpu_close(*this);
}

std::expected<void, std::error_code> gpu_create(GpuContext& out, const Window& win) {
  gpu_close(out);
  if(win.handles.at(kWinConnectionIndex) == kWindowInvalidHandle) {
    return std::unexpected(std::make_error_code(std::errc::invalid_argument));
  }
  // Layout of Window::handles on Linux: see window.hpp.
  auto* conn = handle_to<xcb_connection_t*>(win.handles.at(kWinConnectionIndex));
  auto window_id = static_cast<xcb_window_t>(win.handles.at(kWinWindowIndex));
  const auto screen = static_cast<EGLAttrib>(win.handles.at(kWinScreenIndex));

  const std::array<EGLAttrib, 3> display_attribs{EGL_PLATFORM_XCB_SCREEN_EXT, screen, EGL_NONE};
  EGLDisplay display = eglGetPlatformDisplay(EGL_PLATFORM_XCB_EXT, conn, display_attribs.data());
  if(display == EGL_NO_DISPLAY) {
    return fail("eglGetPlatformDisplay", std::errc::not_supported);
  }
  out.handles.at(kDisplayIndex) = to_handle(display);

  EGLint major = 0;
  EGLint minor = 0;
  if(eglInitialize(display, &major, &minor) == EGL_FALSE) {
    out.handles.at(kDisplayIndex) = kGpuInvalidHandle;
    return fail("eglInitialize", std::errc::not_supported);
  }
  if(eglBindAPI(EGL_OPENGL_API) == EGL_FALSE) {
    const auto err = fail(
        "eglBindAPI(OpenGL)", std::errc::not_supported);    // log before gpu_close: its EGL calls reset eglGetError
    gpu_close(out);
    return err;
  }

  const std::array<EGLint, 11> config_attribs{EGL_SURFACE_TYPE,
                                              EGL_WINDOW_BIT,
                                              EGL_RENDERABLE_TYPE,
                                              EGL_OPENGL_BIT,
                                              EGL_RED_SIZE,
                                              kColorBits,
                                              EGL_GREEN_SIZE,
                                              kColorBits,
                                              EGL_BLUE_SIZE,
                                              kColorBits,
                                              EGL_NONE};
  EGLConfig config = nullptr;
  EGLint config_count = 0;
  if(eglChooseConfig(display, config_attribs.data(), &config, 1, &config_count) == EGL_FALSE || config_count < 1) {
    const auto err = fail("eglChooseConfig", std::errc::not_supported);    // log before gpu_close: its EGL calls reset eglGetError
    gpu_close(out);
    return err;
  }

  EGLSurface surface = eglCreatePlatformWindowSurface(display, config, &window_id, nullptr);
  if(surface == EGL_NO_SURFACE) {
    const auto err = fail(
        "eglCreatePlatformWindowSurface", std::errc::io_error);    // log before gpu_close: its EGL calls reset eglGetError
    gpu_close(out);
    return err;
  }
  out.handles.at(kSurfaceIndex) = to_handle(surface);

  const std::array<EGLint, 9> context_attribs{EGL_CONTEXT_MAJOR_VERSION,
                                              kGlMajor,
                                              EGL_CONTEXT_MINOR_VERSION,
                                              kGlMinor,
                                              EGL_CONTEXT_OPENGL_PROFILE_MASK,
                                              EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT,
                                              EGL_CONTEXT_OPENGL_DEBUG,
                                              kDebugContext ? EGL_TRUE : EGL_FALSE,
                                              EGL_NONE};
  EGLContext context = eglCreateContext(display, config, EGL_NO_CONTEXT, context_attribs.data());
  if(context == EGL_NO_CONTEXT) {
    const auto err = fail("eglCreateContext (OpenGL 3.3 core)",
                          std::errc::not_supported);    // log before gpu_close: its EGL calls reset eglGetError
    gpu_close(out);
    return err;
  }
  out.handles.at(kContextIndex) = to_handle(context);

  if(auto current = gpu_make_current(out); !current) {
    gpu_close(out);
    return current;
  }
  if constexpr(kDebugContext) {
    install_gl_debug_output();
  }
  ST_LOG_INFO("EGL {}.{}, OpenGL 3.3 core context{}", major, minor, kDebugContext ? " (debug)" : "");
  return {};
}

std::expected<void, std::error_code> gpu_make_current(GpuContext& gpu) {
  if(gpu.handles.at(kContextIndex) == kGpuInvalidHandle) {
    return std::unexpected(std::make_error_code(std::errc::invalid_argument));
  }
  auto* surface = handle_to<EGLSurface>(gpu.handles.at(kSurfaceIndex));
  if(eglMakeCurrent(display_of(gpu), surface, surface, handle_to<EGLContext>(gpu.handles.at(kContextIndex))) == EGL_FALSE) {
    return fail("eglMakeCurrent", std::errc::io_error);
  }
  return {};
}

std::expected<void, std::error_code> gpu_release_current(GpuContext& gpu) {
  if(gpu.handles.at(kContextIndex) == kGpuInvalidHandle) {
    return std::unexpected(std::make_error_code(std::errc::invalid_argument));
  }
  if(eglMakeCurrent(display_of(gpu), EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT) == EGL_FALSE) {
    return fail("eglMakeCurrent(release)", std::errc::io_error);
  }
  return {};
}

std::expected<void, std::error_code> gpu_set_vsync(GpuContext& gpu, bool enabled) {
  if(gpu.handles.at(kContextIndex) == kGpuInvalidHandle) {
    return std::unexpected(std::make_error_code(std::errc::invalid_argument));
  }
  if(eglSwapInterval(display_of(gpu), enabled ? 1 : 0) == EGL_FALSE) {
    return fail("eglSwapInterval", std::errc::io_error);
  }
  return {};
}

std::expected<void, std::error_code> gpu_present(GpuContext& gpu) {
  if(gpu.handles.at(kContextIndex) == kGpuInvalidHandle) {
    return std::unexpected(std::make_error_code(std::errc::invalid_argument));
  }
  if(eglSwapBuffers(display_of(gpu), handle_to<EGLSurface>(gpu.handles.at(kSurfaceIndex))) == EGL_FALSE) {
    return fail("eglSwapBuffers", std::errc::io_error);
  }
  return {};
}

void* gpu_proc_address(const char* name) noexcept {
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
  return reinterpret_cast<void*>(eglGetProcAddress(name));
}

void gpu_close(GpuContext& gpu) noexcept {
  EGLDisplay display = display_of(gpu);
  if(gpu.handles.at(kDisplayIndex) != kGpuInvalidHandle) {
    eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if(gpu.handles.at(kContextIndex) != kGpuInvalidHandle) {
      eglDestroyContext(display, handle_to<EGLContext>(gpu.handles.at(kContextIndex)));
    }
    if(gpu.handles.at(kSurfaceIndex) != kGpuInvalidHandle) {
      eglDestroySurface(display, handle_to<EGLSurface>(gpu.handles.at(kSurfaceIndex)));
    }
    eglTerminate(display);
  }
  gpu.handles.fill(kGpuInvalidHandle);
}

}    // namespace st
