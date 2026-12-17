#include "client/client_session.hpp"

#include <utility>
#include <variant>

#include "client/text.hpp"
#include "game/world.hpp"
#include "protocol/codec.hpp"
#include "protocol/send.hpp"

namespace p2p::client {

ClientSession::ClientSession(transport::Endpoint& endpoint, platform::Address host,
                             std::string name, std::uint32_t password_hash, LogSink log)
    : endpoint_{endpoint},
      host_{host},
      name_{std::move(name)},
      password_hash_{password_hash},
      log_{std::move(log)} {}

bool ClientSession::start(platform::TimePoint now) {
    if (!endpoint_.connect(host_, now)) {
        end("could not start connecting to " + host_.to_string(), LogLine::Kind::Error, now);
        return false;
    }
    log(LogLine::Kind::Info, "connecting to " + host_.to_string() + "...");
    return true;
}

void ClientSession::on_event(const transport::Event& event, platform::TimePoint now) {
    if (state_ == State::Ended) {
        return;
    }
    if (const auto* c = std::get_if<transport::event::Connected>(&event); c && c->peer == host_) {
        state_ = State::Joining;
        protocol::send(endpoint_, host_,
                       protocol::ConnectRequest{.name = name_, .password_hash = password_hash_},
                       now);
        return;
    }
    if (const auto* msg = std::get_if<transport::event::Message>(&event);
        msg && msg->from == host_) {
        if (const auto decoded = protocol::decode(msg->type, msg->payload)) {
            on_message(*decoded, now);
        }
        return;
    }
    if (const auto* dc = std::get_if<transport::event::Disconnected>(&event);
        dc && dc->peer == host_) {
        if (host_said_goodbye_) {
            return;  // already reported why
        }
        end("lost connection to host: " + describe(dc->reason), LogLine::Kind::Error, now);
    }
}

void ClientSession::on_message(const protocol::Message& message, platform::TimePoint now) {
    std::visit(
        [this, now](const auto& m) {
            using T = std::decay_t<decltype(m)>;
            if constexpr (std::is_same_v<T, protocol::ConnectAccept>) {
                my_id_ = m.player_id;
                host_id_ = m.host_id;
                state_ = State::Joined;
                log(LogLine::Kind::Info, "joined the lobby");
            } else if constexpr (std::is_same_v<T, protocol::ConnectReject>) {
                end("host rejected us: " + describe(m.reason), LogLine::Kind::Error, now);
            } else if constexpr (std::is_same_v<T, protocol::Chat>) {
                log(LogLine::Kind::Chat, format_chat(m.sender_name, m.text));
            } else if constexpr (std::is_same_v<T, protocol::PlayerJoined>) {
                roster_[m.player_id] = m.name;
                if (m.player_id != my_id_ && state_ == State::Joined) {
                    log(LogLine::Kind::Info,
                        m.name + (m.player_id == host_id_ ? " (host)" : "") + " is here");
                }
            } else if constexpr (std::is_same_v<T, protocol::PlayerLeft>) {
                const auto it = roster_.find(m.player_id);
                if (it != roster_.end()) {
                    log(LogLine::Kind::Info, it->second + " left (" + describe(m.reason) + ")");
                    roster_.erase(it);
                }
            } else if constexpr (std::is_same_v<T, protocol::Snapshot>) {
                interp_.add(m, now);
            } else if constexpr (std::is_same_v<T, protocol::Leave>) {
                host_said_goodbye_ = true;
                end("host left: " + describe(m.reason), LogLine::Kind::Info, now);
            }
        },
        message);
}

bool ClientSession::send_chat(std::string_view text, platform::TimePoint now) {
    if (state_ != State::Joined || !protocol::is_valid_text(text, protocol::kMaxChatText)) {
        return false;
    }
    // Not echoed locally: the host broadcasts the attributed line back,
    // so every player sees chat in the same, host-decided order.
    return protocol::send(endpoint_, host_, protocol::Chat{.text = std::string{text}}, now);
}

void ClientSession::set_buttons(std::uint8_t buttons, platform::TimePoint now) {
    buttons = static_cast<std::uint8_t>(buttons & protocol::button::kAll);
    const bool changed = buttons != buttons_;
    buttons_ = buttons;
    if (changed) {
        send_input(now);
    }
}

void ClientSession::tick(platform::TimePoint now) {
    if (!last_input_ || now - *last_input_ >= game::kInputInterval) {
        send_input(now);
    }
}

void ClientSession::send_input(platform::TimePoint now) {
    if (state_ != State::Joined) {
        return;
    }
    protocol::send(endpoint_, host_, protocol::PlayerInput{.buttons = buttons_}, now);
    last_input_ = now;
}

RoomView ClientSession::room_view(platform::TimePoint now) {
    RoomView view;
    for (const auto& p : interp_.sample(now)) {
        const auto it = roster_.find(p.id);
        view.push_back({.id = p.id,
                        .name = it != roster_.end() ? it->second : "?",
                        .x = p.x,
                        .y = p.y,
                        .is_me = my_id_ == p.id,
                        .is_host = p.id == host_id_});
    }
    return view;
}

void ClientSession::leave(platform::TimePoint now) {
    if (state_ == State::Ended) {
        return;
    }
    protocol::send(endpoint_, host_, protocol::Leave{.reason = protocol::LeaveReason::Quit}, now);
    endpoint_.update(now);  // push the Leave out before hanging up
    endpoint_.disconnect(host_, now);
    state_ = State::Ended;
}

std::vector<std::string> ClientSession::player_names() const {
    std::vector<std::string> names;
    for (const auto& [id, name] : roster_) {
        names.push_back(name + (id == host_id_ ? " (host)" : "") + (id == my_id_ ? " (you)" : ""));
    }
    return names;
}

void ClientSession::end(std::string why, LogLine::Kind kind, platform::TimePoint now) {
    state_ = State::Ended;
    endpoint_.disconnect(host_, now);  // no-op if the connection is already gone
    log(kind, std::move(why));
}

void ClientSession::log(LogLine::Kind kind, std::string text) const {
    if (log_) {
        log_(LogLine{kind, std::move(text)});
    }
}

}  // namespace p2p::client
