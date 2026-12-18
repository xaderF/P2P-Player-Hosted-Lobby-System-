#include "client/app.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <utility>
#include <variant>

#include "client/text.hpp"
#include "protocol/codec.hpp"
#include "protocol/password.hpp"
#include "protocol/send.hpp"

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
    entered_lobby();
    client_.emplace(endpoint_, host, config_.name, password_hash, log_);
    state_ = State::InRoom;
    client_->start(now);
}

void App::handle_line(std::string_view line, platform::TimePoint now) {
    if (line.empty()) {
        return;
    }
    if (line.front() != '/') {
        say(line, now);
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
    } else if (command == "/move") {
        cmd_move(args, now);
    } else if (command == "/where") {
        cmd_where(now);
    } else if (command == "/stats") {
        cmd_stats();
    } else if (command == "/net") {
        const auto overlay = net_overlay();
        if (overlay.empty()) {
            error("no connections");
        }
        for (const auto& row : overlay) {
            info("  " + row);
        }
    } else if (command == "/ready") {
        toggle_ready(now);
    } else if (command == "/kick") {
        if (args.empty()) {
            error("usage: /kick <player name>");
        } else {
            kick(args, now);
        }
    } else if (command == "/private") {
        cmd_private(args, now);
    } else if (command == "/start") {
        start_game(now);
    } else if (command == "/reset") {
        reset_game(now);
    } else if (command == "/name") {
        set_name(args);
    } else if (command == "/quit") {
        shutdown(now);
    } else {
        error("unknown command " + std::string{command} + " (try /help)");
    }
}

