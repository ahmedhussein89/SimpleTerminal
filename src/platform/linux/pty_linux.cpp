#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include <fcntl.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>

#include "platform/pty.hpp"

namespace st {

namespace {

constexpr std::size_t kMasterIndex = 0;
constexpr std::size_t kEpollIndex = 1;
constexpr std::size_t kWakeIndex = 2;

constexpr std::size_t kMaxArgv = 32;
constexpr std::size_t kMaxEnv = 512;
constexpr std::size_t kTextBytes = 4096;
constexpr std::size_t kPtsNameBytes = 128;
constexpr std::string_view kTermEntry = "TERM=xterm-256color";
constexpr int kExecFailedCode = 127;
constexpr int kSignalCodeBase = 128;
constexpr long kPollSleepNs = 1'000'000;

[[nodiscard]] std::unexpected<std::error_code> errno_error() {
  return std::unexpected(std::error_code(errno, std::generic_category()));
}

[[nodiscard]] int fd_at(const Pty& pty, std::size_t index) {
  return static_cast<int>(pty.handles.at(index));
}

void set_fd(Pty& pty, std::size_t index, int desc) {
  pty.handles.at(index) = static_cast<std::uintptr_t>(desc);
}

void close_fd(Pty& pty, std::size_t index) {
  const int desc = fd_at(pty, index);
  if(desc >= 0) {
    ::close(desc);
  }
  pty.handles.at(index) = kPtyInvalidHandle;
}

// The process environment as a span over the NULL-terminated `environ` array.
[[nodiscard]] std::span<char* const> environment() {
  std::size_t count = 0;
  while(environ != nullptr && environ[count] != nullptr) {    // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
    ++count;
  }
  return {environ, count};
}

// Everything the child needs, built before fork() so the child never allocates.
struct SpawnArgs {
  std::array<char*, kMaxArgv + 1> argv{};
  std::array<char*, kMaxEnv + 1> envp{};
  std::array<char, kTextBytes> text{};
  std::size_t text_used = 0;
};

// Copies `str` plus a NUL into args.text; returns the copy, or nullptr if it does not fit.
[[nodiscard]] char* copy_text(SpawnArgs& args, std::string_view str) {
  if(str.size() + 1 > args.text.size() - args.text_used) {
    return nullptr;
  }
  const std::span<char> dst = std::span(args.text).subspan(args.text_used, str.size() + 1);
  std::ranges::copy(str, dst.begin());
  dst.back() = '\0';
  args.text_used += dst.size();
  return dst.data();
}

[[nodiscard]] bool build_spawn_args(SpawnArgs& out, const PtyConfig& cfg) {
  std::string_view program = cfg.shell;
  if(program.empty()) {
    const char* env_shell = std::getenv("SHELL");
    program = env_shell != nullptr ? std::string_view(env_shell) : std::string_view();
  }
  if(program.empty()) {
    program = "/bin/sh";
  }
  if(cfg.args.size() + 1 > kMaxArgv) {
    return false;
  }
  std::size_t argc = 0;
  out.argv.at(argc) = copy_text(out, program);
  if(out.argv.at(argc) == nullptr) {
    return false;
  }
  ++argc;
  for(const std::string_view arg : cfg.args) {
    out.argv.at(argc) = copy_text(out, arg);
    if(out.argv.at(argc) == nullptr) {
      return false;
    }
    ++argc;
  }
  out.argv.at(argc) = nullptr;

  std::size_t envc = 0;
  for(char* const entry : environment()) {
    if(std::string_view(entry).starts_with("TERM=")) {
      continue;
    }
    if(envc + 2 > out.envp.size()) {
      return false;
    }
    out.envp.at(envc) = entry;
    ++envc;
  }
  out.envp.at(envc) = copy_text(out, kTermEntry);
  if(out.envp.at(envc) == nullptr) {
    return false;
  }
  ++envc;
  out.envp.at(envc) = nullptr;
  return true;
}

// Runs in the forked child: only async-signal-safe calls, no allocation.
[[noreturn]] void run_child(int slave_fd, SpawnArgs& args) {
  sigset_t no_signals;
  sigemptyset(&no_signals);
  sigprocmask(SIG_SETMASK, &no_signals, nullptr);

  setsid();
  ioctl(slave_fd, TIOCSCTTY, 0);    // NOLINT(cppcoreguidelines-pro-type-vararg)
  dup2(slave_fd, STDIN_FILENO);
  dup2(slave_fd, STDOUT_FILENO);
  dup2(slave_fd, STDERR_FILENO);
  if(slave_fd > STDERR_FILENO) {
    close(slave_fd);
  }

  execvpe(args.argv.at(0), args.argv.data(), args.envp.data());
  _exit(kExecFailedCode);
}

[[nodiscard]] int exit_code_from_status(int status) {
  if(WIFEXITED(status)) {
    return WEXITSTATUS(status);
  }
  if(WIFSIGNALED(status)) {
    return kSignalCodeBase + WTERMSIG(status);
  }
  return kExecFailedCode;
}

}    // namespace

Pty::~Pty() {
  pty_close(*this);
}

std::expected<void, std::error_code> pty_spawn(Pty& out, const PtyConfig& cfg) {
  pty_close(out);

  SpawnArgs args;
  if(!build_spawn_args(args, cfg)) {
    return std::unexpected(std::make_error_code(std::errc::argument_list_too_long));
  }

  const int master = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC | O_NONBLOCK);
  if(master < 0) {
    return errno_error();
  }
  set_fd(out, kMasterIndex, master);

