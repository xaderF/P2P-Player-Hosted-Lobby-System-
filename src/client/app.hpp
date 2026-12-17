#pragma once

// The peer client's top-level state machine (PLANNING.md §2.3), driven by
// text commands. Headless mode feeds it stdin; the Phase 6 UI will call the
// same entry points.
//
//   Idle ──/create──► Hosting
//   Idle ──/join────► Joining ──INTRODUCE──► Punching ──direct / relay──► InRoom
//   any  ──/leave, host lost, kicked──► Idle
//
// NAT traversal (PLANNING.md §3): on INTRODUCE both sides probe each
// other's public and private addresses. The joiner connects to whichever
// address answers first; if none does within 3 s it connects through the
// matchmaker relay instead. The host only probes (to open its own NAT) and
// accepts whatever arrives, direct or relayed.

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>

#include "client/client_session.hpp"
#include "client/host_session.hpp"
#include "client/log.hpp"
#include "client/matchmaker_client.hpp"
#include "client/puncher.hpp"
#include "client/relay_io.hpp"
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
    /// The relay layer under the endpoint, if any (none: no relay fallback).
    RelayIo* relay = nullptr;
    /// --no-punch: skip hole punching and always relay (for testing).
    bool no_punch = false;
    PuncherConfig punch{};
};

class App {
  public:
    enum class State : std::uint8_t { Idle, Hosting, Joining, Punching, InRoom };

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

    /// Held movement buttons (protocol::button bits), from the arrow keys
    /// or /move. Ignored outside a room.
    void set_buttons(std::uint8_t buttons, platform::TimePoint now);

    /// Players to draw at `now`: authoritative on the host, interpolated
    /// on a client. Empty outside a room.
    [[nodiscard]] RoomView room_view(platform::TimePoint now);

    /// Whether there is a room to show (hosting, or joined as a client).
    [[nodiscard]] bool in_room() const noexcept;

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
    void cmd_move(std::string_view args, platform::TimePoint now);
    void cmd_where(platform::TimePoint now);
    void cmd_stats();

    void handle_matchmaker_results(platform::TimePoint now);
    void on_listed(const protocol::LobbyList& list, platform::TimePoint now);
    void on_introduced(const protocol::Introduce& info, platform::TimePoint now);

    void on_punch(const transport::event::RawPacket& raw);
    void tick_punchers(platform::TimePoint now);
    void connect_relayed(platform::TimePoint now);
    /// "direct" or "relayed" for a peer's address.
    [[nodiscard]] std::string path_to(const platform::Address& peer) const;
    void forget_join();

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

    /// Joiner: the host we were introduced to, and the punch towards it.
    /// Kept while in the room so late probes from the host are answered.
    std::optional<platform::Address> join_host_;
    std::optional<Puncher> join_puncher_;

    /// Host: one puncher per introduced joiner (by its public address),
    /// kept a little past its timeout so the joiner's probes get answers.
    struct HostPunch {
        Puncher puncher;
        platform::TimePoint expires;
    };
    std::map<platform::Address, HostPunch> host_punchers_;
};

}  // namespace p2p::client
