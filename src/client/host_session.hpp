#pragma once

// The authoritative side of a lobby: admits players, assigns ids, and is the
// single source of truth for chat (clients send text; the host attributes it
// and broadcasts it to everyone, so all players see the same order).

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "client/log.hpp"
#include "client/room_view.hpp"
#include "game/simulation.hpp"
#include "platform/address.hpp"
#include "platform/clock.hpp"
#include "protocol/messages.hpp"
#include "transport/endpoint.hpp"

namespace p2p::client {

class HostSession {
  public:
    static constexpr std::uint8_t kHostId = 1;

    HostSession(transport::Endpoint& endpoint, std::string host_name, std::uint8_t max_players,
                std::uint32_t password_hash, LogSink log);

    /// Handles connection events. RawPackets (matchmaker traffic) are ignored.
    void on_event(const transport::Event& event, platform::TimePoint now);

    /// How long a new connection may take to send CONNECT_REQUEST before
    /// it is dropped, so a silent peer can't hold a connection slot.
    static constexpr auto kJoinDeadline = std::chrono::seconds{5};

    /// Runs the 60 Hz simulation (catching up on missed ticks, within
    /// reason), broadcasts a snapshot every kTicksPerSnapshot ticks, and
    /// closes connections that were rejected or never asked to join.
    void tick(platform::TimePoint now);

    /// The host's own held buttons (it plays too).
    void set_local_buttons(std::uint8_t buttons) noexcept;

    [[nodiscard]] const game::WorldState& world() const noexcept { return world_; }
    /// Authoritative positions: the host draws the true state, no delay.
    [[nodiscard]] RoomView room_view() const;
    [[nodiscard]] std::uint64_t invalid_inputs() const noexcept { return invalid_inputs_; }
    /// Addresses of admitted players (for /stats).
    [[nodiscard]] std::vector<std::pair<std::string, platform::Address>> player_addresses() const;

    /// The host's own chat line.
    bool send_chat(std::string_view text, platform::TimePoint now);

    /// Tells every client the host is leaving, flushes, and disconnects them.
    void close(platform::TimePoint now);

    void set_password_hash(std::uint32_t hash) noexcept { password_hash_ = hash; }
    [[nodiscard]] std::uint32_t password_hash() const noexcept { return password_hash_; }

    /// Players in the lobby, host included.
    [[nodiscard]] std::uint8_t player_count() const noexcept;
    /// Names sorted by player id, host first. `annotate`, if given, adds a
    /// suffix per remote player from its address (e.g. " [relayed]").
    [[nodiscard]] std::vector<std::string> player_names(
        const std::function<std::string(const platform::Address&)>& annotate = {}) const;

  private:
    struct Player {
        std::uint8_t id = 0;
        std::string name;
    };

    void on_message(const platform::Address& from, const protocol::Message& message,
                    platform::TimePoint now);
    void on_connect_request(const platform::Address& from, const protocol::ConnectRequest& req,
                            platform::TimePoint now);
    void remove_player(const platform::Address& addr, protocol::LeaveReason reason,
                       platform::TimePoint now);
    void reject(const platform::Address& to, protocol::RejectReason reason,
                platform::TimePoint now);
    [[nodiscard]] std::optional<std::uint8_t> free_id() const;

    template <typename T>
    void broadcast(const T& message, platform::TimePoint now);

    void log(LogLine::Kind kind, std::string text) const;

    transport::Endpoint& endpoint_;
    std::string host_name_;
    std::uint8_t max_players_;
    std::uint32_t password_hash_;
    LogSink log_;

    /// Admitted players, by address. The host itself is not in here.
    std::unordered_map<platform::Address, Player> players_;
    /// Rejected connections and when to drop them if they don't hang up.
    std::map<platform::Address, platform::TimePoint> rejected_;
    /// Connected but not yet asked to join, and when to give up on them.
    std::map<platform::Address, platform::TimePoint> unadmitted_;

    game::WorldState world_;
    std::optional<platform::TimePoint> next_tick_;
    std::uint64_t invalid_inputs_ = 0;
};

}  // namespace p2p::client
