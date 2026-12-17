#pragma once

// The graphical client (PLANNING.md §2.2, ui/): one window with four
// screens, picked from the App's state each frame.
//
//   lobby browser ─► create lobby
//        │
//        ▼
//   connecting (matchmaker, hole punching, relay) ─► room (play, chat,
//   roster, ready, host controls)
//
// Screens draw from the App and return UiActions; main() applies them.
// This header is raylib-free on purpose: only window.cpp includes raylib,
// so nothing else in the project (and no test) depends on it.

#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <vector>

#include "client/log.hpp"
#include "client/ui_action.hpp"
#include "platform/clock.hpp"
#include "transport/endpoint.hpp"

namespace p2p::client {
class App;
}

namespace p2p::client::ui {

/// Recent log lines (chat, joins, errors) for the room's chat panel.
using LogHistory = std::deque<LogLine>;
inline constexpr std::size_t kLogHistory = 200;

class Window {
  public:
    explicit Window(const std::string& title);
    ~Window();
    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;
    Window(Window&&) = delete;
    Window& operator=(Window&&) = delete;

    /// The user closed the window.
    [[nodiscard]] bool close_requested() const;

    /// Draws one frame for `app` (raylib paces it at 60 fps) and returns
    /// what the user asked for.
    [[nodiscard]] std::vector<UiAction> frame(App& app, const transport::Endpoint& endpoint,
                                              const LogHistory& log, platform::TimePoint now);

    /// Arrow keys or WASD as protocol::button bits; 0 while typing.
    [[nodiscard]] std::uint8_t held_buttons() const;

  private:
    struct State;
    std::unique_ptr<State> s_;
};

}  // namespace p2p::client::ui
