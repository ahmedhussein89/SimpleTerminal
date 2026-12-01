#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <utility>

#include <fmt/base.h>
#include <fmt/format.h>

// Compile-time log level. CMake sets ST_LOG_LEVEL (default: debug in Debug
// builds, info otherwise). A disabled level expands to ((void)0): its
// arguments are not evaluated. Never log in the parser or render hot path.
#define ST_LOG_LEVEL_DEBUG 0
#define ST_LOG_LEVEL_INFO 1
#define ST_LOG_LEVEL_WARN 2
#define ST_LOG_LEVEL_ERROR 3
#define ST_LOG_LEVEL_OFF 4

#ifndef ST_LOG_LEVEL
#  define ST_LOG_LEVEL ST_LOG_LEVEL_INFO
#endif

namespace st {

enum class LogLevel : std::uint8_t { Debug, Info, Warn, Error };

// Writes `line` to stderr (write(2) / WriteFile). No allocation, no locking.
void log_write(std::string_view line) noexcept;

inline constexpr std::size_t kLogLineMax = 512;

constexpr std::string_view log_tag(LogLevel level) noexcept {
  switch(level) {
  case LogLevel::Debug:
    return "[D] ";
  case LogLevel::Info:
    return "[I] ";
  case LogLevel::Warn:
    return "[W] ";
  case LogLevel::Error:
    return "[E] ";
  }
  return "[?] ";
}

// Formats "[I] message\n" into a stack buffer and writes it. Output longer
// than kLogLineMax is cut; the trailing newline is always kept.
template <typename... Args>
void log_message(LogLevel level, fmt::format_string<Args...> format, Args&&... args) noexcept {
  std::array<char, kLogLineMax> storage{};
  const std::span<char> line(storage);
  const std::string_view tag = log_tag(level);
  std::ranges::copy(tag, line.begin());
  const std::size_t room = line.size() - 1 - tag.size();    // keep one byte for '\n'
  const auto result = fmt::format_to_n(line.subspan(tag.size()).data(), room, format, std::forward<Args>(args)...);
  const std::size_t len = tag.size() + std::min(result.size, room);
  line.subspan(len).front() = '\n';
  log_write(std::string_view(line.first(len + 1).data(), len + 1));
}

}    // namespace st

#if ST_LOG_LEVEL <= ST_LOG_LEVEL_DEBUG
#  define ST_LOG_DEBUG(...) ::st::log_message(::st::LogLevel::Debug, __VA_ARGS__)
#else
#  define ST_LOG_DEBUG(...) ((void)0)
#endif

#if ST_LOG_LEVEL <= ST_LOG_LEVEL_INFO
#  define ST_LOG_INFO(...) ::st::log_message(::st::LogLevel::Info, __VA_ARGS__)
#else
#  define ST_LOG_INFO(...) ((void)0)
#endif

#if ST_LOG_LEVEL <= ST_LOG_LEVEL_WARN
#  define ST_LOG_WARN(...) ::st::log_message(::st::LogLevel::Warn, __VA_ARGS__)
#else
#  define ST_LOG_WARN(...) ((void)0)
#endif

#if ST_LOG_LEVEL <= ST_LOG_LEVEL_ERROR
#  define ST_LOG_ERROR(...) ::st::log_message(::st::LogLevel::Error, __VA_ARGS__)
#else
#  define ST_LOG_ERROR(...) ((void)0)
#endif