void App::on_event(const transport::Event& event, platform::TimePoint now) {
    if (const auto* raw = std::get_if<transport::event::RawPacket>(&event)) {
        if (raw->type == std::to_underlying(protocol::MessageType::Punch)) {
            on_punch(*raw);
        } else if (mm_) {
            mm_->on_raw(*raw);
        }
        return;
    }
    if (host_) {
        if (const auto* msg = std::get_if<transport::event::Message>(&event);
            msg && msg->type == std::to_underlying(protocol::MessageType::RetryPunch)) {
            on_retry_punch(msg->from, now);  // transport-level: the App owns punching
            return;
        }
        if (const auto* dc = std::get_if<transport::event::Disconnected>(&event);
            dc && config_.relay != nullptr) {
            // Gone: if the same address comes back, it starts direct again
            // (RelayIo re-marks it if it relays).
            config_.relay->set_relayed(dc->peer, false);
        }
        host_->on_event(event, now);
        return;
    }
    if (client_) {
        if (const auto* dc = std::get_if<transport::event::Disconnected>(&event);
            dc && retry_via_relay_ && dc->peer == client_->host() &&
            dc->reason == transport::CloseReason::ConnectTimeout &&
            client_->state() == ClientSession::State::Connecting) {
            // The punch looked fine but the host never answered our Hello
            // on that path (the NATs only let the probes through, or the
            // path broke since). Don't give up: the relay always works.
            client_.reset();
            connect_relayed(now,
                            "could not connect directly after all; relaying through the "
                            "matchmaker");
            return;
        }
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
    last_now_ = now;
    sample_rates(now);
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
    tick_punchers(now);
    tick_upgrade(now);
    if (client_) {
        client_->tick(now);
    }
    if (client_ && client_->ended()) {
        notice_ = LogLine{client_->end_kind(), client_->end_reason()};
        client_.reset();
        forget_join();
        if (mm_) {
            back_to_idle("back in the lobby browser (/list to see lobbies)");
        } else {
            // Direct --connect mode has nothing else to do.
            state_ = State::Idle;
            finished_ = true;
        }
    }
}

platform::TimePoint App::next_deadline() const noexcept {
    auto deadline = platform::TimePoint::max();
    if (host_) {
        deadline = std::min(deadline, host_->next_deadline());
    }
    if (client_) {
        deadline = std::min(deadline, client_->next_deadline());
    }
    if (join_puncher_) {
        deadline = std::min(deadline, join_puncher_->next_deadline());
    }
    for (const auto& [joiner, hp] : host_punchers_) {
        deadline = std::min(deadline, hp.puncher.next_deadline());
    }
    return deadline;
}

void App::shutdown(platform::TimePoint now) {
    if (host_) {
        stop_hosting(now);
    }
    if (client_) {
        client_->leave(now);
        client_.reset();
    }
    forget_join();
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
    info("  /net                         link quality: rtt, loss, bandwidth (F3 in the window)");
    info("  /ready                       toggle ready (the host starts when all are ready)");
    info("  /start, /reset               host: start the game / back to the lobby");
    info("  /kick <name>                 host: remove a player (their IP is banned for 10 min)");
    info("  /private [on|off]            host: hide the lobby from the browser (join by id)");
    info("  /name <name>                 change your name (outside a lobby)");
    info("  /leave                       leave (or close) your lobby");
    info("  /move <u|d|l|r...|stop>      hold directions, e.g. /move ur (arrow keys in the UI)");
    info("  /where                       where every square is");
    info("  /stats                       RTT, resends and drops for each connection");
    info("  /quit                        exit");
    info("  anything else                chat");
}

void App::cmd_list(std::string_view args, platform::TimePoint now) {
    list(args, now, true);
}

void App::list(std::string_view search, platform::TimePoint now, bool announce) {
    if (!require_matchmaker()) {
        return;
    }
    if (search.size() > protocol::kMaxSearch) {
        error("search is too long");
        return;
    }
    if (join_by_name_) {
        return;  // a /join <name> lookup is in flight; its reply decides
    }
    announce_list_ = announce;
    mm_->list(std::string{search}, 0, now);
}

void App::cmd_create(std::string_view args, platform::TimePoint now) {
    const auto [name, password] = split_word(args);
    if (name.empty()) {
        error("usage: /create <name> [password]");
        return;
    }
    create(name, password, config_.max_players, now);
}

void App::create(std::string_view lobby_name, std::string_view password, std::uint8_t max_players,
                 platform::TimePoint now) {
    if (!require_matchmaker()) {
        return;
    }
    if (state_ == State::Joining || state_ == State::Punching || state_ == State::InRoom) {
        error("leave your current lobby first (/leave)");
        return;
    }
    if (!protocol::is_valid_text(lobby_name, protocol::kMaxLobbyName)) {
        error("lobby name: 1-" + std::to_string(protocol::kMaxLobbyName) + " printable characters");
        return;
    }
    if (max_players < protocol::kMinPlayers || max_players > protocol::kMaxPlayers) {
        error("max players: " + std::to_string(protocol::kMinPlayers) + "-" +
              std::to_string(protocol::kMaxPlayers));
        return;
    }
    const auto hash = protocol::password_hash(password);
    if (state_ == State::Idle) {
        config_.max_players = max_players;
        start_hosting(hash);
    } else {
        host_->set_password_hash(hash);  // re-registering under a new name
    }
    lobby_name_ = std::string{lobby_name};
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
    if (const auto id = parse_lobby_id(target)) {
        join(*id, password, now);
        return;
    }
    join_password_hash_ = protocol::password_hash(password);
    if (target.size() > protocol::kMaxSearch) {
        error("lobby name is too long");
        return;
    }
    // By name: look it up first, then join (continues in on_listed).
    join_by_name_ = JoinByName{std::string{target}, join_password_hash_};
    state_ = State::Joining;
    mm_->list(std::string{target}, 0, now);
}

void App::join(std::uint32_t lobby_id, std::string_view password, platform::TimePoint now) {
    if (!require_matchmaker()) {
        return;
    }
    if (state_ != State::Idle) {
        error("leave your current lobby first (/leave)");
        return;
    }
    join_password_hash_ = protocol::password_hash(password);
    state_ = State::Joining;
    lobby_name_.clear();
    if (lobbies_) {
        for (const auto& l : lobbies_->lobbies) {
            if (l.lobby_id == lobby_id) {
                lobby_name_ = l.name;
            }
        }
    }
    mm_->join(lobby_id, join_password_hash_, config_.private_address, now);
    info("asking the matchmaker to join " +
         (lobby_name_.empty() ? "lobby " + std::to_string(lobby_id) : "'" + lobby_name_ + "'") +
         "...");
}

void App::leave(platform::TimePoint now) {
    cmd_leave(now);
}

void App::say(std::string_view text, platform::TimePoint now) {
    const auto too_long = [] {
        return "message not sent (1-" + std::to_string(protocol::kMaxChatText) +
               " printable characters)";
    };
    if (state_ == State::Hosting) {
        if (!host_->send_chat(text, now)) {
            error(too_long());
        }
    } else if (state_ == State::Punching || state_ == State::Joining) {
        error("not connected yet");
    } else if (state_ == State::InRoom) {
        switch (client_->send_chat(text, now)) {
            case ClientSession::ChatResult::Sent:
                break;
            case ClientSession::ChatResult::NotJoined:
                error("not connected yet");
                break;
            case ClientSession::ChatResult::Invalid:
                error(too_long());
                break;
            case ClientSession::ChatResult::TooFast:
                error("message not sent: you're chatting too fast, wait a moment");
                break;
        }
    } else {
        error("you're not in a lobby (try /help)");
    }
}

bool App::set_name(std::string_view name) {
    if (state_ != State::Idle) {
        error("change your name outside a lobby");
        return false;
    }
    if (!protocol::is_valid_text(name, protocol::kMaxPlayerName)) {
        error("name: 1-" + std::to_string(protocol::kMaxPlayerName) + " printable characters");
        return false;
    }
    config_.name = std::string{name};
    info("you are now '" + config_.name + "'");
    return true;
}

void App::toggle_ready(platform::TimePoint now) {
    if (host_) {
        error("you're the host: /start once everyone is ready");
        return;
    }
    if (!client_ || client_->state() != ClientSession::State::Joined) {
        error("you're not in a lobby");
        return;
    }
    if (client_->lobby().playing()) {
        error("the game is already running");
        return;
    }
    client_->set_ready(!client_->ready(), now);
}

bool App::require_host() {
    if (!host_) {
        error("only the host can do that");
        return false;
    }
    return true;
}

void App::kick(std::string_view player_name, platform::TimePoint now) {
    if (!require_host()) {
        return;
    }
    if (const auto err = host_->kick(player_name, now)) {
        error(*err);
    }
}

void App::set_private(bool is_private, platform::TimePoint now) {
    if (!require_host()) {
        return;
    }
    host_->set_private(is_private, now);
    if (mm_) {
        mm_->set_unlisted(is_private);
    }
    if (is_private && lobby_id_) {
        info("invite players with: /join " + std::to_string(*lobby_id_));
    }
}

void App::cmd_private(std::string_view args, platform::TimePoint now) {
    if (!require_host()) {
        return;
    }
    if (args.empty()) {
        set_private(!host_->lobby().is_private(), now);
    } else if (args == "on" || args == "off") {
        set_private(args == "on", now);
    } else {
        error("usage: /private [on|off]");
    }
}

void App::start_game(platform::TimePoint now) {
    if (!require_host()) {
        return;
    }
    if (const auto err = host_->start(now)) {
        error(*err);
    }
}

void App::reset_game(platform::TimePoint now) {
    if (!require_host()) {
        return;
    }
    if (const auto err = host_->reset(now)) {
        error(*err);
    }
}

const LobbyModel* App::lobby() const noexcept {
    if (host_) {
        return &host_->lobby();
    }
    if (client_ && client_->state() == ClientSession::State::Joined &&
        client_->lobby().size() > 0) {
        return &client_->lobby();
    }
    return nullptr;
}

void App::entered_lobby() {
    notice_.reset();
}

void App::cmd_who() {
    if (host_) {
        info("players: " + [&] {
            std::string out;
            for (const auto& n : host_->player_names(
                     [this](const platform::Address& a) { return " [" + path_to(a) + "]"; })) {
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
        info("connection to host: " + path_to(client_->host()));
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
        case State::Punching:
            forget_join();
            back_to_idle("join cancelled");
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
            forget_join();
            if (mm_) {
                back_to_idle("left the lobby");
            } else {
                finished_ = true;
            }
            return;
    }
}

void App::cmd_move(std::string_view args, platform::TimePoint now) {
    if (!in_room()) {
        error("you're not in a room");
        return;
    }
    std::uint8_t buttons = 0;
    if (args != "stop") {
        for (const char c : args) {
            switch (c) {
                case 'u':
                    buttons |= protocol::button::kUp;
                    break;
                case 'd':
                    buttons |= protocol::button::kDown;
                    break;
                case 'l':
                    buttons |= protocol::button::kLeft;
                    break;
                case 'r':
                    buttons |= protocol::button::kRight;
                    break;
                default:
                    error("usage: /move <u|d|l|r...> or /move stop");
                    return;
            }
        }
    }
    set_buttons(buttons, now);
}

void App::cmd_where(platform::TimePoint now) {
    const auto view = room_view(now);
    if (view.empty()) {
        error(in_room() ? "no positions yet" : "you're not in a room");
        return;
    }
    for (const auto& p : view) {
        info("  " + p.name + (p.is_me ? " (you)" : "") + " at " +
             std::to_string(static_cast<int>(p.x)) + "," + std::to_string(static_cast<int>(p.y)));
    }
}

void App::cmd_stats() {
    std::vector<std::pair<std::string, platform::Address>> peers;
    if (host_) {
        peers = host_->player_addresses();
    } else if (client_) {
        peers.emplace_back("host", client_->host());
    }
    if (peers.empty()) {
        error("no connections");
        return;
    }
    for (const auto& [name, addr] : peers) {
        const auto* conn = endpoint_.connection(addr);
        if (conn == nullptr) {
            continue;
        }
        const auto& s = conn->stats();
        const auto rtt_ms = std::chrono::duration_cast<std::chrono::milliseconds>(conn->rtt());
        info("  " + name + " (" + path_to(addr) + "): rtt " + std::to_string(rtt_ms.count()) +
             " ms, packets " + std::to_string(s.packets_sent) + " out / " +
             std::to_string(s.packets_received) + " in (" + std::to_string(s.bytes_sent / 1024) +
             " / " + std::to_string(s.bytes_received / 1024) + " KiB), resent " +
             std::to_string(s.reliable_resent) + ", duplicates " +
             std::to_string(s.duplicates_dropped) + ", stale " + std::to_string(s.stale_dropped) +
             ", wrong salt " + std::to_string(s.wrong_salt));
    }
}

namespace {

std::string fixed1(double v) {
    const auto tenths = std::llround(v * 10.0);
    return std::to_string(tenths / 10) + "." + std::to_string(std::abs(tenths % 10));
}

long long ms_of(platform::Duration d) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(d).count();
}

}  // namespace

std::vector<std::pair<std::string, platform::Address>> App::links() const {
    std::vector<std::pair<std::string, platform::Address>> peers;
    if (host_) {
        peers = host_->player_addresses();
    } else if (client_) {
        peers.emplace_back("host", client_->host());
    }
    return peers;
}

void App::sample_rates(platform::TimePoint now) {
    // Rates over windows of a second, so they don't flicker.
    std::map<platform::Address, RateSample> fresh;
    for (const auto& [name, addr] : links()) {
        const auto* conn = endpoint_.connection(addr);
        if (conn == nullptr) {
            continue;
        }
        const auto& s = conn->stats();
        const auto it = rates_.find(addr);
        RateSample rate =
            it != rates_.end()
                ? it->second
                : RateSample{.at = now, .sent = s.bytes_sent, .received = s.bytes_received};
        if (const auto window = std::chrono::duration<double>(now - rate.at).count();
            window >= 1.0) {
            rate.up_kbs = static_cast<double>(s.bytes_sent - rate.sent) / window / 1024.0;
            rate.down_kbs = static_cast<double>(s.bytes_received - rate.received) / window / 1024.0;
            rate.at = now;
            rate.sent = s.bytes_sent;
            rate.received = s.bytes_received;
        }
        fresh[addr] = rate;
    }
    rates_ = std::move(fresh);  // forget peers that left
}

std::vector<std::string> App::net_overlay() const {
    std::vector<std::string> lines;
    for (const auto& [name, addr] : links()) {
        const auto* conn = endpoint_.connection(addr);
        if (conn == nullptr) {
            continue;
        }
        const auto& s = conn->stats();
        const auto reported = s.packets_acked + s.packets_lost;
        const std::string loss = reported == 0
                                     ? "-"
                                     : fixed1(100.0 * static_cast<double>(s.packets_lost) /
                                              static_cast<double>(reported)) +
                                           "%";
        const auto it = rates_.find(addr);
        const RateSample rate = it != rates_.end() ? it->second : RateSample{};
        std::string line = name;
        line += " (" + path_to(addr) + "): rtt ";
        line += std::to_string(ms_of(conn->rtt())) + " ± ";
        line += std::to_string(ms_of(conn->rtt_deviation())) + " ms, loss " + loss + ", ";
        line += fixed1(rate.up_kbs) + " up / " + fixed1(rate.down_kbs) + " down KB/s";
        lines.push_back(std::move(line));
    }
    if (client_ && client_->state() == ClientSession::State::Joined) {
        const auto& interp = client_->interpolator();
        lines.push_back("interpolation delay " + std::to_string(ms_of(interp.delay())) +
                        " ms (target " + std::to_string(ms_of(interp.target_delay())) + ")");
        const auto& pred = client_->predictor();
        lines.push_back("prediction: " + std::to_string(pred.corrections()) + " corrections, " +
                        std::to_string(pred.snaps()) + " snaps");
    }
    return lines;
}

void App::set_buttons(std::uint8_t buttons, platform::TimePoint now) {
    if (host_) {
        host_->set_local_buttons(buttons);
    } else if (client_) {
        client_->set_buttons(buttons, now);
    }
}

RoomView App::room_view(platform::TimePoint now) {
    if (host_) {
        return host_->room_view();
    }
    if (client_ && client_->state() == ClientSession::State::Joined) {
        return client_->room_view(now);
    }
    return {};
}

bool App::in_room() const noexcept {
    return host_.has_value() ||
           (client_.has_value() && client_->state() == ClientSession::State::Joined);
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
                    lobby_id_ = r.lobby_id;
                    if (host_ && host_->lobby().is_private()) {
                        mm_->set_unlisted(true);  // re-registered: stay private
                    }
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
    lobbies_ = list;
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
        lobby_name_ = pick->name;
        mm_->join(pick->lobby_id, password, config_.private_address, now);
        return;
    }

    if (!announce_list_) {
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
        // We're the host; the joiner will connect to us. Probe it too: our
        // outgoing probes are what open our NAT to its packets.
        //
        // The matchmaker sends this a few times (one copy may be lost).
        // While we're still punching towards that joiner, a copy is a
        // repeat: ignore it. Afterwards, it's a retried join: start over.
        const auto running = host_punchers_.find(intro.peer_public);
        if (running != host_punchers_.end() &&
            running->second.puncher.status() == Puncher::Status::Punching) {
            return;
        }
        if (running == host_punchers_.end() && host_punchers_.size() >= kMaxHostPunchers) {
            return;  // busy: a flood, not 4 friends. The joiner retries.
        }
        expect_joiner(intro.peer_public, now);
        if (intro.peer_private.port() != 0) {
            expect_joiner(intro.peer_private, now);  // same-LAN joiners connect from here
        }
        info(intro.peer_public.to_string() + " is joining via the matchmaker");
        if (!config_.no_punch) {
            host_punchers_.erase(intro.peer_public);  // a retried join restarts it
            host_punchers_.emplace(
                intro.peer_public,
                HostPunch{.puncher = Puncher{endpoint_,
                                             intro.lobby_id,
                                             {intro.peer_public, intro.peer_private},
                                             now,
                                             config_.punch},
                          .expires = now + config_.punch.timeout + std::chrono::seconds{2}});
        }
        return;
    }
    if (state_ != State::Joining) {
        return;  // e.g. the join was cancelled meanwhile
    }
    info("matchmaker introduced us to the host at " + intro.peer_public.to_string());
    join_host_ = intro.peer_public;
    lobby_id_ = intro.lobby_id;
    if (config_.no_punch) {
        connect_relayed(now, "relaying through the matchmaker (--no-punch)");
        return;
    }
    join_puncher_.emplace(endpoint_, intro.lobby_id,
                          std::vector{intro.peer_public, intro.peer_private}, now, config_.punch);
    state_ = State::Punching;
    info("punching through to the host...");
}

void App::on_punch(const transport::event::RawPacket& raw) {
    const auto decoded = protocol::decode(raw.type, raw.payload);
    if (!decoded) {
        return;
    }
    const auto& punch = std::get<protocol::Punch>(*decoded);
    if (join_puncher_ && join_puncher_->on_punch(raw.from, punch)) {
        return;
    }
    for (auto& [joiner, hp] : host_punchers_) {
        if (hp.puncher.on_punch(raw.from, punch)) {
            return;
        }
    }
    // Not from anyone we were introduced to: ignore (never reflect).
}

void App::tick_punchers(platform::TimePoint now) {
    std::erase_if(host_punchers_, [&](auto& entry) {
        auto& [joiner, hp] = entry;
        hp.puncher.tick(now);
        if (hp.upgrade && hp.puncher.status() == Puncher::Status::Direct &&
            hp.puncher.direct() == joiner && config_.relay != nullptr) {
            hp.upgrade = false;
            config_.relay->set_direct(joiner);
            info("found a direct path to " + joiner.to_string() + "; no longer relaying");
        }
        return now >= hp.expires;
    });

    if (!join_puncher_) {
        return;
    }
    join_puncher_->tick(now);
    if (upgrading_ && join_puncher_->status() != Puncher::Status::Punching) {
        upgrading_ = false;
        if (join_puncher_->status() == Puncher::Status::Direct &&
            join_puncher_->direct() == join_host_ && config_.relay != nullptr) {
            config_.relay->set_direct(*join_host_);
            info("found a direct path to the host; no longer relaying");
        }
    }
    if (state_ != State::Punching) {
        return;
    }
    switch (join_puncher_->status()) {
        case Puncher::Status::Punching:
            return;
        case Puncher::Status::Direct:
            info("hole punched: connecting directly to " + join_puncher_->direct()->to_string());
            connect(*join_puncher_->direct(), join_password_hash_, now);
            retry_via_relay_ = true;  // if the direct connect itself fails
            return;
        case Puncher::Status::TimedOut:
            connect_relayed(now, "hole punching failed; relaying through the matchmaker");
            return;
    }
}

void App::tick_upgrade(platform::TimePoint now) {
    // Only a joiner in a room, relayed, can ask; the host answers (below).
    if (!client_ || client_->state() != ClientSession::State::Joined || !join_host_ || !lobby_id_ ||
        config_.relay == nullptr || config_.no_punch || !config_.relay->is_relayed(*join_host_)) {
        return;
    }
    if (!upgrade_) {
        upgrade_ = UpgradeSchedule{.next = now + kFirstUpgradeRetry, .attempts = 0};
        return;
    }
    if (upgrading_ || upgrade_->attempts >= kUpgradeRetries || now < upgrade_->next) {
        return;
    }
    ++upgrade_->attempts;
    upgrade_->next = now + kFirstUpgradeRetry * (1 << upgrade_->attempts);
    // Over the relayed connection: the host starts probing as this
    // arrives, and we start now, so both routers open at about the same
    // time. The connection itself stays relayed until a probe proves the
    // direct path both ways.
    protocol::send(endpoint_, *join_host_, protocol::RetryPunch{}, now);
    join_puncher_.emplace(endpoint_, *lobby_id_, std::vector{*join_host_}, now, config_.punch);
    upgrading_ = true;
}

void App::on_retry_punch(const platform::Address& peer, platform::TimePoint now) {
    // Only for an admitted, relayed player, and one attempt at a time: a
    // flood of these restarts nothing, and the probes only ever go to the
    // player's own address.
    if (!host_ || !host_->is_player(peer) || !lobby_id_ || config_.relay == nullptr ||
        config_.no_punch || !config_.relay->is_relayed(peer)) {
        return;
    }
    if (const auto it = host_punchers_.find(peer);
        it != host_punchers_.end() && it->second.puncher.status() == Puncher::Status::Punching) {
        return;
    }
    host_punchers_.erase(peer);  // a finished one (Puncher isn't assignable)
    host_punchers_.emplace(
        peer, HostPunch{.puncher = Puncher{endpoint_, *lobby_id_, {peer}, now, config_.punch},
                        .expires = now + config_.punch.timeout + std::chrono::seconds{2},
                        .upgrade = true});
}

void App::connect_relayed(platform::TimePoint now, std::string_view why) {
    retry_via_relay_ = false;
    if (config_.relay == nullptr || !config_.relay->can_relay() || !join_host_) {
        error("could not reach the host directly, and no relay is available");
        forget_join();
        back_to_idle("join cancelled");
        return;
    }
    info(std::string{why});
    config_.relay->set_relayed(*join_host_, true);
    connect(*join_host_, join_password_hash_, now);
}

std::string App::path_to(const platform::Address& peer) const {
    return config_.relay != nullptr && config_.relay->is_relayed(peer) ? "relayed" : "direct";
}

void App::forget_join() {
    if (join_host_ && config_.relay != nullptr) {
        config_.relay->set_relayed(*join_host_, false);
    }
    join_host_.reset();
    join_puncher_.reset();
    retry_via_relay_ = false;
    upgrade_.reset();
    upgrading_ = false;
}

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

void App::expect_joiner(const platform::Address& addr, platform::TimePoint now) {
    std::erase_if(expected_joiners_, [&](const auto& e) { return e.second <= now; });
    if (expected_joiners_.size() >= kMaxExpectedJoiners && !expected_joiners_.contains(addr)) {
        return;
    }
    expected_joiners_[addr] = now + kExpectJoinerFor;
}

void App::start_hosting(std::uint32_t password_hash) {
    entered_lobby();
    host_.emplace(endpoint_, config_.name, config_.max_players, password_hash, log_);
    endpoint_.set_accept_incoming(true);
    expected_joiners_.clear();
    if (mm_) {
        endpoint_.set_accept_filter([this](const platform::Address& from) {
            // Through the relay: the matchmaker only relays between peers
            // it introduced, so that's vetted too (and covers a host that
            // lost every copy of the introduction).
            if (config_.relay != nullptr && config_.relay->is_relayed(from)) {
                return true;
            }
            const auto it = expected_joiners_.find(from);
            return it != expected_joiners_.end() && it->second > last_now_;
        });
    } else {
        endpoint_.set_accept_filter(nullptr);
    }
    state_ = State::Hosting;
}

void App::stop_hosting(platform::TimePoint now) {
    if (mm_) {
        mm_->close_lobby();
    }
    host_->close(now);
    host_.reset();
    endpoint_.set_accept_incoming(false);
    endpoint_.set_accept_filter(nullptr);
    expected_joiners_.clear();
    lobby_name_.clear();
    lobby_id_.reset();
}

void App::back_to_idle(std::string_view why) {
    if (state_ == State::Punching) {
        forget_join();
    }
    state_ = State::Idle;
    if (!host_) {
        lobby_name_.clear();
        lobby_id_.reset();
    }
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
    notice_ = LogLine{LogLine::Kind::Error, text};
    if (log_) {
        log_(LogLine{LogLine::Kind::Error, std::move(text)});
    }
}

}  // namespace p2p::client
