#pragma once

// The pure step function (PLANNING.md §2.1): no I/O, no clock, so it is
// deterministic and trivially testable. The host is the only one that runs
// it; clients only draw what the host's snapshots say.

#include <cstdint>
#include <vector>

#include "protocol/messages.hpp"

namespace p2p::game {

struct PlayerState {
    std::uint8_t id = 0;
    float x = 0.0F;
    float y = 0.0F;
    std::uint8_t buttons = 0;  ///< protocol::button bits currently held.
    friend bool operator==(const PlayerState&, const PlayerState&) = default;
};

struct WorldState {
    std::uint32_t tick = 0;
    std::vector<PlayerState> players;  ///< Sorted by id.

    [[nodiscard]] PlayerState* find(std::uint8_t id) noexcept;
    [[nodiscard]] const PlayerState* find(std::uint8_t id) const noexcept;
    friend bool operator==(const WorldState&, const WorldState&) = default;
};

/// Where player `id` appears: one corner each, so nobody spawns on top of
/// anyone else.
[[nodiscard]] PlayerState spawn(std::uint8_t id);

/// Adds a player at its spawn point (no-op if already present).
void add_player(WorldState& world, std::uint8_t id);
void remove_player(WorldState& world, std::uint8_t id);

/// Advances the world by one tick of `dt` seconds using each player's held
/// buttons. Opposite directions cancel; diagonals move at kSpeed, not
/// kSpeed × √2; squares stay inside the room.
[[nodiscard]] WorldState step(const WorldState& world, float dt);

/// The snapshot the host broadcasts for `world`.
[[nodiscard]] protocol::Snapshot to_snapshot(const WorldState& world);

}  // namespace p2p::game
