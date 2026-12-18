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

/// How long a rejected or kicked peer gets to read why and hang up.
constexpr auto kHangUpGrace = std::chrono::seconds{1};
/// At most one "slow down" notice per player per this long.
constexpr auto kSlowDownInterval = std::chrono::seconds{1};

}  // namespace

HostSession::HostSession(transport::Endpoint& endpoint, std::string host_name,
                         std::uint8_t max_players, std::uint32_t password_hash, LogSink log,
                         ChatLimit chat_limit)
    : endpoint_{endpoint},
      password_hash_{password_hash},
      log_{std::move(log)},
      chat_limit_{chat_limit},
      lobby_{kHostId, std::move(host_name), max_players} {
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
        closing_.erase(dc->peer);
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
    Player& sender = it->second;

    if (const auto* chat = std::get_if<protocol::Chat>(&message)) {
        on_chat(from, sender, *chat, now);
    } else if (const auto* input = std::get_if<protocol::PlayerInput>(&message)) {
        // Validate: only real buttons. (Only admitted players get here, and
        // only for their own square: the sender is who the transport says.)
        if ((input->buttons & ~protocol::button::kAll) != 0) {
            ++counters_.invalid_inputs;
            return;
        }
        if (!lobby_.playing()) {
            return;  // squares stay put until the host starts the game
        }
        if (auto* p = world_.find(sender.id)) {
            p->buttons = input->buttons;
        }
    } else if (const auto* ready = std::get_if<protocol::SetReady>(&message)) {
        const auto* member = lobby_.find(sender.id);
        if (lobby_.playing()) {
            ++counters_.invalid_commands;  // the game is already on
            return;
        }
        if (member != nullptr && lobby_.set_ready(sender.id, ready->ready)) {
            log(LogLine::Kind::Info,
                member->name + (ready->ready ? " is ready" : " is no longer ready"));
            broadcast_state(now);
        }
    } else if (const auto* leave = std::get_if<protocol::Leave>(&message)) {
        remove_player(from, leave->reason, now);
        endpoint_.disconnect(from, now);
    } else {
        // Anything else (CONNECT_ACCEPT, SNAPSHOT, LOBBY_STATE, ...) only
        // ever flows host → client.
        ++counters_.invalid_commands;
    }
}

void HostSession::on_chat(const platform::Address& from, Player& sender, const protocol::Chat& chat,
                          platform::TimePoint now) {
    // Honest clients pace themselves (kClientChatLimit); this catches
    // modified ones.
    if (!sender.chat.try_spend(now)) {
        ++counters_.chat_dropped;
        if (!sender.last_slow_down || now - *sender.last_slow_down >= kSlowDownInterval) {
            sender.last_slow_down = now;
            // sender_id 0: from the host itself, not a player.
            protocol::send(endpoint_, from,
                           protocol::Chat{.sender_id = 0,
                                          .sender_name = {},
                                          .text = "you're sending messages too fast; some were "
                                                  "dropped"},
                           now);
        }
        return;
    }

    // Attribute the line ourselves: whatever sender the client claimed is
    // ignored.
    const auto name = name_of(sender.id);
    const protocol::Chat line{.sender_id = sender.id, .sender_name = name, .text = chat.text};
    broadcast(line, now);
    log(LogLine::Kind::Chat, format_chat(name, chat.text));
}

