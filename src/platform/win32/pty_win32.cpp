#include "platform/pty.hpp"

// Stub until the ConPTY implementation lands (Phase 4).

namespace st {

namespace {

[[nodiscard]] std::unexpected<std::error_code> not_supported() {
  return std::unexpected(std::make_error_code(std::errc::function_not_supported));
}

}    // namespace

Pty::~Pty() = default;

std::expected<void, std::error_code> pty_spawn(Pty& /*out*/, const PtyConfig& /*cfg*/) {
  return not_supported();
}

std::expected<std::size_t, std::error_code> pty_read(Pty& /*pty*/, std::span<std::byte> /*buf*/) {
  return not_supported();
}

std::expected<std::size_t, std::error_code> pty_write(Pty& /*pty*/, std::span<const std::byte> /*buf*/) {
  return not_supported();
}

std::expected<void, std::error_code> pty_resize(Pty& /*pty*/, std::uint16_t /*cols*/, std::uint16_t /*rows*/) {
  return not_supported();
}

std::expected<void, std::error_code> pty_wake(Pty& /*pty*/) noexcept {
  return not_supported();
}

int pty_event_fd(const Pty& /*pty*/) noexcept {
  return -1;
}

std::expected<bool, std::error_code> pty_wait_readable(Pty& /*pty*/, int /*timeout_ms*/) {
  return not_supported();
}

std::expected<int, std::error_code> pty_wait_child(Pty& /*pty*/, int /*timeout_ms*/) {
  return not_supported();
}

void pty_close(Pty& /*pty*/) noexcept {}

}    // namespace st
