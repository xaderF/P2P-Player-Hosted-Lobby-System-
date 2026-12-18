#include "platform/signal_pipe.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <utility>

namespace p2p::platform {

namespace {

// Process-wide state the handler can reach. A lock-free atomic int is safe
// to read from a signal handler. A global is the handler's only way in.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables)
std::atomic<int> g_write_fd{-1};
static_assert(std::atomic<int>::is_always_lock_free);

void on_signal(int signal) {
    const int saved_errno = errno;  // write() may clobber errno for the interrupted code
    const int fd = g_write_fd.load(std::memory_order_relaxed);
    if (fd >= 0) {
        const auto byte = static_cast<unsigned char>(signal);
        // If the pipe is full a notification is already pending: dropping
        // this byte loses nothing.
        // glibc marks write() warn_unused_result, which a (void) cast
        // doesn't silence under GCC; there is nothing to do on failure.
        if (::write(fd, &byte, 1) < 0) {
        }
    }
    errno = saved_errno;
}

bool configure(int fd) {
    const int fl = ::fcntl(fd, F_GETFL);
    const int fd_flags = ::fcntl(fd, F_GETFD);
    return fl >= 0 && fd_flags >= 0 && ::fcntl(fd, F_SETFL, fl | O_NONBLOCK) == 0 &&
           ::fcntl(fd, F_SETFD, fd_flags | FD_CLOEXEC) == 0;
}

}  // namespace

std::expected<SignalPipe, std::error_code> SignalPipe::create(std::initializer_list<int> signals) {
    if (g_write_fd.load() >= 0) {
        return std::unexpected(std::make_error_code(std::errc::device_or_resource_busy));
    }

    std::array<int, 2> fds{};
    if (::pipe(fds.data()) != 0) {
        return std::unexpected(std::error_code{errno, std::system_category()});
    }
    Fd read{fds[0]};
    Fd write{fds[1]};
    // Non-blocking on both ends: the handler must never block, and drain()
    // must stop when the pipe is empty.
    if (!configure(read.get()) || !configure(write.get())) {
        return std::unexpected(std::error_code{errno, std::system_category()});
    }

    return SignalPipe{std::move(read), std::move(write), signals};
}

SignalPipe::SignalPipe(Fd read, Fd write, std::initializer_list<int> signals)
    : read_{std::move(read)}, write_{std::move(write)}, active_{true} {
    g_write_fd.store(write_.get());
    struct sigaction action{};
    action.sa_handler = on_signal;
    sigemptyset(&action.sa_mask);
    action.sa_flags = SA_RESTART;
    for (const int sig : signals) {
        struct sigaction old{};
        if (::sigaction(sig, &action, &old) == 0) {
            previous_.emplace_back(sig, old);
        }
    }
}

SignalPipe::SignalPipe(SignalPipe&& other) noexcept
    : read_{std::move(other.read_)},
      write_{std::move(other.write_)},
      previous_{std::move(other.previous_)},
      active_{std::exchange(other.active_, false)} {}

SignalPipe::~SignalPipe() {
    if (!active_) {
        return;
    }
    for (const auto& [sig, old] : previous_) {
        ::sigaction(sig, &old, nullptr);
    }
    g_write_fd.store(-1);
}

int SignalPipe::drain() noexcept {
    int last = 0;
    unsigned char byte = 0;
    while (::read(read_.get(), &byte, 1) == 1) {
        last = byte;
    }
    return last;
}

}  // namespace p2p::platform
