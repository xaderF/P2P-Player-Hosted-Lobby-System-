#pragma once

// The matchmaker's request handling, with no I/O: feed it decoded-from-the-
// wire packets and the time, and it answers through a SendFn. main.cpp wires
// it to a real socket; tests wire it to an in-memory network.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

#include "matchmaker/lobby_registry.hpp"
#include "matchmaker/rate_limiter.hpp"
#include "platform/address.hpp"
#include "platform/clock.hpp"
#include "protocol/messages.hpp"

namespace p2p::matchmaker {

struct MatchmakerConfig {
    platform::Duration lobby_ttl = std::chrono::seconds{15};
    std::size_t max_lobbies = 1000;
    /// Lobbies one public IP may host at once, across all its ports. One
    /// machine could otherwise list hundreds (a port each) and fill the
    /// registry. Not 1: carrier-grade NAT puts many homes behind one IP.
    std::size_t max_lobbies_per_ip = 16;
    RateLimiterConfig rate{};
    /// Heartbeats get their own budget, so many hosts behind one shared
    /// public IP (campus, carrier NAT) don't starve each other's requests
    /// or lose their lobbies. One heartbeat a second per host fits 50 hosts.
    RateLimiterConfig heartbeat_rate{.tokens_per_second = 50, .burst = 100};

    /// Relay (PLANNING.md §3): forwarded peer packets get their own, larger
    /// budget. 4 players × (20 snapshots + 20 inputs + acks) fits easily.
    RateLimiterConfig relay_rate{.tokens_per_second = 300, .burst = 600};

    /// Joins per lobby, whoever sends them. Each join makes us send the
    /// host 3 introductions and the host probe the joiner, so a flood of
    /// joins from spoofed addresses (which per-IP limits can't see) would
    /// turn us and the host into reflectors. A 4-player lobby sees a few
    /// real joins a minute; retries from honest joiners fit in the burst.
    RateLimiterConfig join_rate{.tokens_per_second = 1, .burst = 8};
    /// A relay pair is forgotten after this long without traffic.
    platform::Duration relay_idle_ttl = std::chrono::seconds{30};
    std::size_t max_relay_pairs = 4096;
    /// How often sweep() logs a one-line stats summary (zero: never).
    platform::Duration stats_interval = std::chrono::seconds{60};
};

struct MatchmakerStats {
    std::uint64_t requests = 0;
    std::uint64_t rate_limited = 0;
    std::uint64_t invalid = 0;
    std::uint64_t relayed = 0;        ///< Packets forwarded.
    std::uint64_t relay_denied = 0;   ///< Not an introduced pair, or over budget.
    std::uint64_t joins_limited = 0;  ///< Over a lobby's join budget (dropped).
    std::uint64_t bad_token = 0;      ///< HEARTBEAT/CLOSE without the lobby's token.
};

class MatchmakerServer {
  public:
    using SendFn = std::function<void(const platform::Address&, const protocol::Message&)>;
    using LogFn = std::function<void(std::string_view)>;
    /// Sends an already-encoded connectionless payload of `type`.
    using RawSendFn = std::function<void(const platform::Address&, std::uint8_t type,
                                         std::span<const std::byte> payload)>;

    MatchmakerServer(MatchmakerConfig config, SendFn send, LogFn log, std::uint32_t seed);

    /// Forward relayed packets as bytes, rewritten in place: no decode, no
    /// allocation. Without it, relaying goes through SendFn (tests).
    void set_raw_send(RawSendFn raw_send) { raw_send_ = std::move(raw_send); }

    /// Handles one connectionless packet from `from`.
    void handle(const platform::Address& from, std::uint8_t type,
                std::span<const std::byte> payload, platform::TimePoint now);

    /// Expires silent lobbies, prunes rate-limit state, and logs a stats
    /// line every stats_interval. Call about once a second.
    void sweep(platform::TimePoint now);

    [[nodiscard]] const LobbyRegistry& lobbies() const noexcept { return registry_; }
    [[nodiscard]] const MatchmakerStats& stats() const noexcept { return stats_; }
    [[nodiscard]] std::size_t relay_pairs() const noexcept { return relay_pairs_.size(); }

    /// Copies of INTRODUCE sent to the host per join (see on(JoinLobby)).
    static constexpr int kHostIntroduceCopies = 3;

  private:
    void on(const platform::Address& from, const protocol::CreateLobby& m, platform::TimePoint now);
    void on(const platform::Address& from, const protocol::ListLobbies& m);
    void on(const platform::Address& from, const protocol::JoinLobby& m, platform::TimePoint now);
    void on(const platform::Address& from, const protocol::MmHeartbeat& m, platform::TimePoint now);
    void on(const platform::Address& from, const protocol::CloseLobby& m);
    void relay(const platform::Address& from, std::span<const std::byte> payload,
               platform::TimePoint now);

    using Pair = std::pair<platform::Address, platform::Address>;
    static Pair make_pair(const platform::Address& a, const platform::Address& b);
    void allow_relay(const platform::Address& a, const platform::Address& b,
                     platform::TimePoint now);

    void error(const platform::Address& to, std::uint16_t request_id, protocol::MmErrorCode code);
    void log(const std::string& line) const;

    MatchmakerConfig config_;
    SendFn send_;
    RawSendFn raw_send_;
    LogFn log_;
    LobbyRegistry registry_;
    RateLimiter limiter_;
    RateLimiter heartbeat_limiter_;
    RateLimiter relay_limiter_;
    RateLimiter join_limiter_;  ///< Keyed by lobby id, not IP.
    /// Peers introduced to each other, and when they last relayed.
    std::map<Pair, platform::TimePoint> relay_pairs_;
    MatchmakerStats stats_;
    std::optional<platform::TimePoint> last_stats_log_;
    MatchmakerStats stats_at_last_log_;
};

}  // namespace p2p::matchmaker
