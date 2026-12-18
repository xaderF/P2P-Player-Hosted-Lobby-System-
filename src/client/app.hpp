#pragma once

// The peer client's top-level state machine (PLANNING.md §2.3). Headless
// mode feeds it text commands (handle_line); the raylib UI calls the typed
// methods below, which the commands use too, so both behave the same.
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

    // --- Typed actions (the UI's entry points). Errors go to the log and
    // to notice().

    /// LIST_LOBBIES. `announce`: print the result (the UI refreshes quietly
    /// and reads lobbies() instead).
    void list(std::string_view search, platform::TimePoint now, bool announce = true);
    void create(std::string_view lobby_name, std::string_view password, std::uint8_t max_players,
                platform::TimePoint now);
    void join(std::uint32_t lobby_id, std::string_view password, platform::TimePoint now);
    /// Leave (or close) the lobby, or cancel a join in progress.
    void leave(platform::TimePoint now);
    /// A chat line from us.
    void say(std::string_view text, platform::TimePoint now);
    /// Rename yourself; only outside a lobby. False (and an error) if invalid.
    bool set_name(std::string_view name);
    /// Client: ask the host to flip our ready flag.
    void toggle_ready(platform::TimePoint now);
    // Host only:
    void kick(std::string_view player_name, platform::TimePoint now);
    void set_private(bool is_private, platform::TimePoint now);
    void start_game(platform::TimePoint now);
    void reset_game(platform::TimePoint now);

    void on_event(const transport::Event& event, platform::TimePoint now);

    /// Matchmaker retries/heartbeats and session housekeeping.
    void tick(platform::TimePoint now);
    /// The earliest time tick() has fine-grained work: an input repeat,
    /// the host's next simulation step, or a hole-punch probe. Combine with
    /// Endpoint::next_deadline() for poll(); coarse timers (matchmaker
    /// retries, join deadlines) ride on poll_timeout's 100 ms cap.
    [[nodiscard]] platform::TimePoint next_deadline() const noexcept;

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

    [[nodiscard]] const std::string& name() const noexcept { return config_.name; }
    [[nodiscard]] bool has_matchmaker() const noexcept { return mm_.has_value(); }
    /// The lobby we host or are in (nullptr outside one, or before the
    /// host's first LOBBY_STATE arrives).
    [[nodiscard]] const LobbyModel* lobby() const noexcept;
    [[nodiscard]] bool is_host() const noexcept { return host_.has_value(); }
    /// The matchmaker id of our lobby (to invite people to a private one).
    [[nodiscard]] std::optional<std::uint32_t> lobby_id() const noexcept { return lobby_id_; }
    [[nodiscard]] const std::string& lobby_name() const noexcept { return lobby_name_; }
    /// The latest lobby list from the matchmaker.
    [[nodiscard]] const std::optional<protocol::LobbyList>& lobbies() const noexcept {
        return lobbies_;
    }
    /// Why we last ended up back in the browser (kicked, rejected, host
    /// closed, join failed...), for the browser's banner. Cleared on
    /// entering a lobby.
    [[nodiscard]] const std::optional<LogLine>& notice() const noexcept { return notice_; }
    void clear_notice() noexcept { notice_.reset(); }
    /// "direct" or "relayed" for a peer's address.
    [[nodiscard]] std::string path_to(const platform::Address& peer) const;

    /// The network overlay (F3 in the window, /net in text): one line per
    /// link with path, RTT ± deviation, outgoing loss and bandwidth, then
    /// the interpolation delay and prediction stats when we're a client.
    /// Bandwidth is averaged over the last second (sampled by tick()).
    [[nodiscard]] std::vector<std::string> net_overlay() const;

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
    void cmd_private(std::string_view args, platform::TimePoint now);
    bool require_host();
    void entered_lobby();

    void handle_matchmaker_results(platform::TimePoint now);
    void on_listed(const protocol::LobbyList& list, platform::TimePoint now);
    void on_introduced(const protocol::Introduce& intro, platform::TimePoint now);

    void on_punch(const transport::event::RawPacket& raw);
    void tick_punchers(platform::TimePoint now);
    void tick_upgrade(platform::TimePoint now);
    void on_retry_punch(const platform::Address& peer, platform::TimePoint now);
    void connect_relayed(platform::TimePoint now, std::string_view why);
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

    /// The lobby's name and matchmaker id: ours while hosting a listed
    /// lobby, or the one we joined.
    std::string lobby_name_;
    std::optional<std::uint32_t> lobby_id_;
    std::optional<protocol::LobbyList> lobbies_;
    bool announce_list_ = true;
    mutable std::optional<LogLine> notice_;  ///< Set by error() too.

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
    /// Joiner: connecting directly after a successful punch. If that
    /// connect times out, try once more through the relay.
    bool retry_via_relay_ = false;

    /// Joiner, while relayed: retry for a direct path this long after
    /// joining, then twice as long after each failed try, kUpgradeRetries
    /// times in all. A first punch can fail for reasons that pass (a lost
    /// packet, a slow router); a symmetric NAT never lets one through, so
    /// the retries stop rather than probe forever.
    static constexpr auto kFirstUpgradeRetry = std::chrono::seconds{30};
    static constexpr int kUpgradeRetries = 3;
    struct UpgradeSchedule {
        platform::TimePoint next;
        int attempts = 0;
    };
    std::optional<UpgradeSchedule> upgrade_;
    bool upgrading_ = false;  ///< join_puncher_ is an upgrade attempt.

    /// Host: one puncher per introduced joiner (by its public address),
    /// kept a little past its timeout so the joiner's probes get answers.
    struct HostPunch {
        Puncher puncher;
        platform::TimePoint expires;
        bool upgrade = false;  ///< Answering a relayed player's RETRY_PUNCH.
    };
    std::map<platform::Address, HostPunch> host_punchers_;
    /// At most this many joiners punched at once. Joins are rate-limited
    /// per lobby by the matchmaker; this bounds the host's own work too.
    static constexpr std::size_t kMaxHostPunchers = 8;

    /// Hosting via the matchmaker: addresses it introduced recently (each
    /// joiner's public and private), until when. Only these may open a
    /// connection, so strangers who learned our address can't fill our
    /// slots with spoofed Hellos. Direct (--host without a matchmaker)
    /// accepts anyone: there is no introduction to check against.
    std::map<platform::Address, platform::TimePoint> expected_joiners_;
    static constexpr auto kExpectJoinerFor = std::chrono::seconds{30};
    static constexpr std::size_t kMaxExpectedJoiners = 64;
    platform::TimePoint last_now_{};  ///< For the accept filter (the endpoint has no clock).
    void expect_joiner(const platform::Address& addr, platform::TimePoint now);

    /// Byte counters a second ago, per peer, for net_overlay()'s rates.
    struct RateSample {
        platform::TimePoint at{};
        std::uint64_t sent = 0;
        std::uint64_t received = 0;
        double up_kbs = 0.0;  ///< KB/s over the last full window.
        double down_kbs = 0.0;
    };
    std::map<platform::Address, RateSample> rates_;
    [[nodiscard]] std::vector<std::pair<std::string, platform::Address>> links() const;
    void sample_rates(platform::TimePoint now);
};

}  // namespace p2p::client
