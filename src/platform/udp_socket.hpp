#pragma once

// Non-blocking IPv4 UDP socket.

#include <cstddef>
#include <expected>
#include <optional>
#include <span>
#include <system_error>

#include "platform/address.hpp"
#include "platform/fd.hpp"

namespace p2p::platform {

/// One datagram pulled off the socket.
struct ReceivedFrom {
    Address from;
    std::size_t size = 0;  ///< Bytes written into the caller's buffer.
};

class UdpSocket {
  public:
    /// Creates a non-blocking, close-on-exec UDP socket bound to `local`.
    /// Use port 0 to let the OS pick a free port (see local_address()).
    static std::expected<UdpSocket, std::error_code> bind(const Address& local);

    /// The address the socket is actually bound to.
    [[nodiscard]] std::expected<Address, std::error_code> local_address() const;

    /// Sends one datagram. Returns the number of bytes sent.
    std::expected<std::size_t, std::error_code> send_to(const Address& to,
                                                        std::span<const std::byte> data);

    /// Receives one datagram if one is waiting.
    /// Returns nullopt (not an error) when nothing is available right now.
    /// A datagram larger than `buffer` is truncated to fit.
    std::expected<std::optional<ReceivedFrom>, std::error_code> recv_from(
        std::span<std::byte> buffer);

    [[nodiscard]] int fd() const noexcept { return fd_.get(); }

  private:
    explicit UdpSocket(Fd fd) noexcept : fd_{std::move(fd)} {}

    Fd fd_;
};

/// The local IP the OS would use to reach `remote` (port 0). Sends nothing:
/// it "connects" a throwaway UDP socket and reads back the chosen source
/// address. Used to report a LAN address for the same-network case.
std::expected<Address, std::error_code> local_address_toward(const Address& remote);

/// The address to advertise as our private (same-LAN) candidate. A socket
/// bound to 0.0.0.0 reports 0.0.0.0, which no peer can reach, so take the
/// IP the OS would use towards `toward` (the matchmaker) and keep the bound
/// port. Falls back to `bound` if the route can't be determined.
[[nodiscard]] Address private_candidate(const Address& bound, const Address& toward);

}  // namespace p2p::platform
