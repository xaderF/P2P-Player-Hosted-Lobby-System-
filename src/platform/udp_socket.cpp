#include "platform/udp_socket.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <bit>
#include <cerrno>

namespace p2p::platform {

namespace {

std::error_code last_error() {
    return {errno, std::system_category()};
}

// std::byteswap rather than htonl/htons: on some platforms those are macros
// that expand to C-style casts, which -Wold-style-cast rejects.
template <typename T>
constexpr T to_network(T value) noexcept {
    if constexpr (std::endian::native == std::endian::little) {
        return std::byteswap(value);
    } else {
        return value;
    }
}

template <typename T>
constexpr T from_network(T value) noexcept {
    return to_network(value);  // byte swapping is its own inverse
}

sockaddr_in to_sockaddr(const Address& address) {
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port = to_network(address.port());
    sa.sin_addr.s_addr = to_network(address.ip());
    return sa;
}

Address from_sockaddr(const sockaddr_in& sa) {
    return Address{from_network(sa.sin_addr.s_addr), from_network(sa.sin_port)};
}

bool set_flag(int fd, int get_cmd, int set_cmd, int flag) {
    const int flags = ::fcntl(fd, get_cmd);
    return flags >= 0 && ::fcntl(fd, set_cmd, flags | flag) == 0;
}

}  // namespace

std::expected<UdpSocket, std::error_code> UdpSocket::bind(const Address& local) {
    Fd fd{::socket(AF_INET, SOCK_DGRAM, 0)};
    if (!fd.valid()) {
        return std::unexpected(last_error());
    }

    // Non-blocking so the poll() loop never stalls; close-on-exec so the
    // socket does not leak into child processes started by netlab.
    if (!set_flag(fd.get(), F_GETFL, F_SETFL, O_NONBLOCK) ||
        !set_flag(fd.get(), F_GETFD, F_SETFD, FD_CLOEXEC)) {
        return std::unexpected(last_error());
    }

    const sockaddr_in sa = to_sockaddr(local);
    if (::bind(fd.get(), reinterpret_cast<const sockaddr*>(&sa), sizeof(sa)) != 0) {
        return std::unexpected(last_error());
    }

    return UdpSocket{std::move(fd)};
}

std::expected<Address, std::error_code> UdpSocket::local_address() const {
    sockaddr_in sa{};
    socklen_t len = sizeof(sa);
    if (::getsockname(fd_.get(), reinterpret_cast<sockaddr*>(&sa), &len) != 0) {
        return std::unexpected(last_error());
    }
    return from_sockaddr(sa);
}

std::expected<std::size_t, std::error_code> UdpSocket::send_to(const Address& to,
                                                               std::span<const std::byte> data) {
    const sockaddr_in sa = to_sockaddr(to);
    for (;;) {
        const ssize_t sent = ::sendto(fd_.get(), data.data(), data.size(), 0,
                                      reinterpret_cast<const sockaddr*>(&sa), sizeof(sa));
        if (sent >= 0) {
            return static_cast<std::size_t>(sent);
        }
        if (errno != EINTR) {
            return std::unexpected(last_error());
        }
    }
}

std::expected<std::optional<ReceivedFrom>, std::error_code> UdpSocket::recv_from(
    std::span<std::byte> buffer) {
    for (;;) {
        sockaddr_in sa{};
        socklen_t len = sizeof(sa);
        const ssize_t got = ::recvfrom(fd_.get(), buffer.data(), buffer.size(), 0,
                                       reinterpret_cast<sockaddr*>(&sa), &len);
        if (got >= 0) {
            return ReceivedFrom{from_sockaddr(sa), static_cast<std::size_t>(got)};
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return std::optional<ReceivedFrom>{};
        }
        if (errno != EINTR) {
            return std::unexpected(last_error());
        }
    }
}

std::expected<Address, std::error_code> local_address_toward(const Address& remote) {
    const Fd fd{::socket(AF_INET, SOCK_DGRAM, 0)};
    if (!fd.valid()) {
        return std::unexpected(last_error());
    }
    const sockaddr_in to = to_sockaddr(remote);
    if (::connect(fd.get(), reinterpret_cast<const sockaddr*>(&to), sizeof(to)) != 0) {
        return std::unexpected(last_error());
    }
    sockaddr_in sa{};
    socklen_t len = sizeof(sa);
    if (::getsockname(fd.get(), reinterpret_cast<sockaddr*>(&sa), &len) != 0) {
        return std::unexpected(last_error());
    }
    return Address{from_sockaddr(sa).ip(), 0};
}

Address private_candidate(const Address& bound, const Address& toward) {
    if (bound.ip() != 0) {
        return bound;  // bound to a specific interface already
    }
    const auto local = local_address_toward(toward);
    if (!local) {
        return bound;
    }
    return Address{local->ip(), bound.port()};
}

}  // namespace p2p::platform
