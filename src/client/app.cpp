#include "client/app.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <utility>
#include <variant>

#include "client/text.hpp"
#include "protocol/codec.hpp"
#include "protocol/password.hpp"

namespace p2p::client {

namespace {

/// Splits off the first space-separated word.
std::pair<std::string_view, std::string_view> split_word(std::string_view text) {
    const auto start = text.find_first_not_of(' ');
    if (start == std::string_view::npos) {
        return {{}, {}};
    }
    text.remove_prefix(start);
    const auto end = text.find(' ');
    if (end == std::string_view::npos) {
        return {text, {}};
    }
    auto rest = text.substr(end + 1);
    const auto rest_start = rest.find_first_not_of(' ');
    rest = rest_start == std::string_view::npos ? std::string_view{} : rest.substr(rest_start);
    return {text.substr(0, end), rest};
}

std::optional<std::uint32_t> parse_lobby_id(std::string_view text) {
    std::uint32_t id = 0;
    const auto* end = text.data() + text.size();
    const auto [ptr, ec] = std::from_chars(text.data(), end, id);
    if (ec != std::errc{} || ptr != end || id == 0) {
        return std::nullopt;
    }
    return id;
}

bool iequals(std::string_view a, std::string_view b) {
    return std::ranges::equal(a, b, [](char x, char y) {
        return std::tolower(static_cast<unsigned char>(x)) ==
               std::tolower(static_cast<unsigned char>(y));
    });
}

}  // namespace

std::chrono::milliseconds poll_timeout(platform::TimePoint deadline,
                                       platform::TimePoint now) noexcept {
    constexpr std::chrono::milliseconds kMax{100};
    if (deadline <= now) {
        return std::chrono::milliseconds::zero();
    }
    if (deadline == platform::TimePoint::max() || deadline - now > kMax) {
        return kMax;
    }
    return std::chrono::ceil<std::chrono::milliseconds>(deadline - now);
}

App::App(transport::Endpoint& endpoint, AppConfig config, LogSink log)
    : endpoint_{endpoint}, config_{std::move(config)}, log_{std::move(log)} {
    if (config_.matchmaker) {
        mm_.emplace(endpoint_, *config_.matchmaker);
    }
    endpoint_.set_accept_incoming(false);
}

// ---------------------------------------------------------------------------
// Entry points
// ---------------------------------------------------------------------------

void App::host(std::uint32_t password_hash, platform::TimePoint /*now*/) {
    start_hosting(password_hash);
    info("hosting; waiting for players (type to chat, /help for commands)");
}

void App::connect(const platform::Address& host, std::uint32_t password_hash,
                  platform::TimePoint now) {
    client_.emplace(endpoint_, host, config_.name, password_hash, log_);
    state_ = State::InRoom;
    client_->start(now);
}

void App::handle_line(std::string_view line, platform::TimePoint now) {
    if (line.empty()) {
        return;
    }
    if (line.front() != '/') {
        if (state_ == State::Hosting) {
            if (!host_->send_chat(line, now)) {
                error("message not sent (1-" + std::to_string(protocol::kMaxChatText) +
                      " printable characters)");
            }
        } else if (state_ == State::InRoom) {
            if (!client_->send_chat(line, now)) {
                error(client_->state() == ClientSession::State::Joined
                          ? "message not sent (1-" + std::to_string(protocol::kMaxChatText) +
                                " printable characters)"
                          : "not connected yet");
            }
        } else {
            error("you're not in a lobby (try /help)");
        }
        return;
    }

    const auto [command, args] = split_word(line);
    if (command == "/help") {
        cmd_help();
    } else if (command == "/list") {
        cmd_list(args, now);
    } else if (command == "/create") {
        cmd_create(args, now);
    } else if (command == "/join") {
        cmd_join(args, now);
    } else if (command == "/who") {
        cmd_who();
    } else if (command == "/leave") {
        cmd_leave(now);
    } else if (command == "/quit") {
        shutdown(now);
    } else {
        error("unknown command " + std::string{command} + " (try /help)");
    }
}

void App::on_event(const transport::Event& event, platform::TimePoint now) {
    if (const auto* raw = std::get_if<transport::event::RawPacket>(&event)) {
        if (mm_) {
            mm_->on_raw(*raw);
        }
        return;
    }
    if (host_) {
        host_->on_event(event, now);
        return;
    }
    if (client_) {
        client_->on_event(event, now);
    }
    // A connection nobody asked for (we only accept while hosting, but a
    // stale one can linger across a state change): drop it.
    if (const auto* c = std::get_if<transport::event::Connected>(&event)) {
        if (!client_ || c->peer != client_->host()) {
            endpoint_.disconnect(c->peer, now);
        }
    }
}

void App::tick(platform::TimePoint now) {
    if (mm_) {
        if (host_) {
            mm_->set_player_count(host_->player_count());
        }
        mm_->tick(now);
        handle_matchmaker_results(now);
    }
    if (host_) {
        host_->tick(now);
    }
    if (client_ && client_->ended()) {
        client_.reset();
        if (mm_) {
            back_to_idle("back in the lobby browser (/list to see lobbies)");
        } else {
            // Direct --connect mode has nothing else to do.
            state_ = State::Idle;
            finished_ = true;
        }
    }
}

void App::shutdown(platform::TimePoint now) {
    if (host_) {
        stop_hosting(now);
    }
    if (client_) {
        client_->leave(now);
        client_.reset();
    }
    finished_ = true;
}

// ---------------------------------------------------------------------------
// Commands
// ---------------------------------------------------------------------------

void App::cmd_help() {
    info("commands:");
    info("  /list [search]               list open lobbies");
    info("  /create <name> [password]    host a lobby and list it on the matchmaker");
    info("  /join <id|name> [password]   join a lobby");
    info("  /who                         players in your lobby");
    info("  /leave                       leave (or close) your lobby");
    info("  /quit                        exit");
    info("  anything else                chat");
}

void App::cmd_list(std::string_view args, platform::TimePoint now) {
    if (!require_matchmaker()) {
        return;
    }
    if (args.size() > protocol::kMaxSearch) {
        error("search is too long");
        return;
    }
    join_by_name_.reset();
    mm_->list(std::string{args}, 0, now);
}

void App::cmd_create(std::string_view args, platform::TimePoint now) {
    if (!require_matchmaker()) {
        return;
    }
    if (state_ == State::Joining || state_ == State::InRoom) {
        error("leave your current lobby first (/leave)");
        return;
    }
    const auto [name, password] = split_word(args);
    if (!protocol::is_valid_text(name, protocol::kMaxLobbyName)) {
        error("usage: /create <name> [password]  (name: 1-" +
              std::to_string(protocol::kMaxLobbyName) + " characters, no spaces)");
        return;
    }
    const auto hash = protocol::password_hash(password);
    if (state_ == State::Idle) {
        start_hosting(hash);
    } else {
        host_->set_password_hash(hash);
    }
    lobby_name_ = std::string{name};
    mm_->create(lobby_name_, config_.max_players, hash, config_.private_address, now);
    info("registering lobby '" + lobby_name_ + "'...");
}

void App::cmd_join(std::string_view args, platform::TimePoint now) {
    if (!require_matchmaker()) {
        return;
    }
    if (state_ != State::Idle) {
        error("leave your current lobby first (/leave)");
        return;
    }
    const auto [target, password] = split_word(args);
    if (target.empty()) {
        error("usage: /join <id|name> [password]");
        return;
    }
    join_password_hash_ = protocol::password_hash(password);
    if (const auto id = parse_lobby_id(target)) {
        state_ = State::Joining;
        mm_->join(*id, join_password_hash_, config_.private_address, now);
        info("asking the matchmaker to join lobby " + std::to_string(*id) + "...");
        return;
    }
    if (target.size() > protocol::kMaxSearch) {
        error("lobby name is too long");
        return;
    }
    // By name: look it up first, then join (continues in on_listed).
    join_by_name_ = JoinByName{std::string{target}, join_password_hash_};
    state_ = State::Joining;
    mm_->list(std::string{target}, 0, now);
}

void App::cmd_who() {
    if (host_) {
        info("players: " + [&] {
            std::string out;
            for (const auto& n : host_->player_names()) {
                out += (out.empty() ? "" : ", ") + n;
            }
            return out;
        }());
    } else if (client_ && client_->state() == ClientSession::State::Joined) {
        std::string out;
        for (const auto& n : client_->player_names()) {
            out += (out.empty() ? "" : ", ") + n;
        }
        info("players: " + out);
    } else {
        error("you're not in a lobby");
    }
}

void App::cmd_leave(platform::TimePoint now) {
    switch (state_) {
        case State::Idle:
            error("you're not in a lobby");
            return;
        case State::Hosting:
            stop_hosting(now);
            back_to_idle("lobby closed");
            return;
        case State::Joining:
            // Stop the request too, or its retries and late reply would
            // land after we've moved on (maybe to hosting).
            mm_->cancel(MatchmakerClient::Request::Join);
            if (join_by_name_) {
                mm_->cancel(MatchmakerClient::Request::List);
            }
            join_by_name_.reset();
            back_to_idle("join cancelled");
            return;
        case State::InRoom:
            client_->leave(now);
            client_.reset();
            if (mm_) {
                back_to_idle("left the lobby");
            } else {
                finished_ = true;
            }
            return;
    }
}

// ---------------------------------------------------------------------------
// Matchmaker replies
// ---------------------------------------------------------------------------

void App::handle_matchmaker_results(platform::TimePoint now) {
    for (auto& result : mm_->drain()) {
        std::visit(
            [&](auto& r) {
                using T = std::decay_t<decltype(r)>;
                if constexpr (std::is_same_v<T, MatchmakerClient::Created>) {
                    info("lobby '" + lobby_name_ + "' is listed (id " + std::to_string(r.lobby_id) +
                         ")");
                    relisting_ = false;
                } else if constexpr (std::is_same_v<T, MatchmakerClient::Listed>) {
                    on_listed(r.list, now);
                } else if constexpr (std::is_same_v<T, MatchmakerClient::Introduced>) {
                    on_introduced(r.info, now);
                } else if constexpr (std::is_same_v<T, MatchmakerClient::Failed>) {
                    switch (r.request) {
                        case MatchmakerClient::Request::Create:
                            error("could not list the lobby: " + r.reason);
                            if (std::exchange(relisting_, false)) {
                                break;  // keep hosting; players can still chat
                            }
                            if (host_ && host_->player_count() == 1) {
                                stop_hosting(now);
                                back_to_idle("not hosting");
                            }
                            break;
                        case MatchmakerClient::Request::List:
                            error("could not list lobbies: " + r.reason);
                            if (join_by_name_) {
                                join_by_name_.reset();
                                back_to_idle("join cancelled");
                            }
                            break;
                        case MatchmakerClient::Request::Join:
                            if (state_ != State::Joining) {
                                break;  // cancelled meanwhile (/leave)
                            }
                            error("could not join: " + r.reason);
                            back_to_idle("join cancelled");
                            break;
                        case MatchmakerClient::Request::Heartbeat:
                            if (!host_ || lobby_name_.empty()) {
                                break;
                            }
                            // The matchmaker restarted, or our lobby expired.
                            // We know everything needed to list it again.
                            info("the matchmaker lost our lobby (" + r.reason +
                                 "); registering it again");
                            relisting_ = true;
                            mm_->create(lobby_name_, config_.max_players, host_->password_hash(),
                                        config_.private_address, now);
                            break;
                    }
                }
            },
            result);
    }
}

void App::on_listed(const protocol::LobbyList& list, platform::TimePoint now) {
    if (join_by_name_) {
        // Prefer an exact (case-insensitive) name match; otherwise accept a
        // unique partial match.
        const auto& wanted = join_by_name_->name;
        const auto exact = std::ranges::find_if(
            list.lobbies, [&](const auto& l) { return iequals(l.name, wanted); });
        const protocol::LobbySummary* pick = nullptr;
        if (exact != list.lobbies.end()) {
            pick = &*exact;
        } else if (list.lobbies.size() == 1) {
            pick = &list.lobbies.front();
        }
        const auto password = join_by_name_->password_hash;
        join_by_name_.reset();
        if (pick == nullptr) {
            error(list.lobbies.empty() ? "no lobby named '" + wanted + "'"
                                       : "several lobbies match '" + wanted + "'; use the id");
            back_to_idle("join cancelled");
            return;
        }
        info("asking the matchmaker to join '" + pick->name + "'...");
        mm_->join(pick->lobby_id, password, config_.private_address, now);
        return;
    }

    if (list.lobbies.empty()) {
        info("no open lobbies");
        return;
    }
    info("open lobbies (page " + std::to_string(list.page + 1) + "/" +
         std::to_string(std::max<int>(list.page_count, 1)) + "):");
    for (const auto& l : list.lobbies) {
        info("  " + std::to_string(l.lobby_id) + "  " + l.name + "  " + std::to_string(l.players) +
             "/" + std::to_string(l.max_players) + (l.locked ? "  [password]" : ""));
    }
}

void App::on_introduced(const protocol::Introduce& intro, platform::TimePoint now) {
    if (!intro.peer_is_host) {
        // We're the host; the joiner will connect to us. (Phase 5: start
        // punching towards intro.peer_public here.)
        info(intro.peer_public.to_string() + " is joining via the matchmaker");
        return;
    }
    if (state_ != State::Joining) {
        return;  // e.g. the join was cancelled meanwhile
    }
    info("matchmaker introduced us to the host at " + intro.peer_public.to_string());
    connect(intro.peer_public, join_password_hash_, now);
}

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

void App::start_hosting(std::uint32_t password_hash) {
    host_.emplace(endpoint_, config_.name, config_.max_players, password_hash, log_);
    endpoint_.set_accept_incoming(true);
    state_ = State::Hosting;
}

void App::stop_hosting(platform::TimePoint now) {
    if (mm_) {
        mm_->close_lobby();
    }
    host_->close(now);
    host_.reset();
    endpoint_.set_accept_incoming(false);
    lobby_name_.clear();
}

void App::back_to_idle(std::string_view why) {
    state_ = State::Idle;
    info(std::string{why});
}

bool App::require_matchmaker() {
    if (!mm_) {
        error("no matchmaker configured (start with --matchmaker <ip:port>)");
        return false;
    }
    return true;
}

void App::info(std::string text) const {
    if (log_) {
        log_(LogLine{LogLine::Kind::Info, std::move(text)});
    }
}

void App::error(std::string text) const {
    if (log_) {
        log_(LogLine{LogLine::Kind::Error, std::move(text)});
    }
}

}  // namespace p2p::client
