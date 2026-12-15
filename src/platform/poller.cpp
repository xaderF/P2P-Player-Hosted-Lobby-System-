#include "platform/poller.hpp"

#include <poll.h>

#include <algorithm>
#include <cerrno>
#include <limits>

namespace p2p::platform {

namespace {

constexpr short kReadyMask = POLLIN | POLLERR | POLLHUP;

}  // namespace

Poller::Poller() = default;
Poller::~Poller() = default;
Poller::Poller(Poller&&) noexcept = default;
Poller& Poller::operator=(Poller&&) noexcept = default;

void Poller::add(int fd) {
    const bool present =
        std::ranges::any_of(fds_, [fd](const pollfd& p) { return p.fd == fd; });
    if (!present) {
        fds_.push_back(pollfd{.fd = fd, .events = POLLIN, .revents = 0});
    }
}

void Poller::remove(int fd) {
    std::erase_if(fds_, [fd](const pollfd& p) { return p.fd == fd; });
}

std::expected<std::size_t, std::error_code> Poller::wait(std::chrono::milliseconds timeout) {
    for (auto& p : fds_) {
        p.revents = 0;
    }

    const auto max_ms = std::chrono::milliseconds{std::numeric_limits<int>::max()};
    const int timeout_ms =
        timeout.count() < 0 ? -1 : static_cast<int>(std::min(timeout, max_ms).count());

    const int ready = ::poll(fds_.data(), static_cast<nfds_t>(fds_.size()), timeout_ms);
    if (ready < 0) {
        if (errno == EINTR) {
            return std::size_t{0};
        }
        return std::unexpected(std::error_code{errno, std::system_category()});
    }
    return static_cast<std::size_t>(ready);
}

bool Poller::is_ready(int fd) const {
    return std::ranges::any_of(
        fds_, [fd](const pollfd& p) { return p.fd == fd && (p.revents & kReadyMask) != 0; });
}

}  // namespace p2p::platform
