#pragma once

// The self-pipe trick: turns SIGINT/SIGTERM into a readable file descriptor
// so a poll() loop can shut down cleanly.
//
// A signal handler may only call async-signal-safe functions, so the
// handler does one thing: write a byte to a pipe. The main loop polls the
// pipe's read end next to its sockets and handles shutdown in normal code.

#include <csignal>
#include <expected>
#include <initializer_list>
#include <system_error>
#include <utility>
#include <vector>

#include "platform/fd.hpp"

namespace p2p::platform {

class SignalPipe {
  public:
    /// Installs handlers for `signals`. Only one SignalPipe may exist at a
    /// time (signal handlers are process-wide); a second create() fails with
    /// EBUSY. Destroying it restores the previous handlers.
    static std::expected<SignalPipe, std::error_code> create(std::initializer_list<int> signals);

    SignalPipe(SignalPipe&& other) noexcept;
    SignalPipe& operator=(SignalPipe&&) = delete;
    SignalPipe(const SignalPipe&) = delete;
    SignalPipe& operator=(const SignalPipe&) = delete;
    ~SignalPipe();

    /// Add this to the Poller.
    [[nodiscard]] int read_fd() const noexcept { return read_.get(); }

    /// Consumes pending notifications. Returns the last signal number
    /// received, or 0 if none.
    int drain() noexcept;

  private:
    SignalPipe(Fd read, Fd write, std::initializer_list<int> signals);

    Fd read_;
    Fd write_;
    std::vector<std::pair<int, struct sigaction>> previous_;  ///< To restore on destruction.
    bool active_ = false;
};

}  // namespace p2p::platform
