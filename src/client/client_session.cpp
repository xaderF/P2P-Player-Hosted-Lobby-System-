#include "client/client_session.hpp"

#include <algorithm>
#include <chrono>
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
                if (m.sender_id == 0) {
                    log(LogLine::Kind::Error, "host: " + m.text);  // a notice, not a player
                } else {
                    log(LogLine::Kind::Chat, format_chat(m.sender_name, m.text));
                }
            } else if constexpr (std::is_same_v<T, protocol::LobbyState>) {
                on_lobby_state(m);
            } else if constexpr (std::is_same_v<T, protocol::PlayerLeft>) {
                // Arrives just before the LOBBY_STATE without them, so the
                // name is still known.
                if (const auto* member = lobby_.find(m.player_id)) {
                    log(LogLine::Kind::Info,
                        m.reason == protocol::LeaveReason::Kicked
                            ? member->name + " was kicked by the host"
                            : member->name + " left (" + describe(m.reason) + ")");
                }
            } else if constexpr (std::is_same_v<T, protocol::Snapshot>) {
                interp_.add(m, now);
                on_snapshot_for_prediction(m, now);
            } else if constexpr (std::is_same_v<T, protocol::Leave>) {
                host_said_goodbye_ = true;
                if (m.reason == protocol::LeaveReason::Kicked) {
                    kicked_ = true;
                    end("you were kicked by the host", LogLine::Kind::Error, now);
                } else {
                    end("host left: " + describe(m.reason), LogLine::Kind::Info, now);
                }
            }
            // PLAYER_JOINED is no longer sent: joins show up in LOBBY_STATE.
        },
        message);
}

void ClientSession::on_lobby_state(const protocol::LobbyState& state) {
    auto next = LobbyModel::from_message(state);
    if (state_ != State::Joined) {
        lobby_ = std::move(next);
        return;
    }
    const bool first = !have_lobby_;
    have_lobby_ = true;

    if (first && my_id_) {
        if (const auto* me = next.find(*my_id_); me != nullptr && me->name != name_) {
            log(LogLine::Kind::Info,
                "the name '" + name_ + "' was taken here; you are '" + me->name + "'");
        }
    }
    for (const auto& m : next.members()) {
        if (m.player_id == my_id_) {
            continue;
        }
        const auto* before = lobby_.find(m.player_id);
        if (first || before == nullptr) {
            log(LogLine::Kind::Info,
                m.name + (m.player_id == next.host_id() ? " (host)" : "") + " is here");
        } else if (before->ready != m.ready && next.phase() == protocol::LobbyPhase::Waiting &&
                   lobby_.phase() == protocol::LobbyPhase::Waiting) {
            log(LogLine::Kind::Info, m.name + (m.ready ? " is ready" : " is no longer ready"));
        }
    }
    if (!first && next.phase() != lobby_.phase()) {
        log(LogLine::Kind::Info, next.playing()
                                     ? "the host started the game: move with the arrow keys"
                                     : "back to the lobby: ready up for the next round");
    } else if (first && next.playing()) {
        log(LogLine::Kind::Info, "a game is in progress: move with the arrow keys");
    }
    if (!first && next.is_private() != lobby_.is_private()) {
        log(LogLine::Kind::Info,
            next.is_private() ? "the lobby is now private" : "the lobby is now public");
    }
    lobby_ = std::move(next);
}

bool ClientSession::set_ready(bool ready, platform::TimePoint now) {
    if (state_ != State::Joined) {
        return false;
    }
    return protocol::send(endpoint_, host_, protocol::SetReady{.ready = ready}, now);
}

bool ClientSession::ready() const {
    const auto* me = my_id_ ? lobby_.find(*my_id_) : nullptr;
    return me != nullptr && me->ready;
}

std::string ClientSession::my_name() const {
    const auto* me = my_id_ ? lobby_.find(*my_id_) : nullptr;
    return me != nullptr ? me->name : name_;
}

ClientSession::ChatResult ClientSession::send_chat(std::string_view text, platform::TimePoint now) {
    if (state_ != State::Joined) {
        return ChatResult::NotJoined;
    }
    if (!protocol::is_valid_text(text, protocol::kMaxChatText)) {
        return ChatResult::Invalid;
    }
    if (!chat_budget_) {
        chat_budget_.emplace(kClientChatLimit, now);
    }
    if (!chat_budget_->try_spend(now)) {
        return ChatResult::TooFast;
    }
    // Not echoed locally: the host broadcasts the attributed line back,
    // so every player sees chat in the same, host-decided order.
    return protocol::send(endpoint_, host_, protocol::Chat{.text = std::string{text}}, now)
               ? ChatResult::Sent
               : ChatResult::NotJoined;
}

