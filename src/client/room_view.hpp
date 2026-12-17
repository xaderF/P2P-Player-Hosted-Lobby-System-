#pragma once

// What the room screen (or /where) shows: one entry per player, already
// resolved to a name and a position to draw. Both sessions produce it, so
// the UI never needs to know whether we are the host.

#include <cstdint>
#include <string>
#include <vector>

namespace p2p::client {

struct RoomPlayer {
    std::uint8_t id = 0;
    std::string name;
    float x = 0.0F;
    float y = 0.0F;
    bool is_me = false;
    bool is_host = false;
};

using RoomView = std::vector<RoomPlayer>;

}  // namespace p2p::client
