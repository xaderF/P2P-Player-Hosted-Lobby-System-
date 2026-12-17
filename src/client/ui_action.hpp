#pragma once

// What the raylib screens ask for (PLANNING.md §2.2, ui/). The screens
// only draw and return these; apply() turns them into App calls. This file
// is raylib-free and lives in the client library, so the UI's behaviour
// is tested without a window (tests/client/lobby_features_test.cpp).

#include <cstdint>
#include <string>
#include <variant>

#include "platform/clock.hpp"

namespace p2p::client {

class App;

namespace action {
struct Refresh {
    std::string search;
};
struct Join {
    std::uint32_t lobby_id = 0;
    std::string password;
};
struct Create {
    std::string name;
    std::string password;
    std::uint8_t max_players = 4;
};
struct Leave {};
struct Say {
    std::string text;
};
struct Rename {
    std::string name;
};
struct ToggleReady {};
struct Kick {
    std::string name;
};
struct SetPrivate {
    bool on = false;
};
struct Start {};
struct Reset {};
struct DismissNotice {};
}  // namespace action

using UiAction =
    std::variant<action::Refresh, action::Join, action::Create, action::Leave, action::Say,
                 action::Rename, action::ToggleReady, action::Kick, action::SetPrivate,
                 action::Start, action::Reset, action::DismissNotice>;

/// Performs `a` on the app. Refresh is quiet (the browser reads lobbies());
/// everything else reports through the log like the matching /command.
void apply(App& app, const UiAction& a, platform::TimePoint now);

}  // namespace p2p::client
