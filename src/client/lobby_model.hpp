#pragma once

// The lobby as everyone sees it (PLANNING.md §2.2): who is in it, who is
// ready, who hosts, whether it is private, and whether the game is on.
// The host owns the true copy and broadcasts it whole as LOBBY_STATE;
// clients replace theirs with every LOBBY_STATE they receive. Pure data
// plus the rules about it, so it is unit-tested without a network.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "protocol/messages.hpp"

namespace p2p::client {

class LobbyModel {
  public:
    using Member = protocol::LobbyMember;
    using Phase = protocol::LobbyPhase;

    LobbyModel() = default;
    LobbyModel(std::uint8_t host_id, std::string host_name, std::uint8_t max_players);

    /// A client's copy, from the host's broadcast.
    [[nodiscard]] static LobbyModel from_message(const protocol::LobbyState& state);
    [[nodiscard]] protocol::LobbyState to_message() const;

    /// Adds a member (kept sorted by id). False if the id is taken or the
    /// lobby is full.
    bool add(std::uint8_t id, std::string name);
    bool remove(std::uint8_t id);

    [[nodiscard]] const Member* find(std::uint8_t id) const;
    /// Case-insensitive, exact.
    [[nodiscard]] const Member* find_by_name(std::string_view name) const;

    /// `wanted` if nobody has that name yet (ignoring case), else the
    /// first free of "wanted#2", "wanted#3", ..., shortened so the result
    /// still fits kMaxPlayerName. Nobody can take the host's name or pose
    /// as another player.
    [[nodiscard]] std::string unique_name(std::string_view wanted) const;

    /// Only while Waiting, and never for the host (who starts the game
    /// instead). False if nothing changed or it isn't allowed.
    bool set_ready(std::uint8_t id, bool ready);

    /// Every member except the host is ready. True when the host is alone.
    [[nodiscard]] bool all_ready() const;
    [[nodiscard]] bool can_start() const { return phase_ == Phase::Waiting && all_ready(); }

    /// Waiting → Playing (if can_start()).
    bool start();
    /// Playing → Waiting, and everyone is unready again.
    bool reset();

    void set_private(bool is_private) noexcept { private_ = is_private; }

    [[nodiscard]] std::uint8_t host_id() const noexcept { return host_id_; }
    [[nodiscard]] std::uint8_t max_players() const noexcept { return max_players_; }
    [[nodiscard]] bool is_private() const noexcept { return private_; }
    [[nodiscard]] Phase phase() const noexcept { return phase_; }
    [[nodiscard]] bool playing() const noexcept { return phase_ == Phase::Playing; }
    [[nodiscard]] const std::vector<Member>& members() const noexcept { return members_; }
    [[nodiscard]] std::size_t size() const noexcept { return members_.size(); }
    [[nodiscard]] bool full() const noexcept { return members_.size() >= max_players_; }

    friend bool operator==(const LobbyModel&, const LobbyModel&) = default;

  private:
    Member* find_mutable(std::uint8_t id);

    std::uint8_t host_id_ = 0;
    std::uint8_t max_players_ = protocol::kMaxPlayers;
    bool private_ = false;
    Phase phase_ = Phase::Waiting;
    std::vector<Member> members_;  ///< Sorted by id.
};

}  // namespace p2p::client
