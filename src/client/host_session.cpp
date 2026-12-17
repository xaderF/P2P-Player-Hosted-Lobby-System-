#include "client/host_session.hpp"

#include <algorithm>
#include <utility>
#include <variant>

#include "client/text.hpp"
#include "game/world.hpp"
#include "protocol/codec.hpp"
#include "protocol/send.hpp"

namespace p2p::client {

namespace {

/// How long a rejected peer gets to read the rejection and hang up.
constexpr auto kRejectGrace = std::chrono::seconds{1};

}  // namespace

HostSession::HostSession(transport::Endpoint& endpoint, std::string host_name,
                         std::uint8_t max_players, std::uint32_t password_hash, LogSink log)
    : endpoint_{endpoint},
      host_name_{std::move(host_name)},
      max_players_{max_players},
      password_hash_{password_hash},
      log_{std::move(log)} {
    game::add_player(world_, kHostId);
}

void HostSession::on_event(const transport::Event& event, platform::TimePoint now) {
    if (const auto* msg = std::get_if<transport::event::Message>(&event)) {
        const auto decoded = protocol::decode(msg->type, msg->payload);
        if (decoded) {
            on_message(msg->from, *decoded, now);
        }
        return;
    }
    if (const auto* c = std::get_if<transport::event::Connected>(&event)) {
        // Nothing to do until the peer introduces itself with
        // ConnectRequest, but don't wait forever.
        unadmitted_[c->peer] = now + kJoinDeadline;
        return;
    }
    if (const auto* dc = std::get_if<transport::event::Disconnected>(&event)) {
        rejected_.erase(dc->peer);
        unadmitted_.erase(dc->peer);
        // Replaced: the player's process restarted on the same address, so
        // the old instance is gone without a goodbye, like a timeout.
        const auto reason = dc->reason == transport::CloseReason::Timeout ||
                                    dc->reason == transport::CloseReason::Replaced
                                ? protocol::LeaveReason::TimedOut
                                : protocol::LeaveReason::Quit;
        remove_player(dc->peer, reason, now);
    }
}

void HostSession::on_message(const platform::Address& from, const protocol::Message& message,
                             platform::TimePoint now) {
    if (const auto* req = std::get_if<protocol::ConnectRequest>(&message)) {
        on_connect_request(from, *req, now);
        return;
    }

    const auto it = players_.find(from);
    if (it == players_.end()) {
        return;  // only admitted players may do anything else
    }
    const Player& sender = it->second;

    if (const auto* chat = std::get_if<protocol::Chat>(&message)) {
        // Attribute the line ourselves: whatever sender the client claimed
        // is ignored.
        const protocol::Chat line{
            .sender_id = sender.id, .sender_name = sender.name, .text = chat->text};
        broadcast(line, now);
        log(LogLine::Kind::Chat, format_chat(sender.name, chat->text));
    } else if (const auto* input = std::get_if<protocol::PlayerInput>(&message)) {
        // Validate: only real buttons. (Only admitted players get here, and
        // only for their own square: the sender is who the transport says.)
        if ((input->buttons & ~protocol::button::kAll) != 0) {
            ++invalid_inputs_;
            return;
        }
        if (auto* p = world_.find(sender.id)) {
            p->buttons = input->buttons;
        }
    } else if (const auto* leave = std::get_if<protocol::Leave>(&message)) {
        remove_player(from, leave->reason, now);
        endpoint_.disconnect(from, now);
    }
}

void HostSession::on_connect_request(const platform::Address& from,
                                     const protocol::ConnectRequest& req, platform::TimePoint now) {
    if (players_.contains(from) || rejected_.contains(from)) {
        return;  // duplicate request
    }
    unadmitted_.erase(from);
    if (req.version != protocol::kProtocolVersion) {
        reject(from, protocol::RejectReason::VersionMismatch, now);
        return;
    }
    if (req.password_hash != password_hash_) {
        reject(from, protocol::RejectReason::WrongPassword, now);
        return;
    }
    const auto id = free_id();
    if (!id) {
        reject(from, protocol::RejectReason::LobbyFull, now);
        return;
    }

    // Welcome the newcomer, show them who is already here, then tell
    // everyone else about them.
    protocol::send(endpoint_, from, protocol::ConnectAccept{.player_id = *id, .host_id = kHostId},
                   now);
    protocol::send(endpoint_, from,
                   protocol::PlayerJoined{.player_id = kHostId, .name = host_name_}, now);
    for (const auto& [addr, player] : players_) {
        protocol::send(endpoint_, from,
                       protocol::PlayerJoined{.player_id = player.id, .name = player.name}, now);
    }
    const protocol::PlayerJoined joined{.player_id = *id, .name = req.name};
    broadcast(joined, now);

    players_.emplace(from, Player{.id = *id, .name = req.name});
    game::add_player(world_, *id);
    protocol::send(endpoint_, from, joined, now);  // they see their own join too
    log(LogLine::Kind::Info, req.name + " joined (" + from.to_string() + ")");
}

void HostSession::remove_player(const platform::Address& addr, protocol::LeaveReason reason,
                                platform::TimePoint now) {
    const auto it = players_.find(addr);
    if (it == players_.end()) {
        return;
    }
    const Player player = it->second;
    players_.erase(it);
    game::remove_player(world_, player.id);
    broadcast(protocol::PlayerLeft{.player_id = player.id, .reason = reason}, now);
    log(LogLine::Kind::Info, player.name + " left (" + describe(reason) + ")");
}

void HostSession::reject(const platform::Address& to, protocol::RejectReason reason,
                         platform::TimePoint now) {
    protocol::send(endpoint_, to, protocol::ConnectReject{.reason = reason}, now);
    rejected_[to] = now + kRejectGrace;
    log(LogLine::Kind::Info, "rejected " + to.to_string() + " (" + describe(reason) + ")");
}

void HostSession::set_local_buttons(std::uint8_t buttons) noexcept {
    if (auto* p = world_.find(kHostId)) {
        p->buttons = static_cast<std::uint8_t>(buttons & protocol::button::kAll);
    }
}

RoomView HostSession::room_view() const {
    RoomView view;
    for (const auto& p : world_.players) {
        std::string name = p.id == kHostId ? host_name_ : "?";
        for (const auto& [addr, player] : players_) {
            if (player.id == p.id) {
                name = player.name;
            }
        }
        view.push_back({.id = p.id,
                        .name = std::move(name),
                        .x = p.x,
                        .y = p.y,
                        .is_me = p.id == kHostId,
                        .is_host = p.id == kHostId});
    }
    return view;
}

std::vector<std::pair<std::string, platform::Address>> HostSession::player_addresses() const {
    std::vector<std::pair<std::string, platform::Address>> out;
    for (const auto& [addr, player] : players_) {
        out.emplace_back(player.name, addr);
    }
    return out;
}

void HostSession::tick(platform::TimePoint now) {
    // Fixed-step simulation. If we fell far behind (the process was
    // stopped, or the machine stalled), skip ahead instead of fast-
    // forwarding: a burst of catch-up ticks would teleport everyone.
    constexpr int kMaxCatchUp = 5;
    if (!next_tick_) {
        next_tick_ = now;
    }
    int steps = 0;
    while (now >= *next_tick_ && steps < kMaxCatchUp) {
        world_ = game::step(world_, game::kTickSeconds);
        *next_tick_ += game::kTickDuration;
        ++steps;
        if (world_.tick % game::kTicksPerSnapshot == 0) {
            broadcast(game::to_snapshot(world_), now);
        }
    }
    if (now >= *next_tick_) {
        next_tick_ = now + game::kTickDuration;
    }

    for (auto it = rejected_.begin(); it != rejected_.end();) {
        if (now >= it->second) {
            endpoint_.disconnect(it->first, now);
            it = rejected_.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = unadmitted_.begin(); it != unadmitted_.end();) {
        if (now >= it->second) {
            log(LogLine::Kind::Info,
                "dropped " + it->first.to_string() + " (connected but never asked to join)");
            endpoint_.disconnect(it->first, now);
            it = unadmitted_.erase(it);
        } else {
            ++it;
        }
    }
}

bool HostSession::send_chat(std::string_view text, platform::TimePoint now) {
    if (!protocol::is_valid_text(text, protocol::kMaxChatText)) {
        return false;
    }
    broadcast(
        protocol::Chat{.sender_id = kHostId, .sender_name = host_name_, .text = std::string{text}},
        now);
    log(LogLine::Kind::Chat, format_chat(host_name_, text));
    return true;
}

void HostSession::close(platform::TimePoint now) {
    broadcast(protocol::Leave{.reason = protocol::LeaveReason::HostClosed}, now);
    endpoint_.update(now);  // push the queued Leave out before hanging up
    for (const auto& [addr, player] : players_) {
        endpoint_.disconnect(addr, now);
    }
    for (const auto& [addr, deadline] : rejected_) {
        endpoint_.disconnect(addr, now);
    }
    for (const auto& [addr, deadline] : unadmitted_) {
        endpoint_.disconnect(addr, now);
    }
    players_.clear();
    rejected_.clear();
    unadmitted_.clear();
}

std::uint8_t HostSession::player_count() const noexcept {
    return static_cast<std::uint8_t>(players_.size() + 1);
}

std::vector<std::string> HostSession::player_names(
    const std::function<std::string(const platform::Address&)>& annotate) const {
    std::vector<std::pair<std::uint8_t, std::string>> sorted{{kHostId, host_name_ + " (host)"}};
    for (const auto& [addr, player] : players_) {
        sorted.emplace_back(player.id, player.name + (annotate ? annotate(addr) : ""));
    }
    std::ranges::sort(sorted);
    std::vector<std::string> names;
    for (auto& [id, name] : sorted) {
        names.push_back(std::move(name));
    }
    return names;
}

std::optional<std::uint8_t> HostSession::free_id() const {
    if (player_count() >= max_players_) {
        return std::nullopt;
    }
    for (std::uint8_t id = kHostId + 1; id <= protocol::kMaxPlayers; ++id) {
        const bool used =
            std::ranges::any_of(players_, [id](const auto& p) { return p.second.id == id; });
        if (!used) {
            return id;
        }
    }
    return std::nullopt;
}

template <typename T>
void HostSession::broadcast(const T& message, platform::TimePoint now) {
    for (const auto& [addr, player] : players_) {
        protocol::send(endpoint_, addr, message, now);
    }
}

void HostSession::log(LogLine::Kind kind, std::string text) const {
    if (log_) {
        log_(LogLine{kind, std::move(text)});
    }
}

}  // namespace p2p::client
