#pragma once

// Talks to the matchmaker over connectionless packets.
//
// UDP may drop a request or its reply, so every request is retried until a
// reply with the matching request_id arrives or the attempts run out. While
// hosting, it also sends the 1 s heartbeat that keeps the lobby listed.

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "platform/address.hpp"
#include "platform/clock.hpp"
#include "protocol/messages.hpp"
#include "transport/endpoint.hpp"

namespace p2p::client {

class MatchmakerClient {
  public:
    enum class Request : std::uint8_t { Create, List, Join, Heartbeat };

    struct Created {
        std::uint32_t lobby_id = 0;
    };
    struct Listed {
        protocol::LobbyList list;
    };
    struct Introduced {
        protocol::Introduce info;
    };
    struct Failed {
        Request request = Request::Create;
        std::string reason;
    };
    using Result = std::variant<Created, Listed, Introduced, Failed>;

    struct Config {
        platform::Duration retry_interval = std::chrono::milliseconds{500};
        int max_attempts = 6;  ///< ~3 s before giving up.
        platform::Duration heartbeat_interval = std::chrono::seconds{1};
    };

    MatchmakerClient(transport::Endpoint& endpoint, platform::Address server, Config config);
    MatchmakerClient(transport::Endpoint& endpoint, platform::Address server)
        : MatchmakerClient(endpoint, server, Config{}) {}

    void create(std::string name, std::uint8_t max_players, std::uint32_t password_hash,
                platform::Address private_address, platform::TimePoint now);
    void list(std::string search, std::uint8_t page, platform::TimePoint now);
    void join(std::uint32_t lobby_id, std::uint32_t password_hash,
              platform::Address private_address, platform::TimePoint now);

    /// Unlists the hosted lobby (sent twice; it is best-effort, and the
    /// lobby expires anyway if both copies are lost).
    void close_lobby();

    /// Forgets a pending Create, List or Join: no more retries, and a late
    /// reply is ignored. (Heartbeats aren't requests; this ignores them.)
    void cancel(Request kind);

    void set_player_count(std::uint8_t count) noexcept { player_count_ = count; }
    /// Private lobby: the matchmaker stops listing it at the next heartbeat.
    void set_unlisted(bool unlisted) noexcept { unlisted_ = unlisted; }

    /// Feed every RawPacket; ones not from the matchmaker are ignored.
    void on_raw(const transport::event::RawPacket& packet);

    /// Retries and heartbeats.
    void tick(platform::TimePoint now);

    [[nodiscard]] std::vector<Result> drain();

    [[nodiscard]] std::optional<std::uint32_t> hosted_lobby() const noexcept { return hosted_; }
    [[nodiscard]] const platform::Address& server() const noexcept { return server_; }

  private:
    struct Pending {
        std::uint16_t request_id = 0;
        protocol::Message message;
        platform::TimePoint last_sent{};
        int attempts = 0;
    };

    void start(Request kind, protocol::Message message, platform::TimePoint now);

    void on_reply(const protocol::LobbyCreated& m);
    void on_reply(const protocol::LobbyList& m);
    void on_reply(const protocol::Introduce& m);
    void on_reply(const protocol::MmError& m);
    /// Anything else from the matchmaker is not a reply we expect.
    template <typename T>
    void on_reply(const T& /*unexpected*/) {}
    std::optional<Pending>& slot(Request kind);
    /// Clears and returns true if `kind` is pending with this request_id.
    bool complete(Request kind, std::uint16_t request_id);

    transport::Endpoint& endpoint_;
    platform::Address server_;
    Config config_;

    std::uint16_t next_request_id_ = 1;
    std::array<std::optional<Pending>, 3> pending_{};  ///< Create, List, Join.

    std::optional<std::uint32_t> hosted_;
    std::uint64_t token_ = 0;  ///< Proves our HEARTBEAT/CLOSE (LOBBY_CREATED).
    std::uint8_t player_count_ = 1;
    bool unlisted_ = false;
    std::optional<platform::TimePoint> last_heartbeat_;

    std::vector<Result> results_;
};

}  // namespace p2p::client
