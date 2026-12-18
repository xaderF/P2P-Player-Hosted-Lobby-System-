#pragma once

// One local UDP endpoint and all of its connections.
//
// Endpoint routes incoming packets to the right Connection, accepts new
// peers (when allowed), sends connectionless packets (matchmaker traffic,
// hole-punch probes), and turns everything that happens into a flat list of
// Events for the application to drain each loop iteration.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <random>
#include <span>
#include <unordered_map>
#include <variant>
#include <vector>

#include "platform/address.hpp"
#include "platform/clock.hpp"
#include "transport/connection.hpp"
#include "transport/packet_io.hpp"
#include "transport/types.hpp"

namespace p2p::transport {

namespace event {

struct Connected {
    platform::Address peer;
};

struct Disconnected {
    platform::Address peer;
    CloseReason reason = CloseReason::None;
};

/// A message on a connection.
struct Message {
    platform::Address from;
    Channel channel = Channel::Reliable;
    std::uint8_t type = 0;
    std::vector<std::byte> payload;
};

/// A connectionless packet (e.g. from the matchmaker).
struct RawPacket {
    platform::Address from;
    std::uint8_t type = 0;
    std::vector<std::byte> payload;
};

}  // namespace event

using Event = std::variant<event::Connected, event::Disconnected, event::Message, event::RawPacket>;

struct EndpointConfig {
    /// Accept Hello from unknown peers (true on a lobby host).
    bool accept_incoming = false;
    std::size_t max_connections = 8;
    ConnectionConfig connection{};
    /// Seed for connection salts. 0 = seed from std::random_device. Tests
    /// may fix it for reproducibility.
    std::uint32_t salt_seed = 0;
    /// A Hello with a new salt from a connected address replaces the
    /// connection only once the old one has been silent this long. A live
    /// peer sends at least a heartbeat a second (ConnectionConfig), so 2 s
    /// allows one lost heartbeat. Stops a Hello forged with a player's
    /// address from knocking them off; a restarted peer's Hellos (sent for
    /// `timeout`) get in once its old connection has gone quiet.
    platform::Duration replace_after_quiet = std::chrono::seconds{2};
};

struct EndpointStats {
    std::uint64_t invalid_packets = 0;   ///< Too short or bad magic.
    std::uint64_t unknown_senders = 0;   ///< Not connected and not an acceptable Hello.
    std::uint64_t oversize_packets = 0;  ///< Larger than kMaxPacketSize.
    std::uint64_t replaced = 0;          ///< Connections replaced by a Hello with a new salt.
    std::uint64_t replace_refused = 0;   ///< New-salt Hellos while the old connection was alive.
};

class Endpoint {
  public:
    /// `io` must outlive the Endpoint.
    explicit Endpoint(PacketIo& io, EndpointConfig config = {});

    /// Starts connecting to `peer`. Emits Connected or Disconnected{ConnectTimeout}
    /// later. Returns false if already connected or at capacity.
    bool connect(const platform::Address& peer, platform::TimePoint now);

    /// Closes the connection politely. No Disconnected event is emitted for
    /// a local disconnect.
    void disconnect(const platform::Address& peer, platform::TimePoint now);

    /// Sends an application message. Reliable messages are queued and go out
    /// on the next update(); unreliable ones go out now. Returns false if
    /// there is no such connection or the message was rejected.
    bool send(const platform::Address& peer, Channel channel, std::uint8_t type,
              std::span<const std::byte> payload, platform::TimePoint now);

    /// Sends one connectionless packet (no acks, no retries).
    bool send_raw(const platform::Address& to, std::uint8_t type,
                  std::span<const std::byte> payload);

    /// Whether a Hello from an unknown peer opens a connection (on while hosting).
    void set_accept_incoming(bool accept) noexcept { config_.accept_incoming = accept; }
    /// While accepting, a Hello from an unknown peer opens a connection
    /// only if this says yes (no filter: everyone). Lets a host take only
    /// peers the matchmaker introduced, so spoofed Hellos can't fill its
    /// connection slots.
    using AcceptFilter = std::function<bool(const platform::Address&)>;
    void set_accept_filter(AcceptFilter filter) { accept_filter_ = std::move(filter); }

    /// Hands connectionless packets to `handler` as they are read, instead
    /// of queueing RawPacket events. The payload is a view into the receive
    /// buffer, valid only during the call: no copy, no allocation. For the
    /// matchmaker, whose every packet is connectionless.
    using RawHandler = std::function<void(const platform::Address& from, std::uint8_t type,
                                          std::span<const std::byte> payload)>;
    void set_raw_handler(RawHandler handler) { raw_handler_ = std::move(handler); }

    /// Reads every waiting packet and dispatches it.
    void receive_all(platform::TimePoint now);

    /// Drives every connection (resends, acks, heartbeats, timeouts) and
    /// flushes the PacketIo.
    void update(platform::TimePoint now);

    /// The earliest time update() has work to do, across every connection
    /// and the PacketIo (simulated delays). Pass to poll() as a timeout.
    [[nodiscard]] platform::TimePoint next_deadline() const;

    /// Returns and clears the events produced since the last call.
    [[nodiscard]] std::vector<Event> drain_events();

    /// nullptr if there is no connection to `peer`.
    [[nodiscard]] const Connection* connection(const platform::Address& peer) const;
    [[nodiscard]] std::size_t connection_count() const noexcept { return connections_.size(); }
    [[nodiscard]] const EndpointStats& stats() const noexcept { return stats_; }

  private:
    Connection& add_connection(const platform::Address& peer, ConnectionState initial,
                               platform::TimePoint now, std::uint32_t salt);
    [[nodiscard]] std::uint32_t next_salt();

    PacketIo& io_;
    EndpointConfig config_;
    std::unordered_map<platform::Address, std::unique_ptr<Connection>> connections_;
    std::vector<Event> events_;
    RawHandler raw_handler_;
    AcceptFilter accept_filter_;
    std::vector<Delivery> deliveries_;  // scratch, reused across packets
    EndpointStats stats_;
    std::mt19937 rng_;
};

}  // namespace p2p::transport
