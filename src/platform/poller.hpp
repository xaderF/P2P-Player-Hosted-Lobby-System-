#pragma once

// Thin wrapper over poll(2) for read-readiness.

#include <chrono>
#include <cstddef>
#include <expected>
#include <system_error>
#include <vector>

struct pollfd;  // NOLINT(readability-identifier-naming): the POSIX type

namespace p2p::platform {

class Poller {
  public:
    Poller();
    ~Poller();
    Poller(const Poller&) = delete;
    Poller& operator=(const Poller&) = delete;
    Poller(Poller&&) noexcept;
    Poller& operator=(Poller&&) noexcept;

    /// Watches `fd` for readability. Adding the same fd twice is a no-op.
    void add(int fd);
    void remove(int fd);

    /// Blocks until at least one fd is readable or `timeout` passes.
    /// Returns how many fds are ready (0 on timeout or when interrupted
    /// by a signal). A negative timeout waits forever.
    std::expected<std::size_t, std::error_code> wait(std::chrono::milliseconds timeout);

    /// Whether `fd` was readable (or errored/hung up) after the last wait().
    [[nodiscard]] bool is_ready(int fd) const;

  private:
    std::vector<pollfd> fds_;
};

}  // namespace p2p::platform
