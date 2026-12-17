#pragma once

// The peer client's top-level state machine (PLANNING.md §2.3), driven by
// text commands. Headless mode feeds it stdin; the Phase 6 UI will call the
// same entry points.
//
//   Idle ──/create──► Hosting
//   Idle ──/join────► Joining ──INTRODUCE──► InRoom
//   any  ──/leave, host lost, kicked──► Idle

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "client/client_session.hpp"
#include "client/host_session.hpp"
#include "client/log.hpp"
#include "client/matchmaker_client.hpp"
#include "platform/address.hpp"
#include "platform/clock.hpp"
#include "transport/endpoint.hpp"

namespace p2p::client {

/// How long the main loop may sleep: until `deadline` (from
/// Endpoint::next_deadline()), clamped to [0, 100 ms]. The cap bounds how
/// late App's own coarse timers (retries, deadlines) can run.
/// Rounded up to whole milliseconds (poll()'s unit), so a deadline 0.3 ms
/// away doesn't turn into a 0 ms busy-loop.
[[nodiscard]] std::chrono::milliseconds poll_timeout(platform::TimePoint deadline,
                                                     platform::TimePoint now) noexcept;

struct AppConfig {
    std::string name;
    std::optional<platform::Address> matchmaker;
    std::uint8_t max_players = protocol::kMaxPlayers;
    platform::Address private_address;  ///< Reported to the matchmaker.
};

class App {
  public:
    enum class State : std::uint8_t { Idle, Hosting, Joining, InRoom };

    App(transport::Endpoint& endpoint, AppConfig config, LogSink log);

    /// Start hosting right away (--host).
    void host(std::uint32_t password_hash, platform::TimePoint now);

    /// Connect straight to a host (--connect), skipping the matchmaker.
    void connect(const platform::Address& host, std::uint32_t password_hash,
                 platform::TimePoint now);

    /// One line of input: a /command or a chat message.
    void handle_line(std::string_view line, platform::TimePoint now);

    void on_event(const transport::Event& event, platform::TimePoint now);

    /// Matchmaker retries/heartbeats and session housekeeping.
    void tick(platform::TimePoint now);

    /// Leave politely (Ctrl+C, end of input, /quit).
    void shutdown(platform::TimePoint now);

    [[nodiscard]] bool finished() const noexcept { return finished_; }
    [[nodiscard]] State state() const noexcept { return state_; }
    [[nodiscard]] const HostSession* host_session() const noexcept {
        return host_ ? &*host_ : nullptr;
    }
    [[nodiscard]] const ClientSession* client_session() const noexcept {
        return client_ ? &*client_ : nullptr;
    }

  private:
    void cmd_help();
    void cmd_list(std::string_view args, platform::TimePoint now);
    void cmd_create(std::string_view args, platform::TimePoint now);
    void cmd_join(std::string_view args, platform::TimePoint now);
    void cmd_who();
    void cmd_leave(platform::TimePoint now);

    void handle_matchmaker_results(platform::TimePoint now);
    void on_listed(const protocol::LobbyList& list, platform::TimePoint now);
    void on_introduced(const protocol::Introduce& info, platform::TimePoint now);

    void start_hosting(std::uint32_t password_hash);
    void stop_hosting(platform::TimePoint now);
    void back_to_idle(std::string_view why);
    bool require_matchmaker();

    void info(std::string text) const;
    void error(std::string text) const;

    transport::Endpoint& endpoint_;
    AppConfig config_;
    LogSink log_;

    std::optional<MatchmakerClient> mm_;
    std::optional<HostSession> host_;
    std::optional<ClientSession> client_;
    State state_ = State::Idle;
    bool finished_ = false;

    /// Set while hosting a listed lobby (for messages).
    std::string lobby_name_;

    /// "/join <name>" first lists lobbies matching the name, then joins.
    struct JoinByName {
        std::string name;
        std::uint32_t password_hash = 0;
    };
    std::optional<JoinByName> join_by_name_;
    /// Re-registering a lobby the matchmaker forgot (it restarted, or our
    /// heartbeats were lost): a failure must not stop us hosting.
    bool relisting_ = false;
    std::uint32_t join_password_hash_ = 0;
};

}  // namespace p2p::client
