#pragma once

// Relay fallback as a PacketIo decorator, so the transport above never
// knows whether a peer is direct or relayed.
//
//   send(peer, packet)  peer relayed?  → RELAY{peer, packet} to the matchmaker
//                       otherwise      → straight to the peer
//   receive()           RELAY{peer, packet} from the matchmaker
//                                      → packet, as if it came from `peer`
//
// A peer becomes relayed either because we chose it (hole punching failed)
// or because relayed packets from it arrive (the other side chose it), so
// both ends agree without an extra message. A later punch can prove a
// direct path (set_direct): from then on we send to that peer directly,
// and relayed packets still in flight from it no longer flip it back.

#include <cstddef>
#include <optional>
#include <span>
#include <unordered_set>

#include "platform/address.hpp"
#include "platform/clock.hpp"
#include "transport/packet_io.hpp"

namespace p2p::client {

class RelayIo final : public transport::PacketIo {
  public:
    /// `inner` must outlive this. No matchmaker means relaying is off.
    RelayIo(transport::PacketIo& inner, std::optional<platform::Address> matchmaker)
        : inner_{inner}, matchmaker_{matchmaker} {}

    void send(const platform::Address& to, std::span<const std::byte> data) override;
    std::optional<transport::Received> receive(std::span<std::byte> buffer) override;
    void update(platform::TimePoint now) override { inner_.update(now); }
    [[nodiscard]] platform::TimePoint next_deadline() const override {
        return inner_.next_deadline();
    }

    /// Route traffic for `peer` through the matchmaker (false: direct
    /// again, and forget any proven direct path).
    void set_relayed(const platform::Address& peer, bool relayed);
    /// A punch proved a direct path to `peer`: send directly, and keep
    /// doing so even while its own relayed packets keep arriving.
    void set_direct(const platform::Address& peer);
    [[nodiscard]] bool is_relayed(const platform::Address& peer) const {
        return relayed_.contains(peer);
    }
    [[nodiscard]] bool can_relay() const noexcept { return matchmaker_.has_value(); }

    [[nodiscard]] std::size_t packets_relayed_out() const noexcept { return out_; }
    [[nodiscard]] std::size_t packets_relayed_in() const noexcept { return in_; }

  private:
    transport::PacketIo& inner_;
    std::optional<platform::Address> matchmaker_;
    std::unordered_set<platform::Address> relayed_;
    std::unordered_set<platform::Address> direct_;  ///< Proven by a later punch.
    std::size_t out_ = 0;
    std::size_t in_ = 0;
};

}  // namespace p2p::client
