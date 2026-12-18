#pragma once

// All state for one remote peer: sequence numbers, acks, RTT, the reliable
// send queue, the reliable receiver, heartbeats and timeouts.
//
// A Connection does no I/O and reads no clock. Callers pass in `now` and
// incoming packets, and it emits outgoing packets through a SendFn. That
// keeps it fully deterministic and testable without sockets.

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <span>
#include <vector>

#include "platform/address.hpp"
#include "platform/clock.hpp"
#include "transport/ack_tracker.hpp"
#include "transport/reliable_receiver.hpp"
#include "transport/rtt.hpp"
#include "transport/types.hpp"
#include "wire/header.hpp"

namespace p2p::transport {

enum class ConnectionState : std::uint8_t {
    Connecting,  ///< Sending Hello; nothing heard from the peer yet.
    Connected,
    Closed,
};

enum class CloseReason : std::uint8_t {
    None,
    ConnectTimeout,  ///< Never heard back while Connecting.
    Timeout,         ///< Went silent for `timeout` while Connected.
    RemoteClosed,    ///< Peer sent Disconnect.
    LocalClosed,     ///< close() was called.
    Replaced,        ///< The peer reconnected from the same address with a new salt.
};

struct ConnectionConfig {
    platform::Duration hello_interval = std::chrono::milliseconds{100};
    platform::Duration heartbeat_interval = std::chrono::seconds{1};
    platform::Duration timeout = std::chrono::seconds{5};
    /// Bounds on the resend timeout. The base timeout comes from the RTT
    /// estimate (mean + 4 × deviation, at least `min_resend_interval`) and
    /// doubles with each resend of the same message, so a loss burst
    /// doesn't trigger a resend storm. Backoff stops at
    /// `max_resend_interval`, or at the base timeout if that is longer:
    /// resending before an ack could even arrive helps nobody. The ceiling
    /// is low (TCP's is 60 s) because reliable lobby traffic is a trickle
    /// and ordered: one message stuck in a long backoff stalls every
    /// message behind it, which costs far more here than a few extra
    /// resends. Measured: 300 ms keeps chat over a 36%-loss link as
    /// reliable as no backoff at all, while cutting outage resends ~3×.
    platform::Duration min_resend_interval = std::chrono::milliseconds{100};
    platform::Duration max_resend_interval = std::chrono::milliseconds{300};
    /// Upper bound on the RTT-based base timeout. Without it one stall (a
    /// packet held for seconds by a Wi-Fi hiccup or a sleeping laptop)
    /// inflates mean + 4 × deviation to 15 s or more, and every later lost
    /// message waits that long (found by fuzz_connection). Within the 5 s
    /// timeout this still allows several resends; a link with RTT above it
    /// is unplayable anyway, and extra resends there are only waste.
    platform::Duration max_resend_base = std::chrono::seconds{1};

    /// Reliable messages sent but not yet acked. Kept at or below the
    /// 33 packets one ack header can cover, so a single reply acks them all.
    std::size_t max_reliable_in_flight = 32;

    /// Reliable messages waiting (in flight or not yet sent).
    std::size_t max_reliable_queue = 1024;
};

struct ConnectionStats {
    std::uint64_t packets_sent = 0;
    std::uint64_t packets_received = 0;
    /// UDP payload bytes (our header + body). Add 28 per packet for IPv4+UDP.
    std::uint64_t bytes_sent = 0;
    std::uint64_t bytes_received = 0;
    std::uint64_t reliable_sent = 0;     ///< First transmissions.
    std::uint64_t reliable_resent = 0;   ///< Retransmissions.
    std::uint64_t bundles_sent = 0;      ///< Packets carrying several reliable messages.
    std::uint64_t messages_bundled = 0;  ///< Reliable transmissions that went in a bundle.
    std::uint64_t reliable_acked = 0;
    /// Packets the peer acknowledged, and packets an ack reported missing
    /// as they left its 33-packet window (lost, or reordered past it).
    /// lost / (acked + lost) estimates the outgoing loss rate.
    std::uint64_t packets_acked = 0;
    std::uint64_t packets_lost = 0;
    std::uint64_t duplicates_dropped = 0;  ///< Reliable messages already delivered.
    std::uint64_t stale_dropped = 0;       ///< Unreliable packets older than the newest.
    std::uint64_t wrong_salt = 0;          ///< Packets for another connection (dropped).
};

class Connection {
  public:
    using SendFn = std::function<void(std::span<const std::byte>)>;

    /// `salt` identifies this connection (PLANNING.md §3): the connecting
    /// side picks it at random, the accepting side copies it from the Hello.
    /// Every packet sent carries it, and packets carrying any other salt
    /// are dropped, so a peer that reconnects from the same address can't
    /// be mistaken for the old connection.
    Connection(platform::Address peer, ConnectionState initial, const ConnectionConfig& config,
               SendFn send, platform::TimePoint now, std::uint32_t salt = 0);

    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;
    Connection(Connection&&) = delete;
    Connection& operator=(Connection&&) = delete;
    ~Connection() = default;

    // --- application side ---------------------------------------------------

    /// Queues a reliable message; it goes out on the next update().
    /// Allowed while Connecting. Returns false if the type is reserved, the
    /// payload is too large, the queue is full, or the connection is closed.
    bool queue_reliable(std::uint8_t type, std::span<const std::byte> payload);

    /// Sends an unreliable message immediately. Returns false (and drops
    /// it) unless Connected, or if the type/size is invalid.
    bool send_unreliable(std::uint8_t type, std::span<const std::byte> payload,
                         platform::TimePoint now);

