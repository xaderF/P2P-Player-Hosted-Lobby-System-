#include "client/ui_action.hpp"

#include <type_traits>

#include "client/app.hpp"

namespace p2p::client {

void apply(App& app, const UiAction& a, platform::TimePoint now) {
    std::visit(
        [&](const auto& x) {
            using T = std::decay_t<decltype(x)>;
            if constexpr (std::is_same_v<T, action::Refresh>) {
                app.list(x.search, now, /*announce=*/false);
            } else if constexpr (std::is_same_v<T, action::Join>) {
                app.clear_notice();
                app.join(x.lobby_id, x.password, now);
            } else if constexpr (std::is_same_v<T, action::Create>) {
                app.clear_notice();
                app.create(x.name, x.password, x.max_players, now);
            } else if constexpr (std::is_same_v<T, action::Leave>) {
                app.leave(now);
            } else if constexpr (std::is_same_v<T, action::Say>) {
                if (!x.text.empty() && x.text.front() == '/') {
                    app.handle_line(x.text, now);  // commands work in the chat box too
                } else {
                    app.say(x.text, now);
                }
            } else if constexpr (std::is_same_v<T, action::Rename>) {
                app.set_name(x.name);
            } else if constexpr (std::is_same_v<T, action::ToggleReady>) {
                app.toggle_ready(now);
            } else if constexpr (std::is_same_v<T, action::Kick>) {
                app.kick(x.name, now);
            } else if constexpr (std::is_same_v<T, action::SetPrivate>) {
                app.set_private(x.on, now);
            } else if constexpr (std::is_same_v<T, action::Start>) {
                app.start_game(now);
            } else if constexpr (std::is_same_v<T, action::Reset>) {
                app.reset_game(now);
            } else if constexpr (std::is_same_v<T, action::DismissNotice>) {
                app.clear_notice();
            }
        },
        a);
}

}  // namespace p2p::client