void ClientSession::set_buttons(std::uint8_t buttons, platform::TimePoint now) {
    buttons = static_cast<std::uint8_t>(buttons & protocol::button::kAll);
    predictor_.advance(buttons_, lobby_.playing(), now);  // up to now with the old buttons
    const bool changed = buttons != buttons_;
    buttons_ = buttons;
    if (changed) {
        send_input(now);
        input_repeats_left_ = game::kInputChangeRepeats;
        next_input_repeat_ = now + game::kInputRepeatGap;
    }
}

void ClientSession::on_snapshot_for_prediction(const protocol::Snapshot& snapshot,
                                               platform::TimePoint now) {
    if (!my_id_ || (last_snapshot_tick_ && snapshot.tick <= *last_snapshot_tick_)) {
        return;  // late and out of order: older than what we already used
    }
    last_snapshot_tick_ = snapshot.tick;
    const auto it =
        std::ranges::find(snapshot.players, *my_id_, &protocol::SnapshotPlayer::player_id);
    if (it == snapshot.players.end()) {
        return;
    }
    predictor_.advance(buttons_, lobby_.playing(), now);
    predictor_.on_authoritative(game::dequantize(it->x), game::dequantize(it->y), now,
                                prediction_settle_time());
}

platform::Duration ClientSession::prediction_settle_time() const {
    // A key change takes a one-way trip to reach the host and at most one
    // host tick to apply; the next snapshot can be up to one snapshot
    // interval later, and takes another one-way trip back. Use the RTT's
    // upper bound (as for resends) for the round trip, plus a tick margin.
    const auto* conn = endpoint_.connection(host_);
    const platform::Duration rtt = conn != nullptr
                                       ? conn->rtt() + (4 * conn->rtt_deviation())
                                       : platform::Duration{std::chrono::milliseconds{500}};
    return rtt + (game::kTickDuration * (game::kTicksPerSnapshot + 2));
}

void ClientSession::tick(platform::TimePoint now) {
    predictor_.advance(buttons_, lobby_.playing(), now);
    if (input_repeats_left_ > 0 && now >= next_input_repeat_) {
        send_input(now);
        --input_repeats_left_;
        next_input_repeat_ = now + game::kInputRepeatGap;
        return;
    }
    if (!last_input_ || now - *last_input_ >= game::kInputInterval) {
        send_input(now);
    }
}

platform::TimePoint ClientSession::next_deadline() const noexcept {
    if (state_ != State::Joined) {
        return platform::TimePoint::max();
    }
    if (input_repeats_left_ > 0) {
        return next_input_repeat_;
    }
    return last_input_ ? *last_input_ + game::kInputInterval : platform::TimePoint::min();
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
    predictor_.advance(buttons_, lobby_.playing(), now);
    for (const auto& p : interp_.sample(now)) {
        const auto* member = lobby_.find(p.id);
        // Our own square where we predict it (now), everyone else where
        // the host had them a moment ago (interpolated).
        const bool predicted = my_id_ == p.id && predictor_.active();
        view.push_back({.id = p.id,
                        .name = member != nullptr ? member->name : "?",
                        .x = predicted ? predictor_.x() : p.x,
                        .y = predicted ? predictor_.y() : p.y,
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
    for (const auto& m : lobby_.members()) {
        names.push_back(m.name + (m.player_id == lobby_.host_id() ? " (host)" : "") +
                        (m.ready && !lobby_.playing() ? " (ready)" : "") +
                        (m.player_id == my_id_ ? " (you)" : ""));
    }
    return names;
}

void ClientSession::end(std::string why, LogLine::Kind kind, platform::TimePoint now) {
    state_ = State::Ended;
    end_reason_ = why;
    end_kind_ = kind;
    endpoint_.disconnect(host_, now);  // no-op if the connection is already gone
    log(kind, std::move(why));
}

void ClientSession::log(LogLine::Kind kind, std::string text) const {
    if (log_) {
        log_(LogLine{kind, std::move(text)});
    }
}

}  // namespace p2p::client
