#include "game/simulation.hpp"

#include <algorithm>
#include <cmath>

#include "game/world.hpp"

namespace p2p::game {

PlayerState* WorldState::find(std::uint8_t id) noexcept {
    const auto it = std::ranges::find(players, id, &PlayerState::id);
    return it == players.end() ? nullptr : &*it;
}

const PlayerState* WorldState::find(std::uint8_t id) const noexcept {
    const auto it = std::ranges::find(players, id, &PlayerState::id);
    return it == players.end() ? nullptr : &*it;
}

PlayerState spawn(std::uint8_t id) {
    constexpr float kMargin = 48.0F;
    constexpr float kRight = kRoomWidth - kMargin - kSquareSize;
    constexpr float kBottom = kRoomHeight - kMargin - kSquareSize;
    switch ((id - 1) % 4) {
        case 0:
            return {.id = id, .x = kMargin, .y = kMargin};
        case 1:
            return {.id = id, .x = kRight, .y = kBottom};
        case 2:
            return {.id = id, .x = kRight, .y = kMargin};
        default:
            return {.id = id, .x = kMargin, .y = kBottom};
    }
}

void add_player(WorldState& world, std::uint8_t id) {
    if (world.find(id) != nullptr) {
        return;
    }
    world.players.push_back(spawn(id));
    std::ranges::sort(world.players, {}, &PlayerState::id);
}

void remove_player(WorldState& world, std::uint8_t id) {
    std::erase_if(world.players, [id](const PlayerState& p) { return p.id == id; });
}

WorldState step(const WorldState& world, float dt) {
    namespace button = protocol::button;
    WorldState next = world;
    ++next.tick;
    for (PlayerState& p : next.players) {
        float dx = 0.0F;
        float dy = 0.0F;
        if ((p.buttons & button::kLeft) != 0) dx -= 1.0F;
        if ((p.buttons & button::kRight) != 0) dx += 1.0F;
        if ((p.buttons & button::kUp) != 0) dy -= 1.0F;
        if ((p.buttons & button::kDown) != 0) dy += 1.0F;
        const float length = std::sqrt((dx * dx) + (dy * dy));
        if (length > 0.0F) {
            p.x += dx / length * kSpeed * dt;
            p.y += dy / length * kSpeed * dt;
        }
        p.x = std::clamp(p.x, 0.0F, kRoomWidth - kSquareSize);
        p.y = std::clamp(p.y, 0.0F, kRoomHeight - kSquareSize);
    }
    return next;
}

protocol::Snapshot to_snapshot(const WorldState& world) {
    protocol::Snapshot snap{.tick = world.tick, .players = {}};
    for (const PlayerState& p : world.players) {
        snap.players.push_back({.player_id = p.id, .x = quantize(p.x), .y = quantize(p.y)});
    }
    return snap;
}

}  // namespace p2p::game
