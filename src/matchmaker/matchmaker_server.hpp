#pragma once

// The matchmaker's request handling, with no I/O: feed it decoded-from-the-
// wire packets and the time, and it answers through a SendFn. main.cpp wires
// it to a real socket; tests wire it to an in-memory network.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string_view>

#include "matchmaker/lobby_registry.hpp"
#include "matchmaker/rate_limiter.hpp"
#include "platform/address.hpp"
#include "platform/clock.hpp"
#include "protocol/messages.hpp"

namespace p2p::matchmaker {

struct MatchmakerConfig {
    platform::Duration lobby_ttl = std::chrono::seconds{15};
    std::size_t max_lobbies = 1000;
    RateLimiterConfig rate{};
};

struct MatchmakerStats {
    std::uint64_t requests = 0;
    std::uint64_t rate_limited = 0;
    std::uint64_t invalid = 0;
};

class MatchmakerServer {
  public:
    using SendFn = std::function<void(const platform::Address&, const protocol::Message&)>;
    using LogFn = std::function<void(std::string_view)>;

    MatchmakerServer(MatchmakerConfig config, SendFn send, LogFn log, std::uint32_t seed);

    /// Handles one connectionless packet from `from`.
    void handle(const platform::Address& from, std::uint8_t type,
                std::span<const std::byte> payload, platform::TimePoint now);

    /// Expires silent lobbies and prunes rate-limit state. Call about once a second.
    void sweep(platform::TimePoint now);

    [[nodiscard]] const LobbyRegistry& lobbies() const noexcept { return registry_; }
    [[nodiscard]] const MatchmakerStats& stats() const noexcept { return stats_; }

  private:
    void on(const platform::Address& from, const protocol::CreateLobby& m, platform::TimePoint now);
    void on(const platform::Address& from, const protocol::ListLobbies& m);
    void on(const platform::Address& from, const protocol::JoinLobby& m);
    void on(const platform::Address& from, const protocol::MmHeartbeat& m, platform::TimePoint now);
    void on(const platform::Address& from, const protocol::CloseLobby& m);

    void error(const platform::Address& to, std::uint16_t request_id, protocol::MmErrorCode code);
    void log(const std::string& line) const;

    MatchmakerConfig config_;
    SendFn send_;
    LogFn log_;
    LobbyRegistry registry_;
    RateLimiter limiter_;
    MatchmakerStats stats_;
};

}  // namespace p2p::matchmaker
