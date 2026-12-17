#pragma once

// Network condition simulator: a PacketIo decorator that drops, delays,
// jitters (and so reorders) and duplicates packets. Nothing above it knows
// it is there; this is what backs --simulate-loss / --simulate-lag.

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <random>
#include <span>
#include <vector>

#include "transport/packet_io.hpp"

namespace p2p::transport {

struct NetSimConfig {
    double loss = 0.0;              ///< Probability [0, 1] a packet is dropped.
    platform::Duration latency{0};  ///< One-way base delay.
    platform::Duration jitter{0};   ///< Extra delay, uniform in [-jitter, +jitter].
    double duplicate = 0.0;         ///< Probability [0, 1] a packet is sent twice.
    bool outgoing = true;           ///< Apply to packets we send.
    bool incoming = true;           ///< Apply to packets we receive.
    std::uint32_t seed = 0x5032;    ///< Fixed by default so runs are reproducible.
};

struct NetSimStats {
    std::uint64_t dropped = 0;
    std::uint64_t duplicated = 0;
    std::uint64_t delivered = 0;
};

class NetSim final : public PacketIo {
  public:
    NetSim(PacketIo& inner, const NetSimConfig& config);

    void send(const platform::Address& to, std::span<const std::byte> data) override;
    std::optional<Received> receive(std::span<std::byte> buffer) override;

    /// Advances simulated time and releases outgoing packets that are due.
    void update(platform::TimePoint now) override;
    [[nodiscard]] platform::TimePoint next_deadline() const override;

    [[nodiscard]] const NetSimStats& stats() const noexcept { return stats_; }

  private:
    struct Delayed {
        platform::Address address;  ///< Destination (outgoing) or source (incoming).
        std::vector<std::byte> data;
    };
    // multimap keeps insertion order among packets due at the same instant.
    using Queue = std::multimap<platform::TimePoint, Delayed>;

    /// Applies loss/duplication/delay and queues the packet (0–2 copies).
    void schedule(Queue& queue, const platform::Address& address, std::span<const std::byte> data);
    platform::Duration sample_delay();
    bool chance(double probability);

    PacketIo& inner_;
    NetSimConfig config_;
    std::mt19937 rng_;
    platform::TimePoint now_{};
    Queue outgoing_;
    Queue incoming_;
    NetSimStats stats_;
};

}  // namespace p2p::transport
