#pragma once

// The graphical client's window (PLANNING.md §2.2, ui/). This header is
// raylib-free on purpose: only window.cpp includes raylib, so nothing else
// in the project (and no test) ever depends on it.

#include <cstdint>
#include <string>

#include "client/room_view.hpp"

namespace p2p::client::ui {

/// What the status bar shows under the room.
struct Status {
    std::string title;   ///< e.g. "alice · hosting 'friday'"
    std::string detail;  ///< e.g. "rtt 42 ms · relayed"
    bool in_room = false;
};

/// Opens the window (room size plus a status bar). raylib paces frames at
/// 60 fps, so the main loop polls the socket without blocking.
void open_window(const std::string& title);
void close_window();

/// True once the user closed the window (or pressed Esc).
[[nodiscard]] bool close_requested();

/// Arrow keys or WASD, as protocol::button bits.
[[nodiscard]] std::uint8_t held_buttons();

/// Draws one frame: the room with every square, then the status bar.
void draw_frame(const RoomView& room, const Status& status);

}  // namespace p2p::client::ui