  std::array<char, kPtsNameBytes> slave_name{};
  if(grantpt(master) < 0 || unlockpt(master) < 0 || ptsname_r(master, slave_name.data(), slave_name.size()) != 0) {
    const auto err = errno_error();
    pty_close(out);
    return err;
  }
  if(auto resized = pty_resize(out, cfg.cols, cfg.rows); !resized) {
    pty_close(out);
    return resized;
  }

  const int epoll_fd = epoll_create1(EPOLL_CLOEXEC);
  if(epoll_fd < 0) {
    const auto err = errno_error();
    pty_close(out);
    return err;
  }
  set_fd(out, kEpollIndex, epoll_fd);
  epoll_event event{};
  event.events = EPOLLIN;
  event.data.u32 = kMasterIndex;
  if(epoll_ctl(epoll_fd, EPOLL_CTL_ADD, master, &event) < 0) {
    const auto err = errno_error();
    pty_close(out);
    return err;
  }
  const int wake = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  if(wake < 0) {
    const auto err = errno_error();
    pty_close(out);
    return err;
  }
  set_fd(out, kWakeIndex, wake);
  event.data.u32 = kWakeIndex;
  if(epoll_ctl(epoll_fd, EPOLL_CTL_ADD, wake, &event) < 0) {
    const auto err = errno_error();
    pty_close(out);
    return err;
  }

  // Not close-on-exec: the child dup2()s it onto 0/1/2 and the parent closes it below.
  const int slave = open(slave_name.data(), O_RDWR | O_NOCTTY);    // NOLINT(cppcoreguidelines-pro-type-vararg)
  if(slave < 0) {
    const auto err = errno_error();
    pty_close(out);
    return err;
  }

  const pid_t pid = fork();
  if(pid < 0) {
    const auto err = errno_error();
    close(slave);
    pty_close(out);
    return err;
  }
  if(pid == 0) {
    run_child(slave, args);
  }
  close(slave);
  out.child_pid = pid;
  return {};
}

