#pragma once

// The seam between the transport and the outside world. Endpoint talks to a
// PacketIo, which is a real socket in production (SocketIo), a NetSim
// wrapped around one when simulating bad networks, or an in-memory network
// in tests.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "platform/address.hpp"
#include "platform/clock.hpp"
#include "platform/udp_socket.hpp"

namespace p2p::transport {

struct Received {
    platform::Address from;
    std::size_t size = 0;
};

class PacketIo {
  public:
    PacketIo() = default;
    virtual ~PacketIo() = default;
    PacketIo(const PacketIo&) = delete;
    PacketIo& operator=(const PacketIo&) = delete;
    PacketIo(PacketIo&&) = delete;
    PacketIo& operator=(PacketIo&&) = delete;

    /// Fire-and-forget, like UDP itself: failures are counted, not reported.
    virtual void send(const platform::Address& to, std::span<const std::byte> data) = 0;

    /// One waiting datagram, or nullopt when there is nothing more right now.
    virtual std::optional<Received> receive(std::span<std::byte> buffer) = 0;

    /// Lets time-based implementations (NetSim) release delayed packets.
    virtual void update(platform::TimePoint /*now*/) {}

    /// When update()/receive() next has time-driven work to do (a delayed
    /// packet falls due). TimePoint::max() if never; a socket only wakes
    /// the loop by becoming readable.
    [[nodiscard]] virtual platform::TimePoint next_deadline() const {
        return platform::TimePoint::max();
    }
};

/// PacketIo over a real UDP socket.
class SocketIo final : public PacketIo {
  public:
    explicit SocketIo(platform::UdpSocket& socket) noexcept : socket_{socket} {}

    void send(const platform::Address& to, std::span<const std::byte> data) override;
    std::optional<Received> receive(std::span<std::byte> buffer) override;

    [[nodiscard]] std::uint64_t send_errors() const noexcept { return send_errors_; }
    [[nodiscard]] std::uint64_t receive_errors() const noexcept { return receive_errors_; }

  private:
    platform::UdpSocket& socket_;
    std::uint64_t send_errors_ = 0;
    std::uint64_t receive_errors_ = 0;
};

}  // namespace p2p::transport