void HostSession::on_connect_request(const platform::Address& from,
                                     const protocol::ConnectRequest& req, platform::TimePoint now) {
    if (players_.contains(from) || closing_.contains(from)) {
        return;  // duplicate request
    }
    unadmitted_.erase(from);
    if (req.version != protocol::kProtocolVersion) {
        reject(from, protocol::RejectReason::VersionMismatch, now);
        return;
    }
    if (const auto ban = banned_until_.find(from.ip()); ban != banned_until_.end()) {
        if (now < ban->second) {
            ++counters_.banned_rejected;
            reject(from, protocol::RejectReason::Banned, now);
            return;
        }
        banned_until_.erase(ban);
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

    // Nobody may share a name (ignoring case), so nobody can pose as the
    // host or another player.
    auto name = lobby_.unique_name(req.name);
    lobby_.add(*id, name);
    players_.emplace(
        from,
        Player{.id = *id, .chat = ChatBudget{chat_limit_, now}, .last_slow_down = std::nullopt});
    game::add_player(world_, *id);

    protocol::send(endpoint_, from, protocol::ConnectAccept{.player_id = *id, .host_id = kHostId},
                   now);
    broadcast_state(now);  // everyone, newcomer included, gets the new roster
    log(LogLine::Kind::Info, name + " joined (" + from.to_string() + ")" +
                                 (name != req.name ? ", renamed from '" + req.name + "'" : ""));
}

void HostSession::remove_player(const platform::Address& addr, protocol::LeaveReason reason,
                                platform::TimePoint now) {
    const auto it = players_.find(addr);
    if (it == players_.end()) {
        return;
    }
    const auto id = it->second.id;
    const auto name = name_of(id);
    players_.erase(it);
    lobby_.remove(id);
    game::remove_player(world_, id);
    // The notice first (clients still know the name), then the new roster.
    broadcast(protocol::PlayerLeft{.player_id = id, .reason = reason}, now);
    broadcast_state(now);
    log(LogLine::Kind::Info, name + " left (" + describe(reason) + ")");
}

void HostSession::reject(const platform::Address& to, protocol::RejectReason reason,
                         platform::TimePoint now) {
    protocol::send(endpoint_, to, protocol::ConnectReject{.reason = reason}, now);
    hang_up_later(to, now);
    log(LogLine::Kind::Info, "rejected " + to.to_string() + " (" + describe(reason) + ")");
}

void HostSession::hang_up_later(const platform::Address& addr, platform::TimePoint now) {
    closing_[addr] = now + kHangUpGrace;
}

// ---------------------------------------------------------------------------
// Host-only actions
// ---------------------------------------------------------------------------

std::optional<std::string> HostSession::kick(std::string_view name, platform::TimePoint now) {
    const auto* member = lobby_.find_by_name(name);
    if (member == nullptr) {
        return "nobody called '" + std::string{name} + "' is here";
    }
    if (member->player_id == kHostId) {
        return "you can't kick yourself (use /leave to close the lobby)";
    }
    const auto addr = address_of(member->player_id);
    if (!addr) {
        return "nobody called '" + std::string{name} + "' is here";
    }
    // Tell them why before anything else; they hang up when they read it,
    // and we do after the grace period regardless.
    protocol::send(endpoint_, *addr, protocol::Leave{.reason = protocol::LeaveReason::Kicked}, now);
    banned_until_[addr->ip()] = now + kBanDuration;
    remove_player(*addr, protocol::LeaveReason::Kicked, now);
    hang_up_later(*addr, now);
    return std::nullopt;
}

void HostSession::set_private(bool is_private, platform::TimePoint now) {
    if (lobby_.is_private() == is_private) {
        return;
    }
    lobby_.set_private(is_private);
    log(LogLine::Kind::Info, is_private ? "the lobby is now private (hidden from the browser; "
                                          "players can still join by id)"
                                        : "the lobby is now public");
    broadcast_state(now);
}

std::optional<std::string> HostSession::start(platform::TimePoint now) {
    if (lobby_.playing()) {
        return "the game is already running (/reset to go back to the lobby)";
    }
    if (!lobby_.can_start()) {
        std::string waiting;
        for (const auto& m : lobby_.members()) {
            if (m.player_id != kHostId && !m.ready) {
                waiting += (waiting.empty() ? "" : ", ") + m.name;
            }
        }
        return "not everyone is ready (waiting for " + waiting + ")";
    }
    lobby_.start();
    respawn_all();
    log(LogLine::Kind::Info, "game started: move with the arrow keys (or /move)");
    broadcast_state(now);
    return std::nullopt;
}

std::optional<std::string> HostSession::reset(platform::TimePoint now) {
    if (!lobby_.reset()) {
        return "the game isn't running";
    }
    respawn_all();
    log(LogLine::Kind::Info, "back to the lobby: everyone ready up again");
    broadcast_state(now);
    return std::nullopt;
}

void HostSession::respawn_all() {
    for (auto& p : world_.players) {
        p = game::spawn(p.id);
    }
}

// ---------------------------------------------------------------------------

void HostSession::set_local_buttons(std::uint8_t buttons) noexcept {
    if (auto* p = world_.find(kHostId)) {
        p->buttons =
            lobby_.playing() ? static_cast<std::uint8_t>(buttons & protocol::button::kAll) : 0;
    }
}

RoomView HostSession::room_view() const {
    RoomView view;
    for (const auto& p : world_.players) {
        view.push_back({.id = p.id,
                        .name = name_of(p.id),
                        .x = p.x,
                        .y = p.y,
                        .is_me = p.id == kHostId,
                        .is_host = p.id == kHostId});
    }
    return view;
}

std::vector<std::pair<std::string, platform::Address>> HostSession::player_addresses() const {
    std::vector<std::pair<std::string, platform::Address>> out;
    out.reserve(players_.size());
    for (const auto& [addr, player] : players_) {
        out.emplace_back(name_of(player.id), addr);
    }
    std::ranges::sort(out);
    return out;
}

std::optional<platform::Address> HostSession::address_of(std::uint8_t id) const {
    for (const auto& [addr, player] : players_) {
        if (player.id == id) {
            return addr;
        }
    }
    return std::nullopt;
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

    for (auto it = closing_.begin(); it != closing_.end();) {
        if (now >= it->second) {
            endpoint_.disconnect(it->first, now);
            it = closing_.erase(it);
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
    const auto name = name_of(kHostId);
    broadcast(protocol::Chat{.sender_id = kHostId, .sender_name = name, .text = std::string{text}},
              now);
    log(LogLine::Kind::Chat, format_chat(name, text));
    return true;
}

void HostSession::close(platform::TimePoint now) {
    broadcast(protocol::Leave{.reason = protocol::LeaveReason::HostClosed}, now);
    endpoint_.update(now);  // push the queued Leave out before hanging up
    for (const auto& [addr, player] : players_) {
        endpoint_.disconnect(addr, now);
    }
    for (const auto& [addr, deadline] : closing_) {
        endpoint_.disconnect(addr, now);
    }
    for (const auto& [addr, deadline] : unadmitted_) {
        endpoint_.disconnect(addr, now);
    }
    players_.clear();
    closing_.clear();
    unadmitted_.clear();
}

std::uint8_t HostSession::player_count() const noexcept {
    return static_cast<std::uint8_t>(lobby_.size());
}

std::vector<std::string> HostSession::player_names(
    const std::function<std::string(const platform::Address&)>& annotate) const {
    std::vector<std::string> names;
    for (const auto& m : lobby_.members()) {  // sorted by id: host first
        std::string line = m.name;
        if (m.player_id == kHostId) {
            line += " (host)";
        } else {
            if (m.ready && !lobby_.playing()) {
                line += " (ready)";
            }
            if (const auto addr = address_of(m.player_id); addr && annotate) {
                line += annotate(*addr);
            }
        }
        names.push_back(std::move(line));
    }
    return names;
}

std::optional<std::uint8_t> HostSession::free_id() const {
    if (lobby_.full()) {
        return std::nullopt;
    }
    for (std::uint8_t id = kHostId + 1; id <= protocol::kMaxPlayers; ++id) {
        if (lobby_.find(id) == nullptr) {
            return id;
        }
    }
    return std::nullopt;
}

std::string HostSession::name_of(std::uint8_t id) const {
    const auto* m = lobby_.find(id);
    return m != nullptr ? m->name : "?";
}

void HostSession::broadcast_state(platform::TimePoint now) {
    broadcast(lobby_.to_message(), now);
}

template <typename T>
void HostSession::broadcast(const T& message, platform::TimePoint now) {
    // Encode once, send the same bytes to everyone (a snapshot goes to
    // every player 20 times a second).
    const auto bytes = protocol::encode(protocol::Message{message});
    if (!bytes) {
        return;
    }
    for (const auto& [addr, player] : players_) {
        endpoint_.send(addr, T::kChannel, std::to_underlying(T::kType), *bytes, now);
    }
}

void HostSession::log(LogLine::Kind kind, std::string text) const {
    if (log_) {
        log_(LogLine{kind, std::move(text)});
    }
}

}  // namespace p2p::client