std::expected<std::size_t, std::error_code> pty_read(Pty& pty, std::span<std::byte> buf) {
  if(buf.empty()) {
    return std::unexpected(std::make_error_code(std::errc::invalid_argument));
  }
  for(;;) {
    const ssize_t count = read(fd_at(pty, kMasterIndex), buf.data(), buf.size());
    if(count >= 0) {
      return static_cast<std::size_t>(count);
    }
    if(errno == EINTR) {
      continue;
    }
    if(errno == EIO) {    // Linux reports "all slaves closed" as EIO: end of file.
      return 0;
    }
    return errno_error();
  }
}

std::expected<std::size_t, std::error_code> pty_write(Pty& pty, std::span<const std::byte> buf) {
  for(;;) {
    const ssize_t count = write(fd_at(pty, kMasterIndex), buf.data(), buf.size());
    if(count >= 0) {
      return static_cast<std::size_t>(count);
    }
    if(errno == EINTR) {
      continue;
    }
    return errno_error();
  }
}

std::expected<void, std::error_code> pty_resize(Pty& pty, std::uint16_t cols, std::uint16_t rows) {
  winsize size{};
  size.ws_col = cols;
  size.ws_row = rows;
  if(ioctl(fd_at(pty, kMasterIndex), TIOCSWINSZ, &size) < 0) {    // NOLINT(cppcoreguidelines-pro-type-vararg)
    return errno_error();
  }
  return {};
}

std::expected<bool, std::error_code> pty_wait_readable(Pty& pty, int timeout_ms) {
  std::array<epoll_event, 2> events{};
  const int ready = epoll_wait(fd_at(pty, kEpollIndex), events.data(), static_cast<int>(events.size()), timeout_ms);
  if(ready < 0) {
    return errno == EINTR ? std::expected<bool, std::error_code>(false) : errno_error();
  }
  bool woken = false;
  for(const epoll_event& event : std::span(events).first(static_cast<std::size_t>(ready))) {
    if(event.data.u32 == kMasterIndex) {
      return true;    // EPOLLIN or EPOLLHUP: either way pty_read will not block.
    }
    woken = true;
  }
  if(woken) {
    std::uint64_t counter = 0;
    [[maybe_unused]] const ssize_t got = read(fd_at(pty, kWakeIndex), &counter, sizeof(counter));
  }
  return false;
}

std::expected<void, std::error_code> pty_wake(Pty& pty) noexcept {
  const std::uint64_t one = 1;
  if(write(fd_at(pty, kWakeIndex), &one, sizeof(one)) < 0) {
    return errno_error();
  }
  return {};
}

int pty_event_fd(const Pty& pty) noexcept {
  return fd_at(pty, kMasterIndex);
}

std::expected<int, std::error_code> pty_wait_child(Pty& pty, int timeout_ms) {
  if(pty.child_pid <= 0) {
    return std::unexpected(std::make_error_code(std::errc::no_child_process));
  }
  const auto start = std::chrono::steady_clock::now();
  for(;;) {
    int status = 0;
    const pid_t result = waitpid(pty.child_pid, &status, timeout_ms < 0 ? 0 : WNOHANG);
    if(result == pty.child_pid) {
      pty.child_pid = -1;
      return exit_code_from_status(status);
    }
    if(result < 0 && errno != EINTR) {
      return errno_error();
    }
    if(result == 0) {    // still running (WNOHANG)
      if(std::chrono::steady_clock::now() - start >= std::chrono::milliseconds(timeout_ms)) {
        return std::unexpected(std::make_error_code(std::errc::timed_out));
      }
      const timespec nap{.tv_sec = 0, .tv_nsec = kPollSleepNs};
      nanosleep(&nap, nullptr);
    }
  }
}

void pty_close(Pty& pty) noexcept {
  close_fd(pty, kMasterIndex);
  close_fd(pty, kEpollIndex);
  close_fd(pty, kWakeIndex);
  if(pty.child_pid > 0) {
    kill(pty.child_pid, SIGKILL);
    int status = 0;
    while(waitpid(pty.child_pid, &status, 0) < 0 && errno == EINTR) {}
    pty.child_pid = -1;
  }
}

}    // namespace st
