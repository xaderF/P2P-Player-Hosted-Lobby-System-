#include "platform/fd.hpp"

#include <unistd.h>

namespace p2p::platform {

Fd::~Fd() {
    reset();
}

Fd& Fd::operator=(Fd&& other) noexcept {
    if (this != &other) {
        reset(other.release());
    }
    return *this;
}

int Fd::release() noexcept {
    const int fd = fd_;
    fd_ = -1;
    return fd;
}

void Fd::reset(int fd) noexcept {
    if (fd_ >= 0) {
        // close() errors are not actionable here (the descriptor is released
        // either way on POSIX), so they are deliberately ignored.
        ::close(fd_);
    }
    fd_ = fd;
}

}  // namespace p2p::platform
