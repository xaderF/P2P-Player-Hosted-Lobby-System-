#pragma once

// The authoritative side of a lobby (PLANNING.md §2.2). It admits players
// and gives them unique names, owns the true LobbyModel and WorldState,
// validates everything clients send, and broadcasts the results: chat in
// one host-decided order, LOBBY_STATE on every roster change, and
// snapshots at 20 Hz.
//
// Host-only actions (kick, privacy, start/reset) are methods here, called
// by the host's own App. No message can trigger them, so a client cannot
// forge them.

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "client/chat_budget.hpp"
#include "client/lobby_model.hpp"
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
                std::uint32_t password_hash, LogSink log, ChatLimit chat_limit = kHostChatLimit);

    /// Handles connection events. RawPackets (matchmaker traffic) are ignored.
    void on_event(const transport::Event& event, platform::TimePoint now);

    /// How long a new connection may take to send CONNECT_REQUEST before
    /// it is dropped, so a silent peer can't hold a connection slot.
    static constexpr auto kJoinDeadline = std::chrono::seconds{5};

    /// How long a kick keeps the player's IP out. By IP, not address: a new
    /// port (rejoining through the matchmaker) mustn't be enough to get back
    /// in. Not forever: other people can share the IP (a home NAT, a mobile
    /// carrier's CGNAT), and they shouldn't be locked out for the lobby's
    /// whole life.
    static constexpr auto kBanDuration = std::chrono::minutes{10};

    /// Runs the 60 Hz simulation (catching up on missed ticks, within
    /// reason), broadcasts a snapshot every kTicksPerSnapshot ticks, and
    /// closes connections that were rejected, kicked, or never asked to join.
    void tick(platform::TimePoint now);
    /// When tick() is next due: the next simulation step.
    [[nodiscard]] platform::TimePoint next_deadline() const noexcept {
        return next_tick_ ? *next_tick_ : platform::TimePoint::min();
    }

    /// The host's own held buttons (it plays too).
    void set_local_buttons(std::uint8_t buttons) noexcept;

    // --- Host-only actions. Each returns an error for the user, or nullopt.

    /// Removes a player (by name, case-insensitive) and refuses its address
    /// for the rest of this lobby's life.
    std::optional<std::string> kick(std::string_view name, platform::TimePoint now);
    /// Private lobbies are not listed by the matchmaker (App passes it on),
    /// but can still be joined by id.
    void set_private(bool is_private, platform::TimePoint now);
    /// Waiting → Playing once everyone else is ready. Everyone respawns.
    std::optional<std::string> start(platform::TimePoint now);
    /// Playing → Waiting; everyone respawns and is unready again.
    std::optional<std::string> reset(platform::TimePoint now);

    /// The host's own chat line.
    bool send_chat(std::string_view text, platform::TimePoint now);

    /// Tells every client the host is leaving, flushes, and disconnects them.
    void close(platform::TimePoint now);

    void set_password_hash(std::uint32_t hash) noexcept { password_hash_ = hash; }
    [[nodiscard]] std::uint32_t password_hash() const noexcept { return password_hash_; }

    [[nodiscard]] const LobbyModel& lobby() const noexcept { return lobby_; }
    [[nodiscard]] const game::WorldState& world() const noexcept { return world_; }
    /// Authoritative positions: the host draws the true state, no delay.
    [[nodiscard]] RoomView room_view() const;
    /// Addresses of admitted players (for /stats).
    [[nodiscard]] std::vector<std::pair<std::string, platform::Address>> player_addresses() const;
    [[nodiscard]] std::optional<platform::Address> address_of(std::uint8_t id) const;
    [[nodiscard]] bool is_player(const platform::Address& addr) const {
        return players_.contains(addr);
    }

    /// Players in the lobby, host included.
    [[nodiscard]] std::uint8_t player_count() const noexcept;
    /// Names sorted by player id, host first. `annotate`, if given, adds a
    /// suffix per remote player from its address (e.g. " [relayed]").
    [[nodiscard]] std::vector<std::string> player_names(
        const std::function<std::string(const platform::Address&)>& annotate = {}) const;

    struct Counters {
        std::uint64_t invalid_inputs = 0;    ///< Unknown button bits.
        std::uint64_t invalid_commands = 0;  ///< E.g. SET_READY while playing.
        std::uint64_t chat_dropped = 0;      ///< Over the per-player chat budget.
        std::uint64_t banned_rejected = 0;   ///< Kicked addresses trying again.
    };
    [[nodiscard]] const Counters& counters() const noexcept { return counters_; }

  private:
    struct Player {
        std::uint8_t id = 0;
        ChatBudget chat;
        std::optional<platform::TimePoint> last_slow_down{};
    };

    void on_message(const platform::Address& from, const protocol::Message& message,
                    platform::TimePoint now);
    void on_connect_request(const platform::Address& from, const protocol::ConnectRequest& req,
                            platform::TimePoint now);
    void on_chat(const platform::Address& from, Player& sender, const protocol::Chat& chat,
                 platform::TimePoint now);
    void remove_player(const platform::Address& addr, protocol::LeaveReason reason,
                       platform::TimePoint now);
    void reject(const platform::Address& to, protocol::RejectReason reason,
                platform::TimePoint now);
    /// Hang up on `addr` after a short grace, so it can read our last word.
    void hang_up_later(const platform::Address& addr, platform::TimePoint now);
    [[nodiscard]] std::optional<std::uint8_t> free_id() const;
    [[nodiscard]] std::string name_of(std::uint8_t id) const;
    /// Everyone back to their corner, standing still.
    void respawn_all();
    void broadcast_state(platform::TimePoint now);

    template <typename T>
    void broadcast(const T& message, platform::TimePoint now);

    void log(LogLine::Kind kind, std::string text) const;

    transport::Endpoint& endpoint_;
    std::uint32_t password_hash_;
    LogSink log_;
    ChatLimit chat_limit_;

    LobbyModel lobby_;
    /// Admitted players, by address. The host itself is not in here.
    std::unordered_map<platform::Address, Player> players_;
    /// Rejected or kicked connections, and when to hang up on them.
    std::map<platform::Address, platform::TimePoint> closing_;
    /// Connected but not yet asked to join, and when to give up on them.
    std::map<platform::Address, platform::TimePoint> unadmitted_;
    /// Kicked IPs, and when their ban ends (kBanDuration).
    std::unordered_map<std::uint32_t, platform::TimePoint> banned_until_;

    game::WorldState world_;
    std::optional<platform::TimePoint> next_tick_;
    Counters counters_;
};

}  // namespace p2p::client