    /// Sends Disconnect a few times and closes with LocalClosed.
    void close(platform::TimePoint now);

    // --- transport side -----------------------------------------------------

    /// Handles one incoming packet from this peer. Application messages
    /// that become deliverable are appended to `out`.
    void on_packet(const wire::PacketHeader& header, std::span<const std::byte> body,
                   platform::TimePoint now, std::vector<Delivery>& out);

    /// Sends hellos, resends, acks and heartbeats; detects timeouts.
    /// Call every loop iteration.
    void update(platform::TimePoint now);

    /// The earliest time update() has something to do (a Hello, resend,
    /// ack, heartbeat or timeout). TimePoint::min() means "now"; max() means
    /// never (closed). Lets the main loop sleep instead of polling.
    [[nodiscard]] platform::TimePoint next_deadline() const;

    // --- inspection ----------------------------------------------------------

    [[nodiscard]] const platform::Address& peer() const noexcept { return peer_; }
    [[nodiscard]] std::uint32_t salt() const noexcept { return salt_; }
    /// When the last packet with our salt arrived.
    [[nodiscard]] platform::TimePoint last_heard() const noexcept { return last_heard_; }
    [[nodiscard]] ConnectionState state() const noexcept { return state_; }
    [[nodiscard]] CloseReason close_reason() const noexcept { return close_reason_; }
    [[nodiscard]] platform::Duration rtt() const noexcept { return rtt_.smoothed(); }
    /// Mean deviation of the RTT: a jitter measure.
    [[nodiscard]] platform::Duration rtt_deviation() const noexcept { return rtt_.deviation(); }
    [[nodiscard]] const ConnectionStats& stats() const noexcept { return stats_; }

    /// Reliable messages not yet acked by the peer.
    [[nodiscard]] std::size_t reliable_pending() const noexcept { return pending_.size(); }

  private:
    struct SentPacket {
        std::uint16_t seq = 0;
        bool in_use = false;
        bool acked = false;
        platform::TimePoint sent_at{};
        /// Reliable messages this packet carried (one, or a bundle's worth).
        std::array<std::uint16_t, kMaxBundleMessages> message_ids{};
        std::uint8_t message_count = 0;
    };
    /// Counts packets that fell out of the ack window unacked, up to `ack`.
    void count_lost(std::uint16_t ack);
    std::optional<std::uint16_t> newest_ack_;

    /// The reliable message ids one outgoing packet carries.
    struct CarriedIds {
        std::array<std::uint16_t, kMaxBundleMessages> ids{};
        std::uint8_t count = 0;
    };

    struct PendingReliable {
        std::uint16_t id = 0;
        std::uint8_t type = 0;
        std::vector<std::byte> payload;
        platform::TimePoint last_sent{};
        std::uint32_t send_count = 0;
        bool acked = false;
    };

    /// Sent packets remembered for acks. An ack only reaches 33 packets
    /// back from the peer's newest, so a packet 256 sends old can only be
    /// acked after ~256 losses in a row (5+ s at game rates: the connection
    /// is timing out). Missing that ack just means a harmless resend.
    /// Was 1024; each entry carries a bundle's message ids, so 256 keeps a
    /// connection near 14 KB instead of 57 KB.
    static constexpr std::size_t kSentHistory = 256;
    static constexpr int kDisconnectRepeats = 3;

    /// Sends one packet. `body` follows the header as is; `carried` lists
    /// the reliable messages in it (and marks the packet reliable).
    void send_packet(std::uint8_t type, std::span<const std::byte> body, const CarriedIds& carried,
                     platform::TimePoint now);
    /// Sends `group` (due reliable messages, in order) as one packet: the
    /// plain single-message format for one, a Bundle for several.
    void send_reliable_group(std::span<PendingReliable* const> group, platform::TimePoint now);
    void send_control(ControlType type, platform::TimePoint now);
    void process_acks(const wire::PacketHeader& header, platform::TimePoint now);
    void mark_reliable_acked(std::uint16_t id);
    void send_due_reliables(platform::TimePoint now);
    /// How long after its last send `msg` is due again (with backoff).
    [[nodiscard]] platform::Duration resend_interval(const PendingReliable& msg) const noexcept;
    void close_with(CloseReason reason) noexcept;

    platform::Address peer_;
    std::uint32_t salt_;
    ConnectionConfig config_;
    SendFn send_;

    ConnectionState state_;
    CloseReason close_reason_ = CloseReason::None;
    platform::TimePoint created_at_;
    platform::TimePoint last_heard_;
    std::optional<platform::TimePoint> last_sent_;

    // Outgoing packets.
    std::uint16_t next_seq_ = 0;
    std::array<SentPacket, kSentHistory> sent_{};

    // Incoming packets.
    AckTracker received_;
    /// When the packet now in `received_.ack()` arrived: every packet we
    /// send reports how long we've held that ack (header ack_delay), so
    /// the peer's RTT samples measure the network, not our silence.
    platform::TimePoint newest_received_at_{};
    bool ack_pending_ = false;  ///< Received something that wants an ack, not yet sent.
    /// Newest packet seq seen per unreliable message type: each type is
    /// sequenced on its own, so a newer SNAPSHOT never makes an older INPUT
    /// stale (PLANNING.md §3, Reliability).
    std::array<std::optional<std::uint16_t>, 256> last_unreliable_seq_{};

    // Reliable channel.
    std::uint16_t next_message_id_ = 0;
    std::deque<PendingReliable> pending_;  ///< Front = oldest unacked.
    ReliableReceiver reliable_rx_;

    RttEstimator rtt_;
    ConnectionStats stats_;
};

}  // namespace p2p::transport
